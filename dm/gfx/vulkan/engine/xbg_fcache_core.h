// [ETERNAL fcache] Engine-independent core of the frame-to-frame translation cache (DM_GFX_FCACHE, xbg_game.cpp namespace fcache):
//  - Digest: a path-independent 128-bit digest of a POD region (the engine's NVN State), kept incrementally. The region is a row of
//    8-byte words; the digest is the XOR over tracked words i of H(i, word_i) in two independent lanes. Writers mark the bytes they wrote
//    (mark, 64-byte block granularity); flush() compares each word of a dirty block with its shadow copy and swaps the old term for the
//    new one, so a mark wider than the write costs a compare, never a wrong digest. A write nobody marked is what audit() finds (full
//    shadow compare, fixed and counted). Equal states give equal digests whatever command history led to them (unlike a hash chain
//    over the command stream, which one extra bind early in a submit would break for the rest of it).
//  - Tokens: liveness of objects referenced across frames (a slab of uids; an object releases its slot when it dies, a uid is never
//    reused, so a stale reference can be told from a live one without touching the object).
//  - Table: 2-way set-associative plan table keyed by the 128-bit key plus an epoch (bumping the epoch invalidates every plan at once).
// Host test: tests/fcache_core_test.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace fcc {

inline uint64_t h1(uint64_t i,uint64_t w){uint64_t x=(w^(i*0x9E3779B97F4A7C15ull))*0xD6E8FEB86659FD93ull;x^=x>>32;x*=0xD6E8FEB86659FD93ull;return x^(x>>29);}
inline uint64_t h2(uint64_t i,uint64_t w){uint64_t x=(w+(i+1)*0xC2B2AE3D27D4EB4Full)*0x94D049BB133111EBull;x^=x>>31;x*=0xBF58476D1CE4E5B9ull;return x^(x>>30);}

struct Digest{
    const uint8_t *base=nullptr;size_t bytes=0,nw=0,nblk=0;
    std::vector<uint8_t> kind;       // per word: class bits (0 = never tracked); a word is tracked when kind & track
    std::vector<uint64_t> shadow;    // the word values the digest holds
    std::vector<uint64_t> dirty;     // one bit per 64-byte block
    uint64_t a=0,b=0;uint8_t track=0xff;bool all=true;
    uint64_t marks=0,flushed_words=0,changed_words=0,full_rebuilds=0;
    void init(const void *region,size_t n){base=static_cast<const uint8_t*>(region);bytes=n;nw=(n+7)/8;nblk=(nw+7)/8;kind.assign(nw,1);shadow.assign(nw,0);dirty.assign((nblk+63)/64,0);all=true;}
    // class of the words fully inside [off, off+len) (words a range only partly covers keep their class)
    void set_kind(size_t off,size_t len,uint8_t k){size_t w0=(off+7)/8,w1=(off+len)/8;for(size_t w=w0;w<w1 && w<nw;w++)kind[w]=k;}
    void set_track(uint8_t t){if(t!=track){track=t;all=true;}}
    inline uint64_t word(size_t i)const{uint64_t w=0;const size_t at=i*8;if(at+8<=bytes)memcpy(&w,base+at,8);else memcpy(&w,base+at,bytes-at);return w;}
    inline bool tracked(size_t i)const{return (kind[i]&track)!=0;}
    inline void mark(const void *p,size_t n){if(all || !n)return;const uint8_t *q=static_cast<const uint8_t*>(p);if(q<base || q>=base+bytes)return;++marks;
        size_t o0=size_t(q-base),o1=o0+n;if(o1>bytes)o1=bytes;for(size_t k=o0/64;k<=(o1-1)/64;k++)dirty[k>>6]|=1ull<<(k&63);}
    inline void mark_all(){all=true;}
    void rebuild(){a=b=0;for(size_t i=0;i<nw;i++){const uint64_t w=word(i);shadow[i]=w;if(tracked(i)){a^=h1(i,w);b^=h2(i,w);}}for(auto &d:dirty)d=0;all=false;++full_rebuilds;}
    inline void update(size_t i){const uint64_t w=word(i);++flushed_words;if(w==shadow[i])return;++changed_words;if(tracked(i)){a^=h1(i,shadow[i])^h1(i,w);b^=h2(i,shadow[i])^h2(i,w);}shadow[i]=w;}
    void flush(){if(all){rebuild();return;}
        for(size_t q=0;q<dirty.size();q++){uint64_t m=dirty[q];if(!m)continue;dirty[q]=0;
            for(;m;m&=m-1){const size_t k=q*64+size_t(__builtin_ctzll(m));const size_t w1=(k*8+8<nw)?k*8+8:nw;for(size_t i=k*8;i<w1;i++)update(i);}}}
    // Words that differ from the shadow without a mark (flush first). Returns their count; first (if not null) gets the first word index.
    // fix: take them into the digest (the caller invalidates whatever was keyed on the stale digest).
    size_t audit(bool fix,size_t *first=nullptr){size_t bad=0;
        for(size_t i=0;i<nw;i++){const uint64_t w=word(i);if(w==shadow[i])continue;if(!tracked(i)){shadow[i]=w;continue;}if(!bad && first)*first=i;++bad;if(fix){a^=h1(i,shadow[i])^h1(i,w);b^=h2(i,shadow[i])^h2(i,w);shadow[i]=w;}}
        return bad;}
};

struct Tokens{
    std::vector<uint64_t> uid;std::vector<uint32_t> free_;uint64_t next=1;uint64_t live=0;
    uint32_t acquire(uint64_t &u){uint32_t i;if(!free_.empty()){i=free_.back();free_.pop_back();}else{uid.push_back(0);i=uint32_t(uid.size());}u=next++;uid[i-1]=u;++live;return i;}   // index + 1 (0 = none)
    void release(uint32_t i){if(!i || i>uid.size() || !uid[i-1])return;uid[i-1]=0;free_.push_back(i);--live;}
    bool alive(uint32_t i,uint64_t u)const{return i && i<=uid.size() && u && uid[i-1]==u;}
};

// P: a plan type with members ka, kb, ep (epoch), used (stamp) and reset() (clears everything but the key).
template<class P> struct Table{
    std::vector<P> v;size_t mask=0;uint64_t evictions=0,inserts=0;
    void init(size_t n_pow2){v.clear();v.resize(n_pow2);mask=n_pow2-1;}
    bool ready()const{return !v.empty();}
    P *find(uint64_t ka,uint64_t kb,uint64_t ep){if(v.empty())return nullptr;const size_t i=size_t(ka)&mask;
        P *p=&v[i];if(p->ep==ep && p->ka==ka && p->kb==kb)return p;p=&v[i^1];if(p->ep==ep && p->ka==ka && p->kb==kb)return p;return nullptr;}
    P &insert(uint64_t ka,uint64_t kb,uint64_t ep,uint64_t now){const size_t i=size_t(ka)&mask;P *x=&v[i],*y=&v[i^1],*t;
        if(x->ep!=ep)t=x;else if(y->ep!=ep)t=y;else{t=x->used<=y->used?x:y;++evictions;}
        t->reset();t->ka=ka;t->kb=kb;t->ep=ep;t->used=now;++inserts;return *t;}
};

} // namespace fcc
