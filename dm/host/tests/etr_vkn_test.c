// [ETERNAL route B] Host test of the route-B skeleton in dm/host (hle_etr_vkn.c, package 1.2), x86 Linux (WSL gcc), without the game:
//   mode     DM_VK_NATIVE unset / 0 / 2 / 1 / junk through etr_vkn_boot (one process per value: the boot reads it once);
//   mode 0   etr_vkn_after_load does nothing (no line, no thread);
//   entries  every one of the 180 used names resolved through etr_vkn_nvn_resolved: one line each, the first time only; an unused name
//            only counted; a native function registered for a used name stays out of the slot in mode 2; an unknown name refused;
//   np0      a fake main module (sparse mapping) with the GLOB_DAT of nvnPrivate0 at main+0x65cc050: 0 -> quiet line; set -> red line;
//            a relocation of another symbol there -> "another build", check skipped.
//   cmd      package 1.4 (hle_etr_vkn_cmd.c) through its C halves (etr_vkn_cmd_count / _enter / _leave; the aarch64 entries are not run
//            here): the 58 command-buffer entries routed in front of their slots, the rest untouched; 26 Initialize before the context
//            globals exist, a frame of 13 begins / ends / submits in array order; contexts found from the globals; compute function ->
//            context; draws through a wrapper (blr site and tail site) and not; a site outside the table and a call from outside main logged
//            red once; mode 0 routes nothing; DM_VK_NATIVE_MTCHECK=1: a forced second writer in OPAQUE is a red line with both threads.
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
#include <pthread.h>
#include <stdatomic.h>
#include "../hle.h"
#include "../hle_etr_vkn.h"

// the HLE NVN slot table (gfx/nvn/hle_nvn.c in the game; here: index = position in k_used)
struct { _Atomic uint64_t cnt; void *fn; } nvn_slot[600];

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
    if (!pid) { g_fails = 0; dup2(p[1], 2); close(p[0]); fn(); fflush(stderr); _exit(g_fails); }
    close(p[1]); size_t got = 0; ssize_t k;
    while (got + 1 < n && (k = read(p[0], buf + got, n - 1 - got)) > 0) got += (size_t)k;
    buf[got] = 0; close(p[0]);
    int st = 0; waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 99;
}
static int count(const char *s, const char *what) { int c = 0; for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) c++; return c; }

// ---- a fake main: RELA with one GLOB_DAT at 0x65cc050, symtab / strtab, the word it points to ----
enum { IMG = 0x7900000, NP0_GOT = 0x65cc050, RELA_OFF = 0x1000, SYM_OFF = 0x2000, STR_OFF = 0x3000, WORD_OFF = 0x4000 };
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
// ---- package 1.4 ----
static const char *const k_cmd[] = {
#define ETR_VKN_CMD_ENTRY(n) #n,
#include "../hle_etr_vkn_sites.h"
#undef ETR_VKN_CMD_ENTRY
};
static const struct { uint32_t ra, k, fn, fl; } k_sites[] = {
#define ETR_VKN_SITE(ra, k, fn, fl) {ra, k, fn, fl},
#include "../hle_etr_vkn_sites.h"
#undef ETR_VKN_SITE
};
static int used_idx(const char *n) { for (unsigned i = 0; i < sizeof k_used / sizeof *k_used; i++) if (!strcmp(k_used[i], n)) return (int)i; return -1; }
static int cmd_idx(const char *n) { for (unsigned i = 0; i < sizeof k_cmd / sizeof *k_cmd; i++) if (!strcmp(k_cmd[i], n)) return (int)i; return -1; }
static uint64_t site(const char *entry, uint32_t fn, int fl) {   // a return address (absolute) of entry from function fn (0 = any)
    const int k = cmd_idx(entry);
    for (unsigned j = 0; j < sizeof k_sites / sizeof *k_sites; j++)
        if ((int)k_sites[j].k == k && (!fn || k_sites[j].fn == fn) && (int)k_sites[j].fl == fl) return (uint64_t)(uintptr_t)g_mod[0].base + k_sites[j].ra;
    fprintf(stderr, "TEST: no site of %s in %#x\n", entry, fn); return 0;
}
static int old_impl(void) { return 7; }
static uint64_t slot_of(const char *n) { return (uint64_t)(uintptr_t)&nvn_slot[used_idx(n)]; }
static void *call(const char *n, uint64_t a0, uint64_t a1, uint64_t ra) { return etr_vkn_cmd_count(slot_of(n), a0, a1, 0, ra); }
static uint8_t *g_ctxo[13];
static uint64_t cb_of(int c, int s) { return (uint64_t)(uintptr_t)g_ctxo[c] + (s ? 0x868 : 0x738); }
static void resolve_all(void) {
    const unsigned n = sizeof k_used / sizeof k_used[0];
    for (unsigned i = 0; i < n; i++) { nvn_slot[i].fn = (void *)old_impl; g_impl[i] = (void *)fake_fn_a; etr_vkn_nvn_resolved(i, k_used[i], &g_impl[i], 1); }
}
static void cmd_setup(const char *check) {
    setenv("DM_VK_NATIVE", "2", 1);
    if (check) setenv("DM_VK_NATIVE_MTCHECK", check, 1); else unsetenv("DM_VK_NATIVE_MTCHECK");
    fake_main("nvnPrivate0", 0, 0); etr_vkn_boot(); etr_vkn_after_load();
    resolve_all();
    for (int c = 0; c < 13; c++) g_ctxo[c] = calloc(1, 0x998);
}
static void cmd_run(void) {
    cmd_setup(NULL);
    const unsigned n = sizeof k_used / sizeof k_used[0]; unsigned routed = 0, kept = 0;
    for (unsigned i = 0; i < n; i++) { if (cmd_idx(k_used[i]) >= 0) routed += nvn_slot[i].fn != (void *)old_impl; else kept += nvn_slot[i].fn == (void *)old_impl; }
    fprintf(stderr, "ROUTED %u KEPT %u\n", routed, kept);
    const uint64_t init = site("nvnCommandBufferInitialize", 0, 0);
    for (int c = 0; c < 13; c++) for (int s = 0; s < 2; s++) CHECK(call("nvnCommandBufferInitialize", cb_of(c, s), 0, init) == (void *)old_impl);
    for (int c = 0; c < 13; c++) *(uint64_t *)(g_mod[0].base + 0x788ab20 + 8 * c) = (uint64_t)(uintptr_t)g_ctxo[c];   // the constructor loop stored them
    const uint64_t beg = site("nvnCommandBufferBeginRecording", 0x3289658, 0), end = site("nvnCommandBufferEndRecording", 0x328cd04, 0),
                   sub = site("nvnQueueSubmitCommands", 0x328cd04, 0);
    for (int c = 0; c < 13; c++) call("nvnCommandBufferBeginRecording", cb_of(c, 0), 0, beg);
    // two dispatches of the light / fog function on LIGHTATLAS_FOG_DEFERRED, one of the particle function on GPU_PARTICLE_SIMULATE
    call("nvnCommandBufferDispatchCompute", cb_of(9, 0), 1, site("nvnCommandBufferDispatchCompute", 0x335a970, 0));
    call("nvnCommandBufferDispatchCompute", cb_of(9, 0), 1, site("nvnCommandBufferDispatchCompute", 0x335a970, 0));
    call("nvnCommandBufferDispatchComputeIndirect", cb_of(8, 0), 1, site("nvnCommandBufferDispatchComputeIndirect", 0x3380350, 0));
    // [vkn-poolfix] f19: tail calls of pass functions the job runner 0x2d1ad28 runs (x30 = main+0x2d1ad7c): known sites now, flag 3
    CHECK(site("nvnCommandBufferDispatchCompute", 0x3266bc0, 3) == (uint64_t)(uintptr_t)g_mod[0].base + 0x2d1ad7c);
    CHECK(site("nvnCommandBufferBarrier", 0, 3) == (uint64_t)(uintptr_t)g_mod[0].base + 0x2d1ad7c);
    call("nvnCommandBufferDispatchCompute", cb_of(11, 0), 1, (uint64_t)(uintptr_t)g_mod[0].base + 0x2d1ad7c);
    call("nvnCommandBufferBarrier", cb_of(11, 0), 0x31, (uint64_t)(uintptr_t)g_mod[0].base + 0x2d1ad7c);
    // draws on OPAQUE: two from a wrapper's blr, one tail call of W_Draw 0x328abd4 (return address in its caller), one from an unknown site
    call("nvnCommandBufferDrawElements", cb_of(7, 0), 4, site("nvnCommandBufferDrawElements", 0x328b0d0, 0));
    call("nvnCommandBufferDrawElements", cb_of(7, 0), 4, site("nvnCommandBufferDrawElements", 0x328b0d0, 0));
    call("nvnCommandBufferDrawElements", cb_of(7, 0), 4, site("nvnCommandBufferDrawElements", 0x328abd4, 1));
    call("nvnCommandBufferDrawElements", cb_of(7, 0), 4, (uint64_t)(uintptr_t)g_mod[0].base + 0x200);
    call("nvnCommandBufferBarrier", cb_of(7, 0), 0x31, (uint64_t)(uintptr_t)g_mod[0].base + 0x100);   // not a site: red, once
    call("nvnCommandBufferBarrier", cb_of(7, 0), 0x31, (uint64_t)(uintptr_t)g_mod[0].base + 0x100);
    call("nvnCommandBufferBarrier", cb_of(7, 0), 0x31, (uint64_t)(uintptr_t)&old_impl);              // from outside main
    call("nvnCommandBufferBindProgram", 0x1234, 0, site("nvnCommandBufferBindProgram", 0, 0));        // a buffer that is no context's
    uint64_t h = 0;
    for (int c = 0; c < 13; c++) {
        call("nvnCommandBufferEndRecording", cb_of(c, 0), 0, end);
        CHECK(etr_vkn_cmd_count(slot_of("nvnQueueSubmitCommands"), 0x9999, 1, (uint64_t)(uintptr_t)&h, sub) == (void *)old_impl);
    }
    etr_vkn_cmd_census();
    fprintf(stderr, "SECOND\n");
    etr_vkn_cmd_census();   // nothing new: the red site lines do not repeat
}
static _Atomic uint64_t g_box_tok; static _Atomic int g_box_go;
static void *coll_a(void *p) {
    (void)p;
    etr_vkn_cmd_go g = etr_vkn_cmd_enter(slot_of("nvnCommandBufferDrawElements"), cb_of(7, 1), 4, 0, site("nvnCommandBufferDrawElements", 0x328b0d0, 0));
    atomic_store(&g_box_tok, g.tok + 1);
    while (!atomic_load(&g_box_go)) usleep(100);
    etr_vkn_cmd_leave(g.tok);
    return NULL;
}
static void cmd_check_run(void) {
    cmd_setup("1");
    for (int c = 0; c < 13; c++) *(uint64_t *)(g_mod[0].base + 0x788ab20 + 8 * c) = (uint64_t)(uintptr_t)g_ctxo[c];
    const uint64_t beg = site("nvnCommandBufferBeginRecording", 0x3289658, 0);
    for (int c = 0; c < 13; c++) call("nvnCommandBufferBeginRecording", cb_of(c, 1), 0, beg);
    pthread_t a; pthread_create(&a, NULL, coll_a, NULL);
    while (!atomic_load(&g_box_tok)) usleep(100);
    CHECK(atomic_load(&g_box_tok) > 1);   // A owns the span
    etr_vkn_cmd_go g = etr_vkn_cmd_enter(slot_of("nvnCommandBufferBindProgram"), cb_of(7, 1), 0, 0, site("nvnCommandBufferBindProgram", 0, 0));
    CHECK(g.fn == (void *)old_impl); CHECK(g.tok == 0);
    etr_vkn_cmd_leave(g.tok);
    atomic_store(&g_box_go, 1); pthread_join(a, NULL);
    g = etr_vkn_cmd_enter(slot_of("nvnCommandBufferBindProgram"), cb_of(7, 1), 0, 0, site("nvnCommandBufferBindProgram", 0, 0));
    CHECK(g.tok != 0); etr_vkn_cmd_leave(g.tok);
    etr_vkn_cmd_census();
}
static void cmd_off_run(void) {
    unsetenv("DM_VK_NATIVE"); fake_main("nvnPrivate0", 0, 0); etr_vkn_boot(); etr_vkn_after_load();
    nvn_slot[3].fn = (void *)old_impl;
    CHECK(etr_vkn_cmd_route(3, "nvnCommandBufferDrawElements") == 0); CHECK(nvn_slot[3].fn == (void *)old_impl);
    fprintf(stderr, "OFF\n");
}
static void np0_set_run(void) { setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnPrivate0", 1, 0); etr_vkn_boot(); etr_vkn_after_load(); }
static void np0_null_run(void) { setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnPrivate0", 0, 1); etr_vkn_boot(); etr_vkn_after_load(); }
static void np0_other_run(void) { setenv("DM_VK_NATIVE", "2", 1); fake_main("nvnSomethingElse", 1, 0); etr_vkn_boot(); etr_vkn_after_load(); }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 20];
    struct { const char *v; const char *mode; int red; } k_modes[] = {{NULL, "MODE 0 0", 0}, {"0", "MODE 0 0", 0}, {"", "MODE 0 0", 0}, {"2", "MODE 2 2", 0},
                                                                        {"1", "MODE 1 1", 0}, {"3", "MODE 0 0", 1}, {"yes", "MODE 0 0", 1}};
    for (unsigned k = 0; k < sizeof k_modes / sizeof k_modes[0]; k++) {
        if (k_modes[k].v) setenv("DM_VK_NATIVE", k_modes[k].v, 1); else unsetenv("DM_VK_NATIVE");
        CHECK(child(boot_only, out, sizeof out) == 0);
        CHECK(strstr(out, k_modes[k].mode) != NULL);
        CHECK(count(out, "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91") == k_modes[k].red);
        if (k_modes[k].v && !strcmp(k_modes[k].v, "1")) CHECK(strstr(out, "and draws them (package 2.3)") != NULL);   // [2.1 25.11] reachable; [2.3 26.11] drawn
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
    // package 1.4
#define RED_ "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
    CHECK(child(cmd_run, out, sizeof out) == 0);
    if (getenv("ETR_DUMP")) fputs(out, stdout);   // ETR_DUMP=1: the lines of the package-1.4 run
    CHECK(strstr(out, "ROUTED 58 KEPT 122") != NULL);
    CHECK(strstr(out, "[vkn] cmd: recording from the 13 contexts, idle (package 1.4): 58 command-buffer entries") != NULL);
    CHECK(strstr(out, "owner check off") != NULL);
    CHECK(strstr(out, "[vkn] cmd: 13 contexts found (globals main+0x788ab20..0x788ab80): MAIN 0x") != NULL);
    CHECK(strstr(out, "Initialize saw 26 buffers, 26 of the first 26 are context buffers; entries routed 58 of 58") != NULL);
    CHECK(strstr(out, RED_ "[vkn] cmd: 13 contexts found") == NULL);
    CHECK(strstr(out, "mt/10s: frames 1 (") != NULL);
    CHECK(strstr(out, "begins 13, ends 13, submits 13; submits out of array order 0, begin while recording 0, end without begin 0, same ring slot twice 0, "
                      "recording calls outside begin..end 0") != NULL);
    CHECK(strstr(out, ", 27 not on a context;") != NULL);
    CHECK(strstr(out, "[vkn] cmd draws/10s: 3 through the engine's draw wrappers (main+0x328abd4 1, main+0x328b0d0 2, main+0x328b4c0 0, main+0x328b898 0, "
                      "main+0x328bb84 0), 1 not through one (75.00 % through the wrappers)") != NULL);
    CHECK(strstr(out, "compute/10s (function -> context dispatches): main+0x3266bc0 -> POST_PROCESS_GUI 1; main+0x335a970 -> LIGHTATLAS_FOG_DEFERRED 2; "
                      "main+0x3380350 -> GPU_PARTICLE_SIMULATE 1") != NULL);
    CHECK(strstr(out, "from main+0x2d1ad7c") == NULL);   // [vkn-poolfix] the job runner's return address is a site
    CHECK(count(out, "nvnCommandBufferBarrier called from main+0x100: not a site of the verdict table") == 1);
    CHECK(count(out, "nvnCommandBufferDrawElements called from main+0x200: not a site") == 1);
    CHECK(count(out, "command-buffer calls from outside main so far (the first: nvnCommandBufferBarrier") == 1);
    CHECK(strstr(out, "mt ctx OPAQUE/10s: 10 calls, tid ") != NULL);
    CHECK(strstr(out, "TWO WRITERS") == NULL);
    { const char *sec = strstr(out, "SECOND"); CHECK(sec && !strstr(sec, "not a site") && !strstr(sec, "outside main")); }
    CHECK(child(cmd_check_run, out, sizeof out) == 0);
    CHECK(strstr(out, "owner check ON") != NULL);
    CHECK(count(out, RED_ "[vkn] cmd: TWO WRITERS in context OPAQUE at once: tid ") == 1);
    CHECK(strstr(out, " inside DrawElements (from main+0x328b") != NULL && strstr(out, " entered BindProgram (from main+0x") != NULL);
    CHECK(strstr(out, "two writers at once 1 (since start 1)") != NULL);
    CHECK(child(cmd_off_run, out, sizeof out) == 0); CHECK(strstr(out, "OFF") && !strstr(out, "[vkn]"));
    if (g_fails) { printf("etr_vkn_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_test: %d checks passed\n", g_checks);
    return 0;
}
