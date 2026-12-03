// [ETERNAL 6.2, 3.12] DM_NATIVE_SVC: the SDK's kernel-call wrappers straight to host functions, without the full gate (hle_nsvc.c).
#pragma once
#include <stdint.h>

int dm_nsvc_on(void);                     // DM_NATIVE_SVC resolved once (1 = some SVC numbers go direct; arm64 Linux only)
int dm_nsvc_wanted(int num);              // this SVC number is in the DM_NATIVE_SVC set
// The shape check of one svc gate row (pure: reads words only; the host tests and nsvc_emu.py use the same rules).
// site = the svc instruction's address in the module (the gates.tsv "orig" column + base), ret = the gate block's return point.
// Returns DM_NSVC_PLAIN ("svc #n; ret" at a function's first instruction), DM_NSVC_OUT32 ("str x0, [sp, #-16]!; svc #n; ldr x2, [sp];
// str w1, [x2]; add sp, sp, #16; ret": one 32-bit out value through the pointer in x0), or a negative reason (DM_NSVC_BAD_*).
enum { DM_NSVC_PLAIN = 1, DM_NSVC_OUT32 = 2,
       DM_NSVC_BAD_BLOCK = -1,   // the gate block is not the rewriter's site_gate shape
       DM_NSVC_BAD_SITE = -2,    // the svc word is not "b <the block>"
       DM_NSVC_BAD_WRAPPER = -3  // the instructions around the svc are not one of the two wrapper shapes
};
int dm_nsvc_shape(const uint32_t *site, const uint32_t *ret, int num);
// The 5 words that replace the block's first 5 (stp / mrs / ldur / adrp / ldr): movz / movk x16 = to; br x16. For DM_NSVC_OUT32 the
// wrapper's first word (site[-1]) becomes "b <block start>" (dm_nsvc_branch).
void dm_nsvc_words(uint32_t w[5], uint64_t to);
uint32_t dm_nsvc_branch(uint64_t from, uint64_t to);
// The loader's svc gate rows of one module (loader.c register_gates): ret / orig absolute, num = the SVC number.
void dm_nsvc_patch_gates(const char *mod, const uint64_t *ret, const uint64_t *orig, const int *num, int n);
// entry.S dm_svcd_* -> here: regs[0..8] = x0..x8, regs[19..30] = x19..x28, the guest's x29, the caller's lr; the outputs written back
// from regs[0..7]. Returns regs[0].
uint64_t dm_svc_direct(int num, uint64_t *regs);
