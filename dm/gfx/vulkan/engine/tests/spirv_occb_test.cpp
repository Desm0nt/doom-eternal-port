// [ETERNAL occbatch] Host check of the batched-proxy SPIR-V (xbg_spirv_occb.cpp): no Vulkan, no game.
//   spirv_occb_test OUT_DIR VS.spv[:set:binding[:set:binding...]] ... [--fs FS.spv ...]
// Each vertex shader is rewritten with its listed uniform blocks redirected (rows 4 each, in order), occ set 1 binding 0, and written
// to OUT_DIR/<name>.occb.spv; each --fs module is checked with xbg_spirv_occb_fs_replaceable; the two counting fragment shaders are
// written as OUT_DIR/occb_fs_plain.spv / occb_fs_sg.spv (location 3, set 1, binding 1). Run spirv-val on the outputs
// (--target-env vulkan1.1). Exit status 1 when a rewrite or a module that should pass is refused.
#include "../xbg_spirv_occb.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

static std::vector<uint32_t> load(const std::string &p){std::ifstream f(p,std::ios::binary);std::vector<char> b((std::istreambuf_iterator<char>(f)),{});std::vector<uint32_t> w(b.size()/4);if(!w.empty())memcpy(w.data(),b.data(),w.size()*4);return w;}
static void save(const std::string &p,const std::vector<uint32_t> &w){std::ofstream f(p,std::ios::binary);f.write(reinterpret_cast<const char*>(w.data()),std::streamsize(w.size()*4));}
int main(int argc,char **argv){
    if(argc<3){std::cerr<<"usage: spirv_occb_test OUT_DIR VS.spv[:set:binding...] ... [--fs FS.spv ...]\n";return 2;}
    const std::string out=argv[1];int bad=0;bool fs=false;
    for(int a=2;a<argc;a++){std::string arg=argv[a];if(arg=="--fs"){fs=true;continue;}
        if(fs){const auto w=load(arg);const char *why=nullptr;const bool ok=xbg_spirv_occb_fs_replaceable(w.data(),w.size(),&why);std::cout<<"fs "<<arg<<": "<<(ok?"replaceable":"kept")<<(why?std::string(" (")+why+")":"")<<"\n";continue;}
        std::vector<XbgOccbRedirect> r;std::string path=arg;size_t c=arg.find(".spv:");
        if(c!=std::string::npos){path=arg.substr(0,c+4);std::string rest=arg.substr(c+5);uint32_t row=0;
            while(!rest.empty()){uint32_t set=0,bind=0;if(sscanf(rest.c_str(),"%u:%u",&set,&bind)!=2)break;r.push_back({set,bind,row});row+=4;size_t k=rest.find(':');k=rest.find(':',k+1);rest=k==std::string::npos?"":rest.substr(k+1);}}
        const auto w=load(path);std::vector<uint32_t> o;XbgOccbVsInfo info;const uint32_t rows=uint32_t(r.size()*4);
        if(!xbg_spirv_occb_vs(w.data(),w.size(),r.data(),r.size(),rows?rows:1,1,0,o,&info)){std::cout<<"vs "<<path<<": REFUSED ("<<(info.why?info.why:"?")<<")\n";++bad;continue;}
        std::string name=path.substr(path.find_last_of("/\\")+1);name=name.substr(0,name.size()-4);save(out+"/"+name+".occb.spv",o);
        std::cout<<"vs "<<path<<": "<<info.chains<<" chains redirected, slot location "<<info.location<<", words "<<w.size()<<" -> "<<o.size()<<"\n";}
    for(int sg=0;sg<2;sg++){std::vector<uint32_t> f;if(!xbg_spirv_occb_fs(3,1,1,sg!=0,f)){std::cout<<"counting fs "<<sg<<": patch FAILED\n";++bad;continue;}save(out+(sg?"/occb_fs_sg.spv":"/occb_fs_plain.spv"),f);}
    return bad?1:0;
}
