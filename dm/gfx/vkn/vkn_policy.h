// [DOS2] VK-NATIVE stage 5.2 B1: the backend's per-GPU-family defaults (pure C, header only; C and C++). The family is the one the
// shader library decides at init (vkn_shlib.cpp: xbg_gpu_family of the device, then xbg_effective_family with DM_GFX_SIM_GPU - a
// simulated family wins over the real one) and prints in its "initialised ... family X policy Y sim Z" line; this header asks the
// library for it (vkn_shlib_policy, weak: host tests and builds without the library) and otherwise computes the same answer from the
// device's properties and the environment (vkn_policy_family_from: the vendor / name rule of xbg_gpu_family and the family bits of
// xbg_sim_parse's profiles, token for token). Existing switches of other modules keep their own readers; the getters here are the
// ones the render-pass policy (vkn_pass.c, the shader library's position programs) needs, in one place:
//   DM_VK_NATIVE_LOAD    loadOp DONT_CARE for attachments the pass's first draw provably overwrites (old names DM_NR_COVER /
//                        DM_GFX_NOLOAD): 0 off, 1 on, 2 verify (decided and counted, LOAD kept), 3 poison (1 + magenta / wrong depth
//                        under the proven rect right after the begin). Default: Mali / PowerVR 1, every other family 0 (Turnip on the
//                        Mi 14 runs sysmem: a load costs nothing there, and the proof costs the engine thread a few microseconds a pass).
//   DM_VK_NATIVE_STORE   storeOp DONT_CARE by the previous frames' history (old names DM_GFX_STORE_HIST / the NB-06 plan): 0 / 1 / 2 /
//                        3 (verify / poison). Default: Mali / PowerVR 1, others 0 (a wrong prediction is one frame of garbage; bandwidth
//                        matters on tilers only - xbg_store_hist_default).
//   DM_VK_NATIVE_FRESH   fresh targets (old name DM_NR_RP_FRESH): 0 off; 1 a never-written single-subresource target begins with loadOp
//                        CLEAR to zeros instead of the zero fill + LOAD (exact: the same zeros, one clear command and one load fewer);
//                        2 = 1 + an attachment whose shared storage another image rendered into since its own last write begins
//                        DONT_CARE (NR-10's rule: the Switch holds the other texture's bytes there); 3 = 2 + magenta poison of what 2
//                        begins DONT_CARE. Default: Mali / PowerVR 2, others 1.
//   DM_VK_NATIVE_TILEBAR read barriers of draws that sample in the fragment stage only wait in the fragment stages (old name
//                        DM_GFX_TILE_BARRIER, field notes FN-32): 0 / 1. Default: Mali / PowerVR 1 (xbg_tile_barrier_default), others 0.
// Sub-switches (A/B of the riskier parts, default on with their switch): DM_VK_NATIVE_LOAD_AREA (a proven part of the target = render
// area + DONT_CARE), DM_VK_NATIVE_LOAD_UBO (positions computed from uniform blocks), DM_VK_NATIVE_STORE_FRAMES (frames of "not read"
// before a store is discarded, default 8 as DM_GFX_STORE_HIST_FRAMES).
#ifndef DM_VKN_POLICY_H
#define DM_VKN_POLICY_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif

// = XbgGpuFamily (xbg_vendor_policy.h)
enum { VKN_FAM_OTHER = 0, VKN_FAM_ADRENO = 1, VKN_FAM_MALI = 2, VKN_FAM_POWERVR = 3, VKN_FAM_XCLIPSE = 4, VKN_FAM_MALEOON = 5 };
static inline const char *vkn_policy_family_name(int f) {
    switch (f) { case VKN_FAM_ADRENO: return "adreno"; case VKN_FAM_MALI: return "mali"; case VKN_FAM_POWERVR: return "powervr";
                 case VKN_FAM_XCLIPSE: return "xclipse"; case VKN_FAM_MALEOON: return "maleoon"; default: return "other"; }
}
static inline int vkn_policy_tiler(int f) { return f == VKN_FAM_MALI || f == VKN_FAM_POWERVR; }   // xbg_tile_family
// [mgpu P0] the RENDER-PASS policy's tilers (load / store / fresh / tile barrier / UI pass / UI region / pass join defaults only; shader
// defaults keep vkn_policy_tiler): + Maleoon, + Adreno on Qualcomm's own driver (driverID 8: it picks GMEM by itself). Xclipse and
// Turnip (sysmem on the Mi 14) stay "not a tiler".
static inline int vkn_policy_tile_pass(int f, uint32_t driver_id) { return vkn_policy_tiler(f) || f == VKN_FAM_MALEOON || (f == VKN_FAM_ADRENO && driver_id == 8u); }

// xbg_gpu_family (vendor first, then the device name) + xbg_effective_family (the family bit of a DM_GFX_SIM_GPU profile wins:
// "mali" / "family-mali" -> Mali, "powervr" / "pvr" / "family-powervr" -> PowerVR, "xclipse" / "family-xclipse" -> Xclipse, in that
// order of precedence; separators , ; + space quotes; "0" = nothing).
static inline int vkn_policy_family_from(uint32_t vendor, const char *name, const char *sim) {
    int f = VKN_FAM_OTHER;
    switch (vendor) {
    case 0x5143: f = VKN_FAM_ADRENO; break;
    case 0x13B5: f = VKN_FAM_MALI; break;
    case 0x1010: f = VKN_FAM_POWERVR; break;
    case 0x144D: f = VKN_FAM_XCLIPSE; break;
    case 0x19E5: f = VKN_FAM_MALEOON; break;
    default:
        if (name) {
            if (strstr(name, "Xclipse")) f = VKN_FAM_XCLIPSE;
            else if (strstr(name, "Mali")) f = VKN_FAM_MALI;
            else if (strstr(name, "PowerVR") || strstr(name, "IMG ")) f = VKN_FAM_POWERVR;
            else if (strstr(name, "Maleoon")) f = VKN_FAM_MALEOON;
            else if (strstr(name, "Adreno")) f = VKN_FAM_ADRENO;
        }
    }
    int mali = 0, pvr = 0, xcl = 0;
    for (const char *p = sim; p && *p;) {
        while (*p == ',' || *p == ' ' || *p == ';' || *p == '+' || *p == '"' || *p == '\'') p++;
        const char *e = p; while (*e && *e != ',' && *e != ' ' && *e != ';' && *e != '+' && *e != '"' && *e != '\'') e++;
        const size_t n = (size_t)(e - p);
#define VKN_POL_TOK(s) (n == sizeof(s) - 1 && !strncmp(p, s, n))
        if (VKN_POL_TOK("mali") || VKN_POL_TOK("family-mali")) mali = 1;
        else if (VKN_POL_TOK("powervr") || VKN_POL_TOK("pvr") || VKN_POL_TOK("family-powervr")) pvr = 1;
        else if (VKN_POL_TOK("xclipse") || VKN_POL_TOK("family-xclipse")) xcl = 1;
#undef VKN_POL_TOK
        p = e;
    }
    return mali ? VKN_FAM_MALI : pvr ? VKN_FAM_POWERVR : xcl ? VKN_FAM_XCLIPSE : f;
}

// Defaults by family (see the head comment).
static inline int vkn_policy_load_default(int f) { return vkn_policy_tiler(f) ? 1 : 0; }
static inline int vkn_policy_store_default(int f) { return vkn_policy_tiler(f) ? 1 : 0; }
static inline int vkn_policy_fresh_default(int f) { return vkn_policy_tiler(f) ? 2 : 1; }
static inline int vkn_policy_tilebar_default(int f) { return vkn_policy_tiler(f) ? 1 : 0; }
// An environment value wins when set and inside [lo, hi]; else the default. *from (non-NULL) = 1 when the environment decided.
static inline int vkn_policy_env(const char *name, int def, int lo, int hi, int *from) {
    const char *e = getenv(name);
    if (from) *from = 0;
    if (e && *e) { const int v = atoi(e); if (v >= lo && v <= hi) { if (from) *from = 1; return v; } }
    return def;
}
// The four switches for a family (getenv: install time / shader-library init only, never per draw).
// [P10] DM_VK_NATIVE_TILELIGHT's default (vkn_pass_tile.inc tl_cfg) and the switch itself, read the same way by the shader library: the
// centre proof of LinearizeDepth reads the position programs / fragment outputs it builds at load. [22.11] default 0 everywhere (the
// first armed chain crashed in the driver, phone run D02); back to vkn_policy_tile_pass once confirmed on the phone.
// [23.11] series H: verify 0 differ (H01 Mali model 2548 targets, H02 Turnip 1508 targets, 140 s each), poison clean (H05, 0 magenta in
// 66 frames), no store red in normal mode (H10 / H12), Turnip G05 +9 % fps -> on for the tile-pass families and every Adreno driver.
static inline int vkn_policy_tilelight_default(int f, uint32_t driver_id) { return vkn_policy_tile_pass(f, driver_id) || f == VKN_FAM_ADRENO; }
static inline int vkn_policy_tilelight(int f, uint32_t driver_id, int *from) { return vkn_policy_env("DM_VK_NATIVE_TILELIGHT", vkn_policy_tilelight_default(f, driver_id), 0, 3, from); }
static inline int vkn_policy_load(int f) { return vkn_policy_env("DM_VK_NATIVE_LOAD", vkn_policy_load_default(f), 0, 3, NULL); }
static inline int vkn_policy_store(int f) { return vkn_policy_env("DM_VK_NATIVE_STORE", vkn_policy_store_default(f), 0, 3, NULL); }
static inline int vkn_policy_fresh(int f) { return vkn_policy_env("DM_VK_NATIVE_FRESH", vkn_policy_fresh_default(f), 0, 3, NULL); }
static inline int vkn_policy_tilebar(int f) { return vkn_policy_env("DM_VK_NATIVE_TILEBAR", vkn_policy_tilebar_default(f), 0, 1, NULL); }

// ==== [DOS2] VK-NATIVE stage 5.3 V2: the driver corrections' rules (vkn_drv.c applies them), token for token the old path's
// (xbg_vendor_policy.h; the same switch names, so dm/env, the gear and the safe-mode ladder reach both paths). By policy family:
//   DM_GFX_NOOUT_MASK    colour writes masked off for a fragment shader without colour outputs (Mali writes 0: d2r #179). Not Adreno.
//   DM_GFX_PIPE_SERIAL   one shader-module / pipeline creation at a time (PowerVR's compiler is not thread-safe, PVR-02 / PVR-05). PowerVR.
//   DM_GFX_UBO_DYNAMIC   dynamic uniform buffers (PowerVR: off, the unused-dynamic-UBO overrun of PPSSPP, PVR-06). Not PowerVR. 2 = the
//                        read-only rule anywhere (DOOM's PVR-06 spelling).
//   DM_NR_UBODYN         NR-08b: where dynamic buffers are off, the per-draw blocks a stage reads are dynamic again (support / c1 /
//                        unread ones static). 1 on PowerVR (17.11), 0 elsewhere; 2 = dry run (no effect here), 3 = 0.
// By driverID (VkPhysicalDeviceDriverProperties, Vulkan 1.2; 0 = unknown: nothing applies):
//   DM_GFX_DEPTH_BIAS_X2 depthBiasConstantFactor doubled where the driver halves it: PanVK, RADV (ANGLE doubleDepthBiasConstantFactor).
//   DM_GFX_CLEAR_REBIND  everything bound forgotten after vkCmdClearAttachments: Qualcomm stock, AMD stock, Imagination stock (Skia
//                        mustInvalidatePrimaryCmdBufferStateAfterClearAttachments). Not Turnip.
// DM_GFX_SIM_GPU tokens the backend needs besides the family (xbg_sim_parse names): NOBC (mali, powervr / pvr, nobc), UBDYN8 (ubdyn8),
// NOANISO (powervr / pvr, noaniso).
enum { VKN_DRVID_AMD_PROPRIETARY = 1, VKN_DRVID_MESA_RADV = 3, VKN_DRVID_IMAGINATION_PROPRIETARY = 7, VKN_DRVID_QUALCOMM_PROPRIETARY = 8,
       VKN_DRVID_MESA_TURNIP = 18, VKN_DRVID_MESA_PANVK = 20 };   // = VkDriverId
static inline int vkn_policy_noout_mask_default(int f) { return f != VKN_FAM_ADRENO; }        // xbg_noout_mask_default
static inline int vkn_policy_pipe_serial_default(int f) { return f == VKN_FAM_POWERVR; }      // xbg_pipe_serial_default
static inline int vkn_policy_ubo_dynamic_default(int f) { return f != VKN_FAM_POWERVR; }      // xbg_ubo_dynamic_default
static inline int vkn_policy_ubodyn_default(int f) { return f == VKN_FAM_POWERVR ? 1 : 0; }   // xbg_nr_ubodyn_default
// xbg_nr_ubodyn_active: (DM_NR_UBODYN value or -1 unset, DM_GFX_UBO_DYNAMIC value or -1 unset, the family default on / off, family)
static inline int vkn_policy_ubodyn_active(int nr_ubodyn, int ubo_dynamic_env, int family_default_on, int f) {
    if (ubo_dynamic_env == 2) return 1;
    const int on = ubo_dynamic_env < 0 ? family_default_on : ubo_dynamic_env != 0;
    const int m = nr_ubodyn < 0 ? vkn_policy_ubodyn_default(f) : nr_ubodyn;
    return m == 1 && !on;
}
static inline int vkn_policy_depth_bias_x2_default(uint32_t driver_id) { return driver_id == VKN_DRVID_MESA_PANVK || driver_id == VKN_DRVID_MESA_RADV; }
static inline int vkn_policy_clear_rebind_default(uint32_t driver_id) {
    return driver_id == VKN_DRVID_QUALCOMM_PROPRIETARY || driver_id == VKN_DRVID_AMD_PROPRIETARY || driver_id == VKN_DRVID_IMAGINATION_PROPRIETARY;
}
static inline int vkn_policy_reversed_depth_broken(uint32_t driver_id) { return driver_id == VKN_DRVID_QUALCOMM_PROPRIETARY; }   // (a fact: not emulated)
// xbg_env_or: a set value wins ("0" off, any other number on), else the default. *from (non-NULL) = 1 when the environment decided.
static inline int vkn_policy_env_or(const char *name, int def, int *from) {
    const char *e = getenv(name);
    if (from) *from = e && *e;
    return e && *e ? atoi(e) != 0 : def;
}
// One DM_GFX_SIM_GPU token present (the separators of xbg_sim_parse).
static inline int vkn_policy_sim_token(const char *sim, const char *tok) {
    const size_t tn = strlen(tok);
    for (const char *p = sim; p && *p;) {
        while (*p == ',' || *p == ' ' || *p == ';' || *p == '+' || *p == '"' || *p == '\'') p++;
        const char *e = p; while (*e && *e != ',' && *e != ' ' && *e != ';' && *e != '+' && *e != '"' && *e != '\'') e++;
        if ((size_t)(e - p) == tn && tn && !strncmp(p, tok, tn)) return 1;
        p = e;
    }
    return 0;
}
static inline int vkn_policy_sim_nobc(const char *sim) {   // XBG_SIM_NOBC: the mali / powervr profiles and the nobc token
    return vkn_policy_sim_token(sim, "mali") || vkn_policy_sim_token(sim, "powervr") || vkn_policy_sim_token(sim, "pvr") || vkn_policy_sim_token(sim, "nobc");
}
static inline int vkn_policy_sim_ubdyn8(const char *sim) { return vkn_policy_sim_token(sim, "ubdyn8"); }   // XBG_SIM_UBDYN8 (by name only)
static inline int vkn_policy_sim_noaniso(const char *sim) {   // XBG_SIM_NOANISO: the powervr profile and the noaniso token
    return vkn_policy_sim_token(sim, "powervr") || vkn_policy_sim_token(sim, "pvr") || vkn_policy_sim_token(sim, "noaniso");
}
// ==== [/stage 5.3 V2]

// ==== [VK-DRV] driver compatibility (docs/dos2/nr/VK-DRIVERS.md): the DM_GFX_SIM_GPU tokens of the capability models the backend
// applies itself, token for token xbg_sim_parse's bits (XBG_SIM_NOD24: the xclipse profile and nod24).
static inline int vkn_policy_sim_nod24(const char *sim) { return vkn_policy_sim_token(sim, "xclipse") || vkn_policy_sim_token(sim, "nod24"); }
// DM_VK_NATIVE_FB_EXACT: a framebuffer made with the very render pass it is begun with (not the pass of its compatibility class).
// Vulkan allows any compatible pass; PowerVR stock 1.7-1.10 rejects a framebuffer whose pass had other load / store ops (Dolphin
// BUG_BROKEN_CLEAR_LOADOP_RENDERPASS, KB PVR-03) - and the backend's pass policy makes such twins on tilers. Default: Imagination stock.
static inline int vkn_policy_fb_exact_default(uint32_t driver_id) { return driver_id == VKN_DRVID_IMAGINATION_PROPRIETARY; }
// XBG_SIM_NOVERTEX3 (the xclipse profile, novertex3): no VERTEX_BUFFER on 3-component 8 / 16-bit formats (AMD-style hardware)
static inline int vkn_policy_sim_novertex3(const char *sim) { return vkn_policy_sim_token(sim, "xclipse") || vkn_policy_sim_token(sim, "novertex3"); }
// XBG_SIM_NOFILLMODE (the mali and powervr profiles, nofillmode): fillModeNonSolid = 0
static inline int vkn_policy_sim_nofillmode(const char *sim) {
    return vkn_policy_sim_token(sim, "mali") || vkn_policy_sim_token(sim, "powervr") || vkn_policy_sim_token(sim, "pvr") || vkn_policy_sim_token(sim, "nofillmode");
}
// ==== [/VK-DRV]

// ==== [ETR 4.1 27.11] route B: the DRIVER classes and the one policy table (docs/NATIVE_PLAN_2026-11-25.md §5, §8 row 4.1).
// The class is decided by driverID (VkPhysicalDeviceDriverProperties, Vulkan 1.2), never by the GPU name: LDPlayer (goldfish) answers
// "Adreno (TM) 750", vendor 0x5143, api 1.3 - the old path's name rules fire there (KB ADR-04); here a driverID that is neither Qualcomm's
// (8) nor Turnip's (18) is "unknown". Only a driver that cannot report one (api < 1.2, driverID 0) falls back to the vendor. The name is
// read for the generation INSIDE a class only (Adreno 6xx / 7xx / 8xx, Mali Valhall / 5th gen). DM_GFX_SIM_GPU=mali|powervr|stock|xclipse
// (also turnip, and the old profile tokens family-mali / pvr / family-powervr / family-xclipse) makes the path decide as that class on any
// device: every driverID rule of route B sees the class's driverID (hle_etr_vkn_vis.c; vkn_drv.c / vkn_pass.c are DOS2-only builds), the
// table below picks the class column,// and the runtime (dm/host/hle_etr_vkn_policy.c) hides the features the class lacks. Facts that are the real device's (the rewrites'
// subgroup width, a driver's own bugs) are not emulated.
enum { VKN_CLS_UNKNOWN = 0, VKN_CLS_TURNIP = 1, VKN_CLS_QCOM = 2, VKN_CLS_MALI = 3, VKN_CLS_POWERVR = 4, VKN_CLS_XCLIPSE = 5, VKN_CLS_N = 6 };
enum { VKN_DRVID_ARM_PROPRIETARY = 9, VKN_DRVID_SAMSUNG_PROPRIETARY = 21, VKN_DRVID_IMAGINATION_MESA = 25 };   // = VkDriverId
static inline const char *vkn_policy_class_name(int c) {
    switch (c) { case VKN_CLS_TURNIP: return "turnip"; case VKN_CLS_QCOM: return "stock-qualcomm"; case VKN_CLS_MALI: return "mali";
                 case VKN_CLS_POWERVR: return "powervr"; case VKN_CLS_XCLIPSE: return "xclipse"; default: return "unknown"; }
}
// Class of a real driver. *why (non-NULL): a fixed reason.
static inline int vkn_policy_class_of(uint32_t vendor, uint32_t api, uint32_t driver_id, const char **why) {
    const char *w = "unknown driverID (an emulator / translation layer: LDPlayer answers Adreno 750 over the host's driver)"; int c = VKN_CLS_UNKNOWN;
    switch (driver_id) {
    case VKN_DRVID_MESA_TURNIP: c = VKN_CLS_TURNIP; w = "driverID 18 (Mesa Turnip)"; break;
    case VKN_DRVID_QUALCOMM_PROPRIETARY: c = VKN_CLS_QCOM; w = "driverID 8 (Qualcomm's own driver)"; break;
    case VKN_DRVID_ARM_PROPRIETARY: c = VKN_CLS_MALI; w = "driverID 9 (Arm's own driver)"; break;
    case VKN_DRVID_MESA_PANVK: c = VKN_CLS_MALI; w = "driverID 20 (Mesa PanVK)"; break;
    case VKN_DRVID_IMAGINATION_PROPRIETARY: c = VKN_CLS_POWERVR; w = "driverID 7 (Imagination's own driver)"; break;
    case VKN_DRVID_IMAGINATION_MESA: c = VKN_CLS_POWERVR; w = "driverID 25 (Mesa PowerVR)"; break;
    case VKN_DRVID_SAMSUNG_PROPRIETARY: c = VKN_CLS_XCLIPSE; w = "driverID 21 (Samsung's own driver)"; break;
    case VKN_DRVID_MESA_RADV: if (vendor == 0x144D) { c = VKN_CLS_XCLIPSE; w = "driverID 3 (RADV) on Samsung Xclipse"; } break;
    case 0:
        if (api < (1u << 22 | 2u << 12)) {   // VK_MAKE_VERSION(1, 2, 0) (this header has no vulkan.h)   // a Vulkan 1.1 driver reports no driverID: the vendor's own driver is the only one shipped
            if (vendor == 0x5143) { c = VKN_CLS_QCOM; w = "Vulkan 1.1 driver of vendor 0x5143 (no driverID: Qualcomm's own)"; }
            else if (vendor == 0x13B5) { c = VKN_CLS_MALI; w = "Vulkan 1.1 driver of vendor 0x13B5 (no driverID: Arm's own)"; }
            else if (vendor == 0x1010) { c = VKN_CLS_POWERVR; w = "Vulkan 1.1 driver of vendor 0x1010 (no driverID: Imagination's own)"; }
            else if (vendor == 0x144D) { c = VKN_CLS_XCLIPSE; w = "Vulkan 1.1 driver of vendor 0x144D (no driverID: Samsung's own)"; }
            else w = "Vulkan 1.1 driver of an unknown vendor (no driverID)";
        } else w = "driverID 0 on a Vulkan 1.2+ driver";
        break;
    default: break;
    }
    if (why) *why = w;
    return c;
}
// DM_GFX_SIM_GPU -> the class it models, -1 = none. The family precedence of vkn_policy_family_from (mali, then powervr, then xclipse),
// then stock / qcom, then turnip.
static inline int vkn_policy_sim_class(const char *sim) {
    if (!sim || !*sim) return -1;
    if (vkn_policy_sim_token(sim, "mali") || vkn_policy_sim_token(sim, "family-mali")) return VKN_CLS_MALI;
    if (vkn_policy_sim_token(sim, "powervr") || vkn_policy_sim_token(sim, "pvr") || vkn_policy_sim_token(sim, "family-powervr")) return VKN_CLS_POWERVR;
    if (vkn_policy_sim_token(sim, "xclipse") || vkn_policy_sim_token(sim, "family-xclipse")) return VKN_CLS_XCLIPSE;
    if (vkn_policy_sim_token(sim, "stock") || vkn_policy_sim_token(sim, "qcom")) return VKN_CLS_QCOM;
    if (vkn_policy_sim_token(sim, "turnip")) return VKN_CLS_TURNIP;
    return -1;
}
static inline uint32_t vkn_policy_class_driver(int c) {   // the driverID a modelled class reports to the driverID rules
    return c == VKN_CLS_TURNIP ? VKN_DRVID_MESA_TURNIP : c == VKN_CLS_QCOM ? VKN_DRVID_QUALCOMM_PROPRIETARY : c == VKN_CLS_MALI ? VKN_DRVID_ARM_PROPRIETARY :
           c == VKN_CLS_POWERVR ? VKN_DRVID_IMAGINATION_PROPRIETARY : c == VKN_CLS_XCLIPSE ? VKN_DRVID_SAMSUNG_PROPRIETARY : 0u;
}
static inline int vkn_policy_class_family(int c, uint32_t vendor) {   // VKN_FAM_* of a class (unknown: Maleoon by vendor, else "other")
    return c == VKN_CLS_TURNIP || c == VKN_CLS_QCOM ? VKN_FAM_ADRENO : c == VKN_CLS_MALI ? VKN_FAM_MALI : c == VKN_CLS_POWERVR ? VKN_FAM_POWERVR :
           c == VKN_CLS_XCLIPSE ? VKN_FAM_XCLIPSE : vendor == 0x19E5 ? VKN_FAM_MALEOON : VKN_FAM_OTHER;
}
// What the backend acts on: the modelled class (DM_GFX_SIM_GPU) over the real one, its family and driverID (the real driverID without
// a model). Any out pointer may be NULL.
static inline int vkn_policy_effective(uint32_t vendor, uint32_t api, uint32_t driver_id, const char *sim, int *family, uint32_t *drv) {
    const int real = vkn_policy_class_of(vendor, api, driver_id, NULL), m = vkn_policy_sim_class(sim), c = m >= 0 ? m : real;
    if (family) *family = vkn_policy_class_family(c, vendor);
    if (drv) *drv = m >= 0 ? vkn_policy_class_driver(m) : driver_id;
    return c;
}
// Generation inside a class (from the name; 0 = not recognised): Adreno -> the 3-digit model (xbg_adreno_model's rule), Mali -> the
// G number (57, 78, 710, 720, 925 ...).
static inline int vkn_policy_name_model(const char *name, const char *tag) {
    const char *at = name ? strstr(name, tag) : NULL; if (!at) return 0;
    at += strlen(tag); while (*at && (*at < '0' || *at > '9')) at++;
    int m = 0, n = 0; while (*at >= '0' && *at <= '9' && n < 4) { m = m * 10 + (*at - '0'); at++; n++; }
    return n >= 2 ? m : 0;
}
static inline int vkn_policy_adreno_model(const char *name) { const int m = vkn_policy_name_model(name, "Adreno"); return m >= 100 && m <= 999 ? m : 0; }
static inline int vkn_policy_mali_gen(const char *name) {   // 4 = Valhall (G57 ... G715), 5 = 5th gen (G620 / G720 / G625 / G725 / G9xx), 0 = ?
    const int m = vkn_policy_name_model(name, "Mali-G");
    return !m ? 0 : (m == 620 || m == 720 || m == 625 || m == 725 || m >= 900) ? 5 : 4;
}
// The stock driver's fault of the two translator rewrites (quad derivatives / warp32, KB ADR-04: #141 driver 0x802a403f, Adreno 740-799):
// the real device's fact, by Qualcomm's own driver and the model number. Turnip and an unknown driver with an Adreno name keep the old
// rule's answer (off on 740-799: Turnip untested with them on route B, LDPlayer no Adreno at all) - changing that needs a phone A/B.
static inline int vkn_policy_rewrite_fault(int real_cls, uint32_t vendor, const char *name) {
    const int m = vkn_policy_adreno_model(name);
    if (real_cls == VKN_CLS_QCOM || real_cls == VKN_CLS_TURNIP || (real_cls == VKN_CLS_UNKNOWN && vendor == 0x5143)) return m >= 740 && m < 800;
    return 0;
}

// The table: one row per route B switch, one default per class (columns: unknown, turnip, stock-qualcomm, mali, powervr, xclipse).
// -1 = "auto" (the module decides by itself). A set environment value always wins (the reader validates it); readers take the default
// through hle_etr_vkn_policy.c (etr_vkn_pol_env / etr_vkn_pol_def), which notes value and source for the census.
enum { VKN_RB_VIS, VKN_RB_VIS_CPUQ, VKN_RB_PLAN, VKN_RB_TRICULL, VKN_RB_WIDEBALLOT, VKN_RB_SH, VKN_RB_WARP32_LIST, VKN_RB_POOL_EXPORT,
       VKN_RB_NONVN_KIND, VKN_RB_WARM_JOBS, VKN_RB_PC16, VKN_RB_DRAWFAST, VKN_RB_GPU_FLOOR, VKN_RB_SHCACHE, VKN_RB_SHADOWAREA,
       VKN_RB_NOOUT_MASK, VKN_RB_PIPE_SERIAL, VKN_RB_CLEAR_REBIND, VKN_RB_DEPTH_BIAS_X2,
       VKN_RB_MEDIUMP, VKN_RB_VSLITE, VKN_RB_ONCHIP, VKN_RB_GATHEREXT, VKN_RB_N };   // [7.1/7.2 3.12] DM_VK_NATIVE_GATHEREXT (hle_etr_vkn_gext.c)   // [5.3а 30.11] DM_VK_NATIVE_ONCHIP (vkn_rpass.h: STORE_OP_NONE for what a pass never writes)   // [5.4б 30.11] light vertex modules (hle_etr_vkn_vslite.c)   // [4.8 29.11] RelaxedPrecision on the colour math (hle_etr_vkn_mp_spv.cpp)   // [4.3 27.11] the DOS2 driver corrections (hle_etr_vkn_drv.c)
typedef struct vkn_rb_row { const char *name; int8_t def[VKN_CLS_N]; const char *why; } vkn_rb_row;
static inline const vkn_rb_row *vkn_policy_rb_row(int id) {
    static const vkn_rb_row t[VKN_RB_N] = {
        {"DM_VK_NATIVE_VIS", {0, 3, 0, 3, 0, 1}, "turnip \"в\" (3.5), mali \"в\" through the visibility counter (2.2: no conditional rendering needed), xclipse \"а\", the rest \"б\" (plan 4.6; PowerVR: fragment stores in the pre-pass cost its hidden-surface removal); no conditional rendering and no counter -> \"б\", no fragment stores -> \"а\" / \"б\""},
        {"DM_VK_NATIVE_VIS_CPUQ", {1, 1, 0, 1, 0, 1}, "stock Qualcomm crashes in vkCmdBeginQuery (KB ADR-08; real queries again when VIS is set to 1 / 2), PowerVR without queries (plan 4.6)"},
        {"DM_VK_NATIVE_PLAN", {1, 1, 1, 1, 1, 1}, "exact on every class (4.2)"},
        {"DM_VK_NATIVE_TRICULL", {1, 1, 1, 1, 1, 1}, "exact (3.15); where geometryShader is missing (Mali) the only way the pre-pass builds"},
        {"DM_VK_NATIVE_WIDEBALLOT", {3, 3, 3, 3, 3, 3}, "exact at any subgroup width (the rewrite reads the device's width); [4.2 28.11] 3 = its leader shuffles proven uniform over the control flow: no run-time test, no shuffle kept"},
        {"DM_VK_NATIVE_SH", {1, 1, 1, 1, 1, 1}, "exact patches (3.13)"},
        {"DM_VK_NATIVE_WARP32_LIST", {0, 0, 0, 0, 0, 0}, "list A by hand only (3.13); forced off where the (model) subgroup is below 32 (Mali 16)"},
        {"DM_VK_NATIVE_POOL_EXPORT", {1, 1, 1, 1, 1, 1}, "the front end enables dma-buf export where listed (every Mali log has it), else the old memory"},
        {"DM_VK_NATIVE_NONVN_KIND", {0, 0, 0, 0, 0, 0}, "auto: export where its boot test passes, else AHardwareBuffer (stock / Mali without export)"},
        {"DM_VK_NATIVE_WARM_JOBS", {2, 2, 2, 2, 2, 2}, "warm-up helpers (3.3): by cores, not by driver; builds serialised on PowerVR by DM_GFX_PIPE_SERIAL"},
        {"DM_VK_NATIVE_PC16", {1, 1, 1, 1, 1, 1}, "exact (3.7)"},
        {"DM_VK_NATIVE_DRAWFAST", {1, 1, 1, 1, 1, 1}, "exact (3.14)"},
        {"DM_GPU_FLOOR", {-1, -1, -1, -1, -1, -1}, "auto: acts only on Qualcomm by itself (kgsl / VK_QCOM_queue_perf_hint), nothing elsewhere"},
        {"DM_VK_NATIVE_SHCACHE", {0, 0, 0, 0, 0, 0}, "exact shadow-page reuse (4.6): OFF on every class since 2.12 (s65: 0 pages kept - every page dirty, its draws read GPU-written data - and ~0.3 ms GPU spent; Р10 open); =1 to try"},
        {"DM_VK_NATIVE_SHADOWAREA", {1, 1, 1, 1, 1, 1}, "exact (4.1 29.11): the shadow atlas pass takes the area of its pages, split at a page outside it - tile GPUs gain the load / store, Turnip sysmem ~0"},
        // [4.3 27.11] the DOS2 core's driver corrections (vkn_drv.c, the old path's xbg_vendor_policy.h), route B's twin hle_etr_vkn_drv.c;
        // -1 = the old rule over the driverID in force (the class's own when DM_GFX_SIM_GPU models one)
        {"DM_GFX_NOOUT_MASK", {1, 0, 0, 1, 1, 1}, "colour mask 0 for pipelines whose fragment stage writes no colour (Mali writes 0 there, d2r #179): every family but Adreno (an unknown driver is family \"other\")"},
        {"DM_GFX_PIPE_SERIAL", {0, 0, 0, 0, 1, 0}, "PowerVR's compiler is not thread-safe (KB PVR-02 / PVR-05): modules + pipelines under one lock"},
        {"DM_GFX_CLEAR_REBIND", {-1, 0, 1, 0, -1, 0}, "vkCmdClearAttachments clobbers the bound streams on Qualcomm / AMD / Imagination's own drivers (Skia, field notes R14): bind again"},
        {"DM_GFX_DEPTH_BIAS_X2", {-1, 0, 0, -1, 0, -1}, "PanVK and RADV halve the depth bias constant (field notes R14): x2 there"},
        // [4.8 29.11] 1 = the colour-only math of the fragment modules the host interpreter judged invisible in 16 bits (allow list); xclipse
        // off (ANGLE keeps RelaxedPrecision off on Samsung), an unknown driver off (an emulator / translation layer: no gain to price)
        {"DM_VK_NATIVE_MEDIUMP", {0, 0, 0, 0, 0, 0}, "fp16 colour math (4.8; off by default since 30.11: the fp16 ceiling MEDIUMP=4 gained 0 ms on A750, s50-04): modules of the host interpreter's allow list; off on xclipse (ANGLE) and an unknown driver"},
        // [5.4б 30.11] exact: the outputs no later stage reads leave the vertex module, gl_Position's slice untouched (Invariant)
        {"DM_VK_NATIVE_VSLITE", {1, 1, 1, 1, 1, 1}, "exact (5.4б): vertex outputs the next stage does not read go (the pre-pass: every one but the built-ins); Turnip links a fragment stage itself, a lone VS it does not"},
        // [5.3а 30.11] exact (an attachment begun STORE_OP_NONE is never written in its pass: a write splits the pass first); tile GPUs gain the
        // write-back, Turnip sysmem ~0 (a misprediction costs one pass end) - the phone run decides Turnip; needs the device's STORE_OP_NONE
        {"DM_VK_NATIVE_ONCHIP", {1, 1, 1, 1, 1, 1}, "exact (5.3а): what a pass never writes is not stored (STORE_OP_NONE, predicted + proven); tile GPUs gain the write-back, Turnip sysmem ~0; off without the device's op"},
        // [7.1/7.2 3.12] exact: every pack module declares ImageGatherExtended, five use it (ConstOffsets gathers -> four ConstOffset gathers);
        // acts only where the device (or the model) lacks shaderImageGatherExtended - PowerVR BXM on its 1.15 driver; 2 = on every device
        {"DM_VK_NATIVE_GATHEREXT", {1, 1, 1, 1, 1, 1}, "exact (7.1/7.2): modules without ImageGatherExtended where the device lacks shaderImageGatherExtended (old PowerVR drivers): the capability dropped, a ConstOffsets gather = four ConstOffset gathers' w; =2 on every device (picture check on Turnip), 0 off"},
    };
    return id >= 0 && id < VKN_RB_N ? &t[id] : NULL;
}
static inline int vkn_policy_rb_def(int id, int cls) { const vkn_rb_row *r = vkn_policy_rb_row(id); return r && cls >= 0 && cls < VKN_CLS_N ? r->def[cls] : 0; }
static inline int vkn_policy_rb_same(int id) {   // 1 = one default for every class (a reader before the device needs no class)
    const vkn_rb_row *r = vkn_policy_rb_row(id); if (!r) return 1;
    for (int c = 1; c < VKN_CLS_N; c++) if (r->def[c] != r->def[0]) return 0;
    return 1;
}
// What the model of a class lacks (applied by hle_etr_vkn_policy.c to the backend's view of the device, mode 1 only). Bits:
enum { VKN_MODEL_NOBC = 1, VKN_MODEL_NOCOND = 2, VKN_MODEL_NOTS = 4, VKN_MODEL_NOANISO = 8, VKN_MODEL_NOGATHER_EXT = 16, VKN_MODEL_NODEPTHBOUNDS = 32,
       VKN_MODEL_NOPRECISE = 64, VKN_MODEL_NOFILLMODE = 128, VKN_MODEL_TEXEL64K = 256,
       VKN_MODEL_UBDYN8 = 512,     // [ubo 29.11] the ubdyn8 token (by name, any class): maxDescriptorSetUniformBuffersDynamic at most 8
       VKN_MODEL_A6XX = 1024 };    // [7.1 3.12] the a6xx token (any class): the limits of Adreno 618 (vkn_policy_a6xx_limits)
static inline uint32_t vkn_policy_model_hides(int c) {
    switch (c) {
    case VKN_CLS_MALI: return VKN_MODEL_NOBC | VKN_MODEL_NOCOND | VKN_MODEL_NOFILLMODE;   // KB MALI-02; conditional rendering: "may not" (plan §3.10 / 2.6)
    case VKN_CLS_POWERVR: return VKN_MODEL_NOBC | VKN_MODEL_NOCOND | VKN_MODEL_NOTS | VKN_MODEL_NOANISO | VKN_MODEL_NOGATHER_EXT | VKN_MODEL_NODEPTHBOUNDS |
                                 VKN_MODEL_NOPRECISE | VKN_MODEL_NOFILLMODE | VKN_MODEL_TEXEL64K;   // KB gpu-powervr.md facts (BXM-8-256)
    case VKN_CLS_XCLIPSE: return VKN_MODEL_NOBC;   // KB XCL: the stock driver (21) bc=0
    default: return 0;                             // stock Qualcomm: the same hardware as Turnip's
    }
}
// [7.1 3.12] DM_GFX_SIM_GPU=a6xx (also a618 / adreno6xx): the limits of the owner's Adreno 618 on the Mi 14 (vulkan.gpuinfo.org reports
// 52624 Turnip 26.2.3 / Vulkan 1.3.354, 53705 stock 512.502 / 1.1.128, 48249 stock 512.819 / 1.1.295; the same on every A618 report):
// both drivers maxBoundDescriptorSets 4, maxComputeSharedMemorySize 32768; Turnip dynamic uniform / storage buffers 16 / 8, push 256;
// stock 32 / 16, push 128. Only lowered, never raised. With the stock class (DM_GFX_SIM_GPU=stock,a6xx) the model also lacks what the
// 512.502 driver lacks: conditional rendering (no VK_EXT_conditional_rendering) and BC (textureCompressionBC 0; 512.8xx has it).
// Not modelled (the front end decides them before the device; the census names them): Vulkan 1.1 on stock (no timeline semaphores,
// descriptor indexing absent on 512.502 -> plain heaps), the subgroup width (A618: 64 stock / 128 Turnip, 64..128 by size control).
static inline int vkn_policy_sim_a6xx(const char *sim) {
    return vkn_policy_sim_token(sim, "a6xx") || vkn_policy_sim_token(sim, "a618") || vkn_policy_sim_token(sim, "adreno6xx");
}
typedef struct vkn_a6xx_limits { uint32_t sets, dyn_ubo, dyn_ssbo, push, shared; } vkn_a6xx_limits;
static inline vkn_a6xx_limits vkn_policy_a6xx_limits(int cls) {
    vkn_a6xx_limits l = {4u, 16u, 8u, 256u, 32768u};
    if (cls == VKN_CLS_QCOM) { l.dyn_ubo = 32u; l.dyn_ssbo = 16u; l.push = 128u; }
    return l;
}
static inline uint32_t vkn_policy_a6xx_hides(int cls) { return cls == VKN_CLS_QCOM ? (uint32_t)(VKN_MODEL_NOCOND | VKN_MODEL_NOBC) : 0u; }
// [7.1 3.12] the descriptor sets route B binds at most: two heaps (textures, samplers) + the program's set + one more (the merged
// pipelines' predicate set, the "в" writer's set, the visibility buffer's set - hle_etr_vkn_draw.c / _vbr.c). 4 is the Vulkan minimum of
// maxBoundDescriptorSets and exactly what Adreno 6xx (Turnip and stock) and Mali drivers before r38 report: a fifth set breaks them.
enum { VKN_RB_SETS_MAX = 4 };
static inline uint32_t vkn_policy_model_subgroup(int c) {   // the subgroup width the class runs (decisions only; 0 = the device's)
    return c == VKN_CLS_MALI ? 16u : c == VKN_CLS_POWERVR ? 128u : c == VKN_CLS_XCLIPSE ? 64u : c == VKN_CLS_QCOM ? 64u : 0u;
}
// ==== [/ETR 4.1]

#ifdef __cplusplus
}
#endif
#endif
