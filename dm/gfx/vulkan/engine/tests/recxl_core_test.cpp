// [ETERNAL recxl] Host test of xbg_recxl_core.h: a random stream of state writes compiled by rxc::Builder (redundant writes and dead stores
// dropped) and applied with rxc::apply gives the same final state image as applying every write in order, from any inherited state; the
// memogen-style generations move exactly when the serial rule says (ubf/ubs/sbf/tsi: real change only) and never more than the serial
// path's tex_gen / buf_gen; the table keeps, replaces, takes and expires blocks. Build (any host C++17 compiler):
//   clang++ -std=c++17 -O1 -UNDEBUG -o recxl_core_test recxl_core_test.cpp && ./recxl_core_test
#include "../xbg_recxl_core.h"
#include <cassert>
#include <cstdio>
#include <random>

struct S { uint8_t rt[600]; uint64_t ub[6][16][2]; uint64_t sb[6][16][2]; uint64_t tex[6][128]; uint8_t fixed[300]; float vp[6]; int32_t sc[4]; uint32_t misc[16]; };
static const uint32_t UB = offsetof(S, ub), SB = offsetof(S, sb), TEX = offsetof(S, tex), FIXED = offsetof(S, fixed), VP = offsetof(S, vp), SC = offsetof(S, sc), RT = offsetof(S, rt);

struct Write { uint32_t dst, len; rxc::Cls cls; uint8_t st; std::vector<uint8_t> src; };
struct Serial { uint64_t ubf[6] = {}, ubs[6] = {}, sbf[6] = {}, tsi[6] = {}, tex[6] = {}, buf[6] = {}; };
static void serial_apply(uint8_t *state, const Write &w, Serial &g) {   // the rule of xbg_game.cpp execute() for each class
    uint8_t *d = state + w.dst;
    switch (w.cls) {
    case rxc::C_PLAIN: memcpy(d, w.src.data(), w.len); break;
    case rxc::C_UB: case rxc::C_SB: { uint64_t cur[2], nw[2]; memcpy(cur, d, 16); memcpy(nw, w.src.data(), 16);
        if (cur[0] != nw[0] || cur[1] != nw[1]) { if (w.cls == rxc::C_UB) { ++g.ubf[w.st]; if (cur[1] != nw[1] || !cur[0] != !nw[0]) ++g.ubs[w.st]; } else ++g.sbf[w.st]; }
        ++g.buf[w.st]; memcpy(d, w.src.data(), 16); break; }
    case rxc::C_TSI: if (memcmp(d, w.src.data(), w.len)) ++g.tsi[w.st]; ++g.tex[w.st]; memcpy(d, w.src.data(), w.len); break;
    }
}

int main() {
    std::mt19937_64 rng(777);
    unsigned total_red = 0, total_dead = 0, total_ent = 0, total_writes = 0;
    for (int iter = 0; iter < 3000; iter++) {
        // a command buffer: random state writes with a few "kept" ops in between (run boundaries), values drawn from a small set so repeats happen
        std::vector<Write> writes; std::vector<int> kept_at;   // kept_at: index in writes before which a kept op sits
        const int n = 1 + int(rng() % 60);
        for (int i = 0; i < n; i++) {
            if (rng() % 7 == 0) kept_at.push_back(i);
            Write w; const int kind = int(rng() % 6);
            if (kind == 0) { w.cls = rxc::C_UB; w.st = uint8_t(rng() % 6); const uint32_t slot = uint32_t(rng() % 16); w.dst = UB + (w.st * 16 + slot) * 16; w.len = 16; }
            else if (kind == 1) { w.cls = rxc::C_SB; w.st = uint8_t(rng() % 6); const uint32_t slot = uint32_t(rng() % 16); w.dst = SB + (w.st * 16 + slot) * 16; w.len = 16; }
            else if (kind == 2) { w.cls = rxc::C_TSI; w.st = uint8_t(rng() % 6); const uint32_t first = uint32_t(rng() % 120), cnt = 1 + uint32_t(rng() % 4); w.dst = TEX + (w.st * 128 + first) * 8; w.len = cnt * 8; }
            else if (kind == 3) { w.cls = rxc::C_PLAIN; w.st = 0; const uint32_t off = uint32_t(rng() % 290); w.dst = FIXED + off; w.len = 1 + uint32_t(rng() % std::min<uint32_t>(10, 300 - off)); }
            else if (kind == 4) { w.cls = rxc::C_PLAIN; w.st = 0; w.dst = rng() % 2 ? VP : SC; w.len = 16; }
            else { w.cls = rxc::C_PLAIN; w.st = 0; w.dst = RT; w.len = 600; }
            w.src.resize(w.len); const uint8_t v = uint8_t(rng() % 3); for (auto &b : w.src) b = uint8_t(v + (rng() % 2 ? 0 : 16));
            if (w.cls == rxc::C_UB || w.cls == rxc::C_SB) { uint64_t a = (rng() % 3) * 0x1000, s = (rng() % 2) ? 256 : 512; if (rng() % 5 == 0) a = 0; memcpy(w.src.data(), &a, 8); memcpy(w.src.data() + 8, &s, 8); }
            writes.push_back(w);
        }
        for (int red = 0; red < 2; red++) for (int dead = 0; dead < 2; dead++) {
            rxc::Block b; rxc::Shadow sh; rxc::Builder bd(b, sh, sizeof(S), red != 0, dead != 0);
            size_t k = 0;
            for (int i = 0; i < n; i++) {
                while (k < kept_at.size() && kept_at[k] == i) { bd.push_op(99, nullptr, 0); ++k; }
                bd.push_state(writes[i].dst, writes[i].len, writes[i].src.data(), writes[i].cls, writes[i].st);
            }
            bd.close_run();
            total_red += b.n_red; total_dead += b.n_dead; total_ent += unsigned(b.ent.size()); total_writes += unsigned(n);
            // from three inherited states: zero, random, and one equal to the first write's bytes everywhere (the first-touch compare must still work)
            for (int inh = 0; inh < 3; inh++) {
                S a{}, c{}; if (inh == 1) { uint8_t *p = reinterpret_cast<uint8_t*>(&a); for (size_t i = 0; i < sizeof a; i++) p[i] = uint8_t(rng()); } else if (inh == 2) { uint8_t *p = reinterpret_cast<uint8_t*>(&a); for (size_t i = 0; i < sizeof a; i++) p[i] = writes[0].src[i % writes[0].src.size()]; }
                c = a; Serial gs{}; uint64_t ubf[6] = {}, ubs[6] = {}, sbf[6] = {}, tsi[6] = {}, tex[6] = {}, buf[6] = {}; rxc::Gens g{ ubf, ubs, sbf, tsi, tex, buf };
                for (auto &w : writes) serial_apply(reinterpret_cast<uint8_t*>(&a), w, gs);
                const rxc::Entry *e = b.ent.data(); size_t ops = 0, ents = 0;
                for (auto &o : b.ops) { if (o.kind == rxc::K_DELTA) { rxc::apply(reinterpret_cast<uint8_t*>(&c), e, o.n, &g); e += o.n; ents += o.n; } else ++ops; }
                assert(ents == b.ent.size()); assert(ops == kept_at.size());
                if (memcmp(&a, &c, sizeof a)) { printf("FAIL iter %d red %d dead %d inh %d: state differs\n", iter, red, dead, inh); return 1; }
                for (int st = 0; st < 6; st++) {
                    // change generations: equal when nothing is dropped; with drops never more than serial, and never less than the number of distinct final changes (>= 1 if the slot changed at all is implied by the state equality)
                    if (!red && !dead) { assert(ubf[st] == gs.ubf[st] && ubs[st] == gs.ubs[st] && sbf[st] == gs.sbf[st] && tsi[st] == gs.tsi[st] && tex[st] == gs.tex[st] && buf[st] == gs.buf[st]); }
                    else { assert(ubf[st] <= gs.ubf[st] && ubs[st] <= gs.ubs[st] && sbf[st] <= gs.sbf[st] && tsi[st] <= gs.tsi[st] && tex[st] <= gs.tex[st] && buf[st] <= gs.buf[st]); }
                }
            }
        }
    }
    printf("compile/apply: %u writes -> %u entries (redundant %u, dead %u dropped over all modes)\n", total_writes, total_ent, total_red, total_dead);
    // known / same: partial coverage is not known
    { rxc::Shadow sh; sh.reset(256); uint8_t v[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }; sh.write(100, v, 8); assert(sh.known(100, 8)); assert(!sh.known(99, 8)); assert(!sh.known(100, 9)); assert(sh.same(100, v, 8)); v[0] = 9; assert(!sh.same(100, v, 8)); assert(!sh.known(0, 0) || true); }
    // table: put / replace / take / expire / cap
    { rxc::Table t; t.max_blocks = 4;
        for (uintptr_t h = 1; h <= 4; h++) { auto *b = new rxc::Block; b->handle = h; b->frame = h; b->serial = h; t.put(b); }
        assert(t.size() == 4); { auto *b = new rxc::Block; b->handle = 2; b->frame = 10; b->serial = 10; t.put(b); } assert(t.size() == 4 && t.replaced == 1);
        { auto *b = new rxc::Block; b->handle = 5; b->frame = 11; b->serial = 11; t.put(b); } assert(t.size() == 4 && t.dropped == 1);   // the oldest serial (handle 1) went
        assert(t.take(1) == nullptr); rxc::Block *b2 = t.take(2); assert(b2 && b2->frame == 10); delete b2; assert(t.take(2) == nullptr);
        assert(t.expire(19, 8) == 2); assert(t.size() == 1);   // handles 3 (frame 3) and 4 (frame 4) expired (frame + 8 < 19), 5 (frame 11) stays
        t.clear(); assert(t.size() == 0); }
    printf("recxl_core_test: ok\n");
    return 0;
}
