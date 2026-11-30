// [ETERNAL route B 5.3а 30.11] The input-attachment variant of a full-screen fragment module: hle_etr_vkn_onchip_spv.h has the rule and
// the proof. Pure (no Vulkan, no game state): the host test runs it on the live light module and on fixtures.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_onchip_spv.h"

enum {   // opcodes / enums used here
    OP_NAME = 5, OP_EXTINST_IMPORT = 11, OP_EXTINST = 12, OP_ENTRY = 15, OP_CAPABILITY = 17, OP_TYPE_BOOL = 20, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22,
    OP_TYPE_VECTOR = 23, OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLED_IMAGE = 27, OP_TYPE_POINTER = 32, OP_CONSTANT_TRUE = 41, OP_CONSTANT_FALSE = 42, OP_CONSTANT = 43,
    OP_CONSTANT_COMPOSITE = 44, OP_FUNCTION = 54, OP_FUNCTION_PARAMETER = 55, OP_FUNCTION_END = 56, OP_FUNCTION_CALL = 57, OP_VARIABLE = 59, OP_LOAD = 61,
    OP_STORE = 62, OP_ACCESS_CHAIN = 65, OP_IN_BOUNDS_ACCESS_CHAIN = 66, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72, OP_COMPOSITE_CONSTRUCT = 80,
    OP_COPY_OBJECT = 83, OP_IMAGE_FETCH = 95, OP_IMAGE_READ = 98, OP_IMAGE = 100, OP_CONVERT_F_TO_S = 110, OP_IADD = 128, OP_ISUB = 130, OP_FDIV = 136,
    OP_LOGICAL_NOT = 168, OP_SELECT = 169, OP_IEQUAL = 170, OP_INOTEQUAL = 171, OP_FORD_EQUAL = 180, OP_FUNORD_EQUAL = 181, OP_FORD_NOTEQUAL = 182,
    OP_FUNORD_NOTEQUAL = 183, OP_LOOP_MERGE = 246, OP_SELECTION_MERGE = 247, OP_LABEL = 248, OP_BRANCH = 249, OP_BRANCH_CONDITIONAL = 250,
    OP_RETURN = 253, OP_RETURN_VALUE = 254,
    DEC_BUILTIN = 11, DEC_BINDING = 33, DEC_SET = 34, DEC_INPUT_ATTACHMENT_INDEX = 43, BI_FRAGCOORD = 15, SC_UNIFORM_CONSTANT = 0, SC_INPUT = 1,
    SC_UNIFORM = 2, SC_FUNCTION = 7, CAP_INPUT_ATTACHMENT = 40, DIM_2D = 1, DIM_SUBPASS = 6, GLSL_TRUNC = 3, IMOP_LOD = 2, MAX_IN = 8, MAX_DEPTH = 6
};
static const char *const k_why[ETR_OCS_N] = {"ok", "not a SPIR-V module", "no such sampled image variable", "the variable is not a 2D combined sampled image",
    "the variable has another use (only texelFetch of its own pixel is allowed)", "a fetch coordinate not proven to be the fragment's own pixel",
    "a fetch with other operands than lod 0 / another result type", "no fragment entry point", "out of memory"};
size_t etr_vkn_onchip_spv_at;
const char *etr_vkn_onchip_spv_why(int why) { return why >= 0 && why < ETR_OCS_N ? k_why[why] : "?"; }

// ---------------------------------------------------------------- the module
typedef struct mod {
    const uint32_t *w; size_t n; uint32_t bound;
    size_t *at; size_t ni;            // instruction starts
    int32_t *def;                     // id -> instruction index
    int32_t *fn_of;                   // instruction index -> function index (-1 outside)
    size_t *fn_first, *fn_end; uint32_t *fn_id; int nfn;
    uint32_t *bind, *set, *builtin;   // decorations (UINT32_MAX = none)
    int32_t *store1;                  // Function variable -> its one OpStore instruction (-1 none, -2 more than one)
    uint32_t entry, glsl, support_var, frag_var;
} mod;
static uint32_t op_of(const mod *m, size_t i) { return m->w[m->at[i]] & 0xffff; }
static uint32_t wc_of(const mod *m, size_t i) { return m->w[m->at[i]] >> 16; }
static const uint32_t *in_of(const mod *m, size_t i) { return &m->w[m->at[i]]; }
static int has_result(uint32_t o, uint32_t *rt_pos) {   // the instruction's result id position (1 = no type, 2 = with type), 0 = none
    switch (o) {
    case OP_EXTINST_IMPORT: case OP_TYPE_BOOL: case OP_TYPE_INT: case OP_TYPE_FLOAT: case OP_TYPE_VECTOR: case OP_TYPE_IMAGE: case OP_TYPE_SAMPLED_IMAGE:
    case OP_TYPE_POINTER: case OP_LABEL: case 7 /* OpString */: case 19: case 24: case 26: case 28: case 29: case 30: case 31: case 33: case 73 /* OpDecorationGroup */:
        *rt_pos = 1; return 1;
    // no result: names, debug lines, extensions, memory model, entry / execution modes, annotations, stores, copies of memory, control flow, image writes,
    // barriers, kill / terminate
    case OP_NAME: case OP_ENTRY: case OP_CAPABILITY: case OP_DECORATE: case OP_MEMBER_DECORATE: case OP_STORE: case OP_SELECTION_MERGE: case OP_LOOP_MERGE:
    case OP_BRANCH: case OP_BRANCH_CONDITIONAL: case OP_RETURN: case OP_RETURN_VALUE: case OP_FUNCTION_END: case 0: case 2: case 3: case 4: case 6: case 8:
    case 10: case 14: case 16: case 63: case 64: case 74: case 75: case 99: case 224: case 225: case 251: case 252: case 255: case 317: case 330: case 331:
    case 332: case 4416: case 5632: case 5633:
        return 0;
    default: *rt_pos = 2; return 1;
    }
}
static void mod_free(mod *m) { free(m->at); free(m->def); free(m->fn_of); free(m->fn_first); free(m->fn_end); free(m->fn_id); free(m->bind); free(m->set); free(m->builtin); free(m->store1); }
static int mod_load(mod *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m);
    if (!w || n < 5 || w[0] != 0x07230203u || !w[3] || w[3] > (1u << 22)) return ETR_OCS_BADSPV;
    m->w = w; m->n = n; m->bound = w[3];
    size_t cap = n / 2 + 8; m->at = malloc(cap * sizeof *m->at);
    m->def = malloc(m->bound * sizeof *m->def); m->bind = malloc(m->bound * 4); m->set = malloc(m->bound * 4); m->builtin = malloc(m->bound * 4);
    m->store1 = malloc(m->bound * sizeof *m->store1);
    if (!m->at || !m->def || !m->bind || !m->set || !m->builtin || !m->store1) return ETR_OCS_NOMEM;
    for (uint32_t i = 0; i < m->bound; i++) { m->def[i] = -1; m->bind[i] = m->set[i] = m->builtin[i] = UINT32_MAX; m->store1[i] = -1; }
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c || i + c > n) return ETR_OCS_BADSPV; m->at[m->ni++] = i; i += c; }
    m->fn_of = malloc(m->ni * sizeof *m->fn_of); m->fn_first = malloc((m->ni + 1) * sizeof *m->fn_first); m->fn_end = malloc((m->ni + 1) * sizeof *m->fn_end);
    m->fn_id = malloc((m->ni + 1) * 4);
    if (!m->fn_of || !m->fn_first || !m->fn_end || !m->fn_id) return ETR_OCS_NOMEM;
    int cur = -1;
    for (size_t i = 0; i < m->ni; i++) {
        const uint32_t o = op_of(m, i), c = wc_of(m, i); const uint32_t *x = in_of(m, i); uint32_t rp;
        if (has_result(o, &rp) && c > rp && x[rp] < m->bound) m->def[x[rp]] = (int32_t)i;
        if (o == OP_FUNCTION) { cur = m->nfn++; m->fn_first[cur] = i; m->fn_id[cur] = x[2]; m->fn_end[cur] = m->ni; }
        m->fn_of[i] = cur;
        if (o == OP_FUNCTION_END && cur >= 0) { m->fn_end[cur] = i; cur = -1; }
        if (o == OP_EXTINST_IMPORT && c >= 3 && !memcmp(&x[2], "GLSL.std.450", 12)) m->glsl = x[1];
        if (o == OP_ENTRY && c >= 3 && x[1] == 4 && !m->entry) m->entry = x[2];   // Fragment
        if (o == OP_DECORATE && c >= 4 && x[1] < m->bound) {
            if (x[2] == DEC_BINDING) m->bind[x[1]] = x[3];
            if (x[2] == DEC_SET) m->set[x[1]] = x[3];
            if (x[2] == DEC_BUILTIN) m->builtin[x[1]] = x[3];
        }
        if (o == OP_STORE && c >= 3 && x[1] < m->bound) m->store1[x[1]] = m->store1[x[1]] == -1 ? (int32_t)i : -2;
    }
    if (!m->entry) return ETR_OCS_NOFRAG;
    return ETR_OCS_OK;
}
static int fn_index(const mod *m, uint32_t id) { for (int k = 0; k < m->nfn; k++) if (m->fn_id[k] == id) return k; return -1; }
static uint32_t storage_of(const mod *m, uint32_t var) {   // a variable's storage class (UINT32_MAX = not a variable)
    const int32_t d = var < m->bound ? m->def[var] : -1;
    if (d < 0 || op_of(m, (size_t)d) != OP_VARIABLE) return UINT32_MAX;
    return in_of(m, (size_t)d)[3];
}

// ---------------------------------------------------------------- the symbolic values
enum { V_UNK, V_CI, V_CF, V_CB, V_FRAG, V_PIXF, V_PIXI, V_OWN, V_PTR_SUPPORT5, V_PTR_FRAG, V_PTR_VAR };
typedef struct sv { uint8_t k, axis; int32_t i; float f; uint32_t var; } sv;
static sv mk(int k) { sv v; memset(&v, 0, sizeof v); v.k = (uint8_t)k; return v; }
typedef struct frame {   // one evaluation context: the entry function (single-store rule) or a call executed path by path
    const mod *m; int fn; int path; struct frame *up;
    uint32_t nparam; uint32_t param[8]; sv pval[8];   // a call: its parameters (pointers) bound to the caller's values
    sv *val; uint8_t *done;                           // per id: the value (path: as executed; entry: memoized)
    sv *local; uint8_t *lset;                         // path: the stores to its own Function variables so far
    int depth; long steps;
} frame;
static sv eval(frame *f, uint32_t id);
static sv apply(frame *f, size_t i);
static sv const_of(const mod *m, uint32_t id) {
    const int32_t d = id < m->bound ? m->def[id] : -1; sv v = mk(V_UNK);
    if (d < 0) return v;
    const uint32_t o = op_of(m, (size_t)d); const uint32_t *x = in_of(m, (size_t)d);
    if (o == OP_CONSTANT_TRUE || o == OP_CONSTANT_FALSE) { v = mk(V_CB); v.i = o == OP_CONSTANT_TRUE; return v; }
    if (o == OP_CONSTANT && wc_of(m, (size_t)d) == 4) {
        const int32_t td = m->def[x[1]];
        if (td >= 0 && op_of(m, (size_t)td) == OP_TYPE_FLOAT && in_of(m, (size_t)td)[2] == 32) { v = mk(V_CF); memcpy(&v.f, &x[3], 4); return v; }
        if (td >= 0 && op_of(m, (size_t)td) == OP_TYPE_INT && in_of(m, (size_t)td)[2] == 32) { v = mk(V_CI); v.i = (int32_t)x[3]; return v; }
    }
    return v;
}
static int is_param(const frame *f, uint32_t id, uint32_t *k) { for (uint32_t q = 0; q < f->nparam; q++) if (f->param[q] == id) { *k = q; return 1; } return 0; }
// What a pointer points at: support block member 5, gl_FragCoord.axis, a Function variable of this frame, a parameter (its bound value)
static sv ptr_of(frame *f, uint32_t p) {
    const mod *m = f->m; uint32_t k;
    if (is_param(f, p, &k)) return f->pval[k];
    const uint32_t sc = storage_of(m, p);
    if (sc == SC_FUNCTION) { sv v = mk(V_PTR_VAR); v.var = p; return v; }
    const int32_t d = p < m->bound ? m->def[p] : -1;
    if (d < 0) return mk(V_UNK);
    const uint32_t o = op_of(m, (size_t)d), c = wc_of(m, (size_t)d); const uint32_t *x = in_of(m, (size_t)d);
    if ((o == OP_ACCESS_CHAIN || o == OP_IN_BOUNDS_ACCESS_CHAIN) && c >= 5) {
        const uint32_t base = x[3];
        if (base == m->support_var && c >= 6) { const sv i0 = const_of(m, x[4]); if (i0.k == V_CI && i0.i == 5) return mk(V_PTR_SUPPORT5); }   // member 5 (any index)
        if (base == m->frag_var && c == 5) { const sv i0 = eval(f, x[4]); if (i0.k == V_CI && (i0.i == 0 || i0.i == 1)) { sv v = mk(V_PTR_FRAG); v.axis = (uint8_t)i0.i; return v; } }
    }
    return mk(V_UNK);
}
static sv load_from(frame *f, sv p) {
    if (p.k == V_PTR_SUPPORT5) { sv v = mk(V_CF); v.f = 1.0f; return v; }   // route B: every render scale 1.0
    if (p.k == V_PTR_FRAG) { sv v = mk(V_FRAG); v.axis = p.axis; return v; }
    if (p.k == V_CI || p.k == V_CF || p.k == V_CB || p.k == V_PIXI || p.k == V_PIXF || p.k == V_FRAG || p.k == V_OWN) return p;   // a parameter bound to a value
    if (p.k != V_PTR_VAR) return mk(V_UNK);
    if (f->path) { if (p.var < f->m->bound && f->lset[p.var]) return f->local[p.var]; return mk(V_UNK); }
    const int32_t s = f->m->store1[p.var];   // the entry function: a variable stored exactly once is that value
    if (s < 0 || f->m->fn_of[s] != f->fn) return mk(V_UNK);
    return eval(f, in_of(f->m, (size_t)s)[2]);
}
static sv call(frame *f, size_t i) {
    const mod *m = f->m; const uint32_t *x = in_of(m, i); const uint32_t c = wc_of(m, i);
    const int fn = fn_index(m, x[3]);
    if (fn < 0 || f->depth >= MAX_DEPTH || c - 4 > 8) return mk(V_UNK);
    frame g; memset(&g, 0, sizeof g);
    g.m = m; g.fn = fn; g.path = 1; g.up = f; g.depth = f->depth + 1;
    g.val = calloc(m->bound, sizeof *g.val); g.done = calloc(m->bound, 1); g.local = calloc(m->bound, sizeof *g.local); g.lset = calloc(m->bound, 1);
    sv r = mk(V_UNK);
    if (!g.val || !g.done || !g.local || !g.lset) goto out;
    size_t pi = m->fn_first[fn] + 1;
    for (uint32_t a = 4; a < c; a++, pi++) {   // parameters: a pointer argument binds to the value the caller's variable holds now
        if (pi >= m->fn_end[fn] || op_of(m, pi) != OP_FUNCTION_PARAMETER) goto out;
        g.param[g.nparam] = in_of(m, pi)[2];
        const sv p = ptr_of(f, x[a]);
        g.pval[g.nparam++] = p.k == V_PTR_VAR || p.k == V_PTR_SUPPORT5 || p.k == V_PTR_FRAG ? load_from(f, p) : eval(f, x[a]);
    }
    // execute from the first label, path by path
    size_t pc = pi;
    while (pc < m->fn_end[fn]) {
        if (++g.steps > 20000) goto out;
        const uint32_t o = op_of(m, pc); const uint32_t *y = in_of(m, pc);
        if (o == OP_LABEL || o == OP_VARIABLE || o == OP_SELECTION_MERGE || o == OP_LOOP_MERGE || o == OP_NAME) { pc++; continue; }
        if (o == OP_STORE) {
            uint32_t k;
            if (is_param(&g, y[1], &k)) goto out;   // a store to a parameter: not this helper's form
            if (storage_of(m, y[1]) == SC_FUNCTION) { g.local[y[1]] = eval(&g, y[2]); g.lset[y[1]] = 1; }
            else goto out;   // a store elsewhere (memory): not a pure helper
            pc++; continue;
        }
        if (o == OP_BRANCH) { const int32_t d = m->def[y[1]]; if (d < 0) goto out; pc = (size_t)d; continue; }
        if (o == OP_BRANCH_CONDITIONAL) {
            const sv b = eval(&g, y[1]); if (b.k != V_CB) goto out;
            const int32_t d = m->def[b.i ? y[2] : y[3]]; if (d < 0) goto out; pc = (size_t)d; continue;
        }
        if (o == OP_RETURN_VALUE) { r = eval(&g, y[1]); goto out; }
        if (o == OP_RETURN || o == OP_FUNCTION_END) goto out;
        uint32_t rp;
        if (has_result(o, &rp)) { const uint32_t id = y[rp]; if (id < m->bound) { g.val[id] = apply(&g, pc); g.done[id] = 1; } }
        else if (o != OP_DECORATE) goto out;   // (any other side effect)
        pc++;
    }
out:
    free(g.val); free(g.done); free(g.local); free(g.lset);
    return r;
}
static sv apply(frame *f, size_t i) {
    const mod *m = f->m; const uint32_t o = op_of(m, i), c = wc_of(m, i); const uint32_t *x = in_of(m, i);
    sv a, b, r = mk(V_UNK);
    switch (o) {
    case OP_CONSTANT: case OP_CONSTANT_TRUE: case OP_CONSTANT_FALSE: return const_of(m, x[2]);
    case OP_LOAD: return load_from(f, ptr_of(f, x[3]));
    case OP_COPY_OBJECT: return eval(f, x[3]);
    case OP_FDIV: a = eval(f, x[3]); b = eval(f, x[4]);
        if (b.k == V_CF && b.f == 1.0f && (a.k == V_FRAG || a.k == V_CF)) return a;   // x / 1.0 = x (exact)
        if (a.k == V_CF && b.k == V_CF) { r = mk(V_CF); r.f = a.f / b.f; } return r;
    case OP_EXTINST:
        if (c == 6 && x[3] == m->glsl && x[4] == GLSL_TRUNC) { a = eval(f, x[5]); if (a.k == V_FRAG) { r = mk(V_PIXF); r.axis = a.axis; } }
        return r;
    case OP_CONVERT_F_TO_S: a = eval(f, x[3]); if (a.k == V_PIXF || a.k == V_FRAG) { r = mk(V_PIXI); r.axis = a.axis; } return r;   // (to zero = trunc: the chain folds int(trunc(x)) into int(x); FragCoord >= 0)
    case OP_IADD: case OP_ISUB: a = eval(f, x[3]); b = eval(f, x[4]);
        if (a.k == V_CI && b.k == V_CI) { r = mk(V_CI); r.i = (int32_t)(o == OP_IADD ? (uint32_t)a.i + (uint32_t)b.i : (uint32_t)a.i - (uint32_t)b.i); } return r;
    case OP_IEQUAL: case OP_INOTEQUAL: a = eval(f, x[3]); b = eval(f, x[4]);
        if (a.k == V_CI && b.k == V_CI) { r = mk(V_CB); r.i = (a.i == b.i) == (o == OP_IEQUAL); } return r;
    case OP_FORD_EQUAL: case OP_FUNORD_EQUAL: case OP_FORD_NOTEQUAL: case OP_FUNORD_NOTEQUAL: a = eval(f, x[3]); b = eval(f, x[4]);
        if (a.k == V_CF && b.k == V_CF && a.f == a.f && b.f == b.f) { r = mk(V_CB); r.i = (a.f == b.f) == (o == OP_FORD_EQUAL || o == OP_FUNORD_EQUAL); } return r;
    case OP_LOGICAL_NOT: a = eval(f, x[3]); if (a.k == V_CB) { r = mk(V_CB); r.i = !a.i; } return r;
    case OP_SELECT: a = eval(f, x[3]); if (a.k == V_CB) return eval(f, a.i ? x[4] : x[5]); return r;
    case OP_COMPOSITE_CONSTRUCT:
        if (c == 5) { a = eval(f, x[3]); b = eval(f, x[4]); if (a.k == V_PIXI && b.k == V_PIXI && a.axis == 0 && b.axis == 1) return mk(V_OWN); }
        return r;
    case OP_FUNCTION_CALL: return call(f, i);
    default: return r;
    }
}
static sv eval(frame *f, uint32_t id) {
    const mod *m = f->m;
    if (id >= m->bound) return mk(V_UNK);
    uint32_t k; if (is_param(f, id, &k)) return f->pval[k];
    const sv cv = const_of(m, id); if (cv.k != V_UNK) return cv;
    if (f->done[id]) return f->val[id];
    const int32_t d = m->def[id];
    if (d < 0) return mk(V_UNK);
    if (f->path) return mk(V_UNK);   // (a path frame computes in order: a value not reached yet is not known)
    if (m->fn_of[d] != f->fn) return mk(V_UNK);
    if (++f->steps > 200000) return mk(V_UNK);
    f->done[id] = 1; f->val[id] = mk(V_UNK);   // (a cycle sees "unknown")
    const sv v = apply(f, (size_t)d);
    f->val[id] = v;
    return v;
}

// ---------------------------------------------------------------- the rewrite
// Operand word q of a function-body instruction is an id (1) or a literal (0): the literal positions of the instructions a translated
// fragment module holds (anything not listed: every operand an id - a literal mistaken for an id can only refuse the module, never pass it)
static int operand_is_id(uint32_t o, uint32_t q, const uint32_t *x, uint32_t c) {
    switch (o) {
    case 79: return q <= 4;                        // OpVectorShuffle: components are literals
    case 81: return q <= 3;                        // OpCompositeExtract: indices
    case 82: return q <= 4;                        // OpCompositeInsert
    case OP_EXTINST: return q != 4;                // the instruction number
    case OP_SELECTION_MERGE: return q == 1;
    case OP_LOOP_MERGE: return q <= 2;
    case 251: return q <= 2 || (q > 2 && ((q - 3) & 1));   // OpSwitch: selector, default, (literal, label) pairs
    case OP_BRANCH_CONDITIONAL: return q <= 3;     // branch weights
    case OP_LOAD: return q <= 3;                   // memory operands
    case OP_STORE: return q <= 2;
    case 63: case 64: return q <= 2;               // OpCopyMemory(Sized): (sized: + the size id)
    case 8: return q == 1;                         // OpLine
    case 87: case 88: case 91: case 92: case 95: case 98: return q != 5;   // image operands mask after (image, coordinate)
    case 89: case 90: case 93: case 94: case 96: case 97: return q != 6;   // dref / gather: after (image, coordinate, dref / component)
    case 99: return q != 4;                        // OpImageWrite
    default: (void)x; (void)c; return 1;
    }
}
typedef struct emit { uint32_t *o; size_t n, cap; int bad; } emit;
static void put(emit *e, const uint32_t *x, size_t k) {
    if (e->bad || !k) return;
    if (e->n + k > e->cap) { const size_t nc = (e->cap + k) * 2; uint32_t *q = realloc(e->o, nc * 4); if (!q) { e->bad = 1; return; } e->o = q; e->cap = nc; }
    memcpy(e->o + e->n, x, k * 4); e->n += k;
}
static void put_op(emit *e, uint32_t op, const uint32_t *args, uint32_t nargs) { const uint32_t h = (nargs + 1) << 16 | op; put(e, &h, 1); put(e, args, nargs); }
static int is_annotation(uint32_t o) { return o == OP_DECORATE || o == OP_MEMBER_DECORATE || o == 73 || o == 74 || o == 75 || o == 332 || o == 5632 || o == 5633; }
enum { U_KEEP = 0, U_DROP = -1 };   // use: 1 + k a load of target k; 1 + 2 MAX_IN + k a fetch of it; DROP: the variable, its names / decorations, its OpImage
size_t etr_vkn_onchip_spv(const uint32_t *w, size_t n, const etr_onchip_in *in, uint32_t nin, uint32_t support_binding, uint32_t **out, int *why, uint32_t *fetches) {
    int dummy; if (!why) why = &dummy;
    *why = ETR_OCS_OK;
    if (out) *out = NULL;
    if (fetches && in) memset(fetches, 0, sizeof *fetches * nin);
    if (!out || !in || !nin || nin > MAX_IN) { *why = ETR_OCS_NOVAR; return 0; }
    mod m; int rc = mod_load(&m, w, n);
    int32_t *use = NULL; uint32_t *img_of = NULL; uint8_t *role = NULL; frame f; memset(&f, 0, sizeof f);
    emit e; memset(&e, 0, sizeof e);
    uint32_t var[MAX_IN] = {0}, sty[MAX_IN] = {0}, coord_ty = 0;
    if (rc) goto fail;
    for (uint32_t id = 0; id < m.bound; id++) {   // the support block and gl_FragCoord
        if (m.bind[id] == support_binding && (m.set[id] == 0 || m.set[id] == UINT32_MAX) && storage_of(&m, id) == SC_UNIFORM) m.support_var = id;
        if (m.builtin[id] == BI_FRAGCOORD && storage_of(&m, id) == SC_INPUT) m.frag_var = id;
    }
    const int efn = fn_index(&m, m.entry);
    use = calloc(m.ni, sizeof *use); img_of = calloc(m.bound, sizeof *img_of); role = calloc(m.bound, 1);
    f.m = &m; f.fn = efn; f.val = calloc(m.bound, sizeof *f.val); f.done = calloc(m.bound, 1);
    if (!use || !img_of || !role || !f.val || !f.done || efn < 0) { rc = efn < 0 ? ETR_OCS_NOFRAG : ETR_OCS_NOMEM; goto fail; }
    for (uint32_t k = 0; k < nin; k++) {   // every target: its variable and its type (a combined 2D float image, not arrayed / MS, sampled)
        for (uint32_t id = 0; id < m.bound && !var[k]; id++)
            if (m.bind[id] == in[k].binding && (m.set[id] == 0 || m.set[id] == UINT32_MAX) && storage_of(&m, id) == SC_UNIFORM_CONSTANT) var[k] = id;
        if (!var[k]) { rc = ETR_OCS_NOVAR; goto fail; }
        const int32_t pt = m.def[in_of(&m, (size_t)m.def[var[k]])[1]];
        const int32_t st = pt >= 0 && op_of(&m, (size_t)pt) == OP_TYPE_POINTER ? m.def[in_of(&m, (size_t)pt)[3]] : -1;
        const int32_t it = st >= 0 && op_of(&m, (size_t)st) == OP_TYPE_SAMPLED_IMAGE ? m.def[in_of(&m, (size_t)st)[2]] : -1;
        if (it < 0 || op_of(&m, (size_t)it) != OP_TYPE_IMAGE) { rc = ETR_OCS_VARTYPE; goto fail; }
        const uint32_t *ix = in_of(&m, (size_t)it);   // %r Sampled-Type Dim Depth Arrayed MS Sampled Format
        const int32_t ft = m.def[ix[2]];
        if (ft < 0 || op_of(&m, (size_t)ft) != OP_TYPE_FLOAT || ix[3] != DIM_2D || ix[4] == 1 || ix[5] || ix[6] || ix[7] != 1) { rc = ETR_OCS_VARTYPE; goto fail; }
        sty[k] = ix[2];
        if (sty[k] != sty[0]) { rc = ETR_OCS_VARTYPE; goto fail; }   // (one subpass image type for all)
        use[m.def[var[k]]] = U_DROP;
    }
    // every use, in instruction order: only OpLoad of the variable -> only OpImage of the load -> only texelFetch of that image, at its own pixel
    for (size_t i = 0; i < m.ni; i++) {
        const uint32_t o = op_of(&m, i), c = wc_of(&m, i); const uint32_t *x = in_of(&m, i);
        if (use[i] == U_DROP) continue;
        if (o == OP_NAME || is_annotation(o)) { for (uint32_t k = 0; k < nin; k++) if (c >= 2 && x[1] == var[k]) use[i] = U_DROP; continue; }   // (new ones written)
        if (o == OP_ENTRY) continue;   // (its interface: the writer swaps the variable)
        if (m.fn_of[i] < 0) continue;  // (the rest of the global section - capabilities, modes, types, constants, variables - names no variable by id)
        uint32_t rp; const int hr = has_result(o, &rp);
        int kv = -1, kl = -1, ki = -1;
        for (uint32_t q = 1; q < c; q++) {
            if (hr && (q == rp || (rp == 2 && q == 1))) continue;   // (the result id / type)
            if (!operand_is_id(o, q, x, c)) continue;               // (a literal)
            const uint32_t id = x[q]; if (id >= m.bound) continue;
            for (uint32_t k = 0; k < nin; k++) if (id == var[k]) { if (o == OP_LOAD && q == 3 && c == 4) kv = (int)k; else { rc = ETR_OCS_USE; etr_vkn_onchip_spv_at = m.at[i]; goto fail; } }
            if (role[id]) {
                const int r = role[id] - 1;
                if (r < MAX_IN) { if (o == OP_IMAGE && q == 3) kl = r; else { rc = ETR_OCS_USE; etr_vkn_onchip_spv_at = m.at[i]; goto fail; } }
                else if (o == OP_IMAGE_FETCH && q == 3) ki = r - MAX_IN; else { rc = ETR_OCS_USE; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            }
        }
        if (kv >= 0) { use[i] = 1 + kv; role[x[2]] = (uint8_t)(1 + kv); }
        else if (kl >= 0) { use[i] = U_DROP; role[x[2]] = (uint8_t)(1 + MAX_IN + kl); img_of[x[2]] = x[3]; }
        else if (ki >= 0) {
            if (m.fn_of[i] != efn) { rc = ETR_OCS_COORD; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            if (!(c == 5 || (c == 7 && x[5] == IMOP_LOD && const_of(&m, x[6]).k == V_CI && const_of(&m, x[6]).i == 0))) { rc = ETR_OCS_OPERANDS; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            const int32_t rt = m.def[x[1]];
            if (rt < 0 || op_of(&m, (size_t)rt) != OP_TYPE_VECTOR || in_of(&m, (size_t)rt)[3] != 4 || in_of(&m, (size_t)rt)[2] != sty[ki]) { rc = ETR_OCS_OPERANDS; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            if (eval(&f, x[4]).k != V_OWN) { rc = ETR_OCS_COORD; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            const int32_t cd = m.def[x[4]]; uint32_t crp;
            if (cd < 0 || !has_result(op_of(&m, (size_t)cd), &crp) || crp != 2) { rc = ETR_OCS_COORD; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            const uint32_t ct = in_of(&m, (size_t)cd)[1];
            if (coord_ty && coord_ty != ct) { rc = ETR_OCS_COORD; etr_vkn_onchip_spv_at = m.at[i]; goto fail; }
            coord_ty = ct; use[i] = 1 + 2 * MAX_IN + ki;
            if (fetches) fetches[ki]++;
        }
    }
    if (!coord_ty) { rc = ETR_OCS_USE; etr_vkn_onchip_spv_at = 0; goto fail; }   // (no fetch at all: nothing to rewrite)
    // the new ids: int 0 (when the module has none), ivec2(0, 0), the subpass image type, its pointer, the variables
    const int32_t vt = m.def[coord_ty]; const uint32_t ity = vt >= 0 && op_of(&m, (size_t)vt) == OP_TYPE_VECTOR ? in_of(&m, (size_t)vt)[2] : 0;
    if (!ity) { rc = ETR_OCS_COORD; etr_vkn_onchip_spv_at = 0; goto fail; }
    uint32_t bound = m.bound, zero = 0, have_cap = 0;
    for (size_t i = 0; i < m.ni && !zero; i++) if (op_of(&m, i) == OP_CONSTANT && wc_of(&m, i) == 4 && in_of(&m, i)[1] == ity && in_of(&m, i)[3] == 0 && m.fn_of[i] < 0) zero = in_of(&m, i)[2];
    for (size_t i = 0; i < m.ni; i++) if (op_of(&m, i) == OP_CAPABILITY && in_of(&m, i)[1] == CAP_INPUT_ATTACHMENT) have_cap = 1;
    const uint32_t new_zero = zero ? 0 : bound++; if (!zero) zero = new_zero;
    const uint32_t z2 = bound++, t_sp = bound++, p_sp = bound++;
    uint32_t nv[MAX_IN]; for (uint32_t k = 0; k < nin; k++) nv[k] = bound++;
    size_t last_cap = 0, last_ann = 0, first_fn = m.ni;
    for (size_t i = 0; i < m.ni; i++) { const uint32_t o = op_of(&m, i); if (o == OP_CAPABILITY) last_cap = i; if (is_annotation(o)) last_ann = i; if (o == OP_FUNCTION && first_fn == m.ni) first_fn = i; }
    if (!last_ann) last_ann = last_cap;
    const uint32_t hdr[5] = {w[0], w[1], w[2], bound, w[4]}; put(&e, hdr, 5);
    for (size_t i = 0; i < m.ni; i++) {
        const uint32_t o = op_of(&m, i), c = wc_of(&m, i); const uint32_t *x = in_of(&m, i);
        if (i == first_fn) {   // the types, the constants, the variables of the subpass inputs (before the first function)
            if (new_zero) { const uint32_t a[3] = {ity, new_zero, 0}; put_op(&e, OP_CONSTANT, a, 3); }
            const uint32_t ca[4] = {coord_ty, z2, zero, zero}; put_op(&e, OP_CONSTANT_COMPOSITE, ca, 4);
            const uint32_t ta[8] = {t_sp, sty[0], DIM_SUBPASS, 0, 0, 0, 2, 0}; put_op(&e, OP_TYPE_IMAGE, ta, 8);
            const uint32_t pa[3] = {p_sp, SC_UNIFORM_CONSTANT, t_sp}; put_op(&e, OP_TYPE_POINTER, pa, 3);
            for (uint32_t k = 0; k < nin; k++) { const uint32_t va[3] = {p_sp, nv[k], SC_UNIFORM_CONSTANT}; put_op(&e, OP_VARIABLE, va, 3); }
        }
        if (use[i] == U_DROP) { /* dropped */ }
        else if (o == OP_ENTRY) {   // the interface: the old variables swapped for the new (SPIR-V 1.4+ lists every global it uses)
            uint32_t tmp[512]; if (c > 512) { rc = ETR_OCS_BADSPV; goto fail; }
            memcpy(tmp, x, c * 4);
            for (uint32_t q = 3; q < c; q++) for (uint32_t k = 0; k < nin; k++) if (tmp[q] == var[k]) tmp[q] = nv[k];
            put(&e, tmp, c);
        }
        else if (use[i] >= 1 && use[i] <= MAX_IN) { const uint32_t a[3] = {t_sp, x[2], nv[use[i] - 1]}; put_op(&e, OP_LOAD, a, 3); }
        else if (use[i] > 2 * MAX_IN) { const uint32_t a[4] = {x[1], x[2], img_of[x[3]], z2}; put_op(&e, OP_IMAGE_READ, a, 4); }
        else put(&e, x, c);
        if (i == last_cap && !have_cap) { const uint32_t a[1] = {CAP_INPUT_ATTACHMENT}; put_op(&e, OP_CAPABILITY, a, 1); }
        if (i == last_ann) for (uint32_t k = 0; k < nin; k++) {
            const uint32_t d0[3] = {nv[k], DEC_SET, 0}, d1[3] = {nv[k], DEC_BINDING, in[k].binding}, d2[3] = {nv[k], DEC_INPUT_ATTACHMENT_INDEX, in[k].index};
            put_op(&e, OP_DECORATE, d0, 3); put_op(&e, OP_DECORATE, d1, 3); put_op(&e, OP_DECORATE, d2, 3);
        }
    }
    if (e.bad) { rc = ETR_OCS_NOMEM; goto fail; }
    free(use); free(img_of); free(role); free(f.val); free(f.done); mod_free(&m);
    *out = e.o; return e.n;
fail:
    *why = rc ? rc : ETR_OCS_BADSPV;
    free(e.o); free(use); free(img_of); free(role); free(f.val); free(f.done); mod_free(&m);
    if (fetches) memset(fetches, 0, sizeof *fetches * nin);
    return 0;
}

