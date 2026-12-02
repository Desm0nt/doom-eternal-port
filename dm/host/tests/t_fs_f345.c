// [5.5f.3 / 5.5f.5] hle_fs.c on WSL (built as DOOM Eternal: DM_GAME_DOOM / DM_GAME_ETERNAL), by fs_audio_wsl_test.sh, plain / ASan+UBSan.
// Expected values from the semantics, not from the implementation:
//   ① (review 04) descriptors 4095 and 4096 (the old extent-table bound), for a plain file and for a stripped archive with a .holes table: open,
//     read every byte (the archive reads back its original layout, zeros in the stripped ranges), size (the archive reports its original size),
//     close; under ASan the old table overflowed at 4096 (OpenFile wrote g_hm[4096]) and the archive read back its stripped layout;
//   ② (review 07) a commit whose clone of the working directory hits a readdir error after the first file: the commit is refused, the committed
//     save keeps every byte (hashes of all files), and the next commit (no error) publishes the complete set.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include "../hle_fs.c"

struct dm_flags g_flag; uint64_t g_t0_ns; uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void dm_prof_add(int id, uint64_t ns, uint64_t b) { (void)id; (void)ns; (void)b; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
extern int g_nfail, g_lasterr;                 // t_fs_stub.c: the front end's save-failure notifications
extern int g_inj_readdir_after, g_inj_readdir_fired;   // t_clonefile_inj.c
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL "); } else printf("  ok   "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static void put(const char *p, const void *d, size_t n) { FILE *f = fopen(p, "wb"); fwrite(d, 1, n, f); fclose(f); }
static uint64_t fnv(const void *d, size_t n) { uint64_t h = 0xcbf29ce484222325ull; for (size_t i = 0; i < n; i++) h = (h ^ ((const uint8_t *)d)[i]) * 0x100000001b3ull; return h; }
static uint64_t file_hash(const char *p) { FILE *f = fopen(p, "rb"); if (!f) return 0; static uint8_t b[1 << 16]; size_t k = fread(b, 1, sizeof b, f); fclose(f); return fnv(b, k) ^ k; }

enum { N = 70000 };
static uint8_t orig[N], got[N + 16];
static int one_file(const char *gpath, int want_fd, int holes) {   // open at want_fd, read all, size, close
    uint64_t h = 0; int bad = 0;
    if (h_fs_OpenFile(&h, gpath, MODE_READ) != RES_OK) { printf("    open %s failed\n", gpath); return 1; }
    if ((int)h != want_fd) { printf("    %s opened as fd %d, wanted %d\n", gpath, (int)h, want_fd); bad++; }
    size_t n = 0; memset(got, 0xAA, sizeof got);
    if (h_fs_ReadFile(&n, h, 0, got, N + 16) != RES_OK || n != N || memcmp(got, orig, N)) { printf("    %s fd %d: read %zu bytes, %s\n", gpath, (int)h, n, n == N ? "content differs" : "wrong length"); bad++; }
    if (holes) { size_t k = 0; if (h_fs_ReadFile(&k, h, 30000, got, 100) != RES_OK || k != 100 || memcmp(got, orig + 30000, 100)) { printf("    %s fd %d: read inside the zero range wrong\n", gpath, (int)h); bad++; } }
    int64_t sz = -1; if (h_fs_GetFileSize(&sz, h) != RES_OK || sz != N) { printf("    %s fd %d: size %lld, wanted %d\n", gpath, (int)h, (long long)sz, N); bad++; }
    h_fs_CloseFile(h); dm_fs_rc_drain();   // [6.4] (a RomFS close goes to the closer thread: the number is free once it has closed it)
    return bad;
}

int main(void) {
    char root[1024], rom[1100], p[1200], save[1100], work[1200];
    const char *tmp = getenv("TMPDIR"); snprintf(root, sizeof root, "%s/t_fs_f345.XXXXXX", tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 2; }

    printf("① descriptors 4095 / 4096, plain file and stripped archive (review 04)\n");
    for (long i = 0; i < N; i++) orig[i] = (uint8_t)(i * 131 + (i >> 8) * 7 + 1);
    memset(orig + 30000, 0, 20000);                                   // one zero range in the middle of the archive
    snprintf(rom, sizeof rom, "%s/rom", root); mkdir(rom, 0755);
    snprintf(p, sizeof p, "%s/plain.bin", rom); put(p, orig, N);
    snprintf(p, sizeof p, "%s/arch.bin", rom); { FILE *f = fopen(p, "wb"); fwrite(orig, 1, 30000, f); fwrite(orig + 50000, 1, N - 50000, f); fclose(f); }
    snprintf(p, sizeof p, "%s/arch.bin.holes", rom); { FILE *f = fopen(p, "w"); fprintf(f, "size %d\n30000 20000\n", N); fclose(f); }
    setenv("DM_ROMFS", rom, 1); unsetenv("DM_ROMFS_OVERLAY");
    CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK, "RomFS mounted");
    struct rlimit rl; getrlimit(RLIMIT_NOFILE, &rl); if (rl.rlim_cur < 8192) { rl.rlim_cur = rl.rlim_max < 8192 ? rl.rlim_max : 8192; setrlimit(RLIMIT_NOFILE, &rl); }
    getrlimit(RLIMIT_NOFILE, &rl);
    if (rl.rlim_cur < 4200) { printf("  SKIP: the descriptor limit is %llu (< 4200)\n", (unsigned long long)rl.rlim_cur); }
    else {
        static int filler[4200]; int nf = 0, fd;
        while ((fd = open("/dev/null", O_RDONLY)) >= 0 && fd < 4094) filler[nf++] = fd;   // the lowest free descriptor is 4095 now
        if (fd >= 0) filler[nf++] = fd;
        int bad = 0; uint64_t h1;
        // the archive at 4095 and the plain file at 4096, then the other way round (each held open while the other is opened)
        for (int round = 0; round < 2; round++) {
            const char *a = round ? "rom:/plain.bin" : "rom:/arch.bin", *b = round ? "rom:/arch.bin" : "rom:/plain.bin";
            if (h_fs_OpenFile(&h1, a, MODE_READ) != RES_OK || (int)h1 != 4095) { printf("    %s not at 4095\n", a); bad++; }
            bad += one_file(b, 4096, round == 1);
            h_fs_CloseFile(h1); dm_fs_rc_drain();
            bad += one_file(a, 4095, round == 0);
        }
        CHECK(!bad, "fd 4095 / 4096: open, every byte, the zero range, the original size, close - archive and plain file (%d wrong)", bad);
        size_t k = 0;
        snprintf(p, sizeof p, "%s/arch.bin", rom); int fd5 = open(p, O_RDONLY), big = dup2(fd5, 5000); close(fd5);
        dm_data_note_fd(big, p); memset(got, 0xAA, 200);
        k = (size_t)dm_data_pread(big, got, 200, 29900);
        CHECK(k == 200 && !memcmp(got, orig + 29900, 200), "a stripped archive at fd 5000 (the prefetch's path, dm_data_note_fd) reads its original layout");
        close(big); g_hm[big] = NULL;
        for (int i = 0; i < nf; i++) close(filler[i]);
    }

    printf("② a commit whose clone hits a readdir error (review 07)\n");
    snprintf(save, sizeof save, "%s/save", root); snprintf(work, sizeof work, "%s.work", save); mkdir(save, 0755);
    snprintf(p, sizeof p, "%s/a", save); put(p, "old-a", 5); snprintf(p, sizeof p, "%s/b", save); put(p, "old-b", 5); snprintf(p, sizeof p, "%s/c", save); put(p, "old-c", 5);
    uint64_t ha = 0, hb = 0, hc = 0;
    snprintf(p, sizeof p, "%s/a", save); ha = file_hash(p); snprintf(p, sizeof p, "%s/b", save); hb = file_hash(p); snprintf(p, sizeof p, "%s/c", save); hc = file_hash(p);
    setenv("DM_SAVE", save, 1); g_nmnt = 0;
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "save mounted (transactional: working directory %s.work)", "save");
    const char *nv[3] = {"new-a", "new-b", "new-c"}, *nm[3] = {"save:/a", "save:/b", "save:/c"};
    int wbad = 0;
    for (int i = 0; i < 3; i++) { uint64_t h; if (h_fs_OpenFile(&h, nm[i], MODE_WRITE) != RES_OK) { wbad++; continue; } h_fs_SetFileSize(h, 5); if (h_fs_WriteFile(h, 0, nv[i], 5, NULL) != RES_OK) wbad++; h_fs_CloseFile(h); }
    CHECK(!wbad, "the game wrote a, b, c into the working directory");
    g_inj_readdir_after = 1; int nf0 = g_nfail;
    Result cr = h_fs_Commit("save");
    CHECK(g_inj_readdir_fired == 1, "the injected readdir error fired during the commit's clone");
    CHECK(cr != RES_OK, "the commit is refused (result %#x)", cr);
    uint64_t ha2, hb2, hc2;
    snprintf(p, sizeof p, "%s/a", save); ha2 = file_hash(p); snprintf(p, sizeof p, "%s/b", save); hb2 = file_hash(p); snprintf(p, sizeof p, "%s/c", save); hc2 = file_hash(p);
    CHECK(ha2 == ha && hb2 == hb && hc2 == hc, "the committed save keeps every byte (hashes of a, b, c unchanged)");
    snprintf(p, sizeof p, "%s.new", save); CHECK(access(p, F_OK) != 0, "no half copy left (%s.new)", "save");
    (void)nf0;
    CHECK(h_fs_Commit("save") == RES_OK, "the next commit (no error) succeeds");
    int nbad = 0; for (int i = 0; i < 3; i++) { snprintf(p, sizeof p, "%s/%c", save, 'a' + i); FILE *f = fopen(p, "rb"); char b[8] = {0}; if (!f || fread(b, 1, 5, f) != 5 || memcmp(b, nv[i], 5)) nbad++; if (f) fclose(f); }
    CHECK(!nbad, "it publishes the complete new set a, b, c (%d wrong)", nbad);

    char cmd[1200]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); if (system(cmd)) {}
    printf("== %d checks, %d failed ==\n", checks, fails);
    return fails != 0;
}
