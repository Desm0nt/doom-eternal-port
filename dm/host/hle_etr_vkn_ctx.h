// [ETERNAL route B, P3 27.11] Recorder / context indices of our driver (DM_VK_NATIVE=1). 0..12 are the engine's 13 contexts (array order,
// plan 2.3); P3 (hle_etr_vkn_parrec.c, DM_VK_NATIVE_PARREC) adds chunk recorders: chunk k (0..ETR_PR_KMAX-1) of split s (0 pre-pass of
// DEPTH_OCCLUSION, 1 shading of OPAQUE) = ETR_CTX_CHUNK0 + s * ETR_PR_KMAX + k, each on a copy of the engine context ("shadow"). The tail
// buffers of the split contexts (ETR_CTX_TAIL0 + s) are vkn_mt / vkn_mtf contexts only (no recorder: the parent recorder goes on there).
// Tables "per recorder" are ETR_CTX_REC long; vkn_mt / vkn_mtf have ETR_CTX_ALL contexts; the first ETR_CTX_GAME are submitted in order.
#ifndef DM_HLE_ETR_VKN_CTX_H
#define DM_HLE_ETR_VKN_CTX_H
#include <stdint.h>
enum {
    ETR_CTX_GAME = 13, ETR_PR_SPLITS = 2, ETR_PR_KMAX = 6,         // [jobs2 3.12] 4 -> 6: room for the pieces a finished thread takes (PARREC_STEAL)
    ETR_CTX_CHUNK0 = ETR_CTX_GAME,
    ETR_CTX_REC = ETR_CTX_CHUNK0 + ETR_PR_SPLITS * ETR_PR_KMAX,   // 25
    ETR_CTX_TAIL0 = ETR_CTX_REC,
    ETR_CTX_ALL = ETR_CTX_TAIL0 + ETR_PR_SPLITS                    // 27 (vkn_mt: VKN_MT_CTX_MAX 32)
};
_Static_assert(ETR_CTX_ALL + 1 <= 32, "vkn_mt holds 32 contexts (+1: 'no context')");
#ifdef __cplusplus
extern "C" {
#endif
// The engine context struct a recorder works on: the game's (main+0x788ab20 + 8 * i) for i < 13, the shadow copy for a chunk recorder
// while its chunk records; NULL = none. (hle_etr_vkn_parrec.c; weak users fall back to the game's table.)
const uint8_t *etr_ctx_engine(int i);
const char *etr_ctx_name(int i);   // "DEPTH_OCCLUSION", ..., "DEPTH_OCCLUSION#2", "OPAQUE.tail" ("?" out of range)
#ifdef __cplusplus
}
#endif
#endif
