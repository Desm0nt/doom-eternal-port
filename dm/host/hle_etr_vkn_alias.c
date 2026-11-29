// [ETERNAL route B, С4/1 fast30 26.11] Texture storage aliasing (hle_etr_vkn_alias.h; plan 3.6 «наложение хранилищ», rule written there).
// The fast29 / fast30 lobby ghost: the stale census (hle_etr_vkn_stale.c) named full-screen B10G11R11 targets sampled every frame of the
// level and last written in the lobby / menu (#38, #270 of fast30). On the Switch an engine texture is a description over pool storage;
// the engine places render targets / transient textures over the SAME storage as other live textures (25 728 live textures, 7 402 render
// targets, 5.97 GB of our images in fast29 - the Switch has 4 GB in all) and a texture B read after a texture A wrote that storage sees
// A's writes. Route B gave each NVN texture its own VkImage (package 1.5: "storage does not overlap other storage, aliases aside").
// The old path (xbg_game.cpp get_image_slow) shares one Image when a new texture has the same storage pointer and the same description
// (memcmp of nvn_texdesc), else makes its own (DM_GFX_PROBES 0x4 only reports stale alias reads); DOS2's vkn_tex_create_shared attaches
// a texture to the live image of exactly the same shape on the same storage identity and keeps a separate image otherwise (VKN_AL_*).
//
// The rule here (per kind of overlap of a NEW texture N with a live texture E, best class first):
//   same start + same description (EXACT) / + only the flags differ (FLAGS) / + another format of the same bytes per block (FORMAT):
//     ONE VkImage: N is attached to E's image (pinned: vkn_img.shares) when the Vulkan shape (type, extent, layers, levels, samples) is
//     the same and N's usage is inside E's; FORMAT also needs uncompressed colour formats, no substitutes, a MUTABLE_FORMAT image and
//     N's format supporting E's usage (its views and render passes then use N's own format: vkn_rp_att.fmt). One image = one resting
//     layout, one gpu_written / last_write, one prologue init: the fixed-resting-layout rule (2.4) holds as for any image.
//   the same with the shape / usage / format not allowing one image (KEPT): N gets its own image and the pair a COPY LINK: after every
//     pass / image clear that writes one of them (vkn_rpass written hook, outside any pass) the other gets vkCmdCopyImage of every
//     level / layer (rest -> TRANSFER -> rest, as every copy), counted. Depth <-> colour is never copied (Vulkan 1.0 has no such
//     copy): counted. Writes as a storage image (dispatch / draw) are not followed: counted as "not copied: storage".
//   same start + another shape, inside / containing / crossing another texture: own image, counted only (on the Switch the same bytes
//     reinterpreted in another layout are garbage too; the census says whether it happens to sampled render targets).
//   MEMORY aliasing (two VkImages bound to one VkDeviceMemory range) is NOT used: contents of optimal-tiling images that differ in format /
//   usage are undefined in Vulkan (Adreno's UBWC compression depends on both), and each image's first-use zero fill (2.4 prologue) would
//   wipe the other's texels.
// Index: one sorted array of the live textures' storage spans (insert / remove by binary search + memmove; ~25k entries), its own lock
// (taken under no other lock of ours; vkn_heap / vkn_rpass take their own inside it).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/nvn/nvn_obj.h"
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn_alias.h"
#include "hle_etr_vkn_ghost.h"   // [fast33] the ghost's storage watch (weak: other test lists do not link it)
#include "hle_etr_vkn_rtalias.h"   // [3.1 29.11] the alias switches census of the targets in shared memory (weak)
#pragma weak etr_vkn_rtalias_written
int etr_vkn_ghost_tex(int ev, const etr_gw_tex *t, int detail) __attribute__((weak));
int etr_vkn_ghost_img(vkn_img *im, int ctx, int kind) __attribute__((weak));

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { CL_EXACT, CL_FLAGS, CL_FORMAT, CL_SHAPE, CL_INSIDE, CL_CONTAINS, CL_CROSS, CL_N };
static const char *const k_cls[CL_N] = {"same start + same description", "same start + flags only", "same start + format of the same size class",
                                        "same start + other shape", "inside another", "containing another", "crossing another"};
enum { KP_OFF, KP_NOIMG, KP_SHAPE, KP_USAGE, KP_SUB, KP_FMT, KP_FEAT, KP_N };
static const char *const k_kp[KP_N] = {"switch off", "the other has no image", "image shape", "usage", "format substitute", "format (compressed / depth / not mutable)",
                                       "format features"};
enum { AL_CP = 2 };   // vkn_img.alias: the image has copy partners
enum { PAIRS = 4096, NOTE_PARTNERS = 3 };

typedef struct { uintptr_t lo, hi; const void *obj; uint64_t serial; vkn_img *img; nvn_texdesc d; VkFormat vf; uint8_t sub, w, shared; uint64_t saved; } aent;
static aent *g_ix; static uint32_t g_n, g_cap; static uint64_t g_maxlen;
typedef struct { vkn_img *a, *b; } apair;   // a written -> b gets a copy (both directions are entries)
static apair g_pr[PAIRS]; static uint32_t g_npr;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_level = -1;
static _Atomic uint64_t c_seen, c_over, c_pairs_seen, c_cls[CL_N][3], c_share[3], c_keep[KP_N], c_noidx, c_links, c_links_lost, c_copies, c_copy_bytes,
    c_copy_skip, c_copy_dc, c_shared_live, c_saved, c_subrect;

int etr_vkn_alias_level(void) { return g_level > 0; }
void etr_vkn_alias_install(int native) {
    if (g_level >= 0) return;
    const char *e = getenv("DM_VK_NATIVE_ALIAS");
    g_level = e && *e ? atoi(e) != 0 : native;
    if (g_level) vkn_rp_set_written_hook(etr_vkn_alias_written);
    LOG("[vkn] alias [С4/1 fast30]: DM_VK_NATIVE_ALIAS=%d (%s; textures over the same storage: same start + same shape share one image, kept same-shape "
        "pairs are copied after each write, the rest counted; memory aliasing not used)", g_level, g_level ? "on" : native ? "off = fast30" : "census only at DM_VK_NATIVE=2");
}
void etr_vkn_alias_test_reset(int level) {
    pthread_mutex_lock(&g_mu);
    free(g_ix); g_ix = NULL; g_n = g_cap = 0; g_maxlen = 0; g_npr = 0;
    pthread_mutex_unlock(&g_mu);
    g_level = level < 0 ? -1 : level;
    vkn_rp_set_written_hook(level > 0 ? etr_vkn_alias_written : NULL);
    atomic_store(&c_seen, 0); atomic_store(&c_over, 0); atomic_store(&c_pairs_seen, 0);
    for (int i = 0; i < CL_N; i++) for (int k = 0; k < 3; k++) atomic_store(&c_cls[i][k], 0);
    for (int i = 0; i < 3; i++) atomic_store(&c_share[i], 0);
    for (int i = 0; i < KP_N; i++) atomic_store(&c_keep[i], 0);
    atomic_store(&c_noidx, 0); atomic_store(&c_links, 0); atomic_store(&c_links_lost, 0); atomic_store(&c_copies, 0); atomic_store(&c_copy_bytes, 0);
    atomic_store(&c_subrect, 0); atomic_store(&c_copy_skip, 0); atomic_store(&c_copy_dc, 0); atomic_store(&c_shared_live, 0); atomic_store(&c_saved, 0);
}

// ---------------------------------------------------------------- the index (under g_mu)
static uint32_t lower(uintptr_t lo) { uint32_t a = 0, b = g_n; while (a < b) { const uint32_t m = (a + b) / 2; if (g_ix[m].lo < lo) a = m + 1; else b = m; } return a; }
static aent *ix_insert(const aent *e) {
    if (g_n == g_cap) { const uint32_t nc = g_cap ? g_cap * 2 : 4096; aent *n = realloc(g_ix, sizeof *n * nc); if (!n) return NULL; g_ix = n; g_cap = nc; }
    uint32_t i = lower(e->lo); while (i < g_n && g_ix[i].lo == e->lo) i++;   // after the equal starts: the newest last
    memmove(g_ix + i + 1, g_ix + i, sizeof *g_ix * (g_n - i)); g_ix[i] = *e; g_n++;
    if (e->hi - e->lo > g_maxlen) g_maxlen = e->hi - e->lo;
    return &g_ix[i];
}
static int ix_find(const void *obj, uint64_t serial, uintptr_t lo_hint, int have_hint) {
    if (have_hint) { for (uint32_t i = lower(lo_hint); i < g_n && g_ix[i].lo == lo_hint; i++) if (g_ix[i].obj == obj && g_ix[i].serial == serial) return (int)i; return -1; }
    for (uint32_t i = 0; i < g_n; i++) if (g_ix[i].obj == obj && g_ix[i].serial == serial) return (int)i;   // (no hint: a scan; never on the hot path)
    return -1;
}
// every live entry whose span overlaps [lo, hi)
#define FOR_OVERLAP(lo_, hi_, i_) for (uint32_t i_ = lower((lo_) > g_maxlen ? (lo_) - g_maxlen : 0); i_ < g_n && g_ix[i_].lo < (hi_); i_++) if (g_ix[i_].hi > (lo_))

static int gpu_kind(const nvn_texdesc *d, VkFormat vf) { return (d->flags & (NVN_TEXTURE_FLAGS_COMPRESSIBLE | NVN_TEXTURE_FLAGS_IMAGE)) || vkn_fmt_is_depth(vf); }
static int same_bpb(int f1, int f2) { int w1 = 0, h1 = 0, w2 = 0, h2 = 0; const int a = nvn_fmt_bpb(f1, &w1, &h1), b = nvn_fmt_bpb(f2, &w2, &h2); return a && a == b && w1 == w2 && h1 == h2; }
static int cls_of(const aent *e, const etr_al_tex *t) {
    const uintptr_t lo = (uintptr_t)t->lo, hi = lo + t->size;
    if (e->lo == lo) {
        if (!memcmp(&e->d, &t->d, sizeof t->d)) return CL_EXACT;
        nvn_texdesc a = e->d, b = t->d; a.flags = b.flags = 0;
        if (!memcmp(&a, &b, sizeof a)) return CL_FLAGS;
        a.format = b.format = 0;
        if (!memcmp(&a, &b, sizeof a) && same_bpb(e->d.format, t->d.format)) return CL_FORMAT;
        return CL_SHAPE;
    }
    if (lo >= e->lo && hi <= e->hi) return CL_INSIDE;
    if (e->lo >= lo && e->hi <= hi) return CL_CONTAINS;
    return CL_CROSS;
}
static int same_vk_shape(const vkn_img_desc *o, const vkn_img_desc *n) {
    return o->type == n->type && o->w == n->w && o->h == n->h && o->d == n->d && o->layers == n->layers && o->levels == n->levels && o->samples == n->samples;
}
// [fast31] two 2D one-level textures of one format and sample count whose block-linear rows coincide (the same GOB pitch = bytes of a row
// rounded up to 64, the same block height): the smaller one is exactly the top-left sub-rectangle of the bigger in memory (Tegra X1 GOB
// addressing; work: 1280x720 R11G11B10 and 1272x716 coincide, 1264x711 does not: pitch 79 GOBs against 80). Labels only (the census).
static int sub_rect(const nvn_texdesc *a, const nvn_texdesc *b) {
    if (a->format != b->format || a->target != b->target || (a->target != 1 && a->target != 5) || a->samples != b->samples || (a->levels > 1) || (b->levels > 1)
        || ((a->flags ^ b->flags) & NVN_TEXTURE_FLAGS_LINEAR) || (a->flags & NVN_TEXTURE_FLAGS_LINEAR)) return 0;
    int bw = 1, bh = 1; const int bpb = nvn_fmt_bpb(a->format, &bw, &bh); if (!bpb || bw < 1) return 0;
    const uint32_t pa = ((a->width + (uint32_t)bw - 1) / (uint32_t)bw * (uint32_t)bpb + 63) / 64, pb = ((b->width + (uint32_t)bw - 1) / (uint32_t)bw * (uint32_t)bpb + 63) / 64;
    if (pa != pb) return 0;
    nvn_texlayout la, lb; nvn_tex_layout(a, &la); nvn_tex_layout(b, &lb);
    return la.tileH == lb.tileH;
}
static VkFormatFeatureFlags feats_for(VkImageUsageFlags u) {
    VkFormatFeatureFlags f = 0;
    if (u & VK_IMAGE_USAGE_SAMPLED_BIT) f |= VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if (u & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) f |= VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
    if (u & VK_IMAGE_USAGE_STORAGE_BIT) f |= VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
    return f;
}
// can t view / render E's image? KP_* (why not) or -1 = yes
static int share_why(const aent *e, const etr_al_tex *t) {
    if (!e->img) return KP_NOIMG;
    const vkn_img_desc *o = &e->img->d, *n = &t->id;
    if (!same_vk_shape(o, n) || ((n->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) && !(o->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT))) return KP_SHAPE;
    if (n->usage & ~o->usage) return KP_USAGE;
    if (n->format == o->format) return -1;
    if (t->sub || e->sub) return KP_SUB;
    if (vkn_fmt_is_compressed(n->format) || vkn_fmt_is_compressed(o->format) || vkn_fmt_is_depth(n->format) || vkn_fmt_is_depth(o->format) || !(o->flags & VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)) return KP_FMT;
    const VkFormatFeatureFlags need = feats_for(o->usage);
    if ((vkn_fmt_features(n->format) & need) != need) return KP_FEAT;
    return -1;
}
// a kept same-start pair whose images vkCmdCopyImage can copy (same shape; the same format, or uncompressed colour of one size class)
static int copyable(const aent *e, const etr_al_tex *t, vkn_img *mine) {
    if (!e->img || !mine || e->img == mine || !same_vk_shape(&e->img->d, &mine->d)) return 0;
    const VkFormat a = e->img->d.format, b = mine->d.format;
    if (a == b) return 1;
    if (vkn_fmt_is_depth(a) || vkn_fmt_is_depth(b)) return -1;   // depth <-> colour: no copy in Vulkan 1.0
    if (vkn_fmt_is_compressed(a) || vkn_fmt_is_compressed(b) || t->sub || e->sub) return 0;
    return same_bpb(e->d.format, t->d.format) ? 1 : 0;
}

// ---------------------------------------------------------------- creation / finalize
vkn_img *etr_vkn_alias_share(const etr_al_tex *t, VkFormat *fmt) {
    if (!t || !t->lo || !t->size) return NULL;
    atomic_fetch_add_explicit(&c_seen, 1, RLX);
    const uintptr_t lo = (uintptr_t)t->lo, hi = lo + t->size;
    const int tw = gpu_kind(&t->d, t->vf);
    vkn_img *got = NULL;
    pthread_mutex_lock(&g_mu);
    int best = CL_N, bi = -1; uint32_t pairs = 0;
    FOR_OVERLAP(lo, hi, i) {
        if (g_ix[i].obj == t->obj && g_ix[i].serial == t->serial) continue;
        pairs++;
        const int c = cls_of(&g_ix[i], t);
        if (c < best || (c == best && bi >= 0 && g_ix[i].img && !g_ix[bi].img)) { best = c; bi = (int)i; }
    }
    if (bi >= 0) {
        atomic_fetch_add_explicit(&c_over, 1, RLX); atomic_fetch_add_explicit(&c_pairs_seen, pairs, RLX);
        atomic_fetch_add_explicit(&c_cls[best][tw + g_ix[bi].w], 1, RLX);
        if (best == CL_SHAPE && sub_rect(&g_ix[bi].d, &t->d)) atomic_fetch_add_explicit(&c_subrect, 1, RLX);   // [fast31]
        if (best <= CL_FORMAT && t->has_id) {
            // the best partner for an image: any same-start entry whose image t can be (the newest first)
            int why = g_level > 0 ? KP_N : KP_OFF, pick = -1;
            for (uint32_t k = lower(lo); g_level > 0 && k < g_n && g_ix[k].lo == lo; k++) {
                if (g_ix[k].obj == t->obj && g_ix[k].serial == t->serial) continue;
                const int c = cls_of(&g_ix[k], t); if (c > CL_FORMAT) continue;
                const int w = share_why(&g_ix[k], t);
                if (w < 0) pick = (int)k; else if (why == KP_N || w < why) why = w;
            }
            if (pick >= 0) {
                aent *e = &g_ix[pick]; got = e->img; got->shares++;
                *fmt = t->id.format;
                const int c = cls_of(e, t);
                atomic_fetch_add_explicit(&c_share[c], 1, RLX);
                aent n; memset(&n, 0, sizeof n);
                n.lo = lo; n.hi = hi; n.obj = t->obj; n.serial = t->serial; n.img = got; n.d = t->d; n.vf = t->vf; n.sub = t->sub; n.w = (uint8_t)tw; n.shared = 1; n.saved = got->need;
                if (!ix_insert(&n)) atomic_fetch_add_explicit(&c_noidx, 1, RLX);
                atomic_fetch_add_explicit(&c_shared_live, 1, RLX); atomic_fetch_add_explicit(&c_saved, got->need, RLX);
            } else atomic_fetch_add_explicit(&c_keep[why == KP_N ? KP_OFF : why], 1, RLX);
        }
    }
    pthread_mutex_unlock(&g_mu);
    if (got && etr_vkn_ghost_tex) { const etr_gw_tex g = {t->obj, t->serial, t->lo, t->size, t->d, got}; etr_vkn_ghost_tex(ETR_GW_TEX_INIT, &g, 0); }   // [fast33]
    return got;
}
static void link_pair(vkn_img *a, vkn_img *b) {   // under g_mu
    for (uint32_t i = 0; i < g_npr; i++) if (g_pr[i].a == a && g_pr[i].b == b) return;
    if (g_npr >= PAIRS) { atomic_fetch_add_explicit(&c_links_lost, 1, RLX); return; }
    g_pr[g_npr++] = (apair){a, b}; __atomic_or_fetch(&a->alias, AL_CP, __ATOMIC_RELAXED);
}
void etr_vkn_alias_own(const etr_al_tex *t, vkn_img *img) {
    if (!t || !t->lo || !t->size) return;
    const uintptr_t lo = (uintptr_t)t->lo, hi = lo + t->size;
    aent n; memset(&n, 0, sizeof n);
    n.lo = lo; n.hi = hi; n.obj = t->obj; n.serial = t->serial; n.img = img; n.d = t->d; n.vf = t->vf; n.sub = t->sub; n.w = (uint8_t)gpu_kind(&t->d, t->vf);
    pthread_mutex_lock(&g_mu);
    if (g_level > 0 && img)   // kept same-start pairs of one Vulkan shape: copy links both ways
        for (uint32_t k = lower(lo); k < g_n && g_ix[k].lo == lo; k++) {
            if (cls_of(&g_ix[k], t) > CL_FORMAT) continue;
            if (vkn_img_grp_overlap(img, g_ix[k].img)) continue;   // [3.1] the same bytes already (shared target memory): nothing to copy
            const int c = copyable(&g_ix[k], t, img);
            if (c > 0) { link_pair(img, g_ix[k].img); link_pair(g_ix[k].img, img); atomic_fetch_add_explicit(&c_links, 1, RLX); }
            else if (c < 0) atomic_fetch_add_explicit(&c_copy_dc, 1, RLX);
        }
    if (!ix_insert(&n)) atomic_fetch_add_explicit(&c_noidx, 1, RLX);
    pthread_mutex_unlock(&g_mu);
    if (etr_vkn_ghost_tex) { const etr_gw_tex g = {t->obj, t->serial, t->lo, t->size, t->d, img}; etr_vkn_ghost_tex(ETR_GW_TEX_INIT, &g, 0); }   // [fast33]
}
int etr_vkn_alias_drop(const void *obj, uint64_t serial, const void *lo, vkn_img *img) {
    pthread_mutex_lock(&g_mu);
    const int i = g_ix ? ix_find(obj, serial, (uintptr_t)lo, lo != NULL) : -1;
    etr_gw_tex gw; int gwh = 0;   // [fast33] the ghost watch hears of it after the unlock
    if (i >= 0 && etr_vkn_ghost_tex) { gw = (etr_gw_tex){obj, serial, (const uint8_t *)g_ix[i].lo, g_ix[i].hi - g_ix[i].lo, g_ix[i].d, img}; gwh = 1; }
    if (i >= 0) {
        if (g_ix[i].shared) { atomic_fetch_sub_explicit(&c_shared_live, 1, RLX); atomic_fetch_sub_explicit(&c_saved, g_ix[i].saved, RLX); }
        memmove(g_ix + i, g_ix + i + 1, sizeof *g_ix * (g_n - (uint32_t)i - 1)); g_n--;
    }
    int last = 1;
    if (img && img->shares) { img->shares--; last = 0; }
    if (img && last && (img->alias & AL_CP)) {   // its copy links go with it
        uint32_t k = 0; for (uint32_t j = 0; j < g_npr; j++) if (g_pr[j].a != img && g_pr[j].b != img) g_pr[k++] = g_pr[j];
        g_npr = k;
    }
    pthread_mutex_unlock(&g_mu);
    if (gwh) etr_vkn_ghost_tex(ETR_GW_TEX_FINI, &gw, 0);
    return last;
}

// ---------------------------------------------------------------- the copies (vkn_rpass written hook)
enum { ANY_READ = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INPUT_ATTACHMENT_READ_BIT,
       ANY_WRITE = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT };
static VkImageMemoryBarrier bar(vkn_img *im, VkImageLayout from, VkImageLayout to, VkAccessFlags sa, VkAccessFlags da) {
    return (VkImageMemoryBarrier){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = sa, .dstAccessMask = da, .oldLayout = from, .newLayout = to,
                                  .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im->img,
                                  .subresourceRange = {vkn_rp_aspects(im->d.format), 0, im->d.levels, 0, im->d.layers}};
}
static __thread uint32_t t_copy_ctx;   // [fast31] the context whose pass / clear the written hook serves
static void copy_img(VkCommandBuffer cb, vkn_img *a, vkn_img *b) {
    const VkImageLayout ra = vkn_rp_rest(a), rb = vkn_rp_rest(b);
    VkImageMemoryBarrier pre[2] = {bar(a, ra, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ANY_WRITE, VK_ACCESS_TRANSFER_READ_BIT),
                                   bar(b, rb, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, ANY_READ | ANY_WRITE, VK_ACCESS_TRANSFER_WRITE_BIT)};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, pre);
    VkImageCopy rg[16]; uint32_t nr = 0; uint64_t bytes = 0;
    const VkImageAspectFlags as = vkn_rp_aspects(a->d.format) & vkn_rp_aspects(b->d.format);
    for (uint32_t l = 0; l < a->d.levels && nr < 16; l++) {
        const uint32_t w = a->d.w >> l ? a->d.w >> l : 1, h = a->d.h >> l ? a->d.h >> l : 1, d = a->d.d >> l ? a->d.d >> l : 1;
        rg[nr++] = (VkImageCopy){{as, l, 0, a->d.layers}, {0, 0, 0}, {as, l, 0, b->d.layers}, {0, 0, 0}, {w, h, d}};
        bytes += (uint64_t)w * h * d * a->d.layers;
    }
    vkCmdCopyImage(cb, a->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, nr, rg);
    VkImageMemoryBarrier post[2] = {bar(a, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, ra, VK_ACCESS_TRANSFER_READ_BIT, ANY_READ | ANY_WRITE),
                                    bar(b, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, rb, VK_ACCESS_TRANSFER_WRITE_BIT, ANY_READ | ANY_WRITE)};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 2, post);
    if (!__atomic_load_n(&b->gpu_written, __ATOMIC_RELAXED)) __atomic_store_n(&b->gpu_written, 1, __ATOMIC_RELAXED);
    vkn_img_stamp_by(b, (int)t_copy_ctx, VKN_WK_COPY);
    atomic_fetch_add_explicit(&c_copies, 1, RLX); atomic_fetch_add_explicit(&c_copy_bytes, bytes, RLX);   // (texels: the line says MB at 4 bytes)
}
void etr_vkn_alias_written(VkCommandBuffer cb, uint32_t ctx, vkn_img *const *imgs, uint32_t n) {
    t_copy_ctx = ctx;
    if (etr_vkn_rtalias_written) etr_vkn_rtalias_written(ctx, imgs, n);   // [3.1 29.11]
    if (etr_vkn_ghost_img) for (uint32_t i = 0; i < n; i++)   // [fast33] a pass / clear wrote an image over the ghost's watched storage
        if (imgs[i] && (__atomic_load_n(&imgs[i]->alias, __ATOMIC_RELAXED) & ETR_GW_BIT)) etr_vkn_ghost_img(imgs[i], (int)ctx, __atomic_load_n(&imgs[i]->wkind, __ATOMIC_RELAXED));
    if (!cb || g_level <= 0) return;
    for (uint32_t i = 0; i < n; i++) {
        vkn_img *a = imgs[i];
        if (!a || !(__atomic_load_n(&a->alias, __ATOMIC_RELAXED) & AL_CP)) continue;
        pthread_mutex_lock(&g_mu);
        for (uint32_t k = 0; k < g_npr; k++) {
            if (g_pr[k].a != a) continue;
            vkn_img *b = g_pr[k].b; int dup = 0;
            for (uint32_t j = 0; j < i && !dup; j++) dup = imgs[j] == b;   // both written by this pass: nothing to carry
            if (dup) continue;
            if (!a->bound || !b->bound || vkn_rp_use(b)) { atomic_fetch_add_explicit(&c_copy_skip, 1, RLX); continue; }
            copy_img(cb, a, b);
        }
        pthread_mutex_unlock(&g_mu);
    }
}

// ---------------------------------------------------------------- the stale census's partner note, the census
// [fast31] Every live texture over (or inside, or crossing) the storage of im, the WRITTEN ones first (newest write first, with the context
// and the kind of the write: pass / clear / storage by a draw or a dispatch / alias copy), then the never-written ones; and im's own last
// writer. This names the object the game writes that memory through, whatever its shape or format.
static const char *const k_ctxn[13] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                       "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
static const char *const k_wk[VKN_WK_N] = {"?", "pass", "clear", "storage (draw)", "storage (dispatch)", "alias copy"};
static const char *ctxn(uint8_t c) { return c && c <= 13 ? k_ctxn[c - 1] : c ? "ctx?" : "?"; }
enum { NOTE_SCAN = 512 };
int etr_vkn_alias_note(const vkn_img *im, char *buf, size_t n) {
    if (!im || !buf || n < 2) return 0;
    buf[0] = 0; int k = 0;
#define APP(...) do { const int w_ = snprintf(buf + k, n - (size_t)k, __VA_ARGS__); if (w_ > 0) k += w_; if (k > (int)n - 1) k = (int)n - 1; } while (0)
    const uint32_t now = vkn_img_frame() + 1;
    { const uint32_t lw = __atomic_load_n(&im->last_write, __ATOMIC_RELAXED);
      if (lw) APP(" [last written by %s %s]", ctxn(__atomic_load_n(&im->wctx, __ATOMIC_RELAXED)), k_wk[__atomic_load_n(&im->wkind, __ATOMIC_RELAXED) % VKN_WK_N]); }
    pthread_mutex_lock(&g_mu);
    int me = -1, shared = 0;
    for (uint32_t i = 0; i < g_n; i++) if (g_ix[i].img == im) { if (me < 0) me = (int)i; shared++; }
    if (me >= 0) {
        const aent *m = &g_ix[me];
        if (shared > 1) APP(" [image of %d textures]", shared);
        // the partners (other images), newest write first
        uint32_t idx[NOTE_SCAN], lws[NOTE_SCAN]; int np = 0, total = 0, written = 0;
        FOR_OVERLAP(m->lo, m->hi, i) {
            if (g_ix[i].img == im) continue;
            total++;
            const uint32_t lw = g_ix[i].img ? __atomic_load_n(&g_ix[i].img->last_write, __ATOMIC_RELAXED) : 0;
            if (lw) written++;
            if (np < NOTE_SCAN) { int j = np++; while (j > 0 && lws[j - 1] < lw) { idx[j] = idx[j - 1]; lws[j] = lws[j - 1]; j--; } idx[j] = i; lws[j] = lw; }
        }
        if (total) {
            APP(" [storage partners %d, written %d", total, written);
            for (int j = 0; j < np && j < NOTE_PARTNERS + 1; j++) {
                const aent *o = &g_ix[idx[j]]; etr_al_tex tt; memset(&tt, 0, sizeof tt); tt.lo = (const uint8_t *)o->lo; tt.size = o->hi - o->lo; tt.d = o->d;   // (the partner's class against im: "inside" = the partner lies inside im's storage)
                char age[96];
                if (lws[j]) snprintf(age, sizeof age, "%u frames ago by %s %s", now - lws[j], ctxn(__atomic_load_n(&o->img->wctx, __ATOMIC_RELAXED)),
                                     k_wk[__atomic_load_n(&o->img->wkind, __ATOMIC_RELAXED) % VKN_WK_N]);
                else snprintf(age, sizeof age, "never");
                    APP("; #%llu (%s%s, nvn fmt %#x flags %#x %ux%ux%u, at %+lld, written %s)", (unsigned long long)o->serial, k_cls[cls_of(m, &tt)],
                    cls_of(m, &tt) == CL_SHAPE ? (sub_rect(&o->d, &m->d) ? ", same rows (sub-rectangle)" : ", other rows") : "", o->d.format, o->d.flags,
                    o->d.width, o->d.height, o->d.depth, (long long)((int64_t)o->lo - (int64_t)m->lo), age);
            }
            APP("%s]", np > NOTE_PARTNERS + 1 ? "; more" : "");
        }
    }
    pthread_mutex_unlock(&g_mu);
#undef APP
    return k;
}
// [fast33] The ghost watch: every live texture over [lo, lo + size) - its image gets `bit` (vkn_img.alias), and buf lists them (serial, class,
// description, offset, image, last write). Returns how many.
int etr_vkn_alias_mark(const void *lo_, uint64_t size, uint8_t bit, char *buf, size_t n) {
    if (!lo_ || !size || !buf || n < 2) return 0;
    buf[0] = 0; int k = 0, cnt = 0;
    const uintptr_t lo = (uintptr_t)lo_, hi = lo + size; const uint32_t now = vkn_img_frame() + 1;
    pthread_mutex_lock(&g_mu);
    if (g_ix) FOR_OVERLAP(lo, hi, i) {
        const aent *o = &g_ix[i]; cnt++;
        if (o->img) __atomic_or_fetch(&o->img->alias, bit, __ATOMIC_RELAXED);
        if (k < (int)n - 200) {
            const uint32_t lw = o->img ? __atomic_load_n(&o->img->last_write, __ATOMIC_RELAXED) : 0;
            char age[40]; if (lw) snprintf(age, sizeof age, "%u frames ago", now - lw); else snprintf(age, sizeof age, "never");
            const int w_ = snprintf(buf + k, n - (size_t)k, " #%llx (nvn fmt %#x flags %#x %ux%ux%u, %+lld, %#llx bytes, image #%llx%s, written %s)", (unsigned long long)o->serial,
                                    o->d.format, o->d.flags, o->d.width, o->d.height, o->d.depth, (long long)((int64_t)o->lo - (int64_t)lo), (unsigned long long)(o->hi - o->lo),
                                    (unsigned long long)(o->img ? o->img->tag : 0), o->shared ? " shared" : "", age);
            if (w_ > 0) k += w_;
            if (k > (int)n - 1) k = (int)n - 1;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return cnt;
}
uint64_t etr_vkn_alias_stat(const char *s) {
    if (!strcmp(s, "seen")) return atomic_load(&c_seen);
    if (!strcmp(s, "over")) return atomic_load(&c_over);
    if (!strcmp(s, "exact")) return atomic_load(&c_share[CL_EXACT]);
    if (!strcmp(s, "flags")) return atomic_load(&c_share[CL_FLAGS]);
    if (!strcmp(s, "format")) return atomic_load(&c_share[CL_FORMAT]);
    if (!strcmp(s, "kept_usage")) return atomic_load(&c_keep[KP_USAGE]);
    if (!strcmp(s, "kept_off")) return atomic_load(&c_keep[KP_OFF]);
    if (!strcmp(s, "links")) return atomic_load(&c_links);
    if (!strcmp(s, "copies")) return atomic_load(&c_copies);
    if (!strcmp(s, "copy_skip")) return atomic_load(&c_copy_skip);
    if (!strcmp(s, "dc")) return atomic_load(&c_copy_dc);
    if (!strcmp(s, "subrect")) return atomic_load(&c_subrect);
    if (!strcmp(s, "shared_live")) return atomic_load(&c_shared_live);
    if (!strcmp(s, "entries")) { pthread_mutex_lock(&g_mu); const uint64_t v = g_n; pthread_mutex_unlock(&g_mu); return v; }
    if (!strcmp(s, "pairs")) { pthread_mutex_lock(&g_mu); const uint64_t v = g_npr; pthread_mutex_unlock(&g_mu); return v; }
    for (int c = 0; c < CL_N; c++) { char nm[16]; snprintf(nm, sizeof nm, "cls%d", c); if (!strcmp(s, nm)) return atomic_load(&c_cls[c][0]) + atomic_load(&c_cls[c][1]) + atomic_load(&c_cls[c][2]); }
    return 0;
}
void etr_vkn_alias_census(void) {
    if (g_level < 0) return;
    static uint64_t last;
    const uint64_t key = atomic_load(&c_seen) * 31 + atomic_load(&c_over) * 7 + atomic_load(&c_copies) * 3 + atomic_load(&c_shared_live);
    if (key == last) return;
    last = key;
    char b[1400]; int k = 0;
    for (int c = 0; c < CL_N; c++)
        k += snprintf(b + k, sizeof b - (size_t)k, "%s%s %llu/%llu/%llu", c ? ", " : "", k_cls[c], (unsigned long long)atomic_load(&c_cls[c][2]),
                      (unsigned long long)atomic_load(&c_cls[c][1]), (unsigned long long)atomic_load(&c_cls[c][0]));
    char kb[400]; int kk = 0;
    for (int r = 0; r < KP_N; r++) { const uint64_t v = atomic_load(&c_keep[r]); if (v) kk += snprintf(kb + kk, sizeof kb - (size_t)kk, "%s%s %llu", kk ? ", " : "", k_kp[r], (unsigned long long)v); }
    if (!kk) snprintf(kb, sizeof kb, "none");
    pthread_mutex_lock(&g_mu); const uint32_t ents = g_n, prs = g_npr; pthread_mutex_unlock(&g_mu);
    const uint64_t over = atomic_load(&c_over), sh = atomic_load(&c_share[0]) + atomic_load(&c_share[1]) + atomic_load(&c_share[2]);
    LOG("[vkn] alias [С4/1 fast30] (DM_VK_NATIVE_ALIAS=%d): creations over live storage %llu of %llu (overlapping pairs %llu); by best class, target-target / "
        "target-sampled / sampled-sampled: %s (other shape with the same block rows = a sub-rectangle in memory: %llu); ONE image shared: %llu (same description %llu, flags only %llu, other format %llu; live now %llu textures, "
        "%.1f MB not allocated); own image kept: %s; copy links made %llu (live pairs %u, lost %llu), copies %llu (%.1f MB at 4 bytes a texel), skipped %llu, "
        "depth<->colour not copied %llu; storage-image writes not followed; memory aliasing of targets: the rtalias [3.1] line; index %u entries (lost %llu)",
        g_level > 0, (unsigned long long)over, (unsigned long long)atomic_load(&c_seen), (unsigned long long)atomic_load(&c_pairs_seen), b, (unsigned long long)atomic_load(&c_subrect), (unsigned long long)sh,
        (unsigned long long)atomic_load(&c_share[0]), (unsigned long long)atomic_load(&c_share[1]), (unsigned long long)atomic_load(&c_share[2]),
        (unsigned long long)atomic_load(&c_shared_live), atomic_load(&c_saved) / 1048576.0, kb, (unsigned long long)atomic_load(&c_links), prs,
        (unsigned long long)atomic_load(&c_links_lost), (unsigned long long)atomic_load(&c_copies), atomic_load(&c_copy_bytes) * 4.0 / 1048576.0,
        (unsigned long long)atomic_load(&c_copy_skip), (unsigned long long)atomic_load(&c_copy_dc), ents, (unsigned long long)atomic_load(&c_noidx));
}
#endif
