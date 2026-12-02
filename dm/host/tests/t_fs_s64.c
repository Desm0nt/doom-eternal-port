// [6.4] hle_fs.c on WSL (built as DOOM Eternal: DM_GAME_DOOM / DM_GAME_ETERNAL), by fs_audio_wsl_test.sh, plain / ASan+UBSan / TSan.
// Expected values from the semantics (Horizon: opening / closing a RomFS file is a table operation of fsp-srv, no storage request), not from
// the implementation. close() / open() / fopen() / posix_fadvise() of hle_fs.c are wrapped: a close can be made slow (a FUSE FLUSH on shared
// storage) or held (only the closer thread's), an open of a ".../slow*" path slow, the ".holes" probes and the fadvise calls counted.
//   ① DM_FS_ROM_ASYNC_CLOSE (default 1): 100 open / read / close of RomFS files whose close() takes 2 ms cost the game's thread far less
//     than with =0 (every close at once: >= 200 ms); the closer did them all; the census counts them on the right side;
//   ② the handle's number stays taken until the closer has closed it (a new open gets another number); a second CloseFile of a handed-over
//     handle is ignored (counted) and does not close the descriptor under the closer; once closed, the number is reused normally;
//   ③ save files and files opened for writing are closed at once (the descriptor is gone when CloseFile returns, the closer held);
//   ④ an archive with "<name>.holes" next to it is still read through its extent table; a file without one is opened with no ".holes"
//     probe (the name index knows the directory); DM_FS_ROMINDEX=0: the probe as before;
//   ⑤ an open() of a RomFS file that takes 300 ms does not hold another thread's RomFS open (index on); with DM_FS_ROMINDEX=0 it does;
//   ⑥ DM_FS_ROM_FADVISE: 0 (default) no call; 2 = SEQUENTIAL on RomFS reads only (not on the save);
//   ⑦ 4 threads x 300 RomFS open / read / close + a writer on the save: every content right, no descriptor left open after the closer drained.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>
static _Atomic int g_close_us, g_close_hold, g_closer_closes, g_holes_probes, g_fadv_calls, g_fadv_last, g_open_slow_us;
static int is_closer(void) { char n[32] = ""; pthread_getname_np(pthread_self(), n, sizeof n); return !strcmp(n, "dm-romclose"); }
static int cnt_close(int fd) {
    const int us = atomic_load(&g_close_us); if (us) usleep((useconds_t)us);
    if (is_closer()) { while (atomic_load(&g_close_hold)) usleep(1000); atomic_fetch_add(&g_closer_closes, 1); }
    return close(fd);
}
static int cnt_open(const char *p, int flags, ...) {
    mode_t m = 0; if (flags & O_CREAT) { va_list a; va_start(a, flags); m = (mode_t)va_arg(a, int); va_end(a); }
    const int us = atomic_load(&g_open_slow_us); if (us && strstr(p, "/slow")) usleep((useconds_t)us);
    return open(p, flags, m);
}
static FILE *cnt_fopen(const char *p, const char *m) { const size_t n = strlen(p); if (n > 6 && !strcmp(p + n - 6, ".holes")) atomic_fetch_add(&g_holes_probes, 1); return fopen(p, m); }
static int cnt_fadvise(int fd, off_t o, off_t l, int adv) { atomic_fetch_add(&g_fadv_calls, 1); atomic_store(&g_fadv_last, adv); return posix_fadvise(fd, o, l, adv); }
#define close cnt_close
#define open cnt_open
#define fopen cnt_fopen
#define posix_fadvise cnt_fadvise
#include "../hle_fs.c"
#undef close
#undef open
#undef fopen
#undef posix_fadvise

struct dm_flags g_flag; uint64_t g_t0_ns; uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
void dm_prof_add(int id, uint64_t ns, uint64_t b) { (void)id; (void)ns; (void)b; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL "); } else printf("  ok   "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static void put(const char *p, const char *s, size_t n) { FILE *f = fopen(p, "wb"); if (f) { fwrite(s, 1, n, f); fclose(f); } }
static void puts0(const char *p, const char *s) { put(p, s, strlen(s)); }
static int rd(const char *gpath, char *out, size_t n) {   // open, read, close: 0 = ok
    uint64_t h = 0; if (h_fs_OpenFile(&h, gpath, MODE_READ) != RES_OK) return -1;
    size_t got = 0; memset(out, 0, n); const Result r = h_fs_ReadFile(&got, h, 0, out, n - 1); h_fs_CloseFile(h);
    return r == RES_OK ? 0 : -2;
}
static uint64_t fc(int i) { return atomic_load(&g_fc[i]); }
static int fd_open(int fd) { return fcntl(fd, F_GETFD) != -1; }
static int nfds(void) { int n = 0; DIR *d = opendir("/proc/self/fd"); for (struct dirent *e; d && (e = readdir(d));) n += e->d_name[0] != '.'; if (d) closedir(d); return n; }
static double ms_since(uint64_t t) { return (now_ns() - t) / 1e6; }

static void *slow_opener(void *a) { char b[16]; return (void *)(intptr_t)(rd((const char *)a, b, sizeof b) == 0 && !strcmp(b, "slow")); }
typedef struct { int id, bad; } wk;
static void *worker(void *a) {
    wk *w = a; char b[16];
    for (int i = 0; i < 300; i++) { char n[16], g[64]; snprintf(n, sizeof n, "f%03d", (i * 7 + w->id * 31) % 200); snprintf(g, sizeof g, "rom:/dirA/%s", n);
        if (rd(g, b, sizeof b) || strcmp(b, n)) w->bad++; }
    return NULL;
}
static void *writer(void *a) {
    int *bad = a;
    for (int i = 0; i < 100; i++) { uint64_t h; char s[16]; snprintf(s, sizeof s, "w%03d", i);
        if (h_fs_OpenFile(&h, "save:/w", MODE_WRITE | MODE_READ) != RES_OK) { (*bad)++; continue; }
        if (h_fs_SetFileSize(h, 4) || h_fs_WriteFile(h, 0, s, 4, NULL)) (*bad)++;
        h_fs_CloseFile(h); }
    return NULL;
}

int main(void) {
    char root[1024], p[1400], rom[1100], save[1100], buf[64];
    const char *tmp = getenv("TMPDIR"); snprintf(root, sizeof root, "%s/t_fs_s64.XXXXXX", tmp ? tmp : "/tmp");
    if (!mkdtemp(root)) { perror("mkdtemp"); return 2; }
    snprintf(rom, sizeof rom, "%s/rom", root); mkdir(rom, 0755);
    snprintf(p, sizeof p, "%s/dirA", rom); mkdir(p, 0755);
    for (int i = 0; i < 200; i++) { char n[16]; snprintf(n, sizeof n, "f%03d", i); snprintf(p, sizeof p, "%s/dirA/%s", rom, n); puts0(p, n); }
    snprintf(p, sizeof p, "%s/slow.bin", rom); puts0(p, "slow");
    {   // a stripped archive: 8192 bytes of which 4096..8191 are zero, kept as its first 4096 bytes + the extent table
        static char a[4096]; for (int i = 0; i < 4096; i++) a[i] = (char)('A' + i % 23);
        snprintf(p, sizeof p, "%s/dirA/arch.resources", rom); put(p, a, sizeof a);
        snprintf(p, sizeof p, "%s/dirA/arch.resources.holes", rom); puts0(p, "size 8192\n4096 4096\n");
    }
    setenv("DM_ROMFS", rom, 1); unsetenv("DM_ROMFS_OVERLAY"); unsetenv("DM_FS_ROMINDEX"); unsetenv("DM_FS_ROM_ASYNC_CLOSE"); unsetenv("DM_FS_ROM_FADVISE");
    CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK, "RomFS mounted (name index on: the default)");
    snprintf(save, sizeof save, "%s/save", root); mkdir(save, 0755); snprintf(p, sizeof p, "%s/a", save); puts0(p, "old-a");
    setenv("DM_SAVE", save, 1);
    CHECK(h_fs_MountSave("save", NULL) == RES_OK, "save mounted (transactional)");

    printf("① closes of RomFS files in the background (DM_FS_ROM_ASYNC_CLOSE)\n");
    {
        int bad = 0; atomic_store(&g_close_us, 2000);
        const uint64_t a0 = fc(FC_ASYNC_N), c0 = atomic_load(&g_closer_closes); uint64_t t = now_ns();
        for (int i = 0; i < 100; i++) { char n[16], g[64]; snprintf(n, sizeof n, "f%03d", i); snprintf(g, sizeof g, "rom:/dirA/%s", n); if (rd(g, buf, sizeof buf) || strcmp(buf, n)) bad++; }
        const double async_ms = ms_since(t);
        dm_fs_rc_drain();
        CHECK(!bad && g_rc_on == 1, "default on: 100 files read right (%d wrong)", bad);
        CHECK(fc(FC_ASYNC_N) - a0 == 100 && atomic_load(&g_closer_closes) - c0 == 100, "the closer closed all 100 (handed %llu, closed %d)",
              (unsigned long long)(fc(FC_ASYNC_N) - a0), atomic_load(&g_closer_closes) - (int)c0);
        g_rc_on = 0;   // (=0 as DM_FS_ROM_ASYNC_CLOSE=0 decides it; the thread stays idle)
        const uint64_t s0 = fc(FC_CLOSE_N); bad = 0; t = now_ns();
        for (int i = 100; i < 200; i++) { char n[16], g[64]; snprintf(n, sizeof n, "f%03d", i); snprintf(g, sizeof g, "rom:/dirA/%s", n); if (rd(g, buf, sizeof buf) || strcmp(buf, n)) bad++; }
        const double sync_ms = ms_since(t);
        g_rc_on = 1; atomic_store(&g_close_us, 0);
        printf("     100 open / read / close with a 2 ms close(): %.1f ms on the game's thread with the closer, %.1f ms at once\n", async_ms, sync_ms);
        CHECK(!bad && fc(FC_CLOSE_N) - s0 == 100, "=0: every close at once (%llu counted at once)", (unsigned long long)(fc(FC_CLOSE_N) - s0));
        CHECK(sync_ms >= 200 && async_ms < sync_ms / 2, "the closer takes the close() time off the game's thread: %.1f ms against %.1f ms", async_ms, sync_ms);
        fs_census_line("test start", "test ①", 1.0);
        CHECK(fc(FC_CLOSER_NS) >= 200000000ull, "the closer's time is counted (%.0f ms)", fc(FC_CLOSER_NS) / 1e6);
    }

    printf("② the descriptor number while the closer holds it\n");
    {
        uint64_t h1 = 0, h2 = 0, h3 = 0; atomic_store(&g_close_hold, 1);
        CHECK(h_fs_OpenFile(&h1, "rom:/dirA/f005", MODE_READ) == RES_OK, "f005 opened (fd %d)", (int)h1);
        const uint64_t t = now_ns(); h_fs_CloseFile(h1);
        CHECK(ms_since(t) < 50 && fd_open((int)h1), "CloseFile returned at once (%.1f ms) and the descriptor is still open under the held closer", ms_since(t));
        CHECK(h_fs_OpenFile(&h2, "rom:/dirA/f006", MODE_READ) == RES_OK && h2 != h1, "a new open gets another number (%d, not %d)", (int)h2, (int)h1);
        const uint64_t tw = fc(FC_TWICE_N); h_fs_CloseFile(h1);
        CHECK(fc(FC_TWICE_N) - tw == 1 && fd_open((int)h1), "a second CloseFile of the handed-over handle is ignored (counted) and does not close it");
        atomic_store(&g_close_hold, 0); dm_fs_rc_drain();
        CHECK(!fd_open((int)h1), "the closer closed it once released");
        h_fs_CloseFile(h2); dm_fs_rc_drain();
        CHECK(h_fs_OpenFile(&h3, "rom:/dirA/f007", MODE_READ) == RES_OK, "a later open (fd %d; %s the old number)", (int)h3, h3 == h1 || h3 == h2 ? "reuses" : "does not reuse");
        size_t got = 0; memset(buf, 0, sizeof buf); h_fs_ReadFile(&got, h3, 0, buf, sizeof buf - 1);
        const uint64_t tw2 = fc(FC_TWICE_N), a2 = fc(FC_ASYNC_N); h_fs_CloseFile(h3); dm_fs_rc_drain();
        CHECK(!strcmp(buf, "f007") && fc(FC_TWICE_N) == tw2 && fc(FC_ASYNC_N) - a2 == 1 && !fd_open((int)h3), "it reads its own file and closes normally (by the closer)");
    }

    printf("③ save files and writes are closed at once\n");
    {
        uint64_t h = 0; atomic_store(&g_close_hold, 1); const uint64_t a0 = fc(FC_ASYNC_N);
        CHECK(h_fs_OpenFile(&h, "save:/a", MODE_WRITE) == RES_OK, "save:/a opened for writing");
        h_fs_SetFileSize(h, 5); h_fs_WriteFile(h, 0, "new-a", 5, NULL); h_fs_CloseFile(h);
        CHECK(!fd_open((int)h) && fc(FC_ASYNC_N) == a0, "closed when CloseFile returned (the closer is held)");
        CHECK(h_fs_OpenFile(&h, "save:/a", MODE_READ) == RES_OK, "save:/a opened for reading");
        h_fs_CloseFile(h);
        CHECK(!fd_open((int)h) && fc(FC_ASYNC_N) == a0, "a save file read: closed at once too");
        atomic_store(&g_close_hold, 0);
    }

    printf("④ the extent-table probe\n");
    {
        int64_t sz = 0; uint64_t h = 0; const int p0 = atomic_load(&g_holes_probes); const uint64_t k0 = fc(FC_HOLES_SKIP);
        CHECK(h_fs_OpenFile(&h, "rom:/dirA/arch.resources", MODE_READ) == RES_OK && h_fs_GetFileSize(&sz, h) == RES_OK && sz == 8192, "arch.resources: size %lld (the table's 8192)", (long long)sz);
        char b2[16] = {1}; size_t got = 0; h_fs_ReadFile(&got, h, 4100, b2, 8); const int zero = got == 8 && !b2[0] && !b2[7];
        h_fs_ReadFile(&got, h, 0, b2, 2); h_fs_CloseFile(h);
        CHECK(zero && b2[0] == 'A' && b2[1] == 'B' && atomic_load(&g_holes_probes) - p0 >= 1, "read through its table (zeros past 4096, its bytes before it)");
        const int p1 = atomic_load(&g_holes_probes);
        CHECK(!rd("rom:/dirA/f010", buf, sizeof buf) && !strcmp(buf, "f010") && atomic_load(&g_holes_probes) == p1 && fc(FC_HOLES_SKIP) - k0 == 1,
              "f010 (no table next to it): no probe (%d), skipped %llu", atomic_load(&g_holes_probes) - p1, (unsigned long long)(fc(FC_HOLES_SKIP) - k0));
        setenv("DM_FS_ROMINDEX", "0", 1); g_nmnt = 0;
        CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK && h_fs_MountSave("save", NULL) == RES_OK, "mounted again with DM_FS_ROMINDEX=0");
        const int p2 = atomic_load(&g_holes_probes);
        CHECK(!rd("rom:/dirA/f011", buf, sizeof buf) && !strcmp(buf, "f011") && atomic_load(&g_holes_probes) - p2 == 1, "=0: f011 probed as before");
    }

    printf("⑤ a slow open() does not hold another thread's RomFS open\n");
    {
        atomic_store(&g_open_slow_us, 300000); pthread_t th; void *ok = NULL;
        // index off (from ④): the mount's lock is held across open() - the old behaviour, for contrast
        pthread_create(&th, NULL, slow_opener, "rom:/slow.bin"); usleep(50000);
        uint64_t t = now_ns(); const int r0 = !rd("rom:/dirA/f012", buf, sizeof buf); const double held_ms = ms_since(t);
        pthread_join(th, &ok);
        CHECK(r0 && ok, "=0: both read (the other open took %.1f ms)", held_ms);
        unsetenv("DM_FS_ROMINDEX"); g_nmnt = 0;
        CHECK(h_fs_MountRom("rom", NULL, 0) == RES_OK && h_fs_MountSave("save", NULL) == RES_OK, "mounted again (index on)");
        const uint64_t e0 = fc(FC_EARLY_N);
        pthread_create(&th, NULL, slow_opener, "rom:/slow.bin"); usleep(50000);
        t = now_ns(); const int r1 = !rd("rom:/dirA/f013", buf, sizeof buf) && !strcmp(buf, "f013"); const double free_ms = ms_since(t);
        pthread_join(th, &ok); atomic_store(&g_open_slow_us, 0);
        printf("     an open during another thread's 300 ms open(): %.1f ms with the lock let go, %.1f ms with the lock held\n", free_ms, held_ms);
        CHECK(r1 && ok && free_ms < 100 && held_ms >= 150, "index on: %.1f ms (=0: %.1f ms)", free_ms, held_ms);
        CHECK(fc(FC_EARLY_N) - e0 >= 2, "the lock was let go before open() (%llu)", (unsigned long long)(fc(FC_EARLY_N) - e0));
    }

    printf("⑥ DM_FS_ROM_FADVISE\n");
    {
        const int f0 = atomic_load(&g_fadv_calls);
        CHECK(!rd("rom:/dirA/f014", buf, sizeof buf) && atomic_load(&g_fadv_calls) == f0, "default 0: no fadvise");
        setenv("DM_FS_ROM_FADVISE", "2", 1); g_fadv = -1;
        CHECK(!rd("rom:/dirA/f015", buf, sizeof buf) && atomic_load(&g_fadv_calls) - f0 == 1 && atomic_load(&g_fadv_last) == POSIX_FADV_SEQUENTIAL, "=2: SEQUENTIAL on a RomFS read");
        const int f1 = atomic_load(&g_fadv_calls);
        CHECK(!rd("save:/a", buf, sizeof buf) && atomic_load(&g_fadv_calls) == f1, "not on the save");
        unsetenv("DM_FS_ROM_FADVISE"); g_fadv = -1;
    }

    printf("⑦ 4 threads of RomFS reads + a save writer\n");
    {
        CHECK(h_fs_CreateFile("save:/w", 0) == RES_OK, "save:/w created");
        dm_fs_rc_drain(); const int n0 = nfds(); atomic_store(&g_close_us, 200);
        pthread_t t[4], tw; wk w[4]; int wbad = 0;
        for (int i = 0; i < 4; i++) { w[i].id = i; w[i].bad = 0; pthread_create(&t[i], NULL, worker, &w[i]); }
        pthread_create(&tw, NULL, writer, &wbad);
        int bad = 0; for (int i = 0; i < 4; i++) { pthread_join(t[i], NULL); bad += w[i].bad; }
        pthread_join(tw, NULL); atomic_store(&g_close_us, 0); dm_fs_rc_drain();
        CHECK(!bad && !wbad, "1200 RomFS reads right (%d wrong), 100 save writes (%d failed)", bad, wbad);
        CHECK(nfds() == n0, "no descriptor left open (%d before, %d after)", n0, nfds());
        CHECK(!rd("save:/w", buf, sizeof buf) && !strcmp(buf, "w099"), "the save holds the last write (%s)", buf);
        fs_census_line("test ①", "test ⑦", 1.0);
    }

    char cmd[1200]; snprintf(cmd, sizeof cmd, "rm -rf '%s'", root); if (system(cmd)) {}
    printf("== %d checks, %d failed ==\n", checks, fails);
    return fails != 0;
}
