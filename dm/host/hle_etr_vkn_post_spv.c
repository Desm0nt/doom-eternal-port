// [ETERNAL route B, roadmap 4.3 28.11] The reduction chains as compute: the SPIR-V side. See hle_etr_vkn_post_spv.h for the rule and why
// it keeps the texels. Pure C: no Vulkan, no globals; every function is thread-safe.
#include "hle_etr_vkn_post_spv.h"
#include <stdlib.h>
#include <string.h>

enum {
    OpExtInst = 12, OpEntryPoint = 15, OpExecutionMode = 16, OpCapability = 17, OpTypeVoid = 19, OpTypeBool = 20, OpTypeInt = 21, OpTypeFloat = 22,
    OpTypeVector = 23, OpTypeImage = 25, OpTypeStruct = 30, OpTypePointer = 32, OpConstant = 43, OpFunction = 54, OpFunctionParameter = 55, OpFunctionEnd = 56,
    OpFunctionCall = 57, OpVariable = 59, OpLoad = 61, OpStore = 62, OpAccessChain = 65, OpInBoundsAccessChain = 66, OpDecorate = 71, OpMemberDecorate = 72,
    OpCompositeConstruct = 80, OpCompositeExtract = 81, OpImageWrite = 99, OpImageQuerySize = 104, OpConvertUToF = 112, OpBitcast = 124, OpFAdd = 129,
    OpLogicalAnd = 167, OpULessThan = 176, OpPhi = 245, OpSelectionMerge = 247, OpLabel = 248, OpBranch = 249, OpBranchConditional = 250, OpSwitch = 251,
    OpKill = 252, OpReturn = 253, OpReturnValue = 254, OpUnreachable = 255, OpLine = 8, OpNoLine = 317, OpExecutionModeId = 331,
    DecBuiltIn = 11, DecLocation = 30, DecIndex = 32, DecBinding = 33, DecDescriptorSet = 34, DecNonReadable = 25,
    ScUniformConstant = 0, ScInput = 1, ScOutput = 3, ScPrivate = 6, ScFunction = 7,
    BiPosition = 0, BiFragCoord = 15, BiGlobalInvocationId = 28,
    ModelVertex = 0, ModelFragment = 4, ModelGLCompute = 5,
    ModeOriginUpperLeft = 7, ModeEarlyFragmentTests = 9, ModeLocalSize = 17,
    CapImageQuery = 50, CapStorageImageExtendedFormats = 49,
};
#define WC(x) ((x) >> 16)
#define OP(x) ((x) & 0xffffu)

const char *etr_vkn_post_why(int why) {
    static const char *const k[ETR_POST_W_N] = {"ok", "not SPIR-V / truncated", "not one fragment entry point", "an execution mode a compute stage cannot keep (depth replacing, pixel centre)",
        "an input other than gl_FragCoord", "not exactly one float vec4 output at location 0", "an operation a compute stage answers differently (discard, derivative, implicit-LOD sample, helper / subgroup)",
        "gl_FragCoord read beyond .x / .y", "the target's format has no storage form here", "a type the rewrite needs is declared in a form it does not follow", "no memory"};
    return why >= 0 && why < ETR_POST_W_N ? k[why] : "?";
}

uint32_t etr_vkn_post_image_format(uint32_t vk, int *ext, uint32_t *channels) {
    int e = 0; uint32_t f = 0, c = 0;
    switch (vk) {
        case 109: f = 1; c = 4; break;            // R32G32B32A32_SFLOAT -> Rgba32f
        case 97: f = 2; c = 4; break;             // R16G16B16A16_SFLOAT -> Rgba16f
        case 100: f = 3; c = 1; break;            // R32_SFLOAT -> R32f
        case 37: f = 4; c = 4; break;             // R8G8B8A8_UNORM -> Rgba8
        case 103: f = 6; c = 2; e = 1; break;     // R32G32_SFLOAT -> Rg32f
        case 83: f = 7; c = 2; e = 1; break;      // R16G16_SFLOAT -> Rg16f
        case 122: f = 8; c = 3; e = 1; break;     // B10G11R11_UFLOAT_PACK32 -> R11fG11fB10f
        case 76: f = 9; c = 1; e = 1; break;      // R16_SFLOAT -> R16f
        default: break;
    }
    if (ext) *ext = e;
    if (channels) *channels = c;
    return f;
}

// ---------------------------------------------------------------- the module's facts
typedef struct { uint32_t op, a, b, c; } tinfo;   // type / constant: opcode and up to three operands
typedef struct {
    const uint32_t *w; size_t n; uint32_t bound;
    tinfo *t;                       // by id: types (OpTypeInt a = width, b = sign; OpTypeVector a = component type, b = count; OpTypePointer a = class, b = pointee) and int constants (a = type, b = value)
    uint32_t *builtin, *loc;        // by id: BuiltIn + 1, Location + 1
    uint32_t *sc;                   // by id: OpVariable storage class + 1 (module scope and function scope)
    uint32_t *vtype;                // by id: the variable's pointer type
    size_t ep, first_fn, first_decl;   // word offsets: the entry point, the first OpFunction, the first type / constant / variable
    uint32_t model, main_fn, n_ep;
} mod;
static void mod_free(mod *m) { free(m->t); free(m->builtin); free(m->loc); free(m->sc); free(m->vtype); }
static int mod_read(mod *m, const uint32_t *w, size_t n) {
    memset(m, 0, sizeof *m);
    if (!w || n < 5 || w[0] != 0x07230203u || w[3] < 1 || w[3] > (1u << 22)) return ETR_POST_W_SPV;
    m->w = w; m->n = n; m->bound = w[3];
    m->t = calloc(m->bound, sizeof *m->t); m->builtin = calloc(m->bound, 4); m->loc = calloc(m->bound, 4); m->sc = calloc(m->bound, 4); m->vtype = calloc(m->bound, 4);
    if (!m->t || !m->builtin || !m->loc || !m->sc || !m->vtype) return ETR_POST_W_MEM;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = WC(w[i]), op = OP(w[i]);
        if (!wc || i + wc > n) return ETR_POST_W_SPV;
#define ID(k) (w[i + (k)] < m->bound ? w[i + (k)] : 0)
        switch (op) {
            case OpEntryPoint: if (wc >= 4) { if (!m->n_ep) { m->ep = i; m->model = w[i + 1]; m->main_fn = w[i + 2]; } m->n_ep++; } break;
            case OpDecorate: if (wc >= 4 && w[i + 2] == DecBuiltIn) m->builtin[ID(1)] = w[i + 3] + 1; else if (wc >= 4 && w[i + 2] == DecLocation) m->loc[ID(1)] = w[i + 3] + 1; break;
            case OpTypeVoid: case OpTypeBool: if (wc >= 2) m->t[ID(1)].op = op; break;
            case OpTypeInt: if (wc >= 4) m->t[ID(1)] = (tinfo){op, w[i + 2], w[i + 3], 0}; break;
            case OpTypeFloat: if (wc >= 3) m->t[ID(1)] = (tinfo){op, w[i + 2], 0, 0}; break;
            case OpTypeVector: if (wc >= 4) m->t[ID(1)] = (tinfo){op, w[i + 2], w[i + 3], 0}; break;
            case OpTypePointer: if (wc >= 4) m->t[ID(1)] = (tinfo){op, w[i + 2], w[i + 3], 0}; break;
            case OpTypeImage: if (wc >= 9) m->t[ID(1)] = (tinfo){op, w[i + 2], w[i + 3] | w[i + 4] << 8 | w[i + 5] << 12 | w[i + 6] << 16 | w[i + 7] << 20, w[i + 8]}; break;
            case OpConstant: if (wc == 4) m->t[ID(2)] = (tinfo){op, w[i + 1], w[i + 3], 0}; break;
            case OpVariable: if (wc >= 4) { m->sc[ID(2)] = w[i + 3] + 1; m->vtype[ID(2)] = w[i + 1]; } break;
            case OpFunction: if (!m->first_fn) m->first_fn = i; break;
            default: break;
        }
#undef ID
        if (!m->first_decl && !m->first_fn && ((op >= OpTypeVoid && op <= 52) || op == OpVariable || op == 1)) m->first_decl = i;
        i += wc;
    }
    if (!m->first_fn || !m->first_decl || m->first_decl > m->first_fn) return ETR_POST_W_SPV;
    return 0;
}
static int is_f32(const mod *m, uint32_t t) { return t < m->bound && m->t[t].op == OpTypeFloat && m->t[t].a == 32; }
static int is_vec4f(const mod *m, uint32_t t) { return t < m->bound && m->t[t].op == OpTypeVector && m->t[t].b == 4 && is_f32(m, m->t[t].a); }
static uint32_t pointee(const mod *m, uint32_t pt) { return pt < m->bound && m->t[pt].op == OpTypePointer ? m->t[pt].b : 0; }
// Words 1.. of an instruction that are ids as far as this file must know: enough to find the uses of one variable / one value. A
// literal that happens to equal the id counts as a use (the caller then refuses: never wrong, only shy).
static int uses(const uint32_t *in, uint32_t id, int skip_result) {
    const uint32_t wc = WC(in[0]); int k = 0;
    for (uint32_t q = (uint32_t)(skip_result ? 3 : 1); q < wc; q++) if (in[q] == id) k++;
    return k;
}
static int has_result(uint32_t op) {   // result type + result id at words 1, 2 (function-body instructions)
    switch (op) {
        case 0: case OpLine: case OpNoLine: case OpStore: case 63: case 64: case OpImageWrite: case 218: case 219: case 220: case 221: case 224: case 225: case 228:
        case 246: case OpSelectionMerge: case OpLabel: case OpBranch: case OpBranchConditional: case OpSwitch: case OpKill: case OpReturn: case OpReturnValue: case OpUnreachable:
        case OpFunctionEnd: case 256: case 257: case 4416: case 5380:
            return 0;
        default: return 1;
    }
}

int etr_vkn_post_fs_class(const uint32_t *w, size_t n, etr_vkn_post_fs *o) {
    etr_vkn_post_fs local; if (!o) o = &local; memset(o, 0, sizeof *o);
    mod m; int why = mod_read(&m, w, n);
#define NO(x, y) do { why = (x); o->op = (uint32_t)(y); goto done; } while (0)
    if (why) goto done;
    if (m.n_ep != 1 || m.model != ModelFragment) NO(ETR_POST_W_STAGE, m.model);
    uint32_t fc = 0, out = 0, fcvec[8], nfv = 0;
    for (size_t i = 5; i < m.first_fn;) {
        const uint32_t wc = WC(w[i]), op = OP(w[i]);
        if ((op == OpExecutionMode || op == OpExecutionModeId) && wc >= 3 && w[i + 2] != ModeOriginUpperLeft && w[i + 2] != ModeEarlyFragmentTests) NO(ETR_POST_W_MODE, w[i + 2]);
        if (op == OpVariable && wc >= 4 && w[i + 2] < m.bound) {
            const uint32_t id = w[i + 2], sc = w[i + 3];
            if (sc == ScInput) {
                if (m.builtin[id] != BiFragCoord + 1 || fc || !is_vec4f(&m, pointee(&m, w[i + 1]))) NO(ETR_POST_W_INPUT, id);
                fc = id;
            } else if (sc == ScOutput) {
                if (m.builtin[id] || m.loc[id] != 1 || out || !is_vec4f(&m, pointee(&m, w[i + 1]))) NO(ETR_POST_W_OUTPUT, id);
                out = id;
            }
        }
        if (op == OpDecorate && wc >= 4 && w[i + 2] == DecIndex && w[i + 3]) NO(ETR_POST_W_OUTPUT, w[i + 1]);   // dual-source blending
        i += wc;
    }
    if (!out) NO(ETR_POST_W_OUTPUT, 0);
    uint32_t cur_fn = 0;
    for (size_t i = m.first_fn; i < n;) {
        const uint32_t wc = WC(w[i]), op = OP(w[i]);
        if (op == OpFunction && wc >= 3) cur_fn = w[i + 2];
        switch (op) {
            case OpKill: case 4416: case 5380: case 5381:                                  // discard, terminate, demote, is-helper
            case 87: case 89: case 91: case 93: case 105:                                  // implicit-LOD samples, OpImageQueryLod
            case 305: case 307: case 309: case 311:                                        // their sparse forms
            case 207: case 208: case 209: case 210: case 211: case 212: case 213: case 214: case 215:   // derivatives
                NO(ETR_POST_W_OP, op);
            default: if (op >= 333 && op <= 366) NO(ETR_POST_W_OP, op); break;            // subgroup operations: another meaning in compute
        }
        if (op == OpReturn && cur_fn == m.main_fn) o->returns++;
        if (fc) {
            if (uses(&w[i], fc, has_result(op))) {
                if ((op == OpAccessChain || op == OpInBoundsAccessChain) && wc == 5 && w[i + 3] == fc && w[i + 4] < m.bound && m.t[w[i + 4]].op == OpConstant && m.t[w[i + 4]].b <= 1) {}
                else if (op == OpLoad && wc >= 4 && w[i + 3] == fc && nfv < 8) fcvec[nfv++] = w[i + 2];
                else NO(ETR_POST_W_FRAGCOORD, op);
            }
            for (uint32_t q = 0; q < nfv; q++)
                if (has_result(op) && w[i + 2] != fcvec[q] && uses(&w[i], fcvec[q], 1) && !(op == OpCompositeExtract && wc == 5 && w[i + 3] == fcvec[q] && w[i + 4] <= 1)) NO(ETR_POST_W_FRAGCOORD, op);
                else if (!has_result(op) && uses(&w[i], fcvec[q], 0)) NO(ETR_POST_W_FRAGCOORD, op);
        }
        i += wc;
    }
    if (!o->returns) NO(ETR_POST_W_OP, OpReturn);
    o->fragcoord = fc; o->out_var = out; o->main_fn = m.main_fn;
#undef NO
done:
    mod_free(&m); o->why = why;
    return why;
}

// ---------------------------------------------------------------- the rewrite
typedef struct { uint32_t *p; size_t n, cap; int bad; } vec;
static void put(vec *v, const uint32_t *x, size_t k) {
    if (v->n + k > v->cap) { size_t c = v->cap ? v->cap * 2 : 1024; while (c < v->n + k) c *= 2; uint32_t *q = realloc(v->p, c * 4); if (!q) { v->bad = 1; return; } v->p = q; v->cap = c; }
    memcpy(v->p + v->n, x, k * 4); v->n += k;
}
#define EMIT(v, op, ...) do { const uint32_t a_[] = {0, __VA_ARGS__}; uint32_t b_[sizeof a_ / 4]; memcpy(b_, a_, sizeof a_); b_[0] = (uint32_t)(sizeof a_ / 4) << 16 | (op); put((v), b_, sizeof a_ / 4); } while (0)

size_t etr_vkn_post_fs2cs(const uint32_t *w, size_t n, uint32_t set, uint32_t binding, uint32_t fmt, uint32_t **outp, etr_vkn_post_fs *o) {
    etr_vkn_post_fs local; if (!o) o = &local;
    *outp = NULL;
    if (etr_vkn_post_fs_class(w, n, o)) return 0;
    int ext = 0;
    { static const uint8_t k_ext[10] = {0, 0, 0, 0, 0, 0, 1, 1, 1, 1}; if (!fmt || fmt > 9 || fmt == 5) { o->why = ETR_POST_W_FORMAT; return 0; } ext = k_ext[fmt]; }
    mod m; if ((o->why = mod_read(&m, w, n))) { mod_free(&m); return 0; }
    const uint32_t fc = o->fragcoord, out = o->out_var;
    // the types the prologue needs: every scalar / vector type is declared once in a module, so an existing one is reused
    uint32_t t_void = 0, t_bool = 0, t_uint = 0, t_int = 0, t_float = 0, t_v4 = 0, t_uv3 = 0, t_iv2 = 0, t_img = 0, id = m.bound;
    for (uint32_t k = 1; k < m.bound; k++) {
        const tinfo *t = &m.t[k];
        if (t->op == OpTypeVoid) t_void = k; else if (t->op == OpTypeBool) t_bool = k;
        else if (t->op == OpTypeInt && t->a == 32) { if (t->b) t_int = k; else t_uint = k; }
        else if (t->op == OpTypeFloat && t->a == 32) t_float = k;
    }
    for (uint32_t k = 1; k < m.bound; k++) {
        const tinfo *t = &m.t[k];
        if (t->op == OpTypeVector && t->b == 4 && t->a == t_float && t_float) t_v4 = k;
        else if (t->op == OpTypeVector && t->b == 3 && t->a == t_uint && t_uint) t_uv3 = k;
        else if (t->op == OpTypeVector && t->b == 2 && t->a == t_int && t_int) t_iv2 = k;
        else if (t->op == OpTypeImage && t->a == t_float && t_float && t->b == (1u /*2D*/ | 0u << 8 | 0u << 12 | 0u << 16 | 2u << 20) && t->c == fmt) t_img = k;
    }
    if (!t_void || !t_float || !t_v4) { o->why = ETR_POST_W_TYPES; mod_free(&m); return 0; }   // (a fragment shader with a vec4 output has them)
    const int n_bool = !t_bool, n_uint = !t_uint, n_int = !t_int, n_uv3 = !t_uv3, n_iv2 = !t_iv2, n_img = !t_img;
    if (n_bool) t_bool = id++;
    if (n_uint) t_uint = id++;
    if (n_int) t_int = id++;
    if (n_uv3) t_uv3 = id++;
    if (n_iv2) t_iv2 = id++;
    if (n_img) t_img = id++;
    const uint32_t p_gid = id++, v_gid = id++, p_img = id++, v_img = id++, c_half = id++, c_f0 = id++, c_f1 = id++;
    vec v = {0};
    put(&v, w, 5);
    int caps_done = 0, modes_done = 0, decos_done = 0, in_main = 0, prologue = 0;
    uint32_t l_cont = 0, x_img = 0, x_coord = 0, main_label = 0;
    for (size_t i = 5; i < n && !v.bad;) {
        const uint32_t wc = WC(w[i]), op = OP(w[i]);
        if (!caps_done && op != OpCapability) {   // after the last capability
            int have_q = 0, have_e = 0;
            for (size_t j = 5; j < i; j += WC(w[j])) if (OP(w[j]) == OpCapability) { if (w[j + 1] == CapImageQuery) have_q = 1; if (w[j + 1] == CapStorageImageExtendedFormats) have_e = 1; }
            if (!have_q) EMIT(&v, OpCapability, CapImageQuery);
            if (ext && !have_e) EMIT(&v, OpCapability, CapStorageImageExtendedFormats);
            caps_done = 1;
        }
        if (op == OpEntryPoint) {   // the same name; the interface: what it listed minus the two converted variables, plus the invocation id
            uint32_t b[64]; uint32_t k = 0; size_t q = i + 3;
            b[k++] = 0; b[k++] = ModelGLCompute; b[k++] = w[i + 2];
            for (; q < i + wc && k < 60; q++) { b[k++] = w[q]; if (!(w[q] & 0xff000000u) || !(w[q] & 0xff0000u) || !(w[q] & 0xff00u) || !(w[q] & 0xffu)) { q++; break; } }   // the name, to its terminator
            const int all = w[1] >= 0x00010400u;   // SPIR-V 1.4+: the interface lists every global the entry point uses
            for (; q < i + wc && k < 60; q++) if (all || (w[q] != fc && w[q] != out)) b[k++] = w[q];
            b[k++] = v_gid; if (all) b[k++] = v_img;
            b[0] = k << 16 | OpEntryPoint; put(&v, b, k);
            i += wc; continue;
        }
        if (op == OpExecutionMode || op == OpExecutionModeId) { i += wc; continue; }   // (only OriginUpperLeft / EarlyFragmentTests got here)
        if (!modes_done && i > m.ep && op != OpEntryPoint) { EMIT(&v, OpExecutionMode, m.main_fn, ModeLocalSize, ETR_POST_LOCAL, ETR_POST_LOCAL, 1); modes_done = 1; }
        if (op == OpDecorate && wc >= 3 && (w[i + 1] == fc || w[i + 1] == out)) { i += wc; continue; }   // BuiltIn FragCoord, Location 0 and whatever else rode on them
        if (i == m.first_decl && !decos_done) {
            EMIT(&v, OpDecorate, v_gid, DecBuiltIn, BiGlobalInvocationId);
            EMIT(&v, OpDecorate, v_img, DecDescriptorSet, set); EMIT(&v, OpDecorate, v_img, DecBinding, binding); EMIT(&v, OpDecorate, v_img, DecNonReadable);
            decos_done = 1;
        }
        if (op == OpTypePointer && wc == 4 && (w[i + 2] == ScInput || w[i + 2] == ScOutput)) { EMIT(&v, OpTypePointer, w[i + 1], ScPrivate, w[i + 3]); i += wc; continue; }
        if (op == OpVariable && wc >= 4 && (w[i + 2] == fc || w[i + 2] == out) && i < m.first_fn) { EMIT(&v, OpVariable, w[i + 1], w[i + 2], ScPrivate); i += wc; continue; }
        if (i == m.first_fn) {   // our declarations, last before the functions
            if (n_bool) EMIT(&v, OpTypeBool, t_bool);
            if (n_uint) EMIT(&v, OpTypeInt, t_uint, 32, 0);
            if (n_int) EMIT(&v, OpTypeInt, t_int, 32, 1);
            if (n_uv3) EMIT(&v, OpTypeVector, t_uv3, t_uint, 3);
            if (n_iv2) EMIT(&v, OpTypeVector, t_iv2, t_int, 2);
            if (n_img) EMIT(&v, OpTypeImage, t_img, t_float, 1, 0, 0, 0, 2, fmt);
            EMIT(&v, OpTypePointer, p_gid, ScInput, t_uv3); EMIT(&v, OpVariable, p_gid, v_gid, ScInput);
            EMIT(&v, OpTypePointer, p_img, ScUniformConstant, t_img); EMIT(&v, OpVariable, p_img, v_img, ScUniformConstant);
            EMIT(&v, OpConstant, t_float, c_half, 0x3f000000u); EMIT(&v, OpConstant, t_float, c_f0, 0u); EMIT(&v, OpConstant, t_float, c_f1, 0x3f800000u);
        }
        if (op == OpFunction && wc >= 3) in_main = w[i + 2] == m.main_fn;
        if (op == OpFunctionEnd) in_main = 0;
        if (in_main && op == OpLabel && !main_label) { main_label = w[i + 1]; put(&v, &w[i], wc); i += wc; prologue = 1; continue; }
        if (prologue && op != OpVariable && op != OpLine && op != OpNoLine) {   // after the entry block's variables
            const uint32_t g = id++, gx = id++, gy = id++, sz = id++, sx = id++, sy = id++, sxu = id++, syu = id++, bx = id++, by = id++, okc = id++, l_ret = id++;
            const uint32_t fx = id++, fy = id++, hx = id++, hy = id++, fcv = id++, ix = id++, iy = id++;
            l_cont = id++; x_img = id++; x_coord = id++;
            EMIT(&v, OpLoad, t_uv3, g, v_gid); EMIT(&v, OpCompositeExtract, t_uint, gx, g, 0); EMIT(&v, OpCompositeExtract, t_uint, gy, g, 1);
            EMIT(&v, OpLoad, t_img, x_img, v_img); EMIT(&v, OpImageQuerySize, t_iv2, sz, x_img);
            EMIT(&v, OpCompositeExtract, t_int, sx, sz, 0); EMIT(&v, OpCompositeExtract, t_int, sy, sz, 1);
            EMIT(&v, OpBitcast, t_uint, sxu, sx); EMIT(&v, OpBitcast, t_uint, syu, sy);
            EMIT(&v, OpULessThan, t_bool, bx, gx, sxu); EMIT(&v, OpULessThan, t_bool, by, gy, syu); EMIT(&v, OpLogicalAnd, t_bool, okc, bx, by);
            EMIT(&v, OpSelectionMerge, l_cont, 0); EMIT(&v, OpBranchConditional, okc, l_cont, l_ret);
            EMIT(&v, OpLabel, l_ret); EMIT(&v, OpReturn);
            EMIT(&v, OpLabel, l_cont);
            EMIT(&v, OpBitcast, t_int, ix, gx); EMIT(&v, OpBitcast, t_int, iy, gy); EMIT(&v, OpCompositeConstruct, t_iv2, x_coord, ix, iy);
            if (fc) {
                EMIT(&v, OpConvertUToF, t_float, fx, gx); EMIT(&v, OpConvertUToF, t_float, fy, gy);
                EMIT(&v, OpFAdd, t_float, hx, fx, c_half); EMIT(&v, OpFAdd, t_float, hy, fy, c_half);
                EMIT(&v, OpCompositeConstruct, t_v4, fcv, hx, hy, c_f0, c_f1); EMIT(&v, OpStore, fc, fcv);
            }
            prologue = 0;
        }
        if (in_main && op == OpReturn && l_cont) {
            const uint32_t val = id++;
            EMIT(&v, OpLoad, t_v4, val, out); EMIT(&v, OpImageWrite, x_img, x_coord, val);
        }
        if (in_main && op == OpPhi && main_label && l_cont) {   // the entry block's tail is the new block now
            uint32_t b[64]; if (wc > 64) { v.bad = 1; break; }
            memcpy(b, &w[i], wc * 4); for (uint32_t q = 4; q < wc; q += 2) if (b[q] == main_label) b[q] = l_cont;
            put(&v, b, wc); i += wc; continue;
        }
        put(&v, &w[i], wc);
        i += wc;
    }
    mod_free(&m);
    if (v.bad || !l_cont || !decos_done || !modes_done || !caps_done) { free(v.p); o->why = v.bad ? ETR_POST_W_MEM : ETR_POST_W_SPV; return 0; }
    v.p[3] = id;
    *outp = v.p;
    return v.n;
}

// ---------------------------------------------------------------- the vertex stage: a pure copy of its input into gl_Position
int etr_vkn_post_vs_passthrough(const uint32_t *w, size_t n, uint32_t *location) {
    mod m; if (mod_read(&m, w, n)) { mod_free(&m); return 0; }
    int ok = 0;
    if (m.n_ep != 1 || m.model != ModelVertex) goto done;
    // module scope: one input with a location (vec4 float), no output with a location, the position output (a variable with BuiltIn
    // Position, or member 0 of the gl_PerVertex block: OpMemberDecorate struct 0 BuiltIn Position)
    uint32_t in = 0, pos_var = 0, pv_struct = 0, pv_var = 0;
    for (size_t i = 5; i < m.first_fn; i += WC(w[i])) {
        const uint32_t wc = WC(w[i]), op = OP(w[i]);
        if (op == OpMemberDecorate && wc >= 5 && w[i + 3] == DecBuiltIn && w[i + 4] == BiPosition) { if (w[i + 2] != 0) goto done; pv_struct = w[i + 1]; }
        if (op != OpVariable || wc < 4 || w[i + 2] >= m.bound) continue;
        const uint32_t idv = w[i + 2], sc = w[i + 3];
        if (sc == ScInput) {
            if (m.builtin[idv]) continue;   // (VertexIndex and friends: reading them shows as a non-copy below)
            if (in || !m.loc[idv] || !is_vec4f(&m, pointee(&m, w[i + 1]))) goto done;
            in = idv;
        } else if (sc == ScOutput) {
            if (m.loc[idv]) goto done;      // a varying: the fragment stage would read it
            if (m.builtin[idv] == BiPosition + 1) pos_var = idv;
            else if (pv_struct && pointee(&m, w[i + 1]) == pv_struct) pv_var = idv;
        }
    }
    if (!in || (!pos_var && !pv_var)) goto done;
    {   // the entry function: one block, no calls; what ends up in the four components of the position
        enum { S_UNK = 0, S_IN0 = 1 /* .. S_IN0 + 3 */, S_INVEC = 5, S_PIN0 = 6 /* pointer to input component */, S_PPOS0 = 10 /* pointer to position component */, S_PPOSV = 14 };
        uint8_t *sym = calloc(m.bound, 1); uint8_t *var = calloc(m.bound, 1); uint8_t pos[4] = {0, 0, 0, 0};
        if (!sym || !var) { free(sym); free(var); goto done; }
        int inside = 0, labels = 0, bad = 0;
        for (size_t i = m.first_fn; i < n && !bad; i += WC(w[i])) {
            const uint32_t wc = WC(w[i]), op = OP(w[i]);
            if (op == OpFunction && wc >= 3) inside = w[i + 2] == m.main_fn;
            if (op == OpFunctionEnd) inside = 0;
            if (!inside) continue;
#define CI(x) ((x) < m.bound && m.t[(x)].op == OpConstant ? (int)m.t[(x)].b : -1)
            switch (op) {
                case OpLabel: if (++labels > 1) bad = 1; break;
                case OpFunctionCall: case OpBranch: case OpBranchConditional: case OpSwitch: case OpKill: bad = 1; break;
                case OpAccessChain: case OpInBoundsAccessChain: {
                    if (wc < 5 || w[i + 2] >= m.bound) { bad = 1; break; }
                    const uint32_t base = w[i + 3];
                    if (base == in && wc == 5 && CI(w[i + 4]) >= 0 && CI(w[i + 4]) < 4) sym[w[i + 2]] = (uint8_t)(S_PIN0 + CI(w[i + 4]));
                    else if (base == pos_var && pos_var && wc == 5 && CI(w[i + 4]) >= 0 && CI(w[i + 4]) < 4) sym[w[i + 2]] = (uint8_t)(S_PPOS0 + CI(w[i + 4]));
                    else if (base == pv_var && pv_var && wc == 5 && CI(w[i + 4]) == 0) sym[w[i + 2]] = S_PPOSV;
                    else if (base == pv_var && pv_var && wc == 6 && CI(w[i + 4]) == 0 && CI(w[i + 5]) >= 0 && CI(w[i + 5]) < 4) sym[w[i + 2]] = (uint8_t)(S_PPOS0 + CI(w[i + 5]));
                    break;   // (other chains: the block's other members, uniform blocks - unknown values)
                }
                case OpLoad: {
                    if (wc < 4 || w[i + 2] >= m.bound || w[i + 3] >= m.bound) { bad = 1; break; }
                    const uint32_t p = w[i + 3];
                    if (p == in) sym[w[i + 2]] = S_INVEC;
                    else if (sym[p] >= S_PIN0 && sym[p] < S_PIN0 + 4) sym[w[i + 2]] = (uint8_t)(S_IN0 + (sym[p] - S_PIN0));
                    else if (m.sc[p] == ScFunction + 1) sym[w[i + 2]] = var[p];
                    break;
                }
                case OpCompositeExtract: if (wc == 5 && w[i + 2] < m.bound && w[i + 3] < m.bound && sym[w[i + 3]] == S_INVEC && w[i + 4] < 4) sym[w[i + 2]] = (uint8_t)(S_IN0 + w[i + 4]); break;
                case 83 /* OpCopyObject */: if (wc == 4 && w[i + 2] < m.bound && w[i + 3] < m.bound) sym[w[i + 2]] = sym[w[i + 3]]; break;
                case OpStore: {
                    if (wc < 3 || w[i + 1] >= m.bound || w[i + 2] >= m.bound) { bad = 1; break; }
                    const uint32_t p = w[i + 1]; const uint8_t s = sym[w[i + 2]];
                    if (sym[p] >= S_PPOS0 && sym[p] < S_PPOS0 + 4) pos[sym[p] - S_PPOS0] = s >= S_IN0 && s < S_IN0 + 4 ? s : S_UNK;
                    else if (sym[p] == S_PPOSV || (p == pos_var && pos_var)) { for (int k = 0; k < 4; k++) pos[k] = s == S_INVEC ? (uint8_t)(S_IN0 + k) : S_UNK; }
                    else if (m.sc[p] == ScFunction + 1) var[p] = s;
                    else if (p == pv_var && pv_var) bad = 1;   // the whole block at once: not followed
                    break;
                }
                default: break;
            }
#undef CI
        }
        ok = !bad && labels == 1 && pos[0] == S_IN0 && pos[1] == S_IN0 + 1 && pos[2] == S_IN0 + 2 && pos[3] == S_IN0 + 3;
        free(sym); free(var);
    }
    if (ok && location) *location = m.loc[in] - 1;
done:
    mod_free(&m);
    return ok;
}

// The NDC square's corners inside or on the triangle (all three edge functions of one sign): every pixel centre is strictly inside the
// square, so it is strictly inside the triangle - covered whatever the fill rule. NVN's window is OpenGL's (y up): a positive area is CCW.
int etr_vkn_post_tri_covers(const float p[3][4], int cull, int front_ccw) {
    for (int k = 0; k < 3; k++) {
        if (!(p[k][3] == 1.0f) || !(p[k][2] >= 0.0f && p[k][2] <= 1.0f)) return 0;
        if (!(p[k][0] > -1e6f && p[k][0] < 1e6f && p[k][1] > -1e6f && p[k][1] < 1e6f)) return 0;
    }
    const double area = ((double)p[1][0] - p[0][0]) * ((double)p[2][1] - p[0][1]) - ((double)p[2][0] - p[0][0]) * ((double)p[1][1] - p[0][1]);
    if (area == 0) return 0;
    const int front = (area > 0) == (front_ccw != 0);
    if (cull == 3 || (cull == 1 && front) || (cull == 2 && !front)) return 0;
    static const double cx[4] = {-1, 1, -1, 1}, cy[4] = {-1, -1, 1, 1};
    for (int c = 0; c < 4; c++)
        for (int e = 0; e < 3; e++) {
            const float *a = p[e], *b = p[(e + 1) % 3];
            const double f = ((double)b[0] - a[0]) * (cy[c] - a[1]) - ((double)b[1] - a[1]) * (cx[c] - a[0]);
            if (area > 0 ? f < 0 : f > 0) return 0;
        }
    return 1;
}
