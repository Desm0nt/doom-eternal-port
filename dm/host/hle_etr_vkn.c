// [ETERNAL route B] Our own driver in place of NVN: the skeleton (docs/NATIVE_PLAN_2026-11-25.md, package 1.2). main = main.raw of update
// v983040. This file (and its later parts hle_etr_vkn_*.c) is the ONLY place of route B that knows game addresses; dm/gfx/vkn (the
// shared core, from DOS2) gets plain arguments.
//   DM_VK_NATIVE=0 / unset  nothing: no hook, no thread, no allocation, no log line; hle_nvn.c's lookups see one branch (etr_vkn_mode).
//   DM_VK_NATIVE=2          alongside: the old path draws; route B logs what the game resolves and checks its traps (below); the
//                           packages 1.3 - 1.5 hang their objects here (pools, recording objects of the 13 contexts, resources).
//                           Package 1.4 (hle_etr_vkn_cmd.c): the command-buffer entries go through a counter (by entry, context,
//                           thread, engine function); DM_VK_NATIVE_MTCHECK=1 adds the owner check of the 13 contexts.
//                           Package 1.5 (hle_etr_vkn_tex.c, _create.c): our image for every texture, the heaps, samplers, shader
//                           modules, the censuses of plan 2.6; DM_VK_NATIVE_TEXSIG=2 verifies the engine's write signals.
//   DM_VK_NATIVE=1          our driver only: refused with a red line until stage 2 (runs as 0).
// The mode is read once, first thing in host_preload (etr_vkn_boot), before every other reader of switches (DOS2 lesson, plan 3.10).
//
// The entry table (plan 2.1 / 3.4). The game fills its own NVN pointer table through GetProcAddress (loader 0x32b6d30, 525 names;
// main calls 180 of them from 2018 sites in 203 functions; package 1.1, work/re-native/etr_site_verdicts.tsv). Our HLE NVN answers every name with its counting thunk (nvn_thunks.S) whose slot points
// at the HLE function (hle_nvn.c nvn_lookup). Route B does not change the thunk the game stores: each used entry has a row here
// (hle_etr_vkn_entries.h, generated from that table with the sites per verdict: proc-table / wrapper hook / resource hook / not needed) with a native-function slot, empty = served by today's HLE function. When the
// game resolves a used entry, hle_nvn.c hands over the pointer that holds its implementation (under the big-stack / trace wrappers):
// mode 1 will put the native function there (so it runs on the host stack like any NVN entry), mode 2 leaves it and logs the entry.
// The 345 resolved but never called entries stay on the HLE (or its red unimplemented stub) and are only counted.
//
// nvnPrivate0 (plan 2.1, docs/native/ETR-MAP-2.md): main imports it (GOT main+0x65cc050, GLOB_DAT); 10 wrapper functions 0x3289658..0x328bd4c
// read it 15 times: they load it and test the 32-bit word it points to (ldr w8, [x8]; cbz): non-zero = they write Switch GPU methods straight into the
// command memory instead of calling the NVN slots. That path must stay dead: mode 2 checks it at boot and every 10 s.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../gfx/vkn/vkn.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_parrec.h"   // [P3]
#include "hle_etr_vkn_lod.h"   // [lod 29.11] the LOD census
#include "hle_etr_vkn_mode.h"
#include "hle_etr_vkn_pool.h"
#include "hle_etr_vkn_rec_ops.h"
#include "hle_etr_vkn_stack.h"
#include "hle_etr_vkn_state.h"
#include "hle_etr_vkn_tex.h"
#include "hle_etr_vkn_vis.h"   // [2.6]
#include "hle_etr_vkn_view.h"    // [С4/1 fast28]
#include "hle_etr_vkn_fault.h"   // [С4/1 fast28]
#include "hle_etr_vkn_stale.h"   // [pic29]
#include "hle_etr_vkn_rec.h"   // [2.1] packages 2.1 / 2.4 (DM_VK_NATIVE=1)
#include "hle_etr_vkn_prof.h"  // [2.8] packages 2.8 / 2.10 (DM_VK_NATIVE=1)
#include "hle_etr_vkn_draw.h"  // [2.3] package 2.3 (DM_VK_NATIVE=1)
#include "hle_etr_vkn_make.h"  // [3.1] package 3.1 (DM_VK_NATIVE=1)
#include "hle_etr_vkn_shlib.h" // [3.2] package 3.2 (DM_VK_NATIVE=1)
#include "hle_etr_vkn_gext.h"   // [7.1/7.2 3.12] modules without ImageGatherExtended
void etr_vkn_mem_census(void) __attribute__((weak));   // [7.1 3.12] hle_etr_vkn_mem.c: the memory line
#include "hle_etr_vkn_warm.h"  // [3.3] package 3.3 (DM_VK_NATIVE=1)
void etr_vkn_warm_install(void) __attribute__((weak));   // [3.3] (a link without hle_etr_vkn_warm.c: no warm-up)
void etr_vkn_warm_census(void) __attribute__((weak));
#include "hle_etr_vkn_nonvn.h" // [3.4] package 3.4 (DM_VK_NATIVE=1)
#pragma weak etr_vkn_nonvn_boot   // [3.4] (weak: host tests that link this file without hle_etr_vkn_nonvn.c)
#pragma weak etr_vkn_nonvn_install
#pragma weak etr_vkn_nonvn_census
#include "hle_etr_vkn_direct.h" // [1.1 27.11] NVN calls straight into our driver (DM_VK_NATIVE_DIRECT)
#pragma weak etr_vkn_direct_boot   // (weak: host tests that link this file without hle_etr_vkn_direct.c)
#pragma weak etr_vkn_direct_census
#include "hle_etr_vkn_nvnd.h" // [7.3 3.12] route B's NVN loader, the command memory left alone, the census of the HLE NVN code route B calls
#pragma weak etr_vkn_nvnd_boot   // (weak: host tests that link this file without hle_etr_vkn_nvnd.c)
#pragma weak etr_vkn_nvnd_install
#pragma weak etr_vkn_nvnd_census
#include "hle_etr_defaults.h"   // [defaults 3.12] the boot line (weak: host tests that link this file without hle_etr_defaults.c)
#pragma weak etr_defaults_log

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
static int g_mode;   // written once by etr_vkn_boot, before any other thread exists
int etr_vkn_mode(void) { return g_mode; }

// [2.7 26.11] The old layers off at DM_VK_NATIVE=1 (plan 3.10: the decision before every reader of a switch - the DOS2 lesson). At =1
// the translator translates nothing (no submit reaches it), but some of its parts start on their own at its initialisation and work
// for nothing: the warm-up threads build the OLD path's pipelines from their list and prebuild its shaders, the ahead-of-time shader
// threads prepare the old path's modules for every program the game creates (xbg_game.cpp warm::start, xbg_game_program_hint), and
// the shader-reuse copies keep their SPIR-V. These switches are forced here, in etr_vkn_boot - host_preload's first call, after the
// front end's defaults (jni_android.c nativeStart: its setenv(.., 0) defaults and the env file come first) and before flags_init,
// the Vulkan device and xbg_game_initialize. Switches that shape the Vulkan device (descriptor indexing, bindless heap, conditional
// rendering, BDA, descriptor buffer) are NOT touched: our heaps and package 2.6 need the device as the presenter makes it.
// DM_VK_NATIVE_OLD_OFF=0 keeps every switch as it is (a bisect).
static const struct { const char *name, *value, *what; } k_old_off[] = {
    {"DM_GFX_NO_WARM", "1", "warm-up builds of the old path's pipelines"}, {"DM_GFX_WARM_SHADERS", "0", "warm-up prebuilt shaders"},
    {"DM_GFX_WARM_COMPUTE", "0", "warm-up compute pipelines"}, {"DM_GFX_WARM_ALL_CS", "0", "every compute pipeline ahead"},
    {"DM_GFX_PREP_SHADERS", "0", "ahead-of-time shaders of every program"}, {"DM_GFX_SHADER_REUSE", "0", "the warm-up's kept SPIR-V"},
    {"DM_GFX_NREC", "0", "NREC (frozen behind =0)"},
};
int etr_vkn_old_layers_off(char *log, size_t n);
int etr_vkn_old_layers_off(char *log, size_t n) {
    int changed = 0, o = 0;
    if (log && n) log[0] = 0;
    for (unsigned k = 0; k < sizeof k_old_off / sizeof *k_old_off; k++) {
        const char *e = getenv(k_old_off[k].name);
        if (e && !strcmp(e, k_old_off[k].value)) continue;
        if (log && o < (int)n - 80) o += snprintf(log + o, n - (size_t)o, "%s%s=%s (was %s)", o ? ", " : "", k_old_off[k].name, k_old_off[k].value, e ? e : "unset");
        setenv(k_old_off[k].name, k_old_off[k].value, 1); changed++;
    }
    return changed;
}

void etr_vkn_boot(void) {
    static int done; if (done) return; done = 1;
    const char *e = getenv("DM_VK_NATIVE"), *why = NULL;
    g_mode = etr_vkn_parse_mode(e, &why);
    vkn_set_mode(g_mode);
    if (etr_vkn_nvnd_boot) etr_vkn_nvnd_boot(g_mode);   // [7.3 3.12] before the direct boot: DM_VK_NATIVE_NVNCEN sets DM_NVN_PROF (mode 1 only)
    if (etr_vkn_direct_boot) etr_vkn_direct_boot(g_mode);   // [1.1 27.11] before any guest thread and any NVN lookup (mode 1 only)
    if (why) LOG(RED "[vkn] DM_VK_NATIVE=%s refused: %s; running DM_VK_NATIVE=0 (the old path)", e, why);
    else if (g_mode == VKN_ALONGSIDE) LOG("[vkn] DM_VK_NATIVE=2: route B alongside the old path (the old path draws; our driver only sets up and counts)");
    else if (g_mode == VKN_NATIVE) {
        LOG("[vkn] DM_VK_NATIVE=1: our driver records, submits and presents the frames on the game's threads and draws them (package 2.3); the old path translates nothing");   // [2.1 25.11] [2.3 26.11]
        const char *oo = getenv("DM_VK_NATIVE_OLD_OFF");
        if (oo && !strcmp(oo, "0")) LOG("[vkn] DM_VK_NATIVE_OLD_OFF=0: the old path's own threads keep their switches (warm-up, ahead-of-time shaders)");
        else { char b[700]; const int n = etr_vkn_old_layers_off(b, sizeof b); LOG("[vkn] old layers off (2.7): %d switch%s forced%s%s", n, n == 1 ? "" : "es", n ? ": " : " (all were off already)", n ? b : ""); }   // [2.7 26.11]
        if (etr_vkn_nonvn_boot) etr_vkn_nonvn_boot();   // [3.4] DM_VK_NATIVE_NONVN: before the device (the translator's initialise, its thread, page watching)
    }
    if (etr_defaults_log) etr_defaults_log();   // [defaults 3.12] "[defaults] ...": the effective values of our env files' keys (a player has no dm/env)
}

// ---- the entry table ----
enum { G_OBJ, G_CMDMEM, G_REC, G_QUEUE, G_POOL, G_CREATE, G_DEVICE, G_N };
static const char *const k_group[G_N] = {"state objects", "command memory", "recording", "queue / window / sync", "pools", "resources", "device"};
typedef struct { const char *name; uint32_t game_slot, sites; uint16_t proc, wrap, res, none; uint8_t group; } etr_entry_def;
static const etr_entry_def k_ent[] = {
#define ETR_VKN_ENTRY(n, slot, s, p, w, r, x, g) {#n, slot, s, p, w, r, x, G_##g},
#include "hle_etr_vkn_entries.h"
#undef ETR_VKN_ENTRY
};
enum { N_ENT = sizeof k_ent / sizeof k_ent[0] };
_Static_assert(N_ENT == ETR_VKN_USED, "entry table");
enum { ALONG_MAX = 3 };   // [1.5] several alongside wrappers per entry (pools 1.3 and textures 1.5 both wrap MapVirtual / FlushMappedRange)
typedef struct { void *native, *old, *along[ALONG_MAX], **along_old[ALONG_MAX]; void **impl; int nvn; _Atomic uint32_t resolved; uint8_t implemented, nalong; } etr_entry;   // along: package 1.3
static etr_entry g_ent[N_ENT];
static _Atomic uint32_t g_unused_resolved, g_used_resolved, g_lookups;

static int ent_find(const char *name) {   // k_ent is sorted by name (the generator sorts)
    int lo = 0, hi = N_ENT;
    while (lo < hi) { const int mid = (lo + hi) / 2, c = strcmp(k_ent[mid].name, name); if (!c) return mid; if (c < 0) lo = mid + 1; else hi = mid; }
    return -1;
}
int etr_vkn_native(const char *name, void *fn) {
    const int k = ent_find(name);
    if (k < 0) { LOG(RED "[vkn] native function for %s: not one of the %d entries main calls (ignored)", name, N_ENT); return -1; }
    g_ent[k].native = fn;
    return 0;
}
// [2.1] the implementation the entry's slot held before route B (today's HLE function; NULL = not resolved / unimplemented): natives
// that keep part of the old behaviour call it
static void *(*g_old_hook)(int k, const char *name);   // [3.4] hle_etr_vkn_nonvn.c: our replacements of the HLE's functions for the natives' fallbacks
void etr_vkn_set_old_hook(void *(*fn)(int k, const char *name));
void etr_vkn_set_old_hook(void *(*fn)(int k, const char *name)) { g_old_hook = fn; }
// [3.4] the k-th used entry: name, HLE index (-1 = not resolved), whether its slot holds a native function (mode 1). 0 = ok, -1 = k out of range
int etr_vkn_entry_count(void);
int etr_vkn_entry_count(void) { return N_ENT; }
int etr_vkn_entry_info(int k, const char **name, int *hle, int *native);
int etr_vkn_entry_info(int k, const char **name, int *hle, int *native) {
    if (k < 0 || k >= N_ENT) return -1;
    *name = k_ent[k].name; const int r = atomic_load(&g_ent[k].resolved) != 0;
    *hle = r ? g_ent[k].nvn : -1; *native = r && g_mode == VKN_NATIVE && g_ent[k].native && g_ent[k].impl;
    return 0;
}
void *etr_vkn_old(const char *name) {
    const int k = ent_find(name);
    if (g_old_hook) { void *r = g_old_hook(k, name); if (r) return r; }   // [3.4]
    return k >= 0 && atomic_load(&g_ent[k].resolved) && g_ent[k].implemented ? g_ent[k].old : NULL;
}
// [3.1] the HLE index (nvn_slot / nvn_names) of a resolved used entry, -1 = not resolved / not used (the census of hle_etr_vkn_make.c)
int etr_vkn_entry_hle(const char *name);
int etr_vkn_entry_hle(const char *name) { const int k = ent_find(name); return k >= 0 && atomic_load(&g_ent[k].resolved) ? g_ent[k].nvn : -1; }
// [1.1 27.11] hle_etr_vkn_direct.c: 1 = `impl` is the implementation slot of a resolved used entry that has our native function at mode 1
int etr_vkn_entry_native_slot(const char *name, void **impl);
int etr_vkn_entry_native_slot(const char *name, void **impl) {
    const int k = ent_find(name);
    return k >= 0 && g_mode == VKN_NATIVE && g_ent[k].native && impl && g_ent[k].impl == impl && atomic_load(&g_ent[k].resolved);
}
int etr_vkn_alongside(const char *name, void *fn, void **old) {
    const int k = ent_find(name);
    if (k < 0 || !fn || !old || g_ent[k].nalong >= ALONG_MAX) { LOG(RED "[vkn] alongside wrapper for %s refused (%s)", name, k < 0 ? "not a used entry" : "too many wrappers or no function"); return -1; }
    for (unsigned j = 0; j < g_ent[k].nalong; j++) if (g_ent[k].along[j] == fn) { LOG(RED "[vkn] alongside wrapper for %s refused (registered already)", name); return -1; }
    g_ent[k].along[g_ent[k].nalong] = fn; g_ent[k].along_old[g_ent[k].nalong] = old; g_ent[k].nalong++;
    return 0;
}
static void resolve_at(unsigned i, const char *name, void **impl, int implemented, int own);
void etr_vkn_nvn_resolved(unsigned i, const char *name, void **impl, int implemented) { resolve_at(i, name, impl, implemented, 0); }
// [7.3 3.12] route B's own NVN loader (hle_etr_vkn_nvnd.c, DM_VK_NATIVE_NVNDIRECT bit 1): the implementation cell of a used entry is ours
// (g_own, no HLE slot, no HLE index), the native function goes in as at the HLE's resolution (innermost, the alongside wrappers around it).
// What the game's table gets: the cell's content; NULL = not a used entry with a native function at mode 1 (the caller asks elsewhere).
// A name resolved before (the loader asks every name twice) gets the same function.
static void *g_own[N_ENT];
void *etr_vkn_own_resolve(const char *name, void ***cell);
void *etr_vkn_own_resolve(const char *name, void ***cell) {   // *cell: the implementation cell (hle_etr_vkn_direct.c bookkeeping)
    const int k = name ? ent_find(name) : -1;
    if (cell) *cell = NULL;
    if (k < 0 || g_mode != VKN_NATIVE || !g_ent[k].native) return NULL;
    if (atomic_load(&g_ent[k].resolved)) atomic_fetch_add(&g_lookups, 1);
    else resolve_at(~0u, name, &g_own[k], 0, 1);
    if (g_ent[k].impl != &g_own[k]) return NULL;   // (resolved by the HLE before: never at once with route B's loader)
    if (cell) *cell = &g_own[k];
    return g_own[k];
}
static void resolve_at(unsigned i, const char *name, void **impl, int implemented, int own) {
    atomic_fetch_add(&g_lookups, 1);
    const int k = ent_find(name);
    if (k < 0) { atomic_fetch_add(&g_unused_resolved, 1); return; }
    etr_entry *e = &g_ent[k];
    if (atomic_fetch_add(&e->resolved, 1)) return;   // first resolution only
    e->nvn = own ? -1 : (int)i; e->impl = impl; e->old = impl ? *impl : NULL; e->implemented = (uint8_t)!!implemented;
    const uint32_t n = atomic_fetch_add(&g_used_resolved, 1) + 1;
    // [1.3] the wrapper calls today's implementation (modes 2 and 1); [1.5] several chain in registration order (the last one runs first).
    // An entry the HLE does not implement holds the red stub, which needs the thunk's x16: a C wrapper cannot call it, so it gets NULL.
    // [2.1] mode 1: the native function is the innermost (it replaces the HLE function), alongside wrappers wrap it
    const int nat = g_mode == VKN_NATIVE && e->native && impl;
    if (nat) *impl = e->native;
    for (unsigned j = 0; impl && j < e->nalong; j++) { *e->along_old[j] = implemented || nat || j ? *impl : NULL; *impl = e->along[j]; }
    if (g_mode == VKN_ALONGSIDE) etr_vkn_cmd_route(i, name);           // package 1.4: the counter in front of the command-buffer entries
    const etr_entry_def *d = &k_ent[k];
    if (own) LOG("[vkn] NVN entry %u/%d %s: game slot main+%#x, %u call sites (proc-table %u, wrapper hook %u, resource hook %u, not needed %u), %s: native (route B's loader, 7.3)",
                 n, N_ENT, name, d->game_slot, d->sites, d->proc, d->wrap, d->res, d->none, k_group[d->group]);
    else
    LOG("%s[vkn] NVN entry %u/%d %s: game slot main+%#x, HLE #%u, %u call sites (proc-table %u, wrapper hook %u, resource hook %u, not needed %u), %s: %s", implemented ? "" : RED, n, N_ENT, name,
        d->game_slot, i, d->sites, d->proc, d->wrap, d->res, d->none, k_group[d->group],
        g_mode == VKN_NATIVE && e->native ? "native" : implemented ? (e->native ? "old path (HLE; native registered, mode 2)" : "old path (HLE)")
                                                                   : "UNIMPLEMENTED in the HLE (red stub)");
    if (e->nalong && impl) LOG("[vkn] NVN entry %s: route B's alongside wrapper%s installed (%u; %s)", name, e->nalong > 1 ? "s" : "", e->nalong,
                               implemented ? "today's function runs inside" : "no HLE function: the red stub is not called");   // [1.3]
}

// ---- nvnPrivate0 ----
static module_t *main_mod(void) { for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) return &g_mod[i]; return NULL; }
enum { NP0_GOT = 0x65cc050 };
static int g_np0_ok;            // the relocation at the GOT slot is nvnPrivate0's (this build)
static const uint32_t *g_np0;   // where the GOT slot points
static void np0_init(module_t *m) {
    uint64_t rela = 0, relasz = 0;
    for (const Elf64_Dyn *d = m->dyn; d && d->d_tag; d++) { if (d->d_tag == DT_RELA) rela = d->d_un.d_ptr; else if (d->d_tag == DT_RELASZ) relasz = d->d_un.d_val; }
    const Elf64_Rela *r = (const Elf64_Rela *)(m->base + rela);
    const char *sym = NULL; unsigned type = 0;
    for (uint64_t k = 0; rela && k < relasz / sizeof *r; k++)
        if (r[k].r_offset == NP0_GOT) { type = ELF64_R_TYPE(r[k].r_info); sym = m->strtab + m->symtab[ELF64_R_SYM(r[k].r_info)].st_name; break; }
    if (!sym || strcmp(sym, "nvnPrivate0") || type != R_AARCH64_GLOB_DAT) {
        LOG(RED "[vkn] nvnPrivate0: main+%#x holds %s (relocation type %u), not the GLOB_DAT of nvnPrivate0: another build, check skipped", NP0_GOT,
            sym ? sym : "no relocation", type);
        return;
    }
    g_np0_ok = 1;
    g_np0 = (const uint32_t *)(uintptr_t)*(const uint64_t *)(m->base + NP0_GOT);
    module_t *o = g_np0 ? module_of(g_np0) : NULL;
    if (!g_np0) LOG(RED "[vkn] nvnPrivate0: the import is unresolved (GOT main+%#x = 0): the 10 wrappers would fault on their test", NP0_GOT);
    else LOG("[vkn] nvnPrivate0: GOT main+%#x -> %s+%#llx", NP0_GOT, o ? o->name : "host", (unsigned long long)(o ? (uint64_t)((const uint8_t *)g_np0 - o->base) : (uint64_t)(uintptr_t)g_np0));
}
// 0 = dead as it must be; logs a red line when the wrappers would take the direct path (every time: it must never happen)
static int np0_check(const char *when) {
    if (!g_np0_ok || !g_np0) return 0;
    const uint32_t v = __atomic_load_n(g_np0, __ATOMIC_RELAXED);
    if (v) { LOG(RED "[vkn] nvnPrivate0 = %#x (%s): the engine's wrappers now write Switch GPU methods straight into NVN command memory, past our driver", v, when); return -1; }
    return 0;
}

void etr_vkn_merge_install(void) __attribute__((weak));   // [3.6б 27.11] hle_etr_vkn_merge.c
void etr_vkn_merge_census(void) __attribute__((weak));
void etr_vkn_pre2_install(void) __attribute__((weak));   // [5.4 30.11] hle_etr_vkn_pre2.c
void etr_vkn_pre2_census(void) __attribute__((weak));
void etr_vkn_hiz_install(void) __attribute__((weak));   // [5.4г 1.12] hle_etr_vkn_hiz.c
void etr_vkn_hiz_census(void) __attribute__((weak));
void etr_vkn_sort_install(void) __attribute__((weak));   // [3.6 / 3.8 26.11] hle_etr_vkn_sort.c
void etr_vkn_tricull_install(const void *main_base, uint64_t text_end) __attribute__((weak));   // [3.15 26.11] hle_etr_vkn_tricull.c
int etr_dup_install(uint8_t *base, uint64_t size, uint64_t text_end) __attribute__((weak));       // [dup 3.12] hle_etr_dup.c
void etr_vkn_ncull_install(void) __attribute__((weak));   // [3.15б 27.11] hle_etr_vkn_ncull.c
void etr_vkn_sort_census(void) __attribute__((weak));
void etr_vkn_light1_install(void) __attribute__((weak));   // [4.4 29.11] hle_etr_vkn_light1.c: the light and the fog application in one pass
void etr_vkn_light1_census(void) __attribute__((weak));
void etr_vkn_shc_install(void) __attribute__((weak));   // [4.6 27.11] hle_etr_vkn_shcache.c
void etr_vkn_shc_census(void) __attribute__((weak));
void etr_vkn_post_install(void) __attribute__((weak));   // [4.3 28.11] hle_etr_vkn_post.c: the reduction chains as compute
void etr_vkn_post_census(void) __attribute__((weak));
void etr_vkn_taalite_install(void) __attribute__((weak));   // [5.7 2.12] hle_etr_vkn_taalite.c: our fragment stages of the TAA resolve and the last pass
void etr_vkn_taalite_census(void) __attribute__((weak));
void etr_vkn_pol_census(void) __attribute__((weak));   // [4.1 27.11] hle_etr_vkn_policy.c: the class and every switch's value + source
void etr_vkn_drv_census(void) __attribute__((weak));   // [4.3 27.11] hle_etr_vkn_drv.c: the driver corrections
void etr_vkn_wrap_install(uint8_t *base, uint64_t size, uint64_t text_end) __attribute__((weak));   // [2.1 27.11] hle_etr_vkn_wrap.c: our draw wrappers
void etr_vkn_wrap_census(void) __attribute__((weak));
int etr_vkn_lpre_install(uint8_t *base, uint64_t size, uint64_t text_end) __attribute__((weak));   // [2.3 27.11] hle_etr_vkn_loop_pre.c: our own pre-pass surface loop
void etr_vkn_lpre_census(void) __attribute__((weak));
int etr_vkn_lshd_install(uint8_t *base, uint64_t size, uint64_t text_end) __attribute__((weak));   // [2.4 28.11] hle_etr_vkn_loop_shade.c: our own shading surface loops
void etr_vkn_lshd_census(void) __attribute__((weak));
void etr_vkn_bc_census(void) __attribute__((weak));    // [4.3 27.11] hle_etr_vkn_bc.c: BC textures by route
int etr_vkn_smerge_install(void) __attribute__((weak));   // [5.4а 30.11] hle_etr_vkn_smerge.c: DM_VK_NATIVE_STATICCENSUS (census only)
int etr_gfast_install(uint8_t *base, uint64_t size, uint64_t text_end) __attribute__((weak));   // [6.8 3.12] hle_etr_gfast.c
int etr_gprof_install(uint8_t *main_base, uint64_t main_size) __attribute__((weak));            // [6.8 3.12] hle_etr_gprof.c
void etr_vkn_smerge_census(void) __attribute__((weak));
int etr_vkn_tpp_install(uint8_t *base, uint64_t size) __attribute__((weak));   // [5.9 2.12] hle_etr_vkn_tpp.c: DM_VK_NATIVE_TPP (census), DM_VK_NATIVE_LODBIAS
void etr_vkn_tpp_census(void) __attribute__((weak));
// ---- the 10 s census (mode 2) ----
static void *census_thread(void *arg) {
    (void)arg;
    uint32_t last = ~0u;
    for (;;) {
        sleep(10);
        np0_check("census");
        etr_vkn_ops_census();   // package 2.5: compute, barriers, the other recording entries; the GPU-written-memory self-test once
        if (etr_vkn_pol_census) etr_vkn_pol_census();   // [4.1 27.11] the policy line (once, again when a reader noted a new value)
        if (etr_vkn_drv_census) etr_vkn_drv_census();   // [4.3 27.11] driver corrections (a line when a counter moved)
        if (etr_vkn_bc_census) etr_vkn_bc_census();   // [4.3 27.11] BC on a device without BC: routes, self-tests, fills
        etr_vkn_vis_census();   // [2.6] visibility: schemes, queries, conditions, timestamps, "в" against "а"
        etr_vkn_pool_census();   // [1.3] a line when the pools changed (DM_VK_NATIVE_POOL != 0)
        etr_vkn_cmd_census();   // package 1.4: contexts, entries, threads, compute -> context, draws (every 10 s)
        etr_vkn_tex_census(); etr_vkn_create_census();   // package 1.5: textures, heap, signals, TEXSIG; samplers, modules, GPU waits
        if (g_mode == VKN_NATIVE) { etr_vkn_frame_census(); etr_vkn_pass_census(); etr_vkn_draw_census(); etr_vkn_parrec_census(); }   // [2.1 / 2.4] [2.3] [P3]
        etr_vkn_lod_census();   // [lod 29.11] the engine's LOD choice: visible entities by level (DM_VK_NATIVE_LODCENSUS)
        if (etr_vkn_smerge_census) etr_vkn_smerge_census();   // [5.4а 30.11] instancing groups and static blocks of the visible surfaces (DM_VK_NATIVE_STATICCENSUS)
        if (etr_vkn_tpp_census) etr_vkn_tpp_census();   // [5.9 2.12] triangles a pixel: LOD geometry by screen size / level, the bias estimate (DM_VK_NATIVE_TPP)
        if (g_mode == VKN_NATIVE) etr_vkn_prof_census();   // [2.8] the PERF line, GPU by context / pass, top 20
        etr_vkn_state_census();   // [2.2] pipelines: draws, binds, passes, keys; PIPECHECK=2: the old path's pipeline, the hooks' C twins
        if (g_mode == VKN_NATIVE) { etr_vkn_view_census(); etr_vkn_fault_census(); }   // [С4/1 fast28] storage views / shapes; submit results, faults
        if (g_mode == VKN_NATIVE) etr_vkn_stale_census();   // [pic29] sampled targets not written for long (the lobby ghost)
        if (g_mode == VKN_NATIVE && etr_vkn_sort_census) etr_vkn_sort_census();   // [3.6 / 3.8 26.11] the sort, the pass census
        if (g_mode == VKN_NATIVE && etr_vkn_light1_census) etr_vkn_light1_census();   // [4.4 29.11] light + fog application in one pass
        if (g_mode == VKN_NATIVE && etr_vkn_merge_census) etr_vkn_merge_census();   // [3.6б 27.11] the merge
        if (g_mode == VKN_NATIVE && etr_vkn_pre2_census) etr_vkn_pre2_census();   // [5.4 30.11] the series of hidden shading draws
        if (g_mode == VKN_NATIVE && etr_vkn_hiz_census) etr_vkn_hiz_census();     // [5.4г 1.12] the two-phase pre-pass
        if (g_mode == VKN_NATIVE && etr_vkn_shc_census) etr_vkn_shc_census();   // [4.6 27.11] the shadow cache
        if (g_mode == VKN_NATIVE && etr_vkn_post_census) etr_vkn_post_census();   // [4.3 28.11] the reduction chains as compute
        if (g_mode == VKN_NATIVE && etr_vkn_taalite_census) etr_vkn_taalite_census();   // [5.7 2.12] DM_VK_NATIVE_TAALITE
        if (g_mode == VKN_NATIVE && etr_vkn_gext_census) etr_vkn_gext_census();   // [7.1/7.2 3.12] DM_VK_NATIVE_GATHEREXT
        if (g_mode == VKN_NATIVE && etr_vkn_mem_census) etr_vkn_mem_census();   // [7.1 3.12] RAM: total / available / process, the small-RAM defaults
        if (g_mode == VKN_NATIVE) etr_vkn_make_census();   // [3.1] created N of N by our functions
        if (g_mode == VKN_NATIVE) etr_vkn_shlib_census();   // [3.2] the shader library
        if (g_mode == VKN_NATIVE && etr_vkn_warm_census) etr_vkn_warm_census();   // [3.3] the warm-up: builds in a frame / by the warm-up, cache, list
        if (g_mode == VKN_NATIVE && etr_vkn_nonvn_census) etr_vkn_nonvn_census();   // [3.4] the path without NVN: what is left of the HLE / translator
        if (g_mode == VKN_NATIVE && etr_vkn_direct_census) etr_vkn_direct_census();   // [1.1 27.11] stacks, the entries the game got as our functions
        if (g_mode == VKN_NATIVE && etr_vkn_nvnd_census) etr_vkn_nvnd_census();   // [7.3 3.12] the loader, the HLE NVN code route B still calls, the per-entry census
        if (g_mode == VKN_NATIVE && etr_vkn_wrap_census) etr_vkn_wrap_census();   // [2.1 27.11] the draw wrappers: calls, one-call draws, verify
        if (g_mode == VKN_NATIVE && etr_vkn_lpre_census) etr_vkn_lpre_census();   // [2.3 27.11] our pre-pass loop: loops, surfaces, verify
        if (g_mode == VKN_NATIVE && etr_vkn_lshd_census) etr_vkn_lshd_census();   // [2.4 28.11] our shading loops: loops, surfaces, draws, queries, verify
        const uint32_t used = atomic_load(&g_used_resolved), unused = atomic_load(&g_unused_resolved);
        if (used + unused == last) continue;   // the loader resolves everything once at device init: a line when the picture changes
        last = used + unused;
        unsigned impl = 0, native = 0, miss = 0, by_group[G_N] = {0};
        for (int k = 0; k < N_ENT; k++) {
            if (!atomic_load(&g_ent[k].resolved)) { miss++; continue; }
            impl += g_ent[k].implemented || g_ent[k].nvn < 0; native += g_ent[k].native != NULL; by_group[k_ent[k].group]++;   // [7.3] nvn < 0: route B's loader (no HLE function to miss)
        }
        uint64_t hs[3]; etr_vkn_stack_stats(hs);
        LOG("[vkn] entries: %u of %d used resolved (native %u, old path %u, of them unimplemented %u; never resolved %u); unused resolved %u; "
            "by group: objects %u, command memory %u, recording %u, queue %u, pools %u, resources %u, device %u; nvnPrivate0 %s; host-stack calls %llu / %llu / %llu",
            used, N_ENT, g_mode == VKN_NATIVE ? native : 0, g_mode == VKN_NATIVE ? used - native : used, used - impl, miss, unused,
            by_group[G_OBJ], by_group[G_CMDMEM], by_group[G_REC], by_group[G_QUEUE], by_group[G_POOL], by_group[G_CREATE], by_group[G_DEVICE],
            !g_np0_ok ? "unchecked" : g_np0 && *g_np0 ? "SET" : "0", (unsigned long long)hs[0], (unsigned long long)hs[1], (unsigned long long)hs[2]);
    }
    return NULL;
}

void etr_vkn_after_load(void) {
    if (!g_mode) return;
    module_t *m = main_mod();
    if (!m || !m->base) { LOG(RED "[vkn] no main module: route B checks skipped"); return; }
    for (int k = 1; k < N_ENT; k++)   // ent_find bisects: the generator writes the rows sorted
        if (strcmp(k_ent[k - 1].name, k_ent[k].name) >= 0) { LOG(RED "[vkn] entry table not sorted at %s: regenerate hle_etr_vkn_entries.h", k_ent[k].name); break; }
    np0_init(m);
    if (!np0_check("boot") && g_np0_ok) LOG("[vkn] nvnPrivate0 = 0 at boot: the wrappers call the NVN slots (the only path our driver sees)");
    etr_vkn_stack_selftest();
    etr_vkn_ops_install(m->base, m->size);   // package 2.5 (hle_etr_vkn_rec_ops.c): modes 1 and 2, before the game resolves NVN names
    etr_vkn_vis_install(m->base, m->size);   // [2.6] hle_etr_vkn_vis.c: the counter / condition / timestamp entries (mode 1), counted at mode 2
    etr_vkn_pool_install(m->base, m->size, m->text_end);   // [1.3] DM_VK_NATIVE_POOL (hle_etr_vkn_pool.c): before the game's NVN loader resolves names
    etr_vkn_cmd_install(m->base, m->size);   // package 1.4 (hle_etr_vkn_cmd.c), before the game resolves NVN names; [2.1] mode 1 too (vkn_mt: the recorder pools; the counter is routed at mode 2 only)
    etr_vkn_tex_install(m->base, m->size, m->text_end); etr_vkn_create_install(m->base, m->size, m->text_end);   // package 1.5 (hle_etr_vkn_tex.c / _create.c); [2.1] mode 1 too
    if (g_mode == VKN_NATIVE) { etr_vkn_frame_install(m->base, m->size); etr_vkn_pass_install(); }   // [2.1 / 2.4] the native entries (hle_etr_vkn_frame.c / _pass.c)
    if (g_mode == VKN_NATIVE) etr_vkn_parrec_install((uint8_t *)m->base, m->size);   // [P3] hle_etr_vkn_parrec.c (DM_VK_NATIVE_PARREC)
    etr_vkn_lod_install((uint8_t *)m->base, m->size);   // [lod 29.11] hle_etr_vkn_lod.c: entry notes of the LOD jobs (census only)
    if (etr_gfast_install) etr_gfast_install((uint8_t *)m->base, m->size, m->text_end);   // [6.8 3.12] hle_etr_gfast.c: DM_GAME_FAST_<name>, DM_GAME_FAST_AB
    if (etr_gprof_install) etr_gprof_install((uint8_t *)m->base, m->size);               // [6.8 3.12] hle_etr_gprof.c: DM_GAME_PCPROF (off by default)
    if (etr_vkn_smerge_install) etr_vkn_smerge_install();   // [5.4а 30.11] hle_etr_vkn_smerge.c: reads the LOD job block (census only)
    if (etr_vkn_tpp_install) etr_vkn_tpp_install((uint8_t *)m->base, m->size);   // [5.9 2.12] hle_etr_vkn_tpp.c: the census (off by default) and DM_VK_NATIVE_LODBIAS (1 by default since 2.12, owner)
    if (g_mode == VKN_NATIVE) etr_vkn_prof_install();   // [2.8] DM_VK_NATIVE_PROF / _DUMP (hle_etr_vkn_prof.c)
    if (g_mode == VKN_NATIVE) { etr_vkn_view_install(); etr_vkn_fault_install(); }   // [С4/1 fast28] DM_VK_NATIVE_VIEWFIX; FAULTCHECK / ZEROSINK, the first-failure report
    if (g_mode == VKN_NATIVE) etr_vkn_stale_on();   // [pic29] DM_VK_NATIVE_STALE (hle_etr_vkn_stale.c)
    etr_vkn_state_install(m->base, m->size, m->text_end);   // [2.2] hle_etr_vkn_state.c: DM_VK_NATIVE_PIPECHECK / _STATE, the six state wrappers
    if (g_mode == VKN_NATIVE) etr_vkn_draw_install(m->base, m->size);   // [2.3] hle_etr_vkn_draw.c: the draws, vertex buffers, 16-byte blocks, setters
    if (g_mode == VKN_NATIVE && etr_vkn_wrap_install) etr_vkn_wrap_install(m->base, m->size, m->text_end);   // [2.1 27.11] hle_etr_vkn_wrap.c: DM_VK_NATIVE_WRAP, the five draw wrappers -> C twins, one call a draw
    if (g_mode == VKN_NATIVE && etr_vkn_lpre_install) etr_vkn_lpre_install((uint8_t *)m->base, m->size, m->text_end);   // [2.3 27.11] hle_etr_vkn_loop_pre.c: DM_VK_NATIVE_OWNLOOP_PRE, the pre-pass surface loops -> ours (after wrap + parrec)
    if (g_mode == VKN_NATIVE && etr_vkn_lshd_install) etr_vkn_lshd_install((uint8_t *)m->base, m->size, m->text_end);   // [2.4 28.11] hle_etr_vkn_loop_shade.c: DM_VK_NATIVE_OWNLOOP_SHADE, the six shading loops of 0x334cb80 -> ours
    if (g_mode == VKN_NATIVE && etr_vkn_tricull_install) etr_vkn_tricull_install(m->base, m->text_end);   // [3.15 26.11] hle_etr_vkn_tricull.c: DM_VK_NATIVE_TRICULL, the records check
    if (g_mode == VKN_NATIVE && etr_dup_install) etr_dup_install((uint8_t *)m->base, m->size, m->text_end);   // [dup 3.12] hle_etr_dup.c: DM_ETR_DUP_TCREC / _AB, DM_ETR_JOBPROF
    if (g_mode == VKN_NATIVE && etr_vkn_ncull_install) etr_vkn_ncull_install();   // [3.15б 27.11] hle_etr_vkn_ncull.c: DM_VK_NATIVE_CULL (the kernel is made at the first program with a culling GS)
    if (g_mode == VKN_NATIVE && etr_vkn_sort_install) etr_vkn_sort_install();   // [3.6 / 3.8 26.11] hle_etr_vkn_sort.c: DM_VK_NATIVE_SORT / _PREMERGE / _PCEN (after the profiler)
    if (g_mode == VKN_NATIVE && etr_vkn_merge_install) etr_vkn_merge_install();   // [3.6б 27.11] hle_etr_vkn_merge.c: DM_VK_NATIVE_MERGE / _MAX
    if (g_mode == VKN_NATIVE && etr_vkn_pre2_install) etr_vkn_pre2_install();   // [5.4 30.11] hle_etr_vkn_pre2.c: DM_VK_NATIVE_PRE2 / _N / _KEY
    if (g_mode == VKN_NATIVE && etr_vkn_hiz_install) etr_vkn_hiz_install();     // [5.4г 1.12] hle_etr_vkn_hiz.c: DM_VK_NATIVE_PRE2_HIZ (after PRE2_MIN)
    if (g_mode == VKN_NATIVE && etr_vkn_light1_install) etr_vkn_light1_install();   // [4.4 29.11] hle_etr_vkn_light1.c: DM_VK_NATIVE_LIGHT1 (after the sort: its flush hook)
    if (g_mode == VKN_NATIVE && etr_vkn_shc_install) etr_vkn_shc_install();   // [4.6 27.11] hle_etr_vkn_shcache.c: DM_VK_NATIVE_SHCACHE / _KB / _VN
    if (g_mode == VKN_NATIVE && etr_vkn_post_install) etr_vkn_post_install();   // [4.3 28.11] hle_etr_vkn_post.c: DM_VK_NATIVE_POST / _KEYS
    if (g_mode == VKN_NATIVE && etr_vkn_taalite_install) etr_vkn_taalite_install();   // [5.7 2.12] hle_etr_vkn_taalite.c: DM_VK_NATIVE_TAALITE / _MASK
    if (g_mode == VKN_NATIVE) etr_vkn_make_install();   // [3.1] hle_etr_vkn_make.c: creation by our functions (DM_VK_NATIVE_CREATE)
    if (g_mode == VKN_NATIVE && etr_vkn_nonvn_install) etr_vkn_nonvn_install();   // [3.4] hle_etr_vkn_nonvn.c: the HLE's remaining entries, physical pools on our memory (after the pools' init)
    if (g_mode == VKN_NATIVE && etr_vkn_nvnd_install) etr_vkn_nvnd_install();   // [7.3 3.12] hle_etr_vkn_nvnd.c: route B's loader (after every native is registered)
    LOG("[vkn] entry table: %d entries main calls (%d call sites in %d functions), %d names its loader resolves; native functions registered: none yet (package 1.2: skeleton)",
        N_ENT, ETR_VKN_SITES, ETR_VKN_FUNCS, ETR_VKN_RESOLVED);
    if (g_mode == VKN_NATIVE && etr_vkn_warm_install) etr_vkn_warm_install();   // [3.3] hle_etr_vkn_warm.c: DM_VK_NATIVE_WARM / _SEED (after the draws' install)
    pthread_t t;
    if (!pthread_create(&t, NULL, census_thread, NULL)) pthread_detach(t);
}
#endif
