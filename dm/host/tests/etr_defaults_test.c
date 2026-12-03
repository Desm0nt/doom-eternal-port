// [ETERNAL defaults 3.12] Host test of dm/host/hle_etr_defaults.{h,c}: the parsers of the keys made default (expected values by hand from the
// rules in hle_etr_defaults.h), then every key of our env files (work/ab/play-fast44.env, work/ab/f36-base.env; paths as arguments):
//   - each key has a row (a new key in the env files = a new row: its category decided, not silently a player difference);
//   - each row's key is in one of the files (the table holds no stale keys);
//   - the effective value with an EMPTY environment (the player: only the front end's own keys, which the rows default as the front end does)
//     against the value with each env file: category а must be equal; the differences are printed and must all be б / в / г.
// The table of all keys is printed (key, category, ours, the code's default before 3.12, the effective values). Finally the boot lines
// (etr_defaults_log) once with an empty environment and once with the first file.
// "--old-keys" prints the keys the table says nothing in this build reads (the .sh checks that no built source names them).
// Run: dm/host/tests/etr_defaults_test.sh (WSL gcc: plain, ASan + UBSan, TSan).
#include "../hle_etr_defaults.c"
#include <stdio.h>

static int checks, fails;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

enum { MAXK = 256 };
typedef struct { int n; char k[MAXK][64]; char v[MAXK][512]; } envf;
static int env_load(const char *path, envf *e) {
    e->n = 0; FILE *f = fopen(path, "r"); if (!f) return -1;
    char line[700];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!line[0] || line[0] == '#' || !eq || eq == line || e->n >= MAXK) continue;   // jni_android.c load_env_file's rule
        *eq = 0;
        if (strlen(line) >= sizeof e->k[0] || strlen(eq + 1) >= sizeof e->v[0]) continue;   // (no such keys / values in our files)
        memcpy(e->k[e->n], line, strlen(line) + 1); memcpy(e->v[e->n], eq + 1, strlen(eq + 1) + 1); e->n++;
    }
    fclose(f); return 0;
}
static const char *env_find(const envf *e, const char *k) {   // the last line wins (setenv overwrites)
    const char *r = NULL; for (int i = 0; e && i < e->n; i++) if (!strcmp(e->k[i], k)) r = e->v[i];
    return r;
}
static const char *get_env(const char *k, void *ctx) { return env_find((const envf *)ctx, k); }
static const char *get_none(const char *k, void *ctx) { (void)k; (void)ctx; return NULL; }

static void unit(void) {
    // DM_ETERNAL_BINK: unset / 1 = videos, 0 = off
    CHECK(etr_def_bink(NULL) == 1); CHECK(etr_def_bink("1") == 1); CHECK(etr_def_bink("0") == 0); CHECK(etr_def_bink("") == 1);
    // DM_RENDER_ACQUIRE_MS: unset = 0 (unpatched), a number = that limit
    CHECK(etr_def_acquire_ms(NULL) == 0); CHECK(etr_def_acquire_ms("0") == 0); CHECK(etr_def_acquire_ms("2000") == 2000); CHECK(etr_def_acquire_ms("") == 0);
    // DM_GFX_LIGHTING_WARP32: unset / 1 = on, 0 = off
    CHECK(etr_def_lighting_warp32(NULL) == 1); CHECK(etr_def_lighting_warp32("1") == 1); CHECK(etr_def_lighting_warp32("0") == 0);
    // DM_GAME_PATCH: unset = fwd_direct, a value as it is
    CHECK(!strcmp(etr_def_game_patch(NULL), "fwd_direct")); CHECK(!strcmp(etr_def_game_patch("0"), "0")); CHECK(!strcmp(etr_def_game_patch(""), ""));
    CHECK(!strcmp(etr_def_game_patch("fwd_direct"), "fwd_direct"));
    // DM_FRAME_PACING: unset / 1 = forced, auto / "" = auto, 0 = off
    CHECK(etr_def_frame_pacing(NULL) == ETR_PACING_FORCED); CHECK(etr_def_frame_pacing("1") == ETR_PACING_FORCED); CHECK(etr_def_frame_pacing("0") == ETR_PACING_OFF);
    CHECK(etr_def_frame_pacing("auto") == ETR_PACING_AUTO); CHECK(etr_def_frame_pacing("") == ETR_PACING_AUTO);
    // the device feature: route B or either switch
    CHECK(etr_def_unused_pending(NULL, NULL, "1") == 1); CHECK(etr_def_unused_pending(NULL, NULL, NULL) == 0); CHECK(etr_def_unused_pending("1", NULL, "0") == 1);
    CHECK(etr_def_unused_pending(NULL, "1", NULL) == 1); CHECK(etr_def_unused_pending("0", "0", "2") == 0);
    // the rows: unique keys, a resolver each, known categories
    int n = 0; const etr_def_row *r = etr_def_rows(&n);
    CHECK(n > 50);
    for (int i = 0; i < n; i++) {
        CHECK(r[i].key && r[i].eff && r[i].what && r[i].was); CHECK(r[i].cat >= ETR_DEF_SAME && r[i].cat <= ETR_DEF_ASK);
        for (int j = 0; j < i; j++) if (!strcmp(r[i].key, r[j].key)) { printf("FAIL: key %s listed twice\n", r[i].key); fails++; }
        CHECK(etr_def_find(r[i].key) == &r[i]);
    }
    CHECK(etr_def_find("DM_NOT_A_KEY") == NULL);
    // some effective values by hand
    char o[256]; envf e = {0};
    etr_def_effective(etr_def_find("DM_GAME_PATCH"), get_none, NULL, o, sizeof o); CHECK(!strcmp(o, "fwd_direct"));
    e.n = 1; strcpy(e.k[0], "DM_VK_NATIVE_CULL"); strcpy(e.v[0], "1");   // route B's compute cull writes the records: fwd_direct skipped
    etr_def_effective(etr_def_find("DM_GAME_PATCH"), get_env, &e, o, sizeof o); CHECK(!strncmp(o, "none", 4));
    e.n = 1; strcpy(e.k[0], "DM_ETERNAL_RES"); strcpy(e.v[0], "0.5");
    etr_def_effective(etr_def_find("DM_ETERNAL_RES"), get_env, &e, o, sizeof o); CHECK(!strcmp(o, "docked 0.50 / handheld 0.50"));
    etr_def_effective(etr_def_find("DM_ETERNAL_RES"), get_none, NULL, o, sizeof o); CHECK(!strcmp(o, "docked 1.00 / handheld 0.72"));
    e.n = 1; strcpy(e.k[0], "DM_OPMODE_PICK"); strcpy(e.v[0], "0");   // the player's handheld pick
    etr_def_effective(etr_def_find("DM_OPMODE"), get_env, &e, o, sizeof o); CHECK(!strcmp(o, "handheld"));
    etr_def_effective(etr_def_find("DM_OPMODE"), get_none, NULL, o, sizeof o); CHECK(!strcmp(o, "docked"));
    e.n = 1; strcpy(e.k[0], "DM_VK_NATIVE"); strcpy(e.v[0], "1");
    etr_def_effective(etr_def_find("DM_GFX_BINDLESS_HEAP"), get_env, &e, o, sizeof o); CHECK(strstr(o, "asked") && !strstr(o, "not asked"));
}

// one env file against the empty environment (route B is forced in this build: the player's DM_VK_NATIVE is 1 as well)
static const char *get_player(const char *k, void *ctx) { (void)ctx; return !strcmp(k, "DM_VK_NATIVE") ? "1" : NULL; }
static void compare(const char *name, const envf *ours, const envf *both, int nboth) {
    int n = 0; const etr_def_row *r = etr_def_rows(&n);
    int ndiff[5] = {0};
    printf("\n== %s: %d keys\n%-28s %-10s %-30s | %-34s | %s\n", name, ours->n, "key", "category", "ours (raw)", "player (empty env)", "ours (effective)");
    for (int i = 0; i < ours->n; i++) if (!etr_def_find(ours->k[i])) { printf("FAIL: %s %s has no row in hle_etr_defaults.c (decide its category)\n", name, ours->k[i]); fails++; }
    for (int i = 0; i < n; i++) {
        const char *raw = env_find(ours, r[i].key);
        if (!raw) continue;
        char p[256], q[256]; etr_def_effective(&r[i], get_player, NULL, p, sizeof p); etr_def_effective(&r[i], get_env, (void *)ours, q, sizeof q);
        const int same = !strcmp(p, q);
        printf("%-28s %-10s %-30.30s | %-34.34s | %s%s\n", r[i].key, etr_def_cat_name(r[i].cat), raw, p, same ? "=" : q, same ? "" : "   <- differs");
        checks++;
        if (!same) { ndiff[r[i].cat]++; if (r[i].cat == ETR_DEF_SAME || r[i].cat == ETR_DEF_NEW) { fails++; printf("FAIL: %s %s (category a) differs: player \"%s\", ours \"%s\"\n", name, r[i].key, p, q); } }
    }
    printf("%s: differences by category: a %d, b %d, v %d, g %d (a must be 0)\n", name, ndiff[ETR_DEF_SAME] + ndiff[ETR_DEF_NEW], ndiff[ETR_DEF_DIAG], ndiff[ETR_DEF_OLD], ndiff[ETR_DEF_ASK]);
    (void)both; (void)nboth;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--old-keys")) {
        int n = 0; const etr_def_row *r = etr_def_rows(&n);
        for (int i = 0; i < n; i++) if (r[i].eff == e_none) printf("%s\n", r[i].key);   // "no reader in this build"
        return 0;
    }
    unit();
    static envf files[4]; int nf = 0;
    for (int a = 1; a < argc && nf < 4; a++) {
        if (env_load(argv[a], &files[nf])) { printf("SKIP: %s not readable (the env-file comparison needs our work/ab files)\n", argv[a]); continue; }
        compare(argv[a], &files[nf], files, nf + 1); nf++;
    }
    if (nf) {   // every row's key is in one of the files
        int n = 0; const etr_def_row *r = etr_def_rows(&n);
        for (int i = 0; i < n; i++) { int in = 0; for (int f = 0; f < nf && !in; f++) in = env_find(&files[f], r[i].key) != NULL;
            checks++; if (!in) { fails++; printf("FAIL: row %s is in none of the env files (stale)\n", r[i].key); } }
        // the boot lines, as a player and with the first file
        fflush(stdout);
        setenv("DM_VK_NATIVE", "1", 1);   // as hle_etr_safe.c forces it before etr_vkn_boot
        fprintf(stderr, "-- etr_defaults_log, empty environment (DM_VK_NATIVE forced to 1):\n"); etr_defaults_log();
        for (int i = 0; i < files[0].n; i++) setenv(files[0].k[i], files[0].v[i], 1);
        fprintf(stderr, "-- etr_defaults_log, %s:\n", argv[1]); etr_defaults_log();
    }
    printf("\netr_defaults_test: %d checks, %d failed%s\n", checks, fails, nf ? "" : " (no env files: parsers and rows only)");
    return fails ? 1 : 0;
}
