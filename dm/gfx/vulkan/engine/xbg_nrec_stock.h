// [ETERNAL nrec6] The stock of secondary command buffers of one nrec recording thread (xbg_nrec_engine.h), as a pure piece: no Vulkan types, host test
// tests/nrec_stock_test.cpp.
//
// Why it exists (fast15, 11.11: SIGABRT one second after DM_GFX_NREC_OPS=3): every native run took a secondary command buffer of its own from a pool per
// (thread, frame % 8) and kept it until that generation came round again. With runs of one draw (ResetCounter / ReportCounter around every pre-pass draw) that
// was ~3600 command buffers a frame, eight frames deep; each is a ~54 KB allocation in the driver (libc: malloc(54136) failed), the allocator's 64 KB size
// class ran out after ~4096 of them and the next operator new on the thread threw. Nothing bounded the number of live command buffers.
//
// Here: a handle (command buffer) is taken for a run and comes back as soon as its use is over: at once when the run is discarded (too short to be worth a
// secondary, the engine's DM_GFX_NREC_RUN_MIN), else when the recorded block dies (never executed: right after the handle's replay; executed: at the retire of
// the slot that ran it, from the translation / completion thread: give_back, any thread). All stocks share one Budget: no more than `cap` handles exist at
// any time (DM_GFX_NREC_CB_MAX); a take beyond it fails and the draw is deferred to the old path instead of growing memory.
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

namespace nrst {
struct Budget { std::atomic<uint32_t> total{0}, cap{1024}; std::atomic<uint64_t> refused{0}; };

template <class H> struct Stock {
    std::vector<H> free_;                       // owner thread only
    std::mutex mu; std::vector<H> returned;     // any thread -> the owner drains it
    uint32_t owned = 0;                         // handles this stock ever created (owner thread)
    // owner thread. alloc(n, out): creates exactly n handles (returns n) or none (returns 0). False: the budget is used up or the allocation failed.
    template <class Alloc> bool take(Budget &b, Alloc &&alloc, H &out, uint32_t batch = 16) {
        if (free_.empty()) drain();
        if (free_.empty()) {
            if (batch > 16) batch = 16; if (!batch) batch = 1;
            uint32_t t = b.total.load(std::memory_order_relaxed), n = 0;
            for (;;) { const uint32_t cap = b.cap.load(std::memory_order_relaxed); if (t >= cap) { b.refused.fetch_add(1, std::memory_order_relaxed); return false; }
                n = cap - t < batch ? cap - t : batch; if (b.total.compare_exchange_weak(t, t + n, std::memory_order_acq_rel)) break; }
            H tmp[16]; const uint32_t got = alloc(n, tmp);
            if (got != n) { b.total.fetch_sub(n - (got < n ? got : n), std::memory_order_acq_rel); if (!got) return false; }
            owned += got; free_.insert(free_.end(), tmp, tmp + got);
        }
        out = free_.back(); free_.pop_back(); return true;
    }
    void give(H h) { free_.push_back(h); }      // owner thread: a handle it took and will not use (a discarded run)
    void give_back(const H *h, size_t n) { if (!n) return; std::lock_guard<std::mutex> l(mu); returned.insert(returned.end(), h, h + n); }   // any thread
    void drain() { std::lock_guard<std::mutex> l(mu); if (returned.empty()) return; free_.insert(free_.end(), returned.begin(), returned.end()); returned.clear(); }
    size_t idle() { std::lock_guard<std::mutex> l(mu); return free_.size() + returned.size(); }
};

// A run that ended with fewer draws than this is not worth a secondary command buffer: executing it costs the translation thread a pass check, a
// vkCmdExecuteCommands and the full rebind of the next inline draw. Its draws go to the old path, its command buffer back to the stock.
inline bool run_discard(uint32_t draws, uint32_t run_min) { return draws < run_min; }
} // namespace nrst
