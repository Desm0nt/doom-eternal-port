// [ETERNAL route B] Package 3.7 (docs/NATIVE_PLAN_2026-11-25.md stage 3 table row 3.7, plan 3.3 p.4): the SPIR-V half of "the 16 bytes per
// draw as push constants". main = main.raw of update v983040.
//
// What the engine does [bin]: every draw wrapper (W_Draw_A 0x328ae08, W_Draw_B 0x328b48c / 0x328b4a8, W_Draw_C 0x328b864 / 0x328b880,
// W_DrawInd 0x328bb50 / 0x328bb6c, W_DrawInd2 0x328bd30) writes a 16-byte header (a u16 sub-draw number + 14 bytes of the draw record) to
// ctx+0x118 and calls UpdateUniformBuffer(cb, [ctx+0x498], [ctx+0x4a0], 0, 16, ctx+0x118): offset 0, 16 bytes, into the buffer of the
// vertex stage's uniform slot 8. W_UBOtab binds that same buffer to slot 8 of the vertex, fragment and geometry stages (0x328c070,
// 0x328c098, 0x328c0c0: one descriptor, three stores). The buffer is large (fast30 С4/1: every update has bufsz > 4096, "big" 40.6 M of
// 40.6 M): the header is its first row, the rest is engine data that shaders index dynamically (row = (r + 16) >> 4 and so on).
//
// What the pack does [the whole pack, shaders-live65k, 3552 graphics bundles]: block 8 is the translator's constant buffer
// `{ vec4 data[4096]; }` (one struct type shared by every constant buffer of the module), read only through OpAccessChain V %0 %row %comp
// (3 indices, pointer to float) and OpLoad: 539 vertex bundles (479 read only row 0 as a constant, 60 also a dynamic row), 778 fragment
// bundles (334 / 444), no geometry or tessellation bundle; no constant row other than 0; no push constants anywhere; SPIR-V 1.3.
//
// The rewrite (per stage, after the rest of the graphics chain, so it sees the final form):
//   - a push-constant block P { vec4 } at byte `pc_offset` (Block, member Offset), its pointer types and variable are added;
//   - V[0][0][c] (row 0 constant) -> P[0][c]: the load reads the push constants;
//   - a load through V[0][i][c] with a dynamic row i -> P[0][c] when i == 0, else the block (OpIEqual + OpSelect; both loads are made, the
//     block's is harmless): the engine's UpdateUniformBuffer writes only row 0, so every other row of the block is the game's memory as is,
//     and the draw binds the block to that memory itself - no copy (plan 3.3 p.4: "only the per-draw part moves");
//   - a block left without readers loses its variable, name and decorations (nothing of it is statically used; its binding leaves the set
//     layout in hle_etr_vkn_draw.c).
// Anything else (another use of the variable, a chain of another shape, a load of another type, another storage class, SPIR-V 1.4+ where
// the entry point would have to list the new variable, a module that already has push constants) refuses the stage, which keeps the
// block and today's ring copy (counted by reason). Pure C, no Vulkan: the host test runs it on the whole pack and through spirv-val.
#include "hle_etr_vkn_pc16.h"
#include <stdlib.h>
#include <string.h>

static const char *const k_why[ETR_PC16_W_N] = {"-", "malformed", "SPIR-V 1.4+", "two variables at the binding", "block type", "other use of the block",
                                               "access chain shape", "chain used other than by a float load", "push constants already",
                                               "stage without a push range"};
const char *etr_vkn_pc16_why(int why) { return why >= 0 && why < ETR_PC16_W_N ? k_why[why] : "?"; }

// 1 = `id` appears in an id operand of the instruction at p (literal operands of the opcodes that have them are skipped; anything not
// listed counts every word as an id: a false hit only refuses the stage)
static int mentions(const uint32_t *p, uint32_t id) {
    const uint32_t wc = p[0] >> 16, op = p[0] & 0xffff;
    const uint32_t *a = p + 1; const uint32_t na = wc - 1;
    uint32_t lo = 0, hi = na;   // [lo, hi) of the operands that are ids
    switch (op) {
        case 2: case 3: case 4: case 7: case 8: case 10: case 11: case 14: case 17: case 330: case 317: case 0: return 0;
        case 5: case 6: case 16: case 71: case 72: case 247: hi = na ? 1 : 0; break;            // target id, then literals
        case 43: case 50: case 21: case 22: return 0;                                         // constants / int / float types: result + literals (result is a fresh id)
        case 23: case 24: hi = na > 2 ? 2 : na; break;                                         // vector / matrix: result, type, count
        case 25: hi = na > 2 ? 2 : na; break;                                                  // image: result, sampled type, literals
        case 32: if (na >= 3) return a[0] == id || a[2] == id; return 0;                       // pointer: result, storage class, type
        case 59: if (na >= 3) return a[0] == id || a[1] == id || (na > 3 && a[3] == id); return 0;   // variable: type, result, storage, init
        case 54: if (na >= 4) return a[0] == id || a[1] == id || a[3] == id; return 0;         // function: type, result, control, function type
        case 61: hi = na > 3 ? 3 : na; break;                                                  // load: type, result, pointer, memory operands
        case 62: case 63: hi = na > 2 ? 2 : na; break;                                         // store / copy memory: two ids, memory operands
        case 79: hi = na > 4 ? 4 : na; break;                                                  // vector shuffle: type, result, two vectors, literals
        case 81: hi = na > 3 ? 3 : na; break;                                                  // composite extract
        case 82: hi = na > 4 ? 4 : na; break;                                                  // composite insert
        case 246: hi = na > 2 ? 2 : na; break;                                                 // loop merge
        case 250: hi = na > 3 ? 3 : na; break;                                                 // branch conditional: weights
        case 12:                                                                               // ext inst: type, result, set, instruction literal, ids
            for (uint32_t k = 0; k < na; k++) if (k != 3 && a[k] == id) return 1;
            return 0;
        case 251:                                                                              // switch: selector, default, (literal, label) pairs
            for (uint32_t k = 0; k < na; k++) if ((k < 2 || (k & 1)) && a[k] == id) return 1;
            return 0;
        case 15: {                                                                             // entry point: model, function, name, interface
            if (na >= 2 && a[1] == id) return 1;
            uint32_t k = 2; while (k < na) { const uint32_t x = a[k++]; if (!(x & 0xff000000u) || !(x & 0xff0000u) || !(x & 0xff00u) || !(x & 0xffu)) break; }
            for (; k < na; k++) if (a[k] == id) return 1;
            return 0;
        }
        default: break;
    }
    for (uint32_t k = lo; k < hi; k++) if (a[k] == id) return 1;
    return 0;
}

static int refuse(etr_vkn_pc16_res *r, int why) { r->why = why; return -1; }

int etr_vkn_pc16_rewrite(uint32_t **wp, size_t *np, uint32_t binding, uint32_t pc_offset, etr_vkn_pc16_res *res) {
    etr_vkn_pc16_res dummy; if (!res) res = &dummy;
    memset(res, 0, sizeof *res);
    if (!wp || !*wp || !np) return refuse(res, ETR_PC16_W_MALFORMED);
    uint32_t *w = *wp; const size_t n = *np;
    if (n < 5 || w[0] != 0x07230203u) return refuse(res, ETR_PC16_W_MALFORMED);
    const uint32_t bound = w[3];
    if (bound < 2 || bound > (1u << 22) - 64) return refuse(res, ETR_PC16_W_MALFORMED);
    for (size_t i = 5; i < n;) { const uint32_t wc = w[i] >> 16; if (!wc || i + wc > n) return refuse(res, ETR_PC16_W_MALFORMED); i += wc; }
    // 1. the variable: Binding = binding, a Uniform OpVariable (a binding of another kind: not ours to touch)
    uint32_t var = 0; size_t at_var = 0; int nvar = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        if ((w[i] & 0xffff) != 71 || (w[i] >> 16) != 4 || w[i + 2] != 33 || w[i + 3] != binding) continue;
        const uint32_t id = w[i + 1];
        for (size_t j = 5; j < n; j += w[j] >> 16)
            if ((w[j] & 0xffff) == 59 && (w[j] >> 16) >= 4 && w[j + 2] == id && w[j + 3] == 2) { if (var != id) nvar++; var = id; at_var = j; }
    }
    if (!var) return 0;
    if (nvar > 1) return refuse(res, ETR_PC16_W_MANYVAR);
    if (w[1] > 0x10300) return refuse(res, ETR_PC16_W_VERSION);   // (1.4+: the entry point lists every global variable it uses)
    // 2. its type: pointer Uniform -> struct { array<vec4 of float32, N> }
    const uint32_t ptr = w[at_var + 1];
    uint32_t S = 0, A = 0, V4 = 0, F = 0, Fw = 0, F4 = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 32 && wc == 4 && w[i + 1] == ptr && w[i + 2] == 2) S = w[i + 3];
        if (op == 59 && wc >= 4 && w[i + 3] == 9) return refuse(res, ETR_PC16_W_PUSHEXISTS);
    }
    for (size_t i = 5; i < n && S; i += w[i] >> 16) if ((w[i] & 0xffff) == 30 && w[i + 1] == S) { if ((w[i] >> 16) != 3) return refuse(res, ETR_PC16_W_TYPE); A = w[i + 2]; }
    for (size_t i = 5; i < n && A; i += w[i] >> 16) if ((w[i] & 0xffff) == 28 && (w[i] >> 16) == 4 && w[i + 1] == A) V4 = w[i + 2];
    for (size_t i = 5; i < n && V4; i += w[i] >> 16) if ((w[i] & 0xffff) == 23 && (w[i] >> 16) == 4 && w[i + 1] == V4) { F = w[i + 2]; F4 = w[i + 3]; }
    for (size_t i = 5; i < n && F; i += w[i] >> 16) if ((w[i] & 0xffff) == 22 && (w[i] >> 16) >= 3 && w[i + 1] == F) Fw = w[i + 2];
    if (!S || !A || !V4 || !F || F4 != 4 || Fw != 32) return refuse(res, ETR_PC16_W_TYPE);
    // existing types to reuse: OpTypeBool, OpTypePointer PushConstant %F; the 32-bit int constants of value 0 (the member index)
    uint32_t tbool = 0, pf = 0;
    uint8_t *zero32 = calloc(bound, 1), *chainof = calloc(bound, 1), *ptr_uf = calloc(bound, 1), *int32 = calloc(bound, 1);
    if (!zero32 || !chainof || !ptr_uf || !int32) { free(zero32); free(chainof); free(ptr_uf); free(int32); return refuse(res, ETR_PC16_W_MALFORMED); }
    int rc = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 20 && wc == 2) tbool = w[i + 1];
        if (op == 32 && wc == 4 && w[i + 2] == 9 && w[i + 3] == F) pf = w[i + 1];
        if (op == 32 && wc == 4 && w[i + 2] == 2 && w[i + 3] == F && w[i + 1] < bound) ptr_uf[w[i + 1]] = 1;
        if (op == 21 && wc == 4 && w[i + 2] == 32 && w[i + 1] < bound) int32[w[i + 1]] = 1;
        if (op == 43 && wc == 4 && w[i + 3] == 0 && w[i + 1] < bound && int32[w[i + 1]] && w[i + 2] < bound) zero32[w[i + 2]] = 1;
    }
    // 3. the uses: the variable only as the base of 3-index chains (member 0 constant) to a Uniform float; each chain only loaded as F
    uint32_t nchain = 0, ndyn_loads = 0, nkeep = 0;
    for (size_t i = 5; i < n && !rc; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if (op == 59 && w[i + 2] == var) continue;
        if ((op == 5 || op == 71) && w[i + 1] == var) continue;
        if ((op == 65 || op == 66) && wc >= 4 && w[i + 3] == var) {
            if (wc != 7 || w[i + 2] >= bound || w[i + 1] >= bound || !ptr_uf[w[i + 1]] || w[i + 4] >= bound || !zero32[w[i + 4]] || w[i + 5] >= bound || w[i + 6] >= bound) { rc = refuse(res, ETR_PC16_W_CHAIN); break; }
            chainof[w[i + 2]] = zero32[w[i + 5]] ? 1 : 2;   // 1 row 0, 2 any other row (dynamic, or a constant other than 0)
            nchain++;
            continue;
        }
        if (mentions(w + i, var)) { rc = refuse(res, ETR_PC16_W_USE); break; }
    }
    // constant rows other than 0: kept on the block, no select (row 0 never reaches them)
    uint8_t *cconst = rc ? NULL : calloc(bound, 1);
    if (!rc && !cconst) rc = refuse(res, ETR_PC16_W_MALFORMED);
    if (!rc) for (size_t i = 5; i < n; i += w[i] >> 16)   // 1 = a constant other than 0, 2 = a 0 of another type (row 0 all the same: refused)
        if ((w[i] & 0xffff) == 43 && (w[i] >> 16) >= 4 && w[i + 2] < bound) { int z = 1; for (uint32_t k = 3; k < (w[i] >> 16); k++) z &= w[i + k] == 0; cconst[w[i + 2]] = z ? 2 : 1; }
    for (size_t i = 5; i < n && !rc; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        if ((op == 65 || op == 66) && wc == 7 && w[i + 3] == var) {
            if (chainof[w[i + 2]] == 2 && cconst[w[i + 5]] == 2) { rc = refuse(res, ETR_PC16_W_CHAIN); break; }
            if (chainof[w[i + 2]] == 2 && cconst[w[i + 5]] == 1) { chainof[w[i + 2]] = 3; nkeep++; }
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && chainof[w[i + 3]]) {
            if (w[i + 1] != F) { rc = refuse(res, ETR_PC16_W_LOADUSE); break; }
            if (chainof[w[i + 3]] == 2) ndyn_loads++;
            for (uint32_t k = 4; k < wc; k++) if (w[i + k] < bound && chainof[w[i + k]]) { rc = refuse(res, ETR_PC16_W_LOADUSE); break; }   // (an id operand of the memory operands)
            continue;
        }
        if (op == 59 || op == 43 || op == 50 || op == 21 || op == 22 || op == 5 || op == 6 || op == 71 || op == 72) continue;   // (definitions / literals: no chain result there)
        if (wc >= 3) for (uint32_t k = 1; k < wc; k++) {
            const uint32_t x = w[i + k];
            if (x < bound && chainof[x] && mentions(w + i, x)) {
                // a chain's own result id at the result position is its definition (handled above); anything else is another use
                rc = refuse(res, ETR_PC16_W_LOADUSE); break;
            }
        }
    }
    free(cconst);
    if (rc) { free(zero32); free(chainof); free(ptr_uf); free(int32); return rc; }
    if (!nchain) { free(zero32); free(chainof); free(ptr_uf); free(int32); return 0; }   // declared, never read
    const int keep_var = ndyn_loads > 0 || nkeep > 0;
    // 4. the new ids
    uint32_t nb = bound;
    const uint32_t Spc = nb++, Ppc = nb++, Vpc = nb++;
    const int new_pf = !pf, new_bool = ndyn_loads && !tbool;
    if (new_pf) pf = nb++;
    if (new_bool) tbool = nb++;
    // the member index of the new chains: any 32-bit int constant 0 of the module (the old chains' member index is one)
    uint32_t zero = 0; for (uint32_t id = 1; id < bound && !zero; id++) if (zero32[id]) zero = id;
    free(zero32); free(ptr_uf); free(int32);
    const size_t cap = n + 64 + (size_t)ndyn_loads * 40;
    uint32_t *o = malloc(cap * 4);
    if (!o) { free(chainof); return refuse(res, ETR_PC16_W_MALFORMED); }
    memcpy(o, w, 5 * 4);
    size_t m = 5; int deco_done = 0, types_done = 0;
    // the chain operands of each chain result (for the selects): row and component id
    uint32_t *crow = calloc(bound, 4), *ccomp = calloc(bound, 4);
    if (!crow || !ccomp) { free(crow); free(ccomp); free(chainof); free(o); return refuse(res, ETR_PC16_W_MALFORMED); }
    for (size_t i = 5; i < n; i += w[i] >> 16) if (((w[i] & 0xffff) == 65 || (w[i] & 0xffff) == 66) && (w[i] >> 16) == 7 && w[i + 3] == var) { crow[w[i + 2]] = w[i + 5]; ccomp[w[i + 2]] = w[i + 6]; }
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t op = w[i] & 0xffff, wc = w[i] >> 16;
        int drop = 0;
        if (!keep_var && (op == 5 || op == 71) && w[i + 1] == var) drop = 1;
        if (!keep_var && op == 59 && w[i + 2] == var) drop = 1;
        const int is_binding_deco = op == 71 && wc == 4 && w[i + 1] == var && w[i + 2] == 33;
        if ((op == 65 || op == 66) && wc == 7 && w[i + 3] == var && chainof[w[i + 2]] == 1) {   // row 0: the push-constant chain
            o[m++] = 6u << 16 | 65; o[m++] = pf; o[m++] = w[i + 2]; o[m++] = Vpc; o[m++] = zero; o[m++] = w[i + 6];
            res->moved++;
            continue;
        }
        if (op == 61 && wc >= 4 && w[i + 3] < bound && chainof[w[i + 3]] == 2) {   // a load of a dynamic row: select(row == 0, P[c], V[row][c])
            const uint32_t L = w[i + 2], R = w[i + 3], Q = nb++, Pv = nb++, U = nb++, Z = nb++;
            o[m++] = 6u << 16 | 65; o[m++] = pf; o[m++] = Q; o[m++] = Vpc; o[m++] = zero; o[m++] = ccomp[R];
            o[m++] = 4u << 16 | 61; o[m++] = F; o[m++] = Pv; o[m++] = Q;
            o[m++] = wc << 16 | 61; o[m++] = F; o[m++] = U; o[m++] = R; for (uint32_t k = 4; k < wc; k++) o[m++] = w[i + k];
            o[m++] = 5u << 16 | 170; o[m++] = tbool; o[m++] = Z; o[m++] = crow[R]; o[m++] = zero;
            o[m++] = 6u << 16 | 169; o[m++] = F; o[m++] = L; o[m++] = Z; o[m++] = Pv; o[m++] = U;
            res->selects++;
            continue;
        }
        if (!drop) { memcpy(o + m, w + i, wc * 4); m += wc; }
        if (is_binding_deco && !deco_done) {   // (the annotation section: the new block's decorations)
            o[m++] = 3u << 16 | 71; o[m++] = Spc; o[m++] = 2;                     // Block
            o[m++] = 5u << 16 | 72; o[m++] = Spc; o[m++] = 0; o[m++] = 35; o[m++] = pc_offset;   // member 0 Offset
            deco_done = 1;
        }
        if (op == 59 && w[i + 2] == var && !types_done) {   // (the global section, after the block's variable: its types are declared)
            if (new_bool) { o[m++] = 2u << 16 | 20; o[m++] = tbool; }
            o[m++] = 3u << 16 | 30; o[m++] = Spc; o[m++] = V4;                    // OpTypeStruct { vec4 }
            o[m++] = 4u << 16 | 32; o[m++] = Ppc; o[m++] = 9; o[m++] = Spc;      // OpTypePointer PushConstant
            if (new_pf) { o[m++] = 4u << 16 | 32; o[m++] = pf; o[m++] = 9; o[m++] = F; }
            o[m++] = 4u << 16 | 59; o[m++] = Ppc; o[m++] = Vpc; o[m++] = 9;      // OpVariable PushConstant
            types_done = 1;
        }
    }
    free(crow); free(ccomp);
    for (size_t i = 5; i < n; i += w[i] >> 16) if (((w[i] & 0xffff) == 65 || (w[i] & 0xffff) == 66) && (w[i] >> 16) == 7 && w[i + 3] == var && chainof[w[i + 2]] == 3) res->kept++;
    free(chainof);
    if (!deco_done || !types_done || m > cap) { free(o); return refuse(res, ETR_PC16_W_MALFORMED); }
    o[3] = nb;
    res->ubo_left = keep_var;
    free(w); *wp = o; *np = m;
    return 1;
}
