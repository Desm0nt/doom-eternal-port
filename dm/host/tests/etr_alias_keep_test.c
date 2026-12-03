// [ETERNAL 6.5, 3.12] Host test of DM_ALIAS_KEEP_MB (hle_svc.c MapPhysicalMemory / UnmapPhysicalMemory): WSL gcc, plain / ASan.
// hle_svc.c is compiled with its arm64 counter reads replaced by a constant (etr_alias_keep_test.sh), the rest as in the build.
// Checks: a kept Unmap leaves the pages accessible (write(2) from them succeeds) while QueryMemory reports them free; the next Map of
// them reads zero; beyond the cap and over (once) shared pages the Unmap closes the pages as before (write(2) -> EFAULT); with
// DM_ALIAS_KEEP_MB=0 every Unmap closes them; the "[mem] alias" line comes out.
#include "hle.h"
#include <errno.h>
#include <unistd.h>
#include <time.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

// what hle_svc.c links against in the full build
struct dm_flags g_flag; module_t g_mod[MAX_MOD]; int g_nmod;
void dm_backtrace(uint64_t fp) { (void)fp; }
uint64_t dm_entropy64(void) { return 4; }
void dm_eternal_gprintf_patch(void *m) { (void)m; }
void dm_etr_jobs_patch(module_t *m) { (void)m; }
void dm_etr_jobs2_patch(module_t *m) { (void)m; }   // [relmods] hle_etr_jobs2.c (jobs2 3.12 added the call in hle_svc.c; this test does not link it)
int dm_etr_wide_pool_add(void) { return 0; }   // [defaults 3.12] hle_etr_wide.c (wide 3.12 added the calls in hle_svc.c; this test does not link it)
void dm_etr_wide_patch(uint8_t *base, size_t size) { (void)base; (void)size; }
void dm_guest_write_prepare(void *p, size_t n) { (void)p; (void)n; }
int dm_nativeos_sem_release(void) { return 0; }
int dm_ntime_census_on(void) { return 0; }
void dm_ntime_count_svc(void) {}
void dm_nvn_alias_remapped(const void *p, size_t n, int apply) { (void)p; (void)n; (void)apply; }
int dm_nvn_phys_live(const void *p, size_t n) { (void)p; (void)n; return 0; }
void dm_thread_wait_snapshot(void) {}
void guest_clock_read_wait(void) {}
uint64_t dm_guest_tick(void) { return 0; }
void hlecount_svc(int num) { (void)num; }
module_t *module_of(const void *p) { (void)p; return NULL; }
uint64_t now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
void *pthread_get_stackaddr_np(pthread_t t) { (void)t; return NULL; }
size_t pthread_get_stacksize_np(pthread_t t) { (void)t; return 0; }
uint64_t svc_host_call(int num, uint64_t *regs) { (void)num; (void)regs; return 0; }
uint64_t svc_thread(int num, uint64_t *regs) { (void)num; (void)regs; return 0; }
int thr_limit_used(void) { return 0; }

uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr);
void dm_alias_mark_shared(const void *p, size_t n);
static uint64_t info(int id) { uint64_t r[32] = {0, (uint64_t)id, 0, 0}; svc_dispatch(0x29, r, 0); return r[1]; }
static int map(uint8_t *p, size_t n) { uint64_t r[32] = {(uint64_t)(uintptr_t)p, n}; svc_dispatch(0x2C, r, 0); return (int)r[0]; }
static int unmap(uint8_t *p, size_t n) { uint64_t r[32] = {(uint64_t)(uintptr_t)p, n}; svc_dispatch(0x2D, r, 0); return (int)r[0]; }
static int readable(const void *p) { int fd[2]; if (pipe(fd)) return -1; ssize_t w = write(fd[1], p, 1); int e = errno; close(fd[0]); close(fd[1]); return w == 1 ? 1 : e == EFAULT ? 0 : -1; }
static uint32_t query_state(const uint8_t *p) { uint8_t mi[40] = {0}; uint64_t r[32] = {(uint64_t)(uintptr_t)mi, 0, (uint64_t)(uintptr_t)p}; svc_dispatch(0x06, r, 0); uint32_t st; memcpy(&st, mi + 16, 4); return st; }

int main(int argc, char **argv) {
    const int keep = argc > 1 ? atoi(argv[1]) : 1;   // the cap in MB for this run (0 = off)
    char mb[16]; snprintf(mb, sizeof mb, "%d", keep); setenv("DM_ALIAS_KEEP_MB", mb, 1); setenv("DM_ALIAS_STAT_S", "1", 1);
    uint8_t *A = (uint8_t *)(uintptr_t)info(2); const uint64_t cap = info(3);
    CHECK(A && cap >= (64ull << 20), "alias region %p + %#llx", (void *)A, (unsigned long long)cap);
    // 1. map 256 KB, write, unmap: kept (cap 1 MB) -> still accessible, QueryMemory free; map again: zero
    uint8_t *p = A + 0x100000; const size_t n = 0x40000;
    CHECK(map(p, n) == 0, "map");
    memset(p, 0xAB, n);
    CHECK(unmap(p, n) == 0, "unmap");
    CHECK(query_state(p) == 0, "unmapped pages must be reported free, state %u", query_state(p));
    CHECK(readable(p) == (keep > 0), "after unmap: accessible %d with keep %d MB", readable(p), keep);
    CHECK(map(p, n) == 0, "map again");
    int nz = 0; for (size_t i = 0; i < n; i++) nz += p[i] != 0;
    CHECK(nz == 0, "map of kept pages: %d bytes not zero", nz);
    memset(p, 0xCD, n); CHECK(unmap(p, n) == 0, "unmap 2");
    // 2. beyond the cap: 2 MB unmapped -> closed as before
    uint8_t *q = A + 0x800000; const size_t m = 0x200000;
    CHECK(map(q, m) == 0, "map 2 MB"); memset(q, 1, m);
    CHECK(unmap(q, m) == 0, "unmap 2 MB");
    CHECK(readable(q) == 0, "2 MB over a %d MB cap must be closed", keep);
    // 3. pages once shared with an NVN pool memfd are never kept
    uint8_t *s = A + 0x1000000; CHECK(map(s, 0x10000) == 0, "map shared"); dm_alias_mark_shared(s, 0x10000);
    CHECK(unmap(s, 0x10000) == 0, "unmap shared"); CHECK(readable(s) == 0, "shared pages must be closed");
    // 4. partial: map 64 KB at the kept range's start (the kept pages leave the cache), its neighbours stay kept
    CHECK(map(p, 0x10000) == 0, "map part"); nz = 0; for (size_t i = 0; i < 0x10000; i++) nz += p[i] != 0;
    CHECK(nz == 0, "partial map of kept pages: %d bytes not zero", nz);
    CHECK(readable(p + 0x20000) == (keep > 0), "the rest of the kept range: accessible %d", readable(p + 0x20000));
    CHECK(map(p + 0x10000, n - 0x10000) == 0, "map the rest"); nz = 0; for (size_t i = 0x10000; i < n; i++) nz += p[i] != 0;
    CHECK(nz == 0, "the rest: %d bytes not zero", nz);
    // 5. the census line after its window
    struct timespec ts = {1, 100000000}; nanosleep(&ts, 0);
    CHECK(unmap(p, n) == 0, "unmap 3");
    fprintf(stderr, "[test] etr_alias_keep_test keep %d MB: %s (%d failures)\n", keep, fails ? "FAIL" : "PASS", fails);
    return fails != 0;
}
