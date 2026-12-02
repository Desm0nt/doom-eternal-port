// [ETERNAL route B] Package 2.2: pipelines from the engine's state word (vkn_pso.h). No game addresses, no NVN objects.
// The decode tables are RB_GL_State's (main 0x32899d4: 0x502cf30, 0x500c710, 0x5010250, 0x502cf50; work/re-native/glstate_bits.tsv);
// the host test checks them against an expectation table generated from that file (tests/gen_pso_expect.py), not against this code.
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn.h"
#include "vkn_pso.h"
#include "vkn_drvw.h"   // [4.3 27.11] DM_GFX_PIPE_SERIAL lock, DM_GFX_NOOUT_MASK (route B: hle_etr_vkn_drv.c; weak)
#include "vkn_smod.h"   // [1.3 27.11] tokens of dropped modules -> real ones for the build (weak)
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------- decode
static const uint8_t k_src[8] = {2, 1, 9, 10, 5, 6, 7, 8};   // 0x502cf30: ONE, ZERO, DST_COLOR, 1-DST_COLOR, SRC_ALPHA, 1-SRC_ALPHA, DST_ALPHA, 1-DST_ALPHA
static const uint8_t k_eq[4] = {1, 3, 4, 5};                 // 0x5010250: ADD, REVERSE_SUBTRACT, MIN, MAX
static const uint8_t k_df[4] = {4, 7, 8, 3};                 // 0x500c710: LEQUAL, GEQUAL, ALWAYS, EQUAL (reverse Z)
static const uint8_t k_sf[8] = {8, 2, 4, 5, 7, 3, 6, 1};     // 0x502cf50: ALWAYS, LESS, LEQUAL, GREATER, GEQUAL, EQUAL, NOTEQUAL, NEVER
#define BIT(w, b) ((uint32_t)((w) >> (b)) & 1u)
void vkn_pso_decode(uint64_t w, vkn_pso_nvn *o) {
    memset(o, 0, sizeof *o);
    o->blend_src = k_src[w & 7]; o->blend_dst = (uint8_t)(((w >> 3) & 7) + 1); o->blend_eq = k_eq[(w >> 18) & 3];
    o->blend_en = (w & VKN_PSO_BLEND_BITS) != 0;
    for (int i = 0; i < 4; i++) o->write[i] = (uint8_t)!BIT(w, 7 + i);
    o->depth_write = (uint8_t)!BIT(w, 6); o->depth_test = (uint8_t)!BIT(w, 51); o->depth_func = k_df[(w >> 13) & 3];
    o->stencil_test = (w & VKN_PSO_STENCIL_BITS) != 0; o->stencil_func = k_sf[(w >> 36) & 7];
    o->sfail = (uint8_t)(((w >> 39) & 7) + 1); o->szfail = (uint8_t)(((w >> 42) & 7) + 1); o->szpass = (uint8_t)(((w >> 45) & 7) + 1);
    o->cull = BIT(w, 15) ? 0 : BIT(w, 16) ? 1 : 2;
    o->front = BIT(w, 50) ? 0 : 1;
    o->poly_mode = BIT(w, 11) ? 1 : 2;
    o->poly_offset = (uint8_t)BIT(w, 12); o->a2c = (uint8_t)BIT(w, 17);
    o->stencil_ref = (uint8_t)(w >> 20); o->stencil_mask = (uint8_t)(w >> 28);
}
uint32_t vkn_pso_offset_enables(uint64_t w, float units, float factor) {
    if (!BIT(w, 12) || (units == 0.0f && factor == 0.0f)) return 0;
    return BIT(w, 11) ? 2 : 4;
}

// ---------------------------------------------------------------- NVN -> Vulkan
VkBlendFactor vkn_pso_vk_factor(uint32_t n, int *bad) {
    switch (n) {
        case 1: return VK_BLEND_FACTOR_ZERO; case 2: return VK_BLEND_FACTOR_ONE;
        case 3: return VK_BLEND_FACTOR_SRC_COLOR; case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        case 5: return VK_BLEND_FACTOR_SRC_ALPHA; case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        case 7: return VK_BLEND_FACTOR_DST_ALPHA; case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
        case 9: return VK_BLEND_FACTOR_DST_COLOR; case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
        case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
        default: if (bad) ++*bad; return VK_BLEND_FACTOR_ONE;
    }
}
VkBlendOp vkn_pso_vk_blend_op(uint32_t n, int *bad) {
    static const VkBlendOp t[5] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX};
    if (n >= 1 && n <= 5) return t[n - 1];
    if (bad) { ++*bad; } return VK_BLEND_OP_ADD;
}
VkCompareOp vkn_pso_vk_compare(uint32_t n, int *bad) {
    if (n >= 1 && n <= 8) return (VkCompareOp)(n - 1);
    if (bad) { ++*bad; } return VK_COMPARE_OP_ALWAYS;
}
VkStencilOp vkn_pso_vk_stencil_op(uint32_t n, int *bad) {
    if (n >= 1 && n <= 8) return (VkStencilOp)(n - 1);
    if (bad) { ++*bad; } return VK_STENCIL_OP_KEEP;
}
VkCullModeFlags vkn_pso_vk_cull(uint32_t n) { return (VkCullModeFlags)(n & 3); }   // NVN 0 none, 1 front, 2 back, 3 both = Vulkan bits
VkFrontFace vkn_pso_vk_front(uint32_t n, int lower_left) {
    return ((n != 0) != (lower_left != 0)) ? VK_FRONT_FACE_COUNTER_CLOCKWISE : VK_FRONT_FACE_CLOCKWISE;
}
VkPrimitiveTopology vkn_pso_vk_topology(uint32_t p, int *bad) {
    switch (p) {
        case 0: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST; case 1: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST; case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        case 4: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST; case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP; case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
        case 10: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY; case 11: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;
        case 12: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY; case 13: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
        case 14: return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;
        default: if (bad) ++*bad; return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;   // 2 LINE_LOOP, 7 QUADS, 8 QUAD_STRIP, 9 POLYGON: none in Eternal
    }
}
VkFormat vkn_pso_vk_vertex_format(uint32_t f) {   // the NVN format numbering (the old path's format(), vertex part)
    static const VkFormat t[0x31] = {VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT,
        VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT,
        VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32_UINT, VK_FORMAT_R32_SINT,
        VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT,
        VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_UNORM, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT,
        VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32_UINT, VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R8G8B8_UNORM, VK_FORMAT_R8G8B8_SNORM, VK_FORMAT_R8G8B8_UINT, VK_FORMAT_R8G8B8_SINT,
        VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R16G16B16_UNORM, VK_FORMAT_R16G16B16_SNORM, VK_FORMAT_R16G16B16_UINT, VK_FORMAT_R16G16B16_SINT,
        VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R32G32B32_UINT, VK_FORMAT_R32G32B32_SINT,
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UINT, VK_FORMAT_R16G16B16A16_SINT,
        VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_R32G32B32A32_UINT, VK_FORMAT_R32G32B32A32_SINT};
    if (f < 0x31) return t[f];
    if (f >= 0x51 && f <= 0x6c) {
        static const VkFormat s[28] = {
            VK_FORMAT_R8_USCALED, VK_FORMAT_R8_SSCALED, VK_FORMAT_R16_USCALED, VK_FORMAT_R16_SSCALED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
            VK_FORMAT_R8G8_USCALED, VK_FORMAT_R8G8_SSCALED, VK_FORMAT_R16G16_USCALED, VK_FORMAT_R16G16_SSCALED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
            VK_FORMAT_R8G8B8_USCALED, VK_FORMAT_R8G8B8_SSCALED, VK_FORMAT_R16G16B16_USCALED, VK_FORMAT_R16G16B16_SSCALED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
            VK_FORMAT_R8G8B8A8_USCALED, VK_FORMAT_R8G8B8A8_SSCALED, VK_FORMAT_R16G16B16A16_USCALED, VK_FORMAT_R16G16B16A16_SSCALED, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED,
            VK_FORMAT_A2B10G10R10_SNORM_PACK32, VK_FORMAT_A2B10G10R10_SINT_PACK32, VK_FORMAT_A2B10G10R10_USCALED_PACK32, VK_FORMAT_A2B10G10R10_SSCALED_PACK32};
        return s[f - 0x51];
    }
    switch (f) {
        case 0x3d: return VK_FORMAT_A2B10G10R10_UNORM_PACK32; case 0x3e: return VK_FORMAT_A2B10G10R10_UINT_PACK32;
        case 0x3f: return VK_FORMAT_B10G11R11_UFLOAT_PACK32; case 0x6d: return VK_FORMAT_R8G8B8A8_UNORM; case 0x9a: return VK_FORMAT_B8G8R8A8_UNORM;
        default: return VK_FORMAT_UNDEFINED;
    }
}
uint32_t vkn_pso_depth_aspects(uint32_t f) {
    switch (f) { case 0x31: return 2; case 0x32: case 0x33: case 0x34: return 1; case 0x35: case 0x36: return 3; default: return 0; }
}

// ---------------------------------------------------------------- the key
uint64_t vkn_pso_key_word(uint64_t w, uint32_t nrt, uint32_t aspects) {
    w &= VKN_PSO_WORD_MASK;
    if (!nrt) w &= ~(uint64_t)(0x3f | 0x780 | 0xc0000);
    if (!(aspects & 1) || BIT(w, 51)) { w |= 1ull << 51 | 1ull << 6; w &= ~(3ull << 13); }
    if (!(aspects & 2)) w &= ~VKN_PSO_STENCIL_BITS;
    return w;
}
static inline uint64_t mix64(uint64_t h) { h ^= h >> 33; h *= 0xff51afd7ed558ccdull; h ^= h >> 33; h *= 0xc4ceb9fe1a85ec53ull; h ^= h >> 33; return h; }
uint64_t vkn_pso_key_hash(const vkn_pso_key *k) {
    uint64_t w[6]; memcpy(w, k, sizeof w);
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (int i = 0; i < 6; i++) h = mix64(h ^ w[i]) + 0x9e3779b97f4a7c15ull * (uint64_t)(i + 1);
    return h ? h : 1;
}

// ---------------------------------------------------------------- vertex layouts
static vkn_pso_vtx g_vtx[VKN_PSO_VTX_IDS + 1]; static uint32_t g_nvtx; static uint16_t g_vtx_h[8192];   // hash -> id (0 = empty)
static pthread_mutex_t g_vtx_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_vtx_full;
uint32_t vkn_pso_vtx_id(const vkn_pso_vtx *in) {
    vkn_pso_vtx v; memset(&v, 0, sizeof v);
    v.nattr = in->nattr > VKN_PSO_LOCS ? VKN_PSO_LOCS : in->nattr; v.nstream = in->nstream > VKN_PSO_STREAMS ? VKN_PSO_STREAMS : in->nstream;
    for (uint32_t i = 0; i < v.nattr; i++) { v.a[i].fmt = in->a[i].fmt; if (v.a[i].fmt) { v.a[i].stream = in->a[i].stream; v.a[i].offset = in->a[i].offset; } }
    for (uint32_t i = 0; i < v.nstream; i++) v.s[i] = in->s[i];
    const uint32_t h = (uint32_t)vkn_fnv(&v, sizeof v);
    // [5.15е 1.12] a known layout without the lock (the key of every changed draw state asks; three recording threads took one mutex):
    // an id is published after its layout (release), the probe reads it with acquire; an empty slot / a full probe -> the locked path
    for (uint32_t i = h & 8191, n = 0; n < 8192; n++, i = (i + 1) & 8191) {
        const uint16_t e = __atomic_load_n(&g_vtx_h[i], __ATOMIC_ACQUIRE);
        if (!e) break;
        if (!memcmp(&g_vtx[e], &v, sizeof v)) return e;
    }
    pthread_mutex_lock(&g_vtx_mu);
    uint32_t id = 0;
    for (uint32_t i = h & 8191, n = 0; n < 8192; n++, i = (i + 1) & 8191) {
        const uint16_t e = __atomic_load_n(&g_vtx_h[i], __ATOMIC_RELAXED);
        if (!e) {
            if (g_nvtx >= VKN_PSO_VTX_IDS) { atomic_fetch_add(&c_vtx_full, 1); break; }
            id = g_nvtx + 1; g_vtx[id] = v; __atomic_store_n(&g_vtx_h[i], (uint16_t)id, __ATOMIC_RELEASE); __atomic_store_n(&g_nvtx, id, __ATOMIC_RELEASE); break;
        }
        if (!memcmp(&g_vtx[e], &v, sizeof v)) { id = e; break; }
    }
    pthread_mutex_unlock(&g_vtx_mu);
    return id;
}
const vkn_pso_vtx *vkn_pso_vtx_get(uint32_t id) {
    // (an id reaches another thread only through the key table's release / acquire or this mutex: g_vtx[id] is complete by then)
    return id && id <= VKN_PSO_VTX_IDS && id <= __atomic_load_n(&g_nvtx, __ATOMIC_ACQUIRE) ? &g_vtx[id] : NULL;
}

// ---------------------------------------------------------------- the create info
const VkDynamicState vkn_pso_dynamic[7] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
                                           VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_LINE_WIDTH,
                                           VK_DYNAMIC_STATE_DEPTH_BIAS};
int vkn_pso_fill_ci(const vkn_pso_key *k, const vkn_pso_src *src, int non_solid, vkn_pso_ci *o) {
    memset(o, 0, sizeof *o);
    if (!k || !src || k->nrt > 8) return -1;
    int bad = 0;
    vkn_pso_nvn n; vkn_pso_decode(k->word, &n);
    static const VkShaderStageFlagBits stage[5] = {VK_SHADER_STAGE_VERTEX_BIT, VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT,
                                                   VK_SHADER_STAGE_GEOMETRY_BIT, VK_SHADER_STAGE_FRAGMENT_BIT};
    uint32_t ns = 0;
    for (int i = 0; i < 5; i++) {
        if (!src->mod[i]) continue;
        VkPipelineShaderStageCreateInfo *s = &o->st[ns++];
        s->sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; s->stage = stage[i]; s->module = src->mod[i]; s->pName = "main";
        if (i == 0 && src->spec_n) {   // [ETERNAL 5.15д] the vertex stage's specialization (the pulled formats)
            if (src->spec_n > VKN_PSO_SPEC_MAX) return -1;
            for (uint32_t j = 0; j < src->spec_n; j++) o->me[j] = (VkSpecializationMapEntry){src->spec_id + j, 4u * j, 4};
            o->si.mapEntryCount = src->spec_n; o->si.pMapEntries = o->me; o->si.dataSize = 4u * src->spec_n; o->si.pData = src->spec;
            s->pSpecializationInfo = &o->si;
        }
    }
    if (!ns || !src->mod[0]) return -1;
    const int tess = src->mod[1] && src->mod[2];
    // vertex input
    const vkn_pso_vtx *v = vkn_pso_vtx_get(k->vtx);
    uint32_t used = 0, have = 0, na = 0, nb = 0, recm = 0;
    if (src->rec_n) {   // [ETERNAL 3.6б] the record attributes' locations (the layout's attributes there are not read by the merged module)
        if (src->rec_n > VKN_PSO_REC_MAX || !src->rec_stride) return -1;
        for (uint32_t r = 0; r < src->rec_n; r++) { if (src->rec_loc[r] >= VKN_PSO_LOCS || (recm >> src->rec_loc[r] & 1)) return -1; recm |= 1u << src->rec_loc[r]; }
    }
    for (uint32_t i = 0; v && !src->pull && i < v->nattr; i++) {   // [ETERNAL 5.15д] (a pulling vertex module: none of the layout's)
        if (!v->a[i].fmt || (recm >> i & 1)) continue;
        const VkFormat f = vkn_pso_vk_vertex_format(v->a[i].fmt);
        if (f == VK_FORMAT_UNDEFINED || v->a[i].stream >= VKN_PSO_STREAMS || v->a[i].stream >= v->nstream) { o->fixups |= VKN_PSO_FIX_VTX_FORMAT; continue; }
        o->va[na++] = (VkVertexInputAttributeDescription){i, v->a[i].stream, f, v->a[i].offset};
        used |= 1u << v->a[i].stream; have |= 1u << i;
    }
    for (uint32_t s = 0; s < VKN_PSO_STREAMS; s++) {
        if (!(used >> s & 1)) continue;
        if (v->s[s].divisor > 1) o->fixups |= VKN_PSO_FIX_VTX_FORMAT;   // (Vulkan 1.1 core: divisor 0 / 1 only)
        o->vb[nb++] = (VkVertexInputBindingDescription){s, v->s[s].stride, v->s[s].divisor ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
    }
    if (src->rec_n) {   // [ETERNAL 3.6б]
        if (used >> VKN_PSO_REC_BINDING & 1) return -1;   // (a stream of the layout on the record binding: no merged pipeline)
        for (uint32_t r = 0; r < src->rec_n; r++) { o->va[na++] = (VkVertexInputAttributeDescription){src->rec_loc[r], VKN_PSO_REC_BINDING, VK_FORMAT_R32G32B32A32_UINT, 16u * r}; have |= 1u << src->rec_loc[r]; }
        o->vb[nb++] = (VkVertexInputBindingDescription){VKN_PSO_REC_BINDING, src->rec_stride, VK_VERTEX_INPUT_RATE_INSTANCE};
    }
    const uint32_t need = src->pull ? 0u : src->vs_inputs & ~have;
    if (need) {
        if (used >> VKN_PSO_NULL_BINDING & 1) o->fixups |= VKN_PSO_FIX_VTX_FORMAT;   // a stream sits on the constant binding: not added
        else {
            for (uint32_t l = 0; l < VKN_PSO_LOCS; l++) if (need >> l & 1) o->va[na++] = (VkVertexInputAttributeDescription){l, VKN_PSO_NULL_BINDING, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
            o->vb[nb++] = (VkVertexInputBindingDescription){VKN_PSO_NULL_BINDING, 0, VK_VERTEX_INPUT_RATE_VERTEX};
        }
    }
    o->vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    o->vi.vertexBindingDescriptionCount = nb; o->vi.pVertexBindingDescriptions = o->vb; o->vi.vertexAttributeDescriptionCount = na; o->vi.pVertexAttributeDescriptions = o->va;
    o->ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    o->ia.topology = tess ? VK_PRIMITIVE_TOPOLOGY_PATCH_LIST : vkn_pso_vk_topology(k->prim, &bad);
    o->ia.primitiveRestartEnable = k->restart ? VK_TRUE : VK_FALSE;
    o->ts.sType = VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO; o->ts.patchControlPoints = src->patch_points ? src->patch_points : 3;
    o->vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO; o->vp.viewportCount = 1; o->vp.scissorCount = 1;
    // raster
    o->rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    o->rs.polygonMode = n.poly_mode == 1 ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
    if (o->rs.polygonMode == VK_POLYGON_MODE_LINE && !non_solid) { o->rs.polygonMode = VK_POLYGON_MODE_FILL; o->fixups |= VKN_PSO_FIX_LINE_AS_FILL; }
    o->rs.cullMode = k->ceil & VKN_PSO_CEIL_CULL ? VK_CULL_MODE_FRONT_AND_BACK : vkn_pso_vk_cull(n.cull); o->rs.frontFace = vkn_pso_vk_front(n.front, src->lower_left);   // [5.1] ceil: DM_VK_NATIVE_CEIL
    o->rs.depthBiasEnable = n.poly_offset ? VK_TRUE : VK_FALSE; o->rs.lineWidth = 1.0f;
    o->ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO; o->ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    // depth / stencil
    o->ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    o->ds.depthTestEnable = n.depth_test; o->ds.depthWriteEnable = n.depth_test && n.depth_write; o->ds.depthCompareOp = vkn_pso_vk_compare(n.depth_func, &bad);
    o->ds.stencilTestEnable = n.stencil_test;
    VkStencilOpState so = {vkn_pso_vk_stencil_op(n.sfail, &bad), vkn_pso_vk_stencil_op(n.szpass, &bad), vkn_pso_vk_stencil_op(n.szfail, &bad),
                           vkn_pso_vk_compare(n.stencil_func, &bad), 0xff, 0xff, 0};   // masks / reference: dynamic
    o->ds.front = so; o->ds.back = so; o->ds.maxDepthBounds = 1.0f;
    // blend: one for every target (Switch: BlendFunc(src, dst, src, dst), BlendEquation(eq, eq), the same channel mask on every target)
    const VkColorComponentFlags mask = (n.write[0] ? VK_COLOR_COMPONENT_R_BIT : 0) | (n.write[1] ? VK_COLOR_COMPONENT_G_BIT : 0) |
                                       (n.write[2] ? VK_COLOR_COMPONENT_B_BIT : 0) | (n.write[3] ? VK_COLOR_COMPONENT_A_BIT : 0);
    for (uint32_t i = 0; i < k->nrt; i++) {
        VkPipelineColorBlendAttachmentState *a = &o->att[i];
        a->blendEnable = n.blend_en; a->colorWriteMask = mask;
        a->srcColorBlendFactor = a->srcAlphaBlendFactor = vkn_pso_vk_factor(n.blend_src, &bad);
        a->dstColorBlendFactor = a->dstAlphaBlendFactor = vkn_pso_vk_factor(n.blend_dst, &bad);
        a->colorBlendOp = a->alphaBlendOp = vkn_pso_vk_blend_op(n.blend_eq, &bad);
    }
    o->cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO; o->cb.attachmentCount = k->nrt; o->cb.pAttachments = o->att;
    memcpy(o->dyn, vkn_pso_dynamic, sizeof vkn_pso_dynamic);
    o->dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO; o->dy.dynamicStateCount = 7; o->dy.pDynamicStates = o->dyn;
    if (bad) o->fixups |= VKN_PSO_FIX_BAD_ENUM;
    VkGraphicsPipelineCreateInfo *g = &o->gp;
    g->sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO; g->stageCount = ns; g->pStages = o->st;
    g->pVertexInputState = &o->vi; g->pInputAssemblyState = &o->ia; g->pTessellationState = tess ? &o->ts : NULL; g->pViewportState = &o->vp;
    g->pRasterizationState = &o->rs; g->pMultisampleState = &o->ms; g->pDepthStencilState = &o->ds; g->pColorBlendState = &o->cb; g->pDynamicState = &o->dy;
    g->layout = src->layout; g->renderPass = src->pass; g->subpass = src->subpass; g->basePipelineIndex = -1;
    return 0;
}

// ---------------------------------------------------------------- the shared table
enum { CAP_BITS = 14, CAP = 1 << CAP_BITS, MAX_FILL = CAP * 3 / 4 };
// [5.5f.6 / review 27] E_RETRY: the last build failed for a temporary reason (out of host / device memory, no device yet, a module of the
// program could not be made again from the pack now): built again by the first lookup after `retry` (0.1 s, doubling up to 6.4 s while
// it keeps failing), one builder (the same CAS as E_NEW); E_FAILED stays for good (the driver refused the stages, a bad key, lost device).
enum { E_NEW = 0, E_BUILDING = 1, E_READY = 2, E_FAILED = 3, E_RETRY = 4 };
typedef struct { _Atomic uint64_t tag; vkn_pso_key key; _Atomic uint64_t pipe; _Atomic int state; _Atomic uint64_t retry; uint8_t tries; } ent;
static ent *_Atomic g_tab; static uint32_t g_fill;
static pthread_mutex_t g_tab_mu = PTHREAD_MUTEX_INITIALIZER, g_wait_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wait_cv = PTHREAD_COND_INITIALIZER;
static VkPipelineCache g_cache; static pthread_mutex_t g_cache_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t c_inflight, c_inflight_peak;   // [3.3 26.11]
uint32_t vkn_pso_inflight(uint32_t *peak) { if (peak) *peak = (uint32_t)atomic_load(&c_inflight_peak); return (uint32_t)atomic_load(&c_inflight); }
#include "vkn_pcnt.h"
// [mrg3 27.11] the lookups / hits of every draw (two a draw, three with a merged run's pipeline): per-thread shards (vkn_pcnt.h); g_gen: vkn_pso_reset
enum { P_LOOKUPS, P_HITS, P_N }; VKN_PCNT(c_lk, P_N); static _Atomic uint32_t g_gen;
// [5.15ж 1.12] vkn_pso_get_at: the caller's slot (one writer: a recording context) - plain load + store, no TLS, no atomic add
static struct { uint64_t v[P_N]; } __attribute__((aligned(64))) g_slot[VKN_PSO_SLOTS];
static inline void slot_add(int slot, int k) {
    if (slot >= 0 && slot < VKN_PSO_SLOTS) __atomic_store_n(&g_slot[slot].v[k], __atomic_load_n(&g_slot[slot].v[k], __ATOMIC_RELAXED) + 1, __ATOMIC_RELAXED);
    else VKN_PCNT_ADD(c_lk, k, 1);
}
static uint64_t slot_sum(int k) { uint64_t n = VKN_PCNT_GET(c_lk, k); for (int i = 0; i < VKN_PSO_SLOTS; i++) n += __atomic_load_n(&g_slot[i].v[k], __ATOMIC_RELAXED); return n; }
static _Atomic uint64_t c_builds, c_waits, c_build_ns, c_build_max, c_full, c_fix, c_pipes, c_failed, c_retries;

static ent *tab(void) {
    ent *t = atomic_load_explicit(&g_tab, memory_order_acquire);
    if (t) return t;
    pthread_mutex_lock(&g_tab_mu);
    t = atomic_load_explicit(&g_tab, memory_order_relaxed);
    if (!t) { t = calloc(CAP, sizeof *t); atomic_store_explicit(&g_tab, t, memory_order_release); }
    pthread_mutex_unlock(&g_tab_mu);
    return t;
}
static ent *find(ent *t, const vkn_pso_key *k, uint64_t h) {   // lock-free
    for (uint32_t i = (uint32_t)h & (CAP - 1), n = 0; n < CAP; n++, i = (i + 1) & (CAP - 1)) {
        const uint64_t g = atomic_load_explicit(&t[i].tag, memory_order_acquire);
        if (!g) return NULL;
        if (g == h && !memcmp(&t[i].key, k, sizeof *k)) return &t[i];
    }
    return NULL;
}
static ent *insert(ent *t, const vkn_pso_key *k, uint64_t h, int *fresh) {
    pthread_mutex_lock(&g_tab_mu);
    ent *e = find(t, k, h);
    if (fresh) *fresh = 0;
    if (!e && g_fill < MAX_FILL) {
        if (fresh) *fresh = 1;
        for (uint32_t i = (uint32_t)h & (CAP - 1);; i = (i + 1) & (CAP - 1))
            if (!atomic_load_explicit(&t[i].tag, memory_order_relaxed)) { e = &t[i]; break; }
        e->key = *k; atomic_store_explicit(&e->state, E_NEW, memory_order_relaxed); atomic_store_explicit(&e->pipe, 0, memory_order_relaxed);
        atomic_store_explicit(&e->retry, 0, memory_order_relaxed); e->tries = 0;
        atomic_store_explicit(&e->tag, h, memory_order_release);
        g_fill++;
    } else if (!e) atomic_fetch_add(&c_full, 1);
    pthread_mutex_unlock(&g_tab_mu);
    return e;
}
static vkn_pso_cache_load_fn g_cache_loader; static _Atomic(vkn_pso_build_fn) g_build_hook;   // [3.3 26.11] the warm-up (vkn_pso.h)
void vkn_pso_set_cache_loader(vkn_pso_cache_load_fn fn) { pthread_mutex_lock(&g_cache_mu); g_cache_loader = fn; pthread_mutex_unlock(&g_cache_mu); }
void vkn_pso_set_build_hook(vkn_pso_build_fn fn) { atomic_store(&g_build_hook, fn); }
static VkPipelineCache cache(VkDevice dev) {
    pthread_mutex_lock(&g_cache_mu);
    if (!g_cache) {
        VkPipelineCacheCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        void *data = NULL; const size_t n = g_cache_loader ? g_cache_loader(&data) : 0;   // [3.3 26.11] the file's bytes (checked by the loader)
        if (n && data) { ci.initialDataSize = n; ci.pInitialData = data; }
        if (vkCreatePipelineCache(dev, &ci, NULL, &g_cache) != VK_SUCCESS) g_cache = VK_NULL_HANDLE;
        if (!g_cache && ci.initialDataSize) {   // the driver refused the bytes: an empty cache (the loader is told)
            ci.initialDataSize = 0; ci.pInitialData = NULL;
            if (vkCreatePipelineCache(dev, &ci, NULL, &g_cache) != VK_SUCCESS) g_cache = VK_NULL_HANDLE;
            if (g_cache_loader) g_cache_loader(NULL);
        }
        free(data);
    }
    const VkPipelineCache c = g_cache;
    pthread_mutex_unlock(&g_cache_mu);
    return c;
}
static VkPipeline build_real(const vkn_pso_key *k, const vkn_pso_src *src, uint64_t *ns, int *tmp);
// [1.3 27.11] the modules a token stands for (vkn_smod.h: a program's dropped module is made again from the pack), pinned while it builds.
// [5.5f.6] *tmp = 1: the failure is temporary (built again later), 0: for good
static VkPipeline build(const vkn_pso_key *k, const vkn_pso_src *src, uint64_t *ns, int *tmp) {
    *tmp = 0;
    if (!vkn_smod_acquire || !src) return build_real(k, src, ns, tmp);
    vkn_pso_src r = *src;
    if (vkn_smod_acquire(src->mod, r.mod, 5)) { if (ns) *ns = 0; *tmp = 1; return VK_NULL_HANDLE; }   // (the pack's read / the regen: temporary)
    const VkPipeline p = build_real(k, &r, ns, tmp);
    vkn_smod_release(src->mod, 5);
    return p;
}
static VkPipeline build_real(const vkn_pso_key *k, const vkn_pso_src *src, uint64_t *ns, int *tmp) {
    const vkn_dev *d = vkn_device();
    if (!d) { *tmp = 1; return VK_NULL_HANDLE; }
    vkn_pso_ci ci;
    if (vkn_pso_fill_ci(k, src, d->feat.fillModeNonSolid, &ci)) return VK_NULL_HANDLE;
    if (ci.fixups) atomic_fetch_add(&c_fix, 1);
    if (vkn_drv_pso_noout) (void)vkn_drv_pso_noout(src->mod[4], k->nrt, ci.att);   // [4.3 27.11] a fragment stage without colour output: masks 0 (Mali)
    const VkPipelineCache pc = cache(d->dev);
    const uint64_t t0 = vkn_now_ns();
    VkPipeline p = VK_NULL_HANDLE;
    const uint64_t fl = atomic_fetch_add(&c_inflight, 1) + 1;   // [3.3 26.11] builds at the same time (the peak: Turnip lost a device with 4)
    for (uint64_t m = atomic_load(&c_inflight_peak); fl > m && !atomic_compare_exchange_weak(&c_inflight_peak, &m, fl);) {}
    const int lk = vkn_drvw_lock();   // [4.3 27.11] DM_GFX_PIPE_SERIAL (PowerVR)
    const VkResult vr = vkCreateGraphicsPipelines(d->dev, pc, 1, &ci.gp, NULL, &p);
    if (vr != VK_SUCCESS) { p = VK_NULL_HANDLE; *tmp = vr == VK_ERROR_OUT_OF_HOST_MEMORY || vr == VK_ERROR_OUT_OF_DEVICE_MEMORY || vr == VK_TIMEOUT; }
    vkn_drvw_unlock(lk);
    atomic_fetch_sub(&c_inflight, 1);
    const uint64_t dt = vkn_now_ns() - t0;
    if (ns) *ns = dt;
    atomic_fetch_add(&c_build_ns, dt);
    for (uint64_t m = atomic_load(&c_build_max); dt > m && !atomic_compare_exchange_weak(&c_build_max, &m, dt);) {}
    return p;
}
VkPipeline vkn_pso_get(const vkn_pso_key *k, const vkn_pso_src *src, int *built, uint64_t *ns) { return vkn_pso_get_at(-1, k, src, built, ns); }
VkPipeline vkn_pso_get_at(int slot, const vkn_pso_key *k, const vkn_pso_src *src, int *built, uint64_t *ns) {
    if (built) *built = 0;
    if (ns) *ns = 0;
    ent *t = tab();
    if (!t) return VK_NULL_HANDLE;
    slot_add(slot, P_LOOKUPS);   // [5.15ж]
    const uint64_t h = vkn_pso_key_hash(k);
    ent *e = find(t, k, h);
    if (e && atomic_load_explicit(&e->state, memory_order_acquire) == E_READY) {
        slot_add(slot, P_HITS);
        return (VkPipeline)(uintptr_t)atomic_load_explicit(&e->pipe, memory_order_relaxed);
    }
    if (!src) return VK_NULL_HANDLE;
    if (!e && !(e = insert(t, k, h, NULL))) return VK_NULL_HANDLE;
    int st = atomic_load_explicit(&e->state, memory_order_acquire);
    if (st == E_RETRY && vkn_now_ns() < atomic_load_explicit(&e->retry, memory_order_relaxed)) return VK_NULL_HANDLE;   // [5.5f.6] not yet
    if (st != E_RETRY) st = E_NEW;
    if (atomic_compare_exchange_strong_explicit(&e->state, &st, E_BUILDING, memory_order_acq_rel, memory_order_acquire)) {
        uint64_t bns = 0; int tmp = 0; const VkPipeline p = build(k, src, &bns, &tmp);   // [3.3 26.11] (the build hook gets the time too)
        if (ns) *ns = bns;
        atomic_store_explicit(&e->pipe, (uint64_t)(uintptr_t)p, memory_order_relaxed);
        if (!p && tmp) { atomic_store_explicit(&e->retry, vkn_now_ns() + (100000000ull << (e->tries < 6 ? e->tries++ : 6)), memory_order_relaxed); }   // [5.5f.6] (the builder alone writes tries)
        pthread_mutex_lock(&g_wait_mu);
        atomic_store_explicit(&e->state, p ? E_READY : tmp ? E_RETRY : E_FAILED, memory_order_release);
        pthread_cond_broadcast(&g_wait_cv);
        pthread_mutex_unlock(&g_wait_mu);
        atomic_fetch_add(&c_builds, 1);
        atomic_fetch_add(p ? &c_pipes : tmp ? &c_retries : &c_failed, 1);
        if (built) *built = 1;
        const vkn_pso_build_fn hook = atomic_load(&g_build_hook);   // [3.3 26.11] after the publish (the waiters run on)
        if (hook) hook(k, src, p, bns);
        return p;
    }
    if (st == E_BUILDING) {   // another thread builds this key: wait for it (never built twice)
        atomic_fetch_add(&c_waits, 1);
        pthread_mutex_lock(&g_wait_mu);
        while ((st = atomic_load_explicit(&e->state, memory_order_acquire)) == E_BUILDING) pthread_cond_wait(&g_wait_cv, &g_wait_mu);
        pthread_mutex_unlock(&g_wait_mu);
    }
    return st == E_READY ? (VkPipeline)(uintptr_t)atomic_load_explicit(&e->pipe, memory_order_relaxed) : VK_NULL_HANDLE;
}

VkPipelineCache vkn_pso_cache(void) { const vkn_dev *d = vkn_device(); return d ? cache(d->dev) : VK_NULL_HANDLE; }   // [3.3 26.11]
// [Р6 2.12] a build outside the table (the warm-up's program pre-build: the driver cache keeps what it compiled); destroyed at once
int vkn_pso_build_once(const vkn_pso_key *k, const vkn_pso_src *src, uint64_t *ns) {
    if (ns) *ns = 0;
    const vkn_dev *d = vkn_device();
    if (!d || !k || !src) return -1;
    int tmp = 0; const VkPipeline p = build(k, src, ns, &tmp);
    if (!p) return -1;
    vkDestroyPipeline(d->dev, p, NULL);
    return 0;
}
int vkn_pso_ready(const vkn_pso_key *k) {   // [3.3 26.11]
    ent *t = tab(); if (!t) return 0;
    const ent *e = find(t, k, vkn_pso_key_hash(k));
    return e && atomic_load_explicit(&e->state, memory_order_acquire) == E_READY;
}
int vkn_pso_touch(const vkn_pso_key *k) {
    ent *t = tab();
    if (!t) return -1;
    const uint64_t h = vkn_pso_key_hash(k);
    if (find(t, k, h)) return 0;
    int fresh = 0;
    return insert(t, k, h, &fresh) ? fresh : -1;
}
void vkn_pso_stats_get(vkn_pso_stats *s) {
    memset(s, 0, sizeof *s);
    pthread_mutex_lock(&g_tab_mu); s->entries = g_fill; pthread_mutex_unlock(&g_tab_mu);
    s->pipelines = (uint32_t)atomic_load(&c_pipes); s->failed = (uint32_t)atomic_load(&c_failed); s->retries = (uint32_t)atomic_load(&c_retries);
    pthread_mutex_lock(&g_vtx_mu); s->vtx_ids = g_nvtx; pthread_mutex_unlock(&g_vtx_mu);
    s->lookups = slot_sum(P_LOOKUPS); s->hits = slot_sum(P_HITS); s->builds = atomic_load(&c_builds); s->waits = atomic_load(&c_waits);
    s->build_ns = atomic_load(&c_build_ns); s->build_max_ns = atomic_load(&c_build_max); s->table_full = atomic_load(&c_full);
    s->vtx_full = atomic_load(&c_vtx_full); s->fixups = atomic_load(&c_fix);
}
uint32_t vkn_pso_gen(void) { return atomic_load_explicit(&g_gen, memory_order_relaxed); }   // [mrg3 27.11]
void vkn_pso_reset(void) {
    pthread_mutex_lock(&g_tab_mu);
    ent *t = atomic_exchange(&g_tab, NULL); free(t); g_fill = 0;
    pthread_mutex_unlock(&g_tab_mu);
    pthread_mutex_lock(&g_vtx_mu); memset(g_vtx_h, 0, sizeof g_vtx_h); __atomic_store_n(&g_nvtx, 0, __ATOMIC_RELEASE); pthread_mutex_unlock(&g_vtx_mu);
    pthread_mutex_lock(&g_cache_mu); g_cache = VK_NULL_HANDLE; pthread_mutex_unlock(&g_cache_mu);
    VKN_PCNT_CLEAR(c_lk, P_N); for (int i = 0; i < VKN_PSO_SLOTS; i++) for (int k = 0; k < P_N; k++) __atomic_store_n(&g_slot[i].v[k], 0, __ATOMIC_RELAXED);
    atomic_fetch_add(&g_gen, 1); atomic_store(&c_builds, 0); atomic_store(&c_waits, 0); atomic_store(&c_build_ns, 0);
    atomic_store(&c_build_max, 0); atomic_store(&c_full, 0); atomic_store(&c_fix, 0); atomic_store(&c_pipes, 0); atomic_store(&c_failed, 0); atomic_store(&c_retries, 0); atomic_store(&c_vtx_full, 0);
}
#endif
