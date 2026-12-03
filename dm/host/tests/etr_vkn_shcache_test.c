// [ETERNAL route B] Host test of package 4.6, the shadow cache (dm/host/hle_etr_vkn_shcache.c alone): XXH64 against its known values;
// held draws and the decision through a journalling recorder (the draw path's emitter and the recorder's lazy begin are stubbed here):
// a page kept when its draws are the same as last frame, drawn when one changed / is new / is unchecked / overlaps another, a barrier
// keeps the draws held, a clear / a write outside the cache / another context's write (vkn_img.wseq) / our own other page over it
// lose the reference, the GPU-write registry (a range written in the last frames is not checkable; the late check after a decision),
// the byte budget, =2 (everything drawn, would-keep counted), the model of the atlas picture: per texel min / overwrite over the frames
// with and without the cache must be equal. A census thread runs beside the recording thread (TSan). Build + run: etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../hle_etr_vkn_shcache.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

// ---- the neighbours: a recorder whose "GPU" draws into a model atlas (per texel: overwrite or min, by the packet's pipeline)
enum { AW = 64, AH = 64 };
static uint16_t g_atlas_px[AH][AW];
static vkn_img g_atlas;
static int g_target_is_atlas = 1, g_pass_open, g_begins, g_emits, g_ends;
struct vkn_rp_rec { int x; } g_rp;
vkn_rp_rec *etr_vkn_rec_rp(etr_vkn_rec *r) { (void)r; return &g_rp; }
vkn_img *vkn_rp_target0(const vkn_rp_rec *r) { (void)r; return g_target_is_atlas ? &g_atlas : NULL; }
int vkn_rp_is_target(const vkn_rp_rec *r, const vkn_img *im) { (void)r; return im == &g_atlas ? 2 : 0; }
int etr_vkn_rec_inside_pass_rect(etr_vkn_rec *r, const VkRect2D *rect) { (void)r; (void)rect; if (!g_pass_open) { g_pass_open = 1; g_begins++; } return 0; }
void etr_vkn_rec_outside_pass_why(etr_vkn_rec *r, int why) { (void)r; (void)why; g_pass_open = 0; }
void etr_vkn_sort_flush(int ctx) { (void)ctx; }
// [4.1 29.11] the pass plan's atlas hint: set before the emission (the union of the pages drawn), cleared after; an emission outside it = a miss
static VkRect2D g_hint; static int g_hint_on, g_hint_sets, g_hint_miss;
void vkn_rp_area_hint(vkn_rp_rec *r, const VkRect2D *u) { (void)r; g_hint_on = u != NULL; if (u) { g_hint = *u; g_hint_sets++; } }
// a packet: pipe 1 = overwrite with depth `count` over the scissor, pipe 2 = min with depth `count`
static void gpu_draw(const etr_vkn_pkt *p) {
    const VkRect2D s = p->dv.sc;
    for (uint32_t y = (uint32_t)s.offset.y; y < (uint32_t)s.offset.y + s.extent.height && y < AH; y++)
        for (uint32_t x = (uint32_t)s.offset.x; x < (uint32_t)s.offset.x + s.extent.width && x < AW; x++) {
            const uint16_t d = (uint16_t)p->count;
            if ((uintptr_t)p->pipe == 3) { if (y + d < AH) g_atlas_px[y][x] = g_atlas_px[y + d][x]; continue; }   // [Р10 3.12] a page restore: copy from count rows below
            if ((uintptr_t)p->pipe == 1) g_atlas_px[y][x] = d; else if (d < g_atlas_px[y][x]) g_atlas_px[y][x] = d;
        }
}
int etr_vkn_draw_emit(int ctx, VkCommandBuffer cb, const etr_vkn_pkt *p, int first, int first_index) {
    (void)ctx; (void)cb; (void)first; (void)first_index; g_emits++; gpu_draw(p);
    const VkRect2D s = p->dv.sc;   // [4.1] every emitted draw lies inside the hint
    if (!g_hint_on || s.offset.x < g_hint.offset.x || s.offset.y < g_hint.offset.y || s.offset.x + (int64_t)s.extent.width > g_hint.offset.x + (int64_t)g_hint.extent.width ||
        s.offset.y + (int64_t)s.extent.height > g_hint.offset.y + (int64_t)g_hint.extent.height) g_hint_miss++;
    return 0;
}
void etr_vkn_draw_emit_end(int ctx) { (void)ctx; g_ends++; }
// [Р10 2.12] held page clears: the recorder's command buffer, the clear's rectangle (the model scissor), the clear itself (overwrite)
static VkRect2D g_sc = {{0, 0}, {64, 64}}; static int g_clears;
VkCommandBuffer etr_vkn_rec_cb(etr_vkn_rec *r) { (void)r; return (VkCommandBuffer)(uintptr_t)0x2000; }
VkRect2D vkn_rp_clear_area(const vkn_rp_rec *r, int *full) { (void)r; *full = g_sc.offset.x == 0 && g_sc.offset.y == 0 && g_sc.extent.width >= 4096 && g_sc.extent.height >= 2048; return g_sc; }
static void model_clear(const VkRect2D *rc, float depth) {
    for (uint32_t y = (uint32_t)rc->offset.y; y < (uint32_t)rc->offset.y + rc->extent.height && y < AH; y++)
        for (uint32_t x = (uint32_t)rc->offset.x; x < (uint32_t)rc->offset.x + rc->extent.width && x < AW; x++) g_atlas_px[y][x] = (uint16_t)(depth * 1000.0f);
}
void vkn_rp_clear_ds_rect(vkn_rp_rec *r, int depth_on, float depth, int stencil_on, uint32_t stencil, const VkRect2D *rect) {
    (void)r; (void)stencil_on; (void)stencil; if (!depth_on || !rect) return;
    g_clears++; model_clear(rect, depth);
}

// ---- a draw as the draw path hands it over
static uint8_t g_mem[4][256];   // game memory the draws read (index = which block)
typedef struct { int pipe, depth, x, y, w, h, block, bad; } dr;
static void sig_of(const dr *d, etr_vkn_shc_h *h) {
    etr_vkn_shc_h_begin(h);
    etr_vkn_shc_h_u64(h, (uint64_t)d->pipe); etr_vkn_shc_h_u64(h, (uint64_t)d->depth);
    etr_vkn_shc_h_u64(h, (uint64_t)d->x << 32 | (uint32_t)d->y); etr_vkn_shc_h_u64(h, (uint64_t)d->w << 32 | (uint32_t)d->h);
    etr_vkn_shc_h_mem(h, g_mem[d->block], sizeof g_mem[d->block]);
    if (d->bad) etr_vkn_shc_h_bad(h, d->bad);
}
static etr_vkn_rec *const R = (etr_vkn_rec *)(uintptr_t)0x1000;
static const VkCommandBuffer CB = (VkCommandBuffer)(uintptr_t)0x2000;
// one draw of the shadow context: 1 = held, else drawn at once (the draw path would record it: the model draws it)
static int draw(const dr *d) {
    etr_vkn_pkt p; memset(&p, 0, sizeof p);
    p.pipe = (VkPipeline)(uintptr_t)d->pipe; p.count = (uint32_t)d->depth;
    p.dv.sc = (VkRect2D){{d->x, d->y}, {(uint32_t)d->w, (uint32_t)d->h}};
    vkn_img *a = etr_vkn_shc_atlas(ETR_SHC_CTX, R);
    if (!a) { etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_DRAW); gpu_draw(&p); return 0; }
    etr_vkn_shc_h h; sig_of(d, &h);
    if (etr_vkn_shc_hold(ETR_SHC_CTX, R, CB, a, &p, &h, &p.dv.sc)) return 1;
    gpu_draw(&p); return 0;
}
static uint32_t g_slot;
static void frame_begin(void) { etr_vkn_shc_rec_begin(ETR_SHC_CTX, g_slot); g_slot ^= 1; }
static void frame_close(uint64_t f) { etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_CLOSE); g_pass_open = 0; etr_vkn_shc_frame_end(f); }

// the scene of one frame: page A (0,0 32x32): restore (overwrite 900) + caster (min d_a); page B (32,0 32x32): restore + caster (min d_b)
static void scene(int d_a, int d_b, int barrier_between) {
    const dr ra = {1, 900, 0, 0, 32, 32, 0, 0}, rb = {1, 900, 32, 0, 32, 32, 0, 0};
    const dr ca = {2, d_a, 0, 0, 32, 32, 1, 0}, cb = {2, d_b, 32, 0, 32, 32, 2, 0};
    draw(&ra); draw(&rb);
    if (barrier_between) etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_BARRIER);
    draw(&ca); draw(&cb);
}
static uint16_t g_ref_px[AH][AW];
static void reference_scene(int d_a, int d_b) {   // the picture without any cache
    for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) g_ref_px[y][x] = 900;
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) { if (d_a < g_ref_px[y][x]) g_ref_px[y][x] = (uint16_t)d_a; if (d_b < g_ref_px[y][x + 32]) g_ref_px[y][x + 32] = (uint16_t)d_b; }
}
static int same_picture(void) { return !memcmp(g_atlas_px[0], g_ref_px[0], sizeof g_atlas_px[0] * 32); }

static void test_xxh64(void) {
    CHECK(etr_vkn_shc_xxh64("", 0, 0) == 0xEF46DB3751D8E999ull);
    CHECK(etr_vkn_shc_xxh64("a", 1, 0) == 0xD24EC4F1A98C6E5Bull);
    CHECK(etr_vkn_shc_xxh64("abc", 3, 0) == 0x44BC2CF5AD770999ull);
    static const char m[] = "Nobody inspects the spammish repetition";
    CHECK(etr_vkn_shc_xxh64(m, sizeof m - 1, 0) == 0xFBCEA83C8A378BF1ull);
}

static void reset(int mode) {
    etr_vkn_shc_test_reset(mode, 4096);
    memset(&g_atlas, 0, sizeof g_atlas);
    g_atlas.d.format = VK_FORMAT_D16_UNORM; g_atlas.d.w = 4096; g_atlas.d.h = 2048; g_atlas.d.levels = 1; g_atlas.d.layers = 1; g_atlas.d.samples = VK_SAMPLE_COUNT_1_BIT;
    memset(g_atlas_px, 0, sizeof g_atlas_px); memset(g_mem, 0, sizeof g_mem);
    g_target_is_atlas = 1; g_pass_open = 0; g_begins = g_emits = g_ends = 0; g_slot = 0;
}

static void test_keep(void) {
    reset(ETR_SHC_ON);
    uint64_t f = 0;
    // frame 1: no reference, everything drawn
    frame_begin(); scene(100, 200, 0); frame_close(++f);
    reference_scene(100, 200);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 0);
    CHECK_EQ(etr_vkn_shc_stat("held"), 4);
    CHECK_EQ(g_hint_on, 0); CHECK(g_hint_sets >= 1); CHECK_EQ(g_hint_miss, 0);   // [4.1] both pages: 0,0 64x32
    CHECK(g_hint.offset.x == 0 && g_hint.offset.y == 0 && g_hint.extent.width == 64 && g_hint.extent.height == 32);
    // frame 2: the same: both pages kept, nothing recorded, no pass begun
    g_emits = 0; g_begins = 0;
    frame_begin(); scene(100, 200, 0); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 0); CHECK_EQ(g_begins, 0); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 2); CHECK_EQ(etr_vkn_shc_stat("nopass"), 1);
    // frame 3: page B's caster moved: A kept, B drawn (restore + caster), the picture is the reference's
    g_emits = 0; memcpy(g_mem[2], "moved", 5);
    frame_begin(); scene(100, 150, 0); frame_close(++f);
    reference_scene(100, 150);
    CHECK(same_picture()); CHECK_EQ(g_emits, 2); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 3); CHECK_EQ(etr_vkn_shc_stat("diff"), 1);
    CHECK_EQ(g_hint_miss, 0); CHECK(g_hint.offset.x == 32 && g_hint.extent.width == 32 && g_hint.extent.height == 32);   // [4.1] only page B: kept A stays out
    // frame 4: the caster of B moves back far (depth bigger than before): the restore must win - B drawn again
    g_emits = 0; memcpy(g_mem[2], "back!", 5);
    frame_begin(); scene(100, 600, 0); frame_close(++f);
    reference_scene(100, 600);
    CHECK(same_picture()); CHECK_EQ(g_emits, 2);
    // frame 5: the same as 4: both kept; a barrier between the restores and the casters keeps everything held
    g_emits = 0;
    frame_begin(); scene(100, 600, 1); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 0); CHECK(etr_vkn_shc_stat("barrier") >= 1);
    // frame 6: a compute between the restores and the casters: two sequences; this frame both drawn (sequence numbers changed)
    g_emits = 0;
    frame_begin();
    { const dr ra = {1, 900, 0, 0, 32, 32, 0, 0}, rb = {1, 900, 32, 0, 32, 32, 0, 0}; draw(&ra); draw(&rb); }
    etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_OUTSIDE);
    { const dr ca = {2, 100, 0, 0, 32, 32, 1, 0}, cb = {2, 600, 32, 0, 32, 32, 2, 0}; draw(&ca); draw(&cb); }
    frame_close(++f);
    CHECK(same_picture());
    // frame 7: the same split again: sequence 0 (the restores) - our sequence 1 wrote its pages after it: drawn; sequence 1 - kept?
    // no: sequence 0 was drawn this frame over its pages, so sequence 1's reference is lost too. Exact either way: the picture
    g_emits = 0;
    frame_begin();
    { const dr ra = {1, 900, 0, 0, 32, 32, 0, 0}, rb = {1, 900, 32, 0, 32, 32, 0, 0}; draw(&ra); draw(&rb); }
    etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_OUTSIDE);
    { const dr ca = {2, 100, 0, 0, 32, 32, 1, 0}, cb = {2, 600, 32, 0, 32, 32, 2, 0}; draw(&ca); draw(&cb); }
    frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK(etr_vkn_shc_stat("ref_ours") >= 2);
}

static void test_lost(void) {
    reset(ETR_SHC_ON);
    uint64_t f = 0;
    frame_begin(); scene(100, 200, 0); frame_close(++f);
    reference_scene(100, 200);
    // another context wrote the atlas (a pass of its own: the stamp counts it)
    g_atlas.wseq++; for (int x = 0; x < 64; x++) g_atlas_px[5][x] = 7;
    g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK_EQ(etr_vkn_shc_stat("ref_wseq"), 1);
    // a depth clear in the shadow context: dirty, everything drawn next frame
    etr_vkn_shc_clear(ETR_SHC_CTX, R, 1); for (int x = 0; x < 64; x++) g_atlas_px[3][x] = 0;
    g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK(etr_vkn_shc_stat("ref_dirty") >= 1);
    // a draw the cache cannot hold (indirect) into the atlas: drawn at once, dirty
    g_emits = 0; frame_begin(); scene(100, 200, 0);
    etr_vkn_shc_dirty(ETR_SHC_CTX, ETR_SHC_B_INDIRECT); { etr_vkn_pkt p; memset(&p, 0, sizeof p); p.pipe = (VkPipeline)(uintptr_t)2; p.count = 50; p.dv.sc = (VkRect2D){{0, 0}, {8, 8}}; gpu_draw(&p); }
    frame_close(++f);
    CHECK_EQ(g_emits, 0);   // (this frame's held draws were the same as last frame's: kept before the indirect draw)
    reference_scene(100, 200); for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) g_ref_px[y][x] = 50;
    CHECK(same_picture());
    g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f);
    reference_scene(100, 200);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4);   // (the indirect draw's texels: restored by drawing A again)
    // an unchecked draw (heap textures): its page is always drawn; the other page is kept
    g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f);
    CHECK_EQ(g_emits, 0);
    g_emits = 0; frame_begin();
    { const dr ra = {1, 900, 0, 0, 32, 32, 0, ETR_SHC_B_HEAP}, rb = {1, 900, 32, 0, 32, 32, 0, 0}, ca = {2, 100, 0, 0, 32, 32, 1, 0}, cb = {2, 200, 32, 0, 32, 32, 2, 0};
      draw(&ra); draw(&rb); draw(&ca); draw(&cb); }
    frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 2); CHECK(etr_vkn_shc_stat("unchecked") >= 1);
    // overlapping different rectangles: nothing kept
    for (int k = 0; k < 2; k++) {
        g_emits = 0; frame_begin();
        { const dr a = {1, 900, 0, 0, 32, 32, 0, 0}, b = {2, 300, 16, 0, 32, 32, 1, 0}; draw(&a); draw(&b); }
        frame_close(++f);
    }
    CHECK_EQ(g_emits, 2); CHECK(etr_vkn_shc_stat("overlap") >= 1);
    // a target change between draws of the same atlas set: decided at once (no draws of another set are held)
    g_target_is_atlas = 0; etr_vkn_shc_targets(ETR_SHC_CTX, 1, NULL); g_target_is_atlas = 1;
    CHECK_EQ(etr_vkn_shc_held(ETR_SHC_CTX), 0);
}

static void test_registry(void) {
    reset(ETR_SHC_ON);
    uint64_t f = 0;
    // block 1 is written by a compute shader each frame: page A is never checkable, B is kept
    for (int k = 0; k < 3; k++) {
        g_emits = 0; frame_begin();
        etr_vkn_shc_gpu_wrote((uint64_t)(uintptr_t)g_mem[1] + 16, 32);
        scene(100, 200, 0); frame_close(++f);
    }
    CHECK_EQ(g_emits, 2); CHECK(etr_vkn_shc_stat("b_gpuw") >= 3);
    // the writer stops: after the window (3 frames) the page is checkable again, then kept
    for (int k = 0; k < 6; k++) { g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f); }
    CHECK_EQ(g_emits, 0);
    // a late writer: kept this frame, then a write of its block appears in the same frame (another thread): counted, drawn next frame
    g_emits = 0; frame_begin(); scene(100, 200, 0); etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_OUTSIDE);
    CHECK_EQ(g_emits, 0);
    etr_vkn_shc_gpu_wrote((uint64_t)(uintptr_t)g_mem[2], 8);
    frame_close(++f);
    frame_begin(); CHECK_EQ(etr_vkn_shc_stat("late"), 1);
    scene(100, 200, 0); frame_close(++f);
    CHECK(g_emits >= 2);
    // the budget: blocks over it are not checkable
    reset(ETR_SHC_ON); etr_vkn_shc_test_reset(ETR_SHC_ON, 0);
    f = 0;
    for (int k = 0; k < 2; k++) { g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f); }
    CHECK_EQ(g_emits, 4); CHECK(etr_vkn_shc_stat("b_budget") >= 4);
}

// [Р10 2.12] the engine's page order: clear the page (its scissor), restore, casters. The clears are held as items of their pages: a page
// whose clear and draws are the same as last frame is kept (nothing recorded); a moved caster redraws its page with its clear first;
// a whole-atlas clear is not held (written outside the cache: everything drawn next frame); the picture is always the cache-free one.
static void page_clear(int x, float depth) {
    g_sc = (VkRect2D){{x, 0}, {32, 32}};
    if (!etr_vkn_shc_clear_ds(ETR_SHC_CTX, R, 1, depth, 0)) model_clear(&g_sc, depth);
}
static void scene_c(int d_a, int d_b) {
    const dr ra = {1, 900, 0, 0, 32, 32, 0, 0}, rb = {1, 900, 32, 0, 32, 32, 0, 0};
    const dr ca = {2, d_a, 0, 0, 32, 32, 1, 0}, cb = {2, d_b, 32, 0, 32, 32, 2, 0};
    page_clear(0, 1.0f); draw(&ca); draw(&ra);       // (page A: clear, a caster, then the restore overwrites: the clear must come first)
    page_clear(32, 1.0f); draw(&rb); draw(&cb);
}
static void reference_c(int d_a, int d_b) {
    for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) g_ref_px[y][x] = 900;
    for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) if (d_b < g_ref_px[y][x + 32]) g_ref_px[y][x + 32] = (uint16_t)d_b;
    (void)d_a;   // (page A: the restore overwrites its caster)
}
static void test_clear(void) {
    reset(ETR_SHC_ON);
    uint64_t f = 0; g_clears = 0;
    frame_begin(); scene_c(100, 200); frame_close(++f);
    reference_c(100, 200);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK_EQ(g_clears, 2); CHECK_EQ(etr_vkn_shc_stat("clr_held"), 2);
    CHECK_EQ(etr_vkn_shc_stat("dirty"), 0);   // (a held clear is no write outside the cache)
    // the same frame again: both pages kept with their clears
    g_emits = 0; g_clears = 0; g_begins = 0;
    frame_begin(); scene_c(100, 200); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 0); CHECK_EQ(g_clears, 0); CHECK_EQ(g_begins, 0); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 2); CHECK_EQ(etr_vkn_shc_stat("clr_kept"), 2);
    // page B's caster moves: B's clear + draws again (in order), A kept
    g_emits = 0; g_clears = 0; memcpy(g_mem[2], "moved", 5);
    frame_begin(); scene_c(100, 150); frame_close(++f);
    reference_c(100, 150);
    CHECK(same_picture()); CHECK_EQ(g_emits, 2); CHECK_EQ(g_clears, 1);
    // another clear value on A: A drawn again
    g_emits = 0; g_clears = 0;
    frame_begin();
    { const dr ra = {1, 900, 0, 0, 32, 32, 0, 0}, rb = {1, 900, 32, 0, 32, 32, 0, 0}, ca = {2, 100, 0, 0, 32, 32, 1, 0}, cb = {2, 150, 32, 0, 32, 32, 2, 0};
      page_clear(0, 0.5f); draw(&ca); draw(&ra); page_clear(32, 1.0f); draw(&rb); draw(&cb); }
    frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 2); CHECK_EQ(g_clears, 1);
    // a whole-atlas clear: not held, counted as a write outside the cache; next frame everything drawn
    g_sc = (VkRect2D){{0, 0}, {4096, 2048}};
    CHECK_EQ(etr_vkn_shc_clear_ds(ETR_SHC_CTX, R, 1, 0.0f, 0), 0); for (int y = 0; y < AH; y++) for (int x = 0; x < AW; x++) g_atlas_px[y][x] = 0;
    CHECK_EQ(etr_vkn_shc_stat("clr_out"), 1); CHECK(etr_vkn_shc_stat("dirty") >= 1);
    g_emits = 0; g_clears = 0;
    frame_begin(); scene_c(100, 150); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK_EQ(g_clears, 2);
    // a clear with a colour target bound (no atlas): not held
    g_target_is_atlas = 0; g_sc = (VkRect2D){{0, 0}, {32, 32}};
    CHECK_EQ(etr_vkn_shc_clear_ds(ETR_SHC_CTX, R, 1, 1.0f, 0), 0);
    g_target_is_atlas = 1;
    // a stencil clear of a depth-only atlas (no stencil aspect): held like a depth clear; another context: never
    CHECK_EQ(etr_vkn_shc_clear_ds(ETR_SHC_CTX, R, 1, 1.0f, 1), 1); etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_CLOSE);
    CHECK_EQ(etr_vkn_shc_clear_ds(ETR_SHC_CTX + 1, R, 1, 1.0f, 0), 0);
    g_sc = (VkRect2D){{0, 0}, {64, 64}};
}

// ---- [Р10 3.12] the engine's page restores: a copy of the page from the static region (rows 32..63) below it, then the casters
static int draw_copy(int x, int y, int w, int h_, int dy) {
    etr_vkn_pkt p; memset(&p, 0, sizeof p);
    p.pipe = (VkPipeline)(uintptr_t)3; p.count = (uint32_t)dy; p.dv.sc = (VkRect2D){{x, y}, {(uint32_t)w, (uint32_t)h_}};
    vkn_img *a = etr_vkn_shc_atlas(ETR_SHC_CTX, R);
    if (!a) { gpu_draw(&p); return 0; }
    const dr d = {3, dy, x, y, w, h_, 0, 0};
    etr_vkn_shc_h h; sig_of(&d, &h);
    const VkRect2D sr = {{x, y + dy}, {(uint32_t)w, (uint32_t)h_}};
    etr_vkn_shc_h_samples(&h, &sr);
    if (etr_vkn_shc_hold(ETR_SHC_CTX, R, CB, a, &p, &h, &p.dv.sc)) return 1;
    gpu_draw(&p); return 0;
}
static void static_fill(int base) { for (int y = 32; y < 64; y++) for (int x = 0; x < AW; x++) g_atlas_px[y][x] = (uint16_t)(base + x + y); }
static void scene_s(int d_a, int d_b, int barrier_after_copies) {
    const dr ca = {2, d_a, 0, 0, 32, 32, 1, 0}, cb = {2, d_b, 32, 0, 32, 32, 2, 0};
    draw_copy(0, 0, 32, 32, 32); draw_copy(32, 0, 32, 32, 32);
    if (barrier_after_copies) etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_BARRIER);
    draw(&ca); draw(&cb);
}
static void reference_s(int d_a, int d_b) {
    for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) {
        const uint16_t s = g_atlas_px[y + 32][x], d = (uint16_t)(x < 32 ? d_a : d_b);
        g_ref_px[y][x] = d < s ? d : s;
    }
}
static void test_sample(void) {
    reset(ETR_SHC_ON); static_fill(500);
    uint64_t f = 0;
    frame_begin(); scene_s(600, 700, 0); frame_close(++f);
    reference_s(600, 700);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK_EQ(etr_vkn_shc_stat("samp_held"), 2); CHECK_EQ(etr_vkn_shc_stat("dirty"), 0);
    // the same frame: both pages kept with their restores; a barrier after the copies changes nothing (no held draw writes a source)
    g_emits = 0; g_begins = 0;
    frame_begin(); scene_s(600, 700, 1); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 0); CHECK_EQ(g_begins, 0); CHECK_EQ(etr_vkn_shc_stat("samp_kept"), 2); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 2);
    // page B's caster moves: B drawn (restore + caster, the barrier after the copies made again after the emission), A kept
    g_emits = 0; memcpy(g_mem[2], "moved", 5);
    frame_begin(); scene_s(600, 550, 1); frame_close(++f);
    reference_s(600, 550);
    CHECK(same_picture()); CHECK_EQ(g_emits, 2); CHECK_EQ(etr_vkn_shc_stat("samp_kept"), 3); CHECK(etr_vkn_shc_stat("samp_bar") >= 1);
    // the static region under page A changes by another context (its write counter): everything drawn, the picture follows the source
    for (int y = 32; y < 64; y++) for (int x = 0; x < 32; x++) g_atlas_px[y][x] = (uint16_t)(400 + y);
    g_atlas.wseq++;
    g_emits = 0; frame_begin(); scene_s(600, 550, 0); frame_close(++f);
    reference_s(600, 550);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4);
    g_emits = 0; frame_begin(); scene_s(600, 550, 0); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 0);
    // our own other sequence writes the source of A (a static page drawn again after a compute): A's copy is drawn next frame
    for (int k = 0; k < 2; k++) {
        g_emits = 0; frame_begin(); scene_s(600, 550, 0);
        etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_OUTSIDE);
        { const dr st = {1, 300 + k, 0, 40, 8, 8, 3, 0}; memcpy(g_mem[3], &k, sizeof k); draw(&st); }
        frame_close(++f);
    }
    g_emits = 0; frame_begin(); scene_s(600, 550, 0); frame_close(++f);   // (the static draw stopped: its last write is newer than A's reference)
    reference_s(600, 550);
    CHECK(same_picture()); CHECK(g_emits >= 2); CHECK(etr_vkn_shc_stat("samp_ev") >= 1);
    g_emits = 0; frame_begin(); scene_s(600, 550, 0); frame_close(++f);
    CHECK(same_picture()); CHECK_EQ(g_emits, 0);
    // RAW: a held draw writes the source of a copy that follows: the copy is not held (recorded after the held draws, as before)
    {
        const uint64_t raw0 = etr_vkn_shc_stat("samp_raw");
        g_emits = 0; frame_begin();
        { const dr st = {1, 333, 0, 40, 8, 8, 0, 0}; draw(&st); }
        CHECK_EQ(draw_copy(0, 0, 32, 32, 32), 0);
        { const dr ca = {2, 600, 0, 0, 32, 32, 1, 0}; draw(&ca); }
        frame_close(++f);
        CHECK_EQ(etr_vkn_shc_stat("samp_raw"), raw0 + 1);
        for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) { const uint16_t s = g_atlas_px[y + 32][x]; g_ref_px[y][x] = 600 < s ? 600 : s; }
        int ok = 1; for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) if (g_atlas_px[y][x] != g_ref_px[y][x]) ok = 0;
        CHECK(ok); CHECK(g_atlas_px[40][0] == 333 && g_atlas_px[8][0] == (333 < 600 ? 333 : 600));
    }
    // WAR: a held copy, then a held draw over its source: the copy is decided first (it reads the old source), the write after it
    {
        static_fill(500);
        const uint64_t war0 = etr_vkn_shc_stat("samp_war");
        frame_begin();
        draw_copy(0, 0, 32, 32, 32);
        etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_BARRIER);
        { const dr st = {1, 222, 0, 32, 32, 32, 0, 0}; draw(&st); }
        frame_close(++f);
        CHECK_EQ(etr_vkn_shc_stat("samp_war"), war0 + 1);
        int ok = 1; for (int y = 0; y < 32; y++) for (int x = 0; x < 32; x++) if (g_atlas_px[y][x] != (uint16_t)(500 + x + y + 32)) ok = 0;
        CHECK(ok); CHECK_EQ(g_atlas_px[40][3], 222);
    }
    // a copy whose source overlaps its own page: held (in order) but never kept
    {
        static_fill(500);
        const uint64_t self0 = etr_vkn_shc_stat("samp_self");
        for (int k = 0; k < 3; k++) { g_emits = 0; frame_begin(); draw_copy(0, 0, 32, 32, 16); frame_close(++f); }
        CHECK_EQ(etr_vkn_shc_stat("samp_self"), self0 + 3); CHECK_EQ(g_emits, 1);
    }
    // DM_VK_NATIVE_SHCACHE_SAMPLE=0 is the draw side's: a copy without a known source is not checkable
    { etr_vkn_shc_h h; etr_vkn_shc_h_begin(&h); etr_vkn_shc_h_samples(&h, NULL); CHECK_EQ(h.bad, ETR_SHC_B_ATLAS); }
}
// [Р10 3.12] the registry is checked before any byte is hashed; the census names who wrote a GPU-written range; =2 tells whether the page
// would be kept with the GPU-written bytes trusted
static void test_gpuw_census(void) {
    reset(ETR_SHC_ON);
    uint64_t f = 0;
    frame_begin();
    etr_vkn_shc_gpu_wrote_k((uint64_t)(uintptr_t)g_mem[1], 256, ETR_SHC_W_DISPATCH);
    const uint64_t hb0 = etr_vkn_shc_stat("hash_b");
    {   // two ranges, the GPU-written one last: no byte hashed for this draw
        etr_vkn_pkt p; memset(&p, 0, sizeof p); p.pipe = (VkPipeline)(uintptr_t)2; p.count = 100; p.dv.sc = (VkRect2D){{0, 0}, {32, 32}};
        etr_vkn_shc_h h; etr_vkn_shc_h_begin(&h);
        etr_vkn_shc_h_mem_k(&h, g_mem[0], 256, ETR_SHC_R_UNIFORM); etr_vkn_shc_h_mem_k(&h, g_mem[1], 256, ETR_SHC_R_VERTEX);
        etr_vkn_shc_h_end(&h);
        CHECK_EQ(h.bad, ETR_SHC_B_GPUW); CHECK_EQ(h.gw_read, ETR_SHC_R_VERTEX); CHECK_EQ(h.gw_wmask, 1u << ETR_SHC_W_DISPATCH); CHECK_EQ(h.gw_wsize, 256);
        CHECK_EQ(etr_vkn_shc_stat("hash_b"), hb0);
        CHECK_EQ(etr_vkn_shc_hold(ETR_SHC_CTX, R, CB, etr_vkn_shc_atlas(ETR_SHC_CTX, R), &p, &h, &p.dv.sc), 1);
    }
    frame_close(++f);
    CHECK_EQ(etr_vkn_shc_stat("gw_r_vertex"), 1); CHECK_EQ(etr_vkn_shc_stat("gw_w_dispatch"), 1); CHECK_EQ(etr_vkn_shc_stat("gw_small"), 1);
    // the merged view of older frames keeps the writer's bits
    for (int k = 0; k < 2; k++) { frame_begin(); frame_close(++f); }
    {
        etr_vkn_shc_h h; etr_vkn_shc_h_begin(&h); etr_vkn_shc_h_mem_k(&h, g_mem[1] + 8, 8, ETR_SHC_R_INDEX); etr_vkn_shc_h_end(&h);
        CHECK_EQ(h.bad, ETR_SHC_B_GPUW); CHECK_EQ(h.gw_wmask, 1u << ETR_SHC_W_DISPATCH);
    }
    // =2: a GPU-written block whose bytes stay the same: the page would be kept if they were trusted (counted), drawn all the same
    reset(ETR_SHC_VERIFY);
    f = 0;
    for (int k = 0; k < 3; k++) {
        g_emits = 0; frame_begin();
        etr_vkn_shc_gpu_wrote_k((uint64_t)(uintptr_t)g_mem[1], 256, ETR_SHC_W_COPY);
        scene(100, 200, 0); frame_close(++f);
    }
    CHECK_EQ(g_emits, 4); CHECK_EQ(etr_vkn_shc_stat("lag_kept"), 4); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 2);   // (2 frames: A by lag only, B by both)
    g_emits = 0; memcpy(g_mem[1], "changed", 7); frame_begin(); etr_vkn_shc_gpu_wrote_k((uint64_t)(uintptr_t)g_mem[1], 256, ETR_SHC_W_COPY); scene(100, 200, 0); frame_close(++f);
    CHECK_EQ(etr_vkn_shc_stat("lag_kept"), 5);   // (A's bytes changed: B only)
}

// [shad 3.12] =2, each draw alone: equal inputs (GPU-written bytes trusted) are counted even when every reference is dirty (the page
// restores outside the cache), in any order; a changed GPU-written block makes its draw (and its page) differ; the read size is counted
static void test_pd_census(void) {
    reset(ETR_SHC_VERIFY);
    uint64_t f = 0;
    for (int k = 0; k < 3; k++) {
        frame_begin();
        etr_vkn_shc_dirty(ETR_SHC_CTX, ETR_SHC_B_COPYSRC);   // (a restore the cache could not hold: every reference dirty)
        etr_vkn_shc_gpu_wrote_k((uint64_t)(uintptr_t)g_mem[1], 256, ETR_SHC_W_DISPATCH);
        scene(100, 200, 0); frame_close(++f);
    }
    CHECK_EQ(etr_vkn_shc_stat("pd_draws"), 12); CHECK_EQ(etr_vkn_shc_stat("pd_eq"), 8);   // (frame 1 has no previous recording)
    CHECK_EQ(etr_vkn_shc_stat("pd_gw"), 3); CHECK_EQ(etr_vkn_shc_stat("pd_gw_eq"), 2);
    CHECK_EQ(etr_vkn_shc_stat("pd_pages"), 6); CHECK_EQ(etr_vkn_shc_stat("pd_pages_eq"), 4);
    CHECK_EQ(etr_vkn_shc_stat("lag_kept"), 0); CHECK_EQ(etr_vkn_shc_stat("b_copysrc"), 3); CHECK_EQ(etr_vkn_shc_stat("gr_small"), 3);
    // the GPU-written block changes: its draw and its page differ, the other page is equal
    frame_begin(); etr_vkn_shc_dirty(ETR_SHC_CTX, ETR_SHC_B_COPYSRC);
    memcpy(g_mem[1], "moved", 5); etr_vkn_shc_gpu_wrote_k((uint64_t)(uintptr_t)g_mem[1], 256, ETR_SHC_W_DISPATCH);
    scene(100, 200, 0); frame_close(++f);
    CHECK_EQ(etr_vkn_shc_stat("pd_eq"), 11); CHECK_EQ(etr_vkn_shc_stat("pd_gw_eq"), 2); CHECK_EQ(etr_vkn_shc_stat("pd_pages_eq"), 5);
    // the same draws in another order: all equal
    frame_begin(); etr_vkn_shc_dirty(ETR_SHC_CTX, ETR_SHC_B_COPYSRC); etr_vkn_shc_gpu_wrote_k((uint64_t)(uintptr_t)g_mem[1], 256, ETR_SHC_W_DISPATCH);
    {
        const dr ra = {1, 900, 0, 0, 32, 32, 0, 0}, rb = {1, 900, 32, 0, 32, 32, 0, 0}, ca = {2, 100, 0, 0, 32, 32, 1, 0}, cb = {2, 200, 32, 0, 32, 32, 2, 0};
        draw(&rb); draw(&cb); draw(&ra); draw(&ca);
    }
    frame_close(++f);
    CHECK_EQ(etr_vkn_shc_stat("pd_draws"), 20); CHECK_EQ(etr_vkn_shc_stat("pd_eq"), 15); CHECK_EQ(etr_vkn_shc_stat("pd_pages_eq"), 7);
    CHECK_EQ(etr_vkn_shc_stat("gr_small"), 5);
    etr_vkn_shc_census();   // (the line prints)
    // =1: not counted
    reset(ETR_SHC_ON);
    for (int k = 0; k < 2; k++) { frame_begin(); scene(100, 200, 0); frame_close(++f); }
    CHECK_EQ(etr_vkn_shc_stat("pd_draws"), 0);
}

static void test_verify(void) {
    reset(ETR_SHC_VERIFY);
    uint64_t f = 0;
    for (int k = 0; k < 3; k++) { g_emits = 0; frame_begin(); scene(100, 200, 0); frame_close(++f); }
    reference_scene(100, 200);
    CHECK(same_picture()); CHECK_EQ(g_emits, 4); CHECK_EQ(etr_vkn_shc_stat("kept_pages"), 4);   // (2 frames x 2 pages would be kept; drawn)
    CHECK(etr_vkn_shc_stat("v_skip") >= 1);   // (no device here: the copies are not made)
}

// a random walk: casters move or stand, blocks change, writes outside the cache, splits; the picture must match the reference
static uint32_t rnd(uint32_t *s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }
static void test_random(void) {   // (reset by main before the other threads start)
    uint32_t s = 12345; uint64_t f = 0; int da = 100, db = 200; uint64_t kept0 = 0;
    for (int k = 0; k < 400; k++) {
        if (rnd(&s) % 3 == 0) { da = 50 + (int)(rnd(&s) % 800); memcpy(g_mem[1], &da, sizeof da); }
        if (rnd(&s) % 4 == 0) { db = 50 + (int)(rnd(&s) % 800); memcpy(g_mem[2], &db, sizeof db); }
        const int ev = (int)(rnd(&s) % 16);
        frame_begin();
        scene(da, db, ev == 1);
        if (ev == 2) { g_atlas.wseq++; for (int x = 0; x < 64; x++) g_atlas_px[(int)(rnd(&s) % 32)][x] = 1; }   // a foreign write
        frame_close(++f);
        if (ev == 2) continue;   // (the picture differs from the scene now; the next frame must repair it)
        reference_scene(da, db);
        if (!same_picture()) { CHECK(!"picture differs"); break; }
        kept0 = etr_vkn_shc_stat("kept_pages");
    }
    CHECK(kept0 > 50);
}

// [Р10 3.12] a random walk with the restores: casters move, the static region is drawn again by our own later sequence or written by
// another context, barriers after the copies; the picture must be the cache-free one every frame
static void test_random_s(void) {
    reset(ETR_SHC_ON); static_fill(500);
    uint32_t s = 777; uint64_t f = 0; int da = 600, db = 700; uint64_t kept0 = 0;
    static uint16_t snap[32][AW];
    for (int k = 0; k < 400; k++) {
        if (rnd(&s) % 3 == 0) { da = 300 + (int)(rnd(&s) % 500); memcpy(g_mem[1], &da, sizeof da); }
        if (rnd(&s) % 4 == 0) { db = 300 + (int)(rnd(&s) % 500); memcpy(g_mem[2], &db, sizeof db); }
        const int ev = (int)(rnd(&s) % 12);
        memcpy(snap, g_atlas_px[32], sizeof snap);   // (the source as the copies read it this frame)
        frame_begin();
        scene_s(da, db, ev == 1);
        if (ev == 3) {   // our static page drawn again (another sequence, after a compute)
            etr_vkn_shc_event(ETR_SHC_CTX, ETR_SHC_EV_OUTSIDE);
            const int v = 350 + (int)(rnd(&s) % 400), x = (int)(rnd(&s) % 56), y = 32 + (int)(rnd(&s) % 24);
            const dr st = {1, v, x, y, 8, 8, 3, 0}; memcpy(g_mem[3], &v, sizeof v); draw(&st);
        }
        frame_close(++f);
        for (int y = 0; y < 32; y++) for (int x = 0; x < 64; x++) { const uint16_t d = (uint16_t)(x < 32 ? da : db); g_ref_px[y][x] = d < snap[y][x] ? d : snap[y][x]; }
        if (!same_picture()) { CHECK(!"picture differs (restores)"); break; }
        if (ev == 2) { g_atlas.wseq++; const int y = 32 + (int)(rnd(&s) % 32); for (int x = 0; x < 64; x++) g_atlas_px[y][x] = (uint16_t)(200 + (rnd(&s) % 600)); }   // a foreign write of the source
        kept0 = etr_vkn_shc_stat("samp_kept");
    }
    CHECK(kept0 > 50);
}

static atomic_int g_stop;
static void *census(void *a) { (void)a; while (!atomic_load(&g_stop)) { etr_vkn_shc_census(); (void)etr_vkn_shc_stat("held"); } return NULL; }
static void *writer(void *a) { (void)a; uint64_t n = 0; while (!atomic_load(&g_stop)) { etr_vkn_shc_gpu_wrote(0x10000000ull + (n++ % 512) * 4096, 64); usleep(20); } return NULL; }

int main(void) {
    test_xxh64();
    test_keep();
    test_lost();
    test_registry();
    test_verify();
    test_clear();   // [Р10 2.12]
    test_sample();       // [Р10 3.12]
    test_gpuw_census();  // [Р10 3.12]
    test_pd_census();    // [shad 3.12]
    test_random_s();     // [Р10 3.12]
    reset(ETR_SHC_ON);
    pthread_t t1, t2; atomic_store(&g_stop, 0);
    pthread_create(&t1, NULL, census, NULL); pthread_create(&t2, NULL, writer, NULL);
    test_random();
    atomic_store(&g_stop, 1); pthread_join(t1, NULL); pthread_join(t2, NULL);
    printf("etr_vkn_shcache_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
