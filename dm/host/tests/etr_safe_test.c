// [ETERNAL 7.4 3.12] Host test of route B's safe-mode ladder (host/hle_etr_safe.h rules + host/hle_etr_safe.c run time) and of "route B only"
// in a build without the translator (-DDM_NO_TRANSLATOR). Run by etr_safe_test.sh (plain, ASan + UBSan, TSan; with and without
// DM_NO_TRANSLATOR). Argument: a scratch directory for the marker file.
#include "hle_etr_safe.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

void etr_safe_boot(void);
void etr_safe_test_reset(void);
int etr_safe_step_now(void);
int xbg_safe_mode_record(const char *why);
const char *xbg_safe_mode_status(void);
int xbg_safe_mode_event(char *out, size_t n);
void vkn_safe_note_lost(const char *where);
int vkn_safe_fake_submit(void);

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

// the player's keys (jni_android.c dm_env_player in the app)
static const char *g_player[8]; static int g_nplayer;
int dm_env_player(const char *key);
int dm_env_player(const char *key) { for (int i = 0; i < g_nplayer; i++) if (!strcmp(g_player[i], key)) return 1; return 0; }

static char g_dir[512], g_marker[600];
static void write_marker(const char *text) { FILE *f = fopen(g_marker, "wb"); if (f) { fputs(text, f); fclose(f); } }
static void clear_env(void) {
    for (int i = 0; i < ETR_SAFE_ROWS; i++) unsetenv(k_etr_safe_rows[i].key);
    unsetenv("DM_SAFE_MODE"); unsetenv("DM_GFX_FAKE_GPU_CRASH"); unsetenv("DM_VK_NATIVE"); unsetenv("DM_VK_NATIVE_NONVN");
}
static int is(const char *k, const char *v) { const char *e = getenv(k); return e && !strcmp(e, v); }

static void rules(void) {
    int how = -1;
    CHECK(etr_safe_step(NULL, 0, &how) == 0 && how == ETR_SAFE_COUNTED, "unset, 0 failures");
    CHECK(etr_safe_step("", 2, &how) == 2 && how == ETR_SAFE_COUNTED, "counted 2");
    CHECK(etr_safe_step("auto", 7, &how) == 3 && how == ETR_SAFE_COUNTED, "counted capped at 3");
    CHECK(etr_safe_step("0", 3, &how) == 0 && how == ETR_SAFE_OFF, "0 = off");
    CHECK(etr_safe_step("off", 3, &how) == 0 && how == ETR_SAFE_OFF, "off");
    CHECK(etr_safe_step("on", 0, &how) == 1 && how == ETR_SAFE_ON, "on = at least 1");
    CHECK(etr_safe_step("on", 2, &how) == 2, "on keeps a higher count");
    CHECK(etr_safe_step("2", 0, &how) == 2 && how == ETR_SAFE_FORCED, "forced 2");
    CHECK(etr_safe_step("9", 0, &how) == 3, "forced capped");
    CHECK(etr_safe_step("banana", 1, &how) == 1 && how == ETR_SAFE_COUNTED, "unknown word = counted");
    etr_safe_switch sw[ETR_SAFE_ROWS];
    const int n1 = etr_safe_switches(1, sw, ETR_SAFE_ROWS), n2 = etr_safe_switches(2, sw, ETR_SAFE_ROWS), n3 = etr_safe_switches(3, sw, ETR_SAFE_ROWS);
    CHECK(etr_safe_switches(0, sw, ETR_SAFE_ROWS) == 0, "step 0: nothing");
    CHECK(n1 > 0 && n2 > n1 && n3 > n2 && n3 == ETR_SAFE_ROWS, "steps grow: %d %d %d of %d", n1, n2, n3, (int)ETR_SAFE_ROWS);
    CHECK(etr_safe_switches(3, sw, 4) == 4, "max respected");
    for (int i = 0; i < ETR_SAFE_ROWS; i++) {
        CHECK(strcmp(k_etr_safe_rows[i].key, "DM_VK_NATIVE"), "no row turns route B off (the translator rung is gone)");
        for (int j = 0; j < i; j++) CHECK(strcmp(k_etr_safe_rows[i].key, k_etr_safe_rows[j].key), "row %s twice", k_etr_safe_rows[i].key);
        CHECK(i == 0 || k_etr_safe_rows[i].step >= k_etr_safe_rows[i - 1].step, "rows in step order");
    }
    etr_safe_marker m;
    etr_safe_parse("count=2\nstep=1\npid=77\ntime=1234567890123\nfamily=turnip\nnative=1\nwhy=VK_ERROR_DEVICE_LOST in vkQueueSubmit\r\n", &m);
    CHECK(m.count == 2 && m.step == 1 && m.pid == 77 && m.time_ms == 1234567890123ll && m.native == 1 && !strcmp(m.family, "turnip") && !strcmp(m.why, "VK_ERROR_DEVICE_LOST in vkQueueSubmit"),
          "parse: %d %d %d %lld %d '%s' '%s'", m.count, m.step, m.pid, m.time_ms, m.native, m.family, m.why);
    etr_safe_parse("junk\ncounter=5\nwhy\n", &m); CHECK(m.count == 0 && m.step == -1 && m.native == -1 && !m.why[0], "parse: junk");
    etr_safe_parse(NULL, &m); CHECK(m.count == 0, "parse NULL");
    CHECK(etr_safe_should_set(NULL, 0) == 1 && etr_safe_should_set("1", 0) == 1 && etr_safe_should_set("1", 1) == 0, "should_set");
    CHECK(etr_safe_should_set(NULL, -1) == 1 && etr_safe_should_set("1", -1) == 0, "should_set without tracking");
    CHECK(etr_safe_gfx_lib("/vendor/lib64/hw/vulkan.adreno.so") && etr_safe_gfx_lib("/data/app/x/lib/arm64/libvulkan_freedreno.so") && !etr_safe_gfx_lib("/data/app/x/libdm.so") && !etr_safe_gfx_lib(NULL), "gfx lib");
    CHECK(etr_safe_gfx_thread("vkn-record") && etr_safe_gfx_thread("tu_queue") && etr_safe_gfx_thread("dm-present") && !etr_safe_gfx_thread("dm-audio-keep") && !etr_safe_gfx_thread(NULL), "gfx thread");
    int s = 0;
    CHECK(etr_safe_fake_parse("40", &s) == ETR_FAKE_REC && s == 40, "fake rec");
    CHECK(etr_safe_fake_parse("5:lost", &s) == ETR_FAKE_LOST && s == 5, "fake lost");
    CHECK(etr_safe_fake_parse("5:hang", &s) == ETR_FAKE_HANG, "fake hang");
    CHECK(etr_safe_fake_parse("0:lost", &s) == ETR_FAKE_NONE && etr_safe_fake_parse(NULL, &s) == ETR_FAKE_NONE, "fake none");
}

static void boot_cases(void) {
    // (a) no marker: step 0, nothing set
    clear_env(); unlink(g_marker); etr_safe_test_reset(); etr_safe_boot();
    CHECK(etr_safe_step_now() == 0 && !getenv("DM_VK_NATIVE_PRE2"), "no marker: step 0");
    CHECK(!strncmp(xbg_safe_mode_status(), "1\t0\tcounted\t", 12), "status step 0: '%s'", xbg_safe_mode_status());
#ifdef DM_NO_TRANSLATOR
    CHECK(is("DM_VK_NATIVE", "1"), "no translator: DM_VK_NATIVE forced 1 (unset)");
    clear_env(); setenv("DM_VK_NATIVE", "0", 1); setenv("DM_VK_NATIVE_NONVN", "0x3", 1); etr_safe_test_reset(); etr_safe_boot();
    CHECK(is("DM_VK_NATIVE", "1"), "no translator: DM_VK_NATIVE=0 -> 1");
    CHECK(is("DM_VK_NATIVE_NONVN", "0xf"), "no translator: NONVN 0x3 -> 0xf (got %s)", getenv("DM_VK_NATIVE_NONVN"));
    clear_env(); setenv("DM_VK_NATIVE", "2", 1); setenv("DM_VK_NATIVE_NONVN", "0x1f", 1); etr_safe_test_reset(); etr_safe_boot();
    CHECK(is("DM_VK_NATIVE", "1") && is("DM_VK_NATIVE_NONVN", "0x1f"), "no translator: =2 -> 1, a full mask untouched");
#else
    CHECK(!getenv("DM_VK_NATIVE"), "with the translator: DM_VK_NATIVE untouched");
    clear_env(); setenv("DM_VK_NATIVE", "0", 1); etr_safe_test_reset(); etr_safe_boot();
    CHECK(is("DM_VK_NATIVE", "0"), "with the translator: =0 kept");
#endif
    // (b) counted 1: step 1 rows, nothing of step 2
    clear_env(); write_marker("count=1\nstep=0\nwhy=test\n"); etr_safe_test_reset(); etr_safe_boot();
    CHECK(etr_safe_step_now() == 1 && is("DM_VK_NATIVE_PRE2", "0") && is("DM_VK_NATIVE_TAALITE", "0") && !getenv("DM_VK_NATIVE_REC1") && !getenv("DM_VK_NATIVE_VIS"), "counted 1 -> step 1 only");
    // (c) counted 5 with a dm/env key: step 3, that key kept, the app's default replaced
    clear_env(); write_marker("count=5\n"); g_player[0] = "DM_VK_NATIVE_VIS"; g_nplayer = 1; setenv("DM_VK_NATIVE_VIS", "3", 1); setenv("DM_VK_NATIVE_REC1", "1", 1);
    etr_safe_test_reset(); etr_safe_boot();
    CHECK(etr_safe_step_now() == 3 && is("DM_VK_NATIVE_VIS", "3") && is("DM_VK_NATIVE_REC1", "0") && is("DM_VK_NATIVE_NONVN", "0x1e") && is("DM_GFX_PIPE_SERIAL", "1"), "counted 5 -> step 3, dm/env kept");
    CHECK(strstr(xbg_safe_mode_status(), "DM_VK_NATIVE_REC1=0 (was 1)") != NULL, "status names the change: %s", xbg_safe_mode_status());
    g_nplayer = 0;
    // (d) DM_SAFE_MODE=0 beats the count; on = 1
    clear_env(); setenv("DM_SAFE_MODE", "0", 1); etr_safe_test_reset(); etr_safe_boot();
    CHECK(etr_safe_step_now() == 0 && !getenv("DM_VK_NATIVE_PRE2"), "DM_SAFE_MODE=0: off");
    clear_env(); write_marker("count=0\n"); setenv("DM_SAFE_MODE", "on", 1); etr_safe_test_reset(); etr_safe_boot();
    CHECK(etr_safe_step_now() == 1 && is("DM_VK_NATIVE_PRE2", "0"), "DM_SAFE_MODE=on: step 1");
    // (e) record: once per process, count + 1, the file the next boot reads
    clear_env(); write_marker("count=1\n"); etr_safe_test_reset(); etr_safe_boot();
    CHECK(xbg_safe_mode_record("VK_ERROR_DEVICE_LOST in vkQueueSubmit\twith a tab") == 2, "record -> 2");
    CHECK(xbg_safe_mode_record("again") == 0, "record once per process");
    { FILE *f = fopen(g_marker, "rb"); char b[600] = ""; if (f) { size_t k = fread(b, 1, sizeof b - 1, f); b[k] = 0; fclose(f); }
      etr_safe_marker m; etr_safe_parse(b, &m);
      CHECK(m.count == 2 && m.step == 1 && m.native == 1 && m.pid == getpid() && m.time_ms > 0 && !strcmp(m.why, "VK_ERROR_DEVICE_LOST in vkQueueSubmit with a tab"), "marker written: %s", b); }
    etr_safe_test_reset(); clear_env(); etr_safe_boot(); CHECK(etr_safe_step_now() == 2, "the next start: step 2");
    // (f) the note for the app
    vkn_safe_note_lost("vkQueueSubmit"); char ev[256] = "";
    CHECK(xbg_safe_mode_event(ev, sizeof ev) == 1 && !strncmp(ev, "lost\tvkQueueSubmit", 18), "event: '%s'", ev);
    CHECK(xbg_safe_mode_event(ev, sizeof ev) == 0, "one event");
    // (g) the test switch: not before its time, then lost once
    clear_env(); unlink(g_marker); setenv("DM_GFX_FAKE_GPU_CRASH", "1:lost", 1); etr_safe_test_reset(); etr_safe_boot();
    CHECK(vkn_safe_fake_submit() == 0, "fake: not yet");
    usleep(1100000);
    CHECK(vkn_safe_fake_submit() == 1 && vkn_safe_fake_submit() == 0, "fake lost: once");
    clear_env(); setenv("DM_GFX_FAKE_GPU_CRASH", "1:hang", 1); etr_safe_test_reset(); etr_safe_boot(); usleep(1100000);
    CHECK(vkn_safe_fake_submit() == 2, "fake hang");
    // (h) no files dir: nothing counted
    clear_env(); unsetenv("DM_SAFE_DIR"); etr_safe_test_reset(); etr_safe_boot();
    CHECK(xbg_safe_mode_record("x") == 0, "no DM_SAFE_DIR: not recorded");
    setenv("DM_SAFE_DIR", g_dir, 1);
}

// TSan: several threads count at once (one record per process), the submit test polled from four threads (one fires)
static void *rec_thread(void *a) { (void)a; xbg_safe_mode_record("race"); return NULL; }
static _Atomic int g_fired;
static void *fake_thread(void *a) { (void)a; for (int i = 0; i < 2000; i++) if (vkn_safe_fake_submit()) g_fired++; return NULL; }
static void threads(void) {
    clear_env(); unlink(g_marker); etr_safe_test_reset(); etr_safe_boot();
    pthread_t t[4];
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, rec_thread, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    FILE *f = fopen(g_marker, "rb"); char b[600] = ""; if (f) { size_t k = fread(b, 1, sizeof b - 1, f); b[k] = 0; fclose(f); }
    etr_safe_marker m; etr_safe_parse(b, &m); CHECK(m.count == 1, "4 threads: one record (count %d)", m.count);
    clear_env(); setenv("DM_GFX_FAKE_GPU_CRASH", "1:lost", 1); etr_safe_test_reset(); etr_safe_boot(); usleep(1100000);
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, fake_thread, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    CHECK(g_fired == 1, "the test fires once (%d)", g_fired);
}

int main(int argc, char **argv) {
    snprintf(g_dir, sizeof g_dir, "%s", argc > 1 ? argv[1] : "/tmp");
    snprintf(g_marker, sizeof g_marker, "%s/gfx-safe-mode", g_dir);
    setenv("DM_SAFE_DIR", g_dir, 1);
    rules(); boot_cases(); threads();
    unlink(g_marker);
#ifdef DM_NO_TRANSLATOR
    const char *build = "no translator";
#else
    const char *build = "with translator";
#endif
    printf("etr_safe_test (%s): %d checks, %d failed\n", build, g_checks, g_fail);
    return g_fail ? 1 : 0;
}
