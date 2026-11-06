// [ETERNAL] Storage buffers from UBO-held addresses as guarded physical pointers (DM_GFX_BDA, VK_KHR_buffer_device_address).
// On the Switch a global-memory access of the Maxwell code is a bare 64-bit GPU address: the shader may touch anything mapped
// after it, there is no size. Ryujinx's GlobalToStorage turned those accesses into storage buffers whose base is a 64-bit
// pointer in a game uniform buffer (source 11); the host then had to bind a VkBuffer of some SIZE, guessed from a lighting ABI,
// a word next to the pointer, or the rest of the pool capped at 256 KiB. The cap truncated the light-binning lists; a wider
// range made the readback copies of WRITTEN ranges clobber neighbouring guest data (the whole range is copied back after the
// GPU). This pass keeps the descriptor (same set / binding / type, so pipeline layouts, warm-up records and descriptor memos
// stay valid) but changes what is bound: a 32-byte pointer block (XbgBdaPointerBlock) that the host fills per draw with the
// device address of the guest memory itself when it is zero-copy (no copy, no size, no writeback), or of the snapshot copy
// otherwise. Every data access becomes
//     in = idx < limit_words;  p = in ? base + idx * 4 : oob;   load / store / atomic through p (PhysicalStorageBuffer)
// so an access past the limit (the chunk end, or the old cap in DM_GFX_BDA_LIMIT=cap) lands in a scratch slot instead of
// faulting the GPU (a physical pointer has no robustBufferAccess), and mode 2 counts those accesses per (shader, binding) in
// that slot: the diagnostic for writes the 256 KiB cap used to hide.
// [ETERNAL zcfix] An out-of-range LOAD returns 0 (OpSelect after it), as robustBufferAccess2 and NVN's zero pages do: the scratch word it
// reads is what any shader's out-of-range stores left there, and a loop bound or count read past the limit then ran on garbage. Mode 2
// counted with an OpAtomicIAdd of (in ? 0 : 1) on ONE word for EVERY access, in range or not: every storage access of every converted
// shader serialized on a system-memory atomic (the player model's skinning vertex shader in the lobby: millions per draw; the device run
// that lost the device used GUARD=2). Now only out-of-range invocations count: the block is split at the access,
//     OpSelectionMerge %cont; OpBranchConditional %in %cont %count; %count: atomic add 1; OpBranch %cont; %cont: rest of the block
// with the successors' OpPhi parents moved to the last %cont (a loop header block, whose OpLoopMerge must stay in it, keeps the old form).
// Only the exact translator form is converted:
//     %p = OpAccessChain %_ptr_Uniform_uint %var %int_0 %idx     used by OpLoad / OpStore / OpAtomic* only
// with %var a Uniform BufferBlock { uint data[]; }. Anything else leaves the binding untouched (the host binds it as before).
#include "xbg_spirv_bda.h"

#include <cstring>
#include <map>
#include <set>
#include <unordered_map>

namespace {
enum : uint32_t {
    OpExtension = 10, OpExtInstImport = 11, OpMemoryModel = 14, OpCapability = 17, OpTypeBool = 20, OpTypeInt = 21,
    OpPhi = 245, OpLoopMerge = 246, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250,
    OpTypeRuntimeArray = 29, OpTypeStruct = 30, OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpVariable = 59,
    OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpUConvert = 113, OpConvertUToPtr = 120,
    OpBitcast = 124, OpIAdd = 128, OpSelect = 169, OpULessThan = 176, OpShiftLeftLogical = 196, OpAtomicLoad = 227,
    OpAtomicStore = 228, OpAtomicExchange = 229, OpAtomicIAdd = 234, OpAtomicXor = 242, OpDecorate = 71, OpMemberDecorate = 72,
    DecBlock = 2, DecBufferBlock = 3, DecNonWritable = 24, DecBinding = 33, DecDescriptorSet = 34, DecOffset = 35,
    CapInt64 = 11, CapPhysicalStorageBufferAddresses = 5347, AddressingPhysicalStorageBuffer64 = 5348,
    ScUniform = 2, ScPhysicalStorageBuffer = 5349, MemAligned = 2,
};
// Word w (1 = the first after the opcode) of a function-body instruction holds a literal, not an id (xbg_spirv_temps.cpp).
bool literal_at(uint32_t op, uint32_t w) {
    switch (op) {
    case 8: return w >= 2;                       // OpLine
    case 12: return w == 4;                      // OpExtInst: the instruction number
    case OpVariable: return w == 3;              // storage class
    case OpLoad: return w >= 4;                  // memory operands
    case 62: case 63: return w >= 3;             // OpStore, OpCopyMemory: memory operands
    case 68: return w == 3;                      // OpArrayLength: member index
    case 79: case 82: return w >= 5;             // OpVectorShuffle components, OpCompositeInsert indexes
    case 81: return w >= 4;                      // OpCompositeExtract indexes
    case 246: return w >= 3;                     // OpLoopMerge
    case 247: return w >= 2;                     // OpSelectionMerge
    case 250: return w >= 4;                     // OpBranchConditional weights
    case 251: return w >= 3;                     // OpSwitch literals and labels
    case 87: case 88: case 91: case 92: case 95: case 98: return w == 5;   // image sample / fetch / read operands mask
    case 89: case 90: case 93: case 94: case 96: case 97: return w == 6;
    case 99: return w == 4;                      // OpImageWrite
    default: return false;
    }
}
// The instruction produces a value whose type is word 1 (enough for the index operands the translator forms).
bool has_result_type(uint32_t op) {
    if (op == 12 || (op >= 43 && op <= 46) || op == 57 || op == 61 || op == 65 || op == 66 || (op >= 77 && op <= 83)) return true;
    if (op >= 109 && op <= 149) return true;     // conversions, arithmetic
    if (op >= 154 && op <= 179) return true;     // logical, select, compares
    if (op >= 194 && op <= 205) return true;     // shifts, bitwise, bit fields
    if (op == 245 || op == OpAtomicLoad || (op >= OpAtomicExchange && op <= OpAtomicXor)) return true;
    if (op >= 333 && op <= 366) return true;     // group non-uniform
    return false;
}
// [ETERNAL zcfix] block terminators (mode 2 splits the block an access is in): branch .. unreachable, terminate invocation, ignore intersection / terminate ray
bool terminator(uint32_t op) { return (op >= OpBranch && op <= 255) || op == 4416 || op == 4448 || op == 4449; }
struct Int { uint32_t width = 0; bool is_signed = false; };
struct Ptr { uint32_t sc = 0, pointee = 0; };
struct Module {
    const uint32_t *w; size_t n;
    std::unordered_map<uint32_t, Int> ints; uint32_t type_bool = 0;
    std::unordered_map<uint32_t, Ptr> ptrs;
    std::unordered_map<uint32_t, std::vector<uint32_t>> structs;
    std::unordered_map<uint32_t, uint32_t> rt_elem;                   // OpTypeRuntimeArray -> element
    std::unordered_map<uint32_t, uint32_t> var_type, var_sc, binding, set;
    std::set<uint32_t> nonwritable, buffer_blocks;
    std::unordered_map<uint32_t, uint32_t> id_type;                   // value id -> type
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> consts;         // (type, 32-bit value) -> id
    size_t first_function = 0, first_type = 0, after_caps = 0, after_exts = 0, memory_model = 0;
    bool int64_cap = false, psb_cap = false, psb_ext = false;
    bool parse() {
        if (n < 5 || w[0] != 0x07230203u) return false;
        bool caps_done = false, exts_done = false; first_function = first_type = 0; after_caps = after_exts = 5;
        for (size_t i = 5; i < n;) {
            uint32_t c = w[i] >> 16, op = w[i] & 0xffffu; if (!c || i + c > n) return false;
            if (op == OpCapability) { if (!caps_done) after_caps = i + c; if (c >= 2) { if (w[i + 1] == CapInt64) int64_cap = true; if (w[i + 1] == CapPhysicalStorageBufferAddresses) psb_cap = true; } }
            else caps_done = true;
            if (op == OpExtension) { if (!exts_done) after_exts = i + c; if (c >= 2 && !strcmp(reinterpret_cast<const char *>(&w[i + 1]), "SPV_KHR_physical_storage_buffer")) psb_ext = true; }
            else if (op != OpCapability) { exts_done = true; if (after_exts < after_caps) after_exts = after_caps; }
            if (op == OpMemoryModel) memory_model = i;
            if (!first_type && ((op >= 19 && op <= 39) || (op >= 41 && op <= 46) || op == OpVariable)) first_type = i;
            if (op == OpFunction) { first_function = i; break; }
            switch (op) {
            case OpTypeInt: if (c >= 4) ints[w[i + 1]] = {w[i + 2], w[i + 3] != 0}; break;
            case OpTypeBool: type_bool = w[i + 1]; break;
            case OpTypePointer: if (c >= 4) ptrs[w[i + 1]] = {w[i + 2], w[i + 3]}; break;
            case OpTypeStruct: structs[w[i + 1]].assign(w + i + 2, w + i + c); break;
            case OpTypeRuntimeArray: if (c >= 3) rt_elem[w[i + 1]] = w[i + 2]; break;
            case OpVariable: if (c >= 4) { var_type[w[i + 2]] = w[i + 1]; var_sc[w[i + 2]] = w[i + 3]; } break;
            case OpConstant: if (c == 4) consts[{w[i + 1], w[i + 3]}] = w[i + 2]; if (c >= 4) id_type[w[i + 2]] = w[i + 1]; break;
            case OpDecorate:
                if (c >= 4 && w[i + 2] == DecBinding) binding[w[i + 1]] = w[i + 3];
                if (c >= 4 && w[i + 2] == DecDescriptorSet) set[w[i + 1]] = w[i + 3];
                if (c >= 3 && w[i + 2] == DecNonWritable) nonwritable.insert(w[i + 1]);
                if (c >= 3 && w[i + 2] == DecBufferBlock) buffer_blocks.insert(w[i + 1]);
                break;
            default: break;
            }
            i += c;
        }
        if (!first_function || !memory_model || !first_type) return false;
        for (size_t i = first_function; i < n;) {   // value types inside the functions (index operands)
            uint32_t c = w[i] >> 16, op = w[i] & 0xffffu; if (!c || i + c > n) return false;
            if (has_result_type(op) && c >= 3) id_type[w[i + 2]] = w[i + 1];
            i += c;
        }
        return true;
    }
    uint32_t find_int(uint32_t width, bool is_signed) const { for (auto &t : ints) if (t.second.width == width && t.second.is_signed == is_signed) return t.first; return 0; }
    uint32_t find_ptr(uint32_t sc, uint32_t pointee) const { for (auto &p : ptrs) if (p.second.sc == sc && p.second.pointee == pointee) return p.first; return 0; }
    uint32_t find_const(uint32_t type, uint32_t value) const { auto it = consts.find({type, value}); return it == consts.end() ? 0 : it->second; }
    bool is_zero_const(uint32_t id) const { auto t = id_type.find(id); if (t == id_type.end()) return false; auto it = ints.find(t->second); return it != ints.end() && it->second.width == 32 && find_const(t->second, 0) == id; }
};
struct Candidate { uint32_t var = 0, binding = 0, elem = 0, elem_ptr = 0; bool written = false, ok = true; std::set<uint32_t> chains; };
}   // namespace

size_t xbg_spirv_bda_rewrite(const uint32_t *words, size_t count, const uint32_t *bindings, size_t nb, int mode,
                             std::vector<uint32_t> &out, std::vector<uint32_t> *converted) {
    out.clear(); if (converted) converted->clear();
    Module m{words, count}; if (!m.parse() || !nb) return 0;
    const uint32_t uint_t = m.find_int(32, false); if (!uint_t) return 0;
    // The variables to convert: set 0, a listed binding, Uniform, pointing to a BufferBlock { uint data[]; }.
    std::unordered_map<uint32_t, Candidate> cands;
    for (auto &v : m.var_type) {
        const uint32_t var = v.first; if (m.var_sc[var] != ScUniform) continue;
        auto b = m.binding.find(var); if (b == m.binding.end()) continue; auto s = m.set.find(var); if (s != m.set.end() && s->second != 0) continue;
        bool listed = false; for (size_t i = 0; i < nb; i++) if (bindings[i] == b->second) listed = true; if (!listed) continue;
        auto p = m.ptrs.find(v.second); if (p == m.ptrs.end()) continue; auto st = m.structs.find(p->second.pointee); if (st == m.structs.end() || st->second.size() != 1) continue;
        if (!m.buffer_blocks.count(p->second.pointee)) continue;
        auto rt = m.rt_elem.find(st->second[0]); if (rt == m.rt_elem.end() || rt->second != uint_t) continue;
        const uint32_t elem_ptr = m.find_ptr(ScUniform, uint_t); if (!elem_ptr) continue;
        Candidate c; c.var = var; c.binding = b->second; c.elem = uint_t; c.elem_ptr = elem_ptr; cands[var] = c;
    }
    if (cands.empty()) return 0;
    // Dry run over the functions: every use of a candidate must be the translator's access chain, every use of such a chain a
    // plain load / store / atomic. Anything else (pointer passed to a call, phi, OpArrayLength, copies) keeps the binding as it is.
    std::unordered_map<uint32_t, uint32_t> chain_var;   // access-chain result -> candidate variable
    auto bail = [&](uint32_t var) { auto c = cands.find(var); if (c != cands.end()) c->second.ok = false; };
    for (size_t i = m.first_function; i < count;) {
        uint32_t c = words[i] >> 16, op = words[i] & 0xffffu;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && c >= 4) {
            auto cv = cands.find(words[i + 3]);
            if (cv != cands.end()) {
                bool ok = c == 6 && words[i + 1] == cv->second.elem_ptr && m.is_zero_const(words[i + 4]);
                if (ok) { auto t = m.id_type.find(words[i + 5]); auto it = t == m.id_type.end() ? m.ints.end() : m.ints.find(t->second); ok = it != m.ints.end() && it->second.width == 32; }
                if (ok) { cv->second.chains.insert(words[i + 2]); chain_var[words[i + 2]] = cv->first; } else cv->second.ok = false;
                i += c; continue;
            }
        }
        for (uint32_t k = 1; k < c; k++) {
            if (literal_at(op, k)) continue; const uint32_t id = words[i + k];
            if (cands.count(id)) bail(id);   // a use other than its own access chain
            auto ch = chain_var.find(id); if (ch == chain_var.end()) continue;
            bool fine = false, write = false;
            if (op == OpLoad) fine = c == 4 && k == 3;
            else if (op == OpStore) { fine = c == 3 && k == 1; write = true; }
            else if (op == OpAtomicLoad) fine = k == 3;
            else if (op == OpAtomicStore) { fine = k == 1; write = true; }
            else if (op >= OpAtomicExchange && op <= OpAtomicXor) { fine = k == 3; write = true; }
            if (!fine) bail(ch->second); else if (write) cands[ch->second].written = true;
        }
        i += c;
    }
    size_t live = 0; for (auto &c : cands) if (c.second.ok) ++live; if (!live) return 0;
    // New ids and the constants / types the emitted code needs (existing ones reused: non-aggregate types must be unique).
    uint32_t bound = words[3]; auto fresh = [&] { return bound++; };
    uint32_t idx0 = 0, idx0_t = 0;   // the chains' first index: a zero constant, the member indices 1 / 2 take its type
    for (size_t i = m.first_function; i < count && !idx0;) { uint32_t c = words[i] >> 16, op = words[i] & 0xffffu;
        if ((op == OpAccessChain || op == OpInBoundsAccessChain) && c == 6 && chain_var.count(words[i + 2]) && cands[chain_var[words[i + 2]]].ok) { idx0 = words[i + 4]; idx0_t = m.id_type[idx0]; } i += c; }
    if (!idx0) return 0;
    uint32_t idx1 = m.find_const(idx0_t, 1), idx2 = m.find_const(idx0_t, 2);
    uint32_t ulong_t = m.find_int(64, false), bool_t = m.type_bool, ptr_u_ulong = ulong_t ? m.find_ptr(ScUniform, ulong_t) : 0;
    uint32_t uint_0 = m.find_const(uint_t, 0), uint_1 = m.find_const(uint_t, 1);
    const bool new_ulong = !ulong_t, new_bool = !bool_t, new_ptr_u_ulong = !ptr_u_ulong, new_idx1 = !idx1, new_idx2 = !idx2, new_uint_0 = !uint_0, new_uint_1 = !uint_1;
    if (new_ulong) ulong_t = fresh(); if (new_bool) bool_t = fresh(); if (new_ptr_u_ulong) ptr_u_ulong = fresh();
    if (new_idx1) idx1 = fresh(); if (new_idx2) idx2 = fresh(); if (new_uint_0) uint_0 = fresh(); if (new_uint_1) uint_1 = fresh();
    const uint32_t pb_t = fresh(), ptr_u_pb = fresh(), t_t = fresh(), ptr_p_t = fresh(), ptr_p_uint = fresh(), ulong_2 = fresh(), ulong_8 = fresh();
    // [ETERNAL zcfix] mode 2: which accesses split their block (their counting block, continuation label) and the label each split block's
    // terminator ends up after (the OpPhi parent its successors name). A block holding an OpLoopMerge is not split.
    struct Split { uint32_t cnt, cont; };
    std::unordered_map<uint32_t, Split> split; std::unordered_map<uint32_t, uint32_t> last_label, guard_in;   // guard_in: chain -> its `in`
    if (mode >= 2) {
        uint32_t cur = 0; bool loop = false; std::vector<uint32_t> pend;
        for (size_t i = m.first_function; i < count;) { const uint32_t c = words[i] >> 16, op = words[i] & 0xffffu;
            if (op == OpLabel && c >= 2) { cur = words[i + 1]; loop = false; pend.clear(); }
            else if (op == OpLoopMerge) loop = true;
            else if ((op == OpAccessChain || op == OpInBoundsAccessChain) && c == 6) { auto ch = chain_var.find(words[i + 2]); if (ch != chain_var.end() && cands[ch->second].ok) pend.push_back(words[i + 2]); }
            else if (terminator(op)) { if (!loop && cur) { uint32_t lastc = 0; for (uint32_t r : pend) { const Split s{fresh(), fresh()}; split[r] = s; lastc = s.cont; } if (lastc) last_label[cur] = lastc; } pend.clear(); }
            i += c; }
    }
    const uint32_t ptr_u_uint = m.find_ptr(ScUniform, uint_t);
    const uint32_t elem_ptr_t = ptr_u_uint;   // the chains' pointer type (the candidates were accepted against it)
    out.reserve(count + 64 + live * 8 + chain_var.size() * 40);
    auto emit = [&](std::initializer_list<uint32_t> ws) { uint32_t op = *ws.begin(); out.push_back(op | (uint32_t(ws.size()) << 16)); for (auto it = ws.begin() + 1; it != ws.end(); ++it) out.push_back(*it); };
    out.insert(out.end(), words, words + 5);
    bool caps_emitted = false, ext_emitted = false, decos_emitted = false, types_emitted = false;
    for (size_t i = 5; i < count;) {
        uint32_t c = words[i] >> 16, op = words[i] & 0xffffu;
        if (!caps_emitted && op != OpCapability) { caps_emitted = true; if (!m.int64_cap) emit({OpCapability, CapInt64}); if (!m.psb_cap) emit({OpCapability, CapPhysicalStorageBufferAddresses}); }
        if (caps_emitted && !ext_emitted && op != OpExtension) { ext_emitted = true;
            if (!m.psb_ext) { const char *e = "SPV_KHR_physical_storage_buffer"; uint32_t n = uint32_t((strlen(e) + 4) / 4); out.push_back(OpExtension | ((n + 1) << 16)); size_t at = out.size(); out.resize(at + n, 0); memcpy(&out[at], e, strlen(e)); } }
        if (i == m.memory_model) { out.insert(out.end(), words + i, words + i + c); out[out.size() - c + 1] = AddressingPhysicalStorageBuffer64; i += c; continue; }
        if (!decos_emitted && i == m.first_type) { decos_emitted = true;
            emit({OpDecorate, pb_t, DecBufferBlock}); emit({OpMemberDecorate, pb_t, 0, DecOffset, 0}); emit({OpMemberDecorate, pb_t, 1, DecOffset, 8}); emit({OpMemberDecorate, pb_t, 2, DecOffset, 16}); emit({OpMemberDecorate, pb_t, 3, DecOffset, 20});
            emit({OpDecorate, t_t, DecBlock}); emit({OpMemberDecorate, t_t, 0, DecOffset, 0});
            for (auto &cd : cands) if (cd.second.ok && !cd.second.written && !m.nonwritable.count(cd.first)) emit({OpDecorate, cd.first, DecNonWritable}); }
        if (op == OpVariable && c >= 4 && cands.count(words[i + 2]) && cands[words[i + 2]].ok) { i += c; continue; }   // re-declared below with the pointer-block type
        if (!types_emitted && i == m.first_function) { types_emitted = true;
            if (new_ulong) emit({OpTypeInt, ulong_t, 64, 0}); if (new_bool) emit({OpTypeBool, bool_t}); if (new_ptr_u_ulong) emit({OpTypePointer, ptr_u_ulong, ScUniform, ulong_t});
            if (new_idx1) emit({OpConstant, idx0_t, idx1, 1}); if (new_idx2) emit({OpConstant, idx0_t, idx2, 2}); if (new_uint_0) emit({OpConstant, uint_t, uint_0, 0}); if (new_uint_1) emit({OpConstant, uint_t, uint_1, 1});
            emit({OpConstant, ulong_t, ulong_2, 2, 0}); emit({OpConstant, ulong_t, ulong_8, XBG_BDA_OOB_COUNT_OFFSET, 0});
            emit({OpTypeStruct, pb_t, ulong_t, ulong_t, uint_t, uint_t}); emit({OpTypePointer, ptr_u_pb, ScUniform, pb_t});
            emit({OpTypeStruct, t_t, uint_t}); emit({OpTypePointer, ptr_p_t, ScPhysicalStorageBuffer, t_t}); emit({OpTypePointer, ptr_p_uint, ScPhysicalStorageBuffer, uint_t});
            for (auto &cd : cands) if (cd.second.ok) emit({OpVariable, ptr_u_pb, cd.first, ScUniform}); }
        if (i >= m.first_function) {
            if ((op == OpAccessChain || op == OpInBoundsAccessChain) && c == 6) { auto ch = chain_var.find(words[i + 2]);
                if (ch != chain_var.end() && cands[ch->second].ok) {
                    const uint32_t var = ch->second, res = words[i + 2], idx = words[i + 5];
                    uint32_t u = idx; if (m.ints[m.id_type[idx]].is_signed) { u = fresh(); emit({OpBitcast, uint_t, u, idx}); }
                    const uint32_t pb0 = fresh(), base = fresh(), pb1 = fresh(), oob = fresh(), pb2 = fresh(), lim = fresh(), in = fresh(), i64 = fresh(), off = fresh(), a = fresh(), sel = fresh(), p = fresh();
                    emit({OpAccessChain, ptr_u_ulong, pb0, var, idx0}); emit({OpLoad, ulong_t, base, pb0});
                    emit({OpAccessChain, ptr_u_ulong, pb1, var, idx1}); emit({OpLoad, ulong_t, oob, pb1});
                    emit({OpAccessChain, elem_ptr_t, pb2, var, idx2}); emit({OpLoad, uint_t, lim, pb2});
                    emit({OpUConvert, ulong_t, i64, u}); emit({OpShiftLeftLogical, ulong_t, off, i64, ulong_2}); emit({OpIAdd, ulong_t, a, base, off});
                    if (mode >= 1) { emit({OpULessThan, bool_t, in, u, lim}); emit({OpSelect, ulong_t, sel, in, a, oob}); emit({OpConvertUToPtr, ptr_p_t, p, sel}); guard_in[res] = in; }
                    else emit({OpConvertUToPtr, ptr_p_t, p, a});   // mode 0: the bare pointer (Switch semantics, no guard)
                    emit({OpAccessChain, ptr_p_uint, res, p, idx0});
                    auto sp = split.find(res);
                    if (mode >= 2 && sp != split.end()) { const uint32_t pc = fresh(), pcp = fresh(), pcu = fresh(), x = fresh();   // [ETERNAL zcfix] out-of-range invocations only
                        emit({OpSelectionMerge, sp->second.cont, 0}); emit({OpBranchConditional, in, sp->second.cont, sp->second.cnt});
                        emit({OpLabel, sp->second.cnt}); emit({OpIAdd, ulong_t, pc, oob, ulong_8}); emit({OpConvertUToPtr, ptr_p_t, pcp, pc}); emit({OpAccessChain, ptr_p_uint, pcu, pcp, idx0});
                        emit({OpAtomicIAdd, uint_t, x, pcu, uint_1, uint_0, uint_1}); emit({OpBranch, sp->second.cont}); emit({OpLabel, sp->second.cont}); }
                    else if (mode >= 2) { const uint32_t miss = fresh(), pc = fresh(), pcp = fresh(), pcu = fresh(), x = fresh();   // a loop header block: every access adds 0 or 1
                        emit({OpSelect, uint_t, miss, in, uint_0, uint_1}); emit({OpIAdd, ulong_t, pc, oob, ulong_8}); emit({OpConvertUToPtr, ptr_p_t, pcp, pc}); emit({OpAccessChain, ptr_p_uint, pcu, pcp, idx0});
                        emit({OpAtomicIAdd, uint_t, x, pcu, uint_1, uint_0, miss}); }
                    i += c; continue; } }
            if (op == OpLoad && c == 4) { auto ch = chain_var.find(words[i + 3]); if (ch != chain_var.end() && cands[ch->second].ok) {
                auto g = guard_in.find(words[i + 3]);   // [ETERNAL zcfix] guarded: an out-of-range load reads 0, not the scratch word
                if (g != guard_in.end() && words[i + 1] == uint_t) { const uint32_t v = fresh(); emit({OpLoad, uint_t, v, words[i + 3], MemAligned, 4}); emit({OpSelect, uint_t, words[i + 2], g->second, v, uint_0}); }
                else emit({OpLoad, words[i + 1], words[i + 2], words[i + 3], MemAligned, 4});
                i += c; continue; } }
            // [ETERNAL nrec6] a guarded out-of-range ATOMIC (it runs on the scratch word) returns what an out-of-range load returns, 0, and a compare-exchange
            // returns its comparator (= "it swapped"). Before, the shader read 0 there (the load's OpSelect) but the atomic returned the scratch word: a CAS loop
            // emulating a 16-bit store (compute b5534bdbcd262596: v = s6[i]; while (CAS(&s6[i], v, insert(v, x)) != v) ...) saw 0 != scratch after the first
            // out-of-range invocation wrote it and spun forever: the lobby GPU hang of fast2 (work/logs/fast2-stage2-crash.log, docs E17).
            if ((op == OpAtomicLoad || (op >= OpAtomicExchange && op <= OpAtomicXor)) && c >= 4 && words[i + 1] == uint_t) { auto g = guard_in.find(words[i + 3]);
                if (g != guard_in.end()) { const uint32_t r = fresh(); const size_t at = out.size(); out.insert(out.end(), words + i, words + i + c); out[at + 2] = r;
                    const bool cas = (op == OpAtomicExchange + 1 || op == OpAtomicExchange + 2) && c >= 9;   // OpAtomicCompareExchange(Weak): ... value, comparator
                    emit({OpSelect, uint_t, words[i + 2], g->second, r, cas ? words[i + 8] : uint_0}); i += c; continue; } }
            if (op == OpPhi && c >= 5 && !last_label.empty()) {   // [ETERNAL zcfix] a predecessor that was split ends in its last continuation block
                const size_t at = out.size(); out.insert(out.end(), words + i, words + i + c);
                for (uint32_t k = 4; k < c; k += 2) { auto l = last_label.find(out[at + k]); if (l != last_label.end()) out[at + k] = l->second; }
                i += c; continue; }
            if (op == OpStore && c == 3) { auto ch = chain_var.find(words[i + 1]); if (ch != chain_var.end() && cands[ch->second].ok) { emit({OpStore, words[i + 1], words[i + 2], MemAligned, 4}); i += c; continue; } }
        }
        out.insert(out.end(), words + i, words + i + c); i += c;
    }
    out[3] = bound;
    if (converted) for (auto &cd : cands) if (cd.second.ok) converted->push_back(cd.second.binding);
    return live;
}

void xbg_spirv_bda_scan(const uint32_t *words, size_t count, std::vector<uint32_t> &converted, std::vector<uint32_t> &written) {
    converted.clear(); written.clear();
    Module m{words, count}; if (!m.parse()) return;
    for (auto &v : m.var_type) {
        const uint32_t var = v.first; if (m.var_sc[var] != ScUniform) continue;
        auto b = m.binding.find(var); if (b == m.binding.end()) continue; auto s = m.set.find(var); if (s != m.set.end() && s->second != 0) continue;
        auto p = m.ptrs.find(v.second); if (p == m.ptrs.end()) continue; auto st = m.structs.find(p->second.pointee); if (st == m.structs.end() || st->second.size() != 4) continue;
        auto i0 = m.ints.find(st->second[0]), i1 = m.ints.find(st->second[1]), i2 = m.ints.find(st->second[2]), i3 = m.ints.find(st->second[3]);
        if (i0 == m.ints.end() || i1 == m.ints.end() || i2 == m.ints.end() || i3 == m.ints.end()) continue;
        if (i0->second.width != 64 || i1->second.width != 64 || i2->second.width != 32 || i3->second.width != 32 || !m.buffer_blocks.count(p->second.pointee)) continue;
        converted.push_back(b->second); if (!m.nonwritable.count(var)) written.push_back(b->second);
    }
}
