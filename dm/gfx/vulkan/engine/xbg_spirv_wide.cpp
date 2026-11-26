// [ETERNAL route B, wide ballot 26.11] The Maxwell warp-aggregation idiom of translated compute shaders on the device's FULL subgroup.
//
// The pack is translated for Maxwell's 32-lane warp: a ballot keeps only word 0 (subgroupBallot(p).x), the lane masks only word 0,
// bit counts and finds work on that 32-bit word, and the warp's leader broadcasts a value through the translator's SHFL.IDX helper
// (a function: shuffle(value, lane) when lane <= the clamp 31, else the caller's own value). On a 64- / 128-lane subgroup (Adreno,
// Turnip) lanes 32+ are missing from every count; on a 16-lane one (Mali) a warp is two subgroups. The translator's two answers are
// lone-lane (every invocation is a subgroup of one: exact for this idiom, one atomic per invocation) and warp32 (each 32 lanes act as
// their own warp: exact on widths that are multiples of 32, one atomic per 32 lanes; off on Adreno 740-799, D2R #141).
// Here the warp becomes the whole subgroup at its run-time width, as a native mobile shader would write it:
//   ballot(p).x                         -> the uvec4 ballot itself (its "twin"; the 32-bit value stays for the other uses it may have)
//   LtMask.x (Eq / Ge / Gt / Le too)    -> the whole uvec4 mask
//   a & b, a | b, a ^ b of masks        -> the same on the twins
//   bitCount(mask)                      -> the bit count of all four words
//   findLSB / findMSB(mask)             -> the lowest / highest set bit of the 128 (-1 if none), so lane ids above 31 come out right
//   mask != 0 / mask == 0               -> any word non-zero
//   bitfieldReverse(bitfieldExtract(bitfieldReverse(m), 0, 32))  (the translator's FLO) -> m
//   the SHFL.IDX helper(v, leader, 31)  -> subgroupShuffle(v, leader) (the caller's own value when the leader is -1, as before)
//   lane id (SubgroupLocalInvocationId) -> unchanged: the real lane id, compared with the finds above.
// The masks live in the translator's function variables (one per register, OpLoad / OpStore around every instruction): every variable
// that holds a mask gets a uvec4 shadow variable written next to it, a load of the variable also loads the shadow.
// What this keeps exact: the per-warp quantities (count, leader, "first lane", find results, the broadcast base - "aggregates") may
// steer branches, form addresses and be the operand of an atomic add / sub; the list then gets the same entries (one atomic per
// subgroup reserves the sum, every lane writes base + its prefix), only their order inside the list may differ (already true between
// warps on the Switch). A module that stores an aggregate to memory, uses it in another atomic, passes it to a function, computes
// workgroup warp geometry (thread id >> 5, & 31, / 32, % 32: per-warp slots it combines itself), or uses any other subgroup operation is
// left unchanged (the caller keeps today's chain).
#include "xbg_spirv_wide.h"
#include <cstring>
#include <string>

namespace {
enum : uint32_t {
    OpExtInstImport = 11, OpExtInst = 12, OpEntryPoint = 15, OpExecutionMode = 16, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22,
    OpTypeVector = 23, OpTypePointer = 32, OpConstantTrue = 41, OpConstant = 43, OpConstantNull = 46, OpFunction = 54,
    OpFunctionParameter = 55, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65,
    OpInBoundsAccessChain = 66, OpDecorate = 71, OpCompositeExtract = 81, OpCopyObject = 83, OpBitcast = 124, OpIAdd = 128,
    OpUDiv = 134, OpSDiv = 135, OpUMod = 137, OpSRem = 138, OpSMod = 139, OpAny = 154, OpLogicalNot = 168, OpSelect = 169,
    OpIEqual = 170, OpINotEqual = 171, OpShiftRightLogical = 194, OpShiftRightArithmetic = 195, OpBitwiseOr = 197, OpBitwiseXor = 198,
    OpBitwiseAnd = 199, OpNot = 200, OpBitFieldUExtract = 203, OpBitReverse = 204, OpBitCount = 205, OpAtomicStore = 228,
    OpAtomicFirst = 227, OpAtomicLast = 242, OpAtomicIAdd = 234, OpAtomicISub = 235, OpPhi = 245, OpLabel = 248, OpReturnValue = 254,
    OpImageWrite = 99, OpGroupNonUniformFirst = 333, OpGroupNonUniformLast = 366, OpGroupNonUniformBallot = 339,
    OpGroupNonUniformShuffle = 345, OpSubgroupKHRFirst = 4421, OpSubgroupKHRLast = 4432,
    DecBuiltIn = 11, StorageFunction = 7, ModelGLCompute = 5, ModeLocalSize = 17, ScopeSubgroup = 3,
    BuiltInLocalInvocationId = 27, BuiltInGlobalInvocationId = 28, BuiltInLocalInvocationIndex = 29, BuiltInSubgroupSize = 36,
    BuiltInNumSubgroups = 38, BuiltInSubgroupId = 40, BuiltInSubgroupLocalInvocationId = 41, BuiltInSubgroupEqMask = 4416,
    BuiltInSubgroupLtMask = 4420, GlslFindILsb = 73, GlslFindSMsb = 74, GlslFindUMsb = 75,
};
inline uint32_t inst(uint32_t op, uint32_t words) { return (words << 16) | op; }
// Word w (1 = the first after the opcode) of a function-body instruction holding a literal, not an id (xbg_spirv_warp.cpp's table).
bool literal_at(uint32_t op, uint32_t w) {
    switch (op) {
    case 8: return w >= 2;                       // OpLine
    case OpExtInst: return w == 4;               // instruction number
    case OpVariable: return w == 3;              // storage class
    case OpLoad: return w >= 4;                  // memory operands
    case 62: case 63: return w >= 3;             // OpStore / OpCopyMemory memory operands
    case 79: case 82: return w >= 5;             // OpVectorShuffle components, OpCompositeInsert indexes
    case OpCompositeExtract: return w >= 4;      // indexes
    case 246: return w >= 3;                     // OpLoopMerge
    case 247: return w >= 2;                     // OpSelectionMerge
    case 250: return w >= 4;                     // OpBranchConditional weights
    case 251: return w >= 3;                     // OpSwitch literals / labels
    case OpImageWrite: return w >= 4;            // image operands
    default: return op >= 87 && op <= 98 && w >= 5;   // image sample / fetch / gather / read operands
    }
}
// Instructions of a function body without result type + result (their words 1.. are operands).
bool no_result(uint32_t op) {
    switch (op) {
    case 0: case 8: case 317: case 62: case 63: case 99: case 224: case 225: case OpAtomicStore: case 246: case 247: case 249: case 250:
    case 251: case 252: case 253: case 254: case 255: case OpFunctionEnd: case 4416: case 5380: case 218: case 219: case 220: case 221:
        return true;
    default: return false;
    }
}
enum Kind : uint8_t { K0, KB4, KMVEC, KMPTR, KMASK, KREV, KLANE, KIDX };
const char *kind_name(uint8_t k) { static const char *n[] = {"-", "ballot", "mask vector", "mask pointer", "mask", "reversed mask", "lane id", "lane index"}; return k < 8 ? n[k] : "?"; }
struct Ty { uint32_t op = 0, a = 0, b = 0; };
struct Fn { uint32_t id = 0; size_t begin = 0, label = 0, end = 0; uint32_t nparam = 0; uint32_t param[8] = {}; bool idx_helper = false; };
}

uint32_t xbg_spirv_workgroup_threads(const uint32_t *in, size_t n) {
    if (!in || n < 5 || in[0] != 0x07230203u) return 0;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
        if (!wc || i + wc > n) return 0;
        if (op == OpFunction) return 0;
        if (op == OpExecutionMode && wc >= 6 && in[i + 2] == ModeLocalSize) return in[i + 3] * in[i + 4] * in[i + 5];
        i += wc;
    }
    return 0;
}

size_t xbg_spirv_wide_ballot(const uint32_t *in, size_t n, std::vector<uint32_t> &out, xbg_spirv_wide_stats *st) {
    xbg_spirv_wide_stats local, &S = st ? *st : local;
    S = xbg_spirv_wide_stats();
    out.clear();
    auto no = [&](const char *why, size_t at, uint32_t op) -> size_t { S.why = why; S.at = at; S.op = op; out.clear(); return 0; };
    if (!in || n < 5 || in[0] != 0x07230203u || in[3] < 2 || in[3] > (1u << 24)) return no("not SPIR-V", 0, 0);
    uint32_t bound = in[3];
    S.workgroup = xbg_spirv_workgroup_threads(in, n);
    // ---- pass 1: the declarations
    std::vector<Ty> ty(bound);
    std::vector<uint8_t> is_const(bound, 0), builtin(bound, 0);   // builtin: 1 lane, 2 mask, 3 thread id, 4 subgroup geometry
    std::vector<uint32_t> cval(bound, 0), var_type(bound, 0), res_type(bound, 0);
    std::vector<size_t> def(bound, SIZE_MAX);
    uint32_t glsl = 0, t_bool = 0, t_uint = 0, t_int = 0, t_v4u = 0, t_v4b = 0, t_pfv4u = 0, c_u0 = 0, c_u32 = 0, c_u64 = 0, c_u96 = 0,
             c_uff = 0, c_s3 = 0, c_v4u0 = 0, c_i0 = 0, c_im1 = 0;
    size_t first_func = 0, entries = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
        if (!wc || i + wc > n) return no("malformed", i, op);
        if (op == OpFunction) { first_func = i; break; }
        if (op == OpExtInstImport && wc >= 3 && !std::memcmp(&in[i + 2], "GLSL.std.450", 12)) glsl = in[i + 1];
        else if (op == OpEntryPoint) { if (wc < 4 || in[i + 1] != ModelGLCompute) return no("not a compute module", i, op); entries++; }
        else if (op == OpDecorate && wc >= 4 && in[i + 2] == DecBuiltIn && in[i + 1] < bound) {
            const uint32_t b = in[i + 3], id = in[i + 1];
            if (b == BuiltInSubgroupLocalInvocationId) builtin[id] = 1;
            else if (b >= BuiltInSubgroupEqMask && b <= BuiltInSubgroupLtMask) builtin[id] = 2;
            else if (b == BuiltInLocalInvocationId || b == BuiltInGlobalInvocationId || b == BuiltInLocalInvocationIndex) builtin[id] = 3;
            else if (b == BuiltInSubgroupSize || b == BuiltInNumSubgroups || b == BuiltInSubgroupId) builtin[id] = 4;
        }
        else if (op == OpTypeBool && wc == 2) { if (!t_bool) t_bool = in[i + 1]; if (in[i + 1] < bound) ty[in[i + 1]] = {op, 0, 0}; }
        else if ((op == OpTypeInt && wc == 4) || (op == OpTypeVector && wc == 4) || (op == OpTypePointer && wc == 4) || (op == OpTypeFloat && wc >= 3)) {
            const uint32_t id = in[i + 1]; if (id >= bound) return no("malformed", i, op);
            ty[id] = {op, in[i + 2], wc >= 4 ? in[i + 3] : 0};
            if (op == OpTypeInt && in[i + 2] == 32) { if (!in[i + 3] && !t_uint) t_uint = id; if (in[i + 3] && !t_int) t_int = id; }
        }
        else if (op == OpConstant && wc == 4 && in[i + 2] < bound && in[i + 1] < bound) {
            const uint32_t id = in[i + 2]; is_const[id] = 1; cval[id] = in[i + 3]; res_type[id] = in[i + 1];
        }
        else if (op == OpConstantNull && wc == 3 && in[i + 2] < bound) { is_const[in[i + 2]] = 2; res_type[in[i + 2]] = in[i + 1]; }
        else if (op == OpVariable && wc >= 4 && in[i + 2] < bound) var_type[in[i + 2]] = in[i + 1];
        i += wc;
    }
    if (!first_func || entries != 1 || !t_uint) return no("module shape (entries / types)", 0, 0);
    for (uint32_t id = 1; id < bound; id++) {   // the types and constants this needs, if the module has them
        const Ty &t = ty[id];
        if (t.op == OpTypeVector && t.a == t_uint && t.b == 4 && !t_v4u) t_v4u = id;
        if (t.op == OpTypeVector && t_bool && t.a == t_bool && t.b == 4 && !t_v4b) t_v4b = id;
    }
    for (uint32_t id = 1; id < bound; id++) {
        const Ty &t = ty[id];
        if (t.op == OpTypePointer && t.a == StorageFunction && t_v4u && t.b == t_v4u && !t_pfv4u) t_pfv4u = id;
        if (is_const[id] == 1 && res_type[id] == t_uint) {
            const uint32_t v = cval[id];
            if (v == 0 && !c_u0) c_u0 = id;
            if (v == 32 && !c_u32) c_u32 = id;
            if (v == 64 && !c_u64) c_u64 = id;
            if (v == 96 && !c_u96) c_u96 = id;
            if (v == 0xffffffffu && !c_uff) c_uff = id;
            if (v == ScopeSubgroup && !c_s3) c_s3 = id;
        }
        if (is_const[id] == 1 && t_int && res_type[id] == t_int) { if (cval[id] == 0 && !c_i0) c_i0 = id; if (cval[id] == 0xffffffffu && !c_im1) c_im1 = id; }
        if (is_const[id] == 2 && t_v4u && res_type[id] == t_v4u && !c_v4u0) c_v4u0 = id;
    }
    // ---- pass 2: functions, definitions, the store census of every function variable
    std::vector<Fn> fns;
    std::vector<uint32_t> owner(bound, 0);        // function variable / parameter -> its function index + 1
    std::vector<uint32_t> nstore(bound, 0), store_val(bound, 0);   // per function variable: stores, the last stored value
    std::vector<uint8_t> call_arg(bound, 0);      // the variable is an argument of a call
    std::vector<uint8_t> is_fvar(bound, 0);       // a function-storage OpVariable
    for (size_t i = first_func; i < n;) {
        const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
        if (!wc || i + wc > n) return no("malformed", i, op);
        if (op == OpFunction) { Fn f; f.id = wc >= 3 ? in[i + 2] : 0; f.begin = i; fns.push_back(f); }
        else if (fns.empty()) return no("malformed", i, op);
        Fn &f = fns.back();
        if (op == OpFunctionParameter && wc >= 3 && in[i + 2] < bound) { if (f.nparam < 8) f.param[f.nparam] = in[i + 2]; f.nparam++; owner[in[i + 2]] = (uint32_t)fns.size(); }
        if (op == OpLabel && !f.label) f.label = i;
        if (op == OpFunctionEnd) f.end = i + wc;
        if (op == OpVariable && wc >= 4 && in[i + 2] < bound) { owner[in[i + 2]] = (uint32_t)fns.size(); var_type[in[i + 2]] = in[i + 1]; if (in[i + 3] == StorageFunction) is_fvar[in[i + 2]] = 1; }
        if (!no_result(op) && op != OpLabel && op != OpFunction && wc >= 3 && in[i + 2] < bound) { def[in[i + 2]] = i; res_type[in[i + 2]] = in[i + 1]; }
        if (op == OpFunction && wc >= 3 && in[i + 2] < bound) def[in[i + 2]] = i;
        if (op == OpStore && wc >= 3 && in[i + 1] < bound) { nstore[in[i + 1]]++; store_val[in[i + 1]] = in[i + 2]; }
        if (op == OpFunctionCall) for (uint32_t w = 4; w < wc; w++) if (in[i + w] < bound) call_arg[in[i + w]] = 1;
        i += wc;
    }
    for (const Fn &f : fns) if (!f.end || !f.label) return no("malformed function", f.begin, OpFunction);
    // ---- the translator's SHFL.IDX helper: shuffle(P0, (P1 & ~seg) | (lane & seg)), seg = (P2 >> 8) & 31 (Ryujinx HelperFunctionManager)
    auto fn_of = [&](uint32_t fid) -> Fn * { for (Fn &f : fns) if (f.id == fid) return &f; return nullptr; };
    auto expr = [&](auto &&self, uint32_t id, const Fn &f, int depth) -> std::string {
        if (id >= bound || depth > 24) return "?";
        if (is_const[id] == 1) return std::to_string(cval[id]);
        if (def[id] == SIZE_MAX) return "?";
        const size_t i = def[id]; const uint32_t op = in[i] & 0xffff, wc = in[i] >> 16;
        if (i < f.begin || i >= f.end) return "?";
        auto a = [&](uint32_t w) { return self(self, in[i + w], f, depth + 1); };
        switch (op) {
        case OpBitcast: case OpCopyObject: return a(3);
        case OpLoad: {
            const uint32_t p = in[i + 3];
            if (p < bound && builtin[p] == 1) return "L";
            for (uint32_t k = 0; k < f.nparam && k < 8; k++) if (f.param[k] == p) return "P" + std::to_string(k);
            if (p < bound && owner[p] && nstore[p] == 1) return self(self, store_val[p], f, depth + 1);
            return "?";
        }
        case OpBitwiseAnd: return "and(" + a(3) + "," + a(4) + ")";
        case OpBitwiseOr: return "or(" + a(3) + "," + a(4) + ")";
        case OpBitwiseXor: return "xor(" + a(3) + "," + a(4) + ")";
        case OpNot: return "not(" + a(3) + ")";
        case OpShiftRightLogical: return "shr(" + a(3) + "," + a(4) + ")";
        case OpIAdd: return "add(" + a(3) + "," + a(4) + ")";
        default: (void)wc; return "op" + std::to_string(op);
        }
    };
    static const char *k_idx = "or(and(P1,not(and(shr(P2,8),31))),and(L,and(shr(P2,8),31)))";
    for (Fn &f : fns) {
        if (f.nparam != 4) continue;
        size_t shuffles = 0; bool other = false, ok = false;
        for (size_t i = f.begin; i < f.end;) {
            const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
            if (op == OpGroupNonUniformShuffle && wc == 6) { shuffles++; ok = expr(expr, in[i + 4], f, 0) == "P0" && expr(expr, in[i + 5], f, 0) == k_idx; }
            else if ((op >= OpGroupNonUniformFirst && op <= OpGroupNonUniformLast) || op == OpFunctionCall) other = true;
            i += wc;
        }
        f.idx_helper = shuffles == 1 && ok && !other;
    }
    // ---- pass 3: kinds, aggregates and thread-id values, to a fixed point over the other functions
    std::vector<uint8_t> kind(bound, K0), agg(bound, 0), tid(bound, 0);
    std::vector<uint32_t> mvar(bound, 0);   // mask pointer -> the mask built-in it points into
    auto fnvar = [&](uint32_t p) { return p < is_fvar.size() && is_fvar[p]; };
    std::vector<uint8_t> kconf(bound, 0);   // a value / variable that got two different kinds
    auto zero = [&](uint32_t id) { return id < bound && is_const[id] == 1 && cval[id] == 0; };
    auto is_idx_call = [&](size_t i) { if ((in[i] & 0xffff) != OpFunctionCall || (in[i] >> 16) != 8) return false; const Fn *g = fn_of(in[i + 3]); return g && g->idx_helper; };
    bool changed = true;
    for (int round = 0; changed && round < 64; round++) {
        changed = false;
        auto set = [&](std::vector<uint8_t> &v, uint32_t id, uint8_t kk) {
            if (id >= v.size() || !kk || v[id] == kk) return;
            if (&v == &kind && v[id] != K0) { if (!kconf[id]) { kconf[id] = 1; changed = true; } return; }
            v[id] = kk; changed = true;
        };
        for (const Fn &f : fns) {
            if (f.idx_helper) continue;
            for (size_t i = f.begin; i < f.end;) {
                const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
                const bool res = !no_result(op) && op != OpLabel && wc >= 3;
                const uint32_t r = res ? in[i + 2] : 0;
                auto k = [&](uint32_t w) -> uint8_t { return w < wc && in[i + w] < bound ? (uint8_t)kind[in[i + w]] : (uint8_t)K0; };
                if (op == OpGroupNonUniformBallot && wc == 5) set(kind, r, KB4);
                else if (op == OpLoad && wc >= 4 && in[i + 3] < bound) {
                    const uint32_t p = in[i + 3];
                    if (builtin[p] == 1) set(kind, r, KLANE);
                    else if (builtin[p] == 2) set(kind, r, KMVEC);
                    else if (builtin[p] == 3) set(tid, r, 1);
                    else if (kind[p] == KMPTR) set(kind, r, KMASK);
                    else if (kind[p] == KMASK || kind[p] == KREV || kind[p] == KLANE || kind[p] == KIDX) set(kind, r, kind[p]);
                } else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && wc >= 4 && in[i + 3] < bound) {
                    const uint32_t b = in[i + 3];
                    if (builtin[b] == 2 && wc == 5 && zero(in[i + 4])) { set(kind, r, KMPTR); mvar[r] = b; }
                    else if (builtin[b] == 3) set(tid, r, 1);
                } else if (op == OpCompositeExtract && wc == 5 && in[i + 4] == 0 && (k(3) == KB4 || k(3) == KMVEC)) set(kind, r, KMASK);
                else if ((op == OpBitcast || op == OpCopyObject) && wc == 4 && k(3) >= KMASK) set(kind, r, k(3));
                else if ((op == OpBitwiseAnd || op == OpBitwiseOr || op == OpBitwiseXor) && wc == 5 && k(3) == KMASK && k(4) == KMASK) set(kind, r, KMASK);
                else if (op == OpBitReverse && wc == 4 && (k(3) == KMASK || k(3) == KREV)) set(kind, r, k(3) == KMASK ? KREV : KMASK);
                else if (op == OpBitFieldUExtract && wc == 6 && k(3) == KREV && zero(in[i + 4]) && in[i + 5] < bound && is_const[in[i + 5]] == 1 && cval[in[i + 5]] == 32) set(kind, r, KREV);
                else if (op == OpBitCount && wc == 4 && k(3) == KMASK) set(agg, r, 1);
                else if (op == OpExtInst && wc == 6 && glsl && in[i + 3] == glsl && (in[i + 4] == GlslFindILsb || in[i + 4] == GlslFindUMsb) && k(5) == KMASK) { set(kind, r, KIDX); set(agg, r, 1); }
                else if ((op == OpIEqual || op == OpINotEqual) && wc == 5 && ((k(3) == KMASK && zero(in[i + 4])) || (k(4) == KMASK && zero(in[i + 3])) ||
                                                                              (k(3) == KIDX && k(4) == KLANE) || (k(3) == KLANE && k(4) == KIDX))) set(agg, r, 1);
                else if (op == OpStore && wc >= 3 && fnvar(in[i + 1]) && in[i + 2] < bound) {
                    const uint32_t p = in[i + 1], v = in[i + 2];
                    if (kind[v] == KMASK || kind[v] == KREV || kind[v] == KLANE || kind[v] == KIDX) set(kind, p, kind[v]);
                    if (agg[v]) set(agg, p, 1);
                    if (tid[v]) set(tid, p, 1);
                }
                if (op == OpFunctionCall && is_idx_call(i)) set(agg, r, 1);
                if (res && r < bound) {   // aggregates / thread ids flow through everything else
                    // (not through memory: a value loaded from a buffer at an aggregate address is data, the address is allowed)
                    if (op != OpLoad && op != OpAccessChain && op != OpInBoundsAccessChain && op != OpFunctionCall)
                        for (uint32_t w = 3; w < wc; w++) {
                            if (literal_at(op, w) || in[i + w] >= bound) continue;
                            if (agg[in[i + w]]) set(agg, r, 1);
                            if (tid[in[i + w]]) set(tid, r, 1);
                        }
                    if (op == OpLoad && wc >= 4 && in[i + 3] < bound) {
                        const uint32_t p = in[i + 3];
                        if (fnvar(p)) { if (agg[p]) set(agg, r, 1); if (tid[p]) set(tid, r, 1); }
                        else if (tid[p]) set(tid, r, 1);   // a thread id built-in through its access chain
                    }
                }
                i += wc;
            }
        }
    }
    // ---- a value used only as the count of a shift (the translator's SHL / SHR clamp `x << (n & 31)`: not warp geometry), through the
    // registers (a variable stored once) and bitcasts
    size_t shift_scans = 0;
    auto shift_only = [&](auto &&self, uint32_t id, int depth) -> bool {
        if (depth > 6 || ++shift_scans > 4096) return false;
        for (size_t i = first_func; i < n;) {
            const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
            const bool res = !no_result(op) && op != OpLabel && op != OpFunction && op != OpFunctionParameter && op != OpVariable && wc >= 3;
            for (uint32_t w = 1; w < wc; w++) {
                if (in[i + w] != id || literal_at(op, w) || (res && (w == 1 || w == 2))) continue;
                if (op == OpStore && w == 2) {
                    const uint32_t p = in[i + 1];
                    if (!fnvar(p) || nstore[p] != 1 || call_arg[p]) return false;
                    for (size_t j = first_func; j < n;) { const uint32_t c2 = in[j] >> 16; if ((in[j] & 0xffff) == OpLoad && c2 >= 4 && in[j + 3] == p && !self(self, in[j + 2], depth + 1)) return false; j += c2; }
                } else if ((op == OpBitcast || op == OpCopyObject) && w == 3) { if (!self(self, in[i + 2], depth + 1)) return false; }
                else if (!((op == OpShiftRightLogical || op == OpShiftRightArithmetic || op == 196 /* OpShiftLeftLogical */) && w == 4)) return false;
            }
            i += wc;
        }
        return true;
    };
    // ---- pass 4: every use of a followed value must be one of the forms above
    size_t sites = 0;
    for (uint32_t id = 1; id < (uint32_t)kconf.size(); id++) if (kconf[id]) return no("a value / variable of two kinds", def[id] == SIZE_MAX ? 0 : def[id], 0);
    std::vector<uint8_t> shadow_needed(bound, 0);
    for (const Fn &f : fns) {
        if (f.idx_helper) continue;
        for (size_t i = f.begin; i < f.end;) {
            const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
            const bool res = !no_result(op) && op != OpLabel && op != OpFunction && op != OpFunctionParameter && op != OpVariable && wc >= 3;
            auto k = [&](uint32_t w) -> uint8_t { return w < wc && in[i + w] < bound ? (uint8_t)kind[in[i + w]] : (uint8_t)K0; };
            auto c = [&](uint32_t w) -> uint32_t { return w < wc && in[i + w] < bound && is_const[in[i + w]] == 1 ? cval[in[i + w]] : 0xdeadbeefu; };
            if ((op >= OpGroupNonUniformFirst && op <= OpGroupNonUniformLast && op != OpGroupNonUniformBallot) || (op >= OpSubgroupKHRFirst && op <= OpSubgroupKHRLast))
                return no("another subgroup operation (vote / shuffle / reduction / quad)", i, op);
            if (op == OpGroupNonUniformBallot) {
                if (wc != 5 || c(3) != ScopeSubgroup || res_type[in[i + 2]] != t_v4u || !t_v4u) return no("ballot form", i, op);
                if (!c_s3) c_s3 = in[i + 3];
                S.ballots++; sites++;
            }
            if (op == OpLoad && wc >= 4 && in[i + 3] < bound && builtin[in[i + 3]] == 4) return no("reads the subgroup size / id", i, op);
            if (op == OpLoad && wc >= 4 && in[i + 3] < bound && builtin[in[i + 3]] == 1) S.lanes++;
            if (op == OpPhi) for (uint32_t w = 3; w < wc; w += 2) if (k(w) || (in[i + w] < bound && agg[in[i + w]])) return no("phi of a followed value", i, op);
            // the use check
            bool form = false;
            switch (op) {
            case OpLoad: form = wc >= 4 && (k(3) == KMPTR || ((k(3) == KMASK || k(3) == KREV || k(3) == KLANE || k(3) == KIDX) && fnvar(in[i + 3])));
                if (form && (k(3) == KMASK || k(3) == KREV)) shadow_needed[in[i + 3]] = 1;
                break;
            case OpStore: {
                const uint32_t p = in[i + 1], v = wc >= 3 ? in[i + 2] : 0;
                if (p < bound && kind[p]) {
                    if (!fnvar(p)) return no("store into a followed pointer", i, op);
                    if (kind[v] != kind[p] && !(kind[p] == KMASK && zero(v))) return no("a variable holding a mask / lane / index and something else", i, op);
                    if (call_arg[p] && (kind[p] == KMASK || kind[p] == KREV)) return no("a mask variable passed to a function", i, op);
                    if (kind[p] == KMASK || kind[p] == KREV) shadow_needed[p] = 1;
                    form = true;
                } else form = !k(2);
                if (v < bound && agg[v] && !fnvar(p)) return no("a warp aggregate stored to memory (per-warp slots)", i, op);
                break;
            }
            case OpCompositeExtract: form = wc == 5 && in[i + 4] == 0 && (k(3) == KB4 || k(3) == KMVEC); break;
            case OpBitcast: case OpCopyObject: form = wc == 4; break;
            case OpBitwiseAnd: case OpBitwiseOr: case OpBitwiseXor: form = wc == 5 && k(3) == KMASK && k(4) == KMASK; if (form) S.masks++; break;
            case OpBitReverse: form = wc == 4 && (k(3) == KMASK || k(3) == KREV); break;
            case OpBitFieldUExtract: form = wc == 6 && k(3) == KREV && !k(4) && !k(5) && kind[in[i + 2]] == KREV; break;
            case OpBitCount: form = wc == 4 && k(3) == KMASK; if (form) { S.counts++; sites++; } break;
            case OpExtInst: form = wc == 6 && kind[in[i + 2]] == KIDX && k(5) == KMASK; if (form) { S.finds++; sites++; } break;
            case OpIEqual: case OpINotEqual:
                form = wc == 5 && ((k(3) == KMASK && zero(in[i + 4])) || (k(4) == KMASK && zero(in[i + 3])) || (k(3) == KIDX && k(4) == KLANE) || (k(3) == KLANE && k(4) == KIDX));
                if (form && (k(3) == KMASK || k(4) == KMASK)) { S.tests++; sites++; }
                break;
            case OpFunctionCall:
                if (is_idx_call(i)) {
                    const uint32_t b = in[i + 5], cl = in[i + 6], o = in[i + 7];
                    if (!fnvar(b) || kind[b] != KIDX) return no("SHFL.IDX helper call whose lane is not a find result", i, op);
                    if (!fnvar(cl) || nstore[cl] != 1 || !(is_const[store_val[cl]] == 1 && cval[store_val[cl]] == 31)) return no("SHFL.IDX helper call with a clamp other than 31", i, op);
                    if (!fnvar(o) || !fnvar(in[i + 4]) || kind[in[i + 4]] || kind[o]) return no("SHFL.IDX helper call form", i, op);
                    if (ty[ty[var_type[in[i + 4]]].b].op != OpTypeInt || ty[ty[var_type[in[i + 4]]].b].a != 32 || ty[ty[var_type[o]].b].op != OpTypeInt ||
                        res_type[in[i + 2]] != ty[var_type[in[i + 4]]].b) return no("SHFL.IDX helper call types", i, op);
                    S.calls++; sites++; form = true;
                } else {
                    for (uint32_t w = 4; w < wc; w++) if (in[i + w] < bound && (kind[in[i + w]] || agg[in[i + w]])) return no("a mask / lane / aggregate passed to a function", i, op);
                    form = true;
                }
                break;
            default: form = false;
            }
            if (op == OpVariable || op == OpFunctionParameter || op == OpLabel) form = true;   // declarations
            if (!form) for (uint32_t w = 1; w < wc; w++) {
                if (literal_at(op, w) || (res && (w == 1 || w == 2)) || in[i + w] >= bound) continue;
                if (kind[in[i + w]]) { static thread_local char why[96]; snprintf(why, sizeof why, "a %s used by opcode %u", kind_name(kind[in[i + w]]), op); return no(why, i, op); }
            }
            // aggregates: branches, addresses and atomic add / sub only
            if (op >= OpAtomicFirst && op <= OpAtomicLast) {
                bool a = false; for (uint32_t w = 3; w < wc; w++) if (in[i + w] < bound && agg[in[i + w]]) a = true;
                if (op == OpAtomicStore) { a = false; for (uint32_t w = 1; w < wc; w++) if (in[i + w] < bound && agg[in[i + w]]) a = true; }
                const bool value_agg = wc >= 7 && op != OpAtomicStore && in[i + 6] < bound && agg[in[i + 6]];
                if ((op == OpAtomicStore && a) || (value_agg && op != OpAtomicIAdd && op != OpAtomicISub)) return no("a warp aggregate in an atomic other than add / sub", i, op);
            }
            if (op == OpImageWrite && wc >= 4 && in[i + 3] < bound && agg[in[i + 3]]) return no("a warp aggregate written to an image", i, op);
            if (op == OpReturnValue && in[i + 1] < bound && (agg[in[i + 1]] || kind[in[i + 1]])) return no("a warp aggregate returned from a function", i, op);
            // workgroup warp geometry: thread id >> 5, & 31, & ~31, / 32, % 32
            if (res && wc == 5 && in[i + 3] < bound && in[i + 4] < bound) {
                const bool t3 = tid[in[i + 3]], t4 = tid[in[i + 4]]; const uint32_t c3 = c(3), c4 = c(4);
                const bool geo = ((op == OpShiftRightLogical || op == OpShiftRightArithmetic) && t3 && c4 == 5) ||
                                 (op == OpBitwiseAnd && ((t3 && (c4 == 31 || c4 == 0xffffffe0u)) || (t4 && (c3 == 31 || c3 == 0xffffffe0u)))) ||
                                 ((op == OpUDiv || op == OpSDiv || op == OpUMod || op == OpSRem || op == OpSMod) && t3 && c4 == 32);
                const bool clamp31 = op == OpBitwiseAnd && (c4 == 31 || c3 == 31) && shift_only(shift_only, in[i + 2], 0);
                if (geo && !clamp31) return no("workgroup warp geometry (thread id >> 5 / & 31: per-warp slots)", i, op);
            }
            i += wc;
        }
    }
    // every call of an IDX helper must be one this replaces
    for (const Fn &f : fns) if (f.idx_helper)
        for (size_t i = first_func; i < n;) { const uint32_t wc = in[i] >> 16; if ((in[i] & 0xffff) == OpFunctionCall && wc >= 4 && in[i + 3] == f.id && wc != 8) return no("SHFL.IDX helper call form", i, OpFunctionCall); i += wc; }
    if (!S.ballots) { S.why = sites ? "no ballot" : nullptr; return 0; }
    if (!S.counts && !S.finds && !S.tests) return no("ballot without count / find / test", 0, 0);
    // ---- new ids
    std::vector<uint32_t> decl;
    auto fresh = [&] { return bound++; };
    auto add_const = [&](uint32_t &id, uint32_t t, uint32_t v) { if (!id) { id = fresh(); decl.insert(decl.end(), {inst(OpConstant, 4), t, id, v}); } };
    if (!t_bool) { t_bool = fresh(); decl.insert(decl.end(), {inst(OpTypeBool, 2), t_bool}); }
    if (!t_v4b) { t_v4b = fresh(); decl.insert(decl.end(), {inst(OpTypeVector, 4), t_v4b, t_bool, 4}); }
    if (!t_pfv4u) { t_pfv4u = fresh(); decl.insert(decl.end(), {inst(OpTypePointer, 4), t_pfv4u, StorageFunction, t_v4u}); }
    add_const(c_u0, t_uint, 0); add_const(c_u32, t_uint, 32); add_const(c_u64, t_uint, 64); add_const(c_u96, t_uint, 96); add_const(c_uff, t_uint, 0xffffffffu);
    add_const(c_s3, t_uint, ScopeSubgroup);
    if (!c_v4u0) { c_v4u0 = fresh(); decl.insert(decl.end(), {inst(OpConstantNull, 3), t_v4u, c_v4u0}); }
    if (S.calls) { if (!t_int) return no("no signed int type for the helper", 0, 0); add_const(c_i0, t_int, 0); add_const(c_im1, t_int, 0xffffffffu); }
    std::vector<uint32_t> shadow(bound, 0), twin(bound, 0);
    for (uint32_t id = 1; id < (uint32_t)shadow_needed.size(); id++) if (shadow_needed[id]) shadow[id] = fresh();
    bool missing_twin = false;
    // ---- write
    out.reserve(n + decl.size() + sites * 24 + 64);
    out.insert(out.end(), in, in + 5);
    size_t fi = 0;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = in[i] >> 16, op = in[i] & 0xffff;
        if (i == first_func) out.insert(out.end(), decl.begin(), decl.end());
        while (fi < fns.size() && fns[fi].end <= i) fi++;
        const Fn *f = fi < fns.size() && i >= fns[fi].begin ? &fns[fi] : nullptr;
        if (!f || f->idx_helper) { out.insert(out.end(), in + i, in + i + wc); i += wc; continue; }
        auto W = [&](uint32_t id) -> uint32_t { const uint32_t w = id < twin.size() ? twin[id] : 0; if (!w) missing_twin = true; return w; };
        auto setW = [&](uint32_t id, uint32_t w) { if (id < twin.size()) twin[id] = w; };
        auto k = [&](uint32_t w) -> uint8_t { return w < wc && in[i + w] < kind.size() ? (uint8_t)kind[in[i + w]] : (uint8_t)K0; };
        if (i == f->label) {   // the shadows of this function's mask variables, first in its first block
            out.insert(out.end(), in + i, in + i + wc);
            for (uint32_t id = 1; id < (uint32_t)shadow_needed.size(); id++) if (shadow[id] && owner[id] == fi + 1) out.insert(out.end(), {inst(OpVariable, 4), t_pfv4u, shadow[id], StorageFunction});
            i += wc; continue;
        }
        const uint32_t rt = wc >= 3 ? in[i + 1] : 0, r = wc >= 3 ? in[i + 2] : 0;
        // the bit count / find / test of four words, each word extracted
        auto words4 = [&](uint32_t v4, uint32_t x[4]) { for (uint32_t q = 0; q < 4; q++) { x[q] = fresh(); out.insert(out.end(), {inst(OpCompositeExtract, 5), t_uint, x[q], v4, q}); } };
        auto finish = [&](uint32_t val) {   // val (uint) -> r of type rt
            if (rt == t_uint) out.insert(out.end(), {inst(OpCopyObject, 4), rt, r, val});
            else out.insert(out.end(), {inst(OpBitcast, 4), rt, r, val});
        };
        if (op == OpBitCount && kind.size() > in[i + 3] && k(3) == KMASK) {
            const uint32_t bc = fresh(); out.insert(out.end(), {inst(OpBitCount, 4), t_v4u, bc, W(in[i + 3])});
            uint32_t x[4]; words4(bc, x);
            const uint32_t s1 = fresh(), s2 = fresh(), s3 = fresh();
            out.insert(out.end(), {inst(OpIAdd, 5), t_uint, s1, x[0], x[1]}); out.insert(out.end(), {inst(OpIAdd, 5), t_uint, s2, s1, x[2]});
            out.insert(out.end(), {inst(OpIAdd, 5), t_uint, s3, s2, x[3]}); finish(s3);
            i += wc; continue;
        }
        if (op == OpExtInst && wc == 6 && r < kind.size() && kind[r] == KIDX) {
            const bool msb = in[i + 4] == GlslFindUMsb;
            uint32_t x[4]; words4(W(in[i + 5]), x);
            static const uint32_t order_lsb[4] = {3, 2, 1, 0}, order_msb[4] = {0, 1, 2, 3};
            const uint32_t *ord = msb ? order_msb : order_lsb, offs[4] = {0, c_u32, c_u64, c_u96};
            uint32_t acc = c_uff;
            for (uint32_t s = 0; s < 4; s++) {
                const uint32_t q = ord[s], b = fresh(), nz = fresh(), sel = fresh();
                out.insert(out.end(), {inst(OpExtInst, 6), t_uint, b, glsl, msb ? (uint32_t)GlslFindUMsb : (uint32_t)GlslFindILsb, x[q]});
                uint32_t v = b;
                if (q) { v = fresh(); out.insert(out.end(), {inst(OpIAdd, 5), t_uint, v, b, offs[q]}); }
                out.insert(out.end(), {inst(OpINotEqual, 5), t_bool, nz, x[q], c_u0});
                out.insert(out.end(), {inst(OpSelect, 6), t_uint, sel, nz, v, acc}); acc = sel;
            }
            finish(acc);
            i += wc; continue;
        }
        if ((op == OpIEqual || op == OpINotEqual) && wc == 5 && (k(3) == KMASK || k(4) == KMASK)) {
            const uint32_t m = k(3) == KMASK ? in[i + 3] : in[i + 4], ne = fresh();
            out.insert(out.end(), {inst(OpINotEqual, 5), t_v4b, ne, W(m), c_v4u0});
            if (op == OpINotEqual) out.insert(out.end(), {inst(OpAny, 4), rt, r, ne});
            else { const uint32_t a = fresh(); out.insert(out.end(), {inst(OpAny, 4), t_bool, a, ne}); out.insert(out.end(), {inst(OpLogicalNot, 4), rt, r, a}); }
            i += wc; continue;
        }
        if (op == OpFunctionCall && is_idx_call(i)) {
            const uint32_t pv = in[i + 4], pb = in[i + 5], po = in[i + 7], tv = ty[var_type[pv]].b, tb = ty[var_type[pb]].b, to = ty[var_type[po]].b;
            const uint32_t v = fresh(), b = fresh(); out.insert(out.end(), {inst(OpLoad, 4), tv, v, pv}); out.insert(out.end(), {inst(OpLoad, 4), tb, b, pb});
            uint32_t bu = b; if (tb != t_uint) { bu = fresh(); out.insert(out.end(), {inst(OpBitcast, 4), t_uint, bu, b}); }
            const uint32_t valid = fresh(), safe = fresh(), sh = fresh(), ov = fresh();
            out.insert(out.end(), {inst(OpINotEqual, 5), t_bool, valid, bu, c_uff});
            out.insert(out.end(), {inst(OpSelect, 6), t_uint, safe, valid, bu, c_u0});
            out.insert(out.end(), {inst(OpGroupNonUniformShuffle, 6), tv, sh, c_s3, v, safe});
            out.insert(out.end(), {inst(OpSelect, 6), rt, r, valid, sh, v});
            if (to == t_int) out.insert(out.end(), {inst(OpSelect, 6), to, ov, valid, c_im1, c_i0});
            else { const uint32_t oi = fresh(); out.insert(out.end(), {inst(OpSelect, 6), t_int, oi, valid, c_im1, c_i0}); out.insert(out.end(), {inst(OpBitcast, 4), to, ov, oi}); }
            out.insert(out.end(), {inst(OpStore, 3), po, ov});
            i += wc; continue;
        }
        out.insert(out.end(), in + i, in + i + wc);   // the instruction as it is, then its twin
        if (op == OpCompositeExtract && wc == 5 && r < kind.size() && kind[r] == KMASK) setW(r, in[i + 3]);
        else if (op == OpLoad && wc >= 4 && r < kind.size() && (kind[r] == KMASK || kind[r] == KREV)) {
            const uint32_t p = in[i + 3], w = fresh();
            if (kind[p] == KMPTR) out.insert(out.end(), {inst(OpLoad, 4), t_v4u, w, mvar[p]});
            else out.insert(out.end(), {inst(OpLoad, 4), t_v4u, w, shadow[p]});
            setW(r, w);
        } else if ((op == OpBitcast || op == OpCopyObject || op == OpBitReverse || op == OpBitFieldUExtract) && r < kind.size() && (kind[r] == KMASK || kind[r] == KREV)) setW(r, W(in[i + 3]));
        else if ((op == OpBitwiseAnd || op == OpBitwiseOr || op == OpBitwiseXor) && r < kind.size() && kind[r] == KMASK) {
            const uint32_t w = fresh(); out.insert(out.end(), {inst(op, 5), t_v4u, w, W(in[i + 3]), W(in[i + 4])}); setW(r, w);
        } else if (op == OpStore && wc >= 3 && in[i + 1] < shadow.size() && shadow[in[i + 1]]) {
            const uint32_t v = in[i + 2]; out.insert(out.end(), {inst(OpStore, 3), shadow[in[i + 1]], (kind[v] == KMASK || kind[v] == KREV) ? W(v) : c_v4u0});
        }
        i += wc;
    }
    if (missing_twin) return no("internal: a mask twin used before it was made", 0, 0);   // an order this did not foresee: refuse
    out[3] = bound;
    return sites;
}
