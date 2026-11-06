// [ETERNAL recxl] Engine-independent core of the record-time pre-translation (DM_GFX_RECXL, xbg_game.cpp namespace recxl).
//
// Where the Switch does the work: the game records NVN command buffers on its five job threads in parallel and the thin NVN driver
// encodes state right there. Our recorder (hle_nvn.c) only appends {op, size, payload} records; every bit of decoding, validation and
// state tracking then runs on the one translation thread at submit (xbg_game.cpp execute()). This core moves the part of that work
// which depends on nothing but the command buffer's own bytes to record time, on the recording thread:
//  - the stream is walked once (JUMPs followed, CALLs kept), every record validated, and turned into a compact op list (Op);
//  - runs of pure state records (binds, viewport / scissor, blend / depth-stencil / raster state, stencil values, ...) are compiled into
//    delta lists (Entry: State byte range <- payload bytes, with a class so the engine bumps its memogen generations as the serial path
//    does); a record that writes what this command buffer already wrote earlier is dropped (redundant), and an entry fully overwritten
//    by a later one in the same run is dropped (dead store). Both decisions use only this buffer's own writes (Shadow: the bytes this
//    buffer has written, with a per-byte written bitmap), never the inherited state, so they hold whatever state the buffer starts from.
// At submit the engine applies the delta lists with memcpy (first touch of a slot compares against the live State for the generations)
// and runs the remaining records through its normal op switch. Nothing that depends on guest memory contents, GPU results, the arena or
// image layouts is decided here.
// Host test: tests/recxl_core_test.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <memory>

namespace rxc {

enum Cls : uint8_t { C_PLAIN = 0, C_UB = 1, C_SB = 2, C_TSI = 3 };   // how the engine applies an entry (C_UB / C_SB: NVNbufferRange with ubf/ubs/sbf + buf_gen; C_TSI: handles with tsi + tex_gen)
enum Kind : uint16_t { K_OP = 0, K_DELTA = 1, K_ORIG = 2 };          // K_ORIG: a state record kept in a verify block (the serial path runs it; the delta goes to the shadow)

struct Entry { uint32_t dst; uint16_t len; uint8_t cls, st; const uint8_t *src; };   // 16 B: State[dst, dst+len) <- src (payload bytes, in command memory)
struct Op { const uint8_t *p; uint32_t n; uint16_t op, kind; };                          // 16 B: K_OP / K_ORIG: payload p, n bytes; K_DELTA: n entries (consumed in order)

// The bytes this command buffer has written to the State so far (compile-local; never the inherited state).
struct Shadow {
    std::vector<uint8_t> bytes; std::vector<uint64_t> wr; size_t n = 0;
    void reset(size_t size) { n = size; if (bytes.size() != size) { bytes.assign(size, 0); wr.assign((size + 63) / 64, 0); } else { std::memset(wr.data(), 0, wr.size() * 8); } }
    inline bool known(uint32_t dst, uint32_t len) const {
        if (uint64_t(dst) + len > n) return false;
        for (uint32_t i = dst; i < dst + len; i++) if (!((wr[i >> 6] >> (i & 63)) & 1)) return false;
        return true; }
    inline bool same(uint32_t dst, const uint8_t *src, uint32_t len) const { return known(dst, len) && !std::memcmp(bytes.data() + dst, src, len); }
    inline void write(uint32_t dst, const uint8_t *src, uint32_t len) {
        if (uint64_t(dst) + len > n) return;
        std::memcpy(bytes.data() + dst, src, len);
        for (uint32_t i = dst; i < dst + len; i++) wr[i >> 6] |= 1ull << (i & 63); }
};

// State field groups a draw may inherit from earlier command buffers (M6 census: how self-contained the game's buffers are).
enum Group { G_PROG, G_RT, G_VP, G_SC, G_ATTRIB, G_STREAM, G_FIXED, G_STENCIL, G_VB, G_UB, G_TEX, G_N };
static const char *const group_names[G_N] = { "prog", "rt", "vp", "sc", "attrib", "stream", "fixed", "stencil", "vb", "ub", "tex" };

struct Block {
    uintptr_t handle = 0, end = 0; uint64_t frame = 0, serial = 0;
    std::vector<Op> ops; std::vector<Entry> ent;
    bool valid = true, verify = false; const char *why = nullptr;   // valid = false: the serial path runs this handle (why: the first record the compiler refused)
    uint32_t n_ops = 0, n_state = 0, n_pass = 0, n_red = 0, n_dead = 0, n_draw = 0, n_complete = 0, n_calls = 0, inherited[G_N] = {};
    uint32_t inh_fixed[6] = {};   // [ETERNAL nrec] G_FIXED split: blend[0], color, mask, ms, poly, ds (which part of the fixed group the draws inherit)
    uint32_t hist[128] = {};
    std::shared_ptr<void> nr;   // [ETERNAL nrec6] DM_GFX_NREC: the native runs recorded with this block (xbg_nrec_engine.h nrec::Native)
    size_t bytes() const { return ops.capacity() * sizeof(Op) + ent.capacity() * sizeof(Entry) + sizeof *this; }
};

// Builds one Block: state records go through push_state (compiled), everything else through push_op (kept).
struct Builder {
    Block &b; Shadow &sh; bool elim_red, elim_dead; size_t run0 = 0;
    Builder(Block &blk, Shadow &shadow, size_t state_size, bool red, bool dead) : b(blk), sh(shadow), elim_red(red), elim_dead(dead) { sh.reset(state_size); run0 = b.ent.size(); }
    // One state write. verify_orig: the record itself (kept as K_ORIG so the serial path can run it in a verify block).
    inline void push_state(uint32_t dst, uint32_t len, const uint8_t *src, Cls cls, uint8_t st) {
        if (!len) return;
        if (elim_red && sh.same(dst, src, len)) { ++b.n_red; return; }
        if (elim_dead) for (size_t i = b.ent.size(); i-- > run0;) { Entry &e = b.ent[i]; if (e.dst == dst && e.len == len && e.cls == cls && e.st == st) { b.ent.erase(b.ent.begin() + ptrdiff_t(i)); ++b.n_dead; break; } }
        b.ent.push_back(Entry{ dst, uint16_t(len), uint8_t(cls), st, src });
        sh.write(dst, src, len); }
    inline void close_run() { const size_t n = b.ent.size() - run0; if (n) b.ops.push_back(Op{ nullptr, uint32_t(n), 0, K_DELTA }); run0 = b.ent.size(); }
    inline void push_orig(uint16_t op, const uint8_t *p, uint32_t n) { b.ops.push_back(Op{ p, n, op, K_ORIG }); }   // verify blocks only, before the matching push_state
    inline void push_op(uint16_t op, const uint8_t *p, uint32_t n) { close_run(); b.ops.push_back(Op{ p, n, op, K_OP }); ++b.n_pass; }
    inline void refuse(const char *why) { b.valid = false; if (!b.why) b.why = why; }
};

// handle -> Block, shared by the recording threads (put) and the translation thread (take / expire).
struct Table {
    std::mutex mu; std::unordered_map<uintptr_t, Block*> map; uint64_t replaced = 0, expired = 0, dropped = 0; size_t max_blocks = 256;
    void put(Block *b) { std::lock_guard<std::mutex> l(mu); auto it = map.find(b->handle); if (it != map.end()) { delete it->second; it->second = b; ++replaced; return; }
        if (map.size() >= max_blocks) { auto victim = map.begin(); for (auto i = map.begin(); i != map.end(); ++i) if (i->second->serial < victim->second->serial) victim = i; delete victim->second; map.erase(victim); ++dropped; }
        map.emplace(b->handle, b); }
    Block *take(uintptr_t h) { std::lock_guard<std::mutex> l(mu); auto it = map.find(h); if (it == map.end()) return nullptr; Block *b = it->second; map.erase(it); return b; }
    // Blocks recorded but never submitted (or re-recorded elsewhere): gone after max_age frames.
    size_t expire(uint64_t frame, uint64_t max_age) { std::lock_guard<std::mutex> l(mu); size_t n = 0; for (auto it = map.begin(); it != map.end();) { if (it->second->frame + max_age < frame) { delete it->second; it = map.erase(it); ++n; } else ++it; } expired += n; return n; }
    size_t size() { std::lock_guard<std::mutex> l(mu); return map.size(); }
    size_t bytes() { std::lock_guard<std::mutex> l(mu); size_t b = 0; for (auto &kv : map) b += kv.second->bytes(); return b; }
    void clear() { std::lock_guard<std::mutex> l(mu); for (auto &kv : map) delete kv.second; map.clear(); }
};

// Applies a delta list to a State image. Gens: six per-stage counters each, as xbg_game.cpp keeps them (nullptr: no generation bookkeeping, the verify shadow).
struct Gens { uint64_t *ubf, *ubs, *sbf, *tsi, *tex, *buf; };
inline void apply(uint8_t *state, const Entry *e, uint32_t n, const Gens *g) {
    for (; n--; e++) {
        uint8_t *d = state + e->dst;
        switch (e->cls) {
        case C_PLAIN: std::memcpy(d, e->src, e->len); break;
        case C_UB: case C_SB: {
            if (g) { uint64_t cur[2], nw[2]; std::memcpy(cur, d, 16); std::memcpy(nw, e->src, 16);
                if (cur[0] != nw[0] || cur[1] != nw[1]) { if (e->cls == C_UB) { ++g->ubf[e->st]; if (cur[1] != nw[1] || !cur[0] != !nw[0]) ++g->ubs[e->st]; } else ++g->sbf[e->st]; }
                ++g->buf[e->st]; }
            std::memcpy(d, e->src, 16); break; }
        case C_TSI:
            if (g) { if (std::memcmp(d, e->src, e->len)) ++g->tsi[e->st]; ++g->tex[e->st]; }
            std::memcpy(d, e->src, e->len); break;
        }
    }
}

} // namespace rxc
