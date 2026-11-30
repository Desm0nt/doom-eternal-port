// [ETERNAL route B, 5.4а 30.11] Census for merging the level's static geometry (what and why: hle_etr_vkn_smerge.h,
// work/staticmerge-study/NOTES.md). The engine's render world is a set of persistent per-entity / per-surface tables; the LOD job
// (hle_etr_vkn_lod.c notes its parameter block P) walks the visible entities. What the image does (main.raw of update v983040, capstone):
//   - world = *(P[0] + 0x30); visible entities = the u32 list P[2], count (int)P[4] (the LOD job's output; 0x33223f0);
//   - entity i: flags u64 [world+0xa8][i]: its surfaces idx = (flags >> 44 & 0x3ffff) + k, k < (flags >> 32 & 0xfff) (0x331f464 ubfx #32,#12;
//     0x331f568 lsr #44 + k); level of detail u8 [world+0x48][i]; levels mask *[world+0x120][i] (null = LOD0 only);
//   - surface idx: descriptor 12 bytes [world+0x23f0] + 12 idx, its draws (pieces) n = u32 [+8] >> 4 & 0xff (0x331f548; r0 bits 52..59 of the
//     list entry); geometry [[world+0x2480] + 40 idx + 8 lod] = n pieces of 0x148 bytes (vertex pool u16 +0x3c, offsets u32 +0x30 / i32 +4,
//     index pool u16 +0x84, offsets u32 +0x78 / i32 +0x4c, indices u32 +0xc4, vertices i32 +0xc8, stream offsets +0xf4: hle_etr_vkn_wrap.c);
//     the pass records 12 bytes {program word (program << 22 | vertex format << 10), block a >> 8, block b >> 8} at [world+0x24b0] + 12 idx
//     (the pre-pass loop's e24, hle_etr_vkn_loop_pre.c) and [world+0x2498] + 12 idx (the shading loop's table k5 = 0,
//     hle_etr_vkn_loop_shade.c); occlusion slot i32 [world+0x2528] + 12 idx (-1 = none).
// Every 10 s (census thread) one walk of the last P: groups by program + mesh, the blocks' span, the contents of the pre-pass block a
// (128 bytes, read through a pipe: an unmapped page gives EFAULT, not a crash) against the previous walk.
// DM_VK_NATIVE_STATICCENSUS: 0 (default) off; 1 the line; 2 + the biggest groups.
#include "hle.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "hle_etr_vkn_smerge.h"
#include "hle_etr_vkn_lod.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { W_LOD = 0x48, W_FLAGS = 0xa8, W_MASK = 0x120, W_DESC = 0x23f0, W_GEO = 0x2480, W_SHADE = 0x2498, W_PRE = 0x24b0, W_SLOT = 0x2528,
       ENT_MAX = 0x4000, IDX_MAX = 0x40000, SURF_MAX = 1 << 16, PIECE_MAX = 64, GEO_SZ = 0x148, WIN = 0x10000, CH_BYTES = 128, SMALL = 256 };

typedef struct {
    uint32_t idx, n, icount, w[2], a[2], b[2];
    uint64_t mesh, ch;
    uint8_t query, one, has[2];
} sm_s;
typedef struct { uint64_t k1, k2, k3; uint32_t i; } sm_k;

static int g_mode, g_pipe[2] = {-1, -1};
static sm_s *g_cur, *g_prev;
static sm_k *g_keys;
static uint32_t g_nprev;
static double g_tprev;

static inline uint64_t U64(uint64_t p, uint64_t o) { uint64_t v; memcpy(&v, (const void *)(uintptr_t)(p + o), 8); return v; }
static inline uint32_t U32(uint64_t p, uint64_t o) { uint32_t v; memcpy(&v, (const void *)(uintptr_t)(p + o), 4); return v; }
static inline uint16_t U16(uint64_t p, uint64_t o) { uint16_t v; memcpy(&v, (const void *)(uintptr_t)(p + o), 2); return v; }
static uint64_t fnv(const void *p, size_t n, uint64_t h) { const uint8_t *b = p; for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull; return h; }
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }

// a read of memory that may be unmapped (a virtual pool's page): through the pipe, EFAULT instead of a fault
static int sread(void *dst, uint64_t src, size_t n) {
    if (g_pipe[1] < 0) {
        if (pipe(g_pipe)) { g_pipe[0] = g_pipe[1] = -1; return -1; }
        for (int k = 0; k < 2; k++) { fcntl(g_pipe[k], F_SETFL, fcntl(g_pipe[k], F_GETFL) | O_NONBLOCK); fcntl(g_pipe[k], F_SETFD, FD_CLOEXEC); }
    }
    const ssize_t w = write(g_pipe[1], (const void *)(uintptr_t)src, n);
    if (w != (ssize_t)n) { if (w > 0) { uint8_t t[CH_BYTES]; if (read(g_pipe[0], t, (size_t)w) < 0) return -1; } return -1; }
    return read(g_pipe[0], dst, n) == (ssize_t)n ? 0 : -1;
}

static int kcmp(const void *x, const void *y) {
    const sm_k *a = x, *b = y;
    if (a->k1 != b->k1) return a->k1 < b->k1 ? -1 : 1;
    if (a->k2 != b->k2) return a->k2 < b->k2 ? -1 : 1;
    if (a->k3 != b->k3) return a->k3 < b->k3 ? -1 : 1;
    return a->i < b->i ? -1 : a->i > b->i;
}
static int icmp(const void *x, const void *y) { const sm_s *a = x, *b = y; return a->idx < b->idx ? -1 : a->idx > b->idx; }
static const sm_s *prev_of(uint32_t idx) {
    uint32_t lo = 0, hi = g_nprev;
    while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (g_prev[m].idx < idx) lo = m + 1; else hi = m; }
    return lo < g_nprev && g_prev[lo].idx == idx ? &g_prev[lo] : NULL;
}

// the mesh of n pieces: every field the draw reads of them (pools, offsets, counts, stream offsets)
static uint64_t mesh_of(uint64_t geo, uint32_t n, uint32_t *icount) {
    uint64_t h = 0xcbf29ce484222325ull;
    *icount = U32(geo, 0xc4);
    for (uint32_t j = 0; j < n && j < PIECE_MAX; j++, geo += GEO_SZ) {
        const uint32_t f[12] = {U16(geo, 0x3c), U32(geo, 0x30), U32(geo, 4), U16(geo, 0x84), U32(geo, 0x78), U32(geo, 0x4c), U32(geo, 0xc4), U32(geo, 0xc8),
                                U32(geo, 0xf4), U32(geo, 0xf8), U32(geo, 0xfc), U32(geo, 0x100)};
        h = fnv(f, sizeof f, h);
    }
    return fnv(&n, sizeof n, h);
}

static void pass_groups(uint32_t ns, int p, etr_vkn_sm_pass *o) {
    uint32_t nk = 0;
    for (uint32_t s = 0; s < ns; s++) {
        const sm_s *e = &g_cur[s];
        if (!e->has[p]) continue;
        g_keys[nk++] = (sm_k){.k1 = e->w[p] >> 10, .k2 = e->mesh, .k3 = (uint64_t)e->a[p] << 32 | e->b[p], .i = s};
        o->surfs++; o->pieces += e->n;
    }
    if (!nk) return;
    qsort(g_keys, nk, sizeof *g_keys, kcmp);
    for (uint32_t r = 0; r < nk;) {
        uint32_t e = r + 1;
        while (e < nk && g_keys[e].k1 == g_keys[r].k1 && g_keys[e].k2 == g_keys[r].k2) e++;
        if (!r || g_keys[r].k1 != g_keys[r - 1].k1) o->progs++;
        const uint32_t m = e - r;
        const sm_s *f = &g_cur[g_keys[r].i];
        if (m >= 2) {
            uint32_t amin = ~0u, amax = 0, bmin = ~0u, bmax = 0;
            for (uint32_t q = r; q < e; q++) {
                const sm_s *x = &g_cur[g_keys[q].i];
                if (x->a[p] < amin) amin = x->a[p];
                if (x->a[p] > amax) amax = x->a[p];
                if (x->b[p] < bmin) bmin = x->b[p];
                if (x->b[p] > bmax) bmax = x->b[p];
                if (q > r && g_keys[q].k3 == g_keys[q - 1].k3) o->ident += x->n;
            }
            o->groups++; o->in_groups += m * f->n; o->cut += (m - 1) * f->n;
            if ((uint64_t)(amax - amin) << 8 <= WIN - 256 && (uint64_t)(bmax - bmin) << 8 <= WIN - 256) o->cut_win += (m - 1) * f->n;
            if (f->icount < SMALL) o->cut_small += (m - 1) * f->n;
            for (int t = 0; t < 4; t++)
                if (m > o->top_n[t]) {
                    for (int u = 3; u > t; u--) { o->top_n[u] = o->top_n[u - 1]; o->top_pieces[u] = o->top_pieces[u - 1]; o->top_idx[u] = o->top_idx[u - 1]; }
                    o->top_n[t] = m; o->top_pieces[t] = f->n; o->top_idx[t] = f->icount;
                    break;
                }
        }
        r = e;
    }
    // distinct meshes of the pass
    for (uint32_t q = 0; q < nk; q++) { g_keys[q].k1 = g_keys[q].k2; g_keys[q].k2 = g_keys[q].k3 = 0; }
    qsort(g_keys, nk, sizeof *g_keys, kcmp);
    for (uint32_t q = 0; q < nk; q++) if (!q || g_keys[q].k1 != g_keys[q - 1].k1) o->meshes++;
}

void etr_vkn_smerge_reset(void) { g_nprev = 0; g_tprev = 0; }

int etr_vkn_smerge_scan(uint64_t param, etr_vkn_sm_res *r, char *out, unsigned cap, int detail) {
    memset(r, 0, sizeof *r); out[0] = 0;
    if (!param) { snprintf(out, cap, "no LOD job block yet"); return -1; }
    if (!g_cur) {
        g_cur = calloc(SURF_MAX, sizeof *g_cur); g_prev = calloc(SURF_MAX, sizeof *g_prev); g_keys = calloc(SURF_MAX, sizeof *g_keys);
        if (!g_cur || !g_prev || !g_keys) { free(g_cur); free(g_prev); free(g_keys); g_cur = g_prev = NULL; g_keys = NULL; snprintf(out, cap, "no memory"); return -1; }
    }
    const uint64_t vp = U64(param, 0), lst = U64(param, 0x10);
    const int n = (int)U32(param, 0x20);
    if (!vp || !lst) { snprintf(out, cap, "no view / list"); return -1; }
    const uint64_t world = U64(vp, 0x30);
    if (!world) { snprintf(out, cap, "no world"); return -1; }
    const uint64_t lodp = U64(world, W_LOD), flags = U64(world, W_FLAGS), maskp = U64(world, W_MASK), desc = U64(world, W_DESC), geot = U64(world, W_GEO),
                   slot = U64(world, W_SLOT), tab[2] = {U64(world, W_PRE), U64(world, W_SHADE)};
    if (!flags || !geot) { snprintf(out, cap, "no surface tables"); return -1; }
    if (n <= 0 || n > ENT_MAX) { snprintf(out, cap, "list %d (between frames)", n); return 0; }
    uint32_t ns = 0;
    for (int k = 0; k < n; k++) {
        const uint32_t i = U32(lst, 4 * (uint64_t)k);
        if (i >= IDX_MAX) { r->ents_bad++; continue; }
        const uint64_t f = U64(flags, 8 * (uint64_t)i);
        const uint32_t cnt = (uint32_t)(f >> 32 & 0xfff), base = (uint32_t)(f >> 44 & 0x3ffff), lod = lodp ? *(const uint8_t *)(uintptr_t)(lodp + i) : 0;
        if (lod > 4) { r->ents_bad++; continue; }
        const uint64_t mp = maskp ? U64(maskp, 8 * (uint64_t)i) : 0;
        const uint8_t one = !mp || __builtin_popcount(*(const uint8_t *)(uintptr_t)mp & 0x1f) <= 1;
        r->ents++; r->ents_one += one;
        for (uint32_t s = 0; s < cnt; s++) {
            const uint32_t idx = base + s;
            if (idx >= IDX_MAX) break;
            if (ns >= SURF_MAX) { r->skipped++; continue; }
            const uint32_t np = desc ? U32(desc, 12 * (uint64_t)idx + 8) >> 4 & 0xff : 1;
            const uint64_t geo = U64(geot, 40 * (uint64_t)idx + 8 * lod);
            if (!geo || !np) { r->nogeo++; continue; }
            sm_s *e = &g_cur[ns++];
            memset(e, 0, sizeof *e);
            e->idx = idx; e->n = np; e->one = one;
            e->mesh = mesh_of(geo, np, &e->icount);
            for (int p = 0; p < 2; p++) if (tab[p]) {
                e->w[p] = U32(tab[p], 12 * (uint64_t)idx); e->a[p] = U32(tab[p], 12 * (uint64_t)idx + 4); e->b[p] = U32(tab[p], 12 * (uint64_t)idx + 8);
                e->has[p] = e->w[p] || e->a[p] || e->b[p];
            }
            e->query = slot && (int32_t)U32(slot, 12 * (uint64_t)idx) != -1;
            if (e->a[0]) {
                uint8_t c[CH_BYTES];
                if (!sread(c, (uint64_t)e->a[0] << 8, sizeof c)) { e->ch = fnv(c, sizeof c, 0xcbf29ce484222325ull) | 1; r->content_read++; }
            }
            r->surfs++; r->pieces += np; r->queries += e->query;
        }
    }
    for (int p = 0; p < 2; p++) pass_groups(ns, p, &r->p[p]);
    // against the previous walk: the pre-pass block, its contents, the mesh; the bakeable (one level, unchanged) by program
    uint32_t nb = 0;
    for (uint32_t s = 0; s < ns; s++) {
        const sm_s *e = &g_cur[s], *q = g_nprev ? prev_of(e->idx) : NULL;
        if (!q) continue;
        r->prev++;
        const int sa = e->a[0] && q->a[0] == e->a[0], sc = sa && e->ch && q->ch == e->ch;
        r->same_addr += sa; r->same_content += sc; r->same_mesh += q->mesh == e->mesh;
        if (e->one && sc && e->has[0] && q->mesh == e->mesh) {
            r->bake_surfs++; r->bake_pieces += e->n; r->bake_query += e->query;
            g_keys[nb++] = (sm_k){.k1 = e->w[0] >> 10, .i = s};
        }
    }
    if (nb) {
        qsort(g_keys, nb, sizeof *g_keys, kcmp);
        uint32_t progs = 0;
        for (uint32_t q = 0; q < nb; q++) if (!q || g_keys[q].k1 != g_keys[q - 1].k1) progs++;
        r->bake_cut = r->bake_pieces - progs;
    }
    const double t = now_s(), dt = g_tprev ? t - g_tprev : 0;
    g_tprev = t;
    qsort(g_cur, ns, sizeof *g_cur, icmp);
    sm_s *x = g_prev; g_prev = g_cur; g_cur = x; g_nprev = ns;
    // the line
    int o = snprintf(out, cap, "entities %u (one level %u, bad %u), surfaces %u (draws %u; occlusion slot %u, no geometry %u, past the table %u)",
                     r->ents, r->ents_one, r->ents_bad, r->surfs, r->pieces, r->queries, r->nogeo, r->skipped);
    static const char *const kp[2] = {"pre-pass (+0x24b0)", "shading (+0x2498)"};
    for (int p = 0; p < 2 && o < (int)cap; p++) {
        const etr_vkn_sm_pass *a = &r->p[p];
        o += snprintf(out + o, cap - (unsigned)o, "; %s: surfaces %u draws %u, programs %u, meshes %u; same program + mesh: groups %u holding %u draws -> "
                      "instancing cuts %u draws (%.1f %%), of them blocks in one 64 KB window %u, meshes < 256 indices %u; equal in blocks too %u",
                      kp[p], a->surfs, a->pieces, a->progs, a->meshes, a->groups, a->in_groups, a->cut, a->pieces ? 100.0 * a->cut / a->pieces : 0.0,
                      a->cut_win, a->cut_small, a->ident);
        if (detail && a->top_n[0] && o < (int)cap) {
            o += snprintf(out + o, cap - (unsigned)o, "; biggest groups (surfaces x draws, indices):");
            for (int t2 = 0; t2 < 4 && a->top_n[t2] && o < (int)cap; t2++)
                o += snprintf(out + o, cap - (unsigned)o, " %ux%u %u", a->top_n[t2], a->top_pieces[t2], a->top_idx[t2]);
        }
    }
    if (o < (int)cap) {
        if (!r->prev) o += snprintf(out + o, cap - (unsigned)o, "; static: no previous walk");
        else o += snprintf(out + o, cap - (unsigned)o, "; static against the walk %.0f s ago: surfaces found %u, same pre-pass block %u, same 128 bytes %u "
                           "(read %u), same mesh %u; one level + unchanged: surfaces %u draws %u (own occlusion slot %u) -> one draw a program would cut %u",
                           dt, r->prev, r->same_addr, r->same_content, r->content_read, r->same_mesh, r->bake_surfs, r->bake_pieces, r->bake_query, r->bake_cut);
    }
    (void)o;
    return (int)r->surfs;
}

void etr_vkn_smerge_census(void) {
    if (!g_mode) return;
    const uint64_t p = etr_vkn_lod_param(0);
    if (!p) { LOG("[vkn] smerge [5.4а]: no LOD job block (DM_VK_NATIVE_LODCENSUS=0 or not run yet)"); return; }
    etr_vkn_sm_res r;
    char b[2048];
    etr_vkn_smerge_scan(p, &r, b, sizeof b, g_mode == 2);
    LOG("[vkn] smerge [5.4а] census: %s", b);
}

int etr_vkn_smerge_install(void) {
    const char *e = getenv("DM_VK_NATIVE_STATICCENSUS");
    g_mode = e && *e ? atoi(e) : 0;
    if (g_mode < 0 || g_mode > 2) g_mode = 0;
    if (g_mode) LOG("[vkn] smerge [5.4а]: DM_VK_NATIVE_STATICCENSUS=%d: a walk of the visible entities' surfaces every 10 s (instancing groups, static blocks)%s",
                    g_mode, g_mode == 2 ? " + the biggest groups" : "");
    return g_mode;
}
