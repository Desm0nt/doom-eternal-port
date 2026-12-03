// [6.8 3.12] Host test of hle_etr_gfast.c (DM_GAME_FAST: the dispatch stub's words, the entry patch, PC-relative check, modes, the
// live A/B phase, the install's refusals, the check counters) and hle_etr_gprof.c (DM_GAME_PCPROF: address codes, the frame walk on a
// fake stack, guest thread names, the record layout tools/game_hot.py reads). The stub words were checked with llvm-objdump (NDK 29):
//   ldr x16, #0x40 / ldr w16, [x16] / cbz w16, +0x1c / cmp w16, #2 / b.eq +0xc / ldr x16, #0x34 / br x16 / ldr x16, #0x34 / br x16 /
//   4 displaced / ldr x16, #0x24 / br x16 / nop.
#include "../dm.h"
#include "../hle_etr_gfast.h"
#include "../hle_etr_gprof.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void t_pcrel(void) {
    const uint32_t yes[] = {0x90000010u /*adrp x16*/, 0x10000010u /*adr*/, 0x94000001u /*bl*/, 0x17ffffffu /*b -4*/, 0x54000060u /*b.eq*/,
                            0x340000f0u /*cbz w16*/, 0xb5000040u /*cbnz x0*/, 0x36000040u /*tbz*/, 0x37000040u /*tbnz*/, 0x58000210u /*ldr x16, lit*/,
                            0x18000040u /*ldr w0, lit*/, 0x98000040u /*ldrsw lit*/, 0x9c000040u /*ldr q0, lit*/, 0x1c000040u /*ldr s0, lit*/, 0xd8000040u /*prfm lit*/};
    const uint32_t no[] = {0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd, 0xd503201f, 0xb9400210, 0x71000a1f, 0xd61f0200, 0xa8c17bfd, 0xd65f03c0, 0xf9400000, 0xd10043ff};
    for (size_t i = 0; i < sizeof yes / 4; i++) CHECK(etr_gfast_pcrel(yes[i]), "%#x is PC-relative", yes[i]);
    for (size_t i = 0; i < sizeof no / 4; i++) CHECK(!etr_gfast_pcrel(no[i]), "%#x is not PC-relative", no[i]);
}

static void t_stub(void) {
    uint32_t w[ETR_GF_STUB_WORDS]; const uint32_t d[4] = {0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd};
    etr_gfast_stub(w, 0x1000, 0x1122334455667788ull, 0xaaaabbbbccccddddull, 0x0102030405060708ull, d, 0x7000123450ull);
    const uint32_t want[16] = {0x58000210, 0xb9400210, 0x340000f0, 0x71000a1f, 0x54000060, 0x580001b0, 0xd61f0200, 0x580001b0,
                               0xd61f0200, 0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd, 0x58000130, 0xd61f0200, 0xd503201f};
    for (int k = 0; k < 16; k++) CHECK(w[k] == want[k], "stub word %d %#x, want %#x", k, w[k], want[k]);
    uint64_t lit[4]; memcpy(lit, w + 16, 32);
    CHECK(lit[0] == 0x1122334455667788ull && lit[1] == 0xaaaabbbbccccddddull && lit[2] == 0x0102030405060708ull && lit[3] == 0x7000123450ull, "literals");
    // the literal loads reach their own slots: word i loads (i + imm19) * 4
    const int ld[4][2] = {{0, 16}, {5, 18}, {7, 20}, {13, 22}};
    for (int k = 0; k < 4; k++) CHECK((int)(w[ld[k][0]] >> 5 & 0x7ffff) + ld[k][0] == ld[k][1], "load %d -> word %d", ld[k][0], ld[k][1]);
    CHECK((int)(w[2] >> 5 & 0x7ffff) + 2 == ETR_GF_ORIG_AT, "cbz -> orig");
    CHECK((int)(w[4] >> 5 & 0x7ffff) + 4 == 7, "b.eq -> chk");
    CHECK(etr_gfast_pcrel(w[9]) == 0 && etr_gfast_pcrel(w[12]) == 0, "displaced words as given");
    uint32_t e[4]; etr_gfast_entry(e, 0x7123456780ull);
    CHECK(e[0] == 0x58000050 && e[1] == 0xd61f0200 && e[2] == 0x23456780 && e[3] == 0x71, "entry patch %#x %#x %#x %#x", e[0], e[1], e[2], e[3]);
}

static void t_modes(void) {
    CHECK(etr_gfast_mode_of(NULL, NULL, 1) == 1 && etr_gfast_mode_of(NULL, NULL, 0) == 0, "defaults");
    CHECK(etr_gfast_mode_of("0", "1", 1) == 0, "DM_GAME_FAST=0 wins");
    CHECK(etr_gfast_mode_of("1", "2", 1) == 2 && etr_gfast_mode_of(NULL, "0", 1) == 0 && etr_gfast_mode_of("", "7", 1) == 1 && etr_gfast_mode_of(NULL, "", 2) == 2, "own key");
    CHECK(etr_gfast_ab_phase(0, 10) == 1 && etr_gfast_ab_phase(9999, 10) == 1 && etr_gfast_ab_phase(10000, 10) == 0 && etr_gfast_ab_phase(19999, 10) == 0 &&
          etr_gfast_ab_phase(20000, 10) == 1 && etr_gfast_ab_phase(123456, 0) == 1, "A/B phase: ours first, then 10 s originals");
}

static int ours_a(int x) { return x + 1; }
static void t_install(void) {
    enum { IMG = 0x10000 };
    uint8_t *img = calloc(1, IMG);
    const uint32_t good[4] = {0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd}, rel[4] = {0xa9bf7bfd, 0x90000010, 0xd503201f, 0xd503201f};
    memcpy(img + 0x100, good, 16); memcpy(img + 0x200, rel, 16); memcpy(img + 0x300, good, 16);
    const etr_gfast_def defs[4] = {
        {"A", 0x100, {0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd}, (void *)ours_a, NULL, 1, "test a"},
        {"REL", 0x200, {0xa9bf7bfd, 0x90000010, 0xd503201f, 0xd503201f}, (void *)ours_a, NULL, 1, "pc-relative"},
        {"OTHER", 0x300, {1, 2, 3, 4}, (void *)ours_a, NULL, 1, "other build"},
        {"OFF", 0x100, {0x6db82beb, 0x6d0123e9, 0xa9027bfd, 0x910083fd}, (void *)ours_a, NULL, 0, "default off"},
    };
    unsetenv("DM_GAME_FAST"); unsetenv("DM_GAME_FAST_A"); setenv("DM_GAME_FAST_AB", "0", 1);
    CHECK(etr_gfast_install_table(img, IMG, IMG, defs, 4) == 1, "one of four installs (pc-relative, other build, default off refused)");
    CHECK(etr_gfast_mode(0) == 1 && etr_gfast_mode(1) == 0 && etr_gfast_mode(2) == 0 && etr_gfast_mode(3) == 0, "modes %d %d %d %d", etr_gfast_mode(0), etr_gfast_mode(1), etr_gfast_mode(2), etr_gfast_mode(3));
    CHECK(etr_gfast_orig(0) != NULL && etr_gfast_orig(9) == NULL, "orig of an installed entry");
    etr_gfast_set_phase(0); CHECK(etr_gfast_mode(0) == 0 && etr_gfast_phase() == 0, "phase 0: originals");
    etr_gfast_set_phase(1); CHECK(etr_gfast_mode(0) == 1 && etr_gfast_mode(1) == 0 && etr_gfast_phase() == 1, "phase 1: configured modes, refused stay 0");
    etr_gfast_note(0, 10, 2, 0.5); etr_gfast_note(0, 5, 0, 0.25); etr_gfast_note(0, 1, 1, 3.0);
    char b[1200]; etr_gfast_census(b, sizeof b);
    CHECK(strstr(b, "A mode 1, checked 16, differ 3 (worst 3)") != NULL, "census: %s", b);
    CHECK(strstr(b, "REL mode 0 (not patched)") != NULL, "census refused: %s", b);
    setenv("DM_GAME_FAST", "0", 1);
    CHECK(etr_gfast_install_table(img, IMG, IMG, defs, 4) == 0, "DM_GAME_FAST=0: nothing");
    unsetenv("DM_GAME_FAST"); setenv("DM_GAME_FAST_A", "2", 1);
    CHECK(etr_gfast_install_table(img, IMG, IMG, defs, 1) == 1 && etr_gfast_mode(0) == 2, "DM_GAME_FAST_A=2");
    CHECK(etr_gfast_install_table(img, IMG, 0x10c, defs, 1) == 0, "past the text end: refused");
    unsetenv("DM_GAME_FAST_A");
    CHECK(etr_gfast_install(img, IMG, IMG) == 0, "the shipped table is empty until the combat profile names functions");
    free(img);
}

// ---- gprof ----
static uint8_t g_stack[4096];
static uint64_t g_lo, g_hi;
static int rd_fake(uint64_t a, uint64_t out[2]) { if (a < g_lo || a + 16 > g_hi) return 0; memcpy(out, (void *)(uintptr_t)a, 16); return 1; }
static void put_frame(uint64_t at, uint64_t next, uint64_t ra) { memcpy((void *)(uintptr_t)at, &next, 8); memcpy((void *)(uintptr_t)(at + 8), &ra, 8); }

static void t_gprof(void) {
    etr_gp_ranges r; memset(&r, 0, sizeof r);
    r.lo[ETR_GP_MAIN] = 0x6d00000000ull; r.hi[ETR_GP_MAIN] = 0x6d080d4000ull; r.lo[ETR_GP_SDK] = 0x6e00000000ull; r.hi[ETR_GP_SDK] = 0x6e00dd4000ull;
    r.lo[ETR_GP_DM] = 0x7000000000ull; r.hi[ETR_GP_DM] = 0x7000500000ull;
    CHECK(etr_gprof_code(&r, 0x6d033223f0ull) == 0x033223f0u, "main code");
    CHECK(etr_gprof_code(&r, 0x6e00001234ull) == (1u << 28 | 0x1234u), "sdk code");
    CHECK(etr_gprof_code(&r, 0x7000000040ull) == (2u << 28 | 0x40u), "libdm code");
    CHECK(etr_gprof_code(&r, 0x1234ull) == 0xf0000000u && etr_gprof_code(&r, 0x6d080d4000ull) == 0xf0000000u, "outside / end exclusive");
    // a fake stack: 3 frames, then a frame pointer below the previous one (stops)
    g_lo = (uint64_t)(uintptr_t)g_stack; g_hi = g_lo + sizeof g_stack;
    const uint64_t sp = g_lo + 64, f1 = g_lo + 256, f2 = g_lo + 512, f3 = g_lo + 1024;
    put_frame(f1, f2, 0x6d03314950ull); put_frame(f2, f3, 0x6e00000100ull); put_frame(f3, g_lo + 128, 0x6d02d17408ull);
    etr_gp_rec o; memset(&o, 0xcc, sizeof o);
    etr_gprof_fill(&o, &r, 0x6d033223f4ull, 0x6d0328b4c4ull, f1, sp, 1u << 20, rd_fake);
    CHECK(o.kind == ETR_GP_REC_SAMPLE && o.pc == 0x033223f4u && o.n == 4, "sample pc %#x n %u", o.pc, o.n);
    CHECK(o.ra[0] == 0x0328b4c4u && o.ra[1] == 0x03314950u && o.ra[2] == (1u << 28 | 0x100u) && o.ra[3] == 0x02d17408u, "chain %#x %#x %#x %#x", o.ra[0], o.ra[1], o.ra[2], o.ra[3]);
    CHECK(o.ra[4] == 0xf0000000u && o.ra[9] == 0xf0000000u, "rest past the chain");
    etr_gprof_fill(&o, &r, 0x6d033223f4ull, 0x6d0328b4c4ull, f1 + 4, sp, 1u << 20, rd_fake); CHECK(o.n == 1, "unaligned fp: LR only");
    etr_gprof_fill(&o, &r, 0x6d033223f4ull, 0x6d0328b4c4ull, 0, sp, 1u << 20, rd_fake); CHECK(o.n == 1, "null fp: LR only");
    etr_gprof_fill(&o, &r, 0x6d033223f4ull, 0x6d0328b4c4ull, f1, sp, 100, rd_fake); CHECK(o.n == 1, "fp past the span: LR only");
    etr_gprof_fill(&o, &r, 0x6d033223f4ull, 0x6d0328b4c4ull, g_hi + 64, sp, 1u << 20, rd_fake); CHECK(o.n == 1, "unreadable: LR only");
    put_frame(f2, f2, 0x6e00000100ull);   // a loop
    etr_gprof_fill(&o, &r, 0x6d033223f4ull, 0x6d0328b4c4ull, f1, sp, 1u << 20, rd_fake); CHECK(o.n == 3, "a frame pointing at itself stops (n %u)", o.n);
    CHECK(etr_gprof_is_guest_name("g1006p45c2") && etr_gprof_is_guest_name("g100fp53c2") && !etr_gprof_is_guest_name("gpu") && !etr_gprof_is_guest_name("dm-gprof") &&
          !etr_gprof_is_guest_name("org.doometernal") && !etr_gprof_is_guest_name("g") && !etr_gprof_is_guest_name(NULL), "guest names");
    CHECK(sizeof(etr_gp_rec) == 48 && offsetof(etr_gp_rec, ra) == 8, "record layout of tools/game_hot.py");
    unsetenv("DM_GAME_PCPROF"); CHECK(etr_gprof_install(NULL, 0) == 0 && !etr_gprof_on(), "off by default");
}

// a synthetic gprof.bin for tools/game_hot.py's own test (argv[1])
static void write_sample_file(const char *path) {
    FILE *f = fopen(path, "wb"); if (!f) { fails++; printf("FAIL cannot write %s\n", path); return; }
    const uint32_t hdr[4] = {0x46525047u, 1u, 48u, 1000u}; fwrite(hdr, sizeof hdr, 1, f);
    etr_gp_ranges r; memset(&r, 0, sizeof r); fwrite(&r, sizeof r, 1, f);
    etr_gp_rec t; memset(&t, 0, sizeof t); t.kind = ETR_GP_REC_THREAD; t.slot = 3; t.pc = 777; memcpy(t.ra, "g1006p45c2", 11); fwrite(&t, sizeof t, 1, f);
    etr_gp_rec m; memset(&m, 0, sizeof m); m.kind = ETR_GP_REC_MARK; m.ra[0] = 1000; m.ra[2] = 100; m.ra[3] = 1; m.ra[5] = 1000; fwrite(&m, sizeof m, 1, f);
    for (int i = 0; i < 300; i++) {   // 200 in main+0x33223f8 (job 0x33223f0) called from 0x3322e10's body, 100 in sdk
        etr_gp_rec s; memset(&s, 0, sizeof s); s.kind = ETR_GP_REC_SAMPLE; s.slot = 3;
        if (i < 200) { s.pc = 0x033223f8u; s.n = 2; s.ra[0] = 0x03322e40u; s.ra[1] = 0x02d17410u; }
        else { s.pc = 1u << 28 | 0x10u; s.n = 1; s.ra[0] = 0x033223f8u; }
        for (int k = s.n; k < 10; k++) s.ra[k] = 0xf0000000u;
        fwrite(&s, sizeof s, 1, f);
    }
    m.ra[0] = 2000; m.ra[2] = 150; fwrite(&m, sizeof m, 1, f);   // 50 frames in that second
    fclose(f);
}

int main(int argc, char **argv) {
    t_pcrel(); t_stub(); t_modes(); t_install(); t_gprof();
    if (argc > 1) write_sample_file(argv[1]);
    printf("etr_gfast_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
