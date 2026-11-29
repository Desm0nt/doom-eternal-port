// [ETERNAL route B 2.8 / 2.10] Host test of the measurement of our own driver: dm/gfx/vkn/vkn_mprof.c, vkn_mprof_dump.c and
// dm/host/hle_etr_vkn_prof.c with their hooks in hle_etr_vkn_frame.c / vkn_rpass.c, on the harness of etr_vkn_frame_test.c (the engine's
// frame on 3 recording threads, the fake main, the mock Vulkan with its validator, fences held until waited for).
//   prof3     DM_VK_NATIVE_PROF=3, a detailed frame after the first 2 s: every pass and compute group stamped (the recording's region of the
//             query pool reset at its top, read at the next begin of the same ring slot), kinds named by context, fragment key and targets,
//             MB load / store from the load ops and formats, draws / dispatches; the canary (the old path's SPIR-V) once; the census lines
//             (PERF v=1, by context, gpu by pass, top 20, draw by part from the probes); no validator error, no red line of ours;
//   dump      (in prof3) DM_VK_NATIVE_DUMP=3: the colour targets of present #3 read back through the prologue and written in the old path's
//             format (<serial>_n0_v<fmt>_<w>x<h>x1[_present].raw + index.txt) once the submit that carried the copies is done;
//   prof0     DM_VK_NATIVE_GPUTIME=0: no query pool, no timestamp, the PERF line with gpu_ms=-1; [3.14] prof0_stamps: the default PROF=0 with
//             the top / bottom stamps of every recording - the PERF line's gpu_ms and dm_vk_native_gpu_ms (ADPF) measured, no detail / canary.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_tex.h"
#include "../hle_etr_vkn_rec.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"
#include "../../gfx/vkn/vkn_mprof.h"
#include "../hle_etr_vkn_prof.h"
#include <dirent.h>
#include <sys/stat.h>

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
static void hle_evsig(NVNevent *e, NVNeventSignalMode m, uint32_t v) { ev_t *o = (ev_t *)e; if (m == NVN_EVENT_SIGNAL_MODE_ADD) *o->val += v; else *o->val = v; }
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
static MK_U void cbfence(void *c, sync_t *s) { ((void (*)(NVNcommandBuffer *, NVNsync *, NVNsyncCondition, int))i_cbfence)(c, (NVNsync *)s, 0, 0); }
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
static vkn_img g_rimg[2];   // [0.6 27.11] the images the draws note (1 MB each: setup)
static void record(int c, int f) {
    void *cb = cbuf(c, f & 1);
    etr_vkn_rec *r = etr_vkn_rec_cur(cb);
    CHECK(r != NULL && etr_vkn_rec_ctx_index(r) == c && etr_vkn_rec_cb(r) != VK_NULL_HANDLE);
    vkn_mprof_rec_tag((uint32_t)c, 1 + (uint32_t)(f & 1));   // [3.5 26.11] the A/B classes: even / odd frames (a no-op without timestamps)
    const tex_t *col[1] = {&g_tex[c]};
    setrt(cb, 1, col, c == 5 || c == 7 ? &g_tex[CTX_N] : NULL);   // DEPTH_OCCLUSION / OPAQUE with depth
    clearc(cb, 0.5f); if (c == 5) cleards(cb);
    for (int k = 0; k < 70; k++) {   // [2.8] the draw path's probes (package 2.3 places them; the parts are timed on 1 of 64)
        vkn_mprof_draw_begin((uint32_t)c); vkn_mprof_mark((uint32_t)c, VKN_MP_D_STATE);
        if (vkn_mprof_read_on((uint32_t)c)) { vkn_img *const ims[3] = {&g_rimg[0], &g_rimg[1], &g_rimg[k & 1]}; vkn_mprof_read_note((uint32_t)c, 1200, 4096, 0, ims, 3); }   // [0.6] before its pass begins (k = 0)
        if (!k) { CHECK(etr_vkn_rec_inside_pass(r) == 0); } else vkn_mprof_draw((uint32_t)c);
        vkn_mprof_mark((uint32_t)c, VKN_MP_D_PASS); vkn_mprof_draw_end((uint32_t)c);
    }
    CHECK(etr_vkn_rec_pass(r) && etr_vkn_rec_pass(r)->w == 64);
    etr_vkn_rec_outside_pass(r);   // (a compute group of two dispatches: the profiler's hooks as hle_etr_vkn_comp.c calls them)
    vkn_mprof_dispatch((uint32_t)c, etr_vkn_rec_cb(r), 0xc0ffee00ull + (uint64_t)c); vkn_mprof_dispatch((uint32_t)c, etr_vkn_rec_cb(r), 0xc0ffee00ull + (uint64_t)c);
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
static void setup(const char *submit_mode) {
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_PROF_DETAIL_S", "30", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1); setenv("DM_VK_NATIVE_PASSLOG", "2", 1);
    setenv("DM_VK_NATIVE_CREATE", "0", 1);   // [3.1] this test's fake HLE makes textures from a tex_t, not a builder: package 3.1 has etr_vkn_make_test
    setenv("DM_VK_NATIVE_NONVN", "0", 1);   // [3.4] this test's fake HLE answers the fallbacks (a buffer outside the 13 etc.): package 3.4 has etr_vkn_nonvn_test
    setenv("DM_VK_NATIVE_GATE_MS", "20", 1);
    if (submit_mode) setenv("DM_VK_NATIVE_SUBMIT", submit_mode, 1); else unsetenv("DM_VK_NATIVE_SUBMIT");
    fake_main();
    g_rimg[0].need = g_rimg[1].need = 1u << 20;   // [0.6]
    etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    for (int c = 0; c < CTX_N; c++) mktex(&g_tex[c], NVN_FORMAT_RGBA8, 64, 32, 100 + c);
    mktex(&g_tex[CTX_N], NVN_FORMAT_DEPTH32F_STENCIL8, 64, 32, 200);
    mktex(&g_tex[CTX_N + 1], NVN_FORMAT_RGBA8, 64, 32, 300); mktex(&g_tex[CTX_N + 2], NVN_FORMAT_RGBA8, 64, 32, 301);
    g_win.ntex = 2; g_win.tex[0] = (NVNtexture *)&g_tex[CTX_N + 1]; g_win.tex[1] = (NVNtexture *)&g_tex[CTX_N + 2]; g_win.interval = 1;
}

static char g_dir[256];
static int count_files(const char *dir, const char *suffix, long *bytes) {
    DIR *d = opendir(dir); if (!d) return -1;
    int n = 0; struct dirent *e;
    while ((e = readdir(d))) {
        const size_t l = strlen(e->d_name), s = strlen(suffix);
        if (l > s && !strcmp(e->d_name + l - s, suffix)) { n++; if (bytes) { char p[600]; snprintf(p, sizeof p, "%s/%s", dir, e->d_name); struct stat st; if (!stat(p, &st)) *bytes += (long)st.st_size; } }
    }
    closedir(d); return n;
}
static void run_prof3(void) {
    setenv("DM_VK_NATIVE_PROF", "3", 1); mk_ts_period = 1.0f;   // (the mock's 1 ns ticks: every stamp 1000 ticks after the previous one)
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_prof_test_%d", (int)getpid()); mkdir(g_dir, 0775);
    setenv("DM_VK_NATIVE_DUMP", "3", 1); setenv("DM_VK_NATIVE_DUMP_DIR", g_dir, 1);
    setup(NULL);
    CHECK(etr_vkn_prof_level() == 3 && vkn_mprof_level() == 3);
    { static const char *const k_tn[VKN_MP_TAGS] = {"", "even", "odd"}; vkn_mprof_tag_names(k_tn); }   // [3.5 26.11]
    frame(0, 0);
    usleep(2100000);   // the first detailed frame comes 2 s after the install
    for (int f = 1; f < 7; f++) frame(f, f >= 2);
    swait(&g_frame_sync[0], UINT64_MAX); swait(&g_frame_sync[1], UINT64_MAX); swait(&g_acq_sync, UINT64_MAX);
    for (int f = 7; f < 10; f++) frame(f, 0);   // (the regions of the detailed recordings are read at the next begin of their ring slot)
    swait(&g_frame_sync[0], UINT64_MAX); swait(&g_frame_sync[1], UINT64_MAX);
    vkn_mprof_stats s; vkn_mprof_stats_get(&s);
    fprintf(stderr, "STATS recs %llu passes %llu draws %llu disp %llu ts %llu unready %llu bad %llu lost %llu detail %llu segs %llu over %llu canary %llu/%llu frames_gpu %llu\n",
            (unsigned long long)s.recs, (unsigned long long)s.passes, (unsigned long long)s.draws, (unsigned long long)s.dispatches, (unsigned long long)s.ts_recs,
            (unsigned long long)s.ts_unready, (unsigned long long)s.ts_bad, (unsigned long long)s.ts_lost, (unsigned long long)s.detail_frames, (unsigned long long)s.detail_segs,
            (unsigned long long)s.detail_over, (unsigned long long)s.canaries, (unsigned long long)s.canary_fail, (unsigned long long)s.frames_gpu);
    CHECK(s.recs == 10 * CTX_N && s.passes >= 10 * CTX_N * 2 && s.dispatches == 10 * CTX_N * 2 && s.draws >= 10 * CTX_N * 70);
    CHECK(s.ts_recs >= 8 * CTX_N && s.ts_unready == 0 && s.ts_bad == 0 && s.ts_lost == 0);
    CHECK(s.detail_frames == 1 && s.detail_segs >= CTX_N * 3 && s.detail_over == 0);   // per context: pass, compute group, pass (+ the window pass of POST_PROCESS_GUI)
    CHECK(s.canaries >= 1 && s.canary_fail == 0 && s.last_canary_us > 0);
    etr_vkn_prof_census();
    vkn_mprof_stats_get(&s); CHECK(s.frames_gpu >= 4);
    // the dump of present #3 (written at a later present once its submit was done)
    char dd[400]; snprintf(dd, sizeof dd, "%s/dump-vkn-3", g_dir);
    long bytes = 0; const int nraw = count_files(dd, ".raw", &bytes), npres = count_files(dd, "_present.raw", NULL);
    fprintf(stderr, "DUMP %s raw %d present %d bytes %ld\n", dd, nraw, npres, bytes);
    CHECK(nraw == CTX_N + 1 && npres == 1 && bytes == (long)(CTX_N + 1) * 64 * 32 * 4);   // 13 context targets + the window texture, RGBA8 64 x 32
    char ix[500]; snprintf(ix, sizeof ix, "%s/index.txt", dd); FILE *f = fopen(ix, "r"); CHECK(f != NULL); if (f) fclose(f);
    char nm[600]; snprintf(nm, sizeof nm, "%s/100_n0_v%d_64x32x1.raw", dd, (int)VK_FORMAT_R8G8B8A8_UNORM); struct stat st; CHECK(!stat(nm, &st) && st.st_size == 64 * 32 * 4);
    CHECK(!vkn_mprof_dump_pending());
    CHECK(mk_val_errors == 0); CHECK(mk_errors == 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
double dm_vk_native_gpu_ms(void);   // [3.14] hle_etr_vkn_prof.c
static void run_prof0_stamps(void) {   // [3.14 26.11] the default PROF=0: the top / bottom stamps of every recording (the frame's GPU time for ADPF)
    unsetenv("DM_VK_NATIVE_PROF"); unsetenv("DM_VK_NATIVE_DUMP"); unsetenv("DM_VK_NATIVE_GPUTIME"); mk_ts_period = 1.0f;   // (the mock's 1 ns ticks)
    setup(NULL);
    CHECK(dm_vk_native_gpu_ms() < 0);   // (nothing measured yet)
    for (int f = 0; f < 6; f++) frame(f, 0);
    CHECK(etr_vkn_prof_level() == 0);
    etr_vkn_prof_census();   // (a frame enters the window when its ring entry comes round or the census sees it complete)
    vkn_mprof_stats s; vkn_mprof_stats_get(&s); CHECK(s.recs == 6 * CTX_N && s.ts_recs > 0 && s.detail_frames == 0 && s.canaries == 0 && s.frames_gpu > 0);
    fprintf(stderr, "GPUMS %.3f frames %llu ts %llu\n", dm_vk_native_gpu_ms(), (unsigned long long)s.frames_gpu, (unsigned long long)s.ts_recs);
    CHECK(dm_vk_native_gpu_ms() > 0);
    // [fps 29.11] the GPU time is the union of the recordings (the mock stamps them in record order: no overlap here, so union <= sum, > 0)
    { double g = -1; CHECK(vkn_mprof_gpu_last(&g) > 0 && g > 0); }
    // [fps 29.11] the frame's CPU time (MAIN's begin -> the last QueueFlush, the frame threads' GPU waits out)
    { double c = -1; const uint64_t n = etr_vkn_frame_cpu_last(&c); fprintf(stderr, "CPUMS %.3f frames %llu\n", c, (unsigned long long)n); CHECK(n >= 4 && c >= 0 && c < 1000); }
    CHECK(mk_val_errors == 0 && mk_errors == 0);
}
static void run_union(void) {   // [fps 29.11] vkn_mprof_union_ticks: overlaps once, gaps out, a wrapping clock
    const uint64_t a[] = {100, 110, 105, 120, 130, 140}; CHECK(vkn_mprof_union_ticks(a, 3, 100, ~0ull) == 30);
    const uint64_t b[] = {130, 140, 100, 110, 105, 120}; CHECK(vkn_mprof_union_ticks(b, 3, 100, ~0ull) == 30);   // (any order)
    const uint64_t c[] = {100, 200, 120, 150}; CHECK(vkn_mprof_union_ticks(c, 2, 100, ~0ull) == 100);              // (one inside the other)
    const uint64_t m = (1ull << 36) - 1, w[] = {m - 9, 5, 10, 20}; CHECK(vkn_mprof_union_ticks(w, 2, m - 9, m) == 15 + 10);   // (wraps at 36 bits)
    const uint64_t bad[] = {100, 90, 100, 110}; CHECK(vkn_mprof_union_ticks(bad, 2, 100, ~0ull) == 10);             // (a bottom before its top: left out)
    CHECK(vkn_mprof_union_ticks(a, 0, 0, ~0ull) == 0);
}
static void run_prof0(void) {
    unsetenv("DM_VK_NATIVE_PROF"); unsetenv("DM_VK_NATIVE_DUMP"); setenv("DM_VK_NATIVE_GPUTIME", "0", 1);   // [3.14] =0: no stamps, as before
    setup(NULL);
    const uint64_t qp0 = mk_created[MK_QPOOL];
    for (int f = 0; f < 4; f++) frame(f, 0);
    CHECK(etr_vkn_prof_level() == 0 && mk_created[MK_QPOOL] == qp0);   // no timestamps at all
    vkn_mprof_stats s; vkn_mprof_stats_get(&s); CHECK(s.recs == 4 * CTX_N && s.ts_recs == 0 && s.detail_frames == 0 && s.canaries == 0);
    etr_vkn_prof_census();
    CHECK(mk_val_errors == 0 && mk_errors == 0);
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
    CHECK(run(run_prof3, "run_prof3", out, sizeof out) == 0);
    HAS("[vkn] prof (packages 2.8 / 2.10): DM_VK_NATIVE_PROF=3"); HAS("[vkn] mprof: GPU timestamps: 64 valid bits");
    HAS("[vkn] mprof: canary ready (the old path's xbg_gpubench_canary SPIR-V, 304 words, 4096 steps)");
    HAS("[vkn] PERF v=1 path=native level=3 frames="); HAS(" gpu_ms="); HAS(" canary_us="); HAS(" gpu_ms_norm=");
    HAS("[vkn] by context/10s (ms a frame; gpu = top .. bottom of its buffer"); HAS("POST_PROCESS_GUI gpu ");
    HAS("[vkn] gpu by pass (frame "); HAS("passes 27 + compute groups 13 =");
    HAS("[vkn] gpu by pass:  1."); HAS("pass fs=? RGBA8 64x32"); HAS("DEPTH_OCCLUSION pass fs=? RGBA8 +D32FS8 64x32"); HAS("compute cs=00000000c0ffee05");
    HAS("x2, draws 71, dispatches 0, MB load 0.01 store 0.02");   // the 64 x 32 RGBA8 target: cleared at the first begin (nothing loaded), loaded at the second; 8 KB stored each
    HAS("[vkn] gpu by pass: by context (ms, segments): MAIN");
    // [0.6 27.11] read by pass: 70 noted draws in the first pass of each context's detailed recording (2 distinct images of 1 MB a pass)
    HAS("[vkn] read by pass (frame "); HAS("draws measured 910: index 1.04 MB, vertex 3.55 MB (index range x stride), textures 26 (distinct a pass, summed) = 26.0 MB of images");
    HAS("x2, draws 71 (measured 70, indirect 0): index MB 0.080, vertex MB 0.273, textures 2 MB 2.00");
    HAS("[vkn] gpu by class/10s (frames alternated by the port"); HAS("1 \"even\": frames "); HAS(" | 2 \"odd\": frames "); HAS(" | mixed frames 0");   // [3.5 26.11]
    HAS("[vkn] top 20 by ms (plan 7a step 3; 1 detailed frames since start"); HAS("[vkn] top 20 by ms:  1.");
    HAS("[vkn] draw by part (1 of 64 draws,"); HAS("state+pipeline "); HAS("by thread (extrapolated ms a frame): tid ");
    HAS("[vkn] dump: DM_VK_NATIVE_DUMP: the colour targets of presents #3"); HAS("[vkn] dump: frame 3: 14 colour targets"); HAS("/dump-vkn-3 (tools/dump2png.py");
    CHECK(strstr(out, "VAL 0 MK 0") != NULL);
    if (count(out, RED) != 3) printf("%s\n", out);
    CHECK(count(out, RED) == 3);   // the frame test's three (nvnPrivate0 of the fake main, FlushTexels, the 2.2 state on the fake main): none of ours
    CHECK(run(run_prof0_stamps, "run_prof0_stamps", out, sizeof out) == 0);   // [3.14]
    HAS("[vkn] mprof: DM_VK_NATIVE_PROF=0: frame counters (the 10 s PERF line) + [3.14] the top / bottom stamps"); HAS("[vkn] PERF v=1 path=native level=0 frames=6");
    CHECK(strstr(out, " gpu_ms=-1.00 ") == NULL && strstr(out, "gpu by pass") == NULL && strstr(out, "by context/10s") == NULL && strstr(out, "read by pass") == NULL);
    CHECK(strstr(out, " gpu_union_ms=-1.00") == NULL); HAS(" gpu_union_ms=");   // [fps 29.11]
    CHECK(run(run_union, "run_union", out, sizeof out) == 0);   // [fps 29.11]
    CHECK(run(run_prof0, "run_prof0", out, sizeof out) == 0);
    HAS("[vkn] mprof: DM_VK_NATIVE_PROF=0: frame counters only"); HAS("[vkn] PERF v=1 path=native level=0 frames=4"); HAS(" gpu_ms=-1.00 ");
    CHECK(strstr(out, "gpu by pass") == NULL && strstr(out, "by context/10s") == NULL);
    if (g_fails) { printf("etr_vkn_prof_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_prof_test: %d checks passed\n", g_checks);
    return 0;
}
