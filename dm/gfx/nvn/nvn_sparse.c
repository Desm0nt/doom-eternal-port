// [7.3б 3.12] [ETERNAL] Sparse (virtual) memory pools: the host memory behind nvnMemoryPoolMapVirtual, moved out of hle_nvn.c so that DOOM
// Eternal builds without the HLE NVN (dm/android/CMakeLists.txt DM_WITH_HLE_NVN=OFF) and route B keeps it. Route B calls it through
// nvn_sparse_pool / nvn_vpool_host / nvn_sparse_mapv / nvn_phys_pool_dmabuf / nvn_sparse_phys_users and the hooks of its own memory
// (dm_nvn_phys_map_hook / _unmap_hook, host/hle_etr_vkn_nonvn.c); the host calls dm_nvn_phys_live / dm_nvn_alias_remapped (hle_svc.c).
// The translator's part (its pool list, the pool-flags registry, the zero-copy sparse buffer DM_GFX_ZC_VIRTUAL and its AHardwareBuffer
// chunks, its write tracker) is no longer here: the HLE NVN (hle_nvn.c, only where it is built) answers the nvn_hle_sparse_* doors below;
// without it (or with dm_nvn_sparse_notr = 1, route B's install) the pools are host memory only - what route B ran since 3.1 / 3.4.
// Its engine queries (nvn_sparse_at / _gen / _since / _protect / _refresh / _alias / _cov, nvn_pool_kind) are built only with the translator.
#ifdef DM_GAME_ETERNAL
#include "../../host/hle.h"
#include "nvn_protos.h"
#include "nvn_obj.h"
#include "nvn_dirty.h"
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
// the translator's part of the sparse pools (hle_nvn.c, weak: absent without the HLE NVN; never called at dm_nvn_sparse_notr = 1 except
// the physical pools' AHardwareBuffer chunks, which route B imports (2.13) unless its own memory takes them (NONVN bit 1))
void nvn_hle_sparse_vpool_made(const void *owner, void *base, uint64_t len, uint64_t size, uint32_t flags) __attribute__((weak));   // its pool list + pool flags + sparse buffer
void nvn_hle_sparse_vpool_gone(void *base) __attribute__((weak));   // off its pool list
int nvn_hle_sparse_phys_chunks(const void *owner, void *p, size_t n, int *fds, int cap, size_t *chunk_bytes) __attribute__((weak));   // AHardwareBuffer chunks (0 = none)
int nvn_hle_sparse_ops_on(void) __attribute__((weak));   // the sparse buffer wants the mapping ops
void nvn_hle_sparse_ops(const void *vbase, const uint64_t (*op)[4], int n) __attribute__((weak));
size_t nvn_hle_wtrack_remapped(void *addr, size_t len, int apply) __attribute__((weak));   // the translator's write tracker (DM_ALIAS_TRACK_RESET)

// ---------- [ETERNAL] Sparse (virtual) memory pools ----------
// Design ported from nxnative (MIT, https://github.com/seedds/nxnative, dm/gfx/nvn/hle_nvn.c: vpool_reserve / vpool_map / vpt_* /
// nvn_sparse_* / nvnMemoryPoolMapVirtual), adapted from macOS vm_remap to Linux / Android shared memory.
// A virtual pool (flags 0x200) is a GPU address range with no storage; nvnMemoryPoolMapVirtual maps 4 KB pages of physical pools
// (flags 0x100) into it. id Tech 7 streams textures that way: they are created in a virtual pool, their pages mapped later.
// Host approach:
//  - Initialize gives every virtual pool a host address range of its own (vpool_init: anonymous, MAP_NORESERVE, read / write), so
//    nvnMemoryPoolGetBufferAddress / texture and buffer storage are real host addresses. Pages never mapped read as zero, as
//    NVN_DEVICE_INFO_SUPPORTS_ZERO_FROM_UNMAPPED_VIRTUAL_POOL_PAGES (1) promises; a host write there lands in private pages.
//    The range is registered as one GPU pool (mtl_pool_add). It is not dirty-tracked: the CPU writes physical pages, not these.
//  - A physical pool's storage is moved onto a memfd at Initialize (phys_share: its bytes copied, the same address mapped
//    MAP_SHARED), so a mapping request mmaps the same file pages over its part of the virtual range (MAP_FIXED): both addresses then
//    read and write the same memory, as the GPU page table does on hardware (nxnative: vm_remap). Unmapping puts zero pages back.
//    Where a physical page cannot be aliased (no memfd: zero-copy pool, failed memfd, host page not 4 KB) its bytes are copied in
//    instead and refreshed from the physical pages before a texture upload (nvn_sparse_refresh); buffers there see the copy.
//  - Every request is also kept in a 4 KB page table (the physical memory behind each virtual page, the mapping generation that
//    set it), as in nxnative: the engine re-checks a texture of a virtual pool only when a mapping in its range changed or the CPU
//    wrote a physical page behind it since its upload (nvn_sparse_since; the physical pools are dirty-tracked).
// NVNmappingRequest is 0x28 bytes: {physical pool, physical offset, virtual offset, size, storage class} (nxnative's layout; the
// storage class is ignored: the host has no page kinds).
#include <sys/syscall.h>
#include <errno.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 1u
#endif
typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, _pad; } map_req;
_Static_assert(sizeof(map_req) == 0x28, "NVNmappingRequest");
enum { VPT_LEAF = 512 };                               // a page-table leaf covers 2 MB
#define VP_MAX_HOST (64ull << 30)                      // host range reserved per virtual pool at most (address space only)
typedef struct { const uint8_t *phys; uint64_t gen; uint32_t alias; } vpte;   // alias: the host page is the physical page (else a copy)
struct vpool { pool_t *pool; uint8_t *base; uint64_t len, size, nleaf, top; vpte **pt; };   // len: host range; size: the pool's
struct pshare { const pool_t *pool; uint8_t *mem; uint64_t size; int fd; uint64_t *rev; int dmabuf; uint64_t fo; };   // [ETERNAL route B 3.4] fo: mem lies at fd offset fo (a slice of route B's arena)   // a physical pool on a memfd; rev: see rev_set (bindless-events); [ETERNAL route B 2.13] dmabuf: fd is an AHB chunk's dma-buf
static void rev_clear(const uint8_t *phys, uint64_t vp);   // [ETERNAL] bindless-events reverse map, below
static void vpool_init(pool_t *o); static void vpool_fini(pool_t *o); static void phys_share(pool_t *o); static void phys_unshare(const pool_t *o);
static struct vpool **g_vp; static int g_nvp, g_cvp;   // under g_vp_mu
static struct pshare *g_ps; static int g_nps, g_cps;
static pthread_mutex_t g_vp_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_vp_gen;                      // bumped per mapping request
static _Atomic uint64_t g_vp_calls, g_vp_reqs, g_vp_aliased, g_vp_copied, g_vp_unmapped, g_vp_retired;
static uint64_t host_pg(void) { static uint64_t pg; if (!pg) pg = (uint64_t)sysconf(_SC_PAGESIZE); return pg; }
static uint8_t *vpool_host(const pool_t *o, int64_t off, uint64_t n) {   // host address of [off, off+n) of a virtual pool, NULL beyond its host range
    const struct vpool *v = (const struct vpool *)o->vp;
    if (!v || off < 0 || (uint64_t)off > v->len || n > v->len - (uint64_t)off) return NULL;
    return v->base + off;
}
// [ETERNAL route B 3.1] DM_VK_NATIVE=1 + DM_VK_NATIVE_CREATE (host/hle_etr_vkn_make.c): route B answers nvnMemoryPoolInitialize / Finalize
// itself and keeps only the HOST memory of the sparse pools here (nvn_sparse_pool). dm_nvn_sparse_notr = 1 (set once at route B's
// install, before any pool exists; never at DM_VK_NATIVE=0) leaves the translator's part of the virtual pools out: its pool list
// (mtl_pool_add / _del), the pool-flags registry and its sparse buffer (xbg_zcv_vpool_map; MapVirtual's xbg_zcv_ops). The physical
// pools' AHardwareBuffer chunks (xbg_zcv_phys_map) stay: route B imports their dma-bufs (hle_etr_vkn_pool.c phys_import, 2.13).
int dm_nvn_sparse_notr;
// [ETERNAL route B 3.4] DM_VK_NATIVE=1 + DM_VK_NATIVE_NONVN bit 1 (host/hle_etr_vkn_nonvn.c, set once at route B's install, before any pool
// exists; never at DM_VK_NATIVE=0 / 2): a physical pool's pages go on route B's own exportable memory (phys_map: fds[0] = its dma-buf for the
// whole pool, *fd_off = where the pool's pages start in it (a slice of an arena), returns 1; 0 = refused -> memfd), and its Finalize tells
// route B (phys_unmap).
int (*dm_nvn_phys_map_hook)(const void *owner, void *p, size_t n, int *fd, uint64_t *fd_off);
void (*dm_nvn_phys_unmap_hook)(const void *owner);
// op 0: a virtual pool's host range (1 = made); 1: a physical pool's shared pages; 2: virtual finalize; 3: physical finalize.
int nvn_sparse_pool(void *pool, int op);
int nvn_sparse_pool(void *pool, int op) {
    pool_t *o = (pool_t *)pool;
    switch (op) { case 0: vpool_init(o); return o->vp != NULL; case 1: phys_share(o); return 1; case 2: vpool_fini(o); return 1; case 3: phys_unshare(o); return 1; default: return -1; }
}
uint8_t *nvn_vpool_host(const void *pool, int64_t off, uint64_t n);
uint8_t *nvn_vpool_host(const void *pool, int64_t off, uint64_t n) { return vpool_host((const pool_t *)pool, off, n); }
static void vpool_init(pool_t *o) {
    uint64_t pg = host_pg(), len = o->size < VP_MAX_HOST ? o->size : VP_MAX_HOST;
    len = (len + pg - 1) & ~(pg - 1);
    if (!len) { LOG("【红】virtual pool %p: size 0", (void *)o); return; }
    void *dm_mmap_low40(size_t len, int prot, int flags);   // hle_svc.c: GPU addresses must fit the game's 40 bits
    void *a = dm_mmap_low40(len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE);
    if (a == MAP_FAILED) { LOG("【红】virtual pool %p: cannot reserve %#llx bytes of address space (errno %d): not backed", (void *)o, (unsigned long long)len, errno); return; }
    struct vpool *v = calloc(1, sizeof *v); uint64_t nleaf = (o->size + (2u << 20) - 1) >> 21;
    if (!v || !(v->pt = calloc(nleaf ? nleaf : 1, sizeof *v->pt))) die("sparse pool allocation failed");
    v->pool = o; v->base = a; v->len = len; v->size = o->size; v->nleaf = nleaf;
    pthread_mutex_lock(&g_vp_mu);
    if (g_nvp == g_cvp && !(g_vp = realloc(g_vp, (size_t)(g_cvp = g_cvp ? 2 * g_cvp : 64) * sizeof *g_vp))) die("sparse pool table allocation failed");
    g_vp[g_nvp++] = v; o->vp = v; o->mem = a;
    int nvp = g_nvp;
    pthread_mutex_unlock(&g_vp_mu);
    // [ETERNAL route B 3.1] the translator's part (see dm_nvn_sparse_notr): its pool list, the pool flags (CPU_NO_ACCESS dropped: the range
    // aliases physical pools the CPU reads), its sparse buffer (DM_GFX_ZC_VIRTUAL) - hle_nvn.c nvn_hle_sparse_vpool_made [7.3б]
    if (!dm_nvn_sparse_notr && nvn_hle_sparse_vpool_made) nvn_hle_sparse_vpool_made(o, a, len, o->size, o->flags);
    static _Atomic unsigned told; if (atomic_fetch_add(&told, 1) < 16 || len < o->size)
        LOG("%s virtual pool %p (%#llx bytes, flags %#x): host range %p+%#llx, zero until mapped (%d virtual pools)", len < o->size ? "【红】" : "[nvn]",
            (void *)o, (unsigned long long)o->size, o->flags, a, (unsigned long long)len, nvp);
}
static void vpool_fini(pool_t *o) {
    pthread_mutex_lock(&g_vp_mu);
    struct vpool *v = (struct vpool *)o->vp;
    for (int i = 0; i < g_nvp; i++) if (g_vp[i] == v) { g_vp[i] = g_vp[--g_nvp]; break; }
    o->vp = NULL;
    pthread_mutex_unlock(&g_vp_mu);
    if (!v) return;
    if (!dm_nvn_sparse_notr && nvn_hle_sparse_vpool_gone) nvn_hle_sparse_vpool_gone(v->base);   // [ETERNAL route B 3.1] (the translator's pool list, hle_nvn.c)
    // Commands already recorded may still read the range on the render thread: drop the aliases and private pages (fresh zero
    // pages over it) but keep the address range reserved instead of unmapping it under them
    if (mmap(v->base, v->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) != v->base)
        LOG("【红】virtual pool %p finalize: cannot reset its host range (errno %d)", (void *)o, errno);
    uint64_t r = atomic_fetch_add(&g_vp_retired, v->len) + v->len;
    LOG("[nvn] virtual pool %p finalized: host range %p+%#llx reset and kept reserved (%.1f GB retired)", (void *)o, v->base, (unsigned long long)v->len, (double)r / (1 << 30));
    pthread_mutex_lock(&g_vp_mu);   // [ETERNAL] bindless-events: its pages stop being users of their physical pages
    for (uint64_t l = 0; l < v->nleaf; l++) if (v->pt[l]) for (uint64_t k = 0; k < VPT_LEAF; k++) if (v->pt[l][k].phys) rev_clear(v->pt[l][k].phys, ((uint64_t)(uintptr_t)v->base + (l << 21) + (k << 12)) >> 12);
    pthread_mutex_unlock(&g_vp_mu);
    for (uint64_t l = 0; l < v->nleaf; l++) free(v->pt[l]);
    free(v->pt); free(v); o->mem = NULL;
}
static int page_zero(const uint8_t *p, uint64_t n) { const uint64_t *q = (const uint64_t *)p; uint64_t acc = 0; for (uint64_t i = 0; i < n / 8; i++) acc |= q[i]; return !acc; }
static void phys_share(pool_t *o) {
    uint64_t pg = host_pg();
    if (pg != 0x1000 || (((uintptr_t)o->mem | o->size) & (pg - 1))) {
        static int n; if (!n++) LOG("[nvn] physical pool %p+%#llx: not 4 KB aligned or host page %#llx: kept private, virtual pools copy its pages (later cases not logged)", (void *)o->mem, (unsigned long long)o->size, (unsigned long long)pg);
        return;
    }
    // [ETERNAL] DM_GFX_ZC_VIRTUAL: the pool's pages become AHardwareBuffer (dma-buf) chunks the GPU imports, mapped at the pool's address (contents carried
    // over by the engine); the aliases below then map those dma-bufs, one shared entry per chunk, so a virtual pool's sparse buffer binds the very pages its
    // host range shows. No chunks (off, or a chunk failed): the memfd below, as before.
    // [ETERNAL route B 3.4] DM_VK_NATIVE=1 + DM_VK_NATIVE_NONVN bit 1 (host/hle_etr_vkn_nonvn.c): route B's own exportable memory instead of the
    // translator's chunks (one dma-buf for the whole pool; 0 = refused: the memfd below, never the translator)
    { int fds[64]; size_t cb = 0; uint64_t fo = 0; const int nc = dm_nvn_phys_map_hook ? dm_nvn_phys_map_hook(o, o->mem, o->size, &fds[0], &fo) : nvn_hle_sparse_phys_chunks ? nvn_hle_sparse_phys_chunks(o, o->mem, o->size, fds, 64, &cb) : 0;
      if (dm_nvn_phys_map_hook && nc > 0) cb = o->size;   // (one slice: the whole pool)
      if (nc > 0) {
          { extern void dm_alias_mark_shared(const void *p, size_t n); dm_alias_mark_shared(o->mem, o->size); }   // UnmapPhysicalMemory keeps it shared
          pthread_mutex_lock(&g_vp_mu);
          for (int i = 0; i < nc; i++) {
              const uint64_t at = (uint64_t)i * cb, n = o->size - at < cb ? o->size - at : cb;
              if (g_nps == g_cps && !(g_ps = realloc(g_ps, (size_t)(g_cps = g_cps ? 2 * g_cps : 64) * sizeof *g_ps))) die("physical pool table allocation failed");
              g_ps[g_nps++] = (struct pshare){o, o->mem + at, n, fds[i], calloc((size_t)(n >> 12), sizeof(uint64_t)), 1, fo};
          }
          const int nps = g_nps;
          pthread_mutex_unlock(&g_vp_mu);
          static _Atomic unsigned told; if (atomic_fetch_add(&told, 1) < 16)
              LOG("[nvn] physical pool %p (%#llx bytes, flags %#x) at %p: on %d %s chunk(s), virtual pools alias them and bind them on the GPU (%d shared)", (void *)o, (unsigned long long)o->size, o->flags, (void *)o->mem, nc,
                  dm_nvn_phys_map_hook ? "dma-buf (route B's own memory, 3.4)" : "AHardwareBuffer", nps);
          return;
      } }
    int fd = (int)syscall(__NR_memfd_create, "nvn-physical-pool", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)o->size)) { LOG("【红】physical pool %p+%#llx: memfd failed (errno %d): kept private, virtual pools copy its pages", (void *)o->mem, (unsigned long long)o->size, errno); if (fd >= 0) close(fd); return; }
    uint8_t *tmp = mmap(NULL, o->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (tmp == MAP_FAILED) { LOG("【红】physical pool %p+%#llx: memfd mmap failed (errno %d): kept private", (void *)o->mem, (unsigned long long)o->size, errno); close(fd); return; }
    uint64_t copied = 0;
    for (uint64_t at = 0; at < o->size; at += 0x1000) if (!page_zero(o->mem + at, 0x1000)) { memcpy(tmp + at, o->mem + at, 0x1000); copied += 0x1000; }   // pages never written stay unbacked
    void *fx = mmap(o->mem, o->size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, 0);
    munmap(tmp, o->size);
    if (fx != (void *)o->mem) die("physical pool %p+%#llx: MAP_FIXED of its memfd failed (errno %d): its storage is gone", (void *)o->mem, (unsigned long long)o->size, errno);
    { extern void dm_alias_mark_shared(const void *p, size_t n); dm_alias_mark_shared(o->mem, o->size); }   // UnmapPhysicalMemory keeps it shared
    pthread_mutex_lock(&g_vp_mu);
    if (g_nps == g_cps && !(g_ps = realloc(g_ps, (size_t)(g_cps = g_cps ? 2 * g_cps : 64) * sizeof *g_ps))) die("physical pool table allocation failed");
    g_ps[g_nps++] = (struct pshare){o, o->mem, o->size, fd, calloc((size_t)(o->size >> 12), sizeof(uint64_t))};   // [ETERNAL] rev: zero pages, committed only where pages get mapped
    int nps = g_nps;
    pthread_mutex_unlock(&g_vp_mu);
    static _Atomic unsigned told; if (atomic_fetch_add(&told, 1) < 16)
        LOG("[nvn] physical pool %p (%#llx bytes, flags %#x) at %p: on a memfd (%#llx bytes carried over), virtual pools alias its pages (%d shared)", (void *)o, (unsigned long long)o->size, o->flags, (void *)o->mem, (unsigned long long)copied, nps);
}
// [ETERNAL route B 2.13] the dma-buf of a physical pool that lies on ONE AHardwareBuffer chunk (DM_GFX_ZC_VIRTUAL): a dup the caller owns, so our own
// driver (dm/host/hle_etr_vkn_pool.c, DM_VK_NATIVE=1) imports the very pages its virtual pools' host ranges alias. -1 = none (memfd, several chunks).
int nvn_phys_pool_dmabuf(const void *pool, const void *mem, uint64_t size);
int nvn_phys_pool_dmabuf(const void *pool, const void *mem, uint64_t size) {
    int fd = -1, n = 0;
    pthread_mutex_lock(&g_vp_mu);
    for (int i = 0; i < g_nps; i++) if ((const void *)g_ps[i].pool == pool) { n++; if (g_ps[i].dmabuf && !g_ps[i].fo && g_ps[i].mem == (const uint8_t *)mem && g_ps[i].size == size) fd = g_ps[i].fd; }   // [3.4] (not a slice at an offset of an arena)
    if (n != 1) fd = -1;
    const int d = fd >= 0 ? dup(fd) : -1;
    pthread_mutex_unlock(&g_vp_mu);
    return d;
}
static void phys_unshare(const pool_t *o) {   // the guest keeps the storage (still the shared pages, same bytes); only the fd goes
    if (dm_nvn_phys_unmap_hook) dm_nvn_phys_unmap_hook(o);   // [ETERNAL route B 3.4] its memory (route B releases what nobody took)
    pthread_mutex_lock(&g_vp_mu);
    int found = 0;
    // [ETERNAL] DM_GFX_ZC_VIRTUAL: a pool on AHardwareBuffer chunks has one entry per chunk (the memfd path: one)
    for (int i = 0; i < g_nps;) if (g_ps[i].pool == o && g_ps[i].mem >= o->mem && g_ps[i].mem < o->mem + o->size) { close(g_ps[i].fd); free(g_ps[i].rev); g_ps[i] = g_ps[--g_nps]; found = 1; } else i++;
    pthread_mutex_unlock(&g_vp_mu);
    // [ETERNAL] the pages are ordinary guest memory again: the next UnmapPhysicalMemory detaches them (fresh private pages)
    if (found) { extern void dm_alias_unmark_shared(const void *p, size_t n); dm_alias_unmark_shared(o->mem, o->size); }
}
// [ETERNAL] Does a live physical pool (memfd-backed, aliased by virtual pools) overlap [p, p+n)? (UnmapPhysicalMemory refuses those
// pages, as Horizon refuses to unmap memory a device still maps.)
int dm_nvn_phys_live(const void *p, size_t n) {
    const uint8_t *a = (const uint8_t *)p; int live = 0;
    pthread_mutex_lock(&g_vp_mu);
    for (int i = 0; i < g_nps && !live; i++) live = a < g_ps[i].mem + g_ps[i].size && g_ps[i].mem < a + n;
    pthread_mutex_unlock(&g_vp_mu);
    return live;
}
// [ETERNAL] DM_ALIAS_TRACK_RESET (hle_svc.c): MapPhysicalMemory has just committed fresh, zeroed, writable pages at [p, p+n) of the alias
// region. The graphics write trackers may still hold state for those addresses from before the pages were unmapped (a tracked pool
// that outlived the unmap, a wtrack region that is only released with the renderer): a page recorded read-only is writable now, so
// the game's new contents are written without a fault and the GPU keeps the old copy (black lobby after a level, 30.10). Reset them:
//   nvn_dirty: tracked pages -> not protected, written at generation ++now (nvn_dirty_reset_pages);
//   xbg_wtrack: pages of a region -> writable and dirty, so the next snapshot copies them again and protects them afresh.
// Called after the remap and the zeroing, never on a page of a live physical pool (those stay their memfd pages and are never
// remapped: Unmap refuses them). apply = 0 only counts what would be reset (DM_ALIAS_TRACK_RESET=2).
// [7.3б] the write tracker is the translator's (hle_nvn.c nvn_hle_wtrack_remapped -> xbg_wtrack_remapped; absent without the HLE NVN)
void dm_nvn_alias_remapped(const void *p, size_t n, int apply) {
    static _Atomic unsigned calls; static _Atomic uint64_t tot_pages, tot_stale, tot_wt;
    if (!n) return;
    if (dm_nvn_phys_live(p, n)) {   // rare: split by host page and skip the live pool's pages
        size_t pg = (size_t)getpagesize(); const uint8_t *q = (const uint8_t *)p;
        for (size_t at = 0; at < n; at += pg) if (!dm_nvn_phys_live(q + at, pg)) dm_nvn_alias_remapped(q + at, pg, apply);
        return;
    }
    uint64_t stale = 0, pages = nvn_dirty_reset_pages(p, n, apply, &stale);
    size_t wt = nvn_hle_wtrack_remapped ? nvn_hle_wtrack_remapped((void *)p, n, apply) : 0;
    atomic_fetch_add(&tot_pages, pages); atomic_fetch_add(&tot_stale, stale); atomic_fetch_add(&tot_wt, wt);
    if (!pages && !wt) return;   // the common case: nothing tracked there, nothing to say
    unsigned c = atomic_fetch_add(&calls, 1) + 1;
    if (c <= 16 || !(c & (c - 1)))
        LOG("[mem] alias track reset%s: %p+%#zx: %llu dirty-tracked pages (%llu recorded read-only), %zu wtrack pages; total %u calls, %llu pages (%llu read-only), %llu wtrack pages",
            apply ? "" : " (dry run)", p, n, (unsigned long long)pages, (unsigned long long)stale, wt, c, (unsigned long long)atomic_load(&tot_pages), (unsigned long long)atomic_load(&tot_stale), (unsigned long long)atomic_load(&tot_wt));
}
static int ps_run(const uint8_t *a, uint64_t n, int *fd, uint64_t *off, uint64_t *run) {   // [ETERNAL] the shared entry holding a: *run = the part of n inside it. Caller holds g_vp_mu
    for (int i = 0; i < g_nps; i++) if (a >= g_ps[i].mem && (uint64_t)(a - g_ps[i].mem) < g_ps[i].size) { const uint64_t rel = (uint64_t)(a - g_ps[i].mem); *fd = g_ps[i].fd; *off = g_ps[i].fo + rel; *run = n < g_ps[i].size - rel ? n : g_ps[i].size - rel; return 1; }
    return 0;
}
static int ps_find(const uint8_t *a, uint64_t n, int *fd, uint64_t *off) {   // caller holds g_vp_mu
    for (int i = 0; i < g_nps; i++) if (a >= g_ps[i].mem && (uint64_t)(a - g_ps[i].mem) <= g_ps[i].size && n <= g_ps[i].size - (uint64_t)(a - g_ps[i].mem)) { *fd = g_ps[i].fd; *off = g_ps[i].fo + (uint64_t)(a - g_ps[i].mem); return 1; }
    return 0;
}
// Page table of a virtual pool (see above). Caller holds g_vp_mu
static const vpte *vpt_get(const struct vpool *v, uint64_t o) { const vpte *l = v->pt[o >> 21]; return l ? &l[(o >> 12) & (VPT_LEAF - 1)] : NULL; }
// [ETERNAL] bindless-events: reverse of the page table, per physical page of a memfd-backed physical pool: the (up to two) virtual host
// pages that map it, as page number + 1 in 29-bit fields (a | b << 29), bit 63 = a third mapping was dropped (unknown users). The
// translation thread turns "the CPU wrote physical page P" into the textures that sample it (nvn_sparse_phys_users) instead of asking
// every texture of a virtual pool whether it changed (nvn_sparse_since). Caller holds g_vp_mu.
#define REV_MASK ((1ull << 29) - 1)
#define REV_OVF (1ull << 63)
static uint64_t *rev_slot(const uint8_t *p) {
    static int last;
    if (last < g_nps && p >= g_ps[last].mem && (uint64_t)(p - g_ps[last].mem) < g_ps[last].size) return g_ps[last].rev ? g_ps[last].rev + ((uint64_t)(p - g_ps[last].mem) >> 12) : NULL;
    for (int i = 0; i < g_nps; i++) if (p >= g_ps[i].mem && (uint64_t)(p - g_ps[i].mem) < g_ps[i].size) { last = i; return g_ps[i].rev ? g_ps[i].rev + ((uint64_t)(p - g_ps[i].mem) >> 12) : NULL; }
    return NULL;
}
static int rev_has(uint64_t e, uint64_t vp) { return vp + 1 <= REV_MASK && ((e & REV_MASK) == vp + 1 || ((e >> 29) & REV_MASK) == vp + 1); }
static void rev_set(const uint8_t *phys, uint64_t vp) {
    uint64_t *s = rev_slot(phys); if (!s) return;
    if (vp + 1 > REV_MASK) { *s |= REV_OVF; return; }
    if (rev_has(*s, vp)) return;
    if (!(*s & REV_MASK)) *s |= vp + 1; else if (!((*s >> 29) & REV_MASK)) *s |= (vp + 1) << 29; else *s |= REV_OVF;
}
static void rev_clear(const uint8_t *phys, uint64_t vp) {
    uint64_t *s = rev_slot(phys); if (!s || vp + 1 > REV_MASK) return;
    uint64_t a = *s & REV_MASK, b = (*s >> 29) & REV_MASK;
    if (a == vp + 1) a = b, b = 0; else if (b == vp + 1) b = 0; else return;
    *s = (*s & REV_OVF) | a | (b << 29);
}
static void vpt_set(struct vpool *v, uint64_t voff, uint64_t size, const uint8_t *phys, uint32_t alias) {
    uint64_t gen = atomic_fetch_add(&g_vp_gen, 1) + 1;
    for (uint64_t o = 0; o < size; o += 0x1000) {
        vpte **l = &v->pt[(voff + o) >> 21];
        if (!*l && !phys) continue;   // never mapped: stays unmapped
        if (!*l && !(*l = calloc(VPT_LEAF, sizeof **l))) die("sparse pool page table allocation failed");
        vpte *e = &(*l)[((voff + o) >> 12) & (VPT_LEAF - 1)]; const uint64_t vp = ((uint64_t)(uintptr_t)v->base + voff + o) >> 12;
        if (e->phys) rev_clear(e->phys, vp);
        *e = (vpte){phys ? phys + o : NULL, gen, alias};
        if (phys) rev_set(phys + o, vp);
    }
    // [ETERNAL] bindless-events: textures in this virtual range may read other bytes now (the mapping generation moved)
    if (size && voff < v->len) nvn_dirty_event_publish(v->base + voff, size < v->len - voff ? size : v->len - voff);
}
static int zero_pages(uint8_t *to, uint64_t n) {   // fresh zero pages over [to, to+n) of a host range (drops an alias there)
    { extern void dm_hostwrite_log(uint64_t a, uint64_t n, uint32_t kind); dm_hostwrite_log((uint64_t)(uintptr_t)to, n, 4); }
    if (host_pg() == 0x1000) return mmap(to, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == (void *)to;
    memset(to, 0, n); return 1;   // pages larger than 4 KB: never aliased (phys_share), private already
}
// [ETERNAL] DM_GFX_ZC_VIRTUAL: ops[*nops] gets what the host range now shows, for the engine's sparse buffer ({offset, bytes, physical address, kind}: kind 0
// unmapped, 1 aliased, 2 copied); NULL when off
static int vpool_map(struct vpool *v, const map_req *r, uint64_t (*ops)[4], int *nops) {   // caller holds g_vp_mu; -> 0 on failure
    if (r->voff < 0 || (uint64_t)r->voff > v->size || r->size > v->size - (uint64_t)r->voff) { LOG("【红】virtual pool %p: request at %#llx+%#llx is beyond the pool's %#llx", (void *)v->pool, (unsigned long long)r->voff, (unsigned long long)r->size, (unsigned long long)v->size); return 0; }
    if (((uint64_t)r->voff | r->size | (uint64_t)r->poff) & 0xFFF) { LOG("【红】virtual pool %p: request %#llx+%#llx (physical offset %#llx) is not 4 KB aligned", (void *)v->pool, (unsigned long long)r->voff, (unsigned long long)r->size, (unsigned long long)r->poff); return 0; }
    const pool_t *ph = (const pool_t *)r->phys;
    if (ph && (!ph->mem || r->poff < 0 || (uint64_t)r->poff > ph->size || r->size > ph->size - (uint64_t)r->poff)) { LOG("【红】virtual pool %p: physical pool %p (%#llx bytes, storage %p) cannot supply %#llx+%#llx", (void *)v->pool, (const void *)ph, (unsigned long long)ph->size, (void *)ph->mem, (unsigned long long)r->poff, (unsigned long long)r->size); return 0; }
    const uint8_t *phys = ph ? ph->mem + r->poff : NULL;
    uint64_t lo = (uint64_t)r->voff, hi = lo + r->size < v->len ? lo + r->size : v->len; uint32_t alias = 0;
    uint64_t split = 0;   // [ETERNAL] DM_GFX_ZC_VIRTUAL: bytes aliased when only a first part of a request over several AHB chunks could be (the rest copied)
    if (lo < hi) {
        uint8_t *to = v->base + lo; uint64_t n = hi - lo; int fd; uint64_t fo, run;
        if (!phys) {   // unmap: zero pages again
            if (!zero_pages(to, n)) { LOG("【红】virtual pool %p: unmap %#llx+%#llx failed (errno %d)", (void *)v->pool, (unsigned long long)lo, (unsigned long long)n, errno); return 0; }
            atomic_fetch_add(&g_vp_unmapped, n);
            if (ops) { ops[*nops][0] = lo; ops[*nops][1] = n; ops[*nops][2] = 0; ops[*nops][3] = 0; ++*nops; }
        } else {
            if (host_pg() == 0x1000 && ps_find(phys, n, &fd, &fo)) {
                if (mmap(to, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)fo) == (void *)to) { alias = 1; atomic_fetch_add(&g_vp_aliased, n); }
                else LOG("【红】virtual pool %p: alias of %p over %#llx+%#llx failed (errno %d): copied", (void *)v->pool, (const void *)phys, (unsigned long long)lo, (unsigned long long)n, errno);
            } else if (host_pg() == 0x1000 && ps_run(phys, n, &fd, &fo, &run) && run < n) {
                // [ETERNAL] DM_GFX_ZC_VIRTUAL: a physical pool over 64 MB is several AHB chunks (one shared entry each): aliased chunk by chunk
                uint64_t at = 0;
                while (at < n && ps_run(phys + at, n - at, &fd, &fo, &run) && mmap(to + at, run, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, (off_t)fo) == (void *)(to + at)) at += run;
                if (at == n) { alias = 1; atomic_fetch_add(&g_vp_aliased, n); }
                else { if (at) { split = at; atomic_fetch_add(&g_vp_aliased, at); }
                       LOG("【红】virtual pool %p: alias of %p over %#llx+%#llx stopped at %#llx (errno %d): the rest copied", (void *)v->pool, (const void *)phys, (unsigned long long)lo, (unsigned long long)n, (unsigned long long)at, errno); }
            }
            if (!alias) {   // a copy must not write through an older alias into another physical pool: fresh pages first
                if (!zero_pages(to + split, n - split)) { LOG("【红】virtual pool %p: reset of %#llx+%#llx failed (errno %d)", (void *)v->pool, (unsigned long long)(lo + split), (unsigned long long)(n - split), errno); return 0; }
                { extern void dm_hostwrite_log(uint64_t a, uint64_t n, uint32_t kind); dm_hostwrite_log((uint64_t)(uintptr_t)(to + split), n - split, 3); }
                memcpy(to + split, phys + split, n - split); atomic_fetch_add(&g_vp_copied, n - split);
                static _Atomic unsigned nc; if (atomic_fetch_add(&nc, 1) < 8) LOG("[nvn] virtual pool %p: %#llx+%#llx from %p copied, not aliased (physical pool %p flags %#x not on a memfd): textures re-read it, buffers see the copy",
                                                                         (void *)v->pool, (unsigned long long)(lo + split), (unsigned long long)(n - split), (const void *)(phys + split), (const void *)ph, ph->flags);
            }
            if (ops) {
                if (alias || split) { ops[*nops][0] = lo; ops[*nops][1] = alias ? n : split; ops[*nops][2] = (uint64_t)(uintptr_t)phys; ops[*nops][3] = 1; ++*nops; }
                if (!alias) { ops[*nops][0] = lo + split; ops[*nops][1] = n - split; ops[*nops][2] = (uint64_t)(uintptr_t)(phys + split); ops[*nops][3] = 2; ++*nops; }
            }
        }
    }
    if ((uint64_t)r->voff + r->size > v->len) { static _Atomic unsigned nb; if (!atomic_fetch_add(&nb, 1)) LOG("【红】virtual pool %p: request %#llx+%#llx beyond its host range %#llx: page table only (later cases not logged)", (void *)v->pool, (unsigned long long)r->voff, (unsigned long long)r->size, (unsigned long long)v->len); }
    if (split) { vpt_set(v, lo, split, phys, 1); vpt_set(v, lo + split, r->size - split, phys + split, 0); }
    else vpt_set(v, (uint64_t)r->voff, r->size, phys, alias);
    uint64_t end = (uint64_t)r->voff + r->size;
    if (phys && end >> 27 > v->top >> 27) LOG("[nvn] virtual pool %p: mapped up to %#llx", (void *)v->pool, (unsigned long long)end);
    if (phys && end > v->top) v->top = end;
    return 1;
}
// [ETERNAL route B 3.4] route B's nvnMemoryPoolMapVirtual (host/hle_etr_vkn_nonvn.c) and the HLE's (hle_nvn.c) run this host-memory code: with
// dm_nvn_sparse_notr set (3.1) it calls nothing of the translator (no sparse buffer ops).
NVNboolean nvn_sparse_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq);
NVNboolean nvn_sparse_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq) {
    pool_t *o = (pool_t *)p; const map_req *r = (const map_req *)rq;
    uint64_t c = atomic_fetch_add(&g_vp_calls, 1); atomic_fetch_add(&g_vp_reqs, (uint64_t)(n > 0 ? n : 0));
    if (!o->vp) { static int once; if (!once++) LOG("【红】MemoryPoolMapVirtual pool %p (flags %#x) has no host range: accepted, not backed", (void *)p, o->flags); return 1; }
    int ok = 1;
    // [ETERNAL] DM_GFX_ZC_VIRTUAL: what each request did goes to the engine's sparse buffer, under g_vp_mu so concurrent calls arrive in mapping order
    uint64_t opbuf[32][4]; int nops = 0; const int zcv = !dm_nvn_sparse_notr && nvn_hle_sparse_ops_on && nvn_hle_sparse_ops && nvn_hle_sparse_ops_on();   // [ETERNAL route B 3.1] no sparse buffer at notr
    pthread_mutex_lock(&g_vp_mu);
    for (int i = 0; i < n && ok; i++) {
        ok = vpool_map((struct vpool *)o->vp, &r[i], zcv ? opbuf : NULL, &nops);
        if (nops > 30 || (nops && (i + 1 == n || !ok))) { nvn_hle_sparse_ops(((struct vpool *)o->vp)->base, (const uint64_t (*)[4])opbuf, nops); nops = 0; }   // a request adds at most 2
    }
    pthread_mutex_unlock(&g_vp_mu);
    if (c < 8 || !(c & (c - 1)) || !ok)
        LOG("%s MemoryPoolMapVirtual pool %p, %d requests (calls %llu, requests %llu): aliased %.1f MB, copied %.1f MB, unmapped %.1f MB in total", ok ? "[nvn]" : "【红】", (void *)p, n,
            (unsigned long long)c + 1, (unsigned long long)atomic_load(&g_vp_reqs), atomic_load(&g_vp_aliased) / 1048576.0, atomic_load(&g_vp_copied) / 1048576.0, atomic_load(&g_vp_unmapped) / 1048576.0);
    return (NVNboolean)ok;
}
#ifndef DM_NO_TRANSLATOR   // [7.3б] the translator's engine queries (xbg_game.cpp)
// Engine queries (xbg_game.cpp, by host address): whether an address is in a virtual pool's host range, the mapping generation, whether
// [a, a+n) may have changed since gen / the dirty stamp (a mapping newer than gen, or a physical page behind it written after stamp),
// write protection of the physical pages behind it (before reading it), and the copy of the pages that are not aliased.
static struct vpool *vp_at(uint64_t a) {   // caller holds g_vp_mu
    for (int k = 0; k < g_nvp; k++) { struct vpool *v = g_vp[k]; if (a >= (uint64_t)(uintptr_t)v->base && a - (uint64_t)(uintptr_t)v->base < v->len) return v; }
    return NULL;
}
int nvn_sparse_at(const void *a) { pthread_mutex_lock(&g_vp_mu); int r = vp_at((uint64_t)(uintptr_t)a) != NULL; pthread_mutex_unlock(&g_vp_mu); return r; }
// [ETERNAL snap-reasons] diagnostics for the zero-copy miss counters (xbg_game.cpp zc::miss_note, sampled): what holds addr. 1 virtual pool host range, 2 physical (memfd) pool, 0 neither.
int nvn_pool_kind(const void *a) { uint64_t x = (uint64_t)(uintptr_t)a; int r = 0; pthread_mutex_lock(&g_vp_mu);
    if (vp_at(x)) r = 1; else for (int i = 0; i < g_nps; i++) if (x >= (uint64_t)(uintptr_t)g_ps[i].mem && x - (uint64_t)(uintptr_t)g_ps[i].mem < g_ps[i].size) { r = 2; break; }
    pthread_mutex_unlock(&g_vp_mu); return r; }
uint64_t nvn_sparse_gen(void) { return atomic_load(&g_vp_gen); }
int nvn_sparse_alias(uint64_t lo, uint64_t hi) {   // [lo, hi) overlaps a virtual pool's host range (its bytes change without a write to them)
    if (hi <= lo) return 0;
    int r = 0; pthread_mutex_lock(&g_vp_mu);
    for (int k = 0; k < g_nvp && !r; k++) { uint64_t b = (uint64_t)(uintptr_t)g_vp[k]->base; r = lo < b + g_vp[k]->len && b < hi; }
    pthread_mutex_unlock(&g_vp_mu); return r;
}
// Runs of consecutive physical pages behind [a, a+n): fn on each (nonzero stops the walk and is returned), or 1 at the first page mapped
// after gen (gen ~0 = do not look). A run never spans two dirty-tracked ranges (physical pools adjacent in memory)
static int vpt_walk(const void *ap, uint64_t n, uint64_t gen, int (*fn)(const uint8_t *, uint64_t, uint64_t), uint64_t arg) {
    uint64_t a = (uint64_t)(uintptr_t)ap;
    pthread_mutex_lock(&g_vp_mu); struct vpool *v = vp_at(a); int r = 0;
    if (!v) { pthread_mutex_unlock(&g_vp_mu); return 1; }
    const uint8_t *rs = NULL, *re = NULL; uint64_t o = a - (uint64_t)(uintptr_t)v->base;
    for (uint64_t at = o & ~0xFFFull; at < o + n && at < v->size && !r; at += 0x1000) {
        const vpte *e = vpt_get(v, at);
        if (!e) { at |= (2u << 20) - 1; at -= 0xFFF; continue; }   // a leaf never mapped: skip its 2 MB
        if (gen != ~0ull && e->gen > gen) { r = 1; break; }
        if (!e->phys) continue;
        if (rs && e->phys == re && nvn_dirty_tracked(rs, (size_t)(re - rs) + 0x1000)) { re += 0x1000; continue; }
        if (rs) r = fn(rs, (uint64_t)(re - rs), arg);
        rs = e->phys; re = rs + 0x1000;
    }
    if (!r && rs) r = fn(rs, (uint64_t)(re - rs), arg);
    pthread_mutex_unlock(&g_vp_mu); return r;
}
static int run_written(const uint8_t *p, uint64_t n, uint64_t stamp) { return nvn_dirty_since(p, n, stamp); }
static int run_protect(const uint8_t *p, uint64_t n, uint64_t unused) { (void)unused; nvn_dirty_protect(p, n); return 0; }
int nvn_sparse_since(const void *a, uint64_t n, uint64_t gen, uint64_t stamp) { return vpt_walk(a, n, gen, run_written, stamp); }
void nvn_sparse_protect(const void *a, uint64_t n) { vpt_walk(a, n, ~0ull, run_protect, 0); }
#endif
// [ETERNAL] bindless-events. The virtual host ranges (out[i][0], out[i][1] = address, bytes) that map physical pages of [p, p+n):
// the count, or -1 when it is not known (a page with three users, or more than cap ranges): the caller then treats all textures of
// virtual pools as changed. Pages outside every memfd-backed physical pool have no users.
int nvn_sparse_phys_users(const void *pp, uint64_t n, uint64_t (*out)[2], int cap) {
    int cnt = 0, rc = 0; const uint64_t lo = (uint64_t)(uintptr_t)pp & ~0xFFFull, hi = (uint64_t)(uintptr_t)pp + n;
    pthread_mutex_lock(&g_vp_mu);
    // only the part inside each physical pool is walked: an event can name a huge virtual range (a whole pool mapped / unmapped), which no pool holds
    for (int i = 0; i < g_nps && !rc; i++) {
        const uint64_t b = (uint64_t)(uintptr_t)g_ps[i].mem, e = b + g_ps[i].size;
        if (!g_ps[i].rev || hi <= b || e <= lo) continue;
        for (uint64_t a = lo > b ? lo : b; a < hi && a < e && !rc; a += 0x1000) {
            const uint64_t *s = g_ps[i].rev + ((a - b) >> 12); if (!*s) continue;
            if (*s & REV_OVF) { rc = -1; break; }
            for (int k = 0; k < 2; k++) {
                uint64_t vp = (*s >> (29 * k)) & REV_MASK; if (!vp) continue;
                uint64_t va = (vp - 1) << 12;
                if (cnt && out[cnt - 1][0] + out[cnt - 1][1] == va) { out[cnt - 1][1] += 0x1000; continue; }
                if (cnt >= cap) { rc = -1; break; }
                out[cnt][0] = va; out[cnt][1] = 0x1000; cnt++;
            }
        }
    }
    pthread_mutex_unlock(&g_vp_mu); return rc ? rc : cnt;
}
#ifndef DM_NO_TRANSLATOR   // [7.3б] the translator's engine queries (xbg_game.cpp)
// [ETERNAL] bindless-events. Every mapped page behind the texture [a, a+n) of a virtual pool is reachable from its physical page (the
// reverse map names it) and dirty-tracked without a broken range: a CPU write to it reaches the event ring and the texture is found
// again from it. Unmapped pages need nothing (a mapping change publishes an event of its own).
int nvn_sparse_cov(const void *ap, uint64_t n) {
    uint64_t a = (uint64_t)(uintptr_t)ap; int ok = 1;
    pthread_mutex_lock(&g_vp_mu); struct vpool *v = vp_at(a);
    if (!v) { pthread_mutex_unlock(&g_vp_mu); return 0; }
    uint64_t o = a - (uint64_t)(uintptr_t)v->base;
    if (o + n > v->len || o + n > v->size) ok = 0;
    for (uint64_t at = o & ~0xFFFull; ok && at < o + n; at += 0x1000) {
        const vpte *e = vpt_get(v, at);
        if (!e) { at |= (2u << 20) - 1; at -= 0xFFF; continue; }   // a leaf never mapped: skip its 2 MB
        if (!e->phys) continue;
        const uint64_t *s = rev_slot(e->phys);
        ok = s && rev_has(*s, (uint64_t)(uintptr_t)(v->base + at) >> 12) && nvn_dirty_event_safe(e->phys, 0x1000);
    }
    pthread_mutex_unlock(&g_vp_mu); return ok;
}
uint64_t nvn_sparse_refresh(const void *ap, uint64_t n) {   // copied (not aliased) pages of [a, a+n) re-read from their physical pages -> bytes copied
    uint64_t a = (uint64_t)(uintptr_t)ap, done = 0;
    pthread_mutex_lock(&g_vp_mu); struct vpool *v = vp_at(a);
    for (uint64_t o = v ? (a - (uint64_t)(uintptr_t)v->base) & ~0xFFFull : 0, end = v ? a - (uint64_t)(uintptr_t)v->base + n : 0; v && o < end && o < v->len && o < v->size; o += 0x1000) {
        const vpte *e = vpt_get(v, o);
        if (!e) { o |= (2u << 20) - 1; o -= 0xFFF; continue; }
        if (e->phys && !e->alias) { memcpy(v->base + o, e->phys, 0x1000); done += 0x1000; }
    }
    pthread_mutex_unlock(&g_vp_mu); return done;
}
#endif
#endif
