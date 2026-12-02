// [ETERNAL route B 7.3 3.12] Host test of hle_etr_vkn_nvnd.c (x86 Linux, WSL gcc): route B's own NVN loader against the real entry table
// (hle_etr_vkn.c), 1.1's bookkeeping (hle_etr_vkn_direct.c) and the REAL HLE (gfx/nvn/hle_nvn.c: nvn_lookup asks route B first), the doors'
// counters and the census line.
//   run ""      (DM_VK_NATIVE_NVNDIRECT unset = 3) the HLE's GetProcAddress hands the game OUR GetProcAddress; through it a used entry gets our
//               native (the alongside wrapper outermost), twice the same; a used entry without a native and a name main never calls get the
//               HLE's thunk (dm_nvn_lookup_hle); calls go uncounted by the thunks; the entry has no HLE index; the census says "answered by
//               route B"; the doors count.
//   run "off"   (=0) the HLE answers as before 7.3 (1.1: our native for a used entry, the thunk for GetProcAddress itself), nothing asked of us.
//   run "cen"   (DM_VK_NATIVE_NVNCEN=1) DM_NVN_PROF is set, direct calls off, the loader stays the HLE's; the per-entry census line runs.
//   run "nohle" (built without hle_nvn.o, -DNOHLE) route B's loader alone: names without a function get our red stubs (one per name, the same
//               twice), a stub call returns 0, counted, named red.
// Build + run: work/hosttest-s73/run.sh (the s73 list) / dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle.h"
#include "../../gfx/nvn/nvn_obj.h"
#include "../hle_etr_vkn.h"
#include "../hle_etr_vkn_direct.h"
#include "../hle_etr_vkn_nvnd.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "etr_vkn_make_stubs.inc"
void vkn_set_mode(int m) { (void)m; }   // (dm/gfx/vkn/vkn_core.c)
int etr_vkn_nonvn_mask(void) { return 0x1f; }   // (hle_etr_vkn_nonvn.c: bit 2 = our fallbacks)
uint64_t etr_vkn_nonvn_cmd_tokens(void) { return 7; }
int etr_vkn_entry_info(int k, const char **name, int *hle, int *native);
typedef void *(*fn_gpa)(const void *dev, const char *name);
#ifndef NOHLE
extern struct { _Atomic uint64_t cnt; void *fn; } nvn_slot[];
typedef struct { const char *name; void *fn; } nvn_impl;
extern const nvn_impl __start_swnvn[], __stop_swnvn[];
static void *hle(const char *name) { for (const nvn_impl *p = __start_swnvn; p < __stop_swnvn; p++) if (!strcmp(p->name, name)) return p->fn; return NULL; }
static int idx(const char *name) { for (int i = 0; i < 523; i++) if (!strcmp(nvn_names[i], name)) return i; return -1; }
static void *thunk_of(const char *name) { return nvn_thunk[idx(name)]; }
#endif

static _Atomic int g_nat_fini, g_nat_init, g_wrap;
static void nat_fini(void *t) { (void)t; atomic_fetch_add(&g_nat_fini, 1); }
static uint8_t nat_init(void *t, const void *b) { (void)t; (void)b; atomic_fetch_add(&g_nat_init, 1); return 1; }
typedef uint8_t (*fn_tinit)(void *, const void *);
static fn_tinit o_init;
static uint8_t w_init(void *t, const void *b) { atomic_fetch_add(&g_wrap, 1); return o_init ? o_init(t, b) : 0; }

static char g_log[65536]; static FILE *g_old, *g_mem;
static void cap_on(void) { memset(g_log, 0, sizeof g_log); g_old = stderr; g_mem = fmemopen(g_log, sizeof g_log - 1, "w"); if (g_mem) stderr = g_mem; }
static void cap_off(void) { if (g_mem) { fflush(g_mem); fclose(g_mem); stderr = g_old; g_mem = NULL; } fputs(g_log, stdout); }
#ifndef NOHLE
static int entry_hle(const char *want) {
    for (int k = 0; k < 180; k++) { const char *n; int h, nat; if (!etr_vkn_entry_info(k, &n, &h, &nat) && !strcmp(n, want)) return h; }
    return -99;
}
#endif

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *run = argc > 1 ? argv[1] : "";
    const int off = !strcmp(run, "off"), cen = !strcmp(run, "cen");
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_OLD_OFF", "0", 1);
    if (off) setenv("DM_VK_NATIVE_NVNDIRECT", "0", 1);
    if (cen) setenv("DM_VK_NATIVE_NVNCEN", "1", 1);
    for (int i = 0; i < 523; i++) nvn_thunk[i] = (void *)(uintptr_t)(0x100000 + 16 * i);   // the generated thunks' addresses (a pattern here)
    etr_vkn_boot();
    CHECK(etr_vkn_mode() == 1);
    CHECK(cen ? getenv("DM_NVN_PROF") && !etr_vkn_direct_calls() : etr_vkn_direct_calls() == 1);
    CHECK(etr_vkn_native("nvnTextureFinalize", (void *)nat_fini) == 0);
    CHECK(etr_vkn_native("nvnTextureInitialize", (void *)nat_init) == 0);
    CHECK(etr_vkn_alongside("nvnTextureInitialize", (void *)w_init, (void **)&o_init) == 0);
    etr_vkn_nvnd_install();
    const int ld = !off && !cen;
    CHECK(etr_vkn_nvnd_mask() == (off ? 0 : cen ? 2 : 3));
    etr_vkn_nvnd_stats s;
#ifndef NOHLE
    fn_gpa hgpa = (fn_gpa)hle("nvnDeviceGetProcAddress");   // what the game's bootstrap call reaches (nvnBootstrapLoader -> nvn_lookup)
    CHECK(hgpa != NULL);
    fn_gpa gpa = (fn_gpa)hgpa(NULL, "nvnDeviceGetProcAddress");
    CHECK(ld ? gpa != hgpa && gpa != thunk_of("nvnDeviceGetProcAddress") : gpa == thunk_of("nvnDeviceGetProcAddress"));
    if (!ld) gpa = hgpa;   // (the thunk is a pattern here: the HLE function stands for it)
    void *p_fini = gpa(NULL, "nvnTextureFinalize"), *p_init = gpa(NULL, "nvnTextureInitialize");
    void *p_fini2 = gpa(NULL, "nvnTextureFinalize"), *p_init2 = gpa(NULL, "nvnTextureInitialize");
    void *p_size = gpa(NULL, "nvnBufferGetSize"), *p_int = gpa(NULL, "nvnDeviceGetInteger");
    CHECK(cen ? p_fini == thunk_of("nvnTextureFinalize") : p_fini == (void *)nat_fini);
    CHECK(cen ? p_init == thunk_of("nvnTextureInitialize") : p_init == (void *)w_init);
    CHECK(p_fini2 == p_fini && p_init2 == p_init);
    CHECK(p_size == thunk_of("nvnBufferGetSize") && p_int == thunk_of("nvnDeviceGetInteger"));   // no native / a name main never calls: the HLE's answer
    CHECK(entry_hle("nvnTextureFinalize") == (ld ? -1 : idx("nvnTextureFinalize")));   // route B's loader: no HLE slot behind the entry
    if (!cen) {
        ((void (*)(void *))p_fini)(NULL);
        uint8_t tex[64] = {0}; CHECK(((fn_tinit)p_init)(tex, NULL) == 1);
        CHECK(g_nat_fini == 1 && g_nat_init == 1 && g_wrap == 1);
        CHECK(atomic_load(&nvn_slot[idx("nvnTextureFinalize")].cnt) == 0);
        uint64_t d[6]; etr_vkn_direct_stats(d); CHECK(d[5] == 0 && d[2] >= 2);
    }
    etr_vkn_nvnd_stats_get(&s);
    if (ld) CHECK(s.asked == 7 && s.getproc == 1 && s.ours == 4 && s.to_hle == 2 && s.stubs == 0 && s.unknown == 0);
    else CHECK(s.asked == 0 && s.ours == 0);
    CHECK(s.tokens == 7);
#else
    CHECK(ld);
    fn_gpa gpa = (fn_gpa)etr_vkn_nvnd_lookup("nvnDeviceGetProcAddress");
    CHECK(gpa != NULL);
    void *p_fini = gpa(NULL, "nvnTextureFinalize"), *p_size = gpa(NULL, "nvnBufferGetSize"), *p_int = gpa(NULL, "nvnDeviceGetInteger");
    void *p_int2 = gpa(NULL, "nvnDeviceGetInteger"), *p_x = gpa(NULL, "nvnSomethingNew");
    CHECK(p_fini == (void *)nat_fini);
    CHECK(p_size && p_int && p_x && p_size != p_int && p_int != p_x && p_int2 == p_int);   // one stub per name, the same twice
    cap_on();
    const uint64_t r = ((uint64_t (*)(void))p_int)(); ((uint64_t (*)(void))p_int)(); ((uint64_t (*)(void))p_x)();
    cap_off();
    CHECK(r == 0 && strstr(g_log, "nvnDeviceGetInteger called (1)") && strstr(g_log, "nvnSomethingNew called (1)"));
    etr_vkn_nvnd_stats_get(&s);
    CHECK(s.stubs == 3 && s.stub_calls == 3 && s.to_hle == 0 && s.ours == 1 && s.getproc == 1);
#endif
    // the doors: counted; NVNCEN: timed (the first frame mark takes the load snapshot of the thunks' counts)
#ifndef NOHLE
    if (cen) nvn_slot[idx("nvnTextureFinalize")].cnt += 30;
#endif
    etr_vkn_nu_hit(ETR_NU_FRAME_MARK); etr_vkn_nu_hit(ETR_NU_FRAME_MARK); etr_vkn_nu_hit(ETR_NU_MAPV); etr_vkn_nu_hit(ETR_NU_N); etr_vkn_nu_hit(-1);
    ETR_NU_TIMED(ETR_NU_PRESENT_FEED, (void)0); ETR_NU(ETR_NU_SERIAL); (void)ETR_NU_E(ETR_NU_SERIAL);
    etr_vkn_nvnd_stats_get(&s);
    CHECK(s.door[ETR_NU_FRAME_MARK] == 2 && s.door[ETR_NU_MAPV] == 1 && s.door[ETR_NU_PRESENT_FEED] == 1 && s.door[ETR_NU_SERIAL] == 2);
    CHECK(etr_vkn_nu_timing() == cen);
    cap_on(); etr_vkn_nvnd_census(); etr_vkn_nvnd_census(); cap_off();   // the second one: nothing moved, no line
    CHECK(strstr(g_log, ld ? "the game's loader answered by route B" : "the game's loader answered by the HLE") != NULL);
    if (cen) CHECK(strstr(g_log, "[vkn] NVN census (7.3, DM_VK_NATIVE_NVNCEN=1) load (start -> the first frame, totals): 30.0 calls of 1 entries") != NULL
                   && strstr(g_log, "top by calls: TextureFinalize 30.0") != NULL);
    { const char *a = strstr(g_log, "[vkn] NVN (7.3): DM_VK_NATIVE_NVNDIRECT"); CHECK(a && !strstr(a + 1, "[vkn] NVN (7.3): DM_VK_NATIVE_NVNDIRECT")); }
#ifdef NOHLE
    CHECK(strstr(g_log, "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91[vkn] NVN (7.3)") != NULL);   // stub calls: red
#endif
#ifndef NOHLE
    if (cen) {   // the per-entry census: the thunk's counts and times of two entries over 3 frames
        nvn_slot[idx("nvnTextureFinalize")].cnt += 30; nvn_slot[idx("nvnBufferGetSize")].cnt += 6;
        cap_on(); etr_vkn_nvnd_census(); cap_off();   // (no frames counted here: no window line; the load line once)
        CHECK(strstr(g_log, "[vkn] NVN (7.3)") != NULL && strstr(g_log, "census (7.3, DM_VK_NATIVE_NVNCEN=1) load") == NULL);
    }
#endif
    printf("etr_vkn_nvnd_test%s%s: %d checks, %d failed\n", *run ? " " : "", run, g_checks, g_fails);
    return g_fails != 0;
}
