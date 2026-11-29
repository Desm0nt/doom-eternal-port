// [ETERNAL route B 3.1 29.11] Render targets over shared memory, as NVN pool storage (hle_etr_vkn_rtalias.h has the switch and the why).
//
// The rule. A GROUP is one memory range of ours (vkn_heap.h vkn_grp) standing for a run [lo, hi) of the engine's storage: it is made by the
// first eligible target over storage no group covers, hi = lo + that image's size (vkGetImageMemoryRequirements); every later eligible target
// whose image fits inside [lo, hi) is bound at (its storage - lo). So in storage-address terms an image occupies [storage, storage + its
// size): two images of a group share bytes only where those ranges meet. That is allowed only when their engine storage ranges [storage,
// storage + storage size) meet too (they alias on the Switch); an image that would share bytes with a texture it does not overlap on the
// Switch keeps its own memory (counted). A target overlapping a group without fitting inside it, or two groups, keeps its own memory too. The
// dynamic-resolution rows are made largest first (#299 1280x720, #300 1272x716, #301 1264x711 ... of the census), so a row is one group of
// the largest one's size.
//
// Why not the pool's own memory (vkBindImageMemory into the NVN pool's VkDeviceMemory at the storage offset): the pool memory is allocated
// exportable as a dma-buf (DM_VK_NATIVE_POOL_EXPORT=1 - Vulkan then requires the image to be created as an external one, VUID-vkBindImageMemory-
// memory-02728, which changes how Turnip lays it out), it is host-visible cached IO-coherent memory (render targets would go through the CPU
// cache snooping), and it holds the engine's own bytes (the storage the census fallback and the fills read). The group gives the same sharing
// between targets without touching the engine's storage, and costs what the Switch's targets cost: the largest of each run.
//
// What changes in content (Vulkan memory aliasing = the Switch's storage sharing): an image read after another image of its group wrote its
// bytes sees undefined content - the Switch sees the other texture's bytes reinterpreted, equally meaningless; the engine only reads a target
// through the texture it wrote it with. Two of ours keep the old answers:
//   - the first-use zero fill (vkn_rpass vkn_rp_use) runs only while the bytes are fresh: once another image over them is in use, the first
//     use only enters the resting layout (vkn_img_grp_inited_other) - zeroing would wipe the live image's content, which the Switch never does;
//   - LOADCLEAR clears only the newest writer of the bytes (hle_etr_vkn_loadclr.c asks vkn_img_grp_newer): an older image over them was
//     overwritten already (its menu picture is gone, as on the Switch), clearing it would wipe what the newer one holds now.
// Not changed: the resting layouts (2.4) - an image keeps its layout when another one writes its bytes. Vulkan asks for a transition from
// UNDEFINED there; on Turnip a colour image's layout is no state in memory (UBWC flags are bytes of the image, garbage in = garbage out, as on
// the Switch), so this is legal in effect; depth stays out by default (Turnip's LRZ state lives in the image's memory).
// Index: groups sorted by lo, disjoint (a new group never overlaps one); members per group (the textures in it, for the overlap rule). One lock,
// taken under no other lock of ours; vkn_heap takes its own inside.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "hle_etr_vkn_rtalias.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
enum { R_OFF, R_KIND, R_PTYPE, R_DEPTH, R_FIT, R_SWITCH, R_BIND, R_NOMEM, R_N };
static const char *const k_r[R_N] = {"switch off", "not a target", "pool type", "depth (DM_VK_NATIVE_RTALIAS_DEPTH=0)", "does not fit inside one group",
                                     "would share bytes the Switch does not share", "alignment / memory type", "no group memory"};
typedef struct { const void *obj; uint64_t serial; uintptr_t lo, st_hi, vk_hi; } member;
typedef struct { uintptr_t lo, hi; vkn_grp *g; member *m; uint32_t n, cap, peak; uint32_t fmt0, use0; } group;   // [4.3 29.11] fmt0 / use0: the first image's format and usage
static group *g_gr; static uint32_t g_ng, g_capg;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_level = -1, g_depth; static uint32_t g_types = 0x8;
static _Atomic uint64_t c_seen, c_placed, c_founded, c_joined, c_dropped, c_r[R_N], c_sw_same, c_sw_later, c_red;

int etr_vkn_rtalias_level(void) { return g_level > 0 ? g_level : 0; }
int etr_vkn_rtalias_install(int native) {
    if (g_level >= 0) return g_level;
    const char *e = getenv("DM_VK_NATIVE_RTALIAS"), *d = getenv("DM_VK_NATIVE_RTALIAS_DEPTH"), *t = getenv("DM_VK_NATIVE_RTALIAS_TYPES");
    g_level = e && *e ? atoi(e) : native ? 1 : 0; if (g_level < 0 || g_level > 2) g_level = 1;
    g_depth = d && *d ? atoi(d) != 0 : 0;
    if (t && *t) g_types = (uint32_t)strtoul(t, NULL, 0) & 0x3ff;
    LOG("[vkn] rtalias [3.1 29.11]: DM_VK_NATIVE_RTALIAS=%d (%s), depth targets %s (DM_VK_NATIVE_RTALIAS_DEPTH), pool types %#x", g_level,
        g_level ? "render targets over the same engine storage share one memory range, as NVN pool storage; the rest own memory" : "own memory for every image",
        g_depth ? "too" : "not", g_types);
    return g_level;
}
void etr_vkn_rtalias_test_reset(int level, int depth, uint32_t types) {
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; i < g_ng; i++) { free(g_gr[i].m); vkn_grp_release(g_gr[i].g); }
    free(g_gr); g_gr = NULL; g_ng = g_capg = 0;
    pthread_mutex_unlock(&g_mu);
    g_level = level; g_depth = depth; g_types = types;
    atomic_store(&c_seen, 0); atomic_store(&c_placed, 0); atomic_store(&c_founded, 0); atomic_store(&c_joined, 0); atomic_store(&c_dropped, 0);
    for (int i = 0; i < R_N; i++) atomic_store(&c_r[i], 0);
    atomic_store(&c_sw_same, 0); atomic_store(&c_sw_later, 0); atomic_store(&c_red, 0);
}

// ---------------------------------------------------------------- the index (under g_mu)
static uint32_t first_hi_above(uintptr_t a) { uint32_t l = 0, h = g_ng; while (l < h) { const uint32_t m = (l + h) / 2; if (g_gr[m].hi <= a) l = m + 1; else h = m; } return l; }
static int containing(uintptr_t a) { const uint32_t i = first_hi_above(a); return i < g_ng && g_gr[i].lo <= a ? (int)i : -1; }
static int add_member(group *gr, const member *m) {
    if (gr->n == gr->cap) { const uint32_t nc = gr->cap ? gr->cap * 2 : 8; member *n = realloc(gr->m, sizeof *n * nc); if (!n) return -1; gr->m = n; gr->cap = nc; }
    gr->m[gr->n++] = *m; if (gr->n > gr->peak) gr->peak = gr->n;
    return 0;
}
static group *group_insert(uintptr_t lo, uintptr_t hi, vkn_grp *g) {
    if (g_ng == g_capg) { const uint32_t nc = g_capg ? g_capg * 2 : 1024; group *n = realloc(g_gr, sizeof *n * nc); if (!n) return NULL; g_gr = n; g_capg = nc; }
    const uint32_t i = first_hi_above(lo);
    memmove(g_gr + i + 1, g_gr + i, sizeof *g_gr * (g_ng - i)); g_ng++;
    memset(&g_gr[i], 0, sizeof g_gr[i]); g_gr[i].lo = lo; g_gr[i].hi = hi; g_gr[i].g = g;
    return &g_gr[i];
}

// ---------------------------------------------------------------- placement
static int eligible(const etr_al_tex *t, int ptype, const vkn_img *im) {
    if (g_level <= 0) return R_OFF;
    const VkImageUsageFlags u = im->d.usage;
    const int depth = vkn_fmt_is_depth(im->d.format) != 0 || (u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
    if (!depth && !(u & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_STORAGE_BIT))) return R_KIND;
    const int pb = ptype >= 0 && ptype <= 8 ? ptype : 9;   // bit 8 virtual, bit 9 unknown
    if (!((g_types >> pb) & 1)) return R_PTYPE;
    if (depth && !g_depth) return R_DEPTH;
    (void)t; return -1;
}
int etr_vkn_rtalias_place(const etr_al_tex *t, int ptype, vkn_img *im) {
    if (!t || !im || !t->lo || !t->size || im->bound || g_level <= 0) return 0;
    atomic_fetch_add_explicit(&c_seen, 1, RLX);
    int why = eligible(t, ptype, im);
    if (why >= 0) { atomic_fetch_add_explicit(&c_r[why], 1, RLX); return 0; }
    const uintptr_t lo = (uintptr_t)t->lo, st_hi = lo + t->size, vk_hi = lo + im->need;
    const member me = {t->obj, t->serial, lo, st_hi, vk_hi};
    int ok = 0;
    pthread_mutex_lock(&g_mu);
    const uint32_t i = first_hi_above(lo);
    const int hits = i < g_ng && g_gr[i].lo < vk_hi;             // a group overlapping [lo, vk_hi)
    const int two = hits && i + 1 < g_ng && g_gr[i + 1].lo < vk_hi;
    if (!hits) {   // a new group of this image's size
        const char *w = NULL;
        vkn_grp *g = vkn_grp_create(im->need, im->align, im->type_bits, im->tag, &w);
        group *gr = g ? group_insert(lo, vk_hi, g) : NULL;
        if (gr) { gr->fmt0 = (uint32_t)im->d.format; gr->use0 = (uint32_t)im->d.usage; }
        if (!gr || add_member(gr, &me) || !vkn_img_bind_grp(im, g, 0, &w)) {
            why = gr && gr->n ? R_BIND : R_NOMEM;
            if (gr) { free(gr->m); memmove(gr, gr + 1, sizeof *g_gr * (size_t)(g_gr + g_ng - gr - 1)); g_ng--; }
            vkn_grp_release(g);
        } else { ok = 1; atomic_fetch_add_explicit(&c_founded, 1, RLX); }
    } else if (two || lo < g_gr[i].lo || vk_hi > g_gr[i].hi) why = R_FIT;
    else {
        group *gr = &g_gr[i];
        for (uint32_t k = 0; k < gr->n && why < 0; k++) {
            const member *m = &gr->m[k];
            if (m->lo < vk_hi && lo < m->vk_hi && !(m->lo < st_hi && lo < m->st_hi)) why = R_SWITCH;   // bytes shared here, storage not shared there
        }
        const char *w = NULL;
        if (why < 0 && !vkn_img_bind_grp(im, gr->g, lo - gr->lo, &w)) why = R_BIND;
        if (why < 0) { add_member(gr, &me); ok = 1; atomic_fetch_add_explicit(&c_joined, 1, RLX); }
    }
    pthread_mutex_unlock(&g_mu);
    if (ok) atomic_fetch_add_explicit(&c_placed, 1, RLX);
    else if (why >= 0) atomic_fetch_add_explicit(&c_r[why], 1, RLX);
    return ok;
}
// [4.3 29.11] the first image of the group that starts exactly at lo (a row of dynamic-resolution steps of one target): its format and usage
int etr_vkn_rtalias_start_usage(const void *lo, uint32_t *vk_format, uint32_t *usage) {
    if (g_level <= 0 || !lo) return -1;
    int rc = -1;
    pthread_mutex_lock(&g_mu);
    const int i = g_gr ? containing((uintptr_t)lo) : -1;
    if (i >= 0 && g_gr[i].lo == (uintptr_t)lo) { if (vk_format) *vk_format = g_gr[i].fmt0; if (usage) *usage = g_gr[i].use0; rc = 0; }
    pthread_mutex_unlock(&g_mu);
    return rc;
}
void etr_vkn_rtalias_join(const etr_al_tex *t, vkn_img *im) {
    if (!t || !im || !im->grp || !t->lo || g_level <= 0) return;
    const uintptr_t lo = (uintptr_t)t->lo; const member me = {t->obj, t->serial, lo, lo + t->size, lo + im->need};
    pthread_mutex_lock(&g_mu);
    const int i = containing(lo);
    if (i >= 0 && g_gr[i].g == im->grp) add_member(&g_gr[i], &me);
    pthread_mutex_unlock(&g_mu);
}
void etr_vkn_rtalias_drop(const void *obj, uint64_t serial, const void *storage) {
    if (g_level <= 0 || !storage) return;
    vkn_grp *gone = NULL;
    pthread_mutex_lock(&g_mu);
    const int i = g_gr ? containing((uintptr_t)storage) : -1;
    if (i >= 0) {
        group *gr = &g_gr[i];
        for (uint32_t k = 0; k < gr->n; k++) if (gr->m[k].obj == obj && gr->m[k].serial == serial && gr->m[k].lo == (uintptr_t)storage) {
            gr->m[k] = gr->m[--gr->n]; atomic_fetch_add_explicit(&c_dropped, 1, RLX); break;
        }
        if (!gr->n) { gone = gr->g; free(gr->m); memmove(gr, gr + 1, sizeof *g_gr * (g_ng - (uint32_t)i - 1)); g_ng--; }   // the storage is free again: a new target there gets a new group
    }
    pthread_mutex_unlock(&g_mu);
    if (gone) vkn_grp_release(gone);   // (its memory goes with the last of its images, after their grace)
}

// ---------------------------------------------------------------- writes (the census of alias switches)
void etr_vkn_rtalias_written(uint32_t ctx, vkn_img *const *imgs, uint32_t n) {
    if (g_level <= 0) return;
    const uint32_t now = vkn_img_frame() + 1;
    for (uint32_t i = 0; i < n; i++) {
        vkn_img *im = imgs[i]; if (!im || !im->grp) continue;
        uint64_t pt = 0; uint32_t pf = 0;
        if (!vkn_grp_note_write(im, now, &pt, &pf)) continue;
        const int same = pf == now;
        atomic_fetch_add_explicit(same ? &c_sw_same : &c_sw_later, 1, RLX);
        if (g_level >= 2 && same && atomic_fetch_add_explicit(&c_red, 1, RLX) < 16)
            LOG(RED "[vkn] rtalias [3.1]: #%llx %ux%u fmt %d written by context %u in frame %u after #%llx wrote the same bytes in this frame (an alias used twice in one frame)",
                (unsigned long long)im->tag, im->d.w, im->d.h, (int)im->d.format, ctx, now - 1, (unsigned long long)pt);
    }
}

// ---------------------------------------------------------------- the census
uint64_t etr_vkn_rtalias_stat(const char *s) {
    if (!strcmp(s, "seen")) return atomic_load(&c_seen);
    if (!strcmp(s, "placed")) return atomic_load(&c_placed);
    if (!strcmp(s, "founded")) return atomic_load(&c_founded);
    if (!strcmp(s, "joined")) return atomic_load(&c_joined);
    if (!strcmp(s, "dropped")) return atomic_load(&c_dropped);
    if (!strcmp(s, "sw_same")) return atomic_load(&c_sw_same);
    if (!strcmp(s, "sw_later")) return atomic_load(&c_sw_later);
    if (!strcmp(s, "groups")) { pthread_mutex_lock(&g_mu); const uint64_t v = g_ng; pthread_mutex_unlock(&g_mu); return v; }
    if (!strcmp(s, "members")) { pthread_mutex_lock(&g_mu); uint64_t v = 0; for (uint32_t i = 0; i < g_ng; i++) v += g_gr[i].n; pthread_mutex_unlock(&g_mu); return v; }
    static const char *const nm[R_N] = {"r_off", "r_kind", "r_ptype", "r_depth", "r_fit", "r_switch", "r_bind", "r_nomem"};
    for (int i = 0; i < R_N; i++) if (!strcmp(s, nm[i])) return atomic_load(&c_r[i]);
    return 0;
}
void etr_vkn_rtalias_census(void) {
    if (g_level < 0) return;
    vkn_heap_stats hs; vkn_heap_stats_get(&hs);
    static uint64_t last;
    const uint64_t key = atomic_load(&c_seen) * 31 + atomic_load(&c_dropped) * 7 + atomic_load(&c_sw_same) * 3 + atomic_load(&c_sw_later) + hs.grp_imgs * 5 + hs.grp_live * 11;
    if (key == last) return;
    last = key;
    uint32_t ng = 0, big = 0; uint64_t mem = 0;
    pthread_mutex_lock(&g_mu); ng = g_ng; for (uint32_t i = 0; i < g_ng; i++) { if (g_gr[i].peak > big) big = g_gr[i].peak; mem += vkn_grp_size(g_gr[i].g); } pthread_mutex_unlock(&g_mu);
    char rb[600]; int k = 0; uint64_t own = 0;
    for (int r = 1; r < R_N; r++) { const uint64_t v = atomic_load(&c_r[r]); own += v; if (v) k += snprintf(rb + k, sizeof rb - (size_t)k, "%s%s %llu", k ? ", " : "", k_r[r], (unsigned long long)v); }
    if (!k) snprintf(rb, sizeof rb, "none");
    const double saved = hs.grp_img_need > hs.grp_bytes ? (hs.grp_img_need - hs.grp_bytes) / 1048576.0 : 0.0;
    LOG("[vkn] rtalias [3.1] (DM_VK_NATIVE_RTALIAS=%d, depth %d): images on shared target memory %llu (alone they would take %.1f MB) in %llu groups = %.1f MB "
        "(indexed %u groups %.1f MB, largest %u textures), saved %.1f MB; placed %llu (groups made %llu, joined %llu), own memory %llu (%s); first uses without the zero fill "
        "(bytes already in use) %llu; writes over another image's bytes: in its frame %llu, in a later frame %llu; image memory now %.1f MB (all images alone %.1f MB)",
        g_level, g_depth, (unsigned long long)hs.grp_imgs, hs.grp_img_need / 1048576.0, (unsigned long long)hs.grp_live, hs.grp_bytes / 1048576.0, ng, mem / 1048576.0, big, saved,
        (unsigned long long)atomic_load(&c_placed), (unsigned long long)atomic_load(&c_founded), (unsigned long long)atomic_load(&c_joined), (unsigned long long)own, rb,
        (unsigned long long)hs.grp_nozero, (unsigned long long)atomic_load(&c_sw_same), (unsigned long long)atomic_load(&c_sw_later), hs.bound_bytes / 1048576.0, hs.need_bytes / 1048576.0);
}
#endif
