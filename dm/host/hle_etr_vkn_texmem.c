// [ETERNAL route B 0.7 27.11] Texture memory census: the "[vkn] tex mem" lines (hle_etr_vkn_texmem.h). Pure over a copied table.
#include "hle_etr_vkn_texmem.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_period = -1;
int etr_vkn_texmem_period(void) {
    if (g_period < 0) {
        const char *e = getenv("DM_VK_NATIVE_TEXMEM"); const int v = e && *e ? atoi(e) : 0;
        g_period = v <= 0 ? 0 : v < 5 ? 30 : v;
    }
    return g_period;
}
int etr_vkn_texmem_due(uint64_t t, uint64_t nimg) {
    static _Atomic uint64_t next;
    const int p = etr_vkn_texmem_period();
    if (!p || !nimg) return 0;
    uint64_t n = atomic_load(&next);
    if (n && t < n) return 0;
    return atomic_compare_exchange_strong(&next, &n, t + (uint64_t)p * 1000000000ull);
}

const char *etr_vkn_texmem_fmt_name(int32_t f, char b[16]) {
    static const struct { int32_t lo, hi; const char *n; } r[] = {   // VkFormat ranges of the block-compressed families
        {131, 134, "BC1"}, {135, 136, "BC2"}, {137, 138, "BC3"}, {139, 140, "BC4"}, {141, 142, "BC5"}, {143, 144, "BC6H"}, {145, 146, "BC7"},
        {147, 152, "ETC2"}, {153, 156, "EAC"}};
    static const char *const astc[14] = {"4x4", "5x4", "5x5", "6x5", "6x6", "8x5", "8x6", "8x8", "10x5", "10x6", "10x8", "10x10", "12x10", "12x12"};
    static const struct { int32_t f; const char *n; } t[] = {
        {37, "RGBA8"}, {43, "RGBA8s"}, {44, "BGRA8"}, {50, "BGRA8s"}, {64, "RGB10A2"}, {122, "R11G11B10F"}, {97, "RGBA16F"}, {83, "RG16F"},
        {76, "R16F"}, {100, "R32F"}, {109, "RGBA32F"}, {9, "R8"}, {16, "RG8"}, {98, "R32U"}, {77, "RG16"}, {124, "D16"}, {126, "D32F"},
        {129, "D24S8"}, {130, "D32FS8"}, {125, "X8D24"}, {127, "S8"}, {70, "R16"}, {91, "RGBA16"}, {103, "RG32F"}, {123, "E5B9G9R9"}, {0, "-"}};
    for (unsigned i = 0; i < sizeof r / sizeof *r; i++) if (f >= r[i].lo && f <= r[i].hi) { snprintf(b, 16, "%s%s", r[i].n, ((f - r[i].lo) & 1) && r[i].lo < 147 ? "s" : ""); return b; }
    if (f >= 157 && f <= 184) { snprintf(b, 16, "ASTC%s%s", astc[(f - 157) / 2], (f - 157) & 1 ? "s" : ""); return b; }
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (t[i].f == f) return t[i].n;
    snprintf(b, 16, "f%d", (int)f); return b;
}

typedef struct { int32_t vf; uint64_t b; uint32_t n; } fmt_ag;
static int fmt_cmp(const void *a, const void *b) { const uint64_t x = ((const fmt_ag *)a)->b, y = ((const fmt_ag *)b)->b; return x < y ? 1 : x > y ? -1 : 0; }
static int big_cmp(const void *a, const void *b) { const uint64_t x = (*(const etr_texmem_rec *const *)a)->bytes, y = (*(const etr_texmem_rec *const *)b)->bytes; return x < y ? 1 : x > y ? -1 : 0; }
#define MB(x) ((double)(x) / 1048576.0)
#define APP(...) do { if (o < (int)sizeof ln) o += snprintf(ln + o, sizeof ln - (size_t)o, __VA_ARGS__); } while (0)

int etr_vkn_texmem_report(const etr_texmem_rec *r, uint32_t n, void (*out)(const char *, void *), void *u) {
    enum { NB = 7, NF = 96, TOPN = 20 };
    static const uint64_t edge[NB - 1] = {64u << 10, 256u << 10, 1u << 20, 4u << 20, 16u << 20, 64u << 20};
    static const char *const bname[NB] = {"<=64K", "<=256K", "<=1M", "<=4M", "<=16M", "<=64M", ">64M"};
    uint64_t all = 0, bound = 0, lazy = 0, rt = 0, sto = 0, smp = 0, drawn = 0, heap = 0, never = 0, f0 = 0, fp = 0, fa = 0, sub[6] = {0}, pt[10] = {0}, bk[NB] = {0};
    uint32_t ngrp = 0, ngrp_charged = 0; uint64_t grp_b = 0;   // [3.1]
    uint32_t nimg = 0, noimg = 0, alias = 0, ndrawn = 0, nheap = 0, nnever = 0, nf0 = 0, nfp = 0, nfa = 0, nsub[6] = {0}, npt[10] = {0}, nbk[NB] = {0}, nrt = 0, nsto = 0, nsmp = 0;
    fmt_ag fa_t[NF]; uint32_t nfa_t = 0; uint64_t fmt_other = 0; uint32_t nfmt_other = 0;
    const etr_texmem_rec **big = calloc(n ? n : 1, sizeof *big); uint32_t nbig = 0;
    for (uint32_t i = 0; i < n; i++) {
        const etr_texmem_rec *x = &r[i];
        if (x->alias) alias++;
        if (x->has_img && x->grp && !x->alias) { ngrp++; if (x->bytes) { ngrp_charged++; grp_b += x->bytes; } }
        if (!x->has_img || !x->bytes) { if (!x->has_img) noimg++; continue; }
        const uint64_t b = x->bytes; nimg++; all += b;
        if (x->bound) bound += b; else lazy += b;
        if (x->rt) { rt += b; nrt++; } else if (x->storage_img) { sto += b; nsto++; } else { smp += b; nsmp++; }
        if (x->drawn) { drawn += b; ndrawn++; } else if (x->in_heap) { heap += b; nheap++; } else { never += b; nnever++; }
        const uint64_t subres = (uint64_t)(x->levels ? x->levels : 1) * (x->layers ? x->layers : 1);
        if (!x->rt && !x->storage_img) {   // (targets / storage images are written by the GPU: no fill)
            if (!x->fills) { f0 += b; nf0++; } else if (x->fills < subres) { fp += b; nfp++; } else { fa += b; nfa++; }
        }
        const unsigned s = x->sub < 6 ? x->sub : 0; sub[s] += b; nsub[s]++;
        const unsigned p = x->ptype >= 0 && x->ptype <= 8 ? (unsigned)x->ptype : 9; pt[p] += b; npt[p]++;
        unsigned k = 0; while (k < NB - 1 && b > edge[k]) k++; bk[k] += b; nbk[k]++;
        uint32_t j = 0; for (; j < nfa_t; j++) if (fa_t[j].vf == x->vf) break;
        if (j == nfa_t) { if (nfa_t < NF) { fa_t[nfa_t].vf = x->vf; fa_t[nfa_t].b = 0; fa_t[nfa_t].n = 0; nfa_t++; } else { fmt_other += b; nfmt_other++; j = NF; } }
        if (j < NF) { fa_t[j].b += b; fa_t[j].n++; }
        if (big) big[nbig++] = x;
    }
    char ln[1800]; int o = 0, lines = 0; char fb[16];
    APP("[vkn] tex mem: textures %u, images %u = %.1f MB (bound %.1f, lazy %.1f; no image %u, over another texture's storage %u; [3.1] on shared target memory %u in %u groups %.1f MB); "
        "kind: sampled %.1f MB (%u), render targets %.1f MB (%u), storage %.1f MB (%u); "
        "selected: by a draw's set %.1f MB (%u), in a heap only (bindless reads unseen) %.1f MB (%u), NEVER %.1f MB (%u); "
        "sampled filled: none %.1f MB (%u), part %.1f MB (%u), all %.1f MB (%u); substitutes: BC %.1f MB (%u), ASTC %.1f MB (%u), RGB %.1f MB (%u), depth %.1f MB (%u), usage %.1f MB (%u); pool types",
        n, nimg, MB(all), MB(bound), MB(lazy), noimg, alias, ngrp, ngrp_charged, MB(grp_b), MB(smp), nsmp, MB(rt), nrt, MB(sto), nsto, MB(drawn), ndrawn, MB(heap), nheap, MB(never), nnever,
        MB(f0), nf0, MB(fp), nfp, MB(fa), nfa, MB(sub[1]), nsub[1], MB(sub[2]), nsub[2], MB(sub[3]), nsub[3], MB(sub[4]), nsub[4], MB(sub[5]), nsub[5]);
    for (int p = 0; p < 10; p++) if (npt[p]) APP(" %s:%.1f MB (%u)", p < 8 ? (const char *[]){"0", "1", "2", "3", "4", "5", "6", "7"}[p] : p == 8 ? "virtual" : "unknown", MB(pt[p]), npt[p]);
    out(ln, u); lines++;
    qsort(fa_t, nfa_t, sizeof *fa_t, fmt_cmp);
    o = 0; APP("[vkn] tex mem by format (MB, images):");
    for (uint32_t j = 0; j < nfa_t && j < 24; j++) APP("%s %s %.1f (%u)", j ? "," : "", etr_vkn_texmem_fmt_name(fa_t[j].vf, fb), MB(fa_t[j].b), fa_t[j].n);
    if (nfa_t > 24 || nfmt_other) { uint64_t b = fmt_other; uint32_t c = nfmt_other; for (uint32_t j = 24; j < nfa_t; j++) { b += fa_t[j].b; c += fa_t[j].n; } APP(", the rest %.1f (%u)", MB(b), c); }
    out(ln, u); lines++;
    o = 0; APP("[vkn] tex mem by size of one image (MB, images):");
    for (int k = 0; k < NB; k++) APP("%s %s %.1f (%u)", k ? "," : "", bname[k], MB(bk[k]), nbk[k]);
    out(ln, u); lines++;
    if (big && nbig) {
        qsort(big, nbig, sizeof *big, big_cmp);
        const uint32_t top = nbig < TOPN ? nbig : TOPN;
        for (uint32_t i0 = 0; i0 < top; i0 += 5) {
            o = 0; APP("[vkn] tex mem top %u (%u..%u):", top, i0 + 1, i0 + 5 < top ? i0 + 5 : top);
            for (uint32_t i = i0; i < top && i < i0 + 5; i++) {
                const etr_texmem_rec *x = big[i];
                const uint64_t subres = (uint64_t)(x->levels ? x->levels : 1) * (x->layers ? x->layers : 1);
                APP("%s %u. #%llu %ux%ux%u L%u A%u %s %.1f MB (storage %.1f) pool %d %s, filled %u/%llu%s%s", i > i0 ? ";" : "", i + 1, (unsigned long long)x->serial, x->w, x->h, x->d,
                    x->levels, x->layers, etr_vkn_texmem_fmt_name(x->vf, fb), MB(x->bytes), MB(x->storage), x->ptype, x->rt ? "target" : x->storage_img ? "storage" : "sampled",
                    x->fills, (unsigned long long)subres, x->drawn ? " drawn" : x->in_heap ? " heap" : " never", x->bound ? "" : " lazy");
            }
            out(ln, u); lines++;
        }
    }
    free(big);
    return lines;
}
