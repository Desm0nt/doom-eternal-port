// [ETERNAL route B] DM_VK_NATIVE as the boot reads it (hle_etr_vkn.c etr_vkn_boot; pure, header only: the host test uses it too).
//   unset / "" / "0"  0 = the old path, untouched (nothing of route B runs);
//   "2"               2 = alongside: the old path draws, our driver sets itself up next to it and counts (later packages: verify);
//   "1"               1 = our driver only ([2.1 25.11] reachable: frames are recorded, submitted and presented by route B; until
//                     package 2.3 (draws) they are empty - black - frames);
//   anything else     0, *why says so.
#ifndef DM_HLE_ETR_VKN_MODE_H
#define DM_HLE_ETR_VKN_MODE_H
#include <stddef.h>

static inline int etr_vkn_parse_mode(const char *e, const char **why) {
    if (why) *why = NULL;
    if (!e || !*e || (e[0] == '0' && !e[1])) return 0;
    if (e[0] == '2' && !e[1]) return 2;
    if (e[0] == '1' && !e[1]) return 1;   // [2.1 25.11]
    if (why) *why = "not a mode (0 = old path, 2 = alongside, 1 = our driver only)";
    return 0;
}
#endif
