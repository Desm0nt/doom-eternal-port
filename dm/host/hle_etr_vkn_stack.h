// [ETERNAL route B] Every entry of our driver runs on the calling thread's 1 MiB host stack (plan 3.2; hle_etr_vkn_stack.c has the
// mechanism). The NVN entries get it already: their slots are wrapped by _nvn_bigstack_entry (gfx/nvn/nvn_entry.S), so a native function
// put into an entry's implementation slot (hle_etr_vkn.c) runs there. These are for the other entries: hooks on the engine's own
// wrapper functions (0x3289658 ... 0x328cd04, stage 2) and packet-like callbacks.
// [1.1 27.11] DM_VK_NATIVE_DIRECT=1 (hle_etr_vkn_direct.h): every guest thread starts on its own host stack, so the NVN entries go
// without the wrapper, the state hooks without a stub, and a stub / etr_vkn_on_stack left runs in place (no switch).
#ifndef DM_HLE_ETR_VKN_STACK_H
#define DM_HLE_ETR_VKN_STACK_H
#include <stdint.h>

// A code address that, called with a hook's arguments (x0-x7, q0-q7, 12 stack slots), runs `hook` on this thread's host stack and
// returns its x0 / x1 / q0-q3; in place when the caller is on it already. Install time only (writes and seals executable pages).
// Not aarch64 ELF (host tests): the hook itself.
void *etr_vkn_stack_stub(void *hook);
// fn(ctx) on this thread's host stack (in place when already on it).
uint64_t etr_vkn_on_stack(uint64_t (*fn)(void *ctx), void *ctx);
// The guest return address of the innermost stub call on this thread, 0 outside one.
uint64_t etr_vkn_caller(void);
// Calls so far: [0] switched onto the host stack, [1] already on it (nested), [2] etr_vkn_on_stack calls ([1.1] the boot self-test's own
// calls are not counted).
void etr_vkn_stack_stats(uint64_t out[3]);
// Mode 2 boot: one call through the stub onto the host stack and one nested call; 0 = both ran where they must (one log line).
int etr_vkn_stack_selftest(void);
#endif
