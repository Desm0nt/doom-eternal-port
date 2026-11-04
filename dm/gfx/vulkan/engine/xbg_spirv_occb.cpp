// [ETERNAL occbatch] Counted draws without occlusion queries (DM_GFX_OCC_BATCH). History: 2d4f0cc batched them (this file's
// xbg_spirv_occb_vs + one multi-draw per run); on the device the batched depth pre-pass broke distant geometry (per-draw uniforms copied at
// record time vs. the zero-copy reads of the shading pass, and a vertex shader no longer bit-identical to the one the EQUAL pass pairs
// with), so the engine now keeps every draw as it was and only swaps the occlusion query for the counting fragment shader below.
// Original notes of the batched design: Eternal tests ~2200 objects a frame with the depthocclusion
// renderprog (a96b7a4b300306c1 / 6e29cfbbfb7de75f: position x c3[0..3], no colour written): ResetCounter, one proxy draw,
// ReportCounter, each with its own UBO offset. The host collects runs of such draws and replays them as one draw (multi-draw
// indirect) or a few, without occlusion queries: the proxy's vertex shader reads its per-draw uniforms from one batch block indexed
// by gl_DrawID (this file, xbg_spirv_occb_vs), and a counting fragment shader (EarlyFragmentTests) adds each passing fragment to
// the proxy's counter (xbg_spirv_occb_fs); the host turns the counters into the reports after the slot's fence.
#include "xbg_spirv_occb.h"
#include "xbg_occb_spv.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace {
enum : uint32_t {
    OpExtension = 10, OpCapability = 17, OpEntryPoint = 15, OpExecutionMode = 16, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23,
    OpTypeMatrix = 24, OpTypeArray = 28, OpTypeStruct = 30, OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionCall = 57,
    OpVariable = 59, OpLoad = 61, OpStore = 62, OpCopyMemory = 63, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpPtrAccessChain = 67,
    OpArrayLength = 68, OpInBoundsPtrAccessChain = 70, OpDecorate = 71, OpMemberDecorate = 72, OpCopyObject = 83, OpImageWrite = 99,
    OpBitcast = 124, OpIAdd = 128, OpIMul = 132, OpSelect = 169, OpPhi = 245, OpLabel = 248, OpLine = 8, OpNoLine = 317,
    OpKill = 252, OpTerminateInvocation = 4416, OpDemoteToHelperInvocation = 5380,
    DecBlock = 2, DecBuiltIn = 11, DecFlat = 14, DecLocation = 30, DecBinding = 33, DecDescriptorSet = 34, DecOffset = 35, DecArrayStride = 6,
    BuiltInSampleMask = 20, BuiltInFragDepth = 22, BuiltInDrawIndex = 4426, BuiltInFragStencilRef = 5014, CapDrawParameters = 4427,
    SCUniformConstant = 0, SCInput = 1, SCUniform = 2, SCOutput = 3, SCPrivate = 6, SCFunction = 7, SCPushConstant = 9, SCStorageBuffer = 12,
};
bool preamble(uint32_t op){
    switch(op){case 2:case 3:case 4:case 5:case 6:case 7:case 8:case 10:case 11:case 14:case 15:case 16:case 17:
        case 71:case 72:case 73:case 74:case 75:case 317:case 330:case 331:case 332:case 5632:case 5633:return true;default:return false;}
}
bool atomic_op(uint32_t op){return (op>=227 && op<=242) || op==4417 || op==5614 || op==5615 || op==6035;}   // OpAtomic*, OpAtomicFlag*, OpAtomicFMin/FMax, OpAtomicFAdd
// Instructions with a result type (word 1) and a result id (word 2): all but the module / debug / annotation / type instructions
// and the ones without a result
bool typed_result(uint32_t op){
    if(op>=19 && op<=39)return false;   // OpTypeVoid .. OpTypeForwardPointer
    switch(op){case 0:case 2:case 3:case 4:case 5:case 6:case 7:case 8:case 10:case 11:case 14:case 15:case 16:case 17:case 56:case 62:case 63:case 64:
        case 71:case 72:case 73:case 74:case 75:case 99:case 218:case 219:case 220:case 221:case 224:case 225:case 228:case 246:case 247:case 248:case 249:
        case 250:case 251:case 252:case 253:case 254:case 255:case 317:case 330:case 331:case 332:case 4416:case 5380:case 5632:case 5633:return false;
        default:return true;}
}
struct Module{
    const uint32_t *w=nullptr;size_t n=0;size_t first_type=0,first_func=0;
    std::unordered_map<uint32_t,uint32_t> set_of,bind_of,loc_of,builtin_of,stride_of,result_type;std::unordered_set<uint32_t> blocks;
    struct Ptr{uint32_t sc,pointee;};std::unordered_map<uint32_t,Ptr> ptrs;
    std::unordered_map<uint32_t,std::vector<uint32_t>> structs;struct Arr{uint32_t elem,len;};std::unordered_map<uint32_t,Arr> arrays;
    std::unordered_map<uint32_t,uint32_t> vec_n,mat_cols;std::unordered_map<uint32_t,uint32_t> const_val;   // 32-bit constants: value
    struct Var{uint32_t type,sc;};std::map<uint32_t,Var> globals;
    uint32_t t_uint=0,t_int=0,t_float=0,t_v4float=0,entry=0,exec_model=~0u;size_t entry_at=0;bool has_drawparams=false;
    std::vector<uint32_t> fs_modes;bool kill=false,side=false;
    const char *parse(const uint32_t *words,size_t count){
        w=words;n=count;if(n<5 || w[0]!=0x07230203u)return "not a SPIR-V module";
        for(size_t i=5;i<n;){const uint32_t c=w[i]>>16,op=w[i]&0xffffu;if(!c || i+c>n)return "malformed instruction stream";
            if(!first_type && !preamble(op))first_type=i;
            if(op==OpFunction && !first_func)first_func=i;
            switch(op){
            case OpCapability:if(c>=2 && w[i+1]==CapDrawParameters)has_drawparams=true;break;
            case OpEntryPoint:if(c>=3 && !entry){exec_model=w[i+1];entry=w[i+2];entry_at=i;}break;
            case OpExecutionMode:if(c>=3 && w[i+1]==entry)fs_modes.push_back(w[i+2]);break;
            case OpDecorate:if(c>=4){const uint32_t id=w[i+1],d=w[i+2],v=w[i+3];
                if(d==DecDescriptorSet)set_of[id]=v;else if(d==DecBinding)bind_of[id]=v;else if(d==DecLocation)loc_of[id]=v;else if(d==DecBuiltIn)builtin_of[id]=v;else if(d==DecArrayStride)stride_of[id]=v;}
                else if(c==3 && w[i+2]==DecBlock)blocks.insert(w[i+1]);break;
            case OpTypeInt:if(c==4 && w[i+2]==32){if(w[i+3]==0 && !t_uint)t_uint=w[i+1];else if(w[i+3]==1 && !t_int)t_int=w[i+1];}break;
            case OpTypeFloat:if(c==3 && w[i+2]==32 && !t_float)t_float=w[i+1];break;
            case OpTypeVector:if(c==4){vec_n[w[i+1]]=w[i+3];if(w[i+2]==t_float && w[i+3]==4 && !t_v4float)t_v4float=w[i+1];}break;
            case OpTypeMatrix:if(c==4)mat_cols[w[i+1]]=w[i+3];break;
            case OpTypeArray:if(c==4)arrays[w[i+1]]={w[i+2],w[i+3]};break;
            case OpTypeStruct:structs[w[i+1]].assign(w+i+2,w+i+c);break;
            case OpTypePointer:if(c==4)ptrs[w[i+1]]={w[i+2],w[i+3]};break;
            case OpConstant:if(c==4)const_val[w[i+2]]=w[i+3];break;
            case OpVariable:if(c>=4 && !first_func)globals[w[i+2]]={w[i+1],w[i+3]};break;
            case OpKill:case OpTerminateInvocation:case OpDemoteToHelperInvocation:kill=true;break;
            case OpImageWrite:side=true;break;
            default:if(atomic_op(op))side=true;break;}
            if(c>=3 && typed_result(op))result_type[w[i+2]]=w[i+1];
            i+=c;}
        if(!first_type || !first_func)return "no function";
        if(!entry)return "no entry point";
        // Stores: only to Output / Function / Private memory (anything else is a side effect the replay could reorder)
        for(size_t i=first_func;i<n;){const uint32_t c=w[i]>>16,op=w[i]&0xffffu;
            if((op==OpStore && c>=3) || (op==OpCopyMemory && c>=3)){const uint32_t sc=storage_of(w[i+1]);if(sc!=SCOutput && sc!=SCFunction && sc!=SCPrivate)side=true;}
            i+=c;}
        return nullptr;}
    uint32_t storage_of(uint32_t ptr_id)const{auto g=globals.find(ptr_id);if(g!=globals.end())return g->second.sc;auto t=result_type.find(ptr_id);if(t==result_type.end())return ~0u;auto p=ptrs.find(t->second);return p==ptrs.end()?~0u:p->second.sc;}
    // Locations an output of this type occupies (1 for scalars / vectors, columns for matrices, length x element for arrays)
    uint32_t slots(uint32_t type,int depth=0)const{if(depth>4)return 1;auto a=arrays.find(type);if(a!=arrays.end()){auto l=const_val.find(a->second.len);return (l==const_val.end()?1:l->second)*slots(a->second.elem,depth+1);}
        auto m=mat_cols.find(type);if(m!=mat_cols.end())return m->second;auto s=structs.find(type);if(s!=structs.end()){uint32_t t=0;for(uint32_t e:s->second)t+=slots(e,depth+1);return t;}return 1;}
};
void push_string(std::vector<uint32_t> &o,const char *s){const size_t len=strlen(s)+1,nw=(len+3)/4;const size_t at=o.size();o.resize(at+nw,0);memcpy(o.data()+at,s,len);}
}  // namespace

bool xbg_spirv_occb_vs(const uint32_t *w,size_t n,const XbgOccbRedirect *redirect,size_t nr,uint32_t rows,uint32_t occ_set,uint32_t occ_binding,
                       std::vector<uint32_t> &out,XbgOccbVsInfo *info){
    out.clear();XbgOccbVsInfo dummy;XbgOccbVsInfo &st=info?*info:dummy;st=XbgOccbVsInfo{};
    auto refuse=[&](const char *why){out.clear();st.why=why;return false;};
    Module m;if(const char *e=m.parse(w,n))return refuse(e);
    if(m.exec_model!=0)return refuse("not a vertex shader");
    if(m.side)return refuse("side effects (storage / image stores or atomics)");
    for(auto &b:m.builtin_of)if(b.second==BuiltInDrawIndex)return refuse("already reads DrawIndex");
    if(!m.t_v4float)return refuse("no vec4 type");
    // The redirected blocks and their rows
    std::unordered_map<uint32_t,uint32_t> row_of;uint32_t newtype=0;
    for(auto &g:m.globals){if(g.second.sc!=SCUniform)continue;auto s=m.set_of.find(g.first),b=m.bind_of.find(g.first);if(s==m.set_of.end() || b==m.bind_of.end())continue;
        const XbgOccbRedirect *r=nullptr;for(size_t k=0;k<nr;k++)if(redirect[k].set==s->second && redirect[k].binding==b->second)r=&redirect[k];
        if(!r)continue;
        auto p=m.ptrs.find(g.second.type);if(p==m.ptrs.end())return refuse("block variable without a pointer type");
        auto sm=m.structs.find(p->second.pointee);if(sm==m.structs.end() || sm->second.size()!=1 || !m.blocks.count(p->second.pointee))return refuse("block is not struct { vec4 a[N]; }");
        auto a=m.arrays.find(sm->second[0]);if(a==m.arrays.end() || a->second.elem!=m.t_v4float)return refuse("block is not struct { vec4 a[N]; }");
        auto sd=m.stride_of.find(sm->second[0]);if(sd==m.stride_of.end() || sd->second!=16)return refuse("block array stride is not 16");
        auto len=m.const_val.find(a->second.len);if(len==m.const_val.end() || len->second<4096)return refuse("block array shorter than 4096 rows");
        row_of[g.first]=r->row;if(!newtype)newtype=g.second.type;}
    if(m.entry_at==0)return refuse("no entry point");
    // The first free output location
    uint32_t loc=0;for(auto &g:m.globals)if(g.second.sc==SCOutput){auto l=m.loc_of.find(g.first);if(l==m.loc_of.end())continue;auto p=m.ptrs.find(g.second.type);
        const uint32_t end=l->second+(p==m.ptrs.end()?1:m.slots(p->second.pointee));loc=std::max(loc,end);}
    if(loc>31)return refuse("no free output location");
    // New ids
    uint32_t bound=m.w[3];auto nid=[&]{return bound++;};
    const bool new_uint=!m.t_uint;const uint32_t t_uint=new_uint?nid():m.t_uint;
    const uint32_t pcs=nid(),p_pcs=nid(),p_pc_u=nid(),p_in_u=nid(),p_out_u=nid(),p_priv_u=nid(),cu0=nid(),cu1=nid(),c_rows=nid(),pcv=nid(),drawid=nid(),slotv=nid(),batchv=newtype?nid():0;
    std::map<uint32_t,uint32_t> priv_of,crow_of;   // redirected block -> its Private row-base variable / its row constant
    for(auto &r:row_of){priv_of[r.first]=nid();crow_of[r.first]=nid();}
    // Functions: prologue in the entry point's first block, redirected access chains
    std::vector<uint32_t> fn;fn.reserve(n-m.first_func+256);bool in_entry=false,prologue_done=false;uint32_t label_seen=0;
    auto emit_prologue=[&]{
        const uint32_t pa0=nid(),cb=nid(),pa1=nid(),lb=nid(),di=nid(),lc=nid(),sl=nid(),rb=nid();
        const uint32_t code[]={(5u<<16)|OpAccessChain,p_pc_u,pa0,pcv,cu0,(4u<<16)|OpLoad,t_uint,cb,pa0,(5u<<16)|OpAccessChain,p_pc_u,pa1,pcv,cu1,(4u<<16)|OpLoad,t_uint,lb,pa1,
            (4u<<16)|OpLoad,t_uint,di,drawid,(5u<<16)|OpIAdd,t_uint,lc,lb,di,(5u<<16)|OpIAdd,t_uint,sl,cb,lc,(3u<<16)|OpStore,slotv,sl,(5u<<16)|OpIMul,t_uint,rb,lc,c_rows};
        fn.insert(fn.end(),std::begin(code),std::end(code));
        for(auto &p:priv_of){const uint32_t v=nid();const uint32_t c2[]={(5u<<16)|OpIAdd,t_uint,v,rb,crow_of[p.first],(3u<<16)|OpStore,p.second,v};fn.insert(fn.end(),std::begin(c2),std::end(c2));}
        prologue_done=true;};
    for(size_t i=m.first_func;i<n;){const uint32_t c=w[i]>>16,op=w[i]&0xffffu;
        if(op==OpFunction){in_entry=c>=3 && w[i+2]==m.entry;label_seen=0;}
        if(in_entry && !prologue_done && label_seen && op!=OpVariable && op!=OpLine && op!=OpNoLine)emit_prologue();
        if(op==OpLabel)++label_seen;
        // a redirected block anywhere else than as the base of an access chain: refused
        auto red=[&](size_t k){return k<i+c && row_of.count(w[k])!=0;};
        bool other=false;
        switch(op){
        case OpLoad:case OpCopyObject:case OpArrayLength:case OpPtrAccessChain:case OpInBoundsPtrAccessChain:other=red(i+3);break;
        case OpCopyMemory:other=red(i+1)||red(i+2);break;
        case OpStore:other=red(i+1)||red(i+2);break;
        case OpSelect:other=red(i+4)||red(i+5);break;
        case OpFunctionCall:for(size_t k=i+4;k<i+c;k++)other|=red(k);break;
        case OpPhi:for(size_t k=i+3;k<i+c;k+=2)other|=red(k);break;
        default:break;}
        if(other)return refuse("redirected block used other than through access chains");
        if((op==OpAccessChain || op==OpInBoundsAccessChain) && c>=4 && row_of.count(w[i+3])){
            if(c<6)return refuse("access chain into a redirected block without an element index");
            auto z=m.const_val.find(w[i+4]);if(z==m.const_val.end() || z->second!=0)return refuse("access chain into a redirected block with a non-zero member index");
            const uint32_t idx=w[i+5];auto it=m.result_type.find(idx);if(it==m.result_type.end())return refuse("element index of unknown type");
            uint32_t iu=idx;
            if(it->second!=t_uint){if(it->second!=m.t_int || !m.t_int)return refuse("element index is not a 32-bit integer");iu=nid();const uint32_t bc[]={(4u<<16)|OpBitcast,t_uint,iu,idx};fn.insert(fn.end(),std::begin(bc),std::end(bc));}
            const uint32_t lr=nid(),sum=nid();const uint32_t add[]={(4u<<16)|OpLoad,t_uint,lr,priv_of[w[i+3]],(5u<<16)|OpIAdd,t_uint,sum,iu,lr};fn.insert(fn.end(),std::begin(add),std::end(add));
            const size_t at=fn.size();fn.insert(fn.end(),w+i,w+i+c);fn[at+3]=batchv;fn[at+5]=sum;++st.chains;i+=c;continue;}
        fn.insert(fn.end(),w+i,w+i+c);i+=c;}
    if(!prologue_done)return refuse("entry point has no body");
    // Assemble: preamble (+ capability, extension, interface, decorations), old globals, new globals, functions
    out.reserve(n+fn.size()+256);out.insert(out.end(),w,w+5);
    const bool v14=w[1]>=0x00010400u;bool cap_done=false;
    for(size_t i=5;i<m.first_type;){const uint32_t c=w[i]>>16,op=w[i]&0xffffu;
        if(!cap_done && op!=OpCapability){cap_done=true;
            if(!m.has_drawparams){out.push_back((2u<<16)|OpCapability);out.push_back(CapDrawParameters);}
            if(w[1]<0x00010300u){const size_t at=out.size();out.push_back(0);push_string(out,"SPV_KHR_shader_draw_parameters");out[at]=uint32_t(out.size()-at)<<16|OpExtension;}}
        if(i==m.entry_at){const size_t at=out.size();out.insert(out.end(),w+i,w+i+c);out.push_back(drawid);out.push_back(slotv);
            if(v14){out.push_back(pcv);if(batchv)out.push_back(batchv);for(auto &p:priv_of)out.push_back(p.second);}
            out[at]=uint32_t(out.size()-at)<<16|OpEntryPoint;}
        else out.insert(out.end(),w+i,w+i+c);
        i+=c;}
    {const uint32_t dec[]={(3u<<16)|OpDecorate,pcs,DecBlock,(5u<<16)|OpMemberDecorate,pcs,0,DecOffset,0,(5u<<16)|OpMemberDecorate,pcs,1,DecOffset,4,
        (4u<<16)|OpDecorate,drawid,DecBuiltIn,BuiltInDrawIndex,(4u<<16)|OpDecorate,slotv,DecLocation,loc,(3u<<16)|OpDecorate,slotv,DecFlat};
     out.insert(out.end(),std::begin(dec),std::end(dec));
     if(batchv){const uint32_t d2[]={(4u<<16)|OpDecorate,batchv,DecDescriptorSet,occ_set,(4u<<16)|OpDecorate,batchv,DecBinding,occ_binding};out.insert(out.end(),std::begin(d2),std::end(d2));}}
    out.insert(out.end(),w+m.first_type,w+m.first_func);
    if(new_uint){const uint32_t t[]={(4u<<16)|OpTypeInt,t_uint,32,0};out.insert(out.end(),std::begin(t),std::end(t));}
    {const uint32_t g[]={(4u<<16)|OpTypeStruct,pcs,t_uint,t_uint,(4u<<16)|OpTypePointer,p_pcs,SCPushConstant,pcs,(4u<<16)|OpTypePointer,p_pc_u,SCPushConstant,t_uint,
        (4u<<16)|OpTypePointer,p_in_u,SCInput,t_uint,(4u<<16)|OpTypePointer,p_out_u,SCOutput,t_uint,(4u<<16)|OpTypePointer,p_priv_u,SCPrivate,t_uint,
        (4u<<16)|OpConstant,t_uint,cu0,0,(4u<<16)|OpConstant,t_uint,cu1,1,(4u<<16)|OpConstant,t_uint,c_rows,rows,
        (4u<<16)|OpVariable,p_pcs,pcv,SCPushConstant,(4u<<16)|OpVariable,p_in_u,drawid,SCInput,(4u<<16)|OpVariable,p_out_u,slotv,SCOutput};
     out.insert(out.end(),std::begin(g),std::end(g));
     if(batchv){const uint32_t b[]={(4u<<16)|OpVariable,newtype,batchv,SCUniform};out.insert(out.end(),std::begin(b),std::end(b));}
     for(auto &p:priv_of){const uint32_t v[]={(4u<<16)|OpConstant,t_uint,crow_of[p.first],row_of[p.first],(4u<<16)|OpVariable,p_priv_u,p.second,SCPrivate};out.insert(out.end(),std::begin(v),std::end(v));}}
    out.insert(out.end(),fn.begin(),fn.end());
    out[3]=bound;st.location=loc;return true;
}

bool xbg_spirv_occb_fs_replaceable(const uint32_t *w,size_t n,const char **why){
    const char *dummy=nullptr;const char *&y=why?*why:dummy;y=nullptr;
    Module m;if(const char *e=m.parse(w,n)){y=e;return false;}
    if(m.exec_model!=4){y="not a fragment shader";return false;}
    if(m.kill){y="discards";return false;}
    for(uint32_t md:m.fs_modes)if(md==12 || md==14 || md==15){y="depth-replacing mode";return false;}
    for(auto &g:m.globals)if(g.second.sc==SCOutput){auto b=m.builtin_of.find(g.first);if(b!=m.builtin_of.end() && (b->second==BuiltInFragDepth || b->second==BuiltInSampleMask || b->second==BuiltInFragStencilRef)){y="writes depth / sample mask / stencil reference";return false;}}
    if(m.side){y="side effects (storage / image stores or atomics)";return false;}
    return true;
}

bool xbg_spirv_occb_fs(uint32_t set,uint32_t binding,bool subgroup,std::vector<uint32_t> &out){
    if(subgroup)out.assign(std::begin(xbg_occb_fs_sg_spv),std::end(xbg_occb_fs_sg_spv));else out.assign(std::begin(xbg_occb_fs_plain_spv),std::end(xbg_occb_fs_plain_spv));
    unsigned patched=0;
    for(size_t i=5;i<out.size();){const uint32_t c=out[i]>>16,op=out[i]&0xffffu;if(!c || i+c>out.size())return false;
        if(op==OpDecorate && c==4){if(out[i+2]==DecDescriptorSet){out[i+3]=set;++patched;}else if(out[i+2]==DecBinding){out[i+3]=binding;++patched;}}
        if(op==OpFunction)break;i+=c;}
    return patched==2;
}
