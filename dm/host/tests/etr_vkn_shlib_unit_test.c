// [ETERNAL route B 3.2] Unit test of dm/host/hle_etr_vkn_shlib.c (x86 Linux, WSL gcc) on bundles it writes itself into /tmp: the header
// and extent checks (the translator's), missing / refused remembered, the cache (hits, the oldest dropped at the cap, a bundle bigger than
// the cap not kept), spv-override (a valid module replaces the SPIR-V and the header's size; a bad one is ignored), DM_VK_NATIVE_SHLIB=0
// and DM_VK_NATIVE != 1: the file as it is (no checks, no override, no cache), 4 threads reading the same keys (TSan).
// Build + run: dm/host/tests/etr_vkn_test.sh.
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../hle_etr_vkn_shlib.h"

static int g_checks, g_fails;
#define CHECK(c) do { __atomic_add_fetch(&g_checks, 1, __ATOMIC_RELAXED); if (!(c)) { __atomic_add_fetch(&g_fails, 1, __ATOMIC_RELAXED); printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
static char g_dir[320], g_root[256]; static int g_mode = 1;
const char *dm_vk_shader_directory(void) { return g_dir; }
int etr_vkn_mode(void) { return g_mode; }

typedef struct { uint32_t magic, version, stage, binding_count, input_count, c1_bytes, spirv_bytes, reserved; } hdr;
static size_t make(uint64_t key, uint32_t stage, uint32_t nwords, int bad) {   // a bundle: 2 bindings, 1 input, 16 c1 bytes, SPIR-V of nwords
    const size_t len = sizeof(hdr) + 2 * 32 + 4 + 16 + 4ull * nwords;
    uint8_t *b = calloc(1, len); hdr h = {0x31534758, 1, stage, 2, 1, 16, 4 * nwords, 0};
    if (bad == 1) h.version = 2;   // a wrong version
    if (bad == 2) h.spirv_bytes += 4;   // an extent that does not match the file
    memcpy(b, &h, sizeof h); memset(b + sizeof h, 0x11, 64); b[sizeof h + 64] = 3; memset(b + sizeof h + 68, 0x22, 16);
    uint32_t *w = (uint32_t *)(void *)(b + sizeof h + 84); w[0] = 0x07230203; for (uint32_t i = 1; i < nwords; i++) w[i] = (uint32_t)key ^ i;
    char p[400]; snprintf(p, sizeof p, "%s/%016llx.xgs", g_dir, (unsigned long long)key);
    FILE *f = fopen(p, "wb"); fwrite(b, 1, len, f); fclose(f); free(b);
    return len;
}
static void *reader(void *arg) {
    const int t = (int)(intptr_t)arg;
    for (int r = 0; r < 200; r++) { const uint64_t k = 0x100 + (uint64_t)((r * 7 + t) % 40); size_t n = 0; uint8_t *b = etr_vkn_shlib_bundle(k, &n); etr_shb s;
        CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.stage == (uint32_t)(k % 5) && s.nwords == 64); free(b); }
    return NULL;
}
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    { const char *td = getenv("TMPDIR"); snprintf(g_root, sizeof g_root, "%s/etr_vkn_shlib_unit_%d", td && *td ? td : "/tmp", (int)getpid()); }   // [5.5f.6] TMPDIR (/dev/shm: nothing on C:)
    mkdir(g_root, 0755);
    snprintf(g_dir, sizeof g_dir, "%s/shaders", g_root); mkdir(g_dir, 0755);
    const size_t l1 = make(0x1, 0, 64, 0); make(0x2, 4, 32, 1); make(0x3, 5, 32, 2); make(0x4, 4, 1000, 0);
    for (uint64_t k = 0x100; k < 0x100 + 40; k++) make(k, (uint32_t)(k % 5), 64, 0);
    // spv-override of 0x4: 21 words (valid), of 0x1: a file of 18 bytes (ignored)
    char od[300], p[400]; snprintf(od, sizeof od, "%s/spv-override", g_root); mkdir(od, 0755);
    { uint32_t w[21] = {0x07230203}; for (int i = 1; i < 21; i++) w[i] = 0xabc0u + (uint32_t)i; snprintf(p, sizeof p, "%s/%016llx.spv", od, 0x4ull); FILE *f = fopen(p, "wb"); fwrite(w, 4, 21, f); fclose(f); }
    { uint8_t junk[18] = {0}; snprintf(p, sizeof p, "%s/%016llx.spv", od, 0x1ull); FILE *f = fopen(p, "wb"); fwrite(junk, 1, 18, f); fclose(f); }
    // ---- off (DM_VK_NATIVE_SHLIB=0): the file as it is
    setenv("DM_VK_NATIVE_SHLIB", "0", 1);
    CHECK(etr_vkn_shlib_on() == 0);
    { size_t n = 0; uint8_t *b = etr_vkn_shlib_bundle(0x2, &n); CHECK(b && n > 0); free(b);   // a bad header still comes back (the readers check)
      b = etr_vkn_shlib_bundle(0x4, &n); etr_shb s; CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 1000); free(b);   // no override
      b = etr_vkn_shlib_bundle(0x999, &n); CHECK(!b && n == 0); }
    // ---- on, a 64 KB cap
    etr_vkn_shlib_test_reset(1, NULL, 64u << 10);
    CHECK(etr_vkn_shlib_on() == 1);
    { size_t n = 0; uint8_t *b = etr_vkn_shlib_bundle(0x1, &n); etr_shb s;
      CHECK(b && n == l1 && !etr_vkn_shlib_parse(b, n, &s) && s.stage == 0 && s.nbind == 2 && s.ninput == 1 && s.inputs[0] == 3 && s.c1_bytes == 16 && s.c1[0] == 0x22 && s.nwords == 64);
      free(b);
      b = etr_vkn_shlib_bundle(0x2, &n); CHECK(!b && n > 0);   // version 2: refused (the translator's check)
      b = etr_vkn_shlib_bundle(0x3, &n); CHECK(!b && n > 0);   // extent: refused
      b = etr_vkn_shlib_bundle(0x999, &n); CHECK(!b && n == 0);
      b = etr_vkn_shlib_bundle(0x999, &n); CHECK(!b && n == 0);   // (remembered)
      b = etr_vkn_shlib_bundle(0x4, &n); CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 21 && ((const uint32_t *)(const void *)s.spirv)[20] == 0xabc0u + 20 && s.c1[0] == 0x22);   // overridden
      free(b);
      b = etr_vkn_shlib_bundle(0x4, &n); CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 21); free(b);   // (from memory: the overridden one)
      // a file changed on disk after it was kept: the kept bundle is served (one read per key)
      make(0x1, 0, 80, 0); b = etr_vkn_shlib_bundle(0x1, &n); CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 64); free(b);
      // 40 bundles of ~0.4 KB in a 64 KB cap: all kept; then 1000-word ones push out the oldest
      for (uint64_t k = 0x100; k < 0x100 + 40; k++) { b = etr_vkn_shlib_bundle(k, &n); CHECK(b); free(b); }
      for (uint64_t k = 0x200; k < 0x200 + 20; k++) { make(k, 4, 1000, 0); b = etr_vkn_shlib_bundle(k, &n); CHECK(b && n > 4000); free(b); }
      b = etr_vkn_shlib_bundle(0x1, &n); CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 80); free(b);   // dropped as the oldest: read again (the new file)
      make(0x300, 4, 20000, 0); b = etr_vkn_shlib_bundle(0x300, &n); CHECK(b && n > (64u << 10)); free(b);   // bigger than the cap: served, not kept
    }
    // ---- [5.5f.6 / review 18] a temporary failure is not remembered: an unreadable bundle (EACCES - the storage's answer, not "no such
    //      file") comes back once it is readable again (not before the retry pause: no read per call); a missing one stays missing
    { size_t n = 0; char bp[400]; snprintf(bp, sizeof bp, "%s/%016llx.xgs", g_dir, 0x500ull); make(0x500, 4, 64, 0);
      if (chmod(bp, 0) == 0 && access(bp, R_OK) != 0) {
          uint8_t *b = etr_vkn_shlib_bundle(0x500, &n); CHECK(!b);
          chmod(bp, 0644);
          usleep(150000);   // (past the retry pause)
          b = etr_vkn_shlib_bundle(0x500, &n); etr_shb s; CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 64); free(b);
      } else printf("  (skip: chmod 0 does not make the file unreadable here)\n");
      uint8_t *b = etr_vkn_shlib_bundle(0x501, &n); CHECK(!b && n == 0); make(0x501, 4, 64, 0); usleep(150000);
      b = etr_vkn_shlib_bundle(0x501, &n); CHECK(!b && n == 0); }   // a confirmed "no such file": remembered (as before)
    // injected ENOMEM / EIO: "temporary"; asked again before the pause: no read; after it: the bundle (the same process, the same key)
    { make(0x502, 4, 64, 0); size_t n = 0; int why = -1; etr_shl_stats a, z;
      etr_vkn_shlib_test_fail(1, ENOMEM); uint8_t *b = etr_vkn_shlib_bundle_why(0x502, &n, &why); CHECK(!b && n == 0 && why == ETR_SHL_TRANSIENT);
      etr_vkn_shlib_stats(&a); b = etr_vkn_shlib_bundle_why(0x502, &n, &why); etr_vkn_shlib_stats(&z);
      CHECK(!b && why == ETR_SHL_TRANSIENT && z.reads == a.reads && z.transient_wait == a.transient_wait + 1);
      usleep(150000); b = etr_vkn_shlib_bundle_why(0x502, &n, &why); CHECK(b && why == ETR_SHL_OK); free(b);
      make(0x503, 4, 64, 0); etr_vkn_shlib_test_fail(1, EIO); b = etr_vkn_shlib_bundle_why(0x503, &n, &why); CHECK(!b && why == ETR_SHL_TRANSIENT);
      usleep(150000); b = etr_vkn_shlib_bundle_why(0x503, &n, &why); CHECK(b && why == ETR_SHL_OK); free(b);
      b = etr_vkn_shlib_bundle_why(0x999, &n, &why); CHECK(!b && why == ETR_SHL_MISSING);
      b = etr_vkn_shlib_bundle_why(0x2, &n, &why); CHECK(!b && n > 0 && why == ETR_SHL_REFUSED); }
    // ---- [5.5f.10 / review 11] the header only: stage, bindings, inputs, SPIR-V size; at most 8.1 KB read, nothing kept
    { etr_shh h; etr_shl_stats a, z;
      make(0x600, 4, 30000, 0);   // 120 KB of SPIR-V
      etr_vkn_shlib_stats(&a);
      CHECK(etr_vkn_shlib_head(0x600, &h) == ETR_SHL_OK && h.stage == 4 && h.nbind == 2 && h.ninput == 1 && h.inputs[0] == 3 && h.c1_bytes == 16 && h.nwords == 30000 &&
            h.len == 32 + 64 + 4 + 16 + 120000);
      etr_vkn_shlib_stats(&z);
      CHECK(z.heads == a.heads + 1 && z.head_bytes - a.head_bytes <= 32 + 256 * 32 + 64 && z.reads == a.reads && z.bytes == a.bytes);
      size_t n = 0; uint8_t *b = etr_vkn_shlib_bundle(0x600, &n); etr_vkn_shlib_stats(&a);
      CHECK(b && n == h.len && a.reads == z.reads + 1 && a.hits == z.hits); free(b);   // nothing kept by the header read: the build reads it
      CHECK(etr_vkn_shlib_head(0x1, &h) == ETR_SHL_OK && h.stage == 0 && h.nwords == 80);   // 0x1 is kept: from memory
      etr_vkn_shlib_stats(&z); CHECK(z.head_mem == a.head_mem + 1);
      CHECK(etr_vkn_shlib_head(0x777, &h) == ETR_SHL_MISSING && etr_vkn_shlib_head(0x777, &h) == ETR_SHL_MISSING);
      CHECK(etr_vkn_shlib_head(0x2, &h) == ETR_SHL_REFUSED && etr_vkn_shlib_head(0x3, &h) == ETR_SHL_REFUSED);   // a wrong version / extent
      make(0x601, 1, 64, 2); CHECK(etr_vkn_shlib_head(0x601, &h) == ETR_SHL_REFUSED);   // the extent against the file's size
      make(0x602, 0, 64, 0); etr_vkn_shlib_test_fail(1, EINTR); CHECK(etr_vkn_shlib_head(0x602, &h) == ETR_SHL_TRANSIENT);
      CHECK(etr_vkn_shlib_head(0x602, &h) == ETR_SHL_TRANSIENT);   // (before the pause)
      usleep(150000); CHECK(etr_vkn_shlib_head(0x602, &h) == ETR_SHL_OK && h.stage == 0 && h.nwords == 64);
      CHECK(etr_vkn_shlib_head(0x4, &h) == ETR_SHL_OK && h.nwords == 21); }   // spv-override: the override's size
    // ---- 4 threads
    pthread_t t[4]; for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, reader, (void *)(intptr_t)i); for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    etr_vkn_shlib_census();
    // ---- DM_VK_NATIVE=2: off whatever DM_VK_NATIVE_SHLIB says
    unsetenv("DM_VK_NATIVE_SHLIB"); g_mode = 2; etr_vkn_shlib_test_reset(-1, NULL, 64u << 10);
    CHECK(etr_vkn_shlib_on() == 0);
    { size_t n = 0; uint8_t *b = etr_vkn_shlib_bundle(0x4, &n); etr_shb s; CHECK(b && !etr_vkn_shlib_parse(b, n, &s) && s.nwords == 1000); free(b);
      etr_shh h; CHECK(etr_vkn_shlib_head(0x4, &h) == -1); }   // [5.5f.10] off: the caller reads the whole bundle as before
    char cmd[400]; snprintf(cmd, sizeof cmd, "rm -rf %s", g_root); if (system(cmd)) {}
    printf("etr_vkn_shlib_unit_test: %d checks, %d failed\n", g_checks, g_fails);
    return g_fails != 0;
}
