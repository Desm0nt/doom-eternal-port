// [ETERNAL route B 5.4б 30.11] Light vertex shaders (hle_etr_vkn_vslite.h has why and how): the SPIR-V rewrite, the fragment stage's
// input scan, the position-slice compare of DM_VK_NATIVE_VSLITE=2, the census.
#include "hle.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_vslite.h"
#include "hle_etr_vkn_policy.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

enum { OP_NOP = 0, OP_LINE = 8, OP_EXTINST = 12, OP_ENTRY = 15, OP_TYPE_INT = 21, OP_TYPE_FLOAT = 22, OP_TYPE_VECTOR = 23, OP_TYPE_MATRIX = 24,
       OP_TYPE_ARRAY = 28, OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_CONSTANT = 43, OP_FUNCTION = 54, OP_FUNCTION_PARAM = 55,
       OP_FUNCTION_END = 56, OP_FUNCTION_CALL = 57, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62, OP_COPY_MEMORY = 63, OP_COPY_MEMORY_SIZED = 64,
       OP_ACCESS_CHAIN = 65, OP_IB_ACCESS_CHAIN = 66, OP_PTR_ACCESS_CHAIN = 67, OP_IB_PTR_ACCESS_CHAIN = 70, OP_DECORATE = 71,
       OP_MEMBER_DECORATE = 72, OP_COPY_OBJECT = 83, OP_PHI = 245, OP_LOOP_MERGE = 246, OP_SELECTION_MERGE = 247, OP_LABEL = 248,
       OP_BRANCH = 249, OP_BRANCH_COND = 250, OP_SWITCH = 251, OP_RETURN = 253, OP_NOLINE = 317, OP_DECORATE_ID = 332, OP_DECORATE_STRING = 5632 };
enum { SC_INPUT = 1, SC_OUTPUT = 3, SC_PRIVATE = 6, SC_FUNCTION = 7 };
enum { DEC_INVARIANT = 18, DEC_BUILTIN = 11, DEC_LOCATION = 30, DEC_NOCONTRACTION = 42, BI_POSITION = 0 };

// ---------------------------------------------------------------- the module as tables
typedef struct {
    const uint32_t *w; size_t n; uint32_t bound, version;
    size_t *at; uint32_t ni;           // instruction offsets
    int32_t *def;                      // id -> defining instruction (-1)
    uint32_t *rtype;                   // id -> result type id
    uint32_t *ptr_sc, *ptr_pte;        // pointer type id -> storage class + 1, pointee
    uint32_t *var_sc;                  // variable id -> storage class + 1
    uint32_t *root;                    // pointer id -> its variable (0 = none)
    uint32_t *loc;                     // id -> Location + 1
    uint8_t *flags;                    // id: 1 built-in, 2 Invariant, 4 NoContraction, 8 struct with a built-in member, 16 constant
    uint32_t *cval;                    // constant id -> value (first word)
    uint32_t *fn_of;                   // instruction -> function index + 1 (0 = module scope)
    uint32_t entry, entry_at, entry_model, nfn, entry_fn;   // entry point id, its OpEntryPoint index, execution model, functions, entry's function index + 1
    uint32_t pos_var, pos_member;      // gl_Position: the variable, its member (0xffffffff = the variable itself)
    uint8_t pos_inv;
} vmod;

static int no_result(uint32_t o) {
    switch (o) { case 0: case 2: case 3: case 4: case 5: case 6: case 8: case 10: case 14: case 15: case 16: case 17: case 39: case 56: case 62: case 63: case 64:
    case 71: case 72: case 74: case 75: case 99: case 218: case 219: case 224: case 225: case 228: case 246: case 247: case 249: case 250: case 251: case 252:
    case 253: case 254: case 255: case 317: case 330: case 331: case 332: case 4416: case 5380: case 5632: case 5633: return 1; default: return 0; }
}
static int result_only(uint32_t o) { return (o >= 19 && o <= 38) || o == 248 || o == 11 || o == 7 || o == 73 || o == 322; }

static void vfree(vmod *m) {
    free(m->at); free(m->def); free(m->rtype); free(m->ptr_sc); free(m->ptr_pte); free(m->var_sc); free(m->root); free(m->loc); free(m->flags); free(m->cval); free(m->fn_of);
    memset(m, 0, sizeof *m);
}
// 0 = parsed; -1 malformed
static int vparse(vmod *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m);
    if (!w || n < 5 || w[0] != 0x07230203u) return -1;
    const uint32_t B = w[3];
    if (!B || B > (1u << 22)) return -1;
    m->w = w; m->n = n; m->bound = B; m->version = w[1];
    uint32_t cnt = 0;
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c || i + c > n) return -1; cnt++; i += c; }
    m->at = malloc(sizeof *m->at * (cnt + 1)); m->fn_of = calloc(cnt + 1, sizeof *m->fn_of);
    m->def = malloc(sizeof *m->def * B); m->rtype = calloc(B, 4); m->ptr_sc = calloc(B, 4); m->ptr_pte = calloc(B, 4); m->var_sc = calloc(B, 4);
    m->root = calloc(B, 4); m->loc = calloc(B, 4); m->flags = calloc(B, 1); m->cval = calloc(B, 4);
    if (!m->at || !m->fn_of || !m->def || !m->rtype || !m->ptr_sc || !m->ptr_pte || !m->var_sc || !m->root || !m->loc || !m->flags || !m->cval) { vfree(m); return -1; }
    for (uint32_t k = 0; k < B; k++) m->def[k] = -1;
    m->pos_var = 0; m->pos_member = 0xffffffffu;
    uint32_t pos_struct = 0, pos_smember = 0, fn = 0; uint8_t pos_sinv = 0;
    uint32_t k = 0;
    for (size_t i = 5; i < n; k++) {
        const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; const uint32_t *x = w + i;
        m->at[k] = i;
        uint32_t rid = 0, rty = 0;
        if (result_only(o)) { if (c >= 2) rid = x[1]; } else if (!no_result(o) && c >= 3) { rty = x[1]; rid = x[2]; }
        if (rid) { if (rid >= B) { vfree(m); return -1; } m->def[rid] = (int32_t)k; m->rtype[rid] = rty < B ? rty : 0; }
        if (o == OP_FUNCTION) { fn = ++m->nfn; }
        m->fn_of[k] = fn;
        switch (o) {
        case OP_ENTRY: if (c >= 3) { if (m->entry) { vfree(m); return -1; } m->entry = x[2]; m->entry_at = k; m->entry_model = x[1]; } break;
        case OP_DECORATE:
            if (c >= 3 && x[1] < B) {
                if (x[2] == DEC_BUILTIN) { m->flags[x[1]] |= 1; if (c >= 4 && x[3] == BI_POSITION) m->pos_var = x[1]; }
                else if (x[2] == DEC_INVARIANT) m->flags[x[1]] |= 2;
                else if (x[2] == DEC_NOCONTRACTION) m->flags[x[1]] |= 4;
                else if (x[2] == DEC_LOCATION && c >= 4) m->loc[x[1]] = x[3] + 1;
            }
            break;
        case OP_MEMBER_DECORATE:
            if (c >= 4 && x[1] < B) {
                if (x[3] == DEC_BUILTIN) { m->flags[x[1]] |= 8; if (c >= 5 && x[4] == BI_POSITION) { pos_struct = x[1]; pos_smember = x[2]; } }
                else if (x[3] == DEC_INVARIANT && x[1] == pos_struct && x[2] == pos_smember) pos_sinv = 1;
                else if (x[3] == DEC_INVARIANT) { /* Invariant before the BuiltIn decoration of the same member: checked below */ }
            }
            break;
        case OP_TYPE_POINTER: if (c >= 4 && x[1] < B) { m->ptr_sc[x[1]] = x[2] + 1; m->ptr_pte[x[1]] = x[3]; } break;
        case OP_CONSTANT: if (c >= 4 && x[2] < B) { m->cval[x[2]] = x[3]; m->flags[x[2]] |= 16; } break;
        case OP_VARIABLE: if (c >= 4 && x[2] < B) { m->var_sc[x[2]] = x[3] + 1; m->root[x[2]] = x[2]; } break;
        default: break;
        }
        i += c;
    }
    m->ni = k;
    if (!m->entry) { vfree(m); return -1; }
    // the second look: the Invariant member decoration in any order, pointer roots (a chain's base is defined before it in a function)
    if (pos_struct && !pos_sinv)
        for (uint32_t q = 0; q < m->ni; q++) {
            const uint32_t *x = w + m->at[q];
            if ((x[0] & 0xffff) == OP_MEMBER_DECORATE && (x[0] >> 16) >= 4 && x[1] == pos_struct && x[2] == pos_smember && x[3] == DEC_INVARIANT) pos_sinv = 1;
        }
    for (uint32_t q = 0; q < m->ni; q++) {
        const uint32_t *x = w + m->at[q]; const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
        if ((o == OP_ACCESS_CHAIN || o == OP_IB_ACCESS_CHAIN || o == OP_PTR_ACCESS_CHAIN || o == OP_IB_PTR_ACCESS_CHAIN || o == OP_COPY_OBJECT) && c >= 4 && x[2] < B && x[3] < B)
            m->root[x[2]] = m->root[x[3]];
    }
    if (!m->pos_var && pos_struct)   // the Output variable of the gl_PerVertex block
        for (uint32_t id = 1; id < B; id++)
            if (m->var_sc[id] == SC_OUTPUT + 1 && m->def[id] >= 0) {
                const uint32_t pt = m->w[m->at[m->def[id]] + 1];
                if (pt < B && m->ptr_pte[pt] == pos_struct) { m->pos_var = id; m->pos_member = pos_smember; m->pos_inv = pos_sinv; break; }
            }
    if (m->pos_var && m->pos_member == 0xffffffffu) m->pos_inv = (m->flags[m->pos_var] & 2) != 0;
    for (uint32_t q = 0; q < m->ni; q++)
        if ((w[m->at[q]] & 0xffff) == OP_FUNCTION && (w[m->at[q]] >> 16) >= 3 && w[m->at[q] + 2] == m->entry) m->entry_fn = m->fn_of[q];
    return 0;
}
static uint32_t ins_op(const vmod *m, uint32_t q) { return m->w[m->at[q]] & 0xffff; }
static uint32_t ins_wc(const vmod *m, uint32_t q) { return m->w[m->at[q]] >> 16; }
static const uint32_t *ins(const vmod *m, uint32_t q) { return m->w + m->at[q]; }

// How many locations a type takes (0 = not known: refuse)
static uint32_t locs_of(const vmod *m, uint32_t t, int depth) {
    if (!t || t >= m->bound || m->def[t] < 0 || depth > 8) return 0;
    const uint32_t *x = ins(m, (uint32_t)m->def[t]); const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
    switch (o) {
    case 20: case OP_TYPE_INT: case OP_TYPE_FLOAT: return 1;
    case OP_TYPE_VECTOR: {
        if (c < 4) return 0;
        const uint32_t e = x[2]; uint32_t wd = 32;
        if (e < m->bound && m->def[e] >= 0) { const uint32_t *y = ins(m, (uint32_t)m->def[e]); if ((y[0] >> 16) >= 3 && ((y[0] & 0xffff) == OP_TYPE_INT || (y[0] & 0xffff) == OP_TYPE_FLOAT)) wd = y[2]; }
        return wd == 64 && x[3] > 2 ? 2 : 1;
    }
    case OP_TYPE_MATRIX: return c >= 4 ? x[3] * locs_of(m, x[2], depth + 1) : 0;
    case OP_TYPE_ARRAY: { if (c < 4 || x[3] >= m->bound || !(m->flags[x[3]] & 16)) return 0; const uint32_t e = locs_of(m, x[2], depth + 1); return m->cval[x[3]] <= 64 ? e * m->cval[x[3]] : 0; }
    case OP_TYPE_STRUCT: { uint32_t s = 0; for (uint32_t k = 2; k < c; k++) { const uint32_t e = locs_of(m, x[k], depth + 1); if (!e) return 0; s += e; } return s; }
    default: return 0;
    }
}
static uint64_t loc_mask(uint32_t l, uint32_t cnt) {
    uint64_t r = 0; for (uint32_t k = 0; k < cnt && l + k < 64; k++) r |= 1ull << (l + k);
    return r;
}
static uint32_t var_pte(const vmod *m, uint32_t v) {
    if (v >= m->bound || m->def[v] < 0) return 0;
    const uint32_t pt = ins(m, (uint32_t)m->def[v])[1];
    return pt < m->bound ? m->ptr_pte[pt] : 0;
}
static int is_struct_with_builtin(const vmod *m, uint32_t t) { return t && t < m->bound && (m->flags[t] & 8); }

// ---------------------------------------------------------------- liveness
static int work_op(uint32_t o) {
    return !(o == OP_LABEL || o == OP_BRANCH || o == OP_BRANCH_COND || o == OP_SWITCH || o == OP_LOOP_MERGE || o == OP_SELECTION_MERGE || o == OP_FUNCTION ||
             o == OP_FUNCTION_PARAM || o == OP_FUNCTION_END || o == OP_VARIABLE || o == OP_LINE || o == OP_NOLINE || o == OP_RETURN || o == OP_NOP);
}
static int side_effect(uint32_t o) {
    return o == 99 || (o >= 227 && o <= 242) || o == 218 || o == 219 || o == 220 || o == 221 || o == 224 || o == 225 || o == 252 || o == 4416 || o == 254 ||
           o == OP_BRANCH_COND || o == OP_SWITCH || o == OP_FUNCTION_CALL || o == 4417 || o == 5380 || o == 6091 || o == 6092;
}
// Is the store at instruction q a store of the position (pos_only), or an observable store (else)?
static int store_root(const vmod *m, uint32_t q, uint32_t *ptr) {
    const uint32_t o = ins_op(m, q), c = ins_wc(m, q); const uint32_t *x = ins(m, q);
    if ((o == OP_STORE || o == OP_COPY_MEMORY || o == OP_COPY_MEMORY_SIZED) && c >= 3 && x[1] < m->bound) { *ptr = x[1]; return (int)m->root[x[1]]; }
    return 0;
}
static int is_pos_ptr(const vmod *m, uint32_t p) {
    if (!m->pos_var || p >= m->bound || m->root[p] != m->pos_var) return 0;
    if (m->pos_member == 0xffffffffu || p == m->pos_var) return 1;
    // a chain into the block: its first index names the member
    const int d = m->def[p]; if (d < 0) return 0;
    const uint32_t *x = ins(m, (uint32_t)d); const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
    if ((o == OP_ACCESS_CHAIN || o == OP_IB_ACCESS_CHAIN) && c >= 5) {
        if (x[3] != m->pos_var) return is_pos_ptr(m, x[3]);
        const uint32_t ix = x[4]; return ix < m->bound && (m->flags[ix] & 16) && m->cval[ix] == m->pos_member;
    }
    if (o == OP_COPY_OBJECT && c >= 4) return is_pos_ptr(m, x[3]);
    return 1;   // (another way into the block: counted as the position, conservative)
}
// live[q] for every instruction; drop[id] = an Output variable taken as Private. pos_only: the roots are the position's stores (+ control flow).
static void live_mark(const vmod *m, uint8_t *live, const uint8_t *drop, int pos_only) {
    memset(live, 0, m->ni);
    uint32_t *stk = malloc(sizeof *stk * (m->ni + 1)); if (!stk) return;
    uint32_t sp = 0;
#define PUSH(q) do { if (!live[q]) { live[q] = 1; stk[sp++] = (q); } } while (0)
    for (uint32_t q = 0; q < m->ni; q++) {
        if (!m->fn_of[q]) continue;
        if (m->nfn > 1 && m->fn_of[q] != m->entry_fn) { PUSH(q); continue; }   // (helper functions: whole, conservative)
        const uint32_t o = ins_op(m, q); uint32_t p = 0;
        const int r = store_root(m, q, &p);
        if (r) {
            if (pos_only) { if (is_pos_ptr(m, p)) PUSH(q); continue; }
            const uint32_t sc = m->var_sc[r] ? m->var_sc[r] - 1 : 0xffff;
            if (sc != SC_FUNCTION && sc != SC_PRIVATE && !drop[r]) PUSH(q);
            continue;
        }
        if (side_effect(o) && (!pos_only || o == OP_BRANCH_COND || o == OP_SWITCH || o == OP_FUNCTION_CALL)) PUSH(q);
    }
    // stores by root variable, for the loads (built once)
    uint32_t *head = malloc(sizeof *head * m->bound), *next = malloc(sizeof *next * (m->ni + 1));
    if (!head || !next) { free(stk); free(head); free(next); return; }
    for (uint32_t k = 0; k < m->bound; k++) head[k] = 0xffffffffu;
    for (uint32_t q = 0; q < m->ni; q++) { uint32_t p = 0; const int r = store_root(m, q, &p); if (r && m->fn_of[q]) { next[q] = head[r]; head[r] = q; } }
    while (sp) {
        const uint32_t q = stk[--sp]; const uint32_t *x = ins(m, q); const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
        const uint32_t first = no_result(o) ? 1 : result_only(o) ? 2 : 3;
        for (uint32_t k = first; k < c; k++) {
            const uint32_t id = x[k];
            if (id >= m->bound || m->def[id] < 0) continue;
            const uint32_t d = (uint32_t)m->def[id];
            if (m->fn_of[d]) PUSH(d);
            // a pointer read: every store to its variable (Function / Private / a dropped or read-back output)
            if (m->root[id] && (o == OP_LOAD || o == OP_COPY_MEMORY || o == OP_COPY_MEMORY_SIZED || (o >= 227 && o <= 242) || o == OP_FUNCTION_CALL || o == 60)) {
                const uint32_t r = m->root[id];
                for (uint32_t s = head[r]; s != 0xffffffffu; s = next[s]) PUSH(s);
            }
        }
    }
#undef PUSH
    free(stk); free(head); free(next);
}
static void count_live(const vmod *m, const uint8_t *live, uint32_t *total, uint32_t *nlive) {
    uint32_t t = 0, l = 0;
    for (uint32_t q = 0; q < m->ni; q++) if (m->fn_of[q] && work_op(ins_op(m, q))) { t++; l += live[q] != 0; }
    if (total) *total = t;
    if (nlive) *nlive = l;
}
// The slice's float operations carry NoContraction; the extended ones are exact by themselves
static int slice_exact(const vmod *m, const uint8_t *live) {
    for (uint32_t q = 0; q < m->ni; q++) {
        if (!live[q] || !m->fn_of[q]) continue;
        const uint32_t *x = ins(m, q); const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
        if (c < 3) continue;
        // (FNegate 127 is a sign flip: exact by itself, the translator gives it no NoContraction)
        const int farith = o == 129 || o == 131 || o == 133 || o == 136 || o == 140 || o == 141 || (o >= 142 && o <= 148);
        if (farith && !(m->flags[x[2]] & 4)) return 0;
        if (o == OP_EXTINST && c >= 5) {
            const uint32_t e = x[4];   // GLSL.std.450: Round RoundEven Trunc FAbs SAbs FSign SSign Floor Ceil Fract, F/U/SMin, F/U/SMax, F/U/SClamp, Fma, NMin NMax NClamp
            const int ok = (e >= 1 && e <= 10) || (e >= 37 && e <= 45) || e == 50 || (e >= 79 && e <= 81);
            if (!ok && !(m->flags[x[2]] & 4)) return 0;
        }
    }
    return 1;
}

// ---------------------------------------------------------------- the rewrite
int etr_vkn_vslite_rewrite(const uint32_t *w, size_t n, uint64_t keep, uint32_t **out, size_t *on, etr_vkn_vslite_res *res) {
    if (out) *out = NULL;
    if (on) *on = 0;
    etr_vkn_vslite_res rr; memset(&rr, 0, sizeof rr);
    vmod m; if (vparse(&m, w, n)) { if (res) *res = rr; return ETR_VSL_E_BAD; }
    int rc = ETR_VSL_NONE;
    uint8_t *drop = calloc(m.bound, 1), *live = malloc(m.ni + 1);
    uint32_t *newpt = calloc(m.bound, 4);   // pointee type -> the Private pointer type made for it
    uint32_t *outw = NULL; size_t no = 0;
    if (!drop || !live || !newpt) { rc = ETR_VSL_E_BAD; goto done; }
    rr.version_14 = m.version >= 0x10400;
    if (m.entry_model != 0) { rc = ETR_VSL_E_STAGE; goto done; }
    // the outputs with a Location, which go
    uint32_t ndrop = 0;
    for (uint32_t id = 1; id < m.bound; id++) {
        if (m.var_sc[id] != SC_OUTPUT + 1) continue;
        const uint32_t pte = var_pte(&m, id);
        if ((m.flags[id] & 1) || is_struct_with_builtin(&m, pte)) continue;   // built-ins stay
        if (!m.loc[id]) { rc = ETR_VSL_E_SHAPE; goto done; }                    // (a block with member locations: not handled)
        const uint32_t nl = locs_of(&m, pte, 0);
        if (!nl) { rc = ETR_VSL_E_SHAPE; goto done; }
        const uint64_t lm = loc_mask(m.loc[id] - 1, nl);
        rr.outs_before++; rr.locs_before += nl;
        const int is_struct = pte < m.bound && m.def[pte] >= 0 && ins_op(&m, (uint32_t)m.def[pte]) == OP_TYPE_STRUCT;
        if ((lm & keep) || is_struct) { rr.outs_after++; rr.locs_after += nl; continue; }
        drop[id] = 1; ndrop++;
    }
    // the census of the live operations and the position slice (on the original module)
    {
        uint8_t *nod = calloc(m.bound, 1);
        if (!nod) { rc = ETR_VSL_E_BAD; goto done; }
        live_mark(&m, live, nod, 0); count_live(&m, live, &rr.ops_total, &rr.live_before);
        live_mark(&m, live, drop, 0); count_live(&m, live, NULL, &rr.live_after);
        free(nod);
    }
    if (!m.pos_var) { rc = ETR_VSL_E_SHAPE; goto done; }
    live_mark(&m, live, drop, 1); count_live(&m, live, NULL, &rr.pos_ops);
    rr.exact = m.pos_inv ? 1 : slice_exact(&m, live) ? 2 : 0;
    if (!ndrop) { rc = ETR_VSL_NONE; goto done; }
    if (!rr.exact) { rc = ETR_VSL_E_EXACT; goto done; }
    // pointers into the dropped variables: chains, loads, stores, copies of memory take them as they are; one copied, selected, passed
    // to a function (a pointer-typed result of any other op, a call's argument) is refused. Only id operands are looked at: an op with a
    // pointer result has nothing but ids after its result, a call's arguments are ids (a literal such as an extended instruction's
    // number may equal a variable's id)
    for (uint32_t q = 0; q < m.ni; q++) {
        const uint32_t *x = ins(&m, q); const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
        if (!m.fn_of[q] || c < 4) continue;
        uint32_t first = 0;
        if (o == OP_FUNCTION_CALL) first = 4;
        else if (!no_result(o) && !result_only(o) && x[1] < m.bound && m.ptr_sc[x[1]] && o != OP_ACCESS_CHAIN && o != OP_IB_ACCESS_CHAIN && o != OP_VARIABLE) first = 3;
        if (!first) continue;
        for (uint32_t k = first; k < c; k++) if (x[k] < m.bound && m.root[x[k]] && drop[m.root[x[k]]]) { rc = ETR_VSL_E_SHAPE; goto done; }
    }
    // the Private pointer types needed: the variables' pointees and their chains'
    uint32_t bound = m.bound;
    for (uint32_t id = 1; id < m.bound; id++) {
        uint32_t pt = 0;
        if (drop[id]) pt = ins(&m, (uint32_t)m.def[id])[1];
        else if (m.root[id] && drop[m.root[id]] && m.def[id] >= 0 && m.fn_of[m.def[id]]) pt = m.rtype[id];
        if (!pt || pt >= m.bound || m.ptr_sc[pt] != SC_OUTPUT + 1) { if (pt) { rc = ETR_VSL_E_SHAPE; goto done; } continue; }
        const uint32_t te = m.ptr_pte[pt];
        if (te >= m.bound) { rc = ETR_VSL_E_SHAPE; goto done; }
        if (!newpt[te]) newpt[te] = bound++;
    }
    if (bound >= (1u << 22)) { rc = ETR_VSL_E_SHAPE; goto done; }
    // emit
    outw = malloc(sizeof *outw * (n + 4 * (bound - m.bound) + 8));
    if (!outw) { rc = ETR_VSL_E_BAD; goto done; }
    memcpy(outw, w, 5 * sizeof *outw); outw[3] = bound; no = 5;
    uint8_t *made = calloc(m.bound, 1);   // pointee -> its Private pointer emitted
    if (!made) { rc = ETR_VSL_E_BAD; goto done; }
    for (uint32_t q = 0; q < m.ni; q++) {
        const uint32_t *x = ins(&m, q); const uint32_t o = x[0] & 0xffff, c = x[0] >> 16;
        if ((o == OP_DECORATE || o == OP_DECORATE_ID || o == OP_DECORATE_STRING) && c >= 2 && x[1] < m.bound && drop[x[1]]) continue;
        if (o == OP_ENTRY && !rr.version_14) {   // the interface without the dropped variables (below 1.4 only Input / Output belong there)
            uint32_t k = 3; while (k < c) { const uint32_t v = x[k++]; if (!(v & 0xff) || !(v & 0xff00) || !(v & 0xff0000) || !(v & 0xff000000)) break; }
            const size_t at = no; memcpy(outw + no, x, sizeof *outw * k); no += k;
            for (; k < c; k++) if (!(x[k] < m.bound && drop[x[k]])) outw[no++] = x[k];
            outw[at] = (uint32_t)((no - at) << 16) | OP_ENTRY;
            continue;
        }
        if (o == OP_VARIABLE && c >= 4 && x[2] < m.bound && drop[x[2]]) {
            memcpy(outw + no, x, sizeof *outw * c);
            outw[no + 1] = newpt[m.ptr_pte[x[1]]]; outw[no + 3] = SC_PRIVATE; no += c;
            continue;
        }
        if ((o == OP_ACCESS_CHAIN || o == OP_IB_ACCESS_CHAIN) && c >= 4 && x[2] < m.bound && m.root[x[2]] && drop[m.root[x[2]]]) {
            memcpy(outw + no, x, sizeof *outw * c);
            outw[no + 1] = newpt[m.ptr_pte[x[1]]]; no += c;
            continue;
        }
        memcpy(outw + no, x, sizeof *outw * c); no += c;
        if (o == OP_TYPE_POINTER && c >= 4 && x[2] == SC_OUTPUT && x[3] < m.bound && newpt[x[3]] && !made[x[3]]) {
            made[x[3]] = 1;
            outw[no++] = (4u << 16) | OP_TYPE_POINTER; outw[no++] = newpt[x[3]]; outw[no++] = SC_PRIVATE; outw[no++] = x[3];
        }
    }
    for (uint32_t t = 0; t < m.bound; t++) if (newpt[t] && !made[t]) { free(made); rc = ETR_VSL_E_SHAPE; goto done; }   // (never: the Output pointer exists)
    free(made);
    rc = ETR_VSL_DONE;
done:
    if (rc == ETR_VSL_DONE && out && on) { *out = outw; *on = no; outw = NULL; }
    else if (rc == ETR_VSL_DONE) rc = ETR_VSL_E_BAD;
    free(outw); free(drop); free(live); free(newpt);
    vfree(&m);
    if (res) *res = rr;
    return rc;
}

int etr_vkn_vslite_fs_inputs(const uint32_t *w, size_t n, uint64_t *locs) {
    *locs = 0;
    vmod m; if (vparse(&m, w, n)) return -1;
    int rc = 0;
    for (uint32_t id = 1; id < m.bound && !rc; id++) {
        if (m.var_sc[id] != SC_INPUT + 1) continue;
        const uint32_t pte = var_pte(&m, id);
        if ((m.flags[id] & 1) || is_struct_with_builtin(&m, pte)) continue;
        if (!m.loc[id]) { rc = -1; break; }
        const uint32_t nl = locs_of(&m, pte, 0);
        if (!nl) { rc = -1; break; }
        *locs |= loc_mask(m.loc[id] - 1, nl);
    }
    vfree(&m);
    if (rc) *locs = 0;
    return rc;
}

int etr_vkn_vslite_same_position(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {
    vmod ma, mb; int r = 0;
    if (vparse(&ma, a, na)) return 0;
    if (vparse(&mb, b, nb)) { vfree(&ma); return 0; }
    uint8_t *la = malloc(ma.ni + 1), *lb = malloc(mb.ni + 1), *da = calloc(ma.bound, 1), *db = calloc(mb.bound, 1);
    if (la && lb && da && db && ma.pos_var && mb.pos_var) {
        live_mark(&ma, la, da, 1); live_mark(&mb, lb, db, 1);
        uint32_t qa = 0, qb = 0, nsl = 0; r = 1;
        for (;;) {
            while (qa < ma.ni && !(la[qa] && ma.fn_of[qa])) qa++;
            while (qb < mb.ni && !(lb[qb] && mb.fn_of[qb])) qb++;
            if (qa >= ma.ni || qb >= mb.ni) { if (qa < ma.ni || qb < mb.ni) r = 0; break; }
            const uint32_t ca = ins_wc(&ma, qa), oa = ins_op(&ma, qa);
            // (a chain into a dropped output read back on the way: the same words but its Private result type)
            const uint32_t skip = (oa == OP_ACCESS_CHAIN || oa == OP_IB_ACCESS_CHAIN) && ca >= 4 ? 1 : 0xffffffffu;
            if (ca != ins_wc(&mb, qb) || ins(&ma, qa)[0] != ins(&mb, qb)[0]) { r = 0; break; }
            for (uint32_t k = 1; k < ca && r; k++) if (k != skip && ins(&ma, qa)[k] != ins(&mb, qb)[k]) r = 0;
            if (!r) break;
            nsl++; qa++; qb++;
        }
        if (!nsl) r = 0;
        // the position's own decorations (Invariant / BuiltIn) and the slice's NoContraction: the same in both
        if (r && (ma.pos_inv != mb.pos_inv)) r = 0;
    }
    free(la); free(lb); free(da); free(db); vfree(&ma); vfree(&mb);
    return r;
}

// ---------------------------------------------------------------- switch and census
static int g_mode = -1;
enum { K_PROG, K_PROG_FS, K_NONE, K_E_BAD, K_E_EXACT, K_E_SHAPE, K_E_STAGE, K_E_FSIN, K_SAME, K_DIFF, K_OUTS_B, K_OUTS_A, K_LOCS_B, K_LOCS_A, K_OPS,
       K_LIVE_B, K_LIVE_A, K_POS, K_N };
static _Atomic uint64_t c_k[K_N];
// draws by pass (0 pre-pass, 1 shading, 2 other) x (0 light VS, 1 light VS through the "в" writer, 2 full VS): draws, indices (direct)
static _Atomic uint64_t c_dr[3][3], c_ix[3][3], c_ind[3];
// reuse (PROF=3 detailed frames, direct draws): per pass draws, indices, distinct, FIFO16 misses, FIFO32 misses, stride x distinct, of them lite draws
enum { R_DRAWS, R_IDX, R_UNIQ, R_F16, R_F32, R_BYTES, R_LITE, R_STRIDE_MIN, R_STRIDE_MAX, R_N };
static _Atomic uint64_t c_re[2][R_N];
static _Atomic int g_told;

int etr_vkn_vslite_mode(void) {
    int m = __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
    if (m >= 0) return m;
    m = etr_vkn_pol_int(VKN_RB_VSLITE, "DM_VK_NATIVE_VSLITE", 1);
    if (m < 0 || m > 2) m = 1;
    __atomic_store_n(&g_mode, m, __ATOMIC_RELEASE);
    if (!atomic_exchange(&g_told, 1))
        LOG("[vkn] vslite [5.4б]: DM_VK_NATIVE_VSLITE=%d = %s", m, m == 0 ? "off (the vertex modules as before)"
            : m == 1 ? "vertex outputs the next stage does not read leave the module (position untouched, Invariant)"
                     : "1 + the position slice of the full and the light module compared at each build");
    return m;
}
void etr_vkn_vslite_test_set(int mode) {
    __atomic_store_n(&g_mode, mode, __ATOMIC_RELEASE); atomic_store(&g_told, 1);
    for (int k = 0; k < K_N; k++) atomic_store(&c_k[k], 0);
    for (int p = 0; p < 3; p++) { atomic_store(&c_ind[p], 0); for (int v = 0; v < 3; v++) { atomic_store(&c_dr[p][v], 0); atomic_store(&c_ix[p][v], 0); } }
    for (int p = 0; p < 2; p++) for (int k = 0; k < R_N; k++) atomic_store(&c_re[p][k], k == R_STRIDE_MIN ? ~0ull : 0);
}
void etr_vkn_vslite_note_prog(int kind, int rc, const etr_vkn_vslite_res *r, int same) {
    switch (rc) {
    case ETR_VSL_DONE: atomic_fetch_add_explicit(&c_k[kind ? K_PROG_FS : K_PROG], 1, RLX); break;
    case ETR_VSL_NONE: atomic_fetch_add_explicit(&c_k[K_NONE], 1, RLX); break;
    case ETR_VSL_E_EXACT: atomic_fetch_add_explicit(&c_k[K_E_EXACT], 1, RLX); break;
    case ETR_VSL_E_SHAPE: atomic_fetch_add_explicit(&c_k[K_E_SHAPE], 1, RLX); break;
    case ETR_VSL_E_STAGE: atomic_fetch_add_explicit(&c_k[K_E_STAGE], 1, RLX); break;
    case ETR_VSL_E_FSIN: atomic_fetch_add_explicit(&c_k[K_E_FSIN], 1, RLX); return;   // (the fragment stage's inputs not known)
    default: atomic_fetch_add_explicit(&c_k[K_E_BAD], 1, RLX); break;
    }
    if (same == 1) atomic_fetch_add_explicit(&c_k[K_SAME], 1, RLX);
    else if (same == 0) atomic_fetch_add_explicit(&c_k[K_DIFF], 1, RLX);
    if (rc == ETR_VSL_DONE && r) {
        atomic_fetch_add_explicit(&c_k[K_OUTS_B], r->outs_before, RLX); atomic_fetch_add_explicit(&c_k[K_OUTS_A], r->outs_after, RLX);
        atomic_fetch_add_explicit(&c_k[K_LOCS_B], r->locs_before, RLX); atomic_fetch_add_explicit(&c_k[K_LOCS_A], r->locs_after, RLX);
        atomic_fetch_add_explicit(&c_k[K_OPS], r->ops_total, RLX); atomic_fetch_add_explicit(&c_k[K_LIVE_B], r->live_before, RLX);
        atomic_fetch_add_explicit(&c_k[K_LIVE_A], r->live_after, RLX); atomic_fetch_add_explicit(&c_k[K_POS], r->pos_ops, RLX);
    }
}
void etr_vkn_vslite_note_draw(int pass, int lite, int writer, uint32_t count, int indirect) {
    const int p = pass == 0 || pass == 1 ? pass : 2, v = !lite ? 2 : writer ? 1 : 0;
    atomic_fetch_add_explicit(&c_dr[p][v], 1, RLX);
    if (indirect) atomic_fetch_add_explicit(&c_ind[p], 1, RLX);
    else atomic_fetch_add_explicit(&c_ix[p][v], count, RLX);
}
// [fast55 30.11] DM_VK_NATIVE_VSLITE_REUSE (the header): 0 = no reuse census (default), N = 1 of N direct draws of a detailed frame
static int g_reuse = -1;
int etr_vkn_vslite_reuse_every(void) {
    int v = __atomic_load_n(&g_reuse, __ATOMIC_ACQUIRE);
    if (v >= 0) return v;
    const char *e = getenv("DM_VK_NATIVE_VSLITE_REUSE");
    v = e && *e ? atoi(e) : 0; if (v < 0) v = 0;
    int was = -1;
    if (__atomic_compare_exchange_n(&g_reuse, &was, v, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        LOG("[vkn] vslite reuse [5.4б, fast55]: DM_VK_NATIVE_VSLITE_REUSE=%d: %s", v, v == 0 ? "off (no index-reuse census in the PROF=3 detailed frames)"
            : v == 1 ? "every direct draw of a PROF=3 detailed frame (costs ~100 ms of each detailed frame on the phone)" : "1 of N direct draws of a PROF=3 detailed frame");
    else v = was;
    return v;
}
void etr_vkn_vslite_reuse_test_set(int every) { __atomic_store_n(&g_reuse, every, __ATOMIC_RELEASE); }
// index reuse of one draw (the caller samples: PROF=3 detailed frames, DM_VK_NATIVE_VSLITE_REUSE)
enum { RH_BITS = 18, RH_MAX = 1 << 17 };   // (2 x 1 MB a recording thread; the distinct count over a draw's first 128 K indices)
static __thread uint32_t *t_hk, *t_hs; static __thread uint32_t t_gen;
void etr_vkn_vslite_note_reuse(int pass, const void *ib, uint32_t esz, uint32_t count, uint32_t stride, int lite) {
    if ((pass != 0 && pass != 1) || !ib || !count || (esz != 1 && esz != 2 && esz != 4)) return;
    const uint32_t nmax = count < RH_MAX ? count : RH_MAX;
    if (!t_hk) { t_hk = calloc(1u << RH_BITS, 4); t_hs = calloc(1u << RH_BITS, 4); if (!t_hk || !t_hs) { free(t_hk); free(t_hs); t_hk = t_hs = NULL; return; } }
    if (++t_gen == 0) { memset(t_hs, 0, 4u << RH_BITS); t_gen = 1; }
    uint32_t f16[16], f32[32], h16 = 0, h32 = 0, n16 = 0, n32 = 0, m16 = 0, m32 = 0, uniq = 0;
    const uint32_t fifo_n = nmax < (1u << 16) ? nmax : (1u << 16);   // (the cache models over the first 64 K indices)
    for (uint32_t k = 0; k < nmax; k++) {
        const uint32_t v = esz == 1 ? ((const uint8_t *)ib)[k] : esz == 2 ? ((const uint16_t *)ib)[k] : ((const uint32_t *)ib)[k];
        uint32_t h = (v * 2654435761u) >> (32 - RH_BITS);
        for (;;) {
            if (t_hs[h] != t_gen) { t_hs[h] = t_gen; t_hk[h] = v; uniq++; break; }
            if (t_hk[h] == v) break;
            h = (h + 1) & ((1u << RH_BITS) - 1);
        }
        if (k >= fifo_n) continue;
        int hit = 0; for (uint32_t q = 0; q < n16; q++) if (f16[q] == v) { hit = 1; break; }
        if (!hit) { m16++; f16[h16] = v; h16 = (h16 + 1) & 15; if (n16 < 16) n16++; }
        hit = 0; for (uint32_t q = 0; q < n32; q++) if (f32[q] == v) { hit = 1; break; }
        if (!hit) { m32++; f32[h32] = v; h32 = (h32 + 1) & 31; if (n32 < 32) n32++; }
    }
    _Atomic uint64_t *r = c_re[pass];
    atomic_fetch_add_explicit(&r[R_DRAWS], 1, RLX); atomic_fetch_add_explicit(&r[R_IDX], nmax, RLX); atomic_fetch_add_explicit(&r[R_UNIQ], uniq, RLX);
    // the FIFO misses scaled to the whole draw (the models saw its first fifo_n indices)
    atomic_fetch_add_explicit(&r[R_F16], fifo_n ? (uint64_t)m16 * nmax / fifo_n : 0, RLX); atomic_fetch_add_explicit(&r[R_F32], fifo_n ? (uint64_t)m32 * nmax / fifo_n : 0, RLX);
    atomic_fetch_add_explicit(&r[R_BYTES], (uint64_t)uniq * stride, RLX);
    if (lite) atomic_fetch_add_explicit(&r[R_LITE], 1, RLX);
    if (stride) {
        uint64_t cur = atomic_load_explicit(&r[R_STRIDE_MIN], RLX);
        while ((cur == 0 || stride < cur) && !atomic_compare_exchange_weak_explicit(&r[R_STRIDE_MIN], &cur, stride, RLX, RLX)) {}
        cur = atomic_load_explicit(&r[R_STRIDE_MAX], RLX);
        while (stride > cur && !atomic_compare_exchange_weak_explicit(&r[R_STRIDE_MAX], &cur, stride, RLX, RLX)) {}
    }
}
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
void etr_vkn_vslite_census(void) {
    const int mode = __atomic_load_n(&g_mode, __ATOMIC_ACQUIRE);
    if (mode <= 0) return;
    static uint64_t last_pres, w_dr[3][3], w_ix[3][3], last_sum;
    const uint64_t pres = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, fr = pres > last_pres ? pres - last_pres : 0; last_pres = pres;
    uint64_t k[K_N]; for (int q = 0; q < K_N; q++) k[q] = atomic_load_explicit(&c_k[q], RLX);
    uint64_t d[3][3], x[3][3], sum = 0;
    for (int p = 0; p < 3; p++) for (int v = 0; v < 3; v++) {
        const uint64_t a = atomic_load_explicit(&c_dr[p][v], RLX), b = atomic_load_explicit(&c_ix[p][v], RLX);
        d[p][v] = a - w_dr[p][v]; x[p][v] = b - w_ix[p][v]; w_dr[p][v] = a; w_ix[p][v] = b; sum += a;
    }
    const uint64_t progs = k[K_PROG] + k[K_PROG_FS];
    if (sum == last_sum && !progs) return;
    last_sum = sum;
    const double f = fr ? (double)fr : 1.0;
    char b[1200]; int o = 0;
    o += snprintf(b + o, sizeof b - (size_t)o, "programs lightened %llu (no fragment stage %llu, with one %llu); kept whole %llu (nothing to drop %llu; refused: position not exact %llu, "
                  "shape %llu, malformed %llu, fragment inputs unknown %llu); outputs %llu -> %llu (locations %llu -> %llu); live SPIR-V operations %llu -> %llu of %llu "
                  "(position slice %llu)",
                  (unsigned long long)progs, (unsigned long long)k[K_PROG], (unsigned long long)k[K_PROG_FS],
                  (unsigned long long)(k[K_NONE] + k[K_E_EXACT] + k[K_E_SHAPE] + k[K_E_BAD] + k[K_E_FSIN] + k[K_E_STAGE]), (unsigned long long)k[K_NONE],
                  (unsigned long long)k[K_E_EXACT], (unsigned long long)k[K_E_SHAPE], (unsigned long long)k[K_E_BAD], (unsigned long long)k[K_E_FSIN],
                  (unsigned long long)k[K_OUTS_B], (unsigned long long)k[K_OUTS_A], (unsigned long long)k[K_LOCS_B], (unsigned long long)k[K_LOCS_A],
                  (unsigned long long)k[K_LIVE_B], (unsigned long long)k[K_LIVE_A], (unsigned long long)k[K_OPS], (unsigned long long)k[K_POS]);
    if (mode == 2) o += snprintf(b + o, sizeof b - (size_t)o, "; [=2] position slices compared %llu: equal %llu, DIFFER %llu", (unsigned long long)(k[K_SAME] + k[K_DIFF]),
                                 (unsigned long long)k[K_SAME], (unsigned long long)k[K_DIFF]);
    static const char *const pn[3] = {"pre-pass", "shading", "other"};
    o += snprintf(b + o, sizeof b - (size_t)o, "; draws a frame (light / light + \"в\" writer / full, M indices of the direct ones):");
    for (int p = 0; p < 3 && o < (int)sizeof b - 120; p++)
        o += snprintf(b + o, sizeof b - (size_t)o, " %s %.0f / %.0f / %.0f (%.2f / %.2f / %.2f)", pn[p], (double)d[p][0] / f, (double)d[p][1] / f, (double)d[p][2] / f,
                      (double)x[p][0] / f / 1e6, (double)x[p][1] / f / 1e6, (double)x[p][2] / f / 1e6);
    LOG("%s[vkn] vslite/10s [5.4б] DM_VK_NATIVE_VSLITE=%d: %s", k[K_DIFF] || k[K_E_BAD] ? RED : "", mode, b);
    // the index reuse of the detailed frames (since start; only when some were measured)
    o = 0;
    for (int p = 0; p < 2 && o < (int)sizeof b - 200; p++) {
        uint64_t r[R_N]; for (int q = 0; q < R_N; q++) r[q] = atomic_load_explicit(&c_re[p][q], RLX);
        if (!r[R_DRAWS]) continue;
        const double tri = (double)r[R_IDX] / 3.0;
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s: direct draws %llu (light %llu), indices %llu, distinct vertices %llu (%.2f indices each), vertex shader runs a triangle: "
                      "ideal %.2f, FIFO-16 %.2f, FIFO-32 %.2f; position stream stride %llu..%llu B, %.1f MB of vertices", o ? "; " : "", pn[p], (unsigned long long)r[R_DRAWS],
                      (unsigned long long)r[R_LITE], (unsigned long long)r[R_IDX], (unsigned long long)r[R_UNIQ], r[R_UNIQ] ? (double)r[R_IDX] / (double)r[R_UNIQ] : 0.0,
                      tri > 0 ? (double)r[R_UNIQ] / tri : 0.0, tri > 0 ? (double)r[R_F16] / tri : 0.0, tri > 0 ? (double)r[R_F32] / tri : 0.0,
                      (unsigned long long)(r[R_STRIDE_MIN] == ~0ull ? 0 : r[R_STRIDE_MIN]), (unsigned long long)r[R_STRIDE_MAX], (double)r[R_BYTES] / 1e6);
    }
    if (o) LOG("[vkn] vslite reuse [5.4б] (PROF=3 detailed frames, since start): %s", b);
}
uint64_t etr_vkn_vslite_stat(const char *nm) {
    static const struct { const char *n; int k; } t[] = {{"progs", K_PROG}, {"progs_fs", K_PROG_FS}, {"none", K_NONE}, {"bad", K_E_BAD}, {"exact", K_E_EXACT},
        {"shape", K_E_SHAPE}, {"stage", K_E_STAGE}, {"fsin", K_E_FSIN}, {"same", K_SAME}, {"diff", K_DIFF}, {"outs_b", K_OUTS_B}, {"outs_a", K_OUTS_A},
        {"live_b", K_LIVE_B}, {"live_a", K_LIVE_A}, {"pos", K_POS}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, nm)) return atomic_load(&c_k[t[i].k]);
    static const char *const dn[3][3] = {{"pre_lite", "pre_writer", "pre_full"}, {"opq_lite", "opq_writer", "opq_full"}, {"oth_lite", "oth_writer", "oth_full"}};
    for (int p = 0; p < 3; p++) for (int v = 0; v < 3; v++) if (!strcmp(dn[p][v], nm)) return atomic_load(&c_dr[p][v]);
    if (!strcmp(nm, "reuse_pre")) return atomic_load(&c_re[0][R_DRAWS]);
    if (!strcmp(nm, "reuse_pre_uniq")) return atomic_load(&c_re[0][R_UNIQ]);
    if (!strcmp(nm, "reuse_pre_idx")) return atomic_load(&c_re[0][R_IDX]);
    if (!strcmp(nm, "reuse_pre_f32")) return atomic_load(&c_re[0][R_F32]);
    return 0;
}
