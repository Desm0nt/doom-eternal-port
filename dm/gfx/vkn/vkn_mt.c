// [ETERNAL route B] vkn_mt (vkn_mt.h): recorder objects of the engine contexts, per-thread counters, the owner check, the lock-free read
// table, the contexts' own command pools. No game addresses, no NVN (dm/gfx/vkn rules).
// Cost per counted call (the hot path, no lock, no shared write): one relaxed load + store of this thread's counter, one relaxed load of
// the context's last writer and recording flag (written only at hand-offs / begin / end: the line stays shared between the readers).
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_mt.h"
#include "vkn.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

typedef struct vkn_mt_ctx {
    // read by every call on the context; written at hand-offs (last), begin / end (rec, slot), spans (busy..)
    _Atomic uint32_t last, rec, slot, busy, busy_kind;
    _Atomic uint64_t busy_where;
    char pad0[64 - 32];
    // counters (read-modify-write, rare: once a frame or on an event)
    _Atomic uint64_t begins, ends, submits, handoffs, outside, double_begins, end_without_begin, slot_repeats;
    VkCommandPool pool; VkCommandBuffer cb[VKN_MT_RING];
} __attribute__((aligned(64))) vkn_mt_ctx;

struct vkn_mt_thr {
    uint32_t id; int32_t tid; int shared;
    _Atomic uint64_t *cnt;   // [nkind][nctx + 1]
    _Atomic uint64_t *tag;   // [ntag][nctx + 1]
    uint64_t *pcnt, *ptag;   // the census' previous values (census only)
};

static vkn_mt_cfg g_cfg; static int g_on;
static const char *g_calls_note;   // [2.13] vkn_mt_set_calls_note
void vkn_mt_set_calls_note(const char *note) { g_calls_note = note; }
static uint32_t g_nc1;   // nctx + 1
static vkn_mt_ctx g_ctx[VKN_MT_CTX_MAX];
static vkn_mt_thr *_Atomic g_thr[VKN_MT_THREADS + 1];   // [VKN_MT_THREADS] = the shared overflow record
static _Atomic uint32_t g_nthr;
static pthread_mutex_t g_reg_mu = PTHREAD_MUTEX_INITIALIZER, g_census_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread vkn_mt_thr *t_self;
static _Atomic uint32_t g_next_submit;
static _Atomic uint64_t g_order_errors, g_collisions;
static uint64_t s_last_ns_init;   // the first census window starts at init

int vkn_mt_on(void) { return g_on; }
int vkn_mt_check(void) { return g_cfg.check; }
uint32_t vkn_mt_nctx(void) { return g_cfg.nctx; }

int vkn_mt_init(const vkn_mt_cfg *c) {
    if (g_on) return 0;
    if (!c || !c->nctx || c->nctx > VKN_MT_CTX_MAX || !c->nkind || c->nkind > VKN_MT_KINDS_MAX || c->ntag > VKN_MT_TAGS_MAX || !c->ctx_name || !c->kind_name ||
        (c->ntag && !c->tag_name)) {
        vkn_logf(RED "mt: bad configuration (contexts %u of %d, kinds %u of %d, tags %u of %d)", c ? c->nctx : 0, VKN_MT_CTX_MAX, c ? c->nkind : 0, VKN_MT_KINDS_MAX,
                 c ? c->ntag : 0, VKN_MT_TAGS_MAX);
        return -1;
    }
    g_cfg = *c; g_nc1 = c->nctx + 1;
    s_last_ns_init = vkn_now_ns();
    for (uint32_t i = 0; i < c->nctx; i++) atomic_store_explicit(&g_ctx[i].slot, VKN_MT_RING - 1, RLX);   // the first begin of slot 0 is not a repeat
    g_on = 1;
    return 0;
}

// ---- threads ----
static int32_t sys_tid(void) { return (int32_t)syscall(SYS_gettid); }
static vkn_mt_thr *thr_new(uint32_t id, int shared) {
    vkn_mt_thr *t = calloc(1, sizeof *t);
    const size_t nc = (size_t)g_cfg.nkind * g_nc1, nt = (size_t)(g_cfg.ntag ? g_cfg.ntag : 1) * g_nc1;
    t->cnt = calloc(nc, sizeof *t->cnt); t->tag = calloc(nt, sizeof *t->tag);
    t->pcnt = calloc(nc, sizeof *t->pcnt); t->ptag = calloc(nt, sizeof *t->ptag);
    if (!t->cnt || !t->tag || !t->pcnt || !t->ptag) { vkn_logf(RED "mt: out of memory for a thread record"); abort(); }
    t->id = id; t->shared = shared; t->tid = shared ? -1 : sys_tid();
    return t;
}
vkn_mt_thr *vkn_mt_self(void) {
    vkn_mt_thr *t = t_self;
    if (__builtin_expect(t != NULL, 1)) return t;
    pthread_mutex_lock(&g_reg_mu);
    const uint32_t n = atomic_load_explicit(&g_nthr, RLX);
    if (n < VKN_MT_THREADS) {
        t = thr_new(n, 0);
        atomic_store_explicit(&g_thr[n], t, memory_order_release);
        atomic_store_explicit(&g_nthr, n + 1, memory_order_release);
    } else {
        t = atomic_load_explicit(&g_thr[VKN_MT_THREADS], memory_order_acquire);
        if (!t) {
            t = thr_new(VKN_MT_THREADS, 1); atomic_store_explicit(&g_thr[VKN_MT_THREADS], t, memory_order_release);
            vkn_logf(RED "mt: more than %d threads call in: the rest share one record (atomic counters, thread columns merged)", VKN_MT_THREADS);
        }
    }
    pthread_mutex_unlock(&g_reg_mu);
    t_self = t;
    return t;
}
static inline void bump(_Atomic uint64_t *p, int shared) {
    if (__builtin_expect(shared, 0)) atomic_fetch_add_explicit(p, 1, RLX);
    else atomic_store_explicit(p, atomic_load_explicit(p, RLX) + 1, RLX);   // own thread only: no read-modify-write
}

// ---- the hot path ----
void vkn_mt_count(vkn_mt_thr *t, uint32_t kind, uint32_t ctx) {
    if (kind >= g_cfg.nkind) return;
    if (ctx > g_cfg.nctx) ctx = g_cfg.nctx;
    bump(&t->cnt[(size_t)kind * g_nc1 + ctx], t->shared);
    if (ctx == g_cfg.nctx || (g_cfg.kind_flags && (g_cfg.kind_flags[kind] & VKN_MT_K_SETUP))) return;
    vkn_mt_ctx *c = &g_ctx[ctx];
    const uint32_t me = t->id + 1;
    if (atomic_load_explicit(&c->last, RLX) != me) { atomic_store_explicit(&c->last, me, RLX); atomic_fetch_add_explicit(&c->handoffs, 1, RLX); }
    if (!atomic_load_explicit(&c->rec, RLX)) atomic_fetch_add_explicit(&c->outside, 1, RLX);
}
void vkn_mt_tag(vkn_mt_thr *t, uint32_t tag, uint32_t ctx) {
    if (tag >= g_cfg.ntag) return;
    if (ctx > g_cfg.nctx) ctx = g_cfg.nctx;
    bump(&t->tag[(size_t)tag * g_nc1 + ctx], t->shared);
}

static void report_default(const vkn_mt_collision *c) {
    vkn_logf(RED "mt: two writers in context %s at once: tid %d inside %s (from %#llx), tid %d entered %s (from %#llx); collisions so far %llu",
             g_cfg.ctx_name[c->ctx], c->tid_in, g_cfg.kind_name[c->kind_in], (unsigned long long)c->where_in, c->tid_new, g_cfg.kind_name[c->kind_new],
             (unsigned long long)c->where_new, (unsigned long long)c->n);
}
uint32_t vkn_mt_enter(vkn_mt_thr *t, uint32_t ctx, uint32_t kind, uint64_t where) {
    if (ctx >= g_cfg.nctx || kind >= g_cfg.nkind) return 0;
    vkn_mt_ctx *c = &g_ctx[ctx];
    const uint32_t me = t->shared ? VKN_MT_THREADS + 1 : t->id + 1;
    uint32_t exp = 0;
    if (atomic_compare_exchange_strong_explicit(&c->busy, &exp, me, memory_order_acquire, RLX)) {
        atomic_store_explicit(&c->busy_kind, kind, RLX); atomic_store_explicit(&c->busy_where, where, RLX);
        return ctx + 1;
    }
    if (exp == me) return 0;   // nested on this thread (an entry calling another through the table)
    vkn_mt_collision r = {.ctx = ctx, .kind_in = atomic_load_explicit(&c->busy_kind, RLX), .kind_new = kind, .tid_new = t->tid,
                          .where_in = atomic_load_explicit(&c->busy_where, RLX), .where_new = where};
    vkn_mt_thr *o = exp - 1 < VKN_MT_THREADS ? atomic_load_explicit(&g_thr[exp - 1], memory_order_acquire) : NULL;
    r.tid_in = o ? o->tid : -1;
    if (r.kind_in >= g_cfg.nkind) r.kind_in = 0;
    r.n = atomic_fetch_add_explicit(&g_collisions, 1, RLX) + 1;
    (g_cfg.report ? g_cfg.report : report_default)(&r);
    return 0;
}
void vkn_mt_leave(uint32_t token) {
    if (!token || token > g_cfg.nctx) return;
    atomic_store_explicit(&g_ctx[token - 1].busy, 0, memory_order_release);
}

// ---- frames ----
void vkn_mt_begin(uint32_t ctx, uint32_t slot) {
    if (ctx >= g_cfg.nctx) return;
    vkn_mt_ctx *c = &g_ctx[ctx];
    const uint32_t prev = atomic_load_explicit(&c->slot, RLX);
    if (slot == ~0u) slot = (prev + 1) % VKN_MT_RING;
    if (slot >= VKN_MT_RING) slot = 0;
    if (slot == prev) atomic_fetch_add_explicit(&c->slot_repeats, 1, RLX);
    atomic_store_explicit(&c->slot, slot, RLX);
    if (atomic_exchange_explicit(&c->rec, 1, RLX)) atomic_fetch_add_explicit(&c->double_begins, 1, RLX);
    atomic_fetch_add_explicit(&c->begins, 1, RLX);
}
void vkn_mt_end(uint32_t ctx) {
    if (ctx >= g_cfg.nctx) return;
    vkn_mt_ctx *c = &g_ctx[ctx];
    if (!atomic_exchange_explicit(&c->rec, 0, RLX)) atomic_fetch_add_explicit(&c->end_without_begin, 1, RLX);
    atomic_fetch_add_explicit(&c->ends, 1, RLX);
}
void vkn_mt_submit(uint32_t ctx) {
    if (ctx >= g_cfg.nctx) return;
    atomic_fetch_add_explicit(&g_ctx[ctx].submits, 1, RLX);
    const uint32_t want = atomic_load_explicit(&g_next_submit, RLX);
    if (ctx != want && ctx != 0) atomic_fetch_add_explicit(&g_order_errors, 1, RLX);   // context 0 always starts a frame's sequence
    else if (ctx == 0 && want != 0) atomic_fetch_add_explicit(&g_order_errors, 1, RLX); // the previous sequence stopped short
    atomic_store_explicit(&g_next_submit, (ctx + 1) % (g_cfg.norder && g_cfg.norder <= g_cfg.nctx ? g_cfg.norder : g_cfg.nctx), RLX);   // [P3] norder
}
uint32_t vkn_mt_slot(uint32_t ctx) { return ctx < g_cfg.nctx ? atomic_load_explicit(&g_ctx[ctx].slot, RLX) : 0; }

// ---- census ----
static uint64_t *s_kind, *s_ctx, *s_tag, *s_tagt, s_last_ns;
static uint64_t s_prev_ctr[VKN_MT_CTX_MAX][8], s_prev_order, s_prev_coll;
static uint64_t *s_thr_ctx;  // [threads][nc1] calls of this thread on the context in the window
static uint64_t *s_thr_calls;
static const char *thr_name(const vkn_mt_thr *t, char *b, size_t n) {
    if (t->tid <= 0) { snprintf(b, n, "(shared)"); return b; }
    char p[64]; snprintf(p, sizeof p, "/proc/self/task/%d/comm", t->tid);
    FILE *f = fopen(p, "r"); b[0] = 0;
    if (f) { if (!fgets(b, (int)n, f)) b[0] = 0; fclose(f); }
    size_t l = strlen(b); while (l && (b[l - 1] == '\n' || b[l - 1] == ' ')) b[--l] = 0;
    if (!l) snprintf(b, n, "?");
    return b;
}
// a line made of items, wrapped before ~900 characters into continuation lines
typedef struct { char b[1100]; int n, items; const char *head; } lb_t;
static void lb_flush(lb_t *l) { if (l->n) vkn_logf("%s%s", l->head, l->b); l->n = 0; l->b[0] = 0; }
static void lb_add(lb_t *l, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void lb_add(lb_t *l, const char *fmt, ...) {
    char it[256]; va_list ap; va_start(ap, fmt); vsnprintf(it, sizeof it, fmt, ap); va_end(ap);
    if (l->n + (int)strlen(it) + 2 > 900) { lb_flush(l); l->head = "  (cont.) "; }
    l->n += snprintf(l->b + l->n, sizeof l->b - (size_t)l->n, "%s%s", l->n ? ", " : "", it); l->items++;
}
static int cmp_desc(const void *a, const void *b) {   // pairs (value, index), by value, larger first
    const uint64_t *x = a, *y = b; return x[0] < y[0] ? 1 : x[0] > y[0] ? -1 : (x[1] > y[1]) - (x[1] < y[1]);
}

void vkn_mt_census(vkn_mt_snap *o, int log) {
    memset(o, 0, sizeof *o);
    if (!g_on) return;
    pthread_mutex_lock(&g_census_mu);
    const uint32_t nk = g_cfg.nkind, nc = g_cfg.nctx, nt = g_cfg.ntag ? g_cfg.ntag : 1;
    if (!s_kind) {
        s_kind = calloc(nk, 8); s_ctx = calloc(g_nc1, 8); s_tag = calloc((size_t)nt * g_nc1, 8); s_tagt = calloc((size_t)nt * g_nc1, 8);
        s_thr_ctx = calloc((size_t)(VKN_MT_THREADS + 1) * g_nc1, 8); s_thr_calls = calloc(VKN_MT_THREADS + 1, 8);
        s_last_ns = s_last_ns_init;
    }
    const uint64_t now = vkn_now_ns(); o->dt_ns = now - s_last_ns; s_last_ns = now;
    memset(s_kind, 0, (size_t)nk * 8); memset(s_ctx, 0, (size_t)g_nc1 * 8); memset(s_tag, 0, (size_t)nt * g_nc1 * 8);
    memset(s_thr_ctx, 0, (size_t)(VKN_MT_THREADS + 1) * g_nc1 * 8); memset(s_thr_calls, 0, (size_t)(VKN_MT_THREADS + 1) * 8);
    const uint32_t nthr = atomic_load_explicit(&g_nthr, memory_order_acquire);
    uint64_t *kc = calloc((size_t)nk * g_nc1, 8);   // this window, kind x context
    for (uint32_t i = 0; i <= VKN_MT_THREADS; i++) {
        if (i >= nthr && i < VKN_MT_THREADS) continue;
        vkn_mt_thr *t = atomic_load_explicit(&g_thr[i], memory_order_acquire);
        if (!t) continue;
        o->threads_known++;
        for (size_t j = 0; j < (size_t)nk * g_nc1; j++) {
            const uint64_t v = atomic_load_explicit(&t->cnt[j], RLX), d = v - t->pcnt[j]; t->pcnt[j] = v;
            if (!d) continue;
            kc[j] += d; s_kind[j / g_nc1] += d; s_ctx[j % g_nc1] += d; s_thr_ctx[(size_t)i * g_nc1 + j % g_nc1] += d; s_thr_calls[i] += d;
        }
        for (size_t j = 0; j < (size_t)nt * g_nc1; j++) {
            const uint64_t v = atomic_load_explicit(&t->tag[j], RLX), d = v - t->ptag[j]; t->ptag[j] = v;
            s_tag[j] += d; s_tagt[j] += d;
        }
        if (s_thr_calls[i]) o->threads_active++;
    }
    for (uint32_t c = 0; c <= nc; c++) o->calls += s_ctx[c];
    o->noctx = s_ctx[nc];
    uint64_t ctr[VKN_MT_CTX_MAX][8];
    for (uint32_t c = 0; c < nc; c++) {
        vkn_mt_ctx *x = &g_ctx[c];
        const uint64_t v[8] = {atomic_load_explicit(&x->begins, RLX), atomic_load_explicit(&x->ends, RLX), atomic_load_explicit(&x->submits, RLX),
                               atomic_load_explicit(&x->handoffs, RLX), atomic_load_explicit(&x->outside, RLX), atomic_load_explicit(&x->double_begins, RLX),
                               atomic_load_explicit(&x->end_without_begin, RLX), atomic_load_explicit(&x->slot_repeats, RLX)};
        for (int k = 0; k < 8; k++) { ctr[c][k] = v[k] - s_prev_ctr[c][k]; s_prev_ctr[c][k] = v[k]; }
        o->begins += ctr[c][0]; o->ends += ctr[c][1]; o->submits += ctr[c][2]; o->handoffs += ctr[c][3]; o->outside += ctr[c][4];
        o->double_begins += ctr[c][5]; o->end_without_begin += ctr[c][6]; o->slot_repeats += ctr[c][7];
    }
    o->frames = ctr[0][0];
    { const uint64_t v = atomic_load_explicit(&g_order_errors, RLX); o->order_errors = v - s_prev_order; s_prev_order = v; }
    { const uint64_t v = atomic_load_explicit(&g_collisions, RLX); o->collisions = v - s_prev_coll; s_prev_coll = v; o->collisions_total = v; }
    o->kind = s_kind; o->ctx = s_ctx; o->tag = s_tag; o->tag_total = s_tagt;
    if (log) {
        const double sec = o->dt_ns ? o->dt_ns / 1e9 : 1, fr = o->frames ? (double)o->frames : 1;
        char calls[200];   // [2.13] the port says when nothing feeds the call counters (DM_VK_NATIVE=1: the entries are native, not routed through the census)
        if (g_calls_note && !o->calls) snprintf(calls, sizeof calls, "calls not counted (%s)", g_calls_note);
        else snprintf(calls, sizeof calls, "calls %llu (%.0f/frame) on %u contexts, %llu not on a context", (unsigned long long)o->calls, o->calls / fr, nc, (unsigned long long)o->noctx);
        vkn_logf("mt/10s: frames %llu (%.1f/s); %s; begins %llu, ends %llu, submits %llu; "
                 "submits out of array order %llu, begin while recording %llu, end without begin %llu, same ring slot twice %llu, recording calls outside begin..end %llu; "
                 "threads writing %llu (of %llu known); hand-offs %llu (%.1f/frame); owner check %s: two writers at once %llu (since start %llu)",
                 (unsigned long long)o->frames, o->frames / sec, calls,
                 (unsigned long long)o->begins, (unsigned long long)o->ends, (unsigned long long)o->submits, (unsigned long long)o->order_errors,
                 (unsigned long long)o->double_begins, (unsigned long long)o->end_without_begin, (unsigned long long)o->slot_repeats, (unsigned long long)o->outside,
                 (unsigned long long)o->threads_active, (unsigned long long)o->threads_known, (unsigned long long)o->handoffs, o->handoffs / fr,
                 g_cfg.check ? "on" : "off (DM_VK_NATIVE_MTCHECK=1 turns it on)", (unsigned long long)o->collisions, (unsigned long long)o->collisions_total);
        if (g_calls_note && !o->calls) goto lists_done;   // [2.13] (all zero: the lists say nothing)
        lb_t l = {.head = "mt contexts/10s (calls / threads / hand-offs): "};
        for (uint32_t c = 0; c < nc; c++) {
            unsigned th = 0; for (uint32_t i = 0; i <= VKN_MT_THREADS; i++) th += s_thr_ctx[(size_t)i * g_nc1 + c] != 0;
            lb_add(&l, "%s %llu/%u/%llu", g_cfg.ctx_name[c], (unsigned long long)s_ctx[c], th, (unsigned long long)ctr[c][3]);
        }
        lb_add(&l, "not a context %llu", (unsigned long long)s_ctx[nc]); lb_flush(&l);
        uint64_t (*srt)[2] = calloc(nk > g_nc1 ? nk : g_nc1, sizeof *srt); uint32_t ns = 0;
        for (uint32_t k = 0; k < nk; k++) if (s_kind[k]) { srt[ns][0] = s_kind[k]; srt[ns][1] = k; ns++; }
        qsort(srt, ns, sizeof *srt, cmp_desc);
        l = (lb_t){.head = "mt entries/10s: "};
        for (uint32_t s = 0; s < ns; s++) lb_add(&l, "%s %llu", g_cfg.kind_name[srt[s][1]], (unsigned long long)srt[s][0]);
        if (!ns) lb_add(&l, "none");
        lb_flush(&l);
        for (uint32_t c = 0; c <= nc; c++) {
            if (!s_ctx[c]) continue;
            char head[96]; snprintf(head, sizeof head, "mt ctx %s/10s: ", c < nc ? g_cfg.ctx_name[c] : "(not a context)");
            l = (lb_t){.head = head};
            lb_add(&l, "%llu calls", (unsigned long long)s_ctx[c]);
            for (uint32_t i = 0; i <= VKN_MT_THREADS; i++) {
                if (!s_thr_ctx[(size_t)i * g_nc1 + c]) continue;
                vkn_mt_thr *t = atomic_load_explicit(&g_thr[i], memory_order_acquire); char nm[32];
                if (t) lb_add(&l, "tid %d '%s'", t->tid, thr_name(t, nm, sizeof nm));
            }
            ns = 0;
            for (uint32_t k = 0; k < nk; k++) if (kc[(size_t)k * g_nc1 + c]) { srt[ns][0] = kc[(size_t)k * g_nc1 + c]; srt[ns][1] = k; ns++; }
            qsort(srt, ns, sizeof *srt, cmp_desc);
            for (uint32_t s = 0; s < ns && s < 12; s++) lb_add(&l, "%s %llu", g_cfg.kind_name[srt[s][1]], (unsigned long long)srt[s][0]);
            lb_flush(&l);
        }
        for (uint32_t i = 0; i <= VKN_MT_THREADS; i++) {
            if (!s_thr_calls[i]) continue;
            vkn_mt_thr *t = atomic_load_explicit(&g_thr[i], memory_order_acquire); char nm[32], head[96];
            snprintf(head, sizeof head, "mt thread tid %d '%s'/10s: ", t->tid, thr_name(t, nm, sizeof nm));
            l = (lb_t){.head = head};
            lb_add(&l, "%llu calls", (unsigned long long)s_thr_calls[i]);
            ns = 0;
            for (uint32_t c = 0; c <= nc; c++) if (s_thr_ctx[(size_t)i * g_nc1 + c]) { srt[ns][0] = s_thr_ctx[(size_t)i * g_nc1 + c]; srt[ns][1] = c; ns++; }
            qsort(srt, ns, sizeof *srt, cmp_desc);
            for (uint32_t s = 0; s < ns; s++) lb_add(&l, "%s %llu", srt[s][1] < nc ? g_cfg.ctx_name[srt[s][1]] : "(not a context)", (unsigned long long)srt[s][0]);
            lb_flush(&l);
        }
        free(srt);
    lists_done:;
    }
    free(kc);
    pthread_mutex_unlock(&g_census_mu);
}

// ---- Vulkan ----
static int g_vk;   // 1 = pools made (under g_census_mu)
int vkn_mt_vk_ready(void) { return __atomic_load_n(&g_vk, __ATOMIC_ACQUIRE); }
int vkn_mt_vk_init(void) {
    if (!g_on) return -2;
    if (vkn_mt_vk_ready()) return 0;
    const vkn_dev *d = vkn_device(); if (!d) return -1;
    pthread_mutex_lock(&g_census_mu);
    int r = 0;
    if (!g_vk) {
        uint32_t c = 0;
        for (; c < g_cfg.nctx; c++) {
            const VkCommandPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
                                                .queueFamilyIndex = d->family};
            if (vkCreateCommandPool(d->dev, &pi, NULL, &g_ctx[c].pool) != VK_SUCCESS) break;
            const VkCommandBufferAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = g_ctx[c].pool,
                                                    .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = VKN_MT_RING};
            if (vkAllocateCommandBuffers(d->dev, &ai, g_ctx[c].cb) != VK_SUCCESS) { vkDestroyCommandPool(d->dev, g_ctx[c].pool, NULL); g_ctx[c].pool = VK_NULL_HANDLE; break; }
        }
        if (c < g_cfg.nctx) {
            vkn_logf(RED "mt: command pool / buffers of context %s failed: no recorder pools", g_cfg.ctx_name[c]);
            while (c--) { vkDestroyCommandPool(d->dev, g_ctx[c].pool, NULL); g_ctx[c].pool = VK_NULL_HANDLE; memset(g_ctx[c].cb, 0, sizeof g_ctx[c].cb); }
            r = -2;
        } else {
            __atomic_store_n(&g_vk, 1, __ATOMIC_RELEASE);
            vkn_logf("mt: %u recorder pools (one VkCommandPool per context, %d primary buffers each, queue family %u)", g_cfg.nctx, VKN_MT_RING, d->family);
        }
    }
    pthread_mutex_unlock(&g_census_mu);
    return r;
}
VkCommandBuffer vkn_mt_vk_cb(uint32_t ctx) {
    if (ctx >= g_cfg.nctx || !vkn_mt_vk_ready()) return VK_NULL_HANDLE;
    return g_ctx[ctx].cb[atomic_load_explicit(&g_ctx[ctx].slot, RLX) % VKN_MT_RING];
}
VkCommandBuffer vkn_mt_vk_cb_slot(uint32_t ctx, uint32_t slot) {   // [2.1]
    if (ctx >= g_cfg.nctx || !vkn_mt_vk_ready()) return VK_NULL_HANDLE;
    return g_ctx[ctx].cb[slot % VKN_MT_RING];
}
int vkn_mt_vk_begin(uint32_t ctx) {
    const VkCommandBuffer cb = vkn_mt_vk_cb(ctx); if (!cb) return -1;
    if (vkResetCommandBuffer(cb, 0) != VK_SUCCESS) return -2;
    const VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    return vkBeginCommandBuffer(cb, &bi) == VK_SUCCESS ? 0 : -2;
}
int vkn_mt_vk_end(uint32_t ctx) {
    const VkCommandBuffer cb = vkn_mt_vk_cb(ctx); if (!cb) return -1;
    return vkEndCommandBuffer(cb) == VK_SUCCESS ? 0 : -2;
}
void vkn_mt_vk_fini(void) {
    const vkn_dev *d = vkn_device();
    pthread_mutex_lock(&g_census_mu);
    if (g_vk && d)
        for (uint32_t c = 0; c < g_cfg.nctx; c++) { vkDestroyCommandPool(d->dev, g_ctx[c].pool, NULL); g_ctx[c].pool = VK_NULL_HANDLE; memset(g_ctx[c].cb, 0, sizeof g_ctx[c].cb); }
    __atomic_store_n(&g_vk, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_census_mu);
}

// ---- the lock-free read table ----
struct vkn_mt_map { _Atomic uint64_t *key; _Atomic uint32_t *val; uint32_t cap; _Atomic uint32_t n; pthread_mutex_t mu; };
static inline uint32_t map_h(uint64_t k) { k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33; return (uint32_t)k; }
vkn_mt_map *vkn_mt_map_new(uint32_t cap) {
    uint32_t c = 16; while (c < cap && c < (1u << 30)) c <<= 1;
    vkn_mt_map *m = calloc(1, sizeof *m); if (!m) return NULL;
    m->key = calloc(c, sizeof *m->key); m->val = calloc(c, sizeof *m->val);
    if (!m->key || !m->val) { free(m->key); free(m->val); free(m); return NULL; }
    m->cap = c; pthread_mutex_init(&m->mu, NULL);
    return m;
}
int vkn_mt_map_put(vkn_mt_map *m, uint64_t key, uint32_t val) {
    if (!m || !key) return -1;
    pthread_mutex_lock(&m->mu);
    int r = -1;
    const uint32_t mask = m->cap - 1;
    for (uint32_t i = map_h(key) & mask, n = 0; n < m->cap; i = (i + 1) & mask, n++) {
        const uint64_t k = atomic_load_explicit(&m->key[i], RLX);
        if (k == key) { atomic_store_explicit(&m->val[i], val, memory_order_release); r = 0; break; }
        if (!k) {
            if (atomic_load_explicit(&m->n, RLX) + 1 > m->cap - m->cap / 4) break;   // keep a quarter empty: probes stay short
            atomic_store_explicit(&m->val[i], val, RLX);
            atomic_store_explicit(&m->key[i], key, memory_order_release);   // publishes val
            atomic_fetch_add_explicit(&m->n, 1, RLX); r = 0; break;
        }
    }
    pthread_mutex_unlock(&m->mu);
    return r;
}
int vkn_mt_map_get(const vkn_mt_map *m, uint64_t key, uint32_t *val) {
    if (!m || !key) return 0;
    const uint32_t mask = m->cap - 1;
    for (uint32_t i = map_h(key) & mask, n = 0; n < m->cap; i = (i + 1) & mask, n++) {
        const uint64_t k = atomic_load_explicit(&m->key[i], memory_order_acquire);
        if (k == key) { *val = atomic_load_explicit(&m->val[i], memory_order_acquire); return 1; }
        if (!k) return 0;
    }
    return 0;
}
uint32_t vkn_mt_map_count(const vkn_mt_map *m) { return m ? atomic_load_explicit(&m->n, RLX) : 0; }
#endif
