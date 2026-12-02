// [ETERNAL route B, roadmap 7.1 / 7.2 3.12] Host test of the SPIR-V side of DM_VK_NATIVE_GATHEREXT (hle_etr_vkn_gext_spv.c):
//   ours     our TAA module (hle_etr_vkn_taalite_spv.inc: textureGatherOffsets of the four corner depths) lowered: no ImageGatherExtended,
//            no ConstOffsets / Offset left, one gather became four; the SPIR-V interpreter (spv_interp.inc) runs both on the same model of
//            the textures (a texel = a function of the image, its integer position and channel; a gather = the four texels of its
//            footprint at P [+ ConstOffset], ConstOffsets = texel i0j0 of each offset's footprint - the GLSL / SPIR-V definitions) -
//            every output must be the same bits
//   refuse   a non-constant Offset, ConstOffsets naming something that is not four constant ivec2: refused, nothing returned
//   pack     (GX_PACK=<dir of .xgs>) every bundle: the capability gone, nothing that needs it left, the words otherwise the same
//            (a plain module is two words shorter); the fragment modules with ConstOffsets gathers run in the interpreter both ways
//            (GX_SEEDS scenes), the same bits; GX_OUT=<dir>: the lowered gather modules + a sample of plain ones for spirv-val
// Ends with "etr_vkn_gext_test: N checks, 0 failed" (exit 0). Build + run: etr_vkn_gext_test.sh.
#include "../hle_etr_vkn_gext_spv.h"
#include "../hle_etr_vkn_taalite_spv.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#include <dirent.h>

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#include "spv_interp.inc"

// ---------------------------------------------------------------- the texture model
enum { TW = 61, TH = 37 };   // (odd sizes: the edge clamp is exercised)
static uint32_t g_seed = 1;
static float texel(uint32_t var, int x, int y, int c) {
    x = std::min(std::max(x, 0), TW - 1); y = std::min(std::max(y, 0), TH - 1);   // clamp to edge
    const uint32_t h = interp::hsh(var * 2654435761u ^ g_seed, (uint32_t)(x * 977 + y * 131), (uint32_t)c);
    return interp::unit(h);
}
static void ivec2_of(const interp::Mod &m, uint32_t id, int *x, int *y) { *x = (int32_t)m.cval[id].w[0]; *y = (int32_t)m.cval[id].w[1]; }
static bool img_model(const interp::Run &R, uint32_t var, uint32_t op, const interp::V &co, uint32_t k, bool fl, uint32_t *out) {
    if (op != 96 || !fl) return false;   // (every other image instruction: the interpreter's own generated texel - unchanged on both sides)
    const uint32_t *x = interp::g_img_x; const uint32_t c = interp::g_img_c;
    float u, v; memcpy(&u, &co.w[0], 4); memcpy(&v, &co.w[1], 4);
    if (!std::isfinite(u) || !std::isfinite(v)) { u = 0; v = 0; }
    const int comp = (int)R.m.cval[x[5]].w[0]; const uint32_t mask = c > 6 ? x[6] : 0;
    const int i0 = (int)std::floor(u * (float)TW - 0.5f), j0 = (int)std::floor(v * (float)TH - 0.5f);
    uint32_t at = 7; if (mask & 1) at++; if (mask & 2) at++; if (mask & 4) at += 2;
    int ox = 0, oy = 0;
    if (mask & 0x20) {   // ConstOffsets: component k = texel i0j0 of the footprint at P + offset k
        if (mask & 8) at++; if (mask & 0x10) at++;
        const int d = R.m.def[x[at]]; if (d < 0) return false;
        const uint32_t *ci = R.m.in((size_t)d); ivec2_of(R.m, ci[3 + k], &ox, &oy);
        *out = interp::Run::U(texel(var, i0 + ox, j0 + oy, comp)); return true;
    }
    if (mask & 8) ivec2_of(R.m, x[at], &ox, &oy);
    static const int fx[4] = {0, 1, 1, 0}, fy[4] = {1, 1, 0, 0};   // x = i0j1, y = i1j1, z = i1j0, w = i0j0
    *out = interp::Run::U(texel(var, i0 + ox + fx[k], j0 + oy + fy[k], comp));
    return true;
}
static bool outputs(const std::vector<uint32_t> &w, uint32_t seed, std::vector<uint32_t> &o, const char **why) {
    interp::Mod m; if (!interp::load(m, w.data(), w.size())) { *why = "load"; return false; }
    interp::Inputs in; in.seed = seed; in.regime = 0;
    g_seed = seed;
    const interp::Outcome r = interp::run(m, in, false);
    if (!r.ok) { *why = r.why; return false; }
    o.clear(); for (auto &p : r.outs) for (float f : p.second) o.push_back(interp::Run::U(f));
    return true;
}
// both ways over `seeds` scenes: 1 = the same bits everywhere, 0 = a difference, -1 = not runnable
static int same_outputs(const std::vector<uint32_t> &a, const std::vector<uint32_t> &b, int seeds, int *runs) {
    interp::g_img_hook = img_model; int res = 1; *runs = 0;
    for (int s = 1; s <= seeds && res == 1; s++) {
        std::vector<uint32_t> oa, ob; const char *why = "";
        if (!outputs(a, (uint32_t)s, oa, &why) || !outputs(b, (uint32_t)s, ob, &why)) { res = -1; printf("interp: not runnable (%s)\n", why); break; }
        (*runs)++;
        if (oa != ob || oa.empty()) { res = 0; printf("interp: seed %d differs (%zu / %zu outputs)\n", s, oa.size(), ob.size()); }
    }
    interp::g_img_hook = nullptr;
    return res;
}

// ---------------------------------------------------------------- helpers
static bool has_cap(const std::vector<uint32_t> &w, uint32_t cap) {
    for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16, op = w[i] & 0xffff; if (!c) break; if (op == 17 && w[i + 1] == cap) return true; i += c; }
    return false;
}
static int count_op(const std::vector<uint32_t> &w, uint32_t opc) {
    int n = 0; for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16, op = w[i] & 0xffff; if (!c) break; if (op == opc) n++; i += c; }
    return n;
}
static std::vector<uint32_t> lower(const std::vector<uint32_t> &w, etr_vkn_gext_stats *st) {
    uint32_t *o = nullptr; const size_t k = etr_vkn_gext_lower(w.data(), w.size(), &o, st);
    std::vector<uint32_t> r; if (k && o) r.assign(o, o + k); free(o); return r;
}
static void dump(const char *dir, const char *name, const std::vector<uint32_t> &w) {
    if (!dir || !*dir) return;
    std::string p = std::string(dir) + "/" + name + ".spv"; FILE *f = fopen(p.c_str(), "wb"); if (!f) return;
    fwrite(w.data(), 4, w.size(), f); fclose(f);
}

static void test_ours(int seeds, const char *out) {
    size_t n = 0; const uint32_t *p = etr_vkn_taalite_words(ETR_TL_TAA, &n); CHECK(p != nullptr);
    std::vector<uint32_t> w(p, p + n);
    CHECK(has_cap(w, 25)); CHECK_EQ(etr_vkn_gext_needs(w.data(), w.size()), 1); CHECK_EQ(count_op(w, 96), 1);
    etr_vkn_gext_stats st; const std::vector<uint32_t> l = lower(w, &st);
    CHECK_EQ(st.why, 0); CHECK_EQ(st.cap, 1); CHECK_EQ(st.gathers, 1); CHECK(!l.empty());
    CHECK(!has_cap(l, 25)); CHECK_EQ(etr_vkn_gext_needs(l.data(), l.size()), 0); CHECK_EQ(count_op(l, 96), 4);
    CHECK_EQ(l[3], w[3] + 8);   // the id bound: four gathers + four extracts
    CHECK_EQ(etr_vkn_gext_lower(l.data(), l.size(), nullptr, nullptr), 0);   // (no out)
    { uint32_t *o2 = nullptr; etr_vkn_gext_stats s2; CHECK_EQ(etr_vkn_gext_lower(l.data(), l.size(), &o2, &s2), 0); CHECK(o2 == nullptr); CHECK_EQ(s2.why, 0); CHECK_EQ(s2.cap, 0); }   // idempotent: nothing more
    int runs = 0; CHECK_EQ(same_outputs(w, l, seeds, &runs), 1);
    printf("ours: TAA %zu -> %zu words, gathers %u, interpreter %d scenes the same bits\n", w.size(), l.size(), st.gathers, runs);
    dump(out, "ours_taa_lowered", l);
    // refused: a fetch's ConstOffset turned into a (non-constant) Offset; ConstOffsets naming a type
    std::vector<uint32_t> a = w; bool done = false;
    for (size_t i = 5; i < a.size() && !done;) { const uint32_t c = a[i] >> 16, op = a[i] & 0xffff; if (op == 95 && c > 5 && (a[i + 5] & 8)) { a[i + 5] = (a[i + 5] & ~8u) | 0x10u; done = true; } i += c; }
    CHECK(done); { etr_vkn_gext_stats s; CHECK(lower(a, &s).empty()); CHECK_EQ(s.why, ETR_GEXT_W_OFFSET); CHECK_EQ(s.why_op, 95); }
    std::vector<uint32_t> b = w; done = false;
    for (size_t i = 5; i < b.size() && !done;) { const uint32_t c = b[i] >> 16, op = b[i] & 0xffff; if (op == 96 && c > 7 && (b[i + 6] & 0x20)) { b[i + 7] = b[i + 1]; done = true; } i += c; }
    CHECK(done); { etr_vkn_gext_stats s; CHECK(lower(b, &s).empty()); CHECK_EQ(s.why, ETR_GEXT_W_CONST); }
    { const uint32_t bad[5] = {0x07230203u, 0x10000, 0, 10, 0}; uint32_t *o = nullptr; etr_vkn_gext_stats s; CHECK_EQ(etr_vkn_gext_lower(bad, 5, &o, &s), 0); CHECK_EQ(s.why, 0); }
    { const uint32_t junk[6] = {0x07230203u, 0x10000, 0, 10, 0, 0}; uint32_t *o = nullptr; etr_vkn_gext_stats s; CHECK_EQ(etr_vkn_gext_lower(junk, 6, &o, &s), 0); CHECK_EQ(s.why, ETR_GEXT_W_SPV); }
}

static void test_pack(const char *dir, int seeds, const char *out) {
    DIR *d = opendir(dir); if (!d) { printf("pack: %s not found, skipped\n", dir); return; }
    std::vector<std::string> names; for (dirent *e; (e = readdir(d));) { const size_t n = strlen(e->d_name); if (n == 20 && !strcmp(e->d_name + 16, ".xgs")) names.push_back(e->d_name); }
    closedir(d); std::sort(names.begin(), names.end());
    int mods = 0, capped = 0, lowered = 0, plain_ok = 0, gath_mods = 0, gathers = 0, interp_same = 0, interp_runs = 0, refused = 0, dumped = 0;
    for (const std::string &nm : names) {
        FILE *f = fopen((std::string(dir) + "/" + nm).c_str(), "rb"); if (!f) continue;
        std::vector<uint8_t> b; { uint8_t buf[65536]; size_t r; while ((r = fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + r); } fclose(f);
        if (b.size() < 32) continue;
        uint32_t h[8]; memcpy(h, b.data(), 32);
        const uint32_t stage = h[2], sb = h[6]; if (sb > b.size() || sb % 4) continue;
        std::vector<uint32_t> w(sb / 4); memcpy(w.data(), b.data() + b.size() - sb, sb);
        if (w.empty() || w[0] != 0x07230203u) continue;
        mods++;
        const bool cap = has_cap(w, 25); capped += cap;
        etr_vkn_gext_stats st; const std::vector<uint32_t> l = lower(w, &st);
        if (st.why) { refused++; printf("pack: %s refused: %s (op %u)\n", nm.c_str(), etr_vkn_gext_why(st.why), st.why_op); continue; }
        if (!cap) { CHECK(l.empty()); continue; }
        CHECK(!l.empty()); if (l.empty()) continue;
        lowered++;
        CHECK(!has_cap(l, 25)); CHECK_EQ(etr_vkn_gext_needs(l.data(), l.size()), 0);
        if (!st.gathers) {   // the words otherwise the same: only the two words of the capability gone
            bool same = l.size() + 2 == w.size();
            if (same) { size_t at = 0; for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16; if ((w[i] & 0xffff) == 17 && w[i + 1] == 25) { at = i; break; } i += c; }
                        same = at && std::equal(w.begin(), w.begin() + (long)at, l.begin()) && std::equal(w.begin() + (long)at + 2, w.end(), l.begin() + (long)at); }
            CHECK(same); plain_ok += same;
            if (dumped < 24 && (mods % 150) == 1) { dump(out, (nm.substr(0, 16) + "_plain").c_str(), l); dumped++; }
            continue;
        }
        gath_mods++; gathers += (int)st.gathers;
        CHECK_EQ(count_op(l, 96), count_op(w, 96) + 3 * (int)st.gathers);
        dump(out, (nm.substr(0, 16) + "_gather").c_str(), l);
        if (stage == 4) {
            int runs = 0; const int r = same_outputs(w, l, seeds, &runs);
            CHECK_EQ(r, 1); interp_same += r == 1; interp_runs += runs;
            printf("pack: %s (fragment) %u gather(s) lowered: interpreter %d scenes %s\n", nm.substr(0, 16).c_str(), st.gathers, runs, r == 1 ? "the same bits" : "DIFFER");
        } else printf("pack: %s (stage %u) %u gather(s) lowered (spirv-val only)\n", nm.substr(0, 16).c_str(), stage, st.gathers);
    }
    printf("pack %s: modules %d, with the capability %d, lowered %d (plain: the same words but the capability %d; with ConstOffsets gathers %d, gathers %d; "
           "fragment ones the same in the interpreter %d, %d scenes), refused %d\n", dir, mods, capped, lowered, plain_ok, gath_mods, gathers, interp_same, interp_runs, refused);
    CHECK_EQ(refused, 0); CHECK(mods > 0);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const int seeds = getenv("GX_SEEDS") ? atoi(getenv("GX_SEEDS")) : 64;
    const char *out = getenv("GX_OUT");
    test_ours(seeds, out);
    if (getenv("GX_PACK") && *getenv("GX_PACK")) test_pack(getenv("GX_PACK"), seeds / 2 > 0 ? seeds / 2 : 1, out);
    printf("etr_vkn_gext_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
