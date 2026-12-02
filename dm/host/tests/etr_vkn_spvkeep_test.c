// [ETERNAL route B 1.3 27.11] Host test of "SPIR-V is not kept after the build" (DM_VK_NATIVE_SPV_KEEP, dm/gfx/vkn/vkn_smod.c + the
// program side in hle_etr_vkn_draw.c: gadopt / gregen) on the whole route-B draw stack of etr_vkn_draw_test.c (included below) with the
// mock checking that every graphics pipeline's stage modules are live mock modules (mk_smod_check). Every case is a child process:
//   k1        =1 (as before): the two frames of the draw test; no tokens; the pipelines (content: modules by code, states, passes) = REF;
//   k0        =0 with budget 0 (DM_VK_NATIVE_SPV_MB=0): after the load no program module is alive (the mock's count), the frames build
//             every pipeline from modules made again from the pack (regens > 0, hash differs 0, another shape 0): the pipelines = REF;
//   k0def     =0, the default budget: everything held (the test's modules are small), no regen: = REF;
//   k2        =2 (verify): every build makes the modules again and compares (checked > 0, differs 0): = REF;
//   scenarios the draw test's own cases at =0 / budget 0 (their checks + the validator; "в" at the default budget - it compares module
//             handles): the draw frame, "в", pc16, the merge (its merged
//             VS / FS as tokens), the culling-GS pre-pass (the dropped stage's module as a token), the parked program, the pool fit;
//   warm      a first launch at =1 lists its in-frame builds; the second at =0 / budget 0 pre-builds them on the warm-up threads (each
//             regen asked of the program worker from another thread), 0 builds in frames, the pipelines = the first launch's.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include "../hle_etr_vkn_warm.h"
#include "../../gfx/vkn/vkn_smod.h"

static void pipes_print(const char *tag) {   // the content hashes of the live graphics pipelines, sorted (as etr_vkn_warm_test.c)
    uint64_t h[256]; int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < mk_nobj && n < 256; i++) { const mk_obj *o = mk_obj_tab[i]; if (o && o->live && o->kind == MK_PIPE && !o->compute) h[n++] = o->gp.pc_hash; }
    pthread_mutex_unlock(&mk_mu);
    for (int i = 1; i < n; i++) { const uint64_t t = h[i]; int j = i - 1; while (j >= 0 && h[j] > t) { h[j + 1] = h[j]; j--; } h[j + 1] = t; }
    fprintf(stderr, "PIPES %s %d:", tag, n);
    for (int i = 0; i < n; i++) fprintf(stderr, " %016llx", (unsigned long long)h[i]);
    fprintf(stderr, "\n");
}
static const char *pipes_of(const char *out, const char *tag) {
    static char b[4][4096]; static int k; char t[64]; snprintf(t, sizeof t, "PIPES %s ", tag); const char *p = strstr(out, t);
    k = (k + 1) & 3;
    if (!p) return "?";
    p += strlen(t); const char *e = strchr(p, '\n'); size_t n = e ? (size_t)(e - p) : strlen(p); if (n >= sizeof b[k]) n = sizeof b[k] - 1; memcpy(b[k], p, n); b[k][n] = 0; return b[k];
}
static vkn_smod_stats SM(void) { vkn_smod_stats s; vkn_smod_stats_get(&s); return s; }
static void keep_env(const char *keep, const char *mb) {
    setenv("DM_VK_NATIVE_SPV_KEEP", keep, 1);
    if (mb) setenv("DM_VK_NATIVE_SPV_MB", mb, 1); else unsetenv("DM_VK_NATIVE_SPV_MB");
    mk_smod_check = 1;
}
static void smod_print(const char *tag) {
    const vkn_smod_stats s = SM();
    fprintf(stderr, "SMOD %s keep %d tokens %llu held %llu dropped %llu regens %llu fail %llu refills %llu differs %llu checked %llu odd %llu live %llu (mock %llu)\n", tag, s.keep,
            (unsigned long long)s.tokens, (unsigned long long)s.held, (unsigned long long)s.dropped, (unsigned long long)s.regens, (unsigned long long)s.regen_fail,
            (unsigned long long)s.refills, (unsigned long long)s.mismatch, (unsigned long long)s.verified, (unsigned long long)etr_vkn_draw_stat("rg_odd"),
            (unsigned long long)s.live, (unsigned long long)mk_live(MK_SMOD));
}
static void frames_of(const char *tag) {
    setenv("DM_VK_NATIVE_WARM", "0", 1);
    setup(NULL);
    fprintf(stderr, "LOADED %s mock modules %llu\n", tag, (unsigned long long)mk_live(MK_SMOD));
    smod_print("loaded");
    g_since = mk_seq; frame_draws(0); g_since = mk_seq; frame_draws(1);
    etr_vkn_create_census();
    pipes_print(tag); smod_print(tag);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_k1(void) {
    keep_env("1", NULL); frames_of("k1");
    CHECK_EQ(SM().keep, 1); CHECK_EQ(SM().tokens, 0); CHECK_EQ(SM().regens, 0);
}
static void run_k0(void) {
    keep_env("0", "0");
    setenv("DM_VK_NATIVE_WARM", "0", 1);
    setup(NULL);
    const vkn_smod_stats a = SM();
    CHECK_EQ(a.keep, 0); CHECK(a.tokens >= 4); CHECK_EQ(a.held, 0); CHECK_EQ(a.held_bytes, 0); CHECK(a.dropped >= a.tokens);
    fprintf(stderr, "LOADED k0 mock modules %llu\n", (unsigned long long)mk_live(MK_SMOD));
    g_since = mk_seq; frame_draws(0); g_since = mk_seq; frame_draws(1);
    etr_vkn_create_census();
    const vkn_smod_stats s = SM();
    CHECK(s.regens >= 3); CHECK_EQ(s.regen_fail, 0); CHECK_EQ(s.mismatch, 0); CHECK_EQ(etr_vkn_draw_stat("rg_odd"), 0); CHECK_EQ(etr_vkn_draw_stat("rg_fail"), 0);
    CHECK_EQ(s.held, 0);   // (budget 0: the builds let them go again)
    CHECK_EQ(etr_vkn_draw_stat("drop_pipe"), 0);
    pipes_print("k0"); smod_print("k0");
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_k0def(void) {
    keep_env("0", NULL); frames_of("k0def");
    const vkn_smod_stats s = SM();
    CHECK(s.tokens >= 4); CHECK_EQ(s.held, s.tokens); CHECK_EQ(s.regens, 0); CHECK_EQ(s.dropped, 0); CHECK_EQ(s.budget, 32ull << 20);
}
static void run_k2(void) {
    keep_env("2", NULL); frames_of("k2");
    const vkn_smod_stats s = SM();
    CHECK(s.verified >= 3); CHECK_EQ(s.mismatch, 0); CHECK_EQ(s.regen_fail, 0); CHECK_EQ(s.held, s.tokens);
}
// the draw test's own cases at =0 / budget 0
static int g_odd_ok;   // the merge case switches DM_VK_NATIVE_MERGE between its frames: a regen at MERGE=0 has no merged modules ("another shape")
static void k0_after(void) {
    const vkn_smod_stats s = SM();
    CHECK(s.tokens >= 1); CHECK_EQ(s.regen_fail, 0); CHECK_EQ(s.mismatch, 0); if (!g_odd_ok) CHECK_EQ(etr_vkn_draw_stat("rg_odd"), 0);
    smod_print("case");
}
static void k0_draw(void)    { keep_env("0", "0"); run_draw(); k0_after(); CHECK(SM().regens >= 3); }
static void k0_v(void)       { keep_env("0", NULL); run_v(); k0_after(); }   // (its check wants the variant's VS module = the plain pipeline's: held)
static void k0_pc16(void)    { keep_env("0", "0"); run_pc16(); k0_after(); }
// (the merge case: no warm-up - its threads would build while the test switches the merge mode, a race only the test has)
static void k0_merge(void)   { keep_env("0", "0"); g_odd_ok = 1; setenv("DM_VK_NATIVE_WARM", "0", 1); run_merge(); k0_after(); }
static void k2_merge(void)   { keep_env("2", NULL); g_odd_ok = 1; setenv("DM_VK_NATIVE_WARM", "0", 1); run_merge(); k0_after(); CHECK(SM().verified >= 1); }
static void k0_gsdrop(void)  { keep_env("0", "0"); run_gsdrop(); k0_after(); }
static void k0_gskeep(void)  { keep_env("0", "0"); run_gskeep(); k0_after(); }
static void k0_park(void)    { keep_env("0", "0"); run_park(); k0_after(); }
static void k0_fit(void)     { keep_env("0", "0"); run_fit(); k0_after(); }
// the warm-up across two launches
static char g_wdir[256];
static void run_wfirst(void) {
    keep_env("1", NULL); unsetenv("DM_VK_NATIVE_WARM");
    setup(NULL); etr_vkn_warm_drain();
    g_since = mk_seq; frame_draws(0); g_since = mk_seq; frame_draws(1);
    etr_vkn_warm_drain(); etr_vkn_warm_save();
    etr_vkn_warm_stats w; etr_vkn_warm_stats_get(&w); CHECK(w.frame_builds >= 3);
    pipes_print("wfirst");
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_wsecond(void) {
    keep_env("0", "0"); unsetenv("DM_VK_NATIVE_WARM");
    setup(NULL); etr_vkn_warm_drain();
    etr_vkn_warm_stats w; etr_vkn_warm_stats_get(&w);
    CHECK(w.loaded >= 3); CHECK_EQ(w.warm_builds, w.loaded); CHECK_EQ(w.warm_fail, 0);
    CHECK(SM().regens >= 3); CHECK_EQ(SM().held, 0);   // every pre-build made its modules again (budget 0), on the warm-up threads
    g_since = mk_seq; frame_draws(0); g_since = mk_seq; frame_draws(1);
    etr_vkn_warm_drain(); etr_vkn_warm_census(); etr_vkn_warm_stats_get(&w);
    CHECK_EQ(w.frame_builds, 0);
    CHECK_EQ(SM().mismatch, 0); CHECK_EQ(SM().regen_fail, 0);
    pipes_print("wsecond"); smod_print("wsecond");
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static unsigned long long num_after(const char *out, const char *key) { const char *p = strstr(out, key); return p ? strtoull(p + strlen(key), NULL, 10) : ~0ull; }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 21]; char ref[4096];
    CHECK(run(run_k1, "run_k1", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("[vkn] spir-v (1.3): DM_VK_NATIVE_SPV_KEEP=1");
    snprintf(ref, sizeof ref, "%s", pipes_of(out, "k1"));
    const unsigned long long m1 = num_after(out, "LOADED k1 mock modules ");
    CHECK(strcmp(ref, "?") && strncmp(ref, "0:", 2));
    CHECK(run(run_k0, "run_k0", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("[vkn] spir-v (1.3): DM_VK_NATIVE_SPV_KEEP=0, budget 0 MB");
    HAS("key only (SPV_KEEP=0) ");
    {   // [5.5f.10 / review 11] the key registration took every key from its header alone (no bundle read for it)
        const unsigned long long ko = num_after(out, "key only (SPV_KEEP=0) "), hd = num_after(out, "[5.5f.10] headers only ");
        CHECK(ko >= 3 && hd == ko); if (hd != ko) printf("  key only %llu, headers only %llu\n", ko, hd); }
    const unsigned long long m0 = num_after(out, "LOADED k0 mock modules ");
    CHECK(m0 < m1);   // the programs' modules are not alive after the load
    CHECK(!strcmp(ref, pipes_of(out, "k0")));
    if (strcmp(ref, pipes_of(out, "k0"))) printf("  k1: %s\n  k0: %s\n", ref, pipes_of(out, "k0"));
    CHECK(run(run_k0def, "run_k0def", out, sizeof out) == 0); HAS("VAL 0 MK 0"); CHECK(!strcmp(ref, pipes_of(out, "k0def")));
    CHECK(run(run_k2, "run_k2", out, sizeof out) == 0); HAS("VAL 0 MK 0"); CHECK(!strcmp(ref, pipes_of(out, "k2")));
    if (strcmp(ref, pipes_of(out, "k2"))) printf("  k1: %s\n  k2: %s\n", ref, pipes_of(out, "k2"));
    // the draw test's cases at =0 / budget 0
    CHECK(run(k0_draw, "k0_draw", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("[vkn] draw programs: set 5");
    HAS(RED "[vkn] draw: a draw was dropped (program failed)"); HAS("programs with a 3D pool array on the texture heap 1 (DM_VK_NATIVE_POOL3D=1)");
    CHECK(run(k0_v, "k0_v", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("\"в\" writer: variant draws 3, own fragment stage (unknown) 2, variant failed 0");
    CHECK(run(k0_pc16, "k0_pc16", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("draws by push constant 5 (pushes 5, 160 B)");
    CHECK(run(k0_merge, "k0_merge", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("programs since start: merged 1");
    CHECK(run(k2_merge, "k2_merge", out, sizeof out) == 0); HAS("VAL 0 MK 0");
    CHECK(run(k0_gsdrop, "k0_gsdrop", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("programs with a geometry stage: dropped 2, kept 0");
    CHECK(run(k0_gskeep, "k0_gskeep", out, sizeof out) == 0); HAS("VAL 0 MK 0");
    CHECK(run(k0_park, "k0_park", out, sizeof out) == 0); HAS("VAL 0 MK 0");
    CHECK(run(k0_fit, "k0_fit", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("pool arrays fitted to the heap 1 in 1 programs (DM_VK_NATIVE_POOLFIT=1)");
    // the warm-up: two launches in one directory
    snprintf(g_wdir, sizeof g_wdir, "/tmp/etr_vkn_spvkeep_test_%d", (int)getpid()); mkdir(g_wdir, 0755);
    setenv("DM_VK_NATIVE_WARM_DIR", g_wdir, 1);
    char wf[4096];
    CHECK(run(run_wfirst, "run_wfirst", out, sizeof out) == 0); HAS("VAL 0 MK 0"); snprintf(wf, sizeof wf, "%s", pipes_of(out, "wfirst"));
    CHECK(run(run_wsecond, "run_wsecond", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("in frames: pipeline builds 0 (+0)");
    CHECK(!strcmp(wf, pipes_of(out, "wsecond")));
    if (strcmp(wf, pipes_of(out, "wsecond"))) printf("  wfirst:  %s\n  wsecond: %s\n", wf, pipes_of(out, "wsecond"));
    { char c[600]; snprintf(c, sizeof c, "rm -rf %s", g_wdir); if (system(c)) {} }
    printf("pipelines %s; mock modules after the load: =1 %llu, =0 (budget 0) %llu\n", ref, m1, m0);
    if (g_fails) { printf("etr_vkn_spvkeep_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_spvkeep_test: %d checks passed\n", g_checks);
    return 0;
}
