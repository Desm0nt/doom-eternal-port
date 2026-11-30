// [ETERNAL route B, step 4.8, 29.11] Host test of hle_etr_vkn_mp_spv.cpp (RelaxedPrecision on the colour-only math of fragment modules).
//   fixtures (tests/mp/*.frag / *.vert, gen.sh): what is NOT marked - the vertex stage, FragDepth writers, the UV / alpha-test / address /
//            bit-packing cones, unbounded HDR math in the proven mode - and what is (the bounded colour chain); the decoration count equals
//            the census; the interface (entry, variables, other decorations) unchanged;
//   interp   a SPIR-V interpreter of the translator's fragment modules (scalar / vector values, register variables, constant buffers,
//            varyings, images as generated values, loops, calls, kill): every module runs fp32 and with fp16 emulated on its marked results
//            (operands and result rounded to nearest even, flushed below 2^-14 - Turnip a7xx: RTE, FTZ) on the same generated inputs in
//            three ranges (LDR [0,1], signed [-1,1], HDR textures [0,64] / constants [0,16]). Checked: the trace of every precise use
//            (coordinates, comparisons, conversions, indices, branch directions, kill) is bit for bit the same (the cone property), and
//            the colour difference in 8-bit units: max(|q(clamp(a)) - q(clamp(b))|, |q(srgb(a/(1+a))) - q(srgb(b/(1+b)))|), NaN / inf
//            only on one side = 255;
//   pack     ETR_MP_PACK=<dir of .xgs> (work/shaders-live65k): the census of both modes over every fragment bundle, the rewritten modules
//            to MP_OUT (spirv-val in the shell), the interpreter over the wide marks (MP_SAMPLES runs a range, default 8): modules over
//            1/255 (or with a trace difference, or not runnable) to MP_DENY (the deny list of DM_VK_NATIVE_MEDIUMP=3, hle_etr_vkn_mp_deny.inc).
#include "../hle_etr_vkn_mp.h"
#include <dirent.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)

#include "mp/fixtures.inc"

#include "spv_interp.inc"   // [5.4б 30.11] the interpreter (fp16 emulation, namespace interp), shared with etr_vkn_vslite_test.cpp

static double srgb(double v) { v = std::min(1.0, std::max(0.0, v)); return v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055; }
static int lsb_diff(float a, float b) {
    if (std::isnan(a) && std::isnan(b)) return 0;
    if (!std::isfinite(a) || !std::isfinite(b)) return (a == b) ? 0 : 255;
    auto q = [](double v) { return (int)std::lround(255.0 * std::min(1.0, std::max(0.0, v))); };
    const int d1 = std::abs(q(a) - q(b));
    auto tm = [](double v) { return v <= 0 ? 0.0 : v / (1 + v); };
    const int d2 = std::abs(q(srgb(tm(a))) - q(srgb(tm(b))));
    return std::max(d1, d2);
}
struct Verdict { int max_lsb = 0; int runs = 0, skipped = 0, trace_diff = 0, kill_diff = 0, nonfinite = 0, nf_rg[4] = {0, 0, 0, 0}, max_rg[4] = {0, 0, 0, 0}; const char *why = ""; double max_abs = 0, sum_lsb = 0; unsigned long long n_lsb = 0;
                 double mean() const { return n_lsb ? sum_lsb / (double)n_lsb : 0.0; } };
// [owner 29.11] marks go off only where the difference may become visible: NaN / inf on one side only (HDR overflow), a different
// trace of the precise uses (an analysis fault), a module the interpreter cannot run, or a large difference: max > MP_MAX_LSB (8) or
// mean > MP_MEAN_LSB (0.5) in 8-bit units. The rest is the owner's call by frames side by side.
static int g_max_lsb = 8; static double g_mean_lsb = 0.5;
static const char *risk(const Verdict &v) {
    if (!v.runs) return "not runnable";
    if (v.trace_diff || v.kill_diff) return "trace";
    if (v.nonfinite) return "nan/inf";
    if (v.max_lsb > g_max_lsb) return "large";
    if (v.mean() > g_mean_lsb) return "mean";
    return nullptr;
}
static Verdict judge(const uint32_t *w, size_t n, int samples) {
    Verdict v; interp::Mod m;
    if (!interp::load(m, w, n)) { v.why = "load"; v.skipped = 1; return v; }
    for (int rg = 0; rg < 4; rg++) for (int s = 0; s < samples; s++) {
        interp::Inputs in; in.regime = rg; in.seed = 1 + s * 7919 + rg * 104729;
        const interp::Outcome a = interp::run(m, in, false), b = interp::run(m, in, true);
        if (!a.ok || !b.ok) { if (rg == 3) continue; v.skipped++; if (!a.ok) v.why = a.why; else v.why = b.why; continue; }
        if (rg < 3) v.runs++;
        if (a.trace != b.trace) v.trace_diff++;
        if (a.killed != b.killed) v.kill_diff++;
        if (a.killed || b.killed) continue;
        for (size_t k = 0; k < a.outs.size() && k < b.outs.size(); k++)
            for (size_t z = 0; z < a.outs[k].second.size() && z < b.outs[k].second.size(); z++) {
                const float x = a.outs[k].second[z], y = b.outs[k].second[z];
                const int dl = lsb_diff(x, y); const bool nf = std::isfinite(x) != std::isfinite(y) || std::isnan(x) != std::isnan(y);
                if (nf) v.nf_rg[rg]++;
                if (rg < 3) { v.max_lsb = std::max(v.max_lsb, dl); v.sum_lsb += dl; v.n_lsb++; if (nf) v.nonfinite++; }
                v.max_rg[rg] = std::max(v.max_rg[rg], dl);
                if (std::isfinite(x) && std::isfinite(y)) v.max_abs = std::max(v.max_abs, (double)std::fabs(x - y));
            }
    }
    return v;
}

// ------------------------------------------------------------------ helpers
static std::vector<uint32_t> rp_ids(const uint32_t *w, size_t n) {
    std::vector<uint32_t> r;
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == 71 && c >= 3 && w[i + 2] == 0) r.push_back(w[i + 1]); i += c; }
    return r;
}
static bool same_but_rp(const uint32_t *a, size_t na, const uint32_t *b, size_t nb) {   // b = a + RelaxedPrecision decorations only
    std::vector<uint32_t> x;
    for (size_t i = 0; i < 5 && i < nb; i++) x.push_back(b[i]);
    for (size_t i = 5; i < nb;) { const uint32_t c = b[i] >> 16; if (!c) return false; if (!((b[i] & 0xffff) == 71 && c == 3 && b[i + 2] == 0)) x.insert(x.end(), b + i, b + i + c); i += c; }
    return x.size() == na && !memcmp(x.data(), a, na * 4);
}
// the defining opcode of every id (ExtInst: 0x10000 | number)
static std::unordered_map<uint32_t, uint32_t> defs(const uint32_t *w, size_t n) {
    std::unordered_map<uint32_t, uint32_t> d;
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16, o = w[i] & 0xffff; if (!c) break;
        if (!interp::no_result(o) && !interp::result_only(o) && c >= 3) d[w[i + 2]] = o == 12 && c >= 5 ? 0x10000u | w[i + 4] : o;
        i += c; }
    return d;
}

static etr_vkn_mp_cfg proven_cfg() { etr_vkn_mp_cfg c; memset(&c, 0, sizeof c); c.tex = ETR_MP_TEX_HALF; c.min_island = 4; c.ftz = 1; return c; }
static etr_vkn_mp_cfg wide_cfg() { etr_vkn_mp_cfg c = proven_cfg(); c.wide = 1; return c; }

static void fixtures() {
    const etr_vkn_mp_cfg P = proven_cfg(), W = wide_cfg();
    struct F { const char *name; const uint32_t *w; size_t n; };
    const F fx[] = {{"color", k_mp_color, sizeof k_mp_color / 4}, {"hdr", k_mp_hdr, sizeof k_mp_hdr / 4}, {"addr", k_mp_addr, sizeof k_mp_addr / 4},
                    {"depth", k_mp_depth, sizeof k_mp_depth / 4}, {"bits", k_mp_bits, sizeof k_mp_bits / 4}, {"pos", k_mp_pos, sizeof k_mp_pos / 4}};
    for (const F &f : fx) {
        for (int mode = 0; mode < 2; mode++) {
            const etr_vkn_mp_cfg &c = mode ? W : P;
            etr_vkn_mp_stats st; uint32_t *o = nullptr;
            const size_t k = etr_vkn_mp_rewrite(f.w, f.n, &c, 1, &st, &o);
            std::vector<uint32_t> ids = k ? rp_ids(o, k) : std::vector<uint32_t>();
            printf("fixture %-5s %s: skip %s, fops %u precise %u unbounded %u cand %u err_cut %u island_cut %u marked %u islands %u, worst %.3g + %.3g|v|\n",
                   f.name, mode ? "wide  " : "proven", etr_vkn_mp_skip_name((int)st.skip), st.fops, st.precise, st.unbounded, st.cand, st.err_cut, st.island_cut, st.marked, st.islands, st.worst_a, st.worst_r);
            CHECK_EQ(ids.size(), st.marked);
            if (k) {
                CHECK(same_but_rp(f.w, f.n, o, k));
                uint32_t idb[4096]; const size_t nm = etr_vkn_mp_marked_ids(f.w, f.n, &c, idb, 4096);
                CHECK_EQ(nm, ids.size());
                // every marked id is decoratable arithmetic with a float result
                const auto d = defs(o, k);
                for (uint32_t id : ids) {
                    auto it = d.find(id); CHECK(it != d.end());
                    if (it == d.end()) continue;
                    const uint32_t op = it->second;
                    const bool ok = op == 127 || op == 129 || op == 131 || op == 133 || op == 136 || op == 142 || op == 148 ||
                                    op == (0x10000u | 4) || op == (0x10000u | 29) || op == (0x10000u | 30) || op == (0x10000u | 31) || op == (0x10000u | 32) ||
                                    op == (0x10000u | 37) || op == (0x10000u | 40) || op == (0x10000u | 43) || op == (0x10000u | 46) || op == (0x10000u | 50) ||
                                    op == (0x10000u | 79) || op == (0x10000u | 80) || op == (0x10000u | 81);
                    CHECK(ok);
                }
                // the interpreter: the precise trace identical, the colour within 1/255 (fixtures: generated inputs)
                const Verdict v = judge(o, k, 16);
                printf("  interp %s: runs %d skipped %d (%s) trace diff %d kill diff %d max %d/255 (abs %.3g)\n", f.name, v.runs, v.skipped, v.why, v.trace_diff, v.kill_diff, v.max_lsb, v.max_abs);
                CHECK(v.runs > 0); CHECK_EQ(v.trace_diff, 0); CHECK_EQ(v.kill_diff, 0);
                if (!mode) CHECK(v.max_lsb <= 1);   // proven: within the bound by construction
                if (!strcmp(f.name, "hdr") && mode) CHECK(v.nf_rg[3] > 0);   // intensity x exposure x texture overflow fp16 in the strong HDR range: seen
                if (!strcmp(f.name, "color") && mode) CHECK(risk(v) == nullptr);
            }
            free(o);
            // what must never be marked
            if (!strcmp(f.name, "pos")) { CHECK_EQ(st.skip, ETR_MP_SKIP_STAGE); CHECK_EQ(k, 0u); }
            if (!strcmp(f.name, "depth")) { CHECK_EQ(st.skip, ETR_MP_SKIP_DEPTH); CHECK_EQ(k, 0u); }
            if (!strcmp(f.name, "color")) { CHECK(st.precise >= 3); if (!mode) CHECK(st.cand >= 8); else CHECK(st.marked >= 8); }   // UV + alpha cone precise; the chain's range proven (FTZ's 2^-14 a rounding cuts it by the error bound)
            if (!strcmp(f.name, "hdr") && !mode) CHECK_EQ(st.marked, 0u);   // constant-buffer intensities: no proof
            if (!strcmp(f.name, "hdr") && mode) CHECK(st.marked > 0);
            if (!strcmp(f.name, "addr")) { CHECK(st.precise >= 2); if (!mode) CHECK(st.unbounded >= 1); }   // index math; the loop sum widened
            if (!strcmp(f.name, "bits")) CHECK(st.precise >= 1);
        }
    }
    // the cone property on the fixtures, independently: no RelaxedPrecision id feeds an image coordinate, a comparison, a conversion or
    // an index (flow-insensitive superset over SSA operands and variables)
    for (const F &f : fx) for (int mode = 0; mode < 2; mode++) {
        etr_vkn_mp_stats st; uint32_t *o = nullptr; const size_t k = etr_vkn_mp_rewrite(f.w, f.n, mode ? &W : &P, 1, &st, &o);
        if (!k) { free(o); continue; }
        const std::vector<uint32_t> ids = rp_ids(o, k); std::unordered_set<uint32_t> marked(ids.begin(), ids.end());
        std::unordered_map<uint32_t, std::vector<uint32_t>> dep; std::vector<uint32_t> sinks;
        for (size_t i = 5; i < k;) {
            const uint32_t c = o[i] >> 16, op = o[i] & 0xffff; if (!c) break;
            const uint32_t *x = o + i;
            if (op == 62) dep[x[1]].push_back(x[2]);
            else if (op == 61) dep[x[2]].push_back(x[3]);
            else if (op == 65 || op == 66) { dep[x[2]].push_back(x[3]); for (uint32_t q = 4; q < c; q++) sinks.push_back(x[q]); }
            else if ((op >= 87 && op <= 98) || (op >= 180 && op <= 191) || op == 109 || op == 110 || op == 156 || op == 250) {
                for (uint32_t q = (op == 250 ? 1 : 3); q < c; q++) sinks.push_back(x[q]);
            } else if (!interp::no_result(op) && !interp::result_only(op) && c >= 3) for (uint32_t q = 3; q < c; q++) dep[x[2]].push_back(x[q]);
            i += c;
        }
        std::unordered_set<uint32_t> seen; std::vector<uint32_t> stk(sinks); int hit = 0;
        while (!stk.empty()) { const uint32_t id = stk.back(); stk.pop_back(); if (!seen.insert(id).second) continue; if (marked.count(id)) hit++; for (uint32_t d : dep[id]) stk.push_back(d); }
        if (strcmp(f.name, "bits")) CHECK_EQ(hit, 0);   // (bits: the merge register is stored twice - the flow-insensitive superset is not exact there)
        free(o);
    }
}

static std::vector<uint32_t> read_file(const std::string &p) {
    std::vector<uint32_t> w; FILE *q = fopen(p.c_str(), "rb"); if (!q) return w;
    fseek(q, 0, SEEK_END); const long L = ftell(q); fseek(q, 0, SEEK_SET);
    std::vector<uint8_t> b((size_t)std::max(0L, L)); if (L > 0 && fread(b.data(), 1, b.size(), q) != b.size()) b.clear();
    fclose(q);
    if (b.size() < 32) return w;
    uint32_t h[8]; memcpy(h, b.data(), 32);
    if (h[0] != 0x31534758u) { w.resize(b.size() / 4); memcpy(w.data(), b.data(), w.size() * 4); return w; }   // a plain .spv
    const size_t off = 32 + (size_t)h[3] * 32 + (size_t)h[4] * 4 + h[5];
    if (h[2] != 4 || off + h[6] > b.size()) return w;   // fragment bundles only
    w.resize(h[6] / 4); memcpy(w.data(), b.data() + off, w.size() * 4);
    return w;
}

static void pack(const char *dir) {
    DIR *d = opendir(dir); if (!d) { printf("pack: %s not found, skipped\n", dir); return; }
    std::vector<std::string> fs; struct dirent *e;
    while ((e = readdir(d))) { const std::string f = e->d_name; if (f.size() > 4 && (f.substr(f.size() - 4) == ".xgs" || f.substr(f.size() - 4) == ".spv")) fs.push_back(f); }
    closedir(d); std::sort(fs.begin(), fs.end());
    const char *outdir = getenv("MP_OUT"), *deny = getenv("MP_DENY"); const int samples = getenv("MP_SAMPLES") ? atoi(getenv("MP_SAMPLES")) : 8;
    const int every = getenv("MP_EVERY") ? std::max(1, atoi(getenv("MP_EVERY"))) : 1;
    FILE *dn = deny ? fopen(deny, "w") : nullptr;
    const char *tsv = getenv("MP_TSV"); FILE *tv = tsv ? fopen(tsv, "w") : nullptr;
    if (tv) fprintf(tv, "key\tmode\tfops\tmarked\truns\tskipped\tmax_lsb\tmean_lsb\tnonfinite\ttrace\tverdict\tmax_ldr\tmax_signed\tmax_hdr\tnf_ldr\tnf_signed\tnf_hdr\tmax_hdr_strong\tnf_hdr_strong\tspv_bytes\n");
    const etr_vkn_mp_cfg P = proven_cfg(), W = wide_cfg();
    unsigned long long t[2][16] = {{0}}; unsigned mods = 0, mods_m[2] = {0, 0}, skip[ETR_MP_SKIP_N] = {0}, judged = 0, denied = 0, nrun = 0, trace_bad = 0, kill_bad = 0, unrunnable = 0;
    unsigned hist[5] = {0};   // max diff: 0, 1, 2-4, 5-16, >16 (or NaN / inf)
    std::unordered_map<std::string, unsigned> why_skip, why_deny; double sum_mean = 0; unsigned n_mean = 0;
    for (size_t fi = 0; fi < fs.size(); fi++) {
        const std::string &f = fs[fi];
        const std::vector<uint32_t> w = read_file(std::string(dir) + "/" + f); if (w.size() < 5) continue;
        mods++;
        for (int mode = 0; mode < 2; mode++) {
            etr_vkn_mp_stats st; uint32_t *o = nullptr;
            const size_t k = etr_vkn_mp_rewrite(w.data(), w.size(), mode ? &W : &P, 1, &st, &o);
            if (!mode) skip[st.skip]++;
            t[mode][0] += st.fops; t[mode][1] += st.precise; t[mode][2] += st.unbounded; t[mode][3] += st.cand; t[mode][4] += st.err_cut; t[mode][5] += st.island_cut;
            t[mode][6] += st.marked; t[mode][7] += st.islands; t[mode][8] += st.conv; t[mode][9] += st.outputs_16;
            if (k) {
                mods_m[mode]++;
                CHECK(same_but_rp(w.data(), w.size(), o, k));
                CHECK_EQ(rp_ids(o, k).size(), st.marked);
                if (outdir && (fi % 5 == 0 || !mode)) { const std::string p = std::string(outdir) + "/" + (mode ? "w_" : "p_") + f.substr(0, 16) + ".spv"; FILE *z = fopen(p.c_str(), "wb"); if (z) { fwrite(o, 4, k, z); fclose(z); } }
                if (fi % every == 0) {
                    const Verdict v = judge(o, k, samples); judged++;
                    nrun += v.runs;
                    const bool unr = v.runs == 0;
                    if (unr) { unrunnable++; why_skip[v.why]++; }
                    if (v.trace_diff) trace_bad++;
                    if (v.kill_diff) kill_bad++;
                    const int lv = v.max_lsb; hist[lv == 0 ? 0 : lv == 1 ? 1 : lv <= 4 ? 2 : lv <= 16 ? 3 : 4]++;
                    const char *rk = risk(v); const bool bad = rk != nullptr;
                    if (tv) fprintf(tv, "%s\t%s\t%u\t%u\t%d\t%d\t%d\t%.3f\t%d\t%d\t%s\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%d\t%zu\n", f.substr(0, 16).c_str(), mode ? "wide" : "proven", st.fops, st.marked, v.runs, v.skipped, v.max_lsb, v.mean(), v.nonfinite, v.trace_diff + v.kill_diff, rk ? rk : "ok", v.max_rg[0], v.max_rg[1], v.max_rg[2], v.nf_rg[0], v.nf_rg[1], v.nf_rg[2], v.max_rg[3], v.nf_rg[3], w.size() * 4);
                    if (mode) { sum_mean += v.mean(); n_mean++; if (rk) why_deny[rk]++; }
                    if (!mode) CHECK(!v.trace_diff && !v.kill_diff && v.max_lsb <= 1);   // proven marks: never over the bound
                    if (bad && mode) { denied++; if (dn) fprintf(dn, "%s %d %.3f %s %s\n", f.substr(0, 16).c_str(), unr ? -1 : v.max_lsb, v.mean(), rk, unr ? v.why : ""); }
                }
            }
            free(o);
        }
    }
    if (dn) fclose(dn);
    if (tv) fclose(tv);
    printf("pack: %u fragment modules; skipped whole:", mods); for (int s = 1; s < ETR_MP_SKIP_N; s++) printf(" %s %u%s", etr_vkn_mp_skip_name(s), skip[s], s + 1 < ETR_MP_SKIP_N ? "," : "");
    printf("\n");
    for (int mode = 0; mode < 2; mode++)
        printf("pack %s: float results %llu, precise cone %llu (%.1f %%), unbounded %llu, candidates %llu, cut by the error bound %llu, small islands %llu; MARKED %llu (%.2f %%) in %u modules, islands %llu, boundary conversions <= %llu\n",
               mode ? "wide  " : "proven", t[mode][0], t[mode][1], t[mode][0] ? 100.0 * t[mode][1] / t[mode][0] : 0.0, t[mode][2], t[mode][3], t[mode][4], t[mode][5], t[mode][6],
               t[mode][0] ? 100.0 * t[mode][6] / t[mode][0] : 0.0, mods_m[mode], t[mode][7], t[mode][8]);
    printf("pack interp (wide + proven marks, %d runs a range x 3 judged ranges + strong HDR): modules judged %u, runs %u, not runnable %u, trace differs %u, kill differs %u; max diff 0: %u, 1: %u, 2-4: %u, 5-16: %u, >16 or NaN/inf: %u; wide modules denied %u\n",
           samples, judged, nrun, unrunnable, trace_bad, kill_bad, hist[0], hist[1], hist[2], hist[3], hist[4], denied);
    for (auto &kv : why_skip) printf("  not runnable: %s %u\n", kv.first.c_str(), kv.second);
    printf("pack deny (wide, owner 29.11: max > %d or mean > %.2f 8-bit units, NaN / inf, trace, not runnable):", g_max_lsb, g_mean_lsb); for (auto &kv : why_deny) printf(" %s %u", kv.first.c_str(), kv.second);
    printf("; mean of the modules' mean difference %.3f\n", n_mean ? sum_mean / n_mean : 0.0);
}

#ifdef MP_CHAIN
// [chain] the run-time path: the bundle through hle_etr_vkn_spv.cpp's graphics chain (lone-lane, early tests, tidy-ups) with
// DM_VK_NATIVE_MEDIUMP=1 last, as hle_etr_vkn_draw.c calls it (key, bundle size): an allow-listed module gets bit 512 and its marks are
// judged again on the FINAL module; a module off the list, or with another size, is never marked.
extern "C" {
size_t etr_vkn_spv_graphics_key(const uint32_t *w, size_t n, uint32_t stage, uint64_t key, uint32_t spv_bytes, uint32_t *applied, uint32_t **out);
void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
void etr_vkn_spv_test_mp(int mp, int island);
int etr_vkn_spv_mp_report(char *b, size_t n);
const void *vkn_device(void) { return nullptr; }
void vkGetPhysicalDeviceProperties2(void *p, void *o) { (void)p; (void)o; }
}
static void chain(const char *dir) {
    etr_vkn_spv_test_cfg(128, 0x7f, 0xff, 0, 1, 0, "", 1, 1);   // Turnip a7xx: 128-lane subgroups, every stage / operation, the tidy-ups on
    etr_vkn_spv_test_mp(1, 4);
    DIR *d = opendir(dir); if (!d) { printf("chain: %s not found, skipped\n", dir); return; }
    std::vector<std::string> fs; struct dirent *e;
    while ((e = readdir(d))) { const std::string f = e->d_name; if (f.size() > 4 && f.substr(f.size() - 4) == ".xgs") fs.push_back(f); }
    closedir(d); std::sort(fs.begin(), fs.end());
    const int samples = getenv("MP_SAMPLES") ? atoi(getenv("MP_SAMPLES")) : 8;
    unsigned mods = 0, marked = 0, risky = 0, wrong_size = 0; int worst = 0; double worst_mean = 0;
    for (const std::string &f : fs) {
        const std::vector<uint32_t> w = read_file(std::string(dir) + "/" + f); if (w.size() < 5) continue;
        mods++;
        const uint64_t key = strtoull(f.substr(0, 16).c_str(), nullptr, 16);
        uint32_t a = 0, *o = nullptr;
        const size_t k = etr_vkn_spv_graphics_key(w.data(), w.size(), 4, key, (uint32_t)w.size() * 4, &a, &o);
        if (k && (a & 512)) {
            marked++;
            const Verdict v = judge(o, k, samples);
            worst = std::max(worst, v.max_lsb); worst_mean = std::max(worst_mean, v.mean());
            if (risk(v)) { risky++; printf("chain: %s marked after the chain: %s (max %d, mean %.3f)\n", f.substr(0, 16).c_str(), risk(v), v.max_lsb, v.mean()); }
        }
        free(o);
        // the same bundle with another size: never marked
        uint32_t a2 = 0, *o2 = nullptr; etr_vkn_spv_graphics_key(w.data(), w.size(), 4, key, (uint32_t)w.size() * 4 + 4, &a2, &o2);
        if (a2 & 512) wrong_size++;
        free(o2);
    }
    char rep[900]; etr_vkn_spv_mp_report(rep, sizeof rep);
    printf("chain: %u fragment bundles, marked after the graphics chain %u (risky there %u), marked with a wrong size %u; worst max %d / 255, worst mean %.3f\n", mods, marked, risky, wrong_size, worst, worst_mean);
    printf("chain census: %s\n", rep);
    CHECK_EQ(wrong_size, 0u);
    CHECK_EQ(risky, 0u);
    CHECK(marked > 0);
}
#endif

int main() {
    if (getenv("MP_TRACE_NF")) g_trace_nf = atoi(getenv("MP_TRACE_NF"));
    if (getenv("MP_MAX_LSB")) g_max_lsb = atoi(getenv("MP_MAX_LSB"));
    if (getenv("MP_MEAN_LSB")) g_mean_lsb = atof(getenv("MP_MEAN_LSB"));
    // fp16 emulation self-check
    CHECK(h16(1.0f) == 1.0f); CHECK(h16(65504.0f) == 65504.0f); CHECK(std::isinf(h16(70000.0f))); CHECK(h16(1e-5f) == 0.0f);
    CHECK(h16(1.0f + 1.0f / 4096) == 1.0f); CHECK(h16(1.0f + 3.0f / 2048) == 1.0f + 2.0f / 1024);
    fixtures();
    const char *pk = getenv("ETR_MP_PACK");
    if (pk && *pk) pack(pk); else printf("pack: ETR_MP_PACK not set, skipped\n");
#ifdef MP_CHAIN
    if (pk && *pk) chain(pk);
#endif
    printf("etr_vkn_mp_test: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
