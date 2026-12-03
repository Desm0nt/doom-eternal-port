// [ETERNAL route B 5.3 30.11] DM_VK_NATIVE_FSOUT: draws whose fragment stage writes colour targets the pass lacks (hle_etr_vkn_fsout.h has
// why: the s50-12 "r_deferred 0 on a loaded level" picture). The SPIR-V scan runs once per fragment module at the program build
// (hle_etr_vkn_draw.c gbuild); the draw path compares the mask with the engine's target count; this file counts and prints.
#include "hle.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_fsout.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

enum { FS_CTX = 13, FS_KEYS = 8, FS_CTX_DEPTH = 5, FS_CTX_OPAQUE = 7, FS_CTX_EMISSIVE = 10 };
static const char *const k_name[FS_CTX] = {"MAIN", "VIEW_MAIN", "MVP_CULLING", "STREAMING", "CLUSTER_SETUP_SHADOWS", "DEPTH_OCCLUSION",
                                          "CLUSTER_SETUP_TILES", "OPAQUE", "GPU_PARTICLE_SIMULATE", "LIGHTATLAS_FOG_DEFERRED", "EMISSIVE_BLEND",
                                          "POST_PROCESS_GUI", "END_FRAME"};
static int g_on = 1, g_inst;
static _Atomic uint64_t g_n[FS_CTX + 1];   // [FS_CTX] = a context out of range
// the first programs counted: key, context, outputs, targets (written once each under the claim of g_kn)
static _Atomic uint32_t g_kn; static _Atomic uint64_t g_key[FS_KEYS]; static uint8_t g_kctx[FS_KEYS], g_knrt[FS_KEYS]; static uint32_t g_kmask[FS_KEYS];

enum { OP_TYPE_ARRAY = 28, OP_TYPE_POINTER = 32, OP_CONSTANT = 43, OP_VARIABLE = 59, OP_DECORATE = 71, DEC_BUILTIN = 11, DEC_LOCATION = 30, SC_OUTPUT = 3 };

uint32_t etr_vkn_fsout_mask(const uint32_t *w, size_t n) {
    if (!w || n < 5 || w[0] != 0x07230203u) return 0;
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return 0;
    // per id: location + 1 (0 = none), built-in, pointer's pointee (outputs), array length (elements), constant value, output variable's pointer type
    uint32_t *loc = calloc(bound, sizeof *loc), *pte = calloc(bound, sizeof *pte), *alen = calloc(bound, sizeof *alen), *cval = calloc(bound, sizeof *cval),
             *ovar = calloc(bound, sizeof *ovar);
    uint8_t *bi = calloc(bound, 1), *isc = calloc(bound, 1);
    uint32_t m = 0;
    if (!loc || !pte || !alen || !cval || !ovar || !bi || !isc) goto out;
    for (size_t i = 5; i < n;) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) break;
        const uint32_t *a = w + i + 1;
        if (op == OP_DECORATE && wc >= 3 && a[0] < bound) {
            if (a[1] == DEC_LOCATION && wc >= 4) loc[a[0]] = a[2] + 1;
            else if (a[1] == DEC_BUILTIN) bi[a[0]] = 1;
        }
        else if (op == OP_TYPE_POINTER && wc == 4 && a[0] < bound && a[1] == SC_OUTPUT) pte[a[0]] = a[2] + 1;
        else if (op == OP_TYPE_ARRAY && wc == 4 && a[0] < bound && a[2] < bound) alen[a[0]] = a[2] + 1;   // the length's constant id + 1
        else if (op == OP_CONSTANT && wc >= 4 && a[1] < bound) { cval[a[1]] = a[2]; isc[a[1]] = 1; }
        else if (op == OP_VARIABLE && wc >= 4 && a[1] < bound && a[2] == SC_OUTPUT) ovar[a[1]] = a[0] + 1;
        i += wc;
    }
    for (uint32_t id = 1; id < bound; id++) {
        if (!ovar[id] || bi[id] || !loc[id]) continue;
        const uint32_t l = loc[id] - 1, pt = ovar[id] - 1;
        uint32_t cnt = 1;
        if (pt < bound && pte[pt]) {
            const uint32_t ty = pte[pt] - 1;
            if (ty < bound && alen[ty]) { const uint32_t c = alen[ty] - 1; if (c < bound && isc[c] && cval[c] > 0 && cval[c] <= 32) cnt = cval[c]; }
        }
        for (uint32_t k = 0; k < cnt && l + k < 32; k++) m |= 1u << (l + k);
    }
out:
    free(loc); free(pte); free(alen); free(cval); free(ovar); free(bi); free(isc);
    return m;
}

void etr_vkn_fsout_install(void) {
    if (g_inst) return;
    g_inst = 1;
    const char *e = getenv("DM_VK_NATIVE_FSOUT");
    g_on = e && *e && atoi(e) != 0;   // [Р20 release 3.12] diagnostic census off by default (owner: off before the release); =1 on
    LOG("[vkn] fsout [5.3]: DM_VK_NATIVE_FSOUT=%d (%s)", g_on, g_on ? "draws whose fragment stage writes colour targets the pass lacks are counted; the line comes only when there are some"
                                                                    : "off");
}
int etr_vkn_fsout_on(void) { return g_on; }
void etr_vkn_fsout_test_set(int on) {
    g_inst = 1; g_on = on != 0;
    for (int i = 0; i <= FS_CTX; i++) atomic_store(&g_n[i], 0);
    atomic_store(&g_kn, 0); for (int i = 0; i < FS_KEYS; i++) atomic_store(&g_key[i], 0);
}
void etr_vkn_fsout_note(int ctx, uint64_t fs_key, uint32_t out_mask, uint32_t nrt) {
    if (!g_on || !out_mask || !fs_key) return;
    const uint32_t have = nrt >= 32 ? 0xffffffffu : (1u << nrt) - 1;
    if (!(out_mask & ~have)) return;
    // a chunk recorder of P3 (hle_etr_vkn_ctx.h: 13 + split * 4 + chunk; split 0 = the pre-pass, 1 = the shading pass) counts as its pass
    const int c = ctx >= 0 && ctx < FS_CTX ? ctx : ctx >= FS_CTX && ctx < FS_CTX + 8 ? ((ctx - FS_CTX) / 4 ? FS_CTX_OPAQUE : FS_CTX_DEPTH) : FS_CTX;
    atomic_fetch_add_explicit(&g_n[c], 1, RLX);
    // the first FS_KEYS distinct (key, context) pairs
    const uint32_t kn = atomic_load_explicit(&g_kn, memory_order_acquire);
    for (uint32_t k = 0; k < kn && k < FS_KEYS; k++) if (atomic_load_explicit(&g_key[k], memory_order_acquire) == fs_key && g_kctx[k] == (uint8_t)c) return;
    if (kn >= FS_KEYS) return;
    uint32_t want = kn;
    if (!atomic_compare_exchange_strong(&g_kn, &want, kn + 1)) return;   // another thread took the slot: this key comes back at a later draw
    g_kctx[kn] = (uint8_t)c; g_knrt[kn] = (uint8_t)(nrt > 255 ? 255 : nrt); g_kmask[kn] = out_mask;
    atomic_store_explicit(&g_key[kn], fs_key, memory_order_release);
}
uint64_t etr_vkn_fsout_count(int ctx) {
    if (ctx >= 0) return ctx < FS_CTX ? atomic_load_explicit(&g_n[ctx], RLX) : 0;
    uint64_t s = 0; for (int i = 0; i <= FS_CTX; i++) s += atomic_load_explicit(&g_n[i], RLX);
    return s;
}
void etr_vkn_fsout_census(void) {
    if (!g_on) return;
    static uint64_t last;
    const uint64_t all = etr_vkn_fsout_count(-1);
    if (!all || all == last) return;
    char b[900]; int o = 0;
    for (int i = 0; i <= FS_CTX && o < (int)sizeof b - 64; i++) {
        const uint64_t v = atomic_load_explicit(&g_n[i], RLX);
        if (v) o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %llu", o ? ", " : "", i < FS_CTX ? k_name[i] : "(other)", (unsigned long long)v);
    }
    o += snprintf(b + o, sizeof b - (size_t)o, "; programs:");
    const uint32_t kn = atomic_load_explicit(&g_kn, memory_order_acquire);
    for (uint32_t k = 0; k < kn && k < FS_KEYS && o < (int)sizeof b - 80; k++) {
        const uint64_t key = atomic_load_explicit(&g_key[k], memory_order_acquire);
        if (!key) continue;   // the slot is being filled (a program with its own fragment stage always has a key)
        o += snprintf(b + o, sizeof b - (size_t)o, " %016llx in %s (outputs %#x, targets %u)", (unsigned long long)key, g_kctx[k] < FS_CTX ? k_name[g_kctx[k]] : "(other)",
                      g_kmask[k], g_knrt[k]);
    }
    const int bad = atomic_load_explicit(&g_n[FS_CTX_OPAQUE], RLX) || atomic_load_explicit(&g_n[FS_CTX_EMISSIVE], RLX);
    LOG("%s[vkn] fsout [5.3] (since start, +%llu): draws whose fragment stage writes colour targets the pass lacks %llu - %s%s", bad ? RED : "",
        (unsigned long long)(all - last), (unsigned long long)all, b,
        bad ? " (OPAQUE / EMISSIVE: material programs of the other frame scheme, e.g. G-buffer programs after r_deferred changed on a loaded level)" : "");
    last = all;
}
