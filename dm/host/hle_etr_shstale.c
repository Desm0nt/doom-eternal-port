// [ETERNAL shad 3.12] Far shadow levels updated less often - by the engine's own throttle, not by skipping atlas pages in the driver.
//
// What the engine does (RE on the update main, work/shad-re: d1.c / d2.c, own Ghidra copy work/ghidra-shad):
//   r_shadowMaxStaleFrames (idCVar main+0x78db3b8, archive 0x20010, "Max stale frames for spots/point lights per mip level (0=60hz,
//   1=30hz, 2=20hz)", the game's value 0,0,1,2,2) and r_shadowParallelMaxStaleFrames (main+0x78db430, per sun cascade, 0,0,1,2) are parsed
//   into int tables main+0x65b14c8 (5) / main+0x65b14b8 (4) only when the cvar's modified bit (flags +0x40 bit 18) is set: main+0x338467c /
//   main+0x3384784, called every frame. The shadow setup (the function around main+0x337dd90) increments a shadow's counter (+0x88) every
//   frame its content asks for an update (moving casters); unless the update is forced (bit 2: a new allocation, a moved light...) it is
//   skipped while counter <= table[mip] (table[cascade] for the sun, r_shadowPlayerMaxStaleFrames for the player's own shadow). So a level's
//   page keeps the content and the matrices of its last update, consistently - the engine's own design, which the Switch build already uses
//   for mips 2..4 (a driver-side skip of atlas pages would not know the page's light matrices, mip or relocations).
// The tables count frames. The Switch runs docked at 30 fps: levels 0-1 at 30 Hz, level 2 at 15 Hz, 3-4 at 10 Hz. We run 40-60 fps: with the
// same table, far levels are redrawn 1.5-2x as often in real time as on the Switch - work the reference build never did.
//
// DM_ETR_SHSTALE (rule etr_shstale_rule):
//   1 (default) PARITY - at the measured frame rate, each level waits the most frames that still keep it updated at least as often in real
//               time as the Switch docked build: n = floor(fps * (switch + 1) / 30) frames per update (45 fps: 0,0,2,3,3; 60 fps: 0,1,3,5,5).
//               Level 0 (the nearest / biggest shadows) always as the game says. Never below the game's own values.
//   2  STRONG - PARITY + 1 frame for every level but 0 (45 fps: 0,1,3,4,4 - level 1 at 22.5 Hz, below the Switch's 30 Hz: the owner's
//               side-by-side decides, rule 29.11).
//   0  GAME   - the game's own values (0,0,1,2,2 / 0,0,1,2), nothing written.
//   "a,b,c,d,e[:a,b,c,d]" - fixed lists (spot / point per mip [: sun per cascade]) set on the command line.
// The command line always sets both cvars (hle_args.c): r_shadowMaxStaleFrames is archived in the save's config.
// DM_ETR_SHSTALE_AB=<s> (default 0): the rule on and off every s seconds inside one play (the owner's combat A/B), "[shstale] A/B" lines.
// The live tables are written in place (the game's parse writes them only when the cvar changes; a console change is seen - the written
// values differ - and becomes the new base). Checked first: both idCVar objects by name (+0x30) and the parse / read instructions by word
// (another build: nothing is written, one log line). Log: the game's values once parsed, every change of the written tables with the fps.
#include "hle.h"
#include "hle_etr_shstale.h"
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef DM_GAME_ETERNAL
static const int k_sw_spot[ETR_SHSTALE_SPOT_N] = {0, 0, 1, 2, 2}, k_sw_sun[ETR_SHSTALE_SUN_N] = {0, 0, 1, 2};   // the game's (= the Switch's) values
enum { SW_FPS = 30, MAX_STALE = 15 };

static int parse_list(const char *s, int *out, int n) {   // "a,b,c" -> n values 0..MAX_STALE; 1 = ok
    int k = 0;
    while (s && *s && k < n) {
        char *e; long v = strtol(s, &e, 10);
        if (e == s || v < 0 || v > MAX_STALE) return 0;
        out[k++] = (int)v; s = e;
        if (*s == ',') s++; else break;
    }
    return k == n && (!s || !*s || *s == ':');
}
void etr_shstale_parse(const char *mode, const char *ab, etr_shstale_cfg *c) {
    memset(c, 0, sizeof *c);
    memcpy(c->spot, k_sw_spot, sizeof c->spot); memcpy(c->sun, k_sw_sun, sizeof c->sun);
    c->mode = ETR_SHSTALE_PARITY;
    if (mode && *mode) {
        if (!strcmp(mode, "0")) c->mode = ETR_SHSTALE_GAME;
        else if (!strcmp(mode, "1")) c->mode = ETR_SHSTALE_PARITY;
        else if (!strcmp(mode, "2")) c->mode = ETR_SHSTALE_STRONG;
        else if (strchr(mode, ',')) {
            int sp[ETR_SHSTALE_SPOT_N], su[ETR_SHSTALE_SUN_N]; const char *colon = strchr(mode, ':');
            if (parse_list(mode, sp, ETR_SHSTALE_SPOT_N) && (!colon || parse_list(colon + 1, su, ETR_SHSTALE_SUN_N))) {
                c->mode = ETR_SHSTALE_LIST; memcpy(c->spot, sp, sizeof sp);
                if (colon) memcpy(c->sun, su, sizeof su);
            }
        }
    }
    const int a = ab && *ab ? atoi(ab) : 0; c->ab_s = a > 0 ? a : 0;
}
void etr_shstale_rule(const etr_shstale_cfg *c, double fps, const int *base, const int *sw, int n, int *out) {
    for (int k = 0; k < n; k++) {
        int v = base[k];
        if (k > 0 && (c->mode == ETR_SHSTALE_PARITY || c->mode == ETR_SHSTALE_STRONG) && fps >= 1.0 && fps < 1000.0) {
            // frames per update that keep the level at least as often as the Switch: fps / n >= SW_FPS / (sw + 1)
            const double f = fps > 240.0 ? 240.0 : fps;
            int p = (int)floor(f * (double)(sw[k] + 1) / (double)SW_FPS + 1e-9) - 1;
            if (c->mode == ETR_SHSTALE_STRONG) p++;
            if (p > MAX_STALE) p = MAX_STALE;
            if (p > v) v = p;
        }
        out[k] = v;
    }
}
void etr_shstale_args(void (*add)(const char *)) {
    etr_shstale_cfg c; etr_shstale_parse(getenv("DM_ETR_SHSTALE"), getenv("DM_ETR_SHSTALE_AB"), &c);
    static char sp[48], su[40];
    const int *s = c.mode == ETR_SHSTALE_LIST ? c.spot : k_sw_spot, *u = c.mode == ETR_SHSTALE_LIST ? c.sun : k_sw_sun;
    snprintf(sp, sizeof sp, "%d,%d,%d,%d,%d", s[0], s[1], s[2], s[3], s[4]); snprintf(su, sizeof su, "%d,%d,%d,%d", u[0], u[1], u[2], u[3]);
    add("+set"); add("r_shadowMaxStaleFrames"); add(sp); add("+set"); add("r_shadowParallelMaxStaleFrames"); add(su);
}

// ---------------------------------------------------------------- the live tables
enum { CV_SPOT = 0x78db3b8, CV_SUN = 0x78db430, T_SUN = 0x65b14b8, T_SPOT = 0x65b14c8 };
static const struct { uint32_t off, word; } k_code[] = {
    {0x3384694, 0xb0019168u}, {0x3384698, 0xb904c900u},   // the parse of r_shadowMaxStaleFrames: adrp x8; str w0, [x8, #0x4c8] (table[0])
    {0x338479c, 0xb0019168u}, {0x33847a0, 0xb904b900u},   // the parse of r_shadowParallelMaxStaleFrames: str w0, [x8, #0x4b8]
    {0x337e1fc, 0xf0019189u}, {0x337e200, 0x91132129u},   // the shadow setup: adrp x9; add x9, x9, #0x4c8 (the spot / point table)
    {0x337e1d0, 0xf0019189u}, {0x337e1d4, 0x9112e129u}};  // the same for the sun's table (#0x4b8)
static struct {
    int cfg_done, st;   // st: 0 not checked yet, 1 ok, -1 off (another build)
    etr_shstale_cfg c;
    int have, wrote, on;
    int base_spot[ETR_SHSTALE_SPOT_N], base_sun[ETR_SHSTALE_SUN_N], w_spot[ETR_SHSTALE_SPOT_N], w_sun[ETR_SHSTALE_SUN_N];
    int cand_spot[ETR_SHSTALE_SPOT_N], cand_sun[ETR_SHSTALE_SUN_N], cand_n;
    int64_t t_last, t_eval, t_ab; double ema_ns;
    uint64_t writes, reparses; unsigned nlog;
} S;
void etr_shstale_test_reset(void) { memset(&S, 0, sizeof S); }
int etr_shstale_test_state(int *spot, int *sun, int *on, uint64_t *writes, uint64_t *reparses) {
    if (spot) memcpy(spot, S.w_spot, sizeof S.w_spot);
    if (sun) memcpy(sun, S.w_sun, sizeof S.w_sun);
    if (on) *on = S.on;
    if (writes) *writes = S.writes;
    if (reparses) *reparses = S.reparses;
    return S.st;
}
static int name_is(const uint8_t *b, size_t sz, uint32_t off, const char *want) {   // 1 = the object is that cvar, 0 = not constructed, -1 = another
    if ((uint64_t)off + 0x78 > sz) return -1;
    const uint64_t nm = *(const volatile uint64_t *)(b + off + 0x30), v = *(const volatile uint64_t *)(b + off);
    if (nm < 0x10000 || nm >= (1ull << 48) || v < 0x10000 || v >= (1ull << 48)) return 0;
    return strcmp((const char *)(uintptr_t)nm, want) ? -1 : 1;
}
static void rd(const uint8_t *b, uint32_t off, int *o, int n) { for (int k = 0; k < n; k++) o[k] = __atomic_load_n((const int32_t *)(b + off) + k, __ATOMIC_RELAXED); }
void dm_guest_write_prepare(void *addr, size_t len) __attribute__((weak));
static void wr(uint8_t *b, uint32_t off, const int *v, int n) {
    if (dm_guest_write_prepare) dm_guest_write_prepare(b + off, (size_t)n * 4);
    for (int k = 0; k < n; k++) __atomic_store_n((int32_t *)(b + off) + k, v[k], __ATOMIC_RELAXED);   // (read by the shadow jobs: old or new, both valid)
}
static void fmt5(char *o, size_t n, const int *v) { snprintf(o, n, "%d,%d,%d,%d,%d", v[0], v[1], v[2], v[3], v[4]); }
static void fmt4(char *o, size_t n, const int *v) { snprintf(o, n, "%d,%d,%d,%d", v[0], v[1], v[2], v[3]); }
static const char *mode_name(int m) { return m == ETR_SHSTALE_GAME ? "0 the game's" : m == ETR_SHSTALE_PARITY ? "1 Switch rate" : m == ETR_SHSTALE_STRONG ? "2 Switch rate + 1" : "a list"; }
void etr_shstale_tick_at(int64_t now, uint8_t *b, size_t sz) {
    if (!S.cfg_done) {
        S.cfg_done = 1; etr_shstale_parse(getenv("DM_ETR_SHSTALE"), getenv("DM_ETR_SHSTALE_AB"), &S.c); S.on = 1;
        LOG("[shstale] DM_ETR_SHSTALE=%s, _AB=%d s: the engine's shadow update throttle (r_shadowMaxStaleFrames per mip of spot / point lights, "
            "r_shadowParallelMaxStaleFrames per sun cascade; counted in frames, the Switch docked runs 30 fps); 1 = as often in real time as the Switch "
            "and never less (level 0 as the game), 2 = that + 1 frame (levels 1..), 0 = the game's 0,0,1,2,2 / 0,0,1,2", mode_name(S.c.mode), S.c.ab_s);
    }
    if (S.st < 0 || !b) return;
    // the frame interval (the game main thread, once a frame): loads / pauses (> 250 ms) left out
    if (S.t_last) { const int64_t dt = now - S.t_last; if (dt > 1000000 && dt < 250000000) S.ema_ns = S.ema_ns > 0 ? S.ema_ns * 0.9 + (double)dt * 0.1 : (double)dt; }
    S.t_last = now;
    if (!S.st) {
        const int a = name_is(b, sz, CV_SPOT, "r_shadowMaxStaleFrames"), c = name_is(b, sz, CV_SUN, "r_shadowParallelMaxStaleFrames");
        if (!a || !c) return;   // not constructed yet
        int ok = a > 0 && c > 0 && (uint64_t)T_SPOT + 20 <= sz;
        for (unsigned i = 0; ok && i < sizeof k_code / sizeof *k_code; i++) ok = k_code[i].off + 4u <= sz && *(const uint32_t *)(b + k_code[i].off) == k_code[i].word;
        if (!ok) { S.st = -1; LOG("[shstale] the shadow throttle is not as expected in this build (cvar objects / main+0x338467c / main+0x337dd90): left alone"); return; }
        S.st = 1;
    }
    int cs[ETR_SHSTALE_SPOT_N], cu[ETR_SHSTALE_SUN_N]; rd(b, T_SPOT, cs, ETR_SHSTALE_SPOT_N); rd(b, T_SUN, cu, ETR_SHSTALE_SUN_N);
    char t1[48], t2[48];
    if (!S.have || (S.wrote ? memcmp(cs, S.w_spot, sizeof cs) || memcmp(cu, S.w_sun, sizeof cu) : memcmp(cs, S.base_spot, sizeof cs) || memcmp(cu, S.base_sun, sizeof cu))) {
        // the game's own values: first seen, parsed from the command line, or a console change over ours (a new base)
        if (S.have && S.wrote) S.reparses++;
        memcpy(S.base_spot, cs, sizeof cs); memcpy(S.base_sun, cu, sizeof cu); S.wrote = 0; S.cand_n = 0; S.t_eval = 0;
        fmt5(t1, sizeof t1, cs); fmt4(t2, sizeof t2, cu);
        if (S.nlog++ < 400) LOG("[shstale] the game's tables: spot / point %s, sun %s%s", t1, t2, S.have ? " (parsed again: the base)" : "");
        S.have = 1;
    }
    if (S.c.mode == ETR_SHSTALE_GAME || S.c.mode == ETR_SHSTALE_LIST) return;   // (the game's / the command line's values stand)
    int ab_flip = 0;
    if (S.c.ab_s > 0) {
        if (!S.t_ab) S.t_ab = now;
        else if (now - S.t_ab >= (int64_t)S.c.ab_s * 1000000000ll) { S.t_ab = now; S.on = !S.on; ab_flip = 1; }
    }
    if (!ab_flip && S.t_eval && now - S.t_eval < 1000000000ll) return;   // once a second
    S.t_eval = now;
    const double fps = S.ema_ns > 0 ? 1e9 / S.ema_ns : 0;
    int ts[ETR_SHSTALE_SPOT_N], tu[ETR_SHSTALE_SUN_N];
    if (S.on) { etr_shstale_rule(&S.c, fps, S.base_spot, k_sw_spot, ETR_SHSTALE_SPOT_N, ts); etr_shstale_rule(&S.c, fps, S.base_sun, k_sw_sun, ETR_SHSTALE_SUN_N, tu); }
    else { memcpy(ts, S.base_spot, sizeof ts); memcpy(tu, S.base_sun, sizeof tu); }
    if (ab_flip) LOG("[shstale] A/B: the rule %s (every %d s; mono %.3f s, fps %.1f)", S.on ? "ON" : "OFF", S.c.ab_s, now / 1e9, fps);
    if (!memcmp(ts, cs, sizeof ts) && !memcmp(tu, cu, sizeof tu)) { S.cand_n = 0; return; }
    // a change waits for the same answer twice (2 s) - the frame rate near a step does not flap the tables; an A/B flip goes at once
    if (!ab_flip && (!S.cand_n || memcmp(ts, S.cand_spot, sizeof ts) || memcmp(tu, S.cand_sun, sizeof tu))) {
        memcpy(S.cand_spot, ts, sizeof ts); memcpy(S.cand_sun, tu, sizeof tu); S.cand_n = 1; return;
    }
    S.cand_n = 0;
    wr(b, T_SPOT, ts, ETR_SHSTALE_SPOT_N); wr(b, T_SUN, tu, ETR_SHSTALE_SUN_N);
    memcpy(S.w_spot, ts, sizeof ts); memcpy(S.w_sun, tu, sizeof tu); S.wrote = 1; S.writes++;
    fmt5(t1, sizeof t1, ts); fmt4(t2, sizeof t2, tu);
    if (S.nlog++ < 400) LOG("[shstale] fps %.1f: spot / point %s, sun %s (stale frames per level; %s%s)", fps, t1, t2, mode_name(S.c.mode), S.on ? "" : ", A/B off");
}
void etr_shstale_tick(void) {
    static uint8_t *b; static size_t sz;
    if (!b) for (int m = 0; m < g_nmod; m++) if (!strcmp(g_mod[m].name, "main")) { b = g_mod[m].base; sz = g_mod[m].size; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    etr_shstale_tick_at((int64_t)ts.tv_sec * 1000000000ll + ts.tv_nsec, b, sz);
}
#endif
