// [ETERNAL route B] Package 3.2 (docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.2): route B's own shader library. DM_VK_NATIVE=1 only.
//   DM_VK_NATIVE_SHLIB      1 (default at DM_VK_NATIVE=1) route B's bundle readers take their bundles from here; 0 = each reads the files
//                           itself as before 3.2 (hle_etr_vkn_create.c module thread, _draw.c gbuild, _comp.c work)
//   DM_VK_NATIVE_SHLIB_MB   bundle bytes kept in memory (default 48; the oldest go first; 0 = nothing kept: every load reads the file)
// What it replaces. The packs are the translator's bundles (<packs>/<16 hex digits>.xgs: xbg_game.h xbg_shader_header, the binding
// records, the vertex input locations, the c1 constant bytes, the SPIR-V); the translator's loader is xbg_game.cpp make_shader, which runs
// only after xbg_game_initialize gave it cfg.shader_directory. Route B never needed that initialisation for its shaders: the directory is
// the presenter's (android/vulkan_present.cpp dm_vk_shader_directory, set before either of them starts), the control-section key is the
// pure xbg_shader_key.c, the load-time rewrites are its own chains (hle_etr_vkn_spv.cpp: the translator's pure rewriters in its loader's
// order). Three readers of route B read the files themselves, each with its own copy of the header checks, and none applied the one step
// of the translator's loader that is not a rewrite: spv-override (<parent of packs>/spv-override/<key>.spv replaces the bundle's SPIR-V,
// the diagnostic of offline-optimised modules) - a module that differed from the translator's whenever that directory exists. Now:
//   - one reader with the translator's checks (length 32 B .. 16 MB, magic XGS1, version 1, stage < 6, <= 256 bindings, <= 16 inputs,
//     c1 <= 64 KB, SPIR-V a multiple of 4, header extent = file length), and spv-override as the translator applies it (a file of >= 20
//     bytes, a multiple of 4, SPIR-V magic; the override directory is listed once instead of one open per key);
//   - the bundles are kept (up to DM_VK_NATIVE_SHLIB_MB, the oldest dropped first): a graphics program reads every stage again (gbuild) and the module
//     thread of 1.5 / 2.2 read the same keys - now one read per key; a missing bundle is remembered too;
//   - the census says how many were read, from the cache, overridden, missing, refused, and that the translator's loader was not used.
// The comparison host test dm/host/tests/etr_vkn_shlib_test.cpp (the translator compiled in) checks over the WHOLE pack that what route B
// builds its modules from - this library's bundle + route B's chain of the stage - is word for word what the translator's loader hands to
// vkCreateShaderModule (descriptor set / binding numbers aside: each path lays its sets out itself).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_shlib.h"
#include "hle_ram.h"   // [7.1 3.12]

#define RLX memory_order_relaxed
const char *dm_vk_shader_directory(void) __attribute__((weak));   // android/vulkan_present.cpp

typedef struct { uint32_t magic, version, stage, binding_count, input_count, c1_bytes, spirv_bytes, reserved; } sl_hdr;   // xbg_game.h xbg_shader_header
_Static_assert(sizeof(sl_hdr) == 32, "xbg_shader_header");
enum { BIND_BYTES = 32 };   // xbg_shader_binding

int etr_vkn_shlib_parse(const uint8_t *b, size_t len, etr_shb *o) {
    if (!b || len < sizeof(sl_hdr) || len > 16u * 1024 * 1024) return -1;
    sl_hdr h; memcpy(&h, b, sizeof h);
    if (!(h.magic == 0x31534758 && h.version == 1 && h.stage < 6 && h.binding_count <= 256 && h.input_count <= 16 && h.c1_bytes <= 65536 && h.spirv_bytes % 4 == 0)) return -1;
    const uint64_t off = sizeof h + (uint64_t)h.binding_count * BIND_BYTES + (uint64_t)h.input_count * 4 + h.c1_bytes;
    if (off + h.spirv_bytes != len) return -1;
    if (o) {
        o->stage = h.stage; o->nbind = h.binding_count; o->ninput = h.input_count; o->c1_bytes = h.c1_bytes; o->nwords = h.spirv_bytes / 4;
        o->bind = b + sizeof h; o->inputs = (const uint32_t *)(const void *)(b + sizeof h + (uint64_t)h.binding_count * BIND_BYTES);
        o->c1 = b + sizeof h + (uint64_t)h.binding_count * BIND_BYTES + (uint64_t)h.input_count * 4; o->spirv = b + off;
    }
    return 0;
}

// ---------------------------------------------------------------- the decisions (once), the override listing, the cache
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_dec = -1;           // -1 undecided, 0 off, 1 on
static char g_dir[1024], g_ovr[1100]; static int g_have_dir;
static uint64_t g_cap = 48ull << 20, g_kept;
enum { OV_N = 1024, C_BITS = 15, C_N = 1 << C_BITS };
static uint64_t g_ov[OV_N]; static int g_nov, g_ov_listed;
// st: 0 empty, 1 kept, 2 missing, 3 refused, 4 dropped (a tombstone: probing goes on past it, an insert may take it), 5 [5.5f.6] a temporary
// failure (ENOMEM / EIO / EINTR / EMFILE / EACCES ...: not "no such file", not a bad format): t = the time before which it is not read again
typedef struct { uint64_t key, t; uint8_t *b; uint32_t len; int8_t st; uint8_t ovr; } sl_ent;
static sl_ent *g_c; static uint32_t g_nc, *g_fifo, g_fh, g_ft;   // g_fifo: the kept entries' slots, oldest first (the eviction order)
static _Atomic uint64_t c_calls, c_reads, c_hits, c_miss, c_refused, c_ovr, c_ovr_bad, c_nokeep, c_evict, c_bytes, c_ns;
static _Atomic uint64_t c_trans, c_trans_wait, c_heads, c_head_bytes, c_head_ns, c_head_mem;   // [5.5f.6] temporary failures / [5.5f.10] headers only
enum { HEAD_MAX = 32 + 256 * 32 + 16 * 4 };   // [5.5f.10] the largest header + bindings + inputs a bundle may have
#define RETRY_NS 100000000ull                  // [5.5f.6] a temporary failure: read again after 100 ms (not on every call)
static _Atomic int g_inj_n, g_inj_err;   // [5.5f.6] host tests: the next n reads fail with errno g_inj_err
static int env_int(const char *name, int dflt) { const char *e = getenv(name); return e && *e ? (int)strtol(e, NULL, 0) : dflt; }
static uint64_t sl_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int decide_locked(void) {
    if (g_dec >= 0) return g_dec;
    g_dec = etr_vkn_mode() == 1 && env_int("DM_VK_NATIVE_SHLIB", 1) != 0;
    const int mb = env_int("DM_VK_NATIVE_SHLIB_MB", dm_ram_shlib_mb_default(dm_ram_small())); g_cap = mb > 0 ? (uint64_t)mb << 20 : 0;   // [7.1 3.12] 16 on small RAM
    return g_dec;
}
int etr_vkn_shlib_on(void) { pthread_mutex_lock(&g_mu); const int r = decide_locked(); pthread_mutex_unlock(&g_mu); return r; }
// the directory: the presenter's (it exists before the first program; a call before it does not decide - the next one tries again)
static int dir_locked(void) {
    if (g_have_dir) return 1;
    const char *d = dm_vk_shader_directory ? dm_vk_shader_directory() : NULL;
    if (!d || !*d) return 0;
    snprintf(g_dir, sizeof g_dir, "%s", d);
    const char *cut = strrchr(g_dir, '/');   // spv-override lives next to the packs (xbg_game.cpp spv_override: the parent of shader_directory)
    if (cut) snprintf(g_ovr, sizeof g_ovr, "%.*s/spv-override", (int)(cut - g_dir), g_dir); else snprintf(g_ovr, sizeof g_ovr, "%s/spv-override", g_dir);
    DIR *od = opendir(g_ovr);
    for (struct dirent *e; od && (e = readdir(od));) {
        const size_t n = strlen(e->d_name);
        if (n != 20 || strcmp(e->d_name + 16, ".spv")) continue;
        char hex[17]; memcpy(hex, e->d_name, 16); hex[16] = 0; char *end = NULL; const uint64_t k = strtoull(hex, &end, 16);
        if (end == hex + 16 && g_nov < OV_N) g_ov[g_nov++] = k;
    }
    if (od) closedir(od);
    g_ov_listed = od != NULL; g_have_dir = 1;
    if (!g_c) g_c = calloc(C_N, sizeof *g_c);
    if (!g_fifo) g_fifo = calloc(C_N, sizeof *g_fifo);
    LOG("[vkn] shlib (3.2): DM_VK_NATIVE_SHLIB=1: route B's shader library reads %s itself (the presenter's directory; the translator's loader and xbg_game_initialize are not used), "
        "keeps up to %llu MB of bundles; spv-override %s: %d module%s", g_dir, (unsigned long long)(g_cap >> 20), g_ov_listed ? g_ovr : "(no directory)", g_nov, g_nov == 1 ? "" : "s");
    return 1;
}
static sl_ent *slot_locked(uint64_t key, int add) {   // add: a free slot for the key (st 0) when it has none
    if (!g_c) return NULL;
    sl_ent *tomb = NULL;
    for (uint32_t i = (uint32_t)((key * 0x9e3779b97f4a7c15ull) >> (64 - C_BITS)), n = 0; n < C_N; n++, i = (i + 1) & (C_N - 1)) {
        if (g_c[i].st && g_c[i].st != 4 && g_c[i].key == key) return &g_c[i];
        if (g_c[i].st == 4) { if (!tomb) tomb = &g_c[i]; continue; }
        if (!g_c[i].st) {
            if (!add) return NULL;
            if (tomb) { tomb->st = 0; tomb->key = key; return tomb; }
            if (g_nc >= C_N * 3 / 4) return NULL;
            g_c[i].key = key; g_nc++; return &g_c[i];
        }
    }
    if (add && tomb) { tomb->st = 0; tomb->key = key; return tomb; }
    return NULL;
}
static void evict_locked(uint64_t need) {   // the oldest kept bundles go until `need` more bytes fit under the cap
    while (g_kept + need > g_cap && g_ft != g_fh) {
        sl_ent *o = &g_c[g_fifo[g_ft++ % C_N]];
        if (o->st != 1) continue;
        free(o->b); o->b = NULL; g_kept -= o->len; o->len = 0; o->st = 4;
        atomic_fetch_add_explicit(&c_evict, 1, RLX);
    }
}
// [5.5f.6 / review 18] what a failed read means: RF_MISSING only for a confirmed "no such file" (ENOENT / ENOTDIR / ENAMETOOLONG),
// RF_REFUSED for a size no bundle can have (the format), anything else (ENOMEM, EIO, EINTR, EMFILE, EACCES, a short read) is RF_TRANSIENT:
// not remembered for the run, read again after RETRY_NS (the FUSE Download storage answers like that now and then).
enum { RF_OK, RF_MISSING, RF_REFUSED, RF_TRANSIENT };
static int injected(void) {   // (host tests)
    for (int n = atomic_load(&g_inj_n); n > 0;) if (atomic_compare_exchange_weak(&g_inj_n, &n, n - 1)) { errno = atomic_load(&g_inj_err); return 1; }
    return 0;
}
static int rf_of_errno(int e) { return e == ENOENT || e == ENOTDIR || e == ENAMETOOLONG ? RF_MISSING : RF_TRANSIENT; }
static uint8_t *read_file(const char *path, size_t *len, int *rf) {
    *len = 0; *rf = RF_TRANSIENT;
    if (injected()) { *rf = rf_of_errno(errno); return NULL; }
    FILE *f = fopen(path, "rb"); if (!f) { *rf = rf_of_errno(errno); return NULL; }
    long n = -1;
    if (!fseek(f, 0, SEEK_END)) n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); return NULL; }
    *len = (size_t)n;
    if (n < 32 || n > 16 * 1024 * 1024) { fclose(f); *rf = RF_REFUSED; return NULL; }
    uint8_t *b = malloc((size_t)n);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) *rf = RF_OK;
    return b;
}
// the translator's spv_override: the bundle's SPIR-V replaced by <ovr>/<key>.spv when that file is a SPIR-V module of >= 20 bytes.
// *done: 1 replaced, 0 not (no override / a bad override file: the bundle as it is, as the translator), -1 [5.5f.6] the override file could
// not be read now (a temporary failure: the whole bundle is "temporary" - never served without the override it has)
static uint8_t *apply_override(uint64_t key, uint8_t *b, size_t *len, int *done) {
    *done = 0;
    int listed = 0; for (int i = 0; i < g_nov && !listed; i++) listed = g_ov[i] == key;
    if (!listed) return b;
    char path[1200]; snprintf(path, sizeof path, "%s/%016llx.spv", g_ovr, (unsigned long long)key);
    FILE *f = fopen(path, "rb"); if (!f) { if (rf_of_errno(errno) == RF_TRANSIENT) *done = -1; return b; }
    long n = -1; if (!fseek(f, 0, SEEK_END)) n = ftell(f);
    if (n < 0 || fseek(f, 0, SEEK_SET)) { fclose(f); *done = -1; return b; }
    if (n < 20 || n % 4) { fclose(f); atomic_fetch_add_explicit(&c_ovr_bad, 1, RLX); return b; }
    uint32_t *w = malloc((size_t)n); const int got = w && fread(w, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    if (!got) { free(w); *done = -1; return b; }
    if (w[0] != 0x07230203u) { free(w); atomic_fetch_add_explicit(&c_ovr_bad, 1, RLX); return b; }
    etr_shb s; if (etr_vkn_shlib_parse(b, *len, &s)) { free(w); return b; }
    const size_t head = (size_t)(s.spirv - b), nl = head + (size_t)n;
    uint8_t *o = malloc(nl); if (!o) { free(w); *done = -1; return b; }
    memcpy(o, b, head); memcpy(o + head, w, (size_t)n); free(w);
    sl_hdr h; memcpy(&h, o, sizeof h); h.spirv_bytes = (uint32_t)n; memcpy(o, &h, sizeof h);
    free(b); *len = nl; *done = 1;
    LOG("[vkn] shlib (3.2): spv override %016llx words=%ld (as the translator's loader)", (unsigned long long)key, n / 4);
    return o;
}
static int why_of(int8_t st) { return st == 2 ? ETR_SHL_MISSING : st == 3 ? ETR_SHL_REFUSED : st == 5 ? ETR_SHL_TRANSIENT : ETR_SHL_OK; }
// the outcome of a read (no bundle kept: missing, refused, temporary) into the cache entry of key; under g_mu
static void note_locked(uint64_t key, int st, size_t len) {
    sl_ent *e = slot_locked(key, 1);
    if (!e || (e->st && e->st != 5)) return;   // (another thread recorded it meanwhile)
    if (st == 5) { e->st = 5; e->len = 0; e->t = sl_now() + RETRY_NS; return; }
    e->st = (int8_t)st; e->len = (uint32_t)len;
}
uint8_t *etr_vkn_shlib_bundle(uint64_t key, size_t *len) { return etr_vkn_shlib_bundle_why(key, len, NULL); }
uint8_t *etr_vkn_shlib_bundle_why(uint64_t key, size_t *len, int *why) {
    int wdummy; if (!why) why = &wdummy;
    *len = 0; *why = ETR_SHL_MISSING;
    pthread_mutex_lock(&g_mu);
    const int on = decide_locked(), have = on ? dir_locked() : 0;
    if (on && have) {   // the cache first
        const sl_ent *e = slot_locked(key, 0);
        if (e && e->st == 1) {
            uint8_t *c = malloc(e->len); if (c) memcpy(c, e->b, e->len); *len = c ? e->len : 0; pthread_mutex_unlock(&g_mu);
            atomic_fetch_add_explicit(&c_calls, 1, RLX); atomic_fetch_add_explicit(c ? &c_hits : &c_trans, 1, RLX);
            *why = c ? ETR_SHL_OK : ETR_SHL_TRANSIENT;   // [5.5f.6] (no memory for the copy: temporary)
            return c;
        }
        if (e && e->st == 2) { pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_calls, 1, RLX); atomic_fetch_add_explicit(&c_miss, 1, RLX); return NULL; }
        if (e && e->st == 3) { *len = e->len; *why = ETR_SHL_REFUSED; pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_calls, 1, RLX); atomic_fetch_add_explicit(&c_refused, 1, RLX); return NULL; }
        if (e && e->st == 5 && sl_now() < e->t) {   // [5.5f.6] failed a moment ago: not read again yet
            *why = ETR_SHL_TRANSIENT; pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_calls, 1, RLX); atomic_fetch_add_explicit(&c_trans_wait, 1, RLX); return NULL;
        }
    }
    pthread_mutex_unlock(&g_mu);
    const char *dir = on ? (have ? g_dir : NULL) : (dm_vk_shader_directory ? dm_vk_shader_directory() : NULL);
    if (!dir) return NULL;
    char path[1100]; snprintf(path, sizeof path, "%s/%016llx.xgs", dir, (unsigned long long)key);
    const uint64_t t0 = on ? sl_now() : 0;
    int rf = RF_MISSING; uint8_t *b = read_file(path, len, &rf);
    if (!on) {   // DM_VK_NATIVE_SHLIB=0 / DM_VK_NATIVE != 1: the file as it is (the readers check it themselves, as before)
        *why = rf == RF_OK ? ETR_SHL_OK : rf == RF_MISSING ? ETR_SHL_MISSING : rf == RF_REFUSED ? ETR_SHL_REFUSED : ETR_SHL_TRANSIENT;
        if (rf == RF_MISSING || rf == RF_TRANSIENT) *len = 0;
        return b;
    }
    atomic_fetch_add_explicit(&c_calls, 1, RLX);
    int st = 1, ovr = 0;
    if (rf == RF_MISSING) st = 2;
    else if (rf == RF_TRANSIENT) st = 5;
    else if (!b || etr_vkn_shlib_parse(b, *len, NULL)) { st = 3; free(b); b = NULL; }
    else {
        atomic_fetch_add_explicit(&c_reads, 1, RLX); atomic_fetch_add_explicit(&c_bytes, *len, RLX);
        b = apply_override(key, b, len, &ovr);
        if (ovr < 0) { st = 5; free(b); b = NULL; ovr = 0; }
        else if (ovr) atomic_fetch_add_explicit(&c_ovr, 1, RLX);
    }
    if (st == 1) atomic_fetch_add_explicit(&c_ns, sl_now() - t0, RLX);
    else atomic_fetch_add_explicit(st == 2 ? &c_miss : st == 3 ? &c_refused : &c_trans, 1, RLX);
    pthread_mutex_lock(&g_mu);
    if (st != 1) note_locked(key, st, *len);
    else {
        sl_ent *e = slot_locked(key, 1);
        if (e && (!e->st || e->st == 5)) {
            e->st = 0;
            if (*len <= g_cap) {   // kept, the oldest go first when the cap is reached (a bundle is read again only after it left)
                evict_locked(*len);
                e->b = malloc(*len);
                if (e->b) { memcpy(e->b, b, *len); e->len = (uint32_t)*len; e->st = 1; e->ovr = (uint8_t)ovr; g_kept += *len; if (g_fifo) g_fifo[g_fh++ % C_N] = (uint32_t)(e - g_c); }
            }
            if (!e->st) { e->st = 4; atomic_fetch_add_explicit(&c_nokeep, 1, RLX); }   // not kept (no cap / no memory): a tombstone, read again next time
        }
    }
    pthread_mutex_unlock(&g_mu);
    *why = why_of((int8_t)st);
    if (st != 1) { if (st != 3) *len = 0; return NULL; }
    return b;
}
// [5.5f.10 / review 11] the header + bindings count + input locations without the SPIR-V (the module thread's key registration at
// DM_VK_NATIVE_SPV_KEEP=0 needs only the stage and the inputs; it read and dropped ~280 MB of bundles at the start and filled the cache
// with them). One open + fstat + one pread of at most HEAD_MAX bytes; the same checks as the whole bundle (the extent against the file's
// size); nothing kept (the cache stays for the program builds); missing / refused / temporary remembered as the whole read does. A bundle
// in the cache is answered from it; a key with an spv-override goes through the whole read (its SPIR-V size is the override's).
static void fill_head(const uint8_t *b, const sl_hdr *h, etr_shh *o) {
    o->stage = h->stage; o->nbind = h->binding_count; o->ninput = h->input_count; o->c1_bytes = h->c1_bytes; o->nwords = h->spirv_bytes / 4;
    for (uint32_t q = 0; q < h->input_count && q < 16; q++) memcpy(&o->inputs[q], b + sizeof *h + (uint64_t)h->binding_count * BIND_BYTES + 4ull * q, 4);
}
int etr_vkn_shlib_head(uint64_t key, etr_shh *o) {
    memset(o, 0, sizeof *o);
    pthread_mutex_lock(&g_mu);
    const int on = decide_locked(), have = on ? dir_locked() : 0;
    if (!on || !have) { pthread_mutex_unlock(&g_mu); return -1; }
    const sl_ent *e = slot_locked(key, 0);
    if (e && e->st == 1) {   // kept: from memory
        sl_hdr h; memcpy(&h, e->b, sizeof h); fill_head(e->b, &h, o); o->len = e->len;
        pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_head_mem, 1, RLX); return ETR_SHL_OK;
    }
    if (e && (e->st == 2 || e->st == 3)) { const int w = why_of(e->st); o->len = e->len; pthread_mutex_unlock(&g_mu); return w; }
    if (e && e->st == 5 && sl_now() < e->t) { pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&c_trans_wait, 1, RLX); return ETR_SHL_TRANSIENT; }
    int listed = 0; for (int i = 0; i < g_nov && !listed; i++) listed = g_ov[i] == key;
    pthread_mutex_unlock(&g_mu);
    if (listed) {   // (the diagnostic directory: the whole bundle, as its builds will read it)
        size_t n = 0; int why = ETR_SHL_MISSING; uint8_t *b = etr_vkn_shlib_bundle_why(key, &n, &why);
        if (b) { sl_hdr h; memcpy(&h, b, sizeof h); fill_head(b, &h, o); o->len = n; free(b); }
        else o->len = n;
        return why;
    }
    char path[1100]; snprintf(path, sizeof path, "%s/%016llx.xgs", g_dir, (unsigned long long)key);
    const uint64_t t0 = sl_now();
    uint8_t buf[HEAD_MAX]; int st = 5; size_t got = 0; struct stat sb;
    const int fd = injected() ? -1 : open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) st = rf_of_errno(errno) == RF_MISSING ? 2 : 5;
    else {
        if (!fstat(fd, &sb)) {
            const uint64_t flen = (uint64_t)sb.st_size; o->len = flen;
            if (flen < sizeof(sl_hdr) || flen > 16u * 1024 * 1024) st = 3;
            else {
                const size_t want = flen < HEAD_MAX ? (size_t)flen : HEAD_MAX;
                while (got < want) { const ssize_t r = pread(fd, buf + got, want - got, (off_t)got); if (r < 0 && errno == EINTR) continue; if (r <= 0) break; got += (size_t)r; }
                if (got == want) {
                    sl_hdr h; memcpy(&h, buf, sizeof h);
                    const uint64_t need = sizeof h + (uint64_t)h.binding_count * BIND_BYTES + (uint64_t)h.input_count * 4;
                    const uint64_t off = need + h.c1_bytes;
                    st = h.magic == 0x31534758 && h.version == 1 && h.stage < 6 && h.binding_count <= 256 && h.input_count <= 16 && h.c1_bytes <= 65536 &&
                         h.spirv_bytes % 4 == 0 && off + h.spirv_bytes == flen && need <= got ? 1 : 3;
                    if (st == 1) fill_head(buf, &h, o);
                }
            }
        }
        close(fd);
    }
    atomic_fetch_add_explicit(&c_calls, 1, RLX);
    if (st == 1) { atomic_fetch_add_explicit(&c_heads, 1, RLX); atomic_fetch_add_explicit(&c_head_bytes, got, RLX); atomic_fetch_add_explicit(&c_head_ns, sl_now() - t0, RLX); return ETR_SHL_OK; }
    atomic_fetch_add_explicit(st == 2 ? &c_miss : st == 3 ? &c_refused : &c_trans, 1, RLX);
    pthread_mutex_lock(&g_mu); note_locked(key, st, st == 3 ? o->len : 0); pthread_mutex_unlock(&g_mu);
    if (st != 3) o->len = 0;
    return why_of((int8_t)st);
}
void etr_vkn_shlib_census(void) {
    static uint64_t last;
    const uint64_t calls = atomic_load(&c_calls) + atomic_load(&c_head_mem);
    if (!calls || calls == last) return;
    last = calls;
    pthread_mutex_lock(&g_mu); const uint64_t kept = g_kept; const uint32_t nk = g_fh - g_ft; pthread_mutex_unlock(&g_mu);
    LOG("[vkn] shlib (3.2): bundle requests %llu: read %llu (%.1f MB in %.0f ms), from the library's memory %llu, missing %llu, refused (bad header / extent) %llu, "
        "spv-override %llu (bad override files %llu); kept %u bundles, %.1f MB of %.0f (dropped as the oldest %llu, not kept %llu); the translator's loader: not used; "
        "[5.5f.10] headers only %llu (%.1f KB in %.0f ms, from memory %llu); [5.5f.6] temporary failures %llu (asked again before the retry %llu)",
        (unsigned long long)calls, (unsigned long long)atomic_load(&c_reads), atomic_load(&c_bytes) / 1048576.0, atomic_load(&c_ns) / 1e6, (unsigned long long)atomic_load(&c_hits),
        (unsigned long long)atomic_load(&c_miss), (unsigned long long)atomic_load(&c_refused), (unsigned long long)atomic_load(&c_ovr), (unsigned long long)atomic_load(&c_ovr_bad),
        nk, kept / 1048576.0, g_cap / 1048576.0, (unsigned long long)atomic_load(&c_evict), (unsigned long long)atomic_load(&c_nokeep),
        (unsigned long long)atomic_load(&c_heads), atomic_load(&c_head_bytes) / 1024.0, atomic_load(&c_head_ns) / 1e6, (unsigned long long)atomic_load(&c_head_mem),
        (unsigned long long)atomic_load(&c_trans), (unsigned long long)atomic_load(&c_trans_wait));
}
void etr_vkn_shlib_stats(etr_shl_stats *o) {
    memset(o, 0, sizeof *o);
    o->calls = atomic_load(&c_calls); o->reads = atomic_load(&c_reads); o->bytes = atomic_load(&c_bytes); o->hits = atomic_load(&c_hits);
    o->missing = atomic_load(&c_miss); o->refused = atomic_load(&c_refused); o->transient = atomic_load(&c_trans); o->transient_wait = atomic_load(&c_trans_wait);
    o->heads = atomic_load(&c_heads); o->head_bytes = atomic_load(&c_head_bytes); o->head_mem = atomic_load(&c_head_mem);
}
void etr_vkn_shlib_test_fail(int n, int err) { atomic_store(&g_inj_err, err); atomic_store(&g_inj_n, n); }
void etr_vkn_shlib_test_reset(int on, const char *dir, uint64_t cap_bytes) {
    pthread_mutex_lock(&g_mu);
    for (uint32_t i = 0; g_c && i < C_N; i++) free(g_c[i].b);
    if (g_c) memset(g_c, 0, C_N * sizeof *g_c);
    g_nc = 0; g_kept = 0; g_fh = g_ft = 0; g_nov = 0; g_ov_listed = 0; g_have_dir = 0; g_dec = on; g_cap = cap_bytes;
    (void)dir;
    pthread_mutex_unlock(&g_mu);
}
#endif
