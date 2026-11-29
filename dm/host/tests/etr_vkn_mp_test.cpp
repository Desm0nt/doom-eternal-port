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

// ------------------------------------------------------------------ fp16 emulation (round to nearest even, flush below 2^-14)
static int g_trace_nf;   // MP_TRACE_NF=<n>: print the first n fp16 overflows (host diagnostics)
static float h16(float x) {
    if (std::isnan(x)) return x;
    const float a = std::fabs(x);
    if (a < 6.103515625e-05f) return std::copysign(0.0f, x);
    if (a >= 65520.0f) return std::copysign(INFINITY, x);
    int e; std::frexp(a, &e);   // a = m 2^e, m in [0.5, 1): 11 significant bits
    const float ulp = std::ldexp(1.0f, e - 11);
    return std::copysign(std::nearbyint(a / ulp) * ulp, x);
}

// ------------------------------------------------------------------ the interpreter
namespace interp {
enum TK { T_VOID, T_BOOL, T_INT, T_FLOAT, T_VEC, T_MAT, T_ARR, T_STRUCT, T_PTR, T_IMG, T_SAMPLER, T_SIMG, T_FN, T_OTHER };
struct Ty { TK k = T_OTHER; uint32_t width = 32, sign = 0, elem = 0, n = 1, size = 1, sc = 0; std::vector<uint32_t> mem, moff; int depth = 0; };
struct V { uint32_t w[4] = {0, 0, 0, 0}; uint8_t n = 1; uint32_t var = 0, off = 0, pty = 0; };   // pointers: var, flat offset, pointee type
struct Fn { size_t first = 0; std::vector<uint32_t> params; std::unordered_map<uint32_t, size_t> label; std::vector<uint32_t> vars; };
struct Mod {
    std::vector<uint32_t> w; std::vector<size_t> at; uint32_t bound = 0, glsl = 0, entry = 0;
    std::vector<Ty> ty; std::vector<int> def; std::vector<uint32_t> rtype; std::vector<V> cval; std::vector<uint8_t> isconst;
    std::vector<uint8_t> relaxed, builtin_set; std::vector<uint32_t> builtin, loc, sc_of_var, var_ty;
    std::unordered_map<uint32_t, Fn> fns; std::vector<uint32_t> gvars;
    uint32_t op(size_t i) const { return w[at[i]] & 0xffff; }
    uint32_t cnt(size_t i) const { return w[at[i]] >> 16; }
    const uint32_t *in(size_t i) const { return &w[at[i]]; }
};
static bool no_result(uint32_t o) {
    switch (o) { case 0: case 2: case 3: case 4: case 5: case 6: case 8: case 10: case 14: case 15: case 16: case 17: case 39: case 56: case 62: case 63: case 64:
    case 71: case 72: case 74: case 75: case 99: case 218: case 219: case 224: case 225: case 228: case 246: case 247: case 249: case 250: case 251: case 252:
    case 253: case 254: case 255: case 317: case 330: case 331: case 332: case 4416: case 5380: case 5632: case 5633: return true; default: return false; }
}
static bool result_only(uint32_t o) { return (o >= 19 && o <= 38) || o == 248 || o == 11 || o == 7 || o == 73 || o == 322; }

static bool load(Mod &m, const uint32_t *w, size_t n) {
    if (n < 5 || w[0] != 0x07230203u) return false;
    m.w.assign(w, w + n); m.bound = w[3];
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c || i + c > n) return false; m.at.push_back(i); i += c; }
    const uint32_t B = m.bound;
    m.ty.assign(B, Ty()); m.def.assign(B, -1); m.rtype.assign(B, 0); m.cval.assign(B, V()); m.isconst.assign(B, 0); m.relaxed.assign(B, 0);
    m.builtin.assign(B, 0xffffffff); m.builtin_set.assign(B, 0); m.loc.assign(B, 0xffffffff); m.sc_of_var.assign(B, 0xffffffff); m.var_ty.assign(B, 0);
    uint32_t cur_fn = 0;
    for (size_t i = 0; i < m.at.size(); i++) {
        const uint32_t *x = m.in(i); const uint32_t o = m.op(i), c = m.cnt(i);
        uint32_t rid = 0, rty = 0;
        if (result_only(o)) { if (c >= 2) rid = x[1]; } else if (!no_result(o) && c >= 3) { rty = x[1]; rid = x[2]; }
        if (rid && rid < B) { m.def[rid] = (int)i; m.rtype[rid] = rty; }
        switch (o) {
        case 11: if (c >= 3 && !memcmp(&x[2], "GLSL.std.450", 12)) m.glsl = x[1]; break;
        case 15: if (!m.entry && c >= 3) m.entry = x[2]; break;
        case 71: if (c >= 3 && x[1] < B) { if (x[2] == 0) m.relaxed[x[1]] = 1; if (x[2] == 11 && c >= 4) { m.builtin[x[1]] = x[3]; m.builtin_set[x[1]] = 1; } if (x[2] == 30 && c >= 4) m.loc[x[1]] = x[3]; } break;
        case 19: m.ty[x[1]].k = T_VOID; m.ty[x[1]].size = 0; break;
        case 20: m.ty[x[1]].k = T_BOOL; break;
        case 21: m.ty[x[1]].k = T_INT; m.ty[x[1]].width = x[2]; m.ty[x[1]].sign = x[3]; break;
        case 22: m.ty[x[1]].k = T_FLOAT; m.ty[x[1]].width = x[2]; break;
        case 23: { Ty &t = m.ty[x[1]]; t.k = T_VEC; t.elem = x[2]; t.n = x[3]; t.size = x[3]; break; }
        case 24: { Ty &t = m.ty[x[1]]; t.k = T_MAT; t.elem = x[2]; t.n = x[3]; t.size = x[3] * m.ty[x[2]].size; break; }
        case 25: m.ty[x[1]].k = T_IMG; m.ty[x[1]].depth = (int)x[4]; break;
        case 26: m.ty[x[1]].k = T_SAMPLER; break;
        case 27: m.ty[x[1]].k = T_SIMG; m.ty[x[1]].elem = x[2]; break;
        case 28: { Ty &t = m.ty[x[1]]; t.k = T_ARR; t.elem = x[2]; t.n = m.cval[x[3]].w[0]; if (!t.n) t.n = 1; t.size = t.n * std::max(1u, m.ty[x[2]].size); break; }
        case 29: { Ty &t = m.ty[x[1]]; t.k = T_ARR; t.elem = x[2]; t.n = 4096; t.size = 4096 * std::max(1u, m.ty[x[2]].size); break; }   // runtime array
        case 30: { Ty &t = m.ty[x[1]]; t.k = T_STRUCT; t.size = 0; for (uint32_t k = 2; k < c; k++) { t.mem.push_back(x[k]); t.moff.push_back(t.size); t.size += std::max(1u, m.ty[x[k]].size); } break; }
        case 32: { Ty &t = m.ty[x[1]]; t.k = T_PTR; t.sc = x[2]; t.elem = x[3]; break; }
        case 33: m.ty[x[1]].k = T_FN; break;
        case 41: case 42: m.cval[x[2]].w[0] = o == 41; m.isconst[x[2]] = 1; break;
        case 43: case 50: m.cval[x[2]].w[0] = x[3]; m.isconst[x[2]] = 1; break;
        case 48: case 49: m.cval[x[2]].w[0] = o == 48; m.isconst[x[2]] = 1; break;
        case 44: case 51: { V v; v.n = (uint8_t)std::min<uint32_t>(4, c - 3); for (uint32_t k = 3; k < c && k < 7; k++) v.w[k - 3] = m.cval[x[k]].w[0]; m.cval[x[2]] = v; m.isconst[x[2]] = 1; break; }
        case 46: { V v; const Ty &t = m.ty[x[1]]; v.n = (uint8_t)(t.k == T_VEC ? t.n : 1); m.cval[x[2]] = v; m.isconst[x[2]] = 1; break; }
        case 59: m.sc_of_var[x[2]] = x[3]; m.var_ty[x[2]] = m.ty[x[1]].elem; if (cur_fn) m.fns[cur_fn].vars.push_back(x[2]); else m.gvars.push_back(x[2]); break;
        case 54: cur_fn = x[2]; m.fns[cur_fn].first = i + 1; break;
        case 55: if (cur_fn) m.fns[cur_fn].params.push_back(x[2]); break;
        case 248: if (cur_fn) m.fns[cur_fn].label[x[1]] = i; break;
        case 56: cur_fn = 0; break;
        default: break;
        }
        if (o == 43 || o == 44 || o == 46) { const Ty &t = m.ty[x[1]]; if (t.k == T_VEC) m.cval[x[2]].n = (uint8_t)t.n; }
    }
    return m.entry != 0;
}

struct Inputs { int regime = 0; uint32_t seed = 1; };
inline uint32_t hsh(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = 0x811c9dc5u; const uint32_t v[3] = {a, b, c};
    for (uint32_t x : v) for (int k = 0; k < 4; k++) { h ^= (x >> (8 * k)) & 0xff; h *= 0x01000193u; }
    h ^= h >> 15; h *= 0x2c1b3c6du; h ^= h >> 12; return h;
}
inline float unit(uint32_t h) { return (float)((h >> 8) & 0xffffff) / 16777216.0f; }

struct Run {
    const Mod &m; const Inputs &inp; bool f16;
    uint64_t trace = 1469598103934665603ull; uint64_t steps = 0; bool killed = false, bad = false; const char *why = "";
    std::unordered_map<uint32_t, std::vector<uint32_t>> mem;   // Function / Private / Output / Workgroup storage
    std::vector<V> gval;                                       // module-scope values (pointers of global variables)
    explicit Run(const Mod &mm, const Inputs &ii, bool h) : m(mm), inp(ii), f16(h) {}
    void tr(uint32_t x) { trace ^= x; trace *= 1099511628211ull; }
    float rnd_src(uint32_t a, uint32_t b, int cls) const {   // cls 0 texture, 1 constant, 2 varying
        const float u = unit(hsh(a, b, inp.seed * 2654435761u + (uint32_t)cls));
        switch (inp.regime) {
        case 0: return u;
        case 1: return 2 * u - 1;
        case 2: return cls == 0 ? 16 * u : cls == 1 ? 4 * u : 8 * u - 4;   // moderate HDR (judged)
        default: return cls == 0 ? 64 * u : cls == 1 ? 16 * u : 16 * u - 8;   // strong HDR (information: products of several such overflow fp16)
        }
    }
    uint32_t rnd_word(uint32_t var, uint32_t off) const {    // constant / storage buffer word: a quarter small integers (counts, flags, handles)
        const uint32_t h = hsh(var, off, inp.seed * 40503u + 7);
        if ((h & 3) == 0) return (h >> 4) & 7;
        float f = rnd_src(var, off, 1); uint32_t b; memcpy(&b, &f, 4); return b;
    }
    static float F(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
    static float ftz32(float f) { return std::fabs(f) < 1.17549435e-38f ? std::copysign(0.0f, f) : f; }   // Turnip: shaderDenormFlushToZeroFloat32
    static uint32_t U(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
    uint32_t read_word(uint32_t var, uint32_t off) {
        const uint32_t sc = m.sc_of_var[var];
        if (sc == 7 || sc == 6 || sc == 3 || sc == 4) { auto &s = mem[var]; return off < s.size() ? s[off] : 0; }
        if (sc == 1) {   // input
            if (m.builtin_set[var]) {
                switch (m.builtin[var]) {
                case 15: { const float c[4] = {37.5f + 13 * (float)(inp.seed % 7), 21.5f + 5 * (float)(inp.seed % 11), 0.25f + 0.5f * unit(hsh(inp.seed, 9, 9)), 1.0f}; return U(c[off & 3]); }   // FragCoord
                case 17: return inp.seed & 1;   // FrontFacing
                default: return 0;
                }
            }
            return U(rnd_src(var, off, 2));
        }
        return rnd_word(var, off);   // uniform / storage / push constant
    }
    void write_word(uint32_t var, uint32_t off, uint32_t v) {
        const uint32_t sc = m.sc_of_var[var];
        if (sc == 7 || sc == 6 || sc == 3 || sc == 4) { auto &s = mem[var]; if (off < s.size()) s[off] = v; }
        else tr(0xB0FF0000u ^ v);   // a buffer store: a precise use
    }
    uint32_t elem_of(uint32_t t) const { const Ty &x = m.ty[t]; return x.k == T_VEC ? x.elem : t; }
    bool isf(uint32_t t) const { return m.ty[elem_of(t)].k == T_FLOAT; }
    bool issigned(uint32_t t) const { return m.ty[elem_of(t)].sign != 0; }
    uint32_t ncomp(uint32_t t) const { const Ty &x = m.ty[t]; return x.k == T_VEC ? x.n : 1; }

    V exec(uint32_t fn_id, const std::vector<V> &args);
};

V Run::exec(uint32_t fn_id, const std::vector<V> &args) {
    V ret; auto fit = m.fns.find(fn_id); if (fit == m.fns.end()) { bad = true; why = "no function"; return ret; }
    const Fn &fn = fit->second;
    std::vector<V> val(m.bound);
    for (size_t k = 0; k < fn.params.size() && k < args.size(); k++) val[fn.params[k]] = args[k];
    for (uint32_t v : fn.vars) { mem[v].assign(std::max(1u, m.ty[m.var_ty[v]].size), 0); V p; p.var = v; p.off = 0; p.pty = m.var_ty[v]; val[v] = p; }
    auto G = [&](uint32_t id) -> const V & { if (m.isconst[id]) return m.cval[id]; if (id < gval.size() && gval[id].var) return gval[id]; return val[id]; };
    size_t pc = fn.first; uint32_t cur = 0, prev = 0;
    while (!bad) {
        if (pc >= m.at.size()) { bad = true; why = "ran off"; break; }
        if (++steps > 400000) { bad = true; why = "step limit"; break; }
        const uint32_t *x = m.in(pc); const uint32_t o = m.op(pc), c = m.cnt(pc);
        const uint32_t rt = (!no_result(o) && !result_only(o) && c >= 3) ? x[1] : 0, rid = rt ? x[2] : 0;
        V r; r.n = (uint8_t)(rt ? ncomp(rt) : 1);
        const bool hz = f16 && rid && m.relaxed[rid] && isf(rt);
        auto fo = [&](uint32_t id, int k) -> float { const V &v = G(id); float f = ftz32(F(v.w[v.n > 1 ? k : 0])); return hz ? h16(f) : f; };
        auto io = [&](uint32_t id, int k) -> uint32_t { const V &v = G(id); return v.w[v.n > 1 ? k : 0]; };
        auto setf = [&](int k, float f) {
            r.w[k] = U(hz ? h16(f) : ftz32(f));
            if (hz && g_trace_nf && std::isfinite(f) && !std::isfinite(h16(f)) && g_trace_nf-- > 0) fprintf(stderr, "  fp16 overflow: %%%u op %u (ext %u) = %g\n", rid, o, o == 12 ? x[4] : 0u, f);
        };
        bool advance = true;
        switch (o) {
        case 248: prev = cur; cur = x[1]; break;
        case 59: case 55: break;   // variables: allocated at entry; parameters: bound at the call
        case 246: case 247: break;
        case 249: prev = cur; pc = fn.label.at(x[1]); cur = x[1]; advance = false; break;   // (the label instruction sets cur again: keep prev)
        case 250: { const bool cc = G(x[1]).w[0] != 0; tr(cc ? 0xC1u : 0xC0u); const uint32_t t = cc ? x[2] : x[3]; prev = cur; pc = fn.label.at(t); cur = t; advance = false; break; }
        case 251: { const uint32_t s = G(x[1]).w[0]; tr(0x5000u ^ s); uint32_t t = x[2]; for (uint32_t k = 3; k + 1 < c; k += 2) if (x[k] == s) { t = x[k + 1]; break; } prev = cur; pc = fn.label.at(t); cur = t; advance = false; break; }
        case 252: case 4416: killed = true; tr(0xDEADu); return ret;
        case 253: return ret;
        case 254: return G(x[1]);
        case 255: bad = true; why = "unreachable"; return ret;
        case 245: { for (uint32_t k = 3; k + 1 < c; k += 2) if (x[k + 1] == prev) { r = G(x[k]); break; } val[rid] = r; break; }
        case 61: {   // load
            const V &p = G(x[3]); const Ty &t = m.ty[rt];
            if (t.k == T_SIMG || t.k == T_IMG || t.k == T_SAMPLER) { r.w[0] = p.var; r.n = 1; }
            else if (t.k == T_VEC || t.k == T_FLOAT || t.k == T_INT || t.k == T_BOOL) { for (uint32_t k = 0; k < r.n; k++) r.w[k] = read_word(p.var, p.off + k); }
            else { bad = true; why = "load of an aggregate"; }
            val[rid] = r; break;
        }
        case 62: { const V &p = G(x[1]); const V &v = G(x[2]); for (uint32_t k = 0; k < v.n; k++) write_word(p.var, p.off + k, v.w[k]); break; }
        case 65: case 66: {
            V p = G(x[3]); uint32_t t = p.pty;
            for (uint32_t k = 4; k < c; k++) {
                const Ty &tt = m.ty[t]; const uint32_t idx = G(x[k]).w[0]; tr(0xA000u ^ idx);
                if (tt.k == T_STRUCT) { const uint32_t q = idx < tt.mem.size() ? idx : 0; p.off += tt.moff[q]; t = tt.mem[q]; }
                else if (tt.k == T_ARR || tt.k == T_VEC || tt.k == T_MAT) { const uint32_t es = std::max(1u, m.ty[tt.elem].size); p.off += (idx % std::max(1u, tt.n)) * es; t = tt.elem; }
                else { bad = true; why = "chain"; break; }
            }
            p.pty = t; val[rid] = p; break;
        }
        case 57: {   // call
            std::vector<V> a; for (uint32_t k = 4; k < c; k++) a.push_back(G(x[k]));
            V res = exec(x[3], a); if (rid) val[rid] = res; break;
        }
        case 79: { const V &a = G(x[3]), &b = G(x[4]); for (uint32_t k = 5; k < c && k - 5 < 4; k++) { const uint32_t s = x[k]; r.w[k - 5] = s < a.n ? a.w[s] : b.w[(s - a.n) & 3]; } r.n = (uint8_t)std::min<uint32_t>(4, c - 5); val[rid] = r; break; }
        case 80: { uint32_t q = 0; for (uint32_t k = 3; k < c; k++) { const V &v = G(x[k]); for (uint32_t z = 0; z < v.n && q < 4; z++) r.w[q++] = v.w[z]; } r.n = (uint8_t)q; val[rid] = r; break; }
        case 81: { const V &v = G(x[3]); r.n = 1; r.w[0] = v.w[c > 4 ? (x[4] & 3) : 0]; val[rid] = r; break; }
        case 82: { r = G(x[4]); if (c > 5) r.w[x[5] & 3] = G(x[3]).w[0]; val[rid] = r; break; }
        case 83: val[rid] = G(x[3]); break;
        case 77: { const V &v = G(x[3]); const uint32_t i = G(x[4]).w[0]; tr(0xE000u ^ i); r.n = 1; r.w[0] = v.w[i & 3]; val[rid] = r; break; }
        case 78: { r = G(x[3]); const uint32_t i = G(x[5]).w[0]; tr(0xE100u ^ i); r.w[i & 3] = G(x[4]).w[0]; val[rid] = r; break; }
        case 86: case 100: r.w[0] = G(x[3]).w[0]; r.n = 1; val[rid] = r; break;   // sampled image / image: the variable
        case 87: case 88: case 91: case 92: case 95: case 96: case 98: {   // samples, fetch, gather, read: generated texel of the coordinates
            const uint32_t img = G(x[3]).w[0]; const V &co = G(x[4]); uint32_t hc = 0;
            for (uint32_t k = 0; k < co.n; k++) { tr(0x1000u ^ co.w[k]); hc = hc * 31 + (co.w[k] >> 10); }
            for (uint32_t k = 5; k < c; k++) if (m.def[x[k]] >= 0 || m.isconst[x[k]]) { const V &q = G(x[k]); for (uint32_t z = 0; z < q.n; z++) tr(0x1100u ^ q.w[z]); }
            for (uint32_t k = 0; k < r.n; k++) { if (isf(rt)) r.w[k] = U(rnd_src(img, hc + 977 * k, 0)); else r.w[k] = hsh(img, hc, k) & 255; }
            val[rid] = r; break;
        }
        case 89: case 90: case 93: case 94: case 97: {   // dref
            const V &co = G(x[4]); for (uint32_t k = 0; k < co.n; k++) tr(0x1200u ^ co.w[k]); tr(0x1300u ^ G(x[5]).w[0]);
            for (uint32_t k = 0; k < r.n; k++) r.w[k] = U(unit(hsh(G(x[3]).w[0], co.w[0] ^ co.w[co.n > 1 ? 1 : 0], k)) > 0.5f ? 1.0f : 0.0f);
            val[rid] = r; break;
        }
        case 99: tr(0x9900u); break;   // image write (a precise use)
        case 103: case 104: { for (uint32_t k = 0; k < r.n; k++) r.w[k] = k < 2 ? 256u : 1u; val[rid] = r; break; }
        case 105: { r.w[0] = U(0.0f); r.w[1] = U(0.0f); val[rid] = r; break; }
        case 106: case 107: r.w[0] = o == 106 ? 9 : 1; val[rid] = r; break;
        case 109: case 110: for (uint32_t k = 0; k < r.n; k++) { const float f = F(io(x[3], k)); tr(0x6D00u ^ U(f)); r.w[k] = o == 110 ? (uint32_t)(int32_t)(std::isfinite(f) ? std::max(-2147483648.0f, std::min(2147483520.0f, f)) : 0) : (uint32_t)(std::isfinite(f) && f > 0 ? std::min(4294967040.0f, f) : 0); } val[rid] = r; break;
        case 111: for (uint32_t k = 0; k < r.n; k++) setf(k, (float)(int32_t)io(x[3], k)); val[rid] = r; break;
        case 112: for (uint32_t k = 0; k < r.n; k++) setf(k, (float)io(x[3], k)); val[rid] = r; break;
        case 113: case 114: case 115: r = G(x[3]); r.n = (uint8_t)ncomp(rt); val[rid] = r; break;
        case 116: for (uint32_t k = 0; k < r.n; k++) r.w[k] = U(h16(F(io(x[3], k)))); val[rid] = r; break;
        case 124: { r = G(x[3]); r.n = (uint8_t)ncomp(rt); val[rid] = r; break; }   // bit cast (32-bit only here)
        case 126: for (uint32_t k = 0; k < r.n; k++) r.w[k] = 0u - io(x[3], k); val[rid] = r; break;
        case 127: for (uint32_t k = 0; k < r.n; k++) setf(k, -fo(x[3], k)); val[rid] = r; break;
        case 128: for (uint32_t k = 0; k < r.n; k++) r.w[k] = io(x[3], k) + io(x[4], k); val[rid] = r; break;
        case 129: for (uint32_t k = 0; k < r.n; k++) setf(k, fo(x[3], k) + fo(x[4], k)); val[rid] = r; break;
        case 130: for (uint32_t k = 0; k < r.n; k++) r.w[k] = io(x[3], k) - io(x[4], k); val[rid] = r; break;
        case 131: for (uint32_t k = 0; k < r.n; k++) setf(k, fo(x[3], k) - fo(x[4], k)); val[rid] = r; break;
        case 132: for (uint32_t k = 0; k < r.n; k++) r.w[k] = io(x[3], k) * io(x[4], k); val[rid] = r; break;
        case 133: for (uint32_t k = 0; k < r.n; k++) setf(k, fo(x[3], k) * fo(x[4], k)); val[rid] = r; break;
        case 134: for (uint32_t k = 0; k < r.n; k++) { const uint32_t b = io(x[4], k); r.w[k] = b ? io(x[3], k) / b : 0; } val[rid] = r; break;
        case 135: for (uint32_t k = 0; k < r.n; k++) { const int32_t a = (int32_t)io(x[3], k), b = (int32_t)io(x[4], k); r.w[k] = b && !(a == INT32_MIN && b == -1) ? (uint32_t)(a / b) : 0; } val[rid] = r; break;
        case 136: for (uint32_t k = 0; k < r.n; k++) setf(k, fo(x[3], k) / fo(x[4], k)); val[rid] = r; break;
        case 137: for (uint32_t k = 0; k < r.n; k++) { const uint32_t b = io(x[4], k); r.w[k] = b ? io(x[3], k) % b : 0; } val[rid] = r; break;
        case 138: case 139: for (uint32_t k = 0; k < r.n; k++) { const int32_t a = (int32_t)io(x[3], k), b = (int32_t)io(x[4], k); int32_t q = b && !(a == INT32_MIN && b == -1) ? a % b : 0; if (o == 139 && q && ((q < 0) != (b < 0))) q += b; r.w[k] = (uint32_t)q; } val[rid] = r; break;
        case 140: case 141: for (uint32_t k = 0; k < r.n; k++) { const float a = fo(x[3], k), b = fo(x[4], k); setf(k, o == 140 ? std::fmod(a, b) : a - b * std::floor(a / b)); } val[rid] = r; break;
        case 142: for (uint32_t k = 0; k < r.n; k++) setf(k, fo(x[3], k) * fo(x[4], 0)); val[rid] = r; break;
        case 148: { const uint32_t n = ncomp(m.rtype[x[3]] ? m.rtype[x[3]] : rt); float s = 0; for (uint32_t k = 0; k < n; k++) { float p = fo(x[3], k) * fo(x[4], k); if (hz) p = h16(p); s += p; if (hz) s = h16(s); } r.n = 1; setf(0, s); val[rid] = r; break; }
        case 154: case 155: { const V &v = G(x[3]); bool a = o == 155; for (uint32_t k = 0; k < v.n; k++) a = o == 155 ? (a && v.w[k]) : (a || v.w[k]); r.n = 1; r.w[0] = a; val[rid] = r; break; }
        case 156: case 157: for (uint32_t k = 0; k < r.n; k++) { const float f = F(io(x[3], k)); tr(0x9C00u ^ U(f)); r.w[k] = o == 156 ? std::isnan(f) : std::isinf(f); } val[rid] = r; break;
        case 164: case 165: case 166: case 167: for (uint32_t k = 0; k < r.n; k++) { const bool a = io(x[3], k) != 0, b = io(x[4], k) != 0; r.w[k] = o == 164 ? a == b : o == 165 ? a != b : o == 166 ? (a || b) : (a && b); } val[rid] = r; break;
        case 168: for (uint32_t k = 0; k < r.n; k++) r.w[k] = !io(x[3], k); val[rid] = r; break;
        case 169: { const V &cnd = G(x[3]), &a = G(x[4]), &b = G(x[5]); r = a; for (uint32_t k = 0; k < r.n; k++) r.w[k] = cnd.w[cnd.n > 1 ? k : 0] ? a.w[k] : b.w[k]; val[rid] = r; break; }
        case 170: case 171: case 172: case 173: case 174: case 175: case 176: case 177: case 178: case 179:
            for (uint32_t k = 0; k < r.n; k++) {
                const uint32_t a = io(x[3], k), b = io(x[4], k); const int32_t sa = (int32_t)a, sb = (int32_t)b; tr(0x7000u ^ a); tr(0x7100u ^ b);
                bool v = false;
                switch (o) { case 170: v = a == b; break; case 171: v = a != b; break; case 172: v = a > b; break; case 173: v = sa > sb; break; case 174: v = a >= b; break;
                             case 175: v = sa >= sb; break; case 176: v = a < b; break; case 177: v = sa < sb; break; case 178: v = a <= b; break; default: v = sa <= sb; }
                r.w[k] = v;
            }
            val[rid] = r; break;
        case 180: case 181: case 182: case 183: case 184: case 185: case 186: case 187: case 188: case 189: case 190: case 191:
            for (uint32_t k = 0; k < r.n; k++) {
                const float a = F(io(x[3], k)), b = F(io(x[4], k)); tr(0x8000u ^ U(a)); tr(0x8100u ^ U(b));
                const bool un = std::isnan(a) || std::isnan(b); const bool ord = o % 2 == 0; bool v;
                switch ((o - 180) / 2) { case 0: v = a == b; break; case 1: v = a != b; break; case 2: v = a < b; break; case 3: v = a > b; break; case 4: v = a <= b; break; default: v = a >= b; }
                if (un) v = !ord;
                r.w[k] = v;
            }
            val[rid] = r; break;
        case 194: for (uint32_t k = 0; k < r.n; k++) { const uint32_t s = io(x[4], k); r.w[k] = s < 32 ? io(x[3], k) >> s : 0; } val[rid] = r; break;
        case 195: for (uint32_t k = 0; k < r.n; k++) { const uint32_t s = io(x[4], k); r.w[k] = (uint32_t)((int32_t)io(x[3], k) >> (s < 32 ? s : 31)); } val[rid] = r; break;
        case 196: for (uint32_t k = 0; k < r.n; k++) { const uint32_t s = io(x[4], k); r.w[k] = s < 32 ? io(x[3], k) << s : 0; } val[rid] = r; break;
        case 197: for (uint32_t k = 0; k < r.n; k++) r.w[k] = io(x[3], k) | io(x[4], k); val[rid] = r; break;
        case 198: for (uint32_t k = 0; k < r.n; k++) r.w[k] = io(x[3], k) ^ io(x[4], k); val[rid] = r; break;
        case 199: for (uint32_t k = 0; k < r.n; k++) r.w[k] = io(x[3], k) & io(x[4], k); val[rid] = r; break;
        case 200: for (uint32_t k = 0; k < r.n; k++) r.w[k] = ~io(x[3], k); val[rid] = r; break;
        case 201: for (uint32_t k = 0; k < r.n; k++) { const uint32_t base = io(x[3], k), ins = io(x[4], k), off = G(x[5]).w[0], cn = G(x[6]).w[0]; const uint32_t mk = cn >= 32 ? ~0u : ((1u << cn) - 1) << (off & 31); r.w[k] = (base & ~mk) | ((ins << (off & 31)) & mk); } val[rid] = r; break;
        case 202: case 203: for (uint32_t k = 0; k < r.n; k++) { const uint32_t b = io(x[3], k), off = G(x[4]).w[0] & 31, cn = G(x[5]).w[0]; if (!cn) { r.w[k] = 0; continue; } uint32_t v = cn >= 32 ? b >> off : (b >> off) & ((1u << cn) - 1); if (o == 202 && cn < 32 && (v >> (cn - 1)) & 1) v |= ~0u << cn; r.w[k] = v; } val[rid] = r; break;
        case 204: for (uint32_t k = 0; k < r.n; k++) { uint32_t v = io(x[3], k), q = 0; for (int b = 0; b < 32; b++) if (v >> b & 1) q |= 1u << (31 - b); r.w[k] = q; } val[rid] = r; break;
        case 205: for (uint32_t k = 0; k < r.n; k++) r.w[k] = (uint32_t)__builtin_popcount(io(x[3], k)); val[rid] = r; break;
        case 207: case 208: case 209: case 210: case 211: case 212: case 213: case 214: case 215: for (uint32_t k = 0; k < r.n; k++) { tr(0xD000u ^ io(x[3], k)); r.w[k] = U(0.0f); } val[rid] = r; break;
        case 227: case 229: case 230: case 232: case 233: case 234: case 235: case 236: case 237: case 238: case 239: case 240: case 241: case 242: tr(0xA7u); r.w[0] = 0; val[rid] = r; break;
        case 334: case 335: case 336: case 338: case 339: case 340: case 345: case 346: case 347: case 348: {   // subgroup: one lane
            for (uint32_t k = 4; k < c; k++) tr(0x3300u ^ G(x[k]).w[0]);
            if (o == 339) { r.n = 4; r.w[0] = G(x[4]).w[0] ? 1u : 0u; r.w[1] = r.w[2] = r.w[3] = 0; }
            else if (o == 334 || o == 335 || o == 336) { r.w[0] = o == 336 ? 1u : G(x[4]).w[0]; }
            else r = G(x[4]);
            r.n = (uint8_t)ncomp(rt); val[rid] = r; break;
        }
        case 333: r.w[0] = 1; val[rid] = r; break;
        case 12: {   // GLSL.std.450
            const uint32_t e = x[4]; const uint32_t a0 = x[5], a1 = c > 6 ? x[6] : 0, a2 = c > 7 ? x[7] : 0;
            const bool fl = isf(rt);
            auto ff = [&](uint32_t id, int k) { return fo(id, k); };
            switch (e) {
            case 1: case 2: case 3: case 8: case 9: case 10: case 13: case 14:
                for (uint32_t k = 0; k < r.n; k++) { const float v = F(io(a0, k)); tr(0x2000u ^ U(v)); float q;
                    switch (e) { case 1: q = std::round(v); break; case 2: q = std::nearbyint(v); break; case 3: q = std::trunc(v); break; case 8: q = std::floor(v); break; case 9: q = std::ceil(v); break;
                                 case 10: q = v - std::floor(v); break; case 13: q = std::sin(v); break; default: q = std::cos(v); }
                    setf(k, q); }
                break;
            case 4: for (uint32_t k = 0; k < r.n; k++) setf(k, std::fabs(ff(a0, k))); break;
            case 5: for (uint32_t k = 0; k < r.n; k++) { const int32_t v = (int32_t)io(a0, k); r.w[k] = (uint32_t)(v < 0 ? -v : v); } break;
            case 6: for (uint32_t k = 0; k < r.n; k++) { const float v = F(io(a0, k)); tr(0x2100u ^ U(v)); setf(k, v > 0 ? 1.0f : v < 0 ? -1.0f : 0.0f); } break;
            case 7: for (uint32_t k = 0; k < r.n; k++) { const int32_t v = (int32_t)io(a0, k); r.w[k] = (uint32_t)(v > 0 ? 1 : v < 0 ? -1 : 0); } break;
            case 26: for (uint32_t k = 0; k < r.n; k++) setf(k, std::pow(ff(a0, k), ff(a1, k))); break;
            case 27: for (uint32_t k = 0; k < r.n; k++) setf(k, std::exp(ff(a0, k))); break;
            case 28: for (uint32_t k = 0; k < r.n; k++) setf(k, std::log(ff(a0, k))); break;
            case 29: for (uint32_t k = 0; k < r.n; k++) setf(k, std::exp2(ff(a0, k))); break;
            case 30: for (uint32_t k = 0; k < r.n; k++) setf(k, std::log2(ff(a0, k))); break;
            case 31: for (uint32_t k = 0; k < r.n; k++) setf(k, std::sqrt(ff(a0, k))); break;
            case 32: for (uint32_t k = 0; k < r.n; k++) setf(k, 1.0f / std::sqrt(ff(a0, k))); break;
            case 37: case 79: for (uint32_t k = 0; k < r.n; k++) setf(k, std::fmin(ff(a0, k), ff(a1, k))); break;
            case 40: case 80: for (uint32_t k = 0; k < r.n; k++) setf(k, std::fmax(ff(a0, k), ff(a1, k))); break;
            case 43: case 81: for (uint32_t k = 0; k < r.n; k++) setf(k, std::fmin(std::fmax(ff(a0, k), ff(a1, k)), ff(a2, k))); break;
            case 38: for (uint32_t k = 0; k < r.n; k++) r.w[k] = std::min(io(a0, k), io(a1, k)); break;
            case 41: for (uint32_t k = 0; k < r.n; k++) r.w[k] = std::max(io(a0, k), io(a1, k)); break;
            case 39: for (uint32_t k = 0; k < r.n; k++) r.w[k] = (uint32_t)std::min((int32_t)io(a0, k), (int32_t)io(a1, k)); break;
            case 42: for (uint32_t k = 0; k < r.n; k++) r.w[k] = (uint32_t)std::max((int32_t)io(a0, k), (int32_t)io(a1, k)); break;
            case 44: for (uint32_t k = 0; k < r.n; k++) r.w[k] = std::min(std::max(io(a0, k), io(a1, k)), io(a2, k)); break;
            case 45: for (uint32_t k = 0; k < r.n; k++) r.w[k] = (uint32_t)std::min(std::max((int32_t)io(a0, k), (int32_t)io(a1, k)), (int32_t)io(a2, k)); break;
            case 46: for (uint32_t k = 0; k < r.n; k++) { const float a = ff(a0, k), b = ff(a1, k), t = ff(a2, k); setf(k, a * (1 - t) + b * t); } break;
            case 50: for (uint32_t k = 0; k < r.n; k++) setf(k, std::fma(ff(a0, k), ff(a1, k), ff(a2, k))); break;
            case 58: { const float a = F(io(a0, 0)), b = F(io(a0, 1)); tr(0x5800u ^ U(a)); tr(0x5801u ^ U(b));
                       auto hb = [](float f) -> uint32_t { const float q = h16(f); if (std::isnan(q)) return 0x7e00; uint32_t s = std::signbit(q) ? 0x8000 : 0; const float aq = std::fabs(q);
                                                          if (aq == 0) return s; if (std::isinf(aq)) return s | 0x7c00; int e2; float mm = std::frexp(aq, &e2); return s | (uint32_t)((e2 + 14) << 10) | ((uint32_t)std::nearbyint((mm * 2 - 1) * 1024) & 0x3ff); };
                       r.n = 1; r.w[0] = hb(a) | (hb(b) << 16); break; }
            case 62: { const uint32_t v = io(a0, 0); tr(0x6200u ^ v); auto hf = [](uint32_t h) -> float { const uint32_t e = (h >> 10) & 31, mm = h & 0x3ff; float f = e == 0 ? std::ldexp((float)mm, -24) : e == 31 ? (mm ? NAN : INFINITY) : std::ldexp(1.0f + mm / 1024.0f, (int)e - 15); return (h & 0x8000) ? -f : f; };
                       r.n = 2; r.w[0] = U(hf(v & 0xffff)); r.w[1] = U(hf(v >> 16)); break; }
            case 66: { float s = 0; const uint32_t n = ncomp(m.rtype[a0]); for (uint32_t k = 0; k < n; k++) s += ff(a0, k) * ff(a0, k); r.n = 1; setf(0, std::sqrt(s)); break; }
            case 69: { float s = 0; const uint32_t n = ncomp(rt); for (uint32_t k = 0; k < n; k++) s += ff(a0, k) * ff(a0, k); const float il = 1.0f / std::sqrt(s); for (uint32_t k = 0; k < n; k++) setf(k, ff(a0, k) * il); break; }
            case 73: for (uint32_t k = 0; k < r.n; k++) { const uint32_t v = io(a0, k); r.w[k] = v ? (uint32_t)__builtin_ctz(v) : ~0u; } break;
            case 74: for (uint32_t k = 0; k < r.n; k++) { int32_t v = (int32_t)io(a0, k); if (v < 0) v = ~v; r.w[k] = v ? 31u - (uint32_t)__builtin_clz((uint32_t)v) : ~0u; } break;
            case 75: for (uint32_t k = 0; k < r.n; k++) { const uint32_t v = io(a0, k); r.w[k] = v ? 31u - (uint32_t)__builtin_clz(v) : ~0u; } break;
            default: bad = true; why = "ext"; break;
            }
            (void)fl;
            val[rid] = r; break;
        }
        default: bad = true; why = "opcode"; { static thread_local char b[32]; snprintf(b, sizeof b, "opcode %u", o); why = b; } break;
        }
        if (advance) pc++;
    }
    return ret;
}

struct Outcome { bool ok = false, killed = false; uint64_t trace = 0; std::vector<std::pair<uint32_t, std::vector<float>>> outs; const char *why = ""; uint64_t steps = 0; };
static Outcome run(const Mod &m, const Inputs &inp, bool f16) {
    Run R(m, inp, f16); Outcome o;
    R.gval.assign(m.bound, V());
    for (uint32_t v : m.gvars) { V p; p.var = v; p.pty = m.var_ty[v]; R.gval[v] = p; const uint32_t sc = m.sc_of_var[v]; if (sc == 3 || sc == 6 || sc == 4) R.mem[v].assign(std::max(1u, m.ty[m.var_ty[v]].size), 0); }
    R.exec(m.entry, {});
    o.ok = !R.bad; o.why = R.why; o.killed = R.killed; o.trace = R.trace; o.steps = R.steps;
    for (uint32_t v : m.gvars) if (m.sc_of_var[v] == 3 && !m.builtin_set[v]) {
        std::vector<float> f; for (uint32_t z : R.mem[v]) f.push_back(Run::F(z)); o.outs.push_back({v, f});
    }
    return o;
}
}   // namespace interp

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
