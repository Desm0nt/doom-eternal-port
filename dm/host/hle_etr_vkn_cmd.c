// [ETERNAL route B] Package 1.4 (docs/NATIVE_PLAN_2026-11-25.md 3.2, 8): recording from the 13 contexts, IDLE ("вхолостую"). The game
// side of vkn_mt (dm/gfx/vkn/vkn_mt.c): which engine context every NVN command-buffer call writes, from which thread, and from which
// engine function. Nothing is recorded: the old path still draws (DM_VK_NATIVE=2); this only counts. DM_VK_NATIVE=0 never gets here
// (hle_etr_vkn.c: no route, no thread, no line).
//
// How. The game calls NVN through its pointer table, which holds our HLE thunks (gfx/nvn/nvn_thunks.S: count, then br [nvn_slot[i].fn]
// with x16 = &nvn_slot[i], x30 = the game's return address). For the 58 command-buffer entries (nvnCommandBuffer* + nvnQueueSubmitCommands,
// hle_etr_vkn_sites.h) mode 2 puts our entry in front of whatever the slot held (the big-stack / trace / prof wrapper or the HLE function):
//   etr_vkn_cmd_entry      (DM_VK_NATIVE_MTCHECK=0): saves the argument registers, etr_vkn_cmd_count(slot, x0, x1, x2, x30) counts,
//                          everything back, br to the old slot value (x16 kept: the wrappers find their index in it). 224 bytes of guest
//                          stack for the C part only, nothing kept across the old implementation.
//   etr_vkn_cmd_entry_chk  (DM_VK_NATIVE_MTCHECK=1, diagnostics): the same, but a call: the context is "busy" with this thread while the
//                          old implementation runs (vkn_mt_enter / vkn_mt_leave); a second thread entering it then is a collision (red).
// The context of a call: the NVNcommandBuffer lives INSIDE the context object (ctx+0x738 slot 0, ctx+0x868 slot 1; ETR-MAP-3 2.2 / 2.4),
// the 13 context pointers are the globals main+0x788ab20 + 8*i (array = submission order). A lock-free table (vkn_mt_map) maps the 26
// buffer addresses to (context, slot); it is filled from the globals at the first Initialize / BeginRecording that misses (and by the
// census). nvnQueueSubmitCommands gets command handles, not buffers: its context is the one this thread ended last (W_EndSubmit
// 0x328cd04: EndRecording, then the submit, on one thread).
// The engine function of a call: its return address against hle_etr_vkn_sites.h (generated from the verdict table of package 1.1):
// DispatchCompute(Indirect) -> which of the 29 compute functions (-> context: Н6 of ETR-MAP-1); DrawElements(Indirect) -> through which of
// the 5 draw wrappers, or not through one (gate of stage 1: 100 % through the wrappers); any call from a return address the table does not
// have -> counted and logged once (red: the verdict table misses a site).
// Frame structure: BeginRecording / EndRecording / submit feed vkn_mt (pairing, ring slot alternation, array order of the 13 submits).
// The census (hle_etr_vkn.c, every 10 s) prints vkn_mt's lines and ours (formats in the report of package 1.4, and below).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_mt.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_state.h"   // [2.2] the draw / program / begin notes (DM_VK_NATIVE_PIPECHECK)

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

#include "hle_etr_vkn_ctx.h"   // [P3]
// ---- the game (update v983040 main) ----
enum { CTX_N = 13, CTX_GLOBALS = 0x788ab20, CB_SLOT0 = 0x738, CB_SLOT1 = 0x868, CTX_BYTES = 0x998 };
static const char *const k_ctx_name[CTX_N] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION",
                                              "CLUSTER_SETUP_TILES", "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND",
                                              "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_entry[] = {
#define ETR_VKN_CMD_ENTRY(n) #n,
#include "hle_etr_vkn_sites.h"
#undef ETR_VKN_CMD_ENTRY
};
enum { NK = sizeof k_entry / sizeof k_entry[0] };
_Static_assert(NK == ETR_VKN_CMD_N, "routed entries");
typedef struct { uint32_t ra, fn; uint8_t k, fl; } etr_site;
static const etr_site k_site[] = {
#define ETR_VKN_SITE(ra, k, fn, fl) {ra, fn, k, fl},
#include "hle_etr_vkn_sites.h"
#undef ETR_VKN_SITE
};
static const struct { uint32_t fn, sites; } k_compute[] = {
#define ETR_VKN_COMPUTE(fn, n) {fn, n},
#include "hle_etr_vkn_sites.h"
#undef ETR_VKN_COMPUTE
};
static const struct { uint32_t fn, size; } k_draww[] = {
#define ETR_VKN_DRAW_WRAPPER(fn, n) {fn, n},
#include "hle_etr_vkn_sites.h"
#undef ETR_VKN_DRAW_WRAPPER
};
enum { NSITE = sizeof k_site / sizeof k_site[0], NCOMP = sizeof k_compute / sizeof k_compute[0], NDRAWW = sizeof k_draww / sizeof k_draww[0] };
// tags: the compute functions, the draw wrappers, then "draw not through a wrapper", "compute from a site not in the table"
enum { TAG_COMP = 0, TAG_DRAWW = NCOMP, TAG_DRAW_RAW = NCOMP + NDRAWW, TAG_COMP_UNK, NTAG };
static char g_tag_name[NTAG][48]; static const char *g_tag_ptr[NTAG];
static char g_kind_name[NK][48]; static const char *g_kind_ptr[NK]; static uint8_t g_kind_fl[NK];
static uint8_t g_site_tag[NSITE];   // tag of the site (0xff = none)
static int K_INIT = -1, K_BEGIN = -1, K_END = -1, K_SUBMIT = -1, K_DISP = -1, K_DISPI = -1, K_DRAW = -1, K_DRAWI = -1, K_BINDPROG = -1;

// ---- the HLE NVN slots (gfx/nvn/hle_nvn.c; the thunk addresses them by i*16: the layout is fixed) ----
typedef struct { _Atomic uint64_t cnt; void *fn; } etr_nvn_slot;
extern etr_nvn_slot nvn_slot[] __attribute__((weak));   // [7.3: weak - a build without the HLE NVN routes nothing]
enum { NVN_MAX = 1024 };
static void *_Atomic g_next[NVN_MAX];   // what the slot held before our entry
static uint8_t g_kind[NVN_MAX];         // routed entry index + 1 (0 = not routed)

static int g_on, g_check, g_routed;
static const uint8_t *g_base; static uint64_t g_size;
static vkn_mt_map *g_map;                       // command buffer address -> context << 1 | slot
static uint64_t g_ctxp[CTX_N]; static _Atomic int g_ctx_found; static pthread_mutex_t g_scan_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_init_n, g_submit_multi, g_submit_noend;
static _Atomic uint64_t g_init_cb[32];

typedef struct { vkn_mt_thr *mt; uint64_t cb; uint32_t cv, last_end1; } etr_tls;   // last_end1 = context + 1 this thread ended last, 0 = none
static __thread etr_tls t_c;

// ---- sites outside the table: a small set of (entry, return address) for the census to log once each ----
enum { UNK_N = 64 };
static _Atomic uint64_t g_unk[UNK_N]; static _Atomic uint64_t g_unk_lost, g_outside_main, g_outside_first; static uint64_t g_outside_logged;
static uint8_t g_unk_logged[UNK_N];
static void unk_note(uint32_t k, uint64_t off) {
    const uint64_t key = (uint64_t)(k + 1) << 40 | (off & 0xffffffffffull);
    for (uint32_t i = (uint32_t)(key * 0x9e3779b97f4a7c15ull >> 58), n = 0; n < UNK_N; i = (i + 1) % UNK_N, n++) {
        uint64_t v = atomic_load_explicit(&g_unk[i], RLX);
        if (v == key) return;
        if (!v) { if (atomic_compare_exchange_strong(&g_unk[i], &v, key)) return; if (v == key) return; }
    }
    atomic_fetch_add_explicit(&g_unk_lost, 1, RLX);
}

// ---- contexts ----
static void ctx_scan(void) {
    if (atomic_load_explicit(&g_ctx_found, memory_order_acquire) == CTX_N || !g_base) return;
    pthread_mutex_lock(&g_scan_mu);
    int found = atomic_load_explicit(&g_ctx_found, RLX);
    for (int i = 0; i < CTX_N && found < CTX_N; i++) {
        if (g_ctxp[i]) continue;
        const uint64_t p = __atomic_load_n((const uint64_t *)(g_base + CTX_GLOBALS + 8 * i), __ATOMIC_ACQUIRE);
        if (!p) continue;
        vkn_mt_map_put(g_map, p + CB_SLOT0, (uint32_t)i << 1); vkn_mt_map_put(g_map, p + CB_SLOT1, (uint32_t)i << 1 | 1);
        g_ctxp[i] = p; found++;
    }
    atomic_store_explicit(&g_ctx_found, found, memory_order_release);
    pthread_mutex_unlock(&g_scan_mu);
}
// context << 1 | slot of a command buffer, or ~0u
static inline uint32_t cb_ctx(etr_tls *t, uint64_t cb, int may_scan) {
    if (cb == t->cb && cb) return t->cv;
    uint32_t v;
    if (!vkn_mt_map_get(g_map, cb, &v)) {
        if (!may_scan) return ~0u;
        ctx_scan();
        if (!vkn_mt_map_get(g_map, cb, &v)) return ~0u;
    }
    t->cb = cb; t->cv = v;
    return v;
}
static int site_find(uint64_t off, uint32_t k) {   // index into k_site, -1 = not there
    if (off >> 32) return -1;
    const uint32_t ra = (uint32_t)off;
    int lo = 0, hi = NSITE;
    while (lo < hi) { const int mid = (lo + hi) / 2; if (k_site[mid].ra < ra) lo = mid + 1; else hi = mid; }
    for (; lo < NSITE && k_site[lo].ra == ra; lo++) if (k_site[lo].k == k) return lo;
    return -1;
}

// ---- the hot path ----
// The common part: counts the call; returns the context (CTX_N = none) and the next implementation.
static inline void *cmd_note(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra, etr_tls **tp, uint32_t *ctxp, uint32_t *kp) {
    const uint32_t i = (uint32_t)((slot - (uint64_t)(uintptr_t)nvn_slot) / sizeof(etr_nvn_slot));
    void *next = atomic_load_explicit(&g_next[i % NVN_MAX], memory_order_acquire);
    const uint32_t k = i < NVN_MAX ? g_kind[i] - 1u : ~0u;
    *kp = k; *ctxp = CTX_N; *tp = NULL;
    if (k >= NK) return next;
    etr_tls *t = &t_c; *tp = t;
    if (__builtin_expect(!t->mt, 0)) t->mt = vkn_mt_self();
    uint32_t ctx = CTX_N, v = 0;
    if ((int)k == K_SUBMIT) {
        ctx = t->last_end1 - 1u;
        if (ctx >= CTX_N) { atomic_fetch_add_explicit(&g_submit_noend, 1, RLX); ctx = CTX_N; }
        if ((int)a1 != 1) atomic_fetch_add_explicit(&g_submit_multi, 1, RLX);
        (void)a2;
    } else if ((v = cb_ctx(t, a0, (int)k == K_INIT || (int)k == K_BEGIN)) != ~0u) ctx = v >> 1;
    if ((int)k == K_INIT) {
        const uint64_t n = atomic_fetch_add_explicit(&g_init_n, 1, RLX);
        if (n < 32) atomic_store_explicit(&g_init_cb[n], a0, RLX);
    }
    if ((int)k == K_BEGIN && ctx < CTX_N) vkn_mt_begin(ctx, v & 1);
    vkn_mt_count(t->mt, k, ctx < CTX_N ? ctx : ETR_CTX_ALL);   // [P3] (vkn_mt holds 23: "no context" is past all of them)
    if ((int)k == K_END && ctx < CTX_N) { vkn_mt_end(ctx); t->last_end1 = ctx + 1; }
    if ((int)k == K_SUBMIT && ctx < CTX_N) { vkn_mt_submit(ctx); t->last_end1 = 0; }
    if (__builtin_expect(etr_vkn_state_watch, 0) && ctx < CTX_N) {   // [2.2] hle_etr_vkn_state.c: the pipeline of every draw (PIPECHECK)
        if ((int)k == K_DRAW || (int)k == K_DRAWI) etr_vkn_state_note(ETR_ST_NOTE_DRAW, ctx, a0, a1);
        else if ((int)k == K_BINDPROG && (a2 & 0x1f)) etr_vkn_state_note(ETR_ST_NOTE_PROG, ctx, a0, a1);   // (graphics stages; a compute bind keeps them)
        else if ((int)k == K_BEGIN) etr_vkn_state_note(ETR_ST_NOTE_BEGIN, ctx, a0, a1);
    }
    // the engine function: the return address against the site table
    const uint64_t off = ra - (uint64_t)(uintptr_t)g_base;
    if (ra < (uint64_t)(uintptr_t)g_base || off >= g_size) {
        atomic_fetch_add_explicit(&g_outside_main, 1, RLX);
        uint64_t z = 0; atomic_compare_exchange_strong_explicit(&g_outside_first, &z, (uint64_t)k << 56 | (ra & 0xffffffffffffffull), RLX, RLX);
    }
    else {
        const int s = site_find(off, k);
        if (s < 0) unk_note(k, off);
        const int disp = (int)k == K_DISP || (int)k == K_DISPI, draw = (int)k == K_DRAW || (int)k == K_DRAWI;
        if (disp) vkn_mt_tag(t->mt, s >= 0 && g_site_tag[s] != 0xff ? g_site_tag[s] : TAG_COMP_UNK, ctx < CTX_N ? ctx : ETR_CTX_ALL);
        else if (draw) vkn_mt_tag(t->mt, s >= 0 && g_site_tag[s] != 0xff ? g_site_tag[s] : TAG_DRAW_RAW, ctx < CTX_N ? ctx : ETR_CTX_ALL);
    }
    *ctxp = ctx;
    return next;
}
void *etr_vkn_cmd_count(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra) __attribute__((used));
void *etr_vkn_cmd_count(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra) {
    etr_tls *t; uint32_t ctx, k;
    return cmd_note(slot, a0, a1, a2, ra, &t, &ctx, &k);
}
etr_vkn_cmd_go etr_vkn_cmd_enter(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra) __attribute__((used));
etr_vkn_cmd_go etr_vkn_cmd_enter(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra) {
    etr_tls *t; uint32_t ctx, k;
    etr_vkn_cmd_go g = {cmd_note(slot, a0, a1, a2, ra, &t, &ctx, &k), 0};
    if (t && ctx < CTX_N) g.tok = vkn_mt_enter(t->mt, ctx, k, ra);
    return g;
}
void etr_vkn_cmd_leave(uint64_t tok) __attribute__((used));
void etr_vkn_cmd_leave(uint64_t tok) { vkn_mt_leave((uint32_t)tok); }

// The collision report runs on the colliding guest thread: the line itself goes onto the host stack (fprintf is deep).
static uint64_t report_on_stack(void *p) {
    const vkn_mt_collision *c = p;
    const uint64_t b = (uint64_t)(uintptr_t)g_base;
    LOG(RED "[vkn] cmd: TWO WRITERS in context %s at once: tid %d inside %s (from main+%#llx), tid %d entered %s (from main+%#llx); collisions so far %llu%s",
        k_ctx_name[c->ctx], c->tid_in, g_kind_ptr[c->kind_in], (unsigned long long)(c->where_in - b), c->tid_new, g_kind_ptr[c->kind_new],
        (unsigned long long)(c->where_new - b), (unsigned long long)c->n, c->n == 16 ? " (from here on only every 1000th is logged; the census counts all)" : "");
    return 0;
}
static void report(const vkn_mt_collision *c) {
    if (c->n <= 16 || c->n % 1000 == 0) etr_vkn_on_stack(report_on_stack, (void *)c);
}

// ---- the entries (aarch64 ELF; the host tests call the C parts directly) ----
#if defined(__aarch64__) && defined(__ELF__)
void etr_vkn_cmd_entry(void) __attribute__((visibility("hidden")));
void etr_vkn_cmd_entry_chk(void) __attribute__((visibility("hidden")));
__asm__(
    "    .text\n"
    "    .p2align 4\n"
    "    .globl etr_vkn_cmd_entry\n"
    "    .hidden etr_vkn_cmd_entry\n"
    "    .type etr_vkn_cmd_entry, %function\n"
    "etr_vkn_cmd_entry:\n"                 // x16 = &nvn_slot[i], x30 = the game's return address, x0-x7 / q0-q7 / x8 = the call
    "    hint #34\n"                        // bti c (the thunk enters with br x17)
    "    sub sp, sp, #0xe0\n"
    "    stp x29, x30, [sp]\n"
    "    mov x29, sp\n"
    "    stp x0, x1, [sp, #0x10]\n"
    "    stp x2, x3, [sp, #0x20]\n"
    "    stp x4, x5, [sp, #0x30]\n"
    "    stp x6, x7, [sp, #0x40]\n"
    "    stp x8, x16, [sp, #0x50]\n"
    "    stp q0, q1, [sp, #0x60]\n"
    "    stp q2, q3, [sp, #0x80]\n"
    "    stp q4, q5, [sp, #0xa0]\n"
    "    stp q6, q7, [sp, #0xc0]\n"
    "    mov x4, x30\n"
    "    mov x3, x2\n"
    "    mov x2, x1\n"
    "    mov x1, x0\n"
    "    mov x0, x16\n"
    "    bl etr_vkn_cmd_count\n"            // x0 = the old slot value
    "    mov x17, x0\n"
    "    ldp x0, x1, [sp, #0x10]\n"
    "    ldp x2, x3, [sp, #0x20]\n"
    "    ldp x4, x5, [sp, #0x30]\n"
    "    ldp x6, x7, [sp, #0x40]\n"
    "    ldp x8, x16, [sp, #0x50]\n"
    "    ldp q0, q1, [sp, #0x60]\n"
    "    ldp q2, q3, [sp, #0x80]\n"
    "    ldp q4, q5, [sp, #0xa0]\n"
    "    ldp q6, q7, [sp, #0xc0]\n"
    "    ldp x29, x30, [sp]\n"
    "    add sp, sp, #0xe0\n"
    "    br x17\n"                          // as if the thunk had branched there: x16 / x30 / arguments untouched
    "    .size etr_vkn_cmd_entry, . - etr_vkn_cmd_entry\n"
    "    .p2align 4\n"
    "    .globl etr_vkn_cmd_entry_chk\n"
    "    .hidden etr_vkn_cmd_entry_chk\n"
    "    .type etr_vkn_cmd_entry_chk, %function\n"
    "etr_vkn_cmd_entry_chk:\n"
    "    hint #34\n"
    "    sub sp, sp, #0xf0\n"
    "    stp x29, x30, [sp]\n"
    "    mov x29, sp\n"
    "    stp x0, x1, [sp, #0x10]\n"
    "    stp x2, x3, [sp, #0x20]\n"
    "    stp x4, x5, [sp, #0x30]\n"
    "    stp x6, x7, [sp, #0x40]\n"
    "    stp x8, x16, [sp, #0x50]\n"
    "    stp q0, q1, [sp, #0x60]\n"
    "    stp q2, q3, [sp, #0x80]\n"
    "    stp q4, q5, [sp, #0xa0]\n"
    "    stp q6, q7, [sp, #0xc0]\n"
    "    mov x4, x30\n"
    "    mov x3, x2\n"
    "    mov x2, x1\n"
    "    mov x1, x0\n"
    "    mov x0, x16\n"
    "    bl etr_vkn_cmd_enter\n"            // x0 = the old slot value, x1 = the span token
    "    str x1, [x29, #0xe0]\n"
    "    mov x17, x0\n"
    "    ldp x0, x1, [x29, #0x10]\n"
    "    ldp x2, x3, [x29, #0x20]\n"
    "    ldp x4, x5, [x29, #0x30]\n"
    "    ldp x6, x7, [x29, #0x40]\n"
    "    ldp x8, x16, [x29, #0x50]\n"
    "    ldp q0, q1, [x29, #0x60]\n"
    "    ldp q2, q3, [x29, #0x80]\n"
    "    ldp q4, q5, [x29, #0xa0]\n"
    "    ldp q6, q7, [x29, #0xc0]\n"
    "    blr x17\n"                         // (NVN entries take no stack arguments: gen_protos.py checks)
    "    stp x0, x1, [x29, #0x10]\n"        // the results: x0 / x1 / q0-q3
    "    stp q0, q1, [x29, #0x60]\n"
    "    stp q2, q3, [x29, #0x80]\n"
    "    ldr x0, [x29, #0xe0]\n"
    "    bl etr_vkn_cmd_leave\n"
    "    ldp x0, x1, [x29, #0x10]\n"
    "    ldp q0, q1, [x29, #0x60]\n"
    "    ldp q2, q3, [x29, #0x80]\n"
    "    ldp x29, x30, [sp]\n"
    "    add sp, sp, #0xf0\n"
    "    ret\n"
    "    .size etr_vkn_cmd_entry_chk, . - etr_vkn_cmd_entry_chk\n");
#else
static void etr_vkn_cmd_entry(void) {}       // host tests: never called (they call etr_vkn_cmd_count / _enter directly)
static void etr_vkn_cmd_entry_chk(void) {}
#endif

// ---- install / route ----
static int kind_of(const char *n) { for (int k = 0; k < NK; k++) if (!strcmp(k_entry[k], n)) return k; return -1; }
int etr_vkn_cmd_install(const void *main_base, uint64_t main_size) {
    if (g_on) return 0;
    const char *e = getenv("DM_VK_NATIVE_MTCHECK");
    g_check = e && e[0] == '1' && !e[1];
    if (e && *e && !(e[0] == '0' && !e[1]) && !g_check) LOG(RED "[vkn] DM_VK_NATIVE_MTCHECK=%s: not 0 / 1, the owner check stays off", e);
    g_base = main_base; g_size = main_size;
    for (int k = 0; k < NK; k++) {
        const char *n = k_entry[k];
        snprintf(g_kind_name[k], sizeof g_kind_name[k], "%s", !strncmp(n, "nvnCommandBuffer", 16) ? n + 16 : n + 3);
        g_kind_ptr[k] = g_kind_name[k];
        static const char *const setup[] = {"Initialize", "AddCommandMemory", "AddControlMemory", "SetMemoryCallback", "SetMemoryCallbackData",
                                            "IsRecording", "BeginRecording", "EndRecording", "QueueSubmitCommands"};
        for (unsigned j = 0; j < sizeof setup / sizeof *setup; j++) if (!strcmp(g_kind_name[k], setup[j])) g_kind_fl[k] = VKN_MT_K_SETUP;
    }
    K_INIT = kind_of("nvnCommandBufferInitialize"); K_BEGIN = kind_of("nvnCommandBufferBeginRecording"); K_END = kind_of("nvnCommandBufferEndRecording");
    K_SUBMIT = kind_of("nvnQueueSubmitCommands"); K_DISP = kind_of("nvnCommandBufferDispatchCompute"); K_DISPI = kind_of("nvnCommandBufferDispatchComputeIndirect");
    K_DRAW = kind_of("nvnCommandBufferDrawElements"); K_DRAWI = kind_of("nvnCommandBufferDrawElementsIndirect"); K_BINDPROG = kind_of("nvnCommandBufferBindProgram");   // [2.2]
    if (K_INIT < 0 || K_BEGIN < 0 || K_END < 0 || K_SUBMIT < 0 || K_DISP < 0 || K_DISPI < 0 || K_DRAW < 0 || K_DRAWI < 0) {
        LOG(RED "[vkn] cmd: the site table lacks a begin / end / submit / dispatch / draw entry: regenerate hle_etr_vkn_sites.h; not installed");
        return -1;
    }
    for (int j = 0; j < NCOMP; j++) { snprintf(g_tag_name[TAG_COMP + j], 48, "compute main+%#x", k_compute[j].fn); }
    for (int j = 0; j < NDRAWW; j++) { snprintf(g_tag_name[TAG_DRAWW + j], 48, "draw wrapper main+%#x", k_draww[j].fn); }
    snprintf(g_tag_name[TAG_DRAW_RAW], 48, "draw not through a wrapper"); snprintf(g_tag_name[TAG_COMP_UNK], 48, "compute from an unknown site");
    for (int j = 0; j < NTAG; j++) g_tag_ptr[j] = g_tag_name[j];
    for (int s = 0; s < NSITE; s++) {
        g_site_tag[s] = 0xff;
        if (s && (k_site[s].ra < k_site[s - 1].ra || (k_site[s].ra == k_site[s - 1].ra && k_site[s].k <= k_site[s - 1].k))) {
            LOG(RED "[vkn] cmd: site table not sorted at main+%#x: regenerate hle_etr_vkn_sites.h; not installed", k_site[s].ra); return -1;
        }
        const int k = k_site[s].k;
        if (k == K_DISP || k == K_DISPI) for (int j = 0; j < NCOMP; j++) if (k_compute[j].fn == k_site[s].fn) g_site_tag[s] = (uint8_t)(TAG_COMP + j);
        if (k == K_DRAW || k == K_DRAWI) {
            g_site_tag[s] = TAG_DRAW_RAW;
            for (int j = 0; j < NDRAWW; j++) if (k_site[s].fn >= k_draww[j].fn && k_site[s].fn < k_draww[j].fn + k_draww[j].size) g_site_tag[s] = (uint8_t)(TAG_DRAWW + j);
        }
    }
    g_map = vkn_mt_map_new(64);
    // [P3] vkn_mt / vkn_mtf hold the 13 + the chunk recorders + the split tails (hle_etr_vkn_ctx.h); the first 13 go in array order
    static const char *all_names[ETR_CTX_ALL];
    for (int i = 0; i < ETR_CTX_ALL; i++) all_names[i] = i < CTX_N ? k_ctx_name[i] : etr_ctx_name(i);
    const vkn_mt_cfg cfg = {.nctx = ETR_CTX_ALL, .norder = CTX_N, .ctx_name = all_names, .nkind = NK, .kind_name = g_kind_ptr, .kind_flags = g_kind_fl, .ntag = NTAG,
                            .tag_name = g_tag_ptr, .check = g_check, .report = report};
    if (!g_map || vkn_mt_init(&cfg)) { LOG(RED "[vkn] cmd: vkn_mt init failed: not installed"); return -1; }
    g_on = 1;
    LOG("[vkn] cmd: recording from the 13 contexts, idle (package 1.4): %d command-buffer entries get the counter as the game resolves them; %d call sites "
        "(return addresses) known, %d compute functions, %d draw wrappers; owner check %s",
        NK, NSITE, NCOMP, NDRAWW, g_check ? "ON (DM_VK_NATIVE_MTCHECK=1: every call is a span, a second thread inside a context = red line)" : "off (DM_VK_NATIVE_MTCHECK=1 turns it on)");
    return 0;
}
// hle_etr_vkn.c etr_vkn_nvn_resolved, mode 2, the first resolution of a used entry. 1 = routed.
int etr_vkn_cmd_route(unsigned i, const char *name) {
    if (!g_on || i >= NVN_MAX || !&nvn_slot) return 0;
    const int k = kind_of(name);
    if (k < 0) return 0;
    void *old = __atomic_load_n(&nvn_slot[i].fn, __ATOMIC_ACQUIRE);
    if (old == (void *)etr_vkn_cmd_entry || old == (void *)etr_vkn_cmd_entry_chk) return 0;
    atomic_store_explicit(&g_next[i], old, memory_order_release);
    g_kind[i] = (uint8_t)(k + 1);
    __atomic_store_n(&nvn_slot[i].fn, g_check ? (void *)etr_vkn_cmd_entry_chk : (void *)etr_vkn_cmd_entry, __ATOMIC_RELEASE);
    g_routed++;
    return 1;
}

// ---- the census (hle_etr_vkn.c, every 10 s, on its own thread) ----
static int g_reg_logged, g_vk_state, g_census_n;
void etr_vkn_cmd_census(void) {
    if (!g_on) return;
    g_census_n++;
    ctx_scan();
    const int found = atomic_load_explicit(&g_ctx_found, memory_order_acquire);
    if (!g_reg_logged && found == CTX_N) {
        g_reg_logged = 1;
        const uint64_t ni = atomic_load(&g_init_n); unsigned in = 0;
        for (uint64_t j = 0; j < ni && j < 32; j++) { uint32_t v; if (vkn_mt_map_get(g_map, atomic_load(&g_init_cb[j]), &v)) in++; }
        char b[1400]; int n = 0;
        for (int i = 0; i < CTX_N && n < (int)sizeof b - 80; i++) n += snprintf(b + n, sizeof b - (size_t)n, "%s%s %#llx", i ? ", " : "", k_ctx_name[i], (unsigned long long)g_ctxp[i]);
        LOG("%s[vkn] cmd: 13 contexts found (globals main+%#x..%#x): %s; their buffers at +%#x / +%#x; Initialize saw %llu buffers, %u of the first %llu are context buffers; entries routed %d of %d",
            in == (ni < 32 ? ni : 32) && ni == 2 * CTX_N ? "" : RED, CTX_GLOBALS, CTX_GLOBALS + 8 * (CTX_N - 1), b, CB_SLOT0, CB_SLOT1, (unsigned long long)ni, in,
            (unsigned long long)(ni < 32 ? ni : 32), g_routed, NK);
    }
    if (g_vk_state == 0 && found == CTX_N) {   // the recorder pools, once there is a device (dm_vk_handles, package 1.3 brings it)
        const int r = vkn_mt_vk_init();
        if (r == 0) g_vk_state = 1;
        else if (r == -2) g_vk_state = 2;
        else { LOG("[vkn] cmd: no Vulkan device for the recorder pools yet (dm_vk_handles absent or not up): the 13 recorder objects count without them"); g_vk_state = 3; }
    } else if (g_vk_state == 3 && vkn_device() && !vkn_mt_vk_init()) g_vk_state = 1;
    // [2.13] DM_VK_NATIVE=1: no entry is routed through the counter (the native functions sit in the slots): the call lines would print zeros
    // although tens of thousands of draws are recorded (С4/1) - they say so instead, and the draw / compute lines go (counts: draw/10s, comp)
    const int idle_off = !g_routed && etr_vkn_mode() == VKN_NATIVE;
    if (idle_off) vkn_mt_set_calls_note("DM_VK_NATIVE=1: the entries are native, package 1.4's counter is not in front of them; draws in draw/10s, dispatches in comp dispatches");
    vkn_mt_snap s;
    vkn_mt_census(&s, 1);
    if (idle_off) {
        static int told;
        if (!told++) LOG("[vkn] cmd draws/10s, cmd compute/10s: not counted at DM_VK_NATIVE=1 (package 1.4's idle census needs the routed entries of DM_VK_NATIVE=2); the draws: draw/10s, the dispatches: comp dispatches");
        return;
    }
    // draws: through the wrappers / not
    uint64_t dw[NDRAWW], dw_all = 0, raw = 0;
    const uint32_t c1 = ETR_CTX_ALL + 1;   // [P3] vkn_mt's contexts + "no context"
    for (int j = 0; j < NDRAWW; j++) { dw[j] = 0; for (uint32_t c = 0; c < c1; c++) dw[j] += s.tag[(size_t)(TAG_DRAWW + j) * c1 + c]; dw_all += dw[j]; }
    for (uint32_t c = 0; c < c1; c++) raw += s.tag[(size_t)TAG_DRAW_RAW * c1 + c];
    char b[1400]; int n = 0;
    for (int j = 0; j < NDRAWW; j++) n += snprintf(b + n, sizeof b - (size_t)n, "%smain+%#x %llu", j ? ", " : "", k_draww[j].fn, (unsigned long long)dw[j]);
    LOG("%s[vkn] cmd draws/10s: %llu through the engine's draw wrappers (%s), %llu not through one (%.2f %% through the wrappers)", raw ? RED : "",
        (unsigned long long)dw_all, b, (unsigned long long)raw, dw_all + raw ? 100.0 * (double)dw_all / (double)(dw_all + raw) : 100.0);
    // compute functions -> contexts (this window), and every 6th census the map since start
    for (int cum = 0; cum < 2; cum++) {
        if (cum && g_census_n % 6) break;
        const uint64_t *tg = cum ? s.tag_total : s.tag;
        n = 0; unsigned seen = 0;
        for (int j = 0; j <= NCOMP; j++) {
            const int tag = j < NCOMP ? TAG_COMP + j : TAG_COMP_UNK;
            uint64_t tot = 0; for (uint32_t c = 0; c < c1; c++) tot += tg[(size_t)tag * c1 + c];
            if (!tot) continue;
            seen += j < NCOMP;
            if (n > 1100) { LOG("[vkn] cmd compute%s: %s (cont.)", cum ? " map since start" : "/10s", b); n = 0; }
            n += snprintf(b + n, sizeof b - (size_t)n, "%s%s ->", n ? "; " : "", j < NCOMP ? g_tag_name[tag] + 8 : "unknown site");
            for (uint32_t c = 0; c < c1; c++) {
                const uint64_t v = tg[(size_t)tag * c1 + c];
                if (v) n += snprintf(b + n, sizeof b - (size_t)n, " %s %llu", c < CTX_N ? k_ctx_name[c] : c < ETR_CTX_ALL ? etr_ctx_name((int)c) : "(no context)", (unsigned long long)v);
            }
        }
        if (cum) LOG("[vkn] cmd compute map since start: %u of %d compute functions seen: %s", seen, NCOMP, n ? b : "none");
        else LOG("[vkn] cmd compute/10s (function -> context dispatches): %s", n ? b : "none");
    }
    // sites outside the verdict table (each once, red)
    for (int j = 0; j < UNK_N; j++) {
        const uint64_t v = atomic_load_explicit(&g_unk[j], RLX);
        if (!v || g_unk_logged[j]) continue;
        g_unk_logged[j] = 1;
        const uint32_t k = (uint32_t)(v >> 40) - 1; const uint64_t off = v & 0xffffffffffull;
        LOG(RED "[vkn] cmd: %s called from main+%#llx: not a site of the verdict table (work/re-native/etr_site_verdicts.tsv)", k < NK ? k_entry[k] : "?", (unsigned long long)off);
    }
    const uint64_t om = atomic_load(&g_outside_main), of = atomic_load(&g_outside_first);
    if (om != g_outside_logged) {
        g_outside_logged = om;
        LOG(RED "[vkn] cmd: %llu command-buffer calls from outside main so far (the first: %s, return address %#llx)", (unsigned long long)om,
            (of >> 56) < NK ? k_entry[of >> 56] : "?", (unsigned long long)(of & 0xffffffffffffffull));
    }
    const uint64_t lost = atomic_load(&g_unk_lost), sm = atomic_load(&g_submit_multi), sn = atomic_load(&g_submit_noend);
    if (lost || sm || sn) LOG(RED "[vkn] cmd: unknown sites not kept %llu, submits of more than one buffer %llu, submits without an end on their thread %llu",
                              (unsigned long long)lost, (unsigned long long)sm, (unsigned long long)sn);
}
#endif
