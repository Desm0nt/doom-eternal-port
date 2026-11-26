// [ETERNAL route B, С4/1 fast30 26.11] Host test of dm/host/hle_etr_vkn_alias.c (textures over the same storage) on the mock Vulkan with
// its validator, plus vkn_rpass's written hook and the attachment format of an alias:
//   share    the same description over the same storage -> ONE image (pinned; the first texture finalized: the image stays; the last: it
//            goes); flags only, the usage inside the image's -> shared; another format of the same size class on a MUTABLE image -> shared,
//            the render pass in the alias's own format (vkn_rp_att.fmt);
//   kept     flags that need more usage (sampled-only image, the alias a render target) -> own image + copy links both ways: a pass on the
//            alias copies into the other (rest -> TRANSFER -> rest, validator clean), stamps it written; depth <-> colour: no link, counted;
//   census   another shape at the same start, inside another, crossing another: counted only; DM_VK_NATIVE_ALIAS=0: nothing shared ("switch
//            off" counted); the stale census's note names the partner and when it was written; the census line.
// Ends with "etr_vkn_alias_test: N checks passed" (exit 0). Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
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

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; const long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
int dm_vk_present_image(VkImage image, VkFormat format, uint32_t width, uint32_t height, const int32_t crop[4], int32_t interval) {
    (void)image; (void)format; (void)width; (void)height; (void)crop; (void)interval; return 0;
}

static uint8_t g_store[8 << 20] __attribute__((aligned(4096)));
static uint8_t g_obj[32][0x80];
static uint64_t g_ser = 100;
// a texture as hle_etr_vkn_tex.c describes it: NVN format code nf -> VkFormat vf; NVN flags; the usage image_desc gives them
static etr_al_tex tx(int k, uint64_t off, uint64_t size, int nf, VkFormat vf, uint32_t w, uint32_t h, int nflags) {
    etr_al_tex t; memset(&t, 0, sizeof t);
    t.obj = g_obj[k]; t.serial = g_ser++; t.lo = g_store + off; t.size = size;
    t.d.target = 1; t.d.format = nf; t.d.flags = nflags; t.d.width = w; t.d.height = h; t.d.depth = 1; t.d.levels = 1;
    const int depth = vkn_fmt_is_depth(vf) != 0;
    VkImageUsageFlags u = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (depth) u |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; else if (nflags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) u |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (nflags & NVN_TEXTURE_FLAGS_IMAGE) u |= VK_IMAGE_USAGE_STORAGE_BIT;
    t.id.type = VK_IMAGE_TYPE_2D; t.id.format = vf; t.id.w = w; t.id.h = h; t.id.d = 1; t.id.layers = 1; t.id.levels = 1; t.id.samples = VK_SAMPLE_COUNT_1_BIT;
    t.id.usage = u; t.id.flags = depth ? 0 : VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    t.vf = vf; t.has_id = 1;
    return t;
}
// hle_etr_vkn_tex.c w_tinit: the shared image or its own
static vkn_img *create(const etr_al_tex *t, VkFormat *fmt) {
    *fmt = VK_FORMAT_UNDEFINED;
    vkn_img *im = etr_vkn_alias_share(t, fmt);
    if (im) return im;
    im = vkn_img_create(&t->id, t->serial, NULL); if (im) vkn_img_bind(im);
    etr_vkn_alias_own(t, im);
    return im;
}
static void fin(const etr_al_tex *t, vkn_img *im, int want_release) {
    const int last = etr_vkn_alias_drop(t->obj, t->serial, t->lo, im);
    CHECK_EQ(last, want_release);
    if (last) vkn_img_release(im);
}
static uint64_t copies_in_log(VkImage src, VkImage dst) {
    uint64_t n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint64_t s = mk_ev_base; s < mk_seq; s++) { const mk_ev *e = mk_ev_at(s); if (e && e->op == MK_E_COPY_IMG && e->a[0] == (uint64_t)(uintptr_t)src && e->a[1] == (uint64_t)(uintptr_t)dst) n++; }
    pthread_mutex_unlock(&mk_mu);
    return n;
}

static void test_share(void) {
    etr_vkn_alias_test_reset(1);
    vkn_heap_stats s0, s; vkn_heap_stats_get(&s0);
    VkFormat f;
    // EXACT: the lobby target and the level's texture over the same storage
    etr_al_tex a = tx(0, 0, 0x10000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    etr_al_tex b = tx(1, 0, 0x10000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    vkn_img *ia = create(&a, &f), *ib = create(&b, &f);
    CHECK(ia && ia == ib); CHECK_EQ(ia->shares, 1); CHECK_EQ(f, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    vkn_heap_stats_get(&s); CHECK_EQ(s.imgs_live - s0.imgs_live, 1);
    CHECK_EQ(etr_vkn_alias_stat("exact"), 1); CHECK_EQ(etr_vkn_alias_stat("cls0"), 1); CHECK_EQ(etr_vkn_alias_stat("shared_live"), 1);
    // FLAGS: render target + storage image, then a render target only: the usage is inside -> shared
    etr_al_tex c = tx(2, 0x10000, 0x10000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE);
    etr_al_tex d = tx(3, 0x10000, 0x10000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    vkn_img *ic = create(&c, &f), *id = create(&d, &f);
    CHECK(ic && ic == id); CHECK_EQ(etr_vkn_alias_stat("flags"), 1);
    // FORMAT: R32F over the RGBA8 one (4 bytes a texel, MUTABLE image): shared, rendered as R32F
    etr_al_tex e = tx(4, 0x10000, 0x10000, 0x0a, VK_FORMAT_R32_SFLOAT, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    vkn_img *ie = create(&e, &f);
    CHECK(ie == ic); CHECK_EQ(f, VK_FORMAT_R32_SFLOAT); CHECK_EQ(etr_vkn_alias_stat("format"), 1); CHECK_EQ(ic->shares, 2);
    vkn_rp_rec *r = vkn_rp_rec_new(0);
    VkCommandBuffer cb = vkn_mtf_begin(0, 0); CHECK(cb != VK_NULL_HANDLE);
    vkn_rp_rec_begin(r, cb, 0);
    vkn_rp_att at = {ie, 0, 0, f}; vkn_rp_targets(r, 1, &at, NULL);
    vkn_rp_info info; CHECK_EQ(vkn_rp_inside(r, &info), 0); CHECK_EQ(info.color[0], VK_FORMAT_R32_SFLOAT);
    vkn_rp_att at0 = {ic, 0, 0, 0}; vkn_rp_targets(r, 1, &at0, NULL);   // the same image in its own format: another set
    CHECK_EQ(vkn_rp_inside(r, &info), 0); CHECK_EQ(info.color[0], VK_FORMAT_R8G8B8A8_UNORM);
    vkn_rp_rec_close(r);
    CHECK_EQ(vkn_mtf_end(0), 0); CHECK(vkn_mtf_queue(0) > 0); CHECK_EQ(vkn_mtf_flush(), 0); vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX);
    // the first texture of a shared image finalized: the image stays for the others; the last one: it goes
    fin(&a, ia, 0); CHECK_EQ(ia->shares, 0);
    etr_al_tex a2 = tx(5, 0, 0x10000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);   // a new one still finds it (through b)
    vkn_img *ia2 = create(&a2, &f); CHECK(ia2 == ib);
    fin(&b, ib, 0); fin(&a2, ia2, 1);
    fin(&c, ic, 0); fin(&e, ie, 0); fin(&d, id, 1);
    CHECK_EQ(etr_vkn_alias_stat("shared_live"), 0); CHECK_EQ(etr_vkn_alias_stat("entries"), 0);
    etr_vkn_alias_census();
    CHECK_EQ(mk_errors, 0); CHECK_EQ(mk_val_errors, 0);
}

static void test_kept(void) {
    etr_vkn_alias_test_reset(1);
    VkFormat f;
    // a sampled-only texture, then a render target over the same storage (usage not inside): own image, copy links both ways
    etr_al_tex s = tx(6, 0x20000, 0x10000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, 0);
    etr_al_tex t = tx(7, 0x20000, 0x10000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    vkn_img *is = create(&s, &f), *it = create(&t, &f);
    CHECK(is && it && is != it); CHECK_EQ(etr_vkn_alias_stat("kept_usage"), 1); CHECK_EQ(etr_vkn_alias_stat("links"), 1); CHECK_EQ(etr_vkn_alias_stat("pairs"), 2);
    CHECK(it->alias && is->alias);
    // depth over colour of the same size class: no copy link (counted)
    etr_al_tex z = tx(8, 0x20000, 0x10000, 0x34, VK_FORMAT_D32_SFLOAT, 64, 64, 0);
    vkn_img *iz = create(&z, &f); CHECK(iz && iz != is && iz != it); CHECK_EQ(etr_vkn_alias_stat("dc"), 2); CHECK_EQ(etr_vkn_alias_stat("pairs"), 2);
    // the census classes: another shape at the same start, inside, crossing
    etr_al_tex o1 = tx(9, 0x20000, 0x10000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 32, 32, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    etr_al_tex o2 = tx(10, 0x24000, 0x1000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 16, 16, 0);
    etr_al_tex o3 = tx(11, 0x2f000, 0x2000, 0x25, VK_FORMAT_R8G8B8A8_UNORM, 16, 32, 0);
    vkn_img *i1 = create(&o1, &f), *i2 = create(&o2, &f), *i3 = create(&o3, &f);
    CHECK(i1 && i2 && i3 && i1 != is && i2 != is && i3 != is);
    CHECK_EQ(etr_vkn_alias_stat("cls3"), 1); CHECK_EQ(etr_vkn_alias_stat("cls4"), 1); CHECK_EQ(etr_vkn_alias_stat("cls6"), 1);
    // a pass on the render target: its content is copied into the sampled one (outside the pass, layouts back to rest)
    vkn_img_frame_set(40);
    vkn_rp_rec *r = vkn_rp_rec_new(0);
    VkCommandBuffer cb = vkn_mtf_begin(0, 1); CHECK(cb != VK_NULL_HANDLE);
    vkn_rp_rec_begin(r, cb, 1);
    CHECK_EQ(vkn_rp_use(is), 0);   // (sampled by an earlier draw: in its resting layout)
    vkn_rp_att at = {it, 0, 0, 0}; vkn_rp_targets(r, 1, &at, NULL);
    CHECK_EQ(vkn_rp_inside(r, NULL), 0);
    CHECK_EQ(copies_in_log(it->img, is->img), 0);   // not inside the pass
    vkn_rp_outside(r);
    CHECK_EQ(copies_in_log(it->img, is->img), 1); CHECK_EQ(etr_vkn_alias_stat("copies"), 1);
    CHECK(is->gpu_written); CHECK_EQ(is->last_write, 41u);
    // a remembered clear of the sampled one that no pass takes: an image clear, copied into the render target
    vkn_rp_targets(r, 0, NULL, NULL);
    vkn_rp_att as = {is, 0, 0, 0}; vkn_rp_targets(r, 1, &as, NULL);
    const VkClearColorValue zc = {{0, 0, 0, 0}}; vkn_rp_clear_color(r, 0, &zc, 0xf);
    vkn_rp_outside(r);
    CHECK_EQ(copies_in_log(is->img, it->img), 1); CHECK_EQ(etr_vkn_alias_stat("copies"), 2);
    // the stale census's note: the sampled image names the render target and when it was written
    char note[400]; etr_vkn_alias_note(is, note, sizeof note); printf("note: %s\n", note);
    CHECK(strstr(note, "[last written by MAIN clear]") != NULL); CHECK(strstr(note, "[storage partners 5, written 1; #107 (same start + flags only, nvn fmt 0x25 flags 0x8 64x64x1, at +0, written 0 frames ago by MAIN alias copy)") != NULL);   // [fast31] the written partner first
    char small[40]; etr_vkn_alias_note(is, small, sizeof small); CHECK(strlen(small) <= 39);   // never past the buffer
    vkn_rp_rec_close(r);
    CHECK_EQ(vkn_mtf_end(0), 0); CHECK(vkn_mtf_queue(0) > 0); CHECK_EQ(vkn_mtf_flush(), 0); vkn_mtf_wait(vkn_mtf_queued(), UINT64_MAX);
    etr_vkn_alias_census();
    // finalized: the links go with the image
    fin(&t, it, 1); CHECK_EQ(etr_vkn_alias_stat("pairs"), 0);
    fin(&s, is, 1); fin(&z, iz, 1); fin(&o1, i1, 1); fin(&o2, i2, 1); fin(&o3, i3, 1);
    CHECK_EQ(mk_errors, 0); CHECK_EQ(mk_val_errors, 0);
}

static void test_off(void) {
    etr_vkn_alias_test_reset(0);
    VkFormat f;
    etr_al_tex a = tx(12, 0x40000, 0x10000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    etr_al_tex b = tx(13, 0x40000, 0x10000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 64, 64, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    vkn_img *ia = create(&a, &f), *ib = create(&b, &f);
    CHECK(ia && ib && ia != ib); CHECK_EQ(etr_vkn_alias_stat("kept_off"), 1); CHECK_EQ(etr_vkn_alias_stat("cls0"), 1); CHECK_EQ(etr_vkn_alias_stat("pairs"), 0);
    etr_vkn_alias_census();
    fin(&a, ia, 1); fin(&b, ib, 1);
    // [fast31] the resolution ladder at one start: 1272x716 has the rows of 1280x720 (80 GOBs, block height 16): a sub-rectangle in memory;
    // 1264x711 (79 GOBs) does not
    etr_al_tex l0 = tx(14, 0x60000, 0x3c0000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1280, 720, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    etr_al_tex l1 = tx(15, 0x60000, 0x3c0000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1272, 716, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    etr_al_tex l2 = tx(16, 0x60000, 0x3b4000, 0x3f, VK_FORMAT_B10G11R11_UFLOAT_PACK32, 1264, 711, NVN_TEXTURE_FLAGS_COMPRESSIBLE);
    vkn_img *j0 = create(&l0, &f), *j1 = create(&l1, &f), *j2 = create(&l2, &f);
    CHECK(j0 && j1 && j2 && j0 != j1 && j1 != j2); CHECK_EQ(etr_vkn_alias_stat("subrect"), 1); CHECK_EQ(etr_vkn_alias_stat("cls3"), 2);
    char note[600]; etr_vkn_alias_note(j0, note, sizeof note); printf("ladder note: %s\n", note);
    CHECK(strstr(note, "1272x716x1, at +0, written never") != NULL && strstr(note, "same rows (sub-rectangle)") != NULL && strstr(note, "other rows") != NULL);
    fin(&l0, j0, 1); fin(&l1, j1, 1); fin(&l2, j2, 1);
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
    run(test_share, "share");
    run(test_kept, "kept");
    run(test_off, "off");
    if (g_fails) { printf("etr_vkn_alias_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_alias_test: %d checks passed\n", g_checks);
    return 0;
}
