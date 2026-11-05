// [ETERNAL nrec] Host test of xbg_nrec_core.h (NVN_NATIVE_DRIVER_PLAN S6a): random op streams of one handle are cut into segments by
// nrec::Builder; checked against a direct model of the stream:
//  - order: every non-state op lands in exactly one segment, segment indices never go back along the stream (a folded clear lands in the
//    render segment that begins after it, before any later op's segment);
//  - a SEG_RENDER holds only draws / in-pass clears made under its render-target tuple, a SEG_DEFER exactly one non-native op, a SEG_OUTSIDE
//    only native non-draws / barriers; native draw / defer counts add up;
//  - deltas: the segments' delta ranges + the tail partition the handle's deltas in order, and a SEG_DEFER gets exactly the deltas recorded
//    before its op (the State the old execute_op path needs);
//  - live-in: the groups a draw reads before the handle wrote them (before the first CALL), after_call the ones after a CALL;
//  - stitch(): consecutive render segments of one tuple without a clear share a rendering scope, anything else ends it.
// Build (any host C++17 compiler):
//   clang++ -std=c++17 -O1 -UNDEBUG -o nrec_core_test nrec_core_test.cpp && ./nrec_core_test
#include "../xbg_nrec_core.h"
#include <cassert>
#include <cstdio>
#include <random>

using namespace nrec;

int main() {
    std::mt19937_64 rng(4242);
    RtKey rts[3]; for (int i = 0; i < 3; i++) { rts[i] = rt_zero(); rts[i].n = uint8_t(1 + i); rts[i].fmt[0] = uint32_t(37 + i); rts[i].img[0] = uint64_t(0x1000 * (i + 1)); rts[i].w = 640; rts[i].h = 360; rts[i].samples = 1; rts[i].layers = 1; }
    uint64_t total_segs = 0, total_ops = 0, total_scopes = 0, total_render = 0;
    for (int iter = 0; iter < 20000; iter++) {
        std::vector<Op> ops; const int n = 1 + int(rng() % 80);
        for (int i = 0; i < n; i++) {
            Op o{}; o.rt = rt_zero(); const int k = int(rng() % 16);
            if (k < 5) { o.cls = OC_STATE; o.groups_w = 1ull << (rng() % 11); }
            else if (k < 6) { o.cls = OC_RT; o.rt = rts[rng() % 3]; o.groups_w = 2; }
            else if (k < 11) { o.cls = OC_DRAW; o.native = rng() % 8 != 0; o.groups_r = rng() & 0x7ff; }
            else if (k < 12) { o.cls = OC_CLEAR; o.native = rng() % 6 != 0; o.clear = 1u << (rng() % 9); }
            else if (k < 14) { o.cls = OC_NONDRAW; o.native = rng() % 3 != 0; }
            else if (k < 15) { o.cls = OC_BARRIER; o.native = true; }
            else { o.cls = rng() % 2 ? OC_CALL : OC_FENCE; o.call = 0x5000 + i; }
            ops.push_back(o); }
        Block b; Builder bld(b); std::vector<int32_t> trace; bld.trace = &trace;
        for (auto &o : ops) bld.add(o);
        const uint32_t tail = bld.finish();
        assert(trace.size() == ops.size());
        // model: rt in effect, deltas before each op, known groups, called
        RtKey cur = rt_zero(); uint32_t deltas = 0; uint64_t known = 0, live = 0, after = 0; bool called = false; int32_t last_seg = -1;
        std::vector<uint32_t> deltas_before(ops.size()); uint32_t native_draws = 0, defers = 0;
        for (size_t i = 0; i < ops.size(); i++) {
            const Op &o = ops[i]; deltas_before[i] = deltas; const int32_t s = trace[i];
            if (o.cls == OC_STATE || o.cls == OC_RT) { assert(s == -1); if (o.cls == OC_RT) cur = o.rt; ++deltas; known |= o.groups_w; continue; }
            assert(s >= 0 && size_t(s) < b.segs.size());
            assert(s >= last_seg); last_seg = s;   // segments follow the stream (a folded clear is mapped forward to its render segment)
            const Segment &g = b.segs[size_t(s)];
            switch (o.cls) {
            case OC_DRAW: { const uint64_t miss = o.groups_r & ~known; if (called) after |= miss; else live |= miss;
                if (!o.native) { assert(g.kind == SEG_DEFER); ++defers; } else { assert(g.kind == SEG_RENDER && b.rts[g.rt] == cur); ++native_draws; } break; }
            case OC_CLEAR: if (!o.native) { assert(g.kind == SEG_DEFER); ++defers; } else { assert(g.kind == SEG_RENDER && b.rts[g.rt] == cur); } break;
            case OC_NONDRAW: case OC_BARRIER: if (!o.native) { assert(g.kind == SEG_DEFER); ++defers; } else assert(g.kind == SEG_OUTSIDE); break;
            case OC_CALL: assert(g.kind == SEG_CALL && g.call == o.call); known = 0; called = true; break;
            case OC_FENCE: assert(g.kind == SEG_FENCE); break;
            default: assert(false); }
            if (g.kind == SEG_DEFER) assert(g.delta_first + g.delta_n == deltas_before[i]);   // exactly the deltas before the deferred op
        }
        assert(native_draws == b.n_native_draws && defers == b.n_defer && live == b.live_in && after == b.after_call);
        // deltas partition
        uint32_t at = 0; for (auto &g : b.segs) { assert(g.delta_first == at); at += g.delta_n; } assert(at + tail == deltas && deltas == b.n_deltas);
        // a render segment's deltas end before its last op: none of them is recorded after the next segment began (monotone first_op)
        for (size_t i = 1; i < b.segs.size(); i++) assert(b.segs[i].first_op >= b.segs[i - 1].first_op);
        // every segment holds something (ops or a load-op clear)
        for (auto &g : b.segs) assert(g.n_ops > 0 || (g.kind == SEG_RENDER && g.clear_mask));
        // stitch: scopes = render segments that do not continue the previous one
        std::vector<StitchSeg> st; for (auto &g : b.segs) st.push_back(StitchSeg{ g.kind, g.kind == SEG_RENDER ? &b.rts[g.rt] : nullptr, g.clear_mask });
        uint32_t scopes = 0; const std::vector<uint8_t> act = stitch(st, &scopes);
        const RtKey *open = nullptr; uint32_t ref = 0;
        for (size_t i = 0; i < st.size(); i++) {
            if (st[i].kind != SEG_RENDER) { assert(act[i] == 2); open = nullptr; continue; }
            const bool cont = open && *open == *st[i].rt && !st[i].clear_mask; assert(act[i] == (cont ? 0 : 1)); if (!cont) { open = st[i].rt; ++ref; } ++total_render; }
        assert(ref == scopes);
        total_segs += b.segs.size(); total_ops += ops.size(); total_scopes += scopes;
    }
    // Builder never splits a run of native draws on one tuple, whatever state changes come between them
    { Block b; Builder bld(b); Op rt{}; rt.cls = OC_RT; rt.rt = rts[0]; bld.add(rt); Op c{}; c.cls = OC_CLEAR; c.native = true; c.clear = 1; bld.add(c);
      for (int i = 0; i < 50; i++) { Op s{}; s.cls = OC_STATE; s.groups_w = 4; bld.add(s); Op d{}; d.cls = OC_DRAW; d.native = true; d.groups_r = 4; bld.add(d); }
      bld.finish(); assert(b.segs.size() == 1 && b.segs[0].kind == SEG_RENDER && b.segs[0].draws == 50 && b.segs[0].clear_mask == 1 && b.live_in == 0 && b.segs[0].delta_n == 51); }
    // a clear followed by a copy before any draw: the clear lands first, as a draw-less render segment
    { Block b; Builder bld(b); Op rt{}; rt.cls = OC_RT; rt.rt = rts[1]; bld.add(rt); Op c{}; c.cls = OC_CLEAR; c.native = true; c.clear = 0x100; bld.add(c); Op x{}; x.cls = OC_NONDRAW; x.native = true; bld.add(x);
      bld.finish(); assert(b.segs.size() == 2 && b.segs[0].kind == SEG_RENDER && b.segs[0].draws == 0 && b.segs[0].clear_mask == 0x100 && b.segs[1].kind == SEG_OUTSIDE); }
    printf("nrec_core_test: OK (%llu ops -> %llu segments, %llu render segments in %llu rendering scopes)\n", (unsigned long long)total_ops, (unsigned long long)total_segs, (unsigned long long)total_render, (unsigned long long)total_scopes);
    return 0;
}
