// [ETERNAL route B] Roadmap step 2.5: the Switch's culling-GS buffer s1 not kept when nobody uses it. Interface: hle_etr_vkn_gsdead.h.
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hle_etr_vkn_gsdead.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed

// ---------------------------------------------------------------- the decision
static int env_val(const char *s, long d) { return s && *s ? (int)strtol(s, NULL, 0) : (int)d; }
int etr_vkn_gsdead_want(const char *native, const char *tricull, const char *gsdead, int cull_on, int fwd_applied, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    if (!env_val(gsdead, 1)) { *why = "DM_VK_NATIVE_GSDEAD=0"; return 0; }
    if (!native || strcmp(native, "1")) { *why = "not route B (DM_VK_NATIVE != 1)"; return 0; }
    if (env_val(tricull, 1) != 1) { *why = "DM_VK_NATIVE_TRICULL is not 1 (the geometry stage runs: it writes the buffer)"; return 0; }
    if (cull_on) { *why = "the compute cull runs (DM_VK_NATIVE_CULL 1 / 2: its kernel writes the buffer, the shading pass reads it)"; return 0; }
    if (!fwd_applied) { *why = "fwd_direct not applied (the shading pass reads the buffer)"; return 0; }
    *why = "the buffer is dead: fwd_direct, the pass-through stage dropped, no compute cull";
    return 1;
}

// ---------------------------------------------------------------- the sink
enum {
    OP_FUNC = 54, OP_FUNCEND = 56, OP_VAR = 59, OP_LOAD = 61, OP_STORE = 62, OP_AC = 65, OP_IBAC = 66, OP_PAC = 67, OP_IBPAC = 70,
    OP_DECORATE = 71, OP_COPYOBJ = 83, OP_CNULL = 46, OP_ALOAD = 227, OP_ASTORE = 228, OP_AXCHG = 229, OP_ACAS = 230, OP_ACASW = 231,
    OP_AINC = 232, OP_AXOR = 242, OP_AFMIN = 5614, OP_AFMAX = 5615, OP_AFADD = 6035
};
enum { D_BINDING = 33, D_BUFFERBLOCK = 3, OP_TPTR = 32, SC_UNIFORM = 2, SC_STORAGE = 12, NT = 32 };
enum { K_KEEP = 0, K_DROP, K_NULL, K_CMP };

int etr_vkn_gsdead_sink(const uint32_t *w, size_t n, uint32_t binding, uint32_t **out, size_t *on, const char **why) {
    const char *dummy; if (!why) why = &dummy;
    *out = NULL; *on = 0;
    if (!w || n < 5 || w[0] != 0x07230203u) { *why = "not SPIR-V"; return -1; }
    const uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) { *why = "bad id bound"; return -1; }
    uint8_t *bind = calloc(bound, 1), *ptr = calloc(bound, 1), *kind = calloc(n, 1);
    uint32_t *pointee = calloc(bound, 4);   // OpTypePointer id -> its pointee (a Uniform variable is a storage block only when that struct is BufferBlock)
    int rc = -1; uint32_t *o = NULL;
    if (!bind || !ptr || !kind || !pointee) { *why = "out of memory"; goto done; }
    for (size_t i = 5; i < n;) {   // pass 1: the ids decorated Binding `binding`
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (!wc || i + wc > n) { *why = "malformed instruction"; goto done; }
        if (op == OP_DECORATE && wc == 4 && w[i + 2] == D_BINDING && w[i + 3] == binding && w[i + 1] < bound) bind[w[i + 1]] |= 1;
        if (op == OP_DECORATE && wc == 3 && w[i + 2] == D_BUFFERBLOCK && w[i + 1] < bound) bind[w[i + 1]] |= 2;
        if (op == OP_TPTR && wc == 4 && w[i + 1] < bound) pointee[w[i + 1]] = w[i + 3];
        i += wc;
    }
    int nvar = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {   // pass 2: the block's variable
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op != OP_VAR || wc < 4 || w[i + 2] >= bound || !(bind[w[i + 2]] & 1) || w[i + 1] >= bound) continue;
        const uint32_t pt = pointee[w[i + 1]];
        if (w[i + 3] == SC_STORAGE || (w[i + 3] == SC_UNIFORM && pt < bound && (bind[pt] & 2))) { ptr[w[i + 2]] = 1; nvar++; }
    }
    if (!nvar) { *why = "no storage block at that binding"; goto done; }
    uint32_t ty[NT]; int nty = 0, nchg = 0, infn = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {   // pass 3: pointers into the block (in order: SPIR-V defines before it uses, OpPhi aside) and their users
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == OP_FUNC) infn = 1;
        if (!infn) continue;
        if (op == OP_FUNCEND) { infn = 0; continue; }
        int k = K_KEEP;
        if ((op == OP_AC || op == OP_IBAC || op == OP_PAC || op == OP_IBPAC || op == OP_COPYOBJ) && wc >= 4 && w[i + 3] < bound && ptr[w[i + 3]]) {
            if (w[i + 2] >= bound) { *why = "bad id"; goto done; }
            ptr[w[i + 2]] = 1;
            for (uint32_t q = 4; q < wc; q++) if (w[i + q] < bound && ptr[w[i + q]]) { *why = "a pointer into the block used as an index"; goto done; }
            continue;
        }
        if (op == OP_LOAD && wc >= 4 && w[i + 3] < bound && ptr[w[i + 3]]) k = K_NULL;
        else if (op == OP_STORE && wc >= 3 && w[i + 1] < bound && ptr[w[i + 1]]) k = K_DROP;
        else if (op == OP_ALOAD && wc == 6 && w[i + 3] < bound && ptr[w[i + 3]]) k = K_NULL;
        else if (op == OP_ASTORE && wc == 5 && w[i + 1] < bound && ptr[w[i + 1]]) k = K_DROP;
        else if ((op == OP_ACAS || op == OP_ACASW) && wc == 9 && w[i + 3] < bound && ptr[w[i + 3]]) k = K_CMP;
        else if ((op == OP_AXCHG || (op >= OP_AINC && op <= OP_AXOR) || op == OP_AFMIN || op == OP_AFMAX || op == OP_AFADD) && wc >= 6 && w[i + 3] < bound && ptr[w[i + 3]]) k = K_NULL;
        if (k == K_KEEP) {   // any other use of a pointer into the block: refused (a literal that happens to equal such an id refuses too - the safe side)
            for (uint32_t q = 1; q < wc; q++) if (w[i + q] < bound && ptr[w[i + q]]) { *why = "a pointer into the block used by another instruction (call, phi, select, array length, copy)"; goto done; }
            continue;
        }
        // the value operands of the access must not be pointers into the block either
        const uint32_t first = (k == K_DROP) ? 2 : 4;
        for (uint32_t q = first; q < wc; q++) if (w[i + q] < bound && ptr[w[i + q]]) { *why = "a pointer into the block stored / passed as a value"; goto done; }
        if (k == K_NULL) {
            int t = 0; while (t < nty && ty[t] != w[i + 1]) t++;
            if (t == nty) { if (nty >= NT) { *why = "too many result types"; goto done; } ty[nty++] = w[i + 1]; }
        }
        kind[i] = (uint8_t)k; nchg++;
    }
    if (!nchg) { rc = 0; *why = "the block is never accessed"; goto done; }
    o = malloc((n + 3u * NT) * 4);
    if (!o) { *why = "out of memory"; goto done; }
    memcpy(o, w, 5 * 4);
    o[3] = bound + (uint32_t)nty;
    size_t m = 5; int put = 0;
    for (size_t i = 5; i < n; i += w[i] >> 16) {
        const uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == OP_FUNC && !put) {   // the null constants, after the last global
            for (int t = 0; t < nty; t++) { o[m++] = 3u << 16 | OP_CNULL; o[m++] = ty[t]; o[m++] = bound + (uint32_t)t; }
            put = 1;
        }
        switch (kind[i]) {
        case K_DROP: break;
        case K_NULL: { int t = 0; while (ty[t] != w[i + 1]) t++; o[m++] = 4u << 16 | OP_COPYOBJ; o[m++] = w[i + 1]; o[m++] = w[i + 2]; o[m++] = bound + (uint32_t)t; break; }
        case K_CMP: o[m++] = 4u << 16 | OP_COPYOBJ; o[m++] = w[i + 1]; o[m++] = w[i + 2]; o[m++] = w[i + 8]; break;
        default: memcpy(o + m, w + i, wc * 4); m += wc;
        }
    }
    if (!put) { free(o); o = NULL; *why = "no function"; goto done; }
    *out = o; *on = m; o = NULL; rc = nchg; *why = "";
done:
    free(o); free(bind); free(ptr); free(kind); free(pointee);
    return rc;
}

// ---------------------------------------------------------------- the run
static int g_applied; static const char *g_why = "not decided (no loader)";
static _Atomic uint64_t c_sunk, c_unused, c_refused;
void etr_vkn_gsdead_note_applied(int applied, const char *why) {
    g_applied = applied; g_why = why ? why : "";
    LOG("[vkn] gsdead [2.5]: DM_VK_NATIVE_GSDEAD: the culling geometry shader's compacted index buffer %s (%s)",
        applied ? "is 64 KB instead of 18 MB; a geometry stage that stays loses its accesses to it" : "keeps its 18 MB", g_why);
}
int etr_vkn_gsdead_applied(void) { return g_applied; }
void etr_vkn_gsdead_note_kept(int rc) { atomic_fetch_add_explicit(rc > 0 ? &c_sunk : rc == 0 ? &c_unused : &c_refused, 1, RLX); }
void etr_vkn_gsdead_census(void) {
    if (!g_applied) return;
    const uint64_t r = atomic_load(&c_refused);
    LOG("%s[vkn] gsdead/10s [2.5]: compacted index buffer 64 KB (18 MB saved); geometry stages that stay: their accesses to it removed %llu, none to remove %llu, refused %llu%s",
        r ? RED : "", (unsigned long long)atomic_load(&c_sunk), (unsigned long long)atomic_load(&c_unused), (unsigned long long)r,
        r ? " (a refused stage writes past the small buffer: name in the red line at its build)" : "");
}
uint64_t etr_vkn_gsdead_stat(const char *nm) {
    if (!strcmp(nm, "sunk")) return atomic_load(&c_sunk);
    if (!strcmp(nm, "unused")) return atomic_load(&c_unused);
    if (!strcmp(nm, "refused")) return atomic_load(&c_refused);
    return 0;
}
void etr_vkn_gsdead_test_reset(int applied) { g_applied = applied; c_sunk = c_unused = c_refused = 0; }
#endif
