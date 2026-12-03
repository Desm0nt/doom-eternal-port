// [nonadreno] bc-astc-gpu: ASTC 4x4 LDR block encoder (one invocation per 4x4 block) of the GPU BC decode path. xbg_bc_astc_encode.comp
// includes this file; the same text compiles as C++ through tests/glsl_shim.h + tests/bc_astc_encode_test.cpp (XBG_HOST), which decodes
// every block it writes with xbg_astc_ref_decode.h and measures it.
//
// Ported from GameNative's Mesa Vulkan wrapper, https://github.com/GameNative/mesa branch wrapper-25 at commit 6bcfbaa701a8,
// src/vulkan/wrapper/wrapper_astc_encode.comp (+ wrapper_astc_tables.h): Mesa, MIT License:
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files
//   (the "Software"), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge,
//   publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so,
//   subject to the following conditions: The above copyright notice and this permission notice shall be included in all copies or
//   substantial portions of the Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED.
// What was kept: the 4x4 path of that shader as it runs for RGBA texels (kind 0): constant block -> void extent; BC2 / BC3 block with
// constant alpha -> "direct" block (the BC colour endpoints as 8-bit RGBA endpoints, the BC indices as 2-bit weights, no search);
// otherwise one partition, full 4x4 weight grid, the single block mode of its class (RGB: mode 595, 5-bit weights; RGBA: mode 594,
// 20-level weights; RGBA with alpha on a second weight plane: mode 1090, 2-bit weights), endpoints from a power-iteration line fit,
// least-squares refit against the quantized weights, the class with the smaller error kept. Same arithmetic, same tables.
// What changed: no buffer_reference (texels / tables / BC blocks come from the includer's xbg_astc_texel / xbg_astc_table / the
// caller's uvec4), no 6x6 / 8x8 grid search (dead for 4x4: every 4x4 class has one full-grid candidate), no luminance kinds, and the
// direct path also takes BC1 blocks in four-colour mode (c0 > c1: opaque, the same 2-bit index meaning as BC2 / BC3).
//
// [bcx 3.12] Kinds (XBG_ASTC_KIND): 0 = the RGBA texels above (BC1 / BC2 / BC3 / BC7); 1 = BC4 (texel .x = R8, .yz = 0, .w = 255):
// LDR luminance (CEM 0), 32 / 16 / 8-level weights, 8-bit endpoints; 2 = BC5 (.x = R8, .yz = 0, .w = G8): LDR luminance + alpha (CEM 4)
// on one weight plane (32 / 20 / 16 levels) or with the second channel on its own plane (4 / 5 / 6 levels; the X / Y of a normal map
// are not correlated), the smaller error kept - the image decodes (L, L, L, A), the view's swizzle gives back (R, 0, 0, 1) / (R, G, 0, 1);
// 3 = unsigned BC6H (texel = the four FP16 bit patterns as floats, A = 1.0): ASTC HDR (xbg_astc_encode_hdr below). Our code (not
// GameNative's): their 4x4 path has no L / LA / HDR classes.
//
// The includer defines, before including this file:
//   vec4 xbg_astc_texel(uint i)   texel i (0..15, row-major) of the block, RGBA 0..255 as floats (kind 3: FP16 bits as floats)
//   uint xbg_astc_table(uint i)   word i of xbg_bc_astc_tables (2569 words)
//   XBG_ASTC_CANDS                 candidates per class of kind 0: 3 (engine default) or 1 (GameNative's), a specialization constant on the GPU
//   XBG_ASTC_KIND                  0..3 (above), specialization constant 1 on the GPU
// and on the host XBG_HOST plus glsl_shim.h with the float types (tests/bc_astc_encode_test.cpp).
#ifndef XBG_BC_ASTC_GLSL
#define XBG_BC_ASTC_GLSL

#ifndef XBG_DONT_UNROLL
#ifdef XBG_HOST
#define XBG_DONT_UNROLL
#else
#extension GL_EXT_control_flow_attributes : require
#define XBG_DONT_UNROLL [[dont_unroll]]
#endif
#endif

// Tables (xbg_bc_astc_tables.h): byte tables packed four to a word.
#define XBG_AT_TRIT_ENC 0u
#define XBG_AT_QUINT_ENC 61u
#define XBG_AT_WUNQ 93u
#define XBG_AT_WQUANT 189u
#define XBG_AT_CUNQ 393u
#define XBG_AT_CQUANT 1481u
uint xbg_at_byte(uint off, uint i) { return (xbg_astc_table(off + (i >> 2u)) >> ((i & 3u) * 8u)) & 255u; }

// ISE range q (0..20 = 2,3,4,5,6,8,10,12,16,20,24,32,40,48,64,80,96,128,160,192,256 levels): levels | bits << 16 | trits << 24 | quints << 28
uint xbg_astc_qr(uint q)
{
    uint r = 65538u;
    if (q == 1u) r = 16777219u; else if (q == 2u) r = 131076u; else if (q == 3u) r = 268435461u; else if (q == 4u) r = 16842758u;
    else if (q == 5u) r = 196616u; else if (q == 6u) r = 268501002u; else if (q == 7u) r = 16908300u; else if (q == 8u) r = 262160u;
    else if (q == 9u) r = 268566548u; else if (q == 10u) r = 16973848u; else if (q == 11u) r = 327712u; else if (q == 12u) r = 268632104u;
    else if (q == 13u) r = 17039408u; else if (q == 14u) r = 393280u; else if (q == 15u) r = 268697680u; else if (q == 16u) r = 17104992u;
    else if (q == 17u) r = 458880u; else if (q == 18u) r = 268763296u; else if (q == 19u) r = 17170624u; else if (q == 20u) r = 524544u;
    return r;
}
uint xbg_qr_bits(uint q) { return (xbg_astc_qr(q) >> 16u) & 255u; }
bool xbg_qr_trits(uint q) { return ((xbg_astc_qr(q) >> 24u) & 15u) != 0u; }
bool xbg_qr_quints(uint q) { return (xbg_astc_qr(q) >> 28u) != 0u; }
uint xbg_ise_size(uint n, uint q)
{
    uint b = xbg_qr_bits(q);
    return n * b + (xbg_qr_trits(q) ? (n * 8u + 4u) / 5u : 0u) + (xbg_qr_quints(q) ? (n * 7u + 2u) / 3u : 0u);
}
uint xbg_wunq(uint q, uint v) { return xbg_at_byte(XBG_AT_WUNQ, q * 32u + v); }
uint xbg_wquant(uint q, uint t) { return xbg_at_byte(XBG_AT_WQUANT, q * 68u + t); }
uint xbg_cunq(uint q, uint v) { return xbg_at_byte(XBG_AT_CUNQ, (q - 4u) * 256u + v); }
uint xbg_cquant(uint q, uint x) { return xbg_at_byte(XBG_AT_CQUANT, (q - 4u) * 256u + x); }

// The block being written (128 bits, bit 0 = bit 0 of word 0).
uint xbg_ob[4];
void xbg_ob_clear() { xbg_ob[0] = 0u; xbg_ob[1] = 0u; xbg_ob[2] = 0u; xbg_ob[3] = 0u; }
void xbg_setbits(uint pos, uint n, uint v)
{
    if (n == 0u)
        return;
    uint word = pos >> 5u, off = pos & 31u;
    xbg_ob[word] |= v << off;
    if (off + n > 32u)
        xbg_ob[word + 1u] |= v >> (32u - off);
}
// n bits of v stored downwards from bit 127 - pos (weights)
void xbg_setrev(uint pos, uint n, uint v)
{
    XBG_DONT_UNROLL for (uint b = 0u; b < n; b++)
        if (((v >> b) & 1u) != 0u)
            xbg_setbits(127u - pos - b, 1u, 1u);
}

// Integer sequence encoding into a temporary bit buffer.
uint xbg_ib[4];
uint xbg_ipos;
uint xbg_ise_vals[64];
void xbg_ibits(uint n, uint v)
{
    if (n == 0u)
        return;
    uint word = xbg_ipos >> 5u, off = xbg_ipos & 31u;
    uint m = v & ((1u << n) - 1u);
    xbg_ib[word] |= m << off;
    if (off + n > 32u)
        xbg_ib[word + 1u] |= m >> (32u - off);
    xbg_ipos += n;
}
void xbg_ise_encode(uint count, uint q)
{
    xbg_ib[0] = 0u; xbg_ib[1] = 0u; xbg_ib[2] = 0u; xbg_ib[3] = 0u;
    xbg_ipos = 0u;
    uint b = xbg_qr_bits(q);
    if (xbg_qr_trits(q)) {
        // five values per group: their low bits interleaved with the 8 bits of the trit block (2, 2, 1, 2, 1)
        XBG_DONT_UNROLL for (uint g = 0u; g < count; g += 5u) {
            uint t[5];
            uint m[5];
            XBG_DONT_UNROLL for (uint j = 0u; j < 5u; j++) {
                t[j] = 0u;
                m[j] = 0u;
                if (g + j < count) {
                    t[j] = xbg_ise_vals[g + j] >> b;
                    m[j] = xbg_ise_vals[g + j] & ((1u << b) - 1u);
                }
            }
            uint T = xbg_at_byte(XBG_AT_TRIT_ENC, t[0] + 3u * t[1] + 9u * t[2] + 27u * t[3] + 81u * t[4]);
            uint ts = 0u;
            XBG_DONT_UNROLL for (uint j = 0u; j < 5u; j++) {
                if (g + j >= count)
                    break;
                uint tb = (j == 2u || j == 4u) ? 1u : 2u;
                xbg_ibits(b, m[j]);
                xbg_ibits(tb, T >> ts);
                ts += tb;
            }
        }
    } else if (xbg_qr_quints(q)) {
        // three values per group: low bits interleaved with the 7 bits of the quint block (3, 2, 2)
        XBG_DONT_UNROLL for (uint g = 0u; g < count; g += 3u) {
            uint qv[3];
            uint m[3];
            XBG_DONT_UNROLL for (uint j = 0u; j < 3u; j++) {
                qv[j] = 0u;
                m[j] = 0u;
                if (g + j < count) {
                    qv[j] = xbg_ise_vals[g + j] >> b;
                    m[j] = xbg_ise_vals[g + j] & ((1u << b) - 1u);
                }
            }
            uint Q = xbg_at_byte(XBG_AT_QUINT_ENC, qv[0] + 5u * qv[1] + 25u * qv[2]);
            uint qs = 0u;
            XBG_DONT_UNROLL for (uint j = 0u; j < 3u; j++) {
                if (g + j >= count)
                    break;
                uint qb = j == 0u ? 3u : 2u;
                xbg_ibits(b, m[j]);
                xbg_ibits(qb, Q >> qs);
                qs += qb;
            }
        }
    } else {
        XBG_DONT_UNROLL for (uint j = 0u; j < count; j++)
            xbg_ibits(b, xbg_ise_vals[j]);
    }
}

// Range of the block's texels (set by xbg_astc_encode before anything else).
vec4 xbg_lo;
vec4 xbg_hi;

// BC1 in four-colour mode (direct 1: colour block in words 0-1) or BC2 / BC3 (direct 2: colour block in words 2-3) with one alpha
// value for the whole block: RGBA direct (CEM 12) with 8-bit endpoints = the BC endpoints expanded from 5:6:5, the BC indices as
// 2-bit weights (0, 1/3, 2/3, 1 -> 0, 21, 43, 64 of 64). GameNative's direct_block for BC2 / BC3, extended to BC1.
bool xbg_astc_direct(uint direct, uvec4 w)
{
    xbg_ob_clear();
    if (xbg_lo.w != xbg_hi.w)
        return false;
    uint c0, c1, idx;
    if (direct == 1u) {
        c0 = w.x & 0xffffu;
        c1 = w.x >> 16u;
        idx = w.y;
        if (c0 <= c1)
            return false;   // three-colour mode (index 3 = black / transparent): searched below
    } else {
        c0 = w.z & 0xffffu;
        c1 = w.z >> 16u;
        idx = w.w;
    }
    uvec3 e0 = uvec3((c0 >> 11u) & 31u, (c0 >> 5u) & 63u, c0 & 31u);
    uvec3 e1 = uvec3((c1 >> 11u) & 31u, (c1 >> 5u) & 63u, c1 & 31u);
    e0 = uvec3((e0.x << 3u) | (e0.x >> 2u), (e0.y << 2u) | (e0.y >> 4u), (e0.z << 3u) | (e0.z >> 2u));
    e1 = uvec3((e1.x << 3u) | (e1.x >> 2u), (e1.y << 2u) | (e1.y >> 4u), (e1.z << 3u) | (e1.z >> 2u));
    // the decoder swaps (and blue-contracts) when the second endpoint sums lower: keep it higher, weights reversed
    bool sw = e1.x + e1.y + e1.z < e0.x + e0.y + e0.z;
    if (sw) {
        uvec3 t = e0;
        e0 = e1;
        e1 = t;
    }
    uint a = uint(xbg_lo.w);
    xbg_setbits(0u, 11u, 0x42u);   // block mode: 4x4 grid, 2-bit weights, one plane
    xbg_setbits(13u, 4u, 12u);     // one partition, CEM 12 (LDR RGBA direct)
    xbg_setbits(17u, 8u, e0.x); xbg_setbits(25u, 8u, e1.x);
    xbg_setbits(33u, 8u, e0.y); xbg_setbits(41u, 8u, e1.y);
    xbg_setbits(49u, 8u, e0.z); xbg_setbits(57u, 8u, e1.z);
    xbg_setbits(65u, 8u, a); xbg_setbits(73u, 8u, a);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        uint k = (idx >> (2u * i)) & 3u;
        uint q = k == 0u ? 0u : k == 1u ? 3u : k - 1u;
        xbg_setrev(2u * i, 2u, sw ? 3u - q : q);
    }
    return true;
}

// Classes: 3 RGB, 4 RGBA, 5 RGBA with alpha on a second weight plane. Candidate = block mode | grid 4 << 11 | 4 << 15 | weight range << 19.
// k 0 is GameNative's single 4x4 candidate of the class (astc_cand): RGB mode 595 (5-bit weights, 32-level endpoints), RGBA mode 594
// (20-level weights, 32-level endpoints), dual plane mode 1090 (2-bit weights, 48-level endpoints). XBG_ASTC_CANDS = 3 (the includer's
// constant; default of the engine) adds for RGB / RGBA (deviation, bc_astc_encode_test: BC7 content +5..13 dB) mode 578 (4-bit weights:
// RGB 192-level / RGBA 48-level endpoints) and mode 83 (3-bit weights: RGB 256 / RGBA 192-level endpoints); 1 = GameNative's set only.
// [bcx 3.12] Classes 6 L (CEM 0: mode 595 32 levels, 578 16, 83 8), 7 LA one plane (CEM 4: 595 32 levels / 192-level endpoints, 594 20,
// 578 16), 8 LA with A on the second plane (CEM 4 + CCS 3: mode 1090 4 levels, 1106 5, 1091 6 / 64-level endpoints): always all three.
uint xbg_cand(uint mode, uint wq) { return mode | (4u << 11u) | (4u << 15u) | (wq << 19u); }
uint xbg_cls_cand(uint cls) { return cls == 3u ? 5907027u : cls == 4u ? 4858450u : cls == 5u ? 17966146u : cls == 8u ? xbg_cand(1090u, 2u) : 5907027u; }
uint xbg_cls_ncand(uint cls) { return cls >= 6u ? 3u : XBG_ASTC_CANDS >= 3u && cls != 5u ? 3u : 1u; }
uint xbg_cls_cand_k(uint cls, uint k)
{
    if (k == 0u) return xbg_cls_cand(cls);
    if (cls == 6u) return k == 1u ? xbg_cand(578u, 8u) : xbg_cand(83u, 5u);
    if (cls == 7u) return k == 1u ? xbg_cand(594u, 9u) : xbg_cand(578u, 8u);
    if (cls == 8u) return k == 1u ? xbg_cand(1106u, 3u) : xbg_cand(1091u, 4u);
    return k == 1u ? xbg_cand(578u, 8u) : xbg_cand(83u, 5u);
}
uint xbg_mode_bits_cem(uint cls) { return cls == 3u ? 8u : cls == 6u ? 0u : cls >= 7u ? 4u : 12u; }   // CEM 8 RGB direct, 12 RGBA direct, 0 L, 4 LA
uint xbg_nvals(uint cls) { return cls == 3u ? 6u : cls == 6u ? 2u : cls >= 7u ? 4u : 8u; }
vec4 xbg_cls_mask(uint cls)
{
    if (cls >= 6u) return cls == 7u ? vec4(1.0, 0.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 0.0);
    return cls == 4u ? vec4(1.0, 1.0, 1.0, 1.0) : vec4(1.0, 1.0, 1.0, 0.0);
}
bool xbg_cls_dual(uint cls) { return cls == 5u || cls == 8u; }
uint xbg_full_cq(uint cls, uint cand)
{
    bool dual = xbg_cls_dual(cls);
    uint wbits = xbg_ise_size(16u * (dual ? 2u : 1u), (cand >> 19u) & 31u);
    uint cbits = 128u - 17u - wbits - (dual ? 2u : 0u);
    uint cq = 20u;
    while (cq > 4u && xbg_ise_size(xbg_nvals(cls), cq) > cbits)
        cq--;
    return cq;
}

// quantized endpoints (ISE values) and their unquantized 8-bit values
uvec4 xbg_qe0;
uvec4 xbg_qe1;
uvec4 xbg_ue0;
uvec4 xbg_ue1;
void xbg_quantize_endpoints(uint cq, vec4 e0, vec4 e1)
{
    XBG_DONT_UNROLL for (uint c = 0u; c < 4u; c++) {
        xbg_qe0[c] = xbg_cquant(cq, uint(clamp(e0[c], 0.0, 255.0) + 0.5));
        xbg_qe1[c] = xbg_cquant(cq, uint(clamp(e1[c], 0.0, 255.0) + 0.5));
        xbg_ue0[c] = xbg_cunq(cq, xbg_qe0[c]);
        xbg_ue1[c] = xbg_cunq(cq, xbg_qe1[c]);
    }
}

// One class with its full-grid block mode, reading the texels again in each pass (no per-texel arrays). Returns the block error
// (sum of squared channel errors of the channels the class codes); with pack set, writes the block into xbg_ob instead.
float xbg_encode_full(uint cls, uint cand, bool pack)
{
    uint mode = cand & 2047u, wq = (cand >> 19u) & 31u;
    uint cq = xbg_full_cq(cls, cand);
    bool dual = xbg_cls_dual(cls);
    uint planes = dual ? 2u : 1u;
    vec4 m = xbg_cls_mask(cls);
    uint cs = dual ? 3u : 4u;
    vec4 m2 = vec4(0.0);
    if (dual)
        m2[cs] = 1.0;

    // principal axis of the channels on plane 1 (power iteration on the covariance), endpoints at the extreme projections
    vec4 mean = vec4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++)
        mean += xbg_astc_texel(i);
    mean = mean / 16.0;
    mat4 cov = mat4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 d = (xbg_astc_texel(i) - mean) * m;
        cov += outerProduct(d, d);
    }
    vec4 a = (xbg_hi - xbg_lo) * m;
    XBG_DONT_UNROLL for (int it = 0; it < 8; it++) {
        vec4 n = cov * a;
        float mx = max(max(abs(n.x), abs(n.y)), max(abs(n.z), abs(n.w)));
        if (mx <= 0.0)
            break;
        a = n / mx;
    }
    float l = dot(a, a);
    float tmin = 0.0, tmax = 0.0;
    if (l > 0.0) {
        tmin = 1e9;
        tmax = -1e9;
        XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
            float t = dot((xbg_astc_texel(i) - mean) * m, a) / l;
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
    }
    vec4 e0 = mean + a * tmin, e1 = mean + a * tmax;
    if (dual) {
        e0[cs] = xbg_lo[cs];
        e1[cs] = xbg_hi[cs];
    }

    // weights against those endpoints, quantized; least-squares endpoints for them
    vec4 d0 = (e1 - e0) * m, d1 = (e1 - e0) * m2;
    float l0 = dot(d0, d0), l1 = dot(d1, d1);
    vec2 aa = vec2(0.0), ab = vec2(0.0), bb = vec2(0.0);
    vec4 ax0 = vec4(0.0), bx0 = vec4(0.0), ax1 = vec4(0.0), bx1 = vec4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 t = xbg_astc_texel(i);
        float id = l0 > 0.0 ? clamp(dot((t - e0) * m, d0) / l0, 0.0, 1.0) : 0.0;
        float w = float(xbg_wunq(wq, xbg_wquant(wq, uint(id * 64.0 + 0.5)))) / 64.0;
        aa.x += (1.0 - w) * (1.0 - w);
        ab.x += (1.0 - w) * w;
        bb.x += w * w;
        ax0 += (1.0 - w) * t;
        bx0 += w * t;
        if (dual) {
            id = l1 > 0.0 ? clamp(dot((t - e0) * m2, d1) / l1, 0.0, 1.0) : 0.0;
            w = float(xbg_wunq(wq, xbg_wquant(wq, uint(id * 64.0 + 0.5)))) / 64.0;
            aa.y += (1.0 - w) * (1.0 - w);
            ab.y += (1.0 - w) * w;
            bb.y += w * w;
            ax1 += (1.0 - w) * t;
            bx1 += w * t;
        }
    }
    XBG_DONT_UNROLL for (uint c = 0u; c < 4u; c++) {
        bool in1 = m[c] > 0.0, in2 = dual && c == cs;
        if (!in1 && !in2)
            continue;
        uint p = in2 ? 1u : 0u;
        float det = aa[p] * bb[p] - ab[p] * ab[p];
        if (abs(det) < 1e-6)
            continue;
        float ax = in2 ? ax1[c] : ax0[c], bx = in2 ? bx1[c] : bx0[c];
        e0[c] = clamp((ax * bb[p] - bx * ab[p]) / det, 0.0, 255.0);
        e1[c] = clamp((bx * aa[p] - ax * ab[p]) / det, 0.0, 255.0);
    }
    xbg_quantize_endpoints(cq, e0, e1);
    // blue contraction is taken when the second endpoint sums lower: swap so it never is (L / LA modes have none)
    if (cls <= 5u && xbg_ue1.x + xbg_ue1.y + xbg_ue1.z < xbg_ue0.x + xbg_ue0.y + xbg_ue0.z) {
        uvec4 t = xbg_qe0; xbg_qe0 = xbg_qe1; xbg_qe1 = t;
        t = xbg_ue0; xbg_ue0 = xbg_ue1; xbg_ue1 = t;
    }

    // final weights against the quantized endpoints
    vec4 de0 = vec4(xbg_ue0), de1 = vec4(xbg_ue1);
    d0 = (de1 - de0) * m;
    d1 = (de1 - de0) * m2;
    l0 = dot(d0, d0);
    l1 = dot(d1, d1);
    bool plain = !xbg_qr_trits(wq) && !xbg_qr_quints(wq);
    uint wb = xbg_qr_bits(wq);
    uint nw = 16u * planes;
    if (pack) {
        xbg_ob_clear();
        xbg_setbits(0u, 11u, mode);
        xbg_setbits(13u, 4u, xbg_mode_bits_cem(cls));
        uint n = 0u;
        if (cls >= 6u) {   // L: L0 L1; LA: L0 L1 A0 A1 (the luminance in channel 0, the alpha in channel 3)
            xbg_ise_vals[0] = xbg_qe0.x;
            xbg_ise_vals[1] = xbg_qe1.x;
            xbg_ise_vals[2] = xbg_qe0.w;
            xbg_ise_vals[3] = xbg_qe1.w;
            n = xbg_nvals(cls);
        } else {
            XBG_DONT_UNROLL for (uint c = 0u; c < (cls == 3u ? 3u : 4u); c++) {
                xbg_ise_vals[n] = xbg_qe0[c];
                xbg_ise_vals[n + 1u] = xbg_qe1[c];
                n += 2u;
            }
        }
        xbg_ise_encode(n, cq);
        XBG_DONT_UNROLL for (uint b = 0u; b < xbg_ipos; b++)
            if (((xbg_ib[b >> 5u] >> (b & 31u)) & 1u) != 0u)
                xbg_setbits(17u + b, 1u, 1u);
        if (dual)
            xbg_setbits(128u - xbg_ise_size(nw, wq) - 2u, 2u, cs);
    }
    float err = 0.0;
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 t = xbg_astc_texel(i);
        float id = l0 > 0.0 ? clamp(dot((t - de0) * m, d0) / l0, 0.0, 1.0) : 0.0;
        uint v0 = xbg_wquant(wq, uint(id * 64.0 + 0.5)), v1 = 0u;
        float w0 = float(xbg_wunq(wq, v0)) / 64.0, w1 = 0.0;
        if (dual) {
            id = l1 > 0.0 ? clamp(dot((t - de0) * m2, d1) / l1, 0.0, 1.0) : 0.0;
            v1 = xbg_wquant(wq, uint(id * 64.0 + 0.5));
            w1 = float(xbg_wunq(wq, v1)) / 64.0;
        }
        if (pack) {
            XBG_DONT_UNROLL for (uint p = 0u; p < planes; p++) {
                uint v = p == 0u ? v0 : v1, k = i * planes + p;
                if (plain) {
                    XBG_DONT_UNROLL for (uint b = 0u; b < wb; b++)
                        if (((v >> b) & 1u) != 0u)
                            xbg_setbits(127u - (k * wb + b), 1u, 1u);
                } else {
                    xbg_ise_vals[k] = v;
                }
            }
        } else {
            XBG_DONT_UNROLL for (uint c = 0u; c < 4u; c++) {
                bool in2 = dual && c == cs;
                if (!(m[c] > 0.0) && !in2)
                    continue;
                float v = mix(float(xbg_ue0[c]), float(xbg_ue1[c]), in2 ? w1 : w0);
                float e = v - t[c];
                err += e * e;
            }
        }
    }
    if (pack && !plain) {
        xbg_ise_encode(nw, wq);
        XBG_DONT_UNROLL for (uint b = 0u; b < xbg_ipos; b++)
            if (((xbg_ib[b >> 5u] >> (b & 31u)) & 1u) != 0u)
                xbg_setbits(127u - b, 1u, 1u);
    }
    return err;
}

// ---------------------------------------------------------------- [bcx 3.12] kind 3: unsigned BC6H -> ASTC 4x4 HDR (our code)
// One partition, endpoint mode 11 (HDR RGB direct), block mode 593 (4x4 grid, 12-level weights: 58 bits), 8-bit endpoint values (range
// 256: 17 + 48 + 58 = 123 bits). The decoder interpolates 12-bit LNS endpoints (<< 4) and turns the 16-bit result into FP16 (KDFS
// "LNS to FP16"); the encoder works in that domain: a texel's FP16 -> the LNS value that decodes back into the same FP16 bucket, / 16.
// Endpoints: principal axis of the 16 texels, least-squares refit against the quantized weights, then every one of the eight mode-11
// layouts and the direct pass-through form tried (each encoded, decoded with the spec's unpacking, the endpoint error compared).
// Constant blocks: an HDR void extent with the FP16 values (exact). Alpha decodes as 1.0, as BC6H's.
int xbg_clampi(int x, int lo, int hi) { return x < lo ? lo : x > hi ? hi : x; }
float xbg_h2l(uint h)   // FP16 bits (unsigned, finite) -> 12-bit LNS as a float (centre of the LNS range that decodes to these bits)
{
    if ((h & 0x8000u) != 0u || h == 0u)
        return 0.0;
    if (h > 0x7bffu)
        h = 0x7bffu;
    uint e = h >> 10u, m = h & 1023u;
    float mt = float(m * 8u + 4u);   // the decoder's FP16 mantissa is mt >> 3: aim at the middle of [8m, 8m + 7]
    float lm = mt < 1536.0 ? mt / 3.0 : mt < 5632.0 ? (mt + 512.0) / 4.0 : (mt + 2048.0) / 5.0;
    return (float(e) * 2048.0 + min(lm, 2047.0)) / 16.0;
}
vec4 xbg_hdr_texel(uint i)
{
    vec4 t = xbg_astc_texel(i);
    return vec4(xbg_h2l(uint(t.x)), xbg_h2l(uint(t.y)), xbg_h2l(uint(t.z)), 0.0);
}
uint xbg_hv[6];   // the six mode-11 endpoint values (8 bits each)
ivec3 xbg_hd0;    // their unpacked endpoints (xbg_hdr_dec)
ivec3 xbg_hd1;
// KDFS mode 11 unpacking of xbg_hv (xbg_astc_ref_decode.h decode_mode11_rgb): 12-bit LNS endpoints into xbg_hd0 / xbg_hd1
void xbg_hdr_dec()
{
    int v0 = int(xbg_hv[0]), v1 = int(xbg_hv[1]), v2 = int(xbg_hv[2]), v3 = int(xbg_hv[3]), v4 = int(xbg_hv[4]), v5 = int(xbg_hv[5]);
    int majcomp = ((v4 & 0x80) >> 7) | ((v5 & 0x80) >> 6);
    if (majcomp == 3) {
        xbg_hd0 = ivec3(v0 << 4, v2 << 4, (v4 & 0x7f) << 5);
        xbg_hd1 = ivec3(v1 << 4, v3 << 4, (v5 & 0x7f) << 5);
        return;
    }
    int mode = ((v1 & 0x80) >> 7) | ((v2 & 0x80) >> 6) | ((v3 & 0x80) >> 5);
    int va = v0 | ((v1 & 0x40) << 2);
    int vb0 = v2 & 0x3f, vb1 = v3 & 0x3f, vc = v1 & 0x3f;
    int db = (mode & 1) != 0 ? 6 : mode >= 4 ? 5 : 7;
    int vd0 = v4 & ((1 << db) - 1), vd1 = v5 & ((1 << db) - 1);
    if ((vd0 & (1 << (db - 1))) != 0) vd0 -= 1 << db;
    if ((vd1 & (1 << (db - 1))) != 0) vd1 -= 1 << db;
    int x0 = (v2 >> 6) & 1, x1 = (v3 >> 6) & 1, x2 = (v4 >> 6) & 1, x3 = (v5 >> 6) & 1, x4 = (v4 >> 5) & 1, x5 = (v5 >> 5) & 1;
    int ohm = 1 << mode;
    if ((ohm & 0xA4) != 0) va |= x0 << 9;
    if ((ohm & 0x08) != 0) va |= x2 << 9;
    if ((ohm & 0x50) != 0) va |= x4 << 9;
    if ((ohm & 0x50) != 0) va |= x5 << 10;
    if ((ohm & 0xA0) != 0) va |= x1 << 10;
    if ((ohm & 0xC0) != 0) va |= x2 << 11;
    if ((ohm & 0x04) != 0) vc |= x1 << 6;
    if ((ohm & 0xE8) != 0) vc |= x3 << 6;
    if ((ohm & 0x20) != 0) vc |= x2 << 7;
    if ((ohm & 0x5B) != 0) vb0 |= x0 << 6;
    if ((ohm & 0x5B) != 0) vb1 |= x1 << 6;
    if ((ohm & 0x12) != 0) vb0 |= x2 << 7;
    if ((ohm & 0x12) != 0) vb1 |= x3 << 7;
    int sh = (mode >> 1) ^ 3;
    va <<= sh; vb0 <<= sh; vb1 <<= sh; vc <<= sh;
    vd0 *= 1 << sh; vd1 *= 1 << sh;
    int r1 = xbg_clampi(va, 0, 4095), g1 = xbg_clampi(va - vb0, 0, 4095), b1 = xbg_clampi(va - vb1, 0, 4095);
    int r0 = xbg_clampi(va - vc, 0, 4095), g0 = xbg_clampi(va - vb0 - vc - vd0, 0, 4095), b0 = xbg_clampi(va - vb1 - vc - vd1, 0, 4095);
    if (majcomp == 1) { int t = r0; r0 = g0; g0 = t; t = r1; r1 = g1; g1 = t; }
    if (majcomp == 2) { int t = r0; r0 = b0; b0 = t; t = r1; r1 = b1; b1 = t; }
    xbg_hd0 = ivec3(r0, g0, b0);
    xbg_hd1 = ivec3(r1, g1, b1);
}
int xbg_hq(float v, uint sh, int lo, int hi) { return xbg_clampi(int(floor(v / float(1u << sh) + 0.5)), lo, hi); }
// Mode-11 values of the endpoints t0 / t1 (12-bit LNS; t1's component maj is the largest of both) in layout `mode` (0..7; 8 = direct
// pass-through) into xbg_hv; returns the squared endpoint error after unpacking.
float xbg_hdr_try(uint mode, uint maj, vec4 t0, vec4 t1)
{
    if (mode == 8u) {
        xbg_hv[0] = uint(xbg_hq(t0.x, 4u, 0, 255));
        xbg_hv[1] = uint(xbg_hq(t1.x, 4u, 0, 255));
        xbg_hv[2] = uint(xbg_hq(t0.y, 4u, 0, 255));
        xbg_hv[3] = uint(xbg_hq(t1.y, 4u, 0, 255));
        xbg_hv[4] = 0x80u | uint(xbg_hq(t0.z, 5u, 0, 127));
        xbg_hv[5] = 0x80u | uint(xbg_hq(t1.z, 5u, 0, 127));
    } else {
        // the major component first, then the other two in the decoder's order (it swaps the major one back into place)
        vec4 l0 = maj == 1u ? vec4(t0.y, t0.x, t0.z, 0.0) : maj == 2u ? vec4(t0.z, t0.y, t0.x, 0.0) : t0;
        vec4 l1 = maj == 1u ? vec4(t1.y, t1.x, t1.z, 0.0) : maj == 2u ? vec4(t1.z, t1.y, t1.x, 0.0) : t1;
        // bits of a / b / c / d and the shift by layout: a 9 9 10 10 11 11 12 12, b 7 8 6 7 8 6 7 6, c 6 6 7 7 6 8 7 7, d 7 6 7 6 5 6 5 6
        uint ab = 9u + (mode >> 1u), sh = 3u - (mode >> 1u);
        uint bb = mode == 1u || mode == 4u ? 8u : mode == 0u || mode == 3u || mode == 6u ? 7u : 6u;
        uint cb = mode == 5u ? 8u : mode == 0u || mode == 1u || mode == 4u ? 6u : 7u;
        uint db = (mode & 1u) != 0u ? 6u : mode >= 4u ? 5u : 7u;
        int A = xbg_hq(l1.x, sh, 0, (1 << ab) - 1);
        int a = A << sh;
        int B0 = xbg_hq(float(a) - l1.y, sh, 0, (1 << bb) - 1), B1 = xbg_hq(float(a) - l1.z, sh, 0, (1 << bb) - 1);
        int C = xbg_hq(float(a) - l0.x, sh, 0, (1 << cb) - 1);
        int dlo = -(1 << (db - 1u)), dhi = (1 << (db - 1u)) - 1;
        int D0 = xbg_hq(float(a - (B0 << sh) - (C << sh)) - l0.y, sh, dlo, dhi);
        int D1 = xbg_hq(float(a - (B1 << sh) - (C << sh)) - l0.z, sh, dlo, dhi);
        uint ua = uint(A), ub0 = uint(B0), ub1 = uint(B1), uc = uint(C);
        uint x0 = 0u, x1 = 0u, x2 = 0u, x3 = 0u, x4 = 0u, x5 = 0u;
        if (mode == 0u) { x0 = ub0 >> 6u; x1 = ub1 >> 6u; }
        else if (mode == 1u) { x0 = ub0 >> 6u; x1 = ub1 >> 6u; x2 = ub0 >> 7u; x3 = ub1 >> 7u; }
        else if (mode == 2u) { x0 = ua >> 9u; x1 = uc >> 6u; }
        else if (mode == 3u) { x2 = ua >> 9u; x3 = uc >> 6u; x0 = ub0 >> 6u; x1 = ub1 >> 6u; }
        else if (mode == 4u) { x4 = ua >> 9u; x5 = ua >> 10u; x0 = ub0 >> 6u; x1 = ub1 >> 6u; x2 = ub0 >> 7u; x3 = ub1 >> 7u; }
        else if (mode == 5u) { x0 = ua >> 9u; x1 = ua >> 10u; x3 = uc >> 6u; x2 = uc >> 7u; }
        else if (mode == 6u) { x4 = ua >> 9u; x5 = ua >> 10u; x2 = ua >> 11u; x3 = uc >> 6u; x0 = ub0 >> 6u; x1 = ub1 >> 6u; }
        else { x0 = ua >> 9u; x1 = ua >> 10u; x2 = ua >> 11u; x3 = uc >> 6u; }
        x0 &= 1u; x1 &= 1u; x2 &= 1u; x3 &= 1u; x4 &= 1u; x5 &= 1u;
        uint dm = (1u << db) - 1u;
        xbg_hv[0] = ua & 255u;
        xbg_hv[1] = ((mode & 1u) << 7u) | (((ua >> 8u) & 1u) << 6u) | (uc & 63u);
        xbg_hv[2] = (((mode >> 1u) & 1u) << 7u) | (x0 << 6u) | (ub0 & 63u);
        xbg_hv[3] = ((mode >> 2u) << 7u) | (x1 << 6u) | (ub1 & 63u);
        xbg_hv[4] = ((maj & 1u) << 7u) | (uint(D0) & dm) | (db < 7u ? x2 << 6u : 0u) | (db < 6u ? x4 << 5u : 0u);
        xbg_hv[5] = ((maj >> 1u) << 7u) | (uint(D1) & dm) | (db < 7u ? x3 << 6u : 0u) | (db < 6u ? x5 << 5u : 0u);
    }
    xbg_hdr_dec();
    vec4 e0 = vec4(float(xbg_hd0.x), float(xbg_hd0.y), float(xbg_hd0.z), 0.0) - t0, e1 = vec4(float(xbg_hd1.x), float(xbg_hd1.y), float(xbg_hd1.z), 0.0) - t1;
    e0.w = 0.0;
    e1.w = 0.0;
    return dot(e0, e0) + dot(e1, e1);
}
uvec4 xbg_astc_encode_hdr()
{
    // constant block: HDR void extent with the FP16 values themselves
    vec4 f0 = xbg_astc_texel(0u);
    bool same = true;
    XBG_DONT_UNROLL for (uint i = 1u; i < 16u; i++) {
        vec4 t = xbg_astc_texel(i);
        if (t.x != f0.x || t.y != f0.y || t.z != f0.z)
            same = false;
    }
    if (same && uint(f0.x) <= 0x7bffu && uint(f0.y) <= 0x7bffu && uint(f0.z) <= 0x7bffu)
        return uvec4(0xfffffffcu, 0xffffffffu, uint(f0.x) | (uint(f0.y) << 16u), uint(f0.z) | (0x3c00u << 16u));
    const uint wq = 7u;   // 12 levels
    vec4 lo = vec4(4095.0), hi = vec4(0.0), mean = vec4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 t = xbg_hdr_texel(i);
        lo = min(lo, t);
        hi = max(hi, t);
        mean += t;
    }
    mean = mean / 16.0;
    mat4 cov = mat4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 d = xbg_hdr_texel(i) - mean;
        cov += outerProduct(d, d);
    }
    vec4 a = hi - lo;
    XBG_DONT_UNROLL for (int it = 0; it < 8; it++) {
        vec4 n = cov * a;
        float mx = max(max(abs(n.x), abs(n.y)), abs(n.z));
        if (mx <= 0.0)
            break;
        a = n / mx;
    }
    a.w = 0.0;
    float l = dot(a, a), tmin = 0.0, tmax = 0.0;
    if (l > 0.0) {
        tmin = 1e9;
        tmax = -1e9;
        XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
            float t = dot(xbg_hdr_texel(i) - mean, a) / l;
            tmin = min(tmin, t);
            tmax = max(tmax, t);
        }
    }
    vec4 e0 = mean + a * tmin, e1 = mean + a * tmax;
    // least-squares endpoints for the quantized weights of that line
    vec4 d0 = e1 - e0;
    float l0 = dot(d0, d0), aa = 0.0, ab = 0.0, bb = 0.0;
    vec4 ax = vec4(0.0), bx = vec4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 t = xbg_hdr_texel(i);
        float id = l0 > 0.0 ? clamp(dot(t - e0, d0) / l0, 0.0, 1.0) : 0.0;
        float w = float(xbg_wunq(wq, xbg_wquant(wq, uint(id * 64.0 + 0.5)))) / 64.0;
        aa += (1.0 - w) * (1.0 - w);
        ab += (1.0 - w) * w;
        bb += w * w;
        ax += (1.0 - w) * t;
        bx += w * t;
    }
    float det = aa * bb - ab * ab;
    if (abs(det) >= 1e-6) {
        XBG_DONT_UNROLL for (uint c = 0u; c < 3u; c++) {
            e0[c] = clamp((ax[c] * bb - bx[c] * ab) / det, 0.0, 4095.0);
            e1[c] = clamp((bx[c] * aa - ax[c] * ab) / det, 0.0, 4095.0);
        }
    }
    e0.w = 0.0;
    e1.w = 0.0;
    // the major component: the largest of either endpoint, t1 holds it
    vec4 mx4 = max(e0, e1);
    uint maj = mx4.x >= mx4.y && mx4.x >= mx4.z ? 0u : mx4.y >= mx4.z ? 1u : 2u;
    if (e1[maj] < e0[maj]) {
        vec4 t = e0;
        e0 = e1;
        e1 = t;
    }
    float best = 1e30;
    uint bm = 8u;
    XBG_DONT_UNROLL for (uint mode = 0u; mode <= 8u; mode++) {
        float err = xbg_hdr_try(mode, maj, e0, e1);
        if (err < best) {
            best = err;
            bm = mode;
        }
    }
    xbg_hdr_try(bm, maj, e0, e1);
    xbg_hdr_dec();
    vec4 de0 = vec4(float(xbg_hd0.x), float(xbg_hd0.y), float(xbg_hd0.z), 0.0), de1 = vec4(float(xbg_hd1.x), float(xbg_hd1.y), float(xbg_hd1.z), 0.0);
    xbg_ob_clear();
    xbg_setbits(0u, 11u, 593u);   // 4x4 grid, 12-level weights, one plane
    xbg_setbits(13u, 4u, 11u);    // one partition, CEM 11 (HDR RGB direct)
    XBG_DONT_UNROLL for (uint k = 0u; k < 6u; k++)
        xbg_setbits(17u + 8u * k, 8u, xbg_hv[k]);   // range 256: plain 8-bit values
    vec4 dd = de1 - de0;
    float ld = dot(dd, dd);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        float id = ld > 0.0 ? clamp(dot(xbg_hdr_texel(i) - de0, dd) / ld, 0.0, 1.0) : 0.0;
        xbg_ise_vals[i] = xbg_wquant(wq, uint(id * 64.0 + 0.5));
    }
    xbg_ise_encode(16u, wq);
    XBG_DONT_UNROLL for (uint b = 0u; b < xbg_ipos; b++)
        if (((xbg_ib[b >> 5u] >> (b & 31u)) & 1u) != 0u)
            xbg_setbits(127u - b, 1u, 1u);
    return uvec4(xbg_ob[0], xbg_ob[1], xbg_ob[2], xbg_ob[3]);
}

// The block of the 16 texels xbg_astc_texel gives. direct: 0 none, 1 BC1 colour block in bc.x / bc.y, 2 BC2 / BC3 colour block in
// bc.z / bc.w (the source BC block of these texels).
uvec4 xbg_astc_encode(uint direct, uvec4 bc)
{
    if (XBG_ASTC_KIND == 3u)
        return xbg_astc_encode_hdr();
    xbg_lo = vec4(255.0);
    xbg_hi = vec4(0.0);
    XBG_DONT_UNROLL for (uint i = 0u; i < 16u; i++) {
        vec4 t = xbg_astc_texel(i);
        xbg_lo = min(xbg_lo, t);
        xbg_hi = max(xbg_hi, t);
    }
    if (xbg_lo.x == xbg_hi.x && xbg_lo.y == xbg_hi.y && xbg_lo.z == xbg_hi.z && xbg_lo.w == xbg_hi.w) {
        // constant colour: LDR void extent, colour as UNORM16 (v * 257: the top byte is v, so sRGB images read v as well)
        uvec4 u = uvec4(xbg_lo) * 257u;
        if (XBG_ASTC_KIND == 1u || XBG_ASTC_KIND == 2u)
            u = uvec4(u.x, u.x, u.x, u.w);   // (L, L, L, A)
        return uvec4(0xfffffdfcu, 0xffffffffu, u.x | (u.y << 16u), u.z | (u.w << 16u));
    }
    if (direct != 0u && xbg_astc_direct(direct, bc))
        return uvec4(xbg_ob[0], xbg_ob[1], xbg_ob[2], xbg_ob[3]);
    uint fc0 = xbg_lo.w == 255.0 ? 3u : 4u;
    uint fc1 = xbg_lo.w == 255.0 ? 3u : 5u;
    if (XBG_ASTC_KIND == 1u) {
        fc0 = 6u;
        fc1 = 6u;
    } else if (XBG_ASTC_KIND == 2u) {
        fc0 = 7u;
        fc1 = 8u;
    }
    uint pick = fc0, pick_cand = xbg_cls_cand(fc0);
    if (fc1 > fc0 || xbg_cls_ncand(fc0) > 1u) {
        float best = 1e30;
        XBG_DONT_UNROLL for (uint cls = fc0; cls <= fc1; cls++) {
            XBG_DONT_UNROLL for (uint k = 0u; k < xbg_cls_ncand(cls); k++) {
                uint cand = xbg_cls_cand_k(cls, k);
                float err = xbg_encode_full(cls, cand, false);
                if (!(err >= best)) {
                    best = err;
                    pick = cls;
                    pick_cand = cand;
                }
            }
        }
    }
    xbg_encode_full(pick, pick_cand, true);
    return uvec4(xbg_ob[0], xbg_ob[1], xbg_ob[2], xbg_ob[3]);
}

#endif
