// [ETERNAL route B, fast33 27.11] The ghost's storage watch (hle_etr_vkn_ghost.c; docs/NATIVE_PLAN_2026-11-25.md «[fast33 27.11] призрак»).
// The textures the two dumped ghost programs sample (DM_VK_NATIVE_DRAWDUMP: viewcolornormal reads #38, the END_FRAME composite reads #270 and
// #2c1) are watched by their STORAGE RANGE: every later event that touches that range is named and counted - a pass / clear / storage write
// of any image over it, a texture made / finalized / filled from the CPU over it, a buffer write of game memory into it (CopyBufferToBuffer
// destination, ClearBuffer, an UpdateUniformBuffer, a storage buffer bound for a draw / dispatch), a memory pool made / finalized over it,
// a new registration of a watched texture id. The old path's twin is DM_GFX_GHOSTWATCH (xbg_game.cpp ghostw). Log only: nothing is drawn differently.
// DM_VK_NATIVE_GHOSTWATCH: 1 = on (the default at DM_VK_NATIVE=1 while DRAWDUMP lists keys), 0 = off.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "../gfx/nvn/nvn_tex.h"
#include "../gfx/vkn/vkn_heap.h"
#ifdef __cplusplus
extern "C" {
#endif
enum { ETR_GW_BIT = 0x40 };   // vkn_img.alias (owner bits): the image lies over a watched storage range
enum { ETR_GW_IMG,            // an image over the range written (pass / clear / storage draw / storage dispatch / alias copy: vkn_img.wkind)
       ETR_GW_COPY,           // CopyBufferToBuffer destination
       ETR_GW_CLEARBUF,       // ClearBuffer
       ETR_GW_SSBO_BIND,      // BindStorageBuffer (any stage)
       ETR_GW_SSBO_DRAW,      // a storage buffer of a draw (resolved for its set)
       ETR_GW_SSBO_DISP,      // a storage buffer of a dispatch
       ETR_GW_TEX_INIT,       // a texture made over the range (nvnTextureInitialize)
       ETR_GW_TEX_FINI,       // a texture over the range finalized
       ETR_GW_FILL,           // a CPU fill of a texture over the range (hle_etr_vkn_texfill.c, by its signal)
       ETR_GW_REG,            // a watched texture id registered again
       ETR_GW_POOL_INIT,      // a memory pool made over the range
       ETR_GW_POOL_FINI,      // a memory pool over the range finalized
       ETR_GW_UBO,            // UpdateUniformBuffer into the range (route B keeps its bytes in the ring; the old path writes game memory)
       ETR_GW_N };
typedef struct etr_gw_tex { const void *obj; uint64_t serial; const uint8_t *lo; uint64_t size; nvn_texdesc d; vkn_img *img; } etr_gw_tex;
void etr_vkn_ghost_install(int want);   // reads DM_VK_NATIVE_GHOSTWATCH once (want: the default)
int etr_vkn_ghost_level(void);          // 0 off / 1 on (-1 before the install = off)
int etr_vkn_ghost_any(void);            // a range is watched (cheap: one atomic load)
// hle_etr_vkn_draw.c draw_dump: a texture id a dumped draw samples -> its storage is watched (once a storage start; up to 8 ranges)
void etr_vkn_ghost_watch_id(uint32_t id, const char *why);
int etr_vkn_ghost_watch_range(const etr_gw_tex *t, uint32_t id, const char *why);   // 1 = new watch, 0 = known / off, -1 = table full
// events (each returns 1 when it touched a watched range)
int etr_vkn_ghost_img(vkn_img *im, int ctx, int kind);                             // im carries ETR_GW_BIT; kind = VKN_WK_*
int etr_vkn_ghost_mem(int ev, int ctx, uint64_t addr, uint64_t n);                 // ETR_GW_COPY .. ETR_GW_SSBO_DISP
int etr_vkn_ghost_tex(int ev, const etr_gw_tex *t, int detail);                    // ETR_GW_TEX_INIT / _FINI / _FILL (detail: the fill signal)
int etr_vkn_ghost_reg(uint32_t id, const void *obj, uint64_t serial, const vkn_img *img);
int etr_vkn_ghost_pool(int ev, const void *lo, uint64_t size);
void etr_vkn_ghost_census(void);        // every 10 s (hle_etr_vkn_tex.c census): a line per watch and the event table, when something changed
uint64_t etr_vkn_ghost_stat(const char *name);   // tests: "watches", "events", "ev.<n>", "full", "dropped"
void etr_vkn_ghost_test_reset(int level);
#ifdef __cplusplus
}
#endif
