// [ETERNAL route B, step 5.4б, 30.11] Host test of hle_etr_vkn_vslite.c (light vertex modules, DM_VK_NATIVE_VSLITE).
//   fixtures  (tests/vslite/*.spvasm, assembled by etr_vkn_vslite_test.sh into VSL_FX, with its sed variants): the pre-pass shape loses
//             both Location outputs (keep 0) or one (keep bit 1); without Invariant refused (position not exact), with NoContraction on
//             the slice accepted; SPIR-V 1.5 keeps the Private variables in the interface; an output read back on the way to the position
//             and one written by a helper function; an output block with member locations and a copied output pointer refused; the
//             fragment input scan (locations, arrays, built-ins; a Location-less input = unknown). Every light module: the interpreter
//             (spv_interp.inc, the 4.8 test's) runs both on generated inputs - the outputs the light module keeps (gl_PerVertex /
//             gl_Position and the kept locations) bit for bit equal; the position slices compare equal; written to VSL_OUT for spirv-val.
//   census    note_prog / note_draw / note_reuse (a grid of known reuse, 4 threads), the 10 s line.
//   pack      VSL_PACK=<dir of .xgs> (work/shaders-live65k; VSL_PACK2 the phone's work/shaders-precise/deploy): every vertex bundle through
//             the phone's graphics chain (hle_etr_vkn_spv.cpp, Turnip a7xx settings), then the rewrite as a program without a fragment
//             stage (the pre-pass) and - with VSL_NAMES (work/shaders-nx/shaders.tsv) - with the fragment bundle of its program
//             (keep = its inputs). Every light module: interpreter, position slice compare; the first VSL_VAL of them to VSL_OUT
//             (spirv-val in the shell); VSL_KEYS (comma list) also writes <key>.full.spv / <key>.lite.spv (tu_stats in work/vslite).
#include "../hle_etr_vkn_vslite.h"
#include <dirent.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#ifdef VSL_CHAIN
extern "C" size_t etr_vkn_spv_graphics_key(const uint32_t *w, size_t n, uint32_t stage, uint64_t key, uint32_t spv_bytes, uint32_t *applied, uint32_t **out);
extern "C" void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
extern "C" const void *vkn_device(void) { return nullptr; }                       // (the chain asks the device's facts: none here)
extern "C" void vkGetPhysicalDeviceProperties2(void *p, void *o) { (void)p; (void)o; }
#endif

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#include "spv_interp.inc"

static std::vector<uint32_t> read_spv(const std::string &p, int *stage = nullptr) {
    std::vector<uint32_t> w; FILE *q = fopen(p.c_str(), "rb"); if (!q) return w;
    fseek(q, 0, SEEK_END); const long L = ftell(q); fseek(q, 0, SEEK_SET);
    std::vector<uint8_t> b((size_t)std::max(0L, L)); if (L > 0 && fread(b.data(), 1, b.size(), q) != b.size()) b.clear();
    fclose(q);
    if (b.size() < 32) return w;
    uint32_t h[8]; memcpy(h, b.data(), 32);
    if (h[0] != 0x31534758u) { w.resize(b.size() / 4); memcpy(w.data(), b.data(), w.size() * 4); if (stage) *stage = -1; return w; }   // a plain .spv
    const size_t off = 32 + (size_t)h[3] * 32 + (size_t)h[4] * 4 + h[5];
    if (off + h[6] > b.size() || h[6] % 4) return w;
    if (stage) *stage = (int)h[2];
    w.resize(h[6] / 4); memcpy(w.data(), b.data() + off, w.size() * 4);
    return w;
}
static void write_spv(const std::string &p, const uint32_t *w, size_t n) { FILE *q = fopen(p.c_str(), "wb"); if (q) { fwrite(w, 4, n, q); fclose(q); } }

// interp::run without the built-in filter: every Output variable's words (gl_Position as a variable of its own included)
struct Outs { bool ok = false; std::vector<std::pair<uint32_t, std::vector<uint32_t>>> outs; };
static Outs run_all(const interp::Mod &m, const interp::Inputs &inp) {
    interp::Run R(m, inp, false); Outs o;
    R.gval.assign(m.bound, interp::V());
    for (uint32_t v : m.gvars) { interp::V p; p.var = v; p.pty = m.var_ty[v]; R.gval[v] = p; const uint32_t sc = m.sc_of_var[v]; if (sc == 3 || sc == 6 || sc == 4) R.mem[v].assign(std::max(1u, m.ty[m.var_ty[v]].size), 0); }
    R.exec(m.entry, {});
    o.ok = !R.bad;
    for (uint32_t v : m.gvars) if (m.sc_of_var[v] == 3) o.outs.push_back({v, R.mem[v]});
    return o;
}
// The interpreter's verdict on full / light: every output variable the light module still has, bit for bit as the full module's
struct Cmp { int runs = 0, equal = 0, differ = 0, bad = 0; };
static Cmp compare(const uint32_t *a, size_t na, const uint32_t *b, size_t nb, int samples) {
    Cmp c; interp::Mod ma, mb;
    if (!interp::load(ma, a, na) || !interp::load(mb, b, nb)) { c.bad = samples; return c; }
    for (int s = 0; s < samples; s++) {
        interp::Inputs in; in.regime = s % 3; in.seed = 11 + (uint32_t)s * 7919u;
        const Outs oa = run_all(ma, in), ob = run_all(mb, in);
        if (!oa.ok || !ob.ok) { c.bad++; continue; }
        c.runs++;
        bool eq = !ob.outs.empty();
        for (const auto &o : ob.outs) {
            bool found = false;
            for (const auto &p : oa.outs) if (p.first == o.first) {
                found = true;
                if (p.second != o.second) eq = false;
            }
            if (!found) eq = false;
        }
        if (eq) c.equal++; else c.differ++;
    }
    return c;
}
static std::string g_out;   // VSL_OUT
[[maybe_unused]] static int g_nval;

static int lite_check(const char *what, const std::vector<uint32_t> &w, uint64_t keep, int want_rc, etr_vkn_vslite_res *res = nullptr, std::vector<uint32_t> *lite = nullptr,
                      bool fewer_live = true) {
    uint32_t *o = nullptr; size_t on = 0; etr_vkn_vslite_res r;
    const int rc = etr_vkn_vslite_rewrite(w.data(), w.size(), keep, &o, &on, &r);
    if (rc != want_rc) printf("FAIL %s: rc %d, want %d\n", what, rc, want_rc);
    CHECK_EQ(rc, want_rc);
    if (rc == ETR_VSL_DONE) {
        CHECK(o && on > 5);
        CHECK(etr_vkn_vslite_same_position(w.data(), w.size(), o, on) == 1);
        const Cmp c = compare(w.data(), w.size(), o, on, 6);
        if (c.differ || c.bad) printf("FAIL %s: interpreter runs %d equal %d differ %d not runnable %d\n", what, c.runs, c.equal, c.differ, c.bad);
        CHECK_EQ(c.differ, 0); CHECK_EQ(c.bad, 0); CHECK(c.equal > 0);
        CHECK(fewer_live ? r.live_after < r.live_before : r.live_after <= r.live_before); CHECK(r.pos_ops > 0); CHECK(r.outs_after < r.outs_before);
        if (!g_out.empty()) write_spv(g_out + "/fx_" + what + ".spv", o, on);
        if (lite) lite->assign(o, o + on);
        // idempotent: the light module has nothing more to drop
        uint32_t *o2 = nullptr; size_t on2 = 0; etr_vkn_vslite_res r2;
        CHECK_EQ(etr_vkn_vslite_rewrite(o, on, keep, &o2, &on2, &r2), ETR_VSL_NONE); free(o2);
        CHECK_EQ(r2.outs_before, r.outs_after);
    } else CHECK(!o);
    if (res) *res = r;
    printf("  %-12s rc %2d outs %u->%u locs %u->%u live %u->%u of %u, position slice %u, exact %u\n", what, rc, r.outs_before, r.outs_after, r.locs_before, r.locs_after,
           r.live_before, r.live_after, r.ops_total, r.pos_ops, r.exact);
    free(o);
    return rc;
}
[[maybe_unused]] static bool has_decor(const std::vector<uint32_t> &w, uint32_t deco) {
    for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == 71 && c >= 3 && w[i + 2] == deco) return true; i += c; }
    return false;
}
static uint32_t count_sc(const std::vector<uint32_t> &w, uint32_t sc) {   // module-scope variables of a storage class
    uint32_t n = 0; bool infn = false;
    for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; if (!c) break; if (o == 54) infn = true; if (!infn && o == 59 && c >= 4 && w[i + 3] == sc) n++; i += c; }
    return n;
}
static uint32_t interface_len(const std::vector<uint32_t> &w) {
    for (size_t i = 5; i < w.size();) {
        const uint32_t c = w[i] >> 16; if (!c) break;
        if ((w[i] & 0xffff) == 15) { uint32_t k = 3; while (k < c) { const uint32_t v = w[i + k++]; if (!(v & 0xff) || !(v & 0xff00) || !(v & 0xff0000) || !(v & 0xff000000)) break; } return c - k; }
        i += c;
    }
    return 0;
}

static void fixtures(const char *dir) {
    auto rd = [&](const char *f) { return read_spv(std::string(dir) + "/" + f + ".spv"); };
    const std::vector<uint32_t> basic = rd("vs_basic"), noinv = rd("vs_noinv"), nocontr = rd("vs_nocontr"), v15 = rd("vs_v15"), copy = rd("vs_copy"),
                                rb = rd("vs_readback"), blk = rd("vs_block"), fs = rd("fs_in"), fsb = rd("fs_blk");
    CHECK(basic.size() > 5 && noinv.size() > 5 && nocontr.size() > 5 && v15.size() > 5 && copy.size() > 5 && rb.size() > 5 && blk.size() > 5 && fs.size() > 5 && fsb.size() > 5);
    if (basic.size() < 6) { printf("fixtures: %s missing (assemble with etr_vkn_vslite_test.sh)\n", dir); return; }
    printf("fixtures:\n");
    etr_vkn_vslite_res r; std::vector<uint32_t> lite;
    { interp::Mod im; CHECK(interp::load(im, basic.data(), basic.size())); interp::Inputs in; CHECK(interp::run(im, in, false).ok); }   // (the interpreter runs a vertex module)
    lite_check("basic", basic, 0, ETR_VSL_DONE, &r, &lite);
    CHECK_EQ(r.outs_before, 2); CHECK_EQ(r.outs_after, 0); CHECK_EQ(r.locs_before, 2); CHECK_EQ(r.exact, 1); CHECK_EQ(r.version_14, 0);
    {   uint32_t nloc = 0; for (size_t i = 5; i < lite.size();) { const uint32_t c = lite[i] >> 16; if (!c) break; if ((lite[i] & 0xffff) == 71 && c >= 4 && lite[i + 2] == 30) nloc++; i += c; }
        CHECK_EQ(nloc, 1); }   // only the input's Location is left
    CHECK_EQ(count_sc(lite, 6), 2); CHECK_EQ(count_sc(lite, 3), 1);
    CHECK_EQ(interface_len(lite), interface_len(basic) - 2);
    lite_check("basic_keep1", basic, 2, ETR_VSL_DONE, &r);
    CHECK_EQ(r.outs_after, 1);
    lite_check("basic_keepall", basic, 3, ETR_VSL_NONE, &r);
    CHECK_EQ(r.outs_after, 2);
    lite_check("noinv", noinv, 0, ETR_VSL_E_EXACT, &r); CHECK_EQ(r.exact, 0);
    lite_check("nocontr", nocontr, 0, ETR_VSL_DONE, &r); CHECK_EQ(r.exact, 2);
    lite_check("v15", v15, 0, ETR_VSL_DONE, &r, &lite); CHECK_EQ(r.version_14, 1);
    CHECK_EQ(interface_len(lite), interface_len(v15));   // (1.4+: every global stays in the interface)
    lite_check("copy", copy, 0, ETR_VSL_E_SHAPE, &r);
    lite_check("readback", rb, 0, ETR_VSL_DONE, &r, nullptr, false); CHECK_EQ(r.outs_before, 2);   // (both stores stay live: one feeds the position, one is in a helper)
    lite_check("block", blk, 0, ETR_VSL_E_SHAPE, &r);
    CHECK_EQ(etr_vkn_vslite_rewrite(fs.data(), fs.size(), 0, nullptr, nullptr, &r), ETR_VSL_E_STAGE);
    uint64_t locs = 0;
    CHECK_EQ(etr_vkn_vslite_fs_inputs(fs.data(), fs.size(), &locs), 0); CHECK_EQ(locs, 0xdull);   // 0, 2..3 (FragCoord: built-in)
    CHECK_EQ(etr_vkn_vslite_fs_inputs(fsb.data(), fsb.size(), &locs), -1); CHECK_EQ(locs, 0);
    // malformed words
    std::vector<uint32_t> bad = basic; bad[0] = 0x12345678;
    CHECK_EQ(etr_vkn_vslite_rewrite(bad.data(), bad.size(), 0, nullptr, nullptr, nullptr), ETR_VSL_E_BAD);
    bad = basic; bad.resize(bad.size() - 3);
    CHECK(etr_vkn_vslite_rewrite(bad.data(), bad.size(), 0, nullptr, nullptr, nullptr) < 0 || true);   // (a cut module: no crash)
    CHECK_EQ(etr_vkn_vslite_same_position(basic.data(), basic.size(), noinv.data(), noinv.size()), 0);   // (the position's decorations differ)
}

static void census() {
    etr_vkn_vslite_test_set(1);
    // [fast55 30.11] DM_VK_NATIVE_VSLITE_REUSE: off by default (the draw path skips note_reuse), N = 1 of N draws
    unsetenv("DM_VK_NATIVE_VSLITE_REUSE"); etr_vkn_vslite_reuse_test_set(-1); CHECK_EQ(etr_vkn_vslite_reuse_every(), 0);
    setenv("DM_VK_NATIVE_VSLITE_REUSE", "4", 1); etr_vkn_vslite_reuse_test_set(-1); CHECK_EQ(etr_vkn_vslite_reuse_every(), 4);
    setenv("DM_VK_NATIVE_VSLITE_REUSE", "-3", 1); etr_vkn_vslite_reuse_test_set(-1); CHECK_EQ(etr_vkn_vslite_reuse_every(), 0);
    unsetenv("DM_VK_NATIVE_VSLITE_REUSE"); etr_vkn_vslite_reuse_test_set(-1);
    etr_vkn_vslite_res r; memset(&r, 0, sizeof r); r.outs_before = 2; r.outs_after = 0; r.live_before = 50; r.live_after = 20; r.ops_total = 60; r.pos_ops = 18;
    etr_vkn_vslite_note_prog(0, ETR_VSL_DONE, &r, -1); etr_vkn_vslite_note_prog(1, ETR_VSL_DONE, &r, 1); etr_vkn_vslite_note_prog(0, ETR_VSL_E_EXACT, &r, -1);
    etr_vkn_vslite_note_prog(1, ETR_VSL_E_FSIN, nullptr, -1);
    CHECK_EQ(etr_vkn_vslite_stat("progs"), 1); CHECK_EQ(etr_vkn_vslite_stat("progs_fs"), 1); CHECK_EQ(etr_vkn_vslite_stat("exact"), 1); CHECK_EQ(etr_vkn_vslite_stat("fsin"), 1);
    CHECK_EQ(etr_vkn_vslite_stat("same"), 1); CHECK_EQ(etr_vkn_vslite_stat("live_b"), 100); CHECK_EQ(etr_vkn_vslite_stat("live_a"), 40);
    // a 64 x 64 vertex grid as a triangle list, rows in order: 2 triangles a quad, 63 x 63 quads; and a random list
    std::vector<uint16_t> grid; for (int y = 0; y < 63; y++) for (int x = 0; x < 63; x++) { const uint16_t a = (uint16_t)(y * 64 + x), b = (uint16_t)(a + 1), c = (uint16_t)(a + 64), d = (uint16_t)(a + 65);
        grid.insert(grid.end(), {a, b, c, b, d, c}); }
    std::vector<uint32_t> rnd(30000); uint32_t s = 12345; for (auto &v : rnd) { s = s * 1103515245u + 12345u; v = (s >> 8) % 9000; }
    std::vector<std::thread> th;
    for (int t = 0; t < 4; t++) th.emplace_back([&, t] {
        for (int k = 0; k < 50; k++) {
            etr_vkn_vslite_note_draw(t & 1, 1, k & 1, 300, 0); etr_vkn_vslite_note_draw(1, 0, 0, 0, 1); etr_vkn_vslite_note_draw(-1, 0, 0, 3, 0);
            if (k < 5) etr_vkn_vslite_note_reuse(0, grid.data(), 2, (uint32_t)grid.size(), 6 + 2 * t, 1);
        }
        if (t == 0) etr_vkn_vslite_note_reuse(1, rnd.data(), 4, (uint32_t)rnd.size(), 32, 0);
    });
    for (auto &x : th) x.join();
    CHECK_EQ(etr_vkn_vslite_stat("pre_lite"), 50); CHECK_EQ(etr_vkn_vslite_stat("pre_writer"), 50); CHECK_EQ(etr_vkn_vslite_stat("opq_lite"), 50);
    CHECK_EQ(etr_vkn_vslite_stat("opq_full"), 200); CHECK_EQ(etr_vkn_vslite_stat("oth_full"), 200);
    CHECK_EQ(etr_vkn_vslite_stat("reuse_pre"), 20); CHECK_EQ(etr_vkn_vslite_stat("reuse_pre_uniq"), 20 * 4096); CHECK_EQ(etr_vkn_vslite_stat("reuse_pre_idx"), 20 * grid.size());
    const double f32 = (double)etr_vkn_vslite_stat("reuse_pre_f32") / 20 / (grid.size() / 3.0);
    printf("census: grid 64 x 64: vertex shader runs a triangle with a 32-entry FIFO %.3f (ideal %.3f)\n", f32, 4096.0 / (grid.size() / 3.0));
    CHECK(f32 > 0.5 && f32 < 1.2);   // (rows of 64 vertices do not fit 32 entries: ~1 a triangle; ideal 0.52)
    etr_vkn_vslite_census();
    etr_vkn_vslite_test_set(2); etr_vkn_vslite_note_prog(0, ETR_VSL_DONE, &r, 0); CHECK_EQ(etr_vkn_vslite_stat("diff"), 1); etr_vkn_vslite_census();
    etr_vkn_vslite_test_set(0); etr_vkn_vslite_census();   // (off: silent)
}

#ifdef VSL_CHAIN
struct PackStat { unsigned vs = 0, done = 0, none = 0, exact = 0, shape = 0, bad = 0, same = 0, notsame = 0, run_eq = 0, run_diff = 0, run_bad = 0, fs_pairs = 0, fs_done = 0,
                  fs_none = 0, fs_unknown = 0, fs_same = 0, fs_diff = 0; uint64_t ob = 0, oa = 0, lb = 0, la = 0, tot = 0, pos = 0; };
static void pack(const char *dir, const char *tag) {
    etr_vkn_spv_test_cfg(128, 0x7f, 0xff, 0, 1, 0, "", 1, 1);   // Turnip a7xx: 128-lane subgroups, every stage / operation, the tidy-ups on
    DIR *d = opendir(dir); if (!d) { printf("pack %s: %s not found, skipped\n", tag, dir); return; }
    std::vector<std::string> fs; struct dirent *e;
    while ((e = readdir(d))) { const std::string f = e->d_name; if (f.size() > 4 && f.substr(f.size() - 4) == ".xgs") fs.push_back(f); }
    closedir(d); std::sort(fs.begin(), fs.end());
    // program pairs: (program, variation) -> vs / ps keys
    std::map<std::string, std::pair<std::string, std::string>> prog; std::map<std::string, std::string> name_of;
    if (const char *nm = getenv("VSL_NAMES")) if (FILE *q = fopen(nm, "r")) {
        char line[4096];
        while (fgets(line, sizeof line, q)) {
            char *col[6] = {0}; int nc = 0; char *p = line;
            while (nc < 6 && p) { col[nc++] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
            if (nc < 4 || strlen(col[0]) != 16) continue;
            const std::string id = std::string(col[2]) + "#" + col[3];
            if (!strcmp(col[1], "vs")) prog[id].first = col[0]; else if (!strcmp(col[1], "ps")) prog[id].second = col[0];
            name_of[col[0]] = col[2];
        }
        fclose(q);
    }
    std::set<std::string> keys; if (const char *k = getenv("VSL_KEYS")) { std::string s = k; size_t a = 0; while (a < s.size()) { size_t b = s.find(',', a); if (b == std::string::npos) b = s.size(); keys.insert(s.substr(a, b - a)); a = b + 1; } }
    const int nval = getenv("VSL_VAL") ? atoi(getenv("VSL_VAL")) : 300;
    const int samples = getenv("VSL_SAMPLES") ? atoi(getenv("VSL_SAMPLES")) : 4;
    FILE *tsv = getenv("VSL_TSV") ? fopen((std::string(getenv("VSL_TSV")) + "_" + tag + ".tsv").c_str(), "w") : nullptr;
    if (tsv) fprintf(tsv, "key\tprogram\trc\touts_before\touts_after\tlocs_before\tlocs_after\tops\tlive_before\tlive_after\tpos_ops\texact\tinterp\n");
    std::unordered_map<std::string, std::vector<uint32_t>> chained;   // key -> the chained words (vertex and fragment)
    auto chain_of = [&](const std::string &key) -> const std::vector<uint32_t> * {
        auto it = chained.find(key); if (it != chained.end()) return &it->second;
        int st = -1; const std::vector<uint32_t> w = read_spv(std::string(dir) + "/" + key + ".xgs", &st);
        if (w.size() < 5 || (st != 0 && st != 4)) return nullptr;
        uint32_t a = 0, *o = nullptr;
        const size_t k = etr_vkn_spv_graphics_key(w.data(), w.size(), (uint32_t)st, strtoull(key.c_str(), nullptr, 16), (uint32_t)w.size() * 4, &a, &o);
        std::vector<uint32_t> &dst = chained[key];
        if (k && o) dst.assign(o, o + k); else dst = w;
        free(o);
        return &dst;
    };
    PackStat S;
    for (const std::string &f : fs) {
        int st = -1; { const std::vector<uint32_t> w0 = read_spv(std::string(dir) + "/" + f, &st); if (st != 0 || w0.size() < 5) continue; }
        const std::string key = f.substr(0, 16);
        const std::vector<uint32_t> *cw = chain_of(key); if (!cw) continue;
        S.vs++;
        uint32_t *o = nullptr; size_t on = 0; etr_vkn_vslite_res r;
        const int rc = etr_vkn_vslite_rewrite(cw->data(), cw->size(), 0, &o, &on, &r);
        const char *iv = "-";
        switch (rc) { case ETR_VSL_DONE: S.done++; break; case ETR_VSL_NONE: S.none++; break; case ETR_VSL_E_EXACT: S.exact++; break; case ETR_VSL_E_SHAPE: S.shape++; break; default: S.bad++; break; }
        if (rc == ETR_VSL_DONE) {
            S.ob += r.outs_before; S.oa += r.outs_after; S.lb += r.live_before; S.la += r.live_after; S.tot += r.ops_total; S.pos += r.pos_ops;
            if (etr_vkn_vslite_same_position(cw->data(), cw->size(), o, on) == 1) S.same++; else { S.notsame++; printf("pack %s: %s position slices differ\n", tag, key.c_str()); }
            const Cmp c = compare(cw->data(), cw->size(), o, on, samples);
            S.run_eq += c.equal; S.run_diff += c.differ; S.run_bad += c.bad;
            iv = c.differ ? "DIFFER" : c.equal ? "equal" : "not runnable";
            if (c.differ) printf("FAIL pack %s: %s the interpreter finds a kept output different (%d of %d runs)\n", tag, key.c_str(), c.differ, c.runs);
            if (!g_out.empty() && g_nval < nval) { write_spv(g_out + "/" + tag + "_" + key + ".spv", o, on); g_nval++; }
            if (!g_out.empty() && keys.count(key)) { write_spv(g_out + "/" + key + ".full.spv", cw->data(), cw->size()); write_spv(g_out + "/" + key + ".lite.spv", o, on); }
        }
        if (tsv) { auto nm = name_of.find(key); fprintf(tsv, "%s\t%s\t%d\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%s\n", key.c_str(), nm == name_of.end() ? "?" : nm->second.c_str(), rc,
                                                       r.outs_before, r.outs_after, r.locs_before, r.locs_after, r.ops_total, r.live_before, r.live_after, r.pos_ops, r.exact, iv); }
        free(o);
    }
    // (б) with the program's fragment stage: keep = its inputs
    for (const auto &pp : prog) {
        const std::string &vk = pp.second.first, &fk = pp.second.second;
        if (vk.empty() || fk.empty()) continue;
        const std::vector<uint32_t> *vw = chain_of(vk), *fw = chain_of(fk);
        if (!vw || !fw) continue;
        S.fs_pairs++;
        uint64_t keep = 0;
        if (etr_vkn_vslite_fs_inputs(fw->data(), fw->size(), &keep)) { S.fs_unknown++; continue; }
        uint32_t *o = nullptr; size_t on = 0; etr_vkn_vslite_res r;
        const int rc = etr_vkn_vslite_rewrite(vw->data(), vw->size(), keep, &o, &on, &r);
        if (rc == ETR_VSL_DONE) {
            S.fs_done++;
            const Cmp c = compare(vw->data(), vw->size(), o, on, 2);
            if (c.differ) { S.fs_diff++; printf("FAIL pack %s: %s with fragment %s: a kept output differs\n", tag, vk.c_str(), fk.c_str()); } else S.fs_same++;
        } else if (rc == ETR_VSL_NONE) S.fs_none++;
        free(o);
    }
    if (tsv) fclose(tsv);
    printf("pack %s: vertex bundles %u: lightened as a pre-pass program %u, nothing to drop %u, refused: position not exact %u, shape %u, malformed / not a VS %u; "
           "outputs %llu -> %llu; live SPIR-V ops %llu -> %llu of %llu (position slices %llu); position slices equal %u / %u; interpreter runs equal %u, DIFFER %u, not runnable %u\n",
           tag, S.vs, S.done, S.none, S.exact, S.shape, S.bad, (unsigned long long)S.ob, (unsigned long long)S.oa, (unsigned long long)S.lb, (unsigned long long)S.la,
           (unsigned long long)S.tot, (unsigned long long)S.pos, S.same, S.done, S.run_eq, S.run_diff, S.run_bad);
    printf("pack %s with the program's fragment stage: pairs %u, lightened %u (interpreter equal %u, DIFFER %u), nothing to drop %u, fragment inputs unknown %u\n",
           tag, S.fs_pairs, S.fs_done, S.fs_same, S.fs_diff, S.fs_none, S.fs_unknown);
    CHECK(S.vs > 0); CHECK(S.done > 0); CHECK_EQ(S.notsame, 0); CHECK_EQ(S.run_diff, 0); CHECK_EQ(S.fs_diff, 0); CHECK_EQ(S.bad, 0);
}
#endif

int main() {
    if (getenv("VSL_OUT")) g_out = getenv("VSL_OUT");
    const char *fx = getenv("VSL_FX");
    if (fx && *fx) fixtures(fx); else printf("fixtures: VSL_FX not set, skipped\n");
    census();
#ifdef VSL_CHAIN
    if (const char *p = getenv("VSL_PACK")) if (*p) pack(p, "live65k");
    if (const char *p = getenv("VSL_PACK2")) if (*p) pack(p, "precise");
#endif
    printf("etr_vkn_vslite_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
