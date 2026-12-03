// [ETERNAL 6.2, 3.12] DM_NATIVE_SVC (default 1 on arm64 Linux / Android; 0 = every SVC takes the full gate as before; or a list of SVC
// numbers, e.g. DM_NATIVE_SVC=0x0b,0x18).
//
// How Horizon does it: the SDK calls the kernel through tiny wrapper functions (sdk+0x396c88..0x396fe4, nn::svc::aarch64::*): "svc #n;
// ret", or "str x0, [sp, #-16]!; svc #n; ldr x2, [sp]; str w1, [x2]; add sp, sp, #16; ret" when the call has an out value. They are
// ordinary functions to their callers (AAPCS: x0..x18, x30 and q0..q7 / q16..q31 may change across them; x19..x28, x29, sp and d8..d15
// may not), and the kernel entry is one instruction.
//
// Before: the rewriter (patch_nso.py site_gate) turns the svc into "b <gate block>"; the block calls dm_gate (entry.S), which saves x0..x30,
// q0..q31, NZCV / FPSR / FPCR (800 bytes), hashes the block's return point to find the SVC number, runs svc_dispatch and restores all
// of it. The census (6.1, DM_SVC_CENSUS=1) counted ~18 SVCs a frame at the stand point (s70), 26..56 in combat (play71) and ~60 on a
// load: SleepThread, SignalEvent / ResetSignal / WaitSynchronization (the SDK's SystemEvents), Map / UnmapPhysicalMemory (VAMM, loads),
// OutputDebugString (loads), ArbitrateLock / Unlock (the SDK's own locks).
//
// Now: at load the loader hands every svc gate row to dm_nsvc_patch_gates. For an SVC in the DM_NATIVE_SVC set whose wrapper and block
// have exactly the shapes above (dm_nsvc_shape), the block's first five words become "movz / movk x16 = dm_svcd_<shape> + 8 x n; br x16"
// and, for the out-value wrapper, its first word "b <block>": the wrapper is entered, and left, as the host function it stands for.
// dm_svcd_* (entry.S) is an AAPCS function: it stores x0..x8 and the callee-saved x19..x28, x29, x30 into a regs[32] frame (the layout
// the handlers already read: thr_yield signs x19..x28, last_lr / the timeline take regs[30] - now the real caller instead of the block),
// calls dm_svc_direct (here) and returns x0..x7 from it (the out-value shape stores w1 through the saved x0 itself). No vector, flag or
// FPCR state is saved: none of it survives an AAPCS call anyway. dm_svc_direct runs the same handler as the gate (svc_dispatch_direct
// = svc_dispatch_body: hle_thread.c / hle_svc.c), the same DM_CORE_SCHED=2 bookkeeping as hle.c gate_dispatch, and counts for the census.
//
// Pause / freezes / DM_DETCLOCK: the gate path of an SVC had no freeze logic of its own (the pause hold stops the guest at its clock reads:
// the cntpct gate, svc GetSystemTick, both still in place), so running the same handlers keeps every wait exactly as before: SleepThread
// and WaitSynchronization under DM_DETCLOCK wait on the guest clock, which does not move while frozen. GetSystemTick (0x1E) has no site
// in the images and is not in the set. The emulated core counts (vcore, the TELEPORTING fix) are the handlers' own (block / vcore_*).
//
// The census (DM_SVC_CENSUS=1): "[os] gate/10s" counts the SVCs still through the gate (the goal: ~0 a frame), "[os] svc direct/10s
// [6.2]" the direct ones by number and by caller (the wrapper's return address).
#include "hle.h"
#include "hle_nsvc.h"
#include "hle_svc_census.h"
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__linux__)
#include <libkern/OSCacheControl.h>
#endif

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
static pthread_once_t g_ns_once = PTHREAD_ONCE_INIT;
static int g_ns_on;
static uint64_t g_ns_set[2];   // SVC numbers 0..127
// the default set: the SVCs the census saw in frames and on loads (s70, play71), and the SDK's own lock pair
static const int g_ns_default[] = {0x0B, 0x11, 0x12, 0x17, 0x18, 0x1A, 0x1B, 0x27, 0x2C, 0x2D};
static int ns_allowed(int n) { return n > 0 && n < 0x80 && n != 0x0A && n != 0x26 && n != 0x1E; }   // not ExitThread, Break, GetSystemTick
static void ns_init(void) {
    const char *e = getenv("DM_NATIVE_SVC");
#if defined(__aarch64__) && defined(__linux__)
    int on = !(e && *e == '0' && !e[1]);
#else
    int on = e && *e && strcmp(e, "0");   // other hosts: only when asked (host tests); there is no block to rewrite
#endif
    if (on && e && *e && strcmp(e, "1")) {   // a list
        for (const char *p = e; *p; ) {
            char *end; long n = strtol(p, &end, 0);
            if (end == p) { p++; continue; }
            if (ns_allowed((int)n)) g_ns_set[n >> 6] |= UINT64_C(1) << (n & 63);
            else LOG(RED "[os] DM_NATIVE_SVC: SVC %#lx cannot go direct (not 1..0x7f, or ExitThread / Break / GetSystemTick): ignored", n);
            p = end;
        }
    } else for (size_t i = 0; i < sizeof g_ns_default / sizeof g_ns_default[0]; i++) g_ns_set[g_ns_default[i] >> 6] |= UINT64_C(1) << (g_ns_default[i] & 63);
    g_ns_on = on && (g_ns_set[0] | g_ns_set[1]);
}
int dm_nsvc_on(void) { pthread_once(&g_ns_once, ns_init); return g_ns_on; }
int dm_nsvc_wanted(int num) { pthread_once(&g_ns_once, ns_init); return num >= 0 && num < 0x80 && (g_ns_set[num >> 6] >> (num & 63) & 1); }

// ---- shapes (= nsvc_emu.py) ----
#define W_RET      0xD65F03C0u   // ret
#define W_STP_FP   0xA9BF7BFDu   // stp x29, x30, [sp, #-16]!
#define W_MRS_TP   0xD53BD05Eu   // mrs x30, tpidr_el0
#define W_LDUR_M8  0xF85F83DEu   // ldur x30, [x30, #-8]
#define W_ADD_KEY  0x8B1D03DEu   // add x30, x30, x29
#define W_LDR_GATE 0xF94003DEu   // ldr x30, [x30]
#define W_LDR_FP   0xF94003FDu   // ldr x29, [sp]
#define W_BLR      0xD63F03C0u   // blr x30
#define W_LDP_FP   0xA8C17BFDu   // ldp x29, x30, [sp], #16
#define W_STR_X0   0xF81F0FE0u   // str x0, [sp, #-16]!
#define W_LDR_X2   0xF94003E2u   // ldr x2, [sp]
#define W_STR_W1   0xB9000041u   // str w1, [x2]
#define W_ADD_SP   0x910043FFu   // add sp, sp, #16
uint32_t dm_nsvc_branch(uint64_t from, uint64_t to) { return 0x14000000u | (uint32_t)(((int64_t)(to - from) >> 2) & 0x3FFFFFF); }
static int is_b_to(const uint32_t *at, const uint32_t *to) {
    const int64_t d = (int64_t)((uintptr_t)to - (uintptr_t)at);
    return d >= -(INT64_C(1) << 27) && d < (INT64_C(1) << 27) && *at == dm_nsvc_branch((uint64_t)(uintptr_t)at, (uint64_t)(uintptr_t)to);
}
int dm_nsvc_shape(const uint32_t *s, const uint32_t *r, int num) {
    (void)num;
    if (r[-9] != W_STP_FP || r[-8] != W_MRS_TP || r[-7] != W_LDUR_M8 || (r[-6] & 0x9F00001Fu) != 0x9000001Du || (r[-5] & 0xFFC003FFu) != 0xF94003BDu ||
        r[-4] != W_ADD_KEY || r[-3] != W_LDR_GATE || r[-2] != W_LDR_FP || r[-1] != W_BLR || r[0] != W_LDP_FP || !is_b_to(r + 1, s + 1)) return DM_NSVC_BAD_BLOCK;
    if (!is_b_to(s, r - 9)) return DM_NSVC_BAD_SITE;
    if (s[-1] == W_RET && s[1] == W_RET) return DM_NSVC_PLAIN;
    if (s[-2] == W_RET && s[-1] == W_STR_X0 && s[1] == W_LDR_X2 && s[2] == W_STR_W1 && s[3] == W_ADD_SP && s[4] == W_RET) return DM_NSVC_OUT32;
    return DM_NSVC_BAD_WRAPPER;
}
void dm_nsvc_words(uint32_t w[5], uint64_t to) {
    w[0] = 0xD2800000u | (uint32_t)(to & 0xFFFF) << 5 | 16;           // movz x16, #lo16
    w[1] = 0xF2A00000u | (uint32_t)((to >> 16) & 0xFFFF) << 5 | 16;   // movk x16, #, lsl #16
    w[2] = 0xF2C00000u | (uint32_t)((to >> 32) & 0xFFFF) << 5 | 16;   // movk x16, #, lsl #32
    w[3] = 0xF2E00000u | (uint32_t)((to >> 48) & 0xFFFF) << 5 | 16;   // movk x16, #, lsl #48
    w[4] = 0xD61F0200u;                                               // br x16
}

// ---- the direct call (entry.S dm_svcd_*) ----
uint64_t svc_dispatch_direct(int num, uint64_t *regs);   // hle_svc.c: the gate's handler body
#ifdef DM_GAME_ETERNAL
void *dm_csched_svc_enter(void); void dm_csched_svc_leave(void *);   // hle_thread.c: DM_CORE_SCHED=2, as hle.c gate_dispatch
#endif
uint64_t dm_svc_direct(int num, uint64_t *regs) {
#ifdef DM_GAME_ETERNAL
    void *cs = dm_csched_svc_enter();
#endif
    uint64_t r;
    if (!dm_sc_enabled()) r = svc_dispatch_direct(num, regs);
    else {
        if (num == 0x0B && (int64_t)regs[0] <= 0) dm_sc_add(SC_YIELD, 1);
        const uint64_t lr = regs[30], t0 = now_ns();
        r = svc_dispatch_direct(num, regs);
        dm_sc_svcd(num, now_ns() - t0); dm_sc_svcd_caller(num, lr);
    }
#ifdef DM_GAME_ETERNAL
    if (cs) dm_csched_svc_leave(cs);
#endif
    return r;
}

// ---- the rewrite (loader.c register_gates) ----
#if defined(__aarch64__) && defined(__linux__)
extern char dm_svcd_plain[], dm_svcd_out32[];   // entry.S: 128 entries 8 bytes apart (movz w9, #n; b common)
static int poke(uint32_t *at, const uint32_t *w, int n, const char *mod) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)at & ~(pg - 1), hi = ((uintptr_t)(at + n) + pg - 1) & ~(pg - 1);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) { LOG(RED "[os] %s: mprotect %p errno %d: SVC kept on the gate", mod, (void *)lo, errno); return 0; }
    memcpy(at, w, (size_t)n * 4);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[os] %s: mprotect %p back to r-x errno %d", mod, (void *)lo, errno);
    sys_icache_invalidate(at, (size_t)n * 4);
    return 1;
}
#endif
void dm_nsvc_patch_gates(const char *mod, const uint64_t *ret, const uint64_t *orig, const int *num, int n) {
    int want = 0;
    for (int i = 0; i < n; i++) want += dm_nsvc_wanted(num[i]);
    if (!want) return;
    if (!dm_nsvc_on()) { LOG("[os] %s: %d SVC wrappers keep the full gate (DM_NATIVE_SVC=0)", mod, want); return; }
#if defined(__aarch64__) && defined(__linux__)
    int done = 0, bad[4] = {0}; char list[400]; int o = 0; list[0] = 0;
    for (int i = 0; i < n; i++) {
        if (!dm_nsvc_wanted(num[i])) continue;
        uint32_t *s = (uint32_t *)(uintptr_t)orig[i], *r = (uint32_t *)(uintptr_t)ret[i];
        const int k = dm_nsvc_shape(s, r, num[i]);
        if (k < 0) { if (bad[-k]++ < 4) LOG(RED "[os] %s: SVC %#x at %p: %s: kept on the gate", mod, num[i], (void *)s,
                         k == DM_NSVC_BAD_BLOCK ? "the gate block is not the rewriter's site_gate shape" : k == DM_NSVC_BAD_SITE ? "the svc word is not a branch to its block"
                                                : "not one of the two wrapper shapes (svc; ret / str x0; svc; ldr x2; str w1; add sp; ret)"); continue; }
        uint32_t w[5]; dm_nsvc_words(w, (uint64_t)(uintptr_t)((k == DM_NSVC_PLAIN ? dm_svcd_plain : dm_svcd_out32) + 8 * num[i]));
        if (!poke(r - 9, w, 5, mod)) continue;
        if (k == DM_NSVC_OUT32) { const uint32_t b = dm_nsvc_branch((uint64_t)(uintptr_t)(s - 1), (uint64_t)(uintptr_t)(r - 9)); if (!poke(s - 1, &b, 1, mod)) die("[os] %s: SVC %#x half rewritten", mod, num[i]); }
        done++;
        if (o < (int)sizeof list - 48) o += snprintf(list + o, sizeof list - (size_t)o, "%s%#x %s%s", o ? ", " : "", num[i], dm_sc_svc_name(num[i]), k == DM_NSVC_OUT32 ? " (out value)" : "");
    }
    LOG("[os] %s: %d of %d SVC wrappers go to host functions directly (DM_NATIVE_SVC=1, no full gate): %s; other block %d, site %d, wrapper %d",
        mod, done, want, done ? list : "none", bad[1], bad[2], bad[3]);
#else
    LOG("[os] %s: %d SVC wrappers keep the full gate (DM_NATIVE_SVC needs arm64 Linux)", mod, want);
#endif
}
