// [ETERNAL] Tegra block-linear address math of the GPU deswizzle, one text for both sides: xbg_deswizzle.comp includes it as GLSL,
// tests/gpu_deswizzle_test.cpp as C++ (uint = uint32_t) and checks it against nvn_bl_offset / nvn_deswizzle (dm/gfx/tex/nvn_deswizzle.c).
// It mirrors nvn_bl_offset term by term in 32-bit arithmetic: gpudesw::upload (xbg_game.cpp) only hands the shader storage below 2^31 bytes.
//   GOB = 64 bytes x 8 rows = 512 bytes; block = 1 GOB wide x 2^th GOBs high x 2^td GOBs deep; blocks fill the level x -> y -> z.
// Keep it valid in both languages: uint only, u-suffixed literals, no overloads, no out parameters.
#ifndef XBG_DESWIZZLE_MATH_H
#define XBG_DESWIZZLE_MATH_H
#ifdef __cplusplus
#include <stdint.h>
typedef uint32_t uint;
#endif
// Offset of (x byte, y row) inside its GOB (x a multiple of 16 here: 16 bytes are contiguous in a GOB)
uint desw_gob(uint x, uint y) { return (x % 64u / 32u) * 256u + (y % 8u / 2u) * 64u + (x % 32u / 16u) * 32u + (y % 2u) * 16u + x % 16u; }
// = nvn_bl_offset(x, y, z, row_bytes, rows, th, td): block-linear byte offset from the start of this level and layer
uint desw_bl(uint x, uint y, uint z, uint row_bytes, uint rows, uint th, uint td) {
    uint bh = 1u << th, bd = 1u << td;
    uint gobs_x = (row_bytes + 63u) / 64u, blocks_y = (rows + 8u * bh - 1u) / (8u * bh);
    uint block = 512u * bh * bd;
    return (z / bd) * gobs_x * blocks_y * block + (y / (8u * bh)) * gobs_x * block + (x / 64u) * block
         + ((z % bd) * bh + (y % (8u * bh)) / 8u) * 512u + desw_gob(x, y);
}
// One invocation = one 16-byte piece of one row of one slice; idx counts pieces row by row, slice by slice (segs pieces a row)
uint desw_x(uint idx, uint segs) { return idx % segs * 16u; }
uint desw_y(uint idx, uint segs, uint rows) { return idx / segs % rows; }
uint desw_z(uint idx, uint segs, uint rows) { return idx / segs / rows; }
// Linear destination of (x, y, z): the CPU path's layout (nvn_deswizzle: slice k at k x pitch x rows, rows pitch bytes apart)
uint desw_dst(uint x, uint y, uint z, uint rows, uint pitch) { return (z * rows + y) * pitch + x; }
#endif
