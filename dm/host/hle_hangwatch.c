// [ETERNAL route B, Р1 2.12] The hang watch (DM_HANG_WATCH, default 1 at DM_VK_NATIVE=1; 0 = off).
//
// Why. Р1 (docs/NATIVE_ROADMAP_2026-11-27.md «Разобраться»): about one level load in 5-10 the "Press A" screen after "Map loaded" never
// takes the replay's A. The logs of s60-06 and s63-04 show the A handed to the game (hle_hid.c "[input] npad ... buttons 0x1" for 78 ms,
// the game polls the npad ~2000 times a second), presents at 120 a second, the main thread still using CPU 45 s into the stop
// ("[longframe]" g1001 4.5 ms CPU in an 81 ms window), and nothing after it: no "Attempting to reconnect to online services" (the
// first print after A in every good run, 32 ms after it), no LevelLoadCompleted. A thread list taken from outside (no root: no stacks)
// shows every game thread in futex_wait, which a load screen idling at 120 Hz also shows. So it is not known whether a thread is stuck
// on a lock or the game's own state ignores the press; the watch answers that from inside the process, once, when it happens.
//
// What it watches (a host thread, every 250 ms, a few atomic loads): the anchors of hle_eternal_ui.c (LaunchLoadScreen / "Map loaded"
// / LevelLoadCompleted), the press edges the game was handed (hle_hid.c fill), presents and game frames of the tick census
// (hle_etr_vkn_tick.c). Triggers (dm_hangwatch_step, hle_hangwatch.h): HW_LOADSCREEN (Р1 itself), HW_FREEZE (game frames stop in a
// level while presents go on and a press goes unanswered), HW_REQUEST (the file <runtime>/hangwatch.req, for the run scripts: on any
// suspected stop `adb shell touch ".../dm/hangwatch.req"`; removed when the report is written).
//
// The report (appended to <runtime>/hangwatch.txt, two lines in logcat): the trigger, the anchors, the input, the frame counters, then
// hle_thread.c dm_thread_hang_report: every guest thread (host / guest name, priority, core, mask, /proc state + wchan + syscall, CPU,
// SVC count, last SVC + caller), what it waits on (HLE lock / condition / address / sync objects with the owner of a lock, since when,
// the timeout; DM_NATIVE_OS mutex / cv / semaphore / event with the mutex owner, since when, the guest caller), its own last sync
// operations (G ring, DM_NATIVE_OS ring), DM_HANG_WATCH_SAMPLES (5) register samples DM_HANG_WATCH_GAP_MS (200) apart with the x29
// frame chain as module+offset (main+offset is symbolized offline by tools/hang_sym.py), the progress over that window (CPU %, SVCs,
// sync ops, same wait or not), the sync history of the blocked addresses, the job trace and the DM_NATIVE_OS objects.
// Cost: the thread sleeps 250 ms between looks; the report parks each guest thread for a register copy (a few us) 5 times.
// Env: DM_HANG_WATCH=0 off; DM_HANG_WATCH_S=<s> threshold (10); DM_HANG_WATCH_MAX=<n> automatic reports a process (3, 60 s apart).
#include "hle_hangwatch.h"
#include <stdio.h>
#include <string.h>

void dm_hangwatch_init_state(hw_state *s, double thr_s, int max_auto) {
    memset(s, 0, sizeof *s);
    s->thr_ns = (uint64_t)((thr_s > 0.5 ? thr_s : 0.5) * 1e9); s->gap_ns = 60000000000ull;
    s->max_auto = max_auto; s->max_req = 20; s->fired_frames = ~0ull;
}

int dm_hangwatch_step(hw_state *s, const hw_obs *o, char *why, size_t n) {
    const uint64_t now = o->now;
    if (why && n) why[0] = 0;
    if (!s->init) {
        s->init = 1; s->presents = o->presents; s->presents_ns = now; s->frames = o->frames; s->frames_ns = now;
        s->load_seen = o->n_load; s->frames_at_load = o->frames; s->map_seen = o->n_map; s->edges = o->edges;
    }
    if (o->presents != s->presents) { s->presents = o->presents; s->presents_ns = now; }
    if (o->frames != s->frames) { s->frames = o->frames; s->frames_ns = now; s->freeze_edge = 0; }
    if (o->n_load != s->load_seen) { s->load_seen = o->n_load; s->frames_at_load = o->frames; s->edge_after_map = 0; }
    if (o->n_map != s->map_seen) { s->map_seen = o->n_map; s->edge_after_map = 0; }
    if (o->edges != s->edges) {   // a press since the last look: o->edge_ns is the newest
        s->edges = o->edges;
        if (o->n_map > o->n_load && o->t_map && o->edge_ns >= o->t_map && !s->edge_after_map) s->edge_after_map = o->edge_ns;
        if (!s->freeze_edge && o->edge_ns > s->frames_ns) s->freeze_edge = o->edge_ns;
    }
    const int presenting = !o->have_frames || now - s->presents_ns < 2000000000ull;
    if (o->request && s->nreq < s->max_req) {
        s->nreq++;
        if (why) snprintf(why, n, "request file (report on demand #%d)", s->nreq);
        return HW_REQUEST;
    }
    const int budget = s->nauto < s->max_auto && (!s->last_ns || now - s->last_ns >= s->gap_ns);
    if (o->n_map > o->n_load && s->edge_after_map && now >= s->edge_after_map && now - s->edge_after_map >= s->thr_ns && s->fired_map != o->n_map && presenting && budget) {
        s->fired_map = o->n_map; s->nauto++; s->last_ns = now;
        if (why) snprintf(why, n, "load screen: a button press %.1f s ago got no LevelLoadCompleted (map #%u loaded %.1f s ago, the newest load #%u); %s",
                          (now - s->edge_after_map) / 1e9, o->n_map, o->t_map && now > o->t_map ? (now - o->t_map) / 1e9 : -1.0, o->n_load,
                          o->have_frames ? "presents go on" : "presents not counted (the tick census is off)");
        return HW_LOADSCREEN;
    }
    if (o->have_frames && o->n_launch <= o->n_load && o->frames - s->frames_at_load >= 30 && now - s->frames_ns >= s->thr_ns && s->freeze_edge &&
        now >= s->freeze_edge && now - s->freeze_edge >= s->thr_ns / 2 && presenting && s->fired_frames != o->frames && budget) {
        s->fired_frames = o->frames; s->nauto++; s->last_ns = now;
        if (why) snprintf(why, n, "game frames stopped %.1f s ago in a level (frame %llu, %llu since load #%u) while presents go on; a press %.1f s ago got no frame",
                          (now - s->frames_ns) / 1e9, (unsigned long long)o->frames, (unsigned long long)(o->frames - s->frames_at_load), o->n_load, (now - s->freeze_edge) / 1e9);
        return HW_FREEZE;
    }
    return HW_NONE;
}

#ifndef DM_HANGWATCH_PURE   // the host test of the step alone builds with -DDM_HANGWATCH_PURE
#include "dm.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <mach/mach.h>

long long dm_anchor_get(int kind, int n) __attribute__((weak));   // hle_eternal_ui.c: kind 0 launch, 1 load, 2 map; n 0 = count
int dm_anchor_tid(int kind) __attribute__((weak));
int etr_vkn_tick_counts(uint64_t *presents, uint64_t *game_frames) __attribute__((weak));   // hle_etr_vkn_tick.c
void dm_hid_edges(uint64_t *edges, uint64_t *edge_ns, uint64_t *edge_btn, uint64_t *cur_btn, uint64_t *reads) __attribute__((weak));   // hle_hid.c
void dm_thread_hang_report(FILE *f, int rounds, int gap_ms, int anchor_tid, char *summary, size_t sumn) __attribute__((weak));   // hle_thread.c
enum { AN_LAUNCH, AN_LOAD, AN_MAP };

static uint64_t mono(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static int env_i(const char *k, int d) { const char *e = getenv(k); return e && *e ? atoi(e) : d; }
static const char *rt_dir(void) { const char *d = getenv("DM_RUNTIME_DIR"); return d && *d ? d : "."; }
static int g_reports, g_rounds = 5, g_gap_ms = 200;
static uint64_t g_reads_at_edge, g_edges_seen;

static void observe(hw_obs *o, int check_req) {
    memset(o, 0, sizeof *o); o->now = mono();
    if (etr_vkn_tick_counts) o->have_frames = etr_vkn_tick_counts(&o->presents, &o->frames);
    if (dm_anchor_get) {
        o->n_launch = (uint32_t)dm_anchor_get(AN_LAUNCH, 0); o->n_load = (uint32_t)dm_anchor_get(AN_LOAD, 0); o->n_map = (uint32_t)dm_anchor_get(AN_MAP, 0);
        const long long t = o->n_map ? dm_anchor_get(AN_MAP, (int)o->n_map) : -1; o->t_map = t > 0 ? (uint64_t)t : 0;
    }
    if (dm_hid_edges) {
        uint64_t eb, cb, rd; dm_hid_edges(&o->edges, &o->edge_ns, &eb, &cb, &rd);
        if (o->edges != g_edges_seen) { g_edges_seen = o->edges; g_reads_at_edge = rd; }   // ~ the game's npad reads when the newest press was seen
    }
    if (check_req) { char p[1200]; snprintf(p, sizeof p, "%s/hangwatch.req", rt_dir()); o->request = access(p, F_OK) == 0; if (o->request) remove(p); }
}

static void anchor_line(FILE *f, const char *name, int kind, uint64_t now) {
    if (!dm_anchor_get) { fprintf(f, " %s -", name); return; }
    const long long c = dm_anchor_get(kind, 0), t = c > 0 ? dm_anchor_get(kind, (int)c) : -1;
    if (t > 0) fprintf(f, " %s #%lld %.1f s ago;", name, c, now > (uint64_t)t ? (now - (uint64_t)t) / 1e9 : 0.0);
    else fprintf(f, " %s #%lld;", name, c);
}

// [Р1 2.12] The "Press A" loop of the load screen (RE of update main v983040, work/re-native tools, 2.12): after "Map loaded" the main
// thread runs main+0xd742e8 (called from main+0xd6f388 at +0xd6f584): while the byte main+0x68d1410 is set it polls the joysticks
// ([main+0x71a1d98] vfn 0x28 -> vfn 0x48, 4 times), sleeps 1 ms (nn::os::SleepThread 1000000 ns), and asks the input manager
// [main+0x71a1e50] vfn 0x58(device, key 0x100 (A) or 0x101 when the cvar [main+0x7f3bd28] is set) whether the button was pressed on
// the player's device *(int *)([[main+0x71a1e68] + 0x18] + 8). A press starts a countdown of 30 more polls; then main+0xd6aee0 runs when
// the byte main+0x693f638 is set (gameSystem vfn 0x1d8 = main+0x1a8b464 "Attempting to reconnect to online services", the "connecting"
// clip), and the map change goes on to "%.1f seconds to load" and LevelLoadCompleted. 32 ms from A to "Attempting" in every good run = the
// 30 polls. The report shows these words (read through process_vm_readv: a bad pointer reads as "-"); another build: not read.
static int rd_ok(uint64_t a, void *out, size_t n) { vm_size_t g = 0; return a > 0x10000 && !vm_read_overwrite(mach_task_self(), (vm_address_t)a, n, (vm_address_t)out, &g) && g == n; }
static void loadscreen_line(FILE *f) {
    const uint8_t *mb = NULL; uint64_t msz = 0;
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) { mb = g_mod[i].base; msz = g_mod[i].size; }
    static const struct { uint32_t off, word; } k[] = {{0xd74644, 0xf9473508}, {0xd74648, 0xf9400d08}, {0xd74650, 0xf940051a}, {0xd74770, 0xb9400341},
                                                       {0xd74384, 0x39504108}, {0xd74850, 0x3958e108}, {0xd74470, 0x52884800}};
    int ok = mb && msz > 0x7f3bd30;
    for (unsigned i = 0; ok && i < sizeof k / sizeof *k; i++) { uint32_t w; memcpy(&w, mb + k[i].off, 4); ok = w == k[i].word; }
    if (!ok) { fprintf(f, "load screen loop: not this build's code at main+0xd742e8 (not read)\n"); return; }
    const uint64_t b = (uint64_t)(uintptr_t)mb; uint8_t run = 0, acc = 0; uint64_t p1 = 0, p2 = 0, dev = 0, cv = 0; int32_t id = 0, sw = 0;
    const int r1 = rd_ok(b + 0x68d1410, &run, 1), r2 = rd_ok(b + 0x693f638, &acc, 1);
    const int r3 = rd_ok(b + 0x71a1e68, &p1, 8) && rd_ok(p1 + 0x18, &p2, 8) && rd_ok(p2 + 8, &dev, 8) && rd_ok(dev, &id, 4);
    const int r4 = rd_ok(b + 0x7f3bd28, &cv, 8) && rd_ok(cv + 8, &sw, 4);
    char s1[8] = "-", s2[8] = "-", s3[16] = "-";
    if (r1) snprintf(s1, sizeof s1, "%u", run);
    if (r2) snprintf(s2, sizeof s2, "%u", acc);
    if (r3) snprintf(s3, sizeof s3, "%d", id);
    fprintf(f, "load screen \"Press A\" loop main+0xd742e8: runs while main+0x68d1410 = %s; accept step main+0x693f638 = %s; the device it asks for A: %s "
            "(object %#llx); key %s; a main thread sampled in main+0xd742e8..0xd74ae4 = in this loop (see the samples)\n",
            s1, s2, s3, (unsigned long long)dev, r4 ? (sw ? "0x101 (the cvar swaps A / B)" : "0x100 (A)") : "-");
}

int dm_hangwatch_report(int kind, const char *why, const hw_obs *o) {
    static const char *const kn[] = {"none", "load screen", "frozen game", "request"};
    char path[1200]; snprintf(path, sizeof path, "%s/hangwatch.txt", rt_dir());
    const int no = ++g_reports; const uint64_t t0 = mono();
    LOG("[hangwatch] report #%d (%s): %s -> %s", no, kn[kind & 3], why, path);
    FILE *f = fopen(path, "a");
    if (!f) { LOG("【红】[hangwatch] cannot open %s: errno %d; the report goes to the log", path, errno); f = stderr; }
    fprintf(f, "\n==== hangwatch report #%d, mono %.3f s, pid %d: %s ====\n", no, t0 / 1e9, (int)getpid(), why);
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) fprintf(f, "main base %p (raw guest addresses minus this = main+offset)\n", (void *)g_mod[i].base);
    fprintf(f, "anchors:"); anchor_line(f, "launch", AN_LAUNCH, t0); anchor_line(f, "map", AN_MAP, t0); anchor_line(f, "load", AN_LOAD, t0);
    const int atid = dm_anchor_tid ? dm_anchor_tid(AN_MAP) : 0;
    fprintf(f, " the newest map anchor printed by tid %d\n", atid);
    if (dm_hid_edges) {
        uint64_t e, ens, eb, cb, rd; dm_hid_edges(&e, &ens, &eb, &cb, &rd);
        fprintf(f, "input: %llu press edges handed to the game, the newest %#llx %.1f s ago; buttons handed now %#llx; npad reads %llu (%llu since the newest press was seen)\n",
                (unsigned long long)e, (unsigned long long)eb, ens && t0 > ens ? (t0 - ens) / 1e9 : -1.0, (unsigned long long)cb, (unsigned long long)rd,
                (unsigned long long)(rd - g_reads_at_edge));
    }
    if (o) fprintf(f, "frames: tick census %s, presents %llu, game frames %llu\n", o->have_frames ? "on" : "off", (unsigned long long)o->presents, (unsigned long long)o->frames);
    loadscreen_line(f);
    char sum[600] = "";
    if (dm_thread_hang_report) dm_thread_hang_report(f, g_rounds, g_gap_ms, atid, sum, sizeof sum);
    else fprintf(f, "(no thread report in this build)\n");
    const double ms = (mono() - t0) / 1e6;
    fprintf(f, "==== end of report #%d (%.0f ms) ====\n", no, ms);
    if (f != stderr) fclose(f);
    LOG("[hangwatch] report #%d written in %.0f ms: %s; %s", no, ms, path, sum[0] ? sum : "-");
    return f != stderr ? 0 : -1;
}

static hw_state g_st;
static void *watch_main(void *arg) {
    (void)arg;
    unsigned tick = 0;
    for (;;) {
        usleep(250000);
        hw_obs o; observe(&o, (tick++ & 3) == 0);
        char why[400]; const int k = dm_hangwatch_step(&g_st, &o, why, sizeof why);
        if (k != HW_NONE) dm_hangwatch_report(k, why, &o);
    }
    return NULL;
}
static void start_once(void) {
    if (!env_i("DM_HANG_WATCH", 1)) { LOG("[hangwatch] DM_HANG_WATCH=0: off"); return; }
    const char *e = getenv("DM_HANG_WATCH_S"); const double thr = e && *e ? atof(e) : 10.0;
    dm_hangwatch_init_state(&g_st, thr, env_i("DM_HANG_WATCH_MAX", 3));
    g_rounds = env_i("DM_HANG_WATCH_SAMPLES", 5); g_gap_ms = env_i("DM_HANG_WATCH_GAP_MS", 200);
    pthread_t th;
    if (pthread_create(&th, NULL, watch_main, NULL)) { LOG("【红】[hangwatch] thread start failed"); return; }
    pthread_detach(th);
#if defined(__linux__)
    pthread_setname_np(th, "dm-hangwatch");
#endif
    LOG("[hangwatch] on (DM_HANG_WATCH=1): a report to %s/hangwatch.txt when a press on the load screen gets no LevelLoadCompleted for %.0f s, or game "
        "frames stop in a level with presents going on and a press unanswered; on demand: touch %s/hangwatch.req; at most %d automatic reports, "
        "%d register samples %d ms apart", rt_dir(), thr, rt_dir(), g_st.max_auto, g_rounds, g_gap_ms);
}
void dm_hangwatch_start(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, start_once); }
#endif
