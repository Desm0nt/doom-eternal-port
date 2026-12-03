// [ETERNAL route B, dup 3.12] "Double CPU work": what the engine computes on its threads that route B redoes or throws away
// (docs/NATIVE_ROADMAP_2026-11-27.md "3.12 волна: dup"). Two parts:
//
// 1. DM_ETR_DUP_TCREC - the dead index counter of the Switch's triangle-cull records (hle_etr_dup.c). The front end 0x331f420 (per
//    visible entity, on the job workers) gives every surface with the culling bit an occlusion-query slot ([ctx+0x260], atomic; the
//    report index 0x76a2978 + slot * 32 - LIVE: route B's visibility uses it) AND a firstIndex: an atomic add of the surface's index count
//    to [ctx+0x258] (shared by the 5 workers: a contended LL/SC loop a surface, ~4200 a frame) written into the record s0[slot]
//    {0, 1, firstIndex} for the culling geometry shader. With fwd_direct + DM_VK_NATIVE_TRICULL 1 + no compute cull (the 2.5 GSDEAD
//    decision, etr_vkn_gsdead_applied) nobody uses firstIndex: the shading pass draws the full lists, the pass-through GS is dropped and the
//    few staying ones lost their s1 accesses (where firstIndex points). The only other effect of the counter: past 0x900000 indices in a
//    frame the original gives no slot (no query) - the =2 verify counts those surfaces.
//      1 (default when the records are dead): the counter's atomic is skipped (firstIndex = 0; the slot, the record words {0, 1} as before)
//      0: the engine's code; 2: verify - the engine's code + the count of surfaces the original refused a slot by the limit (expected 0:
//         then 1 is the same picture and the same slots); 3: 1 + the record stores skipped too (an experiment: the staying GS family's
//         record word 0 is then not reset by the CPU; not a default)
//    Two copies of the block (0x331f71c.., 0x3321838..): 4 + 4 words each go to trampolines that read one flag byte (switchable live).
// 2. The census (DM_ETR_DUP_CENSUS=1; on by itself with DM_ETR_DUP_AB or TCREC=2): every 2 ms the state in effect (the TCREC flag,
//    Umbra's adaptive cvar) and what the frames did in it (frames, C = the counter's frame CPU, draws, Umbra's accurate-occlusion
//    threshold), a line every 10 s "[dup] census/10s" by state. DM_ETR_DUP_AB=<s>: the TCREC flag flips between its mode and 0 every
//    s seconds (A/B inside one free game; 5 puts both states into every line). Umbra's own A/B goes through the console
//    (DM_GAME_CMD_EVERY="r_umbraAdaptiveOcclusionThreshold 0;r_umbraAccurateOcclusionThreshold 100|r_umbraAdaptiveOcclusionThreshold 1").
// 3. DM_ETR_JOBPROF=1 - the job profiler (hle_etr_jobprof.c): which engine jobs take the workers' time, ms a frame, by A/B state.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { ETR_DUP_TC_N = 4 };   // trampolines: block 1 counter, block 1 records, block 2 counter, block 2 records
// ---- pure (host-tested) ----
// The four windows (image offsets) and their original words (main.raw of update v983040).
extern const uint64_t etr_dup_tc_site[ETR_DUP_TC_N];
extern const uint32_t etr_dup_tc_orig[ETR_DUP_TC_N][4];
// Build the four trampolines into t (>= ETR_DUP_TC_WORDS words) at address `at`; base = the image's base, flag = the flag byte's address,
// cnt = the verify counter's address (u64). off[i] = the word offset of trampoline i in t. Returns the words used.
// lse: the CPU has LSE (dm_cpu_lse()); 0 = ARMv8.0 (Cortex-A53 / A57 / A72 / A73): the =2 limit count without stadd (APP-04, relmods 3.12).
enum { ETR_DUP_TC_WORDS = 4 * 32 };
int etr_dup_tc_build(uint32_t *t, uint64_t at, uint64_t base, uint64_t flag, uint64_t cnt, uint32_t off[ETR_DUP_TC_N], int lse);
// The entry words of window i: ldr x16, #8; br x16; .quad tramp
void etr_dup_tc_entry(uint32_t w[4], uint64_t tramp);
// The mode from the environment value (NULL = unset) and whether the records are dead: the flag byte to run with; *why says.
int etr_dup_tc_mode(const char *env, int dead, const char **why);

// ---- live ----
int etr_dup_install(uint8_t *base, uint64_t size, uint64_t text_end);   // hle_etr_vkn.c (route B), after the tricull install
// The census (DM_ETR_DUP_CENSUS=1, or with DM_ETR_DUP_AB / TCREC=2): accumulators by the state in effect (key = TCREC flag on | Umbra adaptive << 1)
typedef struct { double secs, csum, tsum; uint64_t frames, draws, cn, tn; float tmin, tmax; int tn_mm; } etr_dup_acc;
void etr_dup_acc_tick(etr_dup_acc *A, int key, double dt_s, uint64_t dframes, uint64_t ddraws, double c_ms, int um_ok, float thr);   // pure
int etr_dup_acc_line(const etr_dup_acc *A, char *out, size_t cap);                                                                   // pure
int etr_dup_umbra(float *thr, int *adaptive);   // Umbra's accurate-occlusion threshold and the adaptive cvar (0 = not readable)
int etr_dup_ab_state(void);       // 0 = the configured (new) state, 1 = the old one (A/B window), -1 = no A/B
uint64_t etr_dup_tc_limit_hits(void);
// test hooks
void etr_dup_test_set(int mode);
uint8_t etr_dup_test_flag(void);
void etr_dup_test_image(uint8_t *base, uint64_t size);   // the image the Umbra cvars are read from

// ---- the job profiler (hle_etr_jobprof.c) ----
// One event of the job trace ring (hle_svc.c, DM_JOBTRACE): 64 bytes.
typedef struct { uint64_t sem, tp, lr, arg, tick, fn, x19, x24; } etr_jp_ev;
enum { ETR_JP_THR = 64, ETR_JP_DEPTH = 8, ETR_JP_FN = 2048, ETR_JP_TOP = 24 };
typedef struct { uint64_t tp; int depth, waiting; uint64_t fn[ETR_JP_DEPTH]; uint8_t par[ETR_JP_DEPTH]; uint64_t s_job, s_wait, s_idle; } etr_jp_thr;
typedef struct { uint64_t fn, samples, wait, runs, early; double phase_sum; uint64_t phase_n; } etr_jp_fn;   // early: running samples before early_ms of the frame
typedef struct {
    etr_jp_thr thr[ETR_JP_THR]; int nthr;
    etr_jp_fn fns[2][ETR_JP_FN];   // by A/B state
    uint64_t samples[2], events, bad, lost, overflow, unknown_fn;
    double early_ms;   // the frame's head: MAIN's begin -> the pre-pass loops (s72-B0: 6.7 ms; DM_ETR_JOBPROF_EARLY_MS)
} etr_jp_state;
// pure: feed one event (rd reads a u64 of guest memory: the job record's function at +0x10; returns 0 on a bad address)
void etr_jp_feed(etr_jp_state *s, const etr_jp_ev *e, uint64_t (*rd)(uint64_t addr));
// pure: one sample of every known thread into table `ab`; phase_ms = now - MAIN's begin (< 0 = unknown)
void etr_jp_sample(etr_jp_state *s, int ab, double phase_ms);
void etr_jp_runs(etr_jp_state *s, int ab, uint64_t fn);   // one run of fn into table ab
// pure: feed the ring's events since *last (ring = {u64 idx; u64 pad[7]; etr_jp_ev[n_ent]}, n_ent a power of two); returns the count fed
uint64_t etr_jp_pump(etr_jp_state *s, const void *ring, uint64_t n_ent, uint64_t *last, int ab, uint64_t (*rd)(uint64_t addr));
// pure: the report of table `ab` (top ETR_JP_TOP by samples): sample period in ms, frames in the window, the image base (names)
int etr_jp_report(const etr_jp_state *s, int ab, double period_ms, double frames, uint64_t base, char *out, size_t cap);
const char *etr_jp_name(uint64_t off);   // a known job function's short name (NULL = unknown)
int etr_jobprof_start(uint64_t base); // hle_etr_dup.c: DM_ETR_JOBPROF (0 default); 1 = the sampler + lines
