// [ETERNAL route B, P3 27.11] The pre-pass and the shading recorded in chunks on several threads: hle_etr_vkn_parrec.c.
#ifndef DM_HLE_ETR_VKN_PARREC_H
#define DM_HLE_ETR_VKN_PARREC_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
int etr_vkn_parrec_install(uint8_t *main_base, uint64_t main_size);   // at DM_VK_NATIVE=1, after the frame (hle_etr_vkn.c); 0 = ok / off
void etr_vkn_parrec_census(void);                                    // "[vkn] parrec/10s"
int etr_vkn_parrec_mode(void);                                       // DM_VK_NATIVE_PARREC in force (0 = off)
// the range code's target (the trampolines; host tests call it directly): start | end << 32 for the loop of (job, arg, list, chunk i); w 0 pre-pass, 1 shading
uint64_t etr_vkn_parrec_range(uint8_t *job, uint8_t *arg, const uint8_t *list, uint32_t i, uint32_t w);
void etr_vkn_parrec_test_set(void (*pre)(void *, void *), void (*op)(void *, void *), uint8_t *base, int mode, int k, int min);   // host tests
void etr_vkn_parrec_test_stop(void);
void etr_vkn_parrec_stats(uint64_t out[4]);   // splits pre-pass / shading, chunks, recordings lost
// [5.18 30.11] DM_VK_NATIVE_PARREC_BAL (1 default: chunk boundaries by the measured cost; 0 equal counts): the switch after the install (host tests;
// the shares are learnt again) and the boundaries of pass w's last split (b[0..K], returns K; 0 = none yet)
void etr_vkn_parrec_test_bal(int bal);
// [jobs2 3.12] DM_VK_NATIVE_PARREC_STEAL / _STEAL_N / _STEAL_PCT / _ONJOBS for host tests (ONJOBS: the test's threads call the help as the
// game's idle workers would); the pieces of pass w's last split and who recorded each; the help (hle_etr_jobs2.c's door calls it)
void etr_vkn_parrec_test_steal(int steal, int n, int pct, int onjobs);
int etr_vkn_parrec_test_by(int w, int *by, int cap);
int etr_vkn_parrec_help(void);
int etr_vkn_parrec_bounds(int w, int32_t *b, int cap);
#ifdef __cplusplus
}
#endif
#endif
