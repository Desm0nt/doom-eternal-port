// [ETERNAL route B] Package 3.3 (docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.3; 3.7 "Сборка конвейера"): the warm-up and the seed.
// DM_VK_NATIVE=1 only. The interface to hle_etr_vkn.c (install, census), to hle_etr_vkn_draw.c (a graphics program is ready; the doors
// the replay builds through), to hle_etr_vkn_comp.c (the driver cache) and the host-test doors. The design is in hle_etr_vkn_warm.c.
#ifndef DM_HLE_ETR_VKN_WARM_H
#define DM_HLE_ETR_VKN_WARM_H
#include <stdint.h>
#include <vulkan/vulkan.h>

// hle_etr_vkn.c etr_vkn_after_load (mode 1, after the draws' install): DM_VK_NATIVE_WARM / _SEED / _WARM_JOBS, the driver cache's
// loader, the build hook, the worker threads. The census line every 10 s.
void etr_vkn_warm_install(void);
void etr_vkn_warm_census(void);
// The driver cache kept in its file (hle_etr_vkn_comp.c builds its compute pipelines with it); VK_NULL_HANDLE = the warm-up is off.
VkPipelineCache etr_vkn_warm_cache(void);

// ---- hle_etr_vkn_draw.c ----
// A graphics program of the draw path (its gprog: the pointer its pipeline keys carry in vkn_pso_key.prog) has its modules and layouts:
// called on the program worker right BEFORE the program is published as ready (no draw can build a pipeline of it earlier).
void etr_vkn_warm_prog_ready(const void *gprog);
// What the replay builds a ready program's pipelines from (hle_etr_vkn_draw.c: the same objects its draws hand to the pipeline build).
typedef struct etr_vkn_draw_parts {
    uint64_t skey[5];          // the bundle key of each translator stage (VS, TCS, TES, GS, FS), 0 = no such stage
    uint8_t stages, heaps;     // bit = stage present; 1 = the layout has the heap sets 0 / 1 (the program set is then 2, else 0)
    uint16_t vs_inputs;        // locations the vertex module reads
    VkShaderModule mod[5];     // the draw's own modules (VS, TCS, TES, GS, FS)
    VkPipelineLayout layout;   // the program's pipeline layout
    uint32_t spv_words;        // the SPIR-V words of its modules (the warm-up builds small programs first)
} etr_vkn_draw_parts;
int etr_vkn_draw_prog_parts(const void *gprog, etr_vkn_draw_parts *out);   // 0 = ok
// The "в" writer variant's layout of the program (its sets + wdsl; made once a program: the draw path's own writer_layout).
VkPipelineLayout etr_vkn_draw_writer_layout(const void *gprog, VkDescriptorSetLayout wdsl);
// [5.15 30.11] a merged pipeline (key variant bit 0x40, hle_etr_vkn_merge.h: the runs of 3.6б, the series of 5.4, the record draws of 5.15) is
// built from the program's merged modules: src (filled as for the program's own pipeline: parts.mod, the layout - for a writer variant
// wvar = its key variant without 0x40, the writer's layout) gets the merged vertex module, the merged fragment module (the writer kind's
// merged flag module for a writer), the predicate layout of a conditional program, the record attributes - as the draw path's mx_fill.
// 0 = ok, -1 = the program has no merged modules.
struct vkn_pso_src;
int etr_vkn_draw_merged_src(const void *gprog, uint8_t wvar, struct vkn_pso_src *src);

// ---- host-test doors ----
void etr_vkn_warm_drain(void);   // wait (<= 10 s) until the workers have nothing they could do now: list loaded, notes written, jobs done
void etr_vkn_warm_save(void);    // write the driver cache file now (the worker does it on its own timer); unchanged content is not rewritten
// [Р12 2.12] hle_lifecycle.c dm_host_shutdown (the graceful exit: the pause menu's quit, SIGTERM): the warm-up's main worker writes the driver
// cache file now if it changed; the caller waits at most budget_ms for it (the write itself never runs on the caller's thread)
void etr_vkn_warm_exit(int budget_ms);
enum { ETR_WARM_NL_PROG, ETR_WARM_NL_PASSID, ETR_WARM_NL_RP, ETR_WARM_NL_MSAA, ETR_WARM_NL_FMT, ETR_WARM_NL_QUEUE, ETR_WARM_NL_FULL, ETR_WARM_NL_N };
enum { ETR_WARM_R_FMT, ETR_WARM_R_PASS, ETR_WARM_R_WRITER, ETR_WARM_R_VTX, ETR_WARM_R_PARTS, ETR_WARM_R_MERGED, ETR_WARM_R_N };   // [5.15] R_MERGED: no merged modules
typedef struct etr_vkn_warm_stats {
    uint64_t frame_builds, frame_build_ns, frame_build_max_ns, frame_fast, frame_fail;   // pipelines built by draws (in a frame); <= 2 ms; failed
    uint64_t warm_builds, warm_build_ns, warm_fail, warm_had;                            // built by the warm-up; failed; the key was there already
    uint64_t compute_builds;                                                              // compute pipelines built with the cache (hle_etr_vkn_comp.c)
    uint32_t listed, loaded, appended, bad, seed_loaded, seed_known;                      // list entries in memory / from the file / new this run / bad;
                                                                                          //  seed records taken / the device's list had them
    uint32_t replayed, deferred, refused[ETR_WARM_R_N], not_listable[ETR_WARM_NL_N];     // records built for a program; waiting for the writer; refused
    uint32_t progs, progs_matched, jobs_lost;                                             // programs seen ready / with at least one record
    uint64_t seed_had, seed_differ, seed_unknown;                                         // DM_VK_NATIVE_SEED=2: in-frame builds the seed had / not
    uint64_t cache_loaded, cache_saved, saves, save_fail; int cache_state;                // driver cache file bytes; 0 none yet, 1 loaded, 2 empty, 3 refused
    int files;                                                                            // 1 = the directory is known and writable
    uint64_t list_bytes;                                                                  // the list file's size
    uint32_t inflight_peak;                                                               // the most graphics builds at once (all threads)
    uint64_t yields, yield_ns, jobs_old;                                                  // warm builds that waited for a frame's build; jobs taken by age
    // [Р6 2.12] the program pre-build: queued, built (ns, max), failed, the class built already, skipped (etr-vkn-prog-warm.bin), no template
    // record, formats / pass, writer refused; the file's entries written
    uint64_t px_queued, px_built, px_ns, px_max, px_fail, px_had, px_file, px_notpl, px_fmt, px_writer, pw_saved;
    // [Р6] the builds a draw waited for, by whether the class of its program was built before in this run (cold = the slow kind); builds of
    // the merge worker (background)
    uint64_t dr_cold, dr_cold_ns, dr_cold_max, dr_warm, dr_warm_ns, dr_warm_max, dr_unk, dr_unk_ns, bg_builds, bg_ns;
    // [Р6] the fallback: keys queued, draws left out, draws =2 would leave out, async builds (ns, max, failed), cold builds kept in the
    // frame by reason (ETR_WARM_A_*)
    uint64_t as_queued, as_skipped, as_would, as_built, as_ns, as_max, as_fail, as_no[6];
    // [Р12 2.12] the driver cache file: attempts found unchanged (nothing written), saves made because the app went to the background / at
    // the graceful exit, VK_INCOMPLETE re-asks, the longest vkGetPipelineCacheData (the driver cache's lock: a frame's build waits that long)
    // and the longest write (tmp + fsync + rename, on the warm-up's main worker)
    uint64_t sv_same, sv_away, sv_exit, sv_retry, sv_get_max_ns, sv_wr_max_ns;
} etr_vkn_warm_stats;
enum { ETR_WARM_A_OPAQUE, ETR_WARM_A_STENCIL, ETR_WARM_A_NOCOLOR, ETR_WARM_A_SMALL, ETR_WARM_A_OTHER, ETR_WARM_A_FULL };
// [Р6] hle_etr_vkn_state.c, a miss about to be built in a frame: 1 = leave the draw out (DM_VK_NATIVE_ASYNC_PIPE: its key is built off the
// frame), 0 = build it now. w / h the open pass's size (0 unknown), dry = the sort's look-up (not counted).
struct vkn_pso_key; struct vkn_pso_src;
int etr_vkn_warm_async(const struct vkn_pso_key *k, const struct vkn_pso_src *src, uint32_t w, uint32_t h, int dry);
// [Р6] the merge worker (hle_etr_vkn_merge.c) marks its thread: its builds are counted as background, not as a frame's
void etr_vkn_warm_mark_bg(void);
void etr_vkn_warm_stats_get(etr_vkn_warm_stats *s);
#endif
