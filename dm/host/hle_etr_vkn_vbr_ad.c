// [ETERNAL route B 5.20 V1 2.12] The forward differentiation of a fragment stage for the resolve module (hle_etr_vkn_vbr_spv.h, point 4).
// On the fragment module after its inputs went Private (hle_etr_vkn_vbr_spv.c vbr_fs_prep), before the merge:
//   1. SEEDS: the coordinate of every implicit-LOD sample (OpImageSample[Dref]ImplicitLod) and the operand of every OpDPdx / OpDPdy /
//      OpFwidth (any precision). Projective / sparse samples and OpImageQueryLod refuse the program;
//   2. NEED: backwards from the seeds, the float values they are computed from - through SSA operands, OpPhi, and loads from Function
//      variables (then every store into such a variable is needed too); a load from a varying input / gl_FragCoord is a SOURCE (its
//      derivatives are shadow Private variables the entry point fills); a load from anything else (uniforms, the record, storage, images) has
//      derivative 0; so has an integer -> float conversion, a bit cast, a texture's result (a dependent read: counted), floor / ceil / sign...;
//      a function parameter or call on the way refuses (AD_CALL), a Function variable passed to a call or copied refuses (AD_VAR);
//   3. NONZERO: forward fixpoint over the needed values (loops / phis): which really carry a derivative;
//   4. EMIT: after each such instruction its d/dx and d/dy (the rules below: sums, products, quotients, the GLSL.std.450 functions we know);
//      a Function variable on the way gets two shadow variables (stores / loads / access chains repeated on them); an OpDPdx(v) becomes
//      d/dx(v), OpFwidth |d/dx| + |d/dy|; a sample becomes ExplicitLod with Grad(d/dx, d/dy) of its coordinate (a Bias: the gradients times
//      2^bias). A needed value whose opcode the rules do not know refuses (AD_OP, the opcode in why_op).
#include "hle_etr_vkn_vbr_int.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    vmod *m; vbr_fs *fi; etr_vbr_res *r;
    uint32_t nb;                        // the bound before (every map below is that long)
    int32_t *dsec, *didx;               // definitions
    uint8_t *need, *nz, *needv, *nzv, *src;
    uint32_t *dx, *dy, *sx, *sy;        // value derivatives; shadow pointers (variables, access chains)
    uint32_t glsl;                      // the GLSL.std.450 import
    vlist *out;                         // the function section being written
    int why; uint32_t why_op;
} ad_t;
#define W(a, sec, k) ((a)->m->a + (a)->m->s[sec].v[k].off)

static const uint32_t *def_of(const ad_t *a, uint32_t id) {
    if (id >= a->nb || a->dsec[id] < 0) return NULL;
    return W(a, a->dsec[id], a->didx[id]);
}
static uint32_t type_of(const ad_t *a, uint32_t id) {
    const uint32_t *w = def_of(a, id); if (!w) return 0;
    int rt, rs; uint16_t pos[512];
    if (vbr_ids(w, w[0] >> 16, pos, 512, &rt, &rs) < 0 || !rt) return 0;
    return w[rt];
}
static int fty(const ad_t *a, uint32_t t, int depth) {   // float leaves only (scalar, vector, matrix, array, struct)
    if (depth > 6) return 0;
    const vtype x = vm_type(a->m, t);
    if (x.op == 22) return x.width == 32;
    if (x.op == 23 || x.op == 24 || x.op == 28) return fty(a, x.comp, depth + 1);
    if (x.op == 30) {
        const uint32_t *w = def_of(a, t); if (!w) return 0;
        for (uint32_t k = 2; k < (w[0] >> 16); k++) if (!fty(a, w[k], depth + 1)) return 0;
        return 1;
    }
    return 0;
}
static uint32_t root_of(const ad_t *a, uint32_t p) {
    for (int k = 0; k < 16 && p; k++) {
        const uint32_t *w = def_of(a, p); if (!w) return 0;
        const uint32_t op = w[0] & 0xffff;
        if (op == 59) return p;
        if (op == 65 || op == 66) { p = w[3]; continue; }
        return 0;
    }
    return 0;
}
static int ext_known(uint32_t inst) {
    switch (inst) { case 4: case 10: case 13: case 14: case 26: case 27: case 28: case 29: case 30: case 31: case 32: case 37: case 40: case 79: case 80:
                    case 43: case 81: case 46: case 50: case 66: case 69: case 68: return 1; default: return 0; }
}
// 1 = the value's derivative is 0 whatever its operands (or it is not a value we differentiate)
static int zero_class(const ad_t *a, const uint32_t *w) {
    const uint32_t op = w[0] & 0xffff;
    if (op == 111 || op == 112 || op == 124 || op == 1 || (op >= 87 && op <= 98) || (op >= 207 && op <= 215) || op == 100) return 1;
    if (op == 12 && w[3] == a->glsl && (w[4] == 6 || w[4] == 8 || w[4] == 9 || w[4] == 3 || w[4] == 1 || w[4] == 2 || w[4] == 48)) return 1;
    return 0;
}
// the value operands of a differentiable instruction (float-typed ones only) - calls f(a, id)
static void operands(ad_t *a, const uint32_t *w, void (*f)(ad_t *, uint32_t)) {
    const uint32_t op = w[0] & 0xffff, n = w[0] >> 16;
    switch (op) {
        case 61: return;
        case 169: f(a, w[4]); f(a, w[5]); return;
        case 245: for (uint32_t k = 3; k + 1 < n; k += 2) f(a, w[k]); return;
        case 12: for (uint32_t k = 5; k < n; k++) f(a, w[k]); return;
        case 81: f(a, w[3]); return;
        case 82: case 79: f(a, w[3]); f(a, w[4]); return;
        case 77: f(a, w[3]); return;
        case 78: f(a, w[3]); f(a, w[4]); return;
        default: for (uint32_t k = 3; k < n; k++) f(a, w[k]); return;
    }
}
static int g_changed;
static void mark(ad_t *a, uint32_t id) {
    if (id >= a->nb || a->need[id]) return;
    if (!fty(a, type_of(a, id), 0)) return;
    a->need[id] = 1; g_changed = 1;
}
static uint8_t g_or;
static void orz(ad_t *a, uint32_t id) { if (id < a->nb && a->need[id] && a->nz[id]) g_or = 1; }

// ---- emission
static uint32_t EM(ad_t *a, uint32_t op, uint32_t rt, uint32_t rid, const uint32_t *x, int nx) {   // rid 0 = a new id (returned)
    uint32_t w[40]; int n = 1;
    if (rt) w[n++] = rt;
    if (rt || rid) { if (!rid) rid = a->m->bound++; w[n++] = rid; }
    for (int k = 0; k < nx && n < 40; k++) w[n++] = x[k];
    w[0] = (uint32_t)n << 16 | op;
    vins i; if (vm_push_words(a->m, w, (uint32_t)n, &i) || vl_insert(a->out, a->out->n, i)) a->m->bad = 1;
    return rid;
}
static uint32_t E2(ad_t *a, uint32_t op, uint32_t t, uint32_t x, uint32_t y, uint32_t rid) { const uint32_t v[2] = {x, y}; return EM(a, op, t, rid, v, 2); }
static uint32_t E1(ad_t *a, uint32_t op, uint32_t t, uint32_t x, uint32_t rid) { return EM(a, op, t, rid, &x, 1); }
static uint32_t EX(ad_t *a, uint32_t t, uint32_t inst, const uint32_t *x, int nx, uint32_t rid) {
    uint32_t v[8]; v[0] = a->glsl; v[1] = inst; for (int k = 0; k < nx && k < 6; k++) v[2 + k] = x[k];
    return EM(a, 12, t, rid, v, 2 + nx);
}
static uint32_t D(ad_t *a, uint32_t id, int d) {   // the derivative of a value (a null constant of its type when it has none)
    if (id < a->nb && a->need[id] && a->nz[id]) return d ? a->dy[id] : a->dx[id];
    return vc_null(a->m, type_of(a, id));
}
static int nzop(const ad_t *a, uint32_t id) { return id < a->nb && a->need[id] && a->nz[id]; }
static uint32_t bool_like(ad_t *a, uint32_t t) { const vtype x = vm_type(a->m, t); return x.op == 23 ? vt_vec(a->m, vt_bool(a->m), x.n) : vt_bool(a->m); }
static uint32_t scal(ad_t *a, uint32_t t) { const vtype x = vm_type(a->m, t); return x.op == 23 ? x.comp : t; }
// d (0 / 1) of instruction w into `out`; -1 = not a rule we have
static int rule(ad_t *a, const uint32_t *w, int d, uint32_t out) {
    const uint32_t op = w[0] & 0xffff, n = w[0] >> 16, T = w[1], R = w[2];
    switch (op) {
        case 129: case 131: E2(a, op, T, D(a, w[3], d), D(a, w[4], d), out); return 0;
        case 127: E1(a, 127, T, D(a, w[3], d), out); return 0;
        case 133: { const uint32_t p = E2(a, 133, T, D(a, w[3], d), w[4], 0), q = E2(a, 133, T, w[3], D(a, w[4], d), 0); E2(a, 129, T, p, q, out); return 0; }
        case 136: { const uint32_t p = E2(a, 133, T, R, D(a, w[4], d), 0), q = E2(a, 131, T, D(a, w[3], d), p, 0); E2(a, 136, T, q, w[4], out); return 0; }
        case 142: { const uint32_t p = E2(a, 142, T, D(a, w[3], d), w[4], 0), q = E2(a, 142, T, w[3], D(a, w[4], d), 0); E2(a, 129, T, p, q, out); return 0; }
        case 148: { const uint32_t p = E2(a, 148, T, D(a, w[3], d), w[4], 0), q = E2(a, 148, T, w[3], D(a, w[4], d), 0); E2(a, 129, T, p, q, out); return 0; }
        case 145: if (nzop(a, w[3])) return -1; E2(a, 145, T, w[3], D(a, w[4], d), out); return 0;
        case 144: if (nzop(a, w[4])) return -1; E2(a, 144, T, D(a, w[3], d), w[4], out); return 0;
        case 80: { uint32_t v[32]; int k = 0; for (uint32_t q = 3; q < n && k < 32; q++) v[k++] = D(a, w[q], d); EM(a, 80, T, out, v, k); return 0; }
        case 81: { uint32_t v[16]; int k = 0; v[k++] = D(a, w[3], d); for (uint32_t q = 4; q < n && k < 16; q++) v[k++] = w[q]; EM(a, 81, T, out, v, k); return 0; }
        case 82: { uint32_t v[16]; int k = 0; v[k++] = D(a, w[3], d); v[k++] = D(a, w[4], d); for (uint32_t q = 5; q < n && k < 16; q++) v[k++] = w[q]; EM(a, 82, T, out, v, k); return 0; }
        case 79: { uint32_t v[24]; int k = 0; v[k++] = D(a, w[3], d); v[k++] = D(a, w[4], d); for (uint32_t q = 5; q < n && k < 24; q++) v[k++] = w[q]; EM(a, 79, T, out, v, k); return 0; }
        case 83: case 116: E1(a, 83, T, D(a, w[3], d), out); return 0;
        case 115: E1(a, 115, T, D(a, w[3], d), out); return 0;
        case 169: { const uint32_t v[3] = {w[3], D(a, w[4], d), D(a, w[5], d)}; EM(a, 169, T, out, v, 3); return 0; }
        case 77: E2(a, 77, T, D(a, w[3], d), w[4], out); return 0;
        case 78: { const uint32_t v[3] = {D(a, w[3], d), D(a, w[4], d), w[5]}; EM(a, 78, T, out, v, 3); return 0; }
        case 140: case 141: if (nzop(a, w[4])) return -1; E1(a, 83, T, D(a, w[3], d), out); return 0;
        case 12: {
            if (w[3] != a->glsl) return -1;
            const uint32_t inst = w[4], x = n > 5 ? w[5] : 0, y = n > 6 ? w[6] : 0, z = n > 7 ? w[7] : 0, S = scal(a, T);
            switch (inst) {
                case 4: { const uint32_t s = EX(a, T, 6, &x, 1, 0); E2(a, 133, T, D(a, x, d), s, out); return 0; }
                case 10: E1(a, 83, T, D(a, x, d), out); return 0;
                case 13: { const uint32_t c = EX(a, T, 14, &x, 1, 0); E2(a, 133, T, D(a, x, d), c, out); return 0; }
                case 14: { const uint32_t s = EX(a, T, 13, &x, 1, 0), p = E2(a, 133, T, D(a, x, d), s, 0); E1(a, 127, T, p, out); return 0; }
                case 26: { if (nzop(a, y)) return -1; const uint32_t b1 = E2(a, 131, T, y, vc_f32(a->m, T, 1.0f), 0); const uint32_t pa[2] = {x, b1};
                           const uint32_t pw = EX(a, T, 26, pa, 2, 0), p = E2(a, 133, T, D(a, x, d), pw, 0); E2(a, 133, T, p, y, out); return 0; }
                case 27: E2(a, 133, T, R, D(a, x, d), out); return 0;
                case 28: E2(a, 136, T, D(a, x, d), x, out); return 0;
                case 29: { const uint32_t p = E2(a, 133, T, R, D(a, x, d), 0); E2(a, 133, T, p, vc_f32(a->m, T, 0.69314718f), out); return 0; }
                case 30: { const uint32_t p = E2(a, 133, T, x, vc_f32(a->m, T, 0.69314718f), 0); E2(a, 136, T, D(a, x, d), p, out); return 0; }
                case 31: { const uint32_t p = E2(a, 133, T, D(a, x, d), vc_f32(a->m, T, 0.5f), 0); E2(a, 136, T, p, R, out); return 0; }
                case 32: { const uint32_t r2 = E2(a, 133, T, R, R, 0), r3 = E2(a, 133, T, r2, R, 0), p = E2(a, 133, T, r3, D(a, x, d), 0);
                           E2(a, 133, T, p, vc_f32(a->m, T, -0.5f), out); return 0; }
                case 37: case 40: case 79: case 80: { const uint32_t c = E2(a, 180, bool_like(a, T), R, x, 0); const uint32_t v[3] = {c, D(a, x, d), D(a, y, d)}; EM(a, 169, T, out, v, 3); return 0; }
                case 43: case 81: { const uint32_t bt = bool_like(a, T), c1 = E2(a, 180, bt, R, x, 0), c2 = E2(a, 180, bt, R, y, 0);
                                    const uint32_t v2[3] = {c2, D(a, y, d), D(a, z, d)}; const uint32_t s2 = EM(a, 169, T, 0, v2, 3);
                                    const uint32_t v1[3] = {c1, D(a, x, d), s2}; EM(a, 169, T, out, v1, 3); return 0; }
                case 46: { const uint32_t t1 = E2(a, 131, T, D(a, y, d), D(a, x, d), 0), t2 = E2(a, 133, T, t1, z, 0), t3 = E2(a, 131, T, y, x, 0), t4 = E2(a, 133, T, t3, D(a, z, d), 0);
                           const uint32_t s = E2(a, 129, T, D(a, x, d), t2, 0); E2(a, 129, T, s, t4, out); return 0; }
                case 50: { const uint32_t p = E2(a, 133, T, D(a, x, d), y, 0), q = E2(a, 133, T, x, D(a, y, d), 0), s = E2(a, 129, T, p, q, 0); E2(a, 129, T, s, D(a, z, d), out); return 0; }
                case 66: { const uint32_t xt = type_of(a, x); const vtype v = vm_type(a->m, xt);
                           if (v.op != 23) { const uint32_t s = EX(a, xt, 6, &x, 1, 0); E2(a, 133, T, D(a, x, d), s, out); return 0; }
                           const uint32_t dt = E2(a, 148, T, x, D(a, x, d), 0); E2(a, 136, T, dt, R, out); return 0; }
                case 69: { const vtype v = vm_type(a->m, T); if (v.op != 23) { E1(a, 83, T, vc_null(a->m, T), out); return 0; }
                           const uint32_t t = E2(a, 148, S, R, D(a, x, d), 0), t2 = E2(a, 142, T, R, t, 0), t3 = E2(a, 131, T, D(a, x, d), t2, 0);
                           const uint32_t dd = E2(a, 148, S, x, x, 0), il = EX(a, S, 32, &dd, 1, 0); E2(a, 142, T, t3, il, out); return 0; }
                case 68: { const uint32_t p1[2] = {D(a, x, d), y}, p2[2] = {x, D(a, y, d)}; const uint32_t c1 = EX(a, T, 68, p1, 2, 0), c2 = EX(a, T, 68, p2, 2, 0); E2(a, 129, T, c1, c2, out); return 0; }
                default: return -1;
            }
        }
        default: return -1;
    }
}
static uint32_t sptr(ad_t *a, uint32_t p, int d) { return p < a->nb ? (d ? a->sy[p] : a->sx[p]) : 0; }
static int img_dims(ad_t *a, uint32_t simg) {
    const vtype si = vm_type(a->m, type_of(a, simg)); if (si.op != 27) return -1;
    const vtype im = vm_type(a->m, si.comp); if (im.op != 25) return -1;
    return im.dim == 0 ? 1 : im.dim == 1 ? 2 : im.dim == 2 ? 3 : im.dim == 3 ? 3 : im.dim == 4 ? 2 : -1;
}

int vbr_ad(vmod *m, vbr_fs *fi, etr_vbr_res *res) {
    ad_t A; memset(&A, 0, sizeof A); ad_t *a = &A;
    a->m = m; a->fi = fi; a->r = res; a->nb = m->bound;
    const size_t nb = a->nb;
    a->dsec = malloc(nb * 4); a->didx = malloc(nb * 4); a->need = calloc(nb, 1); a->nz = calloc(nb, 1); a->needv = calloc(nb, 1); a->nzv = calloc(nb, 1); a->src = calloc(nb, 1);
    a->dx = calloc(nb, 4); a->dy = calloc(nb, 4); a->sx = calloc(nb, 4); a->sy = calloc(nb, 4);
    int why = 0;
#define FAIL(x, o) do { why = (x); res->why_op = (o); goto done; } while (0)
    if (!a->dsec || !a->didx || !a->need || !a->nz || !a->needv || !a->nzv || !a->src || !a->dx || !a->dy || !a->sx || !a->sy) FAIL(ETR_VBR_W_MALFORMED, 0);
    { const int dr = vm_defs(m, a->dsec, a->didx); if (dr < 0) FAIL(ETR_VBR_W_OPCODE, (uint32_t)(-dr - 1)); }
    for (size_t k = 0; k < m->s[VS_IMP].n; k++) { const uint32_t *w = W(a, VS_IMP, k); if (!memcmp(w + 2, "GLSL.std.450", 12)) a->glsl = w[1]; }
    // the sources and their shadows (Private, the same pointer type as the variable)
    {
        uint32_t sv[ETR_VBR_SLOTS + 1]; int ns = 0;
        for (int s = 0; s < fi->nin; s++) if (!fi->in_flat[s]) sv[ns++] = fi->in[s];
        if (fi->fc) sv[ns++] = fi->fc;
        for (int q = 0; q < ns; q++) {
            const uint32_t *w = def_of(a, sv[q]); if (!w) FAIL(ETR_VBR_W_MALFORMED, 0);
            const uint32_t pt = w[1];
            uint32_t v1[4] = {4u << 16 | 59, pt, m->bound++, 6}, v2[4] = {4u << 16 | 59, pt, m->bound++, 6};
            vm_add(m, VS_GLOB, v1, 4); vm_add(m, VS_GLOB, v2, 4);
            a->src[sv[q]] = 1; a->sx[sv[q]] = v1[2]; a->sy[sv[q]] = v2[2];
            if (sv[q] == fi->fc) { fi->fc_dx = v1[2]; fi->fc_dy = v2[2]; }
            else for (int s = 0; s < fi->nin; s++) if (fi->in[s] == sv[q]) { fi->in_dx[s] = v1[2]; fi->in_dy[s] = v2[2]; }
        }
    }
    vlist *F = &m->s[VS_FUNC];
    // 1. seeds
    for (size_t k = 0; k < F->n; k++) {
        const uint32_t *w = W(a, VS_FUNC, k); const uint32_t op = w[0] & 0xffff;
        if (op == 91 || op == 92 || op == 93 || op == 94 || op == 105 || (op >= 305 && op <= 320)) FAIL(ETR_VBR_W_SAMPLE, op);
        if (op == 87 || op == 89) mark(a, w[4]);
        if (op >= 207 && op <= 215) mark(a, w[3]);
    }
    // 2. need (fixpoint: values, the Function variables they load, the stores into those)
    do {
        g_changed = 0;
        for (size_t k = 0; k < F->n; k++) {
            const uint32_t *w = W(a, VS_FUNC, k); const uint32_t op = w[0] & 0xffff;
            int rt, rs; uint16_t pos[512]; if (vbr_ids(w, w[0] >> 16, pos, 512, &rt, &rs) < 0) FAIL(ETR_VBR_W_OPCODE, op);
            if (op == 62) { const uint32_t r = root_of(a, w[1]); if (r && r < nb && a->needv[r]) mark(a, w[2]); continue; }
            if (!rs || w[rs] >= nb || !a->need[w[rs]]) continue;
            if (op == 57 || op == 55) FAIL(ETR_VBR_W_AD_CALL, op);
            if (op == 61) {
                const uint32_t r = root_of(a, w[3]);
                if (r && !a->src[r] && !a->needv[r]) {
                    const uint32_t *v = def_of(a, r);
                    if (v && v[3] == 7) { a->needv[r] = 1; g_changed = 1; }
                    else if (v && v[3] == 6) {   // a Private variable of the stage: only when nothing in it is stored (the record's inputs) - derivative 0
                        for (size_t q = 0; q < F->n; q++) { const uint32_t *s = W(a, VS_FUNC, q); if ((s[0] & 0xffff) == 62 && root_of(a, s[1]) == r) FAIL(ETR_VBR_W_AD_VAR, 59); }
                    }
                }
                continue;
            }
            if (zero_class(a, w)) continue;
            operands(a, w, mark);
        }
    } while (g_changed);
    for (size_t k = 0; k < F->n; k++) {   // a needed variable passed to a call / copied: its stores cannot be followed
        const uint32_t *w = W(a, VS_FUNC, k); const uint32_t op = w[0] & 0xffff;
        if (op == 57) for (uint32_t q = 4; q < (w[0] >> 16); q++) { const uint32_t r = root_of(a, w[q]); if (r && (a->needv[r] || a->src[r])) FAIL(ETR_VBR_W_AD_VAR, op); }
        if (op == 63 || op == 64) { const uint32_t r1 = root_of(a, w[1]), r2 = root_of(a, w[2]); if ((r1 && a->needv[r1]) || (r2 && (a->needv[r2] || a->src[r2]))) FAIL(ETR_VBR_W_AD_VAR, op); }
    }
    // 3. nonzero (forward fixpoint)
    for (size_t i = 0; i < nb; i++) if (a->src[i]) a->nzv[i] = 1;
    do {
        g_changed = 0;
        for (size_t k = 0; k < F->n; k++) {
            const uint32_t *w = W(a, VS_FUNC, k); const uint32_t op = w[0] & 0xffff;
            if (op == 62) { const uint32_t r = root_of(a, w[1]); if (r && r < nb && a->needv[r] && !a->nzv[r] && w[2] < nb && a->need[w[2]] && a->nz[w[2]]) { a->nzv[r] = 1; g_changed = 1; } continue; }
            int rt, rs; uint16_t pos[512]; vbr_ids(w, w[0] >> 16, pos, 512, &rt, &rs);
            if (!rs || w[rs] >= nb || !a->need[w[rs]] || a->nz[w[rs]]) continue;
            uint8_t v = 0;
            if (op == 61) { const uint32_t r = root_of(a, w[3]); v = r && r < nb && a->nzv[r]; }
            else if (!zero_class(a, w)) { g_or = 0; operands(a, w, orz); v = g_or; }
            if (v) { a->nz[w[rs]] = 1; g_changed = 1; }
        }
    } while (g_changed);
    // checks, ids
    for (size_t k = 0; k < F->n; k++) {
        const uint32_t *w = W(a, VS_FUNC, k); const uint32_t op = w[0] & 0xffff;
        int rt, rs; uint16_t pos[512]; vbr_ids(w, w[0] >> 16, pos, 512, &rt, &rs);
        if (!rs || w[rs] >= nb || !a->need[w[rs]]) continue;
        if ((op >= 87 && op <= 98) || op == 100) res->tex_zero++;
        if (!a->nz[w[rs]]) continue;
        const int ok = op == 61 || op == 245 || op == 129 || op == 131 || op == 127 || op == 133 || op == 136 || op == 142 || op == 148 || op == 145 || op == 144 ||
                       op == 80 || op == 81 || op == 82 || op == 79 || op == 83 || op == 116 || op == 115 || op == 169 || op == 77 || op == 78 || op == 140 || op == 141 ||
                       (op == 12 && w[3] == a->glsl && ext_known(w[4]));
        if (!ok) FAIL(ETR_VBR_W_AD_OP, op == 12 ? 0x10000u | w[4] : op);
        a->dx[w[rs]] = m->bound++; a->dy[w[rs]] = m->bound++; res->ad_values++;
    }
    for (size_t i = 0; i < nb; i++) if (a->nzv[i] && !a->src[i]) res->ad_vars++;
    // 4. emit
    {
        vlist nl; memset(&nl, 0, sizeof nl); a->out = &nl;
        const size_t n0 = F->n;
        for (size_t k = 0; k < n0 && !m->bad; k++) {
            const vins ins = F->v[k];
            const uint32_t *w0 = m->a + ins.off; const uint32_t op = w0[0] & 0xffff, wc = w0[0] >> 16;
            uint32_t w[256]; if (wc > 256) { free(nl.v); FAIL(ETR_VBR_W_MALFORMED, op); } memcpy(w, w0, wc * 4ull);   // (the arena may move below)
            // replaced instructions
            if (op == 207 || op == 210 || op == 213 || op == 208 || op == 211 || op == 214) {
                const int d = op == 208 || op == 211 || op == 214; E1(a, 83, w[1], D(a, w[3], d), w[2]); res->derivs++; continue;
            }
            if (op == 209 || op == 212 || op == 215) {
                const uint32_t x0 = D(a, w[3], 0), y0 = D(a, w[3], 1), p = EX(a, w[1], 4, &x0, 1, 0), q = EX(a, w[1], 4, &y0, 1, 0);
                E2(a, 129, w[1], p, q, w[2]); res->derivs++; continue;
            }
            if (op == 87 || op == 89) {
                const int dref = op == 89; const uint32_t simg = w[3], co = w[4], mb = dref ? 6 : 5;
                const int dims = img_dims(a, simg); if (dims < 0) FAIL(ETR_VBR_W_SAMPLE, op);
                uint32_t nc; const uint32_t ct = type_of(a, co); const vtype cv = vm_type(m, ct); nc = cv.op == 23 ? cv.n : 1;
                if ((uint32_t)dims > nc) FAIL(ETR_VBR_W_SAMPLE, op);
                const uint32_t mask = wc > mb ? w[mb] : 0; uint32_t rest[16]; int nr = 0, bias = 0;
                for (uint32_t q = mb + 1; q < wc && nr < 16; q++) rest[nr++] = w[q];
                if (mask & 2) FAIL(ETR_VBR_W_SAMPLE, op);
                const uint32_t fl = vt_float(m), gt = dims == 1 ? fl : vt_vec(m, fl, (uint32_t)dims);
                uint32_t g[2];
                for (int d = 0; d < 2; d++) {
                    uint32_t x = D(a, co, d);
                    if ((uint32_t)dims != nc) {
                        if (dims == 1) { const uint32_t v[2] = {x, 0}; x = EM(a, 81, fl, 0, v, 2); }
                        else { uint32_t v[5] = {x, x, 0, 1, 2}; x = EM(a, 79, gt, 0, v, 2 + dims); }
                    }
                    if (mask & 1) { const uint32_t s = EX(a, fl, 29, &rest[0], 1, 0); x = E2(a, dims == 1 ? 133 : 142, gt, x, s, 0); bias = 1; }
                    g[d] = x;
                }
                uint32_t v[24]; int k2 = 0;
                v[k2++] = simg; v[k2++] = co; if (dref) v[k2++] = w[5];
                v[k2++] = (mask & ~1u) | 4u; v[k2++] = g[0]; v[k2++] = g[1];
                for (int q = bias; q < nr; q++) v[k2++] = rest[q];
                EM(a, dref ? 90 : 88, w[1], w[2], v, k2); res->samples++;
                continue;
            }
            // the instruction itself
            if (vl_insert(&nl, nl.n, ins)) { m->bad = 1; break; }
            if (op == 59 && wc >= 4 && w[3] == 7 && w[2] < nb && a->nzv[w[2]]) {   // a Function variable on the way: two shadows (no initializer)
                a->sx[w[2]] = m->bound++; a->sy[w[2]] = m->bound++;
                uint32_t s1[4] = {4u << 16 | 59, w[1], a->sx[w[2]], 7}, s2[4] = {4u << 16 | 59, w[1], a->sy[w[2]], 7};
                vins i1, i2; vm_push_words(m, s1, 4, &i1); vm_push_words(m, s2, 4, &i2); vl_insert(&nl, nl.n, i1); vl_insert(&nl, nl.n, i2);
                continue;
            }
            if ((op == 65 || op == 66) && w[2] < nb) {
                const uint32_t r = root_of(a, w[2]);
                if (r && r < nb && (a->nzv[r] || a->src[r]) && sptr(a, w[3], 0)) {
                    for (int d = 0; d < 2; d++) {
                        uint32_t v[32]; int k2 = 0; v[k2++] = sptr(a, w[3], d); for (uint32_t q = 4; q < wc && k2 < 32; q++) v[k2++] = w[q];
                        const uint32_t c = EM(a, op, w[1], 0, v, k2); if (d) a->sy[w[2]] = c; else a->sx[w[2]] = c;
                    }
                }
                continue;
            }
            if (op == 62) {
                const uint32_t r = root_of(a, w[1]);
                if (r && r < nb && a->nzv[r] && !a->src[r] && sptr(a, w[1], 0)) {
                    const uint32_t t = type_of(a, w[2]);
                    for (int d = 0; d < 2; d++) { const uint32_t v[2] = {sptr(a, w[1], d), nzop(a, w[2]) ? (d ? a->dy[w[2]] : a->dx[w[2]]) : vc_null(m, t)}; EM(a, 62, 0, 0, v, 2); }
                }
                continue;
            }
            int rt, rs; uint16_t pos[512]; vbr_ids(w, wc, pos, 512, &rt, &rs);
            if (!rs || w[rs] >= nb || !a->need[w[rs]] || !a->nz[w[rs]]) continue;
            const uint32_t x = w[rs];
            if (op == 61) { for (int d = 0; d < 2; d++) E1(a, 61, w[1], sptr(a, w[3], d), d ? a->dy[x] : a->dx[x]); continue; }
            if (op == 245) {
                for (int d = 0; d < 2; d++) {
                    uint32_t v[40]; int k2 = 0;
                    for (uint32_t q = 3; q + 1 < wc && k2 + 1 < 40; q += 2) { v[k2++] = D(a, w[q], d); v[k2++] = w[q + 1]; }
                    EM(a, 245, w[1], d ? a->dy[x] : a->dx[x], v, k2);
                }
                continue;
            }
            for (int d = 0; d < 2; d++) if (rule(a, w, d, d ? a->dy[x] : a->dx[x])) FAIL(ETR_VBR_W_AD_OP, op);
        }
        if (m->bad) { free(nl.v); FAIL(ETR_VBR_W_MALFORMED, 0); }
        // the Phis' derivatives must stay at the block's top: they follow their phis (emitted right after each), nothing else moves
        free(F->v); *F = nl;
    }
done:
#undef FAIL
    free(a->dsec); free(a->didx); free(a->need); free(a->nz); free(a->needv); free(a->nzv); free(a->src); free(a->dx); free(a->dy); free(a->sx); free(a->sy);
    if (why) res->why = why;
    return why;
}
