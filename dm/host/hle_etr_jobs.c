// [ETERNAL 6.7, 3.12] Job workers of id Tech 7: who runs the game's jobs (DM_JOB_THREADS) and a census of the workers (DM_JOB_CENSUS).
//
// What the Switch build does (main = work/exefs-update/main.raw, offsets are main+X):
// - The cvars jobs_numThreads (-1), jobs_minThreads (2), jobs_maxThreads (5, range 2..5) and jobs_allocateLogicalThreads are registered
//   (0xcb25b0..0xcb2690) and never read again: on the Switch the count is not derived from the cores at all (GetThreadAvailableCoreMask
//   is called only by Wwise 0x863160 / 0x865044 and by id's thread wrapper 0x3524d7c for an unpinned thread). The engine's own cap on
//   the PC is 5 job threads (jobs_maxThreads).
// - The job manager (the global at main+0x6b2f000; Init 0x2d1b...) stores 5 at +0x88 (0x2d1ba8c mov w20, #5) and creates exactly five
//   workers, unrolled (0x2d1bc04.. "%s Worker %d", entry 0x2d1be78), from a 5-entry config table at +8 filled by 0x2d1be00:
//   entry = {ideal core, core mask, nn::os priority, stack bytes, group}, 0x14 bytes each:
//     0 Default Worker 1: core 2, mask 4, priority 17 (Horizon 45), 2 MB, group 0
//     1 Default Worker 2: core 0, mask 1, 17, 2 MB, group 0
//     2 Default Worker 3: core 1, mask 2, 17, 2 MB, group 0
//     3 Platform Worker 4: core 1, mask 7, 17, 128 KB, group 1
//     4 Platform Worker 5: core 1, mask 7, 17, 128 KB, group 1
//   The worker pool (main+0x6bef180 = manager+0xc0180, init 0x2d1c6d4) lets group 0 take priorities 0-4 (0x2d1ba54: 0x2d1c784(0, 0x1f))
//   and group 1 only priority 5, JOB_PRIORITY_PLATFORM (0x2d1ba60..0x2d1ba80). So the game's work runs on three workers, one pinned to each
//   Switch core; the two Platform workers idle (simpleperf s61-07: g1006/7/8 ~0.6 core each, g1009/g100a nothing).
// - Why not 6+: the manager is built for 5 workers: the config table runs into the count at +0x88; the pool's per-worker sleep slots
//   (+0x68 start, +0x90 total, 5 x 8 bytes) end at +0xb8 where the executor table begins; the creation is unrolled 5x; jobWorkerId
//   (TLS +0xf0 = index + 1) indexes per-worker tables at 44 sites. Adding threads means relocating all of that - not done.
// What DM_JOB_THREADS does (default 0 = the Switch layout; the switch moves existing workers between groups, no new threads):
//   4: Platform Worker 5 joins group 0 (config 0x2d1be70 str w10 -> str wzr): 4 workers for the game's jobs, 1 stays for platform jobs.
//   5: both Platform workers join group 0 (+ 0x2d1be64) and group 0 may also take priority 5 (0x2d1ba58 mov w1, #0x1f -> #0x3f): 5 general
//      workers, the engine's PC maximum. The wake (0x2d17408) takes sleepers group 0 first, so priority-5 jobs still wake a worker.
//   4 and 5 give the moved workers the Default stack (2 MB instead of 128 KB: our recording runs inside render jobs) by loading the Default
//   entries' {priority, stack} literal (0x2d1be40 ldr d0, [x10, #0x468] -> #0xf48; same page, same priority 17).
//   Everything that depends on the group reads it at run time: the worker's allowed priorities (pool +8 + group * 4, re-read every loop),
//   the wake masks (pool +0x38 + q * 8), the count of other group-0 workers for parallel jobs (0x2d15764). Per-worker data is keyed by
//   the worker index / jobWorkerId, which do not change. Core masks are bookkeeping on our host (threads float), as before.
// DM_JOB_CENSUS=1 (default 0): a 1 ms sampler + the game's own per-worker sleep counters; one line every 10 s:
//   [jobs] census [6.7]/10s: ... busy % per worker, busy ms per frame, how many workers execute at once, how often the game's jobs wait
//   in the queues with no game worker free (saturated) or while one sleeps (wake latency).
#ifdef DM_GAME_ETERNAL
#include "dm.h"
#include "hle_etr_jobs.h"
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <libkern/OSCacheControl.h>

// ---------- the layout patch ----------
static const etr_jobs_word k_anchors[] = {   // checked, never written: the manager Init this file knows
    {0x2d1ba5c, 0x9400034au, 0x9400034au},   // bl 0x2d1c784 (group 0 priorities)
    {0x2d1ba68, 0x52800409u, 0x52800409u},   // mov w9, #0x20 (group 1: priority 5 only)
    {0x2d1ba8c, 0x528000b4u, 0x528000b4u},   // mov w20, #5 (workers)
    {0x2d1ba90, 0xb9008a74u, 0xb9008a74u},   // str w20, [x19, #0x88]
    {0x2d1be44, 0xd2800029u, 0xd2800029u},   // mov x9, #1 (Platform entries: ideal core 1 ...
    {0x2d1be48, 0xf2c000e9u, 0xf2c000e9u},   // movk x9, #7, lsl #32 ... mask 7)
    {0x2d1be68, 0xfc044100u, 0xfc044100u},   // stur d0, [x8, #0x44] (entry 3 priority / stack)
};
static const etr_jobs_word k_stack  = {0x2d1be40, 0xfd423540u, 0xfd47a540u};   // ldr d0, [x10, #0x468] -> #0xf48 (2 MB)
static const etr_jobs_word k_group3 = {0x2d1be64, 0xb9004d0au, 0xb9004d1fu};   // str w10, [x8, #0x4c] -> str wzr (entry 3 group 0)
static const etr_jobs_word k_group4 = {0x2d1be70, 0xb900610au, 0xb900611fu};   // str w10, [x8, #0x60] -> str wzr (entry 4 group 0)
static const etr_jobs_word k_mask0  = {0x2d1ba58, 0x528003e1u, 0x528007e1u};   // mov w1, #0x1f -> #0x3f (group 0 takes priority 5 too)

int etr_jobs_effective(const char *env, char *why, size_t n) {
    int req = env && *env ? atoi(env) : 5;   // [owner 3.12] default 5 (s70: C 20.3-20.8 -> 18.8 ms at the owner's spot); 0..3 = the Switch layout
    if (req <= 3) { if (why) snprintf(why, n, "%s", req == 3 || req <= 0 ? "the Switch layout: 3 workers for the game's jobs + 2 platform workers" : "fewer than 3 is not offered: the Switch layout"); return 3; }
    if (req == 4) { if (why) snprintf(why, n, "4 workers for the game's jobs (Platform Worker 5 moved to the Default group) + 1 platform worker"); return 4; }
    if (why) snprintf(why, n, "%s5 general workers (both Platform workers in the Default group, which also takes platform jobs)",
                      req > 5 ? "6+ needs new threads (the job manager is built for 5 workers: config table, sleep slots, unrolled creation): using " : "");
    return 5;
}

int etr_jobs_plan(int eff, etr_jobs_word *out) {
    int n = 0;
    if (eff >= 4) { out[n++] = k_stack; out[n++] = k_group4; }
    if (eff >= 5) { out[n++] = k_group3; out[n++] = k_mask0; }
    return n;
}

int etr_jobs_apply(uint8_t *base, size_t size, int eff, uint64_t *bad) {
    etr_jobs_word p[8]; const int np = etr_jobs_plan(eff, p);
    if (!np) return 0;
    const size_t na = sizeof k_anchors / sizeof *k_anchors;
    for (size_t i = 0; i < na + (size_t)np; i++) {   // all checked before any write
        const etr_jobs_word *w = i < na ? &k_anchors[i] : &p[i - na];
        uint32_t v = 0;
        if (w->off + 4 <= size) memcpy(&v, base + w->off, 4);
        if (w->off + 4 > size || v != w->want) { if (bad) *bad = w->off; return -1; }
    }
    for (int i = 0; i < np; i++) memcpy(base + p[i].off, &p[i].put, 4);
    return np;
}

// ---------- the census ----------
static inline uint64_t ld64(const void *p) { return __atomic_load_n((const uint64_t *)p, __ATOMIC_RELAXED); }

int etr_jobs_snap_read(etr_jobs_snap *s, const uint8_t *mg) {
    const uint8_t *pool = mg + ETR_JOBS_POOL_OFF;
    memset(s, 0, sizeof *s);
    s->state = ld64(pool);
    for (int q = 0; q < 6; q++) { const uint64_t w = ld64(mg + 0x100 + q * 8); s->queued[q] = (int)((uint32_t)((uint32_t)w - (uint32_t)(w >> 24)) << 10) >> 10; }
    for (int i = 0; i < ETR_JOBS_WORKERS; i++) { s->start[i] = ld64(pool + 0x68 + i * 8); s->total[i] = ld64(pool + 0x90 + i * 8); }
    const uint32_t cnt = __atomic_load_n((const uint32_t *)(mg + 0x88), __ATOMIC_RELAXED);
    const uint64_t rec = ld64(mg + 0x98);
    if (!rec || cnt == 0 || cnt > ETR_JOBS_WORKERS) return 0;   // the manager is not initialised yet
    s->nworkers = (int)cnt;
    for (int i = 0; i < s->nworkers; i++) s->group[i] = __atomic_load_n((const uint8_t *)(uintptr_t)(rec + (uint64_t)i * 16 + 0xc), __ATOMIC_RELAXED);
    return 1;
}

static uint64_t sleep_at(const etr_jobs_snap *s, int i, uint64_t now) { return s->total[i] + (s->start[i] && now > s->start[i] ? now - s->start[i] : 0); }

void etr_jobs_sample(etr_jobs_census *c, const etr_jobs_snap *s) {
    int sleeping = 0, qgame = 0;
    for (int i = 0; i < s->nworkers; i++) sleeping += s->start[i] != 0;
    for (int q = 0; q < 5; q++) if (s->queued[q] > 0) qgame += s->queued[q];
    const int searching = (int)(s->state >> 6 & 63), sleep0 = (int)(s->state >> 12 & 63), parked = (int)(s->state >> 36 & 63);
    int exec = s->nworkers - sleeping - searching - parked; if (exec < 0) exec = 0; if (exec > ETR_JOBS_WORKERS) exec = ETR_JOBS_WORKERS;
    c->samples++; c->exec_hist[exec]++;
    if (qgame > 0 && !sleep0 && !searching) { c->sat++; c->sat_queued += (uint64_t)qgame; }
    if (qgame > 0 && sleep0) c->wake_late++;
    if (s->queued[5] > 0) c->plat_queued++;
    if (parked) c->parked++;
}

int etr_jobs_line(etr_jobs_census *c, const etr_jobs_snap *s, uint64_t now, uint64_t tick_hz, uint64_t frames, int eff, char *buf, size_t n) {
    if (!c->init) {
        c->init = 1; c->t0 = now; c->frames0 = frames;
        for (int i = 0; i < ETR_JOBS_WORKERS; i++) c->sleep0[i] = sleep_at(s, i, now);
        memset(c->exec_hist, 0, sizeof c->exec_hist); c->samples = c->sat = c->sat_queued = c->wake_late = c->plat_queued = c->parked = 0;
        return 0;
    }
    const uint64_t wall = now > c->t0 ? now - c->t0 : 0, nf = frames - c->frames0;
    if (!tick_hz || wall < tick_hz / 100 || !s->nworkers) return 0;   // the guest clock stood (pause) or no workers yet: keep the window
    size_t o = 0; double game_ms = 0, plat_ms = 0; int ngame = 0;
    for (int i = 0; i < s->nworkers; i++) ngame += s->group[i] == 0;
    o += (size_t)snprintf(buf + o, n - o, "[jobs] census [6.7]/10s: DM_JOB_THREADS layout %d: %d game + %d platform workers | %llu frames (%.1f/s) | busy %% per worker:",
                          eff, ngame, s->nworkers - ngame, (unsigned long long)nf, (double)nf * (double)tick_hz / (double)wall);
    for (int i = 0; i < s->nworkers && o < n; i++) {
        const uint64_t sl = sleep_at(s, i, now), d = sl > c->sleep0[i] ? sl - c->sleep0[i] : 0;
        double busy = 1.0 - (double)d / (double)wall; if (busy < 0) busy = 0; if (busy > 1) busy = 1;
        const double ms = busy * (double)wall * 1000.0 / (double)tick_hz / (double)(nf ? nf : 1);
        if (s->group[i] == 0) game_ms += ms; else plat_ms += ms;
        o += (size_t)snprintf(buf + o, n - o, " %c%d %.0f", s->group[i] == 0 ? 'G' : 'P', i + 1, busy * 100.0);
        c->sleep0[i] = sl;
    }
    const double sm = c->samples ? (double)c->samples : 1.0; double avg = 0;
    for (int k = 0; k <= ETR_JOBS_WORKERS; k++) avg += k * (double)c->exec_hist[k];
    if (o < n) o += (size_t)snprintf(buf + o, n - o, " | busy ms/frame: game %.1f, platform %.1f | executing at once %%:", game_ms, plat_ms);
    for (int k = 0; k <= ETR_JOBS_WORKERS && o < n; k++) o += (size_t)snprintf(buf + o, n - o, " %d:%.0f", k, 100.0 * (double)c->exec_hist[k] / sm);
    if (o < n) o += (size_t)snprintf(buf + o, n - o, " (avg %.2f) | game jobs queued, no game worker free %.1f %% (avg %.1f queued), queued while a game worker sleeps %.1f %%, platform jobs queued %.1f %%, parked %.1f %% | %llu samples",
                                     avg / sm, 100.0 * (double)c->sat / sm, c->sat ? (double)c->sat_queued / (double)c->sat : 0.0, 100.0 * (double)c->wake_late / sm,
                                     100.0 * (double)c->plat_queued / sm, 100.0 * (double)c->parked / sm, (unsigned long long)c->samples);
    c->t0 = now; c->frames0 = frames;
    memset(c->exec_hist, 0, sizeof c->exec_hist); c->samples = c->sat = c->sat_queued = c->wake_late = c->plat_queued = c->parked = 0;
    return 1;
}

_Atomic uint64_t etr_jobs_lines;   // census lines printed (tests)
typedef struct { const uint8_t *mg; int eff, period_us, window_ms; uint64_t (*now_tick)(void); uint64_t (*frames)(void); _Atomic int *stop; } census_arg;
static uint64_t mono_ms(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000; }
static void *census_thread(void *p) {
    census_arg a = *(census_arg *)p; free(p);
    etr_jobs_census c; memset(&c, 0, sizeof c); etr_jobs_snap s; uint64_t next = 0; char line[1024];
    while (!(a.stop && atomic_load(a.stop))) {
        usleep((useconds_t)a.period_us);
        if (!etr_jobs_snap_read(&s, a.mg)) continue;
        if (c.init) etr_jobs_sample(&c, &s);
        const uint64_t t = mono_ms();
        if (!c.init || t >= next) {
            if (etr_jobs_line(&c, &s, a.now_tick(), 19200000, a.frames ? a.frames() : 0, a.eff, line, sizeof line)) { LOG("%s", line); atomic_fetch_add(&etr_jobs_lines, 1); }
            next = t + (uint64_t)a.window_ms;
        }
    }
    return NULL;
}
int etr_jobs_census_start(const uint8_t *mg, int eff, int period_us, int window_ms, uint64_t (*now_tick)(void), uint64_t (*frames)(void), _Atomic int *stop, pthread_t *out) {
    census_arg *a = malloc(sizeof *a); if (!a) return -1;
    *a = (census_arg){mg, eff, period_us, window_ms, now_tick, frames, stop};
    pthread_t t; if (pthread_create(&t, NULL, census_thread, a)) { free(a); return -1; }
    if (out) *out = t; else pthread_detach(t);
    return 0;
}

// ---------- the host side ----------
uint64_t dm_nvn_frame_count(void) __attribute__((weak));
static uint64_t guest_tick(void) { return guest_ns() * 12 / 625; }   // the 19.2 MHz counter the game's sleep slots use (hle.c cntpct gate)
static uint64_t frames_now(void) { return dm_nvn_frame_count ? dm_nvn_frame_count() : 0; }
static int g_eff = 3;
int dm_etr_job_threads(void) { return g_eff; }

void dm_etr_jobs_patch(module_t *m) {
    char why[256]; const char *jt = getenv("DM_JOB_THREADS"); if (!jt || !*jt) jt = "5 (default)"; const int eff = etr_jobs_effective(getenv("DM_JOB_THREADS"), why, sizeof why);
    const char *jw = getenv("DM_JOB_WATCH");
    if (eff > 3) {
        uintptr_t pg = (uintptr_t)getpagesize(); const uint64_t lo = 0x2d1ba58, hi = 0x2d1be74;
        uintptr_t a0 = (uintptr_t)(m->base + lo) & ~(pg - 1), a1 = (uintptr_t)(m->base + hi + 4);
        if (m->text_end && m->text_end < hi) { LOG("[jobs] DM_JOB_THREADS: main text ends at %#llx: not patched, Switch layout", (unsigned long long)m->text_end); }
        else if (mprotect((void *)a0, a1 - a0, PROT_READ | PROT_WRITE)) LOG("[jobs] DM_JOB_THREADS: mprotect errno %d: not patched, Switch layout", errno);
        else {
            uint64_t bad = 0; const int r = etr_jobs_apply(m->base, m->size, eff, &bad);
            if (mprotect((void *)a0, a1 - a0, PROT_READ | PROT_EXEC)) die("[jobs] RX restore failed: refusing to run non-executable guest text");
            sys_icache_invalidate(m->base + lo, hi + 4 - lo);
            if (r > 0) { g_eff = eff; LOG("[jobs] DM_JOB_THREADS=%s: %s; %d words of the job manager Init patched (main+0x2d1ba58..0x2d1be70)", jt, why, r); }
            else LOG("[jobs] DM_JOB_THREADS=%s: main+%#llx is not the expected build: not patched, Switch layout", jt, (unsigned long long)bad);
        }
        if (jw && atoi(jw) <= 0) LOG("[jobs] note: DM_JOB_WATCH=0 - the job watch is off while the worker layout is changed");
    } else LOG("[jobs] DM_JOB_THREADS=%s: %s", jt, why);
    const char *ce = getenv("DM_JOB_CENSUS");
    if (ce && atoi(ce) > 0) {
        if (m->size < ETR_JOBS_MG_OFF + ETR_JOBS_POOL_OFF + 0xb8) { LOG("[jobs] census: main image %#zx too small, off", m->size); return; }
        if (etr_jobs_census_start(m->base + ETR_JOBS_MG_OFF, g_eff, 1000, 10000, guest_tick, frames_now, NULL, NULL)) LOG("[jobs] census: no thread");
        else LOG("[jobs] census on (DM_JOB_CENSUS=1): 1 ms sampler of the worker pool main+%#llx, line every 10 s", (unsigned long long)(ETR_JOBS_MG_OFF + ETR_JOBS_POOL_OFF));
    }
}
#endif
