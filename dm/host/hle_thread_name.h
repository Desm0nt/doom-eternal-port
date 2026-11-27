// [ETERNAL route B 0.5 27.11] The host name of a guest thread (docs/NATIVE_ROADMAP_2026-11-27.md step 0.5): every game thread used to be
// "org.doometernal.port" in simpleperf / top / tombstones. hle_thread.c names each guest pthread after the game's nn::os name
// (ThreadType + THR_NAME_OFF) when it starts and again every 4096 SVCs of the thread (the game may rename a running thread: SetThreadName
// is no SVC). Pure helpers here: the host tests include this header alone.
#ifndef DM_HLE_THREAD_NAME_H
#define DM_HLE_THREAD_NAME_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// out[16] = a Linux comm (15 chars + NUL) for the guest name `guest` (NULL / "" / "?" = unknown): printable ASCII only (anything else -> '_'),
// a name longer than 15 keeps its first 10 and last 4 characters around '~' (the job workers differ in their tails: "...Worker_12");
// unknown -> "g<handle>p<prio>c<core>" (all threads of one priority / core look alike, still apart by handle).
static inline void dm_thread_comm(const char *guest, uint32_t handle, int prio, int core, char out[16]) {
    char s[64]; size_t n = 0;
    if (guest) for (const unsigned char *p = (const unsigned char *)guest; *p && n < sizeof s - 1; p++) s[n++] = (char)(*p > 0x20 && *p < 0x7f ? *p : '_');
    s[n] = 0;
    while (n && s[n - 1] == '_') s[--n] = 0;   // (trailing blanks)
    if (!n || !strcmp(s, "?")) { snprintf(out, 16, "g%xp%dc%d", (unsigned)handle, prio, core); return; }
    if (n <= 15) { memcpy(out, s, n + 1); return; }
    memcpy(out, s, 10); out[10] = '~'; memcpy(out + 11, s + n - 4, 4); out[15] = 0;
}

#endif
