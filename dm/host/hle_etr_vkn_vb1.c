// [ETERNAL route B] Roadmap step 1.4: a vertex stream bound once per buffer, vertexOffset for the draw (hle_etr_vkn_vb1.h). The switch and
// the pure planner; the binds themselves are hle_etr_vkn_draw.c's (draw_body, etr_vkn_draw_emit, etr_vkn_draw_emit_run2).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_vb1.h"

static int g_mode;
int etr_vkn_vb1_mode(void) { return g_mode; }
void etr_vkn_vb1_test_set(int m) { g_mode = m < 0 || m > 2 ? 1 : m; }   // (the host test: a mode without the environment)
void etr_vkn_vb1_install(void) {
    if (etr_vkn_mode() != VKN_NATIVE) { g_mode = 0; return; }
    const char *e = getenv("DM_VK_NATIVE_VB1");
    int m = e && *e ? (int)strtol(e, NULL, 0) : 1;
    if (m < 0 || m > 2) m = 1;
    g_mode = m;
    static const char *const k_m[3] = {"off (every stream bound at its exact offset at every change, as before 1.4)",
                                       "one binding per buffer, the draw's place as vertexOffset; undeclared streams not bound",
                                       "verify (the plan made and checked at every draw, the draws bind exactly as before)"};
    LOG("[vkn] vb1 (1.4): DM_VK_NATIVE_VB1=%d = %s; census every 10 s", m, k_m[m]);
}

static int fits(int64_t v, int64_t kmin, int64_t kmax) { return v >= 0 && v <= INT32_MAX && v + kmin >= 0 && v + kmax <= INT32_MAX; }
// every folded stream keeps base = off - v x stride >= 0
// [5.15з 2.12] (Fable review 11) the loops walk the set bits only (ctz), and a vertexOffset already counted is not counted again: the same plan
static int bases_ok(uint32_t fmask, const uint64_t *off, const uint16_t *stride, int64_t v) {
    for (uint32_t m = fmask; m; m &= m - 1) { const uint32_t s = (uint32_t)__builtin_ctz(m); if ((uint64_t)v * stride[s] > off[s]) return 0; }
    return 1;
}
static int agrees(uint32_t s, uint32_t bmask, const VkBuffer *buf, const uint64_t *off, const uint16_t *stride, const VkBuffer *bbuf, const uint64_t *boff, int64_t v) {
    return (bmask >> s & 1) && bbuf[s] == buf[s] && off[s] >= boff[s] && off[s] - boff[s] == (uint64_t)v * stride[s];
}
int etr_vkn_vb1_plan(uint32_t fmask, const VkBuffer *buf, const uint64_t *off, const uint16_t *stride, uint32_t bmask, const VkBuffer *bbuf,
                     const uint64_t *boff, int64_t kmin, int64_t kmax, uint64_t *base, int32_t *v) {
    fmask &= (1u << ETR_VB1_NVB) - 1;
    *v = 0;
    if (!fmask) return 0;
    if (kmin > 0) kmin = 0;
    if (kmax < 0) kmax = 0;
    for (uint32_t m = fmask; m; m &= m - 1) if (!stride[__builtin_ctz(m)]) return -1;
    // 1. the vertexOffsets the bound streams offer; the one most streams agree with
    int64_t best = -1; int nbest = 0;
    for (uint32_t ms = fmask & bmask; ms; ms &= ms - 1) {
        const uint32_t s = (uint32_t)__builtin_ctz(ms);
        if (bbuf[s] != buf[s] || off[s] < boff[s]) continue;
        const uint64_t dl = off[s] - boff[s], c = dl / stride[s];
        if (dl != c * stride[s] || (int64_t)c == best) continue;   // ([5.15з] the best one again: its count again, not more)
        if (c > (uint64_t)INT32_MAX || !fits((int64_t)c, kmin, kmax) || !bases_ok(fmask, off, stride, (int64_t)c)) continue;
        int n = 0;
        for (uint32_t mt = fmask & bmask; mt; mt &= mt - 1) if (agrees((uint32_t)__builtin_ctz(mt), bmask, buf, off, stride, bbuf, boff, (int64_t)c)) n++;
        if (n > nbest) { nbest = n; best = (int64_t)c; }
    }
    // 2. none: the smallest vertexOffset of the streams (the lowest bases), within what the run's k allow
    if (best < 0) {
        uint64_t m = UINT64_MAX;
        for (uint32_t mf = fmask; mf; mf &= mf - 1) { const uint32_t s = (uint32_t)__builtin_ctz(mf); const uint64_t f = off[s] / stride[s]; if (f < m) m = f; }
        int64_t c = m > (uint64_t)INT32_MAX ? INT32_MAX : (int64_t)m;
        if (c > INT32_MAX - kmax) c = INT32_MAX - kmax;
        if (!fits(c, kmin, kmax)) return -1;
        best = c;
    }
    uint32_t bind = 0;
    for (uint32_t mf = fmask; mf; mf &= mf - 1) {
        const uint32_t s = (uint32_t)__builtin_ctz(mf);
        base[s] = off[s] - (uint64_t)best * stride[s];
        if (!agrees(s, bmask, buf, off, stride, bbuf, boff, best)) bind |= 1u << s;
    }
    *v = (int32_t)best;
    return (int)bind;
}
int etr_vkn_vb1_check(uint32_t fmask, const uint64_t *off, const uint16_t *stride, const uint64_t *base, int32_t v) {
    for (uint32_t s = 0; s < ETR_VB1_NVB; s++) {
        if (!(fmask >> s & 1)) continue;
        if (v < 0 || base[s] > off[s] || base[s] + (uint64_t)v * stride[s] != off[s]) return 1 + (int)s;
    }
    return 0;
}
// ---------------------------------------------------------------- where VertexIndex goes (hle_etr_vkn_vb1.h etr_vkn_vb1_vs_vindex)
// A forward taint over the module: the VertexIndex / BaseVertex inputs are the sources; a value op with a tainted operand taints its
// result (every word after the result counts as an operand: a literal equal to a tainted id over-taints, which only refuses more);
// a store of a tainted value (or through a tainted pointer) taints the memory of its root variable - Function / Private memory
// propagates (to a fixpoint), an Output variable with a Location of one scalar / vector adds that location, anything else (a built-in
// output such as gl_Position, a block, an array, storage, workgroup, a call, a branch or switch on a tainted value, a returned value,
// any op this list does not know) is "observable".
static int vi_pure(uint32_t op) {
    return op == 1 || op == 12 || op == 61 || op == 65 || op == 66 || op == 67 || op == 70 || (op >= 77 && op <= 84) || (op >= 86 && op <= 98) ||
           op == 100 || (op >= 103 && op <= 107) || (op >= 109 && op <= 205) || (op >= 207 && op <= 215) || op == 245;
}
#define VB(set, i) ((set)[(i) >> 6] >> ((i) & 63) & 1)
#define VS_(set, i) ((set)[(i) >> 6] |= 1ull << ((i) & 63))
int etr_vkn_vb1_vs_vindex(const uint32_t *w, size_t n, uint64_t *locs) {
    *locs = 0;
    if (!w || n < 5 || w[0] != 0x07230203u) return ETR_VB1_VI_ANY;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return ETR_VB1_VI_ANY;
    const size_t nb = (bound + 63) / 64;
    uint64_t *src = calloc(nb, 8), *val = calloc(nb, 8), *mem = calloc(nb, 8), *blt = calloc(nb, 8);
    uint32_t *root = calloc(bound, 4), *loc = calloc(bound, 4), *ptype = calloc(bound, 4), *vsc = calloc(bound, 4), *tkind = calloc(bound, 4);
    int rc = ETR_VB1_VI_ANY;
    if (!src || !val || !mem || !blt || !root || !loc || !ptype || !vsc || !tkind) goto out;
    // pass 1: decorations, types, variables
    int any_src = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) goto out;
        if (op == 71 && wc >= 4 && w[i + 1] < bound) {   // OpDecorate
            if (w[i + 2] == 11) { VS_(blt, w[i + 1]); if (w[i + 3] == 42 || w[i + 3] == 4424) { VS_(src, w[i + 1]); any_src = 1; } }
            if (w[i + 2] == 30 && wc >= 4) loc[w[i + 1]] = w[i + 3] + 1;
        }
        if (op == 72 && wc >= 5 && w[i + 1] < bound && w[i + 3] == 11) VS_(blt, w[i + 1]);   // a struct with a built-in member
        if ((op == 21 || op == 22 || op == 20) && wc >= 2 && w[i + 1] < bound) tkind[w[i + 1]] = 1;        // int / float / bool: one location
        if (op == 23 && wc >= 4 && w[i + 1] < bound) tkind[w[i + 1]] = 1;                                   // a vector
        if (op == 32 && wc >= 4 && w[i + 1] < bound) ptype[w[i + 1]] = w[i + 3];                            // OpTypePointer -> pointee
        if (op == 59 && wc >= 4 && w[i + 2] < bound) { vsc[w[i + 2]] = w[i + 3] + 1; root[w[i + 2]] = w[i + 2]; if (w[i + 1] < bound) ptype[w[i + 2]] = ptype[w[i + 1]]; }
        i += wc;
    }
    if (!any_src) { rc = ETR_VB1_VI_NONE; goto out; }
    for (uint32_t id = 0; id < bound; id++) if (VB(src, id)) { if (vsc[id] != 1 + 1) goto out; VS_(mem, id); }   // (Input variables only)
    // pass 2..: the fixpoint
    for (int pass = 0; pass < 32; pass++) {
        int changed = 0, infn = 0;
        for (size_t i = 5; i < n;) {
            const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
            const uint32_t *x = w + i;
            i += wc;
            if (op == 54) { infn = 1; continue; }
            if (op == 56) { infn = 0; continue; }
            if (!infn) continue;
            if (op == 59 || op == 248 || op == 249 || op == 246 || op == 247 || op == 253 || op == 252 || op == 255 || op == 8 || op == 317 || op == 0) continue;
            if (op == 62) {   // OpStore ptr value
                if (wc < 3) goto out;
                const uint32_t p = x[1], v = x[2];
                if (p >= bound || v >= bound) goto out;
                if (!VB(val, v) && !VB(val, p)) continue;
                const uint32_t r = root[p];
                if (!r || r >= bound) { rc = ETR_VB1_VI_ANY; goto out; }
                const uint32_t sc = vsc[r] ? vsc[r] - 1 : 0xffff;
                if (sc == 7 || sc == 6) { if (!VB(mem, r)) { VS_(mem, r); changed = 1; } continue; }   // Function / Private
                if (sc == 3 && !VB(blt, r) && loc[r] && loc[r] - 1 < 64 && ptype[r] < bound && tkind[ptype[r]]) { *locs |= 1ull << (loc[r] - 1); continue; }
                goto out;   // (a built-in output, a block, an array, any other memory)
            }
            if (!vi_pure(op)) {   // a sink or an op this list does not know: observable when it reads a tainted id or tainted memory
                for (uint32_t k = 1; k < wc; k++) if (x[k] < bound && (VB(val, x[k]) || (root[x[k]] && VB(mem, root[x[k]])))) goto out;
                continue;
            }
            if (wc < 3) goto out;
            const uint32_t res = x[2];
            if (res >= bound) goto out;
            int t = 0;
            if (op == 61) { const uint32_t p = x[3]; t = p < bound && (VB(val, p) || (root[p] && VB(mem, root[p]))); }
            else for (uint32_t k = 3; k < wc; k++) if (x[k] < bound && VB(val, x[k])) { t = 1; break; }
            if (op == 65 || op == 66 || op == 67 || op == 70) { const uint32_t b = x[3]; if (b < bound && root[b] && root[res] != root[b]) { root[res] = root[b]; changed = 1; } }
            if (t && !VB(val, res)) { VS_(val, res); changed = 1; }
        }
        if (!changed) { rc = *locs ? ETR_VB1_VI_OUT : ETR_VB1_VI_DEAD; goto out; }
    }
out:
    if (rc == ETR_VB1_VI_ANY) *locs = 0;
    free(src); free(val); free(mem); free(blt); free(root); free(loc); free(ptype); free(vsc); free(tkind);
    return rc;
}
#undef VB
#undef VS_
#endif
