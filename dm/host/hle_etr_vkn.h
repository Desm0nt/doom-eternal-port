// [ETERNAL route B] Our own driver in place of NVN (docs/NATIVE_PLAN_2026-11-25.md): the interface of hle_etr_vkn*.c to the rest of the
// host. These files are the ONLY place of route B that knows game addresses (main of update v983040); dm/gfx/vkn gets plain arguments.
#ifndef DM_HLE_ETR_VKN_H
#define DM_HLE_ETR_VKN_H
#include <stdint.h>

// DM_VK_NATIVE as decided at boot (hle_etr_vkn_mode.h): 0 old path, 2 alongside, 1 our driver only ([2.1 25.11]).
int etr_vkn_mode(void);
// main.c host_preload, first thing (before flags_init and any other reader of switches; the DOS2 lesson of plan 3.10). Reads
// DM_VK_NATIVE once.
void etr_vkn_boot(void);
// main.c host_preload, right after load_modules / eternal_runtime_patches (relocated, no guest code ran yet). Mode 0: returns at once.
// Mode 2: the nvnPrivate0 check, the host-stack self-test, the parts' registration, the 10 s census thread.
void etr_vkn_after_load(void);
// gfx/nvn/hle_nvn.c nvn_lookup, ONLY when etr_vkn_mode() != 0: the game resolved NVN entry `name` (= nvn_names[i]); *impl is the
// pointer that holds its implementation under the NVN wrappers (big stack / trace / prof), implemented = not the red stub. Where a
// native function of route B will go (mode 1); mode 2 leaves it and logs the entry once.
void etr_vkn_nvn_resolved(unsigned i, const char *name, void **impl, int implemented);
// Registration of a native implementation of a used entry (install time, before the game's loader resolves names; mode 1 puts it into
// the entry's implementation slot, mode 2 only counts it). 0 = ok, -1 = not one of the 180 used entries.
int etr_vkn_native(const char *name, void *fn);
void *etr_vkn_old(const char *name);   // [2.1] the entry's implementation before route B (the HLE function; NULL = none)
// [package 1.3] An alongside wrapper of a used entry (install time, before the game's loader resolves names; modes 2 and 1): when the
// entry resolves, *old gets the implementation the slot holds (today's HLE function) and fn takes its place; fn calls *old and adds
// route B's bookkeeping (pools: hle_etr_vkn_pool.c). 0 = ok, -1 = not one of the 180 used entries or one wrapped already.
int etr_vkn_alongside(const char *name, void *fn, void **old);

// ---- package 1.4: recording from the 13 contexts, idle (hle_etr_vkn_cmd.c; mode 2 only) ----
// etr_vkn_after_load: the counters, the site table, vkn_mt (DM_VK_NATIVE_MTCHECK read here). 0 = installed.
int etr_vkn_cmd_install(const void *main_base, uint64_t main_size);
// etr_vkn_nvn_resolved (first resolution of a used entry): puts the counter in front of a command-buffer entry's slot. 1 = routed.
int etr_vkn_cmd_route(unsigned i, const char *name);
// The 10 s census thread: vkn_mt's lines + draws / compute / unknown-site lines; makes the recorder pools once a device exists.
void etr_vkn_cmd_census(void);
// The C halves of the entries (aarch64: called by etr_vkn_cmd_entry / _chk with x16 = the NVN slot, x0-x2, x30; host tests directly):
// return the implementation the slot held before.
typedef struct { void *fn; uint64_t tok; } etr_vkn_cmd_go;
void *etr_vkn_cmd_count(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra);
etr_vkn_cmd_go etr_vkn_cmd_enter(uint64_t slot, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t ra);
void etr_vkn_cmd_leave(uint64_t tok);
#endif
