// [ETERNAL nrec] Engine-independent core of the native NVN recorder (docs/NVN_NATIVE_DRIVER_PLAN_2026-11-05.md §3.1, §6 S6a).
//
// Where the Switch does the work: every nvnCommandBuffer* call writes pushbuffer methods on the calling job thread; the GPU reads them, state is
// inherited between command buffers in queue order, and nvnQueueSubmitCommands only links the buffers. nrec's goal is the same split: the job
// thread that records a handle encodes it into secondary command buffers (segments), nvn-translate only stitches the segments of each submitted
// handle into its primary command buffer. This header holds the parts that depend on nothing but the handle's own record stream, so they can be
// tested on the host (tests/nrec_core_test.cpp):
//  - Builder: the segment list of one handle from the classified ops the recorder sees (state / render targets / draw / clear / non-draw /
//    barrier / call / fence). A SEG_RENDER segment is a run of draws (and in-pass clears) on one render-target tuple with no non-draw, barrier,
//    call, fence or deferred op in between; a clear right after the render targets are set and before any draw of the run becomes a load-op clear
//    of the segment (clear_mask, plan §3.7). Ops nrec cannot encode natively are SEG_DEFER (the submit runs them through execute_op with the
//    State applied up to them). Every segment records the range of state deltas that precede it (delta_first .. +delta_n).
//  - live-in: which State groups a draw reads before the handle itself wrote them (they come from the queue's state before the handle: plan
//    §3.1 "carry"); the union over the handle is checked at submit against the real State (a mismatch -> the old execute() path).
//  - stitch(): at submit, consecutive SEG_RENDER segments (also across handles) on the same render-target tuple with nothing between them share
//    one vkCmdBeginRendering .. vkCmdEndRendering scope; a barrier / outside / deferred segment or a different tuple ends it.
// Nothing here touches Vulkan or guest memory.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace nrec {

enum SegKind : uint8_t { SEG_OUTSIDE, SEG_RENDER, SEG_DEFER, SEG_CALL, SEG_FENCE };
enum OpClass : uint8_t { OC_STATE, OC_RT, OC_DRAW, OC_CLEAR, OC_NONDRAW, OC_BARRIER, OC_CALL, OC_FENCE };

// The render-target tuple of a segment: formats + extent + sample count + layer count, and the identities of the images / views (engine side
// fills img with Image pointers or view handles: two tuples with equal formats but other images are different passes).
struct RtKey {
    uint32_t fmt[9]; uint64_t img[9]; uint32_t w, h; uint8_t n, depth, samples, layers;
    bool operator==(const RtKey &o) const { return !memcmp(this, &o, sizeof *this); }
    bool operator!=(const RtKey &o) const { return !(*this == o); }
};
inline RtKey rt_zero() { RtKey k; memset(&k, 0, sizeof k); return k; }

struct Segment {
    SegKind kind; uint32_t rt;            // rt: index into Block::rts (SEG_RENDER)
    uint32_t first_op, n_ops, draws;      // ops of the handle in this segment (in record order)
    uint32_t delta_first, delta_n;        // state deltas to apply before the segment (indices into the handle's delta list)
    uint32_t clear_mask;                  // attachments cleared before the first draw (load-op clears; bit 8 = depth/stencil)
    uintptr_t call;                       // SEG_CALL: the called handle
};

struct Block {
    std::vector<Segment> segs; std::vector<RtKey> rts;
    uint64_t live_in = 0;                 // State groups read before written (bit per group), before the first CALL
    uint64_t after_call = 0;              // groups read after a CALL and not written since it (they come from the callee: the submit must know its end state)
    uint32_t n_ops = 0, n_draws = 0, n_defer = 0, n_native_draws = 0, n_clears_folded = 0, n_deltas = 0;
};

// One op as the recorder classifies it. groups_w: State groups a state op writes; groups_r: groups a draw reads; native: nrec can encode it
// (a draw / clear / non-draw / barrier; state ops are always deltas); rt: OC_RT's new tuple; clear: OC_CLEAR's attachment mask.
struct Op { OpClass cls; bool native; uint64_t groups_w, groups_r; RtKey rt; uint32_t clear; uintptr_t call; };

struct Builder {
    Block &b; uint64_t known = 0; RtKey cur{}; bool rt_set = false, called = false; int open = -1;   // open: index of the segment the next native draw / outside op may extend (-1 none)
    uint32_t pending_clear = 0, op_index = 0, delta_mark = 0;                         // pending_clear: clears since the RT was set, before the run's first draw
    std::vector<int32_t> *trace = nullptr; std::vector<uint32_t> pend_ops;           // trace (tests): per op the segment it ended in (-1 a state op)
    explicit Builder(Block &blk) : b(blk) { cur = rt_zero(); }
    uint32_t rt_index(const RtKey &k) { for (uint32_t i = 0; i < b.rts.size(); i++) if (b.rts[i] == k) return i; b.rts.push_back(k); return uint32_t(b.rts.size() - 1); }
    // The deltas recorded since the last segment's go to the segment being started or extended (a SEG_RENDER encodes its own state changes; the
    // submit applies them to the State so a later deferred op / the carry see the state at the segment's end; a deferred op gets exactly the deltas
    // before it).
    void take_deltas(Segment &s) { s.delta_n += b.n_deltas - delta_mark; delta_mark = b.n_deltas; }
    Segment &push(SegKind k) { Segment s{}; s.kind = k; s.first_op = op_index; s.delta_first = delta_mark; b.segs.push_back(s); Segment &r = b.segs.back(); take_deltas(r); return r; }
    // A clear folded into a load op must still land before anything that is not a draw of this run: a draw-less render segment.
    void fold_into(uint32_t seg) { if (trace) for (uint32_t i : pend_ops) (*trace)[i] = int32_t(seg); pend_ops.clear(); }
    void flush_clear() { if (!pending_clear) return; Segment &s = push(SEG_RENDER); s.rt = rt_index(cur); s.clear_mask = pending_clear; s.n_ops = 0; pending_clear = 0; fold_into(uint32_t(b.segs.size() - 1)); }
    void close() { flush_clear(); open = -1; }
    Segment &single(SegKind k) { close(); Segment &s = push(k); s.n_ops = 1; return s; }
    void add(const Op &o) {
        ++b.n_ops; if (trace) trace->push_back(-1);
        auto mark = [&] { if (trace) (*trace)[op_index] = int32_t(b.segs.size() - 1); };
        auto mark_open = [&] { if (trace) (*trace)[op_index] = open; };
        switch (o.cls) {
        case OC_STATE: known |= o.groups_w; ++b.n_deltas; break;   // a delta entry; never ends a segment
        case OC_RT: if (!rt_set || o.rt != cur) { close(); cur = o.rt; rt_set = true; } ++b.n_deltas; known |= o.groups_w; break;
        case OC_CLEAR:
            if (!o.native) { single(SEG_DEFER); ++b.n_defer; mark(); break; }
            if (open >= 0 && b.segs[size_t(open)].kind == SEG_RENDER) { Segment &s = b.segs[size_t(open)]; take_deltas(s); ++s.n_ops; mark_open(); break; }   // in the run: vkCmdClearAttachments
            if (open >= 0) close();
            pending_clear |= o.clear; ++b.n_clears_folded; pend_ops.push_back(op_index); break;                                                                               // before the run's first draw: a load op
        case OC_DRAW: {
            ++b.n_draws; { const uint64_t miss = o.groups_r & ~known; if (called) b.after_call |= miss; else b.live_in |= miss; }
            if (!o.native) { single(SEG_DEFER); ++b.n_defer; mark(); break; }
            ++b.n_native_draws;
            if (open >= 0 && b.segs[size_t(open)].kind == SEG_RENDER) { Segment &s = b.segs[size_t(open)]; take_deltas(s); ++s.n_ops; ++s.draws; mark_open(); break; }
            if (open >= 0) open = -1;   // an outside run ends (pending_clear is 0 there)
            Segment &s = push(SEG_RENDER); s.rt = rt_index(cur); s.n_ops = 1; s.draws = 1; s.clear_mask = pending_clear; pending_clear = 0;
            open = int(b.segs.size() - 1); fold_into(uint32_t(open)); mark(); break; }
        case OC_NONDRAW: case OC_BARRIER: {
            if (!o.native) { single(SEG_DEFER); ++b.n_defer; mark(); break; }
            if (open >= 0 && b.segs[size_t(open)].kind == SEG_OUTSIDE) { Segment &s = b.segs[size_t(open)]; take_deltas(s); ++s.n_ops; mark_open(); break; }
            close(); Segment &s = push(SEG_OUTSIDE); s.n_ops = 1; open = int(b.segs.size() - 1); mark(); break; }
        case OC_CALL: { Segment &s = single(SEG_CALL); s.call = o.call; known = 0; called = true; mark(); break; }   // the callee may change any state
        case OC_FENCE: single(SEG_FENCE); mark(); break;
        }
        ++op_index; }
    // End of the handle: a pending clear lands; deltas after the last segment are the block's tail (applied after the last segment).
    uint32_t finish() { close(); const uint32_t tail = b.n_deltas - delta_mark; delta_mark = b.n_deltas; return tail; }
};

// Submit-side plan of rendering scopes over a stream of segments (one or more handles in submit order, callees expanded by the caller).
// Returns, per segment, the action before it: 0 = continue the open rendering, 1 = end the open one (if any) and begin a new one, 2 = end the open
// one (if any) and run outside. A SEG_RENDER continues only when the open scope has the same tuple and only SEG_RENDER segments came since it began.
struct StitchSeg { SegKind kind; const RtKey *rt; uint32_t clear_mask; };
inline std::vector<uint8_t> stitch(const std::vector<StitchSeg> &v, uint32_t *scopes = nullptr) {
    std::vector<uint8_t> act(v.size()); const RtKey *open = nullptr; uint32_t n = 0;
    for (size_t i = 0; i < v.size(); i++) {
        if (v[i].kind == SEG_RENDER) {
            if (open && *open == *v[i].rt && !v[i].clear_mask) act[i] = 0;   // a load-op clear needs its own begin
            else { act[i] = 1; open = v[i].rt; ++n; }
        } else { act[i] = 2; open = nullptr; }
    }
    if (scopes) *scopes = n; return act; }

} // namespace nrec
