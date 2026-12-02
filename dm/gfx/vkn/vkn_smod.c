// [ETERNAL route B 1.3 27.11] The shader-module store (vkn_smod.h): the registry of live modules, tokens, the budget, the regen.
#ifdef DM_VKN_CORE
#define VKN_SMOD_IMPL
#include "vkn_smod.h"
#include "vkn.h"
#include "vkn_heap.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { R_BITS = 15, R_N = 1 << R_BITS, VICT = 128 };
typedef struct tok tok;
struct tok { VkShaderModule real; uint64_t hash; uint32_t bytes, pins; vkn_smod_regen_fn fn; void *ctx; tok *prev, *next; uint8_t held; };
typedef struct { uint64_t key, hash; uint32_t bytes; tok *t; } rent;   // key 0 = empty; t: the token of key (NULL = a real module)
static rent *g_r; static uint32_t g_nr;
static tok *g_head, *g_tail;   // the held tokens, most recently used first
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static vkn_smod_stats g_s;     // under g_mu
static int g_keep = -1; static int64_t g_budget = -1;

static void cfg(void) {   // under g_mu
    if (g_keep < 0) { const char *e = getenv("DM_VK_NATIVE_SPV_KEEP"); const int v = e && *e ? atoi(e) : 0; g_keep = v == 1 || v == 2 ? v : 0; }
    if (g_budget < 0) { const char *e = getenv("DM_VK_NATIVE_SPV_MB"); const long v = e && *e ? strtol(e, NULL, 0) : 32; g_budget = (int64_t)(v < 0 ? 0 : v) << 20; }
}
int vkn_smod_keep(void) { pthread_mutex_lock(&g_mu); cfg(); const int k = g_keep; pthread_mutex_unlock(&g_mu); return k; }
static uint64_t words_hash(const uint32_t *w, size_t n) {
    uint64_t h = 0x9e3779b97f4a7c15ull ^ n;
    for (size_t i = 0; i < n; i++) { h = (h ^ w[i]) * 0x100000001b3ull; h ^= h >> 29; }
    return h | 1;   // (0 = no hash)
}
static uint32_t rh(uint64_t k) { return (uint32_t)((k * 0x9e3779b97f4a7c15ull) >> (64 - R_BITS)); }
static rent *rfind(uint64_t k) {   // under g_mu
    if (!g_r || !k) return NULL;
    for (uint32_t i = rh(k), n = 0; n < R_N; n++, i = (i + 1) & (R_N - 1)) { if (g_r[i].key == k) return &g_r[i]; if (!g_r[i].key) return NULL; }
    return NULL;
}
static rent *rput(uint64_t k) {   // under g_mu; NULL = full
    if (!g_r && !(g_r = calloc(R_N, sizeof *g_r))) return NULL;
    if (g_nr >= R_N * 3 / 4) return NULL;
    for (uint32_t i = rh(k);; i = (i + 1) & (R_N - 1)) {
        if (g_r[i].key == k) return &g_r[i];
        if (!g_r[i].key) { memset(&g_r[i], 0, sizeof g_r[i]); g_r[i].key = k; g_nr++; return &g_r[i]; }
    }
}
static void rdel(rent *e) {   // under g_mu: backward-shift deletion (linear probing)
    uint32_t i = (uint32_t)(e - g_r);
    for (uint32_t j = i;;) {
        j = (j + 1) & (R_N - 1);
        if (!g_r[j].key) break;
        const uint32_t h = rh(g_r[j].key);
        if ((j > i && (h <= i || h > j)) || (j < i && h <= i && h > j)) { g_r[i] = g_r[j]; i = j; }
    }
    memset(&g_r[i], 0, sizeof g_r[i]); g_nr--;
}
static void lru_out(tok *t) {   // under g_mu
    if (!t->held) return;
    if (t->prev) t->prev->next = t->next; else g_head = t->next;
    if (t->next) t->next->prev = t->prev; else g_tail = t->prev;
    t->prev = t->next = NULL; t->held = 0;
    g_s.held--; g_s.held_bytes -= t->bytes;
}
static void lru_in(tok *t) {   // under g_mu: at the head (the most recent)
    if (t->held) lru_out(t);
    t->next = g_head; t->prev = NULL; if (g_head) g_head->prev = t; else g_tail = t; g_head = t; t->held = 1;
    g_s.held++; g_s.held_bytes += t->bytes;
}
static int trim(VkShaderModule *v) {   // under g_mu: the least recently used unpinned real modules over the budget (<= VICT)
    int n = 0;
    for (tok *t = g_tail; t && n < VICT && (int64_t)g_s.held_bytes > g_budget;) {
        tok *p = t->prev;
        if (!t->pins) { v[n++] = t->real; g_s.dropped++; g_s.dropped_bytes += t->bytes; lru_out(t); t->real = VK_NULL_HANDLE; }
        t = p;
    }
    return n;
}
static void trim_all(void) {   // no lock held
    VkShaderModule v[VICT];
    for (;;) {
        pthread_mutex_lock(&g_mu); const int n = trim(v); pthread_mutex_unlock(&g_mu);
        for (int i = 0; i < n; i++) vkn_module_destroy(v[i]);
        if (n < VICT) break;
    }
}

void vkn_smod_made(VkShaderModule m, const uint32_t *w, size_t n) {
    if (!m) return;
    // [5.5f.10 / review 31] the hash of the (immutable) words outside g_mu: a whole module's pass held every acquire / LRU / build of
    // another thread (a pipeline built inside a frame waited for a stranger's hash); the mode is read first under a short lock
    pthread_mutex_lock(&g_mu); cfg(); const int keep = g_keep; pthread_mutex_unlock(&g_mu);
    const uint64_t h = keep != 1 && w ? words_hash(w, n) : 0;
    pthread_mutex_lock(&g_mu);
    rent *e = rput((uint64_t)(uintptr_t)m);
    if (!e) g_s.untracked++;
    else {
        e->bytes = (uint32_t)(n * 4); e->hash = h; e->t = NULL;
        g_s.live++; g_s.live_bytes += e->bytes; if (g_s.live_bytes > g_s.peak_bytes) g_s.peak_bytes = g_s.live_bytes;
    }
    pthread_mutex_unlock(&g_mu);
}
int vkn_smod_destroying(VkShaderModule m) {
    if (!m) return 0;
    pthread_mutex_lock(&g_mu);
    rent *e = rfind((uint64_t)(uintptr_t)m);
    if (!e) { pthread_mutex_unlock(&g_mu); return 0; }   // (untracked: a real module made before the registry / when it was full)
    tok *t = e->t;
    if (!t) { g_s.live--; g_s.live_bytes -= e->bytes; rdel(e); pthread_mutex_unlock(&g_mu); return 0; }
    rdel(e); lru_out(t); g_s.tokens--;
    const VkShaderModule real = t->real;
    pthread_mutex_unlock(&g_mu);
    free(t);
    if (real) vkn_module_destroy(real);
    return 1;
}
VkShaderModule vkn_smod_adopt(VkShaderModule real, vkn_smod_regen_fn fn, void *ctx) {
    if (!real || !fn) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_mu); cfg();
    rent *e = g_keep == 1 ? NULL : rfind((uint64_t)(uintptr_t)real);
    tok *t = e && !e->t ? calloc(1, sizeof *t) : NULL;
    rent *te = t ? rput((uint64_t)(uintptr_t)t) : NULL;
    if (!te) { pthread_mutex_unlock(&g_mu); free(t); return VK_NULL_HANDLE; }
    t->real = real; t->hash = e->hash; t->bytes = e->bytes; t->fn = fn; t->ctx = ctx;
    te->t = t; te->bytes = 0;
    g_s.tokens++; g_s.adopted++; lru_in(t);
    pthread_mutex_unlock(&g_mu);
    trim_all();
    return (VkShaderModule)(uintptr_t)t;
}
int vkn_smod_is_token(VkShaderModule m) {
    pthread_mutex_lock(&g_mu); const rent *e = rfind((uint64_t)(uintptr_t)m); const int r = e && e->t; pthread_mutex_unlock(&g_mu);
    return r;
}
int vkn_smod_refill(VkShaderModule tk, VkShaderModule real) {
    if (!real) return -1;
    pthread_mutex_lock(&g_mu);
    rent *e = tk ? rfind((uint64_t)(uintptr_t)tk) : NULL;
    if (!e || !e->t) { pthread_mutex_unlock(&g_mu); vkn_module_destroy(real); return -1; }
    tok *t = e->t;
    const rent *r = rfind((uint64_t)(uintptr_t)real);
    const uint64_t h = r ? r->hash : 0;
    g_s.refills++;
    const int bad = t->hash && h != t->hash;
    if (bad && g_s.mismatch++ < 4)
        vkn_logf(RED "spir-v (1.3): a module made again from the pack differs from the first one (hash %016llx, first %016llx; the new one is %s)",
                 (unsigned long long)h, (unsigned long long)t->hash, t->real ? "destroyed, the kept one used" : "used");
    if (t->real) { if (!bad) g_s.verified++; pthread_mutex_unlock(&g_mu); vkn_module_destroy(real); return 1; }
    t->real = real; if (r) t->bytes = r->bytes; lru_in(t);
    pthread_mutex_unlock(&g_mu);
    return 0;
}
int vkn_smod_acquire(const VkShaderModule *in, VkShaderModule *out, int n) {
    tok *need[8]; int nn = 0, keep;
    pthread_mutex_lock(&g_mu); cfg(); keep = g_keep;
    for (int i = 0; i < n; i++) {
        out[i] = in[i];
        rent *e = in[i] ? rfind((uint64_t)(uintptr_t)in[i]) : NULL;
        if (!e || !e->t) continue;
        tok *t = e->t; t->pins++; out[i] = t->real;
        if (t->real) lru_in(t);
        if ((!t->real || keep == 2) && nn < 8) {   // one regen per owner context
            int dup = 0; for (int k = 0; k < nn; k++) dup |= need[k]->fn == t->fn && need[k]->ctx == t->ctx;
            if (!dup) need[nn++] = t;
        }
    }
    vkn_smod_regen_fn fn[8]; void *ctx[8]; for (int k = 0; k < nn; k++) { fn[k] = need[k]->fn; ctx[k] = need[k]->ctx; }
    pthread_mutex_unlock(&g_mu);
    int fail = 0;
    for (int k = 0; k < nn; k++) {   // (the pinned tokens stay alive: their owner destroys them only with the program)
        const uint64_t t0 = vkn_now_ns(); const int rc = fn[k](ctx[k]); const uint64_t dt = vkn_now_ns() - t0;
        pthread_mutex_lock(&g_mu);
        g_s.regens++; g_s.regen_ns += dt; if (dt > g_s.regen_max_ns) g_s.regen_max_ns = dt;
        if (rc) { const uint64_t f = g_s.regen_fail++; if (f < 4) vkn_logf(RED "spir-v (1.3): the modules of a program could not be made again from the pack (%d): its pipeline build fails", rc); }
        pthread_mutex_unlock(&g_mu);
    }
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < n; i++) {
        rent *e = in[i] ? rfind((uint64_t)(uintptr_t)in[i]) : NULL;
        if (e && e->t) { out[i] = e->t->real; if (!out[i]) fail = 1; }
    }
    if (keep == 2) for (int k = 0; k < nn; k++) if (!need[k]->real) fail = 1;
    pthread_mutex_unlock(&g_mu);
    if (fail) { vkn_smod_release(in, n); for (int i = 0; i < n; i++) out[i] = VK_NULL_HANDLE; return -1; }
    return 0;
}
void vkn_smod_release(const VkShaderModule *in, int n) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < n; i++) {
        rent *e = in[i] ? rfind((uint64_t)(uintptr_t)in[i]) : NULL;
        if (e && e->t && e->t->pins) e->t->pins--;
    }
    pthread_mutex_unlock(&g_mu);
    trim_all();
}
void vkn_smod_stats_get(vkn_smod_stats *s) {
    pthread_mutex_lock(&g_mu); cfg(); *s = g_s; s->keep = g_keep; s->budget = (uint64_t)g_budget; pthread_mutex_unlock(&g_mu);
}
void vkn_smod_test_set(int keep, int64_t budget) {
    pthread_mutex_lock(&g_mu);
    g_keep = keep; g_budget = budget;
    if (!g_s.live && !g_s.tokens) { free(g_r); g_r = NULL; g_nr = 0; g_head = g_tail = NULL; memset(&g_s, 0, sizeof g_s); }
    pthread_mutex_unlock(&g_mu);
}
#endif
