// [ETERNAL route B, dup 3.12] The job profiler: which engine jobs take the workers' time (DM_ETR_JOBPROF=1; off by default - a census).
// The source is the job trace ring hle_svc.c already keeps (DM_JOBTRACE, on by default): the executor main+0x2d1ad28 logs Run (fn 6,
// main+0x2d1ad74: x28 = the job record, its function at +0x10) / RunPar (fn 7, main+0x2d1adc4) / RunEnd (fn 9, after the call), the
// workers' Pop (fn 5) and every nn::os semaphore call (fn 0-3: Acquire / TryAcquire / TimedAcquire / Release). A sampler thread reads
// the ring forward every DM_ETR_JOBPROF_US (1000) microseconds, keeps a stack of running jobs per guest thread (Run pushes, RunEnd pops;
// a RunPar has no end event: the next Pop / Run / RunEnd of that thread closes it), and counts one sample per thread into the function
// on top (or "waiting inside a job" after an Acquire until that thread's next event, or idle). A line every 10 s: the jobs that take
// the most, in ms a frame (samples x period / frames), runs a frame, the average phase (ms from MAIN's begin, when the samples fell),
// by the A/B state of DM_ETR_DUP_AB (hle_etr_dup.c). Wall time in a job, not CPU: a worker preempted inside a job still counts.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>
#include "hle_etr_dup.h"

#define RLX memory_order_relaxed

// ---------------------------------------------------------------- names (work/dup-re, the roadmap's notes; main offsets)
static const struct { uint64_t off; const char *n; } k_names[] = {
    {0x326c610, "pre-pass job (RB_Draw_3313f20: our 2.3 loop + recording)"},
    {0x326c720, "shading job (RB_DrawModelSurfaces: our 2.4 loop + recording)"},
    {0x3283510, "view back end (passes, the pre-pass / shading jobs)"},
    {0x331a2b0, "front end of a view (its job graph)"},
    {0x331b780, "front end: tri-cull records setup"},
    {0x331d500, "front end: models (0x331f420 per entity: lists, sort keys, query slots)"},
    {0x331c510, "front end: lights (query results)"},
    {0x331bcb0, "front end: areas"},
    {0x331c1e0, "front end: 0x331c1e0"},
    {0x331e2d0, "front end: final"},
    {0x3323f90, "front end: 0x3323f90"},
    {0x3324240, "front end: 0x3324240"},
    {0x33242d0, "front end: 0x33242d0"},
    {0x33223f0, "LOD (entities)"},
    {0x3322e10, "LOD + contribution cull"},
    {0x32f4ac0, "back end: 0x32f4ac0"},
    {0xd408a8, "the frame job"},
};
const char *etr_jp_name(uint64_t off) {
    for (size_t i = 0; i < sizeof k_names / sizeof k_names[0]; i++) if (k_names[i].off == off) return k_names[i].n;
    return NULL;
}

// ---------------------------------------------------------------- pure part
static etr_jp_thr *thr_of(etr_jp_state *s, uint64_t tp, int make) {
    for (int i = 0; i < s->nthr; i++) if (s->thr[i].tp == tp) return &s->thr[i];
    if (!make || s->nthr >= ETR_JP_THR) { if (make) s->overflow++; return NULL; }
    etr_jp_thr *t = &s->thr[s->nthr++]; memset(t, 0, sizeof *t); t->tp = tp; return t;
}
static void pop_par(etr_jp_thr *t) { while (t->depth > 0 && t->par[t->depth - 1]) t->depth--; }

void etr_jp_feed(etr_jp_state *s, const etr_jp_ev *e, uint64_t (*rd)(uint64_t addr)) {
    s->events++;
    if (!e->tp || e->fn > 15) { s->bad++; return; }
    const int code = (int)e->fn;
    etr_jp_thr *t = thr_of(s, e->tp, code == 6 || code == 7);
    if (!t) return;
    switch (code) {
    case 6: case 7: {   // Run / RunPar: x28 = the record, the function at +0x10
        pop_par(t);
        const uint64_t f = e->x24 ? e->x24 : e->arg ? rd(e->arg + 0x10) : 0;   // [jobs2 3.12] the Run / RunPar hooks store the function at run in x24 (0 = read the record)
        if (!f) s->unknown_fn++;
        if (t->depth < ETR_JP_DEPTH) { t->fn[t->depth] = f; t->par[t->depth] = code == 7; t->depth++; } else s->overflow++;
        t->waiting = 0;
        break;
    }
    case 9:             // RunEnd (the simple job's call returned)
        pop_par(t); if (t->depth > 0) t->depth--; t->waiting = 0; break;
    case 5:             // Pop: the executor is between jobs (an open RunPar has ended)
        pop_par(t); t->waiting = 0; break;
    case 14:            // [jobs2 3.12] Inner (hle_etr_jobs2.c, the wrapper main+0x2d173b0 of jobs made from a declaration): the job just started is decl.fn
        if (t->depth > 0 && e->sem) t->fn[t->depth - 1] = e->sem;
        t->waiting = 0; break;
    case 0: case 2:     // Acquire / TimedAcquire: blocked until this thread's next event
        t->waiting = 1; break;
    default:
        t->waiting = 0; break;
    }
}

static etr_jp_fn *fn_of(etr_jp_fn *tab, uint64_t fn) {
    uint32_t h = (uint32_t)((fn >> 2) * 0x9e3779b97f4a7c15ull >> 53) & (ETR_JP_FN - 1);
    for (int n = 0; n < ETR_JP_FN; n++, h = (h + 1) & (ETR_JP_FN - 1)) {
        if (tab[h].fn == fn) return &tab[h];
        if (!tab[h].fn) { tab[h].fn = fn; return &tab[h]; }
    }
    return NULL;
}

void etr_jp_sample(etr_jp_state *s, int ab, double phase_ms) {
    if (ab < 0 || ab > 1) ab = 0;
    etr_jp_fn *tab = s->fns[ab];
    s->samples[ab]++;
    for (int i = 0; i < s->nthr; i++) {
        etr_jp_thr *t = &s->thr[i];
        if (t->depth <= 0) { t->s_idle++; continue; }
        const uint64_t f = t->fn[t->depth - 1] ? t->fn[t->depth - 1] : 1;   // 1 = a job whose function was not readable
        etr_jp_fn *x = fn_of(tab, f);
        if (!x) { s->overflow++; continue; }
        if (t->waiting) { x->wait++; t->s_wait++; } else { x->samples++; t->s_job++; if (phase_ms >= 0 && phase_ms < s->early_ms) x->early++; }
        if (phase_ms >= 0 && phase_ms < 200) { x->phase_sum += phase_ms; x->phase_n++; }
    }
}

void etr_jp_runs(etr_jp_state *s, int ab, uint64_t fn) { etr_jp_fn *x = fn_of(s->fns[ab < 0 || ab > 1 ? 0 : ab], fn ? fn : 1); if (x) x->runs++; }

int etr_jp_report(const etr_jp_state *s, int ab, double period_ms, double frames, uint64_t base, char *out, size_t cap) {
    if (ab < 0 || ab > 1) ab = 0;
    const etr_jp_fn *tab = s->fns[ab];
    int idx[ETR_JP_TOP], n = 0;
    double tot = 0, totw = 0;
    for (int i = 0; i < ETR_JP_FN; i++) {
        if (!tab[i].fn) continue;
        tot += (double)tab[i].samples; totw += (double)tab[i].wait;
        const uint64_t key = tab[i].samples + tab[i].wait;
        if (!key) continue;
        int k = n < ETR_JP_TOP ? n++ : ETR_JP_TOP;
        if (k == ETR_JP_TOP) { if (tab[idx[ETR_JP_TOP - 1]].samples + tab[idx[ETR_JP_TOP - 1]].wait >= key) continue; k = ETR_JP_TOP - 1; }
        while (k > 0 && tab[idx[k - 1]].samples + tab[idx[k - 1]].wait < key) { idx[k] = idx[k - 1]; k--; }
        idx[k] = i;
    }
    const double f = frames > 0 ? frames : 1, per = period_ms / f;
    int o = snprintf(out, cap, "in jobs %.2f ms a frame (+ waiting inside a job %.2f); top:", tot * per, totw * per);
    for (int r = 0; r < n && o > 0 && (size_t)o < cap; r++) {
        const etr_jp_fn *x = &tab[idx[r]];
        const uint64_t off = x->fn > base ? x->fn - base : x->fn;
        const char *nm = x->fn == 1 ? "(function unreadable)" : etr_jp_name(off);
        o += snprintf(out + o, cap - (size_t)o, "%s main+%#llx%s%s %.2f ms (runs %.1f, phase %.1f)", r ? ";" : "", (unsigned long long)off,
                      nm ? " " : "", nm ? nm : "", (double)x->samples * per, (double)x->runs / f, x->phase_n ? x->phase_sum / (double)x->phase_n : -1.0);
        if (x->wait && o > 0 && (size_t)o < cap) o += snprintf(out + o, cap - (size_t)o, " +wait %.2f", (double)x->wait * per);
    }
    if (s->early_ms > 0 && o > 0 && (size_t)o < cap) {   // the frame's head: which jobs run before the recording starts
        int e[8], ne = 0; double etot = 0;
        for (int i = 0; i < ETR_JP_FN; i++) {
            if (!tab[i].fn || !tab[i].early) continue;
            etot += (double)tab[i].early;
            int k = ne < 8 ? ne++ : 8;
            if (k == 8) { if (tab[e[7]].early >= tab[i].early) continue; k = 7; }
            while (k > 0 && tab[e[k - 1]].early < tab[i].early) { e[k] = e[k - 1]; k--; }
            e[k] = i;
        }
        o += snprintf(out + o, cap - (size_t)o, " | in the first %.1f ms of the frame %.2f ms of jobs:", s->early_ms, etot * per);
        for (int r = 0; r < ne && o > 0 && (size_t)o < cap; r++) {
            const etr_jp_fn *x = &tab[e[r]]; const uint64_t off = x->fn > base ? x->fn - base : x->fn;
            o += snprintf(out + o, cap - (size_t)o, "%s main+%#llx %.2f", r ? "," : "", (unsigned long long)off, (double)x->early * per);
        }
    }
    return o;
}

// pure: read the ring's new events since *last (wrap: entries = a power of two; an overrun > entries - 4096 drops the stacks, counts lost)
uint64_t etr_jp_pump(etr_jp_state *s, const void *ring, uint64_t n_ent, uint64_t *last, int ab, uint64_t (*rd)(uint64_t addr)) {
    const _Atomic uint64_t *pidx = (const _Atomic uint64_t *)ring;
    const etr_jp_ev *ev = (const etr_jp_ev *)(const void *)((const uint8_t *)ring + 64);
    uint64_t idx = atomic_load_explicit(pidx, memory_order_acquire); const uint64_t from = *last;
    idx = idx > 32 ? idx - 32 : 0;   // the newest entries may still be being written
    if (idx < from) return 0;
    if (idx - *last > n_ent - 4096) { s->lost += idx - *last; *last = idx; for (int i = 0; i < s->nthr; i++) { s->thr[i].depth = 0; s->thr[i].waiting = 0; } return 0; }
    for (; *last < idx; (*last)++) {
        etr_jp_ev e; memcpy(&e, &ev[*last & (n_ent - 1)], sizeof e);
        etr_jp_feed(s, &e, rd);
        if ((e.fn == 6 || e.fn == 7 || e.fn == 14) && e.tp) {   // ([jobs2] 14: the wrapped job's own function counts a run too)
            for (int i = 0; i < s->nthr; i++) if (s->thr[i].tp == e.tp) { if (s->thr[i].depth > 0) etr_jp_runs(s, ab, s->thr[i].fn[s->thr[i].depth - 1]); break; }
        }
    }
    return idx - from;
}

// ---------------------------------------------------------------- live part
const void *dm_jobtrace_ring(uint64_t *entries) __attribute__((weak));   // hle_svc.c: {u64 idx; u64 pad[7]; ev[entries]}
uint64_t etr_vkn_frame_cpu_t0(uint64_t *ep) __attribute__((weak));
static uint64_t g_base;
static etr_jp_state *g_s;
// The ring entry is reserved (ldadd) before it is written: a torn entry can pair a Run's code with another event's argument. The
// record's function is read only from a page this thread proved mapped once (process_vm_readv on itself fails with EFAULT instead of
// faulting; the job pool is never unmapped): a table of proven pages, one reader (this thread).
enum { OKP_N = 1 << 15 };
static uint64_t g_okp[OKP_N];
static int page_ok(uint64_t a) {
    const uint64_t pg = (a >> 12) + 1; uint32_t h = (uint32_t)(pg * 0x9e3779b97f4a7c15ull >> 49) & (OKP_N - 1);
    for (int n = 0; n < 64; n++, h = (h + 1) & (OKP_N - 1)) { if (g_okp[h] == pg) return 1; if (!g_okp[h]) break; }
    uint64_t v = 0; struct iovec lo = {&v, 8}, rm = {(void *)(uintptr_t)a, 8};
    if (syscall(SYS_process_vm_readv, (long)getpid(), &lo, 1L, &rm, 1L, 0L) != 8) return 0;
    for (int n = 0; n < 64; n++, h = (h + 1) & (OKP_N - 1)) if (!g_okp[h]) { g_okp[h] = pg; break; }
    return 1;
}
static uint64_t rd_guest(uint64_t a) {
    if (a < 0x10000 || (a & 7) || a >> 48) return 0;
    if (!page_ok(a)) return 0;
    return *(volatile const uint64_t *)(uintptr_t)a;   // a job record of the worker pool
}
static uint64_t mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }

static void *jp_thread(void *arg) {
    const int us = (int)(intptr_t)arg;
    uint64_t n_ent = 0; const uint8_t *ring = (const uint8_t *)dm_jobtrace_ring(&n_ent);
    uint64_t last = atomic_load_explicit((const _Atomic uint64_t *)(const void *)ring, memory_order_acquire), t_line = mono_ns(), ep0 = 0;
    if (etr_vkn_frame_cpu_t0) etr_vkn_frame_cpu_t0(&ep0);
    uint64_t ep_ab[2] = {0, 0}, ep_prev = ep0; int ab_prev = etr_dup_ab_state() > 0;
    static char line[8192];
    for (;;) {
        struct timespec ts = {0, (long)us * 1000}; nanosleep(&ts, NULL);
        const int ab = etr_dup_ab_state() > 0;
        etr_jp_pump(g_s, ring, n_ent, &last, ab, rd_guest);
        uint64_t ep = 0; const uint64_t t0 = etr_vkn_frame_cpu_t0 ? etr_vkn_frame_cpu_t0(&ep) : 0, now = mono_ns();
        if (ep != ep_prev) { ep_ab[ab_prev] += ep - ep_prev; ep_prev = ep; }
        ab_prev = ab;
        etr_jp_sample(g_s, ab, t0 && now > t0 ? (double)(now - t0) / 1e6 : -1.0);
        if (now - t_line < 10000000000ull) continue;
        for (int a = 0; a < 2; a++) {
            if (!g_s->samples[a]) continue;
            etr_jp_report(g_s, a, (double)us / 1000.0, (double)ep_ab[a], g_base, line, sizeof line);
            LOG("[dup] jobprof/10s [dup 3.12] (DM_ETR_JOBPROF, %d us; A/B state %s): frames %llu, samples %llu, threads %d; %s",
                us, etr_dup_ab_state() < 0 ? "none" : a ? "OLD" : "NEW", (unsigned long long)ep_ab[a], (unsigned long long)g_s->samples[a], g_s->nthr, line);
        }
        {   // the threads: share of samples in a job / waiting in one / outside jobs
            int o = 0; line[0] = 0;
            for (int i = 0; i < g_s->nthr && o < (int)sizeof line - 96; i++) {
                const etr_jp_thr *t = &g_s->thr[i]; const double all = (double)(t->s_job + t->s_wait + t->s_idle);
                if (all > 0) o += snprintf(line + o, sizeof line - (size_t)o, "%s tp ..%05llx %.0f/%.0f/%.0f %%", i ? ";" : "", (unsigned long long)(t->tp & 0xfffff),
                                           100.0 * (double)t->s_job / all, 100.0 * (double)t->s_wait / all, 100.0 * (double)t->s_idle / all);
            }
            LOG("[dup] jobprof/10s threads (in a job / waiting in one / outside jobs):%s; ring events %llu, bad %llu, lost %llu, unreadable job %llu, table full %llu",
                line, (unsigned long long)g_s->events, (unsigned long long)g_s->bad, (unsigned long long)g_s->lost, (unsigned long long)g_s->unknown_fn, (unsigned long long)g_s->overflow);
        }
        memset(g_s->fns, 0, sizeof g_s->fns); g_s->samples[0] = g_s->samples[1] = 0; ep_ab[0] = ep_ab[1] = 0;   // (early_ms stays)
        g_s->events = g_s->bad = g_s->lost = g_s->unknown_fn = g_s->overflow = 0;
        for (int i = 0; i < g_s->nthr; i++) g_s->thr[i].s_job = g_s->thr[i].s_wait = g_s->thr[i].s_idle = 0;
        t_line = now;
    }
    return NULL;
}

int etr_jobprof_start(uint64_t base) {
    const char *e = getenv("DM_ETR_JOBPROF");
    const int on = e && *e ? atoi(e) : 0;
    if (!on) return 0;
    uint64_t n = 0;
    if (!dm_jobtrace_ring || !dm_jobtrace_ring(&n) || !n || (n & (n - 1))) {
        LOG("[dup] jobprof [dup 3.12]: DM_ETR_JOBPROF=%d but no job trace ring (DM_JOBTRACE=0?): off", on); return -1;
    }
    const char *pe = getenv("DM_ETR_JOBPROF_US"); int us = pe && *pe ? atoi(pe) : 1000; if (us < 200 || us > 20000) us = 1000;
    g_base = base; g_s = calloc(1, sizeof *g_s);
    if (!g_s) return -1;
    { const char *ee = getenv("DM_ETR_JOBPROF_EARLY_MS"); g_s->early_ms = ee && *ee ? atof(ee) : 6.5; }
    pthread_t t;
    if (pthread_create(&t, NULL, jp_thread, (void *)(intptr_t)us)) { LOG("[dup] jobprof: no thread"); return -1; }
    pthread_detach(t);
    LOG("[dup] jobprof [dup 3.12]: DM_ETR_JOBPROF=%d: the job trace ring (%llu events) sampled every %d us; a line every 10 s "
        "(the jobs that take the workers' time, ms a frame, by A/B state)", on, (unsigned long long)n, us);
    return 0;
}
#endif
