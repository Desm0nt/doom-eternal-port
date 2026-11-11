// [ETERNAL nrec6] Host test of xbg_nrec_stock.h: the number of live secondary command buffers of nrec's recorders is bounded whatever the run pattern.
// The fast15 abort (11.11) was this bound missing: ~3600 one-draw runs a frame, each with its own command buffer held for 8 frames.
//  1. the fast15 pattern (3 threads x 1200 one-draw runs a frame, 200 frames) under the old policy (a buffer per run, kept 8 frames) is shown to need
//     > 4096 buffers (the allocator's limit seen on the phone): the model of the bug, so the test would have failed on it;
//  2. the same pattern with the stock and DM_GFX_NREC_RUN_MIN=2: every run is discarded, each thread lives on one batch;
//  3. kept runs (RUN_MIN=1), blocks released one frame later (verify) and three frames later (executed, slot retire): live <= cap, never above it, takes
//     beyond the cap are refused (deferred draws), nothing leaks (owned == idle once every block is released);
//  4. give_back from other threads while the owner takes: every handle is accounted for.
// Build: clang++ -std=c++17 -O1 -UNDEBUG -I.. -o nrec_stock_test nrec_stock_test.cpp && ./nrec_stock_test
#include "../xbg_nrec_stock.h"
#include <cassert>
#include <cstdio>
#include <deque>
#include <thread>

using namespace nrst;
static std::atomic<uint64_t> next_handle{1};
static uint32_t make(uint32_t n, uint64_t *out) { for (uint32_t i = 0; i < n; i++) out[i] = next_handle.fetch_add(1); return n; }

int main() {
    const unsigned threads = 3, runs = 1200, frames = 200;
    // 1. the old policy: per (thread, frame % 8) a list that only grows to that frame's run count
    { uint64_t old_live = uint64_t(threads) * 8 * runs; assert(old_live > 4096); std::printf("old policy: %llu command buffers for %u one-draw runs a frame (limit seen on the phone: ~4096)\n", (unsigned long long)old_live, threads * runs); }
    // 2. one-draw runs, RUN_MIN = 2
    { Budget b; b.cap = 1024; Stock<uint64_t> st[threads]; uint64_t discarded = 0;
      for (unsigned f = 0; f < frames; f++) for (unsigned t = 0; t < threads; t++) for (unsigned r = 0; r < runs; r++) {
          uint64_t h = 0; const bool ok = st[t].take(b, make, h); assert(ok);
          if (run_discard(1, 2)) { st[t].give(h); ++discarded; } }
      assert(b.total.load() == threads * 16 && b.refused.load() == 0 && discarded == uint64_t(frames) * threads * runs);
      std::printf("one-draw runs, RUN_MIN=2: %u command buffers in all\n", b.total.load()); }
    // 3. kept runs, released `hold` frames later
    for (unsigned hold : {1u, 3u}) { Budget b; b.cap = 1024; Stock<uint64_t> st[threads]; std::deque<std::vector<uint64_t>> inflight[threads]; uint64_t kept = 0, refused = 0, peak = 0;
      for (unsigned f = 0; f < frames; f++) for (unsigned t = 0; t < threads; t++) {
          if (inflight[t].size() >= hold) { auto &v = inflight[t].front(); st[t].give_back(v.data(), v.size()); inflight[t].pop_front(); }   // the block dies (another thread in the engine)
          std::vector<uint64_t> blk;
          for (unsigned r = 0; r < runs; r++) { uint64_t h = 0; if (st[t].take(b, make, h)) { blk.push_back(h); ++kept; } else ++refused; }
          inflight[t].push_back(std::move(blk));
          assert(b.total.load() <= b.cap.load()); peak = b.total.load() > peak ? b.total.load() : peak; }
      for (unsigned t = 0; t < threads; t++) { for (auto &v : inflight[t]) st[t].give_back(v.data(), v.size()); inflight[t].clear(); }
      uint64_t idle = 0, owned = 0; for (unsigned t = 0; t < threads; t++) { idle += st[t].idle(); owned += st[t].owned; }
      assert(owned == b.total.load() && idle == owned && peak <= 1024 && refused > 0 && refused == b.refused.load());
      std::printf("kept runs, released %u frame(s) later: peak %llu <= cap 1024, %llu runs native, %llu refused (deferred)\n", hold, (unsigned long long)peak, (unsigned long long)kept, (unsigned long long)refused); }
    // 4. give_back from two other threads while the owner takes
    { Budget b; b.cap = 256; Stock<uint64_t> st; std::mutex qm; std::deque<uint64_t> q; std::atomic<bool> stop{false}; std::atomic<uint64_t> back{0};
      auto worker = [&] { while (!stop.load() || [&] { std::lock_guard<std::mutex> l(qm); return !q.empty(); }()) { uint64_t h = 0; { std::lock_guard<std::mutex> l(qm); if (q.empty()) continue; h = q.front(); q.pop_front(); } st.give_back(&h, 1); back.fetch_add(1); } };
      std::thread a(worker), c(worker); uint64_t taken = 0, refused = 0;
      for (unsigned i = 0; i < 2000000; i++) { uint64_t h = 0; if (st.take(b, make, h)) { ++taken; std::lock_guard<std::mutex> l(qm); q.push_back(h); } else ++refused; assert(b.total.load() <= 256); }
      stop = true; a.join(); c.join();
      assert(back.load() == taken && st.idle() == st.owned && st.owned == b.total.load() && st.owned <= 256);
      std::printf("concurrent give_back: %llu takes, %llu refused, %u command buffers, all accounted for\n", (unsigned long long)taken, (unsigned long long)refused, st.owned); }
    std::printf("nrec_stock_test: OK\n");
    return 0;
}
