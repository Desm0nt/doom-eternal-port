// [ETERNAL route B] The host stack of every entry of our driver (plan 3.2: "каждый вход драйвера исполняется на стеке хоста").
// Ported from DOS2 (dos2-port wt-vk 65843fe3, dm/host/hle_dos2_vkn_stack.c: the veneer and the stubs), without DOS2's stage-5.5
// recording-thread sync (no vkn_rt here; the descriptor is the hook itself).
//
// Why. Job threads of the game run on stacks it sized for the Switch, but our driver calls Vulkan on them (pipeline builds on a
// draw-time miss, descriptor updates, recording, submits). NVN entries already move to the thread's 1 MiB host stack in
// _nvn_bigstack_entry (gfx/nvn/nvn_entry.S, nvn_bigstack_top in hle_nvn.c: one mmap per thread, a 16 KiB guard page under it). The
// hooks of stage 2 sit on the engine's wrapper functions instead (a jump over their first instructions), so they start on the guest
// stack: dm code puts etr_vkn_stack_stub(hook) into such a site, never the hook. The host stack is the SAME one the NVN entry uses, so
// a hook whose engine original reaches an NVN call nests (in place).
//   stub (32 bytes a hook, made at install time): x17 = hook, branch to etr_vkn_hs_veneer.
//   veneer: a 0x110-byte frame on the caller's stack {x29, x30, x0-x7, x8, x17, q0-q7, the caller slot and its previous value};
//           etr_vkn_hs_enter(sp) = nvn_bigstack_top(sp) (top of this thread's host stack, or 0 when sp is on it already) + the address
//           of this thread's caller slot (gets the guest x30, the previous value kept: nesting); new sp = top (or this frame) - 0x60,
//           the 12 stack argument slots copied there, every argument register reloaded, blr hook; back: caller slot restored,
//           sp = the frame, return with x0 / x1 / q0-q3 as the hook left them (only x9 / x10 are touched after the call).
// Frame chain: x29 of the veneer frame is the hook's parent frame (host -> guest frames, as with the NVN entry).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <string.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <stdio.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_nvnd.h"   // [7.3 3.12] ETR_NU: the census of route B's calls into the HLE NVN code

void *nvn_bigstack_top(uintptr_t sp) __attribute__((weak));   // [7.3: weak - a build without the HLE NVN: every call runs in place] gfx/nvn/hle_nvn.c (DM_GAME_ETERNAL): top of this thread's 1 MiB host stack, NULL = on it already
int nvn_bigstack_on(uintptr_t sp) __attribute__((weak));   // [1.1 27.11] gfx/nvn/hle_nvn.c: 1 = sp is on this thread's host stack (own or made)
#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"

static __thread uint64_t t_caller;
static uint64_t g_hs[3];
int nvn_bigstack_owned(void) __attribute__((weak));   // [1.1b 27.11] gfx/nvn/hle_nvn.c: 1 = this thread registered its own host stack

// [1.1b 27.11] who switched: the census names each source of a switch (the hook, the game's call site, the thread). Switch path only.
enum { SRC_N = 8 };
static struct { uint64_t hook, lr, n; int ready, owned; char th[16]; } g_src[SRC_N];
static uint64_t g_src_lost;
static void note_switch(const uint64_t *f) {   // f = the veneer's frame: [1] the guest x30, [11] x17 = the hook
    const uint64_t h = f[11];
    for (int k = 0; k < SRC_N; k++) {
        uint64_t cur = __atomic_load_n(&g_src[k].hook, __ATOMIC_ACQUIRE);
        if (!cur && __atomic_compare_exchange_n(&g_src[k].hook, &cur, h, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            g_src[k].lr = f[1]; g_src[k].owned = nvn_bigstack_owned ? nvn_bigstack_owned() : -1;
#if defined(__linux__)
            prctl(PR_GET_NAME, (unsigned long)g_src[k].th, 0, 0, 0);
#endif
            __atomic_store_n(&g_src[k].ready, 1, __ATOMIC_RELEASE);
            __atomic_add_fetch(&g_src[k].n, 1, __ATOMIC_RELAXED);
            return;
        }
        if (cur == h) { __atomic_add_fetch(&g_src[k].n, 1, __ATOMIC_RELAXED); return; }
    }
    __atomic_add_fetch(&g_src_lost, 1, __ATOMIC_RELAXED);
}
int etr_vkn_stack_sources(char *b, size_t cap) {
    int o = 0; b[0] = 0;
    for (int k = 0; k < SRC_N && o < (int)cap - 200; k++) {
        if (!__atomic_load_n(&g_src[k].ready, __ATOMIC_ACQUIRE)) continue;
        Dl_info di; const char *sym = NULL; uintptr_t off = 0;
        if (dladdr((void *)(uintptr_t)g_src[k].hook, &di) && di.dli_fbase) { sym = di.dli_sname; off = (uintptr_t)g_src[k].hook - (uintptr_t)di.dli_fbase; }
        module_t *m = module_of((void *)(uintptr_t)g_src[k].lr);
        o += snprintf(b + o, cap - o, "%s%llu: hook %s (dm+%#llx) from %s+%#llx on '%s' (%s)", o ? "; " : "", (unsigned long long)__atomic_load_n(&g_src[k].n, __ATOMIC_RELAXED),
                      sym ? sym : "?", (unsigned long long)off, m ? m->name : "?", (unsigned long long)(m ? g_src[k].lr - (uint64_t)(uintptr_t)m->base : g_src[k].lr),
                      g_src[k].th, g_src[k].owned > 0 ? "its host stack registered" : g_src[k].owned == 0 ? "a thread without its own host stack" : "?");
    }
    const uint64_t lost = __atomic_load_n(&g_src_lost, __ATOMIC_RELAXED);
    if (lost && o < (int)cap - 40) o += snprintf(b + o, cap - o, "%sother sources %llu", o ? "; " : "", (unsigned long long)lost);
    return o;
}

typedef struct { uint64_t top; uint64_t *slot; } etr_hs_ret;   // x0 / x1
etr_hs_ret etr_vkn_hs_enter(uint64_t sp) __attribute__((visibility("hidden"), used));
etr_hs_ret etr_vkn_hs_enter(uint64_t sp) {
    etr_hs_ret r;
    r.top = nvn_bigstack_top ? (uint64_t)(uintptr_t)nvn_bigstack_top((uintptr_t)sp) : 0;
    if (r.top) ETR_NU(ETR_NU_BIGSTACK);   // [7.3] a switch onto the HLE's stack
    r.slot = &t_caller;
    __atomic_add_fetch(&g_hs[r.top ? 0 : 1], 1, __ATOMIC_RELAXED);
    if (r.top) note_switch((const uint64_t *)(uintptr_t)sp);   // [1.1b]
    return r;
}
uint64_t etr_vkn_caller(void) { return t_caller; }
void etr_vkn_stack_stats(uint64_t out[3]) { for (int i = 0; i < 3; i++) out[i] = __atomic_load_n(&g_hs[i], __ATOMIC_RELAXED); }

// [1.1b 27.11] a hook put into the game's code directly (DM_VK_NATIVE_DIRECT=1): its own return address is the game's call site. Under
// the veneer (DIRECT=0) the return address is inside the veneer and t_caller is set already: left as it is.
static uint64_t g_off_host;
#if defined(__aarch64__) && defined(__ELF__)
extern const char etr_vkn_hs_veneer_end[] __attribute__((visibility("hidden")));
void etr_vkn_hs_veneer(void) __attribute__((visibility("hidden")));
uint64_t etr_vkn_caller_enter(uint64_t ra) {
    const uint64_t prev = t_caller;
    if (ra >= (uint64_t)(uintptr_t)etr_vkn_hs_veneer && ra < (uint64_t)(uintptr_t)etr_vkn_hs_veneer_end) return prev;
    t_caller = ra;
    if (nvn_bigstack_on && !nvn_bigstack_on((uintptr_t)__builtin_frame_address(0))) __atomic_add_fetch(&g_off_host, 1, __ATOMIC_RELAXED);
    return prev;
}
#else
uint64_t etr_vkn_caller_enter(uint64_t ra) { (void)ra; return t_caller; }   // host tests: the tests call the hooks themselves
#endif
void etr_vkn_caller_leave(uint64_t *prev) { t_caller = *prev; }
uint64_t etr_vkn_stack_off_host(void) { return __atomic_load_n(&g_off_host, __ATOMIC_RELAXED); }

#if defined(__aarch64__) && defined(__ELF__)
void etr_vkn_hs_veneer(void) __attribute__((visibility("hidden")));
__asm__(
    "    .text\n"
    "    .p2align 4\n"
    "    .globl etr_vkn_hs_veneer\n"
    "    .hidden etr_vkn_hs_veneer\n"
    "    .type etr_vkn_hs_veneer, %function\n"
    "etr_vkn_hs_veneer:\n"                 // x17 = the hook; x0-x7 / q0-q7 / [sp, #0..#0x5f] = the call's arguments
    "    hint #34\n"                        // bti c (the stub enters with br x16)
    "    sub sp, sp, #0x110\n"
    "    stp x29, x30, [sp]\n"
    "    mov x29, sp\n"
    "    stp x0, x1, [sp, #0x10]\n"
    "    stp x2, x3, [sp, #0x20]\n"
    "    stp x4, x5, [sp, #0x30]\n"
    "    stp x6, x7, [sp, #0x40]\n"
    "    stp x8, x17, [sp, #0x50]\n"
    "    stp q0, q1, [sp, #0x60]\n"
    "    stp q2, q3, [sp, #0x80]\n"
    "    stp q4, q5, [sp, #0xa0]\n"
    "    stp q6, q7, [sp, #0xc0]\n"
    "    mov x0, sp\n"
    "    bl etr_vkn_hs_enter\n"             // x0 = host stack top or 0 (on it already), x1 = &t_caller
    "    ldr x9, [x1]\n"
    "    stp x1, x9, [x29, #0xe0]\n"        // the slot and the enclosing call's caller
    "    ldr x10, [x29, #8]\n"
    "    str x10, [x1]\n"                   // t_caller = the guest x30
    "    cbnz x0, 1f\n"
    "    mov x0, x29\n"                     // in place: below this frame
    "1:  sub x9, x0, #0x60\n"
    "    add x10, x29, #0x110\n"            // the caller's stack arguments
    "    ldp x11, x12, [x10, #0x00]\n"
    "    stp x11, x12, [x9, #0x00]\n"
    "    ldp x11, x12, [x10, #0x10]\n"
    "    stp x11, x12, [x9, #0x10]\n"
    "    ldp x11, x12, [x10, #0x20]\n"
    "    stp x11, x12, [x9, #0x20]\n"
    "    ldp x11, x12, [x10, #0x30]\n"
    "    stp x11, x12, [x9, #0x30]\n"
    "    ldp x11, x12, [x10, #0x40]\n"
    "    stp x11, x12, [x9, #0x40]\n"
    "    ldp x11, x12, [x10, #0x50]\n"
    "    stp x11, x12, [x9, #0x50]\n"
    "    mov sp, x9\n"
    "    ldp x0, x1, [x29, #0x10]\n"
    "    ldp x2, x3, [x29, #0x20]\n"
    "    ldp x4, x5, [x29, #0x30]\n"
    "    ldp x6, x7, [x29, #0x40]\n"
    "    ldp x8, x17, [x29, #0x50]\n"
    "    ldp q0, q1, [x29, #0x60]\n"
    "    ldp q2, q3, [x29, #0x80]\n"
    "    ldp q4, q5, [x29, #0xa0]\n"
    "    ldp q6, q7, [x29, #0xc0]\n"
    "    blr x17\n"
    "    ldp x9, x10, [x29, #0xe0]\n"       // (x0 / x1 / q0-q3 as the hook left them: untouched from here on)
    "    str x10, [x9]\n"                   // t_caller back to the enclosing call's
    "    mov sp, x29\n"
    "    ldp x29, x30, [sp]\n"
    "    add sp, sp, #0x110\n"
    "    ret\n"
    "    .globl etr_vkn_hs_veneer_end\n"
    "    .hidden etr_vkn_hs_veneer_end\n"
    "etr_vkn_hs_veneer_end:\n"          // [1.1b] etr_vkn_caller_enter: a return address inside the veneer = called through a stub
    "    .size etr_vkn_hs_veneer, . - etr_vkn_hs_veneer\n");

// Stubs: 8 words each in pages of their own (RW while written, then RX; install time only).
enum { STUB_WORDS = 8, STUB_PAGE = 0x4000 };
static uint32_t *g_page; static uint32_t g_used;
void *etr_vkn_stack_stub(void *hook) {
    if (!hook) return NULL;
    if (!g_page || g_used + STUB_WORDS > STUB_PAGE / 4) {
        void *p = mmap(NULL, STUB_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED) { LOG(RED "[vkn] stack: no page for the host-stack stubs: hooks run on the guest stack"); return NULL; }
        g_page = p; g_used = 0;
    } else if (mprotect(g_page, STUB_PAGE, PROT_READ | PROT_WRITE)) return NULL;
    uint32_t *s = g_page + g_used;
    const uint64_t h = (uint64_t)(uintptr_t)hook, v = (uint64_t)(uintptr_t)etr_vkn_hs_veneer;
    s[0] = 0x58000091;   // ldr x17, #16 (the hook)
    s[1] = 0x580000b0;   // ldr x16, #20 (the veneer)
    s[2] = 0xd61f0200;   // br x16
    s[3] = 0xd503201f;   // nop (the literals 8-aligned)
    s[4] = (uint32_t)h; s[5] = (uint32_t)(h >> 32); s[6] = (uint32_t)v; s[7] = (uint32_t)(v >> 32);
    g_used += STUB_WORDS;
    if (mprotect(g_page, STUB_PAGE, PROT_READ | PROT_EXEC)) die("[vkn] stack stubs: mprotect RX");
    __builtin___clear_cache((char *)s, (char *)(s + STUB_WORDS));
    return s;
}
#else
void *etr_vkn_stack_stub(void *hook) { return hook; }   // no veneer on this target: the hook on the caller's stack
#endif

// etr_vkn_on_stack = one stub of a two-argument trampoline (fn, ctx) -> fn(ctx)
static uint64_t os_tramp(uint64_t (*fn)(void *), void *ctx) { return fn(ctx); }
static uint64_t (*g_os)(uint64_t (*)(void *), void *);
uint64_t etr_vkn_on_stack(uint64_t (*fn)(void *ctx), void *ctx) {
    __atomic_add_fetch(&g_hs[2], 1, __ATOMIC_RELAXED);
    // [1.1 27.11] on this thread's host stack already (DM_VK_NATIVE_DIRECT=1: every guest thread is): a plain call, no veneer
    if (nvn_bigstack_on && nvn_bigstack_on((uintptr_t)__builtin_frame_address(0))) { __atomic_add_fetch(&g_hs[1], 1, __ATOMIC_RELAXED); return fn(ctx); }
    uint64_t (*s)(uint64_t (*)(void *), void *) = __atomic_load_n(&g_os, __ATOMIC_ACQUIRE);
    if (!s) {   // made once (first caller: the mode-2 boot self-test, single-threaded)
        s = (uint64_t (*)(uint64_t (*)(void *), void *))etr_vkn_stack_stub((void *)os_tramp);
        if (!s) s = os_tramp;
        __atomic_store_n(&g_os, s, __ATOMIC_RELEASE);
    }
    return s(fn, ctx);
}

// ---- the mode-2 boot self-test ----
#if defined(__aarch64__) && defined(__ELF__)
static uint64_t probe(void *ctx) { (void)ctx; return (uint64_t)(uintptr_t)__builtin_frame_address(0); }
static uint64_t probe_nested(void *ctx) { *(uint64_t *)ctx = etr_vkn_on_stack(probe, NULL); return probe(NULL); }
#endif
int etr_vkn_stack_selftest(void) {
#if defined(__aarch64__) && defined(__ELF__)
    if (!nvn_bigstack_top) return 0;   // [7.3] no HLE NVN: nothing to switch to, every call runs in place
    const uint64_t top = (uint64_t)(uintptr_t)nvn_bigstack_top(0);   // (sp 0 is never on it: this thread's host stack, made if new)
    uint64_t s0[3]; etr_vkn_stack_stats(s0);
    uint64_t inner = 0;
    const uint64_t fa = etr_vkn_on_stack(probe, NULL), outer = etr_vkn_on_stack(probe_nested, &inner);
    uint64_t s1[3]; etr_vkn_stack_stats(s1);
    const uint64_t lo = top - (1u << 20);
    const int ok = top && fa > lo && fa <= top && outer > lo && outer <= top && inner > lo && inner <= top && s1[0] - s0[0] == 2 && s1[1] - s0[1] == 1;
    for (int k = 0; k < 3; k++) __atomic_sub_fetch(&g_hs[k], s1[k] - s0[k], __ATOMIC_RELAXED);   // [1.1 27.11] the census counts the game's calls only
    LOG("%s[vkn] host stack self-test: %s (1 MiB stack ..%#llx: call frame %#llx, nested %#llx inside %#llx; switches %llu, in place %llu)", ok ? "" : RED,
        ok ? "ok" : "FAILED - our entries would run on the guest stack", (unsigned long long)top, (unsigned long long)fa, (unsigned long long)inner,
        (unsigned long long)outer, (unsigned long long)(s1[0] - s0[0]), (unsigned long long)(s1[1] - s0[1]));
    return ok ? 0 : -1;
#else
    LOG("[vkn] host stack self-test: not aarch64 ELF, entries run on the caller's stack");
    return 0;
#endif
}
#endif
