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
// [1.1b 27.11] the sources of the switches so far (hook, the game's call site, thread; at most 8): text for the census, its length
#include <stddef.h>
int etr_vkn_stack_sources(char *b, size_t cap);
// [1.1b 27.11] a hook the game calls directly (DM_VK_NATIVE_DIRECT=1, no stub): ETR_VKN_CALLER_SCOPE() first in it makes
// etr_vkn_caller() the game's call site (its own return address) for its duration; through a stub it leaves the veneer's value.
// etr_vkn_stack_off_host: such hooks entered on a stack that is not the thread's host stack (must stay 0).
uint64_t etr_vkn_caller_enter(uint64_t ra);
void etr_vkn_caller_leave(uint64_t *prev);
uint64_t etr_vkn_stack_off_host(void);
#define ETR_VKN_CALLER_SCOPE() uint64_t etr_caller_prev_ __attribute__((cleanup(etr_vkn_caller_leave))) = \
    etr_vkn_caller_enter((uint64_t)(uintptr_t)__builtin_return_address(0))
// Mode 2 boot: one call through the stub onto the host stack and one nested call; 0 = both ran where they must (one log line).
int etr_vkn_stack_selftest(void);
#endif
