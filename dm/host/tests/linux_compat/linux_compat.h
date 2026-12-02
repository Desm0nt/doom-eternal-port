// [5.5f.3 / 5.5f.5] Host tests on WSL (glibc): the few Apple / bionic names hle_fs.c uses, as dm_android_compat.h gives them on Android
// (that header is Android-only: on glibc getdtablesize would clash). Force-included by fs_audio_wsl_test.sh.
#pragma once
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
static inline uint64_t clock_gettime_nsec_np(clockid_t c) { struct timespec ts; if (clock_gettime(c, &ts)) return 0; return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
#if !defined(__GLIBC__) || __GLIBC__ < 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ < 38)
static inline size_t strlcpy(char *d, const char *s, size_t n) { size_t l = strlen(s); if (n) { size_t k = l < n - 1 ? l : n - 1; memcpy(d, s, k); d[k] = 0; } return l; }
#endif
int clonefile(const char *src, const char *dst, int flags);   // dm/android/compat/clonefile.c (built into the test)
#ifndef RENAME_SWAP
#define RENAME_SWAP (1u << 1)
#endif
static inline int renamex_np(const char *from, const char *to, unsigned flags) { return (int)syscall(__NR_renameat2, AT_FDCWD, from, AT_FDCWD, to, flags & RENAME_SWAP ? (1u << 1) : 0u); }
#define st_mtimespec st_mtim
#define st_atimespec st_atim
#define st_ctimespec st_ctim
