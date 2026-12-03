// [ETERNAL route B 1.1 27.11] NVN calls straight into our driver: the switch, the thread stacks, what the game's NVN table gets, the
// census. What and why: hle_etr_vkn_direct.h. The callers: hle_etr_vkn.c (boot, census), hle_thread.c (stacks), gfx/nvn/hle_nvn.c / nvn_host.c
// (nvn_lookup, nvn_bigstack_adopt), hle_etr_vkn_state.c (hooks).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "hle_etr_vkn_direct.h"
#include "hle_etr_vkn_stack.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
void nvn_bigstack_adopt(uintptr_t lo, uintptr_t hi) __attribute__((weak));        // gfx/nvn/nvn_host.c (7.3б)
int etr_vkn_entry_native_slot(const char *name, void **impl) __attribute__((weak));   // hle_etr_vkn.c

static int g_val = -1, g_threads, g_calls;   // written once by etr_vkn_direct_boot, before any other thread exists
static const char *g_dbg;                    // the debug switch that keeps the thunks
static _Atomic uint64_t c_st[6];
static _Atomic uint64_t g_guest_min = UINT64_MAX, g_guest_max, g_host_min = UINT64_MAX, g_host_max, g_guest_unknown, g_adopt_fail;
enum { DIRECT_MAX = 1024 };
static struct { void **impl; void *fn; const char *name; } g_dir[DIRECT_MAX];
static _Atomic uint32_t g_ndir, g_dir_lost;
static _Atomic uint64_t g_hostth, g_hostth_fail;   // [1.1b] host threads of ours that run game code, on their own registered host stack
uint64_t nvn_thunk_calls(const char **top, uint64_t *top_n) __attribute__((weak));   // [1.1b] gfx/nvn/hle_nvn.c

void etr_vkn_direct_boot(int mode) {
    static int done; if (done) return; done = 1;
    if (mode != 1) return;   // VKN_NATIVE only
    const char *e = getenv("DM_VK_NATIVE_DIRECT");
    g_val = e && *e ? atoi(e) : 1;
    if (g_val != 0 && g_val != 1) { LOG(RED "[vkn] DM_VK_NATIVE_DIRECT=%s: not 0 / 1, running 1", e); g_val = 1; }
    g_threads = g_val == 1;
    g_dbg = getenv("DM_NVN_COUNT") ? "DM_NVN_COUNT" : getenv("DM_NVN_PROF") ? "DM_NVN_PROF" : getenv("DM_NVN_TRACE") ? "DM_NVN_TRACE" : NULL;
#ifdef DM_NO_HLE_NVN
    // [7.3б 3.12] no HLE NVN in this build: no counting thunks, no big-stack wrapper - DIRECT=0 (the safe-mode ladder's step 3 in a build with
    // the HLE) has nothing to run on, the NVN debug switches nothing to count / time / trace: the guest threads keep their own host stacks
    if (!g_val) { LOG(RED "[vkn] direct (1.1): DM_VK_NATIVE_DIRECT=0 needs the HLE NVN's thunks, not in this build: running 1"); g_val = 1; g_threads = 1; }
    if (g_dbg) { LOG(RED "[vkn] direct (1.1): %s needs the HLE NVN's thunks, not in this build: ignored", g_dbg); g_dbg = NULL; }
#endif
    g_calls = g_threads && !g_dbg;
    if (!g_val) LOG("[vkn] direct (1.1): DM_VK_NATIVE_DIRECT=0: guest threads on the game's stacks, NVN through the counting thunks and the big-stack wrapper (as before)");
    else LOG("[vkn] direct (1.1): DM_VK_NATIVE_DIRECT=1: guest threads on their own host stack (the game's stack + 1 MiB), %s, state hooks without the host-stack stub",
             g_calls ? "the game's NVN table gets our native functions (no thunk, no counter, no big-stack wrapper)" : g_dbg);
    if (g_val && g_dbg) LOG("[vkn] direct (1.1): %s is set: the NVN entries keep their thunks (counted / timed / traced), only the stacks and hooks go direct", g_dbg);
}
int etr_vkn_direct_threads(void) { return g_threads; }
int etr_vkn_direct_calls(void) { return g_calls; }

size_t etr_vkn_direct_stack_size(uint64_t guest) { return etr_vkn_direct_size_rule(guest); }

static void amin(_Atomic uint64_t *m, uint64_t v) { uint64_t o = atomic_load(m); while (v < o && !atomic_compare_exchange_weak(m, &o, v)) {} }
static void amax(_Atomic uint64_t *m, uint64_t v) { uint64_t o = atomic_load(m); while (v > o && !atomic_compare_exchange_weak(m, &o, v)) {} }

static void own_stack(uintptr_t *plo, uintptr_t *phi) {
    uintptr_t lo = 0, hi = 0;
#if defined(__linux__)
    pthread_attr_t a; void *addr = NULL; size_t sz = 0;
    if (!pthread_getattr_np(pthread_self(), &a)) { if (!pthread_attr_getstack(&a, &addr, &sz)) { lo = (uintptr_t)addr; hi = lo + sz; } pthread_attr_destroy(&a); }
#elif defined(__APPLE__)
    hi = (uintptr_t)pthread_get_stackaddr_np(pthread_self()); lo = hi - pthread_get_stacksize_np(pthread_self());
#endif
    *plo = lo; *phi = hi;
}
// [1.1b 27.11] a host thread of ours that runs game code (the parrec chunk workers): the size of the biggest guest thread's host stack
size_t etr_vkn_direct_host_size(void) { return etr_vkn_direct_size_rule(2u << 20); }
int etr_vkn_direct_host_attr(pthread_attr_t *a) {
    if (!g_threads || !a || pthread_attr_init(a)) return 0;
    if (pthread_attr_setstacksize(a, etr_vkn_direct_host_size()) || pthread_attr_setguardsize(a, 16384)) { pthread_attr_destroy(a); return 0; }
    return 1;
}
int etr_vkn_direct_adopt_host(void) {
    if (!g_threads) return -1;
    uintptr_t lo, hi; own_stack(&lo, &hi);
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (!nvn_bigstack_adopt || !(hi > lo) || sp <= lo || sp > hi) { atomic_fetch_add(&g_hostth_fail, 1); return -1; }
    nvn_bigstack_adopt(lo, hi);
    atomic_fetch_add(&g_hostth, 1);
    return 0;
}

int etr_vkn_direct_adopt_self(uint64_t guest, int main_thread) {
    uintptr_t lo, hi; own_stack(&lo, &hi);
    if (!main_thread) {
        atomic_fetch_add(&c_st[0], 1);
        if (guest) { amin(&g_guest_min, guest); amax(&g_guest_max, guest); } else atomic_fetch_add(&g_guest_unknown, 1);
        if (hi > lo) { amin(&g_host_min, hi - lo); amax(&g_host_max, hi - lo); }
    }
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (!nvn_bigstack_adopt || !(hi > lo) || sp <= lo || sp > hi) { atomic_fetch_add(&g_adopt_fail, 1); return -1; }
    nvn_bigstack_adopt(lo, hi);
    atomic_fetch_add(&c_st[1], 1);
    return 0;
}

void *etr_vkn_direct_entry(unsigned i, const char *name, void **impl) {
    (void)i;
    if (!g_calls || !impl || !*impl || !name) return NULL;
    if (!etr_vkn_entry_native_slot || !etr_vkn_entry_native_slot(name, impl)) { atomic_fetch_add(&c_st[3], 1); return NULL; }
    void *fn = *impl;
    const uint32_t k = atomic_fetch_add(&g_ndir, 1);
    if (k < DIRECT_MAX) { g_dir[k].impl = impl; g_dir[k].fn = fn; g_dir[k].name = name; } else atomic_fetch_add(&g_dir_lost, 1);
    atomic_fetch_add(&c_st[2], 1);
    return fn;
}

void *etr_vkn_direct_hook(void *hook) {
    if (g_threads && hook) { atomic_fetch_add(&c_st[4], 1); return hook; }
    return etr_vkn_stack_stub(hook);
}

static unsigned changed_now(const char **first) {   // direct entries whose slot no longer holds what the game took
    unsigned n = 0; const uint32_t m = atomic_load(&g_ndir) < DIRECT_MAX ? atomic_load(&g_ndir) : DIRECT_MAX;
    if (first) *first = NULL;
    for (uint32_t k = 0; k < m; k++) {
        if (!g_dir[k].impl) continue;
        if (__atomic_load_n(g_dir[k].impl, __ATOMIC_RELAXED) != g_dir[k].fn) { if (!n && first) *first = g_dir[k].name; n++; }
    }
    return n;
}
void etr_vkn_direct_stats(uint64_t out[6]) {
    for (int k = 0; k < 5; k++) out[k] = atomic_load(&c_st[k]);
    out[5] = changed_now(NULL);
}

void etr_vkn_direct_census(void) {
    if (g_val < 0) return;
    static uint64_t last = ~0ull;
    uint64_t s[6]; etr_vkn_direct_stats(s);
    uint64_t hs[3]; etr_vkn_stack_stats(hs);
    const uint64_t off = etr_vkn_stack_off_host(), hth = atomic_load(&g_hostth), hthf = atomic_load(&g_hostth_fail);
    const char *ttop = NULL; uint64_t ttop_n = 0; const uint64_t th = nvn_thunk_calls ? nvn_thunk_calls(&ttop, &ttop_n) : 0;
    const uint64_t sig = s[0] * 3 + s[1] * 5 + s[2] * 7 + s[3] * 11 + s[4] * 13 + s[5] * 17 + hs[0] * 19 + (atomic_load(&g_adopt_fail) << 40) + off * 23 + hth * 29 + hthf * 31 + th * 37;
    if (sig == last) return;
    last = sig;
    const char *first = NULL; const unsigned ch = changed_now(&first);
    const uint64_t gmin = atomic_load(&g_guest_min), hmin = atomic_load(&g_host_min);
    static uint64_t th_prev; char tb[160]; tb[0] = 0;   // [1.1b] the thunk's calls: since the last line, the most called entry
    if (th) snprintf(tb, sizeof tb, " (since the last line %llu; most: %s %llu)", (unsigned long long)(th - th_prev), ttop ? ttop : "?", (unsigned long long)ttop_n);
    th_prev = th;
    LOG("%s[vkn] direct (1.1): DM_VK_NATIVE_DIRECT=%d: guest threads on own host stacks %llu (registered %llu with the main thread, failed %llu; game stacks %.0f..%.0f KiB, "
        "unknown %llu; host stacks %.2f..%.2f MiB); NVN entries the game got as our functions %llu (on the thunk: %llu not native%s), slot changed after the game took it %u%s%s; "
        "hooks direct %llu (entered off a host stack %llu); our threads running game code on own host stacks %llu (failed %llu); calls through the thunk %llu%s; "
        "host-stack switches %llu, in place %llu, on-stack calls %llu",
        ch || (g_threads && (hs[0] || off || hthf)) ? RED : "", g_val, (unsigned long long)s[0], (unsigned long long)s[1], (unsigned long long)atomic_load(&g_adopt_fail),
        gmin == UINT64_MAX ? 0.0 : gmin / 1024.0, atomic_load(&g_guest_max) / 1024.0, (unsigned long long)atomic_load(&g_guest_unknown),
        hmin == UINT64_MAX ? 0.0 : hmin / 1048576.0, atomic_load(&g_host_max) / 1048576.0, (unsigned long long)s[2], (unsigned long long)s[3],
        g_calls ? "" : g_val ? ", the debug counter keeps every entry on it" : "", ch, first ? ": first " : "", first ? first : "", (unsigned long long)s[4],
        (unsigned long long)off, (unsigned long long)hth, (unsigned long long)hthf, (unsigned long long)th, tb,
        (unsigned long long)hs[0], (unsigned long long)hs[1], (unsigned long long)hs[2]);
    if (hs[0]) { char b[1400]; etr_vkn_stack_sources(b, sizeof b); LOG("%s[vkn] direct (1.1): host-stack switches by source: %s", g_threads ? RED : "", b); }
}
#endif
