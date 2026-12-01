// [ETERNAL route B] Package 3.15 (docs/NATIVE_PLAN_2026-11-25.md stage 3 row 3.15, 4.4 "[3.15 26.11]"): the pre-pass without the
// engine's triangle-culling geometry shader. The interface and the reasons: hle_etr_vkn_tricull.h. main = main.raw of update v983040.
//
// The proof that a geometry module is a pass-through works on the module's FINAL words (after the translator's chain and our rewrites:
// what the pipeline would get). It follows values, not text: a value read from an input (gl_in[v].Position or the input of Location L,
// vertex v, component c) keeps a tag through OpLoad / OpCopyObject / OpBitcast / OpCompositeExtract / OpCompositeConstruct and through a
// Function variable stored and loaded in the same block; a store to an output must carry the tag of the same output slot and component;
// an OpEmitVertex numbered k (0, 1, 2 on its path) needs every output of the module written since the previous emission, all from vertex
// k. The culling GS of the pack (1899be72a379a17a: four exit paths, each emitting the unchanged triangle; docs/CSCULL_2026-11-06.md 1)
// copies every component through a Function variable: that is the shape this follows. Anything else (a dynamic vertex index, arithmetic
// on a value, an emission split across blocks, a path returning without its triangle) is refused - the stage then stays.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn_mprof.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_tricull.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---------------------------------------------------------------- SPIR-V
enum {
    OP_ENTRY = 15, OP_EXECMODE = 16, OP_TINT = 21, OP_TFLOAT = 22, OP_TVEC = 23, OP_TARRAY = 28, OP_TSTRUCT = 30, OP_TPTR = 32,
    OP_CONST = 43, OP_FUNC = 54, OP_FUNCEND = 56, OP_VAR = 59, OP_LOAD = 61, OP_STORE = 62, OP_COPYMEM = 63, OP_COPYMEMS = 64,
    OP_AC = 65, OP_IBAC = 66, OP_DECORATE = 71, OP_MDECORATE = 72, OP_CCONSTRUCT = 80, OP_CEXTRACT = 81, OP_COPYOBJ = 83,
    OP_BITCAST = 124, OP_EMIT = 218, OP_ENDPRIM = 219, OP_EMITSTREAM = 220, OP_ENDSTREAM = 221, OP_LABEL = 248, OP_RETURN = 253,
    OP_RETVAL = 254, OP_BRANCH = 249, OP_BRANCHC = 250, OP_SWITCH = 251, OP_KILL = 252, OP_UNREACHABLE = 255, OP_TERMINATE = 4416
};
enum { SC_INPUT = 1, SC_OUTPUT = 3, SC_FUNCTION = 7 };
enum { D_BUILTIN = 11, D_LOCATION = 30, D_COMPONENT = 31, D_BLOCK = 2 };
enum { BI_POSITION = 0, BI_CLIP = 3, BI_CULL = 4, BI_PRIMID = 7, BI_LAYER = 9, BI_VIEWPORT = 10 };
enum { EM_INVOCATIONS = 0, EM_TRIANGLES = 22, EM_OUTVERTS = 26, EM_TRISTRIP = 29 };
enum { SLOT_POS = 32, NSLOT = 33, AC_MAX = 4 };

typedef struct {
    const uint32_t *w; size_t n; uint32_t bound;
    uint32_t *def;       // word index of the instruction defining id (0 = none)
    int16_t *loc;        // Location decoration of id (-1)
    int8_t *bi;          // BuiltIn decoration of id (-1)
    uint8_t *comp;       // a Component decoration on id
    int8_t *mpos;        // struct type: the member decorated BuiltIn Position (-1)
    uint8_t *mclip;      // struct type: members decorated ClipDistance / CullDistance (bit per member < 8)
    uint8_t *mother;     // struct type: a member with another builtin
} spv;

static void spv_free(spv *m) { free(m->def); free(m->loc); free(m->bi); free(m->comp); free(m->mpos); free(m->mclip); free(m->mother); memset(m, 0, sizeof *m); }
static int spv_open(spv *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m);
    if (!w || n < 5 || w[0] != 0x07230203u || w[3] == 0 || w[3] > (1u << 22)) return -1;
    m->w = w; m->n = n; m->bound = w[3];
    const uint32_t b = m->bound;
    m->def = calloc(b, sizeof *m->def); m->loc = malloc(b * sizeof *m->loc); m->bi = malloc(b); m->comp = calloc(b, 1);
    m->mpos = malloc(b); m->mclip = calloc(b, 1); m->mother = calloc(b, 1);
    if (!m->def || !m->loc || !m->bi || !m->comp || !m->mpos || !m->mclip || !m->mother) { spv_free(m); return -1; }
    for (uint32_t i = 0; i < b; i++) { m->loc[i] = -1; m->bi[i] = -1; m->mpos[i] = -1; }
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { spv_free(m); return -1; }
        // result id position: types / constants / variables have it at 1 (no result type) or 2
        uint32_t rid = 0;
        if ((op >= 19 && op <= 39) && wc >= 2) rid = w[i + 1];                               // OpType*
        else if ((op == OP_CONST || op == 41 || op == 42 || op == 44 || op == 46 || op == OP_VAR || op == OP_LOAD || op == OP_AC || op == OP_IBAC ||
                  op == OP_CCONSTRUCT || op == OP_CEXTRACT || op == OP_COPYOBJ || op == OP_BITCAST || op == OP_FUNC) && wc >= 3) rid = w[i + 2];
        if (rid && rid < b) m->def[rid] = (uint32_t)i;
        if (op == OP_DECORATE && wc >= 3 && w[i + 1] < b) {
            const uint32_t t = w[i + 1], d = w[i + 2];
            if (d == D_LOCATION && wc >= 4) m->loc[t] = (int16_t)(w[i + 3] < 0x7fff ? w[i + 3] : 0x7fff);
            else if (d == D_BUILTIN && wc >= 4) m->bi[t] = (int8_t)(w[i + 3] < 127 ? w[i + 3] : 127);
            else if (d == D_COMPONENT) m->comp[t] = 1;
        } else if (op == OP_MDECORATE && wc >= 5 && w[i + 1] < b && w[i + 3] == D_BUILTIN) {
            const uint32_t t = w[i + 1], mem = w[i + 2], v = w[i + 4];
            if (v == BI_POSITION && mem < 127) m->mpos[t] = (int8_t)mem;
            else if ((v == BI_CLIP || v == BI_CULL) && mem < 8) m->mclip[t] |= (uint8_t)(1u << mem);
            else if (v != 1) m->mother[t] = 1;   // (PointSize: harmless for triangles)
        }
        i += wc;
    }
    return 0;
}
static const uint32_t *ins(const spv *m, uint32_t id) { return id && id < m->bound && m->def[id] ? m->w + m->def[id] : NULL; }
static int op_of(const spv *m, uint32_t id) { const uint32_t *p = ins(m, id); return p ? (int)(p[0] & 0xffff) : -1; }
static int64_t const_of(const spv *m, uint32_t id) {   // an integer OpConstant (<= 32 bits), else -1
    const uint32_t *p = ins(m, id);
    if (!p || (p[0] & 0xffff) != OP_CONST || (p[0] >> 16) != 4) return -1;
    const uint32_t *t = ins(m, p[1]);
    if (!t || (t[0] & 0xffff) != OP_TINT) return -1;
    return (int64_t)p[3];
}
// a type's signature: scalar kind / width, vector count, array length (structs and the rest: 0 = not comparable)
static uint64_t sig_of(const spv *m, uint32_t t, int depth) {
    const uint32_t *p = ins(m, t); if (!p || depth > 4) return 0;
    switch (p[0] & 0xffff) {
        case OP_TFLOAT: return 0x100u | (p[2] & 0x7f);
        case OP_TINT: return 0x200u | (p[3] ? 0x80u : 0) | (p[2] & 0x7f);
        case OP_TVEC: { const uint64_t c = sig_of(m, p[2], depth + 1); return c ? c | (uint64_t)(p[3] & 7) << 12 : 0; }
        case OP_TARRAY: { const uint64_t e = sig_of(m, p[2], depth + 1); const int64_t l = const_of(m, p[3]); return e && l > 0 && l < 0x10000 ? e << 16 | (uint64_t)l : 0; }
        default: return 0;
    }
}
static int ncomp_of(const spv *m, uint32_t t) {   // a scalar 1, a vector its count, else 0
    const uint32_t *p = ins(m, t); if (!p) return 0;
    const int o = (int)(p[0] & 0xffff);
    return o == OP_TFLOAT || o == OP_TINT ? 1 : o == OP_TVEC ? (int)p[3] : 0;
}
// variable facts: storage class, pointee type
static int var_of(const spv *m, uint32_t id, uint32_t *sc, uint32_t *pointee) {
    const uint32_t *v = ins(m, id); if (!v || (v[0] & 0xffff) != OP_VAR) return -1;
    const uint32_t *pt = ins(m, v[1]); if (!pt || (pt[0] & 0xffff) != OP_TPTR) return -1;
    *sc = v[3]; *pointee = pt[3]; return 0;
}
// a pointer's root variable and constant indices (-1 = not constant); chains of chains are joined
typedef struct { uint32_t root; int n; int32_t idx[AC_MAX]; } path;
static int path_of(const spv *m, uint32_t id, path *o, int depth) {
    const uint32_t *p = ins(m, id); if (!p || depth > 6) return -1;
    const int op = (int)(p[0] & 0xffff);
    if (op == OP_VAR) { o->root = id; o->n = 0; return 0; }
    if (op != OP_AC && op != OP_IBAC) return -1;
    if (path_of(m, p[3], o, depth + 1)) return -1;
    const uint32_t wc = p[0] >> 16;
    for (uint32_t k = 4; k < wc; k++) {
        if (o->n >= AC_MAX) return -1;
        const int64_t c = const_of(m, p[k]); o->idx[o->n++] = c < 0 ? -1 : (int32_t)c;
    }
    return 0;
}
// tags: 0 = none; 1 | slot << 1 | vertex << 7 | comp << 9 (comp 4 = the whole vector)
#define TAG(s, v, c) (1u | (uint32_t)(s) << 1 | (uint32_t)(v) << 7 | (uint32_t)(c) << 9)
#define T_SLOT(t) (((t) >> 1) & 63)
#define T_V(t) (((t) >> 7) & 3)
#define T_C(t) (((t) >> 9) & 7)

// an input path -> (slot, vertex, component) tag; 0 = not an input we follow
static uint32_t in_tag(const spv *m, const path *p) {
    uint32_t sc, pt; if (var_of(m, p->root, &sc, &pt) || sc != SC_INPUT) return 0;
    const uint32_t *a = ins(m, pt); if (!a || (a[0] & 0xffff) != OP_TARRAY || p->n < 1 || p->idx[0] < 0 || p->idx[0] > 2) return 0;
    const uint32_t et = a[2]; const int v = p->idx[0];
    if (m->loc[p->root] >= 0 && m->loc[p->root] < 32) {   // in vec4 x[3] (Location L)
        if (p->n == 1) return TAG(m->loc[p->root], v, 4);
        if (p->n == 2 && p->idx[1] >= 0 && p->idx[1] < 4 && ncomp_of(m, et) > 1) return TAG(m->loc[p->root], v, p->idx[1]);
        return 0;
    }
    if (m->mpos[et] >= 0) {   // gl_in[v].Position
        if (p->n < 2 || p->idx[1] != m->mpos[et]) return 0;
        if (p->n == 2) return TAG(SLOT_POS, v, 4);
        if (p->n == 3 && p->idx[2] >= 0 && p->idx[2] < 4) return TAG(SLOT_POS, v, p->idx[2]);
    }
    return 0;
}
// an output path -> slot and component (4 = whole); -1 = an output we do not carry
static int out_slot(const spv *m, const path *p, int *comp) {
    uint32_t sc, pt; if (var_of(m, p->root, &sc, &pt) || sc != SC_OUTPUT) return -1;
    if (m->comp[p->root]) return -1;
    if (m->loc[p->root] >= 0 && m->loc[p->root] < 32 && m->bi[p->root] < 0) {
        if (p->n == 0) { *comp = 4; return m->loc[p->root]; }
        if (p->n == 1 && p->idx[0] >= 0 && p->idx[0] < 4) { *comp = p->idx[0]; return m->loc[p->root]; }
        return -1;
    }
    if (m->bi[p->root] == BI_POSITION) {
        if (p->n == 0) { *comp = 4; return SLOT_POS; }
        if (p->n == 1 && p->idx[0] >= 0 && p->idx[0] < 4) { *comp = p->idx[0]; return SLOT_POS; }
        return -1;
    }
    if (m->mpos[pt] >= 0 && p->n >= 1 && p->idx[0] == m->mpos[pt]) {
        if (p->n == 1) { *comp = 4; return SLOT_POS; }
        if (p->n == 2 && p->idx[1] >= 0 && p->idx[1] < 4) { *comp = p->idx[1]; return SLOT_POS; }
    }
    return -1;
}
static int is_output_ptr(const spv *m, uint32_t ptr) {
    path p; if (path_of(m, ptr, &p, 0)) return 0;
    uint32_t sc, pt; return !var_of(m, p.root, &sc, &pt) && sc == SC_OUTPUT;
}

int etr_vkn_tricull_gs_passthrough(const uint32_t *w, size_t n, uint32_t *locs, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    *why = "";
    if (locs) *locs = 0;
    spv m; if (spv_open(&m, w, n)) { *why = "malformed"; return ETR_TC_K_SPV; }
    int rc = ETR_TC_DROP;
    uint32_t entry = 0; int nentry = 0, tri = 0, strip = 0, verts = -1, invoc = 1;
    uint32_t outs = 0;                       // Location outputs
    int8_t need[NSLOT]; memset(need, 0, sizeof need);   // components an emission must write (Position: 4)
    uint32_t *ltag = calloc(m.bound, sizeof *ltag), *vtag = calloc(m.bound, sizeof *vtag);
    if (!ltag || !vtag) { rc = ETR_TC_K_SPV; *why = "no memory"; goto out; }
    // the entry point, the execution modes, the outputs
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == OP_ENTRY && wc >= 3) { if (w[i + 1] == 3) { entry = w[i + 2]; nentry++; } else { rc = ETR_TC_K_SHAPE; *why = "not a geometry entry"; goto out; } }
        else if (op == OP_EXECMODE && wc >= 3) {
            const uint32_t md = w[i + 2];
            if (md == EM_TRIANGLES) tri = 1; else if (md == EM_TRISTRIP) strip = 1;
            else if (md == EM_OUTVERTS && wc >= 4) verts = (int)w[i + 3]; else if (md == EM_INVOCATIONS && wc >= 4) invoc = (int)w[i + 3];
            else if (md == 20 || md == 21 || md == 23 || md == 24 || md == 27 || md == 28) tri = -1;   // other input / output primitives
        } else if (op == OP_VAR && wc >= 4 && w[i + 3] == SC_OUTPUT) {
            const uint32_t id = w[i + 2]; uint32_t sc, pt; if (var_of(&m, id, &sc, &pt)) continue;
            if (m.comp[id]) { rc = ETR_TC_K_OUTPUT; *why = "an output with a Component decoration"; goto out; }
            if (m.loc[id] >= 0) {
                if (m.loc[id] >= 32) { rc = ETR_TC_K_OUTPUT; *why = "an output location >= 32"; goto out; }
                const int nc = ncomp_of(&m, pt); if (!nc) { rc = ETR_TC_K_OUTPUT; *why = "an output that is not a scalar / vector"; goto out; }
                outs |= 1u << m.loc[id]; need[m.loc[id]] = (int8_t)nc;
            } else if (m.bi[id] == BI_POSITION || m.mpos[pt] >= 0) need[SLOT_POS] = 4;
            else if (m.bi[id] >= 0 || m.mother[pt]) { rc = ETR_TC_K_OUTPUT; *why = "an output builtin other than Position"; goto out; }
        }
    }
    if (nentry != 1 || tri != 1 || !strip || verts != 3 || invoc != 1) { rc = ETR_TC_K_SHAPE; *why = "not triangles -> one 3-vertex strip, one invocation"; goto out; }
    if (!need[SLOT_POS]) { rc = ETR_TC_K_OUTPUT; *why = "no Position output"; goto out; }
    // every Location output has an input of the same Location and type
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != OP_VAR || (w[i] >> 16) < 4 || w[i + 3] != SC_OUTPUT) continue;
        const uint32_t id = w[i + 2]; if (m.loc[id] < 0) continue;
        uint32_t sc, pt; var_of(&m, id, &sc, &pt);
        int found = 0;
        for (size_t j = 5; j < n && !found; j += w[j] >> 16) {
            if ((w[j] & 0xffff) != OP_VAR || (w[j] >> 16) < 4 || w[j + 3] != SC_INPUT) continue;
            const uint32_t iid = w[j + 2]; if (m.loc[iid] != m.loc[id]) continue;
            uint32_t isc, ipt; if (var_of(&m, iid, &isc, &ipt)) continue;
            const uint32_t *a = ins(&m, ipt);
            if (a && (a[0] & 0xffff) == OP_TARRAY && const_of(&m, a[3]) == 3 && sig_of(&m, a[2], 0) && sig_of(&m, a[2], 0) == sig_of(&m, pt, 0) && !m.comp[iid]) found = 1;
        }
        if (!found) { rc = ETR_TC_K_OUTPUT; *why = "an output location without an input of the same type"; goto out; }
    }
    // the functions: output stores and emissions only in the entry, in the pass-through discipline. Per block of the entry: its emissions
    // (0 or a whole triangle, vertices 0, 1, 2 - a sequence never crosses a block), its successors, whether it returns; then the states of
    // the blocks ("nothing emitted yet" / "the triangle is out") flow along the branches: every block must be entered in one state by all
    // its predecessors, a block that emits must be entered with nothing emitted, a return must leave with the triangle out (the optimiser
    // merges equal tails: three paths branching to one emitting block is fine, a path skipping it is not).
    {
        enum { NB = 4096, NS = 8 };
        typedef struct { uint32_t label, succ[NS]; uint8_t nsucc, emits, rets, in, out, seen; } blk;
        blk *bl = calloc(NB, sizeof *bl); int32_t *bix = malloc(m.bound * sizeof *bix);
        if (!bl || !bix) { free(bl); free(bix); rc = ETR_TC_K_SPV; *why = "no memory"; goto out; }
        for (uint32_t q = 0; q < m.bound; q++) bix[q] = -1;
        int nb = 0, cur = -1;
        uint32_t fn = 0; int k = 0; uint32_t pend[NSLOT]; int8_t pv[NSLOT][4];
        memset(pend, 0, sizeof pend); memset(pv, 0, sizeof pv);
#define FAIL(r, t) do { rc = (r); *why = (t); free(bl); free(bix); goto out; } while (0)
        for (size_t i = 5; i < n; i += w[i] >> 16) {
            const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
            if (op == OP_FUNC && wc >= 3) { fn = w[i + 2]; k = 0; cur = -1; memset(pend, 0, sizeof pend); continue; }
            if (op == OP_FUNCEND) { fn = 0; continue; }
            if (!fn) continue;
            const int in_entry = fn == entry;
            switch (op) {
                case OP_LABEL:
                    if (in_entry) {
                        if (k) FAIL(ETR_TC_K_EMIT, "an emission sequence crosses a block");
                        if (nb >= NB || w[i + 1] >= m.bound) FAIL(ETR_TC_K_SPV, "too many blocks");
                        cur = nb++; bl[cur].label = w[i + 1]; bix[w[i + 1]] = cur;
                    }
                    memset(pend, 0, sizeof pend); memset(ltag, 0, m.bound * sizeof *ltag);
                    break;
                case OP_BRANCH: if (in_entry && cur >= 0 && wc >= 2) { bl[cur].succ[0] = w[i + 1]; bl[cur].nsucc = 1; } goto term;
                case OP_BRANCHC: if (in_entry && cur >= 0 && wc >= 4) { bl[cur].succ[0] = w[i + 2]; bl[cur].succ[1] = w[i + 3]; bl[cur].nsucc = 2; } goto term;
                case OP_SWITCH:
                    if (in_entry && cur >= 0 && wc >= 3) {
                        const uint32_t *sel = ins(&m, w[i + 1]); const uint32_t *st = sel ? ins(&m, sel[1]) : NULL;
                        const uint32_t lw = st && (st[0] & 0xffff) == OP_TINT && st[2] == 64 ? 2 : 1;
                        bl[cur].succ[bl[cur].nsucc++] = w[i + 2];
                        for (uint32_t q = 3 + lw; q < wc; q += lw + 1) { if (bl[cur].nsucc >= NS) FAIL(ETR_TC_K_EMIT, "a switch with many targets"); bl[cur].succ[bl[cur].nsucc++] = w[i + q]; }
                    }
                    goto term;
                case OP_RETURN: case OP_RETVAL: if (in_entry && cur >= 0) bl[cur].rets = 1; goto term;
                case OP_KILL: case OP_UNREACHABLE: case OP_TERMINATE:   // the path ends without a vertex: no successor, no return
                term:
                    if (in_entry && cur >= 0) {
                        if (k != 0 && k != 3) FAIL(ETR_TC_K_EMIT, "a block ends inside a triangle");
                        bl[cur].emits = k == 3; k = 0; cur = -1;
                    }
                    break;
                case OP_LOAD: {
                    if (wc < 4) break;
                    const uint32_t r = w[i + 2], ptr = w[i + 3]; if (r >= m.bound) break;
                    path p; vtag[r] = 0;
                    if (path_of(&m, ptr, &p, 0)) break;
                    uint32_t sc, pt; if (var_of(&m, p.root, &sc, &pt)) break;
                    if (sc == SC_FUNCTION && p.n == 0) vtag[r] = ltag[p.root];
                    else if (sc == SC_INPUT) vtag[r] = in_tag(&m, &p);
                    break;
                }
                case OP_COPYOBJ: case OP_BITCAST:
                    if (wc >= 4 && w[i + 2] < m.bound && w[i + 3] < m.bound) {
                        const uint32_t s = vtag[w[i + 3]];
                        // a bitcast keeps the bits: the same number of components only
                        const uint32_t *src = ins(&m, w[i + 3]);
                        vtag[w[i + 2]] = s && (op == OP_COPYOBJ || (src && ncomp_of(&m, w[i + 1]) == ncomp_of(&m, src[1]))) ? s : 0;
                    }
                    break;
                case OP_CEXTRACT:
                    if (wc == 5 && w[i + 2] < m.bound && w[i + 3] < m.bound) {
                        const uint32_t s = vtag[w[i + 3]];
                        vtag[w[i + 2]] = s && T_C(s) == 4 && w[i + 4] < 4 ? TAG(T_SLOT(s), T_V(s), w[i + 4]) : 0;
                    }
                    break;
                case OP_CCONSTRUCT:
                    if (wc >= 4 && w[i + 2] < m.bound) {
                        const uint32_t nc = wc - 3; uint32_t t0 = nc >= 1 && nc <= 4 && w[i + 3] < m.bound ? vtag[w[i + 3]] : 0; int ok = t0 && T_C(t0) == 0;
                        for (uint32_t c = 1; ok && c < nc; c++) { const uint32_t t = w[i + 3 + c] < m.bound ? vtag[w[i + 3 + c]] : 0; ok = t && T_SLOT(t) == T_SLOT(t0) && T_V(t) == T_V(t0) && T_C(t) == c; }
                        vtag[w[i + 2]] = ok ? TAG(T_SLOT(t0), T_V(t0), 4) : 0;
                    }
                    break;
                case OP_STORE: {
                    if (wc < 3) break;
                    const uint32_t ptr = w[i + 1], val = w[i + 2];
                    path p; if (path_of(&m, ptr, &p, 0)) { if (is_output_ptr(&m, ptr)) FAIL(ETR_TC_K_OUTPUT, "an output store through an unknown pointer"); break; }
                    uint32_t sc, pt; if (var_of(&m, p.root, &sc, &pt)) break;
                    if (sc == SC_FUNCTION) { if (p.n == 0) ltag[p.root] = val < m.bound ? vtag[val] : 0; else ltag[p.root] = 0; break; }
                    if (sc != SC_OUTPUT) break;
                    if (!in_entry) FAIL(ETR_TC_K_OUTPUT, "an output store outside the entry");
                    int c = 0; const int s = out_slot(&m, &p, &c);
                    if (s < 0) FAIL(ETR_TC_K_OUTPUT, "a store to an output that is not Position / a location");
                    const uint32_t t = val < m.bound ? vtag[val] : 0;
                    if (!t || (int)T_SLOT(t) != s || (int)T_C(t) != c) FAIL(ETR_TC_K_EMIT, "an output written with something else than the same input component");
                    const int nc = s == SLOT_POS ? 4 : need[s];
                    if (c == 4) { pend[s] = (1u << nc) - 1; for (int q = 0; q < 4; q++) pv[s][q] = (int8_t)T_V(t); }
                    else { if (c >= nc) FAIL(ETR_TC_K_EMIT, "a component past the output size"); pend[s] |= 1u << c; pv[s][c] = (int8_t)T_V(t); }
                    break;
                }
                case OP_COPYMEM: case OP_COPYMEMS:
                    if (wc >= 3 && is_output_ptr(&m, w[i + 1])) FAIL(ETR_TC_K_OUTPUT, "a memory copy into an output");
                    break;
                case OP_EMITSTREAM: case OP_ENDSTREAM: FAIL(ETR_TC_K_SHAPE, "stream emission");
                case OP_EMIT:
                    if (!in_entry || cur < 0) FAIL(ETR_TC_K_EMIT, "an emission outside the entry");
                    if (k >= 3) FAIL(ETR_TC_K_EMIT, "more than three vertices on a path");
                    for (int s = 0; s < NSLOT; s++) {
                        const int nc = s == SLOT_POS ? (need[s] ? 4 : 0) : need[s];
                        if (!nc) continue;
                        if (pend[s] != (1u << nc) - 1) FAIL(ETR_TC_K_EMIT, "an emission without every output written");
                        for (int q = 0; q < nc; q++) if (pv[s][q] != k) FAIL(ETR_TC_K_EMIT, "an emission of another vertex than its number");
                    }
                    memset(pend, 0, sizeof pend); k++;
                    break;
                case OP_ENDPRIM:
                    if (!in_entry || k != 3) FAIL(ETR_TC_K_EMIT, "EndPrimitive not after three vertices");
                    break;
                default: break;   // any other result keeps no tag (ids are defined once; arithmetic is not a pass-through)
            }
        }
        // the states along the branches: in / out 1 = nothing emitted, 2 = the triangle out (0 = not reached yet). Blocks come after their
        // dominators; a back edge reaching a block in another state than its first entry is refused (a loop around an emission).
        if (!nb) FAIL(ETR_TC_K_SPV, "an entry without blocks");
        bl[0].in = 1; bl[0].seen = 1;
        for (int it = 0, ch = 1; ch && it < 8; it++) {
            ch = 0;
            for (int b = 0; b < nb; b++) {
                if (!bl[b].seen) continue;
                if (bl[b].emits && bl[b].in != 1) FAIL(ETR_TC_K_EMIT, "a second triangle on a path");
                const uint8_t o = bl[b].emits ? 2 : bl[b].in;
                if (bl[b].out != o) { bl[b].out = o; ch = 1; }
                for (int q = 0; q < bl[b].nsucc; q++) {
                    const uint32_t sl = bl[b].succ[q]; const int t = sl < m.bound ? bix[sl] : -1;
                    if (t < 0) FAIL(ETR_TC_K_SPV, "a branch to an unknown block");
                    if (!bl[t].seen) { bl[t].seen = 1; bl[t].in = o; ch = 1; }
                    else if (bl[t].in != o) FAIL(ETR_TC_K_EMIT, "a block reached with and without the triangle");
                }
            }
        }
        for (int b = 0; b < nb; b++) if (bl[b].seen && bl[b].rets && bl[b].out != 2) FAIL(ETR_TC_K_EMIT, "a path returns without its triangle");
#undef FAIL
        free(bl); free(bix);
    }
    if (locs) *locs = outs;
out:
    free(ltag); free(vtag); spv_free(&m);
    return rc;
}

int etr_vkn_tricull_vs_outputs(const uint32_t *w, size_t n, uint32_t *locs, int *clip) {
    *locs = 0; *clip = 0;
    spv m; if (spv_open(&m, w, n)) return -1;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == OP_VAR && wc >= 4 && w[i + 3] == SC_OUTPUT) {
            const uint32_t id = w[i + 2];
            if (m.loc[id] >= 0 && m.loc[id] < 32) *locs |= 1u << m.loc[id];
        } else if ((op == OP_STORE || op == OP_COPYMEM || op == OP_COPYMEMS) && wc >= 3) {
            path p; if (path_of(&m, w[i + 1], &p, 0)) { if (is_output_ptr(&m, w[i + 1])) *clip = 1; continue; }   // (unknown: as if written)
            uint32_t sc, pt; if (var_of(&m, p.root, &sc, &pt) || sc != SC_OUTPUT) continue;
            if (m.bi[p.root] == BI_CLIP || m.bi[p.root] == BI_CULL) *clip = 1;
            else if (m.mclip[pt]) { if (p.n == 0 || p.idx[0] < 0 || (p.idx[0] < 8 && (m.mclip[pt] >> p.idx[0] & 1))) *clip = 1; }
        }
    }
    spv_free(&m);
    return 0;
}

// the Location -> type signature table of a stage's interface variables of one storage class
static int iface(const spv *m, uint32_t want_sc, uint64_t sig[32], uint32_t *mask, int *bad_builtin) {
    *mask = 0; if (bad_builtin) *bad_builtin = 0;
    for (size_t i = 5; i < m->n; i += m->w[i] >> 16) {
        if ((m->w[i] & 0xffff) != OP_VAR || (m->w[i] >> 16) < 4 || m->w[i + 3] != want_sc) continue;
        const uint32_t id = m->w[i + 2]; uint32_t sc, pt; if (var_of(m, id, &sc, &pt)) continue;
        const int8_t b = m->bi[id];
        if (bad_builtin && (b == BI_PRIMID || b == BI_LAYER || b == BI_VIEWPORT)) *bad_builtin = 1;
        if (m->loc[id] < 0) { if (b < 0 && m->mpos[pt] < 0 && op_of(m, pt) == OP_TSTRUCT && want_sc == SC_INPUT) return -1; continue; }   // a block input of the fragment stage: not followed
        if (m->loc[id] >= 32 || m->comp[id]) return -1;
        sig[m->loc[id]] = sig_of(m, pt, 0); *mask |= 1u << m->loc[id];
        if (!sig[m->loc[id]]) return -1;
    }
    return 0;
}
int etr_vkn_tricull_fs_iface(const uint32_t *vs, size_t nvs, const uint32_t *fs, size_t nfs, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    *why = "";
    spv a, b; if (spv_open(&a, vs, nvs)) { *why = "malformed vertex stage"; return ETR_TC_K_SPV; }
    if (spv_open(&b, fs, nfs)) { spv_free(&a); *why = "malformed fragment stage"; return ETR_TC_K_SPV; }
    uint64_t so[32] = {0}, si[32] = {0}; uint32_t mo = 0, mi = 0; int bad = 0, rc = ETR_TC_DROP;
    if (iface(&a, SC_OUTPUT, so, &mo, NULL) || iface(&b, SC_INPUT, si, &mi, &bad)) { rc = ETR_TC_K_FS; *why = "an interface variable that is not a plain located scalar / vector / array"; }
    else if (bad) { rc = ETR_TC_K_FS; *why = "the fragment stage reads PrimitiveId / Layer / ViewportIndex"; }
    else if (mi & ~mo) { rc = ETR_TC_K_FS; *why = "the fragment stage reads a location the vertex stage does not write"; }
    else for (int l = 0; l < 32; l++) if ((mi >> l & 1) && si[l] != so[l]) { rc = ETR_TC_K_FS; *why = "a location of another type in the vertex stage"; break; }
    spv_free(&a); spv_free(&b);
    return rc;
}

// ---------------------------------------------------------------- the records (fwd_direct)
enum { RB_DRAWELEMENTS_B = 0x328b0d0, RB_DRAWELEMENTSINDIRECT_A = 0x328b898 };
static const uint32_t k_sites[6] = {0x334d394, 0x334d7f4, 0x334db28, 0x334ddf8, 0x334e0f4, 0x334e5b8};   // RB_DrawModelSurfaces (loader.c gp_fwd_direct)
static int64_t bl_target(uint32_t word, uint64_t pc, int *is_bl) {   // bl / b imm26 -> target, else -1
    const uint32_t o = word & 0xfc000000u;
    if (o != 0x94000000u && o != 0x14000000u) return -1;
    if (is_bl) *is_bl = o == 0x94000000u;
    int64_t imm = (int64_t)(word & 0x03ffffffu); if (imm & 0x02000000) imm -= 0x04000000;
    return (int64_t)pc + imm * 4;
}
int etr_vkn_tricull_records_dead(const uint8_t *base, uint64_t text_end, int *other_callers) {
    if (other_callers) *other_callers = 0;
    if (!base || text_end < 0x334e5bc) return -1;
    int patched = 0, orig = 0;
    for (int k = 0; k < 6; k++) {
        uint32_t wd; memcpy(&wd, base + k_sites[k], 4); int bl = 0;
        const int64_t t = bl_target(wd, k_sites[k], &bl);
        if (bl && t == RB_DRAWELEMENTS_B) patched++; else if (bl && t == RB_DRAWELEMENTSINDIRECT_A) orig++;
    }
    if (orig) return 0;
    if (patched != 6) return -1;
    // no other bl / b into RB_DrawElementsIndirect_A anywhere in the text (GAMEPATCH 2.2: the six are its only callers)
    int others = 0;
    for (uint64_t pc = 0; pc + 4 <= text_end; pc += 4) {
        uint32_t wd; memcpy(&wd, base + pc, 4);
        if ((wd & 0x7c000000u) != 0x14000000u) continue;   // (bl and b share bits 26..30)
        if (bl_target(wd, pc, NULL) == RB_DRAWELEMENTSINDIRECT_A) others++;
    }
    if (other_callers) *other_callers = others;
    return others ? 0 : 1;
}

// ---------------------------------------------------------------- the draw path
static int g_mode = 1, g_dead = -1, g_others, g_inst, g_ab;
static _Atomic uint64_t c_bind, c_prog[ETR_TC_N], c_told[ETR_TC_N], c_dr_drop, c_dr_keep, c_ix_drop, c_ix_keep, c_ind_drop, c_ab_rec[2];
static _Atomic uint64_t w_dr_drop, w_dr_keep, w_ix_drop, w_ix_keep, w_frames0;
static const char *const k_why[ETR_TC_N] = {"no geometry stage", "dropped", "DM_VK_NATIVE_TRICULL=0", "the records are read (no fwd_direct) and no compute cull writes them",
                                            "not a triangle pass-through shape", "emission not proven unchanged", "an output not carried",
                                            "vertex stage writes clip / cull distances", "fragment stage interface", "malformed SPIR-V"};
static const char *const k_tags[VKN_MP_TAGS] = {"", "", "", "", "", "", "GS dropped", "GS kept"};
enum { TAG_DROP = 6, TAG_KEEP = 7, CTXN = 16 };
static struct { uint64_t serial; int gs; } g_rec[CTXN];   // mode 2: the class of each context's open recording (one recorder thread a context)
static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
uint64_t etr_vkn_frame_presents(void) __attribute__((weak));
void etr_vkn_gsdead_census(void) __attribute__((weak));   // [2.5 28.11] hle_etr_vkn_gsdead.c: its line rides on this one

void etr_vkn_tricull_install(const void *main_base, uint64_t text_end) {
    if (g_inst) return;
    g_inst = 1;
    g_mode = etr_vkn_pol_int(VKN_RB_TRICULL, "DM_VK_NATIVE_TRICULL", 1);   // [4.1] the table's default if (g_mode < 0 || g_mode > 2) g_mode = 1;
    g_dead = etr_vkn_tricull_records_dead((const uint8_t *)main_base, text_end, &g_others);
    g_ab = 0;
    if (g_mode == 2) {
        if (env_int("DM_VK_NATIVE_VIS_AB", 0)) { LOG(RED "[vkn] tricull [3.15]: DM_VK_NATIVE_TRICULL=2 needs DM_VK_NATIVE_VIS_AB unset (one class table): mode 1 instead"); g_mode = 1; }
        else { g_ab = 1; vkn_mprof_tag_names(k_tags); }
    }
    LOG("%s[vkn] tricull [3.15]: DM_VK_NATIVE_TRICULL=%d = %s; the DrawElementsIndirect records of the culling geometry shader are %s (RB_DrawModelSurfaces' six sites%s, "
        "other callers of RB_DrawElementsIndirect_A %d)", "", g_mode,
        g_mode == 0 ? "every stage in the pipeline (fast32)" : g_mode == 2 ? "A/B by frame: GS dropped (class 6) / kept (class 7)" : "the pass-through geometry stage left out",
        g_dead == 1 ? "dead - nobody reads them" : g_dead == 0 ? "READ: the geometry stage stays unless the compute cull writes them ([vkn] ncull [3.15б] line)" : "unknown (another build): the geometry stage stays",
        g_dead == 1 ? " call RB_DrawElements_B: fwd_direct" : g_dead == 0 ? " call RB_DrawElementsIndirect_A" : "", g_others);
}
int etr_vkn_tricull_mode(void) { return g_mode; }
int etr_vkn_tricull_records(void) { return g_dead; }   // [3.15б 27.11] hle_etr_vkn_ncull.c: our compute cull writes the records only when they are read
int etr_vkn_ncull_writer(void) __attribute__((weak));   // [3.15б 27.11] hle_etr_vkn_ncull.c: 1 = our kernel writes the records the shading pass reads

int etr_vkn_tricull_program(const uint32_t *const words[5], const size_t nw[5], uint64_t gs_key) {
    int v; const char *why = "";
    if (!words[3]) v = ETR_TC_NO_GS;
    else if (!g_mode) v = ETR_TC_K_MODE;
    else if (g_dead != 1 && !(g_dead == 0 && etr_vkn_ncull_writer && etr_vkn_ncull_writer())) v = ETR_TC_K_RECORDS;   // [3.15б] read, but written by our kernel: the stage may go
    else {
        uint32_t gl = 0; v = etr_vkn_tricull_gs_passthrough(words[3], nw[3], &gl, &why);
        if (v == ETR_TC_DROP) {
            uint32_t vl = 0; int clip = 0;
            if (!words[0] || etr_vkn_tricull_vs_outputs(words[0], nw[0], &vl, &clip)) { v = ETR_TC_K_SPV; why = "no / malformed vertex stage"; }
            else if (clip) { v = ETR_TC_K_VS; why = "ClipDistance / CullDistance stored"; }
            else if (words[4]) v = etr_vkn_tricull_fs_iface(words[0], nw[0], words[4], nw[4], &why);
        }
    }
    atomic_fetch_add_explicit(&c_prog[v], 1, RLX);
    if (v >= ETR_TC_K_SHAPE && !atomic_exchange_explicit(&c_told[v], 1, RLX))
        LOG(RED "[vkn] tricull [3.15]: the geometry stage %016llx stays in its pipelines: %s (%s); counted", (unsigned long long)gs_key, k_why[v], why);
    return v;
}
int etr_vkn_tricull_use_gs(int ctx, uint64_t serial) {
    if (!g_ab) return g_mode == 0;
    if (ctx < 0 || ctx >= CTXN) return 0;
    if (g_rec[ctx].serial != serial) {   // a new recording of ctx: its class by frame
        g_rec[ctx].serial = serial;
        const uint64_t p = etr_vkn_frame_presents ? etr_vkn_frame_presents() : serial;
        g_rec[ctx].gs = (int)(p & 1);
        atomic_fetch_add_explicit(&c_ab_rec[g_rec[ctx].gs], 1, RLX);
        vkn_mprof_rec_tag((uint32_t)ctx, g_rec[ctx].gs ? TAG_KEEP : TAG_DROP);
    }
    return g_rec[ctx].gs;
}
// [5.15ж 1.12] the draw counters per context (one recording thread a context: a plain load + store; were 2-3 atomic adds on one shared line a
// pre-pass draw from three threads); a context out of range - the shared ones. Read: the shared + every context's (tc_sum)
enum { TD_DR_DROP, TD_IX_DROP, TD_IND_DROP, TD_DR_KEEP, TD_IX_KEEP, TD_N, TD_CTX = 64 };
static struct { uint64_t v[TD_N]; } __attribute__((aligned(64))) g_td[TD_CTX];
static inline void td_add(int ctx, int k, uint64_t n) { __atomic_store_n(&g_td[ctx].v[k], __atomic_load_n(&g_td[ctx].v[k], __ATOMIC_RELAXED) + n, __ATOMIC_RELAXED); }
static uint64_t td_sum(int k) { uint64_t n = 0; for (int i = 0; i < TD_CTX; i++) n += __atomic_load_n(&g_td[i].v[k], __ATOMIC_RELAXED); return n; }
void etr_vkn_tricull_note_draw(int ctx, int dropped, uint32_t count, int indirect) {
    if (ctx >= 0 && ctx < TD_CTX) {
        if (dropped) { td_add(ctx, TD_DR_DROP, 1); td_add(ctx, TD_IX_DROP, count); if (indirect) td_add(ctx, TD_IND_DROP, 1); }
        else { td_add(ctx, TD_DR_KEEP, 1); td_add(ctx, TD_IX_KEEP, count); }
        return;
    }
    if (dropped) { atomic_fetch_add_explicit(&c_dr_drop, 1, RLX); atomic_fetch_add_explicit(&c_ix_drop, count, RLX); if (indirect) atomic_fetch_add_explicit(&c_ind_drop, 1, RLX); }
    else { atomic_fetch_add_explicit(&c_dr_keep, 1, RLX); atomic_fetch_add_explicit(&c_ix_keep, count, RLX); }
}
void etr_vkn_tricull_note_bindings(int n) { if (n > 0) atomic_fetch_add_explicit(&c_bind, (uint64_t)n, RLX); }
void etr_vkn_tricull_census(void) {
    if (!g_inst) return;
    if (etr_vkn_gsdead_census) etr_vkn_gsdead_census();
    static uint64_t last_pres;
    const uint64_t pres = etr_vkn_frame_presents ? etr_vkn_frame_presents() : 0, fr = pres > last_pres ? pres - last_pres : 0; last_pres = pres;
    const uint64_t dd = atomic_load(&c_dr_drop) + td_sum(TD_DR_DROP), dk = atomic_load(&c_dr_keep) + td_sum(TD_DR_KEEP), xd = atomic_load(&c_ix_drop) + td_sum(TD_IX_DROP),
                   xk = atomic_load(&c_ix_keep) + td_sum(TD_IX_KEEP);   // [5.15ж]
    const uint64_t ddd = dd - w_dr_drop, ddk = dk - w_dr_keep, dxd = xd - w_ix_drop, dxk = xk - w_ix_keep;
    w_dr_drop = dd; w_dr_keep = dk; w_ix_drop = xd; w_ix_keep = xk; (void)w_frames0;
    const double f = fr ? (double)fr : 1.0;
    LOG("%s[vkn] tricull/10s [3.15] (DM_VK_NATIVE_TRICULL=%d, records %s): programs with a geometry stage: dropped %llu, kept %llu (mode 0 %llu, records %llu, shape %llu, "
        "emission %llu, output %llu, clip %llu, fragment interface %llu, malformed %llu); draws of those a frame: without it %.1f (%.3f M indices), with it %.1f "
        "(%.3f M indices); since start without %llu (indirect %llu), with %llu; bindings of dropped stages left out of the set layouts %llu%s",
        g_mode && (atomic_load(&c_prog[ETR_TC_K_SHAPE]) || atomic_load(&c_prog[ETR_TC_K_EMIT]) || atomic_load(&c_prog[ETR_TC_K_OUTPUT]) || atomic_load(&c_prog[ETR_TC_K_SPV])) ? RED : "",
        g_mode, g_dead == 1 ? "dead" : g_dead == 0 ? "read" : "unknown",
        (unsigned long long)atomic_load(&c_prog[ETR_TC_DROP]),
        (unsigned long long)(atomic_load(&c_prog[ETR_TC_K_MODE]) + atomic_load(&c_prog[ETR_TC_K_RECORDS]) + atomic_load(&c_prog[ETR_TC_K_SHAPE]) + atomic_load(&c_prog[ETR_TC_K_EMIT]) +
                             atomic_load(&c_prog[ETR_TC_K_OUTPUT]) + atomic_load(&c_prog[ETR_TC_K_VS]) + atomic_load(&c_prog[ETR_TC_K_FS]) + atomic_load(&c_prog[ETR_TC_K_SPV])),
        (unsigned long long)atomic_load(&c_prog[ETR_TC_K_MODE]), (unsigned long long)atomic_load(&c_prog[ETR_TC_K_RECORDS]), (unsigned long long)atomic_load(&c_prog[ETR_TC_K_SHAPE]),
        (unsigned long long)atomic_load(&c_prog[ETR_TC_K_EMIT]), (unsigned long long)atomic_load(&c_prog[ETR_TC_K_OUTPUT]), (unsigned long long)atomic_load(&c_prog[ETR_TC_K_VS]),
        (unsigned long long)atomic_load(&c_prog[ETR_TC_K_FS]), (unsigned long long)atomic_load(&c_prog[ETR_TC_K_SPV]),
        (double)ddd / f, (double)dxd / f / 1e6, (double)ddk / f, (double)dxk / f / 1e6, (unsigned long long)dd, (unsigned long long)(atomic_load(&c_ind_drop) + td_sum(TD_IND_DROP)), (unsigned long long)dk, (unsigned long long)atomic_load(&c_bind),
        g_ab ? "; A/B recordings GS dropped / kept: see \"gpu by class/10s\" classes 6 / 7" : "");
}
uint64_t etr_vkn_tricull_stat(const char *nm) {
    static const struct { const char *n; _Atomic uint64_t *c; } t[] = {
        {"drop", &c_prog[ETR_TC_DROP]}, {"nogs", &c_prog[ETR_TC_NO_GS]}, {"k_mode", &c_prog[ETR_TC_K_MODE]}, {"k_records", &c_prog[ETR_TC_K_RECORDS]},
        {"k_shape", &c_prog[ETR_TC_K_SHAPE]}, {"k_emit", &c_prog[ETR_TC_K_EMIT]}, {"k_output", &c_prog[ETR_TC_K_OUTPUT]}, {"k_vs", &c_prog[ETR_TC_K_VS]},
        {"k_fs", &c_prog[ETR_TC_K_FS]}, {"k_spv", &c_prog[ETR_TC_K_SPV]}, {"draws_drop", &c_dr_drop}, {"draws_keep", &c_dr_keep}, {"idx_drop", &c_ix_drop},
        {"idx_keep", &c_ix_keep}, {"ab_drop", &c_ab_rec[0]}, {"ab_keep", &c_ab_rec[1]}, {"bindings", &c_bind}};
    static const struct { const char *n; int k; } d[] = {{"draws_drop", TD_DR_DROP}, {"draws_keep", TD_DR_KEEP}, {"idx_drop", TD_IX_DROP}, {"idx_keep", TD_IX_KEEP}, {"ind_drop", TD_IND_DROP}};   // [5.15ж]
    uint64_t extra = 0; for (unsigned i = 0; i < sizeof d / sizeof *d; i++) if (!strcmp(d[i].n, nm)) extra = td_sum(d[i].k);
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) if (!strcmp(t[i].n, nm)) return atomic_load(t[i].c) + extra;
    return extra;
}
void etr_vkn_tricull_test_reset(int mode, int records_dead) {
    g_inst = 1; g_mode = mode; g_dead = records_dead; g_ab = mode == 2; g_others = 0;
    for (int i = 0; i < ETR_TC_N; i++) { c_prog[i] = 0; c_told[i] = 0; }
    c_bind = c_dr_drop = c_dr_keep = c_ix_drop = c_ix_keep = c_ind_drop = c_ab_rec[0] = c_ab_rec[1] = 0;
    memset(g_td, 0, sizeof g_td);   // [5.15ж]
    w_dr_drop = w_dr_keep = w_ix_drop = w_ix_keep = 0;
    memset(g_rec, 0, sizeof g_rec);
}
#endif
