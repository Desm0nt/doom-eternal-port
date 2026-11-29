// [ETERNAL route B, step 4.8, 29.11] RelaxedPrecision on the colour-only float math of fragment modules (hle_etr_vkn_mp.h: the rules
// and why each is safe). Layout of the analysis (entry function only; the translator's registers are Function variables stored many
// times, so a variable is a node: its value is the union of everything stored into it):
//   1. graph   every value / variable node and its data inputs; the "sinks" that need full precision (coordinates, addresses,
//              comparisons, conversions, ...) and the colour output stores;
//   2. precise the backward closure from the sinks: nothing in it is ever 16-bit;
//   3. range   interval analysis (fixpoint over the function, widening to "unknown" after a few rounds): candidates = the decoratable
//              float operations outside the closure whose operands and result are bounded below fp16's range;
//   4. error   with the current set S, |v16 - v32| <= A + R|v| through every operation (16-bit ones add their rounding); an output over
//              the tolerance takes S off its backward cone; repeated until every output passes (fewer marks never add error);
//   5. islands connected parts of S smaller than min_island leave S;
//   6. emit    OpDecorate <id> RelaxedPrecision after the module's last annotation.
#include "hle_etr_vkn_mp.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <unordered_map>
#include <vector>

namespace {
enum : uint32_t {
    OpExtInstImport = 11, OpExtInst = 12, OpEntryPoint = 15, OpCapability = 17,
    OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypeVector = 23, OpTypePointer = 32,
    OpConstant = 43, OpConstantComposite = 44, OpConstantNull = 46,
    OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62,
    OpAccessChain = 65, OpInBoundsAccessChain = 66, OpPtrAccessChain = 67, OpDecorate = 71, OpMemberDecorate = 72,
    OpVectorExtractDynamic = 77, OpVectorInsertDynamic = 78, OpVectorShuffle = 79, OpCompositeConstruct = 80, OpCompositeExtract = 81,
    OpCompositeInsert = 82, OpCopyObject = 83,
    OpFNegate = 127, OpFAdd = 129, OpFSub = 131, OpFMul = 133, OpFDiv = 136, OpVectorTimesScalar = 142, OpDot = 148,
    OpSelect = 169, OpPhi = 245, OpLabel = 248,
    // GLSL.std.450
    GFAbs = 4, GExp2 = 29, GLog2 = 30, GSqrt = 31, GInverseSqrt = 32, GFMin = 37, GFMax = 40, GFClamp = 43, GFMix = 46, GFma = 50,
    GUnpackHalf2x16 = 62, GNMin = 79, GNMax = 80, GNClamp = 81,
    // storage classes / decorations / built-ins
    ScUniformConstant = 0, ScInput = 1, ScOutput = 3, ScPrivate = 6, ScFunction = 7,
    DecRelaxedPrecision = 0, DecBuiltIn = 11, DecLocation = 30, BuiltInFragDepth = 22, CapFloat16 = 9, ModelFragment = 4,
};
const double kHalfMax = 65504.0, kLim = 65000.0, kTiny = 1.0 / 16384.0;   // fp16 max; operand / result bound; 2^-14 (smallest normal)
const double kInf = INFINITY;

struct Iv { double lo = INFINITY, hi = -INFINITY; bool set() const { return lo <= hi; } };   // empty until set
inline Iv top() { Iv r; r.lo = -kInf; r.hi = kInf; return r; }
inline Iv pt(double a, double b) { Iv r; r.lo = std::min(a, b); r.hi = std::max(a, b); if (std::isnan(r.lo) || std::isnan(r.hi)) return top(); return r; }
inline Iv uni(const Iv &a, const Iv &b) { if (!a.set()) return b; if (!b.set()) return a; return pt(std::min(a.lo, b.lo), std::max(a.hi, b.hi)); }
inline double mag(const Iv &a) { return a.set() ? std::max(std::fabs(a.lo), std::fabs(a.hi)) : 0.0; }
inline double minmag(const Iv &a) { if (!a.set()) return 0.0; if (a.lo <= 0 && a.hi >= 0) return 0.0; return std::min(std::fabs(a.lo), std::fabs(a.hi)); }
inline bool nonneg(const Iv &a) { return a.set() && a.lo >= 0; }
inline bool nonpos(const Iv &a) { return a.set() && a.hi <= 0; }
inline double mulx(double a, double b) { if (a == 0 || b == 0) return 0; return a * b; }   // 0 * inf = 0 (an interval end, not a value)
Iv iadd(const Iv &a, const Iv &b) { if (!a.set() || !b.set()) return Iv(); return pt(a.lo + b.lo, a.hi + b.hi); }
Iv ineg(const Iv &a) { if (!a.set()) return a; return pt(-a.hi, -a.lo); }
Iv imul(const Iv &a, const Iv &b) {
    if (!a.set() || !b.set()) return Iv();
    const double p[4] = {mulx(a.lo, b.lo), mulx(a.lo, b.hi), mulx(a.hi, b.lo), mulx(a.hi, b.hi)};
    return pt(*std::min_element(p, p + 4), *std::max_element(p, p + 4));
}
Iv idiv(const Iv &a, const Iv &b) {
    if (!a.set() || !b.set()) return Iv();
    if (b.lo <= 0 && b.hi >= 0) return top();
    return imul(a, pt(1.0 / b.hi, 1.0 / b.lo));
}
Iv iabs(const Iv &a) { if (!a.set()) return a; if (a.lo >= 0) return a; if (a.hi <= 0) return ineg(a); return pt(0, std::max(-a.lo, a.hi)); }
Iv imin(const Iv &a, const Iv &b) { if (!a.set() || !b.set()) return Iv(); return pt(std::min(a.lo, b.lo), std::min(a.hi, b.hi)); }
Iv imax(const Iv &a, const Iv &b) { if (!a.set() || !b.set()) return Iv(); return pt(std::max(a.lo, b.lo), std::max(a.hi, b.hi)); }

// error bound |v16 - v32| <= a + r |v|
struct Er { double a = 0, r = 0; bool inf() const { return !std::isfinite(a) || !std::isfinite(r); } };
inline Er erinf() { Er e; e.a = kInf; e.r = kInf; return e; }
inline Er emax(const Er &x, const Er &y) { Er e; e.a = std::max(x.a, y.a); e.r = std::max(x.r, y.r); return e; }
// an error in relative form turned absolute over the interval (r |v| <= r mag)
inline double eabs(const Er &e, const Iv &v) { return e.a + mulx(e.r, mag(v)); }
Er eadd(const Er &x, const Iv &ix, const Er &y, const Iv &iy) {   // x + y
    Er e;
    if ((nonneg(ix) && nonneg(iy)) || (nonpos(ix) && nonpos(iy))) { e.a = x.a + y.a; e.r = std::max(x.r, y.r); }   // same sign: |x| + |y| = |x + y|
    else { e.a = eabs(x, ix) + eabs(y, iy); e.r = 0; }
    if (std::isnan(e.a)) e.a = kInf;
    return e;
}
Er emul(const Er &x, const Iv &ix, const Er &y, const Iv &iy) {
    Er e; e.r = x.r + y.r + x.r * y.r;
    e.a = mulx(x.a, mag(iy) * (1 + y.r)) + mulx(y.a, mag(ix) * (1 + x.r)) + x.a * y.a;
    if (std::isnan(e.a)) e.a = kInf;
    if (std::isnan(e.r)) e.r = kInf;
    return e;
}
Er ediv(const Er &x, const Iv &ix, const Er &y, const Iv &iy) {
    (void)ix; const double m = minmag(iy);
    if (y.a == 0 && y.r == 0) {   // exact divisor: the relative error of x stays, its absolute part grows by 1 / |y|
        Er e; e.r = x.r; e.a = x.a == 0 ? 0 : m > 0 ? x.a / m : kInf; return e;
    }
    if (!(m > 0)) return erinf();
    const double rho = y.r + y.a / m; if (!(rho < 0.5)) return erinf();
    Er e; e.r = (x.r + rho) / (1 - rho); e.a = x.a / (m * (1 - rho));
    return e;
}

bool no_result(uint32_t op) {   // (hle_etr_vkn_sh_spv.cpp's list + the string decorations, lifetime, module-processed)
    switch (op) {
    case 0: case 2: case 3: case 4: case 5: case 6: case 8: case 10: case 14: case 15: case 16: case 17: case 39: case 56: case 62: case 63: case 64:
    case 71: case 72: case 74: case 75: case 99: case 218: case 219: case 220: case 221: case 224: case 225: case 228: case 246: case 247: case 249:
    case 250: case 251: case 252: case 253: case 254: case 255: case 256: case 257: case 317: case 330: case 331: case 332: case 4416: case 5380:
    case 5632: case 5633: return true;
    default: return false;
    }
}
bool result_only(uint32_t op) { return (op >= 19 && op <= 38) || op == OpLabel || op == OpExtInstImport || op == 7 || op == 73 || op == 322; }

struct Node {
    uint32_t type = 0;            // result type (values) / pointee (variables)
    int def = -1;                 // instruction index
    uint8_t is_float = 0;         // a 32-bit float or int scalar / vector value (or a variable holding one): ints carry float bits across the
                                  // translator's merges (OpBitcast float -> int -> store / load -> OpBitcast int -> float); real integer math
                                  // makes its operands precise and its result unknown
    uint8_t var = 0;              // a Function / Private variable node
    uint8_t precise = 0, cand = 0, s16 = 0, src16 = 0;   // src16: an fp16-exact source (UnpackHalf2x16)
    Iv iv; Er er; uint8_t widen = 0;
};

thread_local FILE *t_dbg;   // etr_vkn_mp_debug_dump only

struct Ana {
    const uint32_t *w = nullptr; size_t n = 0; uint32_t bound = 0;
    std::vector<size_t> at;                 // word offset of each instruction
    std::vector<Node> nd;
    std::unordered_map<uint32_t, uint32_t> fconst_bits;   // float constant id -> bits
    std::vector<std::vector<uint32_t>> deps;   // node -> data inputs
    std::vector<uint32_t> sinks;            // values that must be precise
    std::vector<uint32_t> sink_op;          // the opcode (ExtInst: 0x10000 | number) that made each sink (census)
    struct Out { uint32_t val, loc; };
    std::unordered_map<uint32_t, uint32_t> var_loc;   // output variable -> Location
    std::vector<Out> outs;                  // colour output stores
    std::vector<size_t> body;               // instruction indexes of the entry function
    std::vector<uint8_t> is_out_var, is_builtin_out, ptr_sc;   // per id
    std::vector<uint32_t> root;             // pointer id -> root variable id
    std::vector<uint8_t> ld_top;            // a load that may read an unknown value (no store reaches it on a path / a call wrote it)
    struct Ld { size_t bi; uint32_t id, var; };
    std::vector<Ld> var_loads;              // loads of register variables (deps filled by reach())
    std::vector<std::pair<size_t, uint32_t>> call_args;   // (body position, variable) of a call's pointer argument
    uint32_t glsl = 0, entry = 0, model = 0xffffffff;
    bool has_rp = false, has_f16 = false, has_depth = false;
    size_t annot_end = 0;                   // instruction index after the last annotation
    etr_vkn_mp_cfg cfg{};

    uint32_t op(size_t i) const { return w[at[i]] & 0xffffu; }
    uint32_t cnt(size_t i) const { return w[at[i]] >> 16; }
    const uint32_t *ins(size_t i) const { return w + at[i]; }

    bool decode() {
        if (n < 5 || w[0] != 0x07230203u) return false;
        bound = w[3]; if (!bound || bound > (1u << 22)) return false;
        for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c || i + c > n) return false; at.push_back(i); i += c; }
        nd.assign(bound, Node()); deps.assign(bound, {}); is_out_var.assign(bound, 0); is_builtin_out.assign(bound, 0); ptr_sc.assign(bound, 0xff); root.assign(bound, 0);
        ld_top.assign(bound, 0);
        return true;
    }
    bool is_float_type(uint32_t t) const {
        if (!t || t >= bound || nd[t].def < 0) return false;
        const uint32_t *x = ins((size_t)nd[t].def); const uint32_t o = x[0] & 0xffff;
        if (o == OpTypeFloat) return x[2] == 32;
        if (o == OpTypeVector) return is_float_type(x[2]);
        return false;
    }
    bool is_num_type(uint32_t t) const {   // 32-bit float / int scalar or vector
        if (!t || t >= bound || nd[t].def < 0) return false;
        const uint32_t *x = ins((size_t)nd[t].def); const uint32_t o = x[0] & 0xffff;
        if (o == OpTypeFloat || o == OpTypeInt) return x[2] == 32;
        if (o == OpTypeVector) return is_num_type(x[2]);
        return false;
    }
    uint32_t ncomp(uint32_t t) const {
        if (!t || t >= bound || nd[t].def < 0) return 1;
        const uint32_t *x = ins((size_t)nd[t].def); return (x[0] & 0xffff) == OpTypeVector ? x[3] : 1;
    }
    static double half_round_err(uint32_t bits) {   // |c - fp16(c)| (round to nearest; beyond range = inf)
        float f; memcpy(&f, &bits, 4); const double c = f;
        if (!std::isfinite(c)) return kInf;
        const double a = std::fabs(c); if (a > kHalfMax) return kInf;
        if (a < kTiny) return a;   // flushed (denormal / zero)
        int e; std::frexp(a, &e);  // a = m 2^e, m in [0.5, 1)
        const double ulp = std::ldexp(1.0, e - 11);
        const double q = std::nearbyint(a / ulp) * ulp;
        return std::fabs(q - a);
    }
    bool build();
    bool reach();
    void close_precise();
    void ranges();
    void errors();
    bool cut_outputs(etr_vkn_mp_stats *st);
    void islands(etr_vkn_mp_stats *st);
    int kind_of(size_t i) const;
    bool decoratable(size_t i) const;
    std::vector<uint32_t> fops(size_t i) const;   // the float value operands of instruction i (decoratable kinds)
};

int Ana::kind_of(size_t i) const {
    const uint32_t o = op(i);
    switch (o) {
    case OpFAdd: case OpFSub: return ETR_MP_K_ADD;
    case OpFMul: case OpVectorTimesScalar: return ETR_MP_K_MUL;
    case OpFDiv: return ETR_MP_K_DIV;
    case OpFNegate: return ETR_MP_K_ABSNEG;
    case OpDot: return ETR_MP_K_DOT;
    case OpExtInst: {
        const uint32_t *x = ins(i); if (x[3] != glsl) return -1;
        switch (x[4]) {
        case GFAbs: return ETR_MP_K_ABSNEG;
        case GExp2: case GLog2: return ETR_MP_K_EXPLOG;
        case GSqrt: case GInverseSqrt: return ETR_MP_K_SQRT;
        case GFMin: case GFMax: case GFClamp: case GNMin: case GNMax: case GNClamp: return ETR_MP_K_MINMAX;
        case GFma: case GFMix: return ETR_MP_K_FMA;
        default: return -1;
        }
    }
    default: return -1;
    }
}
bool Ana::decoratable(size_t i) const { const uint32_t *x = ins(i); return kind_of(i) >= 0 && cnt(i) >= 4 && is_float_type(x[1]); }
std::vector<uint32_t> Ana::fops(size_t i) const {
    std::vector<uint32_t> r; const uint32_t *x = ins(i); const uint32_t c = cnt(i);
    const size_t first = op(i) == OpExtInst ? 5 : 3;
    for (size_t k = first; k < c; k++) r.push_back(x[k]);
    return r;
}

bool Ana::build() {
    // module scope
    uint32_t entry_model = 0xffffffff; bool in_entry = false; size_t last_annot = 0; bool seen_annot = false;
    for (size_t i = 0; i < at.size(); i++) {
        const uint32_t *x = ins(i); const uint32_t o = op(i), c = cnt(i);
        if (o == OpCapability && c >= 2 && x[1] == CapFloat16) has_f16 = true;
        if (o == OpExtInstImport && c >= 3 && !memcmp(&x[2], "GLSL.std.450", 12)) glsl = x[1];
        if (o == OpEntryPoint && c >= 3 && !entry) { entry_model = x[1]; entry = x[2]; }
        if (o == OpDecorate || o == OpMemberDecorate || (o >= 73 && o <= 75) || o == 332 || o == 5632 || o == 5633) { last_annot = i; seen_annot = true; }
        if (o == OpDecorate && c >= 3 && x[2] == DecRelaxedPrecision) has_rp = true;
        if (o == OpMemberDecorate && c >= 4 && x[3] == DecRelaxedPrecision) has_rp = true;
        if (o == OpDecorate && c >= 4 && x[2] == DecBuiltIn && x[1] < bound) { is_builtin_out[x[1]] = 1; if (x[3] == BuiltInFragDepth) has_depth = true; }
        if (o == OpDecorate && c >= 4 && x[2] == DecLocation && x[1] < bound) { is_out_var[x[1]] |= 2; var_loc[x[1]] = x[3]; }   // has a location (decided with the storage class below)
        // result ids / types
        if (o == OpFunction) in_entry = c >= 3 && x[2] == entry;
        if (o == OpFunctionEnd) in_entry = false;
        if (in_entry && o != OpFunction && o != OpFunctionEnd) body.push_back(i);
        uint32_t rid = 0, rty = 0;
        if (result_only(o)) { if (c >= 2) rid = x[1]; }
        else if (!no_result(o) && c >= 3) { rty = x[1]; rid = x[2]; }
        if (rid && rid < bound) { nd[rid].def = (int)i; nd[rid].type = rty; }
        if (o == OpVariable && c >= 4 && x[2] < bound) ptr_sc[x[2]] = (uint8_t)x[3];
    }
    model = entry_model;
    annot_end = seen_annot ? last_annot + 1 : 0;
    if (!annot_end) {   // no annotation at all: before the first type / constant
        for (size_t i = 0; i < at.size(); i++) { const uint32_t o = op(i); if ((o >= OpTypeVoid && o <= 39) || (o >= 41 && o <= 52) || o == OpVariable) { annot_end = i; break; } }
    }
    for (uint32_t id = 1; id < bound; id++) {
        Node &v = nd[id]; if (v.def < 0) continue;
        const uint32_t o = op((size_t)v.def);
        if (o == OpVariable) {
            // pointee
            const uint32_t pt_t = v.type; uint32_t pointee = 0;
            if (pt_t < bound && nd[pt_t].def >= 0 && op((size_t)nd[pt_t].def) == OpTypePointer) pointee = ins((size_t)nd[pt_t].def)[3];
            v.type = pointee; root[id] = id;
            if (ptr_sc[id] == ScFunction || ptr_sc[id] == ScPrivate) { v.var = 1; v.is_float = is_num_type(pointee); }
            if (ptr_sc[id] == ScOutput) is_out_var[id] |= 1;
        } else v.is_float = is_num_type(v.type);
    }
    // constants: exact intervals
    for (uint32_t id = 1; id < bound; id++) {
        Node &v = nd[id]; if (v.def < 0 || !v.is_float) continue;
        const uint32_t *x = ins((size_t)v.def); const uint32_t o = x[0] & 0xffff;
        if (o == OpConstant && (x[0] >> 16) == 4) {   // (an int constant: the float its bits are, as a bit cast would read it)
            float f; memcpy(&f, &x[3], 4); v.iv = std::isfinite(f) ? pt(f, f) : top(); if (is_float_type(v.type)) fconst_bits[id] = x[3];
        }
        if (o == OpConstantNull) v.iv = pt(0, 0);
    }
    for (uint32_t id = 1; id < bound; id++) {   // composites of constants (in order of definition: constituents come first)
        Node &v = nd[id]; if (v.def < 0 || !v.is_float) continue;
        const uint32_t *x = ins((size_t)v.def);
        if ((x[0] & 0xffff) == OpConstantComposite) { Iv r; for (uint32_t k = 3; k < (x[0] >> 16); k++) if (x[k] < bound) r = uni(r, nd[x[k]].iv); v.iv = r.set() ? r : top(); }
    }
    if (model != ModelFragment) return true;
    // the entry function: graph and sinks
    uint32_t cur_op = 0;
    auto sink = [&](uint32_t id) { if (id && id < bound) { sinks.push_back(id); sink_op.push_back(cur_op); } };
    auto rootof = [&](uint32_t p) -> uint32_t { return p < bound ? root[p] : 0; };
    for (size_t bi = 0; bi < body.size(); bi++) {
        const size_t i = body[bi]; const uint32_t *x = ins(i); const uint32_t o = op(i), c = cnt(i);
        cur_op = o == OpExtInst && c >= 5 ? 0x10000u | x[4] : o;
        switch (o) {
        case OpVariable: break;
        case OpLabel: case 246: case 247: case 249: case 252: case 253: case 255: case 4416: case 5380: break;   // structure, kill / return
        case 250: if (c >= 2) sink(x[1]); break;   // the branch condition
        case 251: if (c >= 2) sink(x[1]); break;   // switch selector
        case 254: if (c >= 2) sink(x[1]); break;   // return value (not in an entry point)
        case OpAccessChain: case OpInBoundsAccessChain: case OpPtrAccessChain:
            if (c >= 4) { if (x[2] < bound) root[x[2]] = rootof(x[3]); for (uint32_t k = 4; k < c; k++) sink(x[k]); }
            break;
        case OpLoad:
            if (c >= 4 && x[2] < bound) {
                const uint32_t r = rootof(x[3]);
                if (r && nd[r].var) var_loads.push_back({bi, x[2], r});   // its deps: the stores that reach it (reach())
                // else: a source (input, uniform, buffer, image handle): interval top unless decided below
            }
            break;
        case OpStore:
            if (c >= 3) {
                const uint32_t r = rootof(x[1]);
                if (r && nd[r].var) {}   // (reach())
                else if (r && (is_out_var[r] & 1) && !is_builtin_out[r] && (is_out_var[r] & 2) && x[2] < bound && is_float_type(nd[x[2]].type)) outs.push_back({x[2], var_loc.count(r) ? var_loc[r] : 0u});
                else sink(x[2]);   // FragDepth / SampleMask / a buffer / an integer output / unknown pointer
            }
            break;
        case OpFunctionCall:
            for (uint32_t k = 4; k < c; k++) {
                const uint32_t r = rootof(x[k]);
                if (r && nd[r].var) call_args.push_back({bi, r});   // the callee reads it (precise) and may write it (unknown after): reach()
                else sink(x[k]);
            }
            break;
        case OpCopyObject: case OpCompositeConstruct: case OpCompositeExtract: case OpCompositeInsert: case OpVectorShuffle:
            if (c >= 4 && x[2] < bound) {
                const uint32_t last = o == OpCompositeExtract ? 4 : o == OpCompositeInsert ? 5 : o == OpVectorShuffle ? 5 : c;
                for (uint32_t k = 3; k < c && k < last; k++) deps[x[2]].push_back(x[k]);
            }
            break;
        case OpVectorExtractDynamic: if (c >= 5 && x[2] < bound) { deps[x[2]].push_back(x[3]); sink(x[4]); } break;
        case 124: if (c >= 4 && x[2] < bound) deps[x[2]].push_back(x[3]); break;   // OpBitcast: the bits travel (see Node.is_float)
        case OpVectorInsertDynamic: if (c >= 6 && x[2] < bound) { deps[x[2]].push_back(x[3]); deps[x[2]].push_back(x[4]); sink(x[5]); } break;
        case OpSelect: if (c >= 6 && x[2] < bound) { sink(x[3]); deps[x[2]].push_back(x[4]); deps[x[2]].push_back(x[5]); } break;
        case OpPhi: if (x[2] < bound) for (uint32_t k = 3; k + 1 < c; k += 2) deps[x[2]].push_back(x[k]); break;
        default:
            if (decoratable(i)) { for (uint32_t a : fops(i)) deps[x[2]].push_back(a); }
            else if (o == OpExtInst && c >= 5 && x[3] == glsl && x[4] == GUnpackHalf2x16 && x[2] < bound) { sink(x[5]); nd[x[2]].src16 = 1; }
            else {
                // anything else: its operands are precise (conversions, bit casts, comparisons, image operations, derivatives,
                // discontinuous / trigonometric functions, packing, subgroup operations, atomics, integer math, ...); its result a source
                const bool has_res = !no_result(o) && !result_only(o) && c >= 3;
                for (uint32_t k = has_res ? 3 : 1; k < c; k++) {
                    if (o == OpExtInst && (k == 3 || k == 4)) continue;   // set, instruction number
                    if (x[k] < bound && nd[x[k]].def >= 0) sink(x[k]);    // ids only (literals of the image operands mask etc. are not defined ids)
                }
            }
        }
    }
    return reach();
}

// Reaching stores of the register variables. A variable stored once (the translator's usual register) reads that value at every load
// (a load before the store in program order is a loop-carried read of the same store, or undefined in the module itself); the others
// (stored in several places - the int "phi" registers of the merges - , through access chains, or passed to a call) get the classic
// forward dataflow over the function's blocks: at a load, every store that reaches it on some path; "no store on some path" or "a call
// may have written it" = an unknown value (ld_top).
bool Ana::reach() {
    const uint32_t TOPD = 0xffffffffu;
    std::unordered_map<uint32_t, uint32_t> nstore, single;
    std::vector<uint8_t> multi(bound, 0);
    for (size_t bi = 0; bi < body.size(); bi++) {
        const size_t i = body[bi]; const uint32_t *x = ins(i);
        if (op(i) != OpStore || cnt(i) < 3 || x[1] >= bound) continue;
        const uint32_t r = root[x[1]]; if (!r || !nd[r].var) continue;
        if (++nstore[r] > 1 || x[1] != r) multi[r] = 1;
        single[r] = x[2];
    }
    for (auto &ca : call_args) multi[ca.second] = 1;
    bool any_multi = false;
    for (auto &l : var_loads) {
        if (multi[l.var]) { any_multi = true; continue; }
        auto it = single.find(l.var);
        if (it == single.end()) ld_top[l.id] = 1; else deps[l.id].push_back(it->second);
    }
    if (!any_multi && call_args.empty()) return true;
    // blocks of the body
    std::vector<size_t> bstart; std::unordered_map<uint32_t, size_t> blk_of_label;
    for (size_t bi = 0; bi < body.size(); bi++) if (op(body[bi]) == OpLabel) { blk_of_label[ins(body[bi])[1]] = bstart.size(); bstart.push_back(bi); }
    if (bstart.empty()) return false;
    const size_t nb = bstart.size();
    std::vector<std::vector<size_t>> pred(nb);
    for (size_t b = 0; b < nb; b++) {
        const size_t e = b + 1 < nb ? bstart[b + 1] : body.size();
        const size_t ti = body[e - 1]; const uint32_t *x = ins(ti); const uint32_t o = op(ti), c = cnt(ti);
        auto add = [&](uint32_t lab) { auto it = blk_of_label.find(lab); if (it != blk_of_label.end()) pred[it->second].push_back(b); };
        if (o == 249 && c >= 2) add(x[1]);
        else if (o == 250 && c >= 4) { add(x[2]); add(x[3]); }
        else if (o == 251 && c >= 3) { add(x[2]); for (uint32_t k = 4; k < c; k += 2) add(x[k]); }   // (32-bit selector: literal, label pairs)
    }
    typedef std::unordered_map<uint32_t, std::vector<uint32_t>> State;   // multi variable -> reaching stored values (TOPD = unknown)
    auto merge_into = [&](std::vector<uint32_t> &d, const std::vector<uint32_t> &src) {
        for (uint32_t v : src) if (std::find(d.begin(), d.end(), v) == d.end()) d.push_back(v);
    };
    const std::vector<uint32_t> topv{TOPD};
    std::vector<State> out(nb); std::vector<uint8_t> done(nb, 0);
    std::unordered_map<size_t, std::vector<uint32_t>> at_load;   // body position of a multi load -> its reaching values
    std::vector<std::vector<uint32_t>> at_call(call_args.size());
    std::unordered_map<size_t, std::vector<size_t>> calls_at;    // body position -> indexes into call_args
    for (size_t k = 0; k < call_args.size(); k++) calls_at[call_args[k].first].push_back(k);
    bool changed = true; int iter = 0;
    while (changed) {
        if (++iter > 64) return false;
        changed = false;
        for (size_t b = 0; b < nb; b++) {
            State st; bool first = true;
            for (size_t p : pred[b]) {
                if (!done[p]) continue;
                if (first) { st = out[p]; first = false; continue; }
                // a variable missing on one side had no store there: unknown
                for (auto &kv : st) if (!out[p].count(kv.first)) merge_into(kv.second, topv);
                for (auto &kv : out[p]) {
                    auto it = st.find(kv.first);
                    if (it == st.end()) { std::vector<uint32_t> d(topv); merge_into(d, kv.second); st[kv.first] = d; }
                    else merge_into(it->second, kv.second);
                }
            }
            const size_t e = b + 1 < nb ? bstart[b + 1] : body.size();
            for (size_t bi = bstart[b]; bi < e; bi++) {
                const size_t i = body[bi]; const uint32_t *x = ins(i); const uint32_t o = op(i), c = cnt(i);
                if (o == OpStore && c >= 3 && x[1] < bound) {
                    const uint32_t r = root[x[1]]; if (!r || !nd[r].var || !multi[r]) continue;
                    if (x[1] == r) st[r] = std::vector<uint32_t>{x[2]};
                    else { auto it = st.find(r); if (it == st.end()) st[r] = std::vector<uint32_t>{TOPD, x[2]}; else merge_into(it->second, std::vector<uint32_t>{x[2]}); }
                } else if (o == OpLoad && c >= 4 && x[3] < bound) {
                    const uint32_t r = root[x[3]]; if (!r || !nd[r].var || !multi[r]) continue;
                    auto it = st.find(r); std::vector<uint32_t> &d = at_load[bi];
                    merge_into(d, it == st.end() ? topv : it->second);
                } else if (o == OpFunctionCall) {
                    auto ct = calls_at.find(bi); if (ct == calls_at.end()) continue;
                    for (size_t k : ct->second) {
                        const uint32_t r = call_args[k].second; auto it = st.find(r);
                        merge_into(at_call[k], it == st.end() ? topv : it->second);
                        if (it == st.end()) st[r] = topv; else merge_into(it->second, topv);
                    }
                }
            }
            if (!done[b] || st != out[b]) { out[b] = std::move(st); done[b] = 1; changed = true; }
        }
    }
    for (auto &l : var_loads) {
        if (!multi[l.var]) continue;
        auto it = at_load.find(l.bi);
        if (it == at_load.end()) { ld_top[l.id] = 1; continue; }   // an unreachable block
        for (uint32_t v : it->second) { if (v == TOPD) ld_top[l.id] = 1; else deps[l.id].push_back(v); }
    }
    for (size_t k = 0; k < call_args.size(); k++) for (uint32_t v : at_call[k]) if (v != TOPD) { sinks.push_back(v); sink_op.push_back(OpFunctionCall); }
    return true;
}

void Ana::close_precise() {
    std::vector<uint32_t> st(sinks);
    while (!st.empty()) {
        const uint32_t id = st.back(); st.pop_back();
        if (id >= bound || nd[id].precise) continue;
        nd[id].precise = 1;
        for (uint32_t d : deps[id]) if (d < bound && !nd[d].precise) st.push_back(d);
    }
}

// the interval of a source value (a load of something that is not a register variable, an image operation, any non-arithmetic result)
Iv source_iv(const Ana &a, size_t i) {
    const uint32_t o = a.op(i);
    if (o == 89 || o == 90 || o == 93 || o == 94 || o == 97) return pt(0, 1);   // dref: comparison results, filtered
    if (o == 87 || o == 88 || o == 91 || o == 92 || o == 95 || o == 96) {
        switch (a.cfg.tex) { case ETR_MP_TEX_HALF: return pt(-kHalfMax, kHalfMax); case ETR_MP_TEX_UNIT: return pt(0, 1); default: return top(); }
    }
    if (a.cfg.assume_mag > 0) return pt(a.cfg.assume_nonneg ? 0 : -a.cfg.assume_mag, a.cfg.assume_mag);   // (host census only)
    return top();
}

void Ana::ranges() {
    // values defined outside the body that are not constants (undefs, other functions' parameters): unknown from the start
    for (uint32_t id = 1; id < bound; id++) if (nd[id].is_float && !nd[id].var && !nd[id].iv.set() && nd[id].def >= 0) {
        const uint32_t o = op((size_t)nd[id].def); if (o == 1 || o == OpFunctionParameter || !std::binary_search(body.begin(), body.end(), (size_t)nd[id].def)) nd[id].iv = top();
    }
    // fixpoint over the body; widening to top after 8 rounds for what still moves
    for (int round = 0; round < 24; round++) {
        bool changed = false;
        auto upd = [&](uint32_t id, const Iv &v) {
            Node &q = nd[id];
            Iv nv = q.widen ? top() : uni(q.iv, v.set() ? v : Iv());
            if (!v.set() && !q.iv.set()) return;
            if (nv.lo != q.iv.lo || nv.hi != q.iv.hi) {
                if (round >= 8) { nv = top(); q.widen = 1; }
                q.iv = nv; changed = true;
            }
        };
        for (size_t i : body) {
            const uint32_t *x = ins(i); const uint32_t o = op(i), c = cnt(i);
            if (o == OpStore) continue;
            if (c < 3 || x[2] >= bound || nd[x[2]].def != (int)i) continue;
            Node &v = nd[x[2]]; if (!v.is_float) continue;
            auto I = [&](uint32_t id) -> Iv { if (id >= bound) return top(); const Iv &q = nd[id].iv; return q.set() ? q : Iv(); };
            Iv r;
            if (o == OpLoad) {
                const uint32_t rt = c >= 4 && x[3] < bound ? root[x[3]] : 0;
                if (rt && nd[rt].var) {
                    if (ld_top[x[2]]) r = top();
                    else for (uint32_t d : deps[x[2]]) { const Iv q = I(d); if (q.set()) r = uni(r, q); }
                } else r = source_iv(*this, i);
            }
            else if (o == OpCopyObject || o == OpCompositeExtract || o == OpVectorExtractDynamic || o == 124) r = I(x[3]);
            else if (o == OpCompositeConstruct) { for (uint32_t k = 3; k < c; k++) { const Iv q = I(x[k]); if (!q.set()) { r = Iv(); break; } r = uni(r, q); } }
            else if (o == OpCompositeInsert || o == OpVectorShuffle || o == OpVectorInsertDynamic) { const Iv p = I(x[3]), q = I(x[4]); r = p.set() && q.set() ? uni(p, q) : Iv(); }
            else if (o == OpSelect) { const Iv p = I(x[4]), q = I(x[5]); r = p.set() && q.set() ? uni(p, q) : (p.set() ? p : q); }
            else if (o == OpPhi) { for (uint32_t k = 3; k + 1 < c; k += 2) r = uni(r, I(x[k])); }
            else if (v.src16) r = pt(-kHalfMax, kHalfMax);
            else if (decoratable(i)) {
                switch (o) {
                case OpFNegate: r = ineg(I(x[3])); break;
                case OpFAdd: r = iadd(I(x[3]), I(x[4])); break;
                case OpFSub: r = iadd(I(x[3]), ineg(I(x[4]))); break;
                case OpFMul: case OpVectorTimesScalar: r = imul(I(x[3]), I(x[4])); break;
                case OpFDiv: r = idiv(I(x[3]), I(x[4])); break;
                case OpDot: { const Iv p = imul(I(x[3]), I(x[4])); const uint32_t k = ncomp(nd[x[3]].type); r = p.set() ? pt(mulx(p.lo, k), mulx(p.hi, k)) : Iv(); break; }
                default: {
                    const uint32_t e = x[4]; const Iv A = I(x[5]), B = c > 6 ? I(x[6]) : Iv(), C = c > 7 ? I(x[7]) : Iv();
                    switch (e) {
                    case GFAbs: r = iabs(A); break;
                    case GExp2: r = A.set() ? pt(std::exp2(A.lo), std::exp2(A.hi)) : Iv(); break;
                    case GLog2: r = !A.set() ? Iv() : A.lo > 0 ? pt(std::log2(A.lo), std::log2(A.hi)) : top(); break;
                    case GSqrt: r = !A.set() ? Iv() : A.hi < 0 ? top() : pt(std::sqrt(std::max(0.0, A.lo)), std::sqrt(A.hi)); break;
                    case GInverseSqrt: r = !A.set() ? Iv() : A.lo > 0 ? pt(1 / std::sqrt(A.hi), 1 / std::sqrt(A.lo)) : top(); break;
                    case GFMin: case GNMin: r = imin(A, B); break;
                    case GFMax: case GNMax: r = imax(A, B); break;
                    case GFClamp: case GNClamp: r = imin(imax(A, B), C); break;
                    case GFma: r = iadd(imul(A, B), C); break;
                    case GFMix: r = (A.set() && B.set() && C.set()) ? iadd(imul(A, iadd(pt(1, 1), ineg(C))), imul(B, C)) : Iv(); break;
                    default: r = top();
                    }
                }
                }
            } else r = source_iv(*this, i);
            upd(x[2], r);
        }
        if (!changed) break;
        if (round == 23) for (uint32_t id = 1; id < bound; id++) if (nd[id].is_float && !nd[id].iv.set()) nd[id].iv = top();
    }
    for (uint32_t id = 1; id < bound; id++) if (nd[id].is_float && !nd[id].iv.set()) nd[id].iv = top();
}

// fp16 rounding of a value with error e over interval v: relative u, flush to zero below 2^-14
inline Er round16(const Er &e, const Iv &v, const etr_vkn_mp_cfg &cfg) {
    const double u = 1.0 / 2048.0;   // round to nearest even (Turnip: shaderRoundingModeRTEFloat16; Mali / Adreno stock round to nearest too)
    Er r; r.r = e.r + u + e.r * u; r.a = e.a * (1 + u);
    if (cfg.ftz && minmag(v) < 2 * kTiny) r.a += kTiny;
    else if (!cfg.ftz && minmag(v) < 2 * kTiny) r.a += kTiny / 1024.0;   // denormal step
    if (mag(v) * (1 + r.r) + r.a > kHalfMax) return erinf();   // overflow possible
    return r;
}

void Ana::errors() {
    for (uint32_t id = 1; id < bound; id++) { nd[id].er = Er(); }
    std::vector<uint8_t> wid(bound, 0);
    for (uint32_t id = 1; id < bound; id++) if (nd[id].var && nd[id].widen) wid[id] = 1;   // (a call's variable: precise, error 0)
    for (int round = 0; round < 24; round++) {
        bool changed = false;
        auto upd = [&](uint32_t id, const Er &e) {
            Node &q = nd[id]; Er ne = emax(q.er, e);
            if (std::isnan(ne.a)) ne.a = kInf;
            if (std::isnan(ne.r)) ne.r = kInf;
            if (ne.a != q.er.a || ne.r != q.er.r) { if (round >= 8) ne = erinf(); q.er = ne; changed = true; }
        };
        for (size_t i : body) {
            const uint32_t *x = ins(i); const uint32_t o = op(i), c = cnt(i);
            if (o == OpStore) continue;
            if (c < 3 || x[2] >= bound || nd[x[2]].def != (int)i) continue;
            Node &v = nd[x[2]]; if (!v.is_float) continue;
            auto E = [&](uint32_t id) -> Er { return id < bound ? nd[id].er : erinf(); };
            auto I = [&](uint32_t id) -> const Iv & { static const Iv t = top(); return id < bound ? nd[id].iv : t; };
            Er r;
            if (o == OpLoad) { for (uint32_t d : deps[x[2]]) r = emax(r, E(d)); }   // (a register's reaching values; a source: exact)
            else if (o == OpCopyObject || o == OpCompositeExtract || o == OpVectorExtractDynamic || o == 124) r = E(x[3]);
            else if (o == OpCompositeConstruct) { for (uint32_t k = 3; k < c; k++) r = emax(r, E(x[k])); }
            else if (o == OpCompositeInsert || o == OpVectorShuffle || o == OpVectorInsertDynamic) r = emax(E(x[3]), E(x[4]));
            else if (o == OpSelect) r = emax(E(x[4]), E(x[5]));
            else if (o == OpPhi) { for (uint32_t k = 3; k + 1 < c; k += 2) r = emax(r, E(x[k])); }
            else if (decoratable(i) && !v.precise) {
                bool clean = !v.s16;   // an fp32 operation of exact operands is exact (whatever its range)
                for (uint32_t q : fops(i)) if (q >= bound || nd[q].er.a != 0 || nd[q].er.r != 0) clean = false;
                if (clean) { upd(x[2], Er()); continue; }
                // operand errors (16-bit: converted down unless already 16-bit; constants by their exact rounding)
                std::vector<uint32_t> a = fops(i); std::vector<Er> ea(a.size());
                for (size_t k = 0; k < a.size(); k++) {
                    ea[k] = E(a[k]);
                    if (v.s16 && a[k] < bound && !nd[a[k]].s16) {
                        auto f = fconst_bits.find(a[k]);
                        if (f != fconst_bits.end()) {   // a constant: its own rounding, relative (or absolute when it flushes)
                            const double ce = half_round_err(f->second), cm = mag(I(a[k]));
                            if (!std::isfinite(ce)) ea[k] = erinf();
                            else if (cm >= kTiny) ea[k].r += ce / cm; else ea[k].a += ce;
                        }
                        else if (!nd[a[k]].src16) ea[k] = round16(ea[k], I(a[k]), cfg);
                    }
                }
                auto A_ = [&](size_t k) -> const Er & { static const Er z; return k < ea.size() ? ea[k] : z; };
                auto IA = [&](size_t k) -> const Iv & { static const Iv t = top(); return k < a.size() ? I(a[k]) : t; };
                switch (o) {
                case OpFNegate: r = A_(0); break;
                case OpFAdd: r = eadd(A_(0), IA(0), A_(1), IA(1)); break;
                case OpFSub: r = eadd(A_(0), IA(0), A_(1), ineg(IA(1))); break;
                case OpFMul: case OpVectorTimesScalar: r = emul(A_(0), IA(0), A_(1), IA(1)); break;
                case OpFDiv: r = ediv(A_(0), IA(0), A_(1), IA(1)); break;
                case OpDot: {
                    const Er p = emul(A_(0), IA(0), A_(1), IA(1)); const Iv pi = imul(IA(0), IA(1)); const uint32_t k = ncomp(nd[a[0]].type);
                    r = p; Iv acc = pi; for (uint32_t q = 1; q < k; q++) { r = eadd(r, acc, p, pi); acc = iadd(acc, pi); }
                    break;
                }
                default: {
                    const uint32_t e = x[4];
                    switch (e) {
                    case GFAbs: r = A_(0); break;
                    case GExp2: { const double eps = eabs(A_(0), IA(0)); r.r = std::isfinite(eps) && eps < 1 ? std::exp2(eps) - 1 : kInf; r.a = 0; break; }
                    case GLog2: { const double m = minmag(IA(0)); if (!(m > 0) || IA(0).lo <= 0) { r = erinf(); break; } const double rho = A_(0).r + A_(0).a / m;
                                  r.a = rho < 0.5 ? -std::log2(1 - rho) : kInf; r.r = 0; break; }
                    case GSqrt: r.r = A_(0).r / 2; r.a = std::sqrt(A_(0).a); break;
                    case GInverseSqrt: { const double m = minmag(IA(0)); if (!(m > 0)) { r = erinf(); break; } const double rho = A_(0).r + A_(0).a / m;
                                         r.r = rho < 0.5 ? 1 / std::sqrt(1 - rho) - 1 : kInf; r.a = 0; break; }
                    case GFMin: case GFMax: case GNMin: case GNMax: r.a = A_(0).a + A_(1).a; r.r = std::max(A_(0).r, A_(1).r); break;
                    case GFClamp: case GNClamp: r.a = A_(0).a + A_(1).a + A_(2).a; r.r = std::max(A_(0).r, std::max(A_(1).r, A_(2).r)); break;
                    case GFma: { const Er p = emul(A_(0), IA(0), A_(1), IA(1)); r = eadd(p, imul(IA(0), IA(1)), A_(2), IA(2)); break; }
                    case GFMix: {
                        const Iv om = iadd(pt(1, 1), ineg(IA(2))); Er eom; eom.a = eabs(A_(2), IA(2)); eom.r = 0;
                        const Er p1 = emul(A_(0), IA(0), eom, om), p2 = emul(A_(1), IA(1), A_(2), IA(2));
                        r = eadd(p1, imul(IA(0), om), p2, imul(IA(1), IA(2))); break;
                    }
                    default: r = erinf();
                    }
                }
                }
                if (v.s16) r = round16(r, v.iv, cfg);
            }
            // else: a source or a precise value: exact (its whole cone is fp32)
            upd(x[2], r);
        }
        if (!changed) break;
    }
}

// outputs over the tolerance: S off their cones. true = something changed
bool Ana::cut_outputs(etr_vkn_mp_stats *st) {
    const double at = cfg.a_tol > 0 ? cfg.a_tol : 2.5e-4, rt = cfg.r_tol > 0 ? cfg.r_tol : 1.0 / 256;
    bool any = false;
    // a 16-bit operation whose own operands / result could overflow (error grown past the margin) leaves S too
    for (size_t i : body) {
        const uint32_t *x = ins(i); if (cnt(i) < 3 || x[2] >= bound || !nd[x[2]].s16 || nd[x[2]].def != (int)i) continue;
        bool bad = nd[x[2]].er.inf() || mag(nd[x[2]].iv) * (1 + nd[x[2]].er.r) + nd[x[2]].er.a > kLim;
        for (uint32_t q : fops(i)) if (q < bound && (nd[q].er.inf() || mag(nd[q].iv) * (1 + nd[q].er.r) + nd[q].er.a > kHalfMax)) bad = true;
        if (bad) { nd[x[2]].s16 = 0; st->err_cut++; any = true; }
    }
    for (const Out &o : outs) {
        if (o.val >= bound) continue;
        const Er &e = nd[o.val].er;
        if (t_dbg) fprintf(t_dbg, "cut? out %%%u err %g + %g|v| iv [%g, %g]\n", o.val, e.a, e.r, nd[o.val].iv.lo, nd[o.val].iv.hi);
        if (!e.inf() && e.a <= at && e.r <= rt) continue;
        std::vector<uint32_t> stk{o.val}; std::vector<uint8_t> seen(bound, 0);
        while (!stk.empty()) {
            const uint32_t id = stk.back(); stk.pop_back();
            if (id >= bound || seen[id]) continue;
            seen[id] = 1;
            if (t_dbg && nd[id].er.inf()) {
                bool src = true; for (uint32_t d : deps[id]) if (d < bound && nd[d].er.inf()) src = false;
                if (src && nd[id].def >= 0) fprintf(t_dbg, "  inf first at %%%u op %u%s ext %u s16 %d iv [%g, %g]\n", id, op((size_t)nd[id].def), nd[id].var ? " (var)" : "",
                                                    op((size_t)nd[id].def) == OpExtInst ? ins((size_t)nd[id].def)[4] : 0u, nd[id].s16, nd[id].iv.lo, nd[id].iv.hi);
            }
            if (nd[id].s16) { nd[id].s16 = 0; st->err_cut++; any = true; }
            for (uint32_t d : deps[id]) stk.push_back(d);
        }
    }
    return any;
}

void Ana::islands(etr_vkn_mp_stats *st) {
    std::vector<uint32_t> par(bound); for (uint32_t i = 0; i < bound; i++) par[i] = i;
    auto find = [&](uint32_t a) { while (par[a] != a) { par[a] = par[par[a]]; a = par[a]; } return a; };
    auto join = [&](uint32_t a, uint32_t b) { a = find(a); b = find(b); if (a != b) par[a] = b; };
    // variables connect the 16-bit values stored into them with the 16-bit operations reading them
    for (uint32_t id = 1; id < bound; id++) {
        if (!nd[id].s16) continue;
        for (uint32_t d : deps[id]) {
            if (d >= bound) continue;
            if (nd[d].s16) join(id, d);
            else if (nd[d].var || nd[d].def >= 0) {   // through a variable / a load of it / a copy: walk the transparent chain a few steps
                std::vector<uint32_t> stk{d}; int steps = 0;
                while (!stk.empty() && steps++ < 64) {
                    const uint32_t q = stk.back(); stk.pop_back(); if (q >= bound) continue;
                    if (nd[q].s16) { join(id, q); continue; }
                    if (nd[q].var || (nd[q].def >= 0 && (op((size_t)nd[q].def) == OpLoad || op((size_t)nd[q].def) == OpCopyObject ||
                                                         op((size_t)nd[q].def) == OpCompositeExtract || op((size_t)nd[q].def) == OpCompositeConstruct)))
                        for (uint32_t z : deps[q]) stk.push_back(z);
                }
            }
        }
    }
    std::unordered_map<uint32_t, uint32_t> size;
    for (uint32_t id = 1; id < bound; id++) if (nd[id].s16) size[find(id)]++;
    const uint32_t mn = (uint32_t)std::max(1, cfg.min_island);
    for (uint32_t id = 1; id < bound; id++) if (nd[id].s16 && size[find(id)] < mn) { nd[id].s16 = 0; st->island_cut++; }
    std::unordered_map<uint32_t, int> kept; for (uint32_t id = 1; id < bound; id++) if (nd[id].s16) kept[find(id)] = 1;
    st->islands = (uint32_t)kept.size();
    // boundary conversions: an operand of a 16-bit op that is not 16-bit (and not a constant); a 16-bit value read by a non-16-bit user
    std::vector<uint8_t> used_wide(bound, 0);
    for (uint32_t id = 1; id < bound; id++) {
        if (nd[id].s16) { for (uint32_t d : deps[id]) if (d < bound && !nd[d].s16 && !fconst_bits.count(d)) st->conv++; }
        else for (uint32_t d : deps[id]) if (d < bound && nd[d].s16) used_wide[d] = 1;
    }
    for (const Out &o : outs) if (o.val < bound && nd[o.val].s16) used_wide[o.val] = 1;
    for (uint32_t id = 1; id < bound; id++) if (used_wide[id]) st->conv++;
}

// the whole analysis; marks in nd[].s16
bool analyse(Ana &a, etr_vkn_mp_stats *st) {
    if (!a.decode()) { st->skip = ETR_MP_SKIP_BAD; return false; }
    if (!a.build()) { st->skip = ETR_MP_SKIP_BAD; return false; }
    if (a.model != ModelFragment) { st->skip = ETR_MP_SKIP_STAGE; return false; }
    if (a.has_depth) { st->skip = ETR_MP_SKIP_DEPTH; return false; }
    if (a.has_rp) { st->skip = ETR_MP_SKIP_HAS_RP; return false; }
    if (a.has_f16) { st->skip = ETR_MP_SKIP_F16; return false; }
    if (a.outs.empty()) { st->skip = ETR_MP_SKIP_NOOUT; return false; }
    if (!a.glsl) {}   // (no extended instructions: only the core arithmetic)
    a.close_precise();
    {   // several colour targets (a G-buffer: normals, material data next to the colour): only the cone of location 0 may be 16-bit -
        // what goes to the other locations stays exact with its whole cone (counted as precise)
        bool multi = false; for (const Ana::Out &o : a.outs) if (o.loc != 0) multi = true;
        if (multi) {
            std::vector<uint32_t> stk; for (const Ana::Out &o : a.outs) if (o.loc != 0) stk.push_back(o.val);
            while (!stk.empty()) { const uint32_t id = stk.back(); stk.pop_back(); if (id >= a.bound || a.nd[id].precise) continue; a.nd[id].precise = 1; for (uint32_t d : a.deps[id]) stk.push_back(d); }
        }
    }
    a.ranges();
    for (size_t i : a.body) {
        if (!a.decoratable(i)) continue;
        const uint32_t *x = a.ins(i); const uint32_t id = x[2]; if (id >= a.bound || a.nd[id].def != (int)i) continue;
        st->fops++;
        if (a.nd[id].precise) { st->precise++; continue; }
        bool ok = a.cfg.wide || mag(a.nd[id].iv) <= kLim;
        if (!a.cfg.wide) for (uint32_t q : a.fops(i)) if (q >= a.bound || !(mag(a.nd[q].iv) <= kHalfMax)) ok = false;
        if (!ok) { st->unbounded++; continue; }
        a.nd[id].cand = 1; a.nd[id].s16 = 1; st->cand++;
    }
    if (!a.cfg.wide) for (int it = 0; it < 64; it++) { a.errors(); if (!a.cut_outputs(st)) break; }
    a.islands(st);
    a.errors();
    st->outputs = (uint32_t)a.outs.size();
    for (const Ana::Out &o : a.outs) {
        if (o.val >= a.bound) continue;
        const Er &e = a.nd[o.val].er;
        if (e.a > 0 || e.r > 0) st->outputs_16++;
        if (!e.inf()) { st->worst_a = std::max(st->worst_a, e.a); st->worst_r = std::max(st->worst_r, e.r); }
    }
    for (size_t i : a.body) {
        const uint32_t *x = a.ins(i); if (a.cnt(i) < 3) continue; const uint32_t id = x[2];
        if (id < a.bound && a.nd[id].def == (int)i && a.nd[id].s16) { st->marked++; const int k = a.kind_of(i); if (k >= 0) st->kind[k]++; }
    }
    return st->marked > 0;
}
}   // namespace

extern "C" const char *etr_vkn_mp_kind_name(int k) {
    static const char *const n[ETR_MP_K_N] = {"add", "mul", "fma", "div", "min/max/clamp", "abs/neg", "exp2/log2", "sqrt/rsqrt", "dot"};
    return k >= 0 && k < ETR_MP_K_N ? n[k] : "?";
}
extern "C" const char *etr_vkn_mp_skip_name(int s) {
    static const char *const n[ETR_MP_SKIP_N] = {"analysed", "bad module", "not a fragment module", "writes FragDepth", "already has RelaxedPrecision", "has Float16", "no colour output"};
    return s >= 0 && s < ETR_MP_SKIP_N ? n[s] : "?";
}

extern "C" size_t etr_vkn_mp_rewrite(const uint32_t *w, size_t n, const etr_vkn_mp_cfg *cfg, int apply, etr_vkn_mp_stats *st, uint32_t **out) {
    etr_vkn_mp_stats local; if (!st) st = &local; memset(st, 0, sizeof *st);
    if (out) *out = nullptr;
    if (!w || n < 5) { st->skip = ETR_MP_SKIP_BAD; return 0; }
    Ana a; a.w = w; a.n = n;
    if (cfg) a.cfg = *cfg; else { a.cfg.tex = ETR_MP_TEX_HALF; a.cfg.min_island = 4; a.cfg.ftz = 1; }
    if (!analyse(a, st) || !apply || !out) return 0;
    std::vector<uint32_t> o; o.reserve(n + st->marked * 3);
    o.insert(o.end(), w, w + a.at[a.annot_end < a.at.size() ? a.annot_end : 0]);
    for (size_t i : a.body) {
        const uint32_t *x = a.ins(i); if (a.cnt(i) < 3) continue; const uint32_t id = x[2];
        if (id < a.bound && a.nd[id].def == (int)i && a.nd[id].s16) { o.push_back((3u << 16) | OpDecorate); o.push_back(id); o.push_back(DecRelaxedPrecision); }
    }
    const size_t from = a.annot_end < a.at.size() ? a.at[a.annot_end] : n;
    o.insert(o.end(), w + from, w + n);
    uint32_t *p = static_cast<uint32_t *>(malloc(o.size() * 4)); if (!p) return 0;
    memcpy(p, o.data(), o.size() * 4); *out = p;
    return o.size();
}

// host diagnostics: every decoratable result of the entry function with its interval, error and flags
extern "C" void etr_vkn_mp_debug_dump(const uint32_t *w, size_t n, const etr_vkn_mp_cfg *cfg, void *file) {
    FILE *f = static_cast<FILE *>(file); etr_vkn_mp_stats st; memset(&st, 0, sizeof st);
    Ana a; a.w = w; a.n = n; if (cfg) a.cfg = *cfg; else { a.cfg.tex = ETR_MP_TEX_HALF; a.cfg.min_island = 4; a.cfg.ftz = 1; }
    t_dbg = f; analyse(a, &st); t_dbg = nullptr;
    for (size_t i : a.body) {
        const uint32_t *x = a.ins(i); if (a.cnt(i) < 3) continue; const uint32_t id = x[2];
        if (id >= a.bound || a.nd[id].def != (int)i || !a.nd[id].is_float) continue;
        const Node &q = a.nd[id];
        fprintf(f, "%%%u op %u%s [%g, %g] err %g + %g|v| %s%s%s%s\n", id, a.op(i), a.decoratable(i) ? "*" : "", q.iv.lo, q.iv.hi, q.er.a, q.er.r,
                q.precise ? "P" : "", q.cand ? "C" : "", q.s16 ? "16" : "", q.widen ? "W" : "");
    }
    for (const Ana::Out &o : a.outs) fprintf(f, "out %%%u err %g + %g|v|\n", o.val, o.val < a.bound ? a.nd[o.val].er.a : -1.0, o.val < a.bound ? a.nd[o.val].er.r : -1.0);
}

// census of why values are precise: for each sink opcode (in order of first appearance), how many float arithmetic results its cone adds
extern "C" size_t etr_vkn_mp_debug_sinks(const uint32_t *w, size_t n, uint32_t *ops, uint32_t *counts, size_t cap) {
    Ana a; a.w = w; a.n = n; a.cfg.tex = ETR_MP_TEX_HALF; a.cfg.min_island = 4; a.cfg.ftz = 1;
    if (!a.decode() || !a.build() || a.model != ModelFragment) return 0;
    std::vector<uint8_t> isd(a.bound, 0);
    for (size_t i : a.body) if (a.decoratable(i)) { const uint32_t id = a.ins(i)[2]; if (id < a.bound) isd[id] = 1; }
    std::vector<uint8_t> seen(a.bound, 0); size_t k = 0;
    // group sinks by opcode: process opcodes in order of count of sinks
    std::unordered_map<uint32_t, std::vector<uint32_t>> by;
    for (size_t q = 0; q < a.sinks.size(); q++) by[a.sink_op[q]].push_back(a.sinks[q]);
    std::vector<std::pair<size_t, uint32_t>> ord; for (auto &b : by) ord.push_back({b.second.size(), b.first});
    std::sort(ord.begin(), ord.end(), [](const std::pair<size_t, uint32_t> &x, const std::pair<size_t, uint32_t> &y) { return x.first > y.first || (x.first == y.first && x.second < y.second); });
    for (auto &oo : ord) {
        uint32_t cntd = 0; std::vector<uint32_t> st(by[oo.second]);
        while (!st.empty()) { const uint32_t id = st.back(); st.pop_back(); if (id >= a.bound || seen[id]) continue; seen[id] = 1; if (isd[id]) cntd++; for (uint32_t d : a.deps[id]) st.push_back(d); }
        if (k < cap) { ops[k] = oo.second; counts[k] = cntd; }
        k++;
    }
    return k;
}

extern "C" size_t etr_vkn_mp_marked_ids(const uint32_t *w, size_t n, const etr_vkn_mp_cfg *cfg, uint32_t *ids, size_t cap) {
    etr_vkn_mp_stats st; memset(&st, 0, sizeof st);
    if (!w || n < 5) return 0;
    Ana a; a.w = w; a.n = n;
    if (cfg) a.cfg = *cfg; else { a.cfg.tex = ETR_MP_TEX_HALF; a.cfg.min_island = 4; a.cfg.ftz = 1; }
    if (!analyse(a, &st)) return 0;
    size_t k = 0;
    for (size_t i : a.body) {
        const uint32_t *x = a.ins(i); if (a.cnt(i) < 3) continue; const uint32_t id = x[2];
        if (id < a.bound && a.nd[id].def == (int)i && a.nd[id].s16) { if (ids && k < cap) ids[k] = id; k++; }
    }
    return k;
}
