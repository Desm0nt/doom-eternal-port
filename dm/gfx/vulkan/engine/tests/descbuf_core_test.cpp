// [ETERNAL descbuf] Host test of xbg_descbuf_core.h (NVN_NATIVE_DRIVER_PLAN S4, DM_GFX_DESC_BUF):
//  - Ring: random block sizes over many simulated slot lifetimes; every block is aligned, lies inside its chunk, never overlaps a live block of the same
//    slot lifetime, gen moves exactly when the chunk changes (or after a reset that leaves a non-zero chunk), reset() returns to chunk 0 offset 0;
//  - SlotLayout: random layouts (binding offsets as a driver packs them, Turnip-like sizes 64 / 128 / 192) and payloads; build() accepts every
//    valid payload with the exact offsets, refuses missing bindings, elements past the block and overlaps, and covered_bytes is the union size;
//  - changed(): the indices whose stride bytes differ.
// Build (any host C++17 compiler):
//   clang++ -std=c++17 -O1 -UNDEBUG -o descbuf_core_test descbuf_core_test.cpp && ./descbuf_core_test
#include "../xbg_descbuf_core.h"
#include <cassert>
#include <cstdio>
#include <random>
#include <map>
using namespace dbc;
int main(){
    std::mt19937_64 rng(12345);uint64_t blocks=0,switches=0,resets=0,layouts=0,refused=0;
    // Ring
    for(int run=0;run<200;run++){
        Ring r;const uint32_t align=64u<<(rng()%3),chunk=(1u<<(12+rng()%6));r.init(chunk,align);
        for(int life=0;life<20;life++){
            std::vector<std::pair<uint64_t,uint64_t>> live;uint32_t last_chunk=0;uint64_t g0=r.gen;bool first=true;
            const int n=int(rng()%400);
            for(int i=0;i<n;i++){
                const uint32_t want=uint32_t(1+rng()%(chunk/3+1));const uint64_t gb=r.gen;Ring::At a=r.alloc(want);
                if(want>chunk){assert(a.chunk==UINT32_MAX);continue;}
                assert(a.chunk!=UINT32_MAX);assert(a.off%align==0);assert(a.off+want<=chunk);assert(a.chunk<r.chunks);
                if(!first)assert(a.fresh==(a.chunk!=last_chunk));
                if(a.fresh){assert(r.gen==gb+1);++switches;}else assert(r.gen==gb);
                const uint64_t lo=uint64_t(a.chunk)*chunk+a.off,hi=lo+want;for(auto &x:live)assert(hi<=x.first || lo>=x.second);live.push_back({lo,hi});
                last_chunk=a.chunk;first=false;++blocks;}
            (void)g0;const uint32_t was=r.cur;const uint64_t gb=r.gen;r.reset();++resets;assert(r.cur==0 && r.head==0);assert(r.gen==gb+(was!=0?1:0));
            Ring::At a=r.alloc(1);assert(a.chunk==0 && a.off==0 && !a.fresh);r.reset();}
        Ring::At big=r.alloc(chunk+1);assert(big.chunk==UINT32_MAX);}
    // SlotLayout
    const uint32_t sizes[4]={64,64,128,192};   // types 0..3: ubo, image, combined, ssbo (Turnip A750: storage buffer 192)
    for(int run=0;run<5000;run++){
        const uint32_t nb=1+uint32_t(rng()%12);std::map<uint32_t,std::pair<uint32_t,uint32_t>> lay;   // binding -> (type, count)
        uint32_t at=0;std::map<uint32_t,uint32_t> boff;
        for(uint32_t b=0;b<nb;b++){const uint32_t bind=b*6+uint32_t(rng()%6),t=uint32_t(rng()%4),c=1+uint32_t(rng()%3);if(lay.count(bind))continue;lay[bind]={t,c};}
        for(auto &x:lay){boff[x.first]=at;at+=sizes[x.second.first]*x.second.second;}
        const uint32_t size=at;std::vector<Entry> e;
        for(auto &x:lay)for(uint32_t k=0;k<x.second.second;k++)if(rng()%4)e.push_back({x.first,k,x.second.first});
        std::shuffle(e.begin(),e.end(),rng);
        auto bo=[&](uint32_t b){auto f=boff.find(b);return f==boff.end()?UINT32_MAX:f->second;};auto ds=[&](uint32_t t){return t<4?sizes[t]:0u;};
        SlotLayout s;const bool ok=s.build(size,e.data(),e.size(),bo,ds);assert(ok);++layouts;uint32_t cov=0;
        for(size_t i=0;i<e.size();i++){assert(s.off[i]==boff[e[i].binding]+e[i].element*sizes[e[i].type]);assert(s.bytes[i]==sizes[e[i].type]);cov+=sizes[e[i].type];}
        assert(s.covered_bytes==cov);assert(cov<=size);
        if(!e.empty()){
            std::vector<Entry> bad=e;bad[0].binding=999;SlotLayout s2;assert(!s2.build(size,bad.data(),bad.size(),bo,ds));++refused;
            bad=e;bad[0].element=lay[bad[0].binding].second+50;SlotLayout s3;assert(!s3.build(size,bad.data(),bad.size(),bo,ds));++refused;
            bad=e;bad.push_back(e[0]);SlotLayout s4;assert(!s4.build(size,bad.data(),bad.size(),bo,ds));++refused;}
    }
    // changed
    for(int run=0;run<2000;run++){const size_t n=1+rng()%32,stride=8+8*(rng()%4);std::vector<uint8_t> a(n*stride),b;for(auto &x:a)x=uint8_t(rng());b=a;std::vector<uint32_t> want;
        for(size_t i=0;i<n;i++)if(rng()%3==0){b[i*stride+rng()%stride]^=uint8_t(1+rng()%255);want.push_back(uint32_t(i));}
        std::vector<uint32_t> got(n);const size_t k=changed(a.data(),b.data(),n,stride,got.data());got.resize(k);assert(got==want);}
    printf("descbuf_core_test: OK (%llu blocks, %llu chunk switches, %llu resets, %llu layouts, %llu refused payloads)\n",(unsigned long long)blocks,(unsigned long long)switches,(unsigned long long)resets,(unsigned long long)layouts,(unsigned long long)refused);
    return 0;
}
