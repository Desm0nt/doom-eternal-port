/* [ETERNAL route B] Package 2.2, DM_VK_NATIVE_PIPECHECK=2 at DM_VK_NATIVE=2 (dm/host/hle_etr_vkn_state.c): route B's pipeline
 * description of a draw is compared with what the old path (this translator) used for the same draw.
 *   recording  route B's draw note puts a tag record into the NVN command stream right before the draw: OP_X_FENCE_SYNC with a NULL
 *              sync and the tag after it (hle_nvn.c nvn_hle_pipecheck_tag; the submit's fence pass and the replay skip a NULL sync);
 *   replay     execute_op OP_X_FENCE_SYNC sets xbg_pipecheck_tag; draw() hands the state it built its pipeline from, the pipeline and
 *              the tag to xbg_pipecheck_fn (route B's comparer) and clears the tag.
 * Nothing of this runs unless route B set xbg_pipecheck_fn (DM_VK_NATIVE=0: never). Plain C; NVN state objects as raw words (the
 * layouts of gfx/nvn/nvn_obj.h: blend_st, ds_st, poly_st). */
#ifndef XBG_PIPECHECK_H
#define XBG_PIPECHECK_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct xbg_pipecheck_old {
    uint64_t tag;                       /* route B's record (0 = the draw had no tag) */
    uint64_t pipe, pipe_var, pass, layout;   /* VkPipeline (the one bound: the counting variant when pipe_var != 0), VkRenderPass, VkPipelineLayout */
    int32_t prim, rt_n;
    uint32_t rt_fmt[8], depth_fmt;      /* NVN formats (tex_t d.format), 0 = none */
    uint64_t key[5];                    /* shader keys of VS, TCS, TES, GS, FS (0 = none) */
    uint32_t blend_en, mask;            /* color_st.blend_en (bit per target), chmask_st.mask (4 bits per target) */
    uint64_t blend[8];                  /* blend_st per target (raw) */
    uint64_t ds; uint32_t poly; uint32_t a2c;   /* ds_st, poly_st (raw), ms_st.a2c */
    uint32_t stencil_ref, stencil_cmp, stencil_wr;   /* front face */
    float bias[3];                      /* factor, units, clamp */
    uint32_t attrib[16]; uint32_t stride[16], divisor[16];
} xbg_pipecheck_old;
extern void (*xbg_pipecheck_fn)(const xbg_pipecheck_old *o);
extern uint64_t xbg_pipecheck_tag;
#ifdef __cplusplus
}
#endif
#endif
