// [ETERNAL descbuf] NVN_NATIVE_DRIVER_PLAN S4: the pure part of DM_GFX_DESC_BUF (no Vulkan): the per-slot ring of set-0 blocks and the slot layout of a
// set-0 block (where each payload entry's descriptor lands). Host test: dm/gfx/vulkan/engine/tests/descbuf_core_test.cpp. Used by xbg_descbuf.h.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
namespace dbc {
// A frame slot's ring: chunks of chunk_bytes (one VkBuffer each, made by the engine on demand), blocks bump-allocated at align; a block that does not fit
// the current chunk opens the next one (made once, kept: the slot reuses its chunks after every retire). reset() on the slot's retire (its GPU work done).
// gen moves whenever the chunk a block lands in differs from the previous block's: the command buffer then binds the new chunk again.
struct Ring{
    uint32_t chunk_bytes=0,align=64,cur=0,head=0,chunks=0;uint64_t gen=1,used=0,peak=0,opened=0;   // chunks: made so far (the engine's VkBuffers); opened: chunk switches
    struct At{uint32_t chunk,off;bool fresh;};   // fresh: the chunk changed (bind the buffers again)
    void init(uint32_t bytes,uint32_t al){chunk_bytes=bytes;align=al?al:64;cur=head=0;}
    // A block of n bytes; chunk == chunks means the engine has to make that chunk first (have_chunk). n > chunk_bytes: refused (chunk UINT32_MAX).
    At alloc(uint32_t n){if(!n || n>chunk_bytes)return {UINT32_MAX,0,false};
        uint32_t off=(head+align-1)/align*align;bool fresh=false;
        if(off+n>chunk_bytes){++cur;off=0;fresh=true;++gen;++opened;}
        if(cur>=chunks)chunks=cur+1;head=off+n;used+=n;return {cur,off,fresh};}
    void reset(){if(used>peak)peak=used;if(cur!=0)++gen;cur=head=0;used=0;}
};
// The set-0 block of one layout: per payload entry (binding, element, type) its byte offset in the block and its descriptor size, from the driver's
// binding offsets and descriptor sizes. build() checks that every entry lies inside the block and that no two overlap; covered() counts the block's bytes
// that some entry writes (the rest is zeroed by a full write: a binding without a write is a null descriptor).
struct Entry{uint32_t binding,element,type;};
struct SlotLayout{
    uint32_t size=0;std::vector<uint32_t> off,bytes;std::vector<uint32_t> type;uint32_t covered_bytes=0;const char *why=nullptr;
    // binding_off(binding) -> offset of element 0 or UINT32_MAX (no such binding), desc_size(type) -> bytes (0: unsupported)
    template<class BOff,class DSize> bool build(uint32_t layout_size,const Entry *e,size_t n,BOff binding_off,DSize desc_size){
        size=layout_size;off.assign(n,0);bytes.assign(n,0);type.assign(n,0);covered_bytes=0;why=nullptr;
        std::vector<std::pair<uint32_t,uint32_t>> span;span.reserve(n);
        for(size_t i=0;i<n;i++){const uint32_t b=binding_off(e[i].binding),s=desc_size(e[i].type);
            if(b==UINT32_MAX){why="binding not in layout";return false;}if(!s){why="descriptor type without size";return false;}
            const uint64_t o=uint64_t(b)+uint64_t(e[i].element)*s;if(o+s>size){why="entry past the block";return false;}
            off[i]=uint32_t(o);bytes[i]=s;type[i]=e[i].type;span.push_back({uint32_t(o),s});}
        std::sort(span.begin(),span.end());uint32_t end=0;
        for(auto &x:span){if(x.first<end){why="entries overlap";return false;}covered_bytes+=x.second;end=x.first+x.second;}
        return true;}
};
// What a descriptor-buffer draw records for its command buffer's two buffer bindings (index 0 = the ring chunk of its block, index 1 = the heap that
// set 1 reads, or the ring chunk again while no heap exists: nothing reads set 1 then). BindState is the command buffer's (reset with its bind cache).
//   pool        the tuple reads the pool arrays (its pipeline layout has set 1)
//   heap_ready  the heap buffer exists (always true for a pool draw: the caller makes it first)
//   chunk       the ring chunk this draw's block lies in
//   sets_kept   nothing else bound sets in this command buffer since its last descriptor-buffer draw (false: its first one, or a classic bind since)
//   layout_same that last draw used this pipeline layout; hoff_same: and this set-1 offset
//   fix         false = the rule of 0ec8974 (fast14): index 1 is the heap only when the draw that binds the buffers is a pool draw, and a later pool
//               draw sets its set-1 offset against whatever index 1 holds: after a non-pool draw bound the buffers, set 1 = ring chunk + 0
// plan() returns: rebind (vkCmdBindDescriptorBuffersEXT, index 1 = the heap when .heap), both (set 0 and set 1 offsets, else set 0 alone), old_wrong
// (a pool draw whose set 1 the old rule left on the ring chunk: counted in either mode).
struct BindState{bool bound=false,heap=false,old_heap=false;uint32_t chunk=0;};
struct BindPlan{bool rebind,heap,both,old_wrong;};
inline BindPlan plan(BindState &s,bool pool,bool heap_ready,uint32_t chunk,bool sets_kept,bool layout_same,bool hoff_same,bool fix){
    const bool old_rebind=!s.bound || s.chunk!=chunk || !sets_kept;if(old_rebind)s.old_heap=pool;
    BindPlan p{};p.old_wrong=pool && !s.old_heap;p.rebind=old_rebind || (fix && pool && !s.heap);
    if(p.rebind){p.heap=fix?heap_ready:pool;s.bound=true;s.chunk=chunk;s.heap=p.heap;}else p.heap=s.heap;
    p.both=pool && (p.rebind || !layout_same || !hoff_same);return p;}
inline uint64_t fnv(const void *p,size_t n,uint64_t h=1469598103934665603ull){const uint8_t *b=static_cast<const uint8_t*>(p);for(size_t i=0;i<n;i++){h^=b[i];h*=1099511628211ull;}return h;}
// Which entries of a payload changed against the previous block of the same layout (patch write: copy the previous block, then write only these).
inline size_t changed(const uint8_t *prev,const uint8_t *cur,size_t n,size_t stride,uint32_t *out){size_t k=0;for(size_t i=0;i<n;i++)if(memcmp(prev+i*stride,cur+i*stride,stride))out[k++]=uint32_t(i);return k;}
}
