// [ETERNAL route B] Roadmap 2.6, first part (docs/NATIVE_ROADMAP_2026-11-27.md "2.6 Пре-пасс только для крупного — сначала счёт"):
// the census of a "pre-pass only for big occluders" policy, DM_VK_NATIVE=1 only. OFF by default (a diagnostic): DM_VK_NATIVE_PREBIG_COUNT=1.
// Nothing drawn changes; the draw path (hle_etr_vkn_draw.c pb_hook) tells this file about every draw of the pre-pass (DEPTH_OCCLUSION and
// its P3 chunks) and of OPAQUE (and its chunks), after the draw's pipeline is chosen.
//
// What it measures (four lines "[vkn] prebig [2.6 count]" every 10 s, since the install: per frame and shares):
//   - every pre-pass draw: its indices (classes <64 / <256 / <1K / <4K / <16K / more), depth-only or with colour, "в" writer / own fragment
//     stage / plain, direct / indirect;
//   - a sampled pre-pass draw (1 in DM_VK_NATIVE_PREBIG_EVERY, default 16) of a program whose culling GS left the pipelines (3.15: ~95 % of
//     the pre-pass): its SCREEN SIZE - up to DM_VK_NATIVE_PREBIG_TRIS (64) of its triangles, evenly spread, through the compute cull's CPU
//     path (hle_etr_vkn_ncull.h: the affine leaves of the decompiled vertex shader, the GS's tests) - the rasterised area of the front,
//     unculled triangles cut to the viewport, scaled to the draw (pixels before the depth test = the pre-pass fill of that draw); a triangle
//     across the camera plane marks the draw "near" = big. Classes <16 / <64 / <256 / <1K / <4K / <16K / more px, or "no data" (reasons);
//   - a sampled pre-pass draw with a "в" writer: whether its bracket came out visible or hidden (the flag ring read 5 frames later): a
//     skipped draw has no flag, so its OPAQUE twin is drawn always - the hidden ones are new OPAQUE work;
//   - every OPAQUE draw: its depth state (test / write / compare, the pipeline word) by draws and indices, and - its pre-pass twin found by
//     (index address, count), or for an indirect one (DM_VK_NATIVE_CULL: drawn from the records) by the record its
//     pre-pass twin's culling GS word names - the twin's size classes: the OPAQUE draws that rely on the pre-pass depth (EQUAL, or a test without a write)
//     whose twin a threshold would skip.
// Then the policies: "skip if pixels < T" (T = 64, 256, 1K, 4K) and "skip if indices < N" (N = 256, 1K): draws, indices, pixels dropped
// from the pre-pass, hidden share among them, OPAQUE twins at risk.
#ifndef DM_HLE_ETR_VKN_PREBIG_H
#define DM_HLE_ETR_VKN_PREBIG_H
#include <stdint.h>
#include "hle_etr_vkn_ncull.h"

enum { ETR_PB_IC = 6,      // index classes
       ETR_PB_PC = 8,      // pixel classes: 7 + "no data" (ETR_PB_PNONE)
       ETR_PB_PNONE = 7,
       ETR_PB_DC = 17 };   // depth states: 0 = no test, 1 + (write ? 8 : 0) + (NVN compare - 1)

// ---- pure (host-tested) ----
int etr_vkn_prebig_icls(uint32_t count);          // <64, <256, <1K, <4K, <16K, more -> 0..5
int etr_vkn_prebig_pcls(double px, int near);     // <16, <64, <256, <1K, <4K, <16K, more -> 0..6 (near: 6)
int etr_vkn_prebig_dstate(uint64_t word, int has_depth);   // the pipeline word's depth state (vkn_pso_decode) -> 0..16
int etr_vkn_prebig_role(int ctx);                  // 1 pre-pass (5, chunks of split 0), 2 OPAQUE (7, chunks of split 1), 0 other
// The area of triangle xy (screen pixels) cut to rect {x0, y0, x1, y1} (Sutherland-Hodgman, shoelace).
double etr_vkn_prebig_clip_area(const float xy[6], const float rect[4]);
// The flag ring word of a bracket read back: 1 visible (= its stamp), 0 hidden (an older stamp or 0), -1 overwritten (a newer stamp).
int etr_vkn_prebig_flag(uint32_t flag, uint32_t stamp);
typedef struct etr_vkn_pb_meas { double area; uint32_t tris, vis, near; } etr_vkn_pb_meas;
// One evaluated triangle: cls = ETR_NC_T_* of the GS's tests, near = a vertex across the camera plane (out-code bit 64).
void etr_vkn_prebig_tri(etr_vkn_pb_meas *m, const float xy[6], int cls, int near, const float rect[4]);

// ---- the draw path ----
typedef struct etr_vkn_prebig_draw {
    int ctx;
    uint32_t count;              // indices (0 = indirect)
    uint8_t indirect, kind;      // kind: 0 plain, 1 "в" writer, 2 own fragment stage
    uint8_t nrt, has_depth;      // the pipeline key's colour targets / depth target
    uint8_t sampled;             // etr_vkn_prebig_sample said yes
    uint64_t ib, word;           // index list (guest address), the pipeline key's word
    uint64_t rec;                // the DrawElementsIndirect record: a pre-pass draw's (its culling GS word's slot), an OPAQUE indirect draw's argument
    uint32_t stamp;              // the writer's bracket stamp (0 = none)
    uint32_t w, h; float vp[4];  // the pass size, the draw's viewport (x, y, w, h)
} etr_vkn_prebig_draw;
void etr_vkn_prebig_install(void);       // hle_etr_vkn_draw.c's install (=1): the switches
int etr_vkn_prebig_on(void);
int etr_vkn_prebig_sample(int ctx);      // a pre-pass draw: 1 = sampled (give it the screen data when there is any)
// in = the compute cull's inputs of this draw (hle_etr_vkn_draw.c nc_fill), NULL = none (no dropped culling GS / not sampled / OPAQUE).
void etr_vkn_prebig_note(const etr_vkn_prebig_draw *d, const etr_vkn_ncull_in *in);
void etr_vkn_prebig_census(void);

// ---- host-test doors ----
uint64_t etr_vkn_prebig_stat(const char *name);
void etr_vkn_prebig_test_reset(int on, int every, int tris);
void etr_vkn_prebig_test_frame(uint64_t frame);                 // the frame counter (else etr_vkn_frame_presents)
void etr_vkn_prebig_test_flags(const uint32_t *ring, uint32_t n);   // the flag ring (else vkn_vis's)
#endif
