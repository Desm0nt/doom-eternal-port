// [mrg3 27.11] Statistics counters in per-thread shards. A shared _Atomic counter that every draw adds to moves its cache line between the
// recording threads on each add (three engine threads record at once on the phone: ~50-150 ns an add there, several adds a draw - the
// merge's census, the pipeline table's lookups / hits, the visibility layer's draw counts). A shard is one thread's own line (16 shards,
// given out in thread order; a 17th thread shares one - still exact: the add stays atomic). Readers sum the shards (relaxed).
//   VKN_PCNT(name, n);            a file's counter array of n counters (static)
//   VKN_PCNT_ADD(name, k, v);     add v to counter k
//   vkn_pcnt_sum(name..., k)      the sum: VKN_PCNT_GET(name, k); VKN_PCNT_CLEAR(name, n)
#ifndef DM_VKN_PCNT_H
#define DM_VKN_PCNT_H
#include <stdatomic.h>
#include <stdint.h>
enum { VKN_PCNT_SH = 16 };
static _Atomic unsigned vkn_pcnt_next_;
static __thread unsigned vkn_pcnt_t_;   // 1 + the thread's shard (0 = not given yet)
static inline unsigned vkn_pcnt_shard(void) {
    unsigned s = vkn_pcnt_t_;
    if (__builtin_expect(!s, 0)) s = vkn_pcnt_t_ = 1 + atomic_fetch_add_explicit(&vkn_pcnt_next_, 1, memory_order_relaxed) % VKN_PCNT_SH;
    return s - 1;
}
#define VKN_PCNT(name, n) static struct { _Atomic uint64_t v[n]; } __attribute__((aligned(64))) name[VKN_PCNT_SH]
#define VKN_PCNT_ADD(name, k, d) atomic_fetch_add_explicit(&(name)[vkn_pcnt_shard()].v[k], (uint64_t)(d), memory_order_relaxed)
#define VKN_PCNT_GET(name, k) ({ uint64_t s_ = 0; for (int i_ = 0; i_ < VKN_PCNT_SH; i_++) s_ += atomic_load_explicit(&(name)[i_].v[k], memory_order_relaxed); s_; })
#define VKN_PCNT_CLEAR(name, n) do { for (int i_ = 0; i_ < VKN_PCNT_SH; i_++) for (int k_ = 0; k_ < (int)(n); k_++) atomic_store_explicit(&(name)[i_].v[k_], 0, memory_order_relaxed); } while (0)
#endif
