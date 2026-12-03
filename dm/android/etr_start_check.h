// [relmods 3.12, port-common start-files-check / KB APP-12 + HLE-36] DOOM Eternal's start check of the files setup made and the player
// copied to Download/DOOM Eternal Mobile, before the game runs (jni_android.c etr_check_files; reference D3 d3_pick_shader_dir /
// d3_check_archives, DOS2 dos2_check_files). Eternal's layout (route B): romfs/ = the game's RomFS (642 files, 33.2 GiB, update v983040),
// dm/out/ = the patched modules (main / sdk .patched.bin + .fixups.tsv + .gates.tsv), dm/shaders/ = route B's shader bundles
// <16 hex>.xgs (hle_etr_vkn_shlib.c reads them one by one: no pack file). What used to happen: a RomFS file cut short by an interrupted
// copy crashed or hung the game where it read it (tens of minutes in), no shaders gave a game that drew nothing, a folder copied one
// level too deep gave the D2R "game resources not found" text. Now:
//   - the RomFS: every file of the list (etr_romfs_list.h: path + size) must be there with its exact size (stat only, no reads);
//     /.nrr/ and /nro/ (Horizon loader files; the port never loads Party.nro) are only logged. RomFS missing as a whole -> the usual
//     misplaced copies (romfs/romfs, the RomFS's contents copied straight into the game folder, the folder copied into itself, romfs in
//     Download/ itself), else the missing-data screen (-2);
//   - the shaders: the bundles in dm/shaders are counted (readdir only); none -> the misplaced copies, else the missing-shaders screen (-4);
//   - damaged / missing RomFS files -> the screen naming them (-11, nativeStartDetail).
// Pure (no dm/ headers, no logging) so dm/android/tests/etr_start_check_test.c runs it on a PC.
#pragma once
#include "dm_start_check.h"
#include "etr_romfs_list.h"

// RomFS files the port does not read: their absence or size is only logged.
static int etr_rf_optional(const char *path) { return !strncmp(path, "/.nrr/", 6) || !strncmp(path, "/nro/", 5); }

static int etr_is_dir(const char *p) { struct stat st; return !stat(p, &st) && S_ISDIR(st.st_mode); }

// The RomFS root to use: want (normally <src>/romfs) when it holds base/, else the first misplaced copy that does. 1 = found (out set).
static int etr_romfs_pick(const char *want, const char *src, char *out, size_t n) {
    char p[1400], parent[1100];
    snprintf(p, sizeof p, "%s/base", want); if (etr_is_dir(p)) { snprintf(out, n, "%s", want); return 1; }
    snprintf(parent, sizeof parent, "%s", src); { char *sl = strrchr(parent, '/'); if (sl && sl != parent) *sl = 0; }
    char cand[4][1300]; int nc = 0;
    snprintf(cand[nc++], sizeof cand[0], "%s/romfs", want);                       // romfs copied into an existing romfs folder
    snprintf(cand[nc++], sizeof cand[0], "%s", src);                              // the RomFS's contents copied straight into the game folder
    snprintf(cand[nc++], sizeof cand[0], "%s/DOOM Eternal Mobile/romfs", src);    // the game folder copied into itself
    snprintf(cand[nc++], sizeof cand[0], "%s/romfs", parent);                     // romfs copied to Download/ itself
    for (int i = 0; i < nc; i++) { snprintf(p, sizeof p, "%s/base", cand[i]); if (etr_is_dir(p)) { snprintf(out, n, "%s", cand[i]); return 1; } }
    return 0;
}

// Shader bundles (<16 hex>.xgs) in dir, by name only (no stat: ~8000+ files on a FUSE folder).
static int etr_xgs_count(const char *dir) {
    DIR *d = opendir(dir); if (!d) return -1;
    int n = 0; struct dirent *e;
    while ((e = readdir(d))) { const size_t l = strlen(e->d_name); if (l > 4 && !strcasecmp(e->d_name + l - 4, ".xgs")) n++; }
    closedir(d); return n;
}
// The shader folder to use: want (<runtime>/shaders) when it holds bundles, else the first misplaced copy that does. Returns the bundle
// count of the folder picked (out set), 0 = none anywhere (out = want).
static int etr_shaders_pick(const char *want, const char *runtime, const char *src, const char *ext, const char *files, char *out, size_t n) {
    int c = etr_xgs_count(want);
    snprintf(out, n, "%s", want);
    if (c > 0) return c;
    char parent[1100]; snprintf(parent, sizeof parent, "%s", src); { char *sl = strrchr(parent, '/'); if (sl && sl != parent) *sl = 0; }
    char cand[8][1300]; int nc = 0;
    snprintf(cand[nc++], sizeof cand[0], "%s/shaders/shaders", runtime);                   // shaders copied into an existing shaders folder
    snprintf(cand[nc++], sizeof cand[0], "%s/shaders", src);                               // DOOM Eternal Mobile/shaders (next to dm)
    snprintf(cand[nc++], sizeof cand[0], "%s/dm/shaders", src);                            // the game folder's own dm (runtime elsewhere)
    snprintf(cand[nc++], sizeof cand[0], "%s/DOOM Eternal Mobile/dm/shaders", src);        // the game folder copied into itself
    snprintf(cand[nc++], sizeof cand[0], "%s/dm/dm/shaders", src);                         // dm copied into dm
    snprintf(cand[nc++], sizeof cand[0], "%s/dm/shaders", parent);                         // dm copied to Download/ itself
    snprintf(cand[nc++], sizeof cand[0], "%s/dm/shaders", ext);                            // app-specific folder (debug imports)
    snprintf(cand[nc++], sizeof cand[0], "%s/dm/shaders", files);                          // internal folder (run-as imports)
    for (int i = 0; i < nc; i++) {
        if (!strcmp(cand[i], want)) continue;
        c = etr_xgs_count(cand[i]);
        if (c > 0) { snprintf(out, n, "%s", cand[i]); return c; }
    }
    return 0;
}

// "1.94 GB" / "231 MB" / "12 KB" / "57 B"
static void etr_size_text(uint64_t b, char *o, size_t n) {
    if (b >= 1000000000ull) snprintf(o, n, "%.2f GB", (double)b / 1e9);
    else if (b >= 1000000ull) snprintf(o, n, "%.0f MB", (double)b / 1e6);
    else if (b >= 1000ull) snprintf(o, n, "%.0f KB", (double)b / 1e3);
    else snprintf(o, n, "%llu B", (unsigned long long)b);
}

typedef struct { int checked, missing, wrong, optional_bad, unreadable; uint64_t bytes; } etr_rf_stats;
// Every file of tab under romfs: missing / another size -> bad (one line each, "<shown>/<path> (have / want)", at most max_lines, then
// "... +N"); shown = how the folder is named on the screen (e.g. "romfs"). why_cb (optional) gets every finding for the log.
static void etr_romfs_check(const char *romfs, const char *shown, const etr_rf *tab, int n, sc_list *bad, int max_lines, etr_rf_stats *s,
                            void (*why_cb)(const char *path, int optional, int64_t have, uint64_t want, void *u), void *u) {
    memset(s, 0, sizeof *s);
    int listed = 0, over = 0;
    for (int i = 0; i < n; i++) {
        char p[1600]; snprintf(p, sizeof p, "%s%s", romfs, tab[i].path);
        struct stat st; int64_t have;
        s->checked++;
        if (stat(p, &st)) have = errno == ENOENT || errno == ENOTDIR ? -1 : -2;
        else have = S_ISREG(st.st_mode) ? (int64_t)st.st_size : -1;
        if (have >= 0 && (uint64_t)have == tab[i].size) { s->bytes += (uint64_t)have; continue; }
        const int opt = etr_rf_optional(tab[i].path);
        if (why_cb) why_cb(tab[i].path, opt, have, tab[i].size, u);
        if (opt) { s->optional_bad++; continue; }
        if (have == -2) { s->unreadable++; continue; }   // stat failed for another reason (EACCES ...): not judged
        if (have < 0) s->missing++; else s->wrong++;
        if (listed < max_lines) {
            char a[32], w[32], line[1800];
            etr_size_text(tab[i].size, w, sizeof w);
            if (have < 0) snprintf(a, sizeof a, "-"); else etr_size_text((uint64_t)have, a, sizeof a);
            snprintf(line, sizeof line, "%s%s (%s / %s)", shown, tab[i].path, a, w);
            sc_list_add(bad, line); listed++;
        } else over++;
    }
    if (over) { char line[64]; snprintf(line, sizeof line, "... +%d", over); sc_list_add(bad, line); }
}
