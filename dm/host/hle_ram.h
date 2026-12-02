// [ETERNAL roadmap 7.1 3.12] The RAM class of the phone (header only, pure C): the owner's Adreno 618 phones have 4-6 GB, the Mi 14 Ultra 16.
// Small RAM = MemTotal below DM_RAM_SMALL_MB (default 7000: a "6 GB" phone reports ~5.5 GB, an "8 GB" one ~7.3-7.6 GB). On small RAM two
// memory holders of ours that never change the picture take smaller defaults (an environment value always wins):
//   DM_ALIAS_KEEP_MB      (hle_svc.c, 6.5: unmapped guest pages kept resident for the next map)   256 -> 64
//   DM_VK_NATIVE_SHLIB_MB (hle_etr_vkn_shlib.c, 3.2: shader bundle bytes kept in memory)          48 -> 16
// Both only cost a little load time when smaller (more remaps / bundle reads), never a texel. The quality knobs (the game's streaming
// pool, texture detail) are not touched: owner's rule - docked quality; a lighter mode only as a gear option.
#ifndef DM_HLE_RAM_H
#define DM_HLE_RAM_H
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// /proc/meminfo field in MB (-1 = not readable). Not cached: callers read it once at their own decision.
static inline long dm_meminfo_mb(const char *field) {
    FILE *f = fopen("/proc/meminfo", "r"); if (!f) return -1;
    char ln[160]; long kb = -1; const size_t fl = strlen(field);
    while (fgets(ln, sizeof ln, f)) if (!strncmp(ln, field, fl) && ln[fl] == ':') { kb = strtol(ln + fl + 1, NULL, 10); break; }
    fclose(f);
    return kb < 0 ? -1 : kb / 1024;
}
static inline long dm_ram_small_mb(void) { const char *e = getenv("DM_RAM_SMALL_MB"); return e && *e ? atol(e) : 7000; }
// 1 = small RAM; total_mb < 0 (not readable) = not small (the old defaults)
static inline int dm_ram_small_of(long total_mb) { return total_mb > 0 && total_mb < dm_ram_small_mb(); }
static inline int dm_ram_small(void) { return dm_ram_small_of(dm_meminfo_mb("MemTotal")); }
static inline long dm_ram_alias_keep_default(int small) { return small ? 64 : 256; }
static inline int dm_ram_shlib_mb_default(int small) { return small ? 16 : 48; }

#endif
