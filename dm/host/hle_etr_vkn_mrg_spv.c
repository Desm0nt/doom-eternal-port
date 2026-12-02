// [ETERNAL route B] Package 3.6б: the SPIR-V rewrite of a merged run's stages - the rules in hle_etr_vkn_mrg_spv.h. Pure C, no Vulkan.
#include "hle_etr_vkn_mrg_spv.h"
#include <stdlib.h>
#include <string.h>

static const char *const k_why[ETR_MRG_W_N] = {"-", "malformed", "SPIR-V 1.4+", "entry point", "types", "other use of a block / chain",
                                              "access chain shape", "chain used other than by a float load", "row not a 32-bit integer", "plan",
                                              "no gl_Position output (condition)", "a texture used other than by a load in its block",
                                              "a vertex input the pulling cannot take"};   // [5.15д]
const char *etr_vkn_mrg_why(int why) { return why >= 0 && why < ETR_MRG_W_N ? k_why[why] : "?"; }

// 1 = `id` appears in an id operand of the instruction at p (literals of the opcodes listed are skipped; anything else: every word is an
// id - a false hit only refuses the stage). The same table as package 3.7's (hle_etr_vkn_pc16.c).
static int mentions(const uint32_t *p, uint32_t id) {
    const uint32_t wc = p[0] >> 16, op = p[0] & 0xffff;
    const uint32_t *a = p + 1; const uint32_t na = wc - 1;
    uint32_t hi = na;
    switch (op) {
        case 2: case 3: case 4: case 7: case 8: case 10: case 11: case 14: case 17: case 330: case 317: case 0: return 0;
        case 5: case 6: case 16: case 71: case 72: case 247: hi = na ? 1 : 0; break;
        case 43: case 50: case 21: case 22: return 0;
        case 23: case 24: case 25: hi = na > 2 ? 2 : na; break;
        case 32: if (na >= 3) return a[0] == id || a[2] == id; return 0;
        case 59: if (na >= 3) return a[0] == id || a[1] == id || (na > 3 && a[3] == id); return 0;
        case 54: if (na >= 4) return a[0] == id || a[1] == id || a[3] == id; return 0;
        case 61: hi = na > 3 ? 3 : na; break;
        case 62: case 63: hi = na > 2 ? 2 : na; break;
        case 79: hi = na > 4 ? 4 : na; break;
        case 81: hi = na > 3 ? 3 : na; break;
        case 82: hi = na > 4 ? 4 : na; break;
        case 246: hi = na > 3 ? 3 : na; break;
        case 250: hi = na > 3 ? 3 : na; break;
        case 12: for (uint32_t k = 0; k < na; k++) if (k != 3 && a[k] == id) return 1; return 0;
        case 251: for (uint32_t k = 0; k < na; k++) if ((k < 2 || (k & 1)) && a[k] == id) return 1; return 0;
        case 15: {
            if (na >= 2 && a[1] == id) return 1;
            uint32_t k = 2; while (k < na) { const uint32_t x = a[k++]; if (!(x & 0xff000000u) || !(x & 0xff0000u) || !(x & 0xff00u) || !(x & 0xffu)) break; }
            for (; k < na; k++) if (a[k] == id) return 1;
            return 0;
        }
        default: break;
    }
    for (uint32_t k = 0; k < hi; k++) if (a[k] == id) return 1;
    return 0;
}
static int is_type_op(uint32_t op) { return op >= 19 && op <= 39; }
static int is_anno(uint32_t op) { return (op >= 71 && op <= 75) || op == 332 || op == 5632 || op == 5633; }
static int is_prologue(uint32_t op) {   // before the types: capabilities .. annotations (debug included)
    return op == 17 || op == 10 || op == 11 || op == 14 || op == 15 || op == 16 || op == 331 || (op >= 2 && op <= 7) || op == 330 || is_anno(op);
}
static int check_stream(const uint32_t *w, size_t n) {
    if (n < 5 || w[0] != 0x07230203u || w[3] < 2 || w[3] > (1u << 22) - 256) return -1;
    for (size_t i = 5; i < n;) { const uint32_t wc = w[i] >> 16; if (!wc || i + wc > n) return -1; i += wc; }
    return 0;
}

// ---------------------------------------------------------------- the scan
// locations a variable of pointee type t takes (scalars / vectors 1, matrices their columns, arrays length x element, structs the sum)
static uint32_t locsz(const uint32_t *w, size_t n, const size_t *at, uint32_t bound, uint32_t t, int depth) {
    if (!t || t >= bound || !at[t] || depth > 8) return 1;
    const uint32_t *p = w + at[t]; const uint32_t op = p[0] & 0xffff, wc = p[0] >> 16;
    if (op == 24 && wc >= 4) return p[3] ? p[3] : 1;
    if (op == 28 && wc >= 4) {   // array: its length constant
        uint32_t len = 1; const uint32_t c = p[3];
        if (c < bound && at[c] && (w[at[c]] & 0xffff) == 43 && (w[at[c]] >> 16) >= 4) len = w[at[c] + 3];
        return len * locsz(w, n, at, bound, p[2], depth + 1);
    }
    if (op == 30) { uint32_t s = 0; for (uint32_t k = 2; k < wc; k++) s += locsz(w, n, at, bound, p[k], depth + 1); return s ? s : 1; }
    return 1;
}
int etr_vkn_mrg_scan(const uint32_t *w, size_t n, etr_mrg_scan_t *s) {
    memset(s, 0, sizeof *s);
    if (!w || check_stream(w, n)) return -1;
    const uint32_t bound = w[3]; s->version = w[1];
    size_t *at = calloc(bound, sizeof *at); uint32_t *loc = malloc(bound * 4), *bi = malloc(bound * 4);
    if (!at || !loc || !bi) { free(at); free(loc); free(bi); return -1; }
    memset(loc, 0xff, bound * 4); memset(bi, 0xff, bound * 4);
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if ((is_type_op(op) || op == 43) && wc >= 2) { const uint32_t r = op == 43 ? (wc >= 3 ? w[i + 2] : 0) : w[i + 1]; if (r && r < bound) at[r] = i; }
        if (op == 71 && wc >= 4 && w[i + 1] < bound) { if (w[i + 2] == 30) loc[w[i + 1]] = w[i + 3]; if (w[i + 2] == 11) bi[w[i + 1]] = w[i + 3]; }
        if (op == 72 && wc >= 5 && w[i + 3] == 30) { if (w[i + 4] + 1 > s->out_end) s->out_end = w[i + 4] + 1; if (w[i + 4] + 1 > s->in_end) s->in_end = w[i + 4] + 1; }   // (a block member: both, conservatively)
    }
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op != 59 || wc < 4 || w[i + 2] >= bound) continue;
        const uint32_t v = w[i + 2], sc = w[i + 3];
        if (sc == 9) s->has_pc = 1;
        if (sc != 1 && sc != 3) continue;
        uint32_t pt = 0; const uint32_t ptr = w[i + 1];
        if (ptr < bound && at[ptr] && (w[at[ptr]] & 0xffff) == 32) pt = w[at[ptr] + 3];
        if (sc == 1 && bi[v] != 0xffffffffu) {
            const uint32_t b = bi[v];
            s->builtins |= b == 42 ? ETR_MRG_B_VERTEX : b == 43 ? ETR_MRG_B_INSTANCE : b == 4424 ? ETR_MRG_B_BASEV : b == 4425 ? ETR_MRG_B_BASEI : b == 4426 ? ETR_MRG_B_DRAW : 0u;
        }
        if (loc[v] == 0xffffffffu) continue;
        const uint32_t l = loc[v], e = l + locsz(w, n, at, bound, pt, 0);
        if (sc == 1) { for (uint32_t k = l; k < e && k < 32; k++) s->in_locs |= 1u << k; if (e > s->in_end) s->in_end = e; }
        else if (e > s->out_end) s->out_end = e;
    }
    free(at); free(loc); free(bi);
    s->ok = 1;
    return 0;
}

// ---------------------------------------------------------------- the rewrite
static int refuse(etr_mrg_res *r, int why) { r->why = why; return -1; }
enum { CK_NONE, CK_PC, CK_BLK };
int etr_vkn_mrg_rewrite(uint32_t **wp, size_t *np, const etr_mrg_plan *p, etr_mrg_res *res) {
    etr_mrg_res dummy; if (!res) res = &dummy;
    memset(res, 0, sizeof *res);
    if (!wp || !*wp || !np || !p || check_stream(*wp, *np)) return refuse(res, ETR_MRG_W_MALFORMED);
    if ((p->stage != 0 && p->stage != 4) || p->in_n > ETR_MRG_VECS || p->fwd_n > ETR_MRG_VECS || p->nblk > ETR_MRG_BLKS || (p->stage == 4 && p->fwd_n)) return refuse(res, ETR_MRG_W_PLAN);
    for (uint32_t k = 0; k < p->nblk; k++) if (p->blk[k].vec < p->in_first || p->blk[k].vec >= p->in_first + p->in_n || p->blk[k].comp > 3) return refuse(res, ETR_MRG_W_PLAN);
    for (uint32_t k = 0; p->bda && k < p->nblk; k++) if ((4u * p->blk[k].vec + p->blk[k].comp + 1) / 4 >= p->in_first + p->in_n) return refuse(res, ETR_MRG_W_PLAN);   // [5.15в] (its high word)
    if (p->fwd_n && (p->in_first > 1 || p->in_first + p->in_n < 1 + p->fwd_n)) return refuse(res, ETR_MRG_W_PLAN);
    if (p->vid && (p->stage != 0 || p->vid_vec < p->in_first || p->vid_vec >= p->in_first + p->in_n || p->vid_comp > 3)) return refuse(res, ETR_MRG_W_PLAN);
    if (p->cond && (p->stage != 0 || p->cond_vec < p->in_first || p->cond_vec >= p->in_first + p->in_n || p->cond_comp > 3)) return refuse(res, ETR_MRG_W_PLAN);   // [3.6б-2]
    if (p->ntex > ETR_MRG_BLKS || (p->ntex && (!p->tex_cap || !p->samp_cap))) return refuse(res, ETR_MRG_W_PLAN);
    if (p->pull && (p->stage != 0 || p->pull_n > ETR_MRG_PULL_SLOTS || p->pull_comp > 3 ||
                    (p->pull_n && (4u * p->pull_vec + p->pull_comp < 4u * p->in_first || 4u * p->pull_vec + p->pull_comp + p->pull_n + 1u > 4u * (p->in_first + p->in_n)))))
        return refuse(res, ETR_MRG_W_PLAN);   // [5.15д] (the slots' words inside the record)
    for (uint32_t k = 0; k < p->ntex; k++) if (p->tex[k].vec < p->in_first || p->tex[k].vec >= p->in_first + p->in_n || p->tex[k].comp > 3) return refuse(res, ETR_MRG_W_PLAN);
    uint32_t *w = *wp; const size_t n = *np; const uint32_t bound = w[3];
    if (w[1] > 0x10300) return refuse(res, ETR_MRG_W_VERSION);   // (1.4+: the entry point lists every global it uses)
    // 1. the facts: entry point, types, decorations, variables
    size_t ep_at = 0; int nep = 0; uint32_t ep_fn = 0, tf = 0, tu = 0, tuv4 = 0, tbool = 0;
    uint8_t *istype = calloc(bound, 1), *ck = calloc(bound, 1), *varblk = calloc(bound, 1);   // varblk: 1 + block index; ck: chain kind
    uint32_t *dset = malloc(bound * 4), *dbind = malloc(bound * 4), *typeof_ = calloc(bound, 4), *cx = calloc(bound, 4), *crow = calloc(bound, 4), *cbool = calloc(bound, 4);
    uint32_t *cval = calloc(bound, 4); uint8_t *iscon = calloc(bound, 1);   // [3.6б-2] 32-bit OpConstant values (the footprint of a block)
    // [3.6б-2] pointer types (storage class + 1, pointee), sampled-image types (their image), texture variables / loads (1 + plan index), the
    // block each texture load is in
    uint32_t *ptsc = calloc(bound, 4), *ptpe = calloc(bound, 4), *siimg = calloc(bound, 4), *ldblk = calloc(bound, 4); uint8_t *vartex = calloc(bound, 1), *ldtex = calloc(bound, 1);
    // [5.15д] the Location of each id, a Component decoration, the pulled inputs (1 + their index) and the chains into them
    uint32_t *vloc = malloc(bound * 4); uint8_t *vcmp = calloc(bound, 1), *pullv = calloc(bound, 1), *pullc = calloc(bound, 1);
    int rc = 0;
    if (!istype || !ck || !varblk || !dset || !dbind || !typeof_ || !cx || !crow || !cbool || !cval || !iscon || !ptsc || !ptpe || !siimg || !ldblk || !vartex || !ldtex ||
        !vloc || !vcmp || !pullv || !pullc) { rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
    memset(vloc, 0xff, bound * 4);
    uint32_t glsl = 0, tv2f = 0; int spec_clash = 0;   // [5.15д] the GLSL.std.450 import, vec2 of floats, a SpecId of ours taken
    uint32_t tv4 = 0, tsamp = 0, posvar = 0, posT = 0, posm = 0, posblk = 0, p_out_v4 = 0;
    uint32_t tuv2 = 0, blkst[ETR_MRG_BLKS]; memset(blkst, 0, sizeof blkst);   // [5.15в] BDA: uvec2, each block's struct type
    int has_psb_cap = 0, has_psb_ext = 0; size_t caps_end = 0;               // [5.15в] (the first instruction after the capabilities)
    uint32_t timg[ETR_MRG_BLKS], tsi[ETR_MRG_BLKS], tj[ETR_MRG_BLKS]; memset(timg, 0, sizeof timg); memset(tsi, 0, sizeof tsi); memset(tj, 0, sizeof tj);
    memset(dset, 0xff, bound * 4); memset(dbind, 0xff, bound * 4);
    uint32_t vpc = 0, vvi = 0; int npc = 0;
    size_t fn_at = 0, deco_at = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 54 && !fn_at) fn_at = i;
        if (op != 17 && !caps_end) caps_end = i;                                                                    // [5.15в]
        if (op == 17 && wc == 2 && w[i + 1] == 5347) has_psb_cap = 1;                                               // PhysicalStorageBufferAddresses
        if (op == 10 && wc >= 9 && !memcmp(w + i + 1, "SPV_KHR_physical_storage_buffer", 32)) has_psb_ext = 1;
        if (!fn_at && !deco_at && !is_prologue(op)) deco_at = i;
        if (op == 15 && wc >= 3) { nep++; ep_at = i; ep_fn = w[i + 2]; if (w[i + 1] != (p->stage == 0 ? 0u : 4u)) { rc = refuse(res, ETR_MRG_W_ENTRY); goto out; } }
        if (is_type_op(op) && wc >= 2 && w[i + 1] < bound) {
            istype[w[i + 1]] = 1;
            if (op == 22 && wc == 3 && w[i + 2] == 32 && !tf) tf = w[i + 1];
            if (op == 21 && wc == 4 && w[i + 2] == 32 && w[i + 3] == 0) tu = w[i + 1];
            if (op == 23 && wc == 4 && tu && w[i + 2] == tu && w[i + 3] == 4) tuv4 = w[i + 1];
            if (op == 23 && wc == 4 && tu && w[i + 2] == tu && w[i + 3] == 2 && !tuv2) tuv2 = w[i + 1];   // [5.15в]
            if (op == 23 && wc == 4 && tf && w[i + 2] == tf && w[i + 3] == 2 && !tv2f) tv2f = w[i + 1];   // [5.15д]
            if (op == 20 && wc == 2) tbool = w[i + 1];
            if (op == 23 && wc == 4 && tf && w[i + 2] == tf && w[i + 3] == 4) tv4 = w[i + 1];   // [3.6б-2]
            if (op == 26 && wc == 2 && !tsamp) tsamp = w[i + 1];
            if (op == 27 && wc == 3 && w[i + 2] < bound) siimg[w[i + 1]] = w[i + 2];
            if (op == 32 && wc == 4) { ptsc[w[i + 1]] = w[i + 2] + 1; ptpe[w[i + 1]] = w[i + 3]; if (w[i + 2] == 3 && tv4 && w[i + 3] == tv4 && !p_out_v4) p_out_v4 = w[i + 1]; }
            continue;
        }
        if (op == 71 && wc == 4 && w[i + 2] == 11 && w[i + 3] == 0) posvar = w[i + 1];   // [3.6б-2] BuiltIn Position (a variable)
        if (op == 72 && wc == 5 && w[i + 3] == 11 && w[i + 4] == 0) { posT = w[i + 1]; posm = w[i + 2]; }   // (a block member)
        if (op == 71 && wc >= 4 && w[i + 1] < bound) {
            if (w[i + 2] == 34) dset[w[i + 1]] = w[i + 3];
            if (w[i + 2] == 33) dbind[w[i + 1]] = w[i + 3];
            if (w[i + 2] == 11 && w[i + 3] == 42) vvi = w[i + 1];
            if (w[i + 2] == 30) vloc[w[i + 1]] = w[i + 3];   // [5.15д]
            if (w[i + 2] == 31) vcmp[w[i + 1]] = 1;
            if (w[i + 2] == 1 && p->pull && w[i + 3] >= p->pull_spec && w[i + 3] < p->pull_spec + 16u * ETR_MRG_PULL_PER) spec_clash = 1;
            continue;
        }
        if (op == 11 && wc >= 6 && !memcmp(w + i + 2, "GLSL.std.450", 12) && !glsl) glsl = w[i + 1];   // [5.15д]
        if (op == 5 || op == 6 || is_anno(op) || op == 15 || op == 16) continue;
        if (wc >= 3 && w[i + 1] < bound && istype[w[i + 1]] && w[i + 2] < bound) typeof_[w[i + 2]] = w[i + 1];
        if (op == 43 && wc == 4 && w[i + 2] < bound) { iscon[w[i + 2]] = 1; cval[w[i + 2]] = w[i + 3]; }
        if (op == 59 && wc >= 4 && w[i + 3] == 9 && w[i + 2] < bound) { if (vpc != w[i + 2]) npc++; vpc = w[i + 2]; }
    }
    if (nep != 1 || !fn_at) { rc = refuse(res, ETR_MRG_W_ENTRY); goto out; }
    if (npc > 1) { rc = refuse(res, ETR_MRG_W_USE); goto out; }
    if (!deco_at) deco_at = fn_at;
    int any_blk = 0;
    for (size_t i = 5; i < fn_at; i += w[i] >> 16) {   // [3.6б-2] the position output, the planned textures (UniformConstant sampled images)
        if ((w[i] & 0xffff) != 59 || (w[i] >> 16) < 4 || w[i + 2] >= bound || w[i + 1] >= bound) continue;
        const uint32_t v = w[i + 2], pt = ptpe[w[i + 1]], sc = w[i + 3];
        if (sc == 3 && posT && pt == posT) posblk = v;
        if (sc == 3 && v == posvar && pt != tv4) posvar = 0;
        if (sc != 0) continue;
        for (uint32_t k = 0; k < p->ntex; k++) if (dset[v] == p->tex[k].set && dbind[v] == p->tex[k].binding) {
            if (vartex[v] || timg[k] || pt >= bound || !siimg[pt]) { rc = refuse(res, ETR_MRG_W_TEX); goto out; }
            vartex[v] = (uint8_t)(k + 1); timg[k] = siimg[pt]; tsi[k] = pt;
        }
    }
    if (p->cond && ((!posvar && !posblk) || !tv4 || !tf || (posblk && posm > 3))) { rc = refuse(res, ETR_MRG_W_POSITION); goto out; }
    for (size_t i = 5; i < fn_at; i += w[i] >> 16) {   // the planned blocks: Uniform variables at (set, binding)
        if ((w[i] & 0xffff) != 59 || (w[i] >> 16) < 4 || w[i + 3] != 2 || w[i + 2] >= bound) continue;
        const uint32_t v = w[i + 2];
        for (uint32_t k = 0; k < p->nblk; k++) if (dset[v] == p->blk[k].set && dbind[v] == p->blk[k].binding) {
            if (varblk[v]) { rc = refuse(res, ETR_MRG_W_USE); goto out; }
            varblk[v] = (uint8_t)(k + 1); any_blk = 1;
            blkst[k] = w[i + 1] < bound ? ptpe[w[i + 1]] : 0;   // [5.15в] (the Block struct the variable points to)
            if (p->bda && !blkst[k]) { rc = refuse(res, ETR_MRG_W_TYPE); goto out; }
        }
    }
    // [5.15д] the vertex inputs to pull (every Input with a Location: a vec4 of floats each, the translator's), the VertexIndex input's type
    uint32_t pvar[16], pvloc[16], npull = 0, vit = 0;
    for (size_t i = 5; i < fn_at; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != 59 || (w[i] >> 16) < 4 || w[i + 2] >= bound || w[i + 1] >= bound) continue;
        const uint32_t v = w[i + 2];
        if (v == vvi) vit = ptpe[w[i + 1]];
        if (!p->pull || w[i + 3] != 1 || vloc[v] == 0xffffffffu) continue;
        if (!tv4 || ptpe[w[i + 1]] != tv4 || vcmp[v] || vloc[v] >= 16 || npull >= 16 || spec_clash) { rc = refuse(res, ETR_MRG_W_PULL); goto out; }
        pullv[v] = (uint8_t)(npull + 1); pvar[npull] = v; pvloc[npull] = vloc[v]; npull++; res->pull_locs |= (uint16_t)(1u << vloc[v]);
    }
    if (npull && vvi) {   // (the VertexIndex input: a 32-bit integer)
        int ok = 0; for (size_t j = 5; j < fn_at && !ok; j += w[j] >> 16) if ((w[j] & 0xffff) == 21 && w[j + 1] == vit && w[j + 2] == 32) ok = 1;
        if (!ok) { rc = refuse(res, ETR_MRG_W_PULL); goto out; }
    }
    // 2. the uses: the push-constant block only through 2-index chains, a planned block only through 3-index chains; chains only loaded as float
    uint32_t curblk = 0;
    for (size_t i = fn_at; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 248 && wc >= 2) curblk = w[i + 1];
        if (op == 61 && wc >= 4 && w[i + 3] < bound && vartex[w[i + 3]] && w[i + 2] < bound) {   // [3.6б-2] a texture load: its uses stay in its block
            ldtex[w[i + 2]] = vartex[w[i + 3]]; ldblk[w[i + 2]] = curblk; res->tex_loads++; res->tex_used |= 1u << (vartex[w[i + 3]] - 1);
            continue;
        }
        for (uint32_t k = 1; k < wc && p->ntex; k++) {
            const uint32_t x = w[i + k];
            if (x < bound && (vartex[x] || (ldtex[x] && (op == 245 || ldblk[x] != curblk))) && mentions(w + i, x)) { rc = refuse(res, ETR_MRG_W_TEX); goto out; }
        }
        if ((op == 65 || op == 66) && wc >= 4 && w[i + 3] < bound && ((vpc && w[i + 3] == vpc) || varblk[w[i + 3]])) {
            const uint32_t r = w[i + 2]; if (r >= bound) { rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
            if (w[i + 3] == vpc) { if (wc != 6) { rc = refuse(res, ETR_MRG_W_CHAIN); goto out; } ck[r] = CK_PC; cx[r] = w[i + 5]; }
            else {
                if (wc != 7) { rc = refuse(res, ETR_MRG_W_CHAIN); goto out; }
                const uint32_t row = w[i + 5], rt = row < bound ? typeof_[row] : 0;
                int ok = 0; for (size_t j = 5; j < fn_at && !ok; j += w[j] >> 16) if ((w[j] & 0xffff) == 21 && w[j + 1] == rt && w[j + 2] == 32) ok = 1;
                if (!ok) { rc = refuse(res, ETR_MRG_W_ROWTYPE); goto out; }
                ck[r] = CK_BLK; cx[r] = varblk[w[i + 3]] - 1u; crow[r] = row; res->blk_chains++;
                {   // [3.6б-2] the footprint: a constant row r reads rows 0..r; any other row - the whole block
                    uint16_t *f = &res->foot[cx[r]];
                    const uint32_t fr = row < bound && iscon[row] && cval[row] < ETR_MRG_FOOT_ANY - 1 ? cval[row] + 1 : ETR_MRG_FOOT_ANY;
                    if (*f != ETR_MRG_FOOT_ANY && (fr == ETR_MRG_FOOT_ANY || fr > *f)) *f = (uint16_t)fr;
                }
            }
            continue;
        }
        if (p->vid && vvi && op == 61 && wc >= 4 && w[i + 3] == vvi) {
            const uint32_t t = w[i + 1]; int ok = 0; for (size_t j = 5; j < fn_at && !ok; j += w[j] >> 16) if ((w[j] & 0xffff) == 21 && w[j + 1] == t && w[j + 2] == 32) ok = 1;
            if (!ok) { rc = refuse(res, ETR_MRG_W_ROWTYPE); goto out; }
            res->vid_loads++;
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && ck[w[i + 3]]) {
            if (w[i + 1] != tf || !tf) { rc = refuse(res, ETR_MRG_W_LOADUSE); goto out; }
            for (uint32_t k = 4; k < wc; k++) if (w[i + k] < bound && ck[w[i + k]]) { rc = refuse(res, ETR_MRG_W_LOADUSE); goto out; }
            if (ck[w[i + 3]] == CK_PC) res->pc_loads++; else res->blk_loads++;
            continue;
        }
        for (uint32_t k = 1; k < wc; k++) {
            const uint32_t x = w[i + k];
            if (x < bound && (ck[x] || varblk[x] || (vpc && x == vpc) || (p->vid && vvi && x == vvi)) && mentions(w + i, x)) { rc = refuse(res, ck[x] ? ETR_MRG_W_LOADUSE : ETR_MRG_W_USE); goto out; }
        }
    }
    for (size_t i = 5; i < fn_at; i += w[i] >> 16) {   // (globals: nothing but the variable's own declaration may name them)
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 59 || op == 5 || op == 6 || is_anno(op) || op == 15) continue;
        for (uint32_t k = 1; k < wc; k++) { const uint32_t x = w[i + k]; if (x < bound && (varblk[x] || vartex[x] || (vpc && x == vpc)) && mentions(w + i, x)) { rc = refuse(res, ETR_MRG_W_USE); goto out; } }
    }
    uint32_t pin[8], npin = 0;   // [5.15д] the Input pointer types of the chains into the pulled inputs (each gets a Private twin)
    if (npull) {
        for (size_t i = fn_at; i < n; i += w[i] >> 16) {
            const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
            if ((op == 65 || op == 66) && wc >= 4 && w[i + 3] < bound && (pullv[w[i + 3]] || pullc[w[i + 3]])) {
                const uint32_t rt = w[i + 1];
                if (rt >= bound || w[i + 2] >= bound || ptsc[rt] != 2) { rc = refuse(res, ETR_MRG_W_PULL); goto out; }   // (an Input pointer)
                for (uint32_t k = 4; k < wc; k++) if (w[i + k] < bound && (pullv[w[i + k]] || pullc[w[i + k]])) { rc = refuse(res, ETR_MRG_W_PULL); goto out; }
                uint32_t j = 0; while (j < npin && pin[j] != rt) j++;
                if (j == npin) { if (npin == 8) { rc = refuse(res, ETR_MRG_W_PULL); goto out; } pin[npin++] = rt; }
                pullc[w[i + 2]] = 1; res->pull_chains++;
                continue;
            }
            if (op == 61 && wc >= 4 && w[i + 3] < bound && (pullv[w[i + 3]] || pullc[w[i + 3]])) continue;   // (a load)
            for (uint32_t k = 1; k < wc; k++) { const uint32_t x = w[i + k]; if (x < bound && (pullv[x] || pullc[x]) && mentions(w + i, x)) { rc = refuse(res, ETR_MRG_W_PULL); goto out; } }
        }
        for (size_t i = 5; i < fn_at; i += w[i] >> 16) {   // (globals: its declaration, names, decorations, the entry point only)
            const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
            if (op == 59 || op == 5 || op == 6 || is_anno(op) || op == 15) continue;
            for (uint32_t k = 1; k < wc; k++) { const uint32_t x = w[i + k]; if (x < bound && pullv[x] && mentions(w + i, x)) { rc = refuse(res, ETR_MRG_W_PULL); goto out; } }
        }
    }
    if (!res->pc_loads && !res->blk_loads && !p->fwd_n && !res->vid_loads && !res->tex_loads && !p->cond && !npull) { rc = 0; goto out; }   // nothing of the plan here
    if ((res->pc_loads && (p->pc_vec < p->in_first || p->pc_vec >= p->in_first + p->in_n))) { rc = refuse(res, ETR_MRG_W_PLAN); goto out; }
    if (!tf && res->blk_loads) { rc = refuse(res, ETR_MRG_W_TYPE); goto out; }
    // 3. the new ids
    uint32_t nb = bound;
    const int new_u = !tu, new_uv4 = !tuv4, new_bool = (res->blk_loads || p->cond || npull) && !tbool, new_samp = res->tex_loads && !tsamp;
    if (new_u) tu = nb++;
    if (new_uv4) tuv4 = nb++;
    if (new_bool) tbool = nb++;
    if (new_samp) tsamp = nb++;
    // [5.15в] BDA: uvec2, a PhysicalStorageBuffer pointer to each distinct block struct and to float
    const int bda = p->bda && res->blk_chains, pl = npull > 0, psb = bda || pl, new_uv2 = psb && !tuv2;   // [5.15д] pl: pulling, psb: PhysicalStorageBuffer
    if (new_uv2) tuv2 = nb++;
    uint32_t psb_st[ETR_MRG_BLKS], psb_pt[ETR_MRG_BLKS], npsb = 0, psb_of[ETR_MRG_BLKS], psb_f = bda ? nb++ : 0;
    for (uint32_t k = 0; bda && k < p->nblk; k++) {
        psb_of[k] = 0; if (!blkst[k]) continue;   // (a block the module does not declare)
        uint32_t j = 0; while (j < npsb && psb_st[j] != blkst[k]) j++;
        if (j == npsb) { psb_st[j] = blkst[k]; psb_pt[j] = nb++; npsb++; }
        psb_of[k] = j;
    }
    // [3.6б-2] the condition: pred = struct { uint p[]; } at (cond_set, 0); the constants of the test and of the position
    uint32_t c_rta = 0, c_st = 0, c_pst = 0, c_pu = 0, c_var = 0, c_7f = 0, c_31 = 0, c_f2 = 0, c_f1 = 0, c_pos = 0, c_lnew = 0, c_lk = 0, c_l0 = 0, new_pov4 = 0;
    if (p->cond) {
        c_rta = nb++; c_st = nb++; c_pst = nb++; c_pu = nb++; c_var = nb++; c_7f = nb++; c_31 = nb++; c_f2 = nb++; c_f1 = nb++; c_pos = nb++; c_lnew = nb++; c_lk = nb++;
        if (posblk && !p_out_v4) { p_out_v4 = nb++; new_pov4 = 1; }
    }
    // [3.6б-2] the heaps: one array type / pointers / variable a distinct image type, one for the samplers
    uint32_t ti_n = 0, ti_t[ETR_MRG_BLKS], ti_arr[ETR_MRG_BLKS], ti_parr[ETR_MRG_BLKS], ti_pimg[ETR_MRG_BLKS], ti_var[ETR_MRG_BLKS];
    uint32_t s_arr = 0, s_parr = 0, s_ps = 0, s_var = 0, c_tcap = 0, c_scap = 0, c_fffff = 0, c_20 = 0;
    if (res->tex_loads) {
        for (uint32_t k = 0; k < p->ntex; k++) {
            if (!(res->tex_used >> k & 1)) continue;
            uint32_t j = 0; while (j < ti_n && ti_t[j] != timg[k]) j++;
            if (j == ti_n) { ti_t[j] = timg[k]; ti_arr[j] = nb++; ti_parr[j] = nb++; ti_pimg[j] = nb++; ti_var[j] = nb++; ti_n++; }
            tj[k] = j;
        }
        s_arr = nb++; s_parr = nb++; s_ps = nb++; s_var = nb++; c_tcap = nb++; c_scap = nb++; c_fffff = nb++; c_20 = nb++;
    }
    // [5.15д] pulling: the import, vec2, the IAddCarry struct, the PhysicalStorageBuffer uint pointer, Private pointers, the VertexIndex input
    // (when the module has none), pull()'s type and id, constants, the specialization constants of every pulled location
    uint32_t glsl_id = glsl, tst = 0, psbu = 0, ppv4 = 0, pout[8], vipt = 0, vivar = 0, fty = 0, pullf = 0, cz4 = 0, f1 = 0, fm1 = 0, cu[9], cu16 = 0, cu31 = 0, cu32 = 0, cuff = 0, cufc = 0;
    uint32_t spc[16][ETR_MRG_PULL_PER];
    const int new_glsl = pl && !glsl, new_v2f = pl && !tv2f;
    if (pl) {
        if (new_glsl) glsl_id = nb++;
        if (new_v2f) tv2f = nb++;
        tst = nb++; psbu = nb++; ppv4 = nb++; for (uint32_t j = 0; j < npin; j++) pout[j] = nb++;
        if (!vvi) { vipt = nb++; vivar = nb++; }
        fty = nb++; pullf = nb++; cz4 = nb++; f1 = nb++; fm1 = nb++;
        for (int k = 0; k < 9; k++) cu[k] = nb++;
        cu16 = nb++; cu31 = nb++; cu32 = nb++; cuff = nb++; cufc = nb++;
        for (uint32_t q = 0; q < npull; q++) for (int j = 0; j < ETR_MRG_PULL_PER; j++) spc[q][j] = nb++;
    }
    const uint32_t p_in_uv4 = nb++, p_in_u = nb++, p_out_uv4 = p->fwd_n ? nb++ : 0;
    uint32_t c_comp[4]; for (int k = 0; k < 4; k++) c_comp[k] = nb++;
    const uint32_t c_ffff = nb++, c_16 = nb++, f_zero = tf ? nb++ : 0;
    uint32_t in_id[ETR_MRG_VECS], out_id[ETR_MRG_VECS];
    for (uint32_t k = 0; k < p->in_n; k++) in_id[k] = nb++;
    for (uint32_t k = 0; k < p->fwd_n; k++) out_id[k] = nb++;
    const size_t cap = n + 128 + (size_t)(p->in_n + p->fwd_n) * 16 + (size_t)res->pc_loads * 12 + (size_t)res->blk_chains * 32 + (size_t)res->blk_loads * 12 + (size_t)res->vid_loads * 16
                     + (p->cond ? 160 : 0) + (size_t)res->tex_loads * 40 + (size_t)ti_n * 24 + (res->tex_loads ? 48 : 0)
                     + (bda ? 32 + (size_t)npsb * 4 + (size_t)res->blk_chains * 48 + (size_t)res->blk_loads * 4 : 0)   // [5.15в]
                     + (pl ? 6144 + (size_t)npull * 160 + (size_t)npin * 8 : 0);   // [5.15д]
    uint32_t *o = malloc(cap * 4);
    if (!o) { rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
    memcpy(o, w, 5 * 4);
    size_t m = 5; int in_entry = 0, labelled = 0, stored = 0;
#define E(x) (o[m++] = (x))
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (psb && i == caps_end) {   // [5.15в] PhysicalStorageBufferAddresses, SPV_KHR_physical_storage_buffer ([5.15д] the pulling too)
            if (!has_psb_cap) { E(2u << 16 | 17); E(5347); }
            if (!has_psb_ext) { E(9u << 16 | 10); memcpy(o + m, "SPV_KHR_physical_storage_buffer", 32); m += 8; }
        }
        if (new_glsl && op == 14) { E(6u << 16 | 11); E(glsl_id); memcpy(o + m, "GLSL.std.450\0\0\0", 16); m += 4; }   // [5.15д] (before the memory model)
        if (psb && op == 14 && wc >= 3) { E(w[i]); E(5348); for (uint32_t k = 2; k < wc; k++) E(w[i + k]); continue; }   // PhysicalStorageBuffer64
        if (i == deco_at) {   // our decorations (the end of the annotations)
            for (uint32_t k = 0; k < p->in_n; k++) { E(4u << 16 | 71); E(in_id[k]); E(30); E(p->in_loc[k]); if (p->stage == 4) { E(3u << 16 | 71); E(in_id[k]); E(14); } }
            for (uint32_t k = 0; k < p->fwd_n; k++) { E(4u << 16 | 71); E(out_id[k]); E(30); E(p->fwd_loc[k]); E(3u << 16 | 71); E(out_id[k]); E(14); }
            if (p->cond) {   // [3.6б-2] ArrayStride 4, Offset 0, NonWritable, BufferBlock, the set and binding of the predicates
                E(4u << 16 | 71); E(c_rta); E(6); E(4); E(5u << 16 | 72); E(c_st); E(0); E(35); E(0); E(4u << 16 | 72); E(c_st); E(0); E(24);
                E(3u << 16 | 71); E(c_st); E(3); E(4u << 16 | 71); E(c_var); E(34); E(p->cond_set); E(4u << 16 | 71); E(c_var); E(33); E(0);
            }
            for (uint32_t j = 0; j < ti_n; j++) { E(4u << 16 | 71); E(ti_var[j]); E(34); E(p->tex_set); E(4u << 16 | 71); E(ti_var[j]); E(33); E(0); }
            for (uint32_t q = 0; q < npull; q++) for (int j = 0; j < ETR_MRG_PULL_PER; j++) { E(4u << 16 | 71); E(spc[q][j]); E(1); E(p->pull_spec + ETR_MRG_PULL_PER * pvloc[q] + (uint32_t)j); }   // [5.15д] SpecId
            if (pl && !vvi) { E(4u << 16 | 71); E(vivar); E(11); E(42); }   // BuiltIn VertexIndex
            if (res->tex_loads) { E(4u << 16 | 71); E(s_var); E(34); E(p->samp_set); E(4u << 16 | 71); E(s_var); E(33); E(0); }
        }
        if (i == fn_at) {   // our types, constants and variables (the end of the globals)
            if (new_u) { E(4u << 16 | 21); E(tu); E(32); E(0); }
            if (new_uv4) { E(4u << 16 | 23); E(tuv4); E(tu); E(4); }
            if (new_bool) { E(2u << 16 | 20); E(tbool); }
            if (new_samp) { E(2u << 16 | 26); E(tsamp); }
            if (new_uv2) { E(4u << 16 | 23); E(tuv2); E(tu); E(2); }   // [5.15в]
            if (bda) { E(4u << 16 | 32); E(psb_f); E(5349); E(tf); for (uint32_t j = 0; j < npsb; j++) { E(4u << 16 | 32); E(psb_pt[j]); E(5349); E(psb_st[j]); } }
            if (pl) {   // [5.15д]
                if (new_v2f) { E(4u << 16 | 23); E(tv2f); E(tf); E(2); }
                E(4u << 16 | 30); E(tst); E(tu); E(tu);
                E(4u << 16 | 32); E(psbu); E(5349); E(tu);
                E(4u << 16 | 32); E(ppv4); E(6); E(tv4);
                for (uint32_t j = 0; j < npin; j++) { E(4u << 16 | 32); E(pout[j]); E(6); E(ptpe[pin[j]]); }
                if (!vvi) { E(4u << 16 | 32); E(vipt); E(1); E(tu); E(4u << 16 | 59); E(vipt); E(vivar); E(1); }
                E(15u << 16 | 33); E(fty); E(tv4); for (int k = 0; k < 12; k++) E(tu);
                E(3u << 16 | 46); E(tv4); E(cz4);
                E(4u << 16 | 43); E(tf); E(f1); E(0x3f800000u); E(4u << 16 | 43); E(tf); E(fm1); E(0xbf800000u);
                for (int k = 0; k < 9; k++) { E(4u << 16 | 43); E(tu); E(cu[k]); E((uint32_t)k); }
                E(4u << 16 | 43); E(tu); E(cu16); E(16); E(4u << 16 | 43); E(tu); E(cu31); E(31); E(4u << 16 | 43); E(tu); E(cu32); E(32);
                E(4u << 16 | 43); E(tu); E(cuff); E(0xff); E(4u << 16 | 43); E(tu); E(cufc); E(0xfffffffcu);
                for (uint32_t q = 0; q < npull; q++) for (int j = 0; j < ETR_MRG_PULL_PER; j++) { E(4u << 16 | 50); E(tu); E(spc[q][j]); E(0); }
                for (uint32_t q = 0; q < npull; q++) { E(4u << 16 | 59); E(ppv4); E(pvar[q]); E(6); }   // (the inputs, now Private)
            }
            E(4u << 16 | 32); E(p_in_uv4); E(1); E(tuv4);
            E(4u << 16 | 32); E(p_in_u); E(1); E(tu);
            if (p_out_uv4) { E(4u << 16 | 32); E(p_out_uv4); E(3); E(tuv4); }
            for (int k = 0; k < 4; k++) { E(4u << 16 | 43); E(tu); E(c_comp[k]); E((uint32_t)k); }
            E(4u << 16 | 43); E(tu); E(c_ffff); E(0xffffu); E(4u << 16 | 43); E(tu); E(c_16); E(16);
            if (f_zero) { E(4u << 16 | 43); E(tf); E(f_zero); E(0); }
            if (p->cond) {
                E(3u << 16 | 29); E(c_rta); E(tu); E(3u << 16 | 30); E(c_st); E(c_rta); E(4u << 16 | 32); E(c_pst); E(2); E(c_st); E(4u << 16 | 32); E(c_pu); E(2); E(tu);
                E(4u << 16 | 43); E(tu); E(c_7f); E(0x7fffffffu); E(4u << 16 | 43); E(tu); E(c_31); E(31);
                E(4u << 16 | 43); E(tf); E(c_f2); E(0x40000000u); E(4u << 16 | 43); E(tf); E(c_f1); E(0x3f800000u);
                E(7u << 16 | 44); E(tv4); E(c_pos); E(c_f2); E(c_f2); E(c_f2); E(c_f1);
                if (new_pov4) { E(4u << 16 | 32); E(p_out_v4); E(3); E(tv4); }
                E(4u << 16 | 59); E(c_pst); E(c_var); E(2);
            }
            if (res->tex_loads) {
                E(4u << 16 | 43); E(tu); E(c_tcap); E(p->tex_cap); E(4u << 16 | 43); E(tu); E(c_scap); E(p->samp_cap);
                E(4u << 16 | 43); E(tu); E(c_fffff); E(0xfffffu); E(4u << 16 | 43); E(tu); E(c_20); E(20);
                for (uint32_t j = 0; j < ti_n; j++) {
                    E(4u << 16 | 28); E(ti_arr[j]); E(ti_t[j]); E(c_tcap); E(4u << 16 | 32); E(ti_parr[j]); E(0); E(ti_arr[j]); E(4u << 16 | 32); E(ti_pimg[j]); E(0); E(ti_t[j]);
                    E(4u << 16 | 59); E(ti_parr[j]); E(ti_var[j]); E(0);
                }
                E(4u << 16 | 28); E(s_arr); E(tsamp); E(c_scap); E(4u << 16 | 32); E(s_parr); E(0); E(s_arr); E(4u << 16 | 32); E(s_ps); E(0); E(tsamp);
                E(4u << 16 | 59); E(s_parr); E(s_var); E(0);
            }
            for (uint32_t k = 0; k < p->in_n; k++) { E(4u << 16 | 59); E(p_in_uv4); E(in_id[k]); E(1); }
            for (uint32_t k = 0; k < p->fwd_n; k++) { E(4u << 16 | 59); E(p_out_uv4); E(out_id[k]); E(3); }
        }
        if (i == ep_at) {   // the interface grows by our variables ([5.15д] the pulled inputs leave it)
            size_t s = i + 3; while (s < i + wc) { const uint32_t x = w[s++]; if (!(x & 0xff000000u) || !(x & 0xff0000u) || !(x & 0xff00u) || !(x & 0xffu)) break; }   // (past the name)
            uint32_t drop = 0; for (size_t k = s; k < i + wc; k++) if (w[k] < bound && pullv[w[k]]) drop++;
            E((wc - drop + p->in_n + p->fwd_n + (pl && !vvi ? 1u : 0u)) << 16 | 15);
            for (size_t k = i + 1; k < i + wc; k++) if (k < s || !(w[k] < bound && pullv[w[k]])) E(w[k]);
            for (uint32_t k = 0; k < p->in_n; k++) E(in_id[k]);
            for (uint32_t k = 0; k < p->fwd_n; k++) E(out_id[k]);
            if (pl && !vvi) E(vivar);
            continue;
        }
        if (pl && op == 71 && wc >= 3 && w[i + 1] < bound && pullv[w[i + 1]] && w[i + 2] != 0) continue;   // [5.15д] (a pulled input's decorations but RelaxedPrecision)
        if (pl && op == 59 && wc >= 4 && w[i + 2] < bound && pullv[w[i + 2]]) continue;                    // (declared again, Private, at the end of the globals)
        if (op == 54 && wc >= 5) in_entry = w[i + 2] == ep_fn;
        if (in_entry && (p->fwd_n || p->cond || pl) && !stored && labelled && op != 59 && op != 8 && op != 317) {   // the forwarded vectors, first thing of the entry point
            if (p->cond) {   // [3.6б-2] the condition: a discarded draw writes a position outside the clip volume and returns
                const uint32_t X = nb++, CW = nb++, HAS = nb++, S1 = nb++, S2 = nb++, S3 = nb++, PP = nb++, PV = nb++, NZ = nb++, IV = nb++, IB = nb++, DR = nb++, K0 = nb++, KL = nb++;
                E(5u << 16 | 65); E(p_in_u); E(X); E(in_id[p->cond_vec - p->in_first]); E(c_comp[p->cond_comp]);
                E(4u << 16 | 61); E(tu); E(CW); E(X);
                E(5u << 16 | 171); E(tbool); E(HAS); E(CW); E(c_comp[0]);          // OpINotEqual: a condition at all
                E(5u << 16 | 199); E(tu); E(S1); E(CW); E(c_7f);
                E(5u << 16 | 130); E(tu); E(S2); E(S1); E(c_comp[1]);
                E(6u << 16 | 169); E(tu); E(S3); E(HAS); E(S2); E(c_comp[0]);      // the slot (0 without a condition: never out of the buffer)
                E(6u << 16 | 65); E(c_pu); E(PP); E(c_var); E(c_comp[0]); E(S3);
                E(4u << 16 | 61); E(tu); E(PV); E(PP);
                E(5u << 16 | 171); E(tbool); E(NZ); E(PV); E(c_comp[0]);
                E(5u << 16 | 194); E(tu); E(IV); E(CW); E(c_31);
                E(5u << 16 | 171); E(tbool); E(IB); E(IV); E(c_comp[0]);
                E(5u << 16 | 165); E(tbool); E(DR); E(NZ); E(IB);                  // OpLogicalNotEqual: drawn = (pred != 0) != inverted
                E(4u << 16 | 168); E(tbool); E(K0); E(DR);
                E(5u << 16 | 167); E(tbool); E(KL); E(HAS); E(K0);
                E(3u << 16 | 247); E(c_l0); E(0);
                E(4u << 16 | 250); E(KL); E(c_lk); E(c_l0);
                E(2u << 16 | 248); E(c_lk);
                if (posblk) { const uint32_t AC = nb++; E(5u << 16 | 65); E(p_out_v4); E(AC); E(posblk); E(c_comp[posm]); E(3u << 16 | 62); E(AC); E(c_pos); }
                else { E(3u << 16 | 62); E(posvar); E(c_pos); }
                E(1u << 16 | 253);
                E(2u << 16 | 248); E(c_l0);
                res->cond_kill = 1;
            }
            for (uint32_t k = 0; k < p->fwd_n; k++) {
                const uint32_t t = nb++;
                E(4u << 16 | 61); E(tuv4); E(t); E(in_id[1 + k - p->in_first]);
                E(3u << 16 | 62); E(out_id[k]); E(t);
                res->fwd++;
            }
            if (pl) {   // [5.15д] the pulled inputs: VertexIndex, the slots' addresses (the record), each location's vec4 = pull(...) of its own constants
                uint32_t U;
                if (vvi) { const uint32_t L = nb++; E(4u << 16 | 61); E(vit); E(L); E(vvi); if (vit == tu) U = L; else { U = nb++; E(4u << 16 | 124); E(tu); E(U); E(L); } }
                else { U = nb++; E(4u << 16 | 61); E(tu); E(U); E(vivar); }
                const uint32_t pn = p->pull_n, w0 = 4u * p->pull_vec + p->pull_comp;
                uint32_t slo[ETR_MRG_PULL_SLOTS], shi[ETR_MRG_PULL_SLOTS];
#define RW(wd) ({ const uint32_t _x = nb++, _r = nb++; E(5u << 16 | 65); E(p_in_u); E(_x); E(in_id[(wd) / 4 - p->in_first]); E(c_comp[(wd) % 4]); E(4u << 16 | 61); E(tu); E(_r); E(_x); _r; })
#define OP3(op, t, a, b) ({ const uint32_t _r = nb++; E(5u << 16 | (op)); E(t); E(_r); E(a); E(b); _r; })
#define CEX(t, c, k) ({ const uint32_t _r = nb++; E(5u << 16 | 81); E(t); E(_r); E(c); E(k); _r; })
#define SEL(t, c, a, b) ({ const uint32_t _r = nb++; E(6u << 16 | 169); E(t); E(_r); E(c); E(a); E(b); _r; })
                if (pn) {
                    slo[0] = RW(w0); const uint32_t H = RW(w0 + 1); shi[0] = OP3(199, tu, H, c_ffff);
                    for (uint32_t k = 1; k < pn; k++) {   // slot k = slot 0 + its signed offset (64-bit: the carry, the sign)
                        const uint32_t D = RW(w0 + 1 + k), S = OP3(149, tst, slo[0], D);
                        slo[k] = CEX(tu, S, 0); const uint32_t C = CEX(tu, S, 1), SG = OP3(195, tu, D, cu31), T = OP3(128, tu, shi[0], C);
                        shi[k] = OP3(128, tu, T, SG);
                    }
                }
                for (uint32_t q = 0; q < npull; q++) {
                    const uint32_t *sp = spc[q];
                    if (!pn) { E(3u << 16 | 62); E(pvar[q]); E(cz4); continue; }   // (no slot: the plan reads nothing - zeros)
                    uint32_t blo = slo[0], bhi = shi[0];
                    for (uint32_t k = 1; k < pn; k++) { const uint32_t e = OP3(170, tbool, sp[1], cu[k]); blo = SEL(tu, e, slo[k], blo); bhi = SEL(tu, e, shi[k], bhi); }
                    const uint32_t R = nb++;
                    E(16u << 16 | 57); E(tv4); E(R); E(pullf); E(U); E(blo); E(bhi); E(sp[0]); E(sp[2]); E(sp[3]); E(sp[4]); E(sp[5]); E(sp[6]); E(sp[7]); E(sp[8]); E(sp[9]);
                    E(3u << 16 | 62); E(pvar[q]); E(R);
                }
            }
            stored = 1;
        }
        if (in_entry && op == 248 && !labelled && p->cond && wc >= 2) { c_l0 = w[i + 1]; E(2u << 16 | 248); E(c_lnew); labelled = 1; continue; }   // [3.6б-2] the new entry block
        if (in_entry && op == 248) labelled = 1;
        if (op == 56) in_entry = 0;
        if ((op == 65 || op == 66) && wc >= 6 && w[i + 2] < bound && ck[w[i + 2]] == CK_PC && w[i + 3] == vpc) continue;   // (made again at each load)
        if (pl && (op == 65 || op == 66) && wc >= 4 && w[i + 3] < bound && (pullv[w[i + 3]] || pullc[w[i + 3]])) {   // [5.15д] a chain into a pulled input: a Private pointer
            uint32_t j = 0; while (j < npin && pin[j] != w[i + 1]) j++;
            E(w[i]); E(j < npin ? pout[j] : w[i + 1]); for (uint32_t k = 2; k < wc; k++) E(w[i + k]);
            continue;
        }
        if (bda && (op == 65 || op == 66) && wc == 7 && w[i + 2] < bound && ck[w[i + 2]] == CK_BLK) {   // [5.15в] the block through its address
            const uint32_t X = w[i + 2], k = cx[X], row = w[i + 5], hw = 4u * p->blk[k].vec + p->blk[k].comp + 1u;
            const uint32_t PL = nb++, L = nb++, PH = nb++, H = nb++, HA = nb++, Nr = nb++, B = nb++, V2 = nb++, PB = nb++;
            E(5u << 16 | 65); E(p_in_u); E(PL); E(in_id[p->blk[k].vec - p->in_first]); E(c_comp[p->blk[k].comp]);
            E(4u << 16 | 61); E(tu); E(L); E(PL);
            E(5u << 16 | 65); E(p_in_u); E(PH); E(in_id[hw / 4 - p->in_first]); E(c_comp[hw % 4]);
            E(4u << 16 | 61); E(tu); E(H); E(PH);
            E(5u << 16 | 199); E(tu); E(HA); E(H); E(c_ffff);   // OpBitwiseAnd: address bits 32..47
            E(5u << 16 | 194); E(tu); E(Nr); E(H); E(c_16);     // OpShiftRightLogical: the range in rows
            E(5u << 16 | 176); E(tbool); E(B); E(row); E(Nr);   // OpULessThan
            E(5u << 16 | 80); E(tuv2); E(V2); E(L); E(HA);      // OpCompositeConstruct
            E(4u << 16 | 124); E(psb_pt[psb_of[k]]); E(PB); E(V2);   // OpBitcast uvec2 -> pointer
            E(7u << 16 | op); E(psb_f); E(X); E(PB); E(w[i + 4]); E(row); E(w[i + 6]);
            cbool[X] = B;
            continue;
        }
        if ((op == 65 || op == 66) && wc == 7 && w[i + 2] < bound && ck[w[i + 2]] == CK_BLK) {
            const uint32_t X = w[i + 2], k = cx[X], row = w[i + 5], rt = typeof_[row];
            const uint32_t P = nb++, D = nb++, Dr = nb++, Nr = nb++, B = nb++, R2 = nb++;
            E(5u << 16 | 65); E(p_in_u); E(P); E(in_id[p->blk[k].vec - p->in_first]); E(c_comp[p->blk[k].comp]);
            E(4u << 16 | 61); E(tu); E(D); E(P);
            E(5u << 16 | 199); E(tu); E(Dr); E(D); E(c_ffff);   // OpBitwiseAnd
            E(5u << 16 | 194); E(tu); E(Nr); E(D); E(c_16);     // OpShiftRightLogical
            E(5u << 16 | 176); E(tbool); E(B); E(row); E(Nr);   // OpULessThan
            E(5u << 16 | 128); E(rt); E(R2); E(row); E(Dr);     // OpIAdd
            E(7u << 16 | op); E(w[i + 1]); E(X); E(w[i + 3]); E(w[i + 4]); E(R2); E(w[i + 6]);
            cbool[X] = B;
            continue;
        }
        if (p->vid && vvi && op == 61 && wc >= 4 && w[i + 3] == vvi) {   // VertexIndex - vertexOffset
            const uint32_t U = nb++, X2 = nb++, K = nb++;
            E(wc << 16 | 61); E(w[i + 1]); E(U); for (uint32_t k = 3; k < wc; k++) E(w[i + k]);
            E(5u << 16 | 65); E(p_in_u); E(X2); E(in_id[p->vid_vec - p->in_first]); E(c_comp[p->vid_comp]);
            E(4u << 16 | 61); E(tu); E(K); E(X2);
            E(5u << 16 | 130); E(w[i + 1]); E(w[i + 2]); E(U); E(K);   // OpISub
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && vartex[w[i + 3]]) {   // [3.6б-2] the texture from the heaps by the record's handle
            const uint32_t k = vartex[w[i + 3]] - 1u, j = tj[k];
            const uint32_t X = nb++, H = nb++, TI = nb++, SI = nb++, PI = nb++, IM = nb++, PS = nb++, SM = nb++;
            E(5u << 16 | 65); E(p_in_u); E(X); E(in_id[p->tex[k].vec - p->in_first]); E(c_comp[p->tex[k].comp]);
            E(4u << 16 | 61); E(tu); E(H); E(X);
            E(5u << 16 | 199); E(tu); E(TI); E(H); E(c_fffff);
            E(5u << 16 | 194); E(tu); E(SI); E(H); E(c_20);
            E(5u << 16 | 65); E(ti_pimg[j]); E(PI); E(ti_var[j]); E(TI);
            E(4u << 16 | 61); E(ti_t[j]); E(IM); E(PI);
            E(5u << 16 | 65); E(s_ps); E(PS); E(s_var); E(SI);
            E(4u << 16 | 61); E(tsamp); E(SM); E(PS);
            E(5u << 16 | 86); E(tsi[k]); E(w[i + 2]); E(IM); E(SM);   // OpSampledImage: the load's own result id
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && ck[w[i + 3]] == CK_PC) {   // bitcast(record[pc_vec][c])
            const uint32_t X2 = nb++, T = nb++;
            E(5u << 16 | 65); E(p_in_u); E(X2); E(in_id[p->pc_vec - p->in_first]); E(cx[w[i + 3]]);
            E(4u << 16 | 61); E(tu); E(T); E(X2);
            E(4u << 16 | 124); E(tf); E(w[i + 2]); E(T);
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && ck[w[i + 3]] == CK_BLK) {   // select(row < range, load, 0)
            const uint32_t U = nb++;
            if (bda) { E(6u << 16 | 61); E(tf); E(U); E(w[i + 3]); E(2); E(4); }   // [5.15в] (a PhysicalStorageBuffer load: Aligned 4)
            else { E(wc << 16 | 61); E(tf); E(U); for (uint32_t k = 3; k < wc; k++) E(w[i + k]); }
            E(6u << 16 | 169); E(tf); E(w[i + 2]); E(cbool[w[i + 3]]); E(U); E(f_zero);
            continue;
        }
        memcpy(o + m, w + i, wc * 4); m += wc;
    }
    if (pl) {   // [5.15д] vec4 pull(U, LO, HI, kind, bytes, aligned, stride, offset, c0, c1, c2, c3) - every argument but U / LO / HI a specialization
                // constant of the caller: the driver folds each select below to the location's own format
#define OP2(op, t, a) ({ const uint32_t _r = nb++; E(4u << 16 | (op)); E(t); E(_r); E(a); _r; })
#define EXT1(t, x, a) ({ const uint32_t _r = nb++; E(6u << 16 | 12); E(t); E(_r); E(glsl_id); E(x); E(a); _r; })
#define EXT2(t, x, a, b) ({ const uint32_t _r = nb++; E(7u << 16 | 12); E(t); E(_r); E(glsl_id); E(x); E(a); E(b); _r; })
        uint32_t pa[12]; for (int k = 0; k < 12; k++) pa[k] = nb++;
        E(5u << 16 | 54); E(tv4); E(pullf); E(0); E(fty);
        for (int k = 0; k < 12; k++) { E(3u << 16 | 55); E(tu); E(pa[k]); }
        const uint32_t lb = nb++; E(2u << 16 | 248); E(lb);
        const uint32_t U = pa[0], LO = pa[1], HI = pa[2], K = pa[3], SZ = pa[4], AL = pa[5], ST = pa[6], OF = pa[7];
        // the attribute's address: slot + VertexIndex x stride + offset (64-bit through the carry)
        const uint32_t T1 = OP3(132, tu, U, ST), T2 = OP3(128, tu, T1, OF), S = OP3(149, tst, LO, T2), A = CEX(tu, S, 0), CY = CEX(tu, S, 1), AH = OP3(128, tu, HI, CY);
        // its byte in the first word (0 when aligned), the first word's address, the index of the word holding its last byte
        const uint32_t A3 = OP3(199, tu, A, cu[3]), ALB = OP3(171, tbool, AL, cu[0]), SA = SEL(tu, ALB, cu[0], A3), SH = OP3(196, tu, SA, cu[3]), BW = OP3(199, tu, A, cufc);
        const uint32_t X1 = OP3(128, tu, SA, SZ), X2 = OP3(130, tu, X1, cu[1]), KM = OP3(194, tu, X2, cu[2]);
        // [5.15д 2.12] the words the format reads at most: (bytes + 3) / 4, + 1 unaligned, 0 for an absent location (kind 0) - a function of the
        // specialization constants only: each word's load sits in a selection on "k < NW" the driver folds away (word k never loaded when the
        // format does not need it: a load of global memory is not merged with another by the compiler - an unguarded clamped load costs)
        const uint32_t NW3 = OP3(128, tu, SZ, cu[3]), NW4 = OP3(194, tu, NW3, cu[2]), NWA = SEL(tu, ALB, cu[0], cu[1]), NW5 = OP3(128, tu, NW4, NWA);
        const uint32_t K0 = OP3(170, tbool, K, cu[0]), NW = SEL(tu, K0, cu[0], NW5);
        uint32_t W[5], prev = lb;
        for (int k = 0; k < 5; k++) {   // word k (never past the attribute's last word): a PhysicalStorageBuffer load, Aligned 4
            const uint32_t CK = OP3(176, tbool, cu[k], NW), TB = nb++, MB = nb++;
            E(3u << 16 | 247); E(MB); E(0); E(4u << 16 | 250); E(CK); E(TB); E(MB); E(2u << 16 | 248); E(TB);
            const uint32_t KK = EXT2(tu, 38, cu[k], KM), OB = OP3(196, tu, KK, cu[2]), S2 = OP3(149, tst, BW, OB), WL = CEX(tu, S2, 0), WC = CEX(tu, S2, 1), WH = OP3(128, tu, AH, WC);
            const uint32_t V2 = OP3(80, tuv2, WL, WH), PT = OP2(124, psbu, V2);
            const uint32_t LD = nb++; E(6u << 16 | 61); E(tu); E(LD); E(PT); E(2); E(4);
            E(2u << 16 | 249); E(MB); E(2u << 16 | 248); E(MB);
            W[k] = nb++; E(7u << 16 | 245); E(tu); E(W[k]); E(LD); E(TB); E(cu[0]); E(prev);
            prev = MB;
        }
        const uint32_t SZ0 = OP3(170, tbool, SH, cu[0]), RS = OP3(130, tu, cu32, SH);
        uint32_t V[4];
        for (int j = 0; j < 4; j++) { const uint32_t A1 = OP3(194, tu, W[j], SH), B1 = OP3(196, tu, W[j + 1], RS), BZ = SEL(tu, SZ0, cu[0], B1); V[j] = OP3(197, tu, A1, BZ); }   // (the bytes from the attribute's first)
        uint32_t EK[8]; for (int k = 0; k < 8; k++) EK[k] = OP3(170, tbool, K, cu[k]);   // (kind == k)
        const uint32_t ISI = OP3(166, tbool, EK[3], EK[4]), ONEB = OP2(124, tf, cu[1]), DF3 = SEL(tf, ISI, ONEB, f1);   // (a missing alpha: integer 1 / 1.0)
        uint32_t CC[4];
        for (int c = 0; c < 4; c++) {
            const uint32_t Cw = pa[8 + c], BITS = OP3(199, tu, Cw, cuff), BOFF = OP3(194, tu, Cw, cu[8]);
            const uint32_t WI = OP3(194, tu, BOFF, cu[5]), e1 = OP3(170, tbool, WI, cu[1]), e2 = OP3(170, tbool, WI, cu[2]), e3 = OP3(170, tbool, WI, cu[3]);
            const uint32_t VA = SEL(tu, e1, V[1], V[0]), VB = SEL(tu, e2, V[2], VA), VV = SEL(tu, e3, V[3], VB);
            const uint32_t BS = OP3(199, tu, BOFF, cu31), R0 = OP3(194, tu, VV, BS);
            const uint32_t BM1 = OP3(130, tu, BITS, cu[1]), P1 = OP3(196, tu, cu[1], BM1), P2 = OP3(130, tu, P1, cu[1]), P3 = OP3(196, tu, P2, cu[1]), MASK = OP3(197, tu, P3, cu[1]);
            const uint32_t RAW = OP3(199, tu, R0, MASK);
            const uint32_t SB = OP3(130, tu, cu32, BITS), Q1 = OP3(196, tu, RAW, SB), SX = OP3(195, tu, Q1, SB);
            const uint32_t FU = OP2(112, tf, RAW), FS = OP2(111, tf, SX), MU = OP2(112, tf, MASK), MSi = OP3(194, tu, MASK, cu[1]), MS = OP2(112, tf, MSi);
            const uint32_t UN = OP3(136, tf, FU, MU), SN0 = OP3(136, tf, FS, MS), SN = EXT2(tf, 40, SN0, fm1);
            const uint32_t HV = EXT1(tv2f, 62, RAW), HX = CEX(tf, HV, 0), FB = OP2(124, tf, RAW), I16 = OP3(170, tbool, BITS, cu16), FL = SEL(tf, I16, HX, FB);
            const uint32_t SB2 = OP2(124, tf, SX);
            const uint32_t s1 = SEL(tf, EK[2], SN, UN), s2 = SEL(tf, EK[3], FB, s1), s3 = SEL(tf, EK[4], SB2, s2), s4 = SEL(tf, EK[5], FL, s3), s5 = SEL(tf, EK[6], FU, s4), VAL = SEL(tf, EK[7], FS, s5);
            const uint32_t MISS = OP3(170, tbool, BITS, cu[0]), C0 = SEL(tf, MISS, c == 3 ? DF3 : f_zero, VAL);
            CC[c] = SEL(tf, EK[0], f_zero, C0);
        }
        const uint32_t VEC = nb++; E(7u << 16 | 80); E(tv4); E(VEC); E(CC[0]); E(CC[1]); E(CC[2]); E(CC[3]);
        E(2u << 16 | 254); E(VEC); E(1u << 16 | 56);
#undef OP2
#undef EXT1
#undef EXT2
    }
#undef RW
#undef OP3
#undef CEX
#undef SEL
#undef E
    if (m > cap || ((p->fwd_n || p->cond || pl) && !stored)) { free(o); rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
    o[3] = nb;
    free(w); *wp = o; *np = m;
    rc = 1;
    (void)any_blk;
out:
    free(istype); free(ck); free(varblk); free(dset); free(dbind); free(typeof_); free(cx); free(crow); free(cbool); free(cval); free(iscon);
    free(ptsc); free(ptpe); free(siimg); free(ldblk); free(vartex); free(ldtex);
    free(vloc); free(vcmp); free(pullv); free(pullc);   // [5.15д]
    return rc;
}

// ---------------------------------------------------------------- the merged writer modules
#include "hle_etr_vkn_mflag_frag.inc"
#include "hle_etr_vkn_mflag_id_frag.inc"   // [5.20 V0 1.12] DM_VK_NATIVE_VISBUF=3: the same writers + the id output (kinds 3..5)
size_t etr_vkn_mrg_flag_spv(int kind, uint32_t set, uint32_t loc, uint32_t *out, size_t cap) {
    static const struct { const uint32_t *w; size_t n; } k_src[6] = {{k_mflag0, sizeof k_mflag0 / 4}, {k_mflag1, sizeof k_mflag1 / 4}, {k_mflag2, sizeof k_mflag2 / 4},
                                                                     {k_mflag_id0, sizeof k_mflag_id0 / 4}, {k_mflag_id1, sizeof k_mflag_id1 / 4}, {k_mflag_id2, sizeof k_mflag_id2 / 4}};
    if (kind < 0 || kind > 5 || !out || cap < k_src[kind].n) return 0;
    const size_t n = k_src[kind].n; memcpy(out, k_src[kind].w, n * 4);
    uint32_t ov[4], nov = 0;   // [5.20 V0] the output variables (the id): their Location stays 0
    for (size_t i = 5; i < n;) {
        const uint32_t op = out[i] & 0xffff, wc = out[i] >> 16; if (!wc) break;
        if (op == 59 && wc >= 4 && out[i + 3] == 3 && nov < 4) ov[nov++] = out[i + 2];
        i += wc;
    }
    for (size_t i = 5; i < n;) {   // OpDecorate %v DescriptorSet n -> set; OpDecorate %v Location 0 -> loc (the one input)
        const uint32_t op = out[i] & 0xffff, wc = out[i] >> 16; if (!wc) break;
        if (op == 71 && wc == 4 && out[i + 2] == 34) out[i + 3] = set;
        if (op == 71 && wc == 4 && out[i + 2] == 30) { int o = 0; for (uint32_t k = 0; k < nov; k++) o |= ov[k] == out[i + 1]; if (!o) out[i + 3] = loc; }
        i += wc;
    }
    return n;
}
