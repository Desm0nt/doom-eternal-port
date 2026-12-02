// [ETERNAL route B, roadmap 5.7 2.12] TAA and the last pass for the phone: our own fragment modules (pure C, no Vulkan, no state; host
// tests use it alone). docs/NATIVE_ROADMAP_2026-11-27.md step 5.7; the driver side (switch, census, =2 comparison) is hle_etr_vkn_taalite.c.
//
// Two full-screen passes of the frame's end get our own fragment stage in place of the translated one (same interface, same texels,
// the same algorithm - see the .frag files for what changes and why):
//   ETR_TL_TAA  878e6df8b2c02192 `drawtaa` (POST_PROCESS_GUI): restructured so it does not spill (Mali-G52 load/store bound 57 -> T 10
//               cycles a pixel, no stack; A750 12 -> 8 registers, 8 -> 12 waves); the 3x3 neighbourhood in 16 bits
//   ETR_TL_UP   075e875d58d544ba `drawviewcolorupsample` (END_FRAME): the sRGB decode / encode round trip skipped where the interface
//               layer is empty (Mali-G52 62 -> 32 registers, 7.3 -> 4.0 arithmetic cycles a pixel there); otherwise the module's math
// The game's shader text is not shipped: these are our own modules, written for the interface the translator gives those keys.
#ifndef DM_HLE_ETR_VKN_TAALITE_SPV_H
#define DM_HLE_ETR_VKN_TAALITE_SPV_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { ETR_TL_TAA, ETR_TL_UP, ETR_TL_N };
// ETR_TL_* of a fragment key, -1 = not ours.
int etr_vkn_taalite_kind(uint64_t fs_key);
uint64_t etr_vkn_taalite_key(int kind);
const char *etr_vkn_taalite_name(int kind);
// Our module of a kind (static words), NULL = no such kind.
const uint32_t *etr_vkn_taalite_words(int kind, size_t *n);
// The module's resources: (binding, Vulkan descriptor type, the translator's source, its slot / bank word) - every one must be in the
// bundle's binding table with the same type and source, else the translated module stays.
typedef struct { uint32_t binding, type, source, slot; } etr_tl_res;
const etr_tl_res *etr_vkn_taalite_res(int kind, uint32_t *n);
// The bundle's binding table (xbg_shader_binding records of 32 bytes: binding, type, count, bytes, source, slot, sampler_slot, flags)
// against the module of `kind`: 0 = the module fits (every resource present, one descriptor each, same type and source; a texture's
// bank word the same), else a reason (why: text).
enum { ETR_TL_OK, ETR_TL_W_KIND, ETR_TL_W_MISSING, ETR_TL_W_TYPE, ETR_TL_W_SOURCE, ETR_TL_W_COUNT, ETR_TL_W_N };
int etr_vkn_taalite_iface(int kind, const void *binds, uint32_t nbind, char *why, size_t wn);
const char *etr_vkn_taalite_why(int w);

#ifdef __cplusplus
}
#endif
#endif
