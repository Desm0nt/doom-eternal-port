// [ETERNAL route B, step 5.8, 2.12] DM_VK_NATIVE_FXPASS: why the transparent passes break, and depth / stencil as separate subresources
// (dm/gfx/vkn/vkn_rpass.h "[5.8 2.12]"; docs/NATIVE_ROADMAP_2026-11-27.md 5.8). This file: the switch, the census of the draws that end a
// pass (by fragment key, context and category) and the 10 s census line. hle_etr_vkn_draw.c / hle_etr_vkn_pass.c call it weak.
#ifndef HLE_ETR_VKN_FXPASS_H
#define HLE_ETR_VKN_FXPASS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int etr_vkn_fx_install(void);   // reads DM_VK_NATIVE_FXPASS (1 default, 2 count only, 0 off), sets vkn_rpass, logs it; the mode
// A draw (fragment key - the vertex key without one -, context 0..12) ended its pass by a read / a write of category cat (VKN_RP_FX_*;
// vkn_rp_last_fx). Lock-free, any thread.
void etr_vkn_fx_key(uint64_t key, int ctx, int cat);
// The 10 s line (hle_etr_vkn_pass.c etr_vkn_pass_census): frames since start, the context names.
void etr_vkn_fx_census(uint64_t frames, const char *const *ctx_name, int nctx);
// tests: the count of (key, ctx, cat) so far; the keys lost to a full table
uint64_t etr_vkn_fx_key_count(uint64_t key, int ctx, int cat);
uint64_t etr_vkn_fx_keys_lost(void);
#ifdef __cplusplus
}
#endif
#endif
