// [ETERNAL route B] Host test of dm/host/hle_etr_vkn_frame.c (package 2.1) and _pass.c (package 2.4) at DM_VK_NATIVE=1, x86 Linux (WSL
// gcc), on a fake main image (the 13 context globals, the texture hook words of hle_etr_vkn_tex.c) and the mock Vulkan with its
// validator on and fences held until waited for. The "HLE": the command-buffer functions keep a recording flag and return a handle;
// the HLE's own submit / fence / wait count their calls (they must not run for context buffers).
//   frame     the engine's frame, 6 times: W_RingWait (SyncWait on the slot sync) -> the 13 begins in array order -> recording on 3 threads
//             (SetRenderTargets, ClearColor / ClearDepthStencil, "draws" = etr_vkn_rec_inside_pass, an outside call) -> END_FRAME's
//             WaitEvent -> 13 x (EndRecording, QueueSubmitCommands, QueueFenceSync) in array order -> QueueFenceSync + QueueFlush ->
//             the upload job's EventSignal -> present (acquire, QueuePresentTexture) -> SyncWait on the frame two back.
//             Expected: per frame one vkQueueSubmit of the frame list (0..11 at the flush, END_FRAME after the signal) + one of the
//             present; buffers in array order; the HLE's submit / fence / wait never called; the window image TRANSFER_SRC when shown,
//             rest after; the validator clean; the frame counter of the HLE moved; the census lines;
//   each      DM_VK_NATIVE_SUBMIT=0: 13 + 1 submits a frame;
//   other     a buffer that is not a context buffer: begin / end / submit go to the HLE (counted);
//   cbfence   CommandBufferFenceSync: pending until the buffer is queued, then its serial; SyncWait on it waits for that submit.
//   paced     [pace 26.11] 12 frames paced at 60 Hz on the real clock (hle_etr_vkn_pace.c with a real sleep), the END_FRAME event signalled
//             by another thread 3 ms after the flush, the acquire before the begins / before the present in turn: no deadlock (alarm),
//             no forced gate, every frame shown, ~16.7 ms a frame. [Р15 3.12] it flaked under TSan ("gate_opens_poke == 12"): evsig
//             stores the word, then pokes; the present waiting in its pump loop may see the word in between and submit the tail itself
//             (not counted as opened by the poke) - the root of vkn_mtf_test's gg_open_poke flake too. Now: the other thread signals
//             once the present waits for the gate (presents_waited 12 of 12; not after a fixed 3 ms), the gate limit of this case is
//             2 s (an acquire's pace sleep of up to a period lies between the flush and the present), every gate held at the flush and
//             opened by its word (gated_flushes 12, forced 0), whichever thread saw it; a lock cycle between the present's wait and the
//             signal still forces the gate (counted) or trips the alarm.
//   hold      [Р27 3.12] the pause menu between frame 2's QueueFlush and its job's EventSignal (etr_vkn_gfx_suspend, the door of the HLE's
//             dm_gfx_suspend): the gate opened by the signal, the GPU drained, the present waits for the release, the game goes on;
//             hold_frozen: no signal - the gate set by the host after DM_VK_NATIVE_HOLD_GATE_MS (red); hold0: =0 leaves it to the HLE.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <stdatomic.h>   // [Р27]
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_tex.h"
#include "../hle_etr_vkn_rec.h"
#include "../hle_etr_vkn_pace.h"   // [pace 26.11]
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }
uint64_t nvn_dirty_event_head(void) { return 0; }
int nvn_dirty_event_read(uint64_t *cur, void *out, int max) { (void)cur; (void)out; (void)max; return 0; }
void (*nvn_dirty_fault_tap)(const void *addr, const void *uc);
const char *dm_vk_shader_directory(void) { return "/nonexistent"; }
static int g_frame_marks; void dm_nvn_frame_mark(void) { g_frame_marks++; }
static int g_presented; static VkImageLayout g_pres_layout;
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)format; (void)width; (void)height; (void)crop; (void)interval;
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)image); pthread_mutex_lock(&mk_mu); g_pres_layout = o ? o->gpu_layout : VK_IMAGE_LAYOUT_UNDEFINED; pthread_mutex_unlock(&mk_mu);
    g_presented++; return 0;
}
static VkImage g_rest_img[64]; static int g_nrest_img;   // [pres 27.11]
// [2.13] the presenter from the resting layout (vulkan_present.cpp): the layout the image is in when the presenter's buffer starts
static int g_presented_rest; static VkImageLayout g_rest_seen;
int dm_vk_present_image_rest(VkImage image, VkFormat format, uint32_t width, uint32_t height, VkImageLayout rest, const int32_t crop[4], int32_t interval) {
    (void)format; (void)width; (void)height; (void)crop; (void)interval;
    mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)image); pthread_mutex_lock(&mk_mu); g_rest_seen = o ? o->gpu_layout : VK_IMAGE_LAYOUT_UNDEFINED; pthread_mutex_unlock(&mk_mu);
    g_pres_layout = rest; g_presented_rest++;
    if (g_nrest_img < 64) g_rest_img[g_nrest_img++] = image;   // [pres 27.11] which image each present showed
    return 0;
}

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { IMG = 0x80d0000, TEXT_END = 0x356ead0, CTX_N = 13, CTX_GLOBALS = 0x788ab20 };
static const uint32_t k_at[5] = {0x3338088, 0x3337064, 0x33373a8, 0x33a7490, 0x33c9ba4};
static const uint32_t k_words[5][4] = {{0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10443ff, 0xa90c7bfd, 0x910303fd, 0xa90d67fc}, {0xd102c3ff, 0xa9057bfd, 0x910143fd, 0xa9066ffc},
                                       {0xd105c3ff, 0xa9117bfd, 0x910443fd, 0xa9126ffc}, {0xd101c3ff, 0xa9057bfd, 0x910143fd, 0xa9064ff4}};
static uint8_t *B; static uint8_t *g_ctx[CTX_N];

// ---- the "HLE" ----
typedef struct { int rec; uint64_t n; } hcb;   // (inside the 80-byte NVNcommandBuffer)
static int h_submits, h_qfence, h_wait, h_begin, h_end;
static void hle_begin(NVNcommandBuffer *c) { ((hcb *)c)->rec = 1; h_begin++; }
static NVNcommandHandle hle_end(NVNcommandBuffer *c) { hcb *o = (hcb *)c; o->rec = 0; h_end++; return (NVNcommandHandle)(uintptr_t)c + (++o->n % 7) * 8; }
static void hle_submit(NVNqueue *q, int n, const NVNcommandHandle *h) { (void)q; (void)h; h_submits += n; }
static void hle_qfence(NVNqueue *q, NVNsync *s, NVNsyncCondition c, int f) { (void)q; (void)s; (void)c; (void)f; h_qfence++; }
static NVNsyncWaitResult hle_wait(const NVNsync *s, uint64_t t) { (void)s; (void)t; h_wait++; return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }
static uint8_t hle_tinit(void *t, const void *b) { memcpy(t, b, sizeof(tex_t)); ((tex_t *)t)->magic = 0x584554; return 1; }
static void hle_tfini(void *t) { ((tex_t *)t)->magic = 0; }
static void hle_evsig(NVNevent *e, NVNeventSignalMode m, uint32_t v) {   // [pace 26.11] atomic: run_paced signals from another thread (the core reads it atomically)
    ev_t *o = (ev_t *)e; if (m == NVN_EVENT_SIGNAL_MODE_ADD) __atomic_add_fetch(o->val, v, __ATOMIC_RELEASE); else __atomic_store_n(o->val, v, __ATOMIC_RELEASE); }
static void hle_nop(void) {}
static void *red_stub = (void *)0x1;
// implementation pointers (what the game's thunks call through)
static void *i_begin = (void *)hle_begin, *i_end = (void *)hle_end, *i_submit = (void *)hle_submit, *i_qfence = (void *)hle_qfence, *i_cbfence = (void *)hle_nop,
            *i_flush = (void *)hle_nop, *i_wait = (void *)hle_wait, *i_qwait = (void *)hle_nop, *i_waitev = (void *)hle_nop, *i_evsig = (void *)hle_evsig,
            *i_acq = (void *)hle_nop, *i_pres = (void *)hle_nop, *i_setrt = (void *)hle_nop, *i_clc = (void *)hle_nop, *i_clds = (void *)hle_nop,
            *i_tinit = (void *)hle_tinit, *i_tfini = (void *)hle_tfini, *i_ftex;
static void resolve_all(void) {
    i_ftex = red_stub;
    struct { const char *n; void **p; int impl; } r[] = {
        {"nvnCommandBufferBeginRecording", &i_begin, 1}, {"nvnCommandBufferEndRecording", &i_end, 1}, {"nvnQueueSubmitCommands", &i_submit, 1},
        {"nvnQueueFenceSync", &i_qfence, 1}, {"nvnCommandBufferFenceSync", &i_cbfence, 1}, {"nvnQueueFlush", &i_flush, 1}, {"nvnSyncWait", &i_wait, 1},
        {"nvnQueueWaitSync", &i_qwait, 1}, {"nvnCommandBufferWaitEvent", &i_waitev, 1}, {"nvnEventSignal", &i_evsig, 1}, {"nvnWindowAcquireTexture", &i_acq, 1},
        {"nvnQueuePresentTexture", &i_pres, 1}, {"nvnCommandBufferSetRenderTargets", &i_setrt, 1}, {"nvnCommandBufferClearColor", &i_clc, 1},
        {"nvnCommandBufferClearDepthStencil", &i_clds, 1}, {"nvnTextureInitialize", &i_tinit, 1}, {"nvnTextureFinalize", &i_tfini, 1}, {"nvnTextureFlushTexels", &i_ftex, 0}};
    for (unsigned k = 0; k < sizeof r / sizeof *r; k++) etr_vkn_nvn_resolved(200 + k, r[k].n, r[k].p, r[k].impl);
}
// the game's calls
static void begin(void *c) { ((void (*)(NVNcommandBuffer *))i_begin)(c); }
static NVNcommandHandle end(void *c) { return ((NVNcommandHandle (*)(NVNcommandBuffer *))i_end)(c); }
static void submit(NVNcommandHandle h) { ((void (*)(NVNqueue *, int, const NVNcommandHandle *))i_submit)(NULL, 1, &h); }
static void qfence(sync_t *s) { ((void (*)(NVNqueue *, NVNsync *, NVNsyncCondition, int))i_qfence)(NULL, (NVNsync *)s, 0, 0); }
static void cbfence(void *c, sync_t *s) { ((void (*)(NVNcommandBuffer *, NVNsync *, NVNsyncCondition, int))i_cbfence)(c, (NVNsync *)s, 0, 0); }
static void flush(void) { ((void (*)(NVNqueue *))i_flush)(NULL); }
static NVNsyncWaitResult swait(sync_t *s, uint64_t t) { return ((NVNsyncWaitResult (*)(const NVNsync *, uint64_t))i_wait)((const NVNsync *)s, t); }
static void waitev(void *c, ev_t *e, uint32_t v) { ((void (*)(NVNcommandBuffer *, const NVNevent *, NVNeventWaitMode, uint32_t))i_waitev)(c, (const NVNevent *)e, NVN_EVENT_WAIT_MODE_EQUAL, v); }
static void evsig(ev_t *e, uint32_t v) { ((void (*)(NVNevent *, NVNeventSignalMode, uint32_t))i_evsig)((NVNevent *)e, NVN_EVENT_SIGNAL_MODE_WRITE, v); }
static int acquire(win_t *w, sync_t *s) { int idx = -1; ((NVNwindowAcquireTextureResult (*)(NVNwindow *, NVNsync *, int *))i_acq)((NVNwindow *)w, (NVNsync *)s, &idx); return idx; }
static void present(win_t *w, int idx) { ((void (*)(NVNqueue *, NVNwindow *, int))i_pres)(NULL, (NVNwindow *)w, idx); }
static void setrt(void *c, int n, const tex_t *const *ct, const tex_t *dt) { ((void (*)(NVNcommandBuffer *, int, const NVNtexture *const *, const NVNtextureView *const *, const NVNtexture *, const NVNtextureView *))i_setrt)(c, n, (const NVNtexture *const *)ct, NULL, (const NVNtexture *)dt, NULL); }
static void clearc(void *c, float r) { const float v[4] = {r, 0, 0, 1}; ((void (*)(NVNcommandBuffer *, int, const float *, int))i_clc)(c, 0, v, 0xf); }
static void cleards(void *c) { ((void (*)(NVNcommandBuffer *, float, uint32_t, int, int))i_clds)(c, 0.0f, 1, 0, 0xff); }

static void fake_main(void) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = B; m->size = IMG; m->text_end = TEXT_END;
    for (int k = 0; k < 5; k++) memcpy(B + k_at[k], k_words[k], 16);
    for (int i = 0; i < CTX_N; i++) { g_ctx[i] = calloc(1, 0x998); *(uint64_t *)(B + CTX_GLOBALS + 8 * i) = (uint64_t)(uintptr_t)g_ctx[i]; }
    mk_validate_on = 1; mk_fence_hold = 1;
}
static void *cbuf(int c, int slot) { return g_ctx[c] + (slot ? 0x868 : 0x738); }
static tex_t g_tex[CTX_N + 4];
static void mktex(tex_t *t, int fmt, uint32_t w, uint32_t h, uint64_t serial) {
    tex_t d; memset(&d, 0, sizeof d);
    d.d.target = NVN_TEXTURE_TARGET_2D; d.d.format = fmt; d.d.width = w; d.d.height = h; d.d.depth = 1; d.d.levels = 1; d.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE; d.serial = serial;
    CHECK(((uint8_t (*)(void *, const void *))i_tinit)(t, &d) == 1);
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }

// ---- the engine's frame ----
static sync_t g_slot_sync[CTX_N][2], g_frame_sync[2], g_acq_sync;
static uint32_t g_event_word; static ev_t g_event = {0x544e5645, &g_event_word}; static uint32_t g_event_n;
static win_t g_win;
typedef struct { int t, f; } job;
static void record(int c, int f) {
    void *cb = cbuf(c, f & 1);
    etr_vkn_rec *r = etr_vkn_rec_cur(cb);
    CHECK(r != NULL && etr_vkn_rec_ctx_index(r) == c && etr_vkn_rec_cb(r) != VK_NULL_HANDLE);
    const tex_t *col[1] = {&g_tex[c]};
    setrt(cb, 1, col, c == 5 || c == 7 ? &g_tex[CTX_N] : NULL);   // DEPTH_OCCLUSION / OPAQUE with depth
    clearc(cb, 0.5f); if (c == 5) cleards(cb);
    CHECK(etr_vkn_rec_inside_pass(r) == 0); CHECK(etr_vkn_rec_pass(r) && etr_vkn_rec_pass(r)->w == 64);
    etr_vkn_rec_outside_pass(r);   // (a compute)
    CHECK(etr_vkn_rec_inside_pass(r) == 0);
    if (c == 11) { const tex_t *w[1] = {&g_tex[CTX_N + 1 + (f & 1)]}; setrt(cb, 1, w, NULL); CHECK(etr_vkn_rec_inside_pass(r) == 0); }   // POST_PROCESS_GUI: the window
}
static void *worker(void *a) { const job *j = a; for (int c = j->t; c < CTX_N; c += 3) record(c, j->f); return NULL; }
static int g_submits_last;
static void frame(int f, int gate) {
    const int slot = f & 1;
    for (int c = 0; c < CTX_N; c++) { CHECK(swait(&g_slot_sync[c][slot], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); begin(cbuf(c, slot)); }   // W_RingWait, 0x33015e0
    pthread_t t[3]; job j[3];
    for (int i = 0; i < 3; i++) { j[i] = (job){i, f}; pthread_create(&t[i], NULL, worker, &j[i]); }
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    if (gate) waitev(cbuf(CTX_N - 1, slot), &g_event, ++g_event_n);   // 0x3297c34
    const int m0 = mk_submits;
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }   // W_EndSubmit x13
    qfence(&g_frame_sync[slot]); flush();
    if (gate) { CHECK(swait(&g_slot_sync[CTX_N - 1][slot], 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); evsig(&g_event, g_event_n); }   // the upload job
    const int idx = acquire(&g_win, &g_acq_sync);
    present(&g_win, idx);
    g_submits_last = mk_submits - m0;
    if (f >= 1) CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);   // 0x3299054
}
static const char *g_gate_ms = "20";   // [Р15 3.12] DM_VK_NATIVE_GATE_MS of the case (each case is a child process)
static void setup(const char *submit_mode) {
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1); setenv("DM_VK_NATIVE_PASSLOG", "2", 1);
    setenv("DM_VK_NATIVE_CREATE", "0", 1);   // [3.1] this test's fake HLE makes textures from a tex_t, not a builder: package 3.1 has etr_vkn_make_test
    if (!getenv("ETR_TEST_NONVN")) setenv("DM_VK_NATIVE_NONVN", "0", 1);   // [3.4] the 2.1 checks count the fake HLE's Begin / End / submit; run_nonvn: 3.4 on
    setenv("DM_VK_NATIVE_GATE_MS", g_gate_ms, 1);   // [Р15 3.12] (run_paced: 2000)
    if (submit_mode) setenv("DM_VK_NATIVE_SUBMIT", submit_mode, 1); else unsetenv("DM_VK_NATIVE_SUBMIT");
    fake_main();
    etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    for (int c = 0; c < CTX_N; c++) mktex(&g_tex[c], NVN_FORMAT_RGBA8, 64, 32, 100 + c);
    mktex(&g_tex[CTX_N], NVN_FORMAT_DEPTH32F_STENCIL8, 64, 32, 200);
    mktex(&g_tex[CTX_N + 1], NVN_FORMAT_RGBA8, 64, 32, 300); mktex(&g_tex[CTX_N + 2], NVN_FORMAT_RGBA8, 64, 32, 301);
    g_win.ntex = 2; g_win.tex[0] = (NVNtexture *)&g_tex[CTX_N + 1]; g_win.tex[1] = (NVNtexture *)&g_tex[CTX_N + 2]; g_win.interval = 1;
}
static void run_one(void) {
    setenv("DM_VK_NATIVE_PRESENT_NOWAIT", "0", 1);   // [pres 27.11] the CPU gate: the checks below count its submit at the signal
    setenv("DM_VK_NATIVE_PRESENT_REST", "0", 1);   // [2.13] the 2.1 present (its own transition submit): the checks below
    setup(NULL);
    CHECK(etr_vkn_mode() == 1 && etr_vkn_frame_submit_level() == 1 && etr_vkn_pass_log_level() == 2);
    CHECK(i_begin != (void *)hle_begin && i_submit != (void *)hle_submit && i_evsig != (void *)hle_evsig);   // natives / alongside in place
    for (int f = 0; f < 6; f++) {
        frame(f, f >= 2);
        CHECK(g_submits_last == (f >= 2 ? 3 : 2));   // the frame list (split at the gate) + the present
    }
    CHECK(h_submits == 0 && h_qfence == 0 && h_wait == 0); CHECK(h_begin == 6 * CTX_N && h_end == 6 * CTX_N);
    CHECK(g_presented == 6 && g_pres_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && g_frame_marks == 6);
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    CHECK(s.queued == 6 * CTX_N && s.flushes == 6 && s.gate_opens_poke == 4 && s.gate_forced == 0 && s.early_flushes == 0 && s.submit_fail == 0);
    // everything back in its resting layout
    swait(&g_frame_sync[1], UINT64_MAX); swait(&g_acq_sync, UINT64_MAX);
    for (int k = 0; k < CTX_N + 3; k++) { vkn_img *im = etr_vkn_tex_img(&g_tex[k]); CHECK(im != NULL); if (im) { mk_obj *o = mk_obj_of((uint64_t)(uintptr_t)im->img); CHECK(o && (o->gpu_layout == vkn_rp_rest(im) || k == CTX_N + 2)); } }
    // a CommandBufferFenceSync: pending until queued
    sync_t fs = {0}; begin(cbuf(0, 0)); cbfence(cbuf(0, 0), &fs);
    CHECK(fs.fenced == 2 && swait(&fs, 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    submit(end(cbuf(0, 0)));
    CHECK(fs.fence > 0 && fs.fence < (1ull << 62)); CHECK(swait(&fs, UINT64_MAX) == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED || swait(&fs, 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
    // a buffer outside the 13: the HLE's
    uint8_t other[0x100] = {0};
    begin(other); CHECK(etr_vkn_rec_cur(other) == NULL); submit(end(other)); CHECK(h_submits == 1);
    sync_t never = {0}; CHECK(swait(&never, 5) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
    etr_vkn_frame_census(); etr_vkn_pass_census();
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_each(void) {
    setenv("DM_VK_NATIVE_PRESENT_REST", "0", 1);
    setup("0");
    for (int f = 0; f < 3; f++) { frame(f, 0); CHECK(g_submits_last == CTX_N + 1); }
    CHECK(h_submits == 0 && mk_val_errors == 0 && mk_errors == 0);
}
static void run_forced(void) {   // the signal never comes: the present forces the gate after DM_VK_NATIVE_GATE_MS (red)
    setenv("DM_VK_NATIVE_PRESENT_NOWAIT", "0", 1);   // [pres 27.11]
    setenv("DM_VK_NATIVE_PRESENT_REST", "0", 1);
    setup(NULL);
    frame(0, 0);
    const int slot = 1;
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    waitev(cbuf(CTX_N - 1, slot), &g_event, 99);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    present(&g_win, acquire(&g_win, &g_acq_sync));
    vkn_mtf_stats s; vkn_mtf_stats_get(&s); CHECK(s.gate_forced == 1);
    CHECK(swait(&g_frame_sync[slot], UINT64_MAX) == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED || swait(&g_frame_sync[slot], 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
    CHECK(mk_val_errors == 0 && mk_errors == 0);
}

// ---- [2.13] the present from the resting layout: no submit of ours; С4/1 had 3 a frame (head, gated tail, present) ----
static void run_rest(void) {
    setenv("DM_VK_NATIVE_PRESENT_NOWAIT", "0", 1);   // [pres 27.11] (run_nowait: the same frames with the GPU gate)
    setup(NULL);
    for (int f = 0; f < 6; f++) {
        frame(f, f >= 2);
        CHECK(g_submits_last == (f >= 2 ? 2 : 1));   // the frame list (split at the gate only), nothing for the present
    }
    CHECK(g_presented == 0 && g_presented_rest == 6);
    CHECK(g_pres_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && g_rest_seen == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);   // handed over in its resting layout
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    CHECK(s.presents == 6 && s.presents_rest == 6 && s.submits_by[VKN_MTF_C_PRESENT_OWN] == 0 && s.submits_by[VKN_MTF_C_FLUSH] == 6 && s.submits_by[VKN_MTF_C_POKE] == 4);
    CHECK(swait(&g_acq_sync, UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);   // the acquire sync: the serial of the frame's last item
    etr_vkn_frame_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
// ---- [pres 27.11] DM_VK_NATIVE_PRESENT_NOWAIT=1 (default): END_FRAME's event wait is waited for by the GPU; the present comes BEFORE the
// signal (the order the engine can have: the job signals when it is done) and returns at once; the head and the tail go at the QueueFlush
// (2 vkQueueSubmit, none at the signal, none for the present); the slot syncs of the head are done before the signal, END_FRAME's not;
// the same window textures presented as run_rest; the signal that never comes is forced by the next wait after DM_VK_NATIVE_GATE_MS (red)
static void print_seq(void) {   // [pres 27.11] the window texture of every present ("IMGSEQ": the same in both gate modes)
    char q[70]; int n = 0;
    for (int i = 0; i < g_nrest_img && n < 64; i++) { const vkn_img *a = etr_vkn_tex_img(&g_tex[CTX_N + 1]), *b = etr_vkn_tex_img(&g_tex[CTX_N + 2]); q[n++] = a && g_rest_img[i] == a->img ? '0' : b && g_rest_img[i] == b->img ? '1' : '?'; }
    q[n] = 0; fprintf(stderr, "IMGSEQ %s.\n", q);
}
static uint64_t nw_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static double g_nw_present_ms;
static void frame_nowait(int f, int gate, int signal) {
    const int slot = f & 1;
    for (int c = 0; c < CTX_N; c++) { CHECK(swait(&g_slot_sync[c][slot], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); begin(cbuf(c, slot)); }
    for (int c = 0; c < CTX_N; c++) record(c, f);
    if (gate) waitev(cbuf(CTX_N - 1, slot), &g_event, ++g_event_n);
    const int m0 = mk_submits;
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    g_submits_last = mk_submits - m0;
    if (gate) {
        CHECK(swait(&g_slot_sync[CTX_N - 2][slot], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);   // the head: done without the signal
        CHECK(swait(&g_slot_sync[CTX_N - 1][slot], 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);           // END_FRAME: the GPU waits at the gate
    }
    const uint64_t t0 = nw_now();
    present(&g_win, acquire(&g_win, &g_acq_sync));   // before the signal
    const double ms = (nw_now() - t0) / 1e6; if (ms > g_nw_present_ms) g_nw_present_ms = ms;
    if (gate && signal) evsig(&g_event, g_event_n);   // the upload job, after the present
    if (f >= 1) CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
}
static void run_nowait(void) {
    setup(NULL);
    for (int f = 0; f < 6; f++) { frame_nowait(f, f >= 2, 1); CHECK(g_submits_last == (f >= 2 ? 2 : 1)); }   // head + tail at the flush
    CHECK(swait(&g_frame_sync[1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    CHECK(g_presented == 0 && g_presented_rest == 6);
    CHECK(g_pres_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL && g_rest_seen == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    CHECK(s.presents == 6 && s.presents_rest == 6 && s.submits_by[VKN_MTF_C_PRESENT_OWN] == 0 && s.submits_by[VKN_MTF_C_POKE] == 0 && s.submits_by[VKN_MTF_C_FLUSH] == 10);
    CHECK(s.gg_gates == 4 && s.gg_open_poke == 4 && s.gg_forced == 0 && s.gg_fallback == 0 && s.presents_waited == 0 && s.gate_forced == 0 && s.gate_opens_poke == 0);
    fprintf(stderr, "nowait: the present took %.2f ms at most (gate cap 20 ms)\n", g_nw_present_ms);
    CHECK(g_nw_present_ms < 20.0);   // [Р15 3.12] (was < 10: the gate cap is the bound - a present waiting for the gate takes >= 20 ms; presents_waited 0 above is exact)
    print_seq();
    etr_vkn_frame_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_rest_order(void) {   // run_rest's frames in frame_nowait's order with the CPU gate: the reference image sequence
    setenv("DM_VK_NATIVE_PRESENT_NOWAIT", "0", 1);
    setup(NULL);
    for (int f = 0; f < 6; f++) frame(f, f >= 2);
    CHECK(swait(&g_frame_sync[1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    CHECK(g_presented_rest == 6 && mk_val_errors == 0 && mk_errors == 0);
    print_seq();
}
static void run_nowait_forced(void) {   // the signal never comes: nothing waits for it at the present; the frame's SyncWait forces it (red)
    setup(NULL);
    frame_nowait(0, 0, 0);
    const uint64_t t0 = nw_now();   // [Р15 3.12] before frame 1: its gate is closed from its flush on, forced 20 ms after that (taken after
                                    // frame 1 it missed the recording / present time: < 15 ms under TSan with a loaded machine, 1 run in 60)
    frame_nowait(1, 1, 0);
    CHECK(g_nw_present_ms < 20.0);   // [Р15 3.12] (was < 10: 2 of 60 TSan runs on a loaded machine took longer; presents_waited 0 below is exact)
    CHECK(swait(&g_frame_sync[1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    CHECK(nw_now() - t0 >= 20000000ull);   // DM_VK_NATIVE_GATE_MS = 20
    vkn_mtf_stats s; vkn_mtf_stats_get(&s); CHECK(s.gg_forced == 1 && s.gate_forced == 0 && s.fence_timeouts == 0 && s.presents_waited == 0);
    etr_vkn_frame_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
}
// ---- [2.13] fence marks: a CommandBufferFenceSync is done where it stands in the buffer, before the submit's fence ----
// ---- [pace 26.11] paced at 60 Hz on the real clock; the END_FRAME gate opened by another thread while the present waits for it ----
static uint64_t rc_now(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static int g_rc_early, g_rc_late, g_rc_free;   // [Р15 3.12] acquires before their slot (a sleep), at / after it, of a never-shown texture (at 0)
static uint64_t rc_wait(win_t *o, uint64_t at, uint64_t now) {
    (void)o;
    if (!at) g_rc_free++; else if (at <= now) g_rc_late++; else g_rc_early++;
    if (at <= now) return 0;
    const struct timespec t = {(time_t)(at / 1000000000ull), (long)(at % 1000000000ull)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL)) {}
    return at - now;
}
static uint64_t rc_period(const win_t *o, int tick) { (void)o; (void)tick; return 16666667ull; }
typedef struct { uint32_t v; uint64_t waited0; } sigjob;
static void *signaller(void *a) {   // [Р15 3.12] the signal once the present waits for the gate (5 s cap: the checks then fail, no hang)
    const sigjob *j = a;
    const uint64_t t0 = rc_now();
    for (;;) { vkn_mtf_stats s; vkn_mtf_stats_get(&s); if (s.presents_waited > j->waited0 || rc_now() - t0 > 5000000000ull) break; usleep(200); }
    evsig(&g_event, j->v); return NULL;
}
static void frame_paced(int f, int acq_first) {
    const int slot = f & 1;
    int idx = acq_first ? acquire(&g_win, &g_acq_sync) : -1;
    for (int c = 0; c < CTX_N; c++) { CHECK(swait(&g_slot_sync[c][slot], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); begin(cbuf(c, slot)); }
    pthread_t t[3]; job j[3];
    for (int i = 0; i < 3; i++) { j[i] = (job){i, f}; pthread_create(&t[i], NULL, worker, &j[i]); }
    for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    waitev(cbuf(CTX_N - 1, slot), &g_event, ++g_event_n);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    vkn_mtf_stats s0; vkn_mtf_stats_get(&s0);
    pthread_t st; sigjob sj = {g_event_n, s0.presents_waited}; pthread_create(&st, NULL, signaller, &sj);   // the upload job, on its own thread
    if (!acq_first) idx = acquire(&g_win, &g_acq_sync);
    present(&g_win, idx);
    pthread_join(st, NULL);
    if (f >= 1) CHECK(swait(&g_frame_sync[(f - 1) & 1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
}
static void run_paced(void) {
    setenv("DM_VK_NATIVE_PRESENT_NOWAIT", "0", 1);   // [pres 27.11] (the present waits for the other thread's signal: the CPU gate)
    setenv("DM_VK_NATIVE_PACE", "1", 1);   // [owner 26.11] the default is uncapped now: the paced mode is asked for
    g_gate_ms = "2000";   // [Р15 3.12]
    setup(NULL);
    static const etr_vkn_pace_ops ops = {rc_now, rc_wait, rc_period, NULL};   // [fps-limit 3.12] screen_hz: the real one (no limit here)
    etr_vkn_pace_test_ops(&ops);
    CHECK(etr_vkn_pace_level() == 1);
    alarm(20);   // a deadlock kills the child (exit 99)
    const uint64_t t0 = rc_now();
    for (int f = 0; f < 12; f++) frame_paced(f, f % 2);
    const double ms = (rc_now() - t0) / 1e6;
    alarm(0);
    fprintf(stderr, "paced: 12 frames in %.1f ms\n", ms);
    CHECK(ms >= 140.0 && ms < 3000.0);   // 2 textures: the first two acquires do not wait, then one a period
    CHECK(g_presented_rest == 12);
    // [Р15 3.12] every frame's gate held at the flush (gated_flushes) and opened by its word, none forced. Which thread saw the word first is
    // not fixed: evsig stores it, then pokes; the present waiting in its 0.2 ms pump loop may see it in between and submit the tail itself
    // (not counted as gate_opens_poke) - the same race as vkn_mtf_test's gg_open_poke. Before: "gate_opens_poke == 12" failed 6 of 32 runs
    // (TSan, 4 runs at once), and 19 of 52 once the signal always came while the present waited.
    vkn_mtf_stats s; vkn_mtf_stats_get(&s); CHECK(s.gate_forced == 0 && s.gated_flushes == 12 && s.gates == 12 && s.gate_opens_poke <= 12 && s.presents == 12);
    if (s.gate_forced || s.gated_flushes != 12) fprintf(stderr, "gates %llu held %llu opened by the poke %llu forced %llu\n", (unsigned long long)s.gates,
                                                        (unsigned long long)s.gated_flushes, (unsigned long long)s.gate_opens_poke, (unsigned long long)s.gate_forced);
    CHECK(s.presents_waited == 12); if (s.presents_waited != 12) fprintf(stderr, "presents_waited %llu, want 12\n", (unsigned long long)s.presents_waited);   // [Р15 3.12] every signal came while the present waited for it
    // [Р15 3.12] was "sleeps >= 9": a frame later than its slot (TSan, a loaded machine: misses 2-4) needs no sleep at its next acquire -
    // sleeps 7 / 8 in 2 of 60 runs. Now: the pacer slept at every acquire that came before its slot and only there (sleeps = early), the
    // two never-shown textures free, every other acquire had a slot (early + late 10; unloaded: all 10 early)
    etr_vkn_pace_stats ps; etr_vkn_pace_stats_get(&ps); CHECK(ps.paced == 12 && ps.acquires == 12 && ps.clamps == 0);
    CHECK(ps.sleeps == (uint64_t)g_rc_early && g_rc_free == 2 && g_rc_early + g_rc_late == 10);
    fprintf(stderr, "paced acquires: before the slot %d (sleeps %llu), at / after it %d, free %d; misses %llu\n", g_rc_early, (unsigned long long)ps.sleeps, g_rc_late,
            g_rc_free, (unsigned long long)ps.misses);
    etr_vkn_frame_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void marks_frame(sync_t *fs0, sync_t *fs7, int f) {   // fs0 fenced at the start of MAIN (outside a pass, as 0x329b06c), fs7 inside OPAQUE's pass
    const int slot = f & 1;
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    cbfence(cbuf(0, slot), fs0);
    for (int c = 0; c < CTX_N; c++) record(c, f);
    void *c7 = cbuf(7, slot); CHECK(etr_vkn_rec_inside_pass(etr_vkn_rec_cur(c7)) == 0); cbfence(c7, fs7);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
}
// [3.4] DM_VK_NATIVE_NONVN on (the default at =1): Begin / End are our command-memory bookkeeping (the fake HLE's never called), a buffer
// outside the 13 goes to our counted no-op, not the HLE's submit
uint64_t etr_vkn_nonvn_fallbacks(const char *name);
static void run_nonvn(void) {
    setenv("ETR_TEST_NONVN", "1", 1); unsetenv("DM_VK_NATIVE_NONVN"); setenv("DM_VK_NATIVE_PRESENT_REST", "0", 1);
    setup(NULL);
    for (int f = 0; f < 3; f++) frame(f, f >= 2);
    CHECK(h_begin == 0 && h_end == 0 && h_submits == 0 && g_presented == 3);
    uint8_t other[0x100] = {0};
    begin(other); CHECK(etr_vkn_rec_cur(other) == NULL); submit(end(other)); CHECK(h_submits == 0 && etr_vkn_nonvn_fallbacks("nvnQueueSubmitCommands") == 1);
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_marks(void) {
    setup(NULL);
    frame(0, 0); frame(1, 0);
    swait(&g_frame_sync[1], UINT64_MAX);
    sync_t fs0 = {0}, fs7 = {0};
    marks_frame(&fs0, &fs7, 2);
    CHECK(fs0.fenced == 2 && fs0.fence > 0 && fs0.fence < (1ull << 62));
    const uint64_t w0 = mk_fence_waits;
    CHECK(!vkn_mtf_done(fs0.fence));                                   // the submit's fence is still pending (mk_fence_hold)
    CHECK(swait(&fs0, 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);    // but the GPU passed the mark: done at once
    CHECK(swait(&fs7, 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);    // the one fenced in a pass: marked at the buffer's end
    CHECK(mk_fence_waits == w0);                                       // no fence was waited for
    vkn_mtf_stats s; vkn_mtf_stats_get(&s); CHECK(s.marks == 2 && s.marks_full == 0);
    // the GPU has not reached the marks yet (mk_event_hold) and the fence never signals (mk_fence_stuck): not done
    mk_event_hold = 1;
    sync_t a0 = {0}, a7 = {0};
    marks_frame(&a0, &a7, 3);
    mk_fence_stuck = 1;
    CHECK(swait(&a0, 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED && swait(&a7, 1000000) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    mk_fence_stuck = 0; mk_event_hold = 0;
    CHECK(swait(&a0, UINT64_MAX) == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED);   // the fence bounds it
    // the buffer begun again: its events are reset (the mock refuses a reset of an event in flight)
    swait(&g_frame_sync[1], UINT64_MAX);
    sync_t b0 = {0}, b7 = {0};
    marks_frame(&b0, &b7, 4);
    CHECK(swait(&b0, 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);
    CHECK(swait(&fs0, 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);   // an old use of a buffer begun again: done
    // a queue fence of the same sync clears its mark
    qfence(&fs0); CHECK(fs0.fence == vkn_mtf_queued());
    etr_vkn_frame_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_marks0(void) {   // DM_VK_NATIVE_FENCEMARK=0: the 2.1 rule (done with the whole submit): the wait waits for the fence
    setenv("DM_VK_NATIVE_FENCEMARK", "0", 1);
    setup(NULL);
    frame(0, 0); frame(1, 0); swait(&g_frame_sync[1], UINT64_MAX);
    sync_t fs0 = {0}, fs7 = {0};
    marks_frame(&fs0, &fs7, 2);
    const uint64_t w0 = mk_fence_waits;
    CHECK(swait(&fs0, UINT64_MAX) == NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED);
    CHECK(mk_fence_waits == w0 + 1);
    vkn_mtf_stats s; vkn_mtf_stats_get(&s); CHECK(s.marks == 0);
    CHECK(mk_val_errors == 0 && mk_errors == 0);
}
// ---- [Р27 3.12] the pause menu in the middle of a frame through the HLE's door (gfx/nvn/hle_nvn.c dm_gfx_suspend -> etr_vkn_gfx_suspend):
// frame 2's QueueFlush is done (END_FRAME's tail waits on the GPU for its event), the job's EventSignal comes 3 ms later on its own thread (the
// clock is not frozen yet) - the suspend returns with the gate opened by that signal and the GPU drained; held, the frame's present waits on
// another thread until the release; frames 3..5 go on with the same objects. run_hold_frozen: the job never signals (frozen on the clock):
// the gate set by the host after DM_VK_NATIVE_HOLD_GATE_MS (red), the GPU drained, the game goes on after the release. run_hold0:
// DM_VK_NATIVE_HOLD=0 leaves it to the HLE (the translator's drain, as before).
int etr_vkn_gfx_suspend(int on);
typedef struct { uint32_t v; int delay_us; } hjob;
static void *hold_signal(void *a) { const hjob *j = a; usleep((useconds_t)j->delay_us); evsig(&g_event, j->v); return NULL; }
static _Atomic int g_hp_done;
static void *hold_present(void *a) { (void)a; present(&g_win, acquire(&g_win, &g_acq_sync)); atomic_store(&g_hp_done, 1); return NULL; }
static void hold_to_flush(int f) {   // frame_nowait up to its QueueFlush
    const int slot = f & 1;
    for (int c = 0; c < CTX_N; c++) { CHECK(swait(&g_slot_sync[c][slot], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED); begin(cbuf(c, slot)); }
    for (int c = 0; c < CTX_N; c++) record(c, f);
    waitev(cbuf(CTX_N - 1, slot), &g_event, ++g_event_n);
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush();
    CHECK(swait(&g_slot_sync[CTX_N - 1][slot], 0) == NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);   // END_FRAME: the GPU waits at its gate
}
static void hold_case(int signal_ms) {
    setup(NULL);
    alarm(20);   // a deadlock kills the child (exit 99)
    for (int f = 0; f < 2; f++) frame_nowait(f, 1, 1);
    hold_to_flush(2);
    pthread_t tj = 0; hjob j = {g_event_n, signal_ms * 1000};
    if (signal_ms >= 0) pthread_create(&tj, NULL, hold_signal, &j);
    CHECK(etr_vkn_gfx_suspend(1) == 1);
    if (signal_ms >= 0) pthread_join(tj, NULL);
    CHECK(swait(&g_slot_sync[CTX_N - 1][0], 0) == NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED);   // drained: nothing of ours on the GPU
    CHECK(vkn_mtf_suspended());
    atomic_store(&g_hp_done, 0); pthread_t tp; pthread_create(&tp, NULL, hold_present, NULL);
    usleep(30000); CHECK(!atomic_load(&g_hp_done));                                           // the frame's present waits for the release
    if (signal_ms < 0) evsig(&g_event, g_event_n);                                            // (the frozen job's signal, late: its gate is set already)
    CHECK(etr_vkn_gfx_suspend(0) == 1);
    pthread_join(tp, NULL); CHECK(atomic_load(&g_hp_done)); CHECK(!vkn_mtf_suspended());
    for (int f = 3; f < 6; f++) frame_nowait(f, 1, 1);
    CHECK(swait(&g_frame_sync[1], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
    alarm(0);
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    CHECK(s.susp == 1 && s.susp_not_idle == 0 && s.susp_pres_waits == 1 && s.presents_rest == 6 && s.fence_timeouts == 0 && s.submit_fail == 0);
    CHECK(signal_ms >= 0 ? s.susp_gg_forced == 0 && s.gg_forced == 0 : s.susp_gg_forced == 1 && s.gg_forced == 1);
    etr_vkn_frame_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_hold(void) { hold_case(3); }
static void run_hold_frozen(void) { setenv("DM_VK_NATIVE_HOLD_GATE_MS", "30", 1); hold_case(-1); }
static void run_hold0(void) {   // the old way: nothing stops route B - the pause leaves END_FRAME's tail waiting on the GPU (the 3.12 crash)
    setenv("DM_VK_NATIVE_HOLD", "0", 1);
    setup(NULL);
    for (int f = 0; f < 2; f++) frame_nowait(f, 1, 1);
    hold_to_flush(2);
    CHECK(etr_vkn_gfx_suspend(1) == 0);
    usleep(60000);   // the "pause": 3 x DM_VK_NATIVE_GATE_MS, nobody polls (no stats call below polls the GPU)
    vkn_mtf_stats s; vkn_mtf_stats_get(&s);
    CHECK(s.susp == 0 && s.gg_gates == 3 && s.gg_open_poke + s.gg_open_poll + s.gg_forced == 2);   // one gate still closed on the GPU
    fprintf(stderr, "hold0: GPU-waited gates still closed after a 60 ms pause: %llu\n", (unsigned long long)(s.gg_gates - s.gg_open_poke - s.gg_open_poll - s.gg_forced));
    evsig(&g_event, g_event_n); CHECK(etr_vkn_gfx_suspend(0) == 0);
    present(&g_win, acquire(&g_win, &g_acq_sync));
    CHECK(swait(&g_frame_sync[0], UINT64_MAX) != NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED);
}
static int child(void (*fn)(void), char *buf, size_t n) {
    int p[2]; if (pipe(p)) return -1;
    const pid_t pid = fork();
    if (!pid) { dup2(p[1], 2); close(p[0]); g_fails = 0; const int c0 = g_checks; fn(); fprintf(stderr, "\nCHECKS %d\n", g_checks - c0); fflush(stderr); fflush(stdout); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static int run(void (*fn)(void), const char *name, char *buf, size_t n) {
    const int r = child(fn, buf, n);
    const char *c = strstr(buf, "\nCHECKS "); if (c) g_checks += atoi(c + 8);
    if (r || getenv("ETR_TEST_VERBOSE")) printf("---- %s exited %d; its log:\n%s\n----\n", name, r, buf);
    return r;
}
#define HAS(s) do { const int h_ = strstr(out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 21];
    CHECK(run(run_one, "run_one", out, sizeof out) == 0);
    HAS("[vkn] DM_VK_NATIVE=1: our driver records, submits and presents");
    HAS("[vkn] frame (package 2.1): 11 native entries"); HAS("DM_VK_NATIVE_SUBMIT=1 (one vkQueueSubmit of the 13 context buffers at the engine's QueueFlush)");
    HAS("[vkn] passes (package 2.4): SetRenderTargets / ClearColor / ClearDepthStencil native");
    HAS("[vkn] mtf: native frame ready: 27 contexts");   // [P3] the 13 + the chunk recorders + the split tails ([jobs2] 6 a pass) HAS("[vkn] rpass: render pass objects");
    HAS("[vkn] frame/10s: 6 frames"); HAS("[vkn] passes/10s:"); HAS("[vkn] PASSLOG frame"); HAS("POST_PROCESS_GUI: 1 colour");
    CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    if (count(out, RED) != 3) printf("%s\n", out);
    CHECK(count(out, RED) == 3);   // nvnPrivate0 (fake main), FlushTexels unimplemented, [2.2] state: the fake main has no RB_GL_State (nothing patched)
    HAS("[vkn] tick: game speed by real time: com_adaptiveTickMinHz 15 / MaxHz 1000"); HAS("the adaptive tick's code differs");   // [owner 26.11] the fake main: census refused (plain line)
    CHECK(run(run_each, "run_each", out, sizeof out) == 0); HAS("DM_VK_NATIVE_SUBMIT=0 (one vkQueueSubmit per buffer, as the game)");
    CHECK(run(run_forced, "run_forced", out, sizeof out) == 0); HAS(RED "[vkn] mtf: the event wait of context 12"); HAS("(needed by the present)");
    CHECK(run(run_rest, "run_rest", out, sizeof out) == 0); HAS("DM_VK_NATIVE_PRESENT_REST=1 (the presenter takes the image from its resting layout");   // [2.13]
    HAS("vkQueueSubmit a frame by cause: QueueFlush 1.00, event signal (gated tail) 0.67"); HAS("presents from the resting layout 6"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    // [pres 27.11] the GPU gate (default): no wait at the present, the same images as the CPU gate
    static char ref[1 << 21];
    CHECK(run(run_rest_order, "run_rest_order", ref, sizeof ref) == 0);
    CHECK(run(run_nowait, "run_nowait", out, sizeof out) == 0); HAS("DM_VK_NATIVE_PRESENT_NOWAIT=1 (END_FRAME's event wait on the GPU");
    HAS("gated tails waited on the GPU 0.67 a frame (opened by the signal 4, by a poll 0, forced 0)"); HAS("presents that waited for a gate 0");
    HAS("vkQueueSubmit a frame by cause: QueueFlush 1.67;"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    { const char *a = strstr(ref, "IMGSEQ "), *b = strstr(out, "IMGSEQ "); CHECK(a && b);
      if (a && b) { const size_t la = strcspn(a, "."), lb = strcspn(b, "."); CHECK(la == lb && la == 13 && !strncmp(a, b, la)); printf("  presented: CPU gate %.13s, GPU gate %.13s\n", a, b); } }
    CHECK(run(run_nowait_forced, "run_nowait_forced", out, sizeof out) == 0); HAS(RED "[vkn] mtf: the GPU-waited event gate of context 12");
    CHECK(run(run_nonvn, "run_nonvn", out, sizeof out) == 0); HAS("[vkn] no-NVN path (3.4): DM_VK_NATIVE_NONVN=0x1f"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);   // [3.4]
    CHECK(run(run_marks, "run_marks", out, sizeof out) == 0); HAS("DM_VK_NATIVE_FENCEMARK=1 (CommandBufferFenceSync signals where it stands");
    HAS("set at the fence 3, at the end of the buffer (fenced in a pass) 3"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_marks0, "run_marks0", out, sizeof out) == 0); HAS("DM_VK_NATIVE_FENCEMARK=0 (at the end of its submit)");
    // [Р27 3.12] the pause in the middle of a frame
    CHECK(run(run_hold, "run_hold", out, sizeof out) == 0); HAS("DM_VK_NATIVE_HOLD=1 (a pause / the background / the exit stop route B at the frame boundary");
    HAS("[vkn] hold [Р27]: route B held at the frame boundary in "); HAS("GPU-waited gates closed 1 (opened by their signal 1, set by the host 0;"); HAS("; GPU idle");
    HAS("[vkn] hold [Р27]: route B released in "); HAS("[vkn] hold/10s [Р27]: DM_VK_NATIVE_HOLD=1; suspends 1"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(strstr(out, RED "[vkn] hold") == NULL);
    CHECK(run(run_hold_frozen, "run_hold_frozen", out, sizeof out) == 0); HAS("GPU-waited gates closed 1 (opened by their signal 0, set by the host 1;");
    HAS(RED "[vkn] mtf: the GPU-waited event gate of context 12"); HAS(": the suspend - its signal did not come"); HAS("; GPU idle"); CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    CHECK(run(run_hold0, "run_hold0", out, sizeof out) == 0); HAS("DM_VK_NATIVE_HOLD=0 (the translator's drain, as before"); HAS("hold0: GPU-waited gates still closed after a 60 ms pause: 1");
    CHECK(run(run_paced, "run_paced", out, sizeof out) == 0); HAS("[vkn] pace: DM_VK_NATIVE_PACE=1"); HAS("[vkn] pace/10s: presents 12"); HAS("paced: 12 frames in ");   // [pace 26.11]
    CHECK(strstr(out, "VAL 0 MK 0") != NULL); { const char *p_ = strstr(out, "paced: 12 frames in "); if (p_) printf("  %.30s\n", p_); }
    if (g_fails) { printf("etr_vkn_frame_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_frame_test: %d checks passed\n", g_checks);
    return 0;
}
