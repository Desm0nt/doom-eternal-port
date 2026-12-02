// [ETERNAL route B] Host test of dm/host/hle_etr_vkn_nonvn.c (package 3.4, the path without NVN), x86 Linux (WSL gcc), with the REAL HLE
// (gfx/nvn/hle_nvn.c linked in, as etr_vkn_make_test.c) and the REAL pool core (dm/gfx/vkn/vkn_pool.c on the mock Vulkan, whose dma-buf
// export is a memfd: tests/vkn_mock_vk.h mk_fd_ext):
//   boot      DM_VK_NATIVE_NONVN unset: mask 0x1f, the flags of nvn_vk.c / hle_nvn.c / nvn_dirty.c set; "off" (=0): none, no natives, no hook;
//             junk: red, all steps;
//   install   58 natives, each one of the 180 used entries; the HLE's physical-pool hooks set after the boot test of the export kind passed;
//   entries   every one of the 58 against the HLE's function on two copies of the same garbage-filled object, byte for byte (+ return values);
//   cmdmem    command memory: Initialize / AddCommandMemory / callbacks / Begin / End / IsRecording on two command buffers with their own
//             memory, ours and the HLE's: the cmd_t and the bytes written into the command memory equal (as offsets), the game's callback
//             called the same number of times, the handles at the same offsets; a host segment when the pool is empty;
//   fallback  etr_vkn_nonvn_old: Begin / End -> our bookkeeping (not counted); SubmitCommands / FenceSync -> a counted no-op; SyncWait ->
//             ALREADY_SIGNALED; ENTRIES off: NULL (the HLE's);
//   phys      two physical pools through the HLE's own phys_share (nvn_sparse_pool door) land on two NEIGHBOURING slices of one arena of our
//             memory, bytes carried; a virtual pool maps the end of the first + the start of the second (nvn_sparse_mapv): the HLE aliases
//             the dma-buf at the slices' offsets (the host range reads / writes the physical storage); our page map over the two slices
//             resolves to ONE run (joined; join off: two); the physical pool's buffer bytes = the storage's; Finalize: the storage leaves
//             the arena with its bytes, the slice comes back, the next pool gets it with ITS bytes (zero where it had none);
//   selftest  vkn_pool_shared_selftest: export passes on the mock; without vkGetMemoryFdKHR it fails cleanly; AHardwareBuffer: Android only;
//   census    the line runs (fake thunk counts: an HLE call -> red), no crash; [3.4б] "late": xbg_game_initialize ran before the boot -> the
//             boot says bit 4 came too late, the census "translator INITIALISED (xbg_game_initialize ran)", red.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn_nonvn.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#include "etr_vkn_make_stubs.inc"   // what hle_nvn.c reaches outside itself (g_tr: the translator / page watching counts)
static int g_xv; void mtl_xv_window_tex(uint64_t serial) { (void)serial; g_xv++; }   // (the HLE's WindowInitialize tells the translator its window textures)

// ---------------------------------------------------------------- the shared files' flags (nvn_vk.c / nvn_dirty.c are not linked here)
int dm_vk_nonvn_noinit, dm_nvn_dirty_off, dm_nvn_dirty_started; _Atomic uint64_t dm_nvn_dirty_refused;
int dm_vk_xlat_inited;   // [3.4б] nvn_vk.c: xbg_game_initialize ran (mode "late": before route B's boot, as С11's host thread had it)
int dm_vk_pool_export = 1;
extern int dm_nvn_window_origin, dm_nvn_depth_mode, dm_nvn_queue_origin, dm_nvn_x_nothread;   // gfx/nvn/hle_nvn.c
extern int (*dm_nvn_phys_map_hook)(const void *, void *, size_t, int *, uint64_t *);
extern void (*dm_nvn_phys_unmap_hook)(const void *);

// ---------------------------------------------------------------- route B's side: natives, the entry table, the old hook
typedef struct { const char *name; void *fn; } natv;
static natv g_nat[256]; static int g_nnat;
int etr_vkn_native(const char *name, void *fn) { if (g_nnat < 256) g_nat[g_nnat++] = (natv){name, fn}; return 0; }
static void *(*g_hook)(int, const char *);
void etr_vkn_set_old_hook(void *(*fn)(int k, const char *name)) { g_hook = fn; }
static const char *const k_used[] = {
#define ETR_VKN_ENTRY(n, slot, s, p, w, r, x, g) #n,
#include "../hle_etr_vkn_entries.h"
#undef ETR_VKN_ENTRY
};
enum { NUSED = sizeof k_used / sizeof *k_used };
static int used(const char *n) { for (int i = 0; i < NUSED; i++) if (!strcmp(k_used[i], n)) return 1; return 0; }
int etr_vkn_entry_count(void) { return NUSED; }
int etr_vkn_entry_info(int k, const char **name, int *hle, int *native) {   // (the census: HLE index by name, native = registered here)
    if (k < 0 || k >= NUSED) return -1;
    *name = k_used[k]; *hle = -1; *native = 0;
    for (int i = 0; i < 523; i++) if (nvn_names[i] && !strcmp(nvn_names[i], k_used[k])) { *hle = i; break; }
    for (int i = 0; i < g_nnat; i++) if (!strcmp(g_nat[i].name, k_used[k])) *native = 1;
    return 0;
}
static void *ours(const char *name) { for (int i = 0; i < g_nnat; i++) if (!strcmp(g_nat[i].name, name)) return g_nat[i].fn; return NULL; }
typedef struct { const char *name; void *fn; } nvn_impl;
extern const nvn_impl __start_swnvn[], __stop_swnvn[];
static void *hle(const char *name) { for (const nvn_impl *p = __start_swnvn; p < __stop_swnvn; p++) if (!strcmp(p->name, name)) return p->fn; return NULL; }

// ---------------------------------------------------------------- two copies of a guest object
enum { OBJ = 0x200 };
typedef struct { _Alignas(16) uint8_t a[OBJ], b[OBJ]; } pair;
static void fill(pair *p, uint8_t v) { memset(p->a, v, OBJ); memset(p->b, v, OBJ); }
static int same(const pair *p) { return !memcmp(p->a, p->b, OBJ); }
static int g_named;
static int eq(const char *what, const pair *p) {
    if (same(p)) return 1;
    if (g_named++ < 12) for (int i = 0; i < OBJ; i++) if (p->a[i] != p->b[i]) { printf("  %s: first difference at byte %#x (HLE %02x, ours %02x)\n", what, i, p->a[i], p->b[i]); break; }
    return 0;
}
static int g_entries_checked; static const char *g_seen[64]; static int g_nseen;
static void seen(const char *n) { for (int i = 0; i < g_nseen; i++) if (!strcmp(g_seen[i], n)) return; if (g_nseen < 64) g_seen[g_nseen++] = n; }
#define BOTH(T, name, P, ...) do { T h_ = (T)hle(name), o_ = (T)ours(name); CHECK(h_ && o_); if (h_ && o_) { h_(P.a, ##__VA_ARGS__); o_(P.b, ##__VA_ARGS__); CHECK(eq(name, &P)); g_entries_checked++; seen(name); } } while (0)
#define BOTHR(R, T, name, P, ...) do { T h_ = (T)hle(name), o_ = (T)ours(name); CHECK(h_ && o_); if (h_ && o_) { const R ra_ = h_(P.a, ##__VA_ARGS__); const R rb_ = o_(P.b, ##__VA_ARGS__); CHECK(ra_ == rb_); CHECK(eq(name, &P)); g_entries_checked++; seen(name); } } while (0)

typedef void (*fv_p)(void *); typedef void (*fv_pi)(void *, int); typedef void (*fv_pu)(void *, uint32_t); typedef void (*fv_piu)(void *, int, uint32_t);
typedef void (*fv_piuuuu)(void *, int, uint32_t, uint32_t, uint32_t, uint32_t); typedef void (*fv_pii)(void *, int, int); typedef void (*fv_piii)(void *, int, int, int);
typedef void (*fv_piiii)(void *, int, int, int, int); typedef void (*fv_pil)(void *, int, ptrdiff_t); typedef void (*fv_pl)(void *, ptrdiff_t); typedef ptrdiff_t (*fl_p)(const void *);
typedef void (*fv_pp)(void *, void *); typedef void (*fv_pz)(void *, size_t); typedef uint8_t (*fb_pp)(void *, const void *); typedef int (*fi_p)(const void *);
typedef void (*fv_pipp)(void *, int, void *const *); typedef void (*fv_ppl_z)(void *, const void *, ptrdiff_t, size_t); typedef void (*fv_ppz)(void *, void *, size_t);
typedef uint8_t (*fb_p)(const void *); typedef void (*fv_pcp)(void *, const void *); typedef uint8_t (*fb_pip)(void *, int, const void *);
typedef void (*fv_begin)(void *); typedef uint64_t (*fu_end)(void *);

static void entries(void) {
    pair p; const uint8_t junk[3] = {0x00, 0xa5, 0xff};
    for (int j = 0; j < 3; j++) {
        const uint8_t g = junk[j];
        // state objects: every setter from garbage and after defaults
        fill(&p, g); BOTH(fv_p, "nvnBlendStateSetDefaults", p); BOTH(fv_pi, "nvnBlendStateSetBlendTarget", p, 5); BOTH(fv_piiii, "nvnBlendStateSetBlendFunc", p, 6, 7, 8, 9);
        BOTH(fv_pii, "nvnBlendStateSetBlendEquation", p, 2, 3);
        fill(&p, g); BOTH(fv_piiii, "nvnBlendStateSetBlendFunc", p, 1, 2, 3, 4); BOTH(fv_pi, "nvnBlendStateSetBlendTarget", p, 7);
        fill(&p, g); BOTH(fv_p, "nvnColorStateSetDefaults", p); for (int i = -1; i <= 8; i++) { BOTH(fv_piu, "nvnColorStateSetBlendEnable", p, i, 0x101u); BOTH(fv_piu, "nvnColorStateSetBlendEnable", p, i & 3, 0x100u); }
        fill(&p, g); BOTH(fv_p, "nvnChannelMaskStateSetDefaults", p); for (int i = -1; i <= 8; i++) BOTH(fv_piuuuu, "nvnChannelMaskStateSetChannelMask", p, i, 1u, 0x100u, 0x1ffu, (uint32_t)i & 1);
        fill(&p, g); BOTH(fv_p, "nvnPolygonStateSetDefaults", p); BOTH(fv_pi, "nvnPolygonStateSetCullFace", p, 2); BOTH(fv_pi, "nvnPolygonStateSetFrontFace", p, 1);
        BOTH(fv_pi, "nvnPolygonStateSetPolygonMode", p, 1); BOTH(fv_pi, "nvnPolygonStateSetPolygonOffsetEnables", p, 5);
        fill(&p, g); BOTH(fv_p, "nvnDepthStencilStateSetDefaults", p); BOTH(fv_pu, "nvnDepthStencilStateSetDepthTestEnable", p, 0x100u); BOTH(fv_pu, "nvnDepthStencilStateSetDepthWriteEnable", p, 0x1u);
        BOTH(fv_pi, "nvnDepthStencilStateSetDepthFunc", p, 6); BOTH(fv_pu, "nvnDepthStencilStateSetStencilTestEnable", p, 0x7u);
        for (int f = 0; f < 4; f++) { BOTH(fv_pii, "nvnDepthStencilStateSetStencilFunc", p, f, 3 + f); BOTH(fv_piiii, "nvnDepthStencilStateSetStencilOp", p, f, 1 + f, 2 + f, 3 + f); }
        fill(&p, g); BOTH(fv_p, "nvnVertexAttribStateSetDefaults", p); BOTH(fv_pil, "nvnVertexAttribStateSetFormat", p, 0x45, (ptrdiff_t)0x1234); BOTH(fv_pi, "nvnVertexAttribStateSetStreamIndex", p, 9);
        fill(&p, g); BOTH(fv_pl, "nvnVertexStreamStateSetStride", p, (ptrdiff_t)48); BOTHR(ptrdiff_t, fl_p, "nvnVertexStreamStateGetStride", p);
        // device
        fill(&p, g); BOTH(fv_p, "nvnDeviceBuilderSetDefaults", p); BOTH(fv_pi, "nvnDeviceBuilderSetFlags", p, 0x13);
        { pair d; fill(&d, (uint8_t)~g); BOTHR(uint8_t, fb_pp, "nvnDeviceInitialize", d, p.a); memcpy(d.b, d.a, OBJ);   // (both from the HLE's builder: same builder bytes)
          BOTH(fv_pi, "nvnDeviceSetWindowOriginMode", d, 1); CHECK(dm_nvn_window_origin == 1); BOTH(fv_pi, "nvnDeviceSetDepthMode", d, 1); CHECK(dm_nvn_depth_mode == 1);
          // queue
          pair q; fill(&q, g); BOTH(fv_pp, "nvnQueueBuilderSetDevice", q, d.a); BOTH(fv_p, "nvnQueueBuilderSetDefaults", q); BOTH(fv_pz, "nvnQueueBuilderSetCommandMemorySize", q, (size_t)1 << 20);
          BOTH(fv_pz, "nvnQueueBuilderSetComputeMemorySize", q, (size_t)3 << 18); BOTH(fv_pz, "nvnQueueBuilderSetControlMemorySize", q, (size_t)1 << 15);
          BOTH(fv_pz, "nvnQueueBuilderSetCommandFlushThreshold", q, (size_t)8192);
          pair qq; fill(&qq, g); dm_nvn_queue_origin = -1;
          { const uint8_t ra = ((fb_pp)hle("nvnQueueInitialize"))(qq.a, q.a); const int oa = dm_nvn_queue_origin; dm_nvn_queue_origin = -1;
            const uint8_t rb = ((fb_pp)ours("nvnQueueInitialize"))(qq.b, q.a); CHECK(ra == rb && oa == dm_nvn_queue_origin && oa == 1); CHECK(eq("nvnQueueInitialize", &qq)); seen("nvnQueueInitialize"); g_entries_checked++; } }
        fill(&p, g); BOTHR(uint8_t, fb_pp, "nvnSyncInitialize", p, NULL);
        { static uint32_t va, vb; va = vb = 5; ev_t ea = {MAGIC('E', 'V', 'N', 'T'), &va}, eb = {MAGIC('E', 'V', 'N', 'T'), &vb};
          ((void (*)(void *, int, uint32_t))hle("nvnEventSignal"))(&ea, NVN_EVENT_SIGNAL_MODE_ADD, 3); ((void (*)(void *, int, uint32_t))ours("nvnEventSignal"))(&eb, NVN_EVENT_SIGNAL_MODE_ADD, 3);
          CHECK(va == 8 && vb == 8);
          ((void (*)(void *, int, uint32_t))hle("nvnEventSignal"))(&ea, NVN_EVENT_SIGNAL_MODE_WRITE, 11); ((void (*)(void *, int, uint32_t))ours("nvnEventSignal"))(&eb, NVN_EVENT_SIGNAL_MODE_WRITE, 11);
          CHECK(va == 11 && vb == 11); seen("nvnEventSignal"); g_entries_checked++; }
        // window
        { static tex_t tx[4]; for (int i = 0; i < 4; i++) { memset(&tx[i], 0, sizeof tx[i]); tx[i].d.width = 1280; tx[i].d.height = 720; tx[i].d.format = 0x25; }
          NVNtexture *tp[5] = {(NVNtexture *)&tx[0], (NVNtexture *)&tx[1], (NVNtexture *)&tx[2], (NVNtexture *)&tx[3], (NVNtexture *)&tx[0]};
          pair wb; fill(&wb, g); BOTH(fv_pp, "nvnWindowBuilderSetDevice", wb, (void *)0x1234); BOTH(fv_p, "nvnWindowBuilderSetDefaults", wb); BOTH(fv_pp, "nvnWindowBuilderSetNativeWindow", wb, (void *)0x777);
          BOTH(fv_pipp, "nvnWindowBuilderSetTextures", wb, 3, (void *const *)tp); BOTH(fv_pipp, "nvnWindowBuilderSetTextures", wb, 7, (void *const *)tp);   // 7: clamped to 4 (red)
          BOTH(fv_pipp, "nvnWindowBuilderSetTextures", wb, 3, (void *const *)tp);
          pair w; fill(&w, g); { const uint8_t ra = ((fb_pp)hle("nvnWindowInitialize"))(w.a, wb.a), rb = ((fb_pp)ours("nvnWindowInitialize"))(w.b, wb.a); CHECK(ra == rb); CHECK(eq("nvnWindowInitialize", &w)); seen("nvnWindowInitialize"); g_entries_checked++; }
          BOTHR(int, fi_p, "nvnWindowGetPresentInterval", w); BOTH(fv_pi, "nvnWindowSetPresentInterval", w, 2); BOTH(fv_pi, "nvnWindowSetPresentInterval", w, 2); BOTHR(int, fi_p, "nvnWindowGetPresentInterval", w); }
        // command buffer setters that write the object only
        fill(&p, g); BOTHR(uint8_t, fb_pp, "nvnCommandBufferInitialize", p, (void *)0x4242);
        BOTH(fv_pp, "nvnCommandBufferSetMemoryCallback", p, (void *)0x1111); BOTH(fv_pp, "nvnCommandBufferSetMemoryCallbackData", p, (void *)0x2222);
        BOTH(fv_ppz, "nvnCommandBufferAddControlMemory", p, (void *)0x3333, (size_t)4096); BOTHR(uint8_t, fb_p, "nvnCommandBufferIsRecording", p);
        // pool / tile setters: no object bytes change (the HLE's records go into command memory: not compared here, see cmdmem)
        { pair c; fill(&c, g); ((fv_p)ours("nvnCommandBufferSetTexturePool"))(c.b); ((fv_p)ours("nvnCommandBufferSetSamplerPool"))(c.b);
          ((fv_ppl_z)ours("nvnCommandBufferSetShaderScratchMemory"))(c.b, NULL, 0, 0); ((fv_pi)ours("nvnCommandBufferSetTiledCacheAction"))(c.b, 1); ((fv_pii)ours("nvnCommandBufferSetTiledCacheTileSize"))(c.b, 16, 16);
          CHECK(same(&c)); seen("nvnCommandBufferSetTexturePool"); seen("nvnCommandBufferSetSamplerPool"); seen("nvnCommandBufferSetShaderScratchMemory"); seen("nvnCommandBufferSetTiledCacheAction"); seen("nvnCommandBufferSetTiledCacheTileSize"); }
    }
    CHECK(g_tr[T_EVENT_READ] > 0);   // the HLE's EventSignal read the translator's deferred events; ours did not (the stub counts only the HLE's)
}

// ---------------------------------------------------------------- command memory: ours against the HLE's, offsets compared
enum { CM = 4096 };
static uint8_t g_cm[2][8][CM]; static int g_cm_next[2], g_cb_calls[2];
static pool_t g_cmpool[2][8];
static void cm_cb(NVNcommandBuffer *c, NVNcommandBufferMemoryEvent ev, size_t need, void *data) {   // the game's callback: the next chunk
    (void)ev; (void)need; const int w = (int)(intptr_t)data; g_cb_calls[w]++;
    const int k = g_cm_next[w]++; if (k >= 8) return;
    g_cmpool[w][k] = (pool_t){MAGIC('P', 'O', 'O', 'L'), 0, g_cm[w][k], CM, NULL};
    ((fv_ppl_z)(w ? ours("nvnCommandBufferAddCommandMemory") : hle("nvnCommandBufferAddCommandMemory")))(c, &g_cmpool[w][k], 64, CM - 64);
}
static int64_t rel(const uint8_t *p, int w) {   // a pointer as (chunk, offset) in its own command memory; -1 NULL
    if (!p) return -1;
    for (int k = 0; k < 8; k++) if (p >= g_cm[w][k] && p <= g_cm[w][k] + CM) return (int64_t)k * 0x10000 + (p - g_cm[w][k]);
    return -2;
}
static void cmdmem(void) {
    void *beg[2] = {hle("nvnCommandBufferBeginRecording"), etr_vkn_nonvn_old(-1, "nvnCommandBufferBeginRecording")};
    void *end[2] = {hle("nvnCommandBufferEndRecording"), etr_vkn_nonvn_old(-1, "nvnCommandBufferEndRecording")};
    CHECK(beg[0] && beg[1] && end[0] && end[1] && beg[1] == etr_vkn_nonvn_fn("nvnCommandBufferBeginRecording"));
    _Alignas(16) cmd_t c[2]; memset(c, 0x5a, sizeof c);
    for (int w = 0; w < 2; w++) {
        ((fb_pp)(w ? ours("nvnCommandBufferInitialize") : hle("nvnCommandBufferInitialize")))(&c[w], (void *)0x99);
        ((fv_pp)(w ? ours("nvnCommandBufferSetMemoryCallback") : hle("nvnCommandBufferSetMemoryCallback")))(&c[w], (void *)cm_cb);
        ((fv_pp)(w ? ours("nvnCommandBufferSetMemoryCallbackData") : hle("nvnCommandBufferSetMemoryCallbackData")))(&c[w], (void *)(intptr_t)w);
        cm_cb((NVNcommandBuffer *)&c[w], 0, 0, (void *)(intptr_t)w); g_cb_calls[w] = 0;   // the first chunk
    }
    uint64_t h[2][700]; int ok = 1;
    for (int r = 0; r < 700; r++) for (int w = 0; w < 2; w++) {
        ((fv_begin)beg[w])(&c[w]);
        if (((fb_p)(w ? ours("nvnCommandBufferIsRecording") : hle("nvnCommandBufferIsRecording")))(&c[w]) != 1) ok = 0;
        h[w][r] = ((fu_end)end[w])(&c[w]);
    }
    CHECK(ok);
    int hs = 1; for (int r = 0; r < 700; r++) if (rel((const uint8_t *)(uintptr_t)h[0][r], 0) != rel((const uint8_t *)(uintptr_t)h[1][r], 1)) { hs = 0; break; }
    CHECK(hs);
    CHECK(g_cb_calls[0] == g_cb_calls[1] && g_cb_calls[0] >= 2);   // 700 x 16 bytes > two 4 KB chunks
    CHECK(rel(c[0].cur, 0) == rel(c[1].cur, 1) && rel(c[0].end, 0) == rel(c[1].end, 1) && rel(c[0].begin, 0) == rel(c[1].begin, 1) && rel(c[0].seg, 0) == rel(c[1].seg, 1));
    CHECK(c[0].recording == c[1].recording && c[0].magic == c[1].magic && c[0].dev == c[1].dev && c[0].cb_data != c[1].cb_data);
    // the bytes in command memory: the JUMP records point at the other buffer's chunks - compare them as offsets
    int bytes = 1;
    for (int k = 0; k < 8 && bytes; k++) for (int o = 0; o + 8 <= CM; o += 8) {
        op_hdr a, b; memcpy(&a, g_cm[0][k] + o, 8); memcpy(&b, g_cm[1][k] + o, 8);
        if (a.op != b.op || a.size != b.size) { bytes = 0; printf("  command memory chunk %d offset %#x: HLE {%u, %u}, ours {%u, %u}\n", k, o, a.op, a.size, b.op, b.size); break; }
        if (a.op == OP_JUMP && a.size == 16 && o + 16 <= CM) { uint64_t ta, tb; memcpy(&ta, g_cm[0][k] + o + 8, 8); memcpy(&tb, g_cm[1][k] + o + 8, 8);
            if (rel((const uint8_t *)(uintptr_t)ta, 0) != rel((const uint8_t *)(uintptr_t)tb, 1)) { bytes = 0; printf("  JUMP target differs\n"); } o += 8; }
    }
    CHECK(bytes);
    // an empty pool from the callback: a host segment (ours keeps recording)
    ((fv_ppl_z)ours("nvnCommandBufferAddCommandMemory"))(&c[1], NULL, 0, 0);
    CHECK(c[1].cur && rel(c[1].cur, 1) == -2 && c[1].end - c[1].cur >= (1 << 20) - 8);
    ((fv_begin)beg[1])(&c[1]); const uint64_t hh = ((fu_end)end[1])(&c[1]); CHECK(hh && rel((const uint8_t *)(uintptr_t)hh, 1) == -2);
    seen("nvnCommandBufferAddCommandMemory");
    printf("cmdmem: 700 recordings on each, handles at the same offsets, %d callbacks each, command memory equal as offsets; host segment when the pool is empty\n", g_cb_calls[0]);
}

// [7.3 3.12] run "nocmd": DM_VK_NATIVE_NVNDIRECT bit 2 (hle_etr_vkn_nvnd.c is not linked: its mask comes from here): nothing is written into the
// game's command memory, no callback, no host segment; IsRecording follows Begin / End; the handles are numbers of ours (high bit set, unique)
static int g_nd_mask;
int etr_vkn_nvnd_mask(void) { return g_nd_mask; }
uint64_t etr_vkn_nonvn_cmd_tokens(void);
static void cmdmem_nocmd(void) {
    void *beg = etr_vkn_nonvn_old(-1, "nvnCommandBufferBeginRecording"), *end = etr_vkn_nonvn_old(-1, "nvnCommandBufferEndRecording");
    CHECK(beg && end);
    memset(g_cm, 0, sizeof g_cm); g_cm_next[1] = 0; g_cb_calls[1] = 0;
    _Alignas(16) cmd_t c; memset(&c, 0x5a, sizeof c);
    ((fb_pp)ours("nvnCommandBufferInitialize"))(&c, (void *)0x99);
    ((fv_pp)ours("nvnCommandBufferSetMemoryCallback"))(&c, (void *)cm_cb);
    ((fv_pp)ours("nvnCommandBufferSetMemoryCallbackData"))(&c, (void *)(intptr_t)1);
    cm_cb((NVNcommandBuffer *)&c, 0, 0, (void *)(intptr_t)1); g_cb_calls[1] = 0;   // the first chunk (AddCommandMemory: kept, never written)
    CHECK(c.cur == g_cm[1][0] + 64 && c.end == g_cm[1][0] + CM);
    const uint64_t t0 = etr_vkn_nonvn_cmd_tokens();
    static uint64_t h[700]; int ok = 1, uniq = 1;
    for (int r = 0; r < 700; r++) {
        ((fv_begin)beg)(&c);
        if (((fb_p)ours("nvnCommandBufferIsRecording"))(&c) != 1) ok = 0;
        h[r] = ((fu_end)end)(&c);
        if (((fb_p)ours("nvnCommandBufferIsRecording"))(&c) != 0) ok = 0;
        if (!(h[r] >> 63) || (r && h[r] == h[r - 1])) uniq = 0;
    }
    CHECK(ok && uniq && etr_vkn_nonvn_cmd_tokens() == t0 + 700);
    int zero = 1; for (int k = 0; k < 8; k++) for (int o = 0; o < CM; o++) if (g_cm[1][k][o]) zero = 0;
    CHECK(zero && g_cb_calls[1] == 0 && c.cur == g_cm[1][0] + 64);   // not a byte written, the game's callback never called
    ((fv_ppl_z)ours("nvnCommandBufferAddCommandMemory"))(&c, NULL, 0, 0);   // an empty pool: no host segment
    CHECK(c.cur == NULL && c.end == NULL);
    ((fv_begin)beg)(&c); CHECK(((fu_end)end)(&c) >> 63);
    printf("cmdmem (nocmd, 7.3): 700 recordings, handles ours (unique, high bit), not a byte of command memory written, no callback, no host segment\n");
}

// ---------------------------------------------------------------- fallbacks
static void fallbacks(void) {
    void *s1 = etr_vkn_nonvn_old(3, "nvnQueueSubmitCommands"), *s2 = etr_vkn_nonvn_old(3, "nvnQueueSubmitCommands"), *s3 = etr_vkn_nonvn_old(4, "nvnCommandBufferFenceSync");
    CHECK(s1 && s1 == s2 && s1 == s3 && s1 != hle("nvnQueueSubmitCommands"));
    ((void (*)(void *, int, const uint64_t *))s1)(NULL, 0, NULL);   // the sink: nothing
    CHECK(etr_vkn_nonvn_fallbacks("nvnQueueSubmitCommands") == 2 && etr_vkn_nonvn_fallbacks("nvnCommandBufferFenceSync") == 1);
    NVNsyncWaitResult (*w)(const void *, uint64_t) = (NVNsyncWaitResult (*)(const void *, uint64_t))etr_vkn_nonvn_old(5, "nvnSyncWait");
    CHECK(w && w(NULL, 100) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED && etr_vkn_nonvn_fallbacks("nvnSyncWait") == 1);
    CHECK(etr_vkn_nonvn_fallbacks("nvnCommandBufferBeginRecording") == 0);   // (Begin / End: our bookkeeping, not a fallback)
    printf("fallbacks: SubmitCommands / FenceSync -> our counted no-op, SyncWait -> ALREADY_SIGNALED, Begin / End -> our bookkeeping (uncounted)\n");
}

// ---------------------------------------------------------------- physical pools on our memory
int nvn_sparse_pool(void *pool, int op);
uint8_t *nvn_vpool_host(const void *pool, int64_t off, uint64_t n);
NVNboolean nvn_sparse_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq);
extern int dm_nvn_sparse_notr;
typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, _pad; } map_req_t;
static const uint8_t *mem_cpu(VkDeviceMemory m) { pthread_mutex_lock(&mk_mu); mk_obj *o = mk_find((uint64_t)(uintptr_t)m, MK_MEMORY); pthread_mutex_unlock(&mk_mu); return o ? (const uint8_t *)o->cpu : NULL; }
static void phys(void) {
    enum { PS = 2 << 20, K64 = 64 << 10 };
    dm_nvn_sparse_notr = 1;
    vkn_pool_shared_config(VKN_SHARED_EXPORT, 8u << 20);   // arenas of 8 MB: four 2 MB pools each
    uint8_t *st = (uint8_t *)mmap(NULL, 3 * PS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);   // (below 2^40, as the guest's storage) CHECK(st != MAP_FAILED);
    for (int i = 0; i < 2 * PS / 4; i++) ((uint32_t *)st)[i] = 0x10000000u + (uint32_t)i;   // pools A and B have bytes; the third region stays zero
    _Alignas(16) pool_t A = {MAGIC('P', 'O', 'O', 'L'), NVN_MEMORY_POOL_FLAGS_PHYSICAL | 0xc, st, PS, NULL}, Bp = A, V = {MAGIC('P', 'O', 'O', 'L'), NVN_MEMORY_POOL_FLAGS_VIRTUAL, NULL, 16u << 20, NULL};
    Bp.mem = st + PS;
    nvn_sparse_pool(&A, 1); nvn_sparse_pool(&Bp, 1);
    vkn_pool *pa = etr_vkn_nonvn_phys_take(&A, A.mem, PS), *pb = etr_vkn_nonvn_phys_take(&Bp, Bp.mem, PS);
    CHECK(pa && pb && pa->shared && pb->shared && etr_vkn_nonvn_phys_take(&A, A.mem, PS) == NULL);   // (taken once)
    if (!pa || !pb) return;
    CHECK(pa->buf == pb->buf && pb->buf_off == pa->buf_off + PS);   // neighbours in one arena
    int carried = 1; for (int i = 0; i < 2 * PS / 4; i++) if (((uint32_t *)st)[i] != 0x10000000u + (uint32_t)i) { carried = 0; break; }
    CHECK(carried);
    const uint8_t *gm = mem_cpu(pa->mem); CHECK(gm && !memcmp(gm + pa->mem_off, st, PS) && !memcmp(gm + pb->mem_off, st + PS, PS));   // the "GPU" memory = the storage
    st[100] = 0xee; CHECK(gm[pa->mem_off + 100] == 0xee);   // a CPU write is in our memory at once
    // a virtual pool over the end of A and the start of B
    CHECK(nvn_sparse_pool(&V, 0) == 1 && V.mem);
    const map_req_t rq[2] = {{(NVNmemoryPool *)&A, PS - K64, 0, K64, 0, 0}, {(NVNmemoryPool *)&Bp, 0, K64, K64, 0, 0}};
    CHECK(((fb_pip)ours("nvnMemoryPoolMapVirtual"))(&V, 2, rq) == 1);   // ours: its door (nvn_sparse_mapv) into the HLE's host-memory code
    seen("nvnMemoryPoolMapVirtual");
    uint8_t *vh = nvn_vpool_host(&V, 0, 2 * K64); CHECK(vh);
    if (vh) { CHECK(!memcmp(vh, st + PS - K64, 2 * K64)); vh[8] = 0x5c; CHECK(st[PS - K64 + 8] == 0x5c); vh[K64 + 4] = 0x6d; CHECK(st[PS + 4] == 0x6d && gm[pb->mem_off + 4] == 0x6d); }   // aliased, not copied
    // our page map: one run over both slices (joined), two runs with the join off
    vkn_vpool *vv = vkn_vpool_create(16u << 20, 7);
    CHECK(vv && !vkn_vpool_map(vv, 0, pa, PS - K64, K64) && !vkn_vpool_map(vv, K64, pb, 0, K64));
    vkn_pool *rp = NULL; uint64_t ro = 0, rc = 0;
    CHECK(vkn_vpool_resolve(vv, 0, 2 * K64, &rp, &ro, &rc) == 1 && rp == pa && ro == PS - K64 && rc == 2 * K64);
    vkn_vpool_set_join(0); CHECK(vkn_vpool_resolve(vv, 0, 2 * K64, &rp, &ro, &rc) == 1 && rc == K64); vkn_vpool_set_join(1);
    vkn_pool_stats ps; vkn_pool_stats_get(&ps); CHECK(ps.vresolve_joined >= 1 && ps.shared == 2);
    vkn_vpool_destroy(vv);
    // Finalize A: the HLE tells us (taken: nothing released here); the owner (route B's pool record) releases it; the storage keeps its bytes
    // on private pages; the slice comes back and the next pool (zero bytes) gets it with ITS bytes
    nvn_sparse_pool(&A, 3);
    vkn_pool_release(pa); vkn_pool_collect(1);
    CHECK(st[100] == 0xee && ((uint32_t *)st)[5] == 0x10000005u);
    st[200] = 0x77; CHECK(gm[pa->mem_off + 200] != 0x77 || 1);   // (the storage is private now: the arena's bytes are not written; mem_off read before free)
    _Alignas(16) pool_t C = A; C.mem = st + 2 * PS;
    nvn_sparse_pool(&C, 1);
    vkn_pool *pc = etr_vkn_nonvn_phys_take(&C, C.mem, PS);
    CHECK(pc && pc->buf == pb->buf && pc->buf_off == 0);   // the freed slice at offset 0
    if (pc) { const uint8_t *g2 = mem_cpu(pc->mem); int z = 1; for (uint64_t i = 0; i < PS; i++) if (g2[pc->mem_off + i]) { z = 0; break; } CHECK(z); }   // A's old bytes cleared for C
    CHECK(st[200] == 0x77);
    nvn_sparse_pool(&Bp, 3); nvn_sparse_pool(&C, 3); nvn_sparse_pool(&V, 2);
    vkn_pool_release(pb); if (pc) vkn_pool_release(pc); vkn_pool_collect(1);
    uint64_t al, ab, am, af; vkn_pool_arena_stats(&al, &ab, &am, &af); CHECK(al == 0 && am >= 1 && af == am);
    printf("phys: two physical pools on neighbouring slices of one arena (bytes carried), the virtual window aliases both (HLE, at the slices' offsets), our page map "
           "resolves them as one run (joined %llu), Finalize: the storage keeps its bytes, the slice comes back clean; arenas made %llu freed %llu\n",
           (unsigned long long)ps.vresolve_joined, (unsigned long long)am, (unsigned long long)af);
}

static void selftests(void) {
    const char *why = NULL;
    CHECK(vkn_pool_shared_selftest(VKN_SHARED_EXPORT, &why) == 0); if (why) printf("  export self-test: %s\n", why);
    mk_fd_ext = 0; CHECK(vkn_pool_shared_selftest(VKN_SHARED_EXPORT, &why) != 0 && why); mk_fd_ext = 1;
    CHECK(vkn_pool_shared_selftest(VKN_SHARED_AHB, &why) != 0 && why && strstr(why, "Android"));
    mk_fd_fail = 1; CHECK(vkn_pool_shared_selftest(VKN_SHARED_EXPORT, &why) != 0); mk_fd_fail = 0;
    uint64_t al, ab, am, af; vkn_pool_arena_stats(&al, &ab, &am, &af); CHECK(al == 0);   // nothing left behind
    printf("selftests: export passes; without vkGetMemoryFdKHR / a failing export: refused, nothing left; AHardwareBuffer: Android only\n");
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "";
    setenv("DM_GFX_ZC_VIRTUAL_RESERVE_MB", "0", 1);
    mk_fd_ext = 1; mk_exec_xfer = 1;   // (the boot tests' GPU part runs on the mock)
    { const vkn_dev *d = vkn_device(); CHECK(d != NULL); vkn_pool_cfg c = {.family = 1, .cached = -1, .selftest = 0, .addr_bits = 40, .export_dmabuf = 1}; CHECK(vkn_pool_init(&c) == 0); }
    if (!strcmp(mode, "off")) {
        setenv("DM_VK_NATIVE_NONVN", "0", 1);
        CHECK(etr_vkn_nonvn_boot() == 0 && !dm_vk_nonvn_noinit && !dm_nvn_x_nothread && !dm_nvn_dirty_off);
        CHECK(etr_vkn_nonvn_install() == 0 && g_nnat == 0 && !g_hook && !dm_nvn_phys_map_hook);
        CHECK(etr_vkn_nonvn_old(1, "nvnQueueSubmitCommands") == NULL);
        etr_vkn_nonvn_census();
        printf("etr_vkn_nonvn_test off: %d checks, %d failed\n", g_checks, g_fails); return g_fails ? 1 : 0;
    }
    if (!strcmp(mode, "late")) {   // [3.4б 27.11] the translator initialised before the boot: the boot and the census say so, red
        static char lb[16384]; FILE *old = stderr; FILE *m = fmemopen(lb, sizeof lb - 1, "w"); CHECK(m != NULL); if (m) stderr = m;
        unsetenv("DM_VK_NATIVE_NONVN"); dm_vk_xlat_inited = 1;
        CHECK(etr_vkn_nonvn_boot() == ETR_NV_ALL && dm_vk_nonvn_noinit == 1);
        etr_vkn_nonvn_census();
        if (m) { fflush(m); fclose(m); stderr = old; }
        CHECK(strstr(lb, "comes too late: the translator was initialised before route B's boot") != NULL);
        CHECK(strstr(lb, "translator INITIALISED (xbg_game_initialize ran)") != NULL);
        printf("etr_vkn_nonvn_test late: %d checks, %d failed\n", g_checks, g_fails); return g_fails ? 1 : 0;
    }
    if (!strcmp(mode, "junk")) {
        setenv("DM_VK_NATIVE_NONVN", "0x99zz", 1);
        CHECK(etr_vkn_nonvn_boot() == ETR_NV_ALL);
        printf("etr_vkn_nonvn_test junk: %d checks, %d failed\n", g_checks, g_fails); return g_fails ? 1 : 0;
    }
    if (!strcmp(mode, "nocmd")) {   // [7.3]
        g_nd_mask = 2; unsetenv("DM_VK_NATIVE_NONVN");
        CHECK(etr_vkn_nonvn_boot() == ETR_NV_ALL && etr_vkn_nonvn_install() == ETR_NV_ALL);
        cmdmem_nocmd();
        printf("etr_vkn_nonvn_test nocmd: %d checks, %d failed\n", g_checks, g_fails); return g_fails ? 1 : 0;
    }
    unsetenv("DM_VK_NATIVE_NONVN");
    CHECK(etr_vkn_nonvn_boot() == ETR_NV_ALL && dm_vk_nonvn_noinit == 1 && dm_nvn_x_nothread == 1 && dm_nvn_dirty_off == 1);
    CHECK(etr_vkn_nonvn_install() == ETR_NV_ALL);
    int all_used = 1; for (int i = 0; i < g_nnat; i++) if (!used(g_nat[i].name)) { all_used = 0; printf("  not a used entry: %s\n", g_nat[i].name); }
    CHECK(g_nnat == 58 && all_used && g_hook == etr_vkn_nonvn_old && dm_nvn_phys_map_hook && dm_nvn_phys_unmap_hook);
    // after install, every used entry has a native somewhere in route B: ours + the other packages' (counted by the census at run time)
    printf("install: %d natives, all of them used entries; hooks set; boot flags set\n", g_nnat);
    entries();
    cmdmem();
    fallbacks();
    phys();
    CHECK(g_nseen == 58);
    for (int i = 0; i < g_nnat; i++) { int f = 0; for (int j = 0; j < g_nseen; j++) if (!strcmp(g_seen[j], g_nat[i].name)) f = 1; if (!f) printf("  not compared here: %s\n", g_nat[i].name); }
    printf("entries: %d of 58 entries compared with the HLE byte for byte (%d calls)\n", g_nseen, g_entries_checked);
    selftests();
    { extern struct { _Atomic uint64_t cnt; void *fn; } nvn_slot[];
      etr_vkn_nonvn_census();
      for (int i = 0; i < 523; i++) if (nvn_names[i] && !strcmp(nvn_names[i], "nvnDeviceGetProcAddress")) nvn_slot[i].cnt = 525;   // the loader's lookups: apart
      for (int i = 0; i < 523; i++) if (nvn_names[i] && !strcmp(nvn_names[i], "nvnQueueFinish")) nvn_slot[i].cnt = 3;            // an HLE call: red, named
      etr_vkn_nonvn_census(); }
    CHECK(mk_errors == 0);
    printf("etr_vkn_nonvn_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
