// [ETERNAL route B] Package 3.6б: the SPIR-V rewrite of a merged run's stages - the rules in hle_etr_vkn_mrg_spv.h. Pure C, no Vulkan.
#include "hle_etr_vkn_mrg_spv.h"
#include <stdlib.h>
#include <string.h>

static const char *const k_why[ETR_MRG_W_N] = {"-", "malformed", "SPIR-V 1.4+", "entry point", "types", "other use of a block / chain",
                                              "access chain shape", "chain used other than by a float load", "row not a 32-bit integer", "plan"};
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
    if (p->fwd_n && (p->in_first > 1 || p->in_first + p->in_n < 1 + p->fwd_n)) return refuse(res, ETR_MRG_W_PLAN);
    if (p->vid && (p->stage != 0 || p->vid_vec < p->in_first || p->vid_vec >= p->in_first + p->in_n || p->vid_comp > 3)) return refuse(res, ETR_MRG_W_PLAN);
    uint32_t *w = *wp; const size_t n = *np; const uint32_t bound = w[3];
    if (w[1] > 0x10300) return refuse(res, ETR_MRG_W_VERSION);   // (1.4+: the entry point lists every global it uses)
    // 1. the facts: entry point, types, decorations, variables
    size_t ep_at = 0; int nep = 0; uint32_t ep_fn = 0, tf = 0, tu = 0, tuv4 = 0, tbool = 0;
    uint8_t *istype = calloc(bound, 1), *ck = calloc(bound, 1), *varblk = calloc(bound, 1);   // varblk: 1 + block index; ck: chain kind
    uint32_t *dset = malloc(bound * 4), *dbind = malloc(bound * 4), *typeof_ = calloc(bound, 4), *cx = calloc(bound, 4), *crow = calloc(bound, 4), *cbool = calloc(bound, 4);
    int rc = 0;
    if (!istype || !ck || !varblk || !dset || !dbind || !typeof_ || !cx || !crow || !cbool) { rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
    memset(dset, 0xff, bound * 4); memset(dbind, 0xff, bound * 4);
    uint32_t vpc = 0, vvi = 0; int npc = 0;
    size_t fn_at = 0, deco_at = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 54 && !fn_at) fn_at = i;
        if (!fn_at && !deco_at && !is_prologue(op)) deco_at = i;
        if (op == 15 && wc >= 3) { nep++; ep_at = i; ep_fn = w[i + 2]; if (w[i + 1] != (p->stage == 0 ? 0u : 4u)) { rc = refuse(res, ETR_MRG_W_ENTRY); goto out; } }
        if (is_type_op(op) && wc >= 2 && w[i + 1] < bound) {
            istype[w[i + 1]] = 1;
            if (op == 22 && wc == 3 && w[i + 2] == 32 && !tf) tf = w[i + 1];
            if (op == 21 && wc == 4 && w[i + 2] == 32 && w[i + 3] == 0) tu = w[i + 1];
            if (op == 23 && wc == 4 && tu && w[i + 2] == tu && w[i + 3] == 4) tuv4 = w[i + 1];
            if (op == 20 && wc == 2) tbool = w[i + 1];
            continue;
        }
        if (op == 71 && wc >= 4 && w[i + 1] < bound) { if (w[i + 2] == 34) dset[w[i + 1]] = w[i + 3]; if (w[i + 2] == 33) dbind[w[i + 1]] = w[i + 3]; if (w[i + 2] == 11 && w[i + 3] == 42) vvi = w[i + 1]; continue; }
        if (op == 5 || op == 6 || is_anno(op) || op == 15 || op == 16) continue;
        if (wc >= 3 && w[i + 1] < bound && istype[w[i + 1]] && w[i + 2] < bound) typeof_[w[i + 2]] = w[i + 1];
        if (op == 59 && wc >= 4 && w[i + 3] == 9 && w[i + 2] < bound) { if (vpc != w[i + 2]) npc++; vpc = w[i + 2]; }
    }
    if (nep != 1 || !fn_at) { rc = refuse(res, ETR_MRG_W_ENTRY); goto out; }
    if (npc > 1) { rc = refuse(res, ETR_MRG_W_USE); goto out; }
    if (!deco_at) deco_at = fn_at;
    int any_blk = 0;
    for (size_t i = 5; i < fn_at; i += w[i] >> 16) {   // the planned blocks: Uniform variables at (set, binding)
        if ((w[i] & 0xffff) != 59 || (w[i] >> 16) < 4 || w[i + 3] != 2 || w[i + 2] >= bound) continue;
        const uint32_t v = w[i + 2];
        for (uint32_t k = 0; k < p->nblk; k++) if (dset[v] == p->blk[k].set && dbind[v] == p->blk[k].binding) { if (varblk[v]) { rc = refuse(res, ETR_MRG_W_USE); goto out; } varblk[v] = (uint8_t)(k + 1); any_blk = 1; }
    }
    // 2. the uses: the push-constant block only through 2-index chains, a planned block only through 3-index chains; chains only loaded as float
    for (size_t i = fn_at; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if ((op == 65 || op == 66) && wc >= 4 && w[i + 3] < bound && ((vpc && w[i + 3] == vpc) || varblk[w[i + 3]])) {
            const uint32_t r = w[i + 2]; if (r >= bound) { rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
            if (w[i + 3] == vpc) { if (wc != 6) { rc = refuse(res, ETR_MRG_W_CHAIN); goto out; } ck[r] = CK_PC; cx[r] = w[i + 5]; }
            else {
                if (wc != 7) { rc = refuse(res, ETR_MRG_W_CHAIN); goto out; }
                const uint32_t row = w[i + 5], rt = row < bound ? typeof_[row] : 0;
                int ok = 0; for (size_t j = 5; j < fn_at && !ok; j += w[j] >> 16) if ((w[j] & 0xffff) == 21 && w[j + 1] == rt && w[j + 2] == 32) ok = 1;
                if (!ok) { rc = refuse(res, ETR_MRG_W_ROWTYPE); goto out; }
                ck[r] = CK_BLK; cx[r] = varblk[w[i + 3]] - 1u; crow[r] = row; res->blk_chains++;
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
        for (uint32_t k = 1; k < wc; k++) { const uint32_t x = w[i + k]; if (x < bound && (varblk[x] || (vpc && x == vpc)) && mentions(w + i, x)) { rc = refuse(res, ETR_MRG_W_USE); goto out; } }
    }
    if (!res->pc_loads && !res->blk_loads && !p->fwd_n && !res->vid_loads) { rc = 0; goto out; }   // nothing of the plan here
    if ((res->pc_loads && (p->pc_vec < p->in_first || p->pc_vec >= p->in_first + p->in_n))) { rc = refuse(res, ETR_MRG_W_PLAN); goto out; }
    if (!tf && res->blk_loads) { rc = refuse(res, ETR_MRG_W_TYPE); goto out; }
    // 3. the new ids
    uint32_t nb = bound;
    const int new_u = !tu, new_uv4 = !tuv4, new_bool = res->blk_loads && !tbool;
    if (new_u) tu = nb++;
    if (new_uv4) tuv4 = nb++;
    if (new_bool) tbool = nb++;
    const uint32_t p_in_uv4 = nb++, p_in_u = nb++, p_out_uv4 = p->fwd_n ? nb++ : 0;
    uint32_t c_comp[4]; for (int k = 0; k < 4; k++) c_comp[k] = nb++;
    const uint32_t c_ffff = nb++, c_16 = nb++, f_zero = tf ? nb++ : 0;
    uint32_t in_id[ETR_MRG_VECS], out_id[ETR_MRG_VECS];
    for (uint32_t k = 0; k < p->in_n; k++) in_id[k] = nb++;
    for (uint32_t k = 0; k < p->fwd_n; k++) out_id[k] = nb++;
    const size_t cap = n + 128 + (size_t)(p->in_n + p->fwd_n) * 16 + (size_t)res->pc_loads * 12 + (size_t)res->blk_chains * 32 + (size_t)res->blk_loads * 12 + (size_t)res->vid_loads * 16;
    uint32_t *o = malloc(cap * 4);
    if (!o) { rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
    memcpy(o, w, 5 * 4);
    size_t m = 5; int in_entry = 0, labelled = 0, stored = 0;
#define E(x) (o[m++] = (x))
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (i == deco_at) {   // our decorations (the end of the annotations)
            for (uint32_t k = 0; k < p->in_n; k++) { E(4u << 16 | 71); E(in_id[k]); E(30); E(p->in_loc[k]); if (p->stage == 4) { E(3u << 16 | 71); E(in_id[k]); E(14); } }
            for (uint32_t k = 0; k < p->fwd_n; k++) { E(4u << 16 | 71); E(out_id[k]); E(30); E(p->fwd_loc[k]); E(3u << 16 | 71); E(out_id[k]); E(14); }
        }
        if (i == fn_at) {   // our types, constants and variables (the end of the globals)
            if (new_u) { E(4u << 16 | 21); E(tu); E(32); E(0); }
            if (new_uv4) { E(4u << 16 | 23); E(tuv4); E(tu); E(4); }
            if (new_bool) { E(2u << 16 | 20); E(tbool); }
            E(4u << 16 | 32); E(p_in_uv4); E(1); E(tuv4);
            E(4u << 16 | 32); E(p_in_u); E(1); E(tu);
            if (p_out_uv4) { E(4u << 16 | 32); E(p_out_uv4); E(3); E(tuv4); }
            for (int k = 0; k < 4; k++) { E(4u << 16 | 43); E(tu); E(c_comp[k]); E((uint32_t)k); }
            E(4u << 16 | 43); E(tu); E(c_ffff); E(0xffffu); E(4u << 16 | 43); E(tu); E(c_16); E(16);
            if (f_zero) { E(4u << 16 | 43); E(tf); E(f_zero); E(0); }
            for (uint32_t k = 0; k < p->in_n; k++) { E(4u << 16 | 59); E(p_in_uv4); E(in_id[k]); E(1); }
            for (uint32_t k = 0; k < p->fwd_n; k++) { E(4u << 16 | 59); E(p_out_uv4); E(out_id[k]); E(3); }
        }
        if (i == ep_at) {   // the interface grows by our variables
            E((wc + p->in_n + p->fwd_n) << 16 | 15); for (uint32_t k = 1; k < wc; k++) E(w[i + k]);
            for (uint32_t k = 0; k < p->in_n; k++) E(in_id[k]);
            for (uint32_t k = 0; k < p->fwd_n; k++) E(out_id[k]);
            continue;
        }
        if (op == 54 && wc >= 5) in_entry = w[i + 2] == ep_fn;
        if (in_entry && p->fwd_n && !stored && labelled && op != 59 && op != 8 && op != 317) {   // the forwarded vectors, first thing of the entry point
            for (uint32_t k = 0; k < p->fwd_n; k++) {
                const uint32_t t = nb++;
                E(4u << 16 | 61); E(tuv4); E(t); E(in_id[1 + k - p->in_first]);
                E(3u << 16 | 62); E(out_id[k]); E(t);
                res->fwd++;
            }
            stored = 1;
        }
        if (in_entry && op == 248) labelled = 1;
        if (op == 56) in_entry = 0;
        if ((op == 65 || op == 66) && wc >= 6 && w[i + 2] < bound && ck[w[i + 2]] == CK_PC && w[i + 3] == vpc) continue;   // (made again at each load)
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
        if (op == 61 && wc >= 4 && w[i + 3] < bound && ck[w[i + 3]] == CK_PC) {   // bitcast(record[pc_vec][c])
            const uint32_t X2 = nb++, T = nb++;
            E(5u << 16 | 65); E(p_in_u); E(X2); E(in_id[p->pc_vec - p->in_first]); E(cx[w[i + 3]]);
            E(4u << 16 | 61); E(tu); E(T); E(X2);
            E(4u << 16 | 124); E(tf); E(w[i + 2]); E(T);
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && ck[w[i + 3]] == CK_BLK) {   // select(row < range, load, 0)
            const uint32_t U = nb++;
            E(wc << 16 | 61); E(tf); E(U); for (uint32_t k = 3; k < wc; k++) E(w[i + k]);
            E(6u << 16 | 169); E(tf); E(w[i + 2]); E(cbool[w[i + 3]]); E(U); E(f_zero);
            continue;
        }
        memcpy(o + m, w + i, wc * 4); m += wc;
    }
#undef E
    if (m > cap || (p->fwd_n && !stored)) { free(o); rc = refuse(res, ETR_MRG_W_MALFORMED); goto out; }
    o[3] = nb;
    free(w); *wp = o; *np = m;
    rc = 1;
    (void)any_blk;
out:
    free(istype); free(ck); free(varblk); free(dset); free(dbind); free(typeof_); free(cx); free(crow); free(cbool);
    return rc;
}

// ---------------------------------------------------------------- the merged writer modules
#include "hle_etr_vkn_mflag_frag.inc"
size_t etr_vkn_mrg_flag_spv(int kind, uint32_t set, uint32_t loc, uint32_t *out, size_t cap) {
    static const struct { const uint32_t *w; size_t n; } k_src[3] = {{k_mflag0, sizeof k_mflag0 / 4}, {k_mflag1, sizeof k_mflag1 / 4}, {k_mflag2, sizeof k_mflag2 / 4}};
    if (kind < 0 || kind > 2 || !out || cap < k_src[kind].n) return 0;
    const size_t n = k_src[kind].n; memcpy(out, k_src[kind].w, n * 4);
    for (size_t i = 5; i < n;) {   // OpDecorate %v DescriptorSet n -> set; OpDecorate %v Location 0 -> loc (the one input)
        const uint32_t op = out[i] & 0xffff, wc = out[i] >> 16; if (!wc) break;
        if (op == 71 && wc == 4 && out[i + 2] == 34) out[i + 3] = set;
        if (op == 71 && wc == 4 && out[i + 2] == 30) out[i + 3] = loc;
        i += wc;
    }
    return n;
}
