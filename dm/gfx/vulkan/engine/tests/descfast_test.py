"""[P5] DM_GFX_DESC_FAST: execute the production helpers in a CPU model.

Run with --compiler <NDK clang++.exe> [--node node]. WASM is only a portable CPU runner; no Vulkan objects are created.
 1. VFRONT: descfast::vfront_find / vfront_put / suf_hash (cut from xbg_game.cpp) over random puts, lookups and erase-generation
    bumps never return a variant that was erased or that belongs to another buffer signature, and do return fronted ones.
 2. VCLONE: the payload signature descriptors_build captures (its loop, cut from the source) equals descfast::sig_hash over the
    template signature words the build stores in LayoutEntry::tmpl_sig (same word formula), and differs when the order differs.
 3. LOGCACHE: ubo_storage's de-duplication lines (cut from the source) give the same first_seen / capped_new answers with the
    cache on as with it off, over random calls with shared key strings (distinct pointers with equal contents included).
"""
import argparse
import pathlib
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from texture_cache_regression import balanced


def cut_function(source, signature):
    start = source.index(signature)
    return balanced(source, start)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', required=True)
    parser.add_argument('--node', default='node')
    args = parser.parse_args()
    source = (pathlib.Path(__file__).resolve().parent.parent / 'xbg_game.cpp').read_text(encoding='utf-8')

    ns = source[source.index('namespace descfast{\nint mode=-1'):]
    suf_hash = re.search(r'inline uint64_t suf_hash\(.*?\n', ns).group(0)
    vfind = cut_function(ns, 'DescMemo *vfront_find(')
    vput = cut_function(ns, 'void vfront_put(')
    sig_hash = re.search(r'inline uint64_t sig_hash\(.*?\n', ns).group(0)
    cap0 = source.index('        auto &pl=descfast::payload;')
    capture = source[cap0:source.index('descfast::pay_ok=true;}', cap0)]
    assert 'sig2.push_back((uint64_t(w.dstBinding)<<40)|(uint64_t(w.dstArrayElement)<<8)|uint64_t(w.descriptorType));' in source, 'template signature words changed'
    lc0 = source.index('    struct LcSlot{')
    logcache = source[lc0:source.index('    if(first_seen || capped_new){', lc0)]
    old_line = ('const bool first_seen=seen.size()<log_cap && seen.insert({key,b.binding}).second,capped_new=!first_seen && r.size && r.size==cap && '
                '!strcmp(how,"pool-rest") && seen_capped.size()<512 && seen_capped.insert({key,b.binding,r.size}).second;')

    for part in (suf_hash, vfind, vput, sig_hash, capture, logcache):
        assert 'std::set' not in part
    vec = 'const Vec &'
    helpers = '\n'.join(x.replace('const std::vector<uint64_t> &', vec) for x in (suf_hash, vfind, vput, sig_hash))
    capture = capture.replace('auto &pl=descfast::payload;pl.resize(writes.size());', 'auto &pl=payload;pl.n=writes.n;')

    prog = r'''
typedef unsigned long long uint64_t;typedef unsigned uint32_t;typedef unsigned short uint16_t;typedef unsigned char uint8_t;typedef unsigned long size_t;typedef unsigned long uintptr_t;
struct Vec{uint64_t d[64];size_t n=0;size_t size()const{return n;}const uint64_t *begin()const{return d;}const uint64_t *end()const{return d+n;}};
struct DescMemo{struct VF{DescMemo *v=nullptr;uint64_t egen=0,h=0;};VF vf[2];uint8_t vf_next=0;int id=0;};
unsigned slot_index=0;const unsigned slot_max=3;
namespace descfast{uint64_t memo_erase_gen[slot_max]={1,1,1};
''' + helpers + r'''
}
// --- capture model types
struct BI{uint64_t buffer,offset,range;};struct II{uint64_t sampler,view;uint32_t layout;};
union DescEntry{II image;BI buffer;uint64_t view;};
struct W{uint32_t dstBinding,dstArrayElement,descriptorType;const BI *pBufferInfo;const II *pImageInfo;const uint64_t *pTexelBufferView;};
typedef W VkWriteDescriptorSet;
struct Writes{W w[32];size_t n=0;size_t size()const{return n;}const W &operator[](size_t i)const{return w[i];}};
struct Pay{DescEntry e[32];size_t n=0;DescEntry &operator[](size_t i){return e[i];}};
namespace cap{uint64_t psig=0;bool pay_ok=false;}
uint64_t capture(const Writes &writes){Pay payload;
#define descfast cap
''' + capture + r'''
cap::pay_ok=true;
#undef descfast
  return cap::psig;}
// --- log cache model: a content-compared set like std::set<pair<string,uint32_t>>
int scmp(const char *a,const char *b){while(*a && *a==*b){a++;b++;}return int((unsigned char)*a)-int((unsigned char)*b);}
int strcmp(const char *a,const char *b){return scmp(a,b);}
struct Ins{bool second;};
struct Pair{const char *k;uint32_t b;uint64_t sz;};
struct CSet{Pair e[4096];size_t n=0;size_t cap_;size_t size()const{return n;}
  Ins ins(const char *k,uint32_t b,uint64_t sz){for(size_t i=0;i<n;i++)if(e[i].b==b && e[i].sz==sz && !scmp(e[i].k,k))return {false};if(n<4096){e[n++]={k,b,sz};}return {true};}};
struct Seen2:CSet{template<class P> Ins insert(const P &p){return ins(p.k,p.b,0);}};
struct Seen3:CSet{template<class P> Ins insert(const P &p){return ins(p.k,p.b,p.sz);}};
struct KB{const char *k;uint32_t b;KB(const char *k_,uint32_t b_):k(k_),b(b_){}};
struct KBS{const char *k;uint32_t b;uint64_t sz;KBS(const char *k_,uint32_t b_,uint64_t s_):k(k_),b(b_),sz(s_){}};
struct Seen2b:Seen2{Ins insert(const KB &p){return ins(p.k,p.b,0);}};
struct Seen3b:Seen3{Ins insert(const KBS &p){return ins(p.k,p.b,p.sz);}};
struct Bnd{uint32_t binding;};struct R{uint64_t size;};
uint64_t lc_hits_dummy=0;
namespace lcon{bool on(int){return true;}enum{LOGCACHE=4};uint64_t lc_hits=0;}
namespace lcoff{bool on(int){return false;}enum{LOGCACHE=4};uint64_t lc_hits=0;}
#define STEP(NAME,NS) \
Seen2b NAME##_seen;Seen3b NAME##_capped;\
void NAME(const char *key,uint32_t binding,uint64_t size,const char *how,uint64_t cap,size_t log_cap,bool &fs,bool &cn){\
  Bnd b{binding};R r{size};auto &seen=NAME##_seen;auto &seen_capped=NAME##_capped;
#define END_STEP fs=first_seen;cn=capped_new;}
STEP(prod,lcon)
#define descfast lcon
''' + logcache.replace('seen.insert({key,b.binding})', 'seen.insert(KB(key,b.binding))').replace('seen_capped.insert({key,b.binding,r.size})', 'seen_capped.insert(KBS(key,b.binding,r.size))') + r'''
#undef descfast
END_STEP
STEP(orig,lcoff)
  ''' + old_line.replace('seen.insert({key,b.binding})', 'seen.insert(KB(key,b.binding))').replace('seen_capped.insert({key,b.binding,r.size})', 'seen_capped.insert(KBS(key,b.binding,r.size))') + r'''
END_STEP
uint64_t rng=88172645463325252ull;uint64_t rnd(){rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return rng;}
extern "C" int run_tests(){
  // 1. VFRONT
  const int B=8,V=6;DescMemo base[B],var[B][V];bool alive[B][V];Vec suf[B][V];int hits=0;
  for(int i=0;i<B;i++)for(int j=0;j<V;j++){alive[i][j]=true;var[i][j].id=i*100+j;suf[i][j].n=1+(rnd()%5);for(size_t k=0;k<suf[i][j].n;k++)suf[i][j].d[k]=rnd();}
  for(int it=0;it<200000;it++){int i=int(rnd()%B),j=int(rnd()%V);slot_index=unsigned(i%3);   // a base and its variants live in one slot's memo
    unsigned op=unsigned(rnd()%100);
    if(op<3){alive[i][j]=false;++descfast::memo_erase_gen[slot_index];continue;}       // an erase in this slot's memo
    if(op<4){++descfast::memo_erase_gen[(slot_index+1)%3];continue;}                    // an erase in another slot: this slot's fronts stay
    if(op<5){alive[i][j]=true;continue;}                                               // re-created (a new store, a new object in reality)
    DescMemo *f=descfast::vfront_find(base[i],suf[i][j]);
    if(f){if(f!=&var[i][j] || !alive[i][j])return 1000+it%1000;++hits;}
    else if(alive[i][j])descfast::vfront_put(base[i],suf[i][j],&var[i][j]);            // the find path found it: fronted
  }
  if(hits<1000)return 2;
  // a front never outlives an erase of its slot
  {slot_index=1;descfast::vfront_put(base[0],suf[0][0],&var[0][0]);if(!descfast::vfront_find(base[0],suf[0][0]))return 3;++descfast::memo_erase_gen[1];if(descfast::vfront_find(base[0],suf[0][0]))return 4;}
  // 2. capture hash == sig_hash(tmpl_sig)
  for(int it=0;it<2000;it++){Writes w;Vec sig;w.n=1+rnd()%20;static BI bi;static II ii;static uint64_t tv;
    for(size_t k=0;k<w.n;k++){W &x=w.w[k];x.dstBinding=uint32_t(rnd()%40);x.dstArrayElement=uint32_t(rnd()%3);x.descriptorType=uint32_t(rnd()%10);unsigned kind=unsigned(rnd()%3);
      x.pBufferInfo=kind==0?&bi:nullptr;x.pImageInfo=kind==1?&ii:nullptr;x.pTexelBufferView=kind==2?&tv:nullptr;
      sig.d[sig.n++]=(uint64_t(x.dstBinding)<<40)|(uint64_t(x.dstArrayElement)<<8)|uint64_t(x.descriptorType);}
    const uint64_t a=capture(w);if(a!=descfast::sig_hash(sig))return 6;
    if(w.n>1 && sig.d[0]!=sig.d[1]){uint64_t t=sig.d[0];sig.d[0]=sig.d[1];sig.d[1]=t;if(a==descfast::sig_hash(sig))return 7;}}
  // 3. LOGCACHE: same answers on and off
  static char keys[12][17];for(int k=0;k<12;k++){for(int c=0;c<16;c++)keys[k][c]="0123456789abcdef"[(k<6?k:k-6)*7%16 ^ c%16];keys[k][16]=0;}   // keys 6..11 equal 0..5 in content
  for(int it=0;it<60000;it++){const char *k=keys[rnd()%12];uint32_t bnd=uint32_t(rnd()%(it&1?24:1500));/* many bindings: cache slots collide */uint64_t cap=262144,sz=rnd()%4?cap:uint64_t(rnd()%3+1)*4096;const char *how=rnd()%3?"pool-rest":"ubo-size";
    bool f1,c1,f2,c2;prod(k,bnd,sz,how,cap,size_t(it<30000?512:40),f1,c1);orig(k,bnd,sz,how,cap,size_t(it<30000?512:40),f2,c2);if(f1!=f2 || c1!=c2)return 8;}
  return 0;}
'''
    with tempfile.TemporaryDirectory(prefix='xbg-descfast-') as temp:
        cpp, wasm = pathlib.Path(temp) / 'descfast.cpp', pathlib.Path(temp) / 'descfast.wasm'
        cpp.write_text(prog, encoding='utf-8')
        subprocess.run([args.compiler, '--target=wasm32', '-std=c++17', '-ffreestanding', '-fno-exceptions', '-fno-rtti', '-nostdlib',
                        '-Wl,--no-entry', '-Wl,--export=run_tests', str(cpp), '-o', str(wasm)], check=True)
        js = ('const fs=require("fs");WebAssembly.instantiate(fs.readFileSync(process.argv[1]))'
              '.then(({instance})=>{let r=instance.exports.run_tests();if(r!==0)throw Error("descfast model failed: "+r);});')
        subprocess.run([args.node, '-e', js, str(wasm)], check=True)
    print('PASS: descfast variant front (200k random puts/finds/erases), payload signature = template signature, ssbo log cache = string set answers. No Vulkan executed.')


if __name__ == '__main__':
    main()
