// [ETERNAL route B] Memory pools and the page map of virtual pools (vkn_pool.h; plan 3.5, package 1.3). No game addresses.
// Thread safety: one mutex (g_mu) for creation, release, borrowing and collection; lookups (vkn_pool_find / _resolve / _by_slot) and
// the page map are lock-free: a sorted snapshot of the live pools (published by a seq_cst exchange), a slot table, atomic 64-bit page
// entries. Reclamation: every lookup counts itself in g_readers ([3.14] in its thread's slot) while it reads a snapshot or a pool record; a released pool and a
// replaced snapshot are freed once VKN_POOL_GRACE_MS passed (callers keep a returned pointer that long at most) AND no lookup is in
// flight at the moment collect looks (a lookup that started later sees the new snapshot / the cleared slot).
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_pool.h"
#include "vkn_policy.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>   // [3.4] the dma-buf of an AHardwareBuffer (recv_fd)
#include <unistd.h>
#ifdef __ANDROID__
#include <android/hardware_buffer.h>   // [3.4] VKN_SHARED_AHB
#include <vulkan/vulkan_android.h>
#endif

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { SLOTS = 1 << 16, VP_LEAF = 512 };
#define HV VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
#define HC VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
#define CA VK_MEMORY_PROPERTY_HOST_CACHED_BIT
#define DL VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
static const VkBufferUsageFlags k_usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;

const char *vkn_pool_use_name(int use) {
    static const char *const n[VKN_PU_N] = {"readback", "signalled", "stream", "device"};
    return use >= 0 && use < VKN_PU_N ? n[use] : "?";
}

// ---- the memory type of a use ----
static int pick(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    avoid |= VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT | VK_MEMORY_PROPERTY_PROTECTED_BIT;
    for (uint32_t i = 0; i < mp->memoryTypeCount && i < 32; i++) {
        const VkMemoryPropertyFlags f = mp->memoryTypes[i].propertyFlags;
        if ((bits >> i & 1) && (f & want) == want && !(f & avoid)) return (int)i;
    }
    return -1;
}
int vkn_pool_pick_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, int family, int use, int cached) {
    typedef struct { VkMemoryPropertyFlags want, avoid; } cand;
    static const cand readback[] = {{HV | HC | CA, 0}, {HV | HC, 0}};
    static const cand signalled[] = {{HV | CA | HC, 0}, {HV | CA, 0}, {HV | HC, 0}};
    static const cand stream_cached[] = {{DL | HV | HC | CA, 0}, {HV | HC | CA, 0}, {DL | HV | HC, 0}, {HV | HC, 0}};
    static const cand stream_wc[] = {{DL | HV | HC, CA}, {HV | HC, CA}, {DL | HV | HC, 0}, {HV | HC, 0}};
    static const cand device[] = {{DL | HV | HC, CA}, {DL | HV | HC, 0}, {HV | HC, 0}};
    const cand *c; int n;
    switch (use) {
    case VKN_PU_READBACK: c = readback; n = 2; break;
    case VKN_PU_SIGNALLED: c = signalled; n = 3; break;
    case VKN_PU_STREAM: if (cached < 0 ? family == VKN_FAM_ADRENO : cached) { c = stream_cached; n = 4; } else { c = stream_wc; n = 4; } break;
    case VKN_PU_DEVICE: c = device; n = 3; break;
    default: return -1;
    }
    if (!mp) return -1;
    for (int i = 0; i < n; i++) { const int t = pick(mp, bits, c[i].want, c[i].avoid); if (t >= 0) return t; }
    return -1;
}

// ---- state ----
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_type[VKN_PU_N] = {-1, -1, -1, -1}, g_coh[VKN_PU_N], g_inited;
static uint64_t g_addr_limit, g_atom = 64, g_page = 4096;
static uint32_t g_max_allocs = 2048, g_allocs, g_bits, g_grace_ms = VKN_POOL_GRACE_MS; static int g_devaddr, g_cond;   // g_cond: [2.6] cfg.cond_render
// [pool fix 2] placed mappings (VK_EXT_map_memory_placed; the NDK headers predate it: its numbers are spelled out here)
#define VKN_ST_MEMORY_MAP_PLACED_INFO_EXT ((VkStructureType)1000272002)
enum { VKN_MEMORY_MAP_PLACED_BIT_EXT = 0x1, VKN_MEMORY_UNMAP_RESERVE_BIT_EXT = 0x1 };
typedef struct { VkStructureType sType; const void *pNext; void *pPlacedAddress; } vkn_map_placed_info;
static PFN_vkMapMemory2KHR g_map2; static PFN_vkUnmapMemory2KHR g_unmap2; static int g_placed;
// [pool fix 2, bisect] DM_VK_NATIVE_POOL_EXPORT: pool memory exportable as a dma-buf (buffers declare the handle type, as the spec asks)
static int g_export;
static const VkExternalMemoryBufferCreateInfo g_xbuf = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
static const void *buf_pnext(void) { return g_export ? &g_xbuf : NULL; }
typedef struct { VkExportMemoryAllocateInfo ex; VkMemoryAllocateFlagsInfo fl; } mem_chain;
static const void *mem_pnext(mem_chain *c, int devaddr) {
    c->fl = (VkMemoryAllocateFlagsInfo){.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    c->ex = (VkExportMemoryAllocateInfo){.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = devaddr ? &c->fl : NULL, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    return g_export ? (const void *)&c->ex : devaddr ? (const void *)&c->fl : NULL;
}
static vkn_pool *g_slot[SLOTS]; static uint16_t g_gen[SLOTS]; static uint32_t g_cursor = 1;
static vkn_pool **g_live; static uint32_t g_nlive, g_caplive;
static vkn_pool *g_pending;
typedef struct snap_ent { uintptr_t lo, hi; vkn_pool *p; } snap_ent;
typedef struct snap { uint32_t n; uint64_t dead_ns; struct snap *next; snap_ent e[]; } snap;
static snap *g_snap, *g_old_snaps; static uint32_t g_readers;
// [3.14 26.11] the reader count per thread (С5: the shared g_readers was 2 of the 6-7 atomic operations on lines three recording threads
// share, per lookup): a thread's own slot on its own cache line, set by a seq_cst store and cleared by a release store (one writer: no
// read-modify-write); collect reads every slot seq_cst after its snapshot exchange (the Dekker pair of publish / rd_enter: a lookup whose slot
// collect saw empty loads the newer snapshot). A slot goes back to the free list when its thread ends; more threads than slots share the
// old global count. DM_VK_NATIVE_POOL_RD=0 (vkn_pool_set_rd_local): every lookup on the global count, as before.
enum { RD_SLOTS = 128 };
static struct { uint32_t n, used; uint8_t pad[56]; } g_rd[RD_SLOTS] __attribute__((aligned(64)));
static uint32_t g_rd_hi;   // slots ever handed out (collect scans [0, g_rd_hi))
static int g_rd_local = 1;
static pthread_key_t g_rd_key; static pthread_once_t g_rd_once = PTHREAD_ONCE_INIT;
static __thread int t_rd = -1;   // this thread's slot; -2 = none (the global count)
static void rd_free(void *p) { const int i = (int)(intptr_t)p - 1; if (i >= 0 && i < RD_SLOTS) __atomic_store_n(&g_rd[i].used, 0, __ATOMIC_RELEASE); }
static void rd_key_make(void) { if (pthread_key_create(&g_rd_key, rd_free)) g_rd_local = 0; }
static int rd_take(void) {
    pthread_once(&g_rd_once, rd_key_make);
    if (!__atomic_load_n(&g_rd_local, __ATOMIC_RELAXED)) return -2;
    for (int i = 0; i < RD_SLOTS; i++) {
        uint32_t z = 0;
        if (__atomic_load_n(&g_rd[i].used, __ATOMIC_RELAXED) || !__atomic_compare_exchange_n(&g_rd[i].used, &z, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) continue;
        uint32_t hi = __atomic_load_n(&g_rd_hi, __ATOMIC_RELAXED);
        while (hi < (uint32_t)i + 1 && !__atomic_compare_exchange_n(&g_rd_hi, &hi, (uint32_t)i + 1, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {}
        if (pthread_setspecific(g_rd_key, (void *)(intptr_t)(i + 1))) { __atomic_store_n(&g_rd[i].used, 0, __ATOMIC_RELEASE); return -2; }
        return i;
    }
    return -2;
}
static inline void rd_enter(void) {
    if (__builtin_expect(t_rd == -1, 0)) t_rd = rd_take();
    if (t_rd >= 0) { uint32_t *n = &g_rd[t_rd].n; __atomic_store_n(n, __atomic_load_n(n, __ATOMIC_RELAXED) + 1, __ATOMIC_SEQ_CST); }
    else __atomic_add_fetch(&g_readers, 1, __ATOMIC_SEQ_CST);
}
static inline void rd_exit(void) {
    if (t_rd >= 0) { uint32_t *n = &g_rd[t_rd].n; __atomic_store_n(n, __atomic_load_n(n, __ATOMIC_RELAXED) - 1, __ATOMIC_RELEASE); }
    else __atomic_sub_fetch(&g_readers, 1, __ATOMIC_RELEASE);
}
static int rd_quiet(void) {   // no lookup in flight anywhere (seq_cst loads: after the caller's snapshot exchange)
    if (__atomic_load_n(&g_readers, __ATOMIC_SEQ_CST)) return 0;
    const uint32_t hi = __atomic_load_n(&g_rd_hi, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; i < hi && i < RD_SLOTS; i++) if (__atomic_load_n(&g_rd[i].n, __ATOMIC_SEQ_CST)) return 0;
    return 1;
}
void vkn_pool_set_rd_local(int on) { __atomic_store_n(&g_rd_local, on ? 1 : 0, __ATOMIC_RELAXED); }
// [3.14 26.11] the generation of the lookup map: bumped by every change a cached lookup could miss (a snapshot published = a pool made /
// released; a page-map change; a virtual pool destroyed; the owner's own range table: vkn_pool_map_bump). A cache of "this range resolves
// to (buffer, offset)" is valid while the generation is the one it was filled under (dm/host/hle_etr_vkn_pool.c etr_vkn_lk).
static uint64_t g_map_gen = 1;
// [3.14б 27.11] pools gone (a slot cleared): the virtual pools' run tables (vkn_vpool_run_full) hold while it stays
static uint64_t g_pool_dead;
void vkn_pool_map_bump(void) { __atomic_add_fetch(&g_map_gen, 1, __ATOMIC_ACQ_REL); }
uint64_t vkn_pool_map_gen(void) { return __atomic_load_n(&g_map_gen, __ATOMIC_ACQUIRE); }
// [3.14 26.11] the page-map resolver's counters per thread (they were relaxed read-modify-writes of g_st, per lookup, from three threads)
#include "vkn_tcnt.h"
enum { TC_VR_ONE, TC_VR_SPLIT, TC_VR_UNMAPPED, TC_VR_STALE, TC_VR_RUNS, TC_VR_JOINED, TC_VR_TAB, TC_VR_TAB_BUSY, TC_VR_TAB_BUILD };   // [3.14б] the run tables: answers, lookups that walked, builds
static vkn_tc_reg g_tc = VKN_TC_REG_INIT; static __thread uint64_t *t_tc;
#define TCA(id, v) vkn_tc_add(&g_tc, &t_tc, (id), (v))
static vkn_pool_stats g_st;   // counters under g_mu; the lock-free ones with __atomic

#define ADD(f, v) __atomic_add_fetch(&g_st.f, (v), __ATOMIC_RELAXED)
static uint64_t page_size(void) { const long p = sysconf(_SC_PAGESIZE); return p > 0 ? (uint64_t)p : 4096; }
static uint64_t up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }
static uint64_t pow2_up(uint64_t v) { uint64_t p = 1; while (p < v) p <<= 1; return p; }

static int cmp_ent(const void *a, const void *b) { const snap_ent *x = a, *y = b; return x->lo < y->lo ? -1 : x->lo > y->lo; }
// [5.5f.7 2.12] (review 23) 0 = the snapshot of g_live published; -1 = no memory for it (the previous one stays: the caller decides)
static int publish(void) {   // under g_mu
    snap *s = (snap *)malloc(sizeof *s + sizeof(snap_ent) * (g_nlive ? g_nlive : 1));
    if (!s) return -1;
    s->n = g_nlive; s->dead_ns = 0; s->next = NULL;
    for (uint32_t i = 0; i < g_nlive; i++) s->e[i] = (snap_ent){(uintptr_t)g_live[i]->cpu, (uintptr_t)g_live[i]->cpu + g_live[i]->size, g_live[i]};
    qsort(s->e, s->n, sizeof *s->e, cmp_ent);
    snap *old = __atomic_exchange_n(&g_snap, s, __ATOMIC_SEQ_CST);
    vkn_pool_map_bump();   // [3.14]
    if (old) { old->dead_ns = vkn_now_ns(); old->next = g_old_snaps; g_old_snaps = old; }
    return 0;
}
// [5.5f.7 2.12] (review 23) p leaves what the readers see, whatever memory there is: a new snapshot without it, or - none to be had - its
// entry of the published one cleared in place (one pointer store: a lookup reads the pool or NULL; one that read the pool before is in flight,
// and the collect frees nothing while one is). Either way the map's generation moves (cached answers drop) BEFORE p may be freed.
static void unpublish(vkn_pool *p) {   // under g_mu, p already out of g_live
    if (!publish()) return;
    snap *s = __atomic_load_n(&g_snap, __ATOMIC_SEQ_CST);
    for (uint32_t i = 0; s && i < s->n; i++) if (__atomic_load_n(&s->e[i].p, __ATOMIC_RELAXED) == p) __atomic_store_n(&s->e[i].p, NULL, __ATOMIC_SEQ_CST);
    vkn_pool_map_bump();
    g_st.snap_nomem++;
    vkn_logf(RED "pool: no memory for the lookup snapshot: the released pool's entry cleared in place");
}
static int slot_take(vkn_pool *p) {   // under g_mu
    for (uint32_t k = 0; k < SLOTS - 1; k++) {
        const uint32_t i = g_cursor; g_cursor = g_cursor + 1 < SLOTS ? g_cursor + 1 : 1;
        if (g_slot[i]) continue;
        if (!++g_gen[i]) g_gen[i] = 1;
        p->slot = i | (uint32_t)g_gen[i] << 16;
        __atomic_store_n(&g_slot[i], p, __ATOMIC_SEQ_CST);
        return 0;
    }
    return -1;
}
static int live_add(vkn_pool *p) {   // under g_mu
    if (g_nlive == g_caplive) {
        const uint32_t c = g_caplive ? g_caplive * 2 : 256; vkn_pool **n = (vkn_pool **)realloc(g_live, sizeof *n * c);
        if (!n) return -1;
        g_live = n; g_caplive = c;
    }
    if (slot_take(p)) return -1;
    g_live[g_nlive] = p; __atomic_store_n(&g_nlive, g_nlive + 1, __ATOMIC_RELAXED);   // (read lock-free by vkn_pool_count / _borrow)
    if (publish()) {   // [5.5f.7 2.12] (review 23) no snapshot with it: refused (the callers give everything back) - not a live pool nobody finds
        __atomic_store_n(&g_nlive, g_nlive - 1, __ATOMIC_RELAXED);
        __atomic_store_n(&g_slot[p->slot & 0xffff], NULL, __ATOMIC_SEQ_CST);
        g_st.snap_nomem++;
        vkn_logf(RED "pool: no memory for the lookup snapshot: the new pool refused");
        return -1;
    }
    return 0;
}

// ---- init: a type per use, self-tested ----
static void destroy_mem(const vkn_dev *d, VkBuffer b, VkDeviceMemory m) { if (b) vkDestroyBuffer(d->dev, b, NULL); if (m) vkFreeMemory(d->dev, m, NULL); }
// [pool fix 2] map m at `at` (MAP_FIXED over whatever is there); 0 = ok
static int map_placed(const vkn_dev *d, VkDeviceMemory m, void *at) {
    const vkn_map_placed_info pi = {.sType = VKN_ST_MEMORY_MAP_PLACED_INFO_EXT, .pPlacedAddress = at};
    const VkMemoryMapInfoKHR mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_MAP_INFO_KHR, .pNext = &pi, .flags = VKN_MEMORY_MAP_PLACED_BIT_EXT, .memory = m, .offset = 0, .size = VK_WHOLE_SIZE};
    void *cpu = NULL;
    return g_map2 && g_map2(d->dev, &mi, &cpu) == VK_SUCCESS && cpu == at ? 0 : -1;
}
// [pool fix 2] take a placed mapping away: the driver leaves a PROT_NONE reservation over it (no gap another mmap could take), then the
// owner's pages come back as private anonymous read / write zero pages (what an allocator's fresh pages are). 0 = ok.
static int unplace(const vkn_dev *d, VkDeviceMemory m, void *at, uint64_t room) {
    const VkMemoryUnmapInfoKHR ui = {.sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, .flags = VKN_MEMORY_UNMAP_RESERVE_BIT_EXT, .memory = m};
    const int r1 = g_unmap2 && m ? (int)g_unmap2(d->dev, &ui) : 0;
    const int r2 = mmap(at, room, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == at ? 0 : -1;
    if (r1 || r2) vkn_logf(RED "pool: taking the placed mapping %p+%#llx away: unmap %d, private pages back %s", at, (unsigned long long)room, r1, r2 ? "FAILED" : "ok");
    return r1 || r2 ? -1 : 0;
}
// [pool fix 2] the length of the mapping that starts at `at` (/proc/self/maps; 0 = none)
static uint64_t vma_len(const void *at) {
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return 0;
    char line[512]; uint64_t len = 0; unsigned long lo, hi;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo == (unsigned long)(uintptr_t)at) { len = hi - lo; break; }
    fclose(f);
    return len;
}
// [pool fix 2] does a placed mapping of memory type `type` cover exactly the allocation's pages? (The driver maps its own allocation size,
// which a kernel may round up: the mapping would then run over the owner's neighbouring memory.) A few sizes, each placed into a
// reservation of its own and measured in /proc/self/maps.
static int placed_probe(const vkn_dev *d, uint32_t type, char *why, size_t whyn) {
    static const uint64_t sizes[] = {4096, 20480, 65536, 69632, 1u << 20, (1u << 20) + 4096, (3u << 20) + 4096};
    const uint64_t pg = g_page, slack = 4u << 20;
    for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0]; k++) {
        VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; const char *w = NULL; uint64_t room = 0, len = 0; int mapped = 0;
        const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = buf_pnext(), .size = sizes[k], .usage = k_usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        if (vkCreateBuffer(d->dev, &bi, NULL, &b) != VK_SUCCESS) { b = VK_NULL_HANDLE; w = "buffer"; }
        VkMemoryRequirements mr = {0}; if (!w) vkGetBufferMemoryRequirements(d->dev, b, &mr);
        mem_chain mc; const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = mem_pnext(&mc, 0), .allocationSize = mr.size, .memoryTypeIndex = type};
        if (!w && vkAllocateMemory(d->dev, &ai, NULL, &m) != VK_SUCCESS) { m = VK_NULL_HANDLE; w = "allocation"; }
        room = up(mr.size, pg);
        uint8_t *r = w ? (uint8_t *)MAP_FAILED : (uint8_t *)mmap(NULL, room + slack, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (!w && r == MAP_FAILED) w = "reservation";
        if (!w) { if (map_placed(d, m, r)) w = "placed map"; else mapped = 1; }
        if (!w) { len = vma_len(r); if (len != room) w = "mapping length"; }
        if (mapped) { const VkMemoryUnmapInfoKHR ui = {.sType = VK_STRUCTURE_TYPE_MEMORY_UNMAP_INFO_KHR, .flags = VKN_MEMORY_UNMAP_RESERVE_BIT_EXT, .memory = m}; g_unmap2(d->dev, &ui); }
        if (r != MAP_FAILED) munmap(r, room + slack);
        destroy_mem(d, b, m);
        if (w) { snprintf(why, whyn, "probe: %s (buffer %llu bytes: allocation %llu, pages %llu, mapping %llu)", w, (unsigned long long)sizes[k], (unsigned long long)mr.size,
                          (unsigned long long)room, (unsigned long long)len); return -1; }
    }
    return 0;
}
int vkn_pool_placed_on(void) { return g_placed; }
static uint32_t g_failed_types, g_alias_runs, g_alias_own_only;   // [2.11] the last init's self-test results
uint32_t vkn_pool_failed_types(void) { return g_failed_types; }
int vkn_pool_export_on(void) { return g_export; }
void vkn_pool_alias_counts(uint32_t *runs, uint32_t *own_only) { if (runs) *runs = __atomic_load_n(&g_alias_runs, __ATOMIC_RELAXED); if (own_only) *own_only = __atomic_load_n(&g_alias_own_only, __ATOMIC_RELAXED); }
int vkn_pool_selftest_type(uint32_t type, int gpu, uint32_t addr_bits, const char **why) {
    const vkn_dev *d = vkn_device(); const char *w = NULL;
    if (!d) { *why = "no device"; return -1; }
    // [2.11] gpu >= 2: + the second-buffer test (vkn_pool_st.c) on its own 64 KB at offset 128 KB of the same allocation
    const uint64_t pg = page_size(), N = (gpu >= 2 ? 192u : 128u) << 10, T = 64u << 10, AT = 128u << 10;
    VkBuffer b = VK_NULL_HANDLE, rb = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE, rm = VK_NULL_HANDLE; void *cpu = NULL, *rcpu = NULL;
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = buf_pnext(), .size = N, .usage = k_usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(d->dev, &bi, NULL, &b) != VK_SUCCESS) { b = VK_NULL_HANDLE; w = "buffer creation failed"; goto out; }
    VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, b, &mr);
    if (!(mr.memoryTypeBits >> type & 1)) { w = "type not allowed for buffers"; goto out; }
    mem_chain mc; const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = mem_pnext(&mc, 0), .allocationSize = mr.size, .memoryTypeIndex = type};
    if (vkAllocateMemory(d->dev, &ai, NULL, &m) != VK_SUCCESS) { m = VK_NULL_HANDLE; w = "allocation failed"; goto out; }
    if (vkBindBufferMemory(d->dev, b, m, 0) != VK_SUCCESS) { w = "bind failed"; goto out; }
    if (vkMapMemory(d->dev, m, 0, VK_WHOLE_SIZE, 0, &cpu) != VK_SUCCESS || !cpu) { cpu = NULL; w = "map failed"; goto out; }
    if (addr_bits && addr_bits < 64 && (uint64_t)(uintptr_t)cpu + N > (1ull << addr_bits)) { w = "mapping above the address limit"; goto out; }
    uint8_t *p = (uint8_t *)up((uint64_t)(uintptr_t)cpu, pg); const uint64_t at = (uint64_t)(uintptr_t)p - (uint64_t)(uintptr_t)cpu;
    if (at + T > N) { w = "mapping too unaligned"; goto out; }
    if (mprotect(p, T, PROT_READ) || mprotect(p, T, PROT_READ | PROT_WRITE)) { w = "mprotect of the mapping refused (the dirty tracker needs it)"; goto out; }
    const int coherent = !!(d->mem.memoryTypes[type].propertyFlags & HC);
    uint32_t *u = (uint32_t *)p;
    for (uint32_t i = 0; i < T / 4; i++) u[i] = i * 2654435761u;
    for (uint32_t i = 0; i < T / 4; i++) if (u[i] != i * 2654435761u) { w = "CPU read-back differs"; goto out; }
    if (gpu) {
        // the read-back buffer: its own small coherent allocation (not the core's staging arena: no 16 MB chunk left behind)
        const VkBufferCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = T / 2, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        if (vkCreateBuffer(d->dev, &ri, NULL, &rb) != VK_SUCCESS) { rb = VK_NULL_HANDLE; w = "no read-back buffer"; goto out; }
        VkMemoryRequirements rr; vkGetBufferMemoryRequirements(d->dev, rb, &rr);
        const int rt = vkn_mem_type(rr.memoryTypeBits, HV | HC, CA);
        const VkMemoryAllocateInfo rai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = rr.size, .memoryTypeIndex = (uint32_t)(rt < 0 ? 0 : rt)};
        if (rt < 0 || vkAllocateMemory(d->dev, &rai, NULL, &rm) != VK_SUCCESS) { rm = VK_NULL_HANDLE; w = "no read-back memory"; goto out; }
        if (vkBindBufferMemory(d->dev, rb, rm, 0) != VK_SUCCESS || vkMapMemory(d->dev, rm, 0, VK_WHOLE_SIZE, 0, &rcpu) != VK_SUCCESS || !rcpu) { w = "read-back map failed"; goto out; }
        for (uint32_t round = 0; round < 2 && !w; round++) {
            for (uint32_t i = 0; i < T / 8; i++) u[i] = (i ^ round * 0x9e3779b9u) * 2246822519u + round;
            const VkMappedMemoryRange r = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = m, .offset = 0, .size = VK_WHOLE_SIZE};
            if (!coherent) vkFlushMappedMemoryRanges(d->dev, 1, &r);
            VkCommandBuffer cb = vkn_once_begin(); if (!cb) { w = "no command buffer"; break; }
            const VkBufferCopy c = {.srcOffset = at, .dstOffset = 0, .size = T / 2};
            vkCmdCopyBuffer(cb, b, rb, 1, &c);
            vkCmdFillBuffer(cb, b, at + T / 2, T / 2, 0xa5a5a5a5u ^ round);
            const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
            if (vkn_once_end(cb)) { w = "submit or wait failed"; break; }
            if (!coherent) vkInvalidateMappedMemoryRanges(d->dev, 1, &r);
            const uint32_t *g = (const uint32_t *)rcpu;
            for (uint32_t i = 0; i < T / 8; i++) if (g[i] != (i ^ round * 0x9e3779b9u) * 2246822519u + round) { w = "the GPU read stale CPU writes"; break; }
            for (uint32_t i = T / 8; i < T / 4 && !w; i++) if (u[i] != (0xa5a5a5a5u ^ round)) { w = "the CPU read stale GPU writes"; break; }
        }
    }
    if (gpu >= 2 && !w) {   // [2.11] CPU writes -> the GPU reads through a SECOND VkBuffer over this memory (copy, uniform, storage), 4 rounds
        const char *aw = NULL; char note[160];
        const int r = vkn_pool_alias_test(b, m, AT, (uint8_t *)cpu + AT, type, coherent, g_export, 4, note, sizeof note, &aw);
        if (r < 0) w = aw;
        __atomic_add_fetch(&g_alias_runs, 1, __ATOMIC_RELAXED); if (r > 0) __atomic_add_fetch(&g_alias_own_only, 1, __ATOMIC_RELAXED);
        if (r > 0 && note[0]) vkn_logf("pool memory type %u: %s", type, note);
    }
out:
    destroy_mem(d, rb, rm);
    destroy_mem(d, b, m);
    *why = w;
    return w ? -1 : 0;
}
int vkn_pool_cond_usage(void) { return g_cond; }
int vkn_pool_init(const vkn_pool_cfg *cfg) {
    const vkn_dev *d = vkn_device();
    if (!d) { vkn_logf(RED "pool: no Vulkan device: route B pools off (the engine's own memory stays)"); return -1; }
    pthread_mutex_lock(&g_mu);
    g_page = page_size(); g_atom = d->props.limits.nonCoherentAtomSize ? d->props.limits.nonCoherentAtomSize : 64;
    g_addr_limit = cfg->addr_bits && cfg->addr_bits < 64 ? 1ull << cfg->addr_bits : 0;
    g_devaddr = cfg->device_address;
    g_cond = cfg->cond_render;
    g_max_allocs = cfg->max_allocs ? cfg->max_allocs : (d->props.limits.maxMemoryAllocationCount ? d->props.limits.maxMemoryAllocationCount / 2 : 2048);
    pthread_mutex_unlock(&g_mu);
    VkBuffer probe; uint32_t bits = 0;
    g_export = cfg->export_dmabuf;   // [pool fix 2, bisect] (before the self-tests: they allocate as the pools will)
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = buf_pnext(), .size = 65536, .usage = k_usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(d->dev, &bi, NULL, &probe) == VK_SUCCESS) { VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, probe, &mr); bits = mr.memoryTypeBits; vkDestroyBuffer(d->dev, probe, NULL); }
    char all[256] = {0}; size_t o = 0;
    for (uint32_t t = 0; t < d->mem.memoryTypeCount && o + 24 < sizeof all; t++) o += (size_t)snprintf(all + o, sizeof all - o, " %u:%#x%s", t, (unsigned)d->mem.memoryTypes[t].propertyFlags, bits >> t & 1 ? "*" : "");
    const int cached = cfg->cached < 0 ? cfg->family == VKN_FAM_ADRENO : cfg->cached;
    vkn_logf("pool memory: family %s, stream %s (%s), self-test %s, mappings below %s; types (1 dev-local 2 host-visible 4 coherent 8 cached, * buffers)%s",
             vkn_policy_family_name(cfg->family), cached ? "cached" : "write-combined", cfg->cached < 0 ? "family default" : "DM_VK_NATIVE_POOL_CACHED",
             cfg->selftest >= 3 ? "CPU + GPU + second buffer" : cfg->selftest >= 2 ? "CPU + GPU" : cfg->selftest ? "CPU" : "off", cfg->addr_bits ? (cfg->addr_bits == 40 ? "2^40" : "the limit") : "anywhere", all);
    uint32_t failed = 0; int any = 0, passed_type[32] = {0};
    g_failed_types = 0; __atomic_store_n(&g_alias_runs, 0, __ATOMIC_RELAXED); __atomic_store_n(&g_alias_own_only, 0, __ATOMIC_RELAXED);   // [2.11]
    for (int use = 0; use < VKN_PU_N; use++) {
        int t = -1; const char *why = NULL;
        for (;;) {
            t = vkn_pool_pick_type(&d->mem, bits & ~failed, cfg->family, use, cfg->cached);
            if (t < 0) break;
            if (!cfg->selftest || passed_type[t]) break;
            if (!vkn_pool_selftest_type((uint32_t)t, cfg->selftest >= 3 ? 2 : cfg->selftest >= 2, cfg->addr_bits, &why)) { passed_type[t] = 1; break; }
            vkn_logf(RED "pool memory type %d (flags %#x) failed its self-test: %s; next candidate", t, (unsigned)d->mem.memoryTypes[t].propertyFlags, why);
            failed |= 1u << t; g_failed_types = failed;
        }
        pthread_mutex_lock(&g_mu);
        g_type[use] = t; g_coh[use] = t >= 0 && (d->mem.memoryTypes[t].propertyFlags & HC);
        pthread_mutex_unlock(&g_mu);
        any |= t >= 0;
        if (t < 0) vkn_logf(RED "pool memory for %s pools: no usable type: those pools keep the engine's own memory", vkn_pool_use_name(use));
        else vkn_logf("pool memory for %s pools: type %d flags %#x (%s, %s)", vkn_pool_use_name(use), t, (unsigned)d->mem.memoryTypes[t].propertyFlags,
                      d->mem.memoryTypes[t].propertyFlags & CA ? "cached" : "write-combined", g_coh[use] ? "coherent" : "flushed on the engine's signal");
    }
    // [pool fix 2] placed mappings: the entry points of VK_KHR_map_memory2, then the probe per memory type in use
    g_placed = 0;
    if (cfg->placed && any) {
        g_map2 = (PFN_vkMapMemory2KHR)vkGetDeviceProcAddr(d->dev, "vkMapMemory2KHR"); g_unmap2 = (PFN_vkUnmapMemory2KHR)vkGetDeviceProcAddr(d->dev, "vkUnmapMemory2KHR");
        char why[192] = "no vkMapMemory2KHR / vkUnmapMemory2KHR"; int ok = g_map2 && g_unmap2;
        uint32_t probed = 0;
        for (int use = 0; ok && use < VKN_PU_N; use++) { const int t = g_type[use]; if (t < 0 || (probed >> t & 1)) continue; probed |= 1u << t; if (placed_probe(d, (uint32_t)t, why, sizeof why)) ok = 0; }
        g_placed = ok;
        if (ok) vkn_logf("pool memory: placed mappings on (types %#x probed: a mapping covers exactly the allocation's pages): pools can go where their owner's allocator put them", probed);
        else vkn_logf(RED "pool memory: placed mappings OFF: %s; pools are mapped anywhere (as before)", why);
    }
    pthread_mutex_lock(&g_mu); g_bits = bits; g_inited = 1; pthread_mutex_unlock(&g_mu);
    return any ? 0 : -1;
}
int vkn_pool_use_type(int use) { return use >= 0 && use < VKN_PU_N ? g_type[use] : -1; }
int vkn_pool_use_coherent(int use) { return use >= 0 && use < VKN_PU_N ? g_coh[use] : 0; }

// ---- pools ----
vkn_pool *vkn_pool_create(uint64_t size, uint64_t align, int use, uint64_t tag, const char **why) {
    const vkn_dev *d = vkn_device(); const char *w = NULL; *why = NULL;
    if (!d) { *why = "no device"; return NULL; }
    if (use < 0 || use >= VKN_PU_N || g_type[use] < 0) { *why = "no memory type for this use"; return NULL; }
    if (!size) { *why = "size 0"; return NULL; }
    const uint64_t pg = g_page, sz = up(size, pg), al = pow2_up(align > pg ? up(align, pg) : pg);
    const uint32_t t = (uint32_t)g_type[use];
    pthread_mutex_lock(&g_mu);
    const int full = g_allocs >= g_max_allocs; if (!full) g_allocs++;
    pthread_mutex_unlock(&g_mu);
    if (full) { pthread_mutex_lock(&g_mu); g_st.refused++; pthread_mutex_unlock(&g_mu); *why = "allocation count limit"; return NULL; }
    vkn_pool *p = (vkn_pool *)calloc(1, sizeof *p);
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; void *cpu = NULL; uint64_t alloc = sz, shift = 0;
    for (int attempt = 0; attempt < 2 && !w; attempt++) {
        const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = alloc, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .pNext = buf_pnext(),
                                       .usage = k_usage | (g_devaddr ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0) | (g_cond ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0)};
        if (!p) { w = "no memory"; break; }
        if (vkCreateBuffer(d->dev, &bi, NULL, &b) != VK_SUCCESS) { b = VK_NULL_HANDLE; w = "buffer creation failed"; break; }
        VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, b, &mr);
        if (!(mr.memoryTypeBits >> t & 1)) { w = "memory type not allowed for this buffer"; break; }
        mem_chain mc; const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = mem_pnext(&mc, g_devaddr), .allocationSize = mr.size, .memoryTypeIndex = t};
        if (vkAllocateMemory(d->dev, &ai, NULL, &m) != VK_SUCCESS) { m = VK_NULL_HANDLE; w = "allocation failed (out of device memory?)"; break; }
        if (vkBindBufferMemory(d->dev, b, m, 0) != VK_SUCCESS) { w = "bind failed"; break; }
        if (vkMapMemory(d->dev, m, 0, VK_WHOLE_SIZE, 0, &cpu) != VK_SUCCESS || !cpu) { cpu = NULL; w = "map failed"; break; }
        const uint64_t c = (uint64_t)(uintptr_t)cpu;
        if (!(c & (al - 1))) break;
        if (attempt) { shift = up(c, al) - c; break; }   // second try: alloc = sz + al, take the aligned part
        destroy_mem(d, b, m); b = VK_NULL_HANDLE; m = VK_NULL_HANDLE; cpu = NULL; alloc = sz + al;
    }
    if (!w && g_addr_limit && (uint64_t)(uintptr_t)cpu + alloc > g_addr_limit) w = "mapping above the address limit (2^40)";
    if (w) {
        destroy_mem(d, b, m); free(p);
        pthread_mutex_lock(&g_mu); g_allocs--; g_st.refused++; pthread_mutex_unlock(&g_mu);
        *why = w; return NULL;
    }
    p->cpu = (uint8_t *)cpu + shift; p->size = sz; p->buf = b; p->buf_off = shift; p->mem = m; p->mem_off = shift; p->mtype = t;
    p->use = (uint8_t)use; p->coherent = (uint8_t)g_coh[use]; p->tag = tag; p->alloc = alloc; p->map_base = cpu;
    pthread_mutex_lock(&g_mu);
    if (live_add(p)) { g_allocs--; g_st.refused++; pthread_mutex_unlock(&g_mu); destroy_mem(d, b, m); free(p); *why = "pool table full"; return NULL; }
    g_st.created++; g_st.live[use]++; g_st.bytes[use] += sz;
    pthread_mutex_unlock(&g_mu);
    return p;
}
vkn_pool *vkn_pool_create_placed(uint64_t size, uint64_t align, int use, uint64_t tag, vkn_pool_take_fn take, vkn_pool_give_fn give, void *ctx, const char **why) {
    const vkn_dev *d = vkn_device(); const char *w = NULL; *why = NULL;
    if (!d) { *why = "no device"; return NULL; }
    if (!g_placed || !take || !give) { *why = "placed mappings off"; return NULL; }
    if (use < 0 || use >= VKN_PU_N || g_type[use] < 0) { *why = "no memory type for this use"; return NULL; }
    if (!size) { *why = "size 0"; return NULL; }
    const uint64_t pg = g_page, sz = up(size, pg); const uint32_t t = (uint32_t)g_type[use];
    pthread_mutex_lock(&g_mu);
    const int full = g_allocs >= g_max_allocs; if (!full) g_allocs++;
    pthread_mutex_unlock(&g_mu);
    if (full) { pthread_mutex_lock(&g_mu); g_st.refused++; g_st.place_refused++; pthread_mutex_unlock(&g_mu); *why = "allocation count limit"; return NULL; }
    vkn_pool *p = (vkn_pool *)calloc(1, sizeof *p);
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; void *at = NULL; uint64_t room = 0; int touched = 0;
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sz, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .pNext = buf_pnext(),
                                   .usage = k_usage | (g_devaddr ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0) | (g_cond ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0)};
    VkMemoryRequirements mr = {0};
    if (!p) w = "no memory";
    else if (vkCreateBuffer(d->dev, &bi, NULL, &b) != VK_SUCCESS) { b = VK_NULL_HANDLE; w = "buffer creation failed"; }
    if (!w) { vkGetBufferMemoryRequirements(d->dev, b, &mr); if (!(mr.memoryTypeBits >> t & 1)) w = "memory type not allowed for this buffer"; }
    if (!w) { room = up(mr.size, pg); at = take(ctx, room, align); if (!at) w = "the owner gave no address"; else if ((uintptr_t)at & (pg - 1)) w = "the owner's address is not page aligned"; }
    if (!w && g_addr_limit && (uint64_t)(uintptr_t)at + room > g_addr_limit) w = "the owner's address is above the address limit (2^40)";
    mem_chain mc; const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = mem_pnext(&mc, g_devaddr), .allocationSize = mr.size, .memoryTypeIndex = t};
    if (!w && vkAllocateMemory(d->dev, &ai, NULL, &m) != VK_SUCCESS) { m = VK_NULL_HANDLE; w = "allocation failed (out of device memory?)"; }
    if (!w && vkBindBufferMemory(d->dev, b, m, 0) != VK_SUCCESS) w = "bind failed";
    if (!w) { touched = 1; if (map_placed(d, m, at)) w = "placed map failed"; }   // a failed MAP_FIXED may have dropped the owner's pages too
    if (w) {
        if (touched) unplace(d, m, at, room);
        destroy_mem(d, b, m); free(p);
        if (at) give(ctx, at);   // the owner's room goes back whatever went wrong
        pthread_mutex_lock(&g_mu); g_allocs--; g_st.refused++; g_st.place_refused++; pthread_mutex_unlock(&g_mu);
        *why = w; return NULL;
    }
    p->cpu = (uint8_t *)at; p->size = sz; p->buf = b; p->buf_off = 0; p->mem = m; p->mem_off = 0; p->mtype = t;
    p->use = (uint8_t)use; p->coherent = (uint8_t)g_coh[use]; p->tag = tag; p->alloc = mr.size; p->map_base = at; p->placed = 1; p->room = room;
    pthread_mutex_lock(&g_mu);
    if (live_add(p)) { g_allocs--; g_st.refused++; g_st.place_refused++; pthread_mutex_unlock(&g_mu); unplace(d, m, at, room); destroy_mem(d, b, m); free(p); give(ctx, at); *why = "pool table full"; return NULL; }
    g_st.created++; g_st.live[use]++; g_st.bytes[use] += sz; g_st.placed++; g_st.placed_live++;
    pthread_mutex_unlock(&g_mu);
    return p;
}
// [2.13] Foreign memory the GPU can bind: a dma-buf fd (the engine's physical pool on the old path's AHardwareBuffer chunk, hle_nvn.c
// phys_share) imported as VkDeviceMemory + a VkBuffer over it; the CPU keeps the owner's pointer (nothing mapped by us). The fd is ours after
// the call (closed on failure; on success the import owns it). The memory type: the buffer's types that the fd allows, host-visible coherent
// cached first (the old path's choice for these pages, xbg_game.cpp zc ahb_import), then coherent, then any.
vkn_pool *vkn_pool_import_fd(void *cpu, uint64_t size, int fd, uint64_t tag, const char **why) {
    const vkn_dev *d = vkn_device(); const char *w = NULL; *why = NULL;
    if (!d) { if (fd >= 0) close(fd); *why = "no device"; return NULL; }
    if (!cpu || !size || fd < 0) { if (fd >= 0) close(fd); *why = "bad arguments"; return NULL; }
    pthread_mutex_lock(&g_mu);
    const int full = g_allocs >= g_max_allocs; if (!full) g_allocs++;
    pthread_mutex_unlock(&g_mu);
    if (full) { close(fd); *why = "allocation count limit"; return NULL; }
    vkn_pool *p = (vkn_pool *)calloc(1, sizeof *p);
    VkBuffer b = VK_NULL_HANDLE; VkDeviceMemory m = VK_NULL_HANDLE; int t = -1;
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &g_xbuf, .size = size, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .usage = k_usage | (g_devaddr ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0) | (g_cond ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0)};
    VkMemoryRequirements mr = {0};
    if (!p) w = "no memory";
    else if (vkCreateBuffer(d->dev, &bi, NULL, &b) != VK_SUCCESS) { b = VK_NULL_HANDLE; w = "buffer creation failed"; }
    if (!w) {
        vkGetBufferMemoryRequirements(d->dev, b, &mr);
        uint32_t bits = mr.memoryTypeBits;
        PFN_vkGetMemoryFdPropertiesKHR fp = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(d->dev, "vkGetMemoryFdPropertiesKHR");
        if (fp) { VkMemoryFdPropertiesKHR fq = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR}; if (fp(d->dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fq) == VK_SUCCESS && (bits & fq.memoryTypeBits)) bits &= fq.memoryTypeBits; }
        t = pick(&d->mem, bits, HV | HC | CA, 0); if (t < 0) t = pick(&d->mem, bits, HV | HC, 0); if (t < 0) t = pick(&d->mem, bits, 0, 0);
        if (t < 0) w = "no memory type for the import";
    }
    if (!w) {
        VkImportMemoryFdInfoKHR im = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = fd};
        VkMemoryAllocateFlagsInfo fl = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &im, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
        const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = g_devaddr ? (const void *)&fl : (const void *)&im, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)t};
        if (vkAllocateMemory(d->dev, &ai, NULL, &m) != VK_SUCCESS) { m = VK_NULL_HANDLE; w = "the import failed"; }
        else fd = -1;   // (the import owns it)
    }
    if (!w && vkBindBufferMemory(d->dev, b, m, 0) != VK_SUCCESS) w = "bind failed";
    if (w) {
        destroy_mem(d, b, m); free(p); if (fd >= 0) close(fd);
        pthread_mutex_lock(&g_mu); g_allocs--; g_st.refused++; pthread_mutex_unlock(&g_mu);
        *why = w; return NULL;
    }
    p->cpu = (uint8_t *)cpu; p->size = size; p->buf = b; p->buf_off = 0; p->mem = m; p->mem_off = 0; p->mtype = (uint32_t)t;
    p->use = VKN_PU_STREAM; p->coherent = (d->mem.memoryTypes[t].propertyFlags & HC) != 0; p->tag = tag; p->alloc = mr.size; p->imported = 1;
    pthread_mutex_lock(&g_mu);
    if (live_add(p)) { g_allocs--; g_st.refused++; pthread_mutex_unlock(&g_mu); destroy_mem(d, b, m); free(p); *why = "pool table full"; return NULL; }
    g_st.created++; g_st.imported++; g_st.imported_bytes += size;
    pthread_mutex_unlock(&g_mu);
    return p;
}
// [3.4] Our memory under the owner's storage (vkn_pool.h). What the old path's AHardwareBuffer chunks of physical pools did (xbg_game.cpp
// zcv::map_phys / zc::map_chunk: a dma-buf mapped over the pool's address, contents carried over), with our own memory - and in ARENAS:
// one memory object + one VkBuffer of g_sh_arena bytes holds several pools side by side (first fit, lowest offset first, so the pools the
// sparse heap makes one after another lie next to each other), so a virtual range over two neighbouring physical pools is one run of one
// buffer (vkn_vpool_resolve joins them, g_vjoin). Kinds: VKN_SHARED_EXPORT (Vulkan memory allocated exportable as a dma-buf,
// vkGetMemoryFdKHR) or VKN_SHARED_AHB (an AHardwareBuffer BLOB, its dma-buf from the handle, imported dedicated: the old path's own kind,
// Android only). An arena goes when its last slice is collected.
typedef struct vkn_arena {
    VkBuffer buf; VkDeviceMemory mem; int fd, kind, slices; uint32_t mtype; uint64_t size; void *ahb;
    struct { uint64_t off, len; } hole[64]; int nhole; struct vkn_arena *next;
} vkn_arena;
static vkn_arena *g_arenas; static pthread_mutex_t g_ar_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_sh_kind = VKN_SHARED_EXPORT; static uint64_t g_sh_arena = 128ull << 20; static int g_vjoin = 1;
static uint64_t g_ar_live, g_ar_bytes, g_ar_made, g_ar_freed;   // under g_ar_mu
void vkn_pool_shared_config(int kind, uint64_t arena_bytes) { pthread_mutex_lock(&g_ar_mu); g_sh_kind = kind; g_sh_arena = arena_bytes; pthread_mutex_unlock(&g_ar_mu); }
void vkn_vpool_set_join(int on) { __atomic_store_n(&g_vjoin, on ? 1 : 0, __ATOMIC_RELAXED); }
void vkn_pool_arena_stats(uint64_t *live, uint64_t *bytes, uint64_t *made, uint64_t *freed) {
    pthread_mutex_lock(&g_ar_mu); *live = g_ar_live; *bytes = g_ar_bytes; *made = g_ar_made; *freed = g_ar_freed; pthread_mutex_unlock(&g_ar_mu);
}
static int page_zero(const uint8_t *p, uint64_t n) { const uint64_t *q = (const uint64_t *)p; uint64_t acc = 0; for (uint64_t i = 0; i < n / 8; i++) acc |= q[i]; return !acc; }
static void arena_destroy(const vkn_dev *d, vkn_arena *a) {
    if (d) destroy_mem(d, a->buf, a->mem);
    if (a->fd >= 0) close(a->fd);
#ifdef __ANDROID__
    if (a->ahb) AHardwareBuffer_release((AHardwareBuffer *)a->ahb);
#endif
    free(a);
}
#ifdef __ANDROID__
static int recv_fd(int sock) {   // (xbg_game.cpp zc::recv_fd: the first fd of the AHardwareBuffer's native handle is its dma-buf)
    char buf[512], ctrl[CMSG_SPACE(sizeof(int) * 8)]; struct iovec io = {buf, sizeof buf}; struct msghdr m; memset(&m, 0, sizeof m);
    m.msg_iov = &io; m.msg_iovlen = 1; m.msg_control = ctrl; m.msg_controllen = sizeof ctrl;
    if (recvmsg(sock, &m, 0) < 0) return -1;
    int fd = -1;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c)) if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
        const int n = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < n; i++) { int f; memcpy(&f, CMSG_DATA(c) + i * sizeof(int), sizeof f); if (fd < 0) fd = f; else close(f); }
    }
    return fd;
}
#endif
// a new arena of `size` bytes (page multiple) of the kind; NULL = refused (*why)
static vkn_arena *arena_make(const vkn_dev *d, uint64_t size, int kind, const char **why) {
    vkn_arena *a = (vkn_arena *)calloc(1, sizeof *a); const char *w = NULL; int t = -1;
    if (!a) { *why = "no memory"; return NULL; }
    a->fd = -1; a->kind = kind; a->size = size;
    const VkBufferUsageFlags usage = k_usage | (g_devaddr ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT : 0) | (g_cond ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0);
    if (kind == VKN_SHARED_EXPORT) {
        PFN_vkGetMemoryFdKHR getfd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(d->dev, "vkGetMemoryFdKHR");
        const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &g_xbuf, .size = size, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .usage = usage};
        VkMemoryRequirements mr = {0};
        if (!getfd) w = "no vkGetMemoryFdKHR (VK_KHR_external_memory_fd not enabled)";
        else if (vkCreateBuffer(d->dev, &bi, NULL, &a->buf) != VK_SUCCESS) { a->buf = VK_NULL_HANDLE; w = "buffer creation failed"; }
        if (!w) {   // coherent host-visible only: the owner's CPU writes through the dma-buf mapping with no flush (the engine signals none for these pages)
            vkGetBufferMemoryRequirements(d->dev, a->buf, &mr);
            const int st = g_type[VKN_PU_STREAM];
            if (st >= 0 && (mr.memoryTypeBits >> st & 1) && (d->mem.memoryTypes[st].propertyFlags & (HV | HC)) == (HV | HC)) t = st;
            if (t < 0) t = pick(&d->mem, mr.memoryTypeBits, HV | HC | CA, 0);
            if (t < 0) t = pick(&d->mem, mr.memoryTypeBits, HV | HC, 0);
            if (t < 0) w = "no coherent host-visible memory type for the buffer";
        }
        if (!w) {
            VkMemoryAllocateFlagsInfo fl = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
            const VkExportMemoryAllocateInfo ex = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, .pNext = g_devaddr ? &fl : NULL, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
            const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &ex, .allocationSize = mr.size, .memoryTypeIndex = (uint32_t)t};
            if (vkAllocateMemory(d->dev, &ai, NULL, &a->mem) != VK_SUCCESS) { a->mem = VK_NULL_HANDLE; w = "exportable allocation failed (out of memory, or no dma-buf export for this type)"; }
        }
        if (!w && vkBindBufferMemory(d->dev, a->buf, a->mem, 0) != VK_SUCCESS) w = "bind failed";
        if (!w) { const VkMemoryGetFdInfoKHR gi = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = a->mem, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
                  if (getfd(d->dev, &gi, &a->fd) != VK_SUCCESS || a->fd < 0) { a->fd = -1; w = "vkGetMemoryFdKHR gave no dma-buf"; } }
    } else {
#ifdef __ANDROID__
        PFN_vkGetAndroidHardwareBufferPropertiesANDROID props = (PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(d->dev, "vkGetAndroidHardwareBufferPropertiesANDROID");
        AHardwareBuffer_Desc ad; memset(&ad, 0, sizeof ad);
        ad.width = (uint32_t)size; ad.height = 1; ad.layers = 1; ad.format = AHARDWAREBUFFER_FORMAT_BLOB;
        ad.usage = AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
        AHardwareBuffer *ahb = NULL;
        if (!props) w = "no vkGetAndroidHardwareBufferPropertiesANDROID";
        else if (size > 0xffffffffull || AHardwareBuffer_allocate(&ad, &ahb) || !ahb) w = "AHardwareBuffer_allocate failed";
        else a->ahb = ahb;
        if (!w) { int sv[2] = {-1, -1}; if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) w = "socketpair failed";
                  else { if (!AHardwareBuffer_sendHandleToUnixSocket(ahb, sv[0])) a->fd = recv_fd(sv[1]); close(sv[0]); close(sv[1]); if (a->fd < 0) w = "the AHardwareBuffer gave no dma-buf fd"; } }
        VkAndroidHardwareBufferPropertiesANDROID ap = {.sType = VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
        if (!w && props(d->dev, ahb, &ap) != VK_SUCCESS) w = "AHardwareBuffer properties failed";
        const VkExternalMemoryBufferCreateInfo eb = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
        const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &eb, .size = size, .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .usage = usage};
        if (!w && vkCreateBuffer(d->dev, &bi, NULL, &a->buf) != VK_SUCCESS) { a->buf = VK_NULL_HANDLE; w = "buffer creation failed"; }
        if (!w) {   // the old path's choice for these CPU-cached pages: host cached + coherent first (zc ahb_import)
            VkMemoryRequirements mr; vkGetBufferMemoryRequirements(d->dev, a->buf, &mr);
            const uint32_t bits = ap.memoryTypeBits & mr.memoryTypeBits;
            t = pick(&d->mem, bits, HV | HC | CA, 0); if (t < 0) t = pick(&d->mem, bits, HV | HC, 0);
            if (t < 0) w = "no coherent host-visible memory type for the AHardwareBuffer import";
        }
        if (!w) {
            const VkMemoryDedicatedAllocateInfo ded = {.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = a->buf};
            const VkImportAndroidHardwareBufferInfoANDROID imp = {.sType = VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, .pNext = &ded, .buffer = ahb};
            const VkMemoryAllocateFlagsInfo fl = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .pNext = &imp, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
            const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = g_devaddr ? (const void *)&fl : (const void *)&imp, .allocationSize = ap.allocationSize, .memoryTypeIndex = (uint32_t)t};
            if (vkAllocateMemory(d->dev, &ai, NULL, &a->mem) != VK_SUCCESS) { a->mem = VK_NULL_HANDLE; w = "the AHardwareBuffer import failed"; }
        }
        if (!w && vkBindBufferMemory(d->dev, a->buf, a->mem, 0) != VK_SUCCESS) w = "bind failed";
#else
        w = "AHardwareBuffer memory exists on Android only";
#endif
    }
    if (w) { arena_destroy(d, a); *why = w; return NULL; }
    a->mtype = (uint32_t)t; a->hole[0].off = 0; a->hole[0].len = size; a->nhole = 1;
    return a;
}
static int arena_take(vkn_arena *a, uint64_t size, uint64_t *off) {   // first fit, lowest offset (holes kept sorted); under g_ar_mu
    for (int i = 0; i < a->nhole; i++) if (a->hole[i].len >= size) {
        *off = a->hole[i].off; a->hole[i].off += size; a->hole[i].len -= size;
        if (!a->hole[i].len) { memmove(&a->hole[i], &a->hole[i + 1], (size_t)(a->nhole - i - 1) * sizeof a->hole[0]); a->nhole--; }
        a->slices++; return 0;
    }
    return -1;
}
static void arena_give(vkn_arena *a, uint64_t off, uint64_t len) {   // under g_ar_mu; coalesces with its neighbours
    int i = 0; while (i < a->nhole && a->hole[i].off < off) i++;
    const int left = i > 0 && a->hole[i - 1].off + a->hole[i - 1].len == off, right = i < a->nhole && off + len == a->hole[i].off;
    if (left && right) { a->hole[i - 1].len += len + a->hole[i].len; memmove(&a->hole[i], &a->hole[i + 1], (size_t)(a->nhole - i - 1) * sizeof a->hole[0]); a->nhole--; }
    else if (left) a->hole[i - 1].len += len;
    else if (right) { a->hole[i].off = off; a->hole[i].len += len; }
    else if (a->nhole < 64) { memmove(&a->hole[i + 1], &a->hole[i], (size_t)(a->nhole - i) * sizeof a->hole[0]); a->hole[i].off = off; a->hole[i].len = len; a->nhole++; }
    // (64 holes full: the slice is lost to this arena until it empties - never seen with 8 MB pools in 128 MB)
    a->slices--;
}
static void arena_put(vkn_arena *a, uint64_t off, uint64_t len) {   // a collected slice
    const vkn_dev *d = vkn_device(); vkn_arena *gone = NULL;
    pthread_mutex_lock(&g_ar_mu);
    arena_give(a, off, len);
    if (!a->slices) { for (vkn_arena **pp = &g_arenas; *pp; pp = &(*pp)->next) if (*pp == a) { *pp = a->next; break; } g_ar_live--; g_ar_bytes -= a->size; g_ar_freed++; gone = a; }
    pthread_mutex_unlock(&g_ar_mu);
    if (gone) { arena_destroy(d, gone); pthread_mutex_lock(&g_mu); g_allocs--; pthread_mutex_unlock(&g_mu); }   // (lock order: g_ar_mu before g_mu, never both here)
}
// A released slice of an arena bigger than it: the owner's storage leaves the dma-buf for private pages with the same bytes (the slice will
// hold another pool after the grace; the owner keeps its bytes, as the HLE's phys_unshare promises). The GPU reads the slice through the
// buffer, not this mapping, until it is collected.
static void shared_unshare(vkn_pool *p) {
    const vkn_arena *a = (const vkn_arena *)p->arena;
    if (!a || a->size <= p->size) return;   // a pool alone in its memory keeps the dma-buf pages (they live while mapped)
    uint8_t *tmp = (uint8_t *)mmap(NULL, (size_t)p->size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (tmp == (uint8_t *)MAP_FAILED) { vkn_logf(RED "pool: shared pool %p+%#llx: no memory to move its storage off the arena: the slice is kept", (void *)p->cpu, (unsigned long long)p->size); p->arena_keep = 1; return; }
    const uint64_t pg = g_page ? g_page : 4096;
    for (uint64_t o = 0; o < p->size; o += pg) if (!page_zero(p->cpu + o, pg)) memcpy(tmp + o, p->cpu + o, (size_t)pg);
    if (mremap(tmp, (size_t)p->size, (size_t)p->size, MREMAP_MAYMOVE | MREMAP_FIXED, p->cpu) != (void *)p->cpu) {
        vkn_logf(RED "pool: shared pool %p+%#llx: its storage could not leave the arena: the slice is kept", (void *)p->cpu, (unsigned long long)p->size); munmap(tmp, (size_t)p->size); p->arena_keep = 1; }
}
static vkn_pool *shared_create(void *cpu, uint64_t size, uint64_t tag, int kind, uint64_t arena_bytes, int *fd_out, uint64_t *off_out, int limit, const char **why) {
    const vkn_dev *d = vkn_device(); const char *w = NULL; *why = NULL; if (fd_out) *fd_out = -1; if (off_out) *off_out = 0;
    if (!d) { *why = "no device"; return NULL; }
    const uint64_t pg = g_page ? g_page : page_size();
    if (!cpu || !size || !fd_out || !off_out || (((uintptr_t)cpu | size) & (pg - 1))) { *why = "storage not page aligned"; return NULL; }
    if (limit && g_addr_limit && (uint64_t)(uintptr_t)cpu + size > g_addr_limit) { *why = "storage above the address limit (2^40)"; return NULL; }   // (the boot test's own memory: no limit)
    vkn_pool *p = (vkn_pool *)calloc(1, sizeof *p);
    if (!p) { *why = "no memory"; return NULL; }
    // a slice: of an arena of this kind with room, else of a new one (counts one Vulkan allocation)
    vkn_arena *a = NULL; uint64_t off = 0; int fresh = 0;
    pthread_mutex_lock(&g_ar_mu);
    for (vkn_arena *x = g_arenas; x && !a; x = x->next) if (x->kind == kind && !arena_take(x, size, &off)) a = x;
    if (!a) {
        const uint64_t asz = arena_bytes > size ? (arena_bytes + pg - 1) & ~(pg - 1) : size;
        pthread_mutex_lock(&g_mu); const int full = g_allocs >= g_max_allocs; if (!full) g_allocs++; pthread_mutex_unlock(&g_mu);
        if (full) w = "allocation count limit";
        else if (!(a = arena_make(d, asz, kind, &w))) { pthread_mutex_lock(&g_mu); g_allocs--; pthread_mutex_unlock(&g_mu); }
        else { arena_take(a, size, &off); a->next = g_arenas; g_arenas = a; g_ar_live++; g_ar_bytes += asz; g_ar_made++; fresh = 1; }
    }
    pthread_mutex_unlock(&g_ar_mu);
    uint8_t *tmp = NULL; int mapped = 0;
    if (!w) { void *q = mmap(NULL, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED, a->fd, (off_t)off); if (q == MAP_FAILED) w = "the dma-buf cannot be mapped by the CPU"; else tmp = (uint8_t *)q; }
    if (!w) {
        uint8_t *at = (uint8_t *)cpu;
        for (uint64_t o = 0; o < size; o += pg) if (!page_zero(at + o, pg)) memcpy(tmp + o, at + o, (size_t)pg);   // pages never written stay as the memory came (zero)
            else if (!fresh) memset(tmp + o, 0, (size_t)pg);   // (a reused slice of an arena held an earlier pool's bytes)
        if (mmap(at, (size_t)size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, a->fd, (off_t)off) != (void *)at) {
            // the old pages may be gone already: fresh private pages with the bytes back (they are in tmp)
            if (mmap(at, (size_t)size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == (void *)at) memcpy(at, tmp, (size_t)size);
            else vkn_logf(RED "pool: shared pool over %p+%#llx: its storage could not be restored after a failed MAP_FIXED", cpu, (unsigned long long)size);
            w = "MAP_FIXED of the dma-buf over the storage failed";
        }
    }
    (void)mapped;
    if (tmp) munmap(tmp, (size_t)size);
    const int fd = w ? -1 : dup(a->fd);
    if (!w && fd < 0) { w = "dup of the dma-buf failed"; mapped = 1; }   // (the storage stays on the slice: the slice is never given out again)
    if (w) {
        if (a && !mapped) arena_put(a, off, size);
        free(p);
        pthread_mutex_lock(&g_mu); g_st.refused++; g_st.shared_refused++; pthread_mutex_unlock(&g_mu);
        *why = w; return NULL;
    }
    p->cpu = (uint8_t *)cpu; p->size = size; p->buf = a->buf; p->buf_off = off; p->mem = a->mem; p->mem_off = off; p->mtype = a->mtype;
    p->use = VKN_PU_STREAM; p->coherent = 1; p->tag = tag; p->alloc = size; p->shared = 1; p->arena = a;
    pthread_mutex_lock(&g_mu);
    if (live_add(p)) { g_st.refused++; g_st.shared_refused++; pthread_mutex_unlock(&g_mu); free(p); *why = "pool table full (the storage stays on the dma-buf slice: never given out again)"; *fd_out = fd; *off_out = off; return NULL; }
    g_st.created++; g_st.shared++; g_st.shared_bytes += size; g_st.shared_made++;
    pthread_mutex_unlock(&g_mu);
    *fd_out = fd; *off_out = off;
    return p;
}
vkn_pool *vkn_pool_create_shared(void *cpu, uint64_t size, uint64_t tag, int *fd, uint64_t *fd_off, const char **why) {
    pthread_mutex_lock(&g_ar_mu); const int kind = g_sh_kind; const uint64_t ab = g_sh_arena; pthread_mutex_unlock(&g_ar_mu);
    return shared_create(cpu, size, tag, kind, ab, fd, fd_off, 1, why);
}
int vkn_pool_shared_selftest(int kind, const char **why) {
    const vkn_dev *d = vkn_device(); const char *w = NULL; *why = NULL;
    if (!d) { *why = "no device"; return -1; }
    enum { N = 128 << 10, T = 64 << 10 };
    // two neighbouring slices of one arena of 2N (the second one is the test pool: a slice at an offset into the dma-buf)
    uint8_t *own = (uint8_t *)mmap(NULL, 2 * N, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0), *alias = NULL, *own2 = own + N;
    if (own == (uint8_t *)MAP_FAILED) { *why = "no test memory"; return -1; }
    uint32_t *u = (uint32_t *)own2;
    for (uint32_t i = 0; i < N / 8; i++) u[i] = i * 2654435761u + 7;   // the first half has a pattern, the second stays zero
    int fd = -1, fd0 = -1; uint64_t off = 0, off0 = 0; vkn_pool *p0 = NULL, *p = NULL;
    p0 = shared_create(own, N, ~0ull, kind, 2 * N, &fd0, &off0, 0, &w);
    if (p0) p = shared_create(own2, N, ~0ull, kind, 2 * N, &fd, &off, 0, &w);
    if (!p) goto out;
    if (p->buf != p0->buf || off != off0 + N) w = "the two slices are not neighbours in one arena";
    for (uint32_t i = 0; i < N / 8 && !w; i++) if (u[i] != i * 2654435761u + 7) w = "the bytes under the storage did not survive the move onto the dma-buf";
    for (uint32_t i = N / 8; i < N / 4 && !w; i++) if (u[i]) w = "a zero page came back not zero";
    if (!w) { void *q = mmap(NULL, N, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)off); if (q == MAP_FAILED) w = "a second CPU mapping of the dma-buf at an offset failed (virtual pools alias it)"; else alias = (uint8_t *)q; }
    if (!w) { u[5] ^= 0x5a5a5a5au; if (((volatile uint32_t *)alias)[5] != u[5]) w = "a write through the storage is not seen through the second mapping"; }
    if (!w) {   // CPU -> GPU through a second buffer over the memory (KB ADR-09), 4 rounds
        char note[160] = ""; const char *aw = NULL;
        const int r = vkn_pool_alias_test(p->buf, p->mem, off, own2, p->mtype, 1, kind == VKN_SHARED_EXPORT, 4, note, sizeof note, &aw);
        if (r < 0) w = aw ? aw : "the second-buffer test failed";
        else if (r > 0 && note[0]) vkn_logf("pool: shared pool self-test: %s", note);
    }
    for (uint32_t round = 0; round < 2 && !w; round++) {   // GPU -> CPU: a fill through the arena's buffer, read through the storage and the alias
        VkCommandBuffer cb = vkn_once_begin(); if (!cb) { w = "no command buffer"; break; }
        vkCmdFillBuffer(cb, p->buf, off + T, T, 0xc3c3c3c3u ^ round);
        const VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        if (vkn_once_end(cb)) { w = "submit or wait failed"; break; }
        const uint32_t *a = (const uint32_t *)(own2 + T), *b2 = (const uint32_t *)(alias + T);
        for (uint32_t i = 0; i < T / 4 && !w; i++) if (a[i] != (0xc3c3c3c3u ^ round) || b2[i] != a[i]) w = "the CPU read stale GPU writes through the dma-buf mappings";
    }
out:
    if (alias) munmap(alias, N);
    if (p) vkn_pool_release(p);
    if (p0) vkn_pool_release(p0);
    if (p || p0) vkn_pool_collect(1);
    if (fd >= 0) close(fd);
    if (fd0 >= 0) close(fd0);
    munmap(own, 2 * N);
    *why = w;
    return w ? -1 : 0;
}
vkn_pool *vkn_pool_wrap(void *cpu, uint64_t size, uint64_t tag) {
    if (!cpu || !size) return NULL;
    vkn_pool *p = (vkn_pool *)calloc(1, sizeof *p); if (!p) return NULL;
    p->cpu = (uint8_t *)cpu; p->size = size; p->wrapped = 1; p->coherent = 1; p->tag = tag; p->use = VKN_PU_N;
    pthread_mutex_lock(&g_mu);
    if (live_add(p)) { pthread_mutex_unlock(&g_mu); free(p); return NULL; }
    g_st.wrapped++; g_st.wrapped_bytes += size;
    pthread_mutex_unlock(&g_mu);
    return p;
}
static void shared_unshare(vkn_pool *p);
void vkn_pool_release(vkn_pool *p) {
    if (!p) return;
    if (p->shared && p->arena && !p->released) shared_unshare(p);   // [3.4] (outside g_mu: a copy of the pool's bytes)
    pthread_mutex_lock(&g_mu);
    uint32_t i = 0; while (i < g_nlive && g_live[i] != p) i++;
    if (i == g_nlive || p->released) { pthread_mutex_unlock(&g_mu); vkn_logf(RED "pool release of %p: not a live pool (ignored)", (void *)p); return; }
    g_live[i] = g_live[g_nlive - 1]; __atomic_store_n(&g_nlive, g_nlive - 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_slot[p->slot & 0xffff], NULL, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&g_pool_dead, 1, __ATOMIC_ACQ_REL);   // [3.14б] (after the slot: a run table built under the new count sees it gone)
    unpublish(p);   // [5.5f.7] (out of the readers' snapshot before it is pending: a collect may free it)
    p->released = 1; p->release_ns = vkn_now_ns(); p->next = g_pending; g_pending = p;
    g_st.released++;
    // [pool fix 2] a placed pool's mapping goes now (its owner hands the address back right after this call), the memory after the grace
    if (p->placed == 1) { const vkn_dev *d = vkn_device(); if (d) unplace(d, p->mem, p->cpu, p->room); p->placed = 2; g_st.unplaced++; g_st.placed_live--; }
    if (p->wrapped) { g_st.wrapped--; g_st.wrapped_bytes -= p->size; } else if (p->imported) { g_st.imported--; g_st.imported_bytes -= p->size; }
    else if (p->shared) { g_st.shared--; g_st.shared_bytes -= p->size; }   // [3.4] (its CPU mapping is the owner's: shared_unshare moved it off a bigger arena)
    else { g_st.live[p->use]--; g_st.bytes[p->use] -= p->size; }   // [2.13]
    pthread_mutex_unlock(&g_mu);
    vkn_pool_collect(0);
}
void vkn_pool_collect(int force) {
    const vkn_dev *d = vkn_device();
    const uint64_t now = vkn_now_ns(), grace = (uint64_t)__atomic_load_n(&g_grace_ms, __ATOMIC_RELAXED) * 1000000ull;
    pthread_mutex_lock(&g_mu);
    const int quiet = force || rd_quiet();   // no lookup in flight: nothing old is read now ([3.14] every thread's slot)
    if (!quiet) { pthread_mutex_unlock(&g_mu); return; }
    vkn_pool *slices = NULL;   // [3.4] arena slices: given back after g_mu (lock order g_ar_mu -> g_mu)
    for (vkn_pool **pp = &g_pending; *pp;) {
        vkn_pool *p = *pp;
        if (!force && (now - p->release_ns < grace || p->refs > 0)) { pp = &p->next; continue; }
        *pp = p->next;
        if (p->arena) { g_st.freed++; p->next = slices; slices = p; continue; }
        if (!p->wrapped) { if (d) destroy_mem(d, p->buf, p->mem); g_allocs--; }
        if (p->refs > 0) vkn_logf(RED "pool %p freed with %d borrower(s) still holding it (forced)", (void *)p, p->refs);
        g_st.freed++; free(p);
    }
    for (snap **ps = &g_old_snaps; *ps;) {
        snap *s = *ps;
        if (!force && now - s->dead_ns < grace) { ps = &s->next; continue; }
        *ps = s->next; free(s);
    }
    pthread_mutex_unlock(&g_mu);
    while (slices) { vkn_pool *p = slices; slices = p->next; if (!p->arena_keep) arena_put((vkn_arena *)p->arena, p->buf_off, p->size); free(p); }   // [3.4]
}
void vkn_pool_set_grace_ms(uint32_t ms) { __atomic_store_n(&g_grace_ms, ms, __ATOMIC_RELAXED); }
int vkn_pool_count(void) { return (int)__atomic_load_n(&g_nlive, __ATOMIC_RELAXED); }
static vkn_pool *find_in(const snap *s, const void *cpu, uint64_t n) {
    if (!s || !s->n) return NULL;
    const uintptr_t a = (uintptr_t)cpu;
    uint32_t lo = 0, hi = s->n;   // the last entry with lo <= a
    while (lo < hi) { const uint32_t mid = (lo + hi) / 2; if (s->e[mid].lo <= a) lo = mid + 1; else hi = mid; }
    if (!lo) return NULL;
    const snap_ent *e = &s->e[lo - 1];
    return a < e->hi && n <= e->hi - a ? __atomic_load_n(&e->p, __ATOMIC_ACQUIRE) : NULL;   // ([5.5f.7] a released pool's entry may be cleared in place)
}
vkn_pool *vkn_pool_find(const void *cpu, uint64_t n) {
    rd_enter(); vkn_pool *p = find_in(__atomic_load_n(&g_snap, __ATOMIC_SEQ_CST), cpu, n); rd_exit();
    return p;
}
vkn_pool *vkn_pool_by_slot(uint32_t slot) {
    rd_enter();
    vkn_pool *p = __atomic_load_n(&g_slot[slot & 0xffff], __ATOMIC_SEQ_CST);
    if (p && p->slot != slot) p = NULL;
    rd_exit();
    return p;
}
int vkn_pool_resolve(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off) {
    rd_enter();
    const vkn_pool *p = find_in(__atomic_load_n(&g_snap, __ATOMIC_SEQ_CST), cpu, n);
    const int ok = p && !p->wrapped;
    if (ok) { *buf = p->buf; *off = p->buf_off + (uint64_t)((const uint8_t *)cpu - p->cpu); }
    rd_exit();
    return ok ? 0 : -1;
}
void vkn_pool_flush(const vkn_pool *p, uint64_t off, uint64_t n) {
    ADD(flush_calls, 1);
    if (!p || p->coherent || p->wrapped || !n || off >= p->size) return;
    const vkn_dev *d = vkn_device(); if (!d) return;
    if (n > p->size - off) n = p->size - off;
    const uint64_t a = (p->mem_off + off) & ~(g_atom - 1), e = up(p->mem_off + off + n, g_atom);
    const VkMappedMemoryRange r = {.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, .memory = p->mem, .offset = a, .size = e >= p->alloc ? VK_WHOLE_SIZE : e - a};
    vkFlushMappedMemoryRanges(d->dev, 1, &r);
    ADD(flushes, 1);
}
static int g_lend = 1;   // [pool fix 2, bisect] vkn_pool_set_lend: 1 lend, 0 not lent, 2 not lent and kept off the other renderer's zero-copy
void vkn_pool_set_lend(int on) { __atomic_store_n(&g_lend, on < 0 ? 0 : on > 2 ? 2 : on, __ATOMIC_RELAXED); }
int vkn_pool_zc_skip(const void *cpu, uint64_t n) {
    if (__atomic_load_n(&g_lend, __ATOMIC_RELAXED) != 2 || !__atomic_load_n(&g_nlive, __ATOMIC_RELAXED)) return 0;
    rd_enter(); const vkn_pool *p = find_in(__atomic_load_n(&g_snap, __ATOMIC_SEQ_CST), cpu, n); const int r = p && !p->wrapped; rd_exit();
    return r;
}
int vkn_pool_borrow(const void *cpu, uint64_t n, VkDeviceMemory *mem, uint64_t *mem_off, uint32_t *mtype) {
    if (!__atomic_load_n(&g_nlive, __ATOMIC_RELAXED)) return 0;   // (mode 0: nothing of ours exists)
    if (__atomic_load_n(&g_lend, __ATOMIC_RELAXED) != 1) return 0;   // [pool fix 2, bisect] DM_VK_NATIVE_POOL_LEND=0 / 2
    pthread_mutex_lock(&g_mu);
    vkn_pool *p = find_in(__atomic_load_n(&g_snap, __ATOMIC_SEQ_CST), cpu, n);   // (under g_mu: nothing is freed meanwhile)
    const int ok = p && !p->wrapped && !p->released;
    if (ok) { p->refs++; g_st.borrows++; g_st.borrowed_live++; *mem = p->mem; *mem_off = p->mem_off + (uint64_t)((const uint8_t *)cpu - p->cpu); *mtype = p->mtype; }
    pthread_mutex_unlock(&g_mu);
    return ok;
}
void vkn_pool_unborrow(VkDeviceMemory mem) {
    if (!mem) return;
    pthread_mutex_lock(&g_mu);
    vkn_pool *hit = NULL;
    for (uint32_t i = 0; i < g_nlive && !hit; i++) if (!g_live[i]->wrapped && g_live[i]->mem == mem) hit = g_live[i];
    for (vkn_pool *p = g_pending; p && !hit; p = p->next) if (!p->wrapped && p->mem == mem) hit = p;
    if (hit && hit->refs > 0) { hit->refs--; g_st.unborrows++; g_st.borrowed_live--; }
    const int due = hit && hit->released;   // (read under g_mu: once unlocked another collect may free it)
    pthread_mutex_unlock(&g_mu);
    if (!hit) vkn_logf(RED "pool unborrow of memory %#llx: not one of our pools", (unsigned long long)(uintptr_t)mem);
    else if (due) vkn_pool_collect(0);
}
void vkn_pool_stats_get(vkn_pool_stats *s) {
    memset(s, 0, sizeof *s);
    pthread_mutex_lock(&g_mu);   // the counters kept under g_mu
    memcpy(s->live, g_st.live, sizeof s->live); memcpy(s->bytes, g_st.bytes, sizeof s->bytes);
    s->wrapped = g_st.wrapped; s->wrapped_bytes = g_st.wrapped_bytes; s->created = g_st.created; s->refused = g_st.refused; s->released = g_st.released;
    s->freed = g_st.freed; s->borrows = g_st.borrows; s->unborrows = g_st.unborrows; s->borrowed_live = g_st.borrowed_live; s->allocs = g_allocs;
    s->placed = g_st.placed; s->placed_live = g_st.placed_live; s->unplaced = g_st.unplaced; s->place_refused = g_st.place_refused;   // [pool fix 2]
    s->imported = g_st.imported; s->imported_bytes = g_st.imported_bytes;   // [2.13]
    s->shared = g_st.shared; s->shared_bytes = g_st.shared_bytes; s->shared_made = g_st.shared_made; s->shared_refused = g_st.shared_refused;   // [3.4]
    for (vkn_pool *p = g_pending; p; p = p->next) s->pending++;
    pthread_mutex_unlock(&g_mu);
#define LD(f) s->f = __atomic_load_n(&g_st.f, __ATOMIC_RELAXED)   // the lock-free ones
    LD(flush_calls); LD(flushes); LD(vpools); LD(vmap_calls); LD(vpages_mapped); LD(vpages_unmapped); LD(vpages_live); LD(vmap_refused);
    s->vresolve_one = vkn_tc_sum(&g_tc, TC_VR_ONE); s->vresolve_split = vkn_tc_sum(&g_tc, TC_VR_SPLIT);   // [3.14] per thread
    s->vresolve_unmapped = vkn_tc_sum(&g_tc, TC_VR_UNMAPPED); s->vresolve_stale = vkn_tc_sum(&g_tc, TC_VR_STALE); s->vruns = vkn_tc_sum(&g_tc, TC_VR_RUNS);
    s->vresolve_joined = vkn_tc_sum(&g_tc, TC_VR_JOINED);   // [3.4] (per thread: [3.14])
    s->vtab_answers = vkn_tc_sum(&g_tc, TC_VR_TAB); s->vtab_busy = vkn_tc_sum(&g_tc, TC_VR_TAB_BUSY); s->vtab_builds = vkn_tc_sum(&g_tc, TC_VR_TAB_BUILD);   // [3.14б]
    s->map_gen = vkn_pool_map_gen();
#undef LD
}

// ---- virtual pools: a two-level page table of atomic entries, 0 = unmapped, else (pool slot << 32) | physical page ----
struct vrtab;
// [3.14б] mapver: bumped by every vkn_vpool_map after its entries; tab: the run table of the (mapver, g_pool_dead, join) it was built under
// (vkn_vpool_run_full); old: tables replaced while a reader may still hold them (freed when no lookup is in flight, or with the pool)
struct vkn_vpool { uint64_t size, npages, nleaf, tag; uint64_t **leaf; uint64_t live; uint64_t mapver; struct vrtab *tab, *old; pthread_mutex_t tmu; uint64_t builds, runs; };
vkn_vpool *vkn_vpool_create(uint64_t size, uint64_t tag) {
    if (!size) return NULL;
    vkn_vpool *v = (vkn_vpool *)calloc(1, sizeof *v); if (!v) return NULL;
    v->size = size; v->npages = (size + 4095) >> 12; v->nleaf = (v->npages + VP_LEAF - 1) / VP_LEAF; v->tag = tag;
    v->leaf = (uint64_t **)calloc((size_t)v->nleaf, sizeof *v->leaf);
    if (!v->leaf) { free(v); return NULL; }
    pthread_mutex_init(&v->tmu, NULL);   // [3.14б]
    ADD(vpools, 1);
    return v;
}
static void vtab_free_all(vkn_vpool *v);
void vkn_vpool_destroy(vkn_vpool *v) {
    if (!v) return;
    __atomic_sub_fetch(&g_st.vpages_live, __atomic_load_n(&v->live, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
    for (uint64_t l = 0; l < v->nleaf; l++) free(v->leaf[l]);
    vtab_free_all(v);   // [3.14б]
    free(v->leaf); free(v);
    __atomic_sub_fetch(&g_st.vpools, 1, __ATOMIC_RELAXED);
    vkn_pool_map_bump();   // [3.14]
}
uint64_t vkn_vpool_size(const vkn_vpool *v) { return v ? v->size : 0; }
uint64_t vkn_vpool_tag(const vkn_vpool *v) { return v ? v->tag : 0; }
static uint64_t *leaf_of(vkn_vpool *v, uint64_t l, int make) {
    uint64_t *f = __atomic_load_n(&v->leaf[l], __ATOMIC_ACQUIRE);
    if (f || !make) return f;
    uint64_t *n = (uint64_t *)calloc(VP_LEAF, sizeof *n); if (!n) return NULL;
    uint64_t *exp = NULL;
    if (__atomic_compare_exchange_n(&v->leaf[l], &exp, n, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return n;
    free(n); return exp;
}
int vkn_vpool_map(vkn_vpool *v, uint64_t voff, const vkn_pool *phys, uint64_t poff, uint64_t n) {
    ADD(vmap_calls, 1);
    if (!v || !n || ((voff | n) & 4095) || voff > v->size || n > v->size - voff || (phys && ((poff & 4095) || poff > phys->size || n > phys->size - poff)) ||
        (phys && vkn_pool_by_slot(phys->slot) != phys)) { ADD(vmap_refused, 1); return -1; }
    const uint64_t p0 = voff >> 12, np = n >> 12;
    for (uint64_t k = 0; k < np; k++) if (!leaf_of(v, (p0 + k) / VP_LEAF, phys != NULL) && phys) { ADD(vmap_refused, 1); return -1; }   // (no memory: refused before any change)
    int64_t dlive = 0;
    for (uint64_t k = 0; k < np; k++) {
        uint64_t *f = leaf_of(v, (p0 + k) / VP_LEAF, 0);
        if (!f) continue;   // unmapping a never-mapped leaf: nothing there
        const uint64_t e = phys ? (uint64_t)phys->slot << 32 | ((poff >> 12) + k) : 0;
        const uint64_t old = __atomic_exchange_n(&f[(p0 + k) % VP_LEAF], e, __ATOMIC_ACQ_REL);
        dlive += (e != 0) - (old != 0);
    }
    if (dlive) { __atomic_add_fetch(&v->live, (uint64_t)dlive, __ATOMIC_RELAXED); __atomic_add_fetch(&g_st.vpages_live, (uint64_t)dlive, __ATOMIC_RELAXED); }
    if (phys) ADD(vpages_mapped, np); else ADD(vpages_unmapped, np);
    __atomic_add_fetch(&v->mapver, 1, __ATOMIC_ACQ_REL);   // [3.14б] (after the entries: a run table built under the new version reads them)
    vkn_pool_map_bump();   // [3.14] (after the entries: a cache filled before reads the old map under the old generation)
    return 0;
}
static uint64_t entry_at(const vkn_vpool *v, uint64_t pg) {
    const uint64_t *f = __atomic_load_n(&v->leaf[pg / VP_LEAF], __ATOMIC_ACQUIRE);
    return f ? __atomic_load_n(&f[pg % VP_LEAF], __ATOMIC_ACQUIRE) : 0;
}
int vkn_vpool_resolve(const vkn_vpool *v, uint64_t voff, uint64_t n, vkn_pool **phys, uint64_t *poff, uint64_t *contig) {
    if (!v || !n || voff >= v->size || n > v->size - voff) return -1;   // (the pool records it reads: vkn_pool_by_slot's reader sections)
    const uint64_t pg0 = voff >> 12, in = voff & 4095, last = (voff + n - 1) >> 12;
    const uint64_t e0 = entry_at(v, pg0);
    vkn_pool *p = e0 ? vkn_pool_by_slot((uint32_t)(e0 >> 32)) : NULL;
    if (!p) {   // unmapped (or stale): the run of pages like it
        if (e0) TCA(TC_VR_STALE, 1);
        uint64_t pg = pg0 + 1;
        while (pg <= last) { const uint64_t e = entry_at(v, pg); if (e && vkn_pool_by_slot((uint32_t)(e >> 32))) break; pg++; }
        const uint64_t run = (pg << 12) - voff;
        *phys = NULL; *poff = 0; *contig = run < n ? run : n;
        TCA(TC_VR_UNMAPPED, 1);
        return 0;
    }
    uint64_t pg = pg0 + 1, bpg = pg0, be = e0;
    for (;;) {
        while (pg <= last && entry_at(v, pg) == be + (pg - bpg)) pg++;
        // [3.4] the next page lies in another pool: the same run when that pool is the next part of the same buffer (two neighbouring slices of one
        // arena, vkn_pool_create_shared); *phys / *poff stay those of the first page (callers bind buf_off + poff, contig bytes of the one buffer)
        if (pg > last || !__atomic_load_n(&g_vjoin, __ATOMIC_RELAXED) || !p->arena) break;
        const uint64_t e = entry_at(v, pg); const vkn_pool *q = e ? vkn_pool_by_slot((uint32_t)(e >> 32)) : NULL;
        if (!q || q->buf != p->buf || q->buf_off + ((e & 0xffffffffull) << 12) != p->buf_off + ((e0 & 0xffffffffull) << 12) + ((pg - pg0) << 12)) break;
        bpg = pg; be = e; pg++; TCA(TC_VR_JOINED, 1);
    }
    const uint64_t run = (pg << 12) - voff;
    *phys = p; *poff = ((e0 & 0xffffffffull) << 12) + in; *contig = run < n ? run : n;
    if (*contig == n) TCA(TC_VR_ONE, 1); else TCA(TC_VR_SPLIT, 1);
    return 1;
}
// [3.3 29.11] see vkn_pool.h: page by page (each page's own pool and place: no arena join - the CPU addresses of two neighbouring slices are
// not neighbours), the bytes of [voff, voff+n) whose physical bytes lie in [pcpu, pcpu+pn)
int vkn_vpool_phys_span(const vkn_vpool *v, uint64_t voff, uint64_t n, const uint8_t *pcpu, uint64_t pn, uint64_t *lo, uint64_t *hi) {
    if (!v || !n || voff >= v->size || n > v->size - voff) return -1;
    const uint64_t wlo = (uint64_t)(uintptr_t)pcpu, whi = wlo + pn, end = voff + n;
    uint64_t a = ~0ull, b = 0, lslot = 0; const vkn_pool *lp = NULL; int hit = 0;
    for (uint64_t pg = voff >> 12; (pg << 12) < end; pg++) {
        const uint64_t e = entry_at(v, pg);
        if (!e) continue;
        if (!lp || (e >> 32) != lslot) { lslot = e >> 32; lp = vkn_pool_by_slot((uint32_t)lslot); }
        if (!lp || !lp->cpu) continue;   // (its pool died: unmapped)
        const uint64_t pc = (uint64_t)(uintptr_t)lp->cpu + ((e & 0xffffffffull) << 12);   // the physical page's CPU address
        const uint64_t x = pc > wlo ? pc : wlo, y = pc + 4096 < whi ? pc + 4096 : whi;   // written bytes on this page
        if (x >= y) continue;
        uint64_t vx = (pg << 12) + (x - pc), vy = (pg << 12) + (y - pc);
        if (vx < voff) vx = voff;
        if (vy > end) vy = end;
        if (vx >= vy) continue;
        if (vx < a) a = vx;
        if (vy > b) b = vy;
        hit++;
    }
    if (!hit) return 0;
    *lo = a; *hi = b;
    return hit;
}
// [3.14 26.11] The whole run around voff that maps onto ONE physical piece: [*lo, *hi) of the virtual pool (page aligned, at most `back` bytes
// before voff's page and `fwd` after it), voff's place in phys (*poff); *hi_exact = 1 when the run truly ends at *hi (the next page maps elsewhere
// or the pool ends), 0 when the walk stopped at `fwd`. 1 = mapped, 0 = unmapped / its pool died, -1 = bounds. Counted apart (runs).
// [3.14 x 3.4] page pg continues the run of pg0 (entry e0, pool p): the next page of the same pool, or - with the arena join (g_vjoin) - the
// next part of the same buffer in a neighbouring slice of the arena (the rule of vkn_vpool_resolve)
static int run_cont(const vkn_vpool *v, const vkn_pool *p, uint64_t e0, uint64_t pg0, uint64_t pg) {
    const uint64_t e = entry_at(v, pg), m = 0xffffffffull; const int64_t d = (int64_t)pg - (int64_t)pg0;
    if (!e) return 0;
    if ((e >> 32) == (e0 >> 32)) return (int64_t)(e & m) == (int64_t)(e0 & m) + d;
    if (!__atomic_load_n(&g_vjoin, __ATOMIC_RELAXED) || !p->arena) return 0;
    const vkn_pool *q = vkn_pool_by_slot((uint32_t)(e >> 32));
    return q && q->buf == p->buf && (int64_t)(q->buf_off + ((e & m) << 12)) == (int64_t)(p->buf_off + ((e0 & m) << 12)) + d * 4096;
}
int vkn_vpool_run(const vkn_vpool *v, uint64_t voff, uint64_t back, uint64_t fwd, vkn_pool **phys, uint64_t *poff, uint64_t *lo, uint64_t *hi, int *hi_exact) {
    if (!v || voff >= v->size) return -1;
    const uint64_t pg0 = voff >> 12, e0 = entry_at(v, pg0);
    vkn_pool *p = e0 ? vkn_pool_by_slot((uint32_t)(e0 >> 32)) : NULL;
    if (!p) return 0;
    TCA(TC_VR_RUNS, 1);
    uint64_t a = pg0; const uint64_t bmax = back >> 12, fmax = fwd >> 12, np = v->npages;
    while (a > 0 && pg0 - a < bmax && run_cont(v, p, e0, pg0, a - 1)) a--;
    uint64_t b = pg0 + 1;
    while (b < np && b - pg0 - 1 < fmax && run_cont(v, p, e0, pg0, b)) b++;
    *hi_exact = b >= np || !run_cont(v, p, e0, pg0, b);
    uint64_t end = b << 12; if (end > v->size) end = v->size;
    *phys = p; *poff = ((e0 & 0xffffffffull) << 12) + (voff & 4095); *lo = a << 12; *hi = end;
    return 1;
}
// [3.14б 27.11] The run table of a virtual pool: every run of pages that maps onto ONE physical piece (the rule of vkn_vpool_run / run_cont:
// the next page of the same pool, or with the arena join the next part of the same buffer), sorted, whole - built once per (page-map version,
// pools gone, join switch) by the first lookup that needs it, then a binary search. С11: the draw threads' lookup caches missed ~0.84 times a
// draw on vertex / index ranges spread over 620 MB of virtual pools, and every miss walked up to 512 pages (vkn_vpool_run, 1 MB either way)
// for a run of at most 2 MB - most of "vb/ib" 1.93 us. A table run is exact at both ends, so a cache entry made from it covers the whole run
// (MBs; an arena of 128 MB when joined) and the next draws hit it.
typedef struct { uint64_t pg_lo, pg_hi, e0; vkn_pool *p; } vrun;   // [pg_lo, pg_hi) pages, e0 = the entry of pg_lo, p = its pool (live at the build)
typedef struct vrtab { uint64_t ver, dead; int join; uint32_t n; struct vrtab *next; vrun r[]; } vrtab;
static void vtab_free_list(vrtab *t) { while (t) { vrtab *n = t->next; free(t); t = n; } }
static void vtab_free_all(vkn_vpool *v) { vtab_free_list(v->tab); vtab_free_list(v->old); v->tab = v->old = NULL; pthread_mutex_destroy(&v->tmu); }
static vrtab *vtab_build(vkn_vpool *v, uint64_t ver, uint64_t dead, int join) {   // (under v->tmu; the tags were read BEFORE the walk)
    uint32_t cap = 64, n = 0;
    vrtab *t = (vrtab *)malloc(sizeof *t + sizeof(vrun) * cap); if (!t) return NULL;
    uint64_t pg = 0; const uint64_t np = v->npages;
    while (pg < np) {
        if (!__atomic_load_n(&v->leaf[pg / VP_LEAF], __ATOMIC_ACQUIRE)) { pg = (pg / VP_LEAF + 1) * VP_LEAF; continue; }   // (a leaf never mapped)
        const uint64_t e0 = entry_at(v, pg);
        vkn_pool *p = e0 ? vkn_pool_by_slot((uint32_t)(e0 >> 32)) : NULL;
        if (!p) { pg++; continue; }   // (unmapped, or its pool is gone: no run - vkn_vpool_run answers 0 there)
        uint64_t b = pg + 1;
        while (b < np && run_cont(v, p, e0, pg, b)) b++;
        if (n == cap) { vrtab *g = (vrtab *)realloc(t, sizeof *t + sizeof(vrun) * cap * 2); if (!g) { free(t); return NULL; } t = g; cap *= 2; }
        t->r[n++] = (vrun){pg, b, e0, p};
        pg = b;
    }
    t->ver = ver; t->dead = dead; t->join = join; t->n = n; t->next = NULL;
    v->builds++; v->runs = n; TCA(TC_VR_TAB_BUILD, 1);
    return t;
}
int vkn_vpool_run_full(vkn_vpool *v, uint64_t voff, vkn_pool **phys, uint64_t *poff, uint64_t *lo, uint64_t *hi) {
    if (!v || voff >= v->size) return -1;
    const uint64_t pg = voff >> 12;
    for (int pass = 0; pass < 2; pass++) {
        const uint64_t ver = __atomic_load_n(&v->mapver, __ATOMIC_ACQUIRE), dead = __atomic_load_n(&g_pool_dead, __ATOMIC_ACQUIRE);
        const int join = __atomic_load_n(&g_vjoin, __ATOMIC_RELAXED);
        rd_enter();
        const vrtab *t = __atomic_load_n(&v->tab, __ATOMIC_SEQ_CST);
        if (t && t->ver == ver && t->dead == dead && t->join == join) {
            uint32_t a = 0, z = t->n;   // the last run with pg_lo <= pg
            while (a < z) { const uint32_t m = (a + z) / 2; if (t->r[m].pg_lo <= pg) a = m + 1; else z = m; }
            int r = 0;
            if (a && pg < t->r[a - 1].pg_hi) {
                const vrun *x = &t->r[a - 1];
                *phys = x->p; *poff = ((x->e0 & 0xffffffffull) << 12) + (voff - (x->pg_lo << 12));   // (voff's place from the run's first page, along the one buffer)
                *lo = x->pg_lo << 12; *hi = x->pg_hi << 12 < v->size ? x->pg_hi << 12 : v->size; r = 1;
            }
            rd_exit();
            TCA(TC_VR_TAB, 1);
            return r;
        }
        rd_exit();
        if (pass || pthread_mutex_trylock(&v->tmu)) break;   // (another thread is building it: this lookup walks)
        const uint64_t ver2 = __atomic_load_n(&v->mapver, __ATOMIC_ACQUIRE), dead2 = __atomic_load_n(&g_pool_dead, __ATOMIC_ACQUIRE);
        vrtab *cur = v->tab;
        if (!cur || cur->ver != ver2 || cur->dead != dead2 || cur->join != join) {
            vrtab *nt = vtab_build(v, ver2, dead2, join);
            if (nt) {
                vrtab *old = __atomic_exchange_n(&v->tab, nt, __ATOMIC_SEQ_CST);
                if (old) { old->next = v->old; v->old = old; }
                if (v->old && rd_quiet()) { vtab_free_list(v->old); v->old = NULL; }   // (no lookup in flight: nobody holds a replaced table)
            }
        }
        pthread_mutex_unlock(&v->tmu);
    }
    TCA(TC_VR_TAB_BUSY, 1);
    return -2;
}
#endif
