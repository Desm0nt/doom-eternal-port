// [ETERNAL route B, package 3.13] The exact patches of hle_etr_vkn_sh.h over translated compute modules. Pure C++ (no Vulkan, no state):
// used by hle_etr_vkn_spv.cpp at load time and by the host tests. The module is decoded into a list of instructions, each rule edits the
// list (and adds the types / constants / capabilities it needs before the first function), then the list is encoded again.
//
// Why each rule keeps the output (Maxwell's semantics are what the translated module already computes; we only change HOW):
//   XOR  The helper the translator writes for SHFL.BFLY (Ryujinx HelperFunctionManager ShuffleXor) reads lane `src = lane ^ K` through
//        OpGroupNonUniformShuffle(v, idx). Raw (lane = SubgroupLocalInvocationId): idx IS id ^ K -> ShuffleXor(v, K) reads the same lane.
//        After the exact warp32 rewrite (xbg_spirv_warp.cpp: lane = id & 31, idx = (id & 0x60) | src): idx = (id & 0x60) | ((id & 31) ^ K),
//        which equals id ^ K exactly when K < 32 - proven here from the module (K a constant < 32, or the helper's parameter and every
//        call stores only constants < 32 into that argument). Not proven -> the shuffle stays.
//   UNI  OpGroupNonUniformShuffle(v, L): if L has the same value on every active lane (built only from constants, ballots / votes /
//        broadcast-first of THIS block - the same active set - and the subgroup / workgroup id built-ins), then lane L returns its v and
//        OR over the active lanes of (lane == L ? v : 0) is that v (one contributor; bits of a float moved as uint). L not active: the
//        shuffle is undefined there, the OR gives 0 - nothing that was defined changes.
//   ATOM An atomic RMW of OR / AND / XOR / IADD / SMIN / UMIN / SMAX / UMAX, result unused, on a word of a buffer or of shared memory: if
//        the word is the same for every active lane (all non-constant indices of its access chain AllEqual), the elected lane applies the
//        subgroup's reduction of the values once; the operations are associative and commutative (IADD modulo 2^32), so the word ends
//        with the same value; otherwise every lane does its own atomic as before. Blocks that are loop headers are left (the split would
//        move the OpLoopMerge); OpPhi of the successors get the new tail block as their parent.
#include "hle_etr_vkn_sh.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <algorithm>
#include <vector>

namespace {
enum : uint32_t {
    OpUndef = 1, OpExtInstImport = 11, OpExtInst = 12, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17,
    OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22, OpTypePointer = 32, OpConstantTrue = 41, OpConstantFalse = 42, OpConstant = 43,
    OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56, OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62,
    OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72, OpCompositeExtract = 81, OpCopyObject = 83,
    OpBitcast = 124, OpSelect = 169, OpIEqual = 170, OpLogicalAnd = 167, OpBitwiseOr = 197, OpBitwiseXor = 198, OpBitwiseAnd = 199,
    OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250,
    OpGroupNonUniformElect = 333, OpGroupNonUniformAllEqual = 336, OpGroupNonUniformShuffle = 345, OpGroupNonUniformShuffleXor = 346,
    OpGroupNonUniformBitwiseOr = 360,
    CapGroupNonUniform = 61, CapVote = 62, CapArithmetic = 63,
    SgBasic = 1, SgVote = 2, SgArith = 4, SgShuffle = 16,
    BuiltInSubgroupLocalInvocationId = 41, ScSubgroup = 3, StFunction = 7,
};
bool no_result(uint32_t op) {
    static const std::unordered_set<uint32_t> s = {0, 2, 3, 4, 5, 6, 8, 10, 14, 15, 16, 17, 56, 62, 63, 71, 72, 74, 75, 99, 218, 219, 224, 225, 228,
                                                    246, 247, 249, 250, 251, 252, 253, 254, 255, 317, 331, 332, 4416, 5380};
    return s.count(op) != 0;
}
bool result_only(uint32_t op) { return (op >= 19 && op <= 38) || op == OpLabel || op == OpExtInstImport || op == 7 || op == 73; }

struct Mod {
    std::vector<uint32_t> hdr;
    std::vector<std::vector<uint32_t>> in;
    uint32_t bound = 0;
    // indexes (reindex())
    std::unordered_map<uint32_t, size_t> def;
    std::unordered_map<uint32_t, std::vector<size_t>> stores;   // pointer -> OpStore indexes
    std::unordered_map<uint32_t, uint32_t> builtin;             // variable -> BuiltIn
    std::vector<size_t> blk;                                     // label of the block each instruction is in (0 = none)
    std::vector<size_t> fn;                                      // index of the OpFunction each instruction is in (SIZE_MAX = none)
    size_t first_fn = 0, last_cap = 0, glsl = 0;
    static uint32_t op(const std::vector<uint32_t> &w) { return w[0] & 0xffffu; }
    bool decode(const uint32_t *w, size_t n) {
        if (n < 5 || w[0] != 0x07230203u) return false;
        hdr.assign(w, w + 5); bound = w[3];
        for (size_t i = 5; i < n;) {
            const uint32_t c = w[i] >> 16; if (!c || i + c > n) return false;
            in.emplace_back(w + i, w + i + c); i += c;
        }
        reindex(); return true;
    }
    std::vector<uint32_t> encode() const {
        std::vector<uint32_t> o(hdr); o[3] = bound;
        for (auto &x : in) o.insert(o.end(), x.begin(), x.end());
        return o;
    }
    uint32_t fresh() { return bound++; }
    void reindex() {
        def.clear(); stores.clear(); builtin.clear(); blk.assign(in.size(), 0); fn.assign(in.size(), SIZE_MAX);
        first_fn = in.size(); last_cap = 0; glsl = 0; size_t cur_fn = SIZE_MAX; uint32_t cur_blk = 0;
        for (size_t i = 0; i < in.size(); i++) {
            const auto &w = in[i]; const uint32_t o = op(w);
            if (o == OpCapability) last_cap = i;
            if (o == OpFunction) { if (first_fn == in.size()) first_fn = i; cur_fn = i; cur_blk = 0; }
            if (o == OpLabel) cur_blk = w[1];
            blk[i] = cur_blk; fn[i] = cur_fn;
            if (o == OpFunctionEnd) { cur_fn = SIZE_MAX; cur_blk = 0; }
            if (o == OpExtInstImport && w.size() >= 6 && !memcmp(&w[2], "GLSL.std.450", 12)) glsl = w[1];
            if (o == OpStore && w.size() >= 3) stores[w[1]].push_back(i);
            if (o == OpDecorate && w.size() >= 4 && w[2] == 11) builtin[w[1]] = w[3];
            if (no_result(o)) continue;
            if (result_only(o)) { if (w.size() >= 2) def[w[1]] = i; }
            else if (w.size() >= 3) def[w[2]] = i;
        }
    }
    const std::vector<uint32_t> *d(uint32_t id) const { auto it = def.find(id); return it == def.end() ? nullptr : &in[it->second]; }
    size_t di(uint32_t id) const { auto it = def.find(id); return it == def.end() ? SIZE_MAX : it->second; }
    bool is_fn_var(uint32_t p) const { const auto *v = d(p); return v && op(*v) == OpVariable && v->size() >= 4 && (*v)[3] == StFunction; }
    // follow bitcasts, copies and loads of a Function variable stored exactly once
    uint32_t resolve(uint32_t id) const {
        for (int k = 0; k < 32; k++) {
            const auto *v = d(id); if (!v) return id;
            const uint32_t o = op(*v);
            if ((o == OpBitcast || o == OpCopyObject) && v->size() >= 4) { id = (*v)[3]; continue; }
            if (o == OpLoad && v->size() >= 4 && is_fn_var((*v)[3])) {
                auto it = stores.find((*v)[3]); if (it == stores.end() || it->second.size() != 1) return id;
                id = in[it->second[0]][2]; continue;
            }
            return id;
        }
        return id;
    }
    bool const_u32(uint32_t id, uint32_t *val) const {
        const auto *v = d(resolve(id)); if (!v || op(*v) != OpConstant || v->size() != 4) return false;
        *val = (*v)[3]; return true;
    }
    bool lane_raw(uint32_t id) const {
        const auto *v = d(resolve(id)); if (!v || op(*v) != OpLoad || v->size() < 4) return false;
        auto it = builtin.find((*v)[3]); return it != builtin.end() && it->second == BuiltInSubgroupLocalInvocationId;
    }
    // id = x & C (either order): x
    bool and_const(uint32_t id, uint32_t C, uint32_t *x) const {
        const auto *v = d(resolve(id)); if (!v || op(*v) != OpBitwiseAnd || v->size() != 5) return false;
        uint32_t c;
        if (const_u32((*v)[4], &c) && c == C) { *x = (*v)[3]; return true; }
        if (const_u32((*v)[3], &c) && c == C) { *x = (*v)[4]; return true; }
        return false;
    }
    // ---- globals
    void insert_global(const std::vector<uint32_t> &w) { in.insert(in.begin() + (ptrdiff_t)first_fn, w); reindex(); }
    uint32_t type_int(uint32_t sign) {
        for (size_t i = 0; i < first_fn; i++) { auto &w = in[i]; if (op(w) == OpTypeInt && w.size() == 4 && w[2] == 32 && w[3] == sign) return w[1]; }
        const uint32_t t = fresh(); insert_global({(4u << 16) | OpTypeInt, t, 32, sign}); return t;
    }
    uint32_t type_bool() {
        for (size_t i = 0; i < first_fn; i++) if (op(in[i]) == OpTypeBool) return in[i][1];
        const uint32_t t = fresh(); insert_global({(2u << 16) | OpTypeBool, t}); return t;
    }
    uint32_t const_uint(uint32_t v) {
        const uint32_t tu = type_int(0);
        for (size_t i = 0; i < first_fn; i++) { auto &w = in[i]; if (op(w) == OpConstant && w.size() == 4 && w[1] == tu && w[3] == v) return w[2]; }
        const uint32_t c = fresh(); insert_global({(4u << 16) | OpConstant, tu, c, v}); return c;
    }
    uint32_t const_true() {
        const uint32_t tb = type_bool();
        for (size_t i = 0; i < first_fn; i++) { auto &w = in[i]; if (op(w) == OpConstantTrue && w[1] == tb) return w[2]; }
        const uint32_t c = fresh(); insert_global({(3u << 16) | OpConstantTrue, tb, c}); return c;
    }
    void need_cap(uint32_t cap) {
        for (size_t i = 0; i < first_fn; i++) if (op(in[i]) == OpCapability && in[i][1] == cap) return;
        in.insert(in.begin() + (ptrdiff_t)(last_cap + 1), {(2u << 16) | OpCapability, cap}); reindex();
    }
    // the type a value has (its defining instruction's result type)
    uint32_t type_of(uint32_t id) const { const auto *v = d(id); return v && !result_only(op(*v)) && v->size() >= 3 ? (*v)[1] : 0; }
    bool is_int32(uint32_t t, uint32_t *sign = nullptr) const {
        const auto *v = d(t); if (!v || op(*v) != OpTypeInt || v->size() != 4 || (*v)[2] != 32) return false;
        if (sign) *sign = (*v)[3];
        return true;
    }
    bool is_f32(uint32_t t) const { const auto *v = d(t); return v && op(*v) == OpTypeFloat && v->size() >= 3 && (*v)[2] == 32; }
    uint32_t pointee(uint32_t ptr_type) const { const auto *v = d(ptr_type); return v && op(*v) == OpTypePointer && v->size() == 4 ? (*v)[3] : 0; }
};
inline std::vector<uint32_t> I(uint32_t op, std::initializer_list<uint32_t> a) {
    std::vector<uint32_t> w; w.push_back(((uint32_t)(a.size() + 1) << 16) | op); w.insert(w.end(), a); return w;
}

// ---------------------------------------------------------------- XOR
// K of a SHFL.BFLY helper: a constant, or the load of a pointer parameter of the helper. *k_lt32: proven < 32.
bool k_source(Mod &m, uint32_t z, size_t at, uint32_t *kc, uint32_t *param, bool *k_lt32) {
    *param = 0; *k_lt32 = false;
    uint32_t c;
    if (m.const_u32(z, &c)) { *kc = c; *k_lt32 = c < 32; return true; }
    const auto *v = m.d(m.resolve(z)); if (!v || Mod::op(*v) != OpLoad || v->size() < 4) return false;
    const uint32_t p = (*v)[3]; const auto *pd = m.d(p); if (!pd || Mod::op(*pd) != OpFunctionParameter) return false;
    const size_t f = m.fn[at]; if (f == SIZE_MAX || m.fn[m.di(p)] != f) return false;
    if (m.stores.count(p)) return false;   // the helper never writes its argument
    int j = -1, k = 0; for (size_t i = f + 1; i < m.in.size() && Mod::op(m.in[i]) == OpFunctionParameter; i++, k++) if (m.in[i][2] == p) j = k;
    if (j < 0) return false;
    *param = p;
    const uint32_t fid = m.in[f][2]; bool all = true; int calls = 0;
    for (size_t i = 0; i < m.in.size() && all; i++) {
        const auto &w = m.in[i]; if (Mod::op(w) != OpFunctionCall || w.size() < 4 || w[3] != fid) continue;
        calls++;
        if (w.size() <= (size_t)(4 + j)) { all = false; break; }
        const uint32_t a = w[4 + j]; auto it = m.stores.find(a);
        if (!m.is_fn_var(a) || it == m.stores.end()) { all = false; break; }
        for (size_t s : it->second) { uint32_t cv; if (!m.const_u32(m.in[s][2], &cv) || cv >= 32) { all = false; break; } }
    }
    *k_lt32 = all && calls > 0;
    return true;
}
int pass_xor(Mod &m, etr_vkn_sh_stats *st) {
    int n = 0;
    for (size_t i = 0; i < m.in.size(); i++) {
        if (Mod::op(m.in[i]) != OpGroupNonUniformShuffle || m.in[i].size() != 6) continue;
        const uint32_t idx = m.in[i][5]; const auto *v = m.d(m.resolve(idx)); if (!v) continue;
        uint32_t z = 0; bool need32 = false, shape = false;
        if (Mod::op(*v) == OpBitwiseOr && v->size() == 5) {   // warp32: (id & 0x60) | ((id & 31) ^ K)
            for (int s = 0; s < 2 && !shape; s++) {
                uint32_t x; if (!m.and_const((*v)[3 + s], 96, &x) || !m.lane_raw(x)) continue;
                const auto *q = m.d(m.resolve((*v)[4 - s])); if (!q || Mod::op(*q) != OpBitwiseXor || q->size() != 5) continue;
                for (int t = 0; t < 2 && !shape; t++) { uint32_t y; if (m.and_const((*q)[3 + t], 31, &y) && m.lane_raw(y)) { z = (*q)[4 - t]; shape = true; need32 = true; } }
            }
        } else if (Mod::op(*v) == OpBitwiseXor && v->size() == 5) {   // raw: id ^ K
            for (int t = 0; t < 2 && !shape; t++) if (m.lane_raw((*v)[3 + t])) { z = (*v)[4 - t]; shape = true; }
        }
        if (!shape) continue;
        uint32_t kc = 0, param = 0; bool lt32 = false;
        if (!k_source(m, z, i, &kc, &param, &lt32) || (need32 && !lt32)) { st->xor_skip++; continue; }
        const uint32_t tu = m.type_int(0);   // (may insert before the functions: find the shuffle again)
        uint32_t kid;
        if (!param) kid = m.const_uint(kc);
        else kid = 0;
        size_t at = i; while (at < m.in.size() && !(Mod::op(m.in[at]) == OpGroupNonUniformShuffle && m.in[at].size() == 6 && m.in[at][5] == idx)) at++;
        if (at == m.in.size()) { at = 0; while (at < m.in.size() && !(Mod::op(m.in[at]) == OpGroupNonUniformShuffle && m.in[at].size() == 6 && m.in[at][5] == idx)) at++; }
        if (at == m.in.size()) { st->xor_skip++; continue; }
        std::vector<std::vector<uint32_t>> add;
        if (param) {
            const uint32_t pt = m.pointee(m.type_of(param)); uint32_t sign = 0;
            if (!m.is_int32(pt, &sign)) { st->xor_skip++; continue; }
            const uint32_t ld = m.fresh(); add.push_back(I(OpLoad, {pt, ld, param}));
            if (sign) { kid = m.fresh(); add.push_back(I(OpBitcast, {tu, kid, ld})); } else kid = ld;
        }
        auto &w = m.in[at];
        add.push_back(I(OpGroupNonUniformShuffleXor, {w[1], w[2], w[3], w[4], kid}));
        m.in.erase(m.in.begin() + (ptrdiff_t)at);
        m.in.insert(m.in.begin() + (ptrdiff_t)at, add.begin(), add.end());
        m.reindex(); st->xor_fold++; n++; i = at + add.size() - 1;
    }
    return n;
}

// ---------------------------------------------------------------- UNI
bool uniform(const Mod &m, uint32_t id, uint32_t block, int depth) {
    if (depth > 24) return false;
    const size_t k = m.di(id); if (k == SIZE_MAX) return false;
    const auto &w = m.in[k]; const uint32_t o = Mod::op(w);
    if ((o >= OpConstantTrue && o <= 46) || (o >= 48 && o <= 52)) return true;   // constants, spec constants
    switch (o) {
    case OpLoad: {
        if (w.size() < 4) return false;
        auto b = m.builtin.find(w[3]);
        if (b != m.builtin.end()) return b->second == 24 || b->second == 26 || b->second == 36 || b->second == 38 || b->second == 40;   // NumWorkgroups, WorkgroupId, SubgroupSize, NumSubgroups, SubgroupId
        if (!m.is_fn_var(w[3])) return false;
        auto it = m.stores.find(w[3]); if (it == m.stores.end() || it->second.size() != 1) return false;
        const size_t s = it->second[0]; if (m.blk[s] != block || m.blk[k] != block || s > k) return false;
        return uniform(m, m.in[s][2], block, depth + 1);
    }
    case 334: case 335: case 336: case 338: case 339: case 342: case 343: case 344:   // votes, broadcast-first, ballot and its counts / finds
        return m.blk[k] == block;
    case OpExtInst:
        if (w.size() < 5 || w[3] != m.glsl) return false;
        if (!(w[4] == 73 || w[4] == 74 || w[4] == 75 || w[4] == 38 || w[4] == 39 || w[4] == 41 || w[4] == 42)) return false;
        for (size_t a = 5; a < w.size(); a++) if (!uniform(m, w[a], block, depth + 1)) return false;
        return true;
    case OpCompositeExtract: return w.size() >= 5 && uniform(m, w[3], block, depth + 1);
    case OpBitcast: case OpCopyObject: case 113: case 114: case 128: case 130: case 132: case 164: case 165: case 166: case 167: case 168:
    case OpSelect: case 170: case 171: case 172: case 173: case 174: case 175: case 176: case 177: case 194: case 195: case 196:
    case OpBitwiseOr: case OpBitwiseXor: case OpBitwiseAnd: case 200: case 205:
        for (size_t a = 3; a < w.size(); a++) if (!uniform(m, w[a], block, depth + 1)) return false;
        return w.size() >= 4;
    default: return false;
    }
}
// ---------------------------------------------------------------- UNI by the flow [4.2 28.11] (ETR_SH_UNI_FLOW)
// The text proof above gives up as soon as the lane travels through a register of the translator stored in another block - and the wide
// ballot's leader always does (found before the leader's `if`, used after it): 41 of the 72 leader shuffles of the six wide modules stayed
// behind the run-time test with the shuffle (a waterfall loop on Turnip) kept as the slow path. Here the same claim is proven over the
// function's control flow. "Uniform at block X" = every lane that runs one dynamic instance of X holds the same value.
//   - ok(D, C): block D dominates C and every loop construct (OpLoopMerge: dominated by the header, not by the merge block) holding D
//     also holds C. Then the lanes of one dynamic instance of C all ran the SAME dynamic instance of D (same iteration of every loop
//     around D), so a value uniform at D is uniform at C. A value leaving its loop is refused: lanes may have left at different rounds.
//   - a load of a Function variable: its reaching write must be one OpStore S - the last write before the load in the load's block, else
//     the last write of the nearest block with a write that dominates it (ok() as above) with no other write of the variable on any path
//     from S to the load that does not pass S's block again (reachability with that block removed). A "write" is any use of the variable
//     but a load: stores, access chains, calls that take it.
//   - an SSA value: its block must be ok() for the place that uses it; then its operands at its own block (the same rules as above:
//     constants, uniform built-ins, ballots / votes / broadcast-first, pure arithmetic of those).
struct Flow {
    const Mod &m; size_t f0 = 0, f1 = 0; bool valid = false;
    std::vector<uint32_t> lab; std::unordered_map<uint32_t, int> bi;
    std::vector<std::vector<int>> succ; std::vector<std::vector<uint64_t>> dom; std::vector<std::pair<int, int>> loops;
    std::unordered_map<uint32_t, std::vector<size_t>> writes;   // Function variable -> the instructions that may write it
    std::unordered_set<uint32_t> vars;
    Flow(const Mod &mm, size_t at) : m(mm) {
        if (at >= m.in.size() || m.fn[at] == SIZE_MAX) return;
        f0 = m.fn[at]; f1 = f0; while (f1 < m.in.size() && Mod::op(m.in[f1]) != OpFunctionEnd) f1++;
        for (size_t i = f0; i < f1; i++) {
            const auto &w = m.in[i]; const uint32_t o = Mod::op(w);
            if (o == OpLabel) { bi[w[1]] = (int)lab.size(); lab.push_back(w[1]); }
            if (o == OpVariable && w.size() >= 4 && w[3] == StFunction) vars.insert(w[2]);
        }
        const int n = (int)lab.size(); if (!n || n > 8192) return;
        succ.assign((size_t)n, {}); std::vector<std::pair<int, uint32_t>> lm; int cur = -1; bool bad = false;
        auto edge = [&](int b, uint32_t l) { auto it = bi.find(l); if (it == bi.end() || b < 0) bad = true; else succ[(size_t)b].push_back(it->second); };
        for (size_t i = f0; i < f1; i++) {
            const auto &w = m.in[i]; const uint32_t o = Mod::op(w);
            if (o == OpLabel) { cur = bi[w[1]]; continue; }
            if (o == OpLoopMerge && w.size() >= 3) lm.push_back({cur, w[1]});
            else if (o == OpBranch && w.size() == 2) edge(cur, w[1]);
            else if (o == OpBranchConditional && w.size() >= 4) { edge(cur, w[2]); edge(cur, w[3]); }
            else if (o == 251) {   // OpSwitch (32-bit selector: literal, label pairs)
                if (w.size() < 3 || ((w.size() - 3) & 1)) { bad = true; continue; }
                edge(cur, w[2]); for (size_t q = 4; q < w.size(); q += 2) edge(cur, w[q]);
            }
            if (cur < 0 || o == OpPhi) continue;
            // the writes: every use of a Function variable but a load of it (the variable's own definition aside)
            for (size_t q = 1; q < w.size(); q++) {
                if (!vars.count(w[q])) continue;
                if (o == OpVariable && q == 2) continue;
                if (o == OpLoad && q == 3) continue;
                writes[w[q]].push_back(i);
            }
        }
        for (auto &l : lm) { auto it = bi.find(l.second); if (it == bi.end() || l.first < 0) bad = true; else loops.push_back({l.first, it->second}); }
        if (bad) return;
        const size_t W = ((size_t)n + 63) / 64;
        dom.assign((size_t)n, std::vector<uint64_t>(W, ~0ull)); std::vector<std::vector<int>> pred((size_t)n);
        for (int b = 0; b < n; b++) for (int t : succ[(size_t)b]) pred[(size_t)t].push_back(b);
        std::fill(dom[0].begin(), dom[0].end(), 0ull); dom[0][0] = 1;
        for (bool ch = true; ch;) {
            ch = false;
            for (int b = 1; b < n; b++) {
                if (pred[(size_t)b].empty()) continue;   // unreachable: stays "dominated by everything" (it never runs)
                std::vector<uint64_t> d(W, ~0ull);
                for (int p : pred[(size_t)b]) for (size_t k = 0; k < W; k++) d[k] &= dom[(size_t)p][k];
                d[(size_t)b / 64] |= 1ull << (b % 64);
                if (d != dom[(size_t)b]) { dom[(size_t)b].swap(d); ch = true; }
            }
        }
        valid = true;
    }
    int block_of(size_t i) const { if (i < f0 || i >= f1 || !m.blk[i]) return -1; auto it = bi.find((uint32_t)m.blk[i]); return it == bi.end() ? -1 : it->second; }
    bool dominates(int a, int b) const { return (dom[(size_t)b][(size_t)a / 64] >> (a % 64)) & 1; }
    bool ok(int d, int c) const {
        if (d < 0 || c < 0) return false;
        if (d == c) return true;
        if (!dominates(d, c)) return false;
        for (auto &l : loops) {
            const bool in_d = dominates(l.first, d) && !dominates(l.second, d), in_c = dominates(l.first, c) && !dominates(l.second, c);
            if (in_d && !in_c) return false;
        }
        return true;
    }
    // is `to` reachable from the successors of `from` on a path that never enters `avoid`
    bool reach(int from, int to, int avoid) const {
        std::vector<char> seen(lab.size(), 0); std::vector<int> st;
        for (int t : succ[(size_t)from]) if (t != avoid && !seen[(size_t)t]) { seen[(size_t)t] = 1; st.push_back(t); }
        while (!st.empty()) {
            const int b = st.back(); st.pop_back(); if (b == to) return true;
            for (int t : succ[(size_t)b]) if (t != avoid && !seen[(size_t)t]) { seen[(size_t)t] = 1; st.push_back(t); }
        }
        return false;
    }
    // the one OpStore whose value the load at instruction k reads on every path (SIZE_MAX: not provable)
    size_t reaching(uint32_t p, size_t k) const {
        const int C = block_of(k); if (C < 0) return SIZE_MAX;
        auto it = writes.find(p); if (it == writes.end()) return SIZE_MAX;
        const auto &ws = it->second; size_t cand = SIZE_MAX;
        auto is_store = [&](size_t i) { const auto &w = m.in[i]; return Mod::op(w) == OpStore && w.size() >= 3 && w[1] == p && w[2] != p; };
        for (size_t i : ws) if (block_of(i) == C && i < k) cand = cand == SIZE_MAX ? i : std::max(cand, i);
        if (cand != SIZE_MAX) return is_store(cand) ? cand : SIZE_MAX;
        int D = -1;
        for (size_t i : ws) { const int b = block_of(i); if (b < 0) return SIZE_MAX; if (b != C && dominates(b, C) && (D < 0 || dominates(D, b))) D = b; }
        if (D < 0 || !ok(D, C)) return SIZE_MAX;
        for (size_t i : ws) if (block_of(i) == D) cand = cand == SIZE_MAX ? i : std::max(cand, i);
        if (cand == SIZE_MAX || !is_store(cand)) return SIZE_MAX;
        for (size_t i : ws) {
            const int b = block_of(i);
            if (b == D) continue;                                            // before the candidate in its block
            if (b == C) { if (reach(C, C, D)) return SIZE_MAX; continue; }   // after the load: comes round without the candidate's block
            if (reach(D, b, D) && reach(b, C, D)) return SIZE_MAX;           // between the candidate and the load
        }
        return cand;
    }
    bool uniform(uint32_t id, int ctx, int depth) const {
        if (depth > 96) return false;
        const size_t k = m.di(id); if (k == SIZE_MAX) return false;
        const auto &w = m.in[k]; const uint32_t o = Mod::op(w);
        if ((o >= OpConstantTrue && o <= 46) || (o >= 48 && o <= 52)) return true;
        const int bx = block_of(k); if (bx < 0 || !ok(bx, ctx)) return false;
        switch (o) {
        case OpLoad: {
            if (w.size() < 4) return false;
            auto b = m.builtin.find(w[3]);
            if (b != m.builtin.end()) return b->second == 24 || b->second == 26 || b->second == 36 || b->second == 38 || b->second == 40;
            if (!vars.count(w[3])) return false;
            const size_t s = reaching(w[3], k); if (s == SIZE_MAX) return false;
            return uniform(m.in[s][2], block_of(s), depth + 1);
        }
        case 334: case 335: case 336: case 338: case 339: case 342: case 343: case 344: return true;   // uniform at their own block; ok() brought it here
        case OpExtInst:
            if (w.size() < 5 || w[3] != m.glsl) return false;
            if (!(w[4] == 73 || w[4] == 74 || w[4] == 75 || w[4] == 38 || w[4] == 39 || w[4] == 41 || w[4] == 42)) return false;
            for (size_t a = 5; a < w.size(); a++) if (!uniform(w[a], bx, depth + 1)) return false;
            return true;
        case OpCompositeExtract: return w.size() >= 5 && uniform(w[3], bx, depth + 1);
        case OpBitcast: case OpCopyObject: case 113: case 114: case 128: case 130: case 132: case 154: case 155: case 164: case 165: case 166: case 167: case 168:
        case OpSelect: case 170: case 171: case 172: case 173: case 174: case 175: case 176: case 177: case 178: case 179: case 194: case 195: case 196:
        case OpBitwiseOr: case OpBitwiseXor: case OpBitwiseAnd: case 200: case 204: case 205:
            for (size_t a = 3; a < w.size(); a++) if (!uniform(w[a], bx, depth + 1)) return false;
            return w.size() >= 4;
        default: return false;
        }
    }
};
// the block of instruction i: its label, and whether it may be split (not a loop header: the split would move its OpLoopMerge)
bool splittable(const Mod &m, size_t i, size_t *b0, uint32_t *label) {
    if (m.fn[i] == SIZE_MAX || !m.blk[i]) return false;
    size_t a = i; while (a > 0 && Mod::op(m.in[a]) != OpLabel) a--;
    size_t b = i; while (b < m.in.size() && !(Mod::op(m.in[b]) >= OpBranch && Mod::op(m.in[b]) <= 255)) b++;
    for (size_t k = a; k < b; k++) if (Mod::op(m.in[k]) == OpLoopMerge) return false;
    *b0 = a; *label = m.in[a][1]; return true;
}
// after a split of block `label` (the new code ends before index `from`): OpPhi of its successors get the tail `tail` as their parent
void phi_fix(Mod &m, size_t from, uint32_t label, uint32_t tail) {
    size_t f = from; while (f > 0 && Mod::op(m.in[f]) != OpFunction) f--;
    for (size_t k = f; k < m.in.size() && Mod::op(m.in[k]) != OpFunctionEnd; k++) {
        auto &w = m.in[k]; if (Mod::op(w) != OpPhi) continue;
        for (size_t q = 4; q < w.size(); q += 2) if (w[q] == label) w[q] = tail;
    }
}
int pass_uni(Mod &m, etr_vkn_sh_stats *st, bool dyn, bool flow) {
    uint32_t lane_var = 0; for (auto &b : m.builtin) if (b.second == BuiltInSubgroupLocalInvocationId) lane_var = b.first;
    std::unordered_set<uint32_t> done;   // the shuffles of our slow paths
    int n = 0;
    for (size_t i = 0; i < m.in.size(); i++) {
        if (Mod::op(m.in[i]) != OpGroupNonUniformShuffle || m.in[i].size() != 6 || done.count(m.in[i][2])) continue;
        const uint32_t L = m.in[i][5], T = m.in[i][1], res = m.in[i][2];
        uint32_t sign = 0;
        bool proven = uniform(m, L, (uint32_t)m.blk[i], 0);
        if (!proven && flow) {   // [4.2 28.11] the same claim over the control flow (the leader of the wide ballot lives in a register)
            const Flow fl(m, i);
            if (fl.valid && fl.uniform(L, fl.block_of(i), 0)) { proven = true; st->uni_flow++; }
        }
        const bool isf = m.is_f32(T), isi = m.is_int32(T, &sign);
        size_t b0 = 0; uint32_t label = 0;
        if (!lane_var || (!isf && !isi) || (!proven && (!dyn || !splittable(m, i, &b0, &label)))) { st->uni_skip++; continue; }
        const uint32_t tu = m.type_int(0), tb = m.type_bool(), c0 = m.const_uint(0);
        m.need_cap(CapArithmetic); if (!proven) m.need_cap(CapVote);
        size_t at = 0; while (at < m.in.size() && !(Mod::op(m.in[at]) == OpGroupNonUniformShuffle && m.in[at].size() == 6 && m.in[at][2] == res)) at++;
        if (at == m.in.size()) { st->uni_skip++; continue; }
        const auto w = m.in[at];
        const uint32_t lt = m.pointee(m.type_of(lane_var)) ? m.pointee(m.type_of(lane_var)) : tu;
        const uint32_t id = m.fresh(), eq = m.fresh(), sel = m.fresh(), red = m.fresh();
        std::vector<std::vector<uint32_t>> add;
        // not proven from the text: if (AllEqual(L)) { the OR } else { the shuffle as it was } -> OpPhi. Exact on both paths; the waterfall
        // loop runs only when the lanes really ask for different sources.
        const uint32_t L_fast = proven ? 0 : m.fresh(), L_slow = proven ? 0 : m.fresh(), L_m = proven ? 0 : m.fresh();
        const uint32_t r_fast = proven ? res : m.fresh(), r_slow = proven ? 0 : m.fresh();
        if (!proven) {
            const uint32_t all = m.fresh();
            add.push_back(I(OpGroupNonUniformAllEqual, {tb, all, w[3], L}));
            add.push_back(I(OpSelectionMerge, {L_m, 0})); add.push_back(I(OpBranchConditional, {all, L_fast, L_slow}));
            add.push_back(I(OpLabel, {L_fast}));
        }
        add.push_back(I(OpLoad, {lt, id, lane_var}));
        add.push_back(I(OpIEqual, {tb, eq, id, L}));
        uint32_t vu = w[4];
        if (!(isi && !sign)) { vu = m.fresh(); add.push_back(I(OpBitcast, {tu, vu, w[4]})); }
        add.push_back(I(OpSelect, {tu, sel, eq, vu, c0}));
        add.push_back(I(OpGroupNonUniformBitwiseOr, {tu, red, w[3], 0u, sel}));
        if (isi && !sign) add.push_back(I(OpCopyObject, {T, r_fast, red})); else add.push_back(I(OpBitcast, {T, r_fast, red}));
        if (!proven) {
            add.push_back(I(OpBranch, {L_m}));
            add.push_back(I(OpLabel, {L_slow}));
            add.push_back(I(OpGroupNonUniformShuffle, {T, r_slow, w[3], w[4], L})); add.push_back(I(OpBranch, {L_m}));
            add.push_back(I(OpLabel, {L_m}));
            add.push_back(I(OpPhi, {T, res, r_fast, L_fast, r_slow, L_slow}));
            done.insert(r_slow);
        }
        m.in.erase(m.in.begin() + (ptrdiff_t)at);
        m.in.insert(m.in.begin() + (ptrdiff_t)at, add.begin(), add.end());
        if (!proven) phi_fix(m, at + add.size(), label, L_m);
        m.reindex(); if (proven) st->uni_fold++; else st->uni_dyn++;
        n++; i = at + add.size() - 1;
    }
    return n;
}

// ---------------------------------------------------------------- ATOM
uint32_t reduce_op(uint32_t atomic) {
    switch (atomic) {
    case 234: return 349; case 236: return 353; case 237: return 354; case 238: return 356; case 239: return 357;
    case 240: return 359; case 241: return 360; case 242: return 361; default: return 0;
    }
}
bool used(const Mod &m, uint32_t id, size_t self) {
    // a use = any reference but OpName and an OpStore into a Function variable that nothing loads (the translator's dead register)
    std::unordered_set<uint32_t> loaded;
    for (const auto &w : m.in) if (Mod::op(w) == OpLoad && w.size() >= 4) loaded.insert(w[3]);
    for (size_t i = 0; i < m.in.size(); i++) {
        if (i == self) continue;
        const auto &w = m.in[i]; const uint32_t o = Mod::op(w);
        if (o == 5 || o == 6) continue;   // names
        if (o == OpStore && w.size() >= 3 && w[2] == id && w[1] != id && m.is_fn_var(w[1]) && !loaded.count(w[1])) continue;
        for (size_t a = 1; a < w.size(); a++) if (w[a] == id) return true;   // (a literal equal to the id counts too: conservative)
    }
    return false;
}
int pass_atom(Mod &m, etr_vkn_sh_stats *st) {
    int n = 0;
    std::unordered_set<uint32_t> done;   // result ids of the atomics we wrote
    for (size_t i = 0; i < m.in.size(); i++) {
        const uint32_t o = Mod::op(m.in[i]);
        if (!reduce_op(o) || m.in[i].size() != 7 || done.count(m.in[i][2])) continue;
        const auto a = m.in[i];
        const uint32_t T = a[1], res = a[2], ptr = a[3];
        bool ok = m.is_int32(T) && !used(m, res, i) && m.fn[i] != SIZE_MAX && m.blk[i];
        std::vector<uint32_t> dyn;
        if (ok) {
            const auto *c = m.d(ptr);
            ok = c && (Mod::op(*c) == OpAccessChain || Mod::op(*c) == OpInBoundsAccessChain) && c->size() >= 4;
            if (ok) {
                const auto *base = m.d((*c)[3]);
                ok = base && Mod::op(*base) == OpVariable && m.fn[m.di((*c)[3])] == SIZE_MAX && base->size() >= 4 && ((*base)[3] == 12 || (*base)[3] == 2 || (*base)[3] == 4);
                for (size_t k = 4; ok && k < c->size(); k++) { uint32_t cv; if (!m.const_u32((*c)[k], &cv)) dyn.push_back((*c)[k]); }
            }
        }
        size_t b0 = 0; uint32_t label = 0;
        if (ok) ok = splittable(m, i, &b0, &label);
        if (!ok) { st->atom_skip++; continue; }
        const uint32_t tb = m.type_bool(), scope = m.const_uint(ScSubgroup);
        const uint32_t ctrue = dyn.empty() ? m.const_true() : 0;
        m.need_cap(CapGroupNonUniform); m.need_cap(CapVote); m.need_cap(CapArithmetic);
        size_t at = 0; while (at < m.in.size() && !(Mod::op(m.in[at]) == o && m.in[at].size() == 7 && m.in[at][2] == res)) at++;
        if (at == m.in.size()) { st->atom_skip++; continue; }
        std::vector<std::vector<uint32_t>> add;
        uint32_t eq = ctrue;
        for (uint32_t x : dyn) {
            const uint32_t e = m.fresh(); add.push_back(I(OpGroupNonUniformAllEqual, {tb, e, scope, x}));
            if (!eq) eq = e; else { const uint32_t a2 = m.fresh(); add.push_back(I(OpLogicalAnd, {tb, a2, eq, e})); eq = a2; }
        }
        const uint32_t L_agg = m.fresh(), L_do = m.fresh(), L_m2 = m.fresh(), L_plain = m.fresh(), L_m = m.fresh();
        const uint32_t red = m.fresh(), el = m.fresh(), r1 = m.fresh(), r2 = m.fresh();
        add.push_back(I(OpSelectionMerge, {L_m, 0})); add.push_back(I(OpBranchConditional, {eq, L_agg, L_plain}));
        add.push_back(I(OpLabel, {L_agg}));
        add.push_back(I(reduce_op(o), {T, red, scope, 0u, a[6]}));
        add.push_back(I(OpGroupNonUniformElect, {tb, el, scope}));
        add.push_back(I(OpSelectionMerge, {L_m2, 0})); add.push_back(I(OpBranchConditional, {el, L_do, L_m2}));
        add.push_back(I(OpLabel, {L_do}));
        add.push_back(I(o, {T, r1, a[3], a[4], a[5], red})); add.push_back(I(OpBranch, {L_m2}));
        add.push_back(I(OpLabel, {L_m2})); add.push_back(I(OpBranch, {L_m}));
        add.push_back(I(OpLabel, {L_plain}));
        add.push_back(I(o, {T, r2, a[3], a[4], a[5], a[6]})); add.push_back(I(OpBranch, {L_m}));
        add.push_back(I(OpLabel, {L_m}));
        done.insert(r1); done.insert(r2);
        // the translator's store of the result into its register variable (never loaded: used() let it pass) goes with the result
        for (size_t k = m.in.size(); k-- > 0;) {
            const auto &sw = m.in[k];
            if (Mod::op(sw) == OpStore && sw.size() >= 3 && sw[2] == res) { m.in.erase(m.in.begin() + (ptrdiff_t)k); if (k < at) at--; }
        }
        m.in.erase(m.in.begin() + (ptrdiff_t)at);
        m.in.insert(m.in.begin() + (ptrdiff_t)at, add.begin(), add.end());
        phi_fix(m, at + add.size(), label, L_m);   // OpPhi of the old block's successors: their parent is now the tail L_m
        m.reindex(); st->atom_agg++; n++; i = at + add.size() - 1;
    }
    return n;
}

// ---------------------------------------------------------------- interface
std::vector<std::vector<uint32_t>> iface(const uint32_t *w, size_t n) {
    std::vector<std::vector<uint32_t>> o;
    for (size_t i = 5; i < n;) {
        const uint32_t c = w[i] >> 16, op = w[i] & 0xffff; if (!c || i + c > n) break;
        if (op == OpEntryPoint || op == OpExecutionMode || op == 331 || op == OpDecorate || op == OpMemberDecorate || op == 332 ||
            (op == OpVariable && c >= 4 && w[i + 3] != StFunction))
            o.emplace_back(w + i, w + i + c);
        if (op == OpFunction) break;
        i += c;
    }
    std::sort(o.begin(), o.end());
    return o;
}
}   // namespace

extern "C" uint32_t etr_vkn_sh_shuffles(const uint32_t *w, size_t n) {
    uint32_t k = 0;
    for (size_t i = 5; w && i < n;) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == OpGroupNonUniformShuffle) k++; i += c; }
    return k;
}

extern "C" int etr_vkn_sh_iface_same(const uint32_t *a, size_t na, const uint32_t *b, size_t nb, char *why, size_t wn) {
    if (why && wn) why[0] = 0;
    const auto x = iface(a, na), y = iface(b, nb);
    if (x == y) return 1;
    if (why && wn) snprintf(why, wn, "interface differs (%zu / %zu entry, mode, decoration and module-scope variable instructions)", x.size(), y.size());
    return 0;
}

extern "C" size_t etr_vkn_sh_rewrite(const uint32_t *w, size_t n, uint32_t passes, uint32_t sg_ops, etr_vkn_sh_stats *st, uint32_t **out) {
    etr_vkn_sh_stats local; if (!st) st = &local; memset(st, 0, sizeof *st);
    *out = nullptr;
    Mod m; if (!w || !m.decode(w, n)) return 0;
    int k = 0;
    if ((passes & ETR_SH_XOR) && (sg_ops & SgShuffle)) k += pass_xor(m, st);
    if ((passes & ETR_SH_UNI) && (sg_ops & SgArith)) k += pass_uni(m, st, (sg_ops & SgVote) != 0, (passes & ETR_SH_UNI_FLOW) != 0);
    if ((passes & ETR_SH_ATOM) && (sg_ops & (SgBasic | SgVote | SgArith)) == (SgBasic | SgVote | SgArith)) k += pass_atom(m, st);
    for (auto &x : m.in) if (Mod::op(x) == OpGroupNonUniformShuffle) st->shfl_left++;
    if (!k) return 0;
    const std::vector<uint32_t> o = m.encode();
    char why[160];
    if (!etr_vkn_sh_iface_same(w, n, o.data(), o.size(), why, sizeof why)) return 0;   // never: the rules add no interface
    uint32_t *p = static_cast<uint32_t *>(malloc(o.size() * 4)); if (!p) return 0;
    memcpy(p, o.data(), o.size() * 4); *out = p;
    return o.size();
}
