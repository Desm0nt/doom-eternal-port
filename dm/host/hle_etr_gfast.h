// [ETERNAL 6.8 3.12] DM_GAME_FAST: the game's hot functions replaced by ours, switchable on the fly.
// Each entry of the table (hle_etr_gfast.c k_fns) patches the game function's first 4 words into a jump to a dispatch stub that reads
// the function's mode on every call:
//   0 = the original (the displaced 4 words, then back to fn + 16), 1 = ours, 2 = a check wrapper (runs the original through
//   etr_gfast_orig() and ours on copies, counts the differences and their size, returns the original's result).
// DM_GAME_FAST_<NAME> = 0 / 1 / 2 (default: the entry's), DM_GAME_FAST=0 = every entry off (no patch at all).
// DM_GAME_FAST_AB=<s> (default 0): a live A/B in one free game - every <s> seconds all entries flip between the original and their mode;
// the log marks each flip ([gfast] A/B), DM_GAME_PCPROF marks its seconds with the phase; compare windows of similar draw counts.
// The census line ([gfast] 6.8/10s) every 10 s: calls in mode 2 and differences per entry.
#pragma once
#include <stdint.h>

enum { ETR_GF_STUB_WORDS = 24, ETR_GF_ORIG_AT = 9, ETR_GF_MAX = 16 };

typedef struct {
    const char *name;     // DM_GAME_FAST_<name>
    uint32_t off;         // main offset of the entry
    uint32_t orig[4];     // its first 4 words in this build (must be PC-independent: they run in the stub)
    void *ours, *check;   // mode 1 / mode 2 (check may be NULL: mode 2 then runs the original)
    int def;              // default mode
    const char *what;
} etr_gfast_def;

// pure parts (host test)
int etr_gfast_pcrel(uint32_t w);   // 1 = a PC-relative instruction (cannot be displaced)
// the stub at address `at` (its words in out[ETR_GF_STUB_WORDS]): mode load from `mode_addr`, `ours`, `check`, the 4 displaced words,
// back to `ret`
void etr_gfast_stub(uint32_t *out, uint64_t at, uint64_t mode_addr, uint64_t ours, uint64_t check, const uint32_t disp[4], uint64_t ret);
void etr_gfast_entry(uint32_t out[4], uint64_t stub);   // the 16-byte entry patch: ldr x16, #8; br x16; .quad stub
int etr_gfast_mode_of(const char *all, const char *own, int def);   // env parse: DM_GAME_FAST, DM_GAME_FAST_<name>
int etr_gfast_ab_phase(uint64_t ms_since_start, unsigned period_s);   // 1 = ours (the first period), 0 = the originals

// run time
int etr_gfast_install(uint8_t *base, uint64_t size, uint64_t text_end);
int etr_gfast_install_table(uint8_t *base, uint64_t size, uint64_t text_end, const etr_gfast_def *defs, int n);   // (test: own table)
void *etr_gfast_orig(int i);         // the original as a callable function (check wrappers)
void etr_gfast_note(int i, uint64_t calls, uint64_t diffs, double worst);   // a check wrapper's result
int etr_gfast_phase(void);           // the A/B phase (1 when no A/B runs)
int etr_gfast_mode(int i);
void etr_gfast_set_phase(int ph);    // all entries: 1 = their configured mode, 0 = the originals
void etr_gfast_census(char *out, unsigned cap);
