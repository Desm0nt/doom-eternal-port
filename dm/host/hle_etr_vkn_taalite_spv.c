// [ETERNAL route B, roadmap 5.7 2.12] Our own fragment modules of the TAA resolve and of the last pass: the table, the interface check.
// What and why: hle_etr_vkn_taalite_spv.h and the .frag files; the words are hle_etr_vkn_taalite_spv.inc (dm/host/tests/taalite/gen.py).
#include "hle_etr_vkn_taalite_spv.h"
#include <stdio.h>
#include <string.h>

#include "hle_etr_vkn_taalite_spv.inc"

enum { T_CIS = 1, T_UBO = 6 };                     // VkDescriptorType: combined image sampler, uniform buffer
enum { S_SUPPORT = 1, S_UNIFORM = 2, S_C1 = 4, S_TEX_UBO = 9 };   // the translator's binding sources (hle_etr_vkn_draw.c)
#define BW(bank, word) ((uint32_t)(bank) << 16 | (uint32_t)(word))
// texture slots: the bank word the handle is read from (xbg_shader_binding.slot); blocks: the NVN slot (uniform) / 0 (c1)
static const etr_tl_res k_taa[] = {
    {10, T_CIS, S_TEX_UBO, BW(3, 9)},      // the scene
    {22, T_CIS, S_TEX_UBO, BW(5, 1021)},   // depth
    {28, T_CIS, S_TEX_UBO, BW(3, 8)},      // velocity
    {34, T_CIS, S_TEX_UBO, BW(5, 1014)},   // the scene before the translucent pass
    {40, T_CIS, S_TEX_UBO, BW(3, 10)},     // history
    {46, T_UBO, S_UNIFORM, 2},             // the view block (bank 5)
    {52, T_UBO, S_C1, 0},                  // the module's constants
    {58, T_UBO, S_UNIFORM, 0},             // the instance block (bank 3)
};
static const etr_tl_res k_up[] = {
    {10, T_CIS, S_TEX_UBO, BW(3, 16)},     // the post result
    {16, T_CIS, S_TEX_UBO, BW(3, 17)},     // the interface layer
    {22, T_UBO, S_UNIFORM, 0},             // the instance block
    {28, T_UBO, S_C1, 0},                  // the module's constants
};
static const struct { uint64_t key; const char *name; const uint32_t *w; size_t n; const etr_tl_res *res; uint32_t nres; } k_tab[ETR_TL_N] = {
    {0x878e6df8b2c02192ull, "drawtaa", k_taalite_taa, sizeof k_taalite_taa / 4, k_taa, sizeof k_taa / sizeof *k_taa},
    {0x075e875d58d544baull, "drawviewcolorupsample", k_taalite_up, sizeof k_taalite_up / 4, k_up, sizeof k_up / sizeof *k_up},
};

int etr_vkn_taalite_kind(uint64_t fs_key) { for (int i = 0; i < ETR_TL_N; i++) if (k_tab[i].key == fs_key) return i; return -1; }
uint64_t etr_vkn_taalite_key(int kind) { return kind >= 0 && kind < ETR_TL_N ? k_tab[kind].key : 0; }
const char *etr_vkn_taalite_name(int kind) { return kind >= 0 && kind < ETR_TL_N ? k_tab[kind].name : "?"; }
const uint32_t *etr_vkn_taalite_words(int kind, size_t *n) {
    if (kind < 0 || kind >= ETR_TL_N) { if (n) *n = 0; return NULL; }
    if (n) *n = k_tab[kind].n;
    return k_tab[kind].w;
}
const etr_tl_res *etr_vkn_taalite_res(int kind, uint32_t *n) {
    if (kind < 0 || kind >= ETR_TL_N) { if (n) *n = 0; return NULL; }
    if (n) *n = k_tab[kind].nres;
    return k_tab[kind].res;
}
const char *etr_vkn_taalite_why(int w) {
    static const char *const t[ETR_TL_W_N] = {"fits", "not one of ours", "a resource of ours is not in the bundle", "another descriptor type",
                                              "another source / slot", "a binding array"};
    return w >= 0 && w < ETR_TL_W_N ? t[w] : "?";
}
int etr_vkn_taalite_iface(int kind, const void *binds, uint32_t nbind, char *why, size_t wn) {
    if (why && wn) why[0] = 0;
    if (kind < 0 || kind >= ETR_TL_N || (!binds && nbind)) return ETR_TL_W_KIND;
    const uint8_t *b = binds;
    for (uint32_t r = 0; r < k_tab[kind].nres; r++) {
        const etr_tl_res *x = &k_tab[kind].res[r]; int found = 0, rc = ETR_TL_OK;
        for (uint32_t i = 0; i < nbind && !found; i++) {
            uint32_t v[8]; memcpy(v, b + 32ull * i, 32);   // binding, type, count, bytes, source, slot, sampler_slot, flags
            if (v[0] != x->binding) continue;
            found = 1;
            if (v[1] != x->type) rc = ETR_TL_W_TYPE;
            else if (v[2] != 1) rc = ETR_TL_W_COUNT;
            else if (v[4] != x->source || v[5] != x->slot) rc = ETR_TL_W_SOURCE;
            if (rc) {
                if (why && wn) snprintf(why, wn, "binding %u: type %u count %u source %u slot %#x (ours: type %u source %u slot %#x)", v[0], v[1], v[2], v[4], v[5], x->type, x->source, x->slot);
                return rc;
            }
        }
        if (!found) { if (why && wn) snprintf(why, wn, "binding %u", x->binding); return ETR_TL_W_MISSING; }
    }
    return ETR_TL_OK;
}
