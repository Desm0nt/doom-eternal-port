// [ETERNAL p3] Offline check of xbg_spirv_pool_feedback (DM_GFX_BINDLESS_FEEDBACK) over a whole shader pack: each .xgs bundle gets the pool-array
// decorations bindless::rewrite gives it (set 1, binding 0 = 2D / 1 = 3D / 2 = samplers, same classification), then the pass; the instrumented
// modules and their uninstrumented counterparts are written to <out dir> for spirv-val, and <out dir>/report.tsv lists every module
// (key, stage, result, accesses, deduped, refusal). 2026-11-04 on work/shaders-precise/pack65k: 1108 instrumented (11230 accesses: 1028 FS,
// 60 VS, 20 CS), 103 refused (fragment shaders that discard), every module valid (spirv-val --target-env vulkan1.1).
// Build (host): clang++ -std=c++17 -O2 -I.. poolfb_pack_test.cpp ../xbg_spirv_poolfb.cpp -o poolfb_pack_test
// Run: ls <pack>/*.xgs > list.txt; poolfb_pack_test list.txt out; for f in out/*.fb.spv; do spirv-val --target-env vulkan1.1 $f; done
#include "../xbg_spirv_poolfb.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>
struct H{uint32_t magic,version,stage,nb,ni,c1,sp,res;};struct B{uint32_t binding,type,count,bytes,source,slot,sampler_slot,flags;};
static int classify(const B &b){if(!b.count||b.count>65536)return -1;
    if(b.source==12 && b.type==2){if(!(b.flags&(1u<<31)))return -1;unsigned dim=(b.flags>>8)&7,sc=(b.flags>>16)&3;if((b.flags&(1u<<12))||(b.flags&(1u<<13))||sc)return -1;return dim==1?0:dim==2?1:-1;}
    if(b.source==13 && b.type==0)return 2;return -1;}
static bool rewrite(const std::vector<B> &bs,std::vector<uint32_t> &w){std::map<uint32_t,int> want;
    for(auto &b:bs){if(b.source<12||b.source>14)continue;int g=classify(b);if(g<0)return false;want[b.binding]=g;}
    if(want.empty())return true;std::map<uint32_t,int> target;
    for(size_t i=5;i<w.size();){uint32_t c=w[i]>>16,op=w[i]&0xffff;if(op==54)break;if(op==71&&c>=4&&w[i+2]==33){auto f=want.find(w[i+3]);if(f!=want.end())target[w[i+1]]=f->second;}i+=c;}
    for(size_t i=5;i<w.size();){uint32_t c=w[i]>>16,op=w[i]&0xffff;if(op==54)break;if(op==71&&c>=4){auto f=target.find(w[i+1]);if(f!=target.end()){if(w[i+2]==34)w[i+3]=1;else if(w[i+2]==33)w[i+3]=uint32_t(f->second);}}i+=c;}
    return true;}
int main(int argc,char**argv){if(argc<3){fprintf(stderr,"usage: %s <list of .xgs paths> <out dir>\n",argv[0]);return 2;}const char *list=argv[1],*outdir=argv[2];FILE *l=fopen(list,"r");char path[1024];std::map<std::string,int> why;int ok=0,zero=0,ref=0,skipped=0;unsigned long long acc=0,dd=0;
    FILE *rep=fopen((std::string(outdir)+"/report.tsv").c_str(),"w");
    while(fgets(path,sizeof path,l)){path[strcspn(path,"\r\n")]=0;FILE *f=fopen(path,"rb");if(!f)continue;std::vector<unsigned char> b;fseek(f,0,2);b.resize(ftell(f));rewind(f);fread(b.data(),1,b.size(),f);fclose(f);
        H h;memcpy(&h,b.data(),32);if(h.magic!=0x31534758)continue;std::vector<B> bs(h.nb);memcpy(bs.data(),b.data()+32,h.nb*32);size_t off=32+h.nb*32+h.ni*4+h.c1;
        std::vector<uint32_t> w(h.sp/4);memcpy(w.data(),b.data()+off,h.sp);
        const char *base=strrchr(path,92);if(!base)base=strrchr(path,'/');base=base?base+1:path;std::string key(base);key=key.substr(0,key.find('.'));
        if(!rewrite(bs,w)){++skipped;continue;}
        std::vector<uint32_t> o;XbgPoolFbStats s;int r=xbg_spirv_pool_feedback(w.data(),w.size(),h.stage,1,3,3,true,o,&s);
        fprintf(rep,"%s\t%u\t%d\t%u\t%u\t%s\n",key.c_str(),h.stage,r,s.accesses,s.deduped,s.why?s.why:"");
        if(r==0){++zero;continue;}if(r<0){++ref;why[s.why]++;continue;}
        ++ok;acc+=s.accesses;dd+=s.deduped;
        std::string p0=std::string(outdir)+"/"+key+".base.spv",p1=std::string(outdir)+"/"+key+".fb.spv";
        FILE *g=fopen(p0.c_str(),"wb");fwrite(w.data(),4,w.size(),g);fclose(g);g=fopen(p1.c_str(),"wb");fwrite(o.data(),4,o.size(),g);fclose(g);}
    fclose(rep);printf("instrumented %d (accesses %llu, deduped %llu) none %d refused %d skipped(rewrite) %d\n",ok,acc,dd,zero,ref,skipped);for(auto &e:why)printf("  refused %s: %d\n",e.first.c_str(),e.second);}
