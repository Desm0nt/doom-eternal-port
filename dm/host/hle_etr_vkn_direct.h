// [ETERNAL route B 1.1 27.11] NVN calls straight into our driver (docs/NATIVE_ROADMAP_2026-11-27.md step 1.1, audit Д1): the game's
// threads start on our own host stack, so neither the counting thunk (gfx/nvn/nvn_thunks.S: stadd into a shared counter) nor the
// big-stack wrapper (gfx/nvn/nvn_entry.S _nvn_bigstack_entry) has to stand between the game and the native entries of route B.
//   DM_VK_NATIVE_DIRECT=1 (default at DM_VK_NATIVE=1)
//     (a) every guest thread (svc CreateThread, hle_thread.c) runs on its pthread stack, sized "the stack the game gave + 1 MiB" (the
//         budget the old pair "guest stack + 1 MiB big stack" had), 16 KiB guard; the stack the game gave is not used. The guest main
//         thread already runs on an 8 MiB host stack. Both are registered as this thread's host stack (hle_nvn.c nvn_bigstack_adopt):
//         a wrapper that is still in front of something (the host-stack stubs of the texture / pool hooks, etr_vkn_on_stack, an entry
//         counted under DM_NVN_COUNT) runs in place instead of switching;
//     (b) the game's NVN table (its cells main+0x76adb58.. 0x76b0208, filled by its loader through GetProcAddress) gets the address of
//         our native function of each used entry (with route B's alongside wrappers, as the slot holds it), not _nvnth_N; the HLE
//         entries without a native and the red unimplemented stub keep their thunk (counted, as the 3.4 census needs);
//     (c) the six state hooks (hle_etr_vkn_state.c) are put into the engine's wrappers directly, without the host-stack stub.
//     DM_NVN_COUNT / DM_NVN_PROF / DM_NVN_TRACE (debug) keep the thunks (they count / time / trace through them): (b) off, (a) stays.
//   DM_VK_NATIVE_DIRECT=0  as before 1.1 (thunks, big-stack wrapper, stubs; guest threads on the game's stacks).
// At DM_VK_NATIVE=0 / 2 nothing of this runs.
#ifndef DM_HLE_ETR_VKN_DIRECT_H
#define DM_HLE_ETR_VKN_DIRECT_H
#include <stddef.h>
#include <stdint.h>

void etr_vkn_direct_boot(int mode);   // hle_etr_vkn.c etr_vkn_boot (before any guest thread and any NVN lookup)
int etr_vkn_direct_threads(void);     // (a) + (c) in force
int etr_vkn_direct_calls(void);       // (b) in force
// (a) the host stack size for a guest thread whose game stack is `guest` bytes (0 = not known)
size_t etr_vkn_direct_stack_size(uint64_t guest);
// (a) on the new thread itself (and on the guest main thread): register its pthread stack as its host stack; 0 = done
int etr_vkn_direct_adopt_self(uint64_t guest, int main_thread);
// [1.1b 27.11] host threads of ours that run game code (hle_etr_vkn_parrec.c chunk workers): at (a) `a` gets a stack of
// etr_vkn_direct_host_size() (the biggest guest thread's host stack) + the guard, 1 = use it (destroy it after pthread_create), 0 = the
// default attributes; the thread calls etr_vkn_direct_adopt_host() first (registers its stack as its host stack; -1 = not at (a) / failed)
#include <pthread.h>
size_t etr_vkn_direct_host_size(void);
int etr_vkn_direct_host_attr(pthread_attr_t *a);
int etr_vkn_direct_adopt_host(void);
// (b) hle_nvn.c nvn_lookup: what the game's table gets for HLE entry i (`impl` = the pointer that holds its implementation, `fn` =
// what it holds now, never one of the x16 entries); NULL = keep the thunk
void *etr_vkn_direct_entry(unsigned i, const char *name, void **impl);
// (c) a hook site: the hook itself (direct) or etr_vkn_stack_stub(hook)
void *etr_vkn_direct_hook(void *hook);
void etr_vkn_direct_census(void);     // a line when its picture changes (the 10 s census thread, mode 1)
// counters for the tests / the census: [0] threads on own stacks, [1] adopted, [2] entries direct, [3] entries kept on the thunk,
// [4] hooks direct, [5] direct entries whose implementation slot changed after the game took the pointer (must stay 0)
void etr_vkn_direct_stats(uint64_t out[6]);
// pure (host tests): the size rule of etr_vkn_direct_stack_size
static inline size_t etr_vkn_direct_size_rule(uint64_t guest) {
    const uint64_t mib = 1u << 20, extra = mib, unknown = 2 * mib;   // unknown: not a MapMemory stack (or a size past 512 MiB: not a stack)
    const uint64_t s = guest && guest <= 512 * mib ? guest + extra : unknown;
    return (size_t)((s + 0xffff) & ~(uint64_t)0xffff);
}
#endif
