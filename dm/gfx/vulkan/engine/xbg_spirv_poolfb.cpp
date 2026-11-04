// [ETERNAL p3/P4] GPU texture-use feedback for the bindless pool arrays (DM_GFX_BINDLESS_FEEDBACK).
// On the Switch the GPU reads a texture descriptor from the pool when a shader samples it; here a texture id only samples
// something once the CPU made a VkImage for it, and the CPU found out which ids a draw can sample by evaluating each pool
// shader's index slice over the bound uniform buffers (bindless::request) and, for indices it cannot bound, by scanning
// whole uniform tables for anything that looks like a registered id (3-6 ms a frame on the phone). With this pass the GPU
// reports what it actually indexed: after every OpAccessChain into a 2D / 3D pool array
//     %w = idx >> 5; %m = 1 << (idx & 31); %p = &bits[%w];
//     OpSelectionMerge %cont; OpBranchConditional ((*%p & %m) == 0) %set %cont;
//     %set: OpAtomicOr(%p, Device, Relaxed, %m); OpBranch %cont
//     %cont: the rest of the block
// (the load first: an id seen by the wave already costs a cached read, not an atomic). bits[] is one bit per pool id
// (65536 ids = 8 KiB), a Uniform BufferBlock at (pool set, fb_binding) like the translator's own storage buffers (SPIR-V 1.3).
// The successors' OpPhi parents move to the last %cont (the block's terminator is there now), as in xbg_spirv_bda.cpp; a loop
// header block (its OpLoopMerge must stay in the header) is not split, and the module is then refused as a whole (the host
// keeps the CPU requests for it). Fragment shaders: only those that can take EarlyFragmentTests
// (no discard / demote / terminate, no FragDepth / SampleMask output, no depth-replacing mode), because a fragment shader with
// stores and late tests runs for every covered fragment (DOOM 2016: ~36 ms of GPU); such a module gets EarlyFragmentTests
// here (the pass runs after early_tests_rewrite). Usage then counts visible fragments only.
#include "xbg_spirv_poolfb.h"

#include <unordered_map>
#include <unordered_set>

namespace {
enum : uint32_t {
    OpEntryPoint = 15, OpExecutionMode = 16, OpTypeBool = 20, OpTypeInt = 21, OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32,
    OpConstant = 43, OpFunction = 54, OpFunctionEnd = 56, OpVariable = 59, OpLoad = 61, OpAccessChain = 65, OpInBoundsAccessChain = 66,
    OpDecorate = 71, OpMemberDecorate = 72, OpIEqual = 170, OpShiftRightLogical = 194, OpShiftLeftLogical = 196, OpBitwiseAnd = 199,
    OpAtomicOr = 241, OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250,
    OpKill = 252, OpTerminateInvocation = 4416, OpDemoteToHelperInvocation = 5380,
    DecArrayStride = 6, DecBufferBlock = 3, DecBuiltIn = 11, DecBinding = 33, DecDescriptorSet = 34, DecOffset = 35,
    BuiltInSampleMask = 20, BuiltInFragDepth = 22, SCOutput = 3, SCUniform = 2,
};
// Ops of the module header and the annotation section (everything before the first type / constant / global variable).
bool preamble(uint32_t op){
    switch(op){case 2:case 3:case 4:case 5:case 6:case 7:case 8:case 10:case 11:case 14:case 15:case 16:case 17:
        case 71:case 72:case 73:case 74:case 75:case 317:case 330:case 331:case 332:case 5632:case 5633:return true;default:return false;}
}
bool terminator(uint32_t op){return (op>=249 && op<=255) || op==OpTerminateInvocation;}
}  // namespace

int xbg_spirv_pool_feedback(const uint32_t *w,size_t n,uint32_t stage,uint32_t pool_set,uint32_t tex_mask,uint32_t fb_binding,
                            bool fs_ok,std::vector<uint32_t> &out,XbgPoolFbStats *st){
    out.clear();XbgPoolFbStats dummy;XbgPoolFbStats &s=st?*st:dummy;s=XbgPoolFbStats{};
    auto refuse=[&](const char *why){out.clear();s.why=why;return -1;};
    if(n<5 || w[0]!=0x07230203u)return refuse("not a SPIR-V module");
    // Pass 1: decorations, the uint / bool types, where the sections start, and what keeps a fragment shader from early tests.
    std::unordered_map<uint32_t,uint32_t> set_of,bind_of;std::unordered_set<uint32_t> samplemask,fragdepth;
    uint32_t t_uint=0,t_bool=0,entry=0;size_t first_type=0,first_func=0,mode_at=0;bool kill=false,depth_mode=false,sm_out=false,fd_out=false,early=false;
    for(size_t i=5;i<n;){const uint32_t c=w[i]>>16,op=w[i]&0xffffu;if(!c || i+c>n)return refuse("malformed instruction stream");
        if(!first_type && !preamble(op))first_type=i;
        if(op==OpFunction && !first_func)first_func=i;
        if(op==OpDecorate && c>=4){if(w[i+2]==DecDescriptorSet)set_of[w[i+1]]=w[i+3];else if(w[i+2]==DecBinding)bind_of[w[i+1]]=w[i+3];
            else if(w[i+2]==DecBuiltIn){if(w[i+3]==BuiltInSampleMask)samplemask.insert(w[i+1]);else if(w[i+3]==BuiltInFragDepth)fragdepth.insert(w[i+1]);}}
        else if(op==OpEntryPoint && c>=3){if(!entry)entry=w[i+2];mode_at=i+c;}
        else if(op==OpExecutionMode && c>=3){mode_at=i+c;if(w[i+2]==12 || w[i+2]==14 || w[i+2]==15)depth_mode=true;if(w[i+2]==9 && w[i+1]==entry)early=true;}   // DepthReplacing / DepthGreater / DepthLess; EarlyFragmentTests
        else if(op==OpKill || op==OpTerminateInvocation || op==OpDemoteToHelperInvocation)kill=true;
        else if(op==OpTypeInt && c==4 && w[i+2]==32 && w[i+3]==0 && !t_uint)t_uint=w[i+1];
        else if(op==OpTypeBool && c==2 && !t_bool)t_bool=w[i+1];
        else if(op==OpVariable && c>=4 && !first_func && w[i+3]==SCOutput){if(samplemask.count(w[i+2]))sm_out=true;if(fragdepth.count(w[i+2]))fd_out=true;}
        i+=c;}
    if(!first_type || !first_func)return refuse("no function");
    std::unordered_set<uint32_t> pool;
    for(auto &e:set_of)if(e.second==pool_set){auto b=bind_of.find(e.first);if(b!=bind_of.end() && b->second<32 && (tex_mask>>b->second&1))pool.insert(e.first);}
    if(pool.empty())return 0;
    if(stage==4){if(!fs_ok)return refuse("fragment shaders not allowed");if(kill)return refuse("fragment shader discards");
        if(depth_mode || fd_out)return refuse("fragment shader writes depth");if(sm_out)return refuse("fragment shader writes the sample mask");
        if(!entry || !mode_at)return refuse("no entry point");}
    // The new ids (allocated before the functions are rewritten: the inserted code names them).
    uint32_t bound=w[3];auto nid=[&]{return bound++;};
    const bool new_uint=!t_uint,new_bool=!t_bool;if(new_uint)t_uint=nid();if(new_bool)t_bool=nid();
    const uint32_t rta=nid(),stc=nid(),p_st=nid(),p_u=nid(),c0=nid(),c1=nid(),c5=nid(),c31=nid(),var=nid();
    // Pass 2: the functions, block by block.
    std::vector<uint32_t> fn;fn.reserve(n-first_func+1024);
    std::unordered_map<uint32_t,uint32_t> tail;   // original label -> label of the block that now holds its terminator (this function)
    std::unordered_set<uint32_t> seen;            // indices instrumented in the current original block
    size_t fn_start=0;uint32_t cur=0;bool loop_header=false;
    for(size_t i=first_func;i<n;){const uint32_t c=w[i]>>16,op=w[i]&0xffffu;
        if(op==OpFunction){fn_start=fn.size();tail.clear();}
        if(op==OpFunctionEnd && !tail.empty())   // successors name the last continuation block as their predecessor
            for(size_t k=fn_start;k<fn.size();){const uint32_t kc=fn[k]>>16,kop=fn[k]&0xffffu;
                if(kop==OpPhi)for(size_t q=k+4;q<k+kc;q+=2){auto f=tail.find(fn[q]);if(f!=tail.end())fn[q]=f->second;}
                k+=kc;}
        if(op==OpLabel){cur=w[i+1];seen.clear();loop_header=false;
            for(size_t k=i+c;k<n;){const uint32_t kc=w[k]>>16,kop=w[k]&0xffffu;if(!kc)break;if(kop==OpLoopMerge){loop_header=true;break;}if(terminator(kop))break;k+=kc;}}
        fn.insert(fn.end(),w+i,w+i+c);
        if((op==OpAccessChain || op==OpInBoundsAccessChain) && c>=4 && pool.count(w[i+3])){
            if(c!=5)return refuse("pool access with an index count other than 1");
            const uint32_t idx=w[i+4];
            if(seen.count(idx)){++s.deduped;i+=c;continue;}
            if(loop_header)return refuse("pool access in a loop header block");
            const uint32_t wi=nid(),bi=nid(),mi=nid(),pi=nid(),oi=nid(),ai=nid(),zi=nid(),set_l=nid(),cont=nid(),ri=nid();
            const uint32_t code[]={
                (5u<<16)|OpShiftRightLogical,t_uint,wi,idx,c5,
                (5u<<16)|OpBitwiseAnd,t_uint,bi,idx,c31,
                (5u<<16)|OpShiftLeftLogical,t_uint,mi,c1,bi,
                (6u<<16)|OpAccessChain,p_u,pi,var,c0,wi,
                (4u<<16)|OpLoad,t_uint,oi,pi,
                (5u<<16)|OpBitwiseAnd,t_uint,ai,oi,mi,
                (5u<<16)|OpIEqual,t_bool,zi,ai,c0,
                (3u<<16)|OpSelectionMerge,cont,0,
                (4u<<16)|OpBranchConditional,zi,set_l,cont,
                (2u<<16)|OpLabel,set_l,
                (7u<<16)|OpAtomicOr,t_uint,ri,pi,c1,c0,mi,   // scope Device (1), semantics Relaxed (0)
                (2u<<16)|OpBranch,cont,
                (2u<<16)|OpLabel,cont};
            fn.insert(fn.end(),std::begin(code),std::end(code));
            tail[cur]=cont;seen.insert(idx);++s.accesses;}
        i+=c;}
    if(!s.accesses){s=XbgPoolFbStats{};return 0;}
    // Assemble: header and annotations, the new decorations, the old globals, the new globals, the rewritten functions.
    out.reserve(n+fn.size()-(n-first_func)+64);
    if(stage==4 && !early){out.insert(out.end(),w,w+mode_at);const uint32_t m[3]={(3u<<16)|OpExecutionMode,entry,9};out.insert(out.end(),m,m+3);out.insert(out.end(),w+mode_at,w+first_type);}
    else out.insert(out.end(),w,w+first_type);
    out[3]=bound;
    const uint32_t dec[]={(4u<<16)|OpDecorate,rta,DecArrayStride,4,(5u<<16)|OpMemberDecorate,stc,0,DecOffset,0,(3u<<16)|OpDecorate,stc,DecBufferBlock,
        (4u<<16)|OpDecorate,var,DecDescriptorSet,pool_set,(4u<<16)|OpDecorate,var,DecBinding,fb_binding};
    out.insert(out.end(),std::begin(dec),std::end(dec));
    out.insert(out.end(),w+first_type,w+first_func);
    if(new_uint){const uint32_t t[]={(4u<<16)|OpTypeInt,t_uint,32,0};out.insert(out.end(),std::begin(t),std::end(t));}
    if(new_bool){const uint32_t t[]={(2u<<16)|OpTypeBool,t_bool};out.insert(out.end(),std::begin(t),std::end(t));}
    const uint32_t glob[]={(3u<<16)|OpTypeRuntimeArray,rta,t_uint,(3u<<16)|OpTypeStruct,stc,rta,(4u<<16)|OpTypePointer,p_st,SCUniform,stc,
        (4u<<16)|OpTypePointer,p_u,SCUniform,t_uint,(4u<<16)|OpConstant,t_uint,c0,0,(4u<<16)|OpConstant,t_uint,c1,1,(4u<<16)|OpConstant,t_uint,c5,5,
        (4u<<16)|OpConstant,t_uint,c31,31,(4u<<16)|OpVariable,p_st,var,SCUniform};
    out.insert(out.end(),std::begin(glob),std::end(glob));
    out.insert(out.end(),fn.begin(),fn.end());
    return int(s.accesses);
}
