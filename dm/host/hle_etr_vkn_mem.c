// [ETERNAL route B, roadmap 7.1 3.12] The memory line for the weak class: the phone's RAM against what the process holds, in one place.
// "[vkn] memory (7.1): RAM total T MB (small / normal, DM_RAM_SMALL_MB), available A MB, process RSS R MB (peak P); route B: images B MB
// (lazy L MB of N MB wanted), arenas U MB used of V MB reserved, modules M MB; small-RAM defaults: DM_ALIAS_KEEP_MB k, DM_VK_NATIVE_SHLIB_MB s"
// Printed from the 10 s census when RSS or MemAvailable moved by 64 MB or more since the last line (and the first time). The first run on
// the owner's Adreno 618 (4-6 GB) reads it next to "[vkn] textures:" (process RSS there too) and "[mem] alias": what the low-memory killer
// sees (RSS) and how close MemAvailable came to zero. Nothing here changes memory; the small-RAM defaults are hle_ram.h's.
#include "hle.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_heap.h"
#include "hle_ram.h"

void etr_vkn_mem_census(void);   // (called through a weak reference by hle_etr_vkn.c)
static long status_kb(const char *field) {   // /proc/self/status field in kB (-1 = not readable)
    FILE *f = fopen("/proc/self/status", "r"); if (!f) return -1;
    char ln[160]; long kb = -1; const size_t fl = strlen(field);
    while (fgets(ln, sizeof ln, f)) if (!strncmp(ln, field, fl) && ln[fl] == ':') { kb = strtol(ln + fl + 1, NULL, 10); break; }
    fclose(f);
    return kb;
}
void etr_vkn_mem_census(void) {
    static long last_rss = -1000000, last_av = -1000000;
    const long tot = dm_meminfo_mb("MemTotal"), av = dm_meminfo_mb("MemAvailable"), rss = status_kb("VmRSS") / 1024, hwm = status_kb("VmHWM") / 1024;
    if (labs(rss - last_rss) < 64 && labs(av - last_av) < 64) return;
    last_rss = rss; last_av = av;
    const int small = dm_ram_small_of(tot);
    vkn_heap_stats h; memset(&h, 0, sizeof h); vkn_heap_stats_get(&h);
    uint64_t used[VKN_ARENAS], res[VKN_ARENAS]; memset(used, 0, sizeof used); memset(res, 0, sizeof res); vkn_arena_stats(used, res);
    uint64_t au = 0, ar = 0; for (int i = 0; i < VKN_ARENAS; i++) { au += used[i]; ar += res[i]; }
    const char *ek = getenv("DM_ALIAS_KEEP_MB"), *es = getenv("DM_VK_NATIVE_SHLIB_MB");
    LOG("[vkn] memory (7.1): RAM total %ld MB (%s, DM_RAM_SMALL_MB %ld), available %ld MB, process RSS %ld MB (peak %ld); route B: images %.0f MB "
        "(lazy %.0f MB, all live images would need %.0f MB), arenas %.0f MB used of %.0f MB reserved, modules %.1f MB; small-RAM defaults: "
        "DM_ALIAS_KEEP_MB %s%ld, DM_VK_NATIVE_SHLIB_MB %s%d",
        tot, small ? "SMALL" : "normal", dm_ram_small_mb(), av, rss, hwm, (h.bound_bytes) / 1048576.0, h.lazy_bytes / 1048576.0, h.need_bytes / 1048576.0,
        au / 1048576.0, ar / 1048576.0, h.module_bytes / 1048576.0, ek && *ek ? "env " : "", ek && *ek ? atol(ek) : dm_ram_alias_keep_default(small),
        es && *es ? "env " : "", es && *es ? atoi(es) : dm_ram_shlib_mb_default(small));
}
