// [6.7 3.12] Host test of hle_etr_jobs.c: the DM_JOB_THREADS layout patch (plan, all-or-nothing apply, the module patch with mprotect)
// and the job census (pure sample / line maths, the sampler thread against a fake job manager with racing workers).
#include "../dm.h"
#include "../hle_etr_jobs.h"
#include <stdatomic.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

uint64_t guest_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
void dm_etr_jobs_patch(module_t *m);

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// the Switch build's words (independent copy of what the module expects)
static const struct { uint64_t off; uint32_t w; } k_img[] = {
    {0x2d1ba58, 0x528003e1u}, {0x2d1ba5c, 0x9400034au}, {0x2d1ba68, 0x52800409u}, {0x2d1ba8c, 0x528000b4u}, {0x2d1ba90, 0xb9008a74u},
    {0x2d1be40, 0xfd423540u}, {0x2d1be44, 0xd2800029u}, {0x2d1be48, 0xf2c000e9u}, {0x2d1be64, 0xb9004d0au}, {0x2d1be68, 0xfc044100u}, {0x2d1be70, 0xb900610au},
};
#define IMG (0x2d1c000u)
static void fill(uint8_t *b) { for (size_t i = 0; i < sizeof k_img / sizeof *k_img; i++) memcpy(b + k_img[i].off, &k_img[i].w, 4); }
static uint32_t rd(const uint8_t *b, uint64_t o) { uint32_t v; memcpy(&v, b + o, 4); return v; }

static void t_effective(void) {
    char why[256]; const char *in[] = {NULL, "", "0", "1", "3", "4", "5", "6", "8", "-1", "x"}; const int want[] = {5, 5, 3, 3, 3, 4, 5, 5, 5, 3, 3};   /* [owner 3.12] unset = 5 */
    for (int i = 0; i < 11; i++) { int e = etr_jobs_effective(in[i], why, sizeof why); CHECK(e == want[i], "effective(%s) = %d, want %d (%s)", in[i] ? in[i] : "NULL", e, want[i], why); }
    etr_jobs_effective("7", why, sizeof why); CHECK(strstr(why, "6+") != NULL, "6+ explains: %s", why);
}

static void t_apply(void) {
    uint8_t *b = calloc(1, IMG); fill(b); uint64_t bad = 0;
    CHECK(etr_jobs_apply(b, IMG, 3, &bad) == 0, "layout 3 writes nothing");
    CHECK(etr_jobs_apply(b, IMG, 4, &bad) == 2, "layout 4 writes 2");
    CHECK(rd(b, 0x2d1be40) == 0xfd47a540u && rd(b, 0x2d1be70) == 0xb900611fu, "layout 4: stack + entry 4 group");
    CHECK(rd(b, 0x2d1be64) == 0xb9004d0au && rd(b, 0x2d1ba58) == 0x528003e1u, "layout 4 leaves entry 3 and the mask");
    CHECK(etr_jobs_apply(b, IMG, 5, &bad) == -1 && bad == 0x2d1be40, "a second patch is refused at the first changed word (bad %#llx)", (unsigned long long)bad);
    CHECK(rd(b, 0x2d1be64) == 0xb9004d0au && rd(b, 0x2d1ba58) == 0x528003e1u, "refused: nothing written");
    fill(b);
    CHECK(etr_jobs_apply(b, IMG, 5, &bad) == 4, "layout 5 writes 4");
    CHECK(rd(b, 0x2d1be40) == 0xfd47a540u && rd(b, 0x2d1be70) == 0xb900611fu && rd(b, 0x2d1be64) == 0xb9004d1fu && rd(b, 0x2d1ba58) == 0x528007e1u, "layout 5 words");
    fill(b); { uint32_t x = 0x52800005u; memcpy(b + 0x2d1ba8c, &x, 4); }   // another build: 6 workers
    CHECK(etr_jobs_apply(b, IMG, 5, &bad) == -1 && bad == 0x2d1ba8c, "anchor mismatch refused");
    CHECK(rd(b, 0x2d1be40) == 0xfd423540u && rd(b, 0x2d1be70) == 0xb900610au, "anchor mismatch: nothing written");
    CHECK(etr_jobs_apply(b, 0x2d1be00, 5, &bad) == -1, "short image refused");
    free(b);
}

static void t_module(void) {   // the host entry: page protections, env, layout in use
    uint8_t *b = mmap(NULL, IMG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); CHECK(b != MAP_FAILED, "mmap");
    if (b == MAP_FAILED) return;
    fill(b); mprotect(b, IMG, PROT_READ | PROT_EXEC);
    module_t m; memset(&m, 0, sizeof m); strcpy(m.name, "main"); m.base = b; m.size = IMG; m.text_end = 0x356ead0;
    unsetenv("DM_JOB_CENSUS"); setenv("DM_JOB_THREADS", "5", 1);
    dm_etr_jobs_patch(&m);
    CHECK(dm_etr_job_threads() == 5, "layout in use 5 (%d)", dm_etr_job_threads());
    CHECK(rd(b, 0x2d1ba58) == 0x528007e1u && rd(b, 0x2d1be64) == 0xb9004d1fu, "module patched");
    munmap(b, IMG);
}

static void mk(etr_jobs_snap *s, uint64_t state, int q0, int q5, const int *sleeping, uint64_t now) {
    memset(s, 0, sizeof *s); s->state = state; s->queued[0] = q0; s->queued[5] = q5; s->nworkers = 5;
    for (int i = 0; i < 5; i++) { s->group[i] = i < 3 ? 0 : 1; s->start[i] = sleeping[i] ? now - 100 : 0; }
}

static void t_census(void) {
    etr_jobs_census c; memset(&c, 0, sizeof c); etr_jobs_snap s; char line[1024]; const uint64_t hz = 19200000;
    const int none[5] = {0, 0, 0, 1, 1}, one[5] = {1, 0, 0, 1, 1}, all[5] = {1, 1, 1, 1, 1};
    mk(&s, 0, 0, 0, none, 1000000);
    CHECK(etr_jobs_line(&c, &s, 1000000, hz, 100, 3, line, sizeof line) == 0 && c.init, "first line starts the window");
    // 10 samples: 4 saturated (3 executing, 2 platform asleep, 5 queued), 3 with one game worker asleep and 2 queued (wake late), 3 idle
    for (int k = 0; k < 4; k++) { mk(&s, (uint64_t)2 << 18, 5, 0, none, 1000000); etr_jobs_sample(&c, &s); }
    for (int k = 0; k < 3; k++) { mk(&s, (uint64_t)1 << 12 | (uint64_t)2 << 18, 2, 1, one, 1000000); etr_jobs_sample(&c, &s); }
    for (int k = 0; k < 3; k++) { mk(&s, (uint64_t)3 << 12 | (uint64_t)2 << 18, 0, 0, all, 1000000); etr_jobs_sample(&c, &s); }
    CHECK(c.samples == 10 && c.exec_hist[3] == 4 && c.exec_hist[2] == 3 && c.exec_hist[0] == 3, "histogram %llu %llu %llu", (unsigned long long)c.exec_hist[3], (unsigned long long)c.exec_hist[2], (unsigned long long)c.exec_hist[0]);
    CHECK(c.sat == 4 && c.sat_queued == 20 && c.wake_late == 3 && c.plat_queued == 3, "sat %llu queued %llu late %llu plat %llu", (unsigned long long)c.sat, (unsigned long long)c.sat_queued, (unsigned long long)c.wake_late, (unsigned long long)c.plat_queued);
    // searching workers are not executing and not saturation
    { etr_jobs_census d; memset(&d, 0, sizeof d); mk(&s, (uint64_t)1 << 6, 5, 0, none, 1000000); etr_jobs_sample(&d, &s); CHECK(d.exec_hist[2] == 1 && d.sat == 0, "searching: exec 2, no saturation"); }
    // one second later: worker 1 slept 0.5 s (finished), worker 2 is asleep since 0.25 s before now, the platform workers slept all along
    const uint64_t t1 = 1000000 + hz; etr_jobs_snap e; memset(&e, 0, sizeof e); e.nworkers = 5;
    for (int i = 0; i < 5; i++) e.group[i] = i < 3 ? 0 : 1;
    e.total[0] = hz / 2; e.start[1] = t1 - hz / 4; e.total[3] = hz; e.total[4] = hz;
    CHECK(etr_jobs_line(&c, &e, t1, hz, 160, 3, line, sizeof line) == 1, "line after 1 s");
    printf("  %s\n", line);
    CHECK(strstr(line, "3 game + 2 platform") && strstr(line, "60 frames (60.0/s)"), "header: %s", line);
    CHECK(strstr(line, "G1 50 G2 75 G3 100 P4 0 P5 0"), "busy per worker: %s", line);
    CHECK(strstr(line, "game 37.5, platform 0.0"), "busy ms per frame (0.5+0.75+1 s over 60 frames): %s", line);   // (0.5 + 0.75 + 1) * 1000 / 60
    CHECK(strstr(line, "0:30 1:0 2:30 3:40") && strstr(line, "no game worker free 40.0 % (avg 5.0 queued)") && strstr(line, "sleeps 30.0 %"), "census part: %s", line);
    CHECK(c.samples == 0 && c.t0 == t1 && c.sleep0[1] == hz / 4, "window reset");
    // the guest clock stood (pause): no line, the window is kept
    CHECK(etr_jobs_line(&c, &e, t1 + 10, hz, 170, 3, line, sizeof line) == 0 && c.t0 == t1, "paused clock: no line");
}

// a fake job manager for the sampler thread: 5 workers flip their sleep slots with the clock, under TSan
static uint8_t *g_mg; static _Atomic int g_stop, g_run;
static uint64_t tick(void) { return guest_ns() * 12 / 625; }
static uint64_t frames(void) { static _Atomic uint64_t f; return atomic_fetch_add(&f, 1); }
static void *worker(void *p) {
    const int i = (int)(intptr_t)p; uint8_t *pool = g_mg + ETR_JOBS_POOL_OFF; unsigned r = (unsigned)i * 2654435761u;
    while (!atomic_load(&g_run)) {
        r = r * 1103515245u + 12345u;
        const uint64_t t0 = tick(); __atomic_store_n((uint64_t *)(pool + 0x68 + i * 8), t0, __ATOMIC_RELAXED);
        __atomic_fetch_add((uint64_t *)pool, (uint64_t)1 << 12, __ATOMIC_ACQ_REL);
        usleep(50 + r % 300);
        __atomic_fetch_sub((uint64_t *)pool, (uint64_t)1 << 12, __ATOMIC_ACQ_REL);
        const uint64_t t1 = tick(); __atomic_fetch_add((uint64_t *)(pool + 0x90 + i * 8), t1 - t0, __ATOMIC_RELAXED);
        __atomic_store_n((uint64_t *)(pool + 0x68 + i * 8), 0, __ATOMIC_RELAXED);
        __atomic_store_n((uint64_t *)(g_mg + 0x100), (uint64_t)(r % 4), __ATOMIC_RELAXED);   // queue 0: tail = 0..3, head 0
        usleep(50 + r % 200);
    }
    return NULL;
}
static void t_thread(void) {
    g_mg = calloc(1, ETR_JOBS_POOL_OFF + 0x200); uint8_t *rec = calloc(5, 16);
    for (int i = 0; i < 5; i++) rec[i * 16 + 0xc] = i < 4 ? 0 : 1;
    etr_jobs_snap s; CHECK(etr_jobs_snap_read(&s, g_mg) == 0, "not initialised: no snapshot");
    *(uint32_t *)(g_mg + 0x88) = 5; *(uint64_t *)(g_mg + 0x98) = (uint64_t)(uintptr_t)rec;
    CHECK(etr_jobs_snap_read(&s, g_mg) == 1 && s.nworkers == 5 && s.group[3] == 0 && s.group[4] == 1, "snapshot groups");
    pthread_t w[5], c;
    for (int i = 0; i < 5; i++) pthread_create(&w[i], NULL, worker, (void *)(intptr_t)i);
    CHECK(etr_jobs_census_start(g_mg, 4, 200, 100, tick, frames, &g_stop, &c) == 0, "census thread");
    usleep(450000);
    atomic_store(&g_stop, 1); pthread_join(c, NULL); atomic_store(&g_run, 1);
    CHECK(atomic_load(&etr_jobs_lines) >= 2, "the sampler printed %llu lines", (unsigned long long)atomic_load(&etr_jobs_lines));
    for (int i = 0; i < 5; i++) pthread_join(w[i], NULL);
    free(rec); free(g_mg);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    t_effective(); t_apply(); t_module(); t_census(); t_thread();
    printf("etr_jobs_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
