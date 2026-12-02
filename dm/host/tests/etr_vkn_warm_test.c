// [ETERNAL route B 3.3] Host test of the warm-up (dm/host/hle_etr_vkn_warm.c): the host model of a FIRST and a SECOND launch on the
// whole route-B draw stack of etr_vkn_draw_test.c (included below: its fake main image, bundles, frames, the mock Vulkan with its
// journal + validator and now its pipeline cache model). Every launch is a child process (fork), the files live in one directory
// (DM_VK_NATIVE_WARM_DIR) the parent made:
//   first     an empty directory: every pipeline built by a draw (in a frame), all listed, the list + cache files written;
//   second    the same frames: the warm-up built every pipeline at load from the list, the driver cache loaded from its file (every one
//             of those builds a cache hit), 0 builds in frames, the validator clean (pipeline / pass compatibility of the warm passes),
//             the set of pipelines (content: modules by code, states, pass formats) equal to the first launch's;
//   v1 / v2   the same with scheme "в" (the writer variant pipeline: the writer's fragment module + the program's writer layout);
//   off       DM_VK_NATIVE_WARM=0: the 3.2 behaviour (builds in frames, no cache data, no files touched);
//   mode2     DM_VK_NATIVE_WARM=2: cache + list, no pre-builds (builds in frames, all of them driver cache hits);
//   driver    another pipelineCacheUUID (a driver update): the cache file is not loaded, the list still pre-builds (cache misses);
//   seed      no list / cache, the seed file (the list made portable by the test the way dm/android/tools/etr_vkn_seed.py does): seed
//             records pre-built, 0 in frames, nothing of the seed written into the device's list; seed2 (=2): nothing built at load,
//             every in-frame build "the seed had it";
//   torn      the list with a torn tail + a damaged record: the good ones kept, the bad counted, the file rewritten.
//   [5.15 30.11] r1 first / second: DM_VK_NATIVE_REC1=1 with the merged program M (the draw test's pre-pass frame of the merge): the first
//             launch builds M's pipeline and its MERGED pipeline (key variant 0x40) in frames, both listed; the second builds both at load
//             (the merged one from M's merged modules, etr_vkn_draw_merged_src) - 0 builds in frames, every draw through its record.
//             [Р11 3.12] pinned to DM_VK_NATIVE_PRE2_MIN=0 (the record path); r1min first / second: the default PRE2_MIN=1 (5.4в) holds
//             the same draws as series - the same two pipelines listed, pre-built at load, 0 in frames.
// Build + run: dm/host/tests/etr_vkn_test.sh.
#define main etr_vkn_draw_test_main
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "etr_vkn_draw_test.c"
#pragma GCC diagnostic pop
#undef main
#include "../hle_etr_vkn_warm.h"
#include "../../gfx/vkn/vkn_pso.h"
#include <stdatomic.h>   // [Р12]

static char g_wdir[256];
static void pipes_print(const char *tag) {   // the content hashes of the live graphics pipelines, sorted
    uint64_t h[256]; int n = 0;
    pthread_mutex_lock(&mk_mu);
    for (uint32_t i = 0; i < mk_nobj && n < 256; i++) { const mk_obj *o = mk_obj_tab[i]; if (o && o->live && o->kind == MK_PIPE && !o->compute) h[n++] = o->gp.pc_hash; }
    pthread_mutex_unlock(&mk_mu);
    for (int i = 1; i < n; i++) { const uint64_t t = h[i]; int j = i - 1; while (j >= 0 && h[j] > t) { h[j + 1] = h[j]; j--; } h[j + 1] = t; }
    fprintf(stderr, "PIPES %s %d:", tag, n);
    for (int i = 0; i < n; i++) fprintf(stderr, " %016llx", (unsigned long long)h[i]);
    fprintf(stderr, "\n");
}
static long fsize(const char *name) { char p[400]; snprintf(p, sizeof p, "%s/%s", g_wdir, name); struct stat st; return stat(p, &st) ? -1 : (long)st.st_size; }
static etr_vkn_warm_stats W(void) { etr_vkn_warm_stats s; etr_vkn_warm_stats_get(&s); return s; }
static void frames(void) { g_since = mk_seq; frame_draws(0); g_since = mk_seq; frame_draws(1); }
static void end_launch(const char *tag) {
    etr_vkn_warm_drain(); etr_vkn_warm_save(); etr_vkn_warm_census();
    pipes_print(tag);
    CHECK_EQ(mk_val_errors, 0); CHECK_EQ(mk_errors, 0);
    fprintf(stderr, "VAL %d MK %d\n", mk_val_errors, mk_errors);
}
static void run_first(void) {
    setup(NULL); etr_vkn_warm_drain();
    CHECK_EQ(W().warm_builds, 0); CHECK_EQ(W().cache_state, 2);
    frames();
    etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK(s.frame_builds >= 3); CHECK_EQ(s.frame_fail, 0); CHECK_EQ(s.warm_builds, 0);
    CHECK_EQ(s.appended, (uint32_t)s.frame_builds); CHECK_EQ(s.listed, (uint32_t)s.frame_builds);
    for (int i = 0; i < ETR_WARM_NL_N; i++) CHECK_EQ(s.not_listable[i], 0);
    CHECK_EQ(mk_pc_hits, 0); CHECK_EQ((uint64_t)mk_pc_misses, s.frame_builds);
    CHECK(s.inflight_peak >= 1);
    end_launch("first");
    CHECK_EQ(fsize("etr-vkn-pipeline-list.bin"), 48 + 384 * (long)s.frame_builds);
    CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), 32 + 8 * (long)(mk_pc_misses));
    fprintf(stderr, "FIRST_BUILDS %llu\n", (unsigned long long)s.frame_builds);
}
static void run_second(void) {
    setup(NULL); etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    const uint64_t n = s.loaded;
    CHECK(n >= 3); CHECK_EQ(s.bad, 0); CHECK_EQ(s.cache_state, 1);
    CHECK_EQ(s.warm_builds, n); CHECK_EQ(s.warm_fail, 0); CHECK_EQ(s.replayed, (uint32_t)n); CHECK_EQ(s.frame_builds, 0);
    CHECK_EQ((uint64_t)mk_pc_hits, n); CHECK_EQ(mk_pc_misses, 0); CHECK_EQ((uint64_t)mk_pc_loaded, n);   // the driver cache: every pre-build a hit
    frames();
    etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.frame_builds, 0);   // the goal: nothing built inside a frame
    CHECK_EQ(s.appended, 0); CHECK_EQ(s.warm_builds, n);
    { vkn_pso_stats ps; vkn_pso_stats_get(&ps); CHECK_EQ(ps.builds, n); }
    CHECK_EQ(count_ops(g_cb7, MK_E_DRAW_IDX), 6);   // (the second frame's buffer: drawn as in the first launch)
    end_launch("second");
}
static void loading_frame(int slot) {   // every context recorded empty and submitted
    for (int c = 0; c < CTX_N; c++) { swait(&g_slot_sync[c][slot], UINT64_MAX); begin(cbuf(c, slot)); }
    for (int c = 0; c < CTX_N; c++) { submit(end(cbuf(c, slot))); qfence(&g_slot_sync[c][slot]); }
    qfence(&g_frame_sync[slot]); flush(); swait(&g_frame_sync[slot], UINT64_MAX);
}
static void run_v1(void) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    setup(NULL); *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint8_t strip[6] = {0, 1, 0xff, 2, 3, 4}; memcpy(g_mem + 0x3200, strip, 6);
    g_since = mk_seq; frame_v(0); g_since = mk_seq; frame_v(1);
    CHECK(etr_vkn_draw_stat("w_var") >= 1);
    etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK(s.frame_builds >= 4); CHECK_EQ(s.appended, (uint32_t)s.frame_builds);
    end_launch("v1");
}
static void run_v2(void) {
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    setup(NULL); *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint8_t strip[6] = {0, 1, 0xff, 2, 3, 4}; memcpy(g_mem + 0x3200, strip, 6);
    etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    // the writer's module and set layout exist once scheme "в" is decided (2.6: at the first recording): until then its variants wait
    CHECK(s.loaded >= 4); CHECK_EQ(s.warm_builds + s.deferred, s.loaded); CHECK(s.deferred >= 1); CHECK_EQ(s.refused[ETR_WARM_R_WRITER], 0);
    loading_frame(0);   // (the first recording decides the scheme and makes the writer - the game's loading screens record frames)
    { struct timespec ts = {0, 600000000}; nanosleep(&ts, NULL); } etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.deferred, 0); CHECK_EQ(s.warm_builds, s.loaded); CHECK_EQ(s.frame_builds, 0);
    g_since = mk_seq; frame_v(0); g_since = mk_seq; frame_v(1);
    CHECK(etr_vkn_draw_stat("w_var") >= 1);
    etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.frame_builds, 0);   // the writer variant too
    end_launch("v2");
}
static void run_off(void) {
    setenv("DM_VK_NATIVE_WARM", "0", 1);
    const long l0 = fsize("etr-vkn-pipeline-list.bin"), c0 = fsize("etr-vkn-pipeline-cache.bin");
    setup(NULL); frames(); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK_EQ(s.frame_builds, 0);   // (off: the hook is not installed, nothing counted)
    vkn_pso_stats ps; vkn_pso_stats_get(&ps); CHECK(ps.builds >= 3);
    CHECK_EQ(mk_pc_loaded, 0); CHECK_EQ(mk_pc_hits, 0);
    CHECK(etr_vkn_warm_cache() == VK_NULL_HANDLE);
    end_launch("off");
    CHECK_EQ(fsize("etr-vkn-pipeline-list.bin"), l0); CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), c0);   // untouched
}
static void run_mode2(void) {
    setenv("DM_VK_NATIVE_WARM", "2", 1);
    setup(NULL); etr_vkn_warm_drain();
    CHECK_EQ(W().warm_builds, 0); CHECK(W().loaded >= 3);
    frames(); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK_EQ(s.frame_builds, s.loaded); CHECK_EQ((uint64_t)mk_pc_hits, s.frame_builds); CHECK_EQ(mk_pc_misses, 0);
    CHECK_EQ(s.frame_fast, s.frame_builds);   // (the mock builds in no time: "fast" = a cache hit by its time)
    CHECK_EQ(s.appended, 0);
    end_launch("mode2");
}
static void run_driver(void) {
    mk_uuid0 = 7;   // another driver: the cache file's header differs
    setup(NULL); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK_EQ(s.cache_state, 2); CHECK_EQ(mk_pc_loaded, 0); CHECK(s.loaded >= 3);
    CHECK_EQ(s.warm_builds, s.loaded); CHECK_EQ((uint64_t)mk_pc_misses, s.loaded);
    frames(); etr_vkn_warm_drain();
    CHECK_EQ(W().frame_builds, 0);
    end_launch("driver");
}
static void run_seed(void) {
    setup(NULL); etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    CHECK_EQ(s.loaded, 0); CHECK(s.seed_loaded >= 3); CHECK_EQ(s.warm_builds, s.seed_loaded); CHECK_EQ(s.cache_state, 2);
    frames(); etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.frame_builds, 0); CHECK_EQ(s.appended, 0);
    end_launch("seed");
    CHECK_EQ(fsize("etr-vkn-pipeline-list.bin"), 48);   // (the seed's records are not the device's)
}
static void run_seed2(void) {
    setenv("DM_VK_NATIVE_SEED", "2", 1);
    setup(NULL); etr_vkn_warm_drain();
    CHECK_EQ(W().warm_builds, 0); CHECK(W().seed_loaded >= 3);
    frames(); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK(s.frame_builds >= 3); CHECK_EQ(s.seed_had, s.frame_builds); CHECK_EQ(s.seed_differ, 0); CHECK_EQ(s.seed_unknown, 0);
    end_launch("seed2");
}
static void run_torn(void) {
    setup(NULL); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK_EQ(s.bad, 1); CHECK(s.loaded >= 2); CHECK_EQ(s.warm_builds, s.loaded);
    end_launch("torn");
    CHECK_EQ(fsize("etr-vkn-pipeline-list.bin"), 48 + 384 * (long)s.loaded);   // rewritten: the good records only
}

// [5.15 30.11] the merged pipelines of DM_VK_NATIVE_REC1 listed and pre-built
// [Р11 3.12] since 5.4в (DM_VK_NATIVE_PRE2_MIN=1 by default) frame_merge's draws (depth GEQUAL with a write: the pre-pass's MAX class) are held
// by the PRE2 MIN list and drawn as its series, not through the record path: rec1 "draws" 0, the r1 cases failed ("rec1 draws = 0, want 14").
// r1 = the record path itself (PRE2_MIN=0, as draw_test's run_rec1); r1min = today's default (PRE2_MIN=1): the series' merged pipeline listed
// and pre-built the same way (the same pipelines as r1's).
static void r1_launch(int min) {
    setenv("DM_VK_NATIVE_SORT", "0", 1); setenv("DM_VK_NATIVE_PC16", "1", 1); setenv("DM_VK_NATIVE_PRE2_MIN", min ? "1" : "0", 1);
    setup(NULL); bundle_pc16();
    etr_vkn_merge_test_reset(0, 256); etr_vkn_merge_test_dev(1, 32); etr_vkn_rec1_test_set(1);
    const uint8_t *p[1] = {g_ctrl[7]}; set_shaders(g_progM, 1, p); etr_vkn_draw_drain(); etr_vkn_warm_drain();
    for (uint32_t k = 0; k < PC_SZ / 4; k++) ((uint32_t *)(g_mem + PC_BUF))[k] = pat(k);
    for (int k = 0; k < 16; k++) ((uint16_t *)(g_mem + 0x3000))[k] = (uint16_t)k;
}
static void run_r1_first(void) {
    r1_launch(0);
    g_since = mk_seq; frame_merge(0, 7); g_since = mk_seq; frame_merge(1, 7);
    etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK(s.frame_builds >= 2); CHECK_EQ(s.appended, (uint32_t)s.frame_builds);   // M's own pipeline + its merged one, listed
    CHECK_EQ(etr_vkn_rec1_stat("draws"), 14); CHECK(etr_vkn_merge_stat("built") >= 1);
    end_launch("r1_first");
}
static void run_r1_second(void) {
    r1_launch(0);
    etr_vkn_warm_stats s = W();
    CHECK(s.loaded >= 2); CHECK_EQ(s.warm_builds, s.loaded); CHECK_EQ(s.warm_fail, 0); CHECK_EQ(s.refused[ETR_WARM_R_MERGED], 0);
    g_since = mk_seq; frame_merge(0, 7); g_since = mk_seq; frame_merge(1, 7);
    etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.frame_builds, 0);   // the merged pipeline too: built at load
    CHECK_EQ(etr_vkn_rec1_stat("draws"), 14); CHECK_EQ(etr_vkn_rec1_stat("old"), 0); CHECK_EQ(etr_vkn_merge_stat("built"), 0);
    end_launch("r1_second");
}
static void run_r1min_first(void) {   // [Р11]
    r1_launch(1);
    g_since = mk_seq; frame_merge(0, 7); g_since = mk_seq; frame_merge(1, 7);
    etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK(s.frame_builds >= 2); CHECK_EQ(s.appended, (uint32_t)s.frame_builds);
    CHECK_EQ(etr_vkn_pre2_stat("min:held"), 14); CHECK_EQ(etr_vkn_pre2_stat("min:lost"), 0); CHECK_EQ(etr_vkn_rec1_stat("draws"), 0);
    CHECK(etr_vkn_merge_stat("built") >= 1);
    end_launch("r1min_first");
}
static void run_r1min_second(void) {   // [Р11]
    r1_launch(1);
    etr_vkn_warm_stats s = W();
    CHECK(s.loaded >= 2); CHECK_EQ(s.warm_builds, s.loaded); CHECK_EQ(s.warm_fail, 0); CHECK_EQ(s.refused[ETR_WARM_R_MERGED], 0);
    g_since = mk_seq; frame_merge(0, 7); g_since = mk_seq; frame_merge(1, 7);
    etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.frame_builds, 0);   // the series' merged pipeline: built at load
    CHECK_EQ(etr_vkn_pre2_stat("min:held"), 14); CHECK_EQ(etr_vkn_pre2_stat("min:lost"), 0); CHECK_EQ(etr_vkn_merge_stat("built"), 0);
    end_launch("r1min_second");
}
static void wipe(void) { char c[600]; snprintf(c, sizeof c, "rm -f %s/etr-vkn-*", g_wdir); if (system(c)) {} }
static int copy_file(const char *from, const char *to, const char *magic) {   // (a seed = the list's records under the seed header, no device)
    char a[400], b[400]; snprintf(a, sizeof a, "%s/%s", g_wdir, from); snprintf(b, sizeof b, "%s/%s", g_wdir, to);
    FILE *f = fopen(a, "rb"); if (!f) return -1;
    static uint8_t buf[1 << 22]; const size_t n = fread(buf, 1, sizeof buf, f); fclose(f);
    if (n < 48) return -1;
    if (magic) { memcpy(buf, magic, 8); memset(buf + 16, 0, 32); }   // vendor / device / driver / nrec / uuid zero
    f = fopen(b, "wb"); if (!f) return -1;
    fwrite(buf, 1, n, f); fclose(f); return 0;
}
static const char *pipes_of(const char *out, const char *tag) {
    static char b[4096]; char t[64]; snprintf(t, sizeof t, "PIPES %s ", tag); const char *p = strstr(out, t);
    if (!p) return "?";
    p += strlen(t); const char *e = strchr(p, '\n'); size_t n = e ? (size_t)(e - p) : strlen(p); if (n >= sizeof b) n = sizeof b - 1; memcpy(b, p, n); b[n] = 0; return b; }
// [3.15 26.11] the pre-pass programs whose culling geometry stage left the pipelines (TRICULL=1, fwd_direct in the image): the warm-up
// lists their in-frame builds and pre-builds them at the next launch with the same key and the same modules - no geometry stage
static void run_gs_first(void) {
    gs_setup(1, NULL); etr_vkn_warm_drain();
    CHECK_EQ(etr_vkn_tricull_stat("drop"), 2);
    g_since = mk_seq; gs_frame(0); g_since = mk_seq; gs_frame(1);
    etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK(s.frame_builds >= 2); CHECK_EQ(s.appended, (uint32_t)s.frame_builds);
    end_launch("gs_first");
}
static void run_gs_second(void) {
    gs_setup(1, NULL); etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    CHECK(s.loaded >= 2); CHECK_EQ(s.warm_builds, s.loaded); CHECK_EQ(s.warm_fail, 0);
    g_since = mk_seq; gs_frame(0);
    etr_vkn_warm_drain(); s = W();
    CHECK_EQ(s.frame_builds, 0);                      // the draws found the warm-up's pipelines: the same keys
    gs_pipes(0, VK_SHADER_STAGE_FRAGMENT_BIT);        // and those have no geometry stage
    end_launch("gs_second");
}
// [Р6 2.12] the program pre-build (DM_VK_NATIVE_WARM_PROGS=1) and the fallback (DM_VK_NATIVE_ASYNC_PIPE=1)
//   px     a list cut to its first record (the programs of the others are "fight" programs without records): the warm-up pre-builds one
//          pipeline of each of them from a template record; with the mock cache keeping the compiled stages (Turnip, mk_pc_shader) the
//          draws' later builds of those programs are stage hits and counted "warm"; the validator clean; etr-vkn-prog-warm.bin written;
//   px2    the next launch: the pre-built ones skipped by that file (the cache file loaded), nothing pre-built again;
//   pxoff  =0: nothing pre-built;
//   as1    an empty directory, =1: a cold key the rule lets go is built by the async worker and its draw left out (counted), the next
//          frame draws it; the cold keys it keeps in the frame counted by reason; the validator clean.
static void px_stats(const char *tag, const etr_vkn_warm_stats *s) {
    fprintf(stderr, "PX %s queued %llu built %llu fail %llu had %llu file %llu notpl %llu fmt %llu writer %llu saved %llu; dr cold %llu warm %llu unk %llu; "
            "as q %llu skip %llu built %llu no %llu/%llu/%llu/%llu/%llu; sh hits %d misses %d\n", tag,
            (unsigned long long)s->px_queued, (unsigned long long)s->px_built, (unsigned long long)s->px_fail, (unsigned long long)s->px_had,
            (unsigned long long)s->px_file, (unsigned long long)s->px_notpl, (unsigned long long)s->px_fmt, (unsigned long long)s->px_writer,
            (unsigned long long)s->pw_saved, (unsigned long long)s->dr_cold, (unsigned long long)s->dr_warm, (unsigned long long)s->dr_unk,
            (unsigned long long)s->as_queued, (unsigned long long)s->as_skipped, (unsigned long long)s->as_built, (unsigned long long)s->as_no[0],
            (unsigned long long)s->as_no[1], (unsigned long long)s->as_no[2], (unsigned long long)s->as_no[3], (unsigned long long)s->as_no[5], mk_pc_sh_hits, mk_pc_sh_misses);
}
static void run_px(void) {
    setenv("DM_VK_NATIVE_WARM_PROGS", "1", 1); mk_pc_shader = 1;
    setup(NULL); etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    px_stats("px load", &s);
    CHECK_EQ(s.loaded, 1); CHECK(s.px_queued >= 1); CHECK(s.px_built >= 1); CHECK_EQ(s.px_fail, 0);
    CHECK_EQ(s.px_built + s.px_notpl + s.px_fmt + s.px_writer + s.px_had, s.px_queued);
    CHECK_EQ(s.frame_builds, 0);
    const int sh0 = mk_pc_sh_misses;
    frames(); etr_vkn_warm_drain(); s = W();
    px_stats("px", &s);
    CHECK(s.dr_warm >= 1);                 // the draws of the pre-built programs: their stages were built (fast on Turnip)
    CHECK_EQ(s.dr_cold + s.dr_warm + s.dr_unk, s.frame_builds);
    CHECK(mk_pc_sh_misses - sh0 <= (int)s.dr_cold);   // a stage-set miss only for what stayed cold
    etr_vkn_warm_save();
    CHECK_EQ(W().pw_saved, s.px_built);
    end_launch("px");
    CHECK_EQ(fsize("etr-vkn-prog-warm.bin"), 48 + 8 * (long)s.px_built);
}
static void run_px2(void) {
    setenv("DM_VK_NATIVE_WARM_PROGS", "1", 1); mk_pc_shader = 1;
    setup(NULL); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    px_stats("px2", &s);
    CHECK_EQ(s.cache_state, 1); CHECK_EQ(s.px_built, 0); CHECK_EQ(s.px_fail, 0);
    CHECK(s.px_file >= 1); CHECK_EQ(s.px_file + s.px_notpl, s.px_queued + s.px_file);   // what px built: skipped by the file (in the loaded cache)
    end_launch("px2");
}
static void run_pxoff(void) {
    setenv("DM_VK_NATIVE_WARM_PROGS", "0", 1);
    setup(NULL); etr_vkn_warm_drain();
    const etr_vkn_warm_stats s = W();
    CHECK_EQ(s.px_queued, 0); CHECK_EQ(s.px_built, 0);
    end_launch("pxoff");
}
static void run_as1(void) {
    setenv("DM_VK_NATIVE_ASYNC_PIPE", "1", 1);
    mk_feat_vis = 1; mk_cond_ext = 1; dm_vk_cond_render = 1;   // (scheme "в": the writer variants are the keys the rule lets go)
    setenv("DM_VK_NATIVE_VIS", "3", 1);
    setup(NULL); *(uint64_t *)(B + 0x76a2978) = A(SURF);
    const uint8_t strip[6] = {0, 1, 0xff, 2, 3, 4}; memcpy(g_mem + 0x3200, strip, 6);
    etr_vkn_warm_drain();
    g_since = mk_seq; frame_v(0);
    const uint64_t wf0 = etr_vkn_draw_stat("w_var");
    etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    px_stats("as1", &s);
    CHECK_EQ(s.as_built, s.as_queued); CHECK_EQ(s.as_fail, 0);
    CHECK(s.as_skipped >= s.as_queued);
    const uint64_t kept = s.as_no[0] + s.as_no[1] + s.as_no[2] + s.as_no[3] + s.as_no[4] + s.as_no[5];
    CHECK(kept + s.as_queued >= 1);   // every cold key of the frame went one way or the other
    CHECK_EQ(s.dr_cold, kept);        // what the rule kept is what the draws waited for
    CHECK(s.as_queued >= 1); CHECK_EQ(wf0, 0);   // the writer variants: built off the frame, the draws took their own pipelines meanwhile
    g_since = mk_seq; frame_v(1); etr_vkn_warm_drain();
    const etr_vkn_warm_stats t = W();
    px_stats("as1 next", &t);
    CHECK_EQ(t.as_queued, s.as_queued); CHECK_EQ(t.as_skipped, s.as_skipped);   // the next frame: nothing left out
    CHECK(etr_vkn_draw_stat("w_var") >= 1);                                       // and the writer variants drawn
    CHECK_EQ(t.frame_builds, s.frame_builds);
    end_launch("as1");
}
// [Р12 2.12] when the driver cache file is written (hle_etr_vkn_warm.c "WHEN THE DRIVER CACHE FILE IS WRITTEN"): every case a launch of its own
//   timer   new builds, the quiet time (100 ms here): written once, no .tmp left; the test door after it: unchanged, not rewritten;
//   hits    the next launch: every pre-build a driver cache hit - the timer finds the size unchanged: nothing written (it used to rewrite all);
//   fail    the write fails (the .tmp path is a directory): tried again after the pause and written once it can be (it used to give up until
//           the next build);
//   inc     VK_INCOMPLETE twice (the cache grew between the size and the copy): asked again, the file whole (the next launch loads it);
//   away    no quiet time (60 s): the app goes to the background (FocusState 3) - written at once; nothing new: not again;
//   exit    no quiet time: the graceful exit's door - written by the worker before it returns; again with nothing new: nothing.
static _Atomic int g_focus_test = 1;
int dm_focus_now(void) { return atomic_load(&g_focus_test); }   // (hle_oe.c's in the game)
#define WAIT_UNTIL(expr, ms) do { for (int w_ = 0; w_ < (ms) && !(expr); w_ += 5) { struct timespec t_ = {0, 5000000}; nanosleep(&t_, NULL); } } while (0)
static long cache_want(void) { return 32 + 8 * (long)mk_pc_misses; }
static int tmp_left(void) { char p[400]; snprintf(p, sizeof p, "%s/etr-vkn-pipeline-cache.bin.tmp", g_wdir); struct stat st; return !stat(p, &st); }
static void r12_print(const char *tag) { const etr_vkn_warm_stats s = W();
    fprintf(stderr, "R12 %s saves %llu away %llu exit %llu same %llu fail %llu retry %llu\n", tag, (unsigned long long)s.saves, (unsigned long long)s.sv_away,
            (unsigned long long)s.sv_exit, (unsigned long long)s.sv_same, (unsigned long long)s.save_fail, (unsigned long long)s.sv_retry); }
static void r12_show(const char *out) { const char *q = strstr(out, "R12 "); if (q) printf("%.*s\n", (int)strcspn(q, "\n"), q); }
static void run_r12_timer(void) {
    setenv("DM_VK_NATIVE_WARM_QUIET_MS", "100", 1);
    setup(NULL); frames(); etr_vkn_warm_drain();
    WAIT_UNTIL(W().saves >= 1, 3000);
    etr_vkn_warm_stats s = W(); r12_print("timer");
    CHECK_EQ(s.saves, 1); CHECK_EQ(s.save_fail, 0); CHECK_EQ(s.sv_away, 0); CHECK_EQ(s.sv_exit, 0);
    CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), cache_want()); CHECK(!tmp_left());
    etr_vkn_warm_save(); s = W();
    CHECK_EQ(s.saves, 1); CHECK(s.sv_same >= 1);   // the same content: not written again
    end_launch("r12_timer");
}
static void run_r12_hits(void) {
    setenv("DM_VK_NATIVE_WARM_QUIET_MS", "100", 1);
    setup(NULL); etr_vkn_warm_drain();
    etr_vkn_warm_stats s = W();
    CHECK(s.warm_builds >= 3); CHECK_EQ(mk_pc_misses, 0);   // every pre-build a hit
    WAIT_UNTIL(W().sv_same >= 1, 3000);
    { struct timespec t = {0, 300000000}; nanosleep(&t, NULL); }
    s = W(); r12_print("hits");
    CHECK(s.sv_same >= 1); CHECK_EQ(s.saves, 0); CHECK_EQ(s.save_fail, 0);
    end_launch("r12_hits");
    CHECK_EQ(W().saves, 0);   // (the test door: the hash of the copy = the loaded file's)
}
static void run_r12_fail(void) {
    setenv("DM_VK_NATIVE_WARM_QUIET_MS", "100", 1);
    char t[400]; snprintf(t, sizeof t, "%s/etr-vkn-pipeline-cache.bin.tmp", g_wdir); CHECK_EQ(mkdir(t, 0755), 0);
    setup(NULL); frames(); etr_vkn_warm_drain();
    WAIT_UNTIL(W().save_fail >= 1, 3000);
    etr_vkn_warm_stats s = W(); CHECK(s.save_fail >= 1); CHECK_EQ(s.saves, 0); CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), -1);
    CHECK_EQ(rmdir(t), 0);
    WAIT_UNTIL(W().saves >= 1, 3000);   // no new build: the retry alone
    s = W(); r12_print("fail");
    CHECK_EQ(s.saves, 1); CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), cache_want()); CHECK(!tmp_left());
    end_launch("r12_fail");
}
static void run_r12_inc(void) {
    setenv("DM_VK_NATIVE_WARM_QUIET_MS", "60000", 1);
    setup(NULL); frames(); etr_vkn_warm_drain();
    CHECK_EQ(W().saves, 0);
    pthread_mutex_lock(&mk_mu); mk_pc_incomplete = 2; pthread_mutex_unlock(&mk_mu);
    etr_vkn_warm_save();
    const etr_vkn_warm_stats s = W(); r12_print("inc");
    CHECK_EQ(s.saves, 1); CHECK_EQ(s.sv_retry, 2); CHECK_EQ(s.save_fail, 0); CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), cache_want());
    end_launch("r12_inc");
}
static void run_r12_away(void) {
    setenv("DM_VK_NATIVE_WARM_QUIET_MS", "60000", 1);
    setup(NULL); frames(); etr_vkn_warm_drain();
    { struct timespec t = {0, 300000000}; nanosleep(&t, NULL); }
    CHECK_EQ(W().saves, 0);   // the quiet time not over: nothing yet
    atomic_store(&g_focus_test, 3);   // onStop
    WAIT_UNTIL(W().saves >= 1, 2000);
    etr_vkn_warm_stats s = W();
    CHECK_EQ(s.saves, 1); CHECK_EQ(s.sv_away, 1); CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), cache_want()); CHECK(!tmp_left());
    { struct timespec t = {0, 600000000}; nanosleep(&t, NULL); }
    s = W(); r12_print("away");
    CHECK_EQ(s.saves, 1);   // nothing new: not again
    atomic_store(&g_focus_test, 1);
    end_launch("r12_away");
}
static void run_r12_exit(void) {
    setenv("DM_VK_NATIVE_WARM_QUIET_MS", "60000", 1);
    setup(NULL); frames(); etr_vkn_warm_drain();
    WAIT_UNTIL(0, 100);
    CHECK_EQ(W().saves, 0);
    etr_vkn_warm_exit(3000);
    etr_vkn_warm_stats s = W();
    CHECK_EQ(s.saves, 1); CHECK_EQ(s.sv_exit, 1); CHECK_EQ(fsize("etr-vkn-pipeline-cache.bin"), cache_want());
    etr_vkn_warm_exit(3000);
    s = W(); r12_print("exit");
    CHECK_EQ(s.saves, 1); CHECK_EQ(s.sv_exit, 1); CHECK_EQ(s.save_fail, 0);
    end_launch("r12_exit");
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    static char out[1 << 21]; char first[4096], v1[4096];
    snprintf(g_wdir, sizeof g_wdir, "/tmp/etr_vkn_warm_test_%d", (int)getpid()); mkdir(g_wdir, 0755);
    setenv("DM_VK_NATIVE_WARM_DIR", g_wdir, 1);
    setenv("DM_VK_NATIVE_WARM_PROGS", "0", 1); setenv("DM_VK_NATIVE_ASYNC_PIPE", "0", 1);   // [Р6] (the cases before it: as they were; its own below)
    CHECK(run(run_first, "run_first", out, sizeof out) == 0); HAS("[vkn] warm (3.3): DM_VK_NATIVE_WARM=1"); HAS("VAL 0 MK 0");
    snprintf(first, sizeof first, "%s", pipes_of(out, "first"));
    CHECK(run(run_second, "run_second", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("in frames: pipeline builds 0 (+0)");
    CHECK(!strcmp(first, pipes_of(out, "second")));   // exactness: the same pipelines (content) as the first launch built in its frames
    if (strcmp(first, pipes_of(out, "second"))) printf("  first:  %s\n  second: %s\n", first, pipes_of(out, "second"));
    CHECK(run(run_mode2, "run_mode2", out, sizeof out) == 0); HAS("no pre-builds");
    CHECK(run(run_driver, "run_driver", out, sizeof out) == 0); HAS("is of another device or driver: not loaded");
    CHECK(run(run_off, "run_off", out, sizeof out) == 0); HAS("DM_VK_NATIVE_WARM=0: off");
    // torn: a damaged record + a torn tail
    { char p[400]; snprintf(p, sizeof p, "%s/etr-vkn-pipeline-list.bin", g_wdir); FILE *f = fopen(p, "r+b");
      CHECK(f != NULL); if (f) { fseek(f, 48 + 10, SEEK_SET); fputc(0x5a, f); fseek(f, 0, SEEK_END); fputs("torn", f); fclose(f); } }
    CHECK(run(run_torn, "run_torn", out, sizeof out) == 0); HAS("a torn tail cut");
    // the seed: the first launch's list made portable, no list, no cache
    wipe(); CHECK(run(run_first, "run_first (again)", out, sizeof out) == 0);
    CHECK(copy_file("etr-vkn-pipeline-list.bin", "etr-vkn-seed.bin", "ETRVKNSD") == 0);
    { char c[600]; snprintf(c, sizeof c, "rm -f %s/etr-vkn-pipeline-*", g_wdir); if (system(c)) {} }
    CHECK(run(run_seed2, "run_seed2", out, sizeof out) == 0); HAS("for the comparison only (DM_VK_NATIVE_SEED=2)");
    { char c[600]; snprintf(c, sizeof c, "rm -f %s/etr-vkn-pipeline-*", g_wdir); if (system(c)) {} }
    CHECK(run(run_seed, "run_seed", out, sizeof out) == 0); HAS("seed "); HAS("VAL 0 MK 0");
    // "в": a directory of its own
    wipe();
    CHECK(run(run_v1, "run_v1", out, sizeof out) == 0); HAS("VAL 0 MK 0"); snprintf(v1, sizeof v1, "%s", pipes_of(out, "v1"));
    CHECK(run(run_v2, "run_v2", out, sizeof out) == 0); HAS("VAL 0 MK 0");
    CHECK(!strcmp(v1, pipes_of(out, "v2")));
    if (strcmp(v1, pipes_of(out, "v2"))) printf("  v1: %s\n  v2: %s\n", v1, pipes_of(out, "v2"));
    // [5.15 30.11] REC1's merged pipelines: a directory of its own
    { char r1[4096]; wipe();
      CHECK(run(run_r1_first, "run_r1_first", out, sizeof out) == 0); HAS("VAL 0 MK 0"); snprintf(r1, sizeof r1, "%s", pipes_of(out, "r1_first"));
      CHECK(run(run_r1_second, "run_r1_second", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("in frames: pipeline builds 0 (+0)");
      CHECK(!strcmp(r1, pipes_of(out, "r1_second")));
      if (strcmp(r1, pipes_of(out, "r1_second"))) printf("  r1_first: %s\n  r1_second: %s\n", r1, pipes_of(out, "r1_second"));
      printf("REC1 pipelines (M + merged) %s\n", r1);
      // [Р11 3.12] the same frames at PRE2_MIN=1 (the default): held as series, the same pipelines listed and pre-built
      char m1[4096]; wipe();
      CHECK(run(run_r1min_first, "run_r1min_first", out, sizeof out) == 0); HAS("VAL 0 MK 0"); snprintf(m1, sizeof m1, "%s", pipes_of(out, "r1min_first"));
      CHECK(run(run_r1min_second, "run_r1min_second", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("in frames: pipeline builds 0 (+0)");
      CHECK(!strcmp(m1, pipes_of(out, "r1min_second")));
      if (strcmp(m1, pipes_of(out, "r1min_second"))) printf("  r1min_first: %s\n  r1min_second: %s\n", m1, pipes_of(out, "r1min_second"));
      CHECK(!strcmp(r1, m1));
      printf("PRE2_MIN series pipelines (M + merged) %s\n", m1); }
    // [3.15 26.11] the culling-GS pre-pass: a directory of its own
    { char g1[4096]; wipe();
      CHECK(run(run_gs_first, "run_gs_first", out, sizeof out) == 0); HAS("VAL 0 MK 0"); snprintf(g1, sizeof g1, "%s", pipes_of(out, "gs_first"));
      CHECK(run(run_gs_second, "run_gs_second", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("are dead - nobody reads them");
      CHECK(!strcmp(g1, pipes_of(out, "gs_second")));
      if (strcmp(g1, pipes_of(out, "gs_second"))) printf("  gs_first: %s\n  gs_second: %s\n", g1, pipes_of(out, "gs_second"));
      printf("culling-GS pre-pass pipelines %s\n", g1); }
    // [Р6 2.12] the program pre-build and the fallback: a directory of their own
    { wipe();
      CHECK(run(run_first, "run_first (Р6)", out, sizeof out) == 0);
      { char p[400]; snprintf(p, sizeof p, "%s/etr-vkn-pipeline-list.bin", g_wdir); CHECK(truncate(p, 48 + 384) == 0); }   // (the first record only)
      CHECK(run(run_px, "run_px", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("[vkn] warm (Р6): builds a draw waited for");
      { const char *q = strstr(out, "PX px "); if (q) printf("%.*s\n", (int)strcspn(q, "\n"), q); }
      { char p[400]; snprintf(p, sizeof p, "%s/etr-vkn-pipeline-list.bin", g_wdir); CHECK(truncate(p, 48 + 384) == 0); }   // (cut again: the same programs want it)
      CHECK(run(run_px2, "run_px2", out, sizeof out) == 0); HAS("VAL 0 MK 0");
      { const char *q = strstr(out, "PX px2"); if (q) printf("%.*s\n", (int)strcspn(q, "\n"), q); }
      CHECK(run(run_pxoff, "run_pxoff", out, sizeof out) == 0); HAS("DM_VK_NATIVE_WARM_PROGS=0 (off)");
      wipe(); CHECK(run(run_as1, "run_as1", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("DM_VK_NATIVE_ASYNC_PIPE=1");
      { const char *q = strstr(out, "PX as1 next"); if (q) printf("%.*s\n", (int)strcspn(q, "\n"), q); } }
    // [Р12 2.12] when the cache file is written: a directory of its own per case
    { wipe(); CHECK(run(run_r12_timer, "run_r12_timer", out, sizeof out) == 0); r12_show(out); HAS("VAL 0 MK 0"); HAS("[vkn] warm (Р12): cache file: saves 1");
      CHECK(run(run_r12_hits, "run_r12_hits", out, sizeof out) == 0); r12_show(out); HAS("VAL 0 MK 0"); HAS("saves 0 (in the background 0, at the exit 0), unchanged ");
      wipe(); CHECK(run(run_r12_fail, "run_r12_fail", out, sizeof out) == 0); r12_show(out); HAS("VAL 0 MK 0"); HAS("could not be written");
      wipe(); CHECK(run(run_r12_inc, "run_r12_inc", out, sizeof out) == 0); r12_show(out); HAS("VAL 0 MK 0"); HAS("re-asked (VK_INCOMPLETE) 2");
      CHECK(run(run_second, "run_second (after r12_inc)", out, sizeof out) == 0); HAS("VAL 0 MK 0"); HAS("in frames: pipeline builds 0 (+0)");   // the file whole
      wipe(); CHECK(run(run_r12_away, "run_r12_away", out, sizeof out) == 0); r12_show(out); HAS("VAL 0 MK 0"); HAS("(in the background 1, at the exit 0)");
      wipe(); CHECK(run(run_r12_exit, "run_r12_exit", out, sizeof out) == 0); r12_show(out); HAS("VAL 0 MK 0"); HAS("at the exit the pipeline cache file is current");
    }
    printf("first launch pipelines %s\n", first);
    wipe(); rmdir(g_wdir);
    if (g_fails) { printf("etr_vkn_warm_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_vkn_warm_test: %d checks passed\n", g_checks);
    return 0;
}
