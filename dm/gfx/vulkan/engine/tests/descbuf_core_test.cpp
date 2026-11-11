// [ETERNAL descbuf] Host test of xbg_descbuf_core.h (NVN_NATIVE_DRIVER_PLAN S4, DM_GFX_DESC_BUF):
//  - Ring: random block sizes over many simulated slot lifetimes; every block is aligned, lies inside its chunk, never overlaps a live block of the same
//    slot lifetime, gen moves exactly when the chunk changes (or after a reset that leaves a non-zero chunk), reset() returns to chunk 0 offset 0;
//  - SlotLayout: random layouts (binding offsets as a driver packs them, Turnip-like sizes 64 / 128 / 192) and payloads; build() accepts every
//    valid payload with the exact offsets, refuses missing bindings, elements past the block and overlaps, and covered_bytes is the union size;
//  - changed(): the indices whose stride bytes differ.
//  - plan() / BindState (descfix DB2): random command buffers (pool / non-pool tuples, classic binds in between, ring chunk switches, the heap made late,
//    skipped identical draws) against a model of what the driver holds (two buffer bindings, the set offsets, offsets dropped by a buffer bind / a classic
//    bind / an incompatible layout): with fix every draw's set 0 is its block and every pool draw's set 1 is heap + region; without it (the rule of
//    0ec8974) the pool draws that follow a buffer bind made by a non-pool draw read set 1 from the ring chunk, exactly the draws old_wrong counts.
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
    // plan(): the driver's view
    uint64_t pd_draws=0,pd_pool=0,pd_bad_old=0,pd_bad_fix=0,pd_oldwrong_old=0,pd_oldwrong_fix=0,pd_rebinds_old=0,pd_rebinds_fix=0;
    {const uint64_t HEAP=0x4096442000ull,CH0=0x406d7f4000ull,CHS=0x4000000ull;
     struct Drv{uint64_t buf[2]={0,0};uint64_t set[2]={0,0};bool valid[2]={false,false};int l1=-1;};
     for(int fix=0;fix<2;fix++){std::mt19937_64 r2(777);   // the same sequences for both rules
        for(int cb=0;cb<20000;cb++){
            Drv d;BindState st;int push_l=-1;uint64_t prev_off=0,prev_hoff=0;uint32_t chunk=0;uint64_t off=0;bool heap_ready=(r2()%8)!=0;
            const int nl=2+int(r2()%6);bool lpool[8];for(int i=0;i<nl;i++)lpool[i]=(r2()%10)<3;   // ~30% pool tuples (the level: 1418-1910 of 4778-6000 draws)
            const int n=1+int(r2()%40);
            for(int i=0;i<n;i++){
                if(r2()%23==0){d.valid[0]=d.valid[1]=false;push_l=-1;}   // a classic vkCmdBindDescriptorSets (helper draw): the bind cache forgets push_l
                const int L=int(r2()%nl);const bool pool=lpool[L];if(pool)heap_ready=true;   // heap_ensure before a pool draw
                const uint64_t hoff=0;
                if(push_l==L && st.bound && prev_hoff==hoff && r2()%5==0){   // identical payload: nothing recorded
                    ++pd_draws;if(pool){++pd_pool;if(!st.old_heap)++(fix?pd_oldwrong_fix:pd_oldwrong_old);}
                    const bool ok=d.valid[0] && d.set[0]==CH0+chunk*CHS+prev_off && (!pool || (d.valid[1] && d.set[1]==HEAP+hoff));if(!ok)++(fix?pd_bad_fix:pd_bad_old);continue;}
                if(r2()%37==0)++chunk;off+=64*(1+r2()%30);
                const BindPlan p=plan(st,pool,heap_ready,chunk,push_l>=0,push_l==L,prev_hoff==hoff,fix!=0);
                if(p.old_wrong)++(fix?pd_oldwrong_fix:pd_oldwrong_old);
                if(p.rebind){d.buf[0]=CH0+chunk*CHS;d.buf[1]=p.heap?HEAP:d.buf[0];d.valid[0]=d.valid[1]=false;++(fix?pd_rebinds_fix:pd_rebinds_old);}
                d.set[0]=d.buf[0]+off;d.valid[0]=true;
                if(p.both){d.set[1]=d.buf[1]+hoff;d.valid[1]=true;d.l1=L;}else if(d.l1!=L)d.valid[1]=false;   // another layout's set 0 alone: set 1 no longer usable
                push_l=L;prev_off=off;prev_hoff=hoff;++pd_draws;if(pool)++pd_pool;
                const bool ok=d.valid[0] && d.set[0]==CH0+chunk*CHS+off && (!pool || (d.valid[1] && d.set[1]==HEAP+hoff));if(!ok)++(fix?pd_bad_fix:pd_bad_old);
                if(fix)assert(ok);
                if(!fix && pool)assert(ok==!p.old_wrong);}}}   // the old rule's wrong draws are exactly the ones old_wrong counts
     assert(pd_bad_fix==0);assert(pd_bad_old>0);assert(pd_bad_old==pd_oldwrong_old);assert(pd_oldwrong_fix==pd_oldwrong_old);}
    printf("descbuf_core_test: bind plan: %llu draws (%llu pool; each sequence once per rule): rule of 0ec8974 %llu pool draws with set 1 on the ring chunk (old_wrong %llu, %llu buffer binds); fixed rule %llu wrong (old_wrong still counts %llu, %llu buffer binds)\n",(unsigned long long)pd_draws,(unsigned long long)pd_pool,(unsigned long long)pd_bad_old,(unsigned long long)pd_oldwrong_old,(unsigned long long)pd_rebinds_old,(unsigned long long)pd_bad_fix,(unsigned long long)pd_oldwrong_fix,(unsigned long long)pd_rebinds_fix);
    printf("descbuf_core_test: OK (%llu blocks, %llu chunk switches, %llu resets, %llu layouts, %llu refused payloads)\n",(unsigned long long)blocks,(unsigned long long)switches,(unsigned long long)resets,(unsigned long long)layouts,(unsigned long long)refused);
    return 0;
}
