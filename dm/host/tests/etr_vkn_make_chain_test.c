// [ETERNAL route B 3.1] Host test of the CHAIN a creation call of the game goes through at DM_VK_NATIVE=1 (x86 Linux, WSL gcc): the real
// entry table (hle_etr_vkn.c: etr_vkn_boot / _native / _alongside / _nvn_resolved), package 3.1's functions (hle_etr_vkn_make.c) and the real
// HLE (gfx/nvn/hle_nvn.c, its HLE function is what the slot held before route B). An alongside wrapper (as 1.3 / 1.5 / 2.x register them)
// must run outside our function, our function must replace the HLE's (no translator call: the stub counts of etr_vkn_make_stubs.inc stay
// 0), etr_vkn_old must still name the HLE function; an entry without a wrapper gets our function directly; DM_VK_NATIVE_CREATE=0 ("off"
// run): the HLE function inside the wrapper as before.
// Build + run: dm/host/tests/etr_vkn_test.sh.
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
#include "../hle_etr_vkn_make.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "etr_vkn_make_stubs.inc"
void vkn_set_mode(int m) { (void)m; }   // (dm/gfx/vkn/vkn_core.c)


typedef struct { const char *name; void *fn; } nvn_impl;
extern const nvn_impl __start_swnvn[], __stop_swnvn[];
static void *hle(const char *name) { for (const nvn_impl *p = __start_swnvn; p < __stop_swnvn; p++) if (!strcmp(p->name, name)) return p->fn; return NULL; }
static int idx(const char *name) { for (int i = 0; i < 523; i++) if (!strcmp(nvn_names[i], name)) return i; return -1; }

typedef void (*fn_tfini)(void *); typedef uint8_t (*fn_pinit)(void *, const void *);
static fn_tfini o_tfini; static int g_wrap;
static void w_tfini(void *t) { g_wrap++; if (o_tfini) o_tfini(t); }   // an alongside wrapper (route B's records)

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const int off = argc > 1 && !strcmp(argv[1], "off");
    setenv("DM_VK_NATIVE", "1", 1); setenv("DM_VK_NATIVE_OLD_OFF", "0", 1); if (off) setenv("DM_VK_NATIVE_CREATE", "0", 1);
    etr_vkn_boot();
    CHECK(etr_vkn_mode() == 1);
    CHECK(etr_vkn_make_install() == (off ? 0 : ETR_MK_ALL));
    CHECK(etr_vkn_alongside("nvnTextureFinalize", (void *)w_tfini, (void **)&o_tfini) == 0);
    // the game's loader resolves the names: the slots hold the HLE functions (hle_nvn.c nvn_lookup -> etr_vkn_nvn_resolved)
    void *s_tfini = hle("nvnTextureFinalize"), *s_pinit = hle("nvnMemoryPoolInitialize"), *s_tinit = hle("nvnTextureInitialize");
    void *h_tfini = s_tfini, *h_pinit = s_pinit;
    CHECK(s_tfini && s_pinit && s_tinit);
    etr_vkn_nvn_resolved((unsigned)idx("nvnTextureFinalize"), "nvnTextureFinalize", &s_tfini, 1);
    etr_vkn_nvn_resolved((unsigned)idx("nvnMemoryPoolInitialize"), "nvnMemoryPoolInitialize", &s_pinit, 1);
    etr_vkn_nvn_resolved((unsigned)idx("nvnTextureInitialize"), "nvnTextureInitialize", &s_tinit, 1);
    CHECK(s_tfini == (void *)w_tfini);                   // the wrapper outermost
    CHECK(off ? (void *)o_tfini == h_tfini : (void *)o_tfini != h_tfini);   // inside it: ours (or the HLE's at CREATE=0)
    CHECK(off ? s_pinit == h_pinit : s_pinit != h_pinit);
    CHECK(etr_vkn_old("nvnTextureFinalize") == h_tfini && etr_vkn_old("nvnMemoryPoolInitialize") == h_pinit);
    // a texture finalized through the slot: the wrapper runs, the translator is not reached (HLE: mtl_tex_release)
    tex_t t; memset(&t, 0, sizeof t); t.magic = MAGIC('T', 'E', 'X', 0); t.serial = 5;
    const int t0 = tr_sum();
    ((fn_tfini)s_tfini)(&t);
    CHECK(g_wrap == 1 && t.magic == 0);
    CHECK(off ? g_tr[T_TEX_REL] == 1 : tr_sum() == t0);
    // a pool through the slot of an entry without a wrapper: ours directly (HLE: zero-copy, pool list, page watching)
    static uint8_t store[1 << 16] __attribute__((aligned(4096)));
    pool_builder_t b; memset(&b, 0, sizeof b); b.flags = 0x22; b.mem = store; b.size = sizeof store;
    uint8_t pool[0x100]; memset(pool, 0xa5, sizeof pool);
    const int t1 = tr_sum();
    CHECK(((fn_pinit)s_pinit)(pool, &b) == 1);
    CHECK(off ? tr_sum() == t1 + 3 : tr_sum() == t1);
    CHECK(((pool_t *)pool)->mem == store && ((pool_t *)pool)->flags == 0x22 && ((pool_t *)pool)->magic == MAGIC('P', 'O', 'O', 'L'));
    if (!off) CHECK(etr_vkn_make_calls("nvnTextureFinalize") == 1 && etr_vkn_make_calls("nvnMemoryPoolInitialize") == 1);
    printf("chain%s: slot -> alongside wrapper -> %s; translator calls %d\n", off ? " (DM_VK_NATIVE_CREATE=0)" : "", off ? "the HLE function" : "our function", tr_sum());
    printf("etr_vkn_make_chain_test%s: %d checks, %d failed\n", off ? " off" : "", g_checks, g_fails);
    return g_fails != 0;
}
