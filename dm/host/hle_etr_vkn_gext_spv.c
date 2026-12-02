// [ETERNAL route B, roadmap 7.1 / 7.2 3.12] Modules without ImageGatherExtended: what and why - hle_etr_vkn_gext_spv.h.
#include "hle_etr_vkn_gext_spv.h"
#include <stdlib.h>
#include <string.h>

enum { OpCapability = 17, OpTypeVector = 23, OpConstantComposite = 44, OpCompositeConstruct = 80, OpCompositeExtract = 81,
       OpImageGather = 96, OpImageDrefGather = 97, OpImageSparseGather = 314, OpImageSparseDrefGather = 315, CapImageGatherExtended = 25 };
enum { IO_BIAS = 0x1, IO_LOD = 0x2, IO_GRAD = 0x4, IO_CONSTOFFSET = 0x8, IO_OFFSET = 0x10, IO_CONSTOFFSETS = 0x20, IO_SAMPLE = 0x40, IO_MINLOD = 0x80,
       IO_AVAIL = 0x100, IO_VISIBLE = 0x200, IO_NOWORD = 0x400 | 0x800 | 0x1000 | 0x2000, IO_OFFSETS = 0x10000 };
#define OP(x) ((x) & 0xffffu)
#define WC(x) ((x) >> 16)

const char *etr_vkn_gext_why(int why) {
    static const char *const t[ETR_GEXT_W_N] = {"lowered", "not SPIR-V / bad bounds", "a non-constant Offset (needs the image size)",
                                                "ConstOffsets not four constant ivec2", "a sparse gather with ConstOffsets", "image operands not known here",
                                                "no memory"};
    return why >= 0 && why < ETR_GEXT_W_N ? t[why] : "?";
}

// The word index of the image-operands mask of an image instruction (0 = not an image instruction with operands).
static uint32_t mask_at(uint32_t op) {
    switch (op) {
    case 87: case 88: case 91: case 92: case 95: case 98: case 305: case 306: case 309: case 310: case 313: case 320: return 5;
    case 89: case 90: case 93: case 94: case 96: case 97: case 307: case 308: case 311: case 312: case 314: case 315: return 6;
    case 99: return 4;   // OpImageWrite: image, coordinate, texel, mask
    default: return 0;
    }
}
// Operand words of one mask bit (-1 = not known here).
static int bit_words(uint32_t bit) {
    switch (bit) {
    case IO_BIAS: case IO_LOD: case IO_CONSTOFFSET: case IO_OFFSET: case IO_CONSTOFFSETS: case IO_SAMPLE: case IO_MINLOD: case IO_AVAIL: case IO_VISIBLE: return 1;
    case IO_GRAD: return 2;
    case 0x400: case 0x800: case 0x1000: case 0x2000: return 0;
    default: return -1;
    }
}

int etr_vkn_gext_needs(const uint32_t *w, size_t n) {
    if (!w || n < 5 || w[0] != 0x07230203u) return 0;
    for (size_t i = 5; i < n;) {
        const uint32_t c = WC(w[i]), op = OP(w[i]);
        if (!c || i + c > n) return 0;
        if (op == OpCapability && c == 2 && w[i + 1] == CapImageGatherExtended) return 1;
        const uint32_t m = mask_at(op);
        if (m && c > m && (w[i + m] & (IO_OFFSET | IO_CONSTOFFSETS | IO_OFFSETS))) return 1;
        i += c;
    }
    return 0;
}

typedef struct { uint32_t *v; size_t n, cap; int oom; } vec;
static void put(vec *o, uint32_t x) {
    if (o->oom) return;
    if (o->n == o->cap) { const size_t nc = o->cap ? o->cap * 2 : 1024; uint32_t *p = realloc(o->v, nc * 4); if (!p) { o->oom = 1; return; } o->v = p; o->cap = nc; }
    o->v[o->n++] = x;
}
static void put_n(vec *o, const uint32_t *x, size_t k) { for (size_t i = 0; i < k; i++) put(o, x[i]); }

size_t etr_vkn_gext_lower(const uint32_t *w, size_t n, uint32_t **out, etr_vkn_gext_stats *st) {
    etr_vkn_gext_stats s; memset(&s, 0, sizeof s);
    if (out) *out = NULL;
#define DONE(r) do { if (st) *st = s; return (r); } while (0)
#define REFUSE(why_, op_) do { s.why = (why_); s.why_op = (op_); free(o.v); DONE(0); } while (0)
    vec o = {0};
    if (!w || n < 5 || w[0] != 0x07230203u || !out) { s.why = ETR_GEXT_W_SPV; DONE(0); }
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) { s.why = ETR_GEXT_W_SPV; DONE(0); }
    // pass 1: the definitions this needs (vector types, constant composites), the capability, what uses the feature
    uint32_t *def = calloc(bound, sizeof *def);   // word index of the instruction defining an id (vector types, constant composites)
    if (!def) { s.why = ETR_GEXT_W_MEM; DONE(0); }
    for (size_t i = 5; i < n;) {
        const uint32_t c = WC(w[i]), op = OP(w[i]);
        if (!c || i + c > n) { free(def); s.why = ETR_GEXT_W_SPV; DONE(0); }
        if (op == OpCapability && c == 2 && w[i + 1] == CapImageGatherExtended) s.cap = 1;
        else if ((op == OpTypeVector && c == 4) || (op == OpConstantComposite && c >= 3)) { const uint32_t id = op == OpTypeVector ? w[i + 1] : w[i + 2]; if (id < bound) def[id] = (uint32_t)i; }
        const uint32_t m = mask_at(op);
        if (m && c > m) {
            const uint32_t mk = w[i + m];
            if (mk & (IO_OFFSET | IO_OFFSETS)) { free(def); REFUSE(ETR_GEXT_W_OFFSET, op); }
            if (mk & IO_CONSTOFFSETS) {
                if (op == OpImageSparseGather || op == OpImageSparseDrefGather) { free(def); REFUSE(ETR_GEXT_W_SPARSE, op); }
                if (op != OpImageGather && op != OpImageDrefGather) { free(def); REFUSE(ETR_GEXT_W_OPERANDS, op); }   // (only gathers may carry it)
            }
            if (mk & IO_CONSTOFFSET) s.const_one++;
        }
        i += c;
    }
    if (!s.cap) { free(def); DONE(0); }   // (an Offset without the capability is an invalid module: not ours to judge - refused above anyway)
    // pass 2: copy, without the capability, the gathers with ConstOffsets as four
    uint32_t next = bound;
    put_n(&o, w, 5);
    for (size_t i = 5; i < n;) {
        const uint32_t c = WC(w[i]), op = OP(w[i]);
        if (op == OpCapability && c == 2 && w[i + 1] == CapImageGatherExtended) { i += c; continue; }
        if ((op == OpImageGather || op == OpImageDrefGather) && c > 6 && (w[i + 6] & IO_CONSTOFFSETS)) {
            const uint32_t rt = w[i + 1], rid = w[i + 2], mk = w[i + 6];
            if (mk & (IO_CONSTOFFSET | IO_OFFSET)) { free(def); REFUSE(ETR_GEXT_W_OPERANDS, op); }   // (invalid together: refused, not guessed)
            // the operand words by bit, in order
            uint32_t at = 7, cso = 0; int ok = 1;
            for (uint32_t bit = 1; bit && bit <= 0x2000 && ok; bit <<= 1) {
                if (!(mk & bit)) continue;
                const int k = bit_words(bit); if (k < 0) { ok = 0; break; }
                if (bit == IO_CONSTOFFSETS) cso = w[i + at];
                at += (uint32_t)k;
            }
            if (!ok || (mk & ~0x3fffu) || at != c) { free(def); REFUSE(ETR_GEXT_W_OPERANDS, op); }
            // the four offsets: a constant composite of four constant composites (ivec2)
            const uint32_t ai = cso < bound ? def[cso] : 0;
            if (!ai || OP(w[ai]) != OpConstantComposite || WC(w[ai]) != 7) { free(def); REFUSE(ETR_GEXT_W_CONST, op); }
            uint32_t offs[4];
            for (int k = 0; k < 4; k++) {
                const uint32_t e = w[ai + 3 + k], ei = e < bound ? def[e] : 0;
                if (!ei || OP(w[ei]) != OpConstantComposite || WC(w[ei]) != 5) { free(def); REFUSE(ETR_GEXT_W_CONST, op); }
                offs[k] = e;
            }
            // the component type of the result vector
            const uint32_t ti = rt < bound ? def[rt] : 0;
            if (!ti || OP(w[ti]) != OpTypeVector || w[ti + 3] != 4) { free(def); REFUSE(ETR_GEXT_W_CONST, op); }
            const uint32_t ct = w[ti + 2];
            if (next + 8 > (1u << 22)) { free(def); REFUSE(ETR_GEXT_W_MEM, op); }
            uint32_t g[4], e[4];
            for (int k = 0; k < 4; k++) { g[k] = next++; e[k] = next++; }
            const uint32_t nm = (mk & ~(uint32_t)IO_CONSTOFFSETS) | IO_CONSTOFFSET;
            for (int k = 0; k < 4; k++) {
                put(&o, (c << 16) | op);   // the same length: ConstOffsets (1 word) becomes ConstOffset (1 word)
                put(&o, rt); put(&o, g[k]); put(&o, w[i + 3]); put(&o, w[i + 4]); put(&o, w[i + 5]); put(&o, nm);
                // the operands in bit order: the new ConstOffset sits where bit 0x8 goes (before Offset / ConstOffsets / Sample / MinLod ...)
                uint32_t src = 7; int placed = 0;
                for (uint32_t bit = 1; bit && bit <= 0x2000; bit <<= 1) {
                    if (bit == IO_CONSTOFFSET && !placed) { put(&o, offs[k]); placed = 1; }
                    if (!(mk & bit)) continue;
                    const int kw = bit_words(bit);
                    if (bit != IO_CONSTOFFSETS) put_n(&o, w + i + src, (size_t)kw);
                    src += (uint32_t)kw;
                }
                put(&o, (5u << 16) | OpCompositeExtract); put(&o, ct); put(&o, e[k]); put(&o, g[k]); put(&o, 3u);
            }
            put(&o, (7u << 16) | OpCompositeConstruct); put(&o, rt); put(&o, rid); put_n(&o, e, 4);
            s.gathers++;
            i += c; continue;
        }
        put_n(&o, w + i, c);
        i += c;
    }
    free(def);
    if (o.oom) REFUSE(ETR_GEXT_W_MEM, 0);
    o.v[3] = next;
    *out = o.v;
    DONE(o.n);
#undef REFUSE
#undef DONE
}
