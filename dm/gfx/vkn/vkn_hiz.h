// [ETERNAL route B 5.4г 1.12] vkn_hiz: the two-phase pre-pass of roadmap 5.4 (docs/STAGE5_4D_HANDOFF.md) - the depth pyramid of what phase 1
// drew and the box test that sets the phase-2 draws' instance counts. Shared core: no game addresses; dm/host/hle_etr_vkn_hiz.c holds the
// engine's meaning (which draw is phase 2, its world box, the view's matrix) and calls in here.
//
// One vkn_hiz_rec per recorder (engine context), used only by the thread that records that context (the owner rule of vkn_mt).
//   - a REGION per (context, ring slot): host-visible, storage + indirect, grown at the slot's next begin when a recording ran out (the GPU
//     finished the slot then: the vkn_mt ring rule) - the same scheme as the visibility counter's regions (vkn_vis.h). The CPU writes the
//     phase-2 commands (20 bytes each) and their entries {world box, the bracket's stamp, flags} while it records; the GPU reads them after
//     the submit (host writes before vkQueueSubmit are visible to it);
//   - a BOUNDARY (outside any pass, after phase 1): one barrier (every earlier write -> the compute), the pyramid of the depth view (level 0:
//     8 x 8 pixel tiles, level 1: 64 x 64; each holds the FARTHEST depth of its texels), the test dispatch, one barrier (the compute ->
//     the indirect reads and the vertex stage). The test is an INDIRECT dispatch: one workgroup per run of the boundary, the size written
//     when the boundary's runs are all taken (vkn_hiz_boundary_done) - the CPU writes it before the submit;
//   - the runs (vkn_hiz_take + vkn_hiz_draw_run, in the reopened pass): mode 1 with VK_KHR_draw_indirect_count: one
//     vkCmdDrawIndexedIndirectCount over the run's compacted visible commands (the command processor never sees a hidden one); mode 1
//     without it: the hidden commands' instanceCount set to 0 in place, the run drawn with all of them; mode 2 (verify): the verdicts only,
//     the run drawn whole, and at the recording's end (vkn_hiz_rec_end, outside a pass) the check dispatch compares every verdict "hidden"
//     with the "в" flag its draw then wrote (vkn_vis.h: a sample passed) - BAD must stay 0;
//   - exactness: a command is hidden only when the box's nearest depth is strictly farther than the farthest depth of every tile its screen
//     rectangle (+ 1 pixel) touches (level 0 up to 16 x 16 of its tiles, level 1 up to 16 x 16, else seen), every corner in front of the camera inside [0, 1] depth: no fragment of it can pass the depth test
//     against what phase 1 left, so the depth, the "в" flags and the picture are those of drawing it. The host test checks the C model
//     against the pixels of random depth buffers (false culls 0).
// Tile GPUs: a boundary ends the pass (one more load / store of every attachment); on Turnip in sysmem nothing but the pass bins - the game
// side decides per device class (hle_etr_vkn_hiz.c).
#ifndef DM_VKN_HIZ_H
#define DM_VKN_HIZ_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_HIZ_HDR = 64, VKN_HIZ_NB = 8, VKN_HIZ_T0 = 8, VKN_HIZ_T1 = 64, VKN_HIZ_LOOP = 256, VKN_HIZ_MIN_CAP = 1024, VKN_HIZ_MAX_CAP = 65536, VKN_HIZ_RUN_MAX = 4095,
       VKN_HIZ_ENT = 8, VKN_HIZ_MAX_DIM = 4096, VKN_HIZ_ST = 64 };
// region words of capacity C (commands): header (boundary b at 8 b: dispatch x, y, z, first run, runs), runs at HDR (first | n << 20),
// entries at HDR + C (8 words: box lo xyz, hi xyz as floats, stamp, flags), commands at HDR + 9 C (5), out at HDR + 14 C (5), counts at
// HDR + 19 C (at the run's first command), verdicts at HDR + 20 C (1 = can be seen)
static inline uint32_t vkn_hiz_words(uint32_t cap) { return VKN_HIZ_HDR + 21u * cap; }
enum { VKN_HIZ_F_BOX = 1, VKN_HIZ_F_VERIFY = 2 };   // entry flags: a box to test; its boundary verifies (the check compares it)
enum { VKN_HIZ_OFF = 0, VKN_HIZ_ON = 1, VKN_HIZ_VERIFY = 2 };

// mode 1 / 2 (0 = nothing made); cnt_ext: VK_KHR_draw_indirect_count enabled on the device (compaction). Before the first boundary.
void vkn_hiz_config(int mode, int cnt_ext);
int vkn_hiz_mode(void);
int vkn_hiz_ready(void);   // the pipelines, the pyramid and the stats buffer made (lazily, once): 1 = usable

typedef struct vkn_hiz_rec vkn_hiz_rec;
vkn_hiz_rec *vkn_hiz_rec_new(uint32_t ctx);
// A recording of the context began in cb on ring slot `slot` (outside a pass, nothing of it recorded yet): the slot's region is grown when
// its last recording ran out of room, its boundary headers cleared.
void vkn_hiz_rec_begin(vkn_hiz_rec *h, VkCommandBuffer cb, uint32_t slot);
void vkn_hiz_rec_resume(vkn_hiz_rec *h, VkCommandBuffer cb);   // the same recording goes on (after vkn_hiz_rec_end): nothing is reset
// Before vkEndCommandBuffer, outside any pass: an open boundary is closed (vkn_hiz_boundary_done); the check dispatch of the verified
// boundaries (mode 2 / a verified boundary) is recorded. 1 = compute was recorded (the caller's compute binds are gone).
int vkn_hiz_rec_end(vkn_hiz_rec *h);

typedef struct vkn_hiz_view {
    float m[16];                 // the view: clip = M (x, y, z, 1), row-major (rows x, y, z, w)
    float vp[4], dr[2];          // the draws' VkViewport: x, y, width, height (negative = flipped), minDepth, maxDepth
    int flip;                    // 1 = a LESS-class pass (the farthest depth is the largest): the pyramid and the test on 1 - d
    int verify;                  // this boundary verifies (mode 2, or the game side's spot check at mode 1): verdicts only + the check
    int pctx;                    // [Р14 2.12] the profiler's context of the recording (vkn_mprof: the boundary's dispatches as a compute group); < 0 none
} vkn_hiz_view;
// [Р14 2.12] The view's matrix and the depth buffer in ONE convention. DOOM Eternal's frontend matrix (the one its own frustum test uses)
// is a FORWARD one - z_clip = A w + B, B < 0: d = A + B / w, near 0, far 1 (s65: A 1.00001, B -0.06015: near 0.06, far 6015) - while its
// pre-pass depth buffer is REVERSE (GREATER, near large: what the pyramid holds). The test then compared a box's d' ~ 0.94 .. 0.9999 with
// tiles of 6e-5 .. 0.06: never hidden (s65: HIDDEN 0 of 2650 a frame, "nearest d' > 0.5" 98.5 %, "tiles > 0.5" 0 %).
// The fit: the z row is checked to be A x the w row (+ B in its 4th column: a perspective projection - z a function of the depth alone);
// a matrix of the buffer's own convention is kept (VKN_HIZ_FIT_SAME). A forward matrix with a reverse buffer (VKN_HIZ_FIT_REV): the z row
// becomes (0, 0, 0, K), K = -B (1 + rel): the box's d = K / w. That is an UPPER bound (nearer) of the buffer's depth for a reverse
// projection with the same near plane, finite far (d = -B / w - n / (f - n)) or infinite (d = n / w = -B / (A w), A >= 1); rel covers the
// float rounding of A, B (from the game's float rows: 4.8e-7 (|z3| + |A w3|) / |B|) + 2e-3 (the GPU's own float arithmetic of w). A render
// near plane LARGER than the frontend's would break the bound: the check (=2 / SPOT) then says BAD and the census gives the margin needed
// (vkn_hiz.comp st[26]). VKN_HIZ_FIT_NO (-1): no w row / z not a function of the depth / a reverse matrix with a forward (LESS) buffer -
// no boundary. a / b (may be NULL): A, B.
enum { VKN_HIZ_FIT_NO = -1, VKN_HIZ_FIT_SAME = 0, VKN_HIZ_FIT_REV = 1 };
int vkn_hiz_view_fit(vkn_hiz_view *v, double *a, double *b);
// A boundary, outside any pass, after phase 1: the pyramid of `depth` (a sampled view of the depth aspect, single-sample, in layout `lay`;
// w x h its texels) and the test dispatch for the runs taken until vkn_hiz_boundary_done. 0 = recorded (the caller's compute binds are
// gone), -1 = not (no room for another boundary in this recording, not made, a size past VKN_HIZ_MAX_DIM): draw phase 2 as before.
int vkn_hiz_boundary(vkn_hiz_rec *h, VkImageView depth, VkImageLayout lay, uint32_t w, uint32_t hgt, const vkn_hiz_view *v);
int vkn_hiz_open(const vkn_hiz_rec *h);   // a boundary takes runs now
// n consecutive commands of the open boundary's region (one run, n <= VKN_HIZ_RUN_MAX): *first = the index of the first, *buf / *off the
// first command's place, *cmd its CPU words (5 a command; the entries are zeroed: no box). 0 = ok; -1 = no boundary open / no room (counted;
// the slot grows at its next begin): the caller draws the run as before.
int vkn_hiz_take(vkn_hiz_rec *h, uint32_t n, VkBuffer *buf, VkDeviceSize *off, uint32_t **cmd, uint32_t *first);
// Entry of command rec: its world box (lo xyz, hi xyz), the stamp of its "в" bracket (0 = none) and VKN_HIZ_F_BOX (the box may cull it).
void vkn_hiz_box(vkn_hiz_rec *h, uint32_t rec, const float box[6], uint32_t stamp, uint32_t flags);
// Draw the n commands at (buf, off) of this recording's region (a run taken with vkn_hiz_take) inside the pass: 0 = drawn (mode 1:
// through the count with the extension, else the commands as the test left them; the run is listed for the test); -1 = not one of its
// runs (the caller draws them as before). Mode 2: listed, drawn whole.
int vkn_hiz_draw_run(vkn_hiz_rec *h, VkCommandBuffer cb, VkBuffer buf, VkDeviceSize off, uint32_t n);
// The open boundary's runs are all taken: its dispatch size is written (the test runs over them). Also at the next boundary / rec_end.
void vkn_hiz_boundary_done(vkn_hiz_rec *h);

typedef struct vkn_hiz_stats {
    uint64_t boundaries, refused, runs, cmds, noroom, grown, checks_rec;
    // [5.4д 2.12] the audit (vkn_hiz_audit_set): recordings audited, their phase-2 commands (in runs), drawn (verdict 1), hidden (verdict 0),
    // LOST (no verdict: the test never reached them - must be 0), runs whose count / compacted commands differ from the verdicts (must be 0)
    uint64_t a_recs, a_cmds, a_vis, a_hid, a_lost, a_cnt_bad, a_out_bad, pyr_tiles;
    uint32_t gpu[VKN_HIZ_ST];   // the GPU's counters since start (vkn_hiz.comp: [0] tested [1] hidden [2] checked [3] checked + hidden [4] BAD [5..12] first bad
                                // entries [13] a corner behind / past the planes [14] the rectangle too big [15] no box; [5.4д] [16] commands the test went
                                // through [17] of them visible [18] level-0 pyramid tiles holding the far plane (nothing nearer drawn there) [19..22] tested
                                // boxes by screen share < 1 %, < 10 %, < 50 %, >= 50 % [23] tested boxes whose rectangle touches a far-plane tile [24] tested
                                // boxes whose nearest d' > 0.5 [25] whose rectangle's farthest d' > 0.5: one convention for both, or the matrix disagrees)
                                // [Р14 2.12] [26] the largest q = occ / dn (float bits) of a BAD one (verify: how much nearer the box really was - the
                                // margin K needed), [27..30] hidden boxes by q: <= 1.01, <= 1.05, <= 1.25, more (how many a larger margin would keep)
} vkn_hiz_stats;
void vkn_hiz_stats_get(vkn_hiz_stats *s);
// [5.4д 2.12] every n-th recording of a recorder's ring slot is audited at the slot's next begin (its GPU work is done): every phase-2
// command of its runs has the test's verdict (a command the test never reached keeps the take's mark: LOST), the compacted count and
// commands of each run match the verdicts. 0 = no audit. The audit reads the region back (host-visible memory: a CPU cost - sampled).
void vkn_hiz_audit_set(uint32_t every);

// ---- the C models (the shader's arithmetic; host tests play the GPU with them) ----
// The pyramid of a w x h depth image (row-major floats): t0 = ceil(w / 8) x ceil(h / 8) tiles, then t1 = ceil(t0w / 8) x ceil(t0h / 8)
// (the buffer: t0 then t1). Returns the floats written.
uint32_t vkn_hiz_model_pyr(const float *depth, uint32_t w, uint32_t h, int flip, float *pyr);
// The test of entry j's box against pyr (what step 2 decides): 1 = can be seen, 0 = hidden. why (may be NULL): 0 tested, 1 no box,
// 2 a corner behind / past the planes, 3 the rectangle too big.
uint32_t vkn_hiz_model_test(const uint32_t *ent8, const float *pyr, uint32_t w, uint32_t hgt, const vkn_hiz_view *v, int *why);
// Step 2 over a region's boundary (all its runs) in C: verdicts, the in-place instanceCount or the compaction (mode / ext as configured).
void vkn_hiz_model_boundary(uint32_t *words, uint32_t cap, uint32_t b, const float *pyr, uint32_t w, uint32_t hgt, const vkn_hiz_view *v, int compact);
// host tests: the CPU words of the region of (rec, ring slot) and its capacity; the push constants of the last boundary recorded
uint32_t *vkn_hiz_test_region(const vkn_hiz_rec *h, uint32_t slot, uint32_t *cap);
void vkn_hiz_test_last_view(vkn_hiz_view *v);   // [Р14] host tests: the view (matrix, viewport, depth range, flip) of the last boundary recorded
void vkn_hiz_reset_all(void);   // host tests: forget the global objects (the mock device is new)

#ifdef __cplusplus
}
#endif
#endif
