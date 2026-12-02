// [ETERNAL route B 5.20 V1 2.12] The resolve module of the visibility buffer: what and why in hle_etr_vkn_vbr_spv.h. Pure C, no Vulkan.
// Parts: a module of instructions by section (one word arena, lists of (offset, count)); the id operands of every opcode we accept (an
// unknown opcode refuses the program); the vertex stage's and the fragment stage's interfaces turned into Private variables; the forward
// differentiation of the fragment stage (hle_etr_vkn_vbr_ad.c); the merge of glue + VS + FS (ids offset, scalar types deduplicated) and
// the new entry point.
#include "hle_etr_vkn_vbr_spv.h"
#include "hle_etr_vkn_vbr_int.h"
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_vbr_glue.inc"

static const char *const k_why[ETR_VBR_W_N] = {"-", "malformed", "an opcode the resolve does not take", "vertex stage interface", "fragment stage interface",
                                              "more varyings than slots", "a varying / record type", "a value on the way to a derivative the rules do not know",
                                              "a function call on the way to a derivative", "a variable on the way to a derivative", "a sample form (projective / sparse / query lod)",
                                              "specialization ids of both stages", "the glue", "a decoration group", "an execution mode"};
const char *etr_vkn_vbr_why(int why) { return why >= 0 && why < ETR_VBR_W_N ? k_why[why] : "?"; }

// ---------------------------------------------------------------- the module
int vm_push_words(vmod *m, const uint32_t *w, uint32_t n, vins *o) {
    if (m->an + n > m->acap) {
        size_t c = m->acap ? m->acap * 2 : 65536; while (c < m->an + n) c *= 2;
        uint32_t *a = realloc(m->a, c * 4); if (!a) { m->bad = 1; return -1; }
        m->a = a; m->acap = c;
    }
    memcpy(m->a + m->an, w, (size_t)n * 4); o->off = (uint32_t)m->an; o->n = n; m->an += n;
    return 0;
}
int vl_insert(vlist *l, size_t at, vins i) {
    if (l->n == l->cap) { size_t c = l->cap ? l->cap * 2 : 256; vins *v = realloc(l->v, c * sizeof *v); if (!v) return -1; l->v = v; l->cap = c; }
    if (at > l->n) at = l->n;
    memmove(l->v + at + 1, l->v + at, (l->n - at) * sizeof *l->v); l->v[at] = i; l->n++;
    return 0;
}
int vm_add(vmod *m, int sec, const uint32_t *w, uint32_t n) {   // appends an instruction to a section
    vins i; if (vm_push_words(m, w, n, &i) || vl_insert(&m->s[sec], m->s[sec].n, i)) { m->bad = 1; return -1; }
    return 0;
}
void vm_free(vmod *m) { free(m->a); for (int s = 0; s < VS_N; s++) free(m->s[s].v); memset(m, 0, sizeof *m); }

static int strwords(const uint32_t *w, uint32_t n, uint32_t at) {   // the words of a literal string starting at w[at] (0 = runs past n)
    for (uint32_t k = at; k < n; k++) { const uint32_t x = w[k]; if (!(x & 0xff) || !(x & 0xff00) || !(x & 0xff0000) || !(x & 0xff000000u)) return (int)(k - at + 1); }
    return 0;
}
// The id operands of an instruction: positions (word indexes) into pos; *rt / *rs the result type / result position (0 = none). -1 = an
// opcode we do not take (the program is not resolved).
int vbr_ids(const uint32_t *w, uint32_t n, uint16_t *pos, int cap, int *rt, int *rs) {
    const uint32_t op = w[0] & 0xffff; int c = 0; *rt = *rs = 0;
#define P(k) do { if ((k) < n) { if (c >= cap) return -1; pos[c++] = (uint16_t)(k); } } while (0)
#define REST(k) do { for (uint32_t _q = (k); _q < n; _q++) P(_q); } while (0)
#define TR() do { *rt = 1; *rs = 2; P(1); P(2); } while (0)
    switch (op) {
        case 0: case 2: case 3: case 4: case 10: case 14: case 17: case 330: case 252: case 253: case 255: case 4416: case 5380: case 317: case 56: return 0;
        case 5: case 6: case 16: case 71: case 72: case 5632: case 5633: P(1); return c;
        case 7: case 11: case 73: *rs = 1; P(1); return c;
        case 8: P(1); return c;
        case 15: { P(2); const int s = strwords(w, n, 3); if (!s) return -1; REST(3 + (uint32_t)s); return c; }
        case 331: P(1); REST(3); return c;
        case 74: REST(1); return c;
        case 75: P(1); for (uint32_t k = 2; k + 1 < n; k += 2) P(k); return c;
        case 332: P(1); REST(3); return c;
        case 19: case 20: case 21: case 22: case 26: case 31: case 34: case 35: case 36: case 37: case 38: *rs = 1; P(1); return c;
        case 23: case 24: case 25: case 27: case 29: *rs = 1; P(1); P(2); return c;
        case 28: *rs = 1; P(1); P(2); P(3); return c;
        case 30: case 33: *rs = 1; REST(1); return c;
        case 32: *rs = 1; P(1); P(3); return c;
        case 39: P(1); return c;
        case 41: case 42: case 43: case 45: case 46: case 48: case 49: case 50: case 1: case 55: TR(); return c;
        case 44: case 51: TR(); REST(3); return c;
        case 52: { TR(); if (n < 4) return -1; const uint32_t io = w[3];
                   if (io == 81) P(4); else if (io == 79 || io == 82) { P(4); P(5); } else REST(4);
                   return c; }
        case 54: TR(); P(4); return c;
        case 57: TR(); REST(3); return c;
        case 59: TR(); if (n > 4) P(4); return c;
        case 61: TR(); P(3); return c;
        case 62: case 63: P(1); P(2); return c;
        case 64: P(1); P(2); P(3); return c;
        case 60: case 65: case 66: case 67: case 70: case 77: case 78: case 80: case 83: case 84: case 86: case 100: case 101: case 102: case 103: case 104:
        case 105: case 106: case 107: TR(); REST(3); return c;
        case 68: TR(); P(3); return c;
        case 79: TR(); P(3); P(4); return c;
        case 81: TR(); P(3); return c;
        case 82: TR(); P(3); P(4); return c;
        case 87: case 88: case 91: case 92: case 95: case 98: TR(); P(3); P(4); REST(6); return c;      // (word 5: the image operands mask)
        case 89: case 90: case 93: case 94: case 96: case 97: TR(); P(3); P(4); P(5); REST(7); return c;
        case 99: P(1); P(2); P(3); REST(5); return c;
        case 12: TR(); P(3); REST(5); return c;
        case 246: P(1); P(2); return c;
        case 247: P(1); return c;
        case 248: *rs = 1; P(1); return c;
        case 249: case 254: P(1); return c;
        case 250: P(1); P(2); P(3); return c;
        case 251: P(1); P(2); for (uint32_t k = 4; k < n; k += 2) P(k); return c;
        case 224: case 225: REST(1); return c;
        case 228: REST(1); return c;
        case 245: TR(); REST(3); return c;
        default: break;
    }
    if ((op >= 109 && op <= 124) || (op >= 126 && op <= 152) || (op >= 154 && op <= 205) || (op >= 207 && op <= 215) || (op >= 227 && op <= 242 && op != 228) ||
        op == 4447 || op == 5341) { TR(); REST(3); return c; }   // (conversions, arithmetic, relational / bit, derivatives, atomics)
    return -1;
#undef P
#undef REST
#undef TR
}

static int section_of(uint32_t op, int in_fn) {
    if (in_fn) return VS_FUNC;
    switch (op) {
        case 17: return VS_CAP;
        case 10: return VS_EXT;
        case 11: return VS_IMP;
        case 14: return VS_MODEL;
        case 15: return VS_ENTRY;
        case 16: case 331: return VS_MODE;
        case 2: case 3: case 4: case 5: case 6: case 7: case 330: return VS_DEBUG;
        case 71: case 72: case 73: case 74: case 75: case 332: case 5632: case 5633: return VS_ANNO;
        default: return VS_GLOB;
    }
}
int vm_parse(vmod *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m);
    if (!w || n < 5 || w[0] != 0x07230203u || w[3] < 2 || w[3] > (1u << 22)) return -1;
    m->version = w[1]; m->bound = w[3];
    int in_fn = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { vm_free(m); return -1; }
        if (op == 54) in_fn = 1;
        if (op != 8 && op != 317 && vm_add(m, section_of(op, in_fn), w + i, wc)) { vm_free(m); return -1; }
        i += wc;
    }
    return m->bad ? -1 : 0;
}
int vm_emit(const vmod *m, uint32_t **out, size_t *nout) {
    size_t t = 5; for (int s = 0; s < VS_N; s++) for (size_t k = 0; k < m->s[s].n; k++) t += m->s[s].v[k].n;
    uint32_t *o = malloc(t * 4); if (!o) return -1;
    o[0] = 0x07230203u; o[1] = 0x00010300u; o[2] = 0; o[3] = m->bound; o[4] = 0;
    size_t p = 5;
    for (int s = 0; s < VS_N; s++) for (size_t k = 0; k < m->s[s].n; k++) { memcpy(o + p, m->a + m->s[s].v[k].off, m->s[s].v[k].n * 4ull); p += m->s[s].v[k].n; }
    *out = o; *nout = t;
    return 0;
}

// ---------------------------------------------------------------- types and constants found or added (globals)
static int same(const vmod *m, const vins *i, const uint32_t *w, uint32_t n, uint32_t skip) {   // equal but for the result word at `skip`
    if (i->n != n) return 0;
    const uint32_t *a = m->a + i->off;
    for (uint32_t k = 0; k < n; k++) if (k != skip && a[k] != w[k]) return 0;
    return 1;
}
static uint32_t find_add(vmod *m, uint32_t *w, uint32_t n, uint32_t rpos) {   // w[rpos] = the result (filled); the found / new id
    const vlist *g = &m->s[VS_GLOB];
    for (size_t k = 0; k < g->n; k++) if (same(m, &g->v[k], w, n, rpos)) return m->a[g->v[k].off + rpos];
    w[rpos] = m->bound++;
    if (vm_add(m, VS_GLOB, w, n)) return 0;
    return w[rpos];
}
uint32_t vt_void(vmod *m) { uint32_t w[2] = {2u << 16 | 19, 0}; return find_add(m, w, 2, 1); }
uint32_t vt_bool(vmod *m) { uint32_t w[2] = {2u << 16 | 20, 0}; return find_add(m, w, 2, 1); }
uint32_t vt_int(vmod *m, int sgn) { uint32_t w[4] = {4u << 16 | 21, 0, 32, (uint32_t)sgn}; return find_add(m, w, 4, 1); }
uint32_t vt_float(vmod *m) { uint32_t w[3] = {3u << 16 | 22, 0, 32}; return find_add(m, w, 3, 1); }
uint32_t vt_vec(vmod *m, uint32_t c, uint32_t n) { if (n == 1) return c; uint32_t w[4] = {4u << 16 | 23, 0, c, n}; return find_add(m, w, 4, 1); }
uint32_t vt_ptr(vmod *m, uint32_t sc, uint32_t t) { uint32_t w[4] = {4u << 16 | 32, 0, sc, t}; return find_add(m, w, 4, 1); }
uint32_t vt_fn0(vmod *m) { uint32_t w[3] = {3u << 16 | 33, 0, vt_void(m)}; return find_add(m, w, 3, 1); }
uint32_t vc_u32(vmod *m, uint32_t t, uint32_t v) { uint32_t w[4] = {4u << 16 | 43, t, 0, v}; return find_add(m, w, 4, 2); }
uint32_t vc_null(vmod *m, uint32_t t) { uint32_t w[3] = {3u << 16 | 46, t, 0}; return find_add(m, w, 3, 2); }
uint32_t vc_f32(vmod *m, uint32_t t, float f) {   // t: float or a float vector (a splat)
    const vtype ti = vm_type(m, t);
    uint32_t b; memcpy(&b, &f, 4);
    const uint32_t fl = vt_float(m); uint32_t w[4] = {4u << 16 | 43, fl, 0, b}; const uint32_t s = find_add(m, w, 4, 2);
    if (ti.op != 23) return s;
    uint32_t v[7] = {(3u + ti.n) << 16 | 44, t, 0, s, s, s, s};
    return find_add(m, v, 3 + ti.n, 2);
}
// a type's shape (OpTypeFloat / Int / Bool / Vector / ...): op, component type, count
vtype vm_type(const vmod *m, uint32_t t) {
    vtype r; memset(&r, 0, sizeof r);
    const vlist *g = &m->s[VS_GLOB];
    for (size_t k = 0; k < g->n; k++) {
        const uint32_t *w = m->a + g->v[k].off; const uint32_t op = w[0] & 0xffff;
        if (op < 19 || op > 33 || g->v[k].n < 2 || w[1] != t) continue;
        r.op = op; r.n = 1;
        if (op == 23 || op == 24) { r.comp = w[2]; r.n = w[3]; }
        else if (op == 21) { r.width = w[2]; r.sgn = w[3]; }
        else if (op == 22) r.width = w[2];
        else if (op == 32) { r.sc = w[2]; r.comp = w[3]; }
        else if (op == 28 || op == 29 || op == 27) r.comp = w[2];
        else if (op == 25) { r.comp = w[2]; r.dim = w[3]; }
        return r;
    }
    return r;
}
// the definition table: for every id the section and index of the instruction that defines it (or -1)
int vm_defs(const vmod *m, int32_t *sec, int32_t *idx) {
    for (uint32_t i = 0; i < m->bound; i++) { sec[i] = -1; idx[i] = -1; }
    uint16_t pos[512]; int rt, rs;
    for (int s = 0; s < VS_N; s++)
        for (size_t k = 0; k < m->s[s].n; k++) {
            const uint32_t *w = m->a + m->s[s].v[k].off;
            if (vbr_ids(w, m->s[s].v[k].n, pos, 512, &rt, &rs) < 0) return -(int)(w[0] & 0xffff) - 1;
            if (rs && w[rs] < m->bound) { sec[w[rs]] = s; idx[w[rs]] = (int32_t)k; }
        }
    return 0;
}

// ---------------------------------------------------------------- the stages' interfaces -> Private
static int is_io_deco(uint32_t d) { return d == 30 || d == 31 || d == 14 || d == 13 || d == 16 || d == 17 || d == 18 || d == 11 || d == 15 || d == 32; }
// The entry point of model `model`: its function, its interface ids (up to cap). 0 = found.
static int entry_of(const vmod *m, uint32_t model, uint32_t *fn, uint32_t *ifc, int cap, int *ni) {
    for (size_t k = 0; k < m->s[VS_ENTRY].n; k++) {
        const uint32_t *w = m->a + m->s[VS_ENTRY].v[k].off; const uint32_t n = m->s[VS_ENTRY].v[k].n;
        if (n < 4 || w[1] != model) continue;
        *fn = w[2]; const int s = strwords(w, n, 3); if (!s) return -1;
        *ni = 0; for (uint32_t q = 3 + (uint32_t)s; q < n && *ni < cap; q++) ifc[(*ni)++] = w[q];
        return 0;
    }
    return -1;
}
static int deco_of(const vmod *m, uint32_t id, uint32_t d, uint32_t *val) {   // OpDecorate id d [val]: 1 = present
    for (size_t k = 0; k < m->s[VS_ANNO].n; k++) {
        const uint32_t *w = m->a + m->s[VS_ANNO].v[k].off;
        if ((w[0] & 0xffff) == 71 && m->s[VS_ANNO].v[k].n >= 3 && w[1] == id && w[2] == d) { if (val) *val = m->s[VS_ANNO].v[k].n >= 4 ? w[3] : 0; return 1; }
    }
    return 0;
}
static int member_builtin(const vmod *m, uint32_t st, uint32_t bi) {   // the member of struct type st decorated BuiltIn bi (-1 = none)
    for (size_t k = 0; k < m->s[VS_ANNO].n; k++) {
        const uint32_t *w = m->a + m->s[VS_ANNO].v[k].off;
        if ((w[0] & 0xffff) == 72 && m->s[VS_ANNO].v[k].n >= 5 && w[1] == st && w[3] == 11 && w[4] == bi) return (int)w[2];
    }
    return -1;
}
// Every Input (and with outs, every Output) variable and pointer type -> Private; their IO decorations (and the member decorations / Block of
// the struct types they point to) dropped. vars[]: the variables turned.
static void to_private(vmod *m, int outs, const uint32_t *vars, int nv) {
    uint32_t *pst = calloc(m->bound, 4); int np = 0;   // struct types to clean
    for (size_t k = 0; k < m->s[VS_GLOB].n; k++) {
        uint32_t *w = m->a + m->s[VS_GLOB].v[k].off; const uint32_t op = w[0] & 0xffff;
        if (op == 32 && (w[2] == 1 || (outs && w[2] == 3))) {
            const vtype t = vm_type(m, w[3]); if (t.op == 30 && pst) { pst[np++] = w[3]; }
            w[2] = 6;
        }
        if (op == 59 && (w[3] == 1 || (outs && w[3] == 3))) w[3] = 6;
    }
    vlist *a = &m->s[VS_ANNO];
    size_t o = 0;
    for (size_t k = 0; k < a->n; k++) {
        const uint32_t *w = m->a + a->v[k].off; const uint32_t op = w[0] & 0xffff; int drop = 0;
        if (op == 71 && a->v[k].n >= 3) {
            for (int q = 0; q < nv; q++) if (w[1] == vars[q] && is_io_deco(w[2])) drop = 1;
            for (int q = 0; q < np && pst; q++) if (w[1] == pst[q] && (w[2] == 2 || w[2] == 3)) drop = 1;   // Block / BufferBlock
        }
        if (op == 72 && a->v[k].n >= 4) for (int q = 0; q < np && pst; q++) if (w[1] == pst[q] && is_io_deco(w[3])) drop = 1;
        if (!drop) a->v[o++] = a->v[k];
    }
    a->n = o;
    free(pst);
}
static uint32_t var_pointee(const vmod *m, uint32_t var) {
    for (size_t k = 0; k < m->s[VS_GLOB].n; k++) {
        const uint32_t *w = m->a + m->s[VS_GLOB].v[k].off;
        if ((w[0] & 0xffff) == 59 && w[2] == var) return vm_type(m, w[1]).comp;
    }
    return 0;
}
static uint32_t var_sc(const vmod *m, uint32_t var) {
    for (size_t k = 0; k < m->s[VS_GLOB].n; k++) {
        const uint32_t *w = m->a + m->s[VS_GLOB].v[k].off;
        if ((w[0] & 0xffff) == 59 && w[2] == var) return w[3];
    }
    return 0xffffffffu;
}
static int is_float_vec(const vmod *m, uint32_t t, uint32_t *nc) {   // float or float vector: its component count
    const vtype ti = vm_type(m, t);
    if (ti.op == 22 && ti.width == 32) { *nc = 1; return 1; }
    if (ti.op == 23) { const vtype c = vm_type(m, ti.comp); if (c.op == 22 && c.width == 32) { *nc = ti.n; return 1; } }
    return 0;
}
static int is_uvec4(const vmod *m, uint32_t t) { const vtype ti = vm_type(m, t); if (ti.op != 23 || ti.n != 4) return 0; const vtype c = vm_type(m, ti.comp); return c.op == 21 && c.width == 32; }
static int pc_used(const vmod *m) {   // 1 = a PushConstant variable is referenced by a function (the glue has the only block)
    uint16_t pos[512]; int rt, rs;
    for (size_t k = 0; k < m->s[VS_GLOB].n; k++) {
        const uint32_t *w = m->a + m->s[VS_GLOB].v[k].off;
        if ((w[0] & 0xffff) != 59 || w[3] != 9) continue;
        const uint32_t v = w[2];
        for (size_t f = 0; f < m->s[VS_FUNC].n; f++) {
            const uint32_t *x = m->a + m->s[VS_FUNC].v[f].off; const int c = vbr_ids(x, m->s[VS_FUNC].v[f].n, pos, 512, &rt, &rs);
            for (int q = 0; q < c; q++) if ((int)pos[q] != rs && x[pos[q]] == v) return 1;
        }
    }
    return 0;
}

int vbr_vs_prep(vmod *m, const etr_vbr_plan *p, vbr_vs *o) {
    memset(o, 0, sizeof *o); memset(o->out, 0, sizeof o->out); o->pos_member = -1;
    uint32_t ifc[64]; int ni = 0;
    if (entry_of(m, 0, &o->main, ifc, 64, &ni)) return ETR_VBR_W_VSIO;
    if (pc_used(m)) return ETR_VBR_W_VSIO;
    uint32_t conv[64]; int nc = 0;
    for (int q = 0; q < ni; q++) {
        const uint32_t v = ifc[q], sc = var_sc(m, v), t = var_pointee(m, v); uint32_t loc = 0, bi = 0;
        if (sc != 1 && sc != 3) continue;
        conv[nc++] = v;
        if (deco_of(m, v, 11, &bi)) {
            if (sc == 1) { if (bi != 42) return ETR_VBR_W_VSIO; const vtype ti = vm_type(m, t); if (ti.op != 21 || ti.width != 32) return ETR_VBR_W_TYPE; o->vid = v; o->vid_sgn = ti.sgn; }
            else if (bi == 0) { o->pos_var = v; o->pos_member = -1; }
            continue;
        }
        if (sc == 3 && vm_type(m, t).op == 30) { const int mb = member_builtin(m, t, 0); if (mb >= 0) { o->pos_var = v; o->pos_member = mb; } continue; }
        if (!deco_of(m, v, 30, &loc) || loc >= 32) { if (sc == 1) return ETR_VBR_W_VSIO; continue; }
        if (sc == 1) {
            int f = -1; for (uint32_t r = 0; r < p->nvec && r < ETR_VBR_RECV; r++) if (p->vs_loc[r] == loc) f = (int)r;
            if (f < 0) return ETR_VBR_W_VSIO;   // an input the record does not carry (not pulled)
            if (!is_uvec4(m, t)) return ETR_VBR_W_TYPE;
            o->rec[f] = v;
        } else { o->out[loc] = v; o->out_t[loc] = t; }
    }
    if (!o->pos_var) return ETR_VBR_W_VSIO;
    to_private(m, 1, conv, nc);
    m->s[VS_ENTRY].n = 0; m->s[VS_MODE].n = 0; m->s[VS_DEBUG].n = 0;
    return 0;
}
int vbr_fs_prep(vmod *m, const etr_vbr_plan *p, vbr_fs *o) {
    memset(o, 0, sizeof *o);
    uint32_t ifc[64]; int ni = 0;
    if (entry_of(m, 4, &o->main, ifc, 64, &ni)) return ETR_VBR_W_FSIO;
    if (pc_used(m)) return ETR_VBR_W_FSIO;
    for (size_t k = 0; k < m->s[VS_MODE].n; k++) {
        const uint32_t *w = m->a + m->s[VS_MODE].v[k].off;
        if ((w[0] & 0xffff) != 16 || m->s[VS_MODE].v[k].n < 3) return ETR_VBR_W_MODE;
        if (w[2] != 7 && w[2] != 9) return ETR_VBR_W_MODE;   // OriginUpperLeft, EarlyFragmentTests (dropped) only
    }
    uint32_t conv[64]; int nc = 0;
    for (int q = 0; q < ni; q++) {
        const uint32_t v = ifc[q], sc = var_sc(m, v), t = var_pointee(m, v); uint32_t loc = 0, bi = 0;
        if (sc == 3) {
            if (deco_of(m, v, 11, &bi)) return ETR_VBR_W_FSIO;   // gl_FragDepth / SampleMask of its own
            if (o->nout < 16) o->outv[o->nout++] = v;
            continue;
        }
        if (sc != 1) continue;
        conv[nc++] = v;
        if (deco_of(m, v, 11, &bi)) { if (bi != 15) return ETR_VBR_W_FSIO; o->fc = v; continue; }
        if (!deco_of(m, v, 30, &loc) || loc >= 32) return ETR_VBR_W_FSIO;
        int f = -1; for (uint32_t r = 0; r < p->nvec && r < ETR_VBR_RECV; r++) if (p->fs_loc[r] == loc) f = (int)r;
        if (f >= 0) { if (!is_uvec4(m, t)) return ETR_VBR_W_TYPE; o->rec[f] = v; continue; }
        if (deco_of(m, v, 13, NULL)) return ETR_VBR_W_FSIO;   // NoPerspective (not taken in V1)
        uint32_t ncomp; if (!is_float_vec(m, t, &ncomp)) return ETR_VBR_W_TYPE;
        if (o->nin >= ETR_VBR_SLOTS) return ETR_VBR_W_SLOTS;
        o->in[o->nin] = v; o->in_loc[o->nin] = loc; o->in_t[o->nin] = t; o->in_n[o->nin] = ncomp; o->in_flat[o->nin] = (uint8_t)deco_of(m, v, 14, NULL); o->nin++;
    }
    to_private(m, 0, conv, nc);
    m->s[VS_ENTRY].n = 0; m->s[VS_MODE].n = 0; m->s[VS_DEBUG].n = 0;
    return 0;
}

// ---------------------------------------------------------------- the merge
static void offset_ids(vmod *m, uint32_t base) {
    uint16_t pos[512]; int rt, rs;
    for (int s = 0; s < VS_N; s++)
        for (size_t k = 0; k < m->s[s].n; k++) {
            uint32_t *w = m->a + m->s[s].v[k].off; const int c = vbr_ids(w, m->s[s].v[k].n, pos, 512, &rt, &rs);
            for (int q = 0; q < c; q++) w[pos[q]] += base;
        }
    m->bound += base;
}
static int is_dedup_type(uint32_t op) { return (op >= 19 && op <= 27) || op == 33; }
// copies src's instructions into dst (ids already offset), the scalar types / imports deduplicated through rep[] (old id -> canonical)
static int merge_into(vmod *d, const vmod *s, uint32_t *rep, int skip_fn, uint32_t skip_id) {
    uint16_t pos[512]; int rt, rs;
    for (int sec = 0; sec < VS_N; sec++) {
        if (sec == VS_ENTRY || sec == VS_MODE || sec == VS_DEBUG || sec == VS_MODEL) continue;
        int skipping = 0;
        for (size_t k = 0; k < s->s[sec].n; k++) {
            const uint32_t n = s->s[sec].v[k].n; uint32_t buf[1024]; uint32_t *w = n <= 1024 ? buf : malloc(n * 4ull);
            if (!w) return -1;
            memcpy(w, s->a + s->s[sec].v[k].off, n * 4ull);
            const uint32_t op = w[0] & 0xffff;
            if (sec == VS_FUNC) {   // (the glue's own main is dropped)
                if (op == 54 && skip_fn && w[2] == skip_id) skipping = 1;
                if (skipping) { if (op == 56) skipping = 0; if (w != buf) free(w); continue; }
            }
            const int c = vbr_ids(w, n, pos, 512, &rt, &rs);
            if (c < 0) { if (w != buf) free(w); return -1; }
            for (int q = 0; q < c; q++) if ((int)pos[q] != rs && rep[w[pos[q]]]) w[pos[q]] = rep[w[pos[q]]];
            int drop = 0;
            if (sec == VS_CAP) for (size_t j = 0; j < d->s[VS_CAP].n; j++) if (d->a[d->s[VS_CAP].v[j].off + 1] == w[1]) drop = 1;
            if (sec == VS_EXT) for (size_t j = 0; j < d->s[VS_EXT].n; j++) if (same(d, &d->s[VS_EXT].v[j], w, n, 0xffffffffu)) drop = 1;
            if (sec == VS_IMP) for (size_t j = 0; j < d->s[VS_IMP].n; j++) if (same(d, &d->s[VS_IMP].v[j], w, n, 1)) { rep[w[1]] = d->a[d->s[VS_IMP].v[j].off + 1]; drop = 1; }
            if (sec == VS_GLOB && is_dedup_type(op))
                for (size_t j = 0; j < d->s[VS_GLOB].n; j++) if (same(d, &d->s[VS_GLOB].v[j], w, n, 1)) { rep[w[1]] = d->a[d->s[VS_GLOB].v[j].off + 1]; drop = 1; break; }
            if (!drop && vm_add(d, sec, w, n)) { if (w != buf) free(w); return -1; }
            if (w != buf) free(w);
        }
    }
    return 0;
}
static uint32_t name_id(const vmod *m, const char *name, int prefix) {   // the id OpName gives `name` (prefix: the name starts with it)
    const size_t L = strlen(name);
    for (size_t k = 0; k < m->s[VS_DEBUG].n; k++) {
        const uint32_t *w = m->a + m->s[VS_DEBUG].v[k].off;
        if ((w[0] & 0xffff) != 5 || m->s[VS_DEBUG].v[k].n < 3) continue;
        const char *s = (const char *)(w + 2); const size_t sl = strnlen(s, (m->s[VS_DEBUG].v[k].n - 2) * 4ull);
        if (prefix ? sl >= L && !memcmp(s, name, L) : sl == L && !memcmp(s, name, L)) return w[1];
    }
    return 0;
}

// ---------------------------------------------------------------- the new entry point
typedef struct { vmod *m; vlist *f; } em_t;
static uint32_t E(em_t *e, uint32_t op, uint32_t rt, int has_r, const uint32_t *a, int na) {   // emits op [rt] [r] a...: the result (0 = none)
    uint32_t w[32]; int n = 1; uint32_t r = 0;
    if (rt) w[n++] = rt;
    if (has_r) { r = e->m->bound++; w[n++] = r; }
    for (int k = 0; k < na && n < 32; k++) w[n++] = a[k];
    w[0] = (uint32_t)n << 16 | op;
    vins i; if (vm_push_words(e->m, w, (uint32_t)n, &i) || vl_insert(e->f, e->f->n, i)) e->m->bad = 1;
    return r;
}
static uint32_t ld(em_t *e, uint32_t t, uint32_t p) { return E(e, 61, t, 1, &p, 1); }
static void st(em_t *e, uint32_t p, uint32_t v) { const uint32_t a[2] = {p, v}; E(e, 62, 0, 0, a, 2); }
static uint32_t ch(em_t *e, uint32_t pt, uint32_t base, uint32_t idx) { const uint32_t a[2] = {base, idx}; return E(e, 65, pt, 1, a, 2); }
// vec4 v -> type t (float / vecN)
static uint32_t narrow(em_t *e, uint32_t t, uint32_t n, uint32_t v) {
    if (n == 4) return v;
    if (n == 1) { const uint32_t a[2] = {v, 0}; return E(e, 81, t, 1, a, 2); }
    uint32_t a[6] = {v, v, 0, 1, 2, 3}; return E(e, 79, t, 1, a, 2 + (int)n);
}
static uint32_t widen(em_t *e, uint32_t v4, uint32_t fl, uint32_t n, uint32_t v) {   // type of n floats -> vec4 (zeros after)
    if (n == 4) return v;
    uint32_t z = vc_f32(e->m, fl, 0.0f), a[4] = {z, z, z, z};
    if (n == 1) { a[0] = v; return E(e, 80, v4, 1, a, 4); }
    uint32_t b[5]; int k = 0; b[k++] = v; for (uint32_t q = n; q < 4; q++) b[k++] = z;
    return E(e, 80, v4, 1, b, k);
}

int etr_vkn_vbr_fuse(const uint32_t *vs, size_t nvs, const uint32_t *fs, size_t nfs, const etr_vbr_plan *p, uint32_t **out, size_t *nout, etr_vbr_res *r) {
    etr_vbr_res dummy; if (!r) r = &dummy;
    memset(r, 0, sizeof *r);
    vmod G, V, F, M; memset(&G, 0, sizeof G); memset(&V, 0, sizeof V); memset(&F, 0, sizeof F); memset(&M, 0, sizeof M);
    uint32_t *rep = NULL; int why = 0;
#define FAIL(x) do { why = (x); goto done; } while (0)
    if (!p || p->nvec > ETR_VBR_RECV || !out || !nout) FAIL(ETR_VBR_W_MALFORMED);
    const uint32_t *gw = p->reverse ? k_vbr_glue1 : k_vbr_glue0; const size_t gn = p->reverse ? sizeof k_vbr_glue1 / 4 : sizeof k_vbr_glue0 / 4;
    if (vm_parse(&G, gw, gn)) FAIL(ETR_VBR_W_GLUE);
    if (vm_parse(&V, vs, nvs) || vm_parse(&F, fs, nfs)) FAIL(ETR_VBR_W_MALFORMED);
    if (V.version > 0x00010300u || F.version > 0x00010300u) FAIL(ETR_VBR_W_MALFORMED);
    {   // every instruction known (an unknown opcode refuses the program)
        uint16_t pos[512]; int rt, rs; const vmod *ms[2] = {&V, &F};
        for (int q = 0; q < 2; q++) for (int s = 0; s < VS_N; s++) for (size_t k = 0; k < ms[q]->s[s].n; k++) {
            const uint32_t *w = ms[q]->a + ms[q]->s[s].v[k].off;
            if (vbr_ids(w, ms[q]->s[s].v[k].n, pos, 512, &rt, &rs) < 0) { r->why_op = w[0] & 0xffff; FAIL(ETR_VBR_W_OPCODE); }
            if (s == VS_ANNO && ((w[0] & 0xffff) == 73 || (w[0] & 0xffff) == 74 || (w[0] & 0xffff) == 75)) FAIL(ETR_VBR_W_DECOR);
        }
    }
    vbr_vs vi; vbr_fs fi; int w2;
    if ((w2 = vbr_vs_prep(&V, p, &vi))) FAIL(w2);
    if ((w2 = vbr_fs_prep(&F, p, &fi))) FAIL(w2);
    for (int s = 0; s < fi.nin; s++) if (!vi.out[fi.in_loc[s]]) FAIL(ETR_VBR_W_FSIO);   // (a varying the vertex stage does not write)
    for (int s = 0; s < fi.nin; s++) { uint32_t nc; if (!is_float_vec(&V, vi.out_t[fi.in_loc[s]], &nc)) FAIL(ETR_VBR_W_TYPE); fi.vs_n[s] = nc; }
    r->varyings = (uint32_t)fi.nin;
    if ((w2 = vbr_ad(&F, &fi, r))) FAIL(w2);
    {   // specialization ids of both stages must not meet
        const vmod *ms[2] = {&V, &F}; uint32_t ids[2][256]; int n[2] = {0, 0};
        for (int q = 0; q < 2; q++) for (size_t k = 0; k < ms[q]->s[VS_ANNO].n; k++) {
            const uint32_t *w = ms[q]->a + ms[q]->s[VS_ANNO].v[k].off;
            if ((w[0] & 0xffff) == 71 && ms[q]->s[VS_ANNO].v[k].n >= 4 && w[2] == 1 && n[q] < 256) ids[q][n[q]++] = w[3];
        }
        for (int a = 0; a < n[0]; a++) for (int b = 0; b < n[1]; b++) if (ids[0][a] == ids[1][b]) FAIL(ETR_VBR_W_SPEC);
    }
    // the glue's names, before the merge drops the debug section
    uint32_t gfn = 0, gifc[8]; int gni = 0;
    if (entry_of(&G, 4, &gfn, gifc, 8, &gni)) FAIL(ETR_VBR_W_GLUE);
    const char *const gn_[] = {"vbr_a(", "vbr_b(", "vbr_rec", "vbr_vidx", "vbr_pos", "vbr_v", "vbr_i", "vbr_dx", "vbr_dy", "vbr_fc", "vbr_fcdx", "vbr_fcdy", "vbr_id"};
    uint32_t gid[13];
    for (int q = 0; q < 13; q++) if (!(gid[q] = name_id(&G, gn_[q], q < 2))) FAIL(ETR_VBR_W_GLUE);
    for (size_t k = 0; k < G.s[VS_ANNO].n; k++) {   // our set
        uint32_t *w = G.a + G.s[VS_ANNO].v[k].off;
        if ((w[0] & 0xffff) == 71 && G.s[VS_ANNO].v[k].n >= 4 && w[2] == 34) w[3] = p->set;
    }
    G.s[VS_DEBUG].n = 0;
    const uint32_t vb = G.bound, fb = G.bound + V.bound;
    offset_ids(&V, vb); offset_ids(&F, fb);
#define VID(x) ((x) ? (x) + vb : 0)
#define FID(x) ((x) ? (x) + fb : 0)
    M.version = 0x00010300u; M.bound = F.bound;
    rep = calloc(M.bound + 64, 4); if (!rep) FAIL(ETR_VBR_W_MALFORMED);
    {   // the memory model: the glue's (PhysicalStorageBuffer64 GLSL450)
        if (!G.s[VS_MODEL].n) FAIL(ETR_VBR_W_GLUE);
        vm_add(&M, VS_MODEL, G.a + G.s[VS_MODEL].v[0].off, G.s[VS_MODEL].v[0].n);
    }
    if (merge_into(&M, &G, rep, 1, gfn) || merge_into(&M, &V, rep, 0, 0) || merge_into(&M, &F, rep, 0, 0)) FAIL(ETR_VBR_W_MALFORMED);
    {   // decorations / later uses of deduplicated ids (an id used before its canonical form was known: the annotations come first)
        uint16_t pos[512]; int rt, rs;
        for (int s = 0; s < VS_N; s++) for (size_t k = 0; k < M.s[s].n; k++) {
            uint32_t *w = M.a + M.s[s].v[k].off; const int c = vbr_ids(w, M.s[s].v[k].n, pos, 512, &rt, &rs);
            for (int q = 0; q < c; q++) if ((int)pos[q] != rs && w[pos[q]] < M.bound && rep[w[pos[q]]]) w[pos[q]] = rep[w[pos[q]]];
        }
    }
#define RP(x) ((x) && rep[(x)] ? rep[(x)] : (x))
    // the new main
    {
        const uint32_t fl = vt_float(&M), u32 = vt_int(&M, 0), i32 = vt_int(&M, 1), v4 = vt_vec(&M, fl, 4), uv4 = vt_vec(&M, u32, 4);
        const uint32_t pv4 = vt_ptr(&M, 6, v4), puv4 = vt_ptr(&M, 6, uv4), pu = vt_ptr(&M, 6, u32), voidt = vt_void(&M), fn0 = vt_fn0(&M);
        const uint32_t mainid = M.bound++;
        em_t e = {&M, &M.s[VS_FUNC]};
        { const uint32_t a[2] = {0, fn0}; uint32_t w[5] = {5u << 16 | 54, voidt, mainid, 0, fn0}; (void)a; vm_add(&M, VS_FUNC, w, 5); }
        E(&e, 248, 0, 1, NULL, 0);
        { const uint32_t a[1] = {gid[0]}; E(&e, 57, voidt, 1, a, 1); }
        for (uint32_t v = 0; v < p->nvec; v++) {
            const uint32_t vr = VID(vi.rec[v]), fr = FID(fi.rec[v]);
            if (!vr && !fr) continue;
            const uint32_t x = ld(&e, uv4, ch(&e, puv4, gid[2], vc_u32(&M, i32, v)));
            if (vr) st(&e, vr, x);
            if (fr) st(&e, fr, x);
        }
        for (uint32_t k = 0; k < 3; k++) {
            if (vi.vid) {
                uint32_t x = ld(&e, u32, ch(&e, pu, gid[3], vc_u32(&M, i32, k)));
                if (vi.vid_sgn) x = E(&e, 124, i32, 1, &x, 1);
                st(&e, VID(vi.vid), x);
            }
            { const uint32_t a[1] = {VID(vi.main)}; E(&e, 57, voidt, 1, a, 1); }
            const uint32_t pp = vi.pos_member >= 0 ? ch(&e, pv4, VID(vi.pos_var), vc_u32(&M, i32, (uint32_t)vi.pos_member)) : VID(vi.pos_var);
            st(&e, ch(&e, pv4, gid[4], vc_u32(&M, i32, k)), ld(&e, v4, pp));
            for (int s = 0; s < fi.nin; s++) {
                const uint32_t l = fi.in_loc[s], n = fi.vs_n[s];
                const uint32_t x = ld(&e, RP(VID(vi.out_t[l])), VID(vi.out[l]));
                st(&e, ch(&e, pv4, gid[5], vc_u32(&M, i32, k * 8 + (uint32_t)s)), widen(&e, v4, fl, n, x));
            }
        }
        { const uint32_t a[1] = {gid[1]}; E(&e, 57, voidt, 1, a, 1); }
        if (fi.fc) {
            st(&e, FID(fi.fc), ld(&e, v4, gid[9]));
            if (fi.fc_dx) { st(&e, FID(fi.fc_dx), ld(&e, v4, gid[10])); st(&e, FID(fi.fc_dy), ld(&e, v4, gid[11])); }
        }
        for (int s = 0; s < fi.nin; s++) {
            const uint32_t t = RP(FID(fi.in_t[s])), n = fi.in_n[s], is = vc_u32(&M, i32, (uint32_t)s);
            if (fi.in_flat[s]) st(&e, FID(fi.in[s]), narrow(&e, t, n, ld(&e, v4, ch(&e, pv4, gid[5], is))));
            else st(&e, FID(fi.in[s]), narrow(&e, t, n, ld(&e, v4, ch(&e, pv4, gid[6], is))));
            if (fi.in_dx[s]) {
                if (fi.in_flat[s]) { st(&e, FID(fi.in_dx[s]), vc_null(&M, t)); st(&e, FID(fi.in_dy[s]), vc_null(&M, t)); }
                else { st(&e, FID(fi.in_dx[s]), narrow(&e, t, n, ld(&e, v4, ch(&e, pv4, gid[7], is)))); st(&e, FID(fi.in_dy[s]), narrow(&e, t, n, ld(&e, v4, ch(&e, pv4, gid[8], is)))); }
            }
        }
        { const uint32_t a[1] = {FID(fi.main)}; E(&e, 57, voidt, 1, a, 1); }
        E(&e, 253, 0, 0, NULL, 0);
        { uint32_t w[1] = {1u << 16 | 56}; vm_add(&M, VS_FUNC, w, 1); }
        // the entry point: the glue's interface (gl_FragCoord, gl_FragDepth) and the fragment stage's colour outputs
        uint32_t w[64]; int n = 0;
        w[n++] = 0; w[n++] = 4; w[n++] = mainid; w[n++] = 0x6e69616d; w[n++] = 0;
        for (int q = 0; q < gni && n < 60; q++) w[n++] = gifc[q];
        for (int q = 0; q < fi.nout && n < 63; q++) w[n++] = FID(fi.outv[q]);
        w[0] = (uint32_t)n << 16 | 15; vm_add(&M, VS_ENTRY, w, (uint32_t)n);
        uint32_t m1[3] = {3u << 16 | 16, mainid, 7}, m2[3] = {3u << 16 | 16, mainid, 12};   // OriginUpperLeft, DepthReplacing
        vm_add(&M, VS_MODE, m1, 3); vm_add(&M, VS_MODE, m2, 3);
    }
    if (M.bad) FAIL(ETR_VBR_W_MALFORMED);
    if (vm_emit(&M, out, nout)) FAIL(ETR_VBR_W_MALFORMED);
    r->words = (uint32_t)*nout;
done:
#undef FAIL
#undef VID
#undef FID
#undef RP
    vm_free(&G); vm_free(&V); vm_free(&F); vm_free(&M); free(rep);
    r->why = why;
    return why;
}
size_t etr_vkn_vbr_glue(uint32_t set, int reverse, uint32_t *out, size_t cap) {
    const uint32_t *gw = reverse ? k_vbr_glue1 : k_vbr_glue0; const size_t gn = reverse ? sizeof k_vbr_glue1 / 4 : sizeof k_vbr_glue0 / 4;
    if (!out || cap < gn) return 0;
    memcpy(out, gw, gn * 4);
    for (size_t i = 5; i < gn;) { const uint32_t wc = out[i] >> 16; if ((out[i] & 0xffff) == 71 && wc >= 4 && out[i + 2] == 34) out[i + 3] = set; i += wc ? wc : 1; }
    return gn;
}
size_t etr_vkn_vbr_vs(const uint32_t **w) { *w = k_vbr_vs; return sizeof k_vbr_vs / 4; }
