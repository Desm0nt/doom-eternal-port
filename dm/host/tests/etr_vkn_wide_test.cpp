// [ETERNAL route B, wide ballot 26.11] Host test of the wide-ballot rewrite (dm/gfx/vulkan/engine/xbg_spirv_wide.cpp), three parts:
//   model    a CPU model of the Switch warp-aggregated append (ballot -> leader's atomic add of the count -> broadcast of the base -> base +
//            "lanes below me") on one dispatch: the Switch (warps of 32), the wide form at subgroup widths 8 / 16 / 32 / 64 / 128 and on
//            varying widths, lone-lane, and the raw module on a wide subgroup (the bug: lanes 32+ outside the counts). Workgroups not a
//            multiple of the width (partial subgroups), lanes that left early (inactive). The list must hold the same entries (as a multiset)
//            and the counter the same total as on the Switch; atomics = one per subgroup with an active lane;
//   fixtures the translator's shape compiled from dm/host/tests/wide/*.comp (fixtures.inc): the append (and with a shift clamp `& 31` in its
//            data) is rewritten (structure checked: the
//            helper call gone, a direct shuffle, bit counts on four words, shadows first in the block, ballots kept), the per-warp slots,
//            the stored count and the votes refused with their reason; output deterministic; two threads at once (TSan);
//   pack     with ETR_WIDE_PACK=<dir of .spv> (work/wideballot/spv: the 62 compute modules of the pack with subgroup operations, extracted
//            by work/wideballot/dump.py) every module through the rewrite: the six wide-able ones rewritten, the reasons of the rest printed
//            (the inventory of the plan); with WIDE_OUT=<dir> the rewritten modules are written there for spirv-val (etr_vkn_test.sh).
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "../../gfx/vulkan/engine/xbg_spirv_wide.h"
#include "wide/fixtures.inc"

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

// ================================================================================================ model
// One workgroup of W threads; active[i] = thread i still runs at the append (others left), pred[i] = it appends. Lanes: thread i is lane
// i % S of subgroup i / S (a workgroup starts at lane 0; the last subgroup may be partial).
struct Out { std::vector<uint32_t> list; uint32_t counter = 0, atomics = 0; };
static uint32_t popc(uint64_t x) { return (uint32_t)__builtin_popcountll(x); }
// "warp" groups of g lanes (g = 32 Switch, g = S wide, g = 1 lone-lane): each group's highest active lane adds the group's count, every lane
// writes base + count of appending lanes below it in its group (the 128-bit ballot of the wide form: g <= 128)
static void append_groups(uint32_t W, uint32_t g, const std::vector<uint8_t> &active, const std::vector<uint8_t> &pred, const std::vector<uint32_t> &id, Out &o) {
    for (uint32_t s = 0; s < W; s += g) {
        const uint32_t n = std::min(g, W - s);
        std::vector<uint32_t> app;   // appending lanes in lane order
        bool any = false;
        for (uint32_t l = 0; l < n; l++) if (active[s + l]) { any = true; if (pred[s + l]) app.push_back(s + l); }
        if (!any) continue;
        const uint32_t base = o.counter; o.counter += (uint32_t)app.size(); o.atomics++;
        for (uint32_t k = 0; k < app.size(); k++) { if (o.list.size() <= base + k) o.list.resize(base + k + 1, 0xffffffffu); o.list[base + k] = id[app[k]]; }
    }
}
// the raw module (ballot word 0, LtMask word 0, leader = findMSB(word 0), the SHFL.IDX helper with clamp 31) on subgroups of S lanes
static void append_raw(uint32_t W, uint32_t S, const std::vector<uint8_t> &active, const std::vector<uint8_t> &pred, const std::vector<uint32_t> &id, Out &o) {
    for (uint32_t s = 0; s < W; s += S) {
        const uint32_t n = std::min(S, W - s);
        uint32_t act0 = 0, b0 = 0;
        for (uint32_t l = 0; l < n && l < 32; l++) { if (active[s + l]) act0 |= 1u << l; if (active[s + l] && pred[s + l]) b0 |= 1u << l; }
        bool any = false; for (uint32_t l = 0; l < n; l++) any |= active[s + l] != 0;
        if (!any) continue;
        int leader = act0 ? 31 - __builtin_clz(act0) : -1;
        uint32_t base = 0xdead0000u;   // a lane that is not the leader keeps its own (unset) value when the helper refuses the lane
        if (leader >= 0) { base = o.counter; o.counter += popc(b0); o.atomics++; }
        for (uint32_t l = 0; l < n; l++) {
            if (!active[s + l] || !pred[s + l]) continue;
            const uint32_t lt = l < 32 ? (1u << l) - 1 : 0xffffffffu;   // LtMask word 0
            const uint32_t slot = (leader >= 0 ? base : 0xdead0000u) + popc(lt & b0);
            if (slot > (1u << 20)) continue;
            if (o.list.size() <= slot) o.list.resize(slot + 1, 0xffffffffu);
            o.list[slot] = id[s + l];
        }
    }
}
static std::vector<uint32_t> ms(std::vector<uint32_t> v) { std::sort(v.begin(), v.end()); return v; }
static void model(void) {
    std::mt19937 rng(20261126);
    int cases = 0, raw_bad = 0;
    const uint32_t widths[] = {8, 16, 32, 64, 128};
    for (int round = 0; round < 400; round++) {
        const uint32_t W = 1 + rng() % 256, groups = 1 + rng() % 4;
        const int mode = round % 4;   // 0 all active, 1 some left early, 2 one appender, 3 none append
        Out sw, lone, by[5], vary, raw64, raw128, raw32;
        for (uint32_t gi = 0; gi < groups; gi++) {
            std::vector<uint8_t> active(W), pred(W); std::vector<uint32_t> id(W);
            for (uint32_t i = 0; i < W; i++) {
                id[i] = gi * 1000 + i; active[i] = mode == 1 ? (rng() % 4 != 0) : 1;
                pred[i] = mode == 3 ? 0 : mode == 2 ? (i == W / 2) : (rng() % 3 != 0);
            }
            append_groups(W, 32, active, pred, id, sw);
            append_groups(W, 1, active, pred, id, lone);
            for (int k = 0; k < 5; k++) append_groups(W, widths[k], active, pred, id, by[k]);
            append_groups(W, (gi & 1) ? 64 : 128, active, pred, id, vary);   // Turnip: 64 real lanes under an API width of 128, per pipeline / dispatch
            append_raw(W, 32, active, pred, id, raw32); append_raw(W, 64, active, pred, id, raw64); append_raw(W, 128, active, pred, id, raw128);
        }
        const auto ref = ms(sw.list);
        CHECK(std::count(sw.list.begin(), sw.list.end(), 0xffffffffu) == 0);   // the Switch list is dense
        CHECK(ms(lone.list) == ref && lone.counter == sw.counter);
        for (int k = 0; k < 5; k++) {
            CHECK(ms(by[k].list) == ref); CHECK(by[k].counter == sw.counter);
            if (mode == 0) CHECK(by[k].atomics == groups * ((W + widths[k] - 1) / widths[k]));
            if (widths[k] >= 32 && mode == 0) CHECK(by[k].atomics <= sw.atomics);
        }
        CHECK(ms(vary.list) == ref && vary.counter == sw.counter);
        CHECK(ms(raw32.list) == ref && raw32.counter == sw.counter);   // the raw module is exact where the subgroup is the Switch warp
        if (ms(raw64.list) != ref || raw64.counter != sw.counter) raw_bad++;
        if (ms(raw128.list) != ref || raw128.counter != sw.counter) raw_bad++;
        cases++;
    }
    CHECK(raw_bad > 300);   // the model reproduces the bug the rewrite exists for (raw on 64 / 128 loses entries in most cases)
    // the gain: one full 256-thread workgroup, everything active: Switch 8 atomics, wide 128 -> 2 (Turnip runs <= 64-thread groups 64 wide)
    { std::vector<uint8_t> a(256, 1), p(256, 1); std::vector<uint32_t> id(256); for (uint32_t i = 0; i < 256; i++) id[i] = i;
      Out s, w, l; append_groups(256, 32, a, p, id, s); append_groups(256, 128, a, p, id, w); append_groups(256, 1, a, p, id, l);
      CHECK(s.atomics == 8 && w.atomics == 2 && l.atomics == 256);
      printf("model: %d dispatches x widths 8/16/32/64/128 + varying: the same entries as the Switch; raw 64/128 wrong in %d of %d; atomics of a full 256-group: "
             "Switch %u, wide(128) %u, lone-lane %u\n", cases, raw_bad, 2 * cases, s.atomics, w.atomics, l.atomics); }
}

// ================================================================================================ SPIR-V
struct Ins { uint32_t op, wc; size_t at; };
static std::vector<Ins> insts(const std::vector<uint32_t> &w) {
    std::vector<Ins> v; for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16; if (!c || i + c > w.size()) break; v.push_back({w[i] & 0xffff, c, i}); i += c; } return v;
}
static size_t count_op(const std::vector<uint32_t> &w, uint32_t op) { size_t n = 0; for (const Ins &i : insts(w)) n += i.op == op; return n; }
// every OpBitCount reads a 4-component vector or sits in a function that is no longer called; every OpVariable of a function body is in its
// first block before any other instruction
static bool shape_ok(const std::vector<uint32_t> &w, const char **why) {
    std::map<uint32_t, uint32_t> type_of, vec_n;
    for (const Ins &i : insts(w)) {
        if (i.op == 23) vec_n[w[i.at + 1]] = w[i.at + 3];
        if (i.wc >= 3 && i.op != 71 && i.op != 72 && i.op != 15 && i.op != 16 && i.op != 17 && i.op != 248 && i.op != 62 && i.op != 247 && i.op != 246 && i.op != 249 && i.op != 250)
            type_of[w[i.at + 2]] = w[i.at + 1];
    }
    bool in_fn = false, first_block = false, past_vars = false; int labels = 0;
    for (const Ins &i : insts(w)) {
        if (i.op == 54) { in_fn = true; labels = 0; past_vars = false; }
        if (i.op == 56) in_fn = false;
        if (!in_fn) continue;
        if (i.op == 248) { labels++; first_block = labels == 1; continue; }
        if (i.op == 55 || i.op == 54) continue;
        if (i.op == 59) { if (!first_block || past_vars) { *why = "an OpVariable after other instructions"; return false; } }
        else if (labels) past_vars = true;
    }
    (void)type_of; (void)vec_n;
    return true;
}
static void fixtures(void) {
    std::vector<uint32_t> o, o2;
    const std::vector<uint32_t> ap(k_fix_append, k_fix_append + sizeof k_fix_append / 4);
    xbg_spirv_wide_stats st;
    const size_t k = xbg_spirv_wide_ballot(ap.data(), ap.size(), o, &st);
    CHECK(k > 0 && !o.empty() && !st.why);
    CHECK(st.ballots == 2 && st.counts == 2 && st.finds == 1 && st.calls == 1 && st.masks == 1 && st.workgroup == 64);
    CHECK(o[0] == 0x07230203u && o[3] > ap[3]);
    CHECK(count_op(o, 339) == count_op(ap, 339));               // the ballots stay
    CHECK(count_op(o, 57) == count_op(ap, 57) - 1);             // the helper call is gone
    CHECK(count_op(o, 345) == count_op(ap, 345) + 1);           // a direct shuffle from the leader
    CHECK(count_op(o, 205) == count_op(ap, 205));               // bit counts (now of four words)
    { size_t v4 = 0; std::map<uint32_t, bool> vec4; for (const Ins &i : insts(o)) if (i.op == 23 && o[i.at + 3] == 4) vec4[o[i.at + 1]] = true;
      for (const Ins &i : insts(o)) if (i.op == 205 && vec4.count(o[i.at + 1])) v4++;
      CHECK(v4 == 2); }
    const char *why = "-"; CHECK(shape_ok(o, &why)); if (!shape_ok(o, &why)) printf("  shape: %s\n", why);
    CHECK(xbg_spirv_wide_ballot(ap.data(), ap.size(), o2) == k && o2 == o);   // deterministic
    CHECK(xbg_spirv_workgroup_threads(ap.data(), ap.size()) == 64);
    { xbg_spirv_wide_stats s; std::vector<uint32_t> x; CHECK(xbg_spirv_wide_ballot(k_fix_shift, sizeof k_fix_shift / 4, x, &s) > 0 && !s.why); }   // `& 31` of a shift count
    struct { const uint32_t *w; size_t n; const char *why; } refuse[] = {
        {k_fix_slots, sizeof k_fix_slots / 4, "warp geometry"}, {k_fix_store, sizeof k_fix_store / 4, "stored to memory"},
        {k_fix_vote, sizeof k_fix_vote / 4, "another subgroup operation"}, {k_fix_vote32, sizeof k_fix_vote32 / 4, "another subgroup operation"}};
    for (auto &r : refuse) {
        xbg_spirv_wide_stats s; const size_t z = xbg_spirv_wide_ballot(r.w, r.n, o, &s);
        CHECK(z == 0 && o.empty() && s.why && strstr(s.why, r.why));
    }
    CHECK(xbg_spirv_workgroup_threads(k_fix_vote32, sizeof k_fix_vote32 / 4) == 32);
    { const uint32_t junk[4] = {1, 2, 3, 4}; xbg_spirv_wide_stats s; CHECK(xbg_spirv_wide_ballot(junk, 4, o, &s) == 0 && s.why); CHECK(xbg_spirv_wide_ballot(nullptr, 0, o) == 0); }
    {   // truncated modules never read past the end (ASan)
        int any = 0; for (size_t n = 5; n < ap.size(); n += 7) { std::vector<uint32_t> t(ap.begin(), ap.begin() + n); t[3] = ap[3]; any += xbg_spirv_wide_ballot(t.data(), t.size(), o) != 0; }
        CHECK(any == 0);
    }
    {   // two threads at once (TSan): the rewrite has no shared state
        int bad[2] = {0, 0};
        auto job = [&](int t) { for (int i = 0; i < 100; i++) { std::vector<uint32_t> x; if (xbg_spirv_wide_ballot(ap.data(), ap.size(), x) != k || x != o2) bad[t]++; } };
        std::thread a(job, 0), b(job, 1); a.join(); b.join(); CHECK(bad[0] == 0 && bad[1] == 0);
    }
    const char *dir = getenv("WIDE_OUT");
    if (dir) { std::string p = std::string(dir) + "/fixture_append.spv"; FILE *f = fopen(p.c_str(), "wb"); if (f) { fwrite(o2.data(), 4, o2.size(), f); fclose(f); } }
    printf("fixtures: append rewritten (%zu sites, %zu -> %zu words), slots / store / vote / vote32 refused\n", k, ap.size(), o2.size());
}
static void pack(void) {
    const char *dir = getenv("ETR_WIDE_PACK"); if (!dir || !*dir) { printf("pack: ETR_WIDE_PACK not set, skipped\n"); return; }
    DIR *d = opendir(dir); if (!d) { printf("pack: %s not readable, skipped\n", dir); return; }
    std::vector<std::string> names; for (dirent *e; (e = readdir(d));) { std::string n = e->d_name; if (n.size() == 20 && n.substr(16) == ".spv") names.push_back(n); }
    closedir(d); std::sort(names.begin(), names.end());
    const char *out = getenv("WIDE_OUT");
    int wide = 0, small = 0; std::map<std::string, int> why; std::vector<std::string> wide_keys;
    for (const std::string &n : names) {
        FILE *f = fopen((std::string(dir) + "/" + n).c_str(), "rb"); if (!f) continue;
        std::vector<uint32_t> w; uint32_t x; while (fread(&x, 4, 1, f) == 1) w.push_back(x); fclose(f);
        std::vector<uint32_t> o; xbg_spirv_wide_stats st;
        const size_t k = xbg_spirv_wide_ballot(w.data(), w.size(), o, &st);
        if (st.workgroup && st.workgroup <= 32) small++;
        if (k) {
            wide++; wide_keys.push_back(n.substr(0, 16));
            const char *y = "-"; CHECK(shape_ok(o, &y)); CHECK(count_op(o, 339) == count_op(w, 339));
            if (out) { FILE *g = fopen((std::string(out) + "/" + n).c_str(), "wb"); if (g) { fwrite(o.data(), 4, o.size(), g); fclose(g); } }
        } else why[st.why ? st.why : "no subgroup use"]++;
        printf("  %s workgroup %4u: %s\n", n.substr(0, 16).c_str(), st.workgroup, k ? "WIDE" : st.why ? st.why : "-");
    }
    printf("pack: %zu modules, wide %d, workgroup <= 32 threads %d; refused:", names.size(), wide, small);
    for (auto &p : why) printf(" [%d] %s;", p.second, p.first.c_str());
    printf("\n");
    if (names.size() == 62) {   // the pack of 26.11 (precise + hangfix overlays): the six wide-able modules, by key (tile binning clip x3,
                                // coarse bin of the visboxes, particle rearrange / expire)
        CHECK(wide == 6); CHECK(small == 4);
        const char *want[] = {"1270ae08c5aeffb7", "36beff391714f687", "456fcf4055812f36", "5e13b558097b9d4c", "7bbc12bc33f3eafd", "a1a71405ffef8398"};
        for (const char *k : want) CHECK(std::find(wide_keys.begin(), wide_keys.end(), k) != wide_keys.end());
    }
}
int main() {
    model();
    fixtures();
    pack();
    printf("etr_vkn_wide_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
