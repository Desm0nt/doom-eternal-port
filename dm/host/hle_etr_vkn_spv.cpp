// [ETERNAL route B] Package 2.5: the SPIR-V rewrites a compute module of the packs needs before our driver makes it a pipeline
// (hle_etr_vkn_rec_ops.h etr_vkn_spv_compute; hle_etr_vkn_comp.c calls it on its worker thread). Today: the 32-lane-warp rewrite of the
// translator's loader (xbg_game.cpp warp_rewrite: DM_GFX_WARP32, which the Android app sets to 1, and subgroups wider than 32 lanes -
// Adreno's 64 / 128: the warp-aggregated appends of the clutter / grass / fluid / PPR compute shaders otherwise lose lanes 32..63).
// The rest of the translator's chain (ldc fold, forward temps, NaN min / max: optimisations and precision of the old loader) is not
// here: the shared load chain of the vkn path (plan 3.7, package 3.2 / the pipelines of 2.2) takes it over for every stage.
#ifdef DM_GAME_ETERNAL
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../gfx/vulkan/engine/xbg_spirv_warp.h"

extern "C" size_t etr_vkn_spv_compute(const uint32_t *w, size_t n, uint32_t subgroup_size, uint32_t **out) {
    *out = nullptr;
    static const bool warp32 = [] { const char *e = getenv("DM_GFX_WARP32"); return e && *e == '1'; }();
    if (!warp32 || subgroup_size <= 32 || !w || n < 5) return 0;
    std::vector<uint32_t> o;
    if (!xbg_spirv_warp32(w, n, subgroup_size, o) || o.empty()) return 0;
    uint32_t *p = static_cast<uint32_t *>(malloc(o.size() * 4));
    if (!p) return 0;
    memcpy(p, o.data(), o.size() * 4);
    *out = p;
    return o.size();
}
#endif
