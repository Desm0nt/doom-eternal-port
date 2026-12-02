// [5.5f.11] hle_fs.c on WSL (built as DOOM Eternal: DM_GAME_DOOM / DM_GAME_ETERNAL), by fs_audio_wsl_test.sh, plain / ASan+UBSan / TSan.
// Expected values from the semantics, not from the implementation:
//   ③ (review 13) RomFS opens look a name up without listing its directory again: 200 opens of files in a directory of 203 entries under two
//     overlay layers cost at most a few hundred readdir / lgetxattr calls in all (the old scan: ~one directory pass per open and layer); a
//     missing file / directory is answered without a new listing; names that differ only in case are different files; the first overlay
//     layer wins, a name only in the second layer is found, the directory listing merges the layers; DM_FS_ROMINDEX=0 = the old scan;
//   ④ (review 12) a save commit (slow: a pre-commit hook of 300 ms) does not hold RomFS opens of another thread (they take < 100 ms), while
//     an open on the save mount itself waits for the commit (the save stays serialised).
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
static int g_nreaddir, g_nxattr, g_nopendir;   // the file-system calls of hle_fs.c (counted)
static struct dirent *cnt_readdir(DIR *d) { __atomic_add_fetch(&g_nreaddir, 1, __ATOMIC_RELAXED); return readdir(d); }
static ssize_t cnt_lgetxattr(const char *p, const char *n, void *v, size_t s) { __atomic_add_fetch(&g_nxattr, 1, __ATOMIC_RELAXED); return lgetxattr(p, n, v, s); }
static DIR *cnt_opendir(const char *p) { __atomic_add_fetch(&g_nopendir, 1, __ATOMIC_RELAXED); return opendir(p); }
#define readdir cnt_readdir
#define lgetxattr cnt_lgetxattr
#define opendir cnt_opendir
#include "../hle_fs.c"
#undef readdir
#undef lgetxattr
#undef opendir

struct dm_flags g_flag; uint64_t g_t0_ns; uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void dm_prof_add(int id, uint64_t ns, uint64_t b) { (void)id; (void)ns; (void)b; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL "); } else printf("  ok   "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static void put(const char *p, const char *s) { FILE *f = fopen(p, "wb"); if (f) { fwrite(s, 1, strlen(s), f); fclose(f); } }
static int rd(const char *gpath, char *out, size_t n) {   // open, read, close: 0 = ok
    uint64_t h = 0; if (h_fs_OpenFile(&h, gpath, MODE_READ) != RES_OK) return -1;
    size_t got = 0; memset(out, 0, n); const Result r = h_fs_ReadFile(&got, h, 0, out, n - 1); h_fs_CloseFile(h);
    return r == RES_OK ? 0 : -2;
}
static int calls(void) { return __atomic_load_n(&g_nreaddir, __ATOMIC_RELAXED); }
static int xcalls(void) { return __atomic_load_n(&g_nxattr, __ATOMIC_RELAXED); }

static volatile int g_in_hook;
static void slow_hook(const char *wd) { (void)wd; __atomic_store_n(&g_in_hook, 1, __ATOMIC_RELEASE); usleep(300000); }
static void *committer(void *a) { (void)a; Result r = h_fs_Commit("save"); return (void *)(intptr_t)(r == RES_OK); }

int main(void) {
    char root[1024], p[1400], rom[1100], ov1[1100], ov2[1100], save[1100], buf[64];
    const char *tmp = getenv("TMPDIR"); snprintf(root, sizeof root, "%s/t_fs_f6a.XXXXXX", tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 2; }
    snprintf(rom, sizeof rom, "%s/rom", root); snprintf(ov1, sizeof ov1, "%s/ov1", root); snprintf(ov2, sizeof ov2, "%s/ov2", root);
    mkdir(rom, 0755); mkdir(ov1, 0755); mkdir(ov2, 0755);
    snprintf(p, sizeof p, "%s/dirA", rom); mkdir(p, 0755); snprintf(p, sizeof p, "%s/dirA/sub", rom); mkdir(p, 0755);
    for (int i = 0; i < 200; i++) { char n[16]; snprintf(n, sizeof n, "f%03d", i); snprintf(p, sizeof p, "%s/dirA/%s", rom, n); put(p, n); }
    snprintf(p, sizeof p, "%s/dirA/Mixed", rom); put(p, "Mixed"); snprintf(p, sizeof p, "%s/dirA/mixed", rom); put(p, "mixed");
    snprintf(p, sizeof p, "%s/dirA/sub/deep.bin", rom); put(p, "deep");
    snprintf(p, sizeof p, "%s/dirA", ov1); mkdir(p, 0755); snprintf(p, sizeof p, "%s/dirA/f010", ov1); put(p, "ov1");
    snprintf(p, sizeof p, "%s/dirA", ov2); mkdir(p, 0755); snprintf(p, sizeof p, "%s/dirA/f010", ov2); put(p, "ov2"); snprintf(p, sizeof p, "%s/dirA/only2.bin", ov2); put(p, "only2");
    char ovs[2300]; snprintf(ovs, sizeof ovs, "%s:%s", ov1, ov2);
    setenv("DM_ROMFS", rom, 1); setenv("DM_ROMFS_OVERLAY", ovs, 1); unsetenv("DM_FS_ROMINDEX");

    printf("③ RomFS name lookups (review 13)\n");
    CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK, "RomFS mounted with two overlay layers");
    int bad = 0; const int r0 = calls(), x0 = xcalls(); const uint64_t t0 = now_ns();
    for (int i = 0; i < 200; i++) { char n[16], g[64]; snprintf(n, sizeof n, "f%03d", i); snprintf(g, sizeof g, "rom:/dirA/%s", n);
        if (rd(g, buf, sizeof buf) || strcmp(buf, i == 10 ? "ov1" : n)) bad++; }
    const uint64_t dt = now_ns() - t0; const int nr = calls() - r0, nx = xcalls() - x0;
    printf("     200 opens: %d readdir, %d lgetxattr, %.1f us an open\n", nr, nx, dt / 200 / 1e3);
    CHECK(!bad, "every file has its own content, f010 from the first overlay layer (%d wrong)", bad);
    CHECK(nr < 1000, "200 opens list each directory about once: %d readdir (the old scan: one pass per open and layer)", nr);
    CHECK(nx < 1000, "and ask each name's guest name about once: %d lgetxattr", nx);
    int r1 = calls();
    { uint64_t h; CHECK(h_fs_OpenFile(&h, "rom:/dirA/nope.bin", MODE_READ) == RES_PATH_NOT_FOUND, "a missing file: not found"); }
    { uint64_t h; CHECK(h_fs_OpenFile(&h, "rom:/nodir/x.bin", MODE_READ) == RES_PATH_NOT_FOUND, "a missing directory: not found"); }
    { uint64_t h; CHECK(h_fs_OpenFile(&h, "rom:/nodir/x.bin", MODE_READ) == RES_PATH_NOT_FOUND && h_fs_OpenFile(&h, "rom:/dirA/nope.bin", MODE_READ) == RES_PATH_NOT_FOUND,
                        "asked again: not found"); }
    CHECK(calls() - r1 <= 8, "the misses list nothing they listed before (%d readdir for 4 misses)", calls() - r1);
    CHECK(!rd("rom:/dirA/Mixed", buf, sizeof buf) && !strcmp(buf, "Mixed"), "rom:/dirA/Mixed -> Mixed");
    CHECK(!rd("rom:/dirA/mixed", buf, sizeof buf) && !strcmp(buf, "mixed"), "rom:/dirA/mixed -> mixed (names differing in case are different files)");
    CHECK(rd("rom:/dirA/MIXED", buf, sizeof buf) == -1, "rom:/dirA/MIXED -> not found");
    CHECK(!rd("rom:/dirA/only2.bin", buf, sizeof buf) && !strcmp(buf, "only2"), "a name only in the second layer is found");
    CHECK(!rd("rom:/dirA/sub/deep.bin", buf, sizeof buf) && !strcmp(buf, "deep"), "a file two levels down");
    { int32_t t = -1; CHECK(h_fs_GetEntryType(&t, "rom:/dirA/sub") == RES_OK && t == ENT_DIR, "rom:/dirA/sub is a directory"); }
    {   // the listing merges the layers (dir_snapshot): 200 + Mixed + mixed + sub + only2.bin
        uint64_t dh = 0; int64_t n = 0, total = 0; static DirectoryEntry ents[64];
        CHECK(h_fs_OpenDirectory(&dh, "rom:/dirA", DIRMODE_DIR | DIRMODE_FILE) == RES_OK, "rom:/dirA opened as a directory");
        do { n = 0; if (h_fs_ReadDirectory(&n, ents, dh, 64) != RES_OK) break; total += n; } while (n > 0);
        h_fs_CloseDirectory(dh);
        CHECK(total == 204, "its listing: %lld entries (want 204: the layers merged)", (long long)total);
    }
    {   // DM_FS_ROMINDEX=0: the old scan (a mount made again with the switch)
        setenv("DM_FS_ROMINDEX", "0", 1); g_nmnt = 0;
        CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK, "RomFS mounted again with DM_FS_ROMINDEX=0");
        const int a = calls(); int bad0 = 0;
        for (int i = 150; i < 170; i++) { char n[16], g[64]; snprintf(n, sizeof n, "f%03d", i); snprintf(g, sizeof g, "rom:/dirA/%s", n); if (rd(g, buf, sizeof buf) || strcmp(buf, n)) bad0++; }
        CHECK(!bad0 && calls() - a > 20 * 20, "=0: the same files, by the old scan (%d readdir for 20 opens)", calls() - a);
        unsetenv("DM_FS_ROMINDEX"); g_nmnt = 0;
        CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK, "RomFS mounted again (index on)");
    }

    printf("④ a slow save commit and RomFS opens (review 12)\n");
    snprintf(save, sizeof save, "%s/save", root); mkdir(save, 0755); snprintf(p, sizeof p, "%s/a", save); put(p, "old-a");
    setenv("DM_SAVE", save, 1);
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "save mounted (transactional)");
    { uint64_t h; if (h_fs_OpenFile(&h, "save:/a", MODE_WRITE) == RES_OK) { h_fs_SetFileSize(h, 5); h_fs_WriteFile(h, 0, "new-a", 5, NULL); h_fs_CloseFile(h); } }
    g_dm_pre_commit_hook[0] = slow_hook;
    pthread_t th; pthread_create(&th, NULL, committer, NULL);
    while (!__atomic_load_n(&g_in_hook, __ATOMIC_ACQUIRE)) usleep(1000);
    uint64_t a0 = now_ns(); const int rok = !rd("rom:/dirA/f123", buf, sizeof buf) && !strcmp(buf, "f123"); const uint64_t rom_ms = (now_ns() - a0) / 1000000;
    a0 = now_ns(); const int sok = !rd("save:/a", buf, sizeof buf); const uint64_t save_ms = (now_ns() - a0) / 1000000;
    void *cr = NULL; pthread_join(th, &cr); g_dm_pre_commit_hook[0] = NULL;
    CHECK(rok && rom_ms < 100, "a RomFS open during the commit took %llu ms (the old path lock: ~300 ms)", (unsigned long long)rom_ms);
    CHECK(sok && save_ms >= 150 && !strcmp(buf, "new-a"), "a save open during the commit waited for it: %llu ms, read \"%s\"", (unsigned long long)save_ms, buf);
    CHECK(cr != NULL, "the commit succeeded");
    snprintf(p, sizeof p, "%s/a", save); { FILE *f = fopen(p, "rb"); char b[8] = {0}; if (f) { if (fread(b, 1, 5, f)) {} fclose(f); } CHECK(!strcmp(b, "new-a"), "the committed save has the new a"); }

    char cmd[1200]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); if (system(cmd)) {}
    printf("== %d checks, %d failed ==\n", checks, fails);
    return fails != 0;
}
