// [ETERNAL route B, 5.3а 30.11] Host test of hle_etr_vkn_onchip_spv.c (the input-attachment variant of a full-screen fragment module: texelFetch
// of the fragment's own pixel -> subpassLoad; the building block of the G-buffer -> light subpass merge, docs/STAGE5_3A_HANDOFF.md).
//   fixtures (tests/onchip/*.frag, gen.sh): own   - the light's G-buffer reads in the translator's form: rewritten (2 fetches), the depth's UV
//                                                   sample left as it is;
//                                          near  - one fetch at the neighbour texel: refused (coordinate);
//                                          use   - a target also sampled with texture(): refused (another use);
//                                          cbuf  - a coordinate offset by a constant buffer value: refused (coordinate);
//   the interpreter (spv_interp.inc) runs the original and the variant on 64 generated inputs: the texels are a function of (binding, x, y)
//   - a fetch reads them at its coordinate, a subpass read at the fragment's pixel (as the input attachment of a subpass holds them); the
//   support block's render scales are 1.0 (route B's support_of); every other word generated alike. Both colour outputs must be equal bit
//   for bit;
//   live: ETR_ONCHIP_LIVE=<the light 4d47d50a08522a1c as route B builds it> (work/shader-study/tmp/chained/4d47d50a08522a1c.spv): the four
//   G-buffer bindings 46 52 58 64 (#21f #270 #12b #da) rewritten, the same interpreter check; the rewritten modules go to ONCHIP_OUT (the
//   shell runs spirv-val over them).
// Ends with "etr_vkn_onchip_spv_test: N checks passed". Build + run: dm/host/tests/etr_vkn_onchip_spv_test.sh.
#include "../hle_etr_vkn_onchip_spv.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#include "onchip/fixtures.inc"
#include "spv_interp.inc"

// ---- the models: bindings of the variables of the module being run, the support block
static std::unordered_map<uint32_t, uint32_t> g_bind;   // variable -> binding (set 0)
static uint32_t g_support = 4;
static void bindings_of(const uint32_t *w, size_t n) {
    g_bind.clear();
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; if (!c) break; if (o == 71 && c >= 4 && w[i + 2] == 33) g_bind[w[i + 1]] = w[i + 3]; i += c; }
}
static bool img_model(const interp::Run &R, uint32_t var, uint32_t op, const interp::V &co, uint32_t k, bool fl, uint32_t *out) {
    auto it = g_bind.find(var); if (it == g_bind.end()) return false;
    const uint32_t b = it->second; int32_t x, y;
    const interp::Ty &t = R.m.ty[R.m.var_ty[var]];
    if (op == 98 && t.k == interp::T_IMG && t.dim == 6) { x = (int32_t)std::trunc(R.frag(0)); y = (int32_t)std::trunc(R.frag(1)); }   // a subpass read: the fragment's pixel
    else if (op == 95) { x = (int32_t)co.w[0]; y = (int32_t)co.w[1]; }                                                                   // a fetch: its coordinate
    else return false;                                                                                                                   // (samples: the generated values)
    const uint32_t h = interp::hsh(b * 7919u + k, (uint32_t)x * 4096u + (uint32_t)y, R.inp.seed);
    *out = fl ? interp::Run::U(interp::unit(h) * 4.0f - 1.0f) : (h & 255);
    return true;
}
static bool word_model(const interp::Mod &m, uint32_t var, uint32_t off, uint32_t *out) {
    auto it = g_bind.find(var); if (it == g_bind.end() || it->second != g_support) return false;
    const interp::Ty &t = m.ty[m.var_ty[var]];
    if (t.k != interp::T_STRUCT || t.moff.size() < 6) return false;
    const uint32_t a = t.moff[5], e = t.moff.size() > 6 ? t.moff[6] : t.size;
    if (off < a || off >= e) return false;
    const float one = 1.0f; memcpy(out, &one, 4); return true;   // the render scales: 1.0 everywhere (route B)
}
// the outputs of a module on the generated inputs of seed s (both outputs, every component)
static int g_regime = 1;
static bool outputs(const std::vector<uint32_t> &w, uint32_t seed, std::vector<uint32_t> &o, const char **why) {
    interp::Mod m; if (!interp::load(m, w.data(), w.size())) { *why = "load"; return false; }
    bindings_of(w.data(), w.size());
    interp::Inputs in; in.seed = seed; in.regime = g_regime;
    const interp::Outcome r = interp::run(m, in, false);
    if (!r.ok) { *why = r.why; return false; }
    o.clear();
    for (auto &p : r.outs) for (float f : p.second) { uint32_t b; memcpy(&b, &f, 4); o.push_back(b); }
    return true;
}
static int g_eq_runs;
static void equivalent(const char *name, const std::vector<uint32_t> &a, const std::vector<uint32_t> &b, int seeds) {
    interp::g_img_hook = img_model; interp::g_word_hook = word_model;
    int diff = 0, bad = 0; const char *why = "";
    for (int s = 1; s <= seeds; s++) {
        std::vector<uint32_t> oa, ob;
        if (!outputs(a, (uint32_t)s, oa, &why) || !outputs(b, (uint32_t)s, ob, &why)) { bad++; continue; }
        if (oa != ob || oa.empty()) diff++;
        g_eq_runs++;
    }
    interp::g_img_hook = nullptr; interp::g_word_hook = nullptr;
    printf("%-6s interpreter: %d inputs, outputs differ %d, not runnable %d%s%s\n", name, seeds, diff, bad, bad ? " - " : "", bad ? why : "");
    CHECK_EQ(diff, 0); CHECK_EQ(bad, 0);
}
// the instructions of an opcode in a module
static int count_op(const std::vector<uint32_t> &w, uint32_t op) { int k = 0; for (size_t i = 5; i < w.size();) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == op) k++; i += c; } return k; }
static std::string g_out_dir;
static void save(const char *name, const std::vector<uint32_t> &w) {
    if (g_out_dir.empty()) return;
    const std::string p = g_out_dir + "/" + name + ".spv"; FILE *f = fopen(p.c_str(), "wb"); if (!f) return;
    fwrite(w.data(), 4, w.size(), f); fclose(f);
}
static std::vector<uint32_t> rewrite(const uint32_t *w, size_t n, const etr_onchip_in *in, uint32_t nin, int *why, uint32_t *fetches) {
    uint32_t *o = nullptr; const size_t k = etr_vkn_onchip_spv(w, n, in, nin, g_support, &o, why, fetches);
    std::vector<uint32_t> r; if (o) { r.assign(o, o + k); free(o); }
    return r;
}
template <size_t N> static std::vector<uint32_t> vec(const uint32_t (&a)[N]) { return std::vector<uint32_t>(a, a + N); }
int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (const char *e = getenv("ONCHIP_OUT")) g_out_dir = e;
    const etr_onchip_in two[2] = {{46, 0}, {52, 1}};
    {   // own: both fetches rewritten, the module equivalent
        int why = -1; uint32_t fx[2] = {9, 9};
        const std::vector<uint32_t> a = vec(k_oc_own), b = rewrite(a.data(), a.size(), two, 2, &why, fx);
        printf("own    rewrite: %s, fetches %u %u, words %zu -> %zu\n", etr_vkn_onchip_spv_why(why), fx[0], fx[1], a.size(), b.size());
        CHECK_EQ(why, ETR_OCS_OK); CHECK(!b.empty()); CHECK_EQ(fx[0], 1); CHECK_EQ(fx[1], 1);
        CHECK_EQ(count_op(a, 95), 2); CHECK_EQ(count_op(b, 95), 0); CHECK_EQ(count_op(b, 98), 2);   // fetches -> reads
        CHECK_EQ(count_op(b, 88), count_op(a, 88));                                                  // the depth's UV sample stays
        CHECK(b.size() > 3 && b[3] > a[3]);                                                          // (new ids)
        save("own", b);
        equivalent("own", a, b, 64);
        // a sanity check of the check: a variant whose reads come from swapped attachments differs
        const etr_onchip_in sw[2] = {{46, 1}, {52, 0}};
        std::vector<uint32_t> c = rewrite(a.data(), a.size(), sw, 2, &why, fx); CHECK_EQ(why, ETR_OCS_OK);
        for (size_t i = 5; i < c.size();) { const uint32_t n = c[i] >> 16; if (!n) break; if ((c[i] & 0xffff) == 71 && n == 4 && c[i + 2] == 33) c[i + 3] = c[i + 3] == 46 ? 52 : c[i + 3] == 52 ? 46 : c[i + 3]; i += n; }
        interp::g_img_hook = img_model; interp::g_word_hook = word_model;
        int d = 0; for (int s = 1; s <= 16; s++) { std::vector<uint32_t> oa, oc; const char *wy; if (outputs(a, (uint32_t)s, oa, &wy) && outputs(c, (uint32_t)s, oc, &wy) && oa != oc) d++; }
        interp::g_img_hook = nullptr; interp::g_word_hook = nullptr;
        printf("own    negative control (bindings swapped): outputs differ in %d of 16\n", d);
        CHECK(d >= 15);
    }
    struct { const char *name; const uint32_t *w; size_t n; int want; } neg[] = {
        {"near", k_oc_near, sizeof k_oc_near / 4, ETR_OCS_COORD}, {"use", k_oc_use, sizeof k_oc_use / 4, ETR_OCS_USE}, {"cbuf", k_oc_cbuf, sizeof k_oc_cbuf / 4, ETR_OCS_COORD}};
    for (auto &q : neg) {
        int why = -1; uint32_t fx[2] = {9, 9};
        const std::vector<uint32_t> b = rewrite(q.w, q.n, two, 2, &why, fx);
        printf("%-6s rewrite: refused - %s\n", q.name, etr_vkn_onchip_spv_why(why));
        CHECK_EQ(why, q.want); CHECK(b.empty()); CHECK_EQ(fx[0] + fx[1], 0);
    }
    {   // the edges: no such binding, bad words, a binding of another kind (the uniform block), the support binding unknown (no proof)
        int why = -1; const etr_onchip_in nb[1] = {{77, 0}}, ub[1] = {{118, 0}};
        const std::vector<uint32_t> a = vec(k_oc_own);
        CHECK(rewrite(a.data(), a.size(), nb, 1, &why, nullptr).empty()); CHECK_EQ(why, ETR_OCS_NOVAR);
        CHECK(rewrite(a.data(), a.size(), ub, 1, &why, nullptr).empty()); CHECK_EQ(why, ETR_OCS_NOVAR);
        const uint32_t junk[6] = {0x12345678, 0, 0, 10, 0, 0};
        CHECK(rewrite(junk, 6, two, 2, &why, nullptr).empty()); CHECK_EQ(why, ETR_OCS_BADSPV);
        g_support = 9; CHECK(rewrite(a.data(), a.size(), two, 2, &why, nullptr).empty()); CHECK_EQ(why, ETR_OCS_COORD); g_support = 4;
        const etr_onchip_in dep[1] = {{40, 0}};   // the depth: sampled at a UV, not fetched
        CHECK(rewrite(a.data(), a.size(), dep, 1, &why, nullptr).empty()); CHECK_EQ(why, ETR_OCS_USE);
    }
    if (const char *lp = getenv("ETR_ONCHIP_LIVE")) {   // the live light module
        FILE *f = fopen(lp, "rb"); std::vector<uint32_t> a;
        if (f) { fseek(f, 0, SEEK_END); const long sz = ftell(f); fseek(f, 0, SEEK_SET); a.resize((size_t)sz / 4); if (fread(a.data(), 4, a.size(), f) != a.size()) a.clear(); fclose(f); }
        CHECK(!a.empty());
        const etr_onchip_in four[4] = {{46, 0}, {52, 1}, {58, 2}, {64, 3}};
        int why = -1; uint32_t fx[4] = {9, 9, 9, 9};
        const std::vector<uint32_t> b = rewrite(a.data(), a.size(), four, 4, &why, fx);
        if (why) printf("live   refused at word %zu (opcode %u)\n", etr_vkn_onchip_spv_at, etr_vkn_onchip_spv_at < a.size() ? a[etr_vkn_onchip_spv_at] & 0xffff : 0);
        printf("live   rewrite (%s): %s, fetches %u %u %u %u, words %zu -> %zu, texelFetch %d -> %d, subpass reads %d\n", lp, etr_vkn_onchip_spv_why(why), fx[0], fx[1], fx[2], fx[3],
               a.size(), b.size(), count_op(a, 95), count_op(b, 95), count_op(b, 98));
        CHECK_EQ(why, ETR_OCS_OK); CHECK_EQ(fx[0] + fx[1] + fx[2] + fx[3], 4); CHECK_EQ(count_op(b, 98), 4);
        save("live_4d47d50a08522a1c", b);
        equivalent("live", a, b, 64);
        // the variant against the original on more inputs (three ranges), and the negative control: the variant with two inputs swapped
        // (46 <-> 52: the normal read from the albedo's attachment) - the runs where that changes the outputs are the ones where the
        // rewritten reads matter (many inputs leave the light early: the generated depth / masks); the original and the variant must agree
        // on every run, the control must differ on enough of them
        std::vector<uint32_t> c = b;
        for (size_t i = 5; i < c.size();) { const uint32_t nw = c[i] >> 16; if (!nw) break; if ((c[i] & 0xffff) == 71 && nw == 4 && c[i + 2] == 33) c[i + 3] = c[i + 3] == 46 ? 52 : c[i + 3] == 52 ? 46 : c[i + 3]; i += nw; }
        interp::g_img_hook = img_model; interp::g_word_hook = word_model;
        int sens = 0, ne = 0, runs = 0;
        for (int rg = 0; rg <= 2; rg++) for (int s = 1; s <= 256; s++) {
            g_regime = rg; std::vector<uint32_t> oa, ob, oc; const char *wy;
            if (!outputs(a, (uint32_t)s, oa, &wy) || !outputs(b, (uint32_t)s, ob, &wy) || !outputs(c, (uint32_t)s, oc, &wy)) continue;
            runs++; if (oa != ob) ne++; if (oa != oc) sens++;
        }
        g_regime = 1; interp::g_img_hook = nullptr; interp::g_word_hook = nullptr;
        printf("live   %d runs (3 ranges x 256): original != variant %d; the control (46 / 52 swapped) differs in %d - the runs where the reads matter\n", runs, ne, sens);
        CHECK_EQ(runs, 3 * 256); CHECK_EQ(ne, 0); CHECK(sens >= 16);
    } else printf("live   (ETR_ONCHIP_LIVE not set: the live light module skipped)\n");
    if (g_fails) { printf("etr_vkn_onchip_spv_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_onchip_spv_test: %d checks passed\n", g_checks);
    return 0;
}
