// [ETERNAL fcache] Host test of xbg_fcache_core.h: the incremental digest equals a from-scratch digest under random marked writes, is
// path independent (same state, different write history -> same digest), ignores untracked classes, catches unmarked writes in audit();
// tokens tell a released / reused slot from a live reference; the 2-way table finds, replaces and invalidates by epoch.
// Build: clang++ -std=c++17 -O1 -UNDEBUG -o fcache_core_test fcache_core_test.cpp && ./fcache_core_test
#include "../xbg_fcache_core.h"
#include <cassert>
#include <cstdio>
#include <random>

struct S{uint64_t a[40];uint32_t odd[7];uint64_t excl[5];uint8_t tail[13];};   // tail: a partial last word

static void full(const fcc::Digest &d,uint64_t &a,uint64_t &b){a=b=0;for(size_t i=0;i<d.nw;i++)if(d.tracked(i)){const uint64_t w=d.word(i);a^=fcc::h1(i,w);b^=fcc::h2(i,w);}}

struct P{uint64_t ka=0,kb=0,ep=0,used=0;int payload=0;void reset(){payload=0;}};

int main(){
    std::mt19937_64 rng(1234);
    // 1. random marked writes: incremental == full
    {S s{};fcc::Digest d;d.init(&s,sizeof s);d.set_kind(offsetof(S,excl),sizeof s.excl,0);d.flush();
        for(int it=0;it<20000;it++){const size_t off=rng()%sizeof s,n=1+rng()%std::min<size_t>(24,sizeof s-off);uint8_t *p=reinterpret_cast<uint8_t*>(&s)+off;
            for(size_t k=0;k<n;k++)p[k]=uint8_t(rng()%3);   // few values: many writes do not change the word
            d.mark(p,n);if(rng()%4==0){d.flush();uint64_t a,b;full(d,a,b);assert(a==d.a && b==d.b);}}
        d.flush();uint64_t a,b;full(d,a,b);assert(a==d.a && b==d.b);assert(d.audit(false)==0);}
    // 2. path independence: two histories to one state
    {S s1{},s2{};fcc::Digest d1,d2;d1.init(&s1,sizeof s1);d2.init(&s2,sizeof s2);d1.flush();d2.flush();
        for(int i=0;i<40;i++){s1.a[i]=uint64_t(i)*7;d1.mark(&s1.a[i],8);}d1.flush();
        for(int i=39;i>=0;i--){s2.a[i]=999;d2.mark(&s2.a[i],8);d2.flush();s2.a[i]=uint64_t(i)*7;d2.mark(&s2.a[i],8);}d2.flush();
        assert(d1.a==d2.a && d1.b==d2.b);
        s2.a[3]^=1;d2.mark(&s2.a[3],8);d2.flush();assert(d1.a!=d2.a && d1.b!=d2.b);}
    // 3. untracked class and track mask: excluded words never change the digest
    {S s{};fcc::Digest d;d.init(&s,sizeof s);d.set_kind(offsetof(S,excl),sizeof s.excl,0);d.set_kind(offsetof(S,a)+8,8,2);d.flush();const uint64_t a0=d.a;
        s.excl[2]=55;d.mark(&s.excl[2],8);d.flush();assert(d.a==a0);
        s.a[1]=77;d.mark(&s.a[1],8);d.flush();assert(d.a!=a0);
        d.set_track(1);d.flush();const uint64_t a1=d.a;s.a[1]=78;d.mark(&s.a[1],8);d.flush();assert(d.a==a1);   // class 2 out of the digest now: its word no longer counts
        d.set_track(0xff);d.flush();assert(d.a!=a1);s.a[1]=0;d.mark(&s.a[1],8);d.flush();assert(d.a==a0);}
    // 4. audit catches an unmarked write; fix brings the digest to the full value
    {S s{};fcc::Digest d;d.init(&s,sizeof s);d.flush();s.a[10]=5;s.tail[12]=1;d.flush();size_t first=0;
        assert(d.audit(false,&first)==2 && first==10);assert(d.audit(true)==2);uint64_t a,b;full(d,a,b);assert(a==d.a && b==d.b);assert(d.audit(false)==0);}
    // 5. mark outside the region / zero length is ignored
    {S s{};fcc::Digest d;d.init(&s,sizeof s);d.flush();uint64_t x=0;d.mark(&x,8);d.mark(&s,0);d.flush();assert(d.audit(false)==0);}
    // 6. tokens
    {fcc::Tokens t;uint64_t u1,u2,u3;const uint32_t i1=t.acquire(u1),i2=t.acquire(u2);assert(t.alive(i1,u1) && t.alive(i2,u2));
        t.release(i1);assert(!t.alive(i1,u1));const uint32_t i3=t.acquire(u3);assert(i3==i1 && t.alive(i3,u3) && !t.alive(i1,u1));   // slot reused, old uid dead
        t.release(i3);t.release(i3);assert(t.live==1);assert(!t.alive(0,0));}
    // 7. table
    {fcc::Table<P> tb;tb.init(8);P &a=tb.insert(10,1,1,1);a.payload=1;assert(tb.find(10,1,1)==&a);assert(!tb.find(10,2,1));assert(!tb.find(10,1,2));
        P &b=tb.insert(11,2,1,2);b.payload=2;assert(tb.find(10,1,1) && tb.find(11,2,1));   // 10 and 11 share a set (i ^ 1)
        P &c=tb.insert(10,3,1,3);assert(&c==&a && tb.evictions==1);assert(!tb.find(10,1,1) && tb.find(11,2,1));   // LRU victim: the older one (used 1)
        P &e=tb.insert(10,4,2,4);(void)e;assert(tb.find(10,4,2) && !tb.find(11,2,2));}   // a new epoch: lookups with it never see the older entries, which are free slots
    puts("fcache_core_test: ok");return 0;
}
