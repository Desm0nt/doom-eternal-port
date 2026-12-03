// Minimal Windows.h for building powzix/ooz (Kraken decoder) with GCC / Clang on Linux / macOS (x86-64): setup builds
// tools/.runtime/libooz.so from tools/ooz with -I tools/ooz_dll/posix. Only what kraken.cpp, bitknit.cpp and lzna.cpp use.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <x86intrin.h>
#include <dlfcn.h>
#include <time.h>
#define __forceinline inline __attribute__((always_inline))
#define __declspec(x)
#define __int64 long long
#define WINAPI
typedef int BOOL; typedef unsigned long DWORD; typedef void *HMODULE; typedef void *HINSTANCE; typedef void *HANDLE; typedef void *FARPROC;
typedef union { struct { uint32_t LowPart; int32_t HighPart; }; long long QuadPart; } LARGE_INTEGER;
static inline unsigned char _BitScanReverse(unsigned long *i, uint32_t m) { if (!m) return 0; *i = 31 - __builtin_clz(m); return 1; }
static inline unsigned char _BitScanForward(unsigned long *i, uint32_t m) { if (!m) return 0; *i = __builtin_ctz(m); return 1; }
#define _byteswap_ulong(x) __builtin_bswap32(x)
#define _byteswap_uint64(x) __builtin_bswap64(x)
#define _byteswap_ushort(x) __builtin_bswap16(x)
static inline uint32_t _rotl_dm(uint32_t x, int n) { n &= 31; return n ? (x << n) | (x >> (32 - n)) : x; }
#ifndef _rotl
#define _rotl(x, n) _rotl_dm((x), (n))
#endif
static inline BOOL QueryPerformanceCounter(LARGE_INTEGER *c) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); c->QuadPart = (long long)t.tv_sec * 1000000000LL + t.tv_nsec; return 1; }
static inline BOOL QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 1000000000LL; return 1; }
static inline HMODULE LoadLibraryA(const char *n) { (void)n; return 0; }
#define LoadLibrary LoadLibraryA
static inline FARPROC GetProcAddress(HMODULE m, const char *n) { (void)m; (void)n; return 0; }
