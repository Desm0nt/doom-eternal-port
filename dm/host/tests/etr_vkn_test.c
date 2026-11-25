// [ETERNAL route B] Host test of the route-B skeleton in dm/host (hle_etr_vkn.c, package 1.2), x86 Linux (WSL gcc), without the game:
//   mode     DM_VK_NATIVE unset / 0 / 2 / 1 / junk through etr_vkn_boot (one process per value: the boot reads it once);
//   mode 0   etr_vkn_after_load does nothing (no line, no thread);
//   entries  every one of the 180 used names resolved through etr_vkn_nvn_resolved: one line each, the first time only; an unused name
//            only counted; a native function registered for a used name stays out of the slot in mode 2; an unknown name refused;
//   np0      a fake main module (sparse mapping) with the GLOB_DAT of nvnPrivate0 at main+0x65cc050: 0 -> quiet line; set -> red line;
//            a relocation of another symbol there -> "another build", check skipped.
// The host stack part (hle_etr_vkn_stack.c) has no veneer on x86: its self-test only says so. Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../hle.h"
#include "../hle_etr_vkn.h"

module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) {
    for (int i = 0; i < g_nmod; i++) if ((const uint8_t *)p >= g_mod[i].base && (const uint8_t *)p < g_mod[i].base + g_mod[i].size) return &g_mod[i];
    return NULL;
}
void *nvn_bigstack_top(uintptr_t sp) { (void)sp; return NULL; }
void vkn_set_mode(int mode);
int vkn_mode(void);

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; fprintf(stdout, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

// stderr (LOG) of fn() in a child, into buf; returns the child's exit code
static int child(void (*fn)(void), char *buf, size_t n) {
    int p[2]; if (pipe(p)) return -1;
    const pid_t pid = fork();
    if (!pid) { dup2(p[1], 2); close(p[0]); fn(); fflush(stderr); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }

// ---- a fake main: RELA with one GLOB_DAT at 0x65cc050, symtab / strtab, the word it points to ----
enum { IMG = 0x6600000, NP0_GOT = 0x65cc050, RELA_OFF = 0x1000, SYM_OFF = 0x2000, STR_OFF = 0x3000, WORD_OFF = 0x4000 };
static Elf64_Dyn g_dyn[3];
static void fake_main(const char *sym, uint32_t word, int got_null) {
    uint8_t *b = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    module_t *m = &g_mod[g_nmod++]; memset(m, 0, sizeof *m); strcpy(m->name, "main"); m->base = b; m->size = IMG;
    Elf64_Rela *r = (Elf64_Rela *)(b + RELA_OFF);
    r[0].r_offset = 0x10; r[0].r_info = R_AARCH64_RELATIVE; r[0].r_addend = 0x20;   // an unrelated one first
    r[1].r_offset = NP0_GOT; r[1].r_info = (uint64_t)1 << 32 | R_AARCH64_GLOB_DAT;
    Elf64_Sym *s = (Elf64_Sym *)(b + SYM_OFF); s[1].st_name = 1;
    strcpy((char *)b + STR_OFF + 1, sym);
    m->symtab = s; m->strtab = (const char *)b + STR_OFF;
    g_dyn[0].d_tag = DT_RELA; g_dyn[0].d_un.d_ptr = RELA_OFF; g_dyn[1].d_tag = DT_RELASZ; g_dyn[1].d_un.d_val = 2 * sizeof(Elf64_Rela); m->dyn = g_dyn;
    *(uint32_t *)(b + WORD_OFF) = word;
    *(uint64_t *)(b + NP0_GOT) = got_null ? 0 : (uint64_t)(uintptr_t)(b + WORD_OFF);
}

// ---- runs ----
static const char *const k_used[] = {
#define ETR_VKN_ENTRY(n, slot, s, p, w, r, x, g) #n,
#include "../hle_etr_vkn_entries.h"
#undef ETR_VKN_ENTRY
};
static void boot_only(void) { etr_vkn_boot(); fprintf(stderr, "MODE %d %d\n", etr_vkn_mode(), vkn_mode()); }
static void off_run(void) {
    unsetenv("DM_VK_NATIVE"); fake_main("nvnPrivate0", 0, 0); etr_vkn_boot(); etr_vkn_after_load();
    fprintf(stderr, "MODE %d\n", etr_vkn_mode());
}
static void *g_impl[600];
static int fake_fn_a(void) { return 1; }
static int fake_fn_native(void) { return 2; }
static void alongside_run(void) {
    setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnPrivate0", 0, 0); etr_vkn_boot();
    CHECK(etr_vkn_native("nvnCommandBufferDrawElements", (void *)fake_fn_native) == 0);
    CHECK(etr_vkn_native("nvnNoSuchEntry", (void *)fake_fn_native) == -1);
    etr_vkn_after_load();
    const unsigned n = sizeof k_used / sizeof k_used[0];
    for (unsigned i = 0; i < n; i++) {
        g_impl[i] = (void *)fake_fn_a;
        etr_vkn_nvn_resolved(i, k_used[i], &g_impl[i], i != 3);   // entry 3 "unimplemented"
        etr_vkn_nvn_resolved(i, k_used[i], &g_impl[i], i != 3);   // a second resolution: no second line
    }
    for (unsigned i = 0; i < n; i++) CHECK(g_impl[i] == (void *)fake_fn_a);   // mode 2: nothing replaced
    void *u = (void *)fake_fn_a; etr_vkn_nvn_resolved(500, "nvnWindowGetCrop", &u, 1); CHECK(u == (void *)fake_fn_a);
    fprintf(stderr, "MODE %d USED %u\n", etr_vkn_mode(), n);
}
static void np0_set_run(void) { setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnPrivate0", 1, 0); etr_vkn_boot(); etr_vkn_after_load(); }
static void np0_null_run(void) { setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnPrivate0", 0, 1); etr_vkn_boot(); etr_vkn_after_load(); }
static void np0_other_run(void) { setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnSomethingElse", 1, 0); etr_vkn_boot(); etr_vkn_after_load(); }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 20];
    struct { const char *v; const char *mode; int red; } k_modes[] = {{NULL, "MODE 0 0", 0}, {"0", "MODE 0 0", 0}, {"", "MODE 0 0", 0}, {"2", "MODE 2 2", 0},
                                                                        {"1", "MODE 0 0", 1}, {"3", "MODE 0 0", 1}, {"yes", "MODE 0 0", 1}};
    for (unsigned k = 0; k < sizeof k_modes / sizeof k_modes[0]; k++) {
        if (k_modes[k].v) setenv("DM_VK_NATIVE", k_modes[k].v, 1); else unsetenv("DM_VK_NATIVE");
        CHECK(child(boot_only, out, sizeof out) == 0);
        CHECK(strstr(out, k_modes[k].mode) != NULL);
        CHECK(count(out, "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91") == k_modes[k].red);
        if (k_modes[k].v && !strcmp(k_modes[k].v, "1")) CHECK(strstr(out, "not reachable yet") != NULL);
        if (!k_modes[k].v || !*k_modes[k].v || !strcmp(k_modes[k].v, "0")) CHECK(!strstr(out, "[vkn]"));   // mode 0: not a single line
    }
    // mode 0: after_load silent
    CHECK(child(off_run, out, sizeof out) == 0); CHECK(strstr(out, "MODE 0") && !strstr(out, "[vkn]"));
    // mode 2: one line per used entry, the first resolution only; the unimplemented one red; nvnPrivate0 0 at boot
    CHECK(child(alongside_run, out, sizeof out) == 0);
    CHECK(count(out, "[vkn] NVN entry ") == 180);
    CHECK(strstr(out, "NVN entry 1/180 ") && strstr(out, "NVN entry 180/180 ") && !strstr(out, "NVN entry 181/"));
    CHECK(count(out, "UNIMPLEMENTED in the HLE") == 1);
    CHECK(strstr(out, "nvnCommandBufferDrawElements: game slot main+0x76afe60, HLE #") && strstr(out, "5 call sites (proc-table 0, wrapper hook 5, resource hook 0, not needed 0)"));
    CHECK(strstr(out, "old path (HLE; native registered, mode 2)") != NULL);
    CHECK(strstr(out, "not one of the 180 entries") != NULL);
    CHECK(strstr(out, "nvnPrivate0: GOT main+0x65cc050 -> main+0x4000") != NULL);
    CHECK(strstr(out, "nvnPrivate0 = 0 at boot") != NULL);
    CHECK(strstr(out, "host stack self-test") != NULL);
    CHECK(strstr(out, "entry table not sorted") == NULL);
    // nvnPrivate0 set: loud; unresolved: red (the wrappers would fault); another symbol at the slot: skipped
    CHECK(child(np0_set_run, out, sizeof out) == 0); CHECK(strstr(out, "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91[vkn] nvnPrivate0 = 0x1 (boot)") != NULL);
    CHECK(child(np0_null_run, out, sizeof out) == 0); CHECK(strstr(out, "the import is unresolved") != NULL);
    CHECK(child(np0_other_run, out, sizeof out) == 0); CHECK(strstr(out, "another build, check skipped") != NULL && !strstr(out, "nvnPrivate0 = 0x1"));
    if (g_fails) { printf("etr_vkn_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_test: %d checks passed\n", g_checks);
    return 0;
}
