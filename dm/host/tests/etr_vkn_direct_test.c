// [ETERNAL route B 1.1 27.11] Host test of DM_VK_NATIVE_DIRECT (x86 Linux, WSL gcc): the real HLE (gfx/nvn/hle_nvn.c: nvn_lookup, the
// host-stack registry), the real entry table (hle_etr_vkn.c), hle_etr_vkn_direct.c and the host-stack code (hle_etr_vkn_stack.c).
//   run ""     (DIRECT=1, default) the game's GetProcAddress gives our native function of a used entry (an alongside wrapper outermost),
//              the thunk for an HLE entry without a native and for unused names; the call does not count; a slot changed after the
//              game took the pointer is reported; a guest-like thread on its own host stack (the game's 64 KiB + 1 MiB): registered,
//              nvn_bigstack_top says "on it" (no mmap), a driver-deep call (the game's stack + 900 KiB of frames) stays inside it,
//              etr_vkn_on_stack runs in place; the state-hook helper gives the hook itself.
//   run "off"  (DIRECT=0) every name gets its thunk, nothing registered, the hook helper gives the stub.
//   run "count" (DM_NVN_COUNT=1) threads direct, every name on its thunk.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_direct.h"
#include "../hle_etr_vkn_stack.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "etr_vkn_make_stubs.inc"
void vkn_set_mode(int m) { (void)m; }   // (dm/gfx/vkn/vkn_core.c)
void *nvn_bigstack_top(uintptr_t sp);   // gfx/nvn/hle_nvn.c
int nvn_bigstack_on(uintptr_t sp);
extern struct { _Atomic uint64_t cnt; void *fn; } nvn_slot[];

typedef struct { const char *name; void *fn; } nvn_impl;
extern const nvn_impl __start_swnvn[], __stop_swnvn[];
static void *hle(const char *name) { for (const nvn_impl *p = __start_swnvn; p < __stop_swnvn; p++) if (!strcmp(p->name, name)) return p->fn; return NULL; }
static int idx(const char *name) { for (int i = 0; i < 523; i++) if (!strcmp(nvn_names[i], name)) return i; return -1; }
typedef void *(*fn_gpa)(const void *dev, const char *name);
static void *thunk_of(const char *name) { return nvn_thunk[idx(name)]; }

static _Atomic int g_nat_fini, g_nat_init, g_wrap;
static void nat_fini(void *t) { (void)t; atomic_fetch_add(&g_nat_fini, 1); }
static uint8_t nat_init(void *t, const void *b) { (void)t; (void)b; atomic_fetch_add(&g_nat_init, 1); return 1; }
typedef uint8_t (*fn_tinit)(void *, const void *);
static fn_tinit o_init;
static uint8_t w_init(void *t, const void *b) { atomic_fetch_add(&g_wrap, 1); return o_init ? o_init(t, b) : 0; }
static uint64_t hook_fn(void *c) { (void)c; return 7; }

// ---- a guest-like thread on its own host stack ----
typedef struct { uint64_t guest; int adopted, top_null, on, deep_ok, onstack_inplace; uintptr_t lo, hi, min_sp; } th_res;
static __thread uintptr_t g_lo_seen;
static __attribute__((noinline)) uintptr_t deep(uintptr_t start, uintptr_t want) {   // frames until `want` bytes of stack are used
    volatile char buf[2048]; buf[0] = 1; buf[sizeof buf - 1] = 2;
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    if (sp < g_lo_seen) g_lo_seen = sp;
    if (start - sp >= want) return sp + buf[0] + buf[sizeof buf - 1] - 3;
    return deep(start, want) + 0 * buf[1];
}
// glibc puts the static TLS at the top of a thread's stack (TSan's own state there is ~260 KiB); bionic keeps it out of the stack:
// measured once and added to the test threads' size, so each gets the rule's usable bytes on either libc
static void *tls_probe(void *arg) {
    pthread_attr_t a; void *addr; size_t sz; pthread_getattr_np(pthread_self(), &a); pthread_attr_getstack(&a, &addr, &sz); pthread_attr_destroy(&a);
    *(uintptr_t *)arg = (uintptr_t)addr + sz - (uintptr_t)__builtin_frame_address(0);
    return NULL;
}
static uint64_t probe(void *ctx) { *(uintptr_t *)ctx = (uintptr_t)__builtin_frame_address(0); return 1; }
static void *thread_body(void *arg) {
    th_res *r = arg;
    r->adopted = etr_vkn_direct_adopt_self(r->guest, 0) == 0;
    pthread_attr_t a; void *addr; size_t sz; pthread_getattr_np(pthread_self(), &a); pthread_attr_getstack(&a, &addr, &sz); pthread_attr_destroy(&a);
    r->lo = (uintptr_t)addr; r->hi = r->lo + sz;
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    r->top_null = nvn_bigstack_top(sp) == NULL; r->on = nvn_bigstack_on(sp);
    g_lo_seen = sp;
    deep(sp, (uintptr_t)r->guest + (900u << 10));   // the game's own frames + a driver call 900 KiB deep
    r->min_sp = g_lo_seen; r->deep_ok = g_lo_seen > r->lo && g_lo_seen < sp;
    uint64_t s0[3]; etr_vkn_stack_stats(s0);
    uintptr_t f = 0; etr_vkn_on_stack(probe, &f);
    uint64_t s1[3]; etr_vkn_stack_stats(s1);
    r->onstack_inplace = f > r->lo && f <= r->hi && s1[0] == s0[0] && s1[1] == s0[1] + 1;
    return NULL;
}

// [1.1b 27.11] a host thread of ours that runs game code (the parrec chunk workers): created with etr_vkn_direct_host_attr, registers
// its stack with etr_vkn_direct_adopt_host; a driver-deep call stays inside it, etr_vkn_on_stack runs in place, no switch
typedef struct { int adopt_rc, on, deep_ok, onstack_inplace; uintptr_t lo, hi; } host_res;
static void *host_body(void *arg) {
    host_res *r = arg;
    r->adopt_rc = etr_vkn_direct_adopt_host();
    pthread_attr_t a; void *addr; size_t sz; pthread_getattr_np(pthread_self(), &a); pthread_attr_getstack(&a, &addr, &sz); pthread_attr_destroy(&a);
    r->lo = (uintptr_t)addr; r->hi = r->lo + sz;
    const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
    r->on = nvn_bigstack_on(sp);
    g_lo_seen = sp; deep(sp, 2048u << 10);   // the game's drawing code (a 2 MiB guest budget) + the driver below it
    r->deep_ok = g_lo_seen > r->lo && g_lo_seen < sp;
    uint64_t s0[3]; etr_vkn_stack_stats(s0);
    uintptr_t f = 0; etr_vkn_on_stack(probe, &f);
    uint64_t s1[3]; etr_vkn_stack_stats(s1);
    r->onstack_inplace = s1[0] == s0[0] && (r->on ? f > r->lo && f <= r->hi && s1[1] == s0[1] + 1 : 1);
    return NULL;
}
uint64_t nvn_thunk_calls(const char **top, uint64_t *top_n);
int etr_vkn_stack_sources(char *b, size_t cap);

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *run = argc > 1 ? argv[1] : "";
    const int off = !strcmp(run, "off"), count = !strcmp(run, "count");
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_OLD_OFF", "0", 1);
    if (off) setenv("DM_VK_NATIVE_DIRECT", "0", 1);
    if (count) setenv("DM_NVN_COUNT", "1", 1);
    for (int i = 0; i < 523; i++) nvn_thunk[i] = (void *)(uintptr_t)(0x100000 + 16 * i);   // the generated thunks' addresses (a pattern here)
    etr_vkn_boot();
    CHECK(etr_vkn_mode() == 1);
    CHECK(etr_vkn_direct_threads() == !off);
    CHECK(etr_vkn_direct_calls() == (!off && !count));
    // route B registers its natives before the game's loader runs (etr_vkn_after_load), an alongside wrapper on one of them
    CHECK(etr_vkn_native("nvnTextureFinalize", (void *)nat_fini) == 0);
    CHECK(etr_vkn_native("nvnTextureInitialize", (void *)nat_init) == 0);
    CHECK(etr_vkn_alongside("nvnTextureInitialize", (void *)w_init, (void **)&o_init) == 0);
    // the game's loader: GetProcAddress for every name it wants
    fn_gpa gpa = (fn_gpa)hle("nvnDeviceGetProcAddress");
    CHECK(gpa != NULL);
    void *p_fini = gpa(NULL, "nvnTextureFinalize"), *p_init = gpa(NULL, "nvnTextureInitialize");
    void *p_size = gpa(NULL, "nvnBufferGetSize"), *p_int = gpa(NULL, "nvnDeviceGetInteger");
    const int direct = !off && !count;
    CHECK(direct ? p_fini == (void *)nat_fini : p_fini == thunk_of("nvnTextureFinalize"));
    CHECK(direct ? p_init == (void *)w_init : p_init == thunk_of("nvnTextureInitialize"));   // the wrapper outermost, ours inside
    CHECK(p_size == thunk_of("nvnBufferGetSize"));      // a used entry on the HLE (no native): its thunk, counted
    CHECK(p_int == thunk_of("nvnDeviceGetInteger"));    // a name main does not call: its thunk
    if (direct) {
        ((void (*)(void *))p_fini)(NULL);
        uint8_t tex[64] = {0};
        CHECK(((fn_tinit)p_init)(tex, NULL) == 1);
        CHECK(g_nat_fini == 1 && g_nat_init == 1 && g_wrap == 1);
        CHECK(atomic_load(&nvn_slot[idx("nvnTextureFinalize")].cnt) == 0);   // no counter on the way
        uint64_t s[6]; etr_vkn_direct_stats(s);
        CHECK(s[2] == 2 && s[3] == 2 && s[5] == 0);
        // something writes the slot after the game took the pointer: the census must name it
        void *keep = nvn_slot[idx("nvnTextureFinalize")].fn; nvn_slot[idx("nvnTextureFinalize")].fn = (void *)nat_init;
        etr_vkn_direct_stats(s); CHECK(s[5] == 1);
        etr_vkn_direct_census();
        nvn_slot[idx("nvnTextureFinalize")].fn = keep;
        etr_vkn_direct_stats(s); CHECK(s[5] == 0);
    }
    // the hook helper (hle_etr_vkn_state.c): the hook itself at DIRECT=1; the stub otherwise (on x86 the stub is the hook as well)
    uint64_t h0[6]; etr_vkn_direct_stats(h0);
    void *h = etr_vkn_direct_hook((void *)hook_fn);
    uint64_t h1[6]; etr_vkn_direct_stats(h1);
    CHECK(h == (void *)hook_fn && h1[4] == h0[4] + !off);
    // the size rule: the game's stack + 1 MiB, 64 KiB pages; unknown (no MapMemory stack) 2 MiB
    CHECK(etr_vkn_direct_size_rule(0) == 2u << 20);
    CHECK(etr_vkn_direct_size_rule(64u << 10) == (1u << 20) + (64u << 10));
    CHECK(etr_vkn_direct_size_rule(4096) == (1u << 20) + (64u << 10));
    CHECK(etr_vkn_direct_size_rule(600ull << 20) == 2u << 20);
    // two guest-like threads on their own stacks (the game gave 64 KiB / not known), created as hle_thread.c creates them
    if (!off) {
        const uint64_t guests[2] = {64u << 10, 0};
        th_res r[2]; pthread_t t[2];
        uintptr_t tls = 0; pthread_t tp; CHECK(pthread_create(&tp, NULL, tls_probe, &tls) == 0); pthread_join(tp, NULL);
        tls = (tls + 0xffff) & ~(uintptr_t)0xffff;
        for (int k = 0; k < 2; k++) {   // one after the other: the stack counters are checked per call
            memset(&r[k], 0, sizeof r[k]); r[k].guest = guests[k];
            pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, etr_vkn_direct_stack_size(guests[k]) + tls); pthread_attr_setguardsize(&a, 16384);
            CHECK(pthread_create(&t[k], &a, thread_body, &r[k]) == 0); pthread_attr_destroy(&a);
            pthread_join(t[k], NULL);
            CHECK(r[k].adopted && r[k].top_null && r[k].on && r[k].deep_ok && r[k].onstack_inplace);
            CHECK(r[k].hi - r[k].lo >= etr_vkn_direct_stack_size(r[k].guest));
            printf("thread %d: game stack %llu KiB, host stack %.2f MiB, deepest frame %llu KiB below the top (%.0f KiB left; libc TLS on the stack %llu KiB)\n", k, (unsigned long long)(r[k].guest >> 10),
                   (r[k].hi - r[k].lo) / 1048576.0, (unsigned long long)((r[k].hi - r[k].min_sp) >> 10), (r[k].min_sp - r[k].lo) / 1024.0, (unsigned long long)(tls >> 10));
        }
        uint64_t s[6]; etr_vkn_direct_stats(s);
        CHECK(s[0] == 2 && s[1] == 2);
    }
    // [1.1b] a host worker (parrec): its own big stack and registration at DIRECT=1, the default attributes and no registration at =0
    {
        host_res r; memset(&r, 0, sizeof r);
        pthread_attr_t a; const int big = etr_vkn_direct_host_attr(&a);
        CHECK(big == !off);
        CHECK(etr_vkn_direct_host_size() == (3u << 20));
        pthread_t t; CHECK(pthread_create(&t, big ? &a : NULL, host_body, &r) == 0); if (big) pthread_attr_destroy(&a);
        pthread_join(t, NULL);
        CHECK(off ? r.adopt_rc == -1 && !r.on : r.adopt_rc == 0 && r.on && r.deep_ok);
        CHECK(r.onstack_inplace);
        if (big) CHECK(r.hi - r.lo >= etr_vkn_direct_host_size());
        printf("host worker: %s, stack %.2f MiB\n", off ? "default attributes, not registered" : "own host stack, registered", (r.hi - r.lo) / 1048576.0);
    }
    // [1.1b] the thunk's calls (the census sums the slot counters): one entry called 5 times through it
    {
        const char *top = NULL; uint64_t tn = 0; const uint64_t t0 = nvn_thunk_calls(&top, &tn);
        atomic_fetch_add(&nvn_slot[idx("nvnDeviceGetInteger")].cnt, 5);
        const uint64_t t1 = nvn_thunk_calls(&top, &tn);
        CHECK(t1 == t0 + 5 && top && tn >= 5);
        if (direct) CHECK(!strcmp(top, "nvnDeviceGetInteger") && tn == 5);
        atomic_fetch_sub(&nvn_slot[idx("nvnDeviceGetInteger")].cnt, 5);
        uint64_t hs[3]; etr_vkn_stack_stats(hs);
        char b[256]; CHECK(etr_vkn_stack_sources(b, sizeof b) == 0 && hs[0] == 0);   // x86: no veneer, nothing switched
        CHECK(etr_vkn_stack_off_host() == 0);
        { ETR_VKN_CALLER_SCOPE(); CHECK(etr_vkn_caller() == 0); }   // x86: the scope keeps the value (the tests call hooks themselves)
    }
    // a thread that did not register: the old rule (a 1 MiB stack of its own is made, sp off it)
    CHECK(nvn_bigstack_top((uintptr_t)__builtin_frame_address(0)) != NULL);
    etr_vkn_direct_census();
    printf("etr_vkn_direct_test%s%s: %d checks, %d failed\n", *run ? " " : "", run, g_checks, g_fails);
    return g_fails != 0;
}
