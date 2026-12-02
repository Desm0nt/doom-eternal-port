// [ETERNAL route B 5.20 V1 2.12] Inside the resolve module's maker (hle_etr_vkn_vbr_spv.c, hle_etr_vkn_vbr_ad.c): a SPIR-V module as lists of
// instructions by section over one word arena. Not for other files.
#ifndef DM_HLE_ETR_VKN_VBR_INT_H
#define DM_HLE_ETR_VKN_VBR_INT_H
#include <stddef.h>
#include <stdint.h>
#include "hle_etr_vkn_vbr_spv.h"

enum { VS_CAP, VS_EXT, VS_IMP, VS_MODEL, VS_ENTRY, VS_MODE, VS_DEBUG, VS_ANNO, VS_GLOB, VS_FUNC, VS_N };
typedef struct { uint32_t off, n; } vins;              // an instruction: its words at a + off (word 0 the header)
typedef struct { vins *v; size_t n, cap; } vlist;
typedef struct { uint32_t *a; size_t an, acap; vlist s[VS_N]; uint32_t bound, version; int bad; } vmod;
typedef struct { uint32_t op, comp, n, width, sgn, sc, dim; } vtype;   // a type's shape (0 = not a type)

int vm_parse(vmod *m, const uint32_t *w, size_t n);   // 0 = ok (OpLine / OpNoLine dropped)
int vm_emit(const vmod *m, uint32_t **out, size_t *nout);
void vm_free(vmod *m);
int vm_push_words(vmod *m, const uint32_t *w, uint32_t n, vins *o);
int vl_insert(vlist *l, size_t at, vins i);
int vm_add(vmod *m, int sec, const uint32_t *w, uint32_t n);
int vbr_ids(const uint32_t *w, uint32_t n, uint16_t *pos, int cap, int *rt, int *rs);   // id operand positions; -1 = unknown opcode
int vm_defs(const vmod *m, int32_t *sec, int32_t *idx);
vtype vm_type(const vmod *m, uint32_t t);
uint32_t vt_void(vmod *m); uint32_t vt_bool(vmod *m); uint32_t vt_int(vmod *m, int sgn); uint32_t vt_float(vmod *m);
uint32_t vt_vec(vmod *m, uint32_t c, uint32_t n); uint32_t vt_ptr(vmod *m, uint32_t sc, uint32_t t); uint32_t vt_fn0(vmod *m);
uint32_t vc_u32(vmod *m, uint32_t t, uint32_t v); uint32_t vc_null(vmod *m, uint32_t t); uint32_t vc_f32(vmod *m, uint32_t t, float f);

typedef struct {   // the vertex stage after its interface went Private
    uint32_t main, rec[ETR_VBR_RECV], vid, pos_var; int vid_sgn, pos_member;
    uint32_t out[32], out_t[32];   // the varying output of a location and its type (0 = none)
} vbr_vs;
typedef struct {   // the fragment stage after its inputs went Private (+ the shadows of the differentiation)
    uint32_t main, rec[ETR_VBR_RECV], fc, fc_dx, fc_dy;
    int nin; uint32_t in[ETR_VBR_SLOTS], in_loc[ETR_VBR_SLOTS], in_t[ETR_VBR_SLOTS], in_n[ETR_VBR_SLOTS], vs_n[ETR_VBR_SLOTS], in_dx[ETR_VBR_SLOTS], in_dy[ETR_VBR_SLOTS];
    uint8_t in_flat[ETR_VBR_SLOTS];
    int nout; uint32_t outv[16];
} vbr_fs;
int vbr_vs_prep(vmod *m, const etr_vbr_plan *p, vbr_vs *o);
int vbr_fs_prep(vmod *m, const etr_vbr_plan *p, vbr_fs *o);
// The forward differentiation of the fragment stage (hle_etr_vkn_vbr_ad.c): 0 = done, else ETR_VBR_W_* (r->why_op the opcode)
int vbr_ad(vmod *m, vbr_fs *fi, etr_vbr_res *r);
#endif
