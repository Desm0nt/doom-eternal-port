// [ETERNAL route B] Memory pools of our own driver (docs/NATIVE_PLAN_2026-11-25.md 3.5, package 1.3): the pool memory is Vulkan
// memory we allocate and map; the game gets the mapping as the pool's storage, so the GPU reads what the CPU writes without any copy,
// page tracking or signal (the engine signals writes only for some pool kinds, docs/native/ETR-MAP-1.md 4.3). One VkBuffer per pool:
// the GPU address of pool byte k is (buf, buf_off + k), arithmetic, no lookup. Virtual pools get a page map of their own ("virtual
// page -> physical pool + offset", the Switch GPU MMU), lock-free to read.
// Shared core: no game addresses, no NVN, no translator (dm/host/hle_etr_vkn_pool.c is the game side and passes plain arguments).
//
// Memory type per use and GPU family (vkn_pool_pick_type; KB gpu-mali.md MALI-15 / gpu-powervr.md PVR-09 / PVR-10,
// gpu-adreno-stock-vs-turnip.md): the CPU always writes through the mapping, so every type is HOST_VISIBLE; a use the engine never
// signals must be HOST_COHERENT.
//   READBACK   GPU writes, CPU reads (reports, time queries, events): coherent required; cached first (CPU reads).
//   SIGNALLED  CPU-cached memory whose writer signals its writes (NVN FlushMappedRange): cached first, coherent preferred; a
//              non-coherent cached type gets vkFlushMappedMemoryRanges on the signal (vkn_pool_flush).
//   STREAM     CPU writes with no signal, GPU reads (vertex / index / constant buffers, descriptor pools): coherent. Cached on Adreno
//              (IO-coherent: the GPU snoops the CPU caches; the type today's zero-copy imports, 0xf on Turnip), write-combined
//              (coherent, not cached) on Mali / PowerVR / Xclipse / others: there a cached coherent type is absent or snooping costs
//              (Skia / Dawn / ANGLE stream into coherent uncached; IMG: "no host cached coherent types"). DM_VK_NATIVE_POOL_CACHED
//              (0 / 1) overrides the family.
//   DEVICE     GPU data the CPU hardly touches (queue memory, ZCull): device local + host visible, coherent, write-combined.
// Self-tests (vkn_pool_init): per chosen type a 128 KB allocation: mapping below the address limit (the game keeps GPU addresses in
// 40 bits), mprotect RO / RW of the mapping (the dirty tracker protects pool pages; PVR-09: a driver mapping refused it), CPU
// write / read; with selftest 2 also the GPU: CPU pattern -> vkCmdCopyBuffer -> readback, vkCmdFillBuffer -> CPU read, 2 rounds (stale
// CPU lines or GPU caches fail it); [2.11] with selftest 3 also the second-buffer test (vkn_pool_st.c, KB ADR-09: a SECOND VkBuffer bound
// over the same memory, the GPU reads what the CPU wrote through both buffers as a copy, a uniform block and a storage buffer, 4 rounds
// with CPU rewrites in between). A failing type is dropped and the next candidate of the use tried; a use with none is off (the
// owner then keeps the engine's own path for those pools).
#ifndef DM_VKN_POOL_H
#define DM_VKN_POOL_H
#include "vkn.h"
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_PU_READBACK, VKN_PU_SIGNALLED, VKN_PU_STREAM, VKN_PU_DEVICE, VKN_PU_N };
const char *vkn_pool_use_name(int use);
// The memory type for a use (pure): bits = the types allowed (buffer requirements); family = VKN_FAM_* (vkn_policy.h);
// cached = -1 the family's default for STREAM, 0 write-combined, 1 cached. -1 = no type fits.
int vkn_pool_pick_type(const VkPhysicalDeviceMemoryProperties *mp, uint32_t bits, int family, int use, int cached);

typedef struct vkn_pool_cfg {
    int family;          // VKN_FAM_* (real device + DM_GFX_SIM_GPU: vkn_policy_family_from)
    int cached;          // -1 / 0 / 1 (above)
    int selftest;        // 0 none, 1 CPU only, 2 CPU + GPU (one-shot submits: only while nobody else uses the queue), 3 [2.11] 2 + second buffer
    uint32_t addr_bits;  // mappings must lie below 2^addr_bits (0 = no limit)
    uint32_t max_allocs; // allocations route B may hold (0 = half of maxMemoryAllocationCount)
    int device_address;  // the device enabled bufferDeviceAddress (another renderer may take device addresses of buffers over pool
                         // memory): allocations get VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, the pool buffers SHADER_DEVICE_ADDRESS usage
    int export_dmabuf;   // [pool fix 2, bisect] allocate pool memory exportable as a dma-buf (Turnip on KGSL: a dma-heap buffer imported into KGSL,
                         // the kind of memory an AHardwareBuffer import is) instead of KGSL's own GPU memory; needs the device's
                         // VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf
    int placed;          // [pool fix 2] the device enabled VK_EXT_map_memory_placed with memoryUnmapReserve (vkn_pool_create_placed); init probes that
                         // a placed mapping covers exactly the allocation's pages (else placed creation stays off, logged)
    int cond_render;     // [2.6] the device enabled VK_EXT_conditional_rendering: pool buffers get CONDITIONAL_RENDERING usage (the engine's
                         // conditions read a counter report in pool memory: package 2.6 begins conditional rendering on the pool buffer)
} vkn_pool_cfg;
// After vkn_device() exists, once (install time). 0 = at least one use has a type; one log line per use.
int vkn_pool_init(const vkn_pool_cfg *cfg);
int vkn_pool_use_type(int use);       // memory type index of the use, -1 = off
int vkn_pool_use_coherent(int use);   // 1 = no flush needed
int vkn_pool_cond_usage(void);         // [2.6] pool buffers carry VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT (cfg.cond_render)

// A pool. Public fields are fixed after create; the owner hands `cpu` to its game.
typedef struct vkn_pool {
    uint8_t *cpu; uint64_t size;           // the pool's bytes
    VkBuffer buf; uint64_t buf_off;        // GPU address of byte k = (buf, buf_off + k); VK_NULL_HANDLE for a wrapped pool
    VkDeviceMemory mem; uint64_t mem_off;  // byte k lies at mem_off + k of mem
    uint32_t mtype, slot;                  // memory type; table slot (index | generation << 16, never 0)
    uint8_t use, coherent, wrapped, placed;   // placed: 1 mapped at the owner's address (vkn_pool_create_placed), 2 that mapping taken away (released)
    uint64_t tag;                          // the owner's key (engine pool number)
    // private
    uint64_t alloc, release_ns, room; void *map_base; int refs, released; struct vkn_pool *next;   // room: placed bytes under cpu
    uint8_t imported;                      // [2.13] vkn_pool_import_fd: the owner's memory, bindable (not ours to map)
    uint8_t shared;                        // [3.4] vkn_pool_create_shared: our memory under the owner's storage (a slice of an arena)
    uint8_t arena_keep;                    // [3.4] the storage could not leave the arena at release: the slice is never given out again
    void *arena;                           // [3.4] the arena the slice is of (buf / mem are the arena's; buf_off = mem_off = the slice)
} vkn_pool;
// size / align rounded up to the host page (align then to a power of two). NULL = refused (*why says why; no Vulkan object left).
vkn_pool *vkn_pool_create(uint64_t size, uint64_t align, int use, uint64_t tag, const char **why);
// [pool fix 2] The same, mapped at an address the OWNER chooses (VK_EXT_map_memory_placed): take(ctx, bytes, align) returns page-aligned room of
// `bytes` (the allocation's pages, page-rounded) where the mapping goes (MAP_FIXED over it), give(ctx, at) gets it back when creation fails.
// p->placed = 1, p->room = bytes. Releasing such a pool (vkn_pool_release) takes the mapping away at once (the pages under `at` become private
// anonymous read / write zero pages again, race-free through VK_MEMORY_UNMAP_RESERVE_BIT_EXT) while the memory itself goes after the grace, so
// the owner may hand `at` back to whoever gave it right after the release. NULL = refused (*why; nothing taken is kept, give() was called).
typedef void *(*vkn_pool_take_fn)(void *ctx, uint64_t bytes, uint64_t align);
typedef void (*vkn_pool_give_fn)(void *ctx, void *at);
vkn_pool *vkn_pool_create_placed(uint64_t size, uint64_t align, int use, uint64_t tag, vkn_pool_take_fn take, vkn_pool_give_fn give, void *ctx, const char **why);
int vkn_pool_placed_on(void);   // init found placed mappings usable
// Foreign host memory (the engine's own storage) registered for lookups and as a page-map target; no GPU buffer.
vkn_pool *vkn_pool_wrap(void *cpu, uint64_t size, uint64_t tag);
// [2.13] Foreign memory the GPU can bind: `fd` is a dma-buf of exactly the pages under [cpu, cpu+size) (the owner keeps its CPU mapping):
// imported (VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf), a VkBuffer over it; lookups resolve to it like to our pools. The fd
// is consumed (closed on failure). NULL = refused (*why).
vkn_pool *vkn_pool_import_fd(void *cpu, uint64_t size, int fd, uint64_t tag, const char **why);
// [3.4] Our memory UNDER the owner's storage [cpu, cpu+size) (page aligned), as a slice of an ARENA: one memory object + one VkBuffer of
// the configured arena size (vkn_pool_shared_config; first fit, lowest offset first, so pools made one after another are neighbours and a
// range over two of them is one run of one buffer: vkn_vpool_resolve joins them). Kinds: VKN_SHARED_EXPORT = Vulkan memory allocated
// exportable as a dma-buf (VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf; KB ADR-09), VKN_SHARED_AHB = an AHardwareBuffer
// BLOB imported (the old path's own kind; Android only). Coherent host-visible types only. The slice of the arena's dma-buf is mapped
// MAP_SHARED | MAP_FIXED over the storage with the bytes that were there carried over (pages not all zero), so the owner keeps its address,
// its CPU sees the very pages the GPU binds, and it may alias them elsewhere: *fd = a dup of the arena's dma-buf (the caller owns it), *fd_off
// = the slice's offset in it. Released: the storage moves to private pages with the same bytes when the arena is bigger than the slice (the
// slice holds another pool after the grace), else stays on the dma-buf; the arena goes with its last slice. NULL = refused (*why): the
// storage keeps its bytes (if the MAP_FIXED itself failed, on fresh private pages).
enum { VKN_SHARED_EXPORT = 1, VKN_SHARED_AHB = 2 };
vkn_pool *vkn_pool_create_shared(void *cpu, uint64_t size, uint64_t tag, int *fd, uint64_t *fd_off, const char **why);
void vkn_pool_shared_config(int kind, uint64_t arena_bytes);   // the kind of new arenas, their size (<= a pool's size: one arena per pool); default export, 128 MB
// [3.4] The boot test of a kind (only while nobody else uses the queue): two neighbouring 128 KB slices of one arena over anonymous memory
// with a pattern; they must be neighbours in one buffer; the pattern must survive the move; a second CPU mapping of the dma-buf at the
// slice's offset (the alias a virtual pool makes) sees the storage's writes; the CPU writes and the GPU reads through a SECOND buffer
// (vkn_pool_alias_test: copy, uniform, storage, 4 rounds); the GPU fills through the arena's buffer and the CPU reads it through the storage
// and the alias. 0 = passed, -1 = failed (*why).
int vkn_pool_shared_selftest(int kind, const char **why);
void vkn_pool_arena_stats(uint64_t *live, uint64_t *bytes, uint64_t *made, uint64_t *freed);
void vkn_vpool_set_join(int on);   // [3.4] vkn_vpool_resolve joins neighbouring slices of one arena into one run (default 1)
// The owner is done: lookups miss at once; the memory goes once VKN_POOL_GRACE_MS passed and no borrower holds it (vkn_pool_collect).
void vkn_pool_release(vkn_pool *p);
enum { VKN_POOL_GRACE_MS = 2000 };
void vkn_pool_set_grace_ms(uint32_t ms);              // host tests (default VKN_POOL_GRACE_MS)
void vkn_pool_collect(int force);                      // frees what is due (force: everything released, borrowers or not)
vkn_pool *vkn_pool_find(const void *cpu, uint64_t n);  // the live pool holding [cpu, cpu+n), lock-free; NULL = none
vkn_pool *vkn_pool_by_slot(uint32_t slot);             // live only
// [cpu, cpu+n) -> (buffer, offset): 0 = ok, -1 = not one live non-wrapped pool
int vkn_pool_resolve(const void *cpu, uint64_t n, VkBuffer *buf, uint64_t *off);
// The writer signalled [off, off+n): vkFlushMappedMemoryRanges on a non-coherent type (atom-aligned), counted either way.
void vkn_pool_flush(const vkn_pool *p, uint64_t off, uint64_t n);
// Another renderer binds the same memory (mode 2: the translator's zero-copy chunks): 1 = [cpu, cpu+n) is in one of our non-wrapped
// pools, one reference taken (the memory outlives it), *mem / *mem_off (offset of cpu in mem) / *mtype set. 0 = not ours.
int vkn_pool_borrow(const void *cpu, uint64_t n, VkDeviceMemory *mem, uint64_t *mem_off, uint32_t *mtype);
void vkn_pool_unborrow(VkDeviceMemory mem);
// [pool fix 2, bisect] lend = 0: vkn_pool_borrow answers 0 for every pool (the other renderer maps / copies the range as foreign memory). Default 1.
void vkn_pool_set_lend(int on);   // 2: not lent AND the other renderer must not map the range (vkn_pool_zc_skip)
// [pool fix 2, bisect] lend 2: 1 = [cpu, cpu+n) lies in one of our pools and the other renderer keeps it off its zero-copy (copies on the CPU)
int vkn_pool_zc_skip(const void *cpu, uint64_t n);
int vkn_pool_count(void);   // live pools (wrapped included); cheap

typedef struct vkn_pool_stats {
    uint64_t live[VKN_PU_N], bytes[VKN_PU_N], wrapped, wrapped_bytes, imported, imported_bytes;   // [2.13] imported: vkn_pool_import_fd, live
    uint64_t shared, shared_bytes, shared_made, shared_refused;                                    // [3.4] vkn_pool_create_shared: live, made, refused
    uint64_t created, refused, released, freed, pending, borrows, unborrows, borrowed_live;
    uint64_t flush_calls, flushes, allocs;
    uint64_t placed, placed_live, unplaced, place_refused;   // [pool fix 2] placed pools made / live / mappings taken away at release / placed creations refused
    uint64_t vpools, vmap_calls, vpages_mapped, vpages_unmapped, vpages_live, vmap_refused, vresolve_one, vresolve_split, vresolve_unmapped, vresolve_stale;
    uint64_t vruns, map_gen;   // [3.14] vkn_vpool_run calls; the lookup map's generation now
    uint64_t vresolve_joined;   // [3.4] runs that went on into the neighbouring slice of the same arena
    uint64_t vtab_answers, vtab_busy, vtab_builds;   // [3.14б] vkn_vpool_run_full: answers from the run tables, lookups that walked (a table being built), tables built
    uint64_t snap_nomem;   // [5.5f.7 2.12] no memory for a lookup snapshot: a make refused / a release's entry cleared in place
} vkn_pool_stats;
void vkn_pool_stats_get(vkn_pool_stats *s);

// ---- virtual pools: the page map (4 KB pages; voff / poff / n page aligned) ----
typedef struct vkn_vpool vkn_vpool;
vkn_vpool *vkn_vpool_create(uint64_t size, uint64_t tag);
void vkn_vpool_destroy(vkn_vpool *v);     // the caller made sure nobody resolves through it any more
uint64_t vkn_vpool_size(const vkn_vpool *v);
uint64_t vkn_vpool_tag(const vkn_vpool *v);
// Maps [voff, voff+n) onto [poff, poff+n) of phys (wrapped or not); phys NULL unmaps. 0 = ok, -1 = refused (alignment, bounds, dead
// pool: nothing changed).
int vkn_vpool_map(vkn_vpool *v, uint64_t voff, const vkn_pool *phys, uint64_t poff, uint64_t n);
// The piece at voff (n >= 1, voff + n within the pool): 1 = mapped, *phys / *poff = where voff lies, *contig = bytes from voff that are
// one piece of that pool (<= n); 0 = unmapped (or its pool died: counted as stale), *contig = bytes from voff unmapped; -1 = bounds.
int vkn_vpool_resolve(const vkn_vpool *v, uint64_t voff, uint64_t n, vkn_pool **phys, uint64_t *poff, uint64_t *contig);
// [3.3 29.11] The writer wrote PHYSICAL bytes [pcpu, pcpu+pn) (CPU addresses of physical pools); which bytes of the virtual range
// [voff, voff+n) show them: [*lo, *hi) (virtual offsets, byte exact at both ends; the span of every hit, so a range mapped out of order is
// covered whole). Returns the pages hit (> 0), 0 = none of the written bytes is mapped there, -1 = bounds. Lock-free (as vkn_vpool_resolve).
int vkn_vpool_phys_span(const vkn_vpool *v, uint64_t voff, uint64_t n, const uint8_t *pcpu, uint64_t pn, uint64_t *lo, uint64_t *hi);
// [3.14 26.11] The run of pages around voff that maps onto one physical piece - one buffer, the arena join of vkn_vpool_resolve included - (a lookup cache entry): [*lo, *hi) of the pool, at most `back`
// bytes before voff's page and `fwd` after it; *poff = where voff lies in *phys; *hi_exact = the run really ends at *hi. 1 = mapped, 0 =
// unmapped (or its pool died), -1 = bounds.
int vkn_vpool_run(const vkn_vpool *v, uint64_t voff, uint64_t back, uint64_t fwd, vkn_pool **phys, uint64_t *poff, uint64_t *lo, uint64_t *hi, int *hi_exact);
// [3.14б 27.11] The same run WHOLE (exact at both ends, no walk limit) from the pool's run table (built once per page-map version / pools gone /
// join switch by the first lookup that needs it, then a binary search). *phys = the pool of the run's FIRST page, *poff = voff's place counted
// from that page along the one buffer (buf_off + poff names the same byte vkn_vpool_resolve gives). 1 = mapped, 0 = unmapped / its pool
// died, -1 = bounds, -2 = no table now (another thread is building it: walk with vkn_vpool_run). Lock-free readers (the pool's reader sections).
int vkn_vpool_run_full(vkn_vpool *v, uint64_t voff, vkn_pool **phys, uint64_t *poff, uint64_t *lo, uint64_t *hi);
// [3.14 26.11] The lookup map's generation: bumped by every pool made / released (a snapshot published), page-map change, virtual pool
// destroyed, and by an owner whose own range table changed (vkn_pool_map_bump). A cached lookup is valid while it is the one it was made under.
uint64_t vkn_pool_map_gen(void);
void vkn_pool_map_bump(void);
// [3.14 26.11] 1 (default): every lookup thread counts itself in its own slot (no shared read-modify-write); 0 = the one global count (bisect)
void vkn_pool_set_rd_local(int on);

// ---- the GPU self-test of one memory type (vkn_pool_init runs it; tests call it directly). 0 = passed, else *why. ----
// gpu: 0 CPU only, 1 + the copy / fill through the allocation's own buffer, 2 [2.11] + vkn_pool_alias_test.
int vkn_pool_selftest_type(uint32_t type, int gpu, uint32_t addr_bits, const char **why);
// [2.11] vkn_pool_st.c: the second-buffer test of one allocation. own = a buffer bound at 0 of mem that covers [at, at + 64 KB), cpu = the
// mapping of byte `at`, exportable = mem was allocated as a dma-buf export (the second buffer then declares the handle type). 0 = passed
// through both buffers, 1 = passed but the second buffer could not be bound here (own buffer only; *note says why), -1 = failed (*why).
int vkn_pool_alias_test(VkBuffer own, VkDeviceMemory mem, uint64_t at, uint8_t *cpu, uint32_t type, int coherent, int exportable, uint32_t rounds,
                        char *note, size_t note_n, const char **why);
const uint32_t *vkn_pool_st_spv(size_t *words);   // its compute shader (vkn_pool_st.comp; the host tests' mock runs it on the CPU)
uint32_t vkn_pool_failed_types(void);             // memory types the last vkn_pool_init dropped after a failed self-test (bit per type)
int vkn_pool_export_on(void);                      // the last init allocated exportable (dma-buf) memory
void vkn_pool_alias_counts(uint32_t *runs, uint32_t *own_only);   // second-buffer tests the last init ran / of them through the own buffer only

#ifdef __cplusplus
}
#endif
#endif
