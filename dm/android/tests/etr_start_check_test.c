// [relmods 3.12, port-common start-files-check] Host test of dm/android/etr_start_check.h (DOOM Eternal's start check): the RomFS list
// (642 files, sizes), the per-file check (missing / cut short / optional / the line cap), the misplaced RomFS and shader folders.
// Run: dm/android/tests/etr_start_check_test.sh (WSL gcc, plain and ASan + UBSan; a scratch folder under its build dir).
#include "../etr_start_check.h"
#include <stdarg.h>

static int g_pass, g_fail;
#define CHECK(c, ...) do { if (c) g_pass++; else { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_root[1024];
static void mkp(const char *rel) {   // mkdir -p of root/rel
    char p[1400]; snprintf(p, sizeof p, "%s/%s", g_root, rel);
    for (char *c = p + strlen(g_root) + 1; *c; c++) if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    mkdir(p, 0755);
}
static void mkf(const char *rel, long size) {   // root/rel of size bytes (sparse), its folder made
    char d[1400]; snprintf(d, sizeof d, "%s", rel); char *sl = strrchr(d, '/'); if (sl) { *sl = 0; mkp(d); }
    char p[1400]; snprintf(p, sizeof p, "%s/%s", g_root, rel);
    FILE *f = fopen(p, "wb"); if (!f) { printf("cannot make %s\n", p); exit(2); }
    fclose(f); if (truncate(p, size)) { printf("truncate %s\n", p); exit(2); }
}
static void rmrf(const char *rel) { char c[1500]; snprintf(c, sizeof c, "rm -rf '%s/%s'", g_root, rel); if (system(c)) {} }
static char *at(const char *rel) { static char b[4][1400]; static int k; k = (k + 1) & 3; snprintf(b[k], sizeof b[k], "%s%s%s", g_root, *rel ? "/" : "", rel); return b[k]; }

static int g_logged;
static void cb(const char *path, int optional, int64_t have, uint64_t want, void *u) { (void)path; (void)optional; (void)have; (void)want; (void)u; g_logged++; }

static void t_list(void) {
    uint64_t sum = 0; int sorted = 1, abs = 1, opt = 0;
    for (int i = 0; i < ETR_ROMFS_N; i++) {
        sum += etr_romfs_files[i].size; abs &= etr_romfs_files[i].path[0] == '/';
        if (i) sorted &= strcmp(etr_romfs_files[i - 1].path, etr_romfs_files[i].path) < 0;
        opt += etr_rf_optional(etr_romfs_files[i].path);
    }
    CHECK(ETR_ROMFS_N == 642, "642 RomFS files (%d)", ETR_ROMFS_N);
    CHECK(sum == ETR_ROMFS_BYTES && sum == 35602010323ull, "the sizes add up to 35602010323 (%llu)", (unsigned long long)sum);
    CHECK(sorted && abs, "sorted, unique, from the RomFS root");
    CHECK(opt == 2, "two files the port does not read (/.nrr/Ghost.nrr, /nro/Party.nro): %d", opt);
    char t[32];
    etr_size_text(2087736853ull, t, sizeof t); CHECK(!strcmp(t, "2.09 GB"), "%s", t);
    etr_size_text(231066478ull, t, sizeof t); CHECK(!strcmp(t, "231 MB"), "%s", t);
    etr_size_text(12258, t, sizeof t); CHECK(!strcmp(t, "12 KB"), "%s", t);
    etr_size_text(57, t, sizeof t); CHECK(!strcmp(t, "57 B"), "%s", t);
}

static void t_check(void) {
    static const etr_rf tab[] = {{"/.nrr/Ghost.nrr", 4096}, {"/base/a.resources", 100000}, {"/base/b.streamdb", 2500000000ull},
                                 {"/base/c.cfg", 57}, {"/nro/Party.nro", 7323648}, {"/virtualtextures/x/y.lightdb", 1234567}};
    const int n = (int)(sizeof tab / sizeof *tab);
    rmrf("g"); for (int i = 0; i < n; i++) { char r[200]; snprintf(r, sizeof r, "g/romfs%s", tab[i].path); mkf(r, (long)tab[i].size); }
    char buf[2048]; sc_list bad = {buf, sizeof buf, 0, 0}; etr_rf_stats st; buf[0] = 0; g_logged = 0;
    etr_romfs_check(at("g/romfs"), "romfs", tab, n, &bad, 14, &st, cb, NULL);
    CHECK(st.checked == n && !st.missing && !st.wrong && !st.optional_bad && !bad.count && !buf[0] && !g_logged, "complete: nothing to report");
    CHECK(st.bytes == 4096 + 100000 + 2500000000ull + 57 + 7323648 + 1234567, "the bytes in place");
    // a streamdb cut short, a cfg missing, the optional NRO missing, a folder where a file should be
    truncate(at("g/romfs/base/b.streamdb"), 1210000000); remove(at("g/romfs/base/c.cfg")); remove(at("g/romfs/nro/Party.nro"));
    remove(at("g/romfs/virtualtextures/x/y.lightdb")); mkp("g/romfs/virtualtextures/x/y.lightdb");
    bad = (sc_list){buf, sizeof buf, 0, 0}; buf[0] = 0; g_logged = 0;
    etr_romfs_check(at("g/romfs"), "romfs", tab, n, &bad, 14, &st, cb, NULL);
    CHECK(st.wrong == 1 && st.missing == 2 && st.optional_bad == 1 && g_logged == 4, "1 cut short, 2 missing (one a folder), the optional one only logged: %d %d %d %d", st.wrong, st.missing, st.optional_bad, g_logged);
    CHECK(strstr(buf, "romfs/base/b.streamdb (1.21 GB / 2.50 GB)") != NULL, "the cut file with both sizes: [%s]", buf);
    CHECK(strstr(buf, "romfs/base/c.cfg (- / 57 B)") && strstr(buf, "romfs/virtualtextures/x/y.lightdb (- / 1 MB)"), "the missing ones: [%s]", buf);
    CHECK(!strstr(buf, "Party") && !strstr(buf, "a.resources"), "the optional and the whole ones are not listed");
    // the line cap: 30 missing files -> 14 lines + "... +16"
    etr_rf many[30]; char names[30][32];
    for (int i = 0; i < 30; i++) { snprintf(names[i], sizeof names[i], "/base/m%02d.resources", i); many[i].path = names[i]; many[i].size = 10; }
    bad = (sc_list){buf, sizeof buf, 0, 0}; buf[0] = 0;
    etr_romfs_check(at("g/romfs"), "romfs", many, 30, &bad, 14, &st, NULL, NULL);
    CHECK(st.missing == 30 && bad.count == 15 && strstr(buf, "\n... +16") && strstr(buf, "m13.") && !strstr(buf, "m14."), "14 lines + '... +16' (%d lines)", bad.count);
    rmrf("g");
}

static void t_romfs_pick(void) {
    char out[1400];
    rmrf("p"); mkp("p/Download/DOOM Eternal Mobile/romfs/base");
    const char *src = at("p/Download/DOOM Eternal Mobile"), *want = at("p/Download/DOOM Eternal Mobile/romfs");
    char s[1400], w[1400]; snprintf(s, sizeof s, "%s", src); snprintf(w, sizeof w, "%s", want);
    CHECK(etr_romfs_pick(w, s, out, sizeof out) && !strcmp(out, w), "romfs/base: as it is");
    rmrf("p/Download/DOOM Eternal Mobile/romfs/base"); mkp("p/Download/DOOM Eternal Mobile/romfs/romfs/base");
    CHECK(etr_romfs_pick(w, s, out, sizeof out) && strstr(out, "/romfs/romfs") && out[strlen(out) - 1] == 's', "romfs/romfs: %s", out);
    rmrf("p/Download/DOOM Eternal Mobile/romfs"); mkp("p/Download/DOOM Eternal Mobile/base");
    CHECK(etr_romfs_pick(w, s, out, sizeof out) && !strcmp(out, s), "the RomFS's contents in the game folder: %s", out);
    rmrf("p/Download/DOOM Eternal Mobile/base"); mkp("p/Download/DOOM Eternal Mobile/DOOM Eternal Mobile/romfs/base");
    CHECK(etr_romfs_pick(w, s, out, sizeof out) && strstr(out, "Mobile/DOOM Eternal Mobile/romfs"), "the folder in itself: %s", out);
    rmrf("p/Download/DOOM Eternal Mobile/DOOM Eternal Mobile"); mkp("p/Download/romfs/base");
    CHECK(etr_romfs_pick(w, s, out, sizeof out) && strstr(out, "/Download/romfs"), "romfs in Download/ itself: %s", out);
    rmrf("p/Download/romfs");
    CHECK(!etr_romfs_pick(w, s, out, sizeof out), "nothing anywhere: not found");
    rmrf("p");
}

static void t_shaders_pick(void) {
    char out[1400];
    rmrf("s"); mkp("s/Download/DOOM Eternal Mobile/dm/shaders"); mkp("s/files/dm"); mkp("s/ext/dm");
    char src[1400], rt[1400], want[1400], ext[1400], files[1400];
    snprintf(src, sizeof src, "%s", at("s/Download/DOOM Eternal Mobile")); snprintf(rt, sizeof rt, "%s/dm", src); snprintf(want, sizeof want, "%s/shaders", rt);
    snprintf(ext, sizeof ext, "%s", at("s/ext")); snprintf(files, sizeof files, "%s", at("s/files"));
    CHECK(etr_shaders_pick(want, rt, src, ext, files, out, sizeof out) == 0 && !strcmp(out, want), "empty shaders folder, nothing else: 0");
    mkf("s/Download/DOOM Eternal Mobile/dm/shaders/shaders/0123456789abcdef.xgs", 64); mkf("s/Download/DOOM Eternal Mobile/dm/shaders/shaders/fedcba9876543210.XGS", 64);
    CHECK(etr_shaders_pick(want, rt, src, ext, files, out, sizeof out) == 2 && strstr(out, "/shaders/shaders"), "shaders/shaders: 2 bundles (%s)", out);
    mkf("s/Download/DOOM Eternal Mobile/dm/shaders/00000000000000aa.xgs", 64); mkf("s/Download/DOOM Eternal Mobile/dm/shaders/readme.txt", 3);
    CHECK(etr_shaders_pick(want, rt, src, ext, files, out, sizeof out) == 1 && !strcmp(out, want), "its own folder first; other files not counted (%s)", out);
    rmrf("s/Download/DOOM Eternal Mobile/dm"); mkf("s/Download/dm/shaders/00000000000000bb.xgs", 64);
    snprintf(want, sizeof want, "%s/dm/shaders", files);   // runtime = files/dm (internal imports), the shaders copied to Download/dm
    CHECK(etr_shaders_pick(want, files, src, ext, files, out, sizeof out) == 1 && strstr(out, "/Download/dm/shaders"), "dm in Download/ itself (%s)", out);
    rmrf("s");
}

int main(int argc, char **argv) {
    snprintf(g_root, sizeof g_root, "%s", argc > 1 ? argv[1] : "/tmp/etr_start_check_test");
    { char c[1200]; snprintf(c, sizeof c, "rm -rf '%s' && mkdir -p '%s'", g_root, g_root); if (system(c)) return 2; }
    t_list(); t_check(); t_romfs_pick(); t_shaders_pick();
    printf("etr_start_check_test: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
