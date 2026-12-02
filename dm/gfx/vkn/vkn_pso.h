// [ETERNAL route B] Package 2.2 (docs/NATIVE_PLAN_2026-11-25.md 2.4, 3.3 p.1, 3.7): the pipeline of a draw from the engine's 64-bit
// state word (RB_GL_State, work/re-native/glstate_bits.tsv, docs/native/ETR-MAP-2.md 3), the targets' formats, the bound program and
// the vertex layout. No game addresses, no NVN objects: dm/host/hle_etr_vkn_state.c reads the engine's cache and passes plain values.
// (Named vkn_pso, not vkn_state: DOS2's vkn_state.h - render passes, framebuffers, DOS2's engine state objects - is what vkn_pass.c
// of package 2.4 expects under that name; the two must be able to live side by side.)
//
//   decode     the word -> the NVN values RB_GL_State 0x32899d4 sets (its tables, bit for bit) and -> Vulkan;
//   key        word & VKN_PSO_WORD_MASK, normalised (what cannot reach the GPU with these targets is cleared), + program + vertex
//              layout id + NVN formats of the targets + primitive. memcmp-equal keys are one pipeline;
//   vtx        vertex layouts as content ids (two contexts with equal attributes / strides share one id; ids are never freed);
//   table      one table for all 13 contexts: lock-free lookups (an entry is published by its tag, release / acquire), inserts and
//              builds under a mutex-free once-flag per entry (a second thread asking for a key being built waits for it: never built
//              twice); entries live until shutdown;
//   build      VkGraphicsPipelineCreateInfo from the key and the caller's objects (modules, layout, render pass). Dynamic state as the
//              PC build of the same engine (ETR-PC-NAMES 3): viewport, scissor, stencil compare / write mask and reference, line
//              width, depth bias. Blending by the Switch rule (word & 0xc003f != 0), one blend / write mask for every target.
//              Only Vulkan 1.1 core; polygon mode LINE only with fillModeNonSolid (else FILL, counted).
#ifndef DM_VKN_PSO_H
#define DM_VKN_PSO_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#ifdef __cplusplus
extern "C" {
#endif

// The bits of the word that reach a pipeline: 0-16, 18-19 (blend, masks, depth, line, offset, cull), 36-47 (stencil), 50, 51. Bit 17
// (alpha to coverage) only with MSAA (Switch draws 1 sample: RB_GL_State never reads it); 20-35 (stencil reference / mask) are
// dynamic state; 48, 49, 52-63 are no GPU state (neither Switch nor the PC builder reads them).
#define VKN_PSO_WORD_MASK 0x000CFFF0000DFFFFull
#define VKN_PSO_BLEND_BITS 0x00000000000C003Full     // blending on when any is set (Switch rule)
#define VKN_PSO_STENCIL_BITS 0x0000FFF000000000ull   // stencil test on when any is set

// ---- the word as RB_GL_State applies it (NVN enum values) ----
typedef struct vkn_pso_nvn {
    uint8_t blend_src, blend_dst, blend_eq, blend_en;      // BlendFunc (src = dst for colour and alpha), BlendEquation (both), enable
    uint8_t write[4];                                      // R, G, B, A written (the cache bytes ctx+0x151..0x154: 1 = write)
    uint8_t depth_write, depth_test, depth_func;           // DepthWriteEnable, DepthTestEnable, DepthFunc
    uint8_t stencil_test, stencil_func, sfail, szfail, szpass;   // both faces (NVN face 3)
    uint8_t cull;                                          // PolygonState CullFace: 0 none, 1 front, 2 back
    uint8_t front;                                         // FrontFace: 0 CW, 1 CCW
    uint8_t poly_mode;                                     // PolygonMode: 1 line, 2 fill
    uint8_t poly_offset;                                   // bit 12 (the enables also need factor / units != 0: vkn_pso_offset_enables)
    uint8_t a2c;                                           // bit 17 (not applied on Switch)
    uint8_t stencil_ref, stencil_mask;                     // bits 20-27, 28-35 (mask = value mask and write mask)
} vkn_pso_nvn;
void vkn_pso_decode(uint64_t word, vkn_pso_nvn *o);
// PolygonStateSetPolygonOffsetEnables of RB_GL_State / W_PolyOfs: bit 12 and (units != 0 or factor != 0) -> 2 (LINE, bit 11) or 4
// (FILL), else 0.
uint32_t vkn_pso_offset_enables(uint64_t word, float units, float factor);

// ---- NVN -> Vulkan (out-of-range values: the nearest legal value and *bad += 1 when bad is not NULL) ----
VkBlendFactor vkn_pso_vk_factor(uint32_t nvn, int *bad);    // 1 ZERO, 2 ONE, 3 SRC_COLOR ... 10 1-DST_COLOR, 11 SRC_ALPHA_SATURATE
VkBlendOp vkn_pso_vk_blend_op(uint32_t nvn, int *bad);      // 1 ADD, 2 SUBTRACT, 3 REVERSE_SUBTRACT, 4 MIN, 5 MAX
VkCompareOp vkn_pso_vk_compare(uint32_t nvn, int *bad);     // 1 NEVER ... 8 ALWAYS (= Vulkan + 1)
VkStencilOp vkn_pso_vk_stencil_op(uint32_t nvn, int *bad);  // 1 KEEP ... 8 DECR_WRAP (= Vulkan + 1)
VkCullModeFlags vkn_pso_vk_cull(uint32_t nvn);              // 0 none, 1 front, 2 back, 3 both
// NVN 0 = CW, 1 = CCW. With the old path's viewport (negative height, upper-left origin) NVN CCW stays VK CCW; lower_left = the
// game set the GL origin and the viewport is not flipped (DM_GFX_TAA_FIX 2 of the old path): the winding inverts.
VkFrontFace vkn_pso_vk_front(uint32_t nvn, int lower_left);
VkPrimitiveTopology vkn_pso_vk_topology(uint32_t nvn_prim, int *bad);   // NVNdrawPrimitive (the old path's table)
VkFormat vkn_pso_vk_vertex_format(uint32_t nvn_fmt);        // NVN vertex attribute format, VK_FORMAT_UNDEFINED = none / unknown
// NVN depth format -> aspects: bit 0 depth, bit 1 stencil (0x31 S8, 0x32 D16, 0x33 D24X8, 0x34 D32F, 0x35 D24S8, 0x36 D32FS8).
uint32_t vkn_pso_depth_aspects(uint32_t nvn_fmt);

// ---- vertex layouts ----
enum { VKN_PSO_LOCS = 16, VKN_PSO_STREAMS = 16, VKN_PSO_VTX_IDS = 4095 };
typedef struct vkn_pso_vtx {
    uint8_t nattr, nstream, pad[2];                      // bound attributes (locations 0..nattr-1), bound streams
    struct { uint16_t fmt; uint8_t stream, pad; uint32_t offset; } a[VKN_PSO_LOCS];   // NVN format (0 = disabled), by location
    struct { uint32_t stride, divisor; } s[VKN_PSO_STREAMS];
} vkn_pso_vtx;
// Content id (1-based; 0 = the table is full, counted). Entries beyond nattr / nstream are ignored (cleared before hashing).
uint32_t vkn_pso_vtx_id(const vkn_pso_vtx *v);
const vkn_pso_vtx *vkn_pso_vtx_get(uint32_t id);   // NULL = no such id

// ---- the key ----
typedef struct vkn_pso_key {
    uint64_t word;        // vkn_pso_key_word()
    uint64_t prog;        // the bound program as the caller identifies it (the NVNprogram address; 0 = none)
    uint32_t vtx;         // vkn_pso_vtx_id (0 = no vertex input)
    uint16_t fmt[8];      // NVN format of colour target i (0 = none), i < nrt
    uint16_t depth_fmt;   // NVN format of the depth target (0 = none)
    uint8_t nrt;          // colour targets 0..8
    uint8_t prim;         // NVNdrawPrimitive
    uint16_t pass;        // the render pass compatibility id of the pass layer (0 = described by the formats alone)
    uint8_t restart;      // primitive restart on (the caller: SetPrimitiveRestart on and a strip topology; Vulkan 1.1 has it static)
    uint8_t variant;      // [хвосты 26.11] 0 = the draw's own stages; 1 = the "в" pre-pass flag writer (package 2.6): the caller's fragment
                          // module and layout differ (hle_etr_vkn_draw.c) - another pipeline of the same draw state
    uint8_t ceil;         // [5.1 29.11] DM_VK_NATIVE_CEIL (hle_etr_vkn_ceil.h): VKN_PSO_CEIL_CULL = cull FRONT_AND_BACK; VKN_PSO_CEIL_FS = the caller's
                          // fragment module is the constant stub (another pipeline); 0 = as before
    uint8_t pad[3];
} vkn_pso_key;            // 48 bytes, no padding holes (zero it, then fill)
enum { VKN_PSO_CEIL_CULL = 1, VKN_PSO_CEIL_FS = 2 };
_Static_assert(sizeof(vkn_pso_key) == 48, "vkn_pso_key is hashed and compared as bytes");
// The word part: masked, then normalised - no colour target: blend and write mask bits cleared; no depth target or depth test off:
// depth write off, depth func 0; no stencil aspect: the stencil bits cleared; blending off: the factor / equation bits are 0 already.
uint64_t vkn_pso_key_word(uint64_t word, uint32_t nrt, uint32_t depth_aspects);
uint64_t vkn_pso_key_hash(const vkn_pso_key *k);   // never 0

// ---- the shared table and the build ----
enum { VKN_PSO_REC_MAX = 12, VKN_PSO_SPEC_MAX = 160 };   // [ETERNAL 5.15д] record vectors (was 8), specialization words of the vertex stage
typedef struct vkn_pso_src {
    VkShaderModule mod[5];          // vertex, tessellation control, tessellation evaluation, geometry, fragment (VK_NULL_HANDLE = absent)
    VkPipelineLayout layout;
    VkRenderPass pass; uint32_t subpass;
    uint16_t vs_inputs;             // locations the vertex module reads (0 = unknown: no constant input added); a read location the
                                    // layout lacks reads binding VKN_PSO_NULL_BINDING (stride 0, R32G32B32A32_SFLOAT; the draw binds zeros)
    uint16_t patch_points;          // tessellation patch size (0 = 3)
    int lower_left;                 // vkn_pso_vk_front
    float line_width_max;           // (unused: line width is dynamic, the draw sets 1)
    // [ETERNAL 3.6б] a merged run's records (hle_etr_vkn_merge.h): rec_n uvec4 attributes (R32G32B32A32_UINT) at locations rec_loc[v], offset
    // 16 v, from binding VKN_PSO_REC_BINDING at rec_stride bytes a record, INSTANCE rate; the layout's attributes at those locations are
    // left out (the module does not read them); 0 = none (every other pipeline, byte for byte as before)
    uint8_t rec_n, rec_loc[VKN_PSO_REC_MAX]; uint16_t rec_stride;
    // [ETERNAL 5.15д 1.12] pull = 1: the vertex module reads its attributes itself (hle_etr_vkn_vtx.h): none of the layout's attributes or streams
    // and no null binding (only the records); spec_n > 0: the vertex stage specialized with constant ids spec_id + i = spec[i] (0: none)
    uint8_t pull; uint16_t spec_n; uint32_t spec_id; uint32_t spec[VKN_PSO_SPEC_MAX];
} vkn_pso_src;
enum { VKN_PSO_NULL_BINDING = 15, VKN_PSO_REC_BINDING = 14 };
// The pipeline of key k: a lock-free lookup; on a miss (src != NULL) the build, once - concurrent callers of the same key wait for
// it. VK_NULL_HANDLE: src NULL and not built yet / the build failed (cached: no rebuild storm, counted) / no device.
// *built (non-NULL) = 1 when this call built it (the caller counts builds in a frame); *ns = the build time.
VkPipeline vkn_pso_get(const vkn_pso_key *k, const vkn_pso_src *src, int *built, uint64_t *ns);
// [5.15ж 1.12] the same; its lookup / hit counters go to the caller's slot 0..VKN_PSO_SLOTS-1, which ONE thread at a time uses (a recording
// context: plain adds); another slot - the shared shards, as vkn_pso_get
enum { VKN_PSO_SLOTS = 64 };
VkPipeline vkn_pso_get_at(int slot, const vkn_pso_key *k, const vkn_pso_src *src, int *built, uint64_t *ns);
// The key's table entry without a build (DM_VK_NATIVE=2: the census of distinct keys). 1 = new key, 0 = known, -1 = table full.
int vkn_pso_touch(const vkn_pso_key *k);
// The create info of key k (for the host test and for logging); *storage keeps the arrays it points into. 0 = ok.
typedef struct vkn_pso_ci {
    VkGraphicsPipelineCreateInfo gp;
    VkPipelineShaderStageCreateInfo st[5];
    VkPipelineVertexInputStateCreateInfo vi; VkVertexInputBindingDescription vb[VKN_PSO_STREAMS + 1]; VkVertexInputAttributeDescription va[VKN_PSO_LOCS];
    VkPipelineInputAssemblyStateCreateInfo ia; VkPipelineTessellationStateCreateInfo ts; VkPipelineViewportStateCreateInfo vp;
    VkPipelineRasterizationStateCreateInfo rs; VkPipelineMultisampleStateCreateInfo ms; VkPipelineDepthStencilStateCreateInfo ds;
    VkPipelineColorBlendStateCreateInfo cb; VkPipelineColorBlendAttachmentState att[8];
    VkPipelineDynamicStateCreateInfo dy; VkDynamicState dyn[8];
    VkSpecializationInfo si; VkSpecializationMapEntry me[VKN_PSO_SPEC_MAX];   // [ETERNAL 5.15д] the vertex stage's (src->spec_n; pData = src->spec)
    uint32_t fixups;                // VKN_PSO_FIX_* applied (a device without a feature)
} vkn_pso_ci;
enum { VKN_PSO_FIX_LINE_AS_FILL = 1, VKN_PSO_FIX_BAD_ENUM = 2, VKN_PSO_FIX_VTX_FORMAT = 4 };
int vkn_pso_fill_ci(const vkn_pso_key *k, const vkn_pso_src *src, int fill_mode_non_solid, vkn_pso_ci *out);
// The dynamic state list every pipeline of this piece has (the draw sets all of them once per command buffer).
extern const VkDynamicState vkn_pso_dynamic[7];

typedef struct vkn_pso_stats {
    uint32_t entries, pipelines, failed, vtx_ids;
    uint64_t lookups, hits, builds, waits, build_ns, build_max_ns, table_full, vtx_full, fixups;
    uint32_t retries;   // [5.5f.6] builds that failed for a temporary reason (built again later; not in failed)
} vkn_pso_stats;
void vkn_pso_stats_get(vkn_pso_stats *s);
void vkn_pso_reset(void);    // host tests: forget everything (no pipeline is destroyed: tests use the mock)
uint32_t vkn_pso_gen(void);  // [mrg3 27.11] +1 at every vkn_pso_reset: a caller's memo of key -> pipeline holds while it is unchanged (pipelines are never destroyed)

// ---- [3.3 26.11] the warm-up (dm/host/hle_etr_vkn_warm.c) ----
// The build hook: called after every build of vkn_pso_get (on the thread that built it, after the entry is published: waiters already
// run on), with the key, the caller's objects, the result (VK_NULL_HANDLE = the build failed) and the build time. NULL = none.
typedef void (*vkn_pso_build_fn)(const vkn_pso_key *k, const vkn_pso_src *src, VkPipeline p, uint64_t ns);
void vkn_pso_set_build_hook(vkn_pso_build_fn fn);
// The driver cache's first bytes: the loader runs once, when the cache is made (on the first thread that needs it, under the cache
// mutex), and returns the bytes it checked (malloc'ed, freed here) and their size; 0 = none. If the driver refuses them, an empty cache
// is made and the loader is called again with data == NULL (to count it). Set it before the first build.
typedef size_t (*vkn_pso_cache_load_fn)(void **data);
void vkn_pso_set_cache_loader(vkn_pso_cache_load_fn fn);
VkPipelineCache vkn_pso_cache(void);          // the one VkPipelineCache (made now if needed; VK_NULL_HANDLE = no device): the save, compute builds
int vkn_pso_ready(const vkn_pso_key *k);      // 1 = key k has a built pipeline (no insert, no wait)
// [Р6 2.12] build key k from src through the one cache and destroy it at once (no table entry, no build hook, the build time still in
// vkn_pso_stats.build_ns): the warm-up's program pre-build - on Turnip the compiled shaders stay in the driver cache (its key is the stages +
// layout, not the fixed-function state), so a later build of the same stages with any state is a cache hit. 0 = built, -1 = failed / no device.
int vkn_pso_build_once(const vkn_pso_key *k, const vkn_pso_src *src, uint64_t *ns);
uint32_t vkn_pso_inflight(uint32_t *peak);    // graphics builds running now (vkCreateGraphicsPipelines); *peak = the most at once so far

#ifdef __cplusplus
}
#endif
#endif
