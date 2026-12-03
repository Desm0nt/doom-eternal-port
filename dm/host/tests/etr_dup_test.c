// [dup 3.12] Host test of hle_etr_dup.c (DM_ETR_DUP_TCREC: the mode, the trampoline words) and hle_etr_jobprof.c (the job profiler's
// pure part: the per-thread job stacks, samples, runs, the report, the ring pump with wrap and overrun). The trampolines run for real in
// unicorn against the game's own block (etr_dup_tc_ref.py): this test writes the page it built for fixed addresses into <dir>/tc_page.bin.
#include "../dm.h"
#include "../hle_etr_dup.h"
#include <stdatomic.h>
#include <sys/stat.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int g_dead = 1;
int etr_vkn_gsdead_applied(void) { return g_dead; }

// ---- aarch64 decoding of what the builder uses ----
static int64_t sx(uint64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }
static int is_ldrlit16(uint32_t w) { return (w & 0xff00001fu) == 0x58000010u; }
static int tgt19(uint32_t w, int at) { return at + (int)sx((w >> 5) & 0x7ffff, 19); }
static int tgt14(uint32_t w, int at) { return at + (int)sx((w >> 5) & 0x3fff, 14); }
static int tgt26(uint32_t w, int at) { return at + (int)sx(w & 0x3ffffff, 26); }
static uint64_t lit64(const uint32_t *p, int i) { return (uint64_t)p[i] | (uint64_t)p[i + 1] << 32; }

enum { BASE = 0x100000000ull, PAGE = 0x200000000ull, FLAG = 0x200001000ull, CNT = 0x200001008ull };

static void t_mode(void) {
    const char *why = NULL;
    CHECK(etr_dup_tc_mode(NULL, 1, &why) == 1, "unset + dead = 1 (%s)", why);
    CHECK(etr_dup_tc_mode(NULL, 0, &why) == 0, "unset + live = 0 (%s)", why);
    CHECK(etr_dup_tc_mode("", 1, &why) == 1, "empty = unset");
    CHECK(etr_dup_tc_mode("0", 1, &why) == 0, "0 = off");
    CHECK(etr_dup_tc_mode("1", 0, &why) == 0 && strstr(why, "live"), "1 refused when the records are live (%s)", why);
    CHECK(etr_dup_tc_mode("2", 0, &why) == 2, "2 (verify) runs even when live: it changes nothing");
    CHECK(etr_dup_tc_mode("3", 1, &why) == 3, "3 when dead");
    CHECK(etr_dup_tc_mode("3", 0, &why) == 0, "3 refused when live");
    CHECK(etr_dup_tc_mode("4", 1, &why) == 0 && etr_dup_tc_mode("-1", 1, &why) == 0, "out of range = off");
}

static void t_build(const char *dir) {
    uint32_t t[ETR_DUP_TC_WORDS], off[ETR_DUP_TC_N];
    CHECK(etr_dup_tc_build(t, PAGE, BASE, FLAG, CNT, off, 1) == ETR_DUP_TC_WORDS, "words");
    {   // [relmods 3.12, APP-04] the ARMv8.0 form: the =2 limit count is ldr x15, [x16] / b 26 / add / str / b 15; every other word the same
        uint32_t t8[ETR_DUP_TC_WORDS], off8[ETR_DUP_TC_N];
        CHECK(etr_dup_tc_build(t8, PAGE, BASE, FLAG, CNT, off8, 0) == ETR_DUP_TC_WORDS, "words (ARMv8.0)");
        for (int i = 0; i < ETR_DUP_TC_N; i++) {
            const uint32_t *a = t + off[i], *p8 = t8 + off8[i]; int same = off8[i] == off[i], lse = 0;
            for (int k = 0; k < 32; k++) {
                if (!(i & 1) && (k == 13 || k == 14 || (k >= 26 && k <= 28))) continue;
                same &= p8[k] == a[k];
            }
            for (int k = 0; k < 32; k++) lse += (p8[k] & 0x3f208c00u) == 0x38200000u;   // any ld<op> / st<op> (LSE)
            CHECK(same, "ARMv8.0 tramp %d: the other words as the LSE form", i);
            CHECK(!lse, "ARMv8.0 tramp %d: no LSE instruction", i);
            if (!(i & 1)) CHECK(p8[13] == 0xf940020fu && tgt26(p8[14], 14) == 26 && p8[26] == 0x910005efu && p8[27] == 0xf900020fu && tgt26(p8[28], 28) == 15,
                                "ARMv8.0 counter tramp %d: ldr x15 / b 26 / add / str / b 15", i);
        }
    }
    for (int i = 0; i < ETR_DUP_TC_N; i++) {
        const uint32_t *p = t + off[i]; const uint64_t site = etr_dup_tc_site[i];
        CHECK(off[i] % 2 == 0, "trampoline %d 8-aligned", i);
        int lits = 0, targets_ok = 1;
        for (int k = 0; k < 32; k++) {
            const uint32_t w = p[k];
            if (is_ldrlit16(w)) {   // every literal 8-aligned and one of the expected values
                const int L = tgt19(w, k); lits++;
                const uint64_t v = (L >= 0 && L < 31) ? lit64(p, L) : 0;
                CHECK(L % 2 == 0 && (v == FLAG || v == CNT || v == BASE + site + 16 || v == BASE + site + 20), "tramp %d word %d: literal %d = %#llx", i, k, L, (unsigned long long)v);
                CHECK(k + 1 < 32 && (p[k + 1] == 0xd61f0200u || p[k + 1] == 0x39400210u || p[k + 1] == 0xd280002fu), "tramp %d word %d: the literal is used (br / ldrb / movz)", i, k);
            }
            if ((w & 0xff000010u) == 0x54000000u) { const int T = tgt19(w, k); targets_ok &= T > k && T < 20; }   // b.cond forward
            if ((w & 0x7f000000u) == 0x34000000u) { const int T = tgt19(w, k); targets_ok &= T > k && T < 20; }   // cbz forward
        }
        CHECK(targets_ok, "tramp %d: conditional branches go forward inside the code", i);
        if (!(i & 1)) {
            CHECK(lits == 3, "counter tramp %d: 3 literal loads (flag, count, return), got %d", i, lits);
            CHECK(!memcmp(p + 3, etr_dup_tc_orig[i], 16), "counter tramp %d: the original loop words 3..6", i);
            CHECK((p[2] & 0xff00001fu) == 0x37000010u && tgt14(p[2], 2) == 17 && p[17] == 0x2a1f03ecu, "counter tramp %d: tbnz w16, #0 -> mov w12, wzr", i);
            CHECK(tgt19(p[6], 6) == 3, "counter tramp %d: the cbnz still loops to the ldaxr", i);
            CHECK(tgt19(p[7], 7) == 15 && tgt19(p[11], 11) == 15 && tgt26(p[18], 18) == 15, "counter tramp %d: the exits join at 15", i);
            CHECK(lit64(p, tgt19(p[15], 15)) == BASE + site + 16 && p[16] == 0xd61f0200u, "counter tramp %d: back to site + 16", i);
            CHECK(lit64(p, tgt19(p[12], 12)) == CNT && p[14] == 0xf82f021fu, "counter tramp %d: stadd into the count", i);
        } else {
            CHECK(lits == 3, "records tramp %d: 3 literal loads, got %d", i, lits);
            CHECK(p[0] == etr_dup_tc_orig[i][0] && p[5] == etr_dup_tc_orig[i][2] && p[6] == etr_dup_tc_orig[i][3] && p[7] == etr_dup_tc_orig[i][1], "records tramp %d: smaddl, the stores, cmp", i);
            CHECK(tgt19(p[4], 4) == 10 && (p[4] & 15) == 0, "records tramp %d: b.eq to the skip", i);
            CHECK(lit64(p, tgt19(p[8], 8)) == BASE + site + 16 && lit64(p, tgt19(p[10], 10)) == BASE + site + 20, "records tramp %d: b.hi kept / skipped", i);
        }
        uint32_t e[4]; etr_dup_tc_entry(e, PAGE + 4ull * off[i]);
        CHECK(e[0] == 0x58000050u && e[1] == 0xd61f0200u && lit64(e, 2) == PAGE + 4ull * off[i], "entry %d", i);
    }
    if (dir) {
        mkdir(dir, 0755);
        char path[512]; snprintf(path, sizeof path, "%s/tc_page.bin", dir);
        FILE *f = fopen(path, "wb"); CHECK(f != NULL, "write %s", path);
        if (f) { fwrite(t, 4, ETR_DUP_TC_WORDS, f); fwrite(off, 4, ETR_DUP_TC_N, f); fclose(f); }
    }
}

// ---- the job profiler ----
enum { REC = 0x7000000000ull };
static uint64_t g_recfn[64];
static uint64_t rd_fake(uint64_t a) {   // record r at REC + r * 128, its function at +0x10
    if (a < REC || a >= REC + 64 * 128 || (a - REC) % 128 != 0x10) return 0;
    return g_recfn[(a - REC) / 128];
}
static etr_jp_ev ev(uint64_t tp, int code, int rec) { etr_jp_ev e; memset(&e, 0, sizeof e); e.tp = tp; e.fn = (uint64_t)code; e.arg = rec >= 0 ? REC + (uint64_t)rec * 128 : 0; return e; }
static const etr_jp_fn *find(const etr_jp_state *s, int ab, uint64_t fn) { for (int i = 0; i < ETR_JP_FN; i++) if (s->fns[ab][i].fn == fn) return &s->fns[ab][i]; return NULL; }

static void t_jp(void) {
    static etr_jp_state s; memset(&s, 0, sizeof s); s.early_ms = 4.0;
    const uint64_t A = 0x1111000, B = 0x2222000, FX = BASE + 0x326c610, FY = BASE + 0x331d500, FZ = BASE + 0x33223f0;
    g_recfn[1] = FX; g_recfn[2] = FY; g_recfn[3] = FZ; g_recfn[4] = 0;
    etr_jp_ev e;
    e = ev(A, 5, -1); etr_jp_feed(&s, &e, rd_fake);   // a Pop of an unknown thread: not tracked
    CHECK(s.nthr == 0, "a thread appears at its first Run");
    e = ev(A, 6, 1); etr_jp_feed(&s, &e, rd_fake);
    etr_jp_sample(&s, 0, 3.0);
    CHECK(find(&s, 0, FX) && find(&s, 0, FX)->samples == 1, "A in X");
    e = ev(A, 6, 2); etr_jp_feed(&s, &e, rd_fake);   // nested (helps while waiting)
    etr_jp_sample(&s, 0, 5.0);
    CHECK(find(&s, 0, FY) && find(&s, 0, FY)->samples == 1 && find(&s, 0, FX)->samples == 1, "A in Y (innermost)");
    e = ev(A, 0, -1); etr_jp_feed(&s, &e, rd_fake);   // Acquire inside Y
    etr_jp_sample(&s, 0, 6.0);
    CHECK(find(&s, 0, FY)->wait == 1 && find(&s, 0, FY)->samples == 1, "waiting inside Y");
    e = ev(A, 9, 2); etr_jp_feed(&s, &e, rd_fake);   // RunEnd of Y
    etr_jp_sample(&s, 1, -1);
    CHECK(find(&s, 1, FX) && find(&s, 1, FX)->samples == 1, "back in X, table 1 (A/B old)");
    e = ev(A, 9, 1); etr_jp_feed(&s, &e, rd_fake);
    etr_jp_sample(&s, 0, 1.0);
    CHECK(s.thr[0].depth == 0 && s.thr[0].s_idle == 1, "A idle");
    e = ev(B, 7, 3); etr_jp_feed(&s, &e, rd_fake);   // RunPar: no end event
    etr_jp_sample(&s, 0, 2.0);
    CHECK(find(&s, 0, FZ) && find(&s, 0, FZ)->samples == 1, "B in Z (parallel)");
    e = ev(B, 5, -1); etr_jp_feed(&s, &e, rd_fake);   // Pop closes the RunPar
    CHECK(s.thr[1].depth == 0, "a Pop closes the open RunPar");
    e = ev(B, 7, 3); etr_jp_feed(&s, &e, rd_fake); e = ev(B, 6, 1); etr_jp_feed(&s, &e, rd_fake);   // RunPar then a Run: the Run closes it
    CHECK(s.thr[1].depth == 1 && s.thr[1].fn[0] == FX, "a Run on the same thread closes the RunPar (depth %d)", s.thr[1].depth);
    e = ev(B, 9, 1); etr_jp_feed(&s, &e, rd_fake);
    e = ev(B, 6, 4); etr_jp_feed(&s, &e, rd_fake);   // unreadable function
    CHECK(s.unknown_fn == 1, "unreadable counted");
    etr_jp_sample(&s, 0, 0.5);
    CHECK(find(&s, 0, 1) && find(&s, 0, 1)->samples == 1, "an unreadable job counts under 1");
    e = ev(B, 9, 4); etr_jp_feed(&s, &e, rd_fake);
    e = ev(0, 6, 1); etr_jp_feed(&s, &e, rd_fake); e = ev(A, 99, 1); etr_jp_feed(&s, &e, rd_fake);
    CHECK(s.bad == 2, "bad events (no tp, code > 15): %llu", (unsigned long long)s.bad);
    for (int k = 0; k < 9; k++) { e = ev(A, 6, 1); etr_jp_feed(&s, &e, rd_fake); }
    CHECK(s.thr[0].depth == ETR_JP_DEPTH && s.overflow >= 1, "the stack is bounded");
    for (int k = 0; k < 9; k++) { e = ev(A, 9, 1); etr_jp_feed(&s, &e, rd_fake); }
    CHECK(s.thr[0].depth == 0, "and unwinds");
    for (int k = 0; k < ETR_JP_THR + 3; k++) { e = ev(0x9000000 + (uint64_t)k * 0x1000, 6, 1); etr_jp_feed(&s, &e, rd_fake); }
    CHECK(s.nthr == ETR_JP_THR && s.overflow >= 3, "threads bounded (%d)", s.nthr);
    // the report: X has 1 sample in table 0, Y 1 + 1 wait, Z 1, unreadable 1; frames 2, period 1 ms
    etr_jp_runs(&s, 0, FY); etr_jp_runs(&s, 0, FY);
    char out[4096]; etr_jp_report(&s, 0, 1.0, 2.0, BASE, out, sizeof out);
    CHECK(strstr(out, "main+0x331d500 front end: models") != NULL, "named: %s", out);
    CHECK(strstr(out, "main+0x326c610 pre-pass job") != NULL, "named X");
    CHECK(strstr(out, "(runs 1.0, phase 5.5)") != NULL, "Y: runs 2 over 2 frames, phase (5 + 6) / 2: %s", out);
    CHECK(strstr(out, "+wait 0.50") != NULL, "Y's wait 1 sample / 2 frames");
    CHECK(strstr(out, "(function unreadable)") != NULL, "unreadable named");
    CHECK(strstr(out, "in jobs ") == out, "starts with the total");
    CHECK(etr_jp_name(0x33223f0) && !etr_jp_name(0x1234), "names");
    // the frame's head (< 4 ms): X at 3.0 (1 sample), Z at 2.0, the unreadable at 0.5; Y at 5 (no), its wait at 6 (no)
    CHECK(strstr(out, "| in the first 4.0 ms of the frame 1.50 ms of jobs:") != NULL, "head total: %s", strstr(out, "| in") ? strstr(out, "| in") : out);
    CHECK(strstr(out, "main+0x326c610 0.50") && strstr(out, "main+0x33223f0 0.50") && !strstr(strstr(out, "| in"), "main+0x331d500"), "head jobs");
}

static void t_pump(void) {
    enum { N = 8192 };
    static struct { _Atomic uint64_t idx; uint64_t pad[7]; etr_jp_ev e[N]; } ring;
    static etr_jp_state s; memset(&s, 0, sizeof s); memset(&ring, 0, sizeof ring);
    g_recfn[5] = BASE + 0x331d500;
    uint64_t last = 0;
    for (int k = 0; k < 100; k++) ring.e[k] = k % 2 ? ev(0xabc000, 9, 5) : ev(0xabc000, 6, 5);
    atomic_store(&ring.idx, 100);
    uint64_t fed = etr_jp_pump(&s, &ring, N, &last, 0, rd_fake);
    CHECK(fed == 68 && last == 68, "the newest 32 wait (fed %llu, last %llu)", (unsigned long long)fed, (unsigned long long)last);
    const etr_jp_fn *x = find(&s, 0, BASE + 0x331d500);
    CHECK(x && x->runs == 34, "runs counted at Run (%llu)", x ? (unsigned long long)x->runs : 0ull);
    CHECK(s.thr[0].depth == 0, "balanced");
    // wrap: write entries N .. N + 50 over the slots 0..50
    for (uint64_t k = 100; k < N + 150; k++) ring.e[k & (N - 1)] = ev(0xabc000, 5, -1);
    atomic_store(&ring.idx, N + 150);
    fed = etr_jp_pump(&s, &ring, N, &last, 0, rd_fake);
    CHECK(fed == 0 && s.lost == N + 150 - 32 - 68, "an overrun > entries - 4096 drops (lost %llu)", (unsigned long long)s.lost);
    CHECK(last == N + 150 - 32, "and resumes at the newest");
    for (uint64_t k = N + 150; k < N + 300; k++) ring.e[k & (N - 1)] = ev(0xabc000, k % 2 ? 6 : 9, 5);
    atomic_store(&ring.idx, N + 300);
    fed = etr_jp_pump(&s, &ring, N, &last, 1, rd_fake);
    CHECK(fed == 150, "after the wrap (fed %llu)", (unsigned long long)fed);
    atomic_store(&ring.idx, N + 300);
    CHECK(etr_jp_pump(&s, &ring, N, &last, 1, rd_fake) == 0, "nothing new");
}

static void t_census(void) {
    etr_dup_acc A[4]; memset(A, 0, sizeof A);
    etr_dup_acc_tick(A, 3, 0.5, 20, 180000, 19.0, 1, 40.0f);
    etr_dup_acc_tick(A, 3, 0.5, 21, 189000, -1, 1, 10.0f);
    etr_dup_acc_tick(A, 3, 0.0, 0, 0, 21.0, 0, 0);
    etr_dup_acc_tick(A, 0, 1.0, 45, 405000, 18.0, 0, 0);
    char out[2048]; etr_dup_acc_line(A, out, sizeof out);
    CHECK(strstr(out, "TCREC on, Umbra adaptive on: 1.0 s, frames 41 (41.0/s), C 20.00 ms, draws 9000 a frame, Umbra accurate-occlusion threshold 25.0 (min 10.0, max 40.0)") != NULL, "state 3: %s", out);
    CHECK(strstr(out, "TCREC off, Umbra adaptive off: 1.0 s, frames 45 (45.0/s), C 18.00 ms, draws 9000 a frame, Umbra accurate-occlusion threshold -1.0") != NULL, "state 0: %s", out);
    CHECK(!strstr(out, "TCREC on, Umbra adaptive off") && !strstr(out, "TCREC off, Umbra adaptive on"), "empty states not printed");
    // the Umbra cvars through their pointer globals (the internal cvar objects: here on the heap)
    enum { IMGSZ = 0x7700000 };
    uint8_t *img = calloc(1, IMGSZ); float thr = 0; int ad = 0;
    etr_dup_test_image(img, IMGSZ);
    CHECK(etr_dup_umbra(&thr, &ad) == 0, "unset pointers: not readable");
    uint8_t *ct = calloc(1, 64), *ca = calloc(1, 64); const float v = 37.5f; const int one = 1;
    memcpy(ct + 0xc, &v, 4); memcpy(ca + 8, &one, 4);
    uint64_t pt = (uint64_t)(uintptr_t)ct, pa = (uint64_t)(uintptr_t)ca;
    memcpy(img + 0x765a088, &pt, 8); memcpy(img + 0x765a2e0, &pa, 8);
    CHECK(etr_dup_umbra(&thr, &ad) == 1 && thr == 37.5f && ad == 1, "read %f %d", (double)thr, ad);
    uint64_t bad = 0x10; memcpy(img + 0x765a2e0, &bad, 8);
    CHECK(etr_dup_umbra(&thr, &ad) == 0, "an unreadable pointer is refused, no fault");
    etr_dup_test_image(NULL, 0); free(img); free(ct); free(ca);
}

int main(int argc, char **argv) {
    t_mode();
    t_build(argc > 1 ? argv[1] : NULL);
    t_jp();
    t_pump();
    t_census();
    etr_dup_test_set(2); CHECK(etr_dup_test_flag() == 2, "flag");
    CHECK(etr_dup_ab_state() == -1, "no A/B by default");
    printf("etr_dup_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
