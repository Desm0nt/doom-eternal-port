// [ETERNAL route B acache 3.12] Host test of dm/gfx/vkn/vkn_acache.c (the lazy ASTC cache's files, index, writer; no Vulkan):
//   keys       equal bytes -> equal key; another byte / code / size / format -> another key;
//   roundtrip  puts -> the writer -> gets equal bytes; a duplicate put is skipped; a payload with an all-zero block is never stored;
//   reopen     the index loads again (entries, bytes); a torn index tail and a record with a bad check are dropped and the index rewritten;
//   corrupt    a flipped payload byte fails the checksum: miss, dropped, a new put is read back;
//   evict      a small limit drops the oldest segments; hits of the oldest quarter are copied forward and survive the eviction;
//   queue      a full queue refuses (done called at once), every done runs exactly once;
//   off        DM_GFX_BC_ASTC_CACHE=0 / no directory: mode 0, puts refused, gets miss;
//   threads    4 threads put / get / evict at once (TSan);
//   speed      XXH3-128 key of 64 MB against a memcpy of 64 MB (the price of a key on this PC).
// Build + run: dm/host/tests/etr_vkn_test.sh (with etr_vkn_bc_test).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../vkn.h"
#include "../vkn_acache.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static char g_dir[600];

static void rmdir_all(const char *d) {
    DIR *x = opendir(d); if (!x) return;
    struct dirent *e; char p[800];
    while ((e = readdir(x))) { if (e->d_name[0] == '.') continue; snprintf(p, sizeof p, "%s/%s", d, e->d_name); unlink(p); }
    closedir(x); rmdir(d);
}
static uint64_t mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33; return x; }
static void fill(uint8_t *p, uint64_t n, uint64_t seed) {   // never an all-zero 16-byte block
    for (uint64_t i = 0; i < n; i += 8) { uint64_t v = mix(seed * 0x9e3779b97f4a7c15ull + i); memcpy(p + i, &v, n - i < 8 ? n - i : 8); }
    for (uint64_t i = 0; i + 16 <= n; i += 16) p[i] |= 1;
}
static void key_n(vkn_acache_key *k, uint64_t id) {   // a key over 64 bytes of "BC" derived from id
    uint8_t bc[64]; fill(bc, sizeof bc, id + 1000003); vkn_acache_key_of(k, bc, sizeof bc, 0x44, 16, 16, 7);
}
static atomic_int g_done;
static void done_free(void *p) { atomic_fetch_add(&g_done, 1); free(p); }
static int put_n(uint64_t id, uint64_t bytes) {
    vkn_acache_key k; key_n(&k, id); uint8_t *p = malloc(bytes); fill(p, bytes, id); return vkn_acache_put(&k, p, bytes, done_free, p);
}
static int get_n(uint64_t id, uint64_t bytes) {   // 1 = hit with the right bytes, 0 = miss, -1 = hit with wrong bytes
    vkn_acache_key k; key_n(&k, id); uint8_t *p = malloc(bytes), *w = malloc(bytes); fill(w, bytes, id);
    const int r = vkn_acache_get(&k, p, bytes); const int ok = r == 1 ? (memcmp(p, w, bytes) ? -1 : 1) : 0;
    free(p); free(w); return ok;
}
static void fresh(const char *sub, const char *mb, const char *seg_kb, const char *queue_mb) {
    vkn_acache_reset();
    snprintf(g_dir, sizeof g_dir, "%s", sub);
    setenv("DM_GFX_BC_ASTC_CACHE_DIR", g_dir, 1); setenv("DM_GFX_BC_ASTC_CACHE", "1", 1); setenv("DM_GFX_BC_ASTC_CACHE_FREE_MB", "0", 1);
    if (mb) setenv("DM_GFX_BC_ASTC_CACHE_MB", mb, 1); else unsetenv("DM_GFX_BC_ASTC_CACHE_MB");
    if (seg_kb) setenv("DM_GFX_BC_ASTC_CACHE_SEG_KB", seg_kb, 1); else unsetenv("DM_GFX_BC_ASTC_CACHE_SEG_KB");
    if (queue_mb) setenv("DM_GFX_BC_ASTC_CACHE_QUEUE_MB", queue_mb, 1); else unsetenv("DM_GFX_BC_ASTC_CACHE_QUEUE_MB");
}
static long fsize(const char *name) { char p[800]; snprintf(p, sizeof p, "%s/%s", g_dir, name); struct stat st; return stat(p, &st) ? -1 : (long)st.st_size; }

static void t_keys(void) {
    uint8_t a[256], b[256]; fill(a, sizeof a, 5); memcpy(b, a, sizeof b);
    vkn_acache_key k1, k2;
    vkn_acache_key_of(&k1, a, sizeof a, 0x41, 32, 16, 9); vkn_acache_key_of(&k2, b, sizeof b, 0x41, 32, 16, 9); CHECK(!memcmp(&k1, &k2, sizeof k1));
    b[200] ^= 1; vkn_acache_key_of(&k2, b, sizeof b, 0x41, 32, 16, 9); CHECK(memcmp(&k1, &k2, sizeof k1) != 0);
    vkn_acache_key_of(&k2, a, sizeof a, 0x41, 32, 16, 10); CHECK(memcmp(&k1, &k2, sizeof k1) != 0);   // another encoder
    vkn_acache_key_of(&k2, a, sizeof a, 0x41, 16, 32, 9); CHECK(memcmp(&k1, &k2, sizeof k1) != 0);    // another shape
    vkn_acache_key_of(&k2, a, sizeof a, 0x45, 32, 16, 9); CHECK(memcmp(&k1, &k2, sizeof k1) != 0);    // the sRGB twin
    CHECK(k1.fmtv == VKN_ACACHE_FORMAT);
}
static void t_roundtrip(void) {
    char d[600]; snprintf(d, sizeof d, "%s/rt", getenv("ACACHE_TMP")); rmdir_all(d);
    fresh(d, NULL, NULL, NULL);
    CHECK(vkn_acache_mode() == 1);
    for (int i = 0; i < 100; i++) CHECK(put_n(i, 16 * (1 + i % 37)) == 1);
    vkn_acache_flush();
    vkn_acache_stats s; vkn_acache_get_stats(&s);
    CHECK(s.written == 100); CHECK(s.entries == 100); CHECK(s.segments == 1); CHECK(atomic_load(&g_done) == 100);
    for (int i = 0; i < 100; i++) CHECK(get_n(i, 16 * (1 + i % 37)) == 1);
    CHECK(get_n(5, 16 * 7) == 0);   // the wrong size: a miss (and the entry dropped)
    CHECK(get_n(1000, 64) == 0);
    CHECK(put_n(3, 16 * 4) == 1); vkn_acache_flush(); vkn_acache_get_stats(&s); CHECK(s.dups == 1);
    { vkn_acache_key k; key_n(&k, 500); uint8_t *p = malloc(64); fill(p, 64, 500); memset(p + 32, 0, 16);   // an all-zero block: never stored
      CHECK(vkn_acache_put(&k, p, 64, done_free, p) == 1); vkn_acache_flush(); vkn_acache_get_stats(&s); CHECK(s.rejected == 1); CHECK(!vkn_acache_has(&k)); }
    CHECK(fsize("index.bin") == 64 + 64 * 100);
    // reopen: the same entries (5 was dropped from the table by the size miss, its record is still in the file and comes back)
    fresh(d, NULL, NULL, NULL); CHECK(vkn_acache_mode() == 1); vkn_acache_get_stats(&s);
    CHECK(s.entries == 100); CHECK(s.load_dropped == 0);
    for (int i = 0; i < 100; i += 7) CHECK(get_n(i, 16 * (1 + i % 37)) == 1);
    // a torn tail and a bad record in the middle: both dropped, the index rewritten (64 + 64 x live)
    { char p[800]; snprintf(p, sizeof p, "%s/index.bin", d); int fd = open(p, O_WRONLY | O_APPEND); CHECK(write(fd, "garbage!!", 9) == 9); close(fd);
      fd = open(p, O_RDWR); uint8_t x; CHECK(pread(fd, &x, 1, 64 + 64 * 10 + 3) == 1); x ^= 0x40; CHECK(pwrite(fd, &x, 1, 64 + 64 * 10 + 3) == 1); close(fd); }
    fresh(d, NULL, NULL, NULL); CHECK(vkn_acache_mode() == 1); vkn_acache_get_stats(&s);
    CHECK(s.entries == 99); CHECK(s.load_dropped == 1); CHECK(s.compactions == 1); CHECK(fsize("index.bin") == 64 + 64 * 99);
    int miss = 0; for (int i = 0; i < 100; i++) { const int g = get_n(i, 16 * (1 + i % 37)); CHECK(g >= 0); miss += !g; } CHECK(miss == 1);
    // a flipped payload byte: checksum, dropped, written again
    { char p[800]; snprintf(p, sizeof p, "%s/seg-00000001.bin", d); int fd = open(p, O_RDWR); uint8_t x; CHECK(pread(fd, &x, 1, 0) == 1); x ^= 0x80; CHECK(pwrite(fd, &x, 1, 0) == 1); close(fd); }
    CHECK(get_n(0, 16) == 0); vkn_acache_get_stats(&s); CHECK(s.bad >= 1);
    { vkn_acache_key k; key_n(&k, 0); CHECK(!vkn_acache_has(&k)); }
    CHECK(put_n(0, 16) == 1); vkn_acache_flush(); CHECK(get_n(0, 16) == 1);
    vkn_acache_census();
    vkn_acache_reset();
}
static void t_evict(void) {
    char d[600]; snprintf(d, sizeof d, "%s/ev", getenv("ACACHE_TMP")); rmdir_all(d);
    fresh(d, "1", "128", NULL);   // 1 MB limit, 128 KB segments: about 8 segments live
    CHECK(vkn_acache_mode() == 1);
    for (int i = 0; i < 64; i++) { CHECK(put_n(i, 16384) == 1); if (i % 8 == 7) vkn_acache_flush(); }   // 1 MB
    vkn_acache_flush();
    vkn_acache_stats s; vkn_acache_get_stats(&s);
    printf("evict: entries %llu, %llu segments, %.2f MB, evicted %llu\n", (unsigned long long)s.entries, (unsigned long long)s.segments, s.bytes / 1048576.0, (unsigned long long)s.evicted_segs);
    CHECK(s.bytes <= (1u << 20) + 131072); CHECK(s.segments >= 4);
    // entry 63 is the newest; entries in the oldest segment: read them (copied forward), then push 1 MB more
    int oldest = -1; for (int i = 0; i < 64 && oldest < 0; i++) if (get_n(i, 16384) == 1) oldest = i;
    CHECK(oldest >= 0);
    vkn_acache_flush(); vkn_acache_get_stats(&s); CHECK(s.promoted >= 1);
    for (int i = 64; i < 128; i++) { CHECK(put_n(i, 16384) == 1); if (i % 8 == 7) { vkn_acache_flush(); CHECK(get_n(oldest, 16384) == 1); vkn_acache_flush(); } }
    vkn_acache_flush(); vkn_acache_get_stats(&s);
    CHECK(s.evicted_segs >= 8); CHECK(get_n(oldest, 16384) == 1);   // kept alive by its reads
    int alive = 0; for (int i = 0; i < 64; i++) alive += get_n(i, 16384) == 1;
    printf("evict: after 2 MB more: entries %llu, evicted %llu segments, copied forward %llu, old entries alive %d of 64\n", (unsigned long long)s.entries,
           (unsigned long long)s.evicted_segs, (unsigned long long)s.promoted, alive);
    CHECK(alive < 16);
    // reopen with the files of the evicted segments gone: loads the rest only
    vkn_acache_flush(); vkn_acache_get_stats(&s);
    fresh(d, "1", "128", NULL); CHECK(vkn_acache_mode() == 1); vkn_acache_stats s2; vkn_acache_get_stats(&s2);
    CHECK(s2.entries == s.entries); CHECK(s2.bytes <= s.bytes); CHECK(s2.load_dropped == 0 || s2.compactions == 1);
    vkn_acache_reset();
}
static void t_queue(void) {
    char d[600]; snprintf(d, sizeof d, "%s/q", getenv("ACACHE_TMP")); rmdir_all(d);
    fresh(d, NULL, NULL, "1");
    CHECK(vkn_acache_mode() == 1);
    atomic_store(&g_done, 0);
    int q = 0; for (int i = 0; i < 200; i++) q += put_n(i, 65536);   // 12.5 MB at once into a 1 MB queue
    vkn_acache_flush();
    vkn_acache_stats s; vkn_acache_get_stats(&s);
    printf("queue: queued %d of 200, dropped %llu\n", q, (unsigned long long)s.dropped);
    CHECK(q < 200); CHECK(s.dropped == (uint64_t)(200 - q)); CHECK(atomic_load(&g_done) == 200); CHECK(s.written == (uint64_t)q);
    vkn_acache_reset();
}
static void t_off(void) {
    char d[600]; snprintf(d, sizeof d, "%s/off", getenv("ACACHE_TMP")); rmdir_all(d);
    fresh(d, NULL, NULL, NULL); setenv("DM_GFX_BC_ASTC_CACHE", "0", 1);
    CHECK(vkn_acache_mode() == 0);
    atomic_store(&g_done, 0); CHECK(put_n(1, 64) == 0); CHECK(atomic_load(&g_done) == 1); CHECK(get_n(1, 64) == 0);
    { struct stat st; CHECK(stat(d, &st) != 0); }   // nothing created
    vkn_acache_reset(); unsetenv("DM_GFX_BC_ASTC_CACHE_DIR"); unsetenv("DM_CACHE_DIR"); setenv("DM_GFX_BC_ASTC_CACHE", "1", 1);
    CHECK(vkn_acache_mode() == 0);   // no directory
    vkn_acache_reset();
    setenv("DM_CACHE_DIR", d, 1); CHECK(vkn_acache_mode() == 1);   // DM_CACHE_DIR/astc
    { char p[700]; snprintf(p, sizeof p, "%s/astc/index.bin", d); struct stat st; CHECK(stat(p, &st) == 0); }
    vkn_acache_reset(); unsetenv("DM_CACHE_DIR"); snprintf(g_dir, sizeof g_dir, "%.590s/astc", d); rmdir_all(g_dir); rmdir_all(d);
}
static void *t_thread(void *arg) {
    const uint64_t t = (uint64_t)(uintptr_t)arg;
    for (int i = 0; i < 300; i++) {
        const uint64_t id = t * 100000 + (uint64_t)(i % 120);
        if (i < 120) put_n(id, 4096 + 16 * (id % 64)); else (void)get_n(id, 4096 + 16 * (id % 64));
        if (i % 50 == 0) { vkn_acache_key k; key_n(&k, id); (void)vkn_acache_has(&k); }
    }
    return NULL;
}
static void t_threads(void) {
    char d[600]; snprintf(d, sizeof d, "%s/th", getenv("ACACHE_TMP")); rmdir_all(d);
    fresh(d, "1", "128", NULL);
    CHECK(vkn_acache_mode() == 1);
    pthread_t th[4];
    for (uintptr_t t = 0; t < 4; t++) pthread_create(&th[t], NULL, t_thread, (void *)t);
    for (int t = 0; t < 4; t++) pthread_join(th[t], NULL);
    vkn_acache_flush();
    vkn_acache_stats s; vkn_acache_get_stats(&s);
    printf("threads: written %llu, hits %llu, misses %llu, bad %llu, evicted %llu, dropped %llu\n", (unsigned long long)s.written, (unsigned long long)s.hits,
           (unsigned long long)s.misses, (unsigned long long)s.bad, (unsigned long long)s.evicted_segs, (unsigned long long)s.dropped);
    CHECK(s.bad == 0); CHECK(s.written + s.dropped + s.dups == 480); CHECK(s.hits > 0);
    vkn_acache_reset();
}
static void t_speed(void) {
    const uint64_t n = 64ull << 20; uint8_t *a = malloc(n), *b = malloc(n); fill(a, n, 1); memset(b, 1, n);
    vkn_acache_key k; double best_k = 1e9, best_m = 1e9;
    for (int r = 0; r < 5; r++) {
        uint64_t t0 = vkn_now_ns(); vkn_acache_key_of(&k, a, n, 0x4d, 8192, 8192, 1); const double tk = (vkn_now_ns() - t0) / 1e6;
        t0 = vkn_now_ns(); memcpy(b, a, n); __asm__ volatile("" ::"r"(b) : "memory"); const double tm = (vkn_now_ns() - t0) / 1e6;
        if (tk < best_k) best_k = tk;
        if (tm < best_m) best_m = tm;
    }
    printf("speed: XXH3-128 key of 64 MB %.2f ms (%.1f GB/s), memcpy of 64 MB %.2f ms (%.1f GB/s)\n", best_k, 64 / 1024.0 / (best_k / 1000), best_m, 64 / 1024.0 / (best_m / 1000));
    free(a); free(b);
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!getenv("ACACHE_TMP")) { static char cwd[512]; char *c = getcwd(cwd, sizeof cwd - 32); if (c) strcat(cwd, "/acache-tmp"); setenv("ACACHE_TMP", cwd, 1); }
    mkdir(getenv("ACACHE_TMP"), 0770);
    t_keys(); t_roundtrip(); t_evict(); t_queue(); t_off(); t_threads(); t_speed();
    if (g_fails) { printf("vkn_acache_test: %d of %d checks FAILED\n", g_fails, g_checks); return 1; }
    printf("vkn_acache_test: %d checks passed\n", g_checks);
    return 0;
}
