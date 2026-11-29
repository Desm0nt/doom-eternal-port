// [ETERNAL route B, 3.13] Host test of dm/host/hle_etr_vkn_sh_spv.cpp (our exact patches over translated compute modules, hle_etr_vkn_sh.h).
//   model    the identities the rules stand on, on the CPU: warp32's lane (id & 0x60) | ((id & 31) ^ K) == id ^ K for every id < 128 and
//            K < 32 (and where it is not for K >= 32); one-contributor OR == the shuffle; the aggregated atomic of every reduction leaves
//            the word as the per-lane atomics do (random values, partial subgroups, widths 8..128);
//   fixtures dm/host/tests/sh/*.comp in the translator's shape, raw and after the translator's rewrites (warp32 / lone-lane / wide ballot
//            from gfx/vulkan/engine): what each rule must fold and must leave, the interface kept, determinism, two threads;
//   pack     with ETR_SH_PACK (a folder of <key>.raw.spv compute modules) every module through raw / lone / wide / warp32 and the rules:
//            totals per form (SH_OUT gets the results for spirv-val, see etr_vkn_test.sh).
// Tool: etr_vkn_sh_test --rewrite IN OUT [passes] [form]   (form raw | warp32 | lone | wide: the translator's rewrite first) - for tu_stats.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <algorithm>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "../hle_etr_vkn_sh.h"
#include "../../gfx/vulkan/engine/xbg_spirv_warp.h"
#include "../../gfx/vulkan/engine/xbg_spirv_lone.h"
#include "../../gfx/vulkan/engine/xbg_spirv_wide.h"
#include "sh/fixtures.inc"
#include "wide/fixtures.inc"

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)
enum { ALL_OPS = 1 | 2 | 4 | 8 | 16 | 32 };
typedef std::vector<uint32_t> V;

static V form(const V &w, const char *f) {
    V o;
    if (!strcmp(f, "warp32")) { if (xbg_spirv_warp32(w.data(), w.size(), 64, o) && !o.empty()) return o; }
    else if (!strcmp(f, "lone")) { if (xbg_spirv_lone_lane(w.data(), w.size(), o) && !o.empty()) return o; }
    else if (!strcmp(f, "wide")) { xbg_spirv_wide_stats ws; if (xbg_spirv_wide_ballot(w.data(), w.size(), o, &ws) && !o.empty()) return o; }
    return w;
}
static V rw(const V &w, uint32_t passes, etr_vkn_sh_stats *st, uint32_t ops = ALL_OPS) {
    uint32_t *o = nullptr; const size_t n = etr_vkn_sh_rewrite(w.data(), w.size(), passes, ops, st, &o);
    V r; if (n && o) r.assign(o, o + n); free(o); return r;
}
static uint32_t count_op(const V &w, uint32_t op) {
    uint32_t k = 0; for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == op) k++; i += c; } return k;
}
static bool rd(const char *p, V &w) {   // (one read: the pack may sit on a slow mount)
    FILE *f = fopen(p, "rb"); if (!f) return false;
    fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
    w.assign(n > 0 ? (size_t)n / 4 : 0, 0); const size_t r = w.empty() ? 0 : fread(w.data(), 4, w.size(), f); fclose(f);
    return r == w.size() && !w.empty();
}
static void wr(const std::string &p, const V &w) { FILE *f = fopen(p.c_str(), "wb"); if (f) { fwrite(w.data(), 4, w.size(), f); fclose(f); } }

// ---------------------------------------------------------------- model
static void model() {
    int bad_lt32 = 0, diff_ge32 = 0;
    for (uint32_t id = 0; id < 128; id++) for (uint32_t k = 0; k < 64; k++) {
        const uint32_t w32 = (id & 0x60) | ((id & 31) ^ k), x = id ^ k;
        if (k < 32 && w32 != x) bad_lt32++;
        if (k >= 32 && w32 != x) diff_ge32++;
    }
    CHECK(bad_lt32 == 0); CHECK(diff_ge32 > 0);   // the proof of K < 32 is needed
    std::mt19937 rng(1313);
    int bad_uni = 0, bad_atom = 0;
    for (int it = 0; it < 4000; it++) {
        const uint32_t width = 8u << (it % 5);   // 8 .. 128
        uint64_t act[2] = {rng(), rng()}; act[0] |= 1;   // at least one lane
        uint32_t v[128], L = 0; for (uint32_t i = 0; i < width; i++) v[i] = rng();
        do L = rng() % width; while (!((act[L >> 6] >> (L & 63)) & 1));
        uint32_t orv = 0; for (uint32_t i = 0; i < width; i++) if ((act[i >> 6] >> (i & 63)) & 1) orv |= i == L ? v[i] : 0u;
        if (orv != v[L]) bad_uni++;
        for (int op = 0; op < 8; op++) {   // add, smin, umin, smax, umax, and, or, xor
            uint32_t a = rng(), b = a, red = 0; bool first = true;
            auto f = [&](uint32_t x, uint32_t y) -> uint32_t {
                switch (op) { case 0: return x + y; case 1: return (uint32_t)std::min((int32_t)x, (int32_t)y); case 2: return std::min(x, y);
                              case 3: return (uint32_t)std::max((int32_t)x, (int32_t)y); case 4: return std::max(x, y); case 5: return x & y; case 6: return x | y; default: return x ^ y; }
            };
            for (uint32_t i = 0; i < width; i++) if ((act[i >> 6] >> (i & 63)) & 1) { a = f(a, v[i]); red = first ? v[i] : f(red, v[i]); first = false; }
            b = f(b, red);
            if (a != b) bad_atom++;
        }
    }
    CHECK(bad_uni == 0); CHECK(bad_atom == 0);
    printf("model: warp32 lane == id ^ K for K < 32 (128 x 32), differs for K >= 32 at %d; OR of one contributor == shuffle (4000); aggregated == per-lane atomics for 8 reductions (32000): bad %d / %d\n",
           diff_ge32, bad_uni, bad_atom);
}

// ---------------------------------------------------------------- fixtures
static std::string g_out;
static void fixtures() {
    const V bfly(k_sh_bfly, k_sh_bfly + sizeof k_sh_bfly / 4), bvar(k_sh_bflyvar, k_sh_bflyvar + sizeof k_sh_bflyvar / 4), atom(k_sh_atom, k_sh_atom + sizeof k_sh_atom / 4);
    const V app(k_fix_append, k_fix_append + sizeof k_fix_append / 4);
    char why[200];
    // XOR raw: the one helper shuffle -> ShuffleXor (the helper reads K from its parameter: a load at the shuffle)
    { etr_vkn_sh_stats s; const V o = rw(bfly, ETR_SH_XOR, &s);
      CHECK(!o.empty()); CHECK(s.xor_fold == 1); CHECK(s.shfl_left == 0); CHECK(count_op(o, 346) == 1); CHECK(count_op(o, 345) == 0);
      CHECK(etr_vkn_sh_iface_same(bfly.data(), bfly.size(), o.data(), o.size(), why, sizeof why));
      if (!g_out.empty()) wr(g_out + "/fix_bfly_raw.spv", o); }
    // XOR after warp32: folded, K proven < 32 from the five call sites
    { const V w = form(bfly, "warp32"); CHECK(w != bfly); CHECK(count_op(w, 345) == 1);
      etr_vkn_sh_stats s; const V o = rw(w, ETR_SH_XOR, &s);
      CHECK(s.xor_fold == 1); CHECK(s.xor_skip == 0); CHECK(count_op(o, 346) == 1); CHECK(count_op(o, 345) == 0);
      CHECK(etr_vkn_sh_iface_same(w.data(), w.size(), o.data(), o.size(), why, sizeof why));
      if (!g_out.empty()) { wr(g_out + "/fix_bfly_w32.spv", o); wr(g_out + "/fix_bfly_w32_in.spv", w); } }
    // XOR with a K from memory: raw folds, warp32 must not
    { etr_vkn_sh_stats s; const V o = rw(bvar, ETR_SH_XOR, &s); CHECK(s.xor_fold == 1); if (!g_out.empty()) wr(g_out + "/fix_bflyvar_raw.spv", o); }
    { const V w = form(bvar, "warp32"); etr_vkn_sh_stats s; const V o = rw(w, ETR_SH_XOR, &s);
      CHECK(o.empty()); CHECK(s.xor_fold == 0); CHECK(s.xor_skip == 1); CHECK(s.shfl_left == 1); }
    // no SHUFFLE on the device: nothing
    { etr_vkn_sh_stats s; const V o = rw(bfly, ETR_SH_XOR, &s, 1 | 2 | 4 | 8); CHECK(o.empty()); CHECK(s.xor_fold == 0); }
    // UNI: the wide ballot's leader shuffle (the append fixture of the wide test, through xbg_spirv_wide)
    { const V w = form(app, "wide"); CHECK(w != app); const uint32_t before = count_op(w, 345);
      etr_vkn_sh_stats s; const V o = rw(w, ETR_SH_UNI, &s);
      CHECK(before >= 1); CHECK(s.uni_fold + s.uni_dyn == before); CHECK(count_op(o, 345) == s.uni_dyn); CHECK(count_op(o, 360) == before);
      CHECK(count_op(o, 336) >= s.uni_dyn); CHECK(count_op(o, 245) >= s.uni_dyn);   // AllEqual + OpPhi of the run-time test
      CHECK(etr_vkn_sh_iface_same(w.data(), w.size(), o.data(), o.size(), why, sizeof why));
      printf("fixtures: wide append leader shuffles %u: folded %u, left %u\n", before, s.uni_fold, s.shfl_left);
      if (!g_out.empty()) wr(g_out + "/fix_append_wide.spv", o); }
    // [4.2 28.11] UNI by the control flow: the same wide append with ETR_SH_UNI_FLOW - no run-time test in main, the shuffle only in the
    // (dead) helper; without the bit as before; the bit alone (no UNI) does nothing
    { const V w = form(app, "wide"); const uint32_t before = count_op(w, 345);
      etr_vkn_sh_stats s0, s; const V o0 = rw(w, ETR_SH_UNI, &s0); const V o = rw(w, ETR_SH_UNI | ETR_SH_UNI_FLOW, &s);
      CHECK(s0.uni_flow == 0); CHECK(s.uni_flow >= 1); CHECK(s.uni_fold == s0.uni_fold + s.uni_flow); CHECK(s.uni_dyn + s.uni_flow == s0.uni_dyn);
      CHECK(s.uni_fold + s.uni_dyn == before); CHECK(count_op(o, 345) == s.uni_dyn); CHECK(count_op(o, 360) == before);
      CHECK(s.uni_dyn <= 1);   // (the translator's helper function, no longer called, keeps its own shuffle: its lane is a parameter)
      CHECK(etr_vkn_sh_iface_same(w.data(), w.size(), o.data(), o.size(), why, sizeof why));
      CHECK(rw(w, ETR_SH_UNI | ETR_SH_UNI_FLOW, nullptr) == o);
      { etr_vkn_sh_stats sx; CHECK(rw(w, ETR_SH_UNI_FLOW, &sx).empty()); CHECK(sx.uni_fold == 0 && sx.uni_flow == 0); }
      printf("fixtures: wide append with the flow proof: folded %u (by the flow %u), run-time test %u, shuffles left %u\n", s.uni_fold, s.uni_flow, s.uni_dyn, s.shfl_left);
      if (!g_out.empty()) wr(g_out + "/fix_append_wide_flow.spv", o); }
    // the flow fixture (tests/sh/flow.comp): 7 shuffles, exactly a and d proven, the five traps refused (they keep the run-time test)
    { const V fl(k_sh_flow, k_sh_flow + sizeof k_sh_flow / 4); CHECK(count_op(fl, 345) == 7);
      etr_vkn_sh_stats s0, s; const V o0 = rw(fl, ETR_SH_UNI, &s0); const V o = rw(fl, ETR_SH_UNI | ETR_SH_UNI_FLOW, &s);
      CHECK(s0.uni_fold == 0); CHECK(s0.uni_dyn == 7); CHECK(s0.uni_flow == 0);
      CHECK(s.uni_flow == 2); CHECK(s.uni_fold == 2); CHECK(s.uni_dyn == 5); CHECK(s.shfl_left == 5); CHECK(count_op(o, 345) == 5); CHECK(count_op(o, 360) == 7);
      CHECK(count_op(o, 336) == 5);   // AllEqual only for the five
      CHECK(etr_vkn_sh_iface_same(fl.data(), fl.size(), o.data(), o.size(), why, sizeof why));
      // which two: the first shuffle of the module (a) and the one inside the 4-round loop (d) lost their shuffle; in the result the
      // remaining five shuffles are b, c, e, f, g in this order - each still reads the lane the source gave it
      { std::vector<uint32_t> src, dst;
        for (size_t i = 5; i < fl.size();) { const uint32_t c = fl[i] >> 16; if ((fl[i] & 0xffff) == 345) src.push_back(fl[i + 5]); i += c; }
        for (size_t i = 5; i < o.size();) { const uint32_t c = o[i] >> 16; if ((o[i] & 0xffff) == 345) dst.push_back(o[i + 5]); i += c; }
        CHECK(src.size() == 7 && dst.size() == 5);
        if (src.size() == 7 && dst.size() == 5) { CHECK(dst[0] == src[1]); CHECK(dst[1] == src[2]); CHECK(dst[2] == src[4]); CHECK(dst[3] == src[5]); CHECK(dst[4] == src[6]); } }
      printf("fixtures: flow: 7 shuffles, proven by the flow %u, run-time test %u\n", s.uni_flow, s.uni_dyn);
      if (!g_out.empty()) wr(g_out + "/fix_flow.spv", o); }
    // UNI must not take the per-lane source of the raw SHFL.IDX helper
    { etr_vkn_sh_stats s; const V o = rw(app, ETR_SH_UNI | ETR_SH_UNI_FLOW, &s); CHECK(s.uni_fold == 0); CHECK(s.uni_flow == 0); CHECK(s.uni_dyn >= 1); }   // [4.2] nor by the flow
    { etr_vkn_sh_stats s; const V o = rw(app, ETR_SH_UNI, &s); CHECK(s.uni_fold == 0); CHECK(s.uni_dyn >= 1); }   // never "proven"
    { etr_vkn_sh_stats s; const V o = rw(app, ETR_SH_UNI, &s, 1 | 4 | 8 | 16); CHECK(o.empty()); CHECK(s.uni_skip >= 1); }   // no VOTE: no run-time test
    { etr_vkn_sh_stats s; const V o = rw(bfly, ETR_SH_UNI, &s); CHECK(s.uni_fold == 0); }
    // ATOM: OR dynamic word, ADD constant word (after the phi block), MAX in the loop body, OR shared, XOR -> 5; the append stays
    { etr_vkn_sh_stats s; const V o = rw(atom, ETR_SH_ATOM, &s);
      CHECK(s.atom_agg == 5); CHECK(s.atom_skip == 1); CHECK(count_op(o, 333) == 5); CHECK(count_op(o, 360) == 2); CHECK(count_op(o, 349) == 1);
      CHECK(count_op(o, 357) == 1); CHECK(count_op(o, 361) == 1); CHECK(count_op(o, 336) == 3);   // AllEqual: word index, shared index, xor index (cnt / mx constant words)
      CHECK(count_op(o, 241) == 4); CHECK(count_op(o, 234) == 2 + 1);   // or: (agg + plain) x 2; add: agg + plain + the append
      CHECK(etr_vkn_sh_iface_same(atom.data(), atom.size(), o.data(), o.size(), why, sizeof why));
      if (!g_out.empty()) wr(g_out + "/fix_atom.spv", o); }
    // the translator's warp-aggregated OR of the bfly fixture, through lone-lane: the per-lane atomics aggregated again
    { const V w = form(bfly, "lone"); etr_vkn_sh_stats s; const V o = rw(w, ETR_SH_ALL, &s);
      CHECK(s.atom_agg == 2); CHECK(s.shfl_left == 0);
      if (!g_out.empty()) wr(g_out + "/fix_bfly_lone.spv", o); }
    { etr_vkn_sh_stats s; const V o = rw(atom, ETR_SH_ATOM, &s, 1 | 16); CHECK(o.empty()); }   // no vote / arithmetic: nothing
    // all rules at once, determinism, a module twice the same; two threads at once
    { etr_vkn_sh_stats s1, s2; const V a = rw(form(bfly, "warp32"), ETR_SH_ALL, &s1), b = rw(form(bfly, "warp32"), ETR_SH_ALL, &s2);
      CHECK(!a.empty()); CHECK(a == b); CHECK(s1.xor_fold == 1); CHECK(s1.atom_agg == 2);
      V r1, r2; std::thread t1([&] { for (int i = 0; i < 20; i++) r1 = rw(atom, ETR_SH_ALL, nullptr); }), t2([&] { for (int i = 0; i < 20; i++) r2 = rw(atom, ETR_SH_ALL, nullptr); });
      t1.join(); t2.join(); CHECK(r1 == r2); CHECK(!r1.empty()); }
    // not SPIR-V / truncated: nothing, no crash
    { const V junk = {1, 2, 3}; CHECK(rw(junk, ETR_SH_ALL, nullptr).empty()); V t(bfly.begin(), bfly.begin() + 40); CHECK(rw(t, ETR_SH_ALL, nullptr).empty()); }
    printf("fixtures: bfly raw / warp32 / lone, bflyvar, wide append, atom: %d checks so far\n", g_checks);
}

// ---------------------------------------------------------------- pack
static void pack(const char *dir) {
    DIR *d = opendir(dir); if (!d) { printf("pack: %s not found, skipped\n", dir); return; }
    std::vector<std::string> keys; for (dirent *e; (e = readdir(d));) { std::string n = e->d_name; const size_t p = n.find(".raw.spv"); if (p != std::string::npos && p + 8 == n.size()) keys.push_back(n.substr(0, p)); }
    closedir(d); std::sort(keys.begin(), keys.end());
    {   // [4.2 28.11] the wide form with the flow proof: every leader shuffle of every wide module folded, only the dead helpers' own left
        uint32_t mods = 0, flow = 0, fold = 0, dyn = 0, dyn0 = 0, left = 0, bad = 0;
        for (auto &k : keys) {
            V w; if (!rd((std::string(dir) + "/" + k + ".raw.spv").c_str(), w)) continue;
            const V x = form(w, "wide"); if (x == w) continue;
            etr_vkn_sh_stats s0, s; rw(x, ETR_SH_XOR | ETR_SH_UNI, &s0); const V o = rw(x, ETR_SH_XOR | ETR_SH_UNI | ETR_SH_UNI_FLOW, &s);
            mods++; flow += s.uni_flow; fold += s.uni_fold; dyn += s.uni_dyn; dyn0 += s0.uni_dyn; left += s.shfl_left;
            if (s.uni_dyn > 1 || s.uni_fold + s.uni_dyn != s0.uni_fold + s0.uni_dyn) bad++;
            if (!o.empty() && !etr_vkn_sh_iface_same(x.data(), x.size(), o.data(), o.size(), nullptr, 0)) bad++;
            if (!o.empty() && !g_out.empty()) wr(g_out + "/" + k + ".wideflow.spv", o);
        }
        CHECK(bad == 0); CHECK(mods == 0 || flow > 0);
        printf("pack wide + flow [4.2]: modules %u; leader shuffles folded %u (by the flow %u), run-time test %u (was %u), shuffles left %u (one per module: the unused helper)\n", mods, fold, flow, dyn, dyn0, left);
    }
    const char *forms[] = {"raw", "lone", "wide", "warp32"};
    for (const char *f : forms) {
        etr_vkn_sh_stats t; memset(&t, 0, sizeof t); uint32_t mods = 0, changed = 0, shfl_in = 0, iface_bad = 0;
        for (auto &k : keys) {
            V w; if (!rd((std::string(dir) + "/" + k + ".raw.spv").c_str(), w)) continue;
            const V x = form(w, f); if (strcmp(f, "raw") && x == w) continue;   // the form does not apply to it
            mods++; shfl_in += etr_vkn_sh_shuffles(x.data(), x.size());
            etr_vkn_sh_stats s; const V o = rw(x, ETR_SH_ALL, &s);
            t.uni_dyn += s.uni_dyn; t.xor_fold += s.xor_fold; t.xor_skip += s.xor_skip; t.uni_fold += s.uni_fold; t.uni_skip += s.uni_skip; t.atom_agg += s.atom_agg; t.atom_skip += s.atom_skip;
            t.shfl_left += o.empty() ? etr_vkn_sh_shuffles(x.data(), x.size()) : s.shfl_left;
            if (!o.empty()) {
                changed++;
                if (!etr_vkn_sh_iface_same(x.data(), x.size(), o.data(), o.size(), nullptr, 0)) iface_bad++;
                if (rw(x, ETR_SH_ALL, nullptr) != o) iface_bad++;   // deterministic
                if (!g_out.empty()) wr(g_out + "/" + k + "." + f + ".spv", o);
            }
        }
        CHECK(iface_bad == 0);
        printf("pack %-6s: modules %u, changed %u; shuffles %u -> left %u (xor folded %u, skipped %u; uniform lane folded %u, run-time test %u, left %u); atomics aggregated %u, left %u\n",
               f, mods, changed, shfl_in, t.shfl_left, t.xor_fold, t.xor_skip, t.uni_fold, t.uni_dyn, t.uni_skip, t.atom_agg, t.atom_skip);
    }
}

int main(int argc, char **argv) {
    if (argc >= 4 && !strcmp(argv[1], "--rewrite")) {
        V w; if (!rd(argv[2], w)) return 2;
        const V x = form(w, argc >= 6 ? argv[5] : "raw");
        etr_vkn_sh_stats s; const V o = rw(x, argc >= 5 ? (uint32_t)strtoul(argv[4], nullptr, 0) : (uint32_t)ETR_SH_ALL, &s);
        wr(argv[3], o.empty() ? x : o);
        printf("%s: xor %u (skip %u), uniform %u + run-time %u (skip %u), atomics %u (skip %u), shuffles left %u%s\n", argv[2], s.xor_fold, s.xor_skip, s.uni_fold, s.uni_dyn, s.uni_skip, s.atom_agg, s.atom_skip, s.shfl_left, o.empty() ? " (unchanged)" : "");
        return 0;
    }
    const char *o = getenv("SH_OUT"); if (o) g_out = o;
    model();
    fixtures();
    const char *p = getenv("ETR_SH_PACK"); if (p && *p) pack(p); else printf("pack: ETR_SH_PACK not set, skipped\n");
    printf("etr_vkn_sh_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
