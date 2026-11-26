// [ETERNAL route B 4.1 27.11] The family policy of route B at run time (docs/NATIVE_PLAN_2026-11-25.md §5, §8 row 4.1): the class of the
// driver (dm/gfx/vkn/vkn_policy.h "ETR 4.1": by driverID, never by the GPU name), the DM_GFX_SIM_GPU model on the backend's view of the
// device, the defaults of the route B switches from the one table, and one census line naming the class, the reason and every switch's
// value with its source (policy / env).
// Decided ONCE, inside vkn_device()'s first fill (vkn_core.c calls vkn_dev_model_hook, weak): before anything of the backend saw the
// device. Mode 0 (the old path): the hook returns at once, nothing changes. Mode 2: decided and logged, the model is not applied. Mode 1:
// a DM_GFX_SIM_GPU class also hides from the backend's VkPhysicalDeviceFeatures / limits what that class lacks (vkn_policy_model_hides);
// conditional rendering and timestamps are refused through etr_vkn_pol_lacks (hle_etr_vkn_vis.c). Not emulated (the real device's facts):
// the subgroup width of the shader rewrites (a width of the model baked into SPIR-V would be wrong on this GPU; decisions see the model's
// width through etr_vkn_pol_subgroup), extensions the front end enabled other than conditional rendering, geometryShader (hiding it would
// drop barrier stages of the geometry programs that still run: the census names it instead), a driver's own bugs.
// Every function is weak: a link without this file (host tests of other packages) keeps each reader's own default (etr_vkn_pol_int).
#ifndef DM_HLE_ETR_VKN_POLICY_H
#define DM_HLE_ETR_VKN_POLICY_H
#include <stdint.h>
#include <stdlib.h>
#include "../gfx/vkn/vkn_policy.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct etr_vkn_pol {
    int resolved;                 // 1 = decided from a device
    int cls, real_cls, sim_cls;   // VKN_CLS_*: in force / the real driver's / the model's (-1 = no DM_GFX_SIM_GPU class)
    int family;                   // VKN_FAM_* of cls
    int gen;                      // the real name inside its class: Adreno model (750), Mali generation (4 / 5); 0 = not recognised
    uint32_t vendor, api, driver_real, driver, driver_version;   // driver = what the corrections and the pass policy see (the model's)
    uint32_t hides;               // VKN_MODEL_* in force (mode 1 with a model; else 0)
    uint32_t sg_real, sg;         // subgroup width of the device / the one decisions use (the model's); 0 = not known
    int rewrite_fault;            // vkn_policy_rewrite_fault of the REAL device (the translator rewrites' quad / warp32 rule)
    int mode;                     // DM_VK_NATIVE at the decision
    char name[64];
    const char *why;              // the class reason (vkn_policy_class_of, or "DM_GFX_SIM_GPU model")
} etr_vkn_pol;

const etr_vkn_pol *etr_vkn_pol_info(void) __attribute__((weak));   // never NULL (resolved = 0 before the device)
// The table default of switch `id` (VKN_RB_*) for the class in force. Before the device: the common default when every class agrees,
// else the "unknown" column (noted: the census reds a reader that decided before the device on a class that differs).
int etr_vkn_pol_def(int id) __attribute__((weak));
// The reader's value: a set environment variable (strtol base 0, as the readers' env_int) wins, else etr_vkn_pol_def; noted (value, source).
int etr_vkn_pol_env(int id) __attribute__((weak));
// A reader that decides by itself (env validated, capability fallbacks) notes the value it put in force.
void etr_vkn_pol_note(int id, int value, int from_env) __attribute__((weak));
int etr_vkn_pol_lacks(uint32_t model_bit) __attribute__((weak));   // 1 = the model in force lacks it (VKN_MODEL_*)
uint32_t etr_vkn_pol_subgroup(void) __attribute__((weak));          // the width decisions use (model's or device's; 0 = ?)
void etr_vkn_pol_census(void) __attribute__((weak));               // the full line once every switch read so far is noted, again on change
struct vkn_dev;
void vkn_dev_model_hook(struct vkn_dev *d) __attribute__((weak));  // vkn_core.c, inside the first fill of vkn_device()
// Host tests: forget the decision and the notes (the next device fill decides again).
void etr_vkn_pol_test_reset(void) __attribute__((weak));

// A reader's env_int with the table's default (the reader's own `d` when this file is not linked).
static inline int etr_vkn_pol_int(int id, const char *name, int d) {
    if (etr_vkn_pol_env) return etr_vkn_pol_env(id);
    const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : d;
}
static inline int etr_vkn_pol_defv(int id, int d) { return etr_vkn_pol_def ? etr_vkn_pol_def(id) : d; }
static inline void etr_vkn_pol_notev(int id, int v, int env) { if (etr_vkn_pol_note) etr_vkn_pol_note(id, v, env); }
static inline int etr_vkn_pol_lacksv(uint32_t bit) { return etr_vkn_pol_lacks ? etr_vkn_pol_lacks(bit) : 0; }

#ifdef __cplusplus
}
#endif
#endif
