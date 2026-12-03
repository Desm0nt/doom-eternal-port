// [ETERNAL 7.3б 3.12] Host test of what moved out of gfx/nvn/hle_nvn.c, linked WITHOUT it (DOOM Eternal's default build, dm/android/
// CMakeLists.txt DM_WITH_HLE_NVN=OFF: -DDM_NO_HLE_NVN, no translator): gfx/nvn/nvn_host.c, nvn_sparse.c, nvn_present.c (x86 Linux, WSL gcc).
//   sparse   two physical pools put on memfds (no route B memory hook, no translator chunks), a virtual pool, MapVirtual aliasing the end of
//            one and the start of the other (bytes both ways), the reverse map (nvn_sparse_phys_users), an unmap (zero pages, no users),
//            physical liveness (dm_nvn_phys_live), no dma-buf for a memfd pool, finalize (the storage keeps its bytes); the translator's
//            part (nvn_hle_sparse_*) is absent and never reached, with and without dm_nvn_sparse_notr; dm_nvn_alias_remapped
//   present  the frame counter (dm_nvn_frame_mark / dm_nvn_frame_count, no HLE call table), the on-screen counter (fps, mean interval,
//            GPU, CPU and its kind, the 6-number form), the period (60 Hz, the window's interval 2, nvn_present_config), the acquire's
//            sleep to its slot (dm_nvn_pace_acquire), dm_pace_cap_hz (route B unpaced = 0, else the pinned rate)
//   hold     dm_gfx_suspend: route B's hold (etr_vkn_gfx_suspend 1) and the gate of nvn_gfx_enter (a thread in it waits until the release);
//            without route B's hold (0) the HLE's drain is absent: nothing to drain, no crash
//   stack    the host-stack registry (a made 1 MiB stack with its guard, an adopted one), the serial, the clip-space conventions' defaults
// Build + run: dm/host/tests/etr_vkn_test.sh (the block "etr_vkn_nohle_test", plain / ASan + UBSan / TSan).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// ---------------------------------------------------------------- the doors the moved code reaches (the host / the platform / route B)
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
uint64_t guest_ns(void) { return now_ns(); }
int dm_detclock_enabled(void) { return 0; }
void dm_guest_frame_tick(void) {}
int dm_guest_heap_stat(unsigned long long *t, unsigned long long *f, unsigned long long *m) { *t = *f = *m = 0; return 0; }
uint64_t g_t0_ns;
void pc_note(const char *id, int applied, const char *fmt, ...) { (void)id; (void)applied; (void)fmt; }
int mtl_link_active(void) { return 0; }
int mtl_link_wait_tick(uint64_t timeout_ns) { (void)timeout_ns; return 0; }
int mtl_display_hz(void) { return 0; }   // no window: game interval mode, 60 Hz
double mtl_display_refresh(void) { return 0; }
int mtl_has_window(void) { return 0; }
int mtl_fps_target(void) { return 0; }
static int g_ub; void mtl_ub_present(double iv) { (void)iv; g_ub++; }
void mtl_mem_stat(unsigned long long f, unsigned long long mb, int hok, unsigned long long t, unsigned long long fr, unsigned long long m) { (void)f; (void)mb; (void)hok; (void)t; (void)fr; (void)m; }
double front_display_refresh(char *name, size_t n) { if (n) name[0] = 0; return 0; }
static int g_mode = 1; int etr_vkn_mode(void) { return g_mode; }
// the sparse pools' host doors
void *dm_mmap_low40(size_t len, int prot, int flags) { return mmap(NULL, len, prot, flags | MAP_32BIT, -1, 0); }
void dm_alias_mark_shared(const void *p, size_t n) { (void)p; (void)n; }
void dm_alias_unmark_shared(const void *p, size_t n) { (void)p; (void)n; }
void dm_hostwrite_log(uint64_t a, uint64_t n, uint32_t kind) { (void)a; (void)n; (void)kind; }
static _Atomic int g_publish; void nvn_dirty_event_publish(const void *a, size_t n) { (void)a; (void)n; g_publish++; }
static int g_reset; uint64_t nvn_dirty_reset_pages(const void *p, size_t n, int apply, uint64_t *stale) { (void)p; (void)apply; g_reset++; *stale = 0; return n >> 12; }
// route B's hold (hle_etr_vkn_frame.c): 1 = it held / released its frame
static int g_hold_ret = 1, g_hold_calls, g_hold_last = -1;
int etr_vkn_gfx_suspend(int on) { g_hold_calls++; g_hold_last = on; return g_hold_ret; }

// ---------------------------------------------------------------- what moved (gfx/nvn/nvn_host.c, nvn_sparse.c, nvn_present.c)
extern int dm_nvn_window_origin, dm_nvn_queue_origin, dm_nvn_depth_mode, dm_nvn_sparse_notr;
uint64_t nvn_new_serial(void);
void dm_gfx_suspend(int on); void nvn_gfx_enter(void); void nvn_gfx_leave(void);
void nvn_bigstack_adopt(uintptr_t lo, uintptr_t hi); int nvn_bigstack_owned(void); int nvn_bigstack_on(uintptr_t sp); void *nvn_bigstack_top(uintptr_t sp);
int nvn_sparse_pool(void *pool, int op);
uint8_t *nvn_vpool_host(const void *pool, int64_t off, uint64_t n);
NVNboolean nvn_sparse_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq);
int nvn_phys_pool_dmabuf(const void *pool, const void *mem, uint64_t size);
int nvn_sparse_phys_users(const void *pp, uint64_t n, uint64_t (*out)[2], int cap);
int dm_nvn_phys_live(const void *p, size_t n);
void dm_nvn_alias_remapped(const void *p, size_t n, int apply);
uint64_t dm_nvn_frame_count(void); void dm_nvn_frame_mark(void);
void dm_nvn_present_feed(uint64_t slot, uint64_t period, int have, double a_, double b_, double gpu_ms);
void dm_frame_cpu_feed(double ms, int kind); void dm_frame_stats_n(float *out, int n);
uint64_t dm_nvn_pace_now(void); uint64_t dm_nvn_pace_acquire(NVNwindow *w, uint64_t at, uint64_t now); uint64_t dm_nvn_pace_period(const NVNwindow *w, int tick);
double dm_pace_cap_hz(void); void nvn_present_config(int hz, int display_mode);
// the HLE NVN's symbols: none of them may be in this link
extern char nvn_slot[] __attribute__((weak)), nvn_names[] __attribute__((weak));
void nvn_hle_frame_calls(uint64_t frame, FILE *tsv) __attribute__((weak));
void nvn_hle_gfx_drain(void) __attribute__((weak));
void nvn_hle_sparse_vpool_made(const void *owner, void *base, uint64_t len, uint64_t size, uint32_t flags) __attribute__((weak));
int nvn_hle_sparse_phys_chunks(const void *owner, void *p, size_t n, int *fds, int cap, size_t *chunk_bytes) __attribute__((weak));

typedef struct { NVNmemoryPool *phys; int64_t poff, voff; uint64_t size; int32_t storage_class, _pad; } map_req_t;

static void sparse(int notr) {
    enum { PS = 2 << 20, K64 = 64 << 10 };
    dm_nvn_sparse_notr = notr;
    uint8_t *st = (uint8_t *)mmap(NULL, 2 * PS, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    CHECK(st != MAP_FAILED); if (st == MAP_FAILED) return;
    for (int i = 0; i < 2 * PS / 4; i++) ((uint32_t *)st)[i] = 0x20000000u + (uint32_t)i;
    _Alignas(16) pool_t A = {MAGIC('P', 'O', 'O', 'L'), NVN_MEMORY_POOL_FLAGS_PHYSICAL | 0xc, st, PS, NULL}, B = A;
    _Alignas(16) pool_t V = {MAGIC('P', 'O', 'O', 'L'), NVN_MEMORY_POOL_FLAGS_VIRTUAL, NULL, 16u << 20, NULL};
    B.mem = st + PS;
    CHECK(!dm_nvn_phys_live(st, 2 * PS));
    CHECK(nvn_sparse_pool(&A, 1) == 1 && nvn_sparse_pool(&B, 1) == 1);
    int carried = 1; for (int i = 0; i < 2 * PS / 4; i++) if (((uint32_t *)st)[i] != 0x20000000u + (uint32_t)i) { carried = 0; break; }
    CHECK(carried);                                                           // onto the memfds with their bytes
    CHECK(dm_nvn_phys_live(st + 100, 8) && dm_nvn_phys_live(st + PS, 1));
    CHECK(nvn_phys_pool_dmabuf(&A, A.mem, PS) == -1);                         // a memfd, not a dma-buf: route B maps it as it is
    CHECK(nvn_sparse_pool(&V, 0) == 1 && V.mem && V.vp);
    CHECK(nvn_vpool_host(&V, 0, K64) == V.mem && nvn_vpool_host(&V, -1, 1) == NULL && nvn_vpool_host(&V, 0, 64u << 20) == NULL);
    uint8_t *vh = V.mem; int zero = 1; for (int i = 0; i < 2 * K64; i++) if (vh[i]) { zero = 0; break; }
    CHECK(zero);                                                              // zero until mapped
    const int p0 = atomic_load(&g_publish);
    const map_req_t rq[2] = {{(NVNmemoryPool *)&A, PS - K64, 0, K64, 0, 0}, {(NVNmemoryPool *)&B, 0, K64, K64, 0, 0}};
    CHECK(nvn_sparse_mapv((NVNmemoryPool *)&V, 2, (const NVNmappingRequest *)rq) == 1);
    CHECK(atomic_load(&g_publish) == p0 + 2);                                 // bindless-events: each mapping published
    CHECK(!memcmp(vh, st + PS - K64, 2 * K64));                               // the window shows both pools' bytes
    vh[8] = 0x5c; CHECK(st[PS - K64 + 8] == 0x5c);                            // aliased: a write through the window lands in A
    st[PS + 4] = 0x6d; CHECK(vh[K64 + 4] == 0x6d);                            // ... and a write to B shows in the window
    uint64_t out[4][2] = {{0}};
    CHECK(nvn_sparse_phys_users(st + PS - K64, 0x1000, out, 4) == 1 && out[0][0] == (uint64_t)(uintptr_t)vh && out[0][1] == 0x1000);
    CHECK(nvn_sparse_phys_users(st, 0x1000, out, 4) == 0);                    // a page nobody maps
    const map_req_t un = {NULL, 0, 0, K64, 0, 0};
    CHECK(nvn_sparse_mapv((NVNmemoryPool *)&V, 1, (const NVNmappingRequest *)&un) == 1);
    zero = 1; for (int i = 0; i < K64; i++) if (vh[i]) { zero = 0; break; }
    CHECK(zero && st[PS - K64 + 8] == 0x5c);                                  // unmapped: zero pages again, A keeps its bytes
    CHECK(nvn_sparse_phys_users(st + PS - K64, 0x1000, out, 4) == 0);         // and is no longer a user of it
    CHECK(vh[K64 + 4] == 0x6d);                                               // the second request still maps B
    const int r0 = g_reset; dm_nvn_alias_remapped(st + 2 * PS + (1 << 20), 0x2000, 1); CHECK(g_reset == r0 + 1);   // not a live pool: reset asked
    dm_nvn_alias_remapped(st + 4096, 0x1000, 1); CHECK(g_reset == r0 + 1);    // a live physical pool's page: skipped
    CHECK(nvn_sparse_pool(&V, 2) == 1 && !V.vp && !V.mem);
    CHECK(nvn_sparse_pool(&A, 3) == 1 && nvn_sparse_pool(&B, 3) == 1);
    CHECK(!dm_nvn_phys_live(st, 2 * PS) && st[PS - K64 + 8] == 0x5c && ((uint32_t *)st)[7] == 0x20000007u);   // finalized: the storage keeps its bytes
    munmap(st, 2 * PS);
    printf("sparse (notr %d): two physical pools on memfds (bytes carried, no dma-buf), the virtual window aliases both both ways, the reverse map names it, "
           "the unmap gives zero pages and no user, finalize keeps the storage; the translator's part absent\n", notr);
}

static void present(void) {
    CHECK(dm_nvn_frame_count() == 0);
    _Alignas(16) win_t w; memset(&w, 0, sizeof w); w.magic = MAGIC('W', 'I', 'N', 'D'); w.ntex = 3; w.interval = 1;
    CHECK(dm_nvn_pace_period((const NVNwindow *)&w, 1) == 16666666);          // no window: 60 Hz, the game's interval
    w.interval = 2; CHECK(dm_nvn_pace_period((const NVNwindow *)&w, 1) == 33333333);
    g_mode = 1; CHECK(dm_pace_cap_hz() == 0);                                 // route B unpaced (no gear limit): no cap
    g_mode = 0; CHECK(dm_pace_cap_hz() == 60);
    const uint64_t t0 = dm_nvn_pace_now();
    CHECK(dm_nvn_pace_acquire((NVNwindow *)&w, t0 - 1000, t0) == 0);          // its slot passed: no wait
    const uint64_t a0 = now_ns(), wt = dm_nvn_pace_acquire((NVNwindow *)&w, a0 + 5000000, a0), a1 = now_ns();
    CHECK(wt == 5000000 && a1 - a0 >= 4900000);               // slept to its slot
    float s[8]; dm_frame_stats_n(s, 8); CHECK(s[0] == 0 && s[3] == -1 && s[6] == -1 && s[7] == -1);
    for (int f = 0; f < 70; f++) {                                            // 70 frames 10 ms apart: the 0.5 s window closes
        dm_frame_cpu_feed(3.0, 0);
        dm_nvn_present_feed((uint64_t)f * 10000000ull, 10000000ull, 1, 1.0 + f * 0.01, 1.0 + (f - 1) * 0.01, 5.0);
        dm_nvn_frame_mark();
        struct timespec d = {0, 10000000}; nanosleep(&d, NULL);
    }
    CHECK(dm_nvn_frame_count() == 70);
    dm_frame_stats_n(s, 8);
    CHECK(s[0] > 50 && s[0] < 110 && s[1] > 9 && s[1] < 20 && s[2] >= s[1] && s[3] == 5.0f && s[4] == 3.0f && s[5] == 0 && s[6] == -1);
    CHECK(g_ub == 70 - 8);                                                    // the presented interval of the present 8 back, from the 9th on
    nvn_present_config(30, 0); w.interval = 1; CHECK(dm_nvn_pace_period((const NVNwindow *)&w, 1) == 33333333 && dm_pace_cap_hz() == 30);
    g_mode = 1;
    printf("present: frames %llu, counter fps %.1f / mean %.2f ms / max %.2f ms / GPU %.1f / CPU %.1f (kind %.0f); period 60 Hz / interval 2 / pinned 30; acquire slept %.2f ms\n",
           (unsigned long long)dm_nvn_frame_count(), s[0], s[1], s[2], s[3], s[4], s[5], wt / 1e6);
}

static _Atomic int g_stop, g_passes;
static void *gate_thread(void *a) { (void)a; while (!atomic_load(&g_stop)) { nvn_gfx_enter(); atomic_fetch_add(&g_passes, 1); nvn_gfx_leave(); usleep(500); } return NULL; }
static void hold(void) {
    pthread_t t; CHECK(!pthread_create(&t, NULL, gate_thread, NULL));
    while (atomic_load(&g_passes) < 3) usleep(200);
    g_hold_ret = 1; dm_gfx_suspend(1); CHECK(g_hold_calls == 1 && g_hold_last == 1);
    const int p = atomic_load(&g_passes); usleep(30000); CHECK(atomic_load(&g_passes) == p);   // held at the gate
    dm_gfx_suspend(0); CHECK(g_hold_calls == 2 && g_hold_last == 0);
    usleep(30000); CHECK(atomic_load(&g_passes) > p);                       // released
    g_hold_ret = 0; dm_gfx_suspend(1); const int q = atomic_load(&g_passes); usleep(20000); CHECK(atomic_load(&g_passes) == q);   // without route B's hold: the gate still holds
    dm_gfx_suspend(0); CHECK(g_hold_calls == 4);
    atomic_store(&g_stop, 1); pthread_join(t, NULL);
    printf("hold: route B's hold asked on / off, the gate held a thread for 30 ms and let it go; without route B's hold the gate alone (no HLE drain)\n");
}

static void stack(void) {
    CHECK(!nvn_bigstack_owned());
    uint8_t *top = nvn_bigstack_top(0); CHECK(top != NULL);
    CHECK(top && nvn_bigstack_on((uintptr_t)(top - 64)) && nvn_bigstack_top((uintptr_t)(top - 64)) == NULL && nvn_bigstack_top(0) == top);
    if (top) { top[-1] = 1; top[-(1 << 20)] = 2; }                            // the whole 1 MiB is writable
    static uint8_t own[1 << 16]; const uintptr_t lo = (uintptr_t)own, hi = lo + sizeof own;
    nvn_bigstack_adopt(lo, hi); CHECK(nvn_bigstack_owned() && nvn_bigstack_on(lo + 100) && nvn_bigstack_top(lo + 100) == NULL);
    const uint64_t s1 = nvn_new_serial(), s2 = nvn_new_serial(); CHECK(s2 == s1 + 1);
    CHECK(dm_nvn_window_origin == 0 && dm_nvn_queue_origin == -1 && dm_nvn_depth_mode == -1);
    printf("stack: a made 1 MiB host stack, an adopted one; serials; the clip-space defaults\n");
}

// host/hle_etr_vkn_direct.c built with DM_NO_HLE_NVN: DIRECT=0 (the safe-mode ladder's step 3 in a build with the HLE) and the NVN debug
// switches need the HLE's thunks: forced back to 1 / ignored
void etr_vkn_direct_boot(int mode); int etr_vkn_direct_threads(void); int etr_vkn_direct_calls(void);
static void direct(void) {
    setenv("DM_VK_NATIVE_DIRECT", "0", 1); setenv("DM_NVN_PROF", "1", 1);
    etr_vkn_direct_boot(1);
    CHECK(etr_vkn_direct_threads() == 1 && etr_vkn_direct_calls() == 1);
    unsetenv("DM_VK_NATIVE_DIRECT"); unsetenv("DM_NVN_PROF");
    printf("direct: DIRECT=0 + DM_NVN_PROF=1 without the HLE NVN -> own host stacks and direct calls (1 / 1)\n");
}

int main(void) {
    CHECK(!&nvn_slot && !&nvn_names && !nvn_hle_frame_calls && !nvn_hle_gfx_drain && !nvn_hle_sparse_vpool_made && !nvn_hle_sparse_phys_chunks);   // no HLE NVN linked
    direct();
    stack();
    sparse(0); sparse(1);
    present();
    hold();
    printf("%s: %d checks, %d failed\n", g_fails ? "FAIL" : "PASS", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
