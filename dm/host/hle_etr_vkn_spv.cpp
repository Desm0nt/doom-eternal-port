// [ETERNAL route B] The SPIR-V rewrites a module of the packs needs before our driver makes it part of a pipeline (hle_etr_vkn_rec_ops.h
// etr_vkn_spv_compute: package 2.5, hle_etr_vkn_comp.c's worker; etr_vkn_spv_graphics: package 2.3, hle_etr_vkn_draw.c's worker).
// The pure rewrites are the translator's (gfx/vulkan/engine/xbg_spirv_*.cpp, linked as they are); the order, the gates and the switches
// are those of its loader (xbg_game.cpp make_shader / xbg_game_initialize), decided here once from the same environment, marker files
// (in the parent of the shader directory) and device facts:
//   compute   [pic29 26.11] the old path's chain (compute_chain below: lone-lane for 32-lane warp idioms on a wider subgroup, the
//             lighting / keys opt-in of the exact 32-lane rewrite, DM_GFX_WARP32, the tidy-ups); fast29 had only DM_GFX_WARP32 here;
//             [wide ballot 26.11] before lone-lane: the warp-aggregated append on the FULL subgroup (xbg_spirv_wide.cpp,
//             DM_VK_NATIVE_WIDEBALLOT 1; 2 = the same plus the lone-lane twin for the GPU comparison of hle_etr_vkn_comp.c; 0 = as pic29)
//             and a workgroup of <= 32 threads that one subgroup holds whole kept raw (DM_VK_NATIVE_WGWARP 1: Switch warp = workgroup =
//             our subgroup, exact; lone-lane breaks it - the light resolve 035b70bc3c9a5591 and three more);
//   graphics  [2.3 26.11] lone-lane (subgroup idioms of 32-lane warps on a wider subgroup, a stage / operation the device lacks, every
//             geometry shader with subgroup operations: DM_GFX_LONE_WIDE, DM_GFX_GSCULL_FIX & 1) -> early fragment tests for fragment
//             shaders with stores (DM_GFX_EARLY_Z, default 1) -> position invariance (DM_GFX_INVARIANT, default 0) -> quad shuffles to
//             fine derivatives (DM_GFX_QUAD_DERIVATIVES) -> the exact tidy-ups: NaN min / max / clamp like Maxwell (DM_GFX_NAN_MINMAX,
//             DM_GFX_NAN_SAT), constant-buffer component fold (DM_GFX_LDC_FOLD), forwarded temporaries (DM_GFX_FORWARD_TEMPS), LDC row
//             canonical form (DM_GFX_LDC_CANON, default 1), Trunc dropped before float -> int (DM_GFX_F2I_NOTRUNC, default 1).
//             Adreno 740-799 keep the quad and warp32 rewrites off unless a marker file turns them on (xbg_adreno_policy.h, #141).
//             Not here: the bindless / stage-set moves (the draw's set layout is ours: hle_etr_vkn_draw.c moves the decorations itself),
//             the GS-cull test relaxations (DM_GFX_GSCULL_FIX bits 2..16: diagnostics), BDA (off), point-size stripping (a variant).
#ifdef DM_GAME_ETERNAL
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <vulkan/vulkan.h>
#include "../gfx/vulkan/engine/xbg_adreno_policy.h"
#include "../gfx/vulkan/engine/xbg_spirv_ldc.h"
#include "../gfx/vulkan/engine/xbg_spirv_lone.h"
#include "../gfx/vulkan/engine/xbg_spirv_peep.h"
#include "../gfx/vulkan/engine/xbg_spirv_quad.h"
#include "../gfx/vulkan/engine/xbg_spirv_temps.h"
#include "../gfx/vulkan/engine/xbg_spirv_warp.h"
#include "../gfx/vulkan/engine/xbg_spirv_wide.h"
#include "hle_etr_vkn_sh.h"   // [3.13] our exact patches after the chain
#include "hle_etr_vkn_mp.h"   // [4.8] RelaxedPrecision on the colour math of fragment modules, last

#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include "hle_etr_defaults.h"     // [defaults 3.12] etr_def_lighting_warp32
extern "C" const char *dm_vk_shader_directory(void) __attribute__((weak));

namespace {
struct cfg_t {
    bool warp32 = false, quad = false, ldc_fold = false, fwd = false, nan = false, nan_sat = true, canon = true, f2i = true, early_z = true, invariant = false,
         lone_wide = true;
    int gscull = 0x61; uint32_t sg_size = 32, sg_stages = 0, sg_ops = 0; bool ready = false;
    // [pic29 26.11] the compute chain of the old path (DM_VK_NATIVE_CSREWRITE: 1 = as the translator, 0 = only warp32 as fast29);
    // DM_GFX_LIGHTING_WARP32=1 / DM_GFX_WARP32_KEYS: the exact 32-lane rewrite for the light resolve 035b70bc3c9a5591 / the listed keys
    int cs = 1; bool lighting_warp32 = false; std::string warp32_keys;
    // [wide ballot 26.11] DM_VK_NATIVE_WIDEBALLOT (0 off, 1 on, 2 on + the lone-lane twin for the GPU comparison), DM_VK_NATIVE_WGWARP (1);
    // the device's smallest subgroup (VkPhysicalDeviceSubgroupSizeControlProperties on Vulkan 1.3, else subgroupSize) and vendor
    int wide = 1; bool wgwarp = true; uint32_t sg_min = 0, vendor = 0;
    // [3.13 26.11] DM_VK_NATIVE_WARP32_LIST (0 off; 1 / a = the exact warp32 rewrite for list A, the 26 modules lone-lane breaks; 2 = the
    // same + the lone-lane twin for the GPU comparison of hle_etr_vkn_comp.c); DM_VK_NATIVE_SH (0 off; 1 our exact patches of
    // hle_etr_vkn_sh.h after the chain; 2 = the same + the unpatched twin for the GPU comparison), DM_VK_NATIVE_SH_MASK (ETR_SH_* bits, 7),
    // DM_VK_NATIVE_SH_SKIP (keys left unpatched, "all" none: a per-module choice). Mask by default XOR | UNI (3): both are cheaper on
    // Turnip by tu_stats on every module they touch; ATOM (4) off: it adds 15..70 instructions a site for less atomic contention, which
    // only a phone A/B can price (DM_VK_NATIVE_SH_MASK=7 against 3; the two modules where tu_stats shows fewer instructions only stopped
    // being unrolled - Loops 1 -> 2 - not a proof)
    int w32list = 0, sh = 1; uint32_t sh_mask = ETR_SH_XOR | ETR_SH_UNI; bool sh_mask_set = false; std::string sh_skip;
    // [4.8 29.11] DM_VK_NATIVE_MEDIUMP (hle_etr_vkn_mp.h): 0 off (the module byte for byte as before); 1 the colour-only math of the fragment
    // modules on the allow list (hle_etr_vkn_mp_allow.inc: the host interpreter found no visible difference - owner 29.11: not 1:1, no
    // NaN / inf, no large error; the key AND the bundle's SPIR-V size must match); 2 census only (both analyses counted, nothing changed);
    // 3 only what the error bound proves (in this pack: nothing - the census says why); 4 the ceiling: every module, no list (diagnostic
    // A/B of the gain, the picture may differ). DM_VK_NATIVE_MEDIUMP_ISLAND (4): the smallest 16-bit island; _SKIP: keys left whole.
    int mp = 1, mp_island = 4; std::string mp_skip;
};
cfg_t g_cfg; std::mutex g_mu; std::atomic<bool> g_ready{false};
// [3.13 26.11] list A of the wide-ballot inventory (plan 7а): the 26 compute modules lone-lane breaks (neighbour exchange xor 1 / 8 of the
// compute post-process, rain, water volume, outlines; the per-warp counters of tilerasterresolve*bins64; masks as data) - the exact warp32
// rewrite proven on the PC (20 / 20); under it every exchange of these is the SHFL.BFLY helper, which ETR_SH_XOR turns into one shfl.
const char *const k_list_a = "121a68b4aa878577,1f7b733f0f189ecb,20c47bd0b277d3e7,336483f235c1167e,383d6cffc1d93003,46a14cad9161d9a5,53b651a18d5e03e3,"
                             "729ddfaaf941cedd,7763f377752a4102,7b74502d1aeae5cd,81e12ee063e37644,97c5c7be3a67948b,b1014bb3ab129adf,b9002060a46369c6,"
                             "cc089a7df4e584f4,e6043c564798606d,f2229f0aa426f8f4,f7baf479abecf8c7,fcf1847fdfa23fcc,068b148298fa2236,42741938105df942,"
                             "b190c6bf3fb119a4,d2bd21b92d49e2f9,da36ebc21902b9fb,0513ab9aeab0bad0,ae48d13c9716debb";
// [3.13] the census of our patches (modules of the primary chain only; the twins are not counted)
std::atomic<uint64_t> g_sh_mods{0}, g_sh_xor{0}, g_sh_uni{0}, g_sh_dyn{0}, g_sh_atom{0}, g_sh_left{0}, g_sh_skipped{0}, g_w32_list{0}, g_sh_flow{0};   // [4.2 28.11] g_sh_flow: leader shuffles proven by the control flow
bool marker(const std::string &base, const char *name, int *c) {
    if (base.empty()) return false;
    FILE *q = fopen((base + name).c_str(), "rb"); if (!q) return false;
    *c = fgetc(q); fclose(q); return true;
}
void init() {
    cfg_t c;
    std::string base; if (dm_vk_shader_directory && dm_vk_shader_directory()) { base = dm_vk_shader_directory(); const size_t cut = base.find_last_of('/'); base = cut == std::string::npos ? std::string() : base.substr(0, cut); }
    const vkn_dev *d = vkn_device();
    bool fault = false;
    if (d) {
        // [4.1 27.11] the rewrites' fault rule of the REAL driver class (vkn_policy_rewrite_fault; the old name rule when the policy is not linked)
        fault = etr_vkn_pol_info && etr_vkn_pol_info()->resolved ? etr_vkn_pol_info()->rewrite_fault != 0 : xbg_adreno_rewrites_fault(d->props.vendorID, d->props.deviceName);
        VkPhysicalDeviceSubgroupProperties sg; memset(&sg, 0, sizeof sg); sg.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES;
        VkPhysicalDeviceProperties2 p2; memset(&p2, 0, sizeof p2); p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; p2.pNext = &sg;
        vkGetPhysicalDeviceProperties2(d->phys, &p2);
        c.sg_size = sg.subgroupSize ? sg.subgroupSize : 32; c.sg_stages = sg.supportedStages; c.sg_ops = sg.supportedOperations;
        c.vendor = d->props.vendorID; c.sg_min = c.sg_size;
        if (d->props.apiVersion >= VK_API_VERSION_1_3) {   // [wide ballot] the smallest subgroup a dispatch may get (Turnip 64 of 128)
            VkPhysicalDeviceSubgroupSizeControlProperties sc; memset(&sc, 0, sizeof sc); sc.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES;
            VkPhysicalDeviceProperties2 q2; memset(&q2, 0, sizeof q2); q2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2; q2.pNext = &sc;
            vkGetPhysicalDeviceProperties2(d->phys, &q2);
            if (sc.minSubgroupSize && sc.minSubgroupSize <= c.sg_size) c.sg_min = sc.minSubgroupSize;
        }
    }
    int m = 0; bool have;
    have = marker(base, "/gfx-quad-derivatives", &m); c.quad = xbg_adreno_rewrite_option(have, m, getenv("DM_GFX_QUAD_DERIVATIVES"), fault);
    have = marker(base, "/gfx-warp32", &m); c.warp32 = xbg_adreno_rewrite_option(have, m, getenv("DM_GFX_WARP32"), fault);
    auto off = [&](const char *mk, const char *env) { int k = 0; if (marker(base, mk, &k)) return k != '0'; const char *e = getenv(env); return e ? atoi(e) != 0 : false; };
    auto on = [&](const char *mk, const char *env) { int k = 0; if (marker(base, mk, &k)) return k != '0'; const char *e = getenv(env); return e ? atoi(e) != 0 : true; };
    c.ldc_fold = off("/gfx-ldc-fold", "DM_GFX_LDC_FOLD"); c.fwd = off("/gfx-forward-temps", "DM_GFX_FORWARD_TEMPS"); c.nan = off("/gfx-nan-minmax", "DM_GFX_NAN_MINMAX");
    c.canon = on("/gfx-ldc-canon", "DM_GFX_LDC_CANON"); c.f2i = on("/gfx-f2i-notrunc", "DM_GFX_F2I_NOTRUNC");
    { const char *e = getenv("DM_GFX_NAN_SAT"); c.nan_sat = e ? atoi(e) != 0 : true; }
    { const char *e = getenv("DM_GFX_EARLY_Z"); c.early_z = e ? atoi(e) != 0 : true; }
    { const char *e = getenv("DM_GFX_INVARIANT"); c.invariant = e ? atoi(e) != 0 : false; }
    { const char *e = getenv("DM_GFX_LONE_WIDE"); c.lone_wide = !(e && *e == '0'); }
    { const char *e = getenv("DM_GFX_GSCULL_FIX"); c.gscull = e ? int(strtol(e, nullptr, 0)) : 0x61; }
    { const char *e = getenv("DM_VK_NATIVE_CSREWRITE"); c.cs = e && *e ? atoi(e) : 1; }
    c.lighting_warp32 = etr_def_lighting_warp32(getenv("DM_GFX_LIGHTING_WARP32")) != 0;   // [defaults 3.12] unset = 1 (=1 in every run), =0 off
    { const char *e = getenv("DM_GFX_WARP32_KEYS"); c.warp32_keys = e ? e : ""; }
    // [4.2 28.11] 3 (default) = the wide rewrite + its leader shuffles proven uniform over the control flow (ETR_SH_UNI_FLOW of
    // hle_etr_vkn_sh_spv.cpp: no run-time test, no shuffle kept); 2 = the same + the lone-lane twin for the GPU comparison; 1 = the wide
    // rewrite as on 26.11 (the text proof, the rest behind the run-time test); 0 = off (lone-lane).
    c.wide = etr_vkn_pol_int(VKN_RB_WIDEBALLOT, "DM_VK_NATIVE_WIDEBALLOT", 3);   // [4.1] the table's default
    if (c.wide < 0 || c.wide > 3) c.wide = 3;
    { const char *e = getenv("DM_VK_NATIVE_WGWARP"); c.wgwarp = !(e && *e == '0'); }
    { const char *e = getenv("DM_VK_NATIVE_WARP32_LIST"); c.w32list = !e || !*e ? etr_vkn_pol_defv(VKN_RB_WARP32_LIST, 0) : (*e == 'a' || *e == 'A') ? 1 : atoi(e);   // [3.13]
      // [4.1 27.11] warp32 is exact only at a width that is a multiple of 32: off where the (model) subgroup is narrower (Mali 16), even when set
      const uint32_t sw = etr_vkn_pol_subgroup ? etr_vkn_pol_subgroup() : 0; if (c.w32list && sw && sw < 32) c.w32list = 0;
      etr_vkn_pol_notev(VKN_RB_WARP32_LIST, c.w32list, e && *e); }
    c.sh = etr_vkn_pol_int(VKN_RB_SH, "DM_VK_NATIVE_SH", 1);   // [4.1] the table's default
    { const char *e = getenv("DM_VK_NATIVE_SH_MASK"); if (e && *e) { c.sh_mask = uint32_t(strtoul(e, nullptr, 0)) & ETR_SH_ALL; c.sh_mask_set = true; } }
    { const char *e = getenv("DM_VK_NATIVE_SH_SKIP"); c.sh_skip = e ? e : ""; }
    c.mp = etr_vkn_pol_int(VKN_RB_MEDIUMP, "DM_VK_NATIVE_MEDIUMP", 1); if (c.mp < 0 || c.mp > 4) c.mp = 1;   // [4.8] the table's default
    { const char *e = getenv("DM_VK_NATIVE_MEDIUMP_ISLAND"); c.mp_island = e && *e ? atoi(e) : 4; if (c.mp_island < 1) c.mp_island = 1; }
    { const char *e = getenv("DM_VK_NATIVE_MEDIUMP_SKIP"); c.mp_skip = e ? e : ""; }
    c.ready = d != nullptr;
    g_cfg = c;
}
// decided once the device exists (before: the environment's defaults, decided again at the next call)
const cfg_t &cfg() {
    if (g_ready.load(std::memory_order_acquire)) return g_cfg;
    std::lock_guard<std::mutex> l(g_mu);
    if (!g_ready.load(std::memory_order_relaxed)) { init(); if (g_cfg.ready) g_ready.store(true, std::memory_order_release); }
    return g_cfg;
}

// xbg_game.cpp nan_minmax_swap: GLSL.std.450 FMin / FMax / FClamp -> NMin / NMax / NClamp (FClamp(x, 0, 1) kept with nan_sat)
size_t nan_swap(std::vector<uint32_t> &w, bool sat) {
    uint32_t glsl = 0; size_t k = 0; std::unordered_map<uint32_t, uint32_t> fconst;
    for (size_t i = 5; i < w.size();) {
        const uint32_t op = w[i] & 0xffffu, n = w[i] >> 16; if (!n || i + n > w.size()) break;
        if (sat && op == 43 && n == 4) fconst[w[i + 2]] = w[i + 3];
        if (op == 11 && n >= 5 && !memcmp(&w[i + 2], "GLSL.std.450", 13)) glsl = w[i + 1];
        else if (op == 12 && n >= 5 && glsl && w[i + 3] == glsl) {
            uint32_t &e = w[i + 4];
            if (e == 43 && sat && n >= 8) { auto lo = fconst.find(w[i + 6]), hi = fconst.find(w[i + 7]); if (lo != fconst.end() && hi != fconst.end() && lo->second == 0u && hi->second == 0x3f800000u) { i += n; continue; } }
            if (e == 37) { e = 79; ++k; } else if (e == 40) { e = 80; ++k; } else if (e == 43) { e = 81; ++k; }
        }
        i += n;
    }
    return k;
}
// xbg_game.cpp early_tests_rewrite: EarlyFragmentTests for a fragment shader with stores, no discard / demote / FragDepth
bool early_tests(std::vector<uint32_t> &w) {
    bool effects = false, blocked = false, has_mode = false; uint32_t entry = 0; size_t insert = 0;
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 65535; if (!n || i + n > w.size()) return false;
        if (op == 15 && n >= 3 && !entry) { entry = w[i + 2]; insert = i + n; }
        else if (op == 16 && n >= 3) { insert = i + n; if (w[i + 2] == 9) has_mode = true; if (w[i + 2] == 12 || w[i + 2] == 14 || w[i + 2] == 15) blocked = true; }
        else if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 22) blocked = true;
        else if (op == 252 || op == 4416 || op == 5380) blocked = true;
        else if (op == 99 || (op >= 227 && op <= 242)) effects = true;
        i += n;
    }
    if (!entry || !insert || has_mode || blocked || !effects) return false;
    const uint32_t ins[3] = {(3u << 16) | 16u, entry, 9u}; w.insert(w.begin() + ptrdiff_t(insert), ins, ins + 3);
    return true;
}
// xbg_game.cpp invariant_rewrite: Invariant on Position, NoContraction on float arithmetic (vertex pipeline)
bool invariant(std::vector<uint32_t> &w) {
    std::vector<uint32_t> add; size_t insert = 0;
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 65535; if (!n || i + n > w.size()) return false;
        if (op == 71 || op == 72) {
            insert = i + n;
            if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 0) { add.push_back((3u << 16) | 71u); add.push_back(w[i + 1]); add.push_back(18u); }
            if (op == 72 && n >= 5 && w[i + 3] == 11 && w[i + 4] == 0) { add.push_back((4u << 16) | 72u); add.push_back(w[i + 1]); add.push_back(w[i + 2]); add.push_back(18u); }
        } else if (op == 127 || op == 129 || op == 131 || op == 133 || op == 136 || op == 141 || op == 142 || op == 143 || op == 144 || op == 145 || op == 146 || op == 148) {
            if (n >= 3) { add.push_back((3u << 16) | 71u); add.push_back(w[i + 2]); add.push_back(42u); }
        } else if (op == 12 && n >= 5 && w[i + 4] == 50) { add.push_back((3u << 16) | 71u); add.push_back(w[i + 2]); add.push_back(42u); }
        i += n;
    }
    if (!insert || add.empty()) return false;
    w.insert(w.begin() + ptrdiff_t(insert), add.begin(), add.end());
    return true;
}
// xbg_game.cpp lone_rewrite's gate for a graphics stage (translator numbering 0 VS .. 4 FS = the VkShaderStageFlags bit)
bool lone_needed(const std::vector<uint32_t> &w, uint32_t stage, const cfg_t &c) {
    bool ops = false; uint32_t groups = 0;
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 65535; if (!n || i + n > w.size()) return false;
        if (op >= 333 && op <= 366) ops = true;
        if (op == 17 && n >= 2 && w[i + 1] >= 61 && w[i + 1] <= 66) groups |= 1u << (w[i + 1] - 61);
        i += n;
    }
    if (!ops && !groups) return false;
    const bool gs_warp = stage == 3 && (c.gscull & 1), wide = c.lone_wide && c.sg_size > 32;
    return gs_warp || wide || !(c.sg_stages & (1u << stage)) || (c.sg_ops & groups) != groups;
}
uint32_t *give(const std::vector<uint32_t> &v) {
    uint32_t *p = static_cast<uint32_t *>(malloc(v.size() * 4)); if (p) memcpy(p, v.data(), v.size() * 4); return p;
}
// the subgroup use of a module: any GroupNonUniform* instruction, the GroupNonUniform* capabilities (bits of VkSubgroupFeatureFlags)
void subgroup_use(const std::vector<uint32_t> &w, bool *ops, uint32_t *groups) {
    *ops = false; *groups = 0;
    for (size_t i = 5; i < w.size();) {
        const uint32_t n = w[i] >> 16, op = w[i] & 65535; if (!n || i + n > w.size()) return;
        if (op >= 333 && op <= 366) *ops = true;
        if (op == 17 && n >= 2 && w[i + 1] >= 61 && w[i + 1] <= 66) *groups |= 1u << (w[i + 1] - 61);
        i += n;
    }
}
// the tidy-ups of every stage (xbg_game.cpp tidy_rewrite, after the warp rewrites): bits 16 NaN, 32 ldc fold, 64 forwarded temps, 128 ldc
// canon, 256 f2i
uint32_t tidy(std::vector<uint32_t> &words, const cfg_t &c) {
    std::vector<uint32_t> o; uint32_t a = 0;
    if (c.nan && nan_swap(words, c.nan_sat)) a |= 16;
    if (c.ldc_fold) { o.clear(); if (xbg_spirv_ldc_fold(words.data(), words.size(), o)) { words.swap(o); a |= 32; } }
    if (c.fwd) { o.clear(); if (xbg_spirv_forward_temps(words.data(), words.size(), o)) { words.swap(o); a |= 64; } }
    if (c.canon) { o.clear(); size_t m = 0; if (xbg_spirv_ldc_canon(words.data(), words.size(), o, &m)) { words.swap(o); a |= 128; } }
    if (c.f2i) { o.clear(); if (xbg_spirv_f2i_notrunc(words.data(), words.size(), o)) { words.swap(o); a |= 256; } }
    return a;
}
// [pic29 26.11] The compute chain of the old path's module loader (xbg_game.cpp load_shader for stage 5: lone_rewrite -> warp_rewrite ->
// tidy_rewrite), on our compute modules. fast29 ran only warp32 here, which the Adreno 740-799 policy turns off: every compute module with
// Maxwell 32-lane warp idioms (ballot word 0, lane = SubgroupLocalInvocationId; Eternal has 62: the light grid / cluster / decal binning
// lists, warp-aggregated appends) ran raw on Turnip's 128-lane subgroups, lanes 32+ lost their ballot bits and list entries. The old path
// gives them the lone-lane form (DM_GFX_LONE_WIDE, default on) and, with DM_GFX_LIGHTING_WARP32=1 (the owner's env), the exact warp32
// form to the light resolve 035b70bc3c9a5591 (and to DM_GFX_WARP32_KEYS). Bits: 1 lone-lane, 2 warp32 (DM_GFX_WARP32), 4 warp32 by the
// lighting / keys opt-in, then the tidy bits.
// [wide ballot 26.11] Before the opt-in and lone-lane: 8 = the warp-aggregated append on the full subgroup (xbg_spirv_wide.cpp; every width
// but 32, where the raw module is already exact), 512 = a workgroup of <= 32 threads kept raw where one subgroup holds it whole (Qualcomm,
// smallest subgroup >= the workgroup: the Switch warp IS the workgroup, so every warp operation on word 0 answers as on the Switch; lone-lane
// would break its workgroup-wide list - 035b70bc3c9a5591 resolve32, 9bb3b53d90d2c70f, d00a449f72f27fb9, 61d8f66d7359d59b). With the wide
// rewrite on, a subgroup narrower than 32 (Mali 16: a Maxwell warp is two subgroups there) gets lone-lane for the rest, not the raw module.
uint32_t compute_chain(std::vector<uint32_t> &words, const cfg_t &c, uint64_t key, uint32_t sg) {
    uint32_t a = 0; std::vector<uint32_t> o;
    if (words.size() < 5) return 0;
    if (c.cs == 0) {   // fast29: the warp32 rewrite alone
        if (c.warp32 && sg > 32 && xbg_spirv_warp32(words.data(), words.size(), sg, o) && !o.empty()) { words.swap(o); a |= 2; }
        return a;
    }
    bool ops = false; uint32_t groups = 0; subgroup_use(words, &ops, &groups);
    const bool native_ok = (c.sg_stages & VK_SHADER_STAGE_COMPUTE_BIT) && (c.sg_ops & groups) == groups;
    bool done = false;
    if (ops || groups) {
        char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
        const bool by_list = c.w32list && strstr(k_list_a, hex) != nullptr;   // [3.13] DM_VK_NATIVE_WARP32_LIST
        const bool key_opt = by_list || (!c.warp32_keys.empty() && (c.warp32_keys == "all" || c.warp32_keys.find(hex) != std::string::npos));
        if (c.wide && sg != 32 && native_ok && !c.warp32) {   // [wide ballot 26.11] first: exact on any width and the cheapest (also before KEYS=all)
            o.clear(); xbg_spirv_wide_stats ws;
            if (xbg_spirv_wide_ballot(words.data(), words.size(), o, &ws) && !o.empty()) { words.swap(o); a |= 8; done = true; }
        }
        if (!done && (c.lighting_warp32 || key_opt) && !c.warp32 && sg > 32 && (key_opt || key == 0x035b70bc3c9a5591ull) && native_ok) {
            o.clear();
            if (xbg_spirv_warp32(words.data(), words.size(), sg, o) && !o.empty()) { words.swap(o); a |= 4 | (by_list ? 2048u : 0u); done = true; }
        }
        if (!done && c.wgwarp && c.wide && sg > 32 && native_ok && !c.warp32 && c.vendor == 0x5143) {   // [wide ballot 26.11] workgroup = warp = subgroup
            const uint32_t wg = xbg_spirv_workgroup_threads(words.data(), words.size());
            if (wg && wg <= 32 && wg <= c.sg_min) { a |= 512; done = true; }
        }
        if (!done) {
            const bool wide = c.lone_wide && sg > 32 && !c.warp32;
            const bool narrow = c.wide && sg < 32;   // [wide ballot 26.11] a Maxwell warp spans subgroups: lone-lane, not raw
            if (wide || narrow || !native_ok) { o.clear(); if (xbg_spirv_lone_lane(words.data(), words.size(), o) && !o.empty()) { words.swap(o); a |= 1; } }
        }
    }
    if (!(a & 4) && c.warp32 && sg > 32) { o.clear(); if (xbg_spirv_warp32(words.data(), words.size(), sg, o) && !o.empty()) { words.swap(o); a |= 2; } }
    return a | tidy(words, c);
}
// [3.13 26.11] our exact patches (hle_etr_vkn_sh_spv.cpp) after the chain: DM_VK_NATIVE_SH >= 1, the mask, not a skipped key, the
// device's subgroup operations. true = changed.
bool apply_sh(std::vector<uint32_t> &words, const cfg_t &c, uint64_t key, etr_vkn_sh_stats *s, uint32_t chain = 0) {
    memset(s, 0, sizeof *s);
    if (c.sh <= 0 || !c.sh_mask || c.sh_skip == "all" || words.size() < 5) return false;
    if (!c.sh_skip.empty()) { char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key); if (c.sh_skip.find(hex) != std::string::npos) { g_sh_skipped.fetch_add(1, std::memory_order_relaxed); return false; } }
    uint32_t mask = c.sh_mask;
    if ((chain & 8) && c.wide >= 2 && (mask & ETR_SH_UNI)) mask |= ETR_SH_UNI_FLOW;   // [4.2 28.11] DM_VK_NATIVE_WIDEBALLOT=3 / 2: the modules made wide
    uint32_t *o = nullptr; const size_t k = etr_vkn_sh_rewrite(words.data(), words.size(), mask, c.sg_ops, s, &o);
    if (!k || !o) { free(o); return false; }
    words.assign(o, o + k); free(o);
    return true;
}
}   // namespace

// [pic29 26.11] the compute chain above; applied = its bits (0 = unchanged, *out NULL), n = *out (malloc'ed) holds the n rewritten words
extern "C" size_t etr_vkn_spv_compute_key(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t *applied, uint32_t **out) {
    *out = nullptr; if (applied) *applied = 0;
    if (!w || n < 5) return 0;
    std::vector<uint32_t> words(w, w + n);
    const cfg_t &c = cfg();
    uint32_t a = compute_chain(words, c, key, subgroup_size);
    if (a & 2048) g_w32_list.fetch_add(1, std::memory_order_relaxed);
    etr_vkn_sh_stats s; memset(&s, 0, sizeof s);
    if (apply_sh(words, c, key, &s, a)) a |= 1024;
    g_sh_flow.fetch_add(s.uni_flow, std::memory_order_relaxed);   // [4.2 28.11]
    if (s.xor_fold || s.uni_fold || s.uni_dyn || s.atom_agg) g_sh_mods.fetch_add(1, std::memory_order_relaxed);
    g_sh_xor.fetch_add(s.xor_fold, std::memory_order_relaxed); g_sh_uni.fetch_add(s.uni_fold, std::memory_order_relaxed);
    g_sh_dyn.fetch_add(s.uni_dyn, std::memory_order_relaxed); g_sh_atom.fetch_add(s.atom_agg, std::memory_order_relaxed);
    g_sh_left.fetch_add(s.shfl_left, std::memory_order_relaxed);
    if (applied) *applied = a;
    if (!a) return 0;
    uint32_t *p = give(words); if (!p) return 0;
    *out = p;
    return words.size();
}
extern "C" int etr_vkn_spv_cs_mode(void) { return cfg().cs; }
// [3.13 26.11] which twin a module gets for the GPU comparison of hle_etr_vkn_comp.c (by the bits of etr_vkn_spv_compute_key): 2 = warp32 by
// list A against lone-lane (DM_VK_NATIVE_WARP32_LIST=2), 3 = our patches against the unpatched chain (DM_VK_NATIVE_SH=2), 1 = the wide
// ballot against lone-lane (DM_VK_NATIVE_WIDEBALLOT=2); 0 = none. One twin a module, in this order.
extern "C" int etr_vkn_spv_twin_kind(uint32_t applied) {
    const cfg_t &c = cfg();
    if (c.w32list == 2 && (applied & 2048)) return 2;
    if (c.sh == 2 && (applied & 1024)) return 3;
    if (c.cs && c.wide == 2 && (applied & 8)) return 1;
    return 0;
}
extern "C" int etr_vkn_spv_verify_any(void) { const cfg_t &c = cfg(); return c.w32list == 2 || c.sh == 2 || (c.cs && c.wide == 2); }
extern "C" size_t etr_vkn_spv_compute_twin_kind(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, int kind, uint32_t **out) {
    *out = nullptr;
    if (!w || n < 5 || kind < 1 || kind > 3) return 0;
    cfg_t c = cfg();
    if (kind == 1) { c.wide = 0; c.wgwarp = false; }
    if (kind == 2) c.w32list = 0;   // the same module as today (lone-lane), our patches on it as on the real one
    std::vector<uint32_t> words(w, w + n);
    uint32_t a = compute_chain(words, c, key, subgroup_size);
    etr_vkn_sh_stats s;
    if (kind != 3 && apply_sh(words, c, key, &s, a)) a |= 1024;   // kind 3: the chain without our patches
    if (!a) return 0;
    uint32_t *p = give(words); if (!p) return 0;
    *out = p;
    return words.size();
}
extern "C" int etr_vkn_spv_sh_mode(void) { return cfg().sh; }
extern "C" int etr_vkn_spv_w32list_mode(void) { return cfg().w32list; }
extern "C" int etr_vkn_spv_sh_report(char *b, size_t n) {
    const cfg_t &c = cfg();
    return snprintf(b, n, "DM_VK_NATIVE_SH=%d (mask %#x%s%s): compute modules patched %llu - exchanges as one shfl (SHFL.BFLY -> ShuffleXor) %llu, "
                    "uniform-lane shuffles as an OR %llu (of them by the control flow [4.2, DM_VK_NATIVE_WIDEBALLOT=3] %llu) + with the run-time test %llu, atomics aggregated on the subgroup %llu; shuffles left %llu; "
                    "DM_VK_NATIVE_WARP32_LIST=%d: modules on warp32 by list A %llu",
                    c.sh, c.sh_mask, c.sh_skip.empty() ? "" : ", skip ", c.sh_skip.c_str(), (unsigned long long)g_sh_mods.load(), (unsigned long long)g_sh_xor.load(),
                    (unsigned long long)g_sh_uni.load(), (unsigned long long)g_sh_flow.load(), (unsigned long long)g_sh_dyn.load(), (unsigned long long)g_sh_atom.load(), (unsigned long long)g_sh_left.load(),
                    c.w32list, (unsigned long long)g_w32_list.load());
}
extern "C" size_t etr_vkn_spv_compute_twin_kind(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, int kind, uint32_t **out);
// [wide ballot 26.11] DM_VK_NATIVE_WIDEBALLOT as decided (0 / 1 / 2) and the twin of a module the chain made wide: the same chain with the wide
// rewrite and the workgroup = warp rule off (today's lone-lane form), for the GPU comparison of DM_VK_NATIVE_WIDEBALLOT=2. 0 = no twin.
extern "C" int etr_vkn_spv_wide_mode(void) { const cfg_t &c = cfg(); return c.cs ? c.wide : 0; }
extern "C" size_t etr_vkn_spv_compute_twin(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t **out) {
    *out = nullptr;
    if (!w || n < 5) return 0;
    return etr_vkn_spv_compute_twin_kind(w, n, subgroup_size, key, 1, out);   // [3.13] (our patches on the twin as on the real module)
}
// host tests: the decided switches and device facts without a device (dm/host/tests/etr_vkn_spv_test.cpp)
extern "C" void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on) {
    std::lock_guard<std::mutex> l(g_mu);
    cfg_t c; c.sg_size = sg_size; c.sg_stages = sg_stages; c.sg_ops = sg_ops; c.warp32 = warp32 != 0; c.lone_wide = lone_wide != 0; c.lighting_warp32 = lighting_warp32 != 0;
    c.warp32_keys = keys ? keys : ""; c.cs = cs; c.nan = c.ldc_fold = c.fwd = tidy_on != 0; c.canon = c.f2i = tidy_on != 0; c.ready = true;
    c.wide = 0; c.wgwarp = false; c.sg_min = sg_size;   // (the pic29 tests: the chain as pic29; etr_vkn_spv_test_wide turns the wide parts on)
    c.sh = 0; c.w32list = 0;   // [3.13] (etr_vkn_spv_test_sh turns them on)
    c.mp = 0;   // [4.8] (etr_vkn_spv_test_mp turns it on)
    g_cfg = c; g_ready.store(true, std::memory_order_release);
}
// [3.13 26.11] host tests: DM_VK_NATIVE_SH / _SH_MASK / _SH_SKIP / DM_VK_NATIVE_WARP32_LIST on top of etr_vkn_spv_test_cfg
extern "C" void etr_vkn_spv_test_sh(int sh, uint32_t mask, const char *skip, int w32list) {
    std::lock_guard<std::mutex> l(g_mu);
    g_cfg.sh = sh; g_cfg.sh_mask = mask; g_cfg.sh_mask_set = true; g_cfg.sh_skip = skip ? skip : ""; g_cfg.w32list = w32list;
}
// [4.8 29.11] host tests: DM_VK_NATIVE_MEDIUMP / _ISLAND on top of etr_vkn_spv_test_cfg
extern "C" void etr_vkn_spv_test_mp(int mp, int island) {
    std::lock_guard<std::mutex> l(g_mu);
    g_cfg.mp = mp; g_cfg.mp_island = island > 0 ? island : 4;
}
// [wide ballot 26.11] host tests: DM_VK_NATIVE_WIDEBALLOT / DM_VK_NATIVE_WGWARP, the smallest subgroup and the vendor on top of etr_vkn_spv_test_cfg
extern "C" void etr_vkn_spv_test_wide(int wide, int wgwarp, uint32_t sg_min, uint32_t vendor) {
    std::lock_guard<std::mutex> l(g_mu);
    g_cfg.wide = wide; g_cfg.wgwarp = wgwarp != 0; g_cfg.sg_min = sg_min; g_cfg.vendor = vendor;
}

extern "C" size_t etr_vkn_spv_compute(const uint32_t *w, size_t n, uint32_t subgroup_size, uint32_t **out) {
    *out = nullptr;
    const bool warp32 = cfg().warp32;   // [2.3] the translator's policy (marker, Adreno 740-799 off, DM_GFX_WARP32)
    if (!warp32 || subgroup_size <= 32 || !w || n < 5) return 0;
    std::vector<uint32_t> o;
    if (!xbg_spirv_warp32(w, n, subgroup_size, o) || o.empty()) return 0;
    uint32_t *p = give(o);
    if (!p) return 0;
    *out = p;
    return o.size();
}

namespace {
// [4.8 29.11] RelaxedPrecision on the colour math (hle_etr_vkn_mp_spv.cpp), the last rewrite of a fragment module. The allow list:
// key, bundle SPIR-V bytes (the pack the interpreter judged: work/shaders-live65k), sorted by key.
struct mp_allow_t { uint64_t key; uint32_t bytes; };
#include "hle_etr_vkn_mp_allow.inc"
std::atomic<uint64_t> g_mp_seen{0}, g_mp_listed{0}, g_mp_bytes{0}, g_mp_mods{0}, g_mp_ops{0}, g_mp_fops{0}, g_mp_precise{0}, g_mp_islands{0}, g_mp_conv{0},
                      g_mp_skip_key{0}, g_mp_c_wide{0}, g_mp_c_list{0}, g_mp_c_proven{0}, g_mp_kind[ETR_MP_K_N];
int mp_listed(uint64_t key, uint32_t bytes) {   // 1 listed, 0 not, -1 listed with another size (another pack)
    const size_t n = sizeof k_mp_allow / sizeof k_mp_allow[0];
    size_t lo = 0, hi = n;
    while (lo < hi) { const size_t m = (lo + hi) / 2; if (k_mp_allow[m].key < key) lo = m + 1; else hi = m; }
    int seen = 0;   // (a key judged in two packs is listed twice, once per bundle size)
    for (; lo < n && k_mp_allow[lo].key == key; lo++) { if (k_mp_allow[lo].bytes == bytes) return 1; seen = 1; }
    return seen ? -1 : 0;
}
bool apply_mp(std::vector<uint32_t> &words, const cfg_t &c, uint64_t key, uint32_t bytes) {
    if (c.mp <= 0 || words.size() < 5) return false;
    g_mp_seen.fetch_add(1, std::memory_order_relaxed);
    char hex[17]; snprintf(hex, sizeof hex, "%016llx", (unsigned long long)key);
    if (!c.mp_skip.empty() && c.mp_skip.find(hex) != std::string::npos) { g_mp_skip_key.fetch_add(1, std::memory_order_relaxed); return false; }
    const int li = key ? mp_listed(key, bytes) : 0;
    if (li > 0) g_mp_listed.fetch_add(1, std::memory_order_relaxed); else if (li < 0) g_mp_bytes.fetch_add(1, std::memory_order_relaxed);
    etr_vkn_mp_cfg mc; memset(&mc, 0, sizeof mc); mc.tex = ETR_MP_TEX_HALF; mc.min_island = c.mp_island; mc.ftz = 1;
    if (c.mp == 2) {   // census: what =1 / =4 / =3 would mark, the module unchanged
        etr_vkn_mp_stats w, p; mc.wide = 1; etr_vkn_mp_rewrite(words.data(), words.size(), &mc, 0, &w, nullptr);
        mc.wide = 0; etr_vkn_mp_rewrite(words.data(), words.size(), &mc, 0, &p, nullptr);
        g_mp_c_wide.fetch_add(w.marked, std::memory_order_relaxed); g_mp_c_proven.fetch_add(p.marked, std::memory_order_relaxed);
        if (li > 0) g_mp_c_list.fetch_add(w.marked, std::memory_order_relaxed);
        g_mp_fops.fetch_add(w.fops, std::memory_order_relaxed); g_mp_precise.fetch_add(w.precise, std::memory_order_relaxed);
        for (int k = 0; k < ETR_MP_K_N; k++) g_mp_kind[k].fetch_add(li > 0 ? w.kind[k] : 0, std::memory_order_relaxed);
        return false;
    }
    if (c.mp == 1 && li <= 0) return false;
    mc.wide = c.mp != 3;
    etr_vkn_mp_stats st; uint32_t *o = nullptr;
    const size_t k = etr_vkn_mp_rewrite(words.data(), words.size(), &mc, 1, &st, &o);
    g_mp_fops.fetch_add(st.fops, std::memory_order_relaxed); g_mp_precise.fetch_add(st.precise, std::memory_order_relaxed);
    if (!k || !o) { free(o); return false; }
    words.assign(o, o + k); free(o);
    g_mp_mods.fetch_add(1, std::memory_order_relaxed); g_mp_ops.fetch_add(st.marked, std::memory_order_relaxed);
    g_mp_islands.fetch_add(st.islands, std::memory_order_relaxed); g_mp_conv.fetch_add(st.conv, std::memory_order_relaxed);
    for (int q = 0; q < ETR_MP_K_N; q++) g_mp_kind[q].fetch_add(st.kind[q], std::memory_order_relaxed);
    return true;
}
}   // namespace
extern "C" int etr_vkn_spv_mp_mode(void) { return cfg().mp; }
extern "C" int etr_vkn_spv_mp_report(char *b, size_t n) {
    const cfg_t &c = cfg(); char kinds[256]; size_t q = 0; kinds[0] = 0;
    for (int k = 0; k < ETR_MP_K_N && q < sizeof kinds; k++) q += (size_t)snprintf(kinds + q, sizeof kinds - q, "%s%s %llu", k ? ", " : "", etr_vkn_mp_kind_name(k), (unsigned long long)g_mp_kind[k].load());
    const uint64_t f = g_mp_fops.load();
    if (c.mp == 2)
        return snprintf(b, n, "DM_VK_NATIVE_MEDIUMP=2 (census, nothing changed): fragment modules %llu (allow-listed %llu, listed with another size %llu, keys skipped %llu); "
                        "float results %llu, precise cone %llu (%.1f %%); would mark: =1 %llu, =4 (every module) %llu, =3 (proven) %llu; =1 by kind: %s",
                        (unsigned long long)g_mp_seen.load(), (unsigned long long)g_mp_listed.load(), (unsigned long long)g_mp_bytes.load(), (unsigned long long)g_mp_skip_key.load(),
                        (unsigned long long)f, (unsigned long long)g_mp_precise.load(), f ? 100.0 * (double)g_mp_precise.load() / (double)f : 0.0,
                        (unsigned long long)g_mp_c_list.load(), (unsigned long long)g_mp_c_wide.load(), (unsigned long long)g_mp_c_proven.load(), kinds);
    return snprintf(b, n, "DM_VK_NATIVE_MEDIUMP=%d (%s, island %d): fragment modules %llu (allow-listed %llu, listed with another size %llu, keys skipped %llu), marked %llu: "
                    "operations %llu of %llu float results analysed (precise cone %llu), islands %llu, boundary edges <= %llu; by kind: %s",
                    c.mp, c.mp == 0 ? "off" : c.mp == 1 ? "allow list" : c.mp == 3 ? "proven only" : "every module, diagnostic", c.mp_island,
                    (unsigned long long)g_mp_seen.load(), (unsigned long long)g_mp_listed.load(), (unsigned long long)g_mp_bytes.load(), (unsigned long long)g_mp_skip_key.load(),
                    (unsigned long long)g_mp_mods.load(), (unsigned long long)g_mp_ops.load(), (unsigned long long)f, (unsigned long long)g_mp_precise.load(),
                    (unsigned long long)g_mp_islands.load(), (unsigned long long)g_mp_conv.load(), kinds);
}
// [2.3 26.11] applied: bits 1 lone-lane, 2 early tests, 4 invariant, 8 quad, 16 NaN, 32 ldc fold, 64 forwarded temps, 128 ldc canon,
// 256 f2i, [4.8] 512 RelaxedPrecision. 0 = unchanged (*out NULL), n = *out (malloc'ed) holds the n rewritten words. key / spv_bytes: the
// bundle's key and SPIR-V size (the allow list of DM_VK_NATIVE_MEDIUMP=1; 0 = not known: not listed).
extern "C" size_t etr_vkn_spv_graphics_key(const uint32_t *w, size_t n, uint32_t stage, uint64_t key, uint32_t spv_bytes, uint32_t *applied, uint32_t **out) {
    *out = nullptr; if (applied) *applied = 0;
    if (!w || n < 5 || stage > 4) return 0;
    const cfg_t &c = cfg();
    std::vector<uint32_t> words(w, w + n), o; uint32_t a = 0;
    if (lone_needed(words, stage, c)) { o.clear(); if (xbg_spirv_lone_lane(words.data(), words.size(), o)) { words.swap(o); a |= 1; } }
    if (stage == 4 && c.early_z && early_tests(words)) a |= 2;
    if (stage <= 3 && c.invariant && invariant(words)) a |= 4;
    if (stage == 4 && c.quad) { o.clear(); if (xbg_spirv_quad_derivatives(words.data(), words.size(), o)) { words.swap(o); a |= 8; } }
    if (c.nan && nan_swap(words, c.nan_sat)) a |= 16;
    if (c.ldc_fold) { o.clear(); if (xbg_spirv_ldc_fold(words.data(), words.size(), o)) { words.swap(o); a |= 32; } }
    if (c.fwd) { o.clear(); if (xbg_spirv_forward_temps(words.data(), words.size(), o)) { words.swap(o); a |= 64; } }
    if (c.canon) { o.clear(); size_t m = 0; if (xbg_spirv_ldc_canon(words.data(), words.size(), o, &m)) { words.swap(o); a |= 128; } }
    if (c.f2i) { o.clear(); if (xbg_spirv_f2i_notrunc(words.data(), words.size(), o)) { words.swap(o); a |= 256; } }
    if (stage == 4 && apply_mp(words, c, key, spv_bytes)) a |= 512;   // [4.8] last: on the final arithmetic
    if (applied) *applied = a;
    if (!a) return 0;
    uint32_t *p = give(words); if (!p) return 0;
    *out = p;
    return words.size();
}
extern "C" size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out) {
    return etr_vkn_spv_graphics_key(w, n, stage, 0, 0, applied, out);
}
// One line for the draw census: the switches as decided.
extern "C" int etr_vkn_spv_report(char *b, size_t n) {
    const cfg_t &c = cfg();
    return snprintf(b, n, "lone-wide %d (subgroup %u, smallest %u, stages %#x, ops %#x), early-z %d, invariant %d, quad %d, warp32 %d, NaN %d (sat %d), ldc fold %d, forward temps %d, "
                    "ldc canon %d, f2i %d; compute: wide ballot %d (DM_VK_NATIVE_WIDEBALLOT), workgroup = warp kept raw %d (DM_VK_NATIVE_WGWARP)",
                    int(c.lone_wide), c.sg_size, c.sg_min, c.sg_stages, c.sg_ops, int(c.early_z), int(c.invariant), int(c.quad), int(c.warp32), int(c.nan), int(c.nan_sat), int(c.ldc_fold), int(c.fwd),
                    int(c.canon), int(c.f2i), c.wide, int(c.wgwarp));
}
#endif
