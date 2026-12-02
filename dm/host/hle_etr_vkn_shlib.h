// [ETERNAL route B] Package 3.2: route B's own shader library (hle_etr_vkn_shlib.c; docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.2).
#ifndef DM_HLE_ETR_VKN_SHLIB_H
#define DM_HLE_ETR_VKN_SHLIB_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

// 1 = the library serves route B's bundle readers (DM_VK_NATIVE=1 and DM_VK_NATIVE_SHLIB != 0, read once); 0 = they read the files as before.
int etr_vkn_shlib_on(void);
// The bundle <packs>/<key>.xgs as the translator's loader takes it (xbg_game.cpp make_shader: header and extent checks, then the SPIR-V of
// <parent of packs>/spv-override/<key>.spv in place of the bundle's when that file is a valid module), as a malloc'ed copy in .xgs layout
// (with an override, header.spirv_bytes is the override's). NULL = no bundle (*len = 0) or not usable (*len = its length, 0 < *len:
// wrong size / unreadable / bad header). With the library off: the file as it is (today's readers). Any thread.
uint8_t *etr_vkn_shlib_bundle(uint64_t key, size_t *len);
// [5.5f.6 / review 18] the same, with why (NULL allowed): ETR_SHL_OK, ETR_SHL_MISSING (a confirmed "no such file": remembered),
// ETR_SHL_REFUSED (bad size / header / extent: remembered), ETR_SHL_TRANSIENT (ENOMEM / EIO / EINTR / EMFILE / EACCES / a short read: NOT
// remembered - the same key is read again 100 ms later; a caller should try again later instead of failing for good). With the library
// off, the file as it is, why by the read alone.
enum { ETR_SHL_OK = 0, ETR_SHL_MISSING = 1, ETR_SHL_REFUSED = 2, ETR_SHL_TRANSIENT = 3 };
uint8_t *etr_vkn_shlib_bundle_why(uint64_t key, size_t *len, int *why);
// [5.5f.10 / review 11] the header and the vertex input locations of <key>.xgs without its SPIR-V (one pread of at most 8.1 KB, the
// translator's checks with the file's size as the extent; nothing kept in the cache). Returns ETR_SHL_* (o filled when OK; o->len = the
// file's length), or -1 = the library is off / has no directory yet (the caller reads the whole bundle as before).
typedef struct { uint32_t stage, nbind, ninput, c1_bytes, nwords; uint32_t inputs[16]; uint64_t len; } etr_shh;
int etr_vkn_shlib_head(uint64_t key, etr_shh *o);
typedef struct { uint64_t calls, reads, bytes, hits, missing, refused, transient, transient_wait, heads, head_bytes, head_mem; } etr_shl_stats;
void etr_vkn_shlib_stats(etr_shl_stats *o);
// host tests: the next n reads (whole or header) fail with errno err (a temporary failure unless err is ENOENT / ENOTDIR / ENAMETOOLONG)
void etr_vkn_shlib_test_fail(int n, int err);
// Parsed view of a bundle (pointers into b, which etr_vkn_shlib_bundle returned): 0 = ok, -1 = bad header / extent.
typedef struct { uint32_t stage, nbind, ninput, c1_bytes, nwords; const uint8_t *bind, *c1; const uint32_t *inputs; const uint8_t *spirv; } etr_shb;
int etr_vkn_shlib_parse(const uint8_t *b, size_t len, etr_shb *out);
void etr_vkn_shlib_census(void);
// host tests: forget the decisions and the cache (a new directory / switches)
void etr_vkn_shlib_test_reset(int on, const char *dir, uint64_t cap_bytes);
#ifdef __cplusplus
}
#endif
#endif
