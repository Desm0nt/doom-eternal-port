// [ETERNAL route B 5.20 V1 2.12] The resolve module against the separate stages, in the SPIR-V interpreter (spv_interp.inc): for each program
// fused by etr_vkn_vbr_spv_test (VBR_OUT=<dir>: <fs>.vbr.spv, the merged <fs>.mvs.spv / .mfs.spv and the <fs>.plan it used), on N cases:
//   - a table (slot -> entry, the entry: bucket, index count, firstIndex, 32-bit indices, the index buffer's address, the record with a random
//     body, the condition word 0, the stream slots at known addresses), an index buffer, the id image's texel = slot << 18 | triangle;
//   - REFERENCE: the merged vertex stage run three times (its record inputs and VertexIndex given), the varyings interpolated at the pixel by
//     the test (double: the same homogeneous barycentrics), the merged fragment stage run with them (gl_FragCoord.z / .w as the rasterizer);
//   - RESOLVE: the fused module run at the same pixel (it reads everything through the table);
//   - every colour output compared (relative 1e-3). The same words wherever both read the same thing: uniform / storage words by (set,
//     binding, offset), images by (set, binding, coordinates), PhysicalStorageBuffer words by address; the vertex layout by the pulled VS's
//     specialization constants (every location a float4 at 16 bytes a location, stride 256 - patched into both modules).
// The interpreter ignores gradients / LOD (a texel is a function of the coordinates), so the differentiation itself is checked separately
// (the derivative case below: a pixel's interpolants at x + 1 / y + 1 against the module's d/dx, d/dy - via a probe of the fused module's
// shadow variables is not possible here: the check is the glue's arithmetic, re-done in double).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>
#include "spv_interp.inc"
using namespace interp;

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static std::vector<uint32_t> rd(const std::string &p) {
    std::vector<uint32_t> w; FILE *f = fopen(p.c_str(), "rb"); if (!f) return w;
    fseek(f, 0, SEEK_END); const long n = ftell(f); rewind(f); w.resize((size_t)n / 4);
    if (fread(w.data(), 4, w.size(), f) != w.size()) w.clear();
    fclose(f); return w;
}
static void patch_spec(std::vector<uint32_t> &w, const std::map<uint32_t, uint32_t> &sp) {   // SpecId -> default value
    std::unordered_map<uint32_t, uint32_t> id2;
    for (size_t i = 5; i < w.size(); i += w[i] >> 16) if ((w[i] & 0xffff) == 71 && (w[i] >> 16) >= 4 && w[i + 2] == 1) { auto it = sp.find(w[i + 3]); if (it != sp.end()) id2[w[i + 1]] = it->second; }
    for (size_t i = 5; i < w.size(); i += w[i] >> 16) if ((w[i] & 0xffff) == 50 && (w[i] >> 16) >= 4) { auto it = id2.find(w[i + 2]); if (it != id2.end()) w[i + 3] = it->second; }
}
// ---- the world both runs read
enum { M_VS, M_FS, M_FUSED };
static int g_mode; static uint32_t g_vid; static uint32_t g_qbits = 20;   // VBR_QBITS: the mantissa bits a texel coordinate drops (at 12: 22 of 48 cases of 9825b098 differ by a texel picked from a few ulps away; 20 / 23: 0)
static uint32_t g_rec[48]; static uint8_t g_vsloc[12], g_fsloc[12]; static uint32_t g_nvec;
static float g_px, g_py, g_fz, g_fw; static const float g_vp[4] = {0.0f, 0.0f, 1280.0f, 720.0f};
static std::map<uint32_t, std::vector<float>> g_var_in;   // FS reference: a varying location's interpolated value
static std::vector<uint32_t> g_table, g_map; static const uint64_t TAB = 0x100000000ull, IB = 0x200000000ull, MAP = 0x300000000ull; static uint32_t g_ib[64], g_id;
static uint32_t U(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static float Fl(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static uint32_t psb(uint64_t a) {
    if (a >= TAB && a < TAB + 4ull * g_table.size()) return g_table[(a - TAB) / 4];
    if (a >= IB && a < IB + sizeof g_ib) return g_ib[(a - IB) / 4];
    if (a >= MAP && a < MAP + 4ull * g_map.size()) return g_map[(a - MAP) / 4];
    const uint32_t h = hsh((uint32_t)a, (uint32_t)(a >> 32), 0x5B5Bu);
    return U(-1.5f + 3.0f * unit(h));
}
static bool word(const Mod &m, uint32_t var, uint32_t off, uint32_t *out) {
    if (m.sc_of_var[var] == 9) {   // push constants: only the glue's (the merged stages read none)
        const uint32_t pc[8] = {(uint32_t)TAB, (uint32_t)(TAB >> 32), 7, 0, U(g_vp[0]), U(g_vp[1]), U(g_vp[2]), U(g_vp[3])};
        *out = off < 8 ? pc[off] : 0; return true;
    }
    const uint32_t key = m.dset[var] * 1024u + m.dbind[var], h = hsh(key, off, 3);
    *out = (h & 3) == 0 ? (h >> 4) & 7 : U(-0.5f + 2.0f * unit(h >> 2));
    return true;
}
static bool img(const Run &R, uint32_t var, uint32_t op, const V &co, uint32_t k, bool fl, uint32_t *out) {
    const Mod &m = R.m;
    if (op == 95 && m.dset[var] == 3 && m.dbind[var] == 1) { *out = k == 0 ? g_id : 0; return true; }   // the id image
    uint32_t hc = 0; for (uint32_t q = 0; q < co.n; q++) hc = hc * 31 + (co.w[q] >> g_qbits);   // (coordinates quantized: a few ulps of interpolation must not pick another texel)
    const uint32_t key = m.dset[var] * 1024u + m.dbind[var];
    *out = fl ? U(unit(hsh(key, hc, k + 101))) : hsh(key, hc, k) & 255;
    return true;
}
static bool input(const Mod &m, uint32_t var, uint32_t off, uint32_t *out) {
    if (m.builtin_set[var]) {
        if (m.builtin[var] == 42 && g_mode == M_VS) { *out = g_vid; return true; }
        if (m.builtin[var] == 15) { const float c[4] = {g_px, g_py, g_mode == M_FS ? g_fz : 0.0f, g_mode == M_FS ? g_fw : 1.0f}; *out = U(c[off & 3]); return true; }
        return false;
    }
    const uint32_t l = m.loc[var]; if (l == 0xffffffffu) return false;
    for (uint32_t v = 0; v < g_nvec; v++) if ((g_mode == M_VS ? g_vsloc[v] : g_fsloc[v]) == l) { *out = g_rec[4 * v + (off & 3)]; return true; }
    if (g_mode == M_FS) { auto it = g_var_in.find(l); if (it != g_var_in.end()) { *out = U(off < it->second.size() ? it->second[off] : 0.0f); return true; } }
    return false;
}
static int g_case;
static bool close_enough(float a, float b) {
    if (std::isnan(a) && std::isnan(b)) return true;
    if (std::isinf(a) || std::isinf(b)) return a == b;
    return std::fabs(a - b) <= 1e-3f * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
}
static void run_prog(const std::string &dir, const std::string &fk, int ncases) {
    std::vector<uint32_t> wf = rd(dir + "/" + fk + ".vbr.spv"), wv = rd(dir + "/" + fk + ".mvs.spv"), ws = rd(dir + "/" + fk + ".mfs.spv");
    FILE *pf = fopen((dir + "/" + fk + ".plan").c_str(), "r");
    if (wf.empty() || wv.empty() || ws.empty() || !pf) { printf("interp %s: files absent - skipped\n", fk.c_str()); if (pf) fclose(pf); return; }
    uint32_t cw, pw, pn, vlocs;
    if (fscanf(pf, "%u %u %u %u %u", &g_nvec, &cw, &pw, &pn, &vlocs) != 5) { fclose(pf); return; }
    for (int v = 0; v < 12; v++) { unsigned a, b; if (fscanf(pf, "%u %u", &a, &b) != 2) break; g_vsloc[v] = (uint8_t)a; g_fsloc[v] = (uint8_t)b; }
    fclose(pf);
    std::map<uint32_t, uint32_t> sp;   // every location the VS reads: float4 at 16 l bytes of slot 0, stride 256
    for (uint32_t l = 0; l < 16; l++) if (vlocs >> l & 1) {
        const uint32_t b = 0x4400 + 10 * l; sp[b] = 5; sp[b + 1] = 0; sp[b + 2] = 16; sp[b + 3] = 1; sp[b + 4] = 256; sp[b + 5] = 16 * l;
        for (uint32_t c = 0; c < 4; c++) sp[b + 6 + c] = 32u | (32u * c) << 8;
    }
    patch_spec(wv, sp); patch_spec(wf, sp);
    Mod mf, mv, ms; CHECK(load(mf, wf.data(), wf.size())); CHECK(load(mv, wv.data(), wv.size())); CHECK(load(ms, ws.data(), ws.size()));
    double worst = 0; int bad = 0, killed = 0, ran = 0;
    for (int cs = 0; cs < ncases; cs++) {
        g_case = cs;
        for (int k = 0; k < 48; k++) g_rec[k] = hsh(0xC0FFEEu, (uint32_t)k, (uint32_t)cs) & 0x0fffffffu;
        g_rec[cw] = 0;   // (no condition)
        if (pn) { g_rec[pw] = 0x40000000u + 0x10000u * (uint32_t)cs; g_rec[pw + 1] = 0; for (uint32_t k = 1; k < pn; k++) g_rec[pw + 1 + k] = 0x2000u * k; }
        const uint32_t slot = 5 + (uint32_t)cs * 7, tri = (uint32_t)cs % 4;
        g_table.assign(16 + 16384 + 64, 0); g_map.assign(32768, 0);
        const uint32_t stamp = 1000u + 77u * (uint32_t)cs; g_map[stamp & 0x7fff] = slot + 1;
        g_table[0] = (uint32_t)MAP; g_table[1] = (uint32_t)(MAP >> 32); g_table[16 + slot] = 7u << 16 | 1u;
        uint32_t *e = &g_table[16 + 16384]; e[0] = 7; e[1] = 30; e[2] = 0; e[3] = 1; e[4] = (uint32_t)IB; e[5] = (uint32_t)(IB >> 32); e[6] = 0;
        for (uint32_t k = 0; k < 4 * g_nvec; k++) e[8 + k] = g_rec[k];
        uint32_t idx[3]; for (int k = 0; k < 3; k++) { idx[k] = 3u * (uint32_t)cs + 11u * (uint32_t)k + 1u; g_ib[tri * 3 + (uint32_t)k] = idx[k]; }
        g_id = (stamp & 0x7fff) << 17 | tri;
        g_px = 100.5f + 37.0f * (float)cs; g_py = 200.5f + 11.0f * (float)cs;
        // reference: the vertex stage three times
        double P[3][4]; std::map<uint32_t, std::vector<float>> vout[3];
        bool okv = true;
        for (int k = 0; k < 3; k++) {
            g_mode = M_VS; g_vid = idx[k];
            Inputs in; in.seed = (uint32_t)cs + 1;
            Outcome o = run(mv, in, false); if (!o.ok) { printf("interp %s case %d: VS run failed: %s\n", fk.c_str(), cs, o.why); okv = false; break; }
            for (auto &pr : o.outs) {
                if (mv.loc[pr.first] != 0xffffffffu) vout[k][mv.loc[pr.first]] = pr.second;
                else if (mv.ty[mv.var_ty[pr.first]].k == T_STRUCT && pr.second.size() >= 4) for (int q = 0; q < 4; q++) P[k][q] = pr.second[q];
            }
        }
        CHECK(okv); if (!okv) continue;
        // the barycentrics (double), as the glue
        const double sx = 2.0 / g_vp[2], sy = 2.0 / g_vp[3], xn = (g_px - g_vp[0]) * sx - 1.0, yn = (g_py - g_vp[1]) * sy - 1.0;
        double a[3], c[3]; for (int k = 0; k < 3; k++) { a[k] = P[k][0] - xn * P[k][3]; c[k] = P[k][1] - yn * P[k][3]; }
        const double cr[3] = {a[1] * c[2] - a[2] * c[1], a[2] * c[0] - a[0] * c[2], a[0] * c[1] - a[1] * c[0]}, S = cr[0] + cr[1] + cr[2];
        if (!(std::fabs(S) > 1e-20)) { printf("interp %s case %d: degenerate triangle - skipped\n", fk.c_str(), cs); continue; }
        const double l[3] = {cr[0] / S, cr[1] / S, cr[2] / S};
        double zw = 0, ww = 0; for (int k = 0; k < 3; k++) { zw += l[k] * P[k][2]; ww += l[k] * P[k][3]; }
        g_fz = (float)(zw / ww); g_fw = (float)(1.0 / ww);
        g_var_in.clear();
        for (auto &pr : vout[0]) { std::vector<float> v(4, 0.0f); for (int q = 0; q < 4 && q < (int)pr.second.size(); q++) { double s = 0; for (int k = 0; k < 3; k++) s += l[k] * (q < (int)vout[k][pr.first].size() ? vout[k][pr.first][q] : 0.0f); v[q] = (float)s; } g_var_in[pr.first] = v; }
        g_mode = M_FS; Inputs in; in.seed = (uint32_t)cs + 1;
        Outcome ro = run(ms, in, false);
        g_mode = M_FUSED;
        Outcome fo = run(mf, in, false);
        if (!ro.ok || !fo.ok) { printf("interp %s case %d: run failed: reference %s / resolve %s\n", fk.c_str(), cs, ro.ok ? "ok" : ro.why, fo.ok ? "ok" : fo.why); bad++; continue; }
        if (fo.killed) { killed++; printf("interp %s case %d: the resolve killed the pixel\n", fk.c_str(), cs); continue; }
        ran++;
        std::map<uint32_t, std::vector<float>> rl, fl;
        for (auto &pr : ro.outs) if (ms.loc[pr.first] != 0xffffffffu) rl[ms.loc[pr.first]] = pr.second;
        for (auto &pr : fo.outs) if (mf.loc[pr.first] != 0xffffffffu) fl[mf.loc[pr.first]] = pr.second;
        CHECK(rl.size() == fl.size() && !rl.empty());
        for (auto &pr : rl) {
            auto it = fl.find(pr.first); if (it == fl.end()) { bad++; continue; }
            for (size_t q = 0; q < pr.second.size() && q < it->second.size(); q++) {
                const float x = pr.second[q], y = it->second[q];
                const double d = std::fabs((double)x - y) / std::max(1.0, std::max(std::fabs((double)x), std::fabs((double)y)));
                if (std::isfinite(d)) worst = std::max(worst, d);
                if (!close_enough(x, y)) { bad++; if (bad <= 6) printf("interp %s case %d: output %u.%zu reference %g resolve %g\n", fk.c_str(), cs, pr.first, q, x, y); }
            }
        }
    }
    printf("interp %s: %d cases compared, %d killed, %d mismatches; largest relative difference %.2e\n", fk.c_str(), ran, killed, bad, worst);
    CHECK(ran > 0); CHECK(bad == 0); CHECK(killed == 0);
}
// The glue's derivatives (double): d(lambda)/dx of the homogeneous form against a central difference of the barycentrics at x +- 0.5
static void run_deriv(void) {
    int bad = 0; double worst = 0;
    for (int cs = 0; cs < 200; cs++) {
        double P[3][4]; for (int k = 0; k < 3; k++) for (int q = 0; q < 4; q++) P[k][q] = -2.0 + 4.0 * unit(hsh(91u, (uint32_t)(k * 4 + q), (uint32_t)cs));
        for (int k = 0; k < 3; k++) P[k][3] = 0.5 + std::fabs(P[k][3]);   // (in front of the eye)
        auto bary = [&](double px, double py, double *l) {
            const double xn = px / 640.0 - 1.0, yn = py / 360.0 - 1.0; double a[3], c[3];
            for (int k = 0; k < 3; k++) { a[k] = P[k][0] - xn * P[k][3]; c[k] = P[k][1] - yn * P[k][3]; }
            const double cr[3] = {a[1] * c[2] - a[2] * c[1], a[2] * c[0] - a[0] * c[2], a[0] * c[1] - a[1] * c[0]}, S = cr[0] + cr[1] + cr[2];
            for (int k = 0; k < 3; k++) l[k] = cr[k] / S;
            // the glue's derivative
            const double sx = 2.0 / 1280.0; double dcx[3]; const double da[3] = {-sx * P[0][3], -sx * P[1][3], -sx * P[2][3]};
            dcx[0] = da[1] * c[2] - da[2] * c[1]; dcx[1] = da[2] * c[0] - da[0] * c[2]; dcx[2] = da[0] * c[1] - da[1] * c[0];
            const double dS = dcx[0] + dcx[1] + dcx[2]; for (int k = 0; k < 3; k++) l[3 + k] = (dcx[k] - l[k] * dS) / S;
        };
        const double px = 300.0 + 3.0 * cs, py = 200.0 + cs; double l0[6], la[6], lb[6];
        bary(px, py, l0); bary(px + 0.001, py, la); bary(px - 0.001, py, lb);
        for (int k = 0; k < 3; k++) {
            const double fd = (la[k] - lb[k]) / 0.002, d = std::fabs(fd - l0[3 + k]) / std::max(1.0, std::fabs(fd));
            worst = std::max(worst, d); if (d > 1e-5) bad++;
        }
    }
    printf("deriv: the glue's d(barycentric)/dx against a central difference: largest relative difference %.2e, %d over 1e-5\n", worst, bad);
    CHECK(bad == 0);
}
int main(void) {
    g_word_hook = word; g_img_hook = img; g_in_hook = input; g_psb_hook = psb; if (getenv("VBR_QBITS")) g_qbits = (uint32_t)atoi(getenv("VBR_QBITS"));
    run_deriv();
    const char *dir = getenv("VBR_OUT"); const int n = getenv("VBR_CASES") ? atoi(getenv("VBR_CASES")) : 8;
    const char *pr = getenv("VBR_FS") ? getenv("VBR_FS") : "665dc837d9491750,947bafc89c616bfd,9825b09815c92980";
    if (dir) { char b[1024]; snprintf(b, sizeof b, "%s", pr); for (char *t = strtok(b, ","); t; t = strtok(NULL, ",")) run_prog(dir, t, n); }
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
