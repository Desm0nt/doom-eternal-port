// [ETERNAL route B 3.1 29.11] Host test of dm/host/hle_etr_vkn_rtalias.c (render targets over shared memory, DM_VK_NATIVE_RTALIAS) with the
// group memory of dm/gfx/vkn/vkn_heap.c, the first-use rule of vkn_rpass.c, the alias module's written hook and LOADCLEAR's newest-writer
// rule, on the mock Vulkan with its validator:
//   ladder    a dynamic-resolution row at one storage start, largest first: ONE group of the largest image's size, every image at offset 0 of
//             the same memory; the image memory counted once (heap stats);
//   refused   the smaller first then a bigger one (does not fit), an image whose bytes would reach a texture it does not overlap on the
//             Switch, a sampled texture, another pool type, depth while DM_VK_NATIVE_RTALIAS_DEPTH=0 (then =1: placed): own memory, counted;
//   first use the first image of the group zero-filled in the prologue, the second over the same bytes only enters its layout;
//   writes    a pass on one image after another wrote the same bytes in the same frame / an earlier frame: counted (through the real pass
//             recorder and the alias module's hook);
//   loadclear of two GPU-written images over the same bytes only the newest writer is cleared;
//   level     every texture finalized: the group leaves the index, its memory goes with the last image (after the grace); the same storage
//             again: a new group;
//   off       DM_VK_NATIVE_RTALIAS=0: own memory for all;
//   threads   4 threads making / writing / dropping rows in their own storage + the census (TSan).
// Ends with "etr_vkn_rtalias_test: N checks passed" (exit 0). Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <math.h>
#include <stdatomic.h>
#include "../../gfx/vkn/tests/vkn_mock_vk.h"
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../../gfx/vkn/vkn.h"
#include "../../gfx/vkn/vkn_heap.h"
#include "../../gfx/vkn/vkn_mt.h"
#include "../../gfx/vkn/vkn_mtf.h"
#include "../../gfx/vkn/vkn_rpass.h"
#include "../hle_etr_vkn_alias.h"
#include "../hle_etr_vkn_rtalias.h"
#include "../hle_etr_vkn_loadclr.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}

static uint8_t g_store[16 << 20] __attribute__((aligned(65536)));
static uint8_t g_obj[256][0x40];
static uint64_t g_ser = 1000;
static uint64_t need_of(uint32_t w, uint32_t h) { return ((uint64_t)w * h * 32 + 4095) & ~4095ull; }   // the mock's image requirement
// a texture as hle_etr_vkn_tex.c describes it (see etr_vkn_alias_test.c tx)
static etr_al_tex tx(int k, uint64_t off, uint64_t size, VkFormat vf, uint32_t w, uint32_t h, int nflags) {
    etr_al_tex t; memset(&t, 0, sizeof t);
    t.obj = g_obj[k]; t.serial = __atomic_add_fetch(&g_ser, 1, __ATOMIC_RELAXED); t.lo = g_store + off; t.size = size;
    t.d.target = 1; t.d.format = vkn_fmt_is_depth(vf) ? 0x33 : 0x3f; t.d.flags = nflags; t.d.width = w; t.d.height = h; t.d.depth = 1; t.d.levels = 1;
    const int depth = vkn_fmt_is_depth(vf) != 0;
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (depth) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; else if (nflags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (nflags & NVN_TEXTURE_FLAGS_IMAGE) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    t.id.type = VK_IMAGE_TYPE_2D; t.id.format = vf; t.id.w = w; t.id.h = h; t.id.d = 1; t.id.layers = 1; t.id.levels = 1; t.id.samples = VK_SAMPLE_COUNT_1_BIT;
    t.id.usage = u; t.id.flags = depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; t.vf = vf; t.has_id = 1;
    return t;
}
enum { RT = NVN_TEXTURE_FLAGS_COMPRESSIBLE };
#define F11 VK_FORMAT_B10G11R11_UFLOAT_PACK32
// hle_etr_vkn_tex.c w_tinit + image_make
static vkn_img *create(const etr_al_tex *t, int ptype) {
    VkFormat f = VK_FORMAT_UNDEFINED;
    vkn_img *im = etr_vkn_alias_share(t, &f);
    if (im) { etr_vkn_rtalias_join(t, im); return im; }
    im = vkn_img_create(&t->id, t->serial, NULL);
    if (im && !etr_vkn_rtalias_place(t, ptype, im)) vkn_img_bind(im);
    etr_vkn_alias_own(t, im);
    return im;
}
static void fin(const etr_al_tex *t, vkn_img *im) {   // w_tfini
    etr_vkn_rtalias_drop(t->obj, t->serial, t->lo);
    if (etr_vkn_alias_drop(t->obj, t->serial, t->lo, im)) vkn_img_release(im);
}
static uint32_t g_frame = 1;
static void submit(void) { CHECK_EQ(vkn_mtf_end(0), 0); vkn_mtf_queue(0); CHECK_EQ(vkn_mtf_flush(), 0); vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX); }
static uint64_t clears_of(VkImage img) {
    uint64_t n = 0; pthread_mutex_lock(&mk_mu);
    for (uint64_t s = mk_ev_base; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_CLEAR_COLOR_IMG && e->a[0] == (uint64_t)(uintptr_t)img) n++; }
    pthread_mutex_unlock(&mk_mu); return n;
}

static void test_ladder(void) {
    etr_vkn_alias_test_reset(1); etr_vkn_rtalias_test_reset(1, 0, 0x8); etr_vkn_loadclr_test_reset(1);
    vkn_heap_stats s0, s; vkn_heap_stats_get(&s0);
    const uint64_t n0 = need_of(64, 64);
    etr_al_tex l0 = tx(0, 0, n0 + 0x2000, F11, 64, 64, RT), l1 = tx(1, 0, need_of(60, 60) + 0x2000, F11, 60, 60, RT), l2 = tx(2, 0, need_of(56, 56) + 0x2000, F11, 56, 56, RT);
    vkn_img *i0 = create(&l0, 3), *i1 = create(&l1, 3), *i2 = create(&l2, 3);
    CHECK(i0 && i1 && i2 && i0 != i1 && i1 != i2);
    CHECK(i0->grp && i0->grp == i1->grp && i1->grp == i2->grp); CHECK(i0->mem == i1->mem && i1->mem == i2->mem);
    CHECK_EQ(i0->mem_off, i1->mem_off); CHECK_EQ(i1->mem_off, i2->mem_off); CHECK(i0->bound && i1->bound && i2->bound);
    CHECK_EQ(vkn_grp_size(i0->grp), n0);
    vkn_heap_stats_get(&s);
    CHECK_EQ(s.grp_live - s0.grp_live, 1); CHECK_EQ(s.grp_imgs - s0.grp_imgs, 3); CHECK_EQ(s.grp_bytes - s0.grp_bytes, n0);
    CHECK_EQ(s.bound_bytes - s0.bound_bytes, n0);   // one memory, not three
    CHECK_EQ(s.grp_img_need - s0.grp_img_need, n0 + need_of(60, 60) + need_of(56, 56));
    CHECK_EQ(etr_vkn_rtalias_stat("founded"), 1); CHECK_EQ(etr_vkn_rtalias_stat("joined"), 2); CHECK_EQ(etr_vkn_rtalias_stat("groups"), 1); CHECK_EQ(etr_vkn_rtalias_stat("members"), 3);
    CHECK(vkn_img_grp_overlap(i0, i2)); CHECK_EQ(vkn_img_grp_charge(i2), n0); CHECK_EQ(vkn_img_grp_charge(i0), 0);   // charged once (the newest)
    // the same description again (EXACT: the alias module's one image) is a member of the group too
    etr_al_tex l1b = tx(3, 0, l1.size, F11, 60, 60, RT); vkn_img *i1b = create(&l1b, 3);
    CHECK(i1b == i1); CHECK_EQ(etr_vkn_rtalias_stat("members"), 4);
    // first use: the first image over the bytes zero-filled, the next only enters its layout
    vkn_rp_stats r0, r1; vkn_rp_stats_get(&r0);
    VkCommandBuffer cb = vkn_mtf_begin(0, g_frame++); CHECK(cb != VK_NULL_HANDLE);
    CHECK_EQ(vkn_rp_use(i0), 0); CHECK_EQ(vkn_rp_use(i1), 0); CHECK_EQ(vkn_rp_use(i2), 0);
    submit();
    vkn_rp_stats_get(&r1); CHECK_EQ(r1.inits - r0.inits, 3); CHECK_EQ(r1.zero_fills - r0.zero_fills, 1);
    CHECK_EQ(clears_of(i0->img), 1); CHECK_EQ(clears_of(i1->img), 0); CHECK_EQ(clears_of(i2->img), 0);
    vkn_heap_stats_get(&s); CHECK_EQ(s.grp_nozero - s0.grp_nozero, 2);
    // writes: a real pass on i1 (the alias module's hook), then i2 in the same frame, then i0 in a later frame
    vkn_img_frame_set(40);
    vkn_rp_rec *r = vkn_rp_rec_new(0);
    cb = vkn_mtf_begin(0, g_frame++); vkn_rp_rec_begin(r, cb, g_frame);
    vkn_rp_att at = {i1, 0, 0, 0}; vkn_rp_targets(r, 1, &at, NULL); CHECK_EQ(vkn_rp_inside(r, NULL), 0); vkn_rp_outside(r);
    vkn_rp_att at2 = {i2, 0, 0, 0}; vkn_rp_targets(r, 1, &at2, NULL); CHECK_EQ(vkn_rp_inside(r, NULL), 0); vkn_rp_outside(r);
    vkn_rp_rec_close(r); submit();
    CHECK_EQ(etr_vkn_rtalias_stat("sw_same"), 1); CHECK_EQ(etr_vkn_rtalias_stat("sw_later"), 0);
    vkn_img_frame_set(41);
    vkn_img *w0[1] = {i0}; etr_vkn_rtalias_written(0, w0, 1);
    CHECK_EQ(etr_vkn_rtalias_stat("sw_later"), 1);
    etr_vkn_rtalias_written(0, w0, 1); CHECK_EQ(etr_vkn_rtalias_stat("sw_later"), 1);   // the same image again: no switch
    // loadclear: both GPU-written since the previous load, i2 the newest writer -> only i2
    CHECK_EQ(etr_vkn_loadclr_run(10, NULL, 0, 1), 0);   // the baseline (first anchor)
    __atomic_store_n(&i1->last_write, 50, __ATOMIC_RELAXED); __atomic_store_n(&i2->last_write, 60, __ATOMIC_RELAXED); __atomic_store_n(&i0->last_write, 0, __ATOMIC_RELAXED);
    vkn_img *list[2] = {i1, i2};
    cb = vkn_mtf_begin(0, g_frame++);
    CHECK_EQ(etr_vkn_loadclr_run(100, list, 2, 2), 1);
    submit();
    CHECK_EQ(etr_vkn_loadclr_stat("newer"), 1); CHECK_EQ(clears_of(i2->img), 1); CHECK_EQ(clears_of(i1->img), 0);
    etr_vkn_rtalias_census();
    // the level goes: every texture finalized -> the group leaves the index; its memory goes with its last image (after the grace)
    fin(&l0, i0); fin(&l1, i1); fin(&l1b, i1b); fin(&l2, i2);
    CHECK_EQ(etr_vkn_rtalias_stat("groups"), 0); CHECK_EQ(etr_vkn_rtalias_stat("members"), 0);
    vkn_heap_stats_get(&s); CHECK_EQ(s.grp_live - s0.grp_live, 1);   // (images pending: the memory stays)
    vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK_EQ(s.grp_live, s0.grp_live); CHECK_EQ(s.grp_bytes, s0.grp_bytes); CHECK_EQ(s.grp_imgs, s0.grp_imgs); CHECK_EQ(s.bound_bytes, s0.bound_bytes);
    // the next level over the same storage: a new group
    etr_al_tex m0 = tx(4, 0, l0.size, F11, 64, 64, RT), m1 = tx(5, 0, l1.size, F11, 60, 60, RT);
    vkn_img *j0 = create(&m0, 3), *j1 = create(&m1, 3);
    CHECK(j0 && j1 && j0->grp && j0->grp == j1->grp); CHECK_EQ(etr_vkn_rtalias_stat("founded"), 2);
    fin(&m0, j0); fin(&m1, j1); vkn_heap_collect(1);
    vkn_heap_stats_get(&s); CHECK_EQ(s.grp_live, s0.grp_live);
    CHECK_EQ(mk_errors, 0); CHECK_EQ(mk_val_errors, 0);
}

static void test_refused(void) {
    etr_vkn_alias_test_reset(1); etr_vkn_rtalias_test_reset(1, 0, 0x8);
    // the smaller first: the bigger one does not fit its group -> own memory
    etr_al_tex a = tx(10, 0x100000, need_of(32, 32), F11, 32, 32, RT), b = tx(11, 0x100000, need_of(48, 48), F11, 48, 48, RT);
    vkn_img *ia = create(&a, 3), *ib = create(&b, 3);
    CHECK(ia->grp && !ib->grp && ib->bound); CHECK_EQ(etr_vkn_rtalias_stat("r_fit"), 1);
    // an image bigger than its storage: a texture right after that storage (not overlapping it on the Switch) inside the image's bytes -> own memory
    const uint64_t nc = need_of(64, 64);
    etr_al_tex c = tx(12, 0x200000, nc / 2, F11, 64, 64, RT), d = tx(13, 0x200000 + nc / 2, need_of(16, 16), F11, 16, 16, RT);
    vkn_img *ic = create(&c, 3), *id = create(&d, 3);
    CHECK(ic->grp && !id->grp); CHECK_EQ(etr_vkn_rtalias_stat("r_switch"), 1);
    // one that overlaps it on the Switch too (inside the storage): joins
    etr_al_tex e = tx(14, 0x200000 + 0x4000, need_of(16, 16), F11, 16, 16, RT); vkn_img *ie = create(&e, 3);
    CHECK(ie->grp == ic->grp); CHECK_EQ(ie->grp_off, 0x4000);
    // not a target, another pool type, depth off
    etr_al_tex f = tx(15, 0x300000, need_of(16, 16), F11, 16, 16, 0), g = tx(16, 0x310000, need_of(16, 16), F11, 16, 16, RT), h = tx(17, 0x320000, need_of(16, 16), VK_FORMAT_D32_SFLOAT, 16, 16, 0);
    vkn_img *iff = create(&f, 3), *ig = create(&g, 2), *ih = create(&h, 3);
    CHECK(!iff->grp && !ig->grp && !ih->grp && iff->bound && ig->bound && ih->bound);
    CHECK_EQ(etr_vkn_rtalias_stat("r_kind"), 1); CHECK_EQ(etr_vkn_rtalias_stat("r_ptype"), 1); CHECK_EQ(etr_vkn_rtalias_stat("r_depth"), 1);
    // a storage image target: placed
    etr_al_tex k = tx(18, 0x330000, need_of(16, 16), F11, 16, 16, NVN_TEXTURE_FLAGS_IMAGE); vkn_img *ik = create(&k, 3); CHECK(ik->grp != NULL);
    etr_vkn_rtalias_census();
    fin(&a, ia); fin(&b, ib); fin(&c, ic); fin(&d, id); fin(&e, ie); fin(&f, iff); fin(&g, ig); fin(&h, ih); fin(&k, ik);
    // depth on: a depth row shares one memory
    etr_vkn_rtalias_test_reset(1, 1, 0x8);
    etr_al_tex z0 = tx(19, 0x400000, need_of(32, 32), VK_FORMAT_D32_SFLOAT, 32, 32, 0), z1 = tx(20, 0x400000, need_of(30, 30), VK_FORMAT_D32_SFLOAT, 30, 30, 0);
    vkn_img *iz0 = create(&z0, 3), *iz1 = create(&z1, 3); CHECK(iz0->grp && iz0->grp == iz1->grp);
    fin(&z0, iz0); fin(&z1, iz1);
    // off: own memory for all
    etr_vkn_rtalias_test_reset(0, 0, 0x8);
    etr_al_tex o0 = tx(21, 0x500000, need_of(32, 32), F11, 32, 32, RT), o1 = tx(22, 0x500000, need_of(30, 30), F11, 30, 30, RT);
    vkn_img *io0 = create(&o0, 3), *io1 = create(&o1, 3); CHECK(!io0->grp && !io1->grp && io0->mem_off != io1->mem_off);
    fin(&o0, io0); fin(&o1, io1);
    vkn_heap_collect(1);
    vkn_heap_stats s; vkn_heap_stats_get(&s); CHECK_EQ(s.grp_live, 0); CHECK_EQ(s.grp_bytes, 0);
    CHECK_EQ(mk_errors, 0); CHECK_EQ(mk_val_errors, 0);
}

enum { THREADS = 4, ROUNDS = 150 };
static _Atomic int g_stop;
static void *worker(void *p) {
    const int t = (int)(intptr_t)p;
    for (int r = 0; r < ROUNDS; r++) {
        const uint64_t base = 0x800000 + (uint64_t)t * 0x100000;
        etr_al_tex a = tx(100 + t * 4, base, need_of(32, 32), F11, 32, 32, RT), b = tx(101 + t * 4, base, need_of(30, 30), F11, 30, 30, RT), c = tx(102 + t * 4, base, need_of(28, 28), F11, 28, 28, RT);
        vkn_img *ia = create(&a, 3), *ib = create(&b, 3), *ic = create(&c, 3);
        CHECK(ia && ib && ic && ia->grp && ia->grp == ib->grp && ib->grp == ic->grp);
        vkn_img *w[3] = {ia, ib, ic}; etr_vkn_rtalias_written((uint32_t)t, w, 3);
        fin(&b, ib); fin(&a, ia); fin(&c, ic);
    }
    return NULL;
}
static void *censor(void *p) { (void)p; while (!atomic_load(&g_stop)) { etr_vkn_rtalias_census(); (void)etr_vkn_rtalias_stat("members"); vkn_heap_collect(0); usleep(200); } return NULL; }
static void test_threads(void) {
    etr_vkn_alias_test_reset(1); etr_vkn_rtalias_test_reset(1, 0, 0x8);
    vkn_heap_set_grace_ms(1);
    pthread_t th[THREADS], cs; atomic_store(&g_stop, 0);
    pthread_create(&cs, NULL, censor, NULL);
    for (int i = 0; i < THREADS; i++) pthread_create(&th[i], NULL, worker, (void *)(intptr_t)i);
    for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);
    atomic_store(&g_stop, 1); pthread_join(cs, NULL);
    CHECK_EQ(etr_vkn_rtalias_stat("groups"), 0); CHECK_EQ(etr_vkn_rtalias_stat("founded"), THREADS * ROUNDS); CHECK_EQ(etr_vkn_rtalias_stat("joined"), THREADS * ROUNDS * 2);
    vkn_heap_collect(1); vkn_heap_set_grace_ms(VKN_HEAP_GRACE_MS);
    vkn_heap_stats s; vkn_heap_stats_get(&s); CHECK_EQ(s.grp_live, 0); CHECK_EQ(s.grp_imgs, 0);
    CHECK_EQ(mk_errors, 0);
}

static void run(void (*fn)(void), const char *name) { const int c0 = g_checks, f0 = g_fails; fn(); printf("%s: %d checks, %d failed\n", name, g_checks - c0, g_fails - f0); }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    vkn_set_mode(VKN_NATIVE);
    mk_validate_on = 1;
    static const char *const names[2] = {"MAIN", "VIEW_MAIN"}; static const char *const kinds[2] = {"BeginRecording", "EndRecording"}; static const uint8_t kf[2] = {VKN_MT_K_SETUP, VKN_MT_K_SETUP};
    const vkn_mt_cfg mc = {.nctx = 2, .ctx_name = names, .nkind = 2, .kind_name = kinds, .kind_flags = kf};
    CHECK_EQ(vkn_mt_init(&mc), 0);
    const vkn_mtf_cfg fc = {.nctx = 2, .submit = VKN_MTF_SUBMIT_ONE, .gate_ms = 10};
    CHECK_EQ(vkn_mtf_init(&fc), 0);
    const vkn_heap_cfg hc = {.mem_cap = 64ull << 20, .chunk_mb = 8, .max_samplers = 8, .placeholder_clear = 1};
    CHECK_EQ(vkn_heap_init(&hc), 0);
    run(test_ladder, "ladder");
    run(test_refused, "refused");
    run(test_threads, "threads");
    if (g_fails) { printf("etr_vkn_rtalias_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_rtalias_test: %d checks passed\n", g_checks);
    return 0;
}
