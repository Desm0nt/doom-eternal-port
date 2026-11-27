// [ETERNAL route B, ovl 27.11] The frame timeline: hle_etr_vkn_tline.h. DM_VK_NATIVE_TIMELINE=1 only (default 0); off, every hook is one
// predictable branch (etr_tl_on). A ring of 8 frame records; the writers (recording threads, the end job, the queue, the presenter) store
// relaxed atomics into the record of the frame being recorded; a frame is finalised 3 frames later (its GPU work finished by then: the
// engine's ring wait) into the 10 s window. Lock order: g_mu (finalise, window) may call vkn_mtf (stamps); the vkn_mtf hook never takes g_mu.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <pthread.h>
#include <stdatomic.h>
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

enum { FR = 8, SUB = 6, NC = ETR_TL_CTX, TH = ETR_TL_TH, WN = ETR_TL_W_N, SAMPLE = 8 };
static const uint64_t BUSY_GAP = 300000;   // sampled stamps closer than this = the thread was recording in between
typedef struct { uint64_t cpu, last, n, cause, gb, ge; } tl_sub;   // gb / ge: raw GPU ns (0 = no stamp)
typedef struct {
    uint64_t id, t0, beg[NC], end[NC], que[NC], last[NC], ser_lo, ser_hi;
    uint64_t qf, gate, sig, penq, pret, pcall, pdone, pser;
    uint64_t thf[TH], thl[TH], thb[TH], thw[TH][WN];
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
    acc thf[TH], thl[TH], thb[TH], thw[TH][WN];
    acc cb[NC], cl[NC], ce[NC];
} W;
static int64_t g_off_cur = INT64_MIN, g_off_prev = INT64_MIN;   // GPU ns -> CPU ns (under g_mu)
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
    // submits in CPU order; the GPU on the CPU clock by the window's bound
    uint32_t ns = (uint32_t)LD(&f->nsub); if (ns > SUB) ns = SUB;
    tl_sub s[SUB]; for (uint32_t i = 0; i < ns; i++) { s[i].cpu = LD(&f->sub[i].cpu); s[i].last = LD(&f->sub[i].last); s[i].gb = LD(&f->sub[i].gb); s[i].ge = LD(&f->sub[i].ge); s[i].cause = LD(&f->sub[i].cause); }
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
    if (ng) {
        ac(&W.gpu_busy, busy / 1e6); ac(&W.gpu_span, (double)(gmax - gmin) / 1e6);
        if (g_prev_id + 1 == id && g_prev_ge) ac(&W.gpu_idle_before, (double)(int64_t)(gmin - g_prev_ge) / 1e6);
        if (n1t0) ac(&W.overlap_next, ov / 1e6);
        g_prev_ge = gmax; g_prev_id = id;
    }
}
static void pull_locked(void) {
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
    for (int i = 0; i < FR; i++) {
        tl_fr *f = &g_fr[i]; uint32_t ns = (uint32_t)LD(&f->nsub); if (ns > SUB) ns = SUB;
        for (uint32_t j = 0; j < ns; j++) if (LD(&f->sub[j].last) == s->last && !LD(&f->sub[j].ge)) { STO(&f->sub[j].gb, s->gpu_begin_ns); STO(&f->sub[j].ge, s->gpu_end_ns); return; }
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
void etr_tl_wait_at(int kind, uint64_t t0, uint64_t t1) {
    if (!etr_tl_on || kind < 0 || kind >= WN) return;
    const int th = th_idx(); tl_fr *f = cur_fr(NULL); if (!f) return;
    if (t1 > t0) ADD(&f->thw[th][kind], t1 - t0);
    if (kind == ETR_TL_W_FLUSH && !LD(&f->qf)) STO(&f->qf, t0);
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
    if (reset) { memset(&W, 0, sizeof W); if (g_off_cur != INT64_MIN) g_off_prev = g_off_cur; g_off_cur = INT64_MIN; }
    pthread_mutex_unlock(&g_mu);
}
static const char *const k_ctx[NC] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION", "CLUSTER_SETUP_TILES",
                                      "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND", "POST_PROCESS_GUI", "END_FRAME"};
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
    char b[1400]; int o = 0;
    static const char *const wk[WN] = {"SyncWait", "begin", "present", "acquire", "QueueFlush"};
    for (int t = 0; t < s.nthreads && o < (int)sizeof b - 200; t++) {
        o += snprintf(b + o, sizeof b - (size_t)o, "%s#%d %s: records %.1f..%.1f busy %.1f/%.1f", t ? "; " : "", t, s.th[t].name[0] ? s.th[t].name : "?",
                      s.th[t].first.avg, s.th[t].last.avg, AM(s.th[t].busy));
        for (int k = 0; k < WN; k++) if (s.th[t].wait[k].n) o += snprintf(b + o, sizeof b - (size_t)o, ", %s %.2f/%.2f (%llu)", wk[k], AM(s.th[t].wait[k]), (unsigned long long)s.th[t].wait[k].n);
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
