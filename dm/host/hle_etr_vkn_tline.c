// [ETERNAL route B, ovl 27.11] The frame timeline: hle_etr_vkn_tline.h. DM_VK_NATIVE_TIMELINE=1 only (default 0); off, every hook is one
// predictable branch (etr_tl_on). A ring of 8 frame records; the writers (recording threads, the end job, the queue, the presenter) store
// relaxed atomics into the record of the frame being recorded; a frame is finalised 3 frames later (its GPU work finished by then: the
// engine's ring wait) into the 10 s window. Lock order: g_mu (finalise, window) may call vkn_mtf (stamps); the vkn_mtf hook never takes g_mu.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include "hle_etr_vkn_tline.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define LD(p) __atomic_load_n((p), __ATOMIC_RELAXED)
#define STO(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)
#define ADD(p, v) __atomic_add_fetch((p), (v), __ATOMIC_RELAXED)
#pragma weak vkn_mtf_stamps_take
uint64_t vkn_now_ns(void);
// [Р7 2.12] hle_thread.c (weak: the host test links this file alone): a site's module name, every guest thread's CPU / run-queue time
const char *dm_thread_site_mod(uint64_t site) __attribute__((weak));
int dm_thread_cpu_snap(uint32_t *handle, char (*name)[16], uint64_t *run_ns, uint64_t *rq_ns, int cap) __attribute__((weak));

enum { FR = 8, SUB = 6, NC = ETR_TL_CTX, TH = ETR_TL_TH, WN = ETR_TL_W_N, SAMPLE = 8 };
static const uint64_t BUSY_GAP = 300000;   // sampled stamps closer than this = the thread was recording in between
typedef struct { uint64_t cpu, last, n, cause, gb, ge, gc; } tl_sub;   // gb / ge: raw GPU ns (0 = no stamp); [gidle 3.12] gc: the CP reached it (raw, 0 = none)
typedef struct {
    uint64_t id, t0, beg[NC], end[NC], que[NC], last[NC], ser_lo, ser_hi;
    uint64_t qf, gate, sig, penq, pret, pcall, pdone, pser;
    uint64_t sync_last;   // [gidle 3.12] the last SyncWait end (any thread) while this frame was the current one
    uint64_t thf[TH], thl[TH], thb[TH], thw[TH][WN];
    uint64_t mth1, gw[WN];   // [Р7] the frame thread (th + 1: it began MAIN) and its waits after the frame's QueueFlush
    uint64_t nsub; tl_sub sub[SUB];
    uint64_t fin;
} tl_fr;
static tl_fr g_fr[FR];
static _Atomic uint64_t g_cur;   // the id of the frame being recorded (1-based; 0 = none yet)
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
int etr_tl_on;
static _Atomic int g_nth; static char g_thname[TH][16];
static __thread int t_th = -1; static __thread uint32_t t_cnt; static __thread uint64_t t_prev, t_prev_id, t_first_id;
static _Atomic uint64_t g_pc_ser, g_pc_t, g_pd_t;   // the last presenter call (its serial, call / done times)
// the window (under g_mu)
typedef struct { double s, mx; uint64_t n; } acc;
static struct {
    uint64_t frames, dropped;
    acc period, rec_end, last_cmd, end_first, end_last, qflush, gate, signal, pres_enter, pres_ret, pres_block, pres_call, pres_done;
    acc s1_cpu, s1_gb, s1_ge, s2_cpu, s2_gb, s2_ge, gpu_busy, gpu_span, gpu_idle_before, gpu_lat, overlap_next, wait_total;
    acc tail_idle, sig_vs_gpu, tail_lat;   // [pres 27.11]
    // [gidle 3.12] DM_VK_NATIVE_GPUIDLE: the GPU between the end of a frame and the begin of the next one, cut into its parts (ms), how often
    acc gi_gap, gi_pwait, gi_pwait_cpu, gi_pdrain, gi_pwork, gi_hwait, gi_hwait_cpu, gi_hwait_kern, gi_hdrain, gi_other, gi_hlat, gi_plat;
    uint64_t gi_frames, gi_late, gi_nopres, gi_multi, gi_nocp, gi_hist[ETR_TL_GI_HIST];
    struct { double s, ss, mn; uint64_t n; } gi_trig[ETR_TL_GI_TRIG];   // [gidle 3.12] the next MAIN begin after: the present's return, the last SyncWait, the GPU start, QueueFlush
    acc gap, gapw[WN], gap_run; int mth;   // [Р7]
    acc thf[TH], thl[TH], thb[TH], thw[TH][WN];
    acc cb[NC], cl[NC], ce[NC];
} W;
static int64_t g_off_cur = INT64_MIN, g_off_prev = INT64_MIN;   // GPU ns -> CPU ns (under g_mu)
// [gidle 3.12] DM_VK_NATIVE_GPUIDLE: on; the offset by the command processor's arrival (a tighter bound: the CP cannot reach a submit before its
// vkQueueSubmit; route B's submits and the presenter's), the presents' GPU stamps (raw GPU ns, a ring), the last finalised frame's GPU end (raw)
static int g_gi;
static int64_t g_offc_cur = INT64_MIN, g_offc_prev = INT64_MIN;
enum { PR = 32 };
typedef struct { uint64_t n, cpu, cp, beg, end; } tl_pres;
static tl_pres g_pr[PR]; static uint64_t g_npr;
static uint64_t g_gi_prev_end, g_gi_prev_id;
void dm_vk_present_gidle(int on) __attribute__((weak));                      // android/vulkan_present.cpp
int dm_vk_present_gidle_take(uint64_t *out, int cap) __attribute__((weak));
int dm_vk_gpu_clock_offset(int64_t *cpu_minus_gpu_ns, uint64_t *dev_ns) __attribute__((weak));   // (VK_KHR_calibrated_timestamps)
int dm_vk_present_gidle_cpu(double ms[7]) __attribute__((weak));   // the presents' CPU phases since the last call
static int64_t g_offk = INT64_MIN; static uint64_t g_offk_t, g_offk_dev;   // the calibrated offset (CPU = GPU + it), when, its deviation
void etr_tl_set_clock_offset(int64_t cpu_minus_gpu_ns) { g_offk = cpu_minus_gpu_ns; g_offk_t = vkn_now_ns(); }   // (tests)
static uint64_t g_prev_ge, g_prev_id;   // the last finalised frame's GPU end (CPU ns)

static void ac(acc *a, double v) { a->s += v; if (!a->n || v > a->mx) a->mx = v; a->n++; }
static int th_idx(void) {
    if (t_th >= 0) return t_th;
    int i = atomic_fetch_add(&g_nth, 1);
    if (i >= TH) i = TH - 1;   // (the 8th and later share the last row)
    else { char nm[16] = {0}; prctl(PR_GET_NAME, nm, 0, 0, 0); pthread_mutex_lock(&g_mu); memcpy(g_thname[i], nm, sizeof nm); g_thname[i][15] = 0; pthread_mutex_unlock(&g_mu); }
    t_th = i; return i;
}
static tl_fr *cur_fr(uint64_t *id) { const uint64_t c = atomic_load_explicit(&g_cur, memory_order_acquire); if (id) *id = c; return c ? &g_fr[c % FR] : NULL; }
static tl_fr *fr_of(uint64_t id) { tl_fr *f = &g_fr[id % FR]; return id && LD(&f->id) == id ? f : NULL; }

void etr_tl_install(int on) { etr_tl_on = on != 0; }

// ---- [gidle 3.12] the GPU between two frames (under g_mu; raw GPU ns): [the previous frame's GPU end, this frame's head begin] cut in order:
//   pwait  before the present (RCAS + blit / copy of the previous frame) reached the command processor - of it pwait_cpu: its vkQueueSubmit
//          came after the GPU was free (the presenter late on the CPU); the rest: held by the kernel (the acquire semaphore's fence) / the driver
//   pdrain the present's own wait for the work before it (its BOTTOM_OF_PIPE stamp after its CP arrival)
//   pwork  the present's GPU work (this is work, not idle)
//   hwait  before this frame's head reached the command processor - of it hwait_cpu: its vkQueueSubmit came after the GPU was free (the
//          recording late), hwait_kern: submitted in time, the CP reached it later (the driver / kernel / another process on the GPU)
//   hdrain the head's begin stamp after its CP arrival (the work before still running)
// The CPU times go to the GPU clock by the CP offset (the window's tightest "the CP did not reach a submit before its vkQueueSubmit").
// Frames whose head carries no CP stamp count the whole wait as hwait (gi_nocp). hlat / plat: the CP after the vkQueueSubmit of a head /
// present submitted while the GPU was free (the submit latency to an idle GPU). ----
static const double GI_EDGE[ETR_TL_GI_HIST - 1] = {0.1, 0.25, 0.5, 1.0, 2.0};
static double nsd(uint64_t a, uint64_t b) { return a > b ? (double)(a - b) / 1e6 : 0.0; }   // max(a - b, 0) in ms
static void gi_frame_locked(uint64_t id, const tl_sub *s, uint32_t ns, int64_t off_gb) {
    uint64_t end = 0, head = 0; int hi = -1;
    for (uint32_t i = 0; i < ns; i++) { if (s[i].ge > end) end = s[i].ge; if (s[i].ge && (hi < 0 || s[i].cpu < s[hi].cpu)) hi = (int)i; }
    const uint64_t prev = g_gi_prev_end; const int have = g_gi_prev_id + 1 == id && prev && hi >= 0;
    if (hi < 0) { g_gi_prev_id = 0; g_gi_prev_end = 0; return; }
    g_gi_prev_end = end; g_gi_prev_id = id;
    if (!have) return;
    head = s[hi].gb;
    if (head <= prev) {   // (no gap: every part 0, so the parts' averages stay over the same frames)
        acc *z[] = {&W.gi_gap, &W.gi_pwait, &W.gi_pwait_cpu, &W.gi_pdrain, &W.gi_pwork, &W.gi_hwait, &W.gi_hwait_cpu, &W.gi_hwait_kern, &W.gi_hdrain, &W.gi_other};
        for (size_t k = 0; k < sizeof z / sizeof z[0]; k++) ac(z[k], 0.0);
        W.gi_frames++; W.gi_hist[0]++; return;
    }
    const int64_t offc = g_offk != INT64_MIN ? g_offk : g_offc_cur != INT64_MIN ? g_offc_cur : g_offc_prev != INT64_MIN ? g_offc_prev : off_gb;   // calibrated first
    const int haveoff = offc != INT64_MIN;
    uint64_t pcp = 0, pbeg = 0, pend = 0, pcpu = 0; int np = 0;
    for (uint32_t k = 0; k < PR; k++) {   // the presents that finished between the two frames
        const tl_pres *p = &g_pr[k];
        if (!p->n || p->end <= prev || p->end > head) continue;
        np++;
        if (!pcp || p->cp < pcp) { pcp = p->cp; pcpu = p->cpu; }
        if (!pbeg || p->beg < pbeg) pbeg = p->beg;
        if (p->end > pend) pend = p->end;
    }
    const double gap = nsd(head, prev);
    double pwait = 0, pwait_cpu = 0, pdrain = 0, pwork = 0;
    uint64_t free1 = prev;
    if (np) {
        const uint64_t cpa = pcp > prev ? pcp : prev, b = pbeg > cpa ? pbeg : cpa;
        pwait = nsd(cpa, prev); pdrain = nsd(b, cpa); pwork = nsd(pend, b); free1 = pend > prev ? pend : prev;
        if (haveoff && pcpu) {
            const uint64_t pg = (uint64_t)((int64_t)pcpu - offc);
            const double late = nsd(pg, prev); pwait_cpu = late < pwait ? late : pwait;
            if (pg >= prev && pcp >= pg) ac(&W.gi_plat, (double)(pcp - pg) / 1e6);
        }
        if (np > 1) W.gi_multi++;
    } else W.gi_nopres++;
    const uint64_t gc = s[hi].gc && s[hi].gc <= head ? s[hi].gc : head;
    if (!s[hi].gc) W.gi_nocp++;
    const uint64_t cha = gc > free1 ? gc : free1;
    const double hwait = nsd(cha, free1), hdrain = nsd(head, cha);
    double hwait_cpu = 0;
    if (haveoff) {
        const uint64_t hg = (uint64_t)((int64_t)s[hi].cpu - offc);
        const double late = nsd(hg, free1); hwait_cpu = late < hwait ? late : hwait;
        if (hg >= free1 && s[hi].gc && gc >= hg) ac(&W.gi_hlat, (double)(gc - hg) / 1e6);
    }
    W.gi_frames++;
    ac(&W.gi_gap, gap); ac(&W.gi_pwait, pwait); ac(&W.gi_pwait_cpu, pwait_cpu); ac(&W.gi_pdrain, pdrain); ac(&W.gi_pwork, pwork);
    ac(&W.gi_hwait, hwait); ac(&W.gi_hwait_cpu, hwait_cpu); ac(&W.gi_hwait_kern, hwait - hwait_cpu); ac(&W.gi_hdrain, hdrain);
    const double other = gap - (pwait + pdrain + pwork + hwait + hdrain); ac(&W.gi_other, other > 0 ? other : 0.0);
    if (hwait_cpu > 0.05) W.gi_late++;
    int h = 0; while (h < ETR_TL_GI_HIST - 1 && gap >= GI_EDGE[h]) h++;
    W.gi_hist[h]++;
}
void etr_tl_feed_present(uint64_t n, uint64_t cpu_ns, uint64_t cp_ns, uint64_t beg_ns, uint64_t end_ns) {   // (under g_mu from the pull; the tests call it alone)
    if (!n || end_ns < beg_ns) return;
    tl_pres *p = &g_pr[g_npr++ % PR]; p->n = n; p->cpu = cpu_ns; p->cp = cp_ns; p->beg = beg_ns; p->end = end_ns;
    if (cp_ns && cpu_ns) { const int64_t d = (int64_t)cpu_ns - (int64_t)cp_ns; if (g_offc_cur == INT64_MIN || d > g_offc_cur) g_offc_cur = d; }
}
void etr_tl_gidle_install(int on) {
    g_gi = on != 0;
    if (dm_vk_present_gidle) dm_vk_present_gidle(g_gi);
}

// ---- finalise (under g_mu) ----
static double ms(uint64_t t, uint64_t t0) { return ((double)(int64_t)(t - t0)) / 1e6; }
static void finalize_locked(tl_fr *f) {
    if (LD(&f->fin)) return;
    STO(&f->fin, 1);
    const uint64_t id = LD(&f->id), t0 = LD(&f->t0);
    if (!t0) return;
    const tl_fr *n1 = fr_of(id + 1);
    W.frames++;
    if (n1 && LD(&n1->t0) > t0) ac(&W.period, ms(LD(&n1->t0), t0));
    uint64_t re = 0, lc = 0, e0 = 0, e1 = 0, wt = 0;
    for (int t = 0; t < TH; t++) {
        const uint64_t a = LD(&f->thf[t]), b = LD(&f->thl[t]);
        if (a) { ac(&W.thf[t], ms(a, t0)); ac(&W.thl[t], ms(b, t0)); ac(&W.thb[t], LD(&f->thb[t]) / 1e6); if (b > re) re = b; }
        for (int k = 0; k < WN; k++) { const uint64_t w = LD(&f->thw[t][k]); if (w) { ac(&W.thw[t][k], w / 1e6); wt += w; } }
    }
    for (int c = 0; c < NC; c++) {
        const uint64_t b = LD(&f->beg[c]), l = LD(&f->last[c]), e = LD(&f->end[c]);
        if (b) ac(&W.cb[c], ms(b, t0));
        if (l) { ac(&W.cl[c], ms(l, t0)); if (l > lc) lc = l; }
        if (e) { ac(&W.ce[c], ms(e, t0)); if (!e0 || e < e0) e0 = e; if (e > e1) e1 = e; }
    }
    if (re) ac(&W.rec_end, ms(re, t0));
    if (lc) ac(&W.last_cmd, ms(lc, t0));
    if (e0) { ac(&W.end_first, ms(e0, t0)); ac(&W.end_last, ms(e1, t0)); }
    ac(&W.wait_total, wt / 1e6);
    const uint64_t qf = LD(&f->qf), gt = LD(&f->gate), sg = LD(&f->sig), pe = LD(&f->penq), pr = LD(&f->pret), pc = LD(&f->pcall), pd = LD(&f->pdone);
    if (qf) ac(&W.qflush, ms(qf, t0));
    if (gt) ac(&W.gate, ms(gt, t0));
    if (sg) ac(&W.signal, ms(sg, t0));
    if (pe) { ac(&W.pres_enter, ms(pe, t0)); if (pr) { ac(&W.pres_ret, ms(pr, t0)); ac(&W.pres_block, (double)(pr - pe) / 1e6); } }
    if (pc) ac(&W.pres_call, ms(pc, t0));
    if (pd) ac(&W.pres_done, ms(pd, t0));
    {   // [Р7] the gap of the frame thread: its QueueFlush .. the next frame's begin
        const uint64_t m1 = LD(&f->mth1), n0 = n1 ? LD(&n1->t0) : 0;
        if (m1 && qf && n0 > qf) {
            const double g = (double)(n0 - qf) / 1e6; double wsum = 0;
            ac(&W.gap, g); W.mth = (int)m1 - 1;
            for (int k = 0; k < WN; k++) { const double w = LD(&f->gw[k]) / 1e6; ac(&W.gapw[k], w); wsum += w; }
            ac(&W.gap_run, g > wsum ? g - wsum : 0.0);
        }
    }
    // submits in CPU order; the GPU on the CPU clock by the window's bound
    uint32_t ns = (uint32_t)LD(&f->nsub); if (ns > SUB) ns = SUB;
    tl_sub s[SUB]; for (uint32_t i = 0; i < ns; i++) { s[i].cpu = LD(&f->sub[i].cpu); s[i].last = LD(&f->sub[i].last); s[i].gb = LD(&f->sub[i].gb); s[i].ge = LD(&f->sub[i].ge); s[i].cause = LD(&f->sub[i].cause); s[i].gc = LD(&f->sub[i].gc); }
    for (uint32_t i = 1; i < ns; i++) for (uint32_t j = i; j > 0 && s[j].cpu < s[j - 1].cpu; j--) { const tl_sub x = s[j]; s[j] = s[j - 1]; s[j - 1] = x; }
    const int64_t off = g_off_cur != INT64_MIN ? g_off_cur : g_off_prev;
    uint64_t gmin = 0, gmax = 0, busy = 0, ov = 0; int ng = 0;
    const uint64_t n1t0 = n1 ? LD(&n1->t0) : 0; uint64_t n1re = 0;
    if (n1) for (int t = 0; t < TH; t++) { const uint64_t b = LD(&n1->thl[t]); if (b > n1re) n1re = b; }
    for (uint32_t i = 0; i < ns; i++) {
        if (i < 2) ac(i ? &W.s2_cpu : &W.s1_cpu, ms(s[i].cpu, t0));
        if (!s[i].ge || off == INT64_MIN) continue;
        const uint64_t gb = (uint64_t)((int64_t)s[i].gb + off), ge = (uint64_t)((int64_t)s[i].ge + off);
        if (i < 2) { ac(i ? &W.s2_gb : &W.s1_gb, ms(gb, t0)); ac(i ? &W.s2_ge : &W.s1_ge, ms(ge, t0)); }
        if (i == 0) ac(&W.gpu_lat, (double)(int64_t)(gb - s[i].cpu) / 1e6);
        if (!ng || gb < gmin) gmin = gb;
        if (ge > gmax) gmax = ge;
        busy += ge - gb; ng++;
        if (n1t0 && n1re > n1t0) { const uint64_t a = gb > n1t0 ? gb : n1t0, b = ge < n1re ? ge : n1re; if (b > a) ov += b - a; }
    }
    if (ns >= 2 && s[0].ge && s[1].ge && off != INT64_MIN) {   // [pres 27.11] the gated tail: who made the GPU wait before END_FRAME
        const uint64_t ge0 = (uint64_t)((int64_t)s[0].ge + off), gb1 = (uint64_t)((int64_t)s[1].gb + off), ge1 = (uint64_t)((int64_t)s[1].ge + off);
        if (s[1].cause & VKN_MTF_TL_CAUSE_GPU_TAIL) {   // submitted with the head: the GPU reached it at its top stamp and waited there for the signal
            double w = sg > gb1 ? (double)(sg - gb1) / 1e6 : 0.0; const double cap = ge1 > gb1 ? (double)(ge1 - gb1) / 1e6 : 0.0;
            ac(&W.tail_idle, w < cap ? w : cap);
        } else if ((s[1].cause & 0xffff) == VKN_MTF_C_POKE) {   // the CPU gate: its own vkQueueSubmit at the signal
            ac(&W.tail_idle, gb1 > ge0 ? (double)(gb1 - ge0) / 1e6 : 0.0);
            if (sg) ac(&W.tail_lat, (double)(int64_t)(s[1].cpu - sg) / 1e6);
        }
        if (sg) ac(&W.sig_vs_gpu, (double)(int64_t)(sg - ge0) / 1e6);
    }
    if (g_gi) {   // [gidle 3.12]
        gi_frame_locked(id, s, ns, off);
        if (n1t0 > t0) {   // what the next frame's begin follows: its distance from each candidate (the trigger has the smallest spread)
            const int64_t ok = g_offk != INT64_MIN ? g_offk : g_offc_cur != INT64_MIN ? g_offc_cur : g_offc_prev != INT64_MIN ? g_offc_prev : off;
            uint64_t c[ETR_TL_GI_TRIG] = {LD(&f->pret), LD(&f->sync_last), 0, qf};
            if (ns && s[0].gb && ok != INT64_MIN) c[2] = (uint64_t)((int64_t)s[0].gb + ok);
            for (int k = 0; k < ETR_TL_GI_TRIG; k++) if (c[k] && c[k] <= n1t0) {
                const double d = (double)(n1t0 - c[k]) / 1e6;
                W.gi_trig[k].s += d; W.gi_trig[k].ss += d * d; if (!W.gi_trig[k].n || d < W.gi_trig[k].mn) W.gi_trig[k].mn = d; W.gi_trig[k].n++;
            }
        }
    }
    if (ng) {
        ac(&W.gpu_busy, busy / 1e6); ac(&W.gpu_span, (double)(gmax - gmin) / 1e6);
        if (g_prev_id + 1 == id && g_prev_ge) ac(&W.gpu_idle_before, (double)(int64_t)(gmin - g_prev_ge) / 1e6);
        if (n1t0) ac(&W.overlap_next, ov / 1e6);
        g_prev_ge = gmax; g_prev_id = id;
    }
}
static void pull_locked(void) {
    if (g_gi && dm_vk_gpu_clock_offset) {   // [gidle 3.12] the calibrated clock, once a second
        const uint64_t t = vkn_now_ns(); int64_t o; uint64_t dev = 0;
        if (t - g_offk_t > 1000000000ull && dm_vk_gpu_clock_offset(&o, &dev)) { g_offk = o; g_offk_dev = dev; g_offk_t = t; }
    }
    if (g_gi && dm_vk_present_gidle_take) {   // [gidle 3.12] the presents' stamps first (a frame is finalised 3 frames later: its presents are in)
        uint64_t pv[5 * 16]; int n;
        while ((n = dm_vk_present_gidle_take(pv, 16)) > 0) for (int i = 0; i < n; i++) etr_tl_feed_present(pv[5 * i], pv[5 * i + 1], pv[5 * i + 2], pv[5 * i + 3], pv[5 * i + 4]);
    }
    if (!vkn_mtf_stamps_take) return;
    vkn_mtf_stamp st[32]; int n;
    while ((n = vkn_mtf_stamps_take(st, 32)) > 0) for (int i = 0; i < n; i++) etr_tl_feed_stamp(&st[i]);
}
static void finalize_due_locked(uint64_t cur) {
    for (int i = 0; i < FR; i++) { tl_fr *f = &g_fr[i]; const uint64_t id = LD(&f->id); if (id && id + 3 <= cur && !LD(&f->fin)) finalize_locked(f); }
}
void etr_tl_feed_stamp(const vkn_mtf_stamp *s) {   // (under g_mu from the census / frame start; the tests call it alone)
    const int64_t d = (int64_t)s->cpu_ns - (int64_t)s->gpu_begin_ns;
    if (g_off_cur == INT64_MIN || d > g_off_cur) g_off_cur = d;
    if (s->gpu_cp_ns) { const int64_t dc = (int64_t)s->cpu_ns - (int64_t)s->gpu_cp_ns; if (g_offc_cur == INT64_MIN || dc > g_offc_cur) g_offc_cur = dc; }   // [gidle 3.12]
    for (int i = 0; i < FR; i++) {
        tl_fr *f = &g_fr[i]; uint32_t ns = (uint32_t)LD(&f->nsub); if (ns > SUB) ns = SUB;
        for (uint32_t j = 0; j < ns; j++) if (LD(&f->sub[j].last) == s->last && !LD(&f->sub[j].ge)) { STO(&f->sub[j].gb, s->gpu_begin_ns); STO(&f->sub[j].ge, s->gpu_end_ns); STO(&f->sub[j].gc, s->gpu_cp_ns); return; }
    }
}

// ---- writers ----
void etr_tl_begin_at(int ctx, uint64_t t_enter, uint64_t t_exit) {
    if (!etr_tl_on || ctx < 0 || ctx >= NC) return;
    const int th = th_idx();
    if (ctx == 0) {   // a new frame
        const uint64_t id = atomic_load(&g_cur) + 1;
        tl_fr *f = &g_fr[id % FR];
        pthread_mutex_lock(&g_mu);
        pull_locked();
        if (LD(&f->id) && !LD(&f->fin)) { finalize_locked(f); W.dropped++; }
        uint64_t *w = (uint64_t *)f; for (size_t i = 0; i < sizeof *f / sizeof *w; i++) STO(&w[i], 0);
        STO(&f->id, id); STO(&f->t0, t_enter);
        atomic_store_explicit(&g_cur, id, memory_order_release);
        finalize_due_locked(id);
        pthread_mutex_unlock(&g_mu);
    }
    uint64_t id; tl_fr *f = cur_fr(&id); if (!f) return;
    if (ctx == 0) STO(&f->mth1, (uint64_t)th + 1);   // [Р7]
    STO(&f->beg[ctx], t_enter);
    if (t_exit > t_enter) ADD(&f->thw[th][ETR_TL_W_BEGIN], t_exit - t_enter);
}
void etr_tl_end_at(int ctx, uint64_t t) { if (!etr_tl_on || ctx < 0 || ctx >= NC) return; tl_fr *f = cur_fr(NULL); if (f) STO(&f->end[ctx], t); }
void etr_tl_queue_at(int ctx, uint64_t serial, uint64_t t) {
    if (!etr_tl_on || ctx < 0 || ctx >= NC || !serial) return;
    tl_fr *f = cur_fr(NULL); if (!f) return;
    STO(&f->que[ctx], t);
    if (!LD(&f->ser_lo) || serial < LD(&f->ser_lo)) STO(&f->ser_lo, serial);
    if (serial > LD(&f->ser_hi)) STO(&f->ser_hi, serial);
}
void etr_tl_gate_at(uint64_t t) { if (!etr_tl_on) return; tl_fr *f = cur_fr(NULL); if (f) STO(&f->gate, t); }
void etr_tl_signal_at(uint64_t t) {
    if (!etr_tl_on) return;
    uint64_t id; cur_fr(&id);
    for (uint64_t k = 0; k < 2 && id > k; k++) { tl_fr *f = fr_of(id - k); if (f && LD(&f->gate) && !LD(&f->sig) && t >= LD(&f->gate)) { STO(&f->sig, t); return; } }
}
static void gap_add(tl_fr *f, int th, int kind, uint64_t t0, uint64_t t1) {   // [Р7] a wait of the frame thread after the frame's QueueFlush
    const uint64_t m1 = LD(&f->mth1), qf = LD(&f->qf);
    if (!m1 || (uint64_t)th + 1 != m1 || !qf || t1 <= qf) return;
    ADD(&f->gw[kind], t1 - (t0 > qf ? t0 : qf));
}
void etr_tl_wait_at(int kind, uint64_t t0, uint64_t t1) {
    if (!etr_tl_on || kind < 0 || kind >= WN) return;
    const int th = th_idx(); tl_fr *f = cur_fr(NULL); if (!f) return;
    if (t1 > t0) ADD(&f->thw[th][kind], t1 - t0);
    if (kind == ETR_TL_W_SYNC && g_gi) { uint64_t o = LD(&f->sync_last); while (t1 > o && !__atomic_compare_exchange_n(&f->sync_last, &o, t1, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {} }   // [gidle]
    if (kind == ETR_TL_W_FLUSH && !LD(&f->qf)) { STO(&f->qf, t0); return; }
    gap_add(f, th, kind, t0, t1);   // [Р7]
}
// [Р7 2.12] the guest's waits: per thread a frame, the frame thread's gap, and by site (a lock-free table, emptied by the census)
enum { SITES = 128 };
typedef struct { _Atomic uint64_t key, ns, n, mx; } tl_site;   // key = site ^ (th, kind, sub) mixed; 0 = empty
static tl_site g_site[SITES]; static uint64_t g_site_raw[SITES]; static uint8_t g_site_th[SITES], g_site_kind[SITES], g_site_sub[SITES];
static _Atomic uint64_t g_site_lost;
void etr_tl_guest_wait(int kind, int sub, uint64_t site, uint64_t t0, uint64_t t1) {
    if (!etr_tl_on || kind < 0 || kind >= WN || t1 <= t0) return;
    const int th = th_idx(); tl_fr *f = cur_fr(NULL);
    if (f) { ADD(&f->thw[th][kind], t1 - t0); gap_add(f, th, kind, t0, t1); }
    const uint64_t key = (site ^ ((uint64_t)th << 40 | (uint64_t)kind << 36 | (uint64_t)(sub & 15) << 32) * 0x9e3779b97f4a7c15ull) | 1;
    for (uint32_t i = (uint32_t)(key >> 57), k = 0; k < SITES; k++, i = (i + 1) & (SITES - 1)) {
        uint64_t cur = atomic_load_explicit(&g_site[i].key, memory_order_acquire);
        if (!cur) {
            if (!atomic_compare_exchange_strong(&g_site[i].key, &cur, key)) { if (cur != key) continue; }
            else { STO(&g_site_raw[i], site); STO(&g_site_th[i], (uint8_t)th); STO(&g_site_kind[i], (uint8_t)kind); STO(&g_site_sub[i], (uint8_t)sub); }
        } else if (cur != key) continue;
        const uint64_t d = t1 - t0;
        atomic_fetch_add_explicit(&g_site[i].ns, d, memory_order_relaxed); atomic_fetch_add_explicit(&g_site[i].n, 1, memory_order_relaxed);
        uint64_t mx = atomic_load_explicit(&g_site[i].mx, memory_order_relaxed);
        while (d > mx && !atomic_compare_exchange_weak_explicit(&g_site[i].mx, &mx, d, memory_order_relaxed, memory_order_relaxed)) {}
        return;
    }
    atomic_fetch_add_explicit(&g_site_lost, 1, memory_order_relaxed);
}
void etr_tl_present_at(uint64_t serial, uint64_t t_enter, uint64_t t_ret) {
    if (!etr_tl_on) return;
    const int th = th_idx();
    uint64_t id; cur_fr(&id);
    tl_fr *best = NULL;
    for (uint64_t k = 0; k < 3 && id > k; k++) { tl_fr *f = fr_of(id - k); if (f && !LD(&f->penq) && LD(&f->ser_hi) && LD(&f->ser_hi) <= serial) { best = f; break; } }
    if (!best) best = fr_of(id);
    if (!best) return;
    STO(&best->penq, t_enter); STO(&best->pret, t_ret); STO(&best->pser, serial);
    if (serial > LD(&best->ser_hi)) STO(&best->ser_hi, serial);
    if (atomic_load(&g_pc_ser) == serial) { STO(&best->pcall, atomic_load(&g_pc_t)); STO(&best->pdone, atomic_load(&g_pd_t)); }
    if (t_ret > t_enter) ADD(&best->thw[th][ETR_TL_W_PRESENT], t_ret - t_enter);
    gap_add(best, th, ETR_TL_W_PRESENT, t_enter, t_ret);   // [Р7] (the frame thread presenting in its gap)
}
void etr_tl_mtf(int ev, uint64_t a, uint64_t b, uint64_t t) {   // (vkn_mtf's hook: lock-free)
    if (!etr_tl_on) return;
    if (ev == VKN_MTF_TL_PRESENT_CALL) { atomic_store(&g_pc_t, t); atomic_store(&g_pd_t, 0); atomic_store(&g_pc_ser, a); return; }
    if (ev == VKN_MTF_TL_PRESENT_DONE) { atomic_store(&g_pd_t, t); return; }
    if (ev != VKN_MTF_TL_SUBMIT) return;
    uint64_t id; cur_fr(&id);
    for (uint64_t k = 0; k < 3 && id > k; k++) {
        tl_fr *f = fr_of(id - k);
        if (!f || !LD(&f->ser_lo) || a < LD(&f->ser_lo) || a > LD(&f->ser_hi)) continue;
        const uint64_t i = ADD(&f->nsub, 1) - 1;
        if (i < SUB) { STO(&f->sub[i].cpu, t); STO(&f->sub[i].last, a); STO(&f->sub[i].n, b & 0xffffffffu); STO(&f->sub[i].cause, b >> 32); }
        return;
    }
}
void etr_tl_rec_slow(int ctx) {
    if (++t_cnt % SAMPLE) return;
    uint64_t id; tl_fr *f = cur_fr(&id); if (!f) return;
    const int th = th_idx(); const uint64_t t = vkn_now_ns();
    if (t_first_id != id) { STO(&f->thf[th], t); t_first_id = id; }
    STO(&f->thl[th], t);
    if (t_prev_id == id && t > t_prev && t - t_prev < BUSY_GAP) ADD(&f->thb[th], t - t_prev);
    t_prev = t; t_prev_id = id;
    if (ctx >= 0 && ctx < NC) STO(&f->last[ctx], t);
}

// ---- the window ----
static etr_tl_v vo(const acc *a) { etr_tl_v v = {a->n ? a->s / (double)a->n : 0.0, a->mx, a->n}; return v; }
void etr_tl_window(etr_tl_sum *o, int reset) {
    memset(o, 0, sizeof *o);
    pthread_mutex_lock(&g_mu);
    pull_locked(); finalize_due_locked(atomic_load(&g_cur));
    o->frames = W.frames;
#define V(x) o->x = vo(&W.x)
    V(period); V(rec_end); V(last_cmd); V(end_first); V(end_last); V(qflush); V(gate); V(signal); V(pres_enter); V(pres_ret); V(pres_block); V(pres_call); V(pres_done);
    V(s1_cpu); V(s1_gb); V(s1_ge); V(s2_cpu); V(s2_gb); V(s2_ge); V(gpu_busy); V(gpu_span); V(gpu_idle_before); V(gpu_lat); V(overlap_next); V(wait_total);
    V(tail_idle); V(sig_vs_gpu); V(tail_lat);   // [pres 27.11]
    V(gi_gap); V(gi_pwait); V(gi_pwait_cpu); V(gi_pdrain); V(gi_pwork); V(gi_hwait); V(gi_hwait_cpu); V(gi_hwait_kern); V(gi_hdrain); V(gi_other); V(gi_hlat); V(gi_plat);   // [gidle]
    o->gi_frames = W.gi_frames; o->gi_late = W.gi_late; o->gi_nopres = W.gi_nopres; o->gi_multi = W.gi_multi; o->gi_nocp = W.gi_nocp;
    memcpy(o->gi_hist, W.gi_hist, sizeof o->gi_hist); o->gi_on = g_gi;
    for (int k = 0; k < ETR_TL_GI_TRIG; k++) {
        const double n = (double)W.gi_trig[k].n, m = n ? W.gi_trig[k].s / n : 0.0, v = n ? W.gi_trig[k].ss / n - m * m : 0.0;
        o->gi_trig[k].avg = m; o->gi_trig[k].sd = v > 0 ? sqrt(v) : 0.0; o->gi_trig[k].min = W.gi_trig[k].mn; o->gi_trig[k].n = W.gi_trig[k].n;
    }
    {   // [gidle 3.12] the clock in use: calibrated (and how far the submit bound sits from it: the shortest submit -> CP of the window) or the bound
        const int64_t ob = g_offc_cur != INT64_MIN ? g_offc_cur : g_offc_prev;
        o->gi_calib = g_offk != INT64_MIN; o->gi_calib_dev_us = (double)g_offk_dev / 1000.0;
        o->gi_bound_vs_calib_ms = o->gi_calib && ob != INT64_MIN ? (double)(g_offk - ob) / 1e6 : 0.0;
    }
    V(gap); V(gap_run); for (int k = 0; k < WN; k++) o->gapw[k] = vo(&W.gapw[k]);   // [Р7]
    if (W.gap.n && W.mth >= 0 && W.mth < TH) memcpy(o->mth, g_thname[W.mth], 16);
#undef V
    int nt = atomic_load(&g_nth); if (nt > TH) nt = TH; o->nthreads = nt;
    for (int t = 0; t < nt; t++) {
        memcpy(o->th[t].name, g_thname[t], 16);
        o->th[t].first = vo(&W.thf[t]); o->th[t].last = vo(&W.thl[t]); o->th[t].busy = vo(&W.thb[t]);
        for (int k = 0; k < WN; k++) o->th[t].wait[k] = vo(&W.thw[t][k]);
    }
    for (int c = 0; c < NC; c++) { o->ctx_begin[c] = vo(&W.cb[c]); o->ctx_last[c] = vo(&W.cl[c]); o->ctx_end[c] = vo(&W.ce[c]); }
    const int64_t off = g_off_cur != INT64_MIN ? g_off_cur : g_off_prev; o->cal_ms = off == INT64_MIN ? 0.0 : off / 1e6;
    o->verdict = !o->gpu_busy.n ? 0 : o->overlap_next.avg >= 0.3 * o->gpu_busy.avg ? 1 : 2;
    if (reset) {
        memset(&W, 0, sizeof W);
        if (g_off_cur != INT64_MIN) g_off_prev = g_off_cur;
        g_off_cur = INT64_MIN;
        if (g_offc_cur != INT64_MIN) g_offc_prev = g_offc_cur;   // [gidle 3.12]
        g_offc_cur = INT64_MIN;
    }
    pthread_mutex_unlock(&g_mu);
}
static const char *const k_ctx[NC] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                      "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
// [Р7 2.12] the guest waits by site (ms a frame, top 12) and every guest thread's CPU / run-queue time a frame (schedstat), then the window
// restarts. A site: module+offset of the wait's caller (nn::os: the game's call; kernel / sleep: the SDK's SVC wrapper), the thread, the kind
static void etr_tl_sites_census(uint64_t frames) {
    static const char *const kn[WN] = {"SyncWait", "begin", "present", "acquire", "QueueFlush", "nn::os", "kernel", "sleep"};
    static const char *const osk[8] = {"?", "mutex", "condition", "semaphore", "event", "rw read", "rw write", "?"};
    static const char *const kk[8] = {"?", "lock", "condition", "address", "sync", "?", "?", "?"};
    const double fr = frames ? (double)frames : 1.0;
    char thn[TH][16]; pthread_mutex_lock(&g_mu); memcpy(thn, g_thname, sizeof thn); pthread_mutex_unlock(&g_mu);
    int top[12], nt = 0;
    for (int i = 0; i < SITES; i++) {
        if (!atomic_load(&g_site[i].key)) continue;
        const uint64_t v = atomic_load(&g_site[i].ns);
        int at;
        if (nt < 12) at = nt++;
        else if (v > atomic_load(&g_site[top[11]].ns)) at = 11;
        else continue;
        top[at] = i;
        for (int j = at; j > 0 && atomic_load(&g_site[top[j]].ns) > atomic_load(&g_site[top[j - 1]].ns); j--) { const int x = top[j]; top[j] = top[j - 1]; top[j - 1] = x; }
    }
    char b[1800]; int o = 0;
    for (int k = 0; k < nt; k++) {
        const int i = top[k]; const uint64_t site = LD(&g_site_raw[i]); const int kd = LD(&g_site_kind[i]), sb = LD(&g_site_sub[i]) & 7, th = LD(&g_site_th[i]);
        const char *mod = site && dm_thread_site_mod ? dm_thread_site_mod(site) : "?";
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s+%#llx %s %s %s: %.2f ms (%.1f waits, max %.2f)", k ? "; " : "", mod, (unsigned long long)(site & 0x00ffffffffffffffull),
                      th < TH && thn[th][0] ? thn[th] : "?", kd < WN ? kn[kd] : "?",
                      kd == ETR_TL_W_OS ? osk[sb] : kd == ETR_TL_W_KERN ? kk[sb] : kd == ETR_TL_W_SLEEP ? (sb ? "sleep" : "yield") : "-",
                      atomic_load(&g_site[i].ns) / 1e6 / fr, (double)atomic_load(&g_site[i].n) / fr, atomic_load(&g_site[i].mx) / 1e6);
        if (o > (int)sizeof b - 200) break;
    }
    if (nt) LOG("[vkn] timeline/10s guest waits [Р7] (a frame, by caller; top %d of the window%s): %s", nt, atomic_load(&g_site_lost) ? ", table full: some lost" : "", b);
    for (int i = 0; i < SITES; i++) { atomic_store(&g_site[i].key, 0); atomic_store(&g_site[i].ns, 0); atomic_store(&g_site[i].n, 0); atomic_store(&g_site[i].mx, 0); }
    atomic_store(&g_site_lost, 0);
    if (!dm_thread_cpu_snap) return;
    enum { NT = 96 };
    static uint32_t ph[NT]; static uint64_t prun[NT], prq[NT]; static int pn; static uint64_t pt;
    uint32_t h[NT]; char nm[NT][16]; uint64_t run[NT], rq[NT];
    const int n = dm_thread_cpu_snap(h, nm, run, rq, NT); const uint64_t now = vkn_now_ns();
    if (pt && n > 0) {
        int idx[NT], m = 0; double dr[NT], dq[NT];
        for (int i = 0; i < n; i++) {
            int j = 0; while (j < pn && ph[j] != h[i]) j++;
            if (j == pn) continue;   // (new since the last window)
            dr[i] = run[i] >= prun[j] ? (double)(run[i] - prun[j]) / 1e6 / fr : 0.0; dq[i] = rq[i] >= prq[j] ? (double)(rq[i] - prq[j]) / 1e6 / fr : 0.0;
            if (dr[i] >= 0.05 || dq[i] >= 0.05) idx[m++] = i;
        }
        for (int a = 1; a < m; a++) for (int c = a; c > 0 && dr[idx[c]] > dr[idx[c - 1]]; c--) { const int x = idx[c]; idx[c] = idx[c - 1]; idx[c - 1] = x; }
        o = 0; double sr = 0, sq = 0;
        for (int k = 0; k < m; k++) { sr += dr[idx[k]]; sq += dq[idx[k]]; }
        for (int k = 0; k < m && k < 16; k++)
            o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %.2f (queued %.2f)", k ? ", " : "", nm[idx[k]][0] ? nm[idx[k]] : "?", dr[idx[k]], dq[idx[k]]);
        LOG("[vkn] timeline/10s guest CPU [Р7] (ms a frame over %.1f s, %llu frames: on a CPU (runnable, waiting for one), schedstat): all guest threads %.2f (queued %.2f); %s",
            (double)(now - pt) / 1e9, (unsigned long long)frames, sr, sq, o ? b : "none");
    }
    pn = n > 0 ? n : 0; pt = now;
    for (int i = 0; i < pn; i++) { ph[i] = h[i]; prun[i] = run[i]; prq[i] = rq[i]; }
}
// [gidle 3.12] the whole GPU's busy share (every process: kgsl's gpubusy = busy / total us of its last ~1 s window; -1 = unreadable)
static double kgsl_busy_pct(void) {
    FILE *fp = fopen("/sys/class/kgsl/kgsl-3d0/gpubusy", "r"); if (!fp) return -1.0;
    long long bu = 0, tot = 0; const int k = fscanf(fp, "%lld %lld", &bu, &tot); fclose(fp);
    return k == 2 && tot > 0 ? 100.0 * (double)bu / (double)tot : -1.0;
}
void etr_tl_gidle_line(const etr_tl_sum *s) {
    if (!s->gi_frames) { LOG("[vkn] timeline/10s gpu idle [gidle]: no frame with GPU stamps on both sides (DM_VK_NATIVE_GPUIDLE=1)"); return; }
    const double fr = (double)s->gi_frames, ours = s->period.avg > 0 ? 100.0 * (s->gpu_busy.avg + s->gi_pwork.avg) / s->period.avg : -1.0, kb = kgsl_busy_pct();
    char h[160], ck[160]; int o = 0;
    if (s->gi_calib) snprintf(ck, sizeof ck, "calibrated (deviation %.1f us; the submits' bound is %.3f ms later: the shortest submit -> CP)", s->gi_calib_dev_us, s->gi_bound_vs_calib_ms);
    else snprintf(ck, sizeof ck, "bound by the submits (no calibrated timestamps: the shortest submit -> CP of the window counts as 0)");
    for (int i = 0; i < ETR_TL_GI_HIST; i++) o += snprintf(h + o, sizeof h - (size_t)o, "%s%.0f", i ? " / " : "", 100.0 * (double)s->gi_hist[i] / fr);
    LOG("[vkn] timeline/10s gpu idle [gidle]: %llu frames: the GPU between a frame's end and the next frame's begin %.2f/%.2f ms (avg/worst) = "
        "before the present reached the GPU %.2f/%.2f (its vkQueueSubmit after the GPU was free %.2f) + the present waiting for the work before it %.2f + "
        "the present's own GPU work (RCAS / blit) %.2f/%.2f + before the next frame's head reached the GPU %.2f/%.2f (its vkQueueSubmit after the GPU was free %.2f, "
        "submitted in time but the CP got there later %.2f/%.2f) + the head waiting for the work before it %.2f + unaccounted %.2f; NOTHING of ours on the GPU %.2f ms a frame; "
        "submit to an idle GPU -> its CP: head %.3f/%.3f ms (%llu), present %.3f/%.3f ms (%llu); frames: head submitted after the GPU was free %.0f %%, no present in "
        "between %.0f %%, two or more %.0f %%, head without a CP stamp %.0f %%; gap <0.1 / <0.25 / <0.5 / <1 / <2 / more: %s %%; GPU busy: ours (frames + presents) "
        "%.1f %% of the period, the whole GPU (kgsl gpubusy, every process, last ~1 s) %.1f %%; clock: %s",
        (unsigned long long)s->gi_frames, s->gi_gap.avg, s->gi_gap.max, s->gi_pwait.avg, s->gi_pwait.max, s->gi_pwait_cpu.avg, s->gi_pdrain.avg,
        s->gi_pwork.avg, s->gi_pwork.max, s->gi_hwait.avg, s->gi_hwait.max, s->gi_hwait_cpu.avg, s->gi_hwait_kern.avg, s->gi_hwait_kern.max, s->gi_hdrain.avg, s->gi_other.avg,
        s->gi_gap.avg - s->gi_pwork.avg, s->gi_hlat.avg, s->gi_hlat.max, (unsigned long long)s->gi_hlat.n, s->gi_plat.avg, s->gi_plat.max, (unsigned long long)s->gi_plat.n,
        100.0 * (double)s->gi_late / fr, 100.0 * (double)s->gi_nopres / fr, 100.0 * (double)s->gi_multi / fr, 100.0 * (double)s->gi_nocp / fr, h, ours, kb, ck);
    static const char *const tn[ETR_TL_GI_TRIG] = {"the present's return", "the last SyncWait's end (any thread)", "the GPU's start of the frame", "QueueFlush"};
    char t[600]; o = 0;
    for (int k = 0; k < ETR_TL_GI_TRIG; k++) o += snprintf(t + o, sizeof t - (size_t)o, "%s%s %.2f (sd %.2f, min %.2f, %llu)", k ? "; " : "", tn[k], s->gi_trig[k].avg, s->gi_trig[k].sd,
                                                      s->gi_trig[k].min, (unsigned long long)s->gi_trig[k].n);
    LOG("[vkn] timeline/10s gpu idle [gidle] next frame: MAIN's begin after (ms avg, sd, min, frames; the one that starts it: small sd, min ~ its own cost): %s", t);
    double ph[7]; const int np = dm_vk_present_gidle_cpu ? dm_vk_present_gidle_cpu(ph) : 0;
    if (np > 0) LOG("[vkn] timeline/10s gpu idle [gidle] present on the CPU (ms a present, %d presents): GPU floor + locks %.3f, window / swapchain checks + the flight's fence %.3f, "
                    "acquire %.3f, RCAS + record + vkQueueSubmit %.3f, ADPF / pacing %.3f, vkQueuePresentKHR %.3f, after it %.3f; total %.3f",
                    np, ph[0], ph[1], ph[2], ph[3], ph[4], ph[5], ph[6], ph[0] + ph[1] + ph[2] + ph[3] + ph[4] + ph[5] + ph[6]);
}
void etr_tl_census(void) {
    if (!etr_tl_on) return;
    etr_tl_sum s; etr_tl_window(&s, 1);
    if (!s.frames) return;
#define AM(v) (v).avg, (v).max
    LOG("[vkn] timeline/10s [ovl]: %llu frames (ms from the frame start = MAIN's begin, avg/worst): period %.1f/%.1f; recording ends %.1f/%.1f (last command %.1f/%.1f), "
        "END job ends the contexts %.1f..%.1f, QueueFlush %.1f; submit 1 CPU %.1f GPU %.1f..%.1f, submit 2 CPU %.1f GPU %.1f..%.1f; GPU busy %.1f/%.1f, span %.1f, "
        "idle before the frame %.1f/%.1f, start after its submit %.2f; GPU of this frame during the next frame's recording %.1f/%.1f; END_FRAME WaitEvent %.1f, EventSignal %.1f; "
        "present called %.1f, returned %.1f (blocked %.1f/%.1f), presenter %.1f..%.1f; all waits %.1f/%.1f a frame; verdict: %s (GPU clock offset %.3f ms)",
        (unsigned long long)s.frames, AM(s.period), AM(s.rec_end), AM(s.last_cmd), s.end_first.avg, s.end_last.avg, s.qflush.avg, s.s1_cpu.avg, s.s1_gb.avg, s.s1_ge.avg,
        s.s2_cpu.avg, s.s2_gb.avg, s.s2_ge.avg, AM(s.gpu_busy), s.gpu_span.avg, AM(s.gpu_idle_before), s.gpu_lat.avg, AM(s.overlap_next), s.gate.avg, s.signal.avg,
        s.pres_enter.avg, s.pres_ret.avg, AM(s.pres_block), s.pres_call.avg, s.pres_done.avg, AM(s.wait_total),
        s.verdict == 0 ? "no GPU stamps" : s.verdict == 1 ? "CPU and GPU overlap (frame ~ max)" : "serial (frame ~ recording + GPU)", s.cal_ms);
    if (s.gi_on) etr_tl_gidle_line(&s);   // [gidle 3.12]
    char b[1400]; int o = 0;
    static const char *const wk[WN] = {"SyncWait", "begin", "present", "acquire", "QueueFlush", "nn::os", "kernel", "sleep"};
    // [Р7 2.12] the frame thread's gap: from the frame's QueueFlush to the next frame's MAIN begin - what it waited in there, the rest it ran
    if (s.gap.n) {
        for (int k = 0; k < WN; k++) if (s.gapw[k].avg >= 0.005) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %.2f/%.2f", o ? ", " : "", wk[k], AM(s.gapw[k]));
        LOG("[vkn] timeline/10s gap [Р7]: frame thread %s, its QueueFlush -> the next frame's MAIN begin %.2f/%.2f ms (avg/worst, %llu frames): waits in it %s; "
            "not waiting (it ran: the game's code or ours) %.2f/%.2f ms", s.mth[0] ? s.mth : "?", AM(s.gap), (unsigned long long)s.gap.n, o ? b : "none", AM(s.gap_run));
        o = 0;
    }
    etr_tl_sites_census(s.frames);   // [Р7]
    for (int t = 0; t < s.nthreads; t++) {   // [Р7] 8 threads a line (24 rows now)
        o += snprintf(b + o, sizeof b - (size_t)o, "%s#%d %s: records %.1f..%.1f busy %.1f/%.1f", o ? "; " : "", t, s.th[t].name[0] ? s.th[t].name : "?",
                      s.th[t].first.avg, s.th[t].last.avg, AM(s.th[t].busy));
        for (int k = 0; k < WN; k++) if (s.th[t].wait[k].n) o += snprintf(b + o, sizeof b - (size_t)o, ", %s %.2f/%.2f (%llu)", wk[k], AM(s.th[t].wait[k]), (unsigned long long)s.th[t].wait[k].n);
        if (((t + 1) % 8 == 0 || o >= (int)sizeof b - 300) && t + 1 < s.nthreads) { LOG("[vkn] timeline/10s threads (ms, avg/worst; waits a frame, frames with any): %s", b); o = 0; }
    }
    // [pres 27.11] the GPU hole before END_FRAME and who made it (the job's signal late, or our submit of the tail after it)
    LOG("[vkn] timeline/10s tail [pres]: GPU idle before END_FRAME %.2f/%.2f ms; EventSignal against the GPU finishing the other 12 contexts %+.2f/%+.2f ms (> 0: the GPU "
        "waited for the job); the tail's vkQueueSubmit after the signal %.2f/%.2f ms (%llu frames; 0 = the GPU waits for the gate: DM_VK_NATIVE_PRESENT_NOWAIT=1)",
        AM(s.tail_idle), AM(s.sig_vs_gpu), AM(s.tail_lat), (unsigned long long)s.tail_lat.n);
    LOG("[vkn] timeline/10s threads (ms, avg/worst; waits a frame, frames with any): %s", o ? b : "none");
    o = 0;
    for (int c = 0; c < NC; c++) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %.1f/%.1f/%.1f", c ? ", " : "", k_ctx[c], s.ctx_begin[c].avg, s.ctx_last[c].avg, s.ctx_end[c].avg);
    LOG("[vkn] timeline/10s contexts (begin / last command / end, ms avg): %s", b);
#undef AM
}
#endif
