// [ETERNAL route B] Host test of dm/host/hle_etr_vkn_tex.c + _create.c (package 1.5), x86 Linux (WSL gcc), on a fake main image and the
// mock Vulkan (dm/gfx/vkn/tests/vkn_mock_vk.h). The "HLE" here: NVN functions that keep the HLE's object layouts (tex_t, samp_t,
// pool_t of gfx/nvn/nvn_obj.h) and the page-watch event ring of gfx/nvn/nvn_dirty.c (a fake with the same contract).
//   on       DM_VK_NATIVE=2: the five engine entries patched (ldr x16 / br x16 / .quad hook); wrappers installed at resolution (FlushTexels:
//            the HLE has none, our wrapper must not call the red stub); textures -> images (RGBA8, BC substituted on a device without BC,
//            cube array, buffer texture = none), memory over the 1 MB cap lazy, the heap at TexturePoolInitialize, registration: views,
//            placeholder for a lazy image, number reuse (same / after finalize / while alive), out of the heap; signals by kind and engine
//            function, upload calls without a signal by caller; MapVirtual into a texture's level 2 / into nothing; samplers deduplicated,
//            the sampler heap; a program's bundles -> modules (one present, one missing); GPU waits by call site; finalize -> images gone;
//   texsig   DM_VK_NATIVE_TEXSIG=2: a write covered by an earlier signal / a later signal / a FlushMappedRange; an UNCOVERED write with the
//            writer's pc from the fault tap; an event in no texture; lost events;
//   off      DM_VK_NATIVE_TEX=0: nothing patched or wrapped; another build's words: nothing patched; DM_VK_NATIVE unset: not a [vkn] line.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_tex.h"
#include "../../gfx/vkn/vkn.h"        // [bufwr 28.11] vkn_once_begin / _end
#include "../../gfx/vkn/vkn_heap.h"   // [bufwr 28.11] vkn_img
#include "../hle_etr_vkn_fault.h"   // [С4/1 fast28]
#include "../hle_etr_vkn_rec_ops.h" // [ghostfix] etr_vkn_samp_id_use / _peek

int dm_vk_sampler_minmax = 0;       // [ghostfix] strong definition for testing reduction mode on/off

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }
int xbg_shader_control_key(const void *control_0x880, char out_hex17[17]);
void etr_vkn_create_drain(void);

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long a_ = (long long)(a), b_ = (long long)(b); if (a_ != b_) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)   // [bufwr 28.11]
enum { IMG = 0x80d0000, TEXT_END = 0x356ead0 };
static const uint32_t k_at[5] = {0x3338088, 0x3337064, 0x33373a8, 0x33a7490, 0x33c9ba4};
static const uint32_t k_words[5][4] = {{0xa9bb7bfd, 0xf9000bf9, 0x910003fd, 0xa9025ff8}, {0xd10443ff, 0xa90c7bfd, 0x910303fd, 0xa90d67fc}, {0xd102c3ff, 0xa9057bfd, 0x910143fd, 0xa9066ffc},
                                       {0xd105c3ff, 0xa9117bfd, 0x910443fd, 0xa9126ffc}, {0xd101c3ff, 0xa9057bfd, 0x910143fd, 0xa9064ff4}};
static uint8_t *B;

// ---- the page-watch event ring (nvn_dirty.c's contract) and its fault tap ----
typedef struct { uintptr_t lo; size_t len; } fev;
static fev g_evq[4096]; static uint64_t g_evh; static int g_ev_lose;
uint64_t nvn_dirty_event_head(void) { return g_evh; }
int nvn_dirty_event_read(uint64_t *cur, fev *out, int max) {
    if (g_ev_lose) { g_ev_lose = 0; *cur = g_evh; return -1; }
    int n = 0; while (*cur < g_evh && n < max) out[n++] = g_evq[(*cur)++ % 4096];
    return n;
}
void (*nvn_dirty_fault_tap)(const void *addr, const void *uc);
static void write_fault(void *p, size_t n, uint64_t pc_off) {   // a game write opening tracked pages: event, then the tap
    g_evq[g_evh++ % 4096] = (fev){(uintptr_t)p, n};
    if (nvn_dirty_fault_tap) { etr_vkn_tex_set_test_ra(pc_off ? (uint64_t)(uintptr_t)B + pc_off : 0); nvn_dirty_fault_tap(p, NULL); }
}
static char g_dir[256];
const char *dm_vk_shader_directory(void) { return g_dir; }

// ---- the "HLE" ----
static int g_treg, g_wtex, g_sw;
static uint8_t hle_tinit(void *t, const void *b) { memcpy(t, b, sizeof(tex_t)); ((tex_t *)t)->magic = 0x584554; return 1; }
static void hle_tfini(void *t) { ((tex_t *)t)->magic = 0; }
static uint8_t hle_tpinit(void *tp, const void *mp, ptrdiff_t off, int n) { *(dpool_t *)tp = (dpool_t){(const pool_t *)mp, off, n}; return 1; }
static void hle_treg(const void *tp, int id, const void *t, const void *v) { (void)tp; (void)id; (void)t; (void)v; g_treg++; }
static void hle_wtex(const void *t, const void *v, const void *r, const void *src) { (void)v; (void)r; (void)src; (void)t; g_wtex++; }
static void hle_frange(const void *p, ptrdiff_t o, size_t n) { (void)p; (void)o; (void)n; }
static uint8_t hle_mapv(void *p, int n, const void *r) { (void)p; (void)n; (void)r; return 1; }
static void hle_evsig(void *e, int m, uint32_t v) { (void)e; (void)m; (void)v; }
static uint8_t hle_sinit(void *s, const void *b) { memcpy(&((samp_t *)s)->p, &((const samp_builder_t *)b)->p, sizeof(samp_par)); return 1; }
static uint8_t hle_spinit(void *sp, const void *mp, ptrdiff_t off, int n) { *(dpool_t *)sp = (dpool_t){(const pool_t *)mp, off, n}; return 1; }
static void hle_sreg(const void *sp, int id, const void *s) { (void)sp; (void)id; (void)s; }
static uint8_t hle_pset(void *p, int n, const NVNshaderData *sd) { (void)p; (void)n; (void)sd; return 1; }
static int hle_swait(const void *s, uint64_t t) { (void)s; (void)t; g_sw++; usleep(2000); return 1; }
static void *red_stub = (void *)0x1;   // what an unimplemented entry's slot holds (never callable from C)
static void *i_tinit = (void *)hle_tinit, *i_tfini = (void *)hle_tfini, *i_tpinit = (void *)hle_tpinit, *i_treg = (void *)hle_treg, *i_wtex = (void *)hle_wtex,
            *i_ftex, *i_frange = (void *)hle_frange, *i_mapv = (void *)hle_mapv, *i_evsig = (void *)hle_evsig, *i_sinit = (void *)hle_sinit,
            *i_spinit = (void *)hle_spinit, *i_sreg = (void *)hle_sreg, *i_pset = (void *)hle_pset, *i_swait = (void *)hle_swait;
static void resolve_all(void) {
    i_ftex = red_stub;
    struct { const char *n; void **p; int impl; } r[] = {{"nvnTextureInitialize", &i_tinit, 1}, {"nvnTextureFinalize", &i_tfini, 1}, {"nvnTexturePoolInitialize", &i_tpinit, 1},
        {"nvnTexturePoolRegisterTexture", &i_treg, 1}, {"nvnTextureWriteTexels", &i_wtex, 1}, {"nvnTextureFlushTexels", &i_ftex, 0}, {"nvnMemoryPoolFlushMappedRange", &i_frange, 1},
        {"nvnMemoryPoolMapVirtual", &i_mapv, 1}, {"nvnEventSignal", &i_evsig, 1}, {"nvnSamplerInitialize", &i_sinit, 1}, {"nvnSamplerPoolInitialize", &i_spinit, 1},
        {"nvnSamplerPoolRegisterSampler", &i_sreg, 1}, {"nvnProgramSetShaders", &i_pset, 1}, {"nvnSyncWait", &i_swait, 1}};
    for (unsigned k = 0; k < sizeof r / sizeof *r; k++) etr_vkn_nvn_resolved(100 + k, r[k].n, r[k].p, r[k].impl);
}
// the game's calls through its slots (= the thunks: call through the implementation pointer)
static uint8_t tinit(void *t, const tex_t *b) { return ((uint8_t (*)(void *, const void *))i_tinit)(t, b); }
static void tfini(void *t) { ((void (*)(void *))i_tfini)(t); }
static uint8_t tpinit(void *tp, const void *mp, int n) { return ((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_tpinit)(tp, mp, 0, n); }
static void treg(const void *tp, int id, const void *t, const void *v) { ((void (*)(const void *, int, const void *, const void *))i_treg)(tp, id, t, v); }
static void wtex(const void *t) { ((void (*)(const void *, const void *, const void *, const void *))i_wtex)(t, NULL, NULL, NULL); }
static void ftex(const void *t) { ((void (*)(const void *, const void *, const void *))i_ftex)(t, NULL, NULL); }
static void frange(const void *p, ptrdiff_t o, size_t n) { ((void (*)(const void *, ptrdiff_t, size_t))i_frange)(p, o, n); }
static uint8_t mapv(void *p, int n, const void *r) { return ((uint8_t (*)(void *, int, const void *))i_mapv)(p, n, r); }
static void evsig(void) { ((void (*)(void *, int, uint32_t))i_evsig)(NULL, 0, 1); }

static void fake_main(int good) {
    B = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = B; m->size = IMG; m->text_end = TEXT_END;
    for (int k = 0; k < 5; k++) memcpy(B + k_at[k], k_words[k], 16);
    if (!good) ((uint32_t *)(B + k_at[3]))[2] = 0xd503201f;
    mk_exec_xfer = 1; mk_bc = 0;
}
static tex_t texd(int target, int format, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint8_t *mem, uint64_t size, uint64_t serial) {
    tex_t t; memset(&t, 0, sizeof t);
    t.d.target = target; t.d.format = format; t.d.width = w; t.d.height = h; t.d.depth = d; t.d.levels = levels; t.mem = mem; t.L.size = size; t.serial = serial;
    return t;
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"

// ---- engine-function originals ----
static etr_r2 orig_signal(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s1; (void)s2; (void)s3;
    ftex((const void *)(uintptr_t)a0); return (etr_r2){a0 + s0, 7};   // FlushTexels inside; returns x0/x1 the hook must pass on
}
static etr_r2 orig_nothing(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3; return (etr_r2){0, 0};
}
static etr_r2 orig_stream(uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, uint64_t a7, uint64_t s0, uint64_t s1, uint64_t s2, uint64_t s3) {
    (void)a1; (void)a2; (void)a3; (void)a4; (void)a5; (void)a6; (void)a7; (void)s0; (void)s1; (void)s2; (void)s3;
    frange((const void *)(uintptr_t)a0, 0, 4096); evsig(); return (etr_r2){0, 0};
}

static uint8_t g_store[8 << 20] __attribute__((aligned(4096)));   // "pool memory" holding the textures' storage
static void run_on(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "1", 1); setenv("DM_VK_NATIVE_HEAP_MAX", "100", 1);
    setenv("DM_VK_NATIVE_TEXSIG", "2", 1);
    setenv("DM_VK_NATIVE_TEXMEM", "1", 1);   // [0.7 27.11] the census (the first census with images; the next ones within 30 s print none)
    fake_main(1);
    snprintf(g_dir, sizeof g_dir, "/tmp/etr_vkn_tex_test_%d", (int)getpid()); mkdir(g_dir, 0755);
    etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    CHECK(etr_vkn_tex_level() == 1 && etr_vkn_texsig_level() == 2);
    for (int k = 0; k < 5; k++) {
        const uint32_t *w = (const uint32_t *)(B + k_at[k]); const uint64_t h = (uint64_t)(uintptr_t)etr_vkn_tex_hook(k);   // (x86: the stub is the hook)
        CHECK(w[0] == 0x58000050 && w[1] == 0xd61f0200 && w[2] == (uint32_t)h && w[3] == (uint32_t)(h >> 32));
    }
    CHECK(i_tinit != (void *)hle_tinit && i_treg != (void *)hle_treg && i_ftex != red_stub && i_swait != (void *)hle_swait && i_pset != (void *)hle_pset);
    CHECK(nvn_dirty_fault_tap != NULL);
    etr_vkn_texsig_set_window_ms(30, 60);
    // textures
    static uint8_t obj[8][0x80] __attribute__((aligned(16)));
    tex_t a = texd(1, 0x25, 64, 64, 1, 7, g_store, 0x10000, 11), bc = texd(1, 0x42, 256, 256, 1, 1, g_store + 0x10000, 0x10000, 12),
          cube = texd(9, 0x25, 32, 32, 12, 1, g_store + 0x20000, 0x10000, 13), buf = texd(10, 0x25, 1024, 1, 1, 1, g_store + 0x30000, 0x1000, 14),
          big = texd(1, 0x25, 256, 256, 1, 1, g_store + 0x40000, 0x40000, 15), e = texd(1, 0x25, 16, 16, 1, 5, g_store + 0x100000, 0x100000, 16);
    CHECK(tinit(obj[0], &a) && tinit(obj[1], &bc) && tinit(obj[2], &cube) && tinit(obj[3], &buf) && tinit(obj[4], &big) && tinit(obj[5], &e));
    vkn_heap_stats s; vkn_heap_stats_get(&s);
    CHECK(s.imgs_live == 5);               // the buffer texture has none
    CHECK(s.lazy_live == 2);               // bc (RGBA8 now) and big: 2 MB each in the mock, over the 1 MB cap
    // heap + registration
    static uint8_t tp[64], sp[64];
    CHECK(tpinit(tp, NULL, 100));
    treg(tp, 0, obj[0], NULL); treg(tp, 1, obj[1], NULL); treg(tp, 2, obj[2], NULL); treg(tp, 4, obj[4], NULL);   // 4: lazy -> placeholder
    treg(tp, 1, obj[1], NULL);                                         // the same texture again
    treg(tp, 1, obj[5], NULL);                                         // number 1 reused while #12 lives
    tfini(obj[0]);
    CHECK(etr_vkn_fault_stat("fin_cleared") == 1);                     // [С4/1 fast28] FAULTCHECK bit 1: #11 left heap entry 0 (the placeholder there)
    treg(tp, 0, obj[2], NULL);                                         // number 0 reused after #11 was finalized
    treg(tp, 150, obj[5], NULL);                                       // beyond the heap
    CHECK(g_treg == 8);
    vkn_heap_stats_get(&s); CHECK(s.imgs_live == 4); CHECK(s.views_live >= 3);
    // engine functions: an upload that signals, one that does not (two callers), the stream job, the create path
    etr_vkn_tex_set_original(ETR_TEXH_UPLOAD, orig_signal); etr_vkn_tex_set_original(ETR_TEXH_UPLOAD2, orig_nothing); etr_vkn_tex_set_original(ETR_TEXH_STREAM, orig_stream);
    etr_vkn_tex_set_test_ra(0x1111);
    const etr_r2 r = etr_vkn_tex_hook(ETR_TEXH_UPLOAD)((uint64_t)(uintptr_t)obj[1], 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0);
    CHECK(r.x0 == (uint64_t)(uintptr_t)obj[1] + 5 && r.x1 == 7);       // x0/x1 and the stack argument passed through
    etr_vkn_tex_set_test_ra(0x2222); etr_vkn_tex_hook(ETR_TEXH_UPLOAD2)(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0); etr_vkn_tex_hook(ETR_TEXH_UPLOAD2)(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    static pool_t pl; pl.mem = g_store; pl.size = sizeof g_store;
    etr_vkn_tex_set_test_ra(0x3333); etr_vkn_tex_hook(ETR_TEXH_STREAM)((uint64_t)(uintptr_t)&pl, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
    wtex(obj[2]); CHECK(g_wtex == 1);
    // MapVirtual: into texture e's level 2 and into nothing
    typedef struct { void *phys; int64_t poff, voff; uint64_t size; int32_t sc, pad; } freq;
    nvn_texdesc ed = e.d; const uint64_t l2 = nvn_tex_level_offset(&ed, 2);
    freq rq[2] = {{NULL, 0, (int64_t)(0x100000 + l2), 0x1000, 0, 0}, {NULL, 0, 0x700000, 0x1000, 0, 0}};
    CHECK(mapv(&pl, 2, rq));
    // TEXSIG: covered at once (FlushMappedRange over cube just before), covered later (bc: signal after), uncovered (a), no texture
    etr_vkn_texsig_tick();   // (the range signals so far)
    usleep(50000);                                           // every earlier signal is stale now
    frange(&pl, 0x20000, 0x100); etr_vkn_texsig_tick();
    write_fault(g_store + 0x20000, 0x1000, 0x4444);          // cube: its signal is there
    write_fault(g_store + 0x10000, 0x1000, 0x5555);          // bc: signalled below
    write_fault(g_store + 0x40000, 0x1000, 0x6666);          // big: never signalled -> uncovered, writer main+0x6666
    write_fault(g_store + 0x700000, 0x1000, 0);              // in no texture
    etr_vkn_texsig_tick();
    ftex(obj[1]);                                            // bc's signal after the write
    usleep(80000); etr_vkn_texsig_tick();
    g_ev_lose = 1; etr_vkn_texsig_tick();
    // samplers
    samp_builder_t sb; memset(&sb, 0, sizeof sb); sb.p.minf = 5; sb.p.magf = 1; sb.p.ws = sb.p.wt = sb.p.wr = 1; sb.p.lod_max = 13; sb.p.aniso = 8;
    static uint8_t so[3][64];
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[0], &sb) && ((uint8_t (*)(void *, const void *))i_sinit)(so[1], &sb));
    sb.p.ws = 3; sb.p.border[3] = 1; sb.p.border[0] = 0.3f; sb.p.ws = 5; CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[2], &sb));
    CHECK(((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_spinit)(sp, NULL, 0, 16));
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 3, so[0]); ((void (*)(const void *, int, const void *))i_sreg)(sp, 4, so[2]); ((void (*)(const void *, int, const void *))i_sreg)(sp, 40, so[1]);
    // a program: one stage with a bundle on disk, one without
    static uint8_t c1[0x880], c2[0x880]; memset(c1, 0x11, sizeof c1); memset(c2, 0x22, sizeof c2);
    char key[17]; xbg_shader_control_key(c1, key);
    char path[400]; snprintf(path, sizeof path, "%s/%s.xgs", g_dir, key);
    { FILE *f = fopen(path, "wb"); uint32_t h[8] = {0x31534758, 1, 4, 1, 0, 0, 24, 0}, bind[8] = {0}, spv[6] = {0x07230203u, 0x10000, 0, 8, 0, 0};
      fwrite(h, 4, 8, f); fwrite(bind, 4, 8, f); fwrite(spv, 4, 6, f); fclose(f); }
    NVNshaderData sd[2] = {{0, c1}, {0, c2}};
    CHECK(((uint8_t (*)(void *, int, const NVNshaderData *))i_pset)(NULL, 2, sd));
    CHECK(((uint8_t (*)(void *, int, const NVNshaderData *))i_pset)(NULL, 2, sd));   // the same keys: queued once
    etr_vkn_create_drain();
    vkn_heap_stats_get(&s); CHECK(s.modules_live == 0);   // [1.3 27.11] DM_VK_NATIVE_SPV_KEEP=0 (default): the key's facts only, no module here
    // GPU waits
    etr_vkn_tex_set_test_ra(0x7777); ((int (*)(const void *, uint64_t))i_swait)(NULL, 0); ((int (*)(const void *, uint64_t))i_swait)(NULL, 0);
    CHECK(g_sw == 2);
    etr_vkn_tex_census(); etr_vkn_create_census();
    // many textures, every other one finalized (the dense span list's swap-remove): the address index still finds the right ones
    static uint8_t many[200][0x80] __attribute__((aligned(16)));
    for (int i = 0; i < 200; i++) { tex_t m = texd(1, 0x25, 8, 8, 1, 1, g_store + 0x200000 + (uint64_t)i * 0x1000, 0x1000, 100 + (uint64_t)i); CHECK(tinit(many[i], &m)); }
    for (int i = 0; i < 200; i += 2) tfini(many[i]);
    write_fault(g_store + 0x200000 + 0x1000 * 151, 0x1000, 0x8888);   // #251 lives: uncovered, writer main+0x8888
    write_fault(g_store + 0x200000 + 0x1000 * 150, 0x1000, 0);        // #250 finalized: no texture
    etr_vkn_texsig_tick(); usleep(80000); etr_vkn_texsig_tick();
    etr_vkn_tex_census();
    for (int i = 1; i < 200; i += 2) tfini(many[i]);
    // finalize everything: images go
    for (int k = 1; k < 6; k++) tfini(obj[k]);
    vkn_heap_set_grace_ms(0); vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK(s.imgs_live == 0 && s.imgs_pending == 0 && s.bound_bytes == 0);
    remove(path); rmdir(g_dir);
    CHECK(mk_errors == 0);
}
static void run_off(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEX", "0", 1); fake_main(1); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    for (int k = 0; k < 5; k++) CHECK(!memcmp(B + k_at[k], k_words[k], 16));
    CHECK(i_tinit == (void *)hle_tinit && i_treg == (void *)hle_treg && i_swait == (void *)hle_swait && i_ftex == red_stub);
}
static void run_build(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); unsetenv("DM_VK_NATIVE_TEX"); fake_main(0); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    for (int k = 0; k < 5; k++) if (k != 3) CHECK(!memcmp(B + k_at[k], k_words[k], 16));
    CHECK(i_tinit == (void *)hle_tinit && etr_vkn_tex_level() == 0);
}
static void run_zero(void) {
    unsetenv("DM_VK_NATIVE"); fake_main(1); etr_vkn_boot(); etr_vkn_after_load();
    for (int k = 0; k < 5; k++) CHECK(!memcmp(B + k_at[k], k_words[k], 16));
    CHECK(nvn_dirty_fault_tap == NULL && etr_vkn_tex_level() == 0);
}

// [С4/1 fast30] DM_VK_NATIVE_ALIAS=1: two NVN textures of one description over the same storage -> ONE image (the lobby ghost's cure),
// the first finalized: the image stays for the second; another shape over the same start: its own image; the census line
static void run_alias(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1); setenv("DM_VK_NATIVE_ALIAS", "1", 1);
    unsetenv("DM_VK_NATIVE_TEX"); unsetenv("DM_VK_NATIVE_TEXSIG");
    fake_main(1); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    static uint8_t ao[3][0x80] __attribute__((aligned(16)));
    tex_t a = texd(1, 0x3f, 64, 64, 1, 1, g_store + 0x300000, 0x10000, 501), b = texd(1, 0x3f, 64, 64, 1, 1, g_store + 0x300000, 0x10000, 502),
          c = texd(1, 0x3f, 32, 32, 1, 1, g_store + 0x300000, 0x10000, 503);
    a.d.flags = b.d.flags = c.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    CHECK(tinit(ao[0], &a) && tinit(ao[1], &b) && tinit(ao[2], &c));
    vkn_heap_stats s; vkn_heap_stats_get(&s); CHECK(s.imgs_live == 2);
    CHECK(etr_vkn_tex_img(ao[0]) && etr_vkn_tex_img(ao[0]) == etr_vkn_tex_img(ao[1]) && etr_vkn_tex_img(ao[2]) != etr_vkn_tex_img(ao[0]));
    VkFormat f = VK_FORMAT_R8_UNORM; CHECK(etr_vkn_tex_img_fmt(ao[1], &f) == etr_vkn_tex_img(ao[0]) && f == VK_FORMAT_UNDEFINED);
    etr_vkn_tex_census();
    tfini(ao[0]); vkn_heap_set_grace_ms(0); vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK(s.imgs_live == 2); CHECK(etr_vkn_tex_img(ao[1]) != NULL);
    tfini(ao[1]); tfini(ao[2]); vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK(s.imgs_live == 0 && s.imgs_pending == 0);
    CHECK(mk_errors == 0);
}
// [3.1 29.11] DM_VK_NATIVE_RTALIAS through nvnTextureInitialize / Finalize: a resolution row of targets over one storage start shares ONE
// memory (each image at offset 0 of its group), the census lines count the group once; finalized: the group goes with the last image.
static void run_rtalias(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1); setenv("DM_VK_NATIVE_ALIAS", "1", 1);
    setenv("DM_VK_NATIVE_RTALIAS", "1", 1); setenv("DM_VK_NATIVE_RTALIAS_TYPES", "0x200", 1); setenv("DM_VK_NATIVE_TEXMEM", "1", 1);   // (no pools here: the unknown pool type)
    unsetenv("DM_VK_NATIVE_TEX"); unsetenv("DM_VK_NATIVE_TEXSIG");
    fake_main(1); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    static uint8_t ro[3][0x80] __attribute__((aligned(16)));
    tex_t a = texd(1, 0x3f, 64, 64, 1, 1, g_store + 0x300000, 0x20000, 701), b = texd(1, 0x3f, 60, 60, 1, 1, g_store + 0x300000, 0x20000, 702),
          c = texd(1, 0x3f, 56, 56, 1, 1, g_store + 0x300000, 0x20000, 703);
    a.d.flags = b.d.flags = c.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    vkn_heap_stats s0, s; vkn_heap_stats_get(&s0);
    CHECK(tinit(ro[0], &a) && tinit(ro[1], &b) && tinit(ro[2], &c));
    vkn_img *ia = etr_vkn_tex_img(ro[0]), *ib = etr_vkn_tex_img(ro[1]), *ic = etr_vkn_tex_img(ro[2]);
    CHECK(ia && ib && ic && ia != ib && ib != ic && ia->grp && ia->grp == ib->grp && ib->grp == ic->grp && ia->mem == ic->mem && ia->mem_off == ic->mem_off);
    vkn_heap_stats_get(&s); CHECK(s.imgs_live - s0.imgs_live == 3); CHECK(s.grp_live == 1); CHECK(s.bound_bytes - s0.bound_bytes == ia->need);
    etr_vkn_tex_census();
    tfini(ro[0]); tfini(ro[1]); tfini(ro[2]); vkn_heap_set_grace_ms(0); vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK(s.imgs_live == 0 && s.grp_live == 0 && s.grp_bytes == 0);
    unsetenv("DM_VK_NATIVE_RTALIAS"); unsetenv("DM_VK_NATIVE_RTALIAS_TYPES"); unsetenv("DM_VK_NATIVE_TEXMEM");
    CHECK(mk_errors == 0);
}
// [4.3 29.11] the STORAGE usage of the reduction-chain targets (hle_etr_vkn_post.c, stubbed here: its size rule R11G11B10F <= 960x540 and its
// group rule) against the RTALIAS groups: the 896x504 step of a 1280x720 row stays without STORAGE (its first row has none: one usage per
// group, the group holds), a small row has it in every step, a lone 896x504 target has it by its size.
static int g_post_stub;
int etr_vkn_post_want_storage(uint32_t f, uint32_t w, uint32_t h, uint32_t samples, int plain_2d, int group) {
    if (!g_post_stub || f != VK_FORMAT_B10G11R11_UFLOAT_PACK32 || samples > 1 || !plain_2d || w > 960 || h > 540) return 0;
    return group != 0;
}
static void run_rtalias_post(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1); setenv("DM_VK_NATIVE_ALIAS", "1", 1);
    setenv("DM_VK_NATIVE_RTALIAS", "1", 1); setenv("DM_VK_NATIVE_RTALIAS_TYPES", "0x200", 1);
    unsetenv("DM_VK_NATIVE_TEX"); unsetenv("DM_VK_NATIVE_TEXSIG");
    g_post_stub = 1;
    fake_main(1); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    static uint8_t ro[5][0x80] __attribute__((aligned(16)));
    static uint8_t st[64 << 20] __attribute__((aligned(4096)));   // (the mock's images need 32 bytes a texel: the three storages far apart; never touched)
    tex_t a = texd(1, 0x3f, 1280, 720, 1, 1, st, 0x390000, 711), b = texd(1, 0x3f, 896, 504, 1, 1, st, 0x1b9000, 712),
          c = texd(1, 0x3f, 640, 360, 1, 1, st + (32 << 20), 0xe1000, 713), e = texd(1, 0x3f, 632, 356, 1, 1, st + (32 << 20), 0xdc000, 714),
          l = texd(1, 0x3f, 896, 504, 1, 1, st + (44 << 20), 0x1b9000, 715);
    a.d.flags = b.d.flags = c.d.flags = e.d.flags = l.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    CHECK(tinit(ro[0], &a) && tinit(ro[1], &b) && tinit(ro[2], &c) && tinit(ro[3], &e) && tinit(ro[4], &l));
    vkn_img *ia = etr_vkn_tex_img(ro[0]), *ib = etr_vkn_tex_img(ro[1]), *ic = etr_vkn_tex_img(ro[2]), *ie = etr_vkn_tex_img(ro[3]), *il = etr_vkn_tex_img(ro[4]);
    CHECK(ia && ib && ic && ie && il);
    if (ia && ib && ic && ie && il) {
        CHECK(!(ia->d.usage & VK_IMAGE_USAGE_STORAGE_BIT)); CHECK(!(ib->d.usage & VK_IMAGE_USAGE_STORAGE_BIT));   // the big row: none in any step
        CHECK(ia->grp && ia->grp == ib->grp);                                                                   // ... and one group
        CHECK((ic->d.usage & VK_IMAGE_USAGE_STORAGE_BIT) && (ie->d.usage & VK_IMAGE_USAGE_STORAGE_BIT));         // the small row: in every step
        CHECK(ic->grp && ic->grp == ie->grp && ic->grp != ia->grp);
        CHECK(il->d.usage & VK_IMAGE_USAGE_STORAGE_BIT);                                                         // alone: by its size
    }
    etr_vkn_tex_census();
    for (int k = 0; k < 5; k++) tfini(ro[k]);
    vkn_heap_set_grace_ms(0); vkn_heap_collect(1);
    g_post_stub = 0; unsetenv("DM_VK_NATIVE_RTALIAS"); unsetenv("DM_VK_NATIVE_RTALIAS_TYPES");
    CHECK(mk_errors == 0);
}
// [bufwr 28.11] DM_VK_NATIVE_BUFWRITE: ClearBuffer / CopyBufferToBuffer over texture storage. A whole-cover ClearBuffer of 0 clears the image
// (a GPU-written target) in the same command buffer (the mock validator: legal, layouts back to rest); a partial cover, a value, a copy:
// named and counted only; BUFWRITE=0: counted only; a range over no texture: nothing.
static void run_bufwr(void) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1);
    unsetenv("DM_VK_NATIVE_TEX"); unsetenv("DM_VK_NATIVE_TEXSIG");
    fake_main(1); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    static uint8_t bo[2][0x80] __attribute__((aligned(16)));
    tex_t a = texd(1, 0x3f, 64, 64, 1, 1, g_store + 0x300000, 0x10000, 601), b = texd(1, 0x25, 64, 64, 1, 1, g_store + 0x320000, 0x10000, 602);
    a.d.flags = b.d.flags = NVN_TEXTURE_FLAGS_COMPRESSIBLE;
    CHECK(tinit(bo[0], &a) && tinit(bo[1], &b));
    vkn_img *ia = etr_vkn_tex_img(bo[0]); CHECK(ia != NULL);
    if (ia) __atomic_store_n(&ia->gpu_written, 1, __ATOMIC_RELAXED);   // (a target of earlier frames: in its resting layout already)
    vkn_img *ib = etr_vkn_tex_img(bo[1]); if (ia) __atomic_store_n(&ia->rp_state, 2, __ATOMIC_RELAXED); if (ib) __atomic_store_n(&ib->rp_state, 2, __ATOMIC_RELAXED);
    const uint64_t base = (uint64_t)(uintptr_t)g_store;
    VkCommandBuffer cb = vkn_once_begin(); CHECK(cb != VK_NULL_HANDLE);
    CHECK_EQ(etr_vkn_tex_bufwrite(cb, 11, base + 0x300000, 0x10000, 0, 0), 1);          // whole, 0: cleared
    CHECK_EQ(etr_vkn_tex_bufwrite(cb, 11, base + 0x2ff000, 0x40000, 0, 0), 2);          // both, whole: both cleared
    CHECK_EQ(etr_vkn_tex_bufwrite(cb, 11, base + 0x300100, 0x100, 0, 0), 0);            // partial: counted
    CHECK_EQ(etr_vkn_tex_bufwrite(cb, 11, base + 0x300000, 0x10000, 0, 7), 0);          // a value: counted
    CHECK_EQ(etr_vkn_tex_bufwrite(VK_NULL_HANDLE, 11, base + 0x300000, 0x10000, 1, 0), 0);   // a copy: counted
    CHECK_EQ(etr_vkn_tex_bufwrite(cb, 11, base + 0x100, 0x100, 0, 0), 0);               // no texture
    etr_vkn_tex_bufwrite_set(0);
    CHECK_EQ(etr_vkn_tex_bufwrite(cb, 11, base + 0x300000, 0x10000, 0, 0), 0);          // off: counted only
    etr_vkn_tex_bufwrite_set(1);
    CHECK_EQ(vkn_once_end(cb), 0);
    uint64_t st[8]; etr_vkn_tex_bufwrite_stats(st);
    CHECK_EQ(st[0], 7); CHECK_EQ(st[1], 7);   // calls, images over the ranges
    CHECK_EQ(st[2], 4); CHECK_EQ(st[3], 1); CHECK_EQ(st[4], 1); CHECK_EQ(st[5], 1); CHECK_EQ(st[6], 1);   // clear0 / value / copy / partial / not GPU-written (b)
    etr_vkn_tex_census();
    tfini(bo[0]); tfini(bo[1]);
    CHECK(mk_errors == 0); CHECK(mk_val_errors == 0);
}
// [ghostfix] Fix B (DM_VK_NATIVE_COMPARE_BY_USE=1 vs 0) + Fix C (DM_VK_NATIVE_SAMP_FIX=1 vs 0):
// compare_by_use splits cmp_mode==1 into plain (bindless heap + plain bindings, stripped counted) + cmp (Dref only);
// samp_fix clamps non-mip/mip minLod/maxLod and attaches VkSamplerReductionModeCreateInfo when dm_vk_sampler_minmax > 0.
static void run_samp_ghostfix_mode(int on) {
    setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_POOL", "0", 1); setenv("DM_VK_NATIVE_TEXMEM_MB", "64", 1);
    setenv("DM_VK_NATIVE_COMPARE_BY_USE", on ? "1" : "0", 1);
    setenv("DM_VK_NATIVE_SAMP_FIX", on ? "1" : "0", 1);
    unsetenv("DM_VK_NATIVE_TEX"); unsetenv("DM_VK_NATIVE_TEXSIG");
    dm_vk_sampler_minmax = 0;
    fake_main(1); etr_vkn_boot(); etr_vkn_after_load(); resolve_all();
    CHECK_EQ(etr_vkn_create_cmp_by_use(), on);
    CHECK_EQ(etr_vkn_create_samp_fix(), on);
    static uint8_t sp[64], so[6][64];
    CHECK(((uint8_t (*)(void *, const void *, ptrdiff_t, int))i_spinit)(sp, NULL, 0, 16));
    // 1. Compare sampler (cmp_mode=1, cmp_func=4 LEQUAL)
    samp_builder_t sb; memset(&sb, 0, sizeof sb);
    sb.p.minf = 1; sb.p.magf = 1; sb.p.ws = sb.p.wt = sb.p.wr = 7;
    sb.p.lod_min = -1000.0f; sb.p.lod_max = 1000.0f; sb.p.aniso = 1.0f;
    sb.p.cmp_mode = 1; sb.p.cmp_func = 4;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[0], &sb));
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 5, so[0]);
    VkSampler s_plain = etr_vkn_samp_id_use(5, 0);
    VkSampler s_dref = etr_vkn_samp_id_use(5, 1);
    CHECK(s_plain != VK_NULL_HANDLE && s_dref != VK_NULL_HANDLE);
    mk_obj *op = mk_obj_of((uint64_t)(uintptr_t)s_plain), *od = mk_obj_of((uint64_t)(uintptr_t)s_dref);
    CHECK(op && od);
    if (op && od) {
        if (on) {
            CHECK(s_plain != s_dref);
            CHECK_EQ(op->sci.compareEnable, VK_FALSE);
            CHECK_EQ(od->sci.compareEnable, VK_TRUE);
            CHECK_EQ(od->sci.compareOp, VK_COMPARE_OP_LESS_OR_EQUAL);
            CHECK_EQ(etr_vkn_samp_cmp_stripped(), 1);
            // bindless heap entry holds the plain sampler
            uint64_t hobj = 0;
            CHECK_EQ(vkn_heap_entry((const vkn_heap *)etr_vkn_samp_heap_any(), 5, &hobj, NULL), 0);
            CHECK(hobj == (uint64_t)(uintptr_t)s_plain);
            // non-mip LOD clamp: 0 .. 0.25 (not -1000 .. -999.75)
            CHECK(op->sci.minLod == 0.0f && op->sci.maxLod == 0.25f);
            CHECK(od->sci.minLod == 0.0f && od->sci.maxLod == 0.25f);
        } else {
            CHECK(s_plain == s_dref);
            CHECK_EQ(op->sci.compareEnable, VK_TRUE);
            CHECK_EQ(etr_vkn_samp_cmp_stripped(), 0);
            CHECK(op->sci.minLod == -1000.0f && op->sci.maxLod == -999.75f);
        }
    }
    // 2. Mip sampler with negative lod_min
    memset(&sb, 0, sizeof sb); sb.p.minf = 5; sb.p.magf = 1; sb.p.ws = sb.p.wt = sb.p.wr = 1;
    sb.p.lod_min = -1000.0f; sb.p.lod_max = 12.0f; sb.p.aniso = 1.0f;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[1], &sb));
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 6, so[1]);
    { mk_obj *om = mk_obj_of((uint64_t)(uintptr_t)etr_vkn_samp_id(6));
      CHECK(om != NULL);
      if (om) { CHECK(om->sci.minLod == (on ? 0.0f : -1000.0f) && om->sci.maxLod == 12.0f); } }
    // 3. Slot overwrite: replacing compare sampler at id 5 with non-compare clears cmp
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 5, so[1]);
    if (on) {   // a Dref sample through the plain sampler now at id 5: compare forced on, NVN func 0 -> LEQUAL (xbg_game.cpp compare_for_use)
        const VkSampler f = etr_vkn_samp_id_use(5, 1); mk_obj *of = mk_obj_of((uint64_t)(uintptr_t)f);
        CHECK(f && f != etr_vkn_samp_id(6) && of && of->sci.compareEnable == VK_TRUE && of->sci.compareOp == VK_COMPARE_OP_LESS_OR_EQUAL);
        CHECK(of && of->sci.minLod == 0.0f && of->sci.maxLod == 12.0f);
        CHECK(etr_vkn_samp_id_use(5, 1) == f); CHECK_EQ(etr_vkn_samp_cmp_forced(), 1);   // (counted once per id)
    } else { CHECK(etr_vkn_samp_id_use(5, 1) == etr_vkn_samp_id(6)); CHECK_EQ(etr_vkn_samp_cmp_forced(), 0); }
    CHECK(etr_vkn_samp_id_use(5, 0) == etr_vkn_samp_id(6));
    // 4. Min/max reduction: gated on dm_vk_sampler_minmax (0 = fallback average, no crash; 1 = MIN/MAX when SAMP_FIX=1)
    memset(&sb, 0, sizeof sb); sb.p.minf = 3; sb.p.magf = 1; sb.p.ws = sb.p.wt = sb.p.wr = 7; sb.p.lod_max = 8.0f; sb.p.aniso = 1.0f; sb.p.reduction = 1;
    dm_vk_sampler_minmax = 0;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[2], &sb));
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 7, so[2]);
    { mk_obj *or0 = mk_obj_of((uint64_t)(uintptr_t)etr_vkn_samp_id(7));
      CHECK(or0 && or0->sred == VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE); }
    dm_vk_sampler_minmax = 1;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[3], &sb));   // MIN
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 8, so[3]);
    sb.p.reduction = 2;
    CHECK(((uint8_t (*)(void *, const void *))i_sinit)(so[4], &sb));   // MAX
    ((void (*)(const void *, int, const void *))i_sreg)(sp, 9, so[4]);
    { mk_obj *omin = mk_obj_of((uint64_t)(uintptr_t)etr_vkn_samp_id(8)), *omax = mk_obj_of((uint64_t)(uintptr_t)etr_vkn_samp_id(9));
      CHECK(omin && omax);
      if (omin && omax) {
          CHECK_EQ(omin->sred, on ? VK_SAMPLER_REDUCTION_MODE_MIN : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE);
          CHECK_EQ(omax->sred, on ? VK_SAMPLER_REDUCTION_MODE_MAX : VK_SAMPLER_REDUCTION_MODE_WEIGHTED_AVERAGE);
      } }
    etr_vkn_create_census();
    vkn_heap_shutdown();
    CHECK_EQ(mk_live(MK_SAMPLER), 0);
    CHECK(mk_errors == 0);
}
static void run_samp_ghostfix(void) { run_samp_ghostfix_mode(1); }
static void run_samp_ghostfix0(void) { run_samp_ghostfix_mode(0); }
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
    if (r) printf("---- %s exited %d; its log:\n%s\n----\n", name, r, buf);
    return r;
}
#define HAS(s) do { const int h_ = strstr(out, s) != NULL; CHECK(h_); if (!h_) printf("  missing: %s\n", s); } while (0)
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 20];
    CHECK(run(run_on, "run_on", out, sizeof out) == 0);
    HAS("[vkn] textures: DM_VK_NATIVE_TEX=1 DM_VK_NATIVE_TEXSIG=2: hooks TexCreate TexUpload TexUpload2 StreamUpload TexFlushOnly (main+0x3338088/0x3337064/0x33373a8/0x33a7490/0x33c9ba4), image memory cap 1 MB");
    HAS("route B's alongside wrapper installed (1; no HLE function: the red stub is not called)");
    HAS("[vkn] textures: live 5 (made 6, finalized 1, ");
    HAS("[vkn] tex mem: textures 5, images "); HAS("[vkn] tex mem by format (MB, images): "); HAS("[vkn] tex mem by size of one image (MB, images): <=64K "); HAS("[vkn] tex mem top ");   // [0.7]
    CHECK(count(out, "[vkn] tex mem: textures ") == 1);
    HAS("none: buffer textures 1, format unknown / unsupported 0, refused 0; substitutes BC 1 ASTC 0");
    HAS("lazy 2 = 4.0 MB: over the cap 2");
    HAS("registrations 8: new number 5, same texture again 1, REUSED after finalize 1 / while the old one lived 1; entry = placeholder: lazy image 3, no view 0, unknown texture 0; out of the heap 1");
    HAS("texture #16 replaces #12 (the old one still alive)");
    HAS("texture #13 replaces #11 (the old one finalized)");
    HAS("WriteTexels 1 (outside 1 | no texture 0); FlushTexels 2 (TexUpload 1 outside 1 | no texture 0); FlushMappedRange 2 (StreamUpload 1 outside 1 | no texture 1)");
    HAS("EventSignal 1 (StreamUpload 1 | no texture 0)");
    HAS("into texture storage 1 (starting in level 0 0, 1 0, 2 1, 3+ 0), into no texture 1");
    HAS("TexUpload 1 (no signal 0); TexUpload2 2 (no signal 2: main+0x2222 2/2); StreamUpload 1 (no signal 0)");
    HAS("texsig: page-watch events 4 (lost 1), in texture storage 3 (virtual-pool textures 0), in no texture 1; textures written 3: writes covered by a signal already there 1 / arriving later 1, UNCOVERED 1 (1 textures; not judged, list full 0); by site: main+0x6666");
    HAS(RED "[vkn] texsig: UNCOVERED write: texture #15 (format 0x25, 256x256x1, 1 levels, 256.0 KB");
    HAS("writer pc main+0x6666");
    HAS("[vkn] samplers: made 3 (Vulkan samplers 5, refused 0; mirror-clamp substituted 0, non-standard border 1, min/max reduction 0 (ignored 0), anisotropic 3, compare-by-use stripped 0, forced 0); sampler heap");   // [ghostfix] + the compare variants (2 plain samplers share one)
    HAS("sampler heap 16 entries, highest number 41, registrations 3 (unknown object 0, out of the heap 1");
    HAS("shader keys 2 (queue lost 0): modules 0 (live 0"); HAS("key only (SPV_KEEP=0) 1, read only (cap) 0");   // [1.3 27.11]
    HAS("missing bundle 1, bad bundle 0");
    HAS("[vkn] GPU waits (nvnSyncWait) by call site: main+0x7777 2 calls");
    HAS("page-watch events 6 (lost 1), in texture storage 4 (virtual-pool textures 0), in no texture 2; textures written 4");
    HAS(RED "[vkn] texsig: UNCOVERED write: texture #251 (format 0x25, 8x8x1"); HAS("main+0x6666 (lr -) 1, main+0x8888 (lr -) 1");
    CHECK(count(out, RED) == 6);   // 2 uncovered writes, 2 summary lines (red while uncovered writes exist), FlushTexels unimplemented, nvnPrivate0 (fake main)
    HAS(RED "[vkn] NVN entry 6/180 nvnTextureFlushTexels"); HAS(RED "[vkn] nvnPrivate0: main+0x65cc050 holds no relocation");
    CHECK(run(run_off, "run_off", out, sizeof out) == 0); HAS("DM_VK_NATIVE_TEX=0: route B textures off");
    CHECK(run(run_build, "run_build", out, sizeof out) == 0); HAS("(StreamUpload) = d105c3ff a9117bfd d503201f a9126ffc: not the expected build, nothing patched, textures off");
    CHECK(run(run_zero, "run_zero", out, sizeof out) == 0); CHECK(strstr(out, "[vkn]") == NULL);
    CHECK(run(run_alias, "run_alias", out, sizeof out) == 0);   // [С4/1 fast30]
    HAS("[vkn] alias [С4/1 fast30]: DM_VK_NATIVE_ALIAS=1 (on;");
    HAS("[vkn] alias [С4/1 fast30] (DM_VK_NATIVE_ALIAS=1): creations over live storage 2 of 3 (overlapping pairs 3); by best class, target-target / target-sampled / sampled-sampled: same start + same description 1/0/0, same start + flags only 0/0/0, same start + format of the same size class 0/0/0, same start + other shape 1/0/0");
    HAS("ONE image shared: 1 (same description 1, flags only 0, other format 0; live now 1 textures");
    CHECK(run(run_rtalias, "run_rtalias", out, sizeof out) == 0);   // [3.1 29.11]
    HAS("[vkn] rtalias [3.1] (DM_VK_NATIVE_RTALIAS=1, depth 0): images on shared target memory 3 "); HAS("in 1 groups = "); HAS("placed 3 (groups made 1, joined 2), own memory 0 (none)");
    HAS("[3.1] on shared target memory 3 in 1 groups ");
    CHECK(run(run_rtalias_post, "run_rtalias_post", out, sizeof out) == 0);   // [4.3 29.11]
    HAS("placed 5 (groups made 3, joined 2), own memory 0 (none)");
    CHECK(run(run_bufwr, "run_bufwr", out, sizeof out) == 0);   // [bufwr 28.11]
    HAS("[vkn] tex index/10s [Р8]: address index rebuilt "); HAS("DM_VK_NATIVE_TEXIX=1 (radix sort)");   // [Р8 2.12]
    HAS("[vkn] tex bufwrite [28.11]: ctx 11 ClearBuffer of"); HAS("whole + ClearBuffer 0 4 (cleared to zero), whole + ClearBuffer of a value 1, whole + copy 1, partial 1; of them filled from the storage (not GPU-written) 1");
    CHECK(run(run_samp_ghostfix, "run_samp_ghostfix", out, sizeof out) == 0);   // [ghostfix]
    HAS("DM_VK_NATIVE_COMPARE_BY_USE=1, DM_VK_NATIVE_SAMP_FIX=1"); HAS("min/max reduction 2 (ignored 1)"); HAS("compare-by-use stripped 1, forced 1)");
    CHECK(run(run_samp_ghostfix0, "run_samp_ghostfix0", out, sizeof out) == 0);   // [ghostfix] legacy
    HAS("DM_VK_NATIVE_COMPARE_BY_USE=0, DM_VK_NATIVE_SAMP_FIX=0"); HAS("min/max reduction 0 (ignored 3)"); HAS("compare-by-use stripped 0, forced 0)");
    if (g_fails) { printf("etr_vkn_tex_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_tex_test: %d checks passed\n", g_checks);
    return 0;
}
