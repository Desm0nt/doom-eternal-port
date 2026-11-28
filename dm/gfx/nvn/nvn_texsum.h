// [ghost5 28.11] Texture content checksums by texture id, the same lines on both paths (the gate glass's small textures, the ghost hunt:
// docs/GHOST_MAP_HANDOFF_2026-11-28.md). Off by default; DM_VK_NATIVE_TEXSUM=<ids> (route B, path 1) / DM_GFX_TEXSUM=<ids> (the old
// path, path 0): ids separated by commas (up to 16). Logged as "[dm] texsum <path> ..." lines:
//   reg    - the id registered: texture serial, NVN format, size, levels, storage bytes, crc32 of the storage + its first 32 bytes;
//   fill / upload - a fill (route B, hle_etr_vkn_texfill.c, by its signal; "filled" also gives the crc32 + first bytes of what went into
//            the image for that level / layer) or an upload (old path, xbg_game.cpp image get) of a watched texture: the storage crc then;
//   frame  - every 15 frames the storage is hashed again: a line when it changed since the last line, plus the first 8 checks after a
//            registration and one every 300 frames ("same");
//   release - the texture was finalized (its storage is no longer read).
// Storage over 4 MB is not hashed by the frame check. Log only: nothing changes for the game.
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int dm_texsum_on(int path);   // 1 = this path watches some ids
void dm_texsum_reg(int path, uint32_t id, uint64_t serial, const void *mem, uint64_t size, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels);
// what: the event ("upload", "re-upload", "signal range", "filled" ...); out / nout: the bytes that went into the image (NULL = not known)
void dm_texsum_fill(int path, const char *what, uint64_t serial, const void *mem, uint64_t size, const void *out, uint64_t nout, unsigned level, unsigned layer);
void dm_texsum_release(int path, uint64_t serial);
void dm_texsum_frame(int path, uint64_t frame);
uint32_t dm_texsum_crc32(const void *p, uint64_t n);
#ifdef __cplusplus
}
#endif
