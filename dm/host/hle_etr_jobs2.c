// [jobs2 3.12] The game's job system from the worker loop: the spin before a worker sleeps (DM_JOB_PARK_US, live A/B DM_JOB_PARK_AB),
// its sleeps counted per worker, the chain of a frame's jobs from the job trace ring (with DM_ETR_JOBPROF), the priority of listed job
// functions at creation (DM_JOB_PRIO_LIST, live A/B DM_JOB_PRIO_AB), the door for the recording pieces on idle workers (parrec ONJOBS),
// and, with dup's job census DM_ETR_JOBPROF=1 (hle_etr_jobprof.c: what takes the workers' time), the chain of a frame's jobs before the recording.
// The study: docs/JOBS_STUDY_2026-12-03.md. main = main.raw of update v983040 (main+X below).
//
// The worker loop main+0x2d1be78 (study 1.3): an idle worker spins reading the pool state; the limit is x21 = jobs_parkAfterUs * freq /
// 1e6, computed ONCE when the thread starts (0x2d1bf78 ldrsw x20, [cvar, #8]); at 0x2d1c060 (after GetSystemTick) `cbz x23` starts the
// spin window, `add x8, x23, x21; cmp x0, x8; b.ge 0x2d1c12c` ends it into the sleep (sleepers +1, AcquireSemaphore of the group,
// 0x2d1c168). The four words at 0x2d1c060 jump (ldr x16 / br x16, x16 is free after the bl) to our trampoline, which reads the limit
// from a host cell on every spin step (< 0 = x21, the game's own) and, while the help flag of the cell is up, lets a group-0 worker call
// the host's help function (parrec's pieces) before it spins on: so the limit changes on the fly and from the start, without +set.
// The four words at 0x2d1c17c (after the sleep: the sleep total, the start slot cleared, b 0x2d1c070) do the same and count the sleep in
// a host line of the worker (x25 = its index). Registers: x8-x10 / x16 / x17 are dead at both sites (each path from 0x2d1c070 sets them
// before it reads them; host-tested by tools/jobs2_loop_check.py in unicorn on main.raw). [sp, #0x28] holds the guest TLS block (the
// worker's index at +0x40, its group at +0x44).
// Job creation 0x2d17200(manager, decl {fn, arg, ..}, priority w2): the record runs 0x2d173b0 = decl.fn(decl.arg); its prologue (4 words,
// no pc-relative) jumps to a trampoline that looks decl.fn up in a host table and, on a hit, sets w2 to the listed priority (counted).
// Jobs added to a job list later take the list's priority instead (0x2d19adc, often inlined): those are not moved (the census shows the
// priority each function was PUSHED with, so a miss is visible).
// The chain census (with DM_ETR_JOBPROF=1, dup's census; both read the trace ring of hle_svc.c, DM_JOBTRACE=1: Push / Pop / Run (the
// function at run, x24) / RunEnd / semaphores) plus one more hook of ours, the wrapper's entry (0x2d173b0, event 14 "Inner" = decl.fn
// on the thread that just started the job; dup's census names those jobs by it too); every 2 ms the new entries are folded: push -> pop
// by priority (the popper awake / just woken), and per frame the chain that ends at the pre-pass recording job (0x326c610): who pushed
// it while running what, back to a job pushed by a thread outside the pool (the frame's start). The functions on the chain = the list
// for DM_JOB_PRIO_LIST (variant Г). One line every 10 s ("[jobs] chain/10s [jobs2]").
#include "hle_etr_jobs2.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

const uint32_t etr_j2_park_words[4]  = {0xb4000637u, 0x8b1502e8u, 0xeb08001fu, 0x5400060au};   // cbz x23, +0xc4; add x8, x23, x21; cmp x0, x8; b.ge +0xc0
const uint32_t etr_j2_sleep_words[4] = {0x8b090108u, 0xf9000148u, 0xf90002dfu, 0x17ffffbau};   // add x8, x8, x9; str x8, [x10]; str xzr, [x22]; b -0x118
const uint32_t etr_j2_prio_words[4]  = {0xa9bc7bfdu, 0xf9000bf7u, 0x910003fdu, 0xa90257f6u};   // stp x29, x30, [sp, #-0x40]!; str x23, [sp, #0x10]; mov x29, sp; stp x22, x21, [sp, #0x20]
const uint32_t etr_j2_wrap_words[4] = {0xa9bd7bfdu, 0xf9000bf5u, 0x910003fdu, 0xa9024ff4u};   // stp x29, x30, [sp, #-0x30]!; str x21, [sp, #0x10]; mov x29, sp; stp x20, x19, [sp, #0x20]

// ---- encoders ----
static uint32_t e_ldrlit(int rt, int from, int to) { return 0x58000000u | ((uint32_t)(to - from) & 0x7ffffu) << 5 | (uint32_t)rt; }   // ldr xT, literal
static uint32_t e_b(int from, int to) { return 0x14000000u | ((uint32_t)(to - from) & 0x3ffffffu); }
static uint32_t e_bcond(int cond, int from, int to) { return 0x54000000u | ((uint32_t)(to - from) & 0x7ffffu) << 5 | (uint32_t)cond; }
static uint32_t e_cbz(int sf, int nz, int rt, int from, int to) { return (sf ? 0xb4000000u : 0x34000000u) | (nz ? 0x01000000u : 0) | ((uint32_t)(to - from) & 0x7ffffu) << 5 | (uint32_t)rt; }
static uint32_t e_tbz63(int rt, int from, int to) { return 0xb6f80000u | ((uint32_t)(to - from) & 0x3fffu) << 5 | (uint32_t)rt; }   // tbz xT, #63
static void lit64(uint32_t *t, int at, uint64_t v) { t[at] = (uint32_t)v; t[at + 1] = (uint32_t)(v >> 32); }
enum { C_EQ = 0, C_NE = 1, C_GE = 10 };
#define NOP 0xd503201fu
#define BR16 0xd61f0200u
void etr_j2_absjump(uint32_t *w, uint64_t target) { w[0] = 0x58000050u; w[1] = BR16; w[2] = (uint32_t)target; w[3] = (uint32_t)(target >> 32); }
int64_t etr_j2_us_ticks(int64_t us) { return us * 192 / 10; }

// The park trampoline (36 words). Entry from 0x2d1c060 with x0 = now (ticks), x23 = the spin start (0 = none), x21 = the game's limit.
int etr_j2_park_tramp(uint32_t *t, int cap, uint64_t mb, uint64_t cell, uint64_t help_fn) {
    (void)help_fn;   // (read from the cell at +16: parrec installs it later)
    enum { L_SPIN = 3, L_BACK = 11, L_START = 13, L_SLEEP = 15, L_HELP = 17, A_CELL = 28, A_BACK = 30, A_START = 32, A_SLEEP = 34, N = 36 };
    if (cap < N) return 0;
    t[0] = e_ldrlit(16, 0, A_CELL);          // ldr x16, cell
    t[1] = 0xb9400a11u;                      // ldr w17, [x16, #8]      the help flag
    t[2] = e_cbz(0, 1, 17, 2, L_HELP);       // cbnz w17, help
    t[3] = e_cbz(1, 0, 23, 3, L_START);      // spin: cbz x23, start     (the original's first word)
    t[4] = e_ldrlit(16, 4, A_CELL);          // ldr x16, cell           (again: the help call took it)
    t[5] = 0xf9400211u;                      // ldr x17, [x16]          the limit in ticks
    t[6] = e_tbz63(17, 6, 8);                // tbz x17, #63, +2
    t[7] = 0xaa1503f1u;                      // mov x17, x21            (< 0: the game's own)
    t[8] = 0x8b1102e8u;                      // add x8, x23, x17
    t[9] = 0xeb08001fu;                      // cmp x0, x8
    t[10] = e_bcond(C_GE, 10, L_SLEEP);      // b.ge sleep
    t[11] = e_ldrlit(16, 11, A_BACK); t[12] = BR16;     // back: 0x2d1c070 (the loop's re-check)
    t[13] = e_ldrlit(16, 13, A_START); t[14] = BR16;    // start: 0x2d1c124 (mov x23, x0; b 0x2d1c070)
    t[15] = e_ldrlit(16, 15, A_SLEEP); t[16] = BR16;    // sleep: 0x2d1c12c
    t[17] = 0xf94017f1u;                     // help: ldr x17, [sp, #0x28]   the guest TLS block
    t[18] = 0x39411231u;                     // ldrb w17, [x17, #0x44]       the worker's group
    t[19] = e_cbz(0, 1, 17, 19, L_SPIN);     // cbnz w17, spin               (not group 0: a 128 KB stack in the Switch layout)
    t[20] = 0xa9bf7be0u;                     // stp x0, x30, [sp, #-16]!     (the tick and lr kept)
    t[21] = 0xf9400a10u;                     // ldr x16, [x16, #16]          the help function
    t[22] = 0xd63f0200u;                     // blr x16                      (C ABI: x19-x29 kept; x1-x18 are dead at 0x2d1c070 and in the spin)
    t[23] = 0xaa0003f1u;                     // mov x17, x0
    t[24] = 0xa8c17be0u;                     // ldp x0, x30, [sp], #16
    t[25] = e_cbz(0, 0, 17, 25, L_SPIN);     // cbz w17, spin                (nothing done: the window goes on and ends as before)
    t[26] = 0xaa1f03f7u;                     // mov x23, xzr                 (it worked: a new spin window)
    t[27] = e_b(27, L_BACK);
    lit64(t, A_CELL, cell); lit64(t, A_BACK, mb + ETR_J2_PARK_BACK); lit64(t, A_START, mb + ETR_J2_PARK_START); lit64(t, A_SLEEP, mb + ETR_J2_PARK_SLEEP);
    return N;
}
// The sleep counter (22 words). Entry from 0x2d1c17c: the displaced words, then counters[x25 & 7] += 1 (its own line); with the cell's
// respin flag x23 = 0 (the game keeps the old spin start, so a woken worker that finds no job sleeps again at once); back to 0x2d1c070.
int etr_j2_sleep_tramp(uint32_t *t, int cap, uint64_t mb, uint64_t counters, uint64_t cell) {
    enum { A_CNT = 16, A_BACK = 18, A_CELL = 20, N = 22 };
    if (cap < N) return 0;
    t[0] = etr_j2_sleep_words[0]; t[1] = etr_j2_sleep_words[1]; t[2] = etr_j2_sleep_words[2];
    t[3] = e_ldrlit(16, 3, A_CNT);           // ldr x16, counters
    t[4] = 0x92400b29u;                      // and x9, x25, #7
    t[5] = 0x8b091a10u;                      // add x16, x16, x9, lsl #6
    t[6] = 0xf9400209u;                      // ldr x9, [x16]
    t[7] = 0x91000529u;                      // add x9, x9, #1
    t[8] = 0xf9000209u;                      // str x9, [x16]     (one writer: the worker itself)
    t[9] = e_ldrlit(16, 9, A_CELL);          // ldr x16, cell
    t[10] = 0xb9400e09u;                     // ldr w9, [x16, #12]   respin
    t[11] = e_cbz(0, 0, 9, 11, 13);          // cbz w9, +2
    t[12] = 0xaa1f03f7u;                     // mov x23, xzr
    t[13] = e_ldrlit(16, 13, A_BACK); t[14] = BR16; t[15] = NOP;
    lit64(t, A_CNT, counters); lit64(t, A_BACK, mb + ETR_J2_PARK_BACK); lit64(t, A_CELL, cell);
    return N;
}
// The priority table lookup at job creation (26 words). Entry from 0x2d17200: x1 = the declaration, w2 = the priority; x9-x17 free.
int etr_j2_prio_tramp(uint32_t *t, int cap, uint64_t mb, uint64_t tab, int lse) {
    enum { L_LOOP = 5, L_HIT = 11, L_DONE = 15, A_TAB = 22, A_BACK = 24, N = 26 };
    if (cap < N) return 0;
    t[0] = e_ldrlit(16, 0, A_TAB);           // ldr x16, tab
    t[1] = 0xb9400209u;                      // ldr w9, [x16]          n (0 = off)
    t[2] = e_cbz(0, 0, 9, 2, L_DONE);        // cbz w9, done
    t[3] = 0xf940002au;                      // ldr x10, [x1]          decl.fn
    t[4] = 0x9100220bu;                      // add x11, x16, #8       &fn[0]
    t[5] = 0xf840856cu;                      // loop: ldr x12, [x11], #8
    t[6] = 0xeb0a019fu;                      // cmp x12, x10
    t[7] = e_bcond(C_EQ, 7, L_HIT);
    t[8] = 0x71000529u;                      // subs w9, w9, #1
    t[9] = e_bcond(C_NE, 9, L_LOOP);
    t[10] = e_b(10, L_DONE);
    t[11] = 0xb9403962u;                     // hit: ldr w2, [x11, #56]   prio[i] (x11 = &fn[i + 1])
    if (lse) {
    t[12] = 0x9102220du;                     // add x13, x16, #136      &hits
    t[13] = 0xd280002eu;                     // mov x14, #1
    t[14] = 0xf82e01bfu;                     // stadd x14, [x13]
    } else {   // [relmods 3.12, APP-04] ARMv8.0 cores (no LSE: stadd = SIGILL): the same 3 words as ldr / add / str (a diagnostic count; a rare lost hit is fine)
    t[12] = 0xf940460eu;                     // ldr x14, [x16, #136]
    t[13] = 0x910005ceu;                     // add x14, x14, #1
    t[14] = 0xf900460eu;                     // str x14, [x16, #136]
    }
    t[15] = etr_j2_prio_words[0]; t[16] = etr_j2_prio_words[1]; t[17] = etr_j2_prio_words[2]; t[18] = etr_j2_prio_words[3];   // done: the prologue
    t[19] = e_ldrlit(16, 19, A_BACK); t[20] = BR16; t[21] = NOP;
    lit64(t, A_TAB, tab); lit64(t, A_BACK, mb + ETR_J2_PRIO_BACK);
    return N;
}
// The wrapper's entry (28 words): one ring entry {sem = decl.fn, tp, lr, arg = decl, tick, fn 14} (the ring of hle_svc.c, its ldadd), the prologue, back.
int etr_j2_inner_tramp(uint32_t *t, int cap, uint64_t mb, uint64_t ring) {
    enum { A_RING = 24, A_BACK = 26, N = 28 };
    if (cap < N) return 0;
    static const uint32_t body[17] = {0xd2800031u, 0xf8310211u, 0x92404631u, 0x91010210u, 0x8b111a10u,   // movz x17, #1; ldadd; and #0x3ffff; add #64; add lsl #6
                                      0xf9400011u, 0xf9000211u,                                           // ldr x17, [x0]; str x17, [x16]       decl.fn
                                      0xd53bd051u, 0xf9000611u, 0xf9000a1eu, 0xf9000e00u,                 // tpidr -> +8; x30 -> +16; x0 -> +24
                                      0xd53be051u, 0xf9001211u, 0xd28001d1u, 0xf9001611u,                 // cntvct -> +32; movz x17, #14 -> +40
                                      0xf9001a1fu, 0xf9001e1fu};                                          // +48, +56 = 0
    t[0] = e_ldrlit(16, 0, A_RING);
    memcpy(t + 1, body, sizeof body);
    for (int k = 0; k < 4; k++) t[18 + k] = etr_j2_wrap_words[k];
    t[22] = e_ldrlit(16, 22, A_BACK); t[23] = BR16;
    lit64(t, A_RING, ring); lit64(t, A_BACK, mb + ETR_J2_WRAP + 16);
    return N;
}

int etr_j2_parse_list(const char *s, uint64_t *off, uint64_t *prio, int cap) {
    int n = 0;
    while (s && *s && n < cap) {
        while (*s == ' ' || *s == ',' || *s == ';') s++;
        if (!*s) break;
        if (!strncmp(s, "main+", 5)) s += 5;
        char *e; const unsigned long long v = strtoull(s, &e, 16);
        if (e == s) { while (*s && *s != ',' && *s != ';') s++; continue; }   // (not a number: skipped)
        uint64_t p = 0; s = e;
        if (*s == ':') { p = strtoull(s + 1, &e, 0); s = e; if (p > 5) p = 5; }
        off[n] = v; prio[n] = p; n++;
        while (*s && *s != ',' && *s != ';') s++;
    }
    return n;
}
int etr_j2_ab_phase(int64_t ab_s, uint64_t mono_s) { return ab_s <= 0 ? 1 : ((mono_s / (uint64_t)ab_s) & 1) == 0; }

// ---- the census ----
int etr_j2_prof_init(etr_j2_prof *p, uint64_t main_base) {
    memset(p, 0, sizeof *p);
    p->main_base = main_base; p->wrap = main_base + ETR_J2_WRAP;
    p->rec = calloc(ETR_J2_REC, sizeof *p->rec);
    return p->rec ? 0 : -1;
}
void etr_j2_prof_free(etr_j2_prof *p) { free(p->rec); p->rec = NULL; }
static int th_of(etr_j2_prof *p, uint64_t tp) {
    for (int i = 0; i < ETR_J2_THR; i++) { if (p->th[i].tp == tp) return i; if (!p->th[i].tp) { p->th[i].tp = tp; return i; } }
    return ETR_J2_THR - 1;   // (more threads than slots: they share the last one)
}
static etr_j2_fnrow *row(etr_j2_prof *p, uint64_t fn) {
    unsigned h = (unsigned)((fn * 0x9e3779b97f4a7c15ull) >> 58) % ETR_J2_FN_TOP;
    for (int k = 0; k < ETR_J2_FN_TOP; k++, h = (h + 1) % ETR_J2_FN_TOP) {
        if (p->fns[h].fn == fn) return &p->fns[h];
        if (!p->fns[h].fn) { p->fns[h].fn = fn; return &p->fns[h]; }
    }
    p->fns_over++; return NULL;
}
// the chain that ends at record idx (the pre-pass job, started at its .run): back through the pushers
static void chain(etr_j2_prof *p, uint32_t idx) {
    uint32_t cur = idx; uint64_t start = p->rec[cur].run; int links = 0, cut = 0; uint64_t ex = 0, qu = 0;
    for (; links < ETR_J2_CHAIN; links++) {
        const uint64_t push = p->rec[cur].push, run = p->rec[cur].run;
        if (!push || push > run) { cut = 1; break; }   // (never pushed in this window, or the index was reused)
        const uint64_t q = run - push; qu += q; start = push;
        etr_j2_fnrow *rc = row(p, p->rec[cur].fn); if (rc) rc->chain_queue += q;
        const uint32_t pi = p->rec[cur].pusher_idx;
        if (!pi) break;   // pushed by a thread that ran no job (the frame's start: the main thread / a submitter)
        const uint64_t prun = p->rec[pi].run;
        if (!prun || prun > push || push - prun > 19200000ull / 10) { cut = 1; break; }   // (reused, or longer than 100 ms: not this frame)
        const uint64_t x = push - prun; ex += x; start = prun;
        etr_j2_fnrow *rp = row(p, p->rec[pi].fn); if (rp) { rp->chain_n++; rp->chain_exec += x; }
        cur = pi;
    }
    if (links == ETR_J2_CHAIN) cut = 1;
    p->chain_n++; p->chain_ticks += p->rec[idx].run - start; p->chain_links += (uint64_t)links; p->chain_exec += ex; p->chain_queue += qu; p->chain_cut += (uint64_t)cut;
}
static void set_fn(etr_j2_prof *p, uint32_t idx, uint64_t fn) {
    p->rec[idx].fn = fn;
    if (fn == p->main_base + ETR_J2_PREPASS_JOB) { p->frames++; chain(p, idx); }
}
void etr_j2_prof_feed(etr_j2_prof *p, const etr_jt_ev *e) {
    p->events++;
    const int t = th_of(p, e->tp);
    switch (e->fn) {
    case ETR_JT_ACQ:
        p->th[t].acq = e->lr - p->main_base == 0x2d1c16c;   // the worker's sleep: its next pop is "just woken"
        return;
    case ETR_JT_PUSH: {
        const uint32_t i = (uint32_t)(e->sem & 0x3ffff); if (!i) return;
        p->rec[i].push = e->tick; p->rec[i].popped = 0; p->rec[i].run = 0; p->rec[i].end = 0; p->rec[i].fn = 0;
        p->rec[i].prio = (uint8_t)(e->sem >> 18 & 7);
        p->rec[i].pusher_idx = (uint32_t)p->th[t].last_idx; p->rec[i].pusher = e->tp;
        return; }
    case ETR_JT_POP: {
        const uint32_t i = (uint32_t)(e->sem & 0x3ffff); if (!i) return;
        const int w = p->th[t].acq != 0; p->th[t].acq = 0;
        if (p->rec[i].push && !p->rec[i].popped && e->tick >= p->rec[i].push) {
            const int pr = p->rec[i].prio < 6 ? p->rec[i].prio : 5;
            p->qwait[pr][w] += e->tick - p->rec[i].push; p->qwait_n[pr][w]++;
        }
        p->rec[i].popped = e->tick; p->rec[i].woke = (uint8_t)w;
        return; }
    case ETR_JT_RUN: case ETR_JT_RUNPAR: {
        const uint32_t i = (uint32_t)(e->sem & 0x3ffff); if (!i) return;
        p->runs++;
        p->th[t].last_idx = i; p->th[t].last_tick = e->tick;
        p->rec[i].run = e->tick; p->rec[i].end = 0;
        const uint64_t fn = e->x24;   // the function at run (hle_svc.c's Run hook stores x8 there)
        if (!fn) p->lost_fn++;
        if (fn && fn != p->wrap) set_fn(p, i, fn); else p->rec[i].fn = fn;   // (the wrapper: its Inner names the function)
        return; }
    case 14: {   // Inner: decl.fn of the job this thread just started
        const uint32_t i = (uint32_t)p->th[t].last_idx;
        if (i && p->rec[i].fn == p->wrap && !p->rec[i].end) set_fn(p, i, e->sem);
        return; }
    case ETR_JT_RUNEND: {
        const uint32_t i = (uint32_t)p->th[t].last_idx;
        if (!i || p->rec[i].end || !p->rec[i].run) return;   // (RunEnd repeats on the completion's retries: the first one counts)
        p->rec[i].end = e->tick;
        etr_j2_fnrow *r = row(p, p->rec[i].fn ? p->rec[i].fn : 1);
        if (r) { r->n++; r->ticks += e->tick - p->rec[i].run; r->push_prio[p->rec[i].prio < 6 ? p->rec[i].prio : 5]++; }
        return; }
    default: return;
    }
}
static int cmp_chain(const void *a, const void *b) { const etr_j2_fnrow *x = a, *y = b; const uint64_t u = x->chain_exec + x->chain_queue, v = y->chain_exec + y->chain_queue; return u < v ? 1 : u > v ? -1 : 0; }
int etr_j2_prof_line(etr_j2_prof *p, uint64_t hz, char *b, size_t n) {
    if (!hz) hz = 19200000;
    const double f = p->frames ? (double)p->frames : 1.0, ms = 1000.0 / (double)hz;
    size_t o = 0;
#define OUT(...) do { if (o < n) o += (size_t)snprintf(b + o, n - o, __VA_ARGS__); } while (0)
    OUT("[jobs] chain/10s [jobs2]: %llu frames (pre-pass jobs); trace events %.0f a frame, jobs run %.0f a frame (no function %llu); push->pop ms by priority awake/woken:",
        (unsigned long long)p->frames, (double)p->events / f, (double)p->runs / f, (unsigned long long)p->lost_fn);
    for (int q = 0; q < 6; q++) if (p->qwait_n[q][0] || p->qwait_n[q][1])
        OUT(" p%d %.3f/%.3f (%.1f/%.1f a frame)", q, p->qwait_n[q][0] ? (double)p->qwait[q][0] * ms / (double)p->qwait_n[q][0] : 0.0,
            p->qwait_n[q][1] ? (double)p->qwait[q][1] * ms / (double)p->qwait_n[q][1] : 0.0, (double)p->qwait_n[q][0] / f, (double)p->qwait_n[q][1] / f);
    const double cn = p->chain_n ? (double)p->chain_n : 1.0;
    OUT("; chain to the pre-pass recording: %.2f ms (%.1f links; jobs ran %.2f ms, waited in queues %.2f ms; cut %llu of %llu)",
        (double)p->chain_ticks * ms / cn, (double)p->chain_links / cn, (double)p->chain_exec * ms / cn, (double)p->chain_queue * ms / cn,
        (unsigned long long)p->chain_cut, (unsigned long long)p->chain_n);
    etr_j2_fnrow s[ETR_J2_FN_TOP]; memcpy(s, p->fns, sizeof s);
    qsort(s, ETR_J2_FN_TOP, sizeof *s, cmp_chain);
    OUT("; on the chain (ran / queued ms a frame, prio pushed):");
    for (int k = 0; k < 10 && s[k].fn && (s[k].chain_exec || s[k].chain_queue); k++) {
        int pp = 0; for (int q = 1; q < 6; q++) if (s[k].push_prio[q] > s[k].push_prio[pp]) pp = q;
        OUT(" main+%#llx %.2f/%.2f p%d", (unsigned long long)(s[k].fn - p->main_base), (double)s[k].chain_exec * ms / cn, (double)s[k].chain_queue * ms / cn, pp);
    }
    if (p->fns_over) OUT("; functions over the table %llu", (unsigned long long)p->fns_over);
#undef OUT
    // the window starts again (the record table stays: chains cross windows)
    p->events = p->runs = p->frames = p->lost_fn = p->fns_over = 0;
    memset(p->qwait, 0, sizeof p->qwait); memset(p->qwait_n, 0, sizeof p->qwait_n); memset(p->fns, 0, sizeof p->fns);
    p->chain_ticks = p->chain_links = p->chain_n = p->chain_exec = p->chain_queue = p->chain_cut = 0;
    return (int)o;
}

// ======================================================================== the phone (Eternal, aarch64)
#if defined(DM_GAME_ETERNAL) && defined(__aarch64__) && !defined(DM_J2_HOSTTEST)
#include "dm.h"
#include "dm_cpu.h"   // [relmods 3.12] port-common lse-select (APP-04)
#include "hle_etr_jobs.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>

static etr_j2_cell g_cell __attribute__((aligned(64))) = {.limit = -1};
static uint64_t g_sleeps[8][8] __attribute__((aligned(64)));
static etr_j2_prio_tab g_prio __attribute__((aligned(64)));
static uint8_t *g_mb; static int g_park_on, g_prio_n; static int64_t g_park_us = -1, g_park_ab, g_prio_ab;
static uint64_t g_prio_fn[ETR_J2_PRIO_MAX], g_prio_p[ETR_J2_PRIO_MAX];
const void *dm_jobtrace_ring(uint64_t *entries) __attribute__((weak));   // hle_svc.c: {u64 idx; u64 pad[7]; entries}
int dm_jobtrace_mode(void) __attribute__((weak));
uint64_t dm_nvn_frame_count(void) __attribute__((weak));
int dm_nativeos_sem_release(void *s, int n);
void *dm_nativeos_lookup(const char *name);

int etr_j2_park_live_us(void) { const int64_t l = __atomic_load_n(&g_cell.limit, __ATOMIC_RELAXED); return l < 0 ? -1 : (int)(l * 10 / 192); }
uint64_t etr_j2_sleeps(int i) { return i >= 0 && i < 8 ? __atomic_load_n(&g_sleeps[i][0], __ATOMIC_RELAXED) : 0; }
int etr_j2_help_install(void *fn) {
    if (!g_park_on || !fn) return -1;
    __atomic_store_n(&g_cell.help_fn, (uint64_t)(uintptr_t)fn, __ATOMIC_RELEASE);
    return 0;
}
void etr_j2_help_flag(int on) { if (g_park_on) __atomic_store_n(&g_cell.help, on ? 1u : 0u, __ATOMIC_RELEASE); }
int etr_j2_wake(int n) {
    if (!g_mb || n <= 0) return 0;
    static int avail = -1;
    if (avail < 0) avail = dm_nativeos_lookup("_ZN2nn2os16ReleaseSemaphoreEPNS0_13SemaphoreTypeEi") != NULL;   // (else a count taken down would lose a sleeper)
    if (!avail) return 0;
    uint64_t *pool = (uint64_t *)(g_mb + ETR_JOBS_MG_OFF + ETR_JOBS_POOL_OFF);
    void *sem = (void *)(uintptr_t)__atomic_load_n(&pool[3], __ATOMIC_ACQUIRE);   // group 0's semaphore (+0x18)
    if (!sem) return 0;
    uint64_t o = __atomic_load_n(pool, __ATOMIC_ACQUIRE), nw; int k;
    do { const int sl = (int)(o >> 12 & 63); k = sl < n ? sl : n; if (!k) return 0; nw = o - ((uint64_t)k << 12);
    } while (!__atomic_compare_exchange_n(pool, &o, nw, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
    dm_nativeos_sem_release(sem, k);   // (the engine's own wake: the count down first, then the semaphore)
    return k;
}

static int patch4(uint8_t *at, const uint32_t *want, uint64_t target) {
    const uintptr_t pg = (uintptr_t)getpagesize(), lo = (uintptr_t)at & ~(pg - 1), hi = ((uintptr_t)at + 16 + pg - 1) & ~(pg - 1);
    if (memcmp(at, want, 16)) return -1;
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) return -2;
    uint32_t w[4]; etr_j2_absjump(w, target);
    // (the literal first, then the branch words: a thread in these 4 words meanwhile runs either the old or the new sequence)
    memcpy(at + 8, w + 2, 8); __atomic_thread_fence(__ATOMIC_SEQ_CST); memcpy(at, w, 8);
    if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_EXEC)) die("[jobs2] cannot restore RX of patched game text");
    sys_icache_invalidate(at, 16);
    return 0;
}
static int64_t env_i(const char *n, int64_t d) { const char *e = getenv(n); return e && *e ? strtoll(e, NULL, 0) : d; }
static uint64_t mono_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec; }
static void prio_apply(int on) {
    if (!on) { __atomic_store_n(&g_prio.n, 0u, __ATOMIC_RELEASE); return; }
    for (int i = 0; i < g_prio_n; i++) { g_prio.fn[i] = (uint64_t)(uintptr_t)g_mb + g_prio_fn[i]; g_prio.prio[i] = g_prio_p[i]; }
    __atomic_store_n(&g_prio.n, (uint32_t)g_prio_n, __ATOMIC_RELEASE);
}
static uint64_t cntfrq(void) { uint64_t f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f ? f : 19200000; }

// the thread: the park line every 10 s (and at each A/B change), the chain census of the ring every 2 ms (with DM_ETR_JOBPROF)
static etr_j2_prof g_prof; static int g_prof_on;
static void *j2_thread(void *arg) {
    (void)arg;
    uint64_t t0 = mono_s(), seen = 0, last_sl[8] = {0}, last_tot[8] = {0}, f0 = dm_nvn_frame_count ? dm_nvn_frame_count() : 0;
    int ph_park = -1, ph_prio = -1; char line[2048];
    const uint64_t hz = cntfrq();
    for (;;) {
        usleep(g_prof_on ? 2000 : 100000);
        const uint64_t now = mono_s();
        int changed = 0;
        if (g_park_on && g_park_ab > 0) {   // A/B: the DM_JOB_PARK_US value in even periods, the game's own in odd ones
            const int ph = etr_j2_ab_phase(g_park_ab, now);
            if (ph != ph_park) { if (ph_park >= 0) changed = 1; ph_park = ph; __atomic_store_n(&g_cell.limit, ph ? etr_j2_us_ticks(g_park_us) : -1, __ATOMIC_RELAXED); }
        }
        if (g_prio_n && g_prio_ab > 0) {
            const int ph = etr_j2_ab_phase(g_prio_ab, now);
            if (ph != ph_prio) { if (ph_prio >= 0) changed = 1; ph_prio = ph; prio_apply(ph); }
        }
        if (g_prof_on && dm_jobtrace_ring) {
            uint64_t ne = 0; const uint8_t *rg = (const uint8_t *)dm_jobtrace_ring(&ne);
            const etr_jt_ev *ev = (const etr_jt_ev *)(const void *)(rg + 64); const uint64_t mask = ne - 1, n = __atomic_load_n((const uint64_t *)(const void *)rg, __ATOMIC_ACQUIRE);
            const uint64_t lim = n > 32 ? n - 32 : 0;   // (the newest entries may still be being written)
            if (lim > seen + mask / 2) seen = lim - mask / 2;   // (fell behind: skip)
            for (; seen < lim; seen++) { etr_jt_ev e = ev[seen & mask]; etr_j2_prof_feed(&g_prof, &e); }
        }
        if (!changed && now - t0 < 10) continue;
        const uint64_t f1 = dm_nvn_frame_count ? dm_nvn_frame_count() : 0, df = f1 > f0 ? f1 - f0 : 0; f0 = f1;
        const double fr = df ? (double)df : 1.0;
        if (g_park_on) {
            char lim[48]; const int lu = etr_j2_park_live_us();
            if (lu < 0) snprintf(lim, sizeof lim, "the game's own (50 us)"); else snprintf(lim, sizeof lim, "%d us", lu);
            int o = snprintf(line, sizeof line, "[jobs] park/10s [jobs2]: %llu frames over %llu s; spin before sleep %s%s; sleeps a frame per worker (ms asleep a frame):",
                             (unsigned long long)df, (unsigned long long)(now - t0), lim, g_park_ab > 0 ? (ph_park ? " [A/B: DM_JOB_PARK_US]" : " [A/B: the game's]") : "");
            const uint64_t *pool = (const uint64_t *)(g_mb + ETR_JOBS_MG_OFF + ETR_JOBS_POOL_OFF);
            for (int i = 0; i < ETR_JOBS_WORKERS && o < (int)sizeof line - 64; i++) {
                const uint64_t s = etr_j2_sleeps(i), tot = __atomic_load_n(&pool[0x90 / 8 + i], __ATOMIC_RELAXED);
                o += snprintf(line + o, sizeof line - (size_t)o, " W%d %.1f (%.2f ms)", i + 1, (double)(s - last_sl[i]) / fr, (double)(tot - last_tot[i]) * 1000.0 / 19200000.0 / fr);
                last_sl[i] = s; last_tot[i] = tot;
            }
            LOG("%s", line);
        }
        if (g_prio_n) LOG("[jobs] prio/10s [jobs2]: DM_JOB_PRIO_LIST %d functions %s, jobs moved so far %llu", g_prio_n,
                          __atomic_load_n(&g_prio.n, __ATOMIC_RELAXED) ? "ON" : "off (A/B half)", (unsigned long long)__atomic_load_n(&g_prio.hits, __ATOMIC_RELAXED));
        if (g_prof_on) { etr_j2_prof_line(&g_prof, hz, line, sizeof line); LOG("%s", line); }
        t0 = now;
    }
    return NULL;
}

void dm_etr_jobs2_patch(module_t *m) {
    g_mb = m->base;
    const uint64_t mb = (uint64_t)(uintptr_t)m->base;
    if (m->size < ETR_JOBS_MG_OFF + ETR_JOBS_POOL_OFF + 0xb8 || (m->text_end && m->text_end < ETR_J2_PREPASS_JOB)) { LOG("[jobs2] main image too small: off"); return; }
    uint32_t *t = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (t == MAP_FAILED) { LOG("[jobs2] no trampoline page: off"); return; }
    // every trampoline is built first, the page sealed once, then the sites patched (no page goes non-executable under a running worker)
    const char *pe = getenv("DM_JOB_PARK_US");
    g_park_us = pe && *pe && strcmp(pe, "off") ? strtoll(pe, NULL, 0) : -1;
    g_park_ab = env_i("DM_JOB_PARK_AB", 0);
    g_cell.respin = env_i("DM_JOB_PARK_RESPIN", 0) > 0;   // [jobs2] a woken worker that found no job spins a new window before it sleeps again (default 0 until a run)
    if (g_park_ab > 0 && g_park_us < 0) { LOG("[jobs2] DM_JOB_PARK_AB needs DM_JOB_PARK_US=<us>: no A/B"); g_park_ab = 0; }
    int park = 0, prio = 0, prof = 0;
    if (pe && !strcmp(pe, "off")) LOG("[jobs2] DM_JOB_PARK_US=off: the worker loop not patched (the game's spin 50 us, no sleep count)");
    else if (memcmp(m->base + ETR_J2_PARK_SITE, etr_j2_park_words, 16) || memcmp(m->base + ETR_J2_SLEEP_SITE, etr_j2_sleep_words, 16))
        LOG("[jobs2] the worker loop main+%#x / +%#x is not the expected build (or patched by someone else): park not patched", ETR_J2_PARK_SITE, ETR_J2_SLEEP_SITE);
    else park = etr_j2_park_tramp(t, 40, mb, (uint64_t)(uintptr_t)&g_cell, 0) && etr_j2_sleep_tramp(t + 40, 24, mb, (uint64_t)(uintptr_t)g_sleeps, (uint64_t)(uintptr_t)&g_cell);
    const char *pl = getenv("DM_JOB_PRIO_LIST");
    g_prio_n = pl && *pl ? etr_j2_parse_list(pl, g_prio_fn, g_prio_p, ETR_J2_PRIO_MAX) : 0;
    g_prio_ab = env_i("DM_JOB_PRIO_AB", 0);
    if (g_prio_n && memcmp(m->base + ETR_J2_PRIO_SITE, etr_j2_prio_words, 16)) { LOG("[jobs2] prio: main+%#x is not the expected build: off", ETR_J2_PRIO_SITE); g_prio_n = 0; }
    if (g_prio_n) { prio_apply(g_prio_ab <= 0); prio = etr_j2_prio_tramp(t + 64, 32, mb, (uint64_t)(uintptr_t)&g_prio, dm_cpu_lse()); }
    if (env_i("DM_ETR_JOBPROF", 0) > 0) {
        uint64_t ne = 0;
        if (!dm_jobtrace_ring || !dm_jobtrace_mode || dm_jobtrace_mode() != 1 || !dm_jobtrace_ring(&ne) || !ne || (ne & (ne - 1))) LOG("[jobs2] chain census: needs the full job trace (DM_JOBTRACE=1): off");
        else if (!dm_cpu_lse()) LOG("[jobs2] chain census: its entry takes the ring index with the LSE ldadd, this CPU has no LSE (ARMv8.0; APP-04): off");
        else if (memcmp(m->base + ETR_J2_WRAP, etr_j2_wrap_words, 16)) LOG("[jobs2] prof: the wrapper main+%#x is not the expected build: off", ETR_J2_WRAP);
        else if (etr_j2_prof_init(&g_prof, mb)) LOG("[jobs2] prof: no memory: off");
        else prof = etr_j2_inner_tramp(t + 96, 32, mb, (uint64_t)(uintptr_t)dm_jobtrace_ring(&ne));
    }
    if (!park && !prio && !prof) { munmap(t, 4096); return; }
    if (mprotect(t, 4096, PROT_READ | PROT_EXEC)) { LOG("[jobs2] trampoline mprotect errno %d: off", errno); return; }
    sys_icache_invalidate(t, 4096);
    __atomic_store_n(&g_cell.limit, g_park_us >= 0 && g_park_ab <= 0 ? etr_j2_us_ticks(g_park_us) : -1, __ATOMIC_RELAXED);
    if (park) {
        if (patch4(m->base + ETR_J2_SLEEP_SITE, etr_j2_sleep_words, (uint64_t)(uintptr_t)(t + 40)) || patch4(m->base + ETR_J2_PARK_SITE, etr_j2_park_words, (uint64_t)(uintptr_t)t))
            LOG("[jobs2] park: patch failed (errno %d)", errno);
        else {
            g_park_on = 1;
            LOG("[jobs2] park: the idle worker's spin limit read live from the host (DM_JOB_PARK_US=%s%s), sleeps counted per worker, DM_JOB_PARK_RESPIN=%u (%s); main+%#x / +%#x -> trampolines",
                pe && *pe ? pe : "unset = the game's own 50 us", g_park_ab > 0 ? ", A/B: it and the game's own every DM_JOB_PARK_AB s" : "", g_cell.respin,
                g_cell.respin ? "a woken worker without a job spins again before it sleeps" : "as the game: a woken worker without a job sleeps again at once", ETR_J2_PARK_SITE, ETR_J2_SLEEP_SITE);
        }
    }
    if (prio) {
        if (patch4(m->base + ETR_J2_PRIO_SITE, etr_j2_prio_words, (uint64_t)(uintptr_t)(t + 64))) { LOG("[jobs2] prio: patch failed: off"); g_prio_n = 0; }
        else {
            char b[400]; int o = 0; for (int i = 0; i < g_prio_n && o < 360; i++) o += snprintf(b + o, sizeof b - (size_t)o, " main+%#llx->p%llu", (unsigned long long)g_prio_fn[i], (unsigned long long)g_prio_p[i]);
            LOG("[jobs2] prio: DM_JOB_PRIO_LIST:%s (at creation main+%#x; jobs a list re-prioritises are not moved)%s", b, ETR_J2_PRIO_SITE, g_prio_ab > 0 ? ", A/B every DM_JOB_PRIO_AB s" : "");
        }
    } else g_prio_n = 0;
    if (prof) {
        if (patch4(m->base + ETR_J2_WRAP, etr_j2_wrap_words, (uint64_t)(uintptr_t)(t + 96))) LOG("[jobs2] prof: wrapper patch failed: off");
        else { g_prof_on = 1; LOG("[jobs2] chain census (with DM_ETR_JOBPROF): the trace ring every 2 ms, a line every 10 s; the wrapper main+%#x names the job function (event 14 Inner)", ETR_J2_WRAP); }
    }
    if (g_park_on || g_prio_n || g_prof_on) { pthread_t th; if (pthread_create(&th, NULL, j2_thread, NULL) == 0) pthread_detach(th); }
}
#endif
