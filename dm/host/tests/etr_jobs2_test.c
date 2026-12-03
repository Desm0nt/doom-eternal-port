// [jobs2 3.12] Host test of dm/host/hle_etr_jobs2.c (pure parts): the trampolines' words (branches inside, literals, the displaced words),
// the list parser, the A/B phase, the chain census on synthetic trace events. With an output path it writes the trampolines for a fixed
// base (tramps.bin) for tools/jobs2_loop_check.py, which runs them on main.raw in unicorn (the worker loop and the job creation).
#include "../hle_etr_jobs2.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum { MB = 0x10000000, TB = 0x20000000, CELL = 0x30000000, CNT = 0x30001000, TAB = 0x30002000 };
static uint64_t lit(const uint32_t *t, int at) { return (uint64_t)t[at] | (uint64_t)t[at + 1] << 32; }
// the target of a pc-relative ldr literal / b / b.cond / cbz / tbz at word i (-1 = not one of those)
static int target(const uint32_t *t, int i) {
    const uint32_t w = t[i];
    if ((w & 0xff000000u) == 0x58000000u) return i + (int)((int32_t)(w << 8) >> 13);
    if ((w & 0xfc000000u) == 0x14000000u) return i + (int)((int32_t)(w << 6) >> 6);
    if ((w & 0xff000010u) == 0x54000000u) return i + (int)((int32_t)(w << 8) >> 13);
    if ((w & 0x7e000000u) == 0x34000000u) return i + (int)((int32_t)(w << 8) >> 13);
    if ((w & 0x7e000000u) == 0x36000000u) return i + (int)((int32_t)(w << 13) >> 18);
    return -1;
}
static void t_tramps(const char *out) {
    uint32_t p[64], s[32], r[32], j[4], in[32];
    const int np = etr_j2_park_tramp(p, 64, MB, CELL, 0), ns = etr_j2_sleep_tramp(s, 32, MB, CNT, CELL), nr = etr_j2_prio_tramp(r, 32, MB, TAB, 1);
    const int ni = etr_j2_inner_tramp(in, 32, MB, CNT + 0x800);
    CHECK(np == 36); CHECK(ns == 22); CHECK(nr == 26); CHECK(ni == 28);
    CHECK(lit(in, 24) == CNT + 0x800); CHECK(lit(in, 26) == MB + ETR_J2_WRAP + 16); CHECK(target(in, 0) == 24); CHECK(target(in, 22) == 26);
    for (int k = 0; k < 4; k++) CHECK(in[18 + k] == etr_j2_wrap_words[k]);
    CHECK(etr_j2_park_tramp(p, 20, MB, CELL, 0) == 0);
    // park: literals, every branch inside the trampoline / onto a literal for ldr
    CHECK(lit(p, 28) == CELL); CHECK(lit(p, 30) == MB + ETR_J2_PARK_BACK); CHECK(lit(p, 32) == MB + ETR_J2_PARK_START); CHECK(lit(p, 34) == MB + ETR_J2_PARK_SLEEP);
    CHECK(target(p, 0) == 28); CHECK(target(p, 2) == 17); CHECK(target(p, 3) == 13); CHECK(target(p, 4) == 28); CHECK(target(p, 6) == 8); CHECK(target(p, 10) == 15);
    CHECK(target(p, 11) == 30); CHECK(target(p, 13) == 32); CHECK(target(p, 15) == 34); CHECK(target(p, 19) == 3); CHECK(target(p, 25) == 3); CHECK(target(p, 27) == 11);
    CHECK(p[3] >> 24 == 0xb4u); CHECK((p[3] & 31) == 23);   // cbz x23
    CHECK(p[2] >> 24 == 0x35u); CHECK(p[19] >> 24 == 0x35u); CHECK(p[25] >> 24 == 0x34u);   // cbnz w17 / cbnz w17 / cbz w17
    CHECK((p[10] & 15) == 10);   // b.ge
    // sleep: the three displaced words, then back
    CHECK(s[0] == etr_j2_sleep_words[0] && s[1] == etr_j2_sleep_words[1] && s[2] == etr_j2_sleep_words[2]);
    CHECK(lit(s, 16) == CNT); CHECK(lit(s, 18) == MB + ETR_J2_PARK_BACK); CHECK(lit(s, 20) == CELL); CHECK(target(s, 3) == 16); CHECK(target(s, 9) == 20);
    CHECK(target(s, 11) == 13); CHECK(target(s, 13) == 18); CHECK(s[14] == 0xd61f0200u); CHECK(offsetof(etr_j2_cell, respin) == 12);
    // prio: the loop, the hit, the prologue, back
    CHECK(lit(r, 22) == TAB); CHECK(lit(r, 24) == MB + ETR_J2_PRIO_BACK); CHECK(target(r, 0) == 22); CHECK(target(r, 2) == 15); CHECK(target(r, 7) == 11);
    CHECK(target(r, 9) == 5); CHECK(target(r, 10) == 15); CHECK(target(r, 19) == 24);
    for (int k = 0; k < 4; k++) CHECK(r[15 + k] == etr_j2_prio_words[k]);
    {   // [relmods 3.12, APP-04] the ARMv8.0 form: the same words but the hit count (ldr / add / str x14 at [x16, #136], no stadd)
        uint32_t r8[32]; CHECK(etr_j2_prio_tramp(r8, 32, MB, TAB, 0) == 26);
        CHECK(r[14] == 0xf82e01bfu); CHECK(r8[12] == 0xf940460eu && r8[13] == 0x910005ceu && r8[14] == 0xf900460eu);
        for (int k = 0; k < 26; k++) if (k < 12 || k > 14) CHECK(r8[k] == r[k]);
    }
    CHECK(offsetof(etr_j2_prio_tab, fn) == 8); CHECK(offsetof(etr_j2_prio_tab, prio) == 72); CHECK(offsetof(etr_j2_prio_tab, hits) == 136);
    CHECK(offsetof(etr_j2_cell, help) == 8); CHECK(offsetof(etr_j2_cell, help_fn) == 16); CHECK(sizeof(etr_j2_cell) == 64);
    etr_j2_absjump(j, 0x1122334455667788ull); CHECK(j[0] == 0x58000050u && j[1] == 0xd61f0200u && j[2] == 0x55667788u && j[3] == 0x11223344u);
    if (out) {   // for the unicorn check: base, then the trampolines at TB (park), TB + 0x100 (sleep), + 0x200 (prio), + 0x300 (inner, ring CNT + 0x800)
        FILE *f = fopen(out, "wb"); CHECK(f != NULL);
        if (f) { uint32_t all[0x400 / 4]; memset(all, 0, sizeof all); memcpy(all, p, 4 * np); memcpy(all + 0x40, s, 4 * ns); memcpy(all + 0x80, r, 4 * nr); memcpy(all + 0xc0, in, 4 * ni);
                 const uint64_t hdr[6] = {MB, TB, CELL, CNT, TAB, 0}; fwrite(hdr, sizeof hdr, 1, f); fwrite(all, sizeof all, 1, f); fclose(f); }
    }
}
static void t_parse(void) {
    uint64_t o[8], p[8];
    int n = etr_j2_parse_list("0x331a2b0:0, main+0x331d500 ,331c510:7;junk,0x1", o, p, 8);
    CHECK(n == 4); CHECK(o[0] == 0x331a2b0 && p[0] == 0); CHECK(o[1] == 0x331d500 && p[1] == 0); CHECK(o[2] == 0x331c510 && p[2] == 5); CHECK(o[3] == 1);
    CHECK(etr_j2_parse_list("", o, p, 8) == 0); CHECK(etr_j2_parse_list(NULL, o, p, 8) == 0);
    CHECK(etr_j2_parse_list("1,2,3,4,5,6,7,8,9,10", o, p, 8) == 8);
    CHECK(etr_j2_ab_phase(0, 123) == 1); CHECK(etr_j2_ab_phase(10, 5) == 1); CHECK(etr_j2_ab_phase(10, 15) == 0); CHECK(etr_j2_ab_phase(10, 25) == 1);
    CHECK(etr_j2_us_ticks(50) == 960); CHECK(etr_j2_us_ticks(1000) == 19200);
}
// the chain: main (no job) pushes A; A pushes B while running; B pushes the pre-pass job P; two frames; a wrapped job named by Inner
static etr_jt_ev E(uint64_t tp, int fn, uint64_t sem, uint64_t tick, uint64_t x24) { etr_jt_ev e; memset(&e, 0, sizeof e); e.tp = tp; e.fn = (uint64_t)fn; e.sem = sem; e.tick = tick; e.x24 = x24; return e; }
static void t_chain(void) {
    etr_j2_prof p; CHECK(etr_j2_prof_init(&p, MB) == 0);
    const uint64_t MAIN = 0x100, W1 = 0x200, W2 = 0x300, FA = MB + 0x331a2b0, FB = MB + 0x331d500, FP = MB + ETR_J2_PREPASS_JOB, FI = MB + 0x3322e10;
    for (int fr = 0; fr < 2; fr++) {
        const uint64_t t0 = 1000 + (uint64_t)fr * 1000000;   // ticks (19.2 MHz): 1 ms = 19200
        etr_jt_ev ev[] = {
            E(MAIN, ETR_JT_PUSH, 10 | 1u << 18, t0 + 0, 0),                    // A, priority 1, pushed by main
            E(W1, ETR_JT_ACQ, 0, t0 + 100, 0),                                 // (W1 was asleep: lr set below)
            E(W1, ETR_JT_POP, 10 | 1u << 18, t0 + 1000, 0),                    // woken: 1000 ticks in the queue
            E(W1, ETR_JT_RUN, 10 | 1u << 18, t0 + 1100, FA),
            E(W1, ETR_JT_PUSH, 11 | 2u << 18, t0 + 20000, 0),                  // A pushes B while running (after ~1 ms)
            E(W1, ETR_JT_RUNEND, 0, t0 + 21000, 0),
            E(W2, ETR_JT_POP, 11 | 2u << 18, t0 + 22000, 0),                   // awake: 2000 ticks
            E(W2, ETR_JT_RUN, 11 | 2u << 18, t0 + 22100, MB + ETR_J2_WRAP),    // B is a wrapped job: Inner names it
            E(W2, 14, FB, t0 + 22110, 0),
            E(W2, ETR_JT_RUNEND, 0, t0 + 60000, 0),
            E(W2, ETR_JT_PUSH, 12, t0 + 60100, 0),                              // B done: the pre-pass job pushed by W2 (its last run = B)
            E(W1, ETR_JT_POP, 12, t0 + 61000, 0),
            E(W1, ETR_JT_RUN, 12, t0 + 61100, FP),                              // the frame's chain ends here
            E(W1, ETR_JT_RUNEND, 0, t0 + 80000, 0), E(W1, ETR_JT_RUNEND, 0, t0 + 80010, 0),   // (a repeated RunEnd: counted once)
            E(W2, ETR_JT_PUSH, 13, t0 + 61200, 0), E(W2, ETR_JT_POP, 13, t0 + 61300, 0), E(W2, ETR_JT_RUN, 13, t0 + 61400, MB + ETR_J2_WRAP),
            E(W2, 14, FI, t0 + 61410, 0), E(W2, ETR_JT_RUNEND, 0, t0 + 70000, 0),
        };
        ev[1].lr = MB + 0x2d1c16c;
        for (size_t k = 0; k < sizeof ev / sizeof *ev; k++) etr_j2_prof_feed(&p, &ev[k]);
    }
    CHECK(p.frames == 2); CHECK(p.chain_n == 2); CHECK(p.chain_cut == 0);
    CHECK(p.chain_links == 4);                                   // B <- A, A <- main: 2 links a frame
    CHECK(p.chain_ticks == 2 * 61100);                           // from main's push of A to the pre-pass run
    CHECK(p.chain_exec == 2 * ((20000 - 1100) + (60100 - 22100)));
    CHECK(p.chain_queue == 2 * ((61100 - 60100) + (22100 - 20000) + (1100 - 0)));
    CHECK(p.qwait_n[1][1] == 2 && p.qwait[1][1] == 2 * 1000);    // A: woken
    CHECK(p.qwait_n[2][0] == 2 && p.qwait[2][0] == 2 * 2000);    // B: awake
    int seen_b = 0, seen_i = 0;
    for (int k = 0; k < ETR_J2_FN_TOP; k++) { if (p.fns[k].fn == FB) { seen_b = 1; CHECK(p.fns[k].chain_n == 2); CHECK(p.fns[k].n == 2); } if (p.fns[k].fn == FI) seen_i = 1;
                                              if (p.fns[k].fn == FP) CHECK(p.fns[k].n == 2); }
    CHECK(seen_b); CHECK(seen_i);
    char line[2048]; const int n = etr_j2_prof_line(&p, 19200000, line, sizeof line);
    printf("%s\n", line);
    CHECK(n > 0); CHECK(strstr(line, "2 frames") != NULL); CHECK(strstr(line, "chain to the pre-pass recording: 3.18 ms (2.0 links") != NULL);
    CHECK(strstr(line, "main+0x331d500 ") != NULL); CHECK(strstr(line, "main+0x331a2b0 ") != NULL);
    CHECK(p.frames == 0 && p.chain_n == 0);   // the window starts again
    // a reused index: the pusher's record ran after the push (a later job took its index) -> cut, no link
    etr_jt_ev a = E(W1, ETR_JT_RUN, 20, 5000000, FA), b = E(W1, ETR_JT_PUSH, 21, 5000100, 0), c = E(W2, ETR_JT_RUN, 20, 5000200, FA), d = E(W2, ETR_JT_RUN, 21, 5000300, FP);
    etr_j2_prof_feed(&p, &a); etr_j2_prof_feed(&p, &b); etr_j2_prof_feed(&p, &c); etr_j2_prof_feed(&p, &d);
    CHECK(p.chain_n == 1); CHECK(p.chain_cut == 1);
    etr_j2_prof_free(&p);
}
int main(int argc, char **argv) {
    t_tramps(argc > 1 ? argv[1] : NULL); t_parse(); t_chain();
    if (g_fails) { printf("etr_jobs2_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("etr_jobs2_test: %d checks passed\n", g_checks);
    return 0;
}
