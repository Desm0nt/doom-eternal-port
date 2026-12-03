// [ETERNAL 6.8 3.12] DM_GAME_PCPROF: a CPU-time sampler of the game's threads (where the game's own code spends the CPU in combat).
// Why: simpleperf sees the game's code as the "unknown" DSO (no file behind the image), and a report sorted by symbol spreads it
// one row per address below any percent limit - the combat profiles play-1202 / play67 / play71 hold no game function at all.
// What: each running thread gets a timer on its own CPU clock (timer_create, SIGEV_THREAD_ID, SIGPROF); the handler stores the PC, LR and
// the frame-pointer chain (main-relative where they fall in main) into the thread's ring; a writer thread drains the rings into
// <DM_RUNTIME_DIR>/gprof.bin and logs a line every 10 s (samples by module and thread). tools/game_hot.py turns the file into the table
// "game function -> % CPU, ms a frame, thread, callers" (function starts from main.raw).
// DM_GAME_PCPROF: 0 (default) off; 1 every thread that runs (the game's - one keeps the app's name - and ours: the module split shows
// which is which); 2 only the g1xxx-named game threads.
// DM_GAME_PCPROF_HZ (default 500 of CPU time a thread: ~3 busy cores = 1500 samples/s = 72 KB/s, 4 min ~17 MB), DM_GAME_PCPROF_S (default 600: then the timers stop and the file closes),
// DM_GAME_PCPROF_FILE (default <DM_RUNTIME_DIR>/gprof.bin).
#pragma once
#include <stdint.h>
#include <stddef.h>

enum {
    ETR_GP_DEPTH = 10,             // return addresses kept: LR + 9 frame records
    ETR_GP_TAG_SHIFT = 28,         // address code = tag << 28 | offset in its module
    ETR_GP_MAIN = 0, ETR_GP_SDK = 1, ETR_GP_DM = 2, ETR_GP_LIBC = 3, ETR_GP_VK = 4, ETR_GP_OTHER = 5, ETR_GP_NONE = 0xf,
    ETR_GP_NTAG = 6,
    ETR_GP_REC_SAMPLE = 0, ETR_GP_REC_MARK = 1, ETR_GP_REC_THREAD = 2,
};

// one record of gprof.bin (48 bytes, little-endian). kind SAMPLE: pc / ra[] = address codes (ETR_GP_NONE << 28 = past the chain).
// kind MARK (every second): ra[0..1] = monotonic ms (lo, hi), ra[2] = presents so far, ra[3] = the DM_GAME_FAST phase, ra[4] = samples
// dropped so far, ra[5] = the period in microseconds. kind THREAD: slot -> tid (pc) and its name (ra[0..3], 16 bytes).
typedef struct {
    uint32_t pc;
    uint8_t kind, slot; uint16_t n;    // n = valid ra[] entries (SAMPLE)
    uint32_t ra[ETR_GP_DEPTH];
} etr_gp_rec;
_Static_assert(sizeof(etr_gp_rec) == 48, "gprof record");

// the module ranges a code is made against (filled by the install; the tests fill it themselves)
typedef struct { uint64_t lo[ETR_GP_NTAG], hi[ETR_GP_NTAG]; } etr_gp_ranges;

uint32_t etr_gprof_code(const etr_gp_ranges *r, uint64_t addr);   // tag << 28 | offset, ETR_GP_NONE << 28 when outside them all
// fill a sample record: pc, lr, then the frame chain from fp read by rd (returns 0 when 16 bytes at a are not readable); stops at a
// null / unaligned / non-increasing fp or a record above sp + span. Pure: the handler passes a reader made of process_vm_readv.
typedef int (*etr_gp_read16)(uint64_t a, uint64_t out[2]);
void etr_gprof_fill(etr_gp_rec *o, const etr_gp_ranges *r, uint64_t pc, uint64_t lr, uint64_t fp, uint64_t sp, uint64_t span, etr_gp_read16 rd);
int etr_gprof_is_guest_name(const char *comm);   // "g1006p45c2" -> 1

int etr_gprof_install(uint8_t *main_base, uint64_t main_size);   // reads DM_GAME_PCPROF; 0 = off or on, <0 = failed (logged)
int etr_gprof_on(void);
