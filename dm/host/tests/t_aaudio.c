// [5.5f.4] hle_audio.c on a mock AAudio (aaudio_mock/aaudio/AAudio.h, implemented here): one consumer of the output queue at a time, every block
// released exactly once, a device recovery never outlives its output (review 05, 19, 20). Built with WSL gcc plain / ASan+UBSan / TSan by
// fs_audio_wsl_test.sh. The mock: each stream has its own callback thread; a data callback is delivered 3 ms after the thread saw the stream started,
// so a requestStop nearly always has one more callback land after it (AAudio's stop is asynchronous); a disconnect is raised from a thread of its own
// (as AAudio does); an open or a start can be made to fail.
// Checks (expected values from the semantics, not from the implementation):
//   A (review 20) 10 background / foreground cycles while playing: blocks keep coming back in both phases, none comes back twice, the sound card
//     callback runs again after each return, no call on a closed stream;
//   B (review 19) a disconnect whose reopened stream will not start: blocks keep coming back (the silent sink), and once the device starts again
//     the sound card consumes and the silent sink is gone; the same with a reopen that fails twice;
//   C (review 05) a recovery job held until its output is closed and a new output is open: the job then touches neither (ASan: no use after free;
//     the new output's stream stays open and started).
#include "../hle_audio.c"
#include <sched.h>
#include <time.h>

uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t om_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { const void *k; void *v; } om[16];
void *objmap_get(const void *k) { void *v = NULL; pthread_mutex_lock(&om_mu); for (int i = 0; i < 16; i++) if (om[i].k == k) v = om[i].v; pthread_mutex_unlock(&om_mu); return v; }
void objmap_put(const void *k, void *v) { pthread_mutex_lock(&om_mu); for (int i = 0; i < 16; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; break; } pthread_mutex_unlock(&om_mu); }
void *objmap_del(const void *k) { void *v = NULL; pthread_mutex_lock(&om_mu); for (int i = 0; i < 16; i++) if (om[i].k == k) { om[i].k = 0; v = om[i].v; } pthread_mutex_unlock(&om_mu); return v; }
void hle_signal_system_event(void *g) { (void)g; }
void hle_bind_system_event(void *g, int autoclear) { (void)g; (void)autoclear; }

// ---------- the mock AAudio ----------
struct AAudioStreamBuilderStruct { int ch; AAudioStream_dataCallback dcb; void *duser; AAudioStream_errorCallback ecb; void *euser; };
struct AAudioStreamStruct {
    int ch; AAudioStream_dataCallback dcb; void *duser; AAudioStream_errorCallback ecb; void *euser;
    pthread_t th; _Atomic int run, started, closed; _Atomic uint64_t cbs;
};
enum { MAXST = 128 };
static AAudioStream *g_st[MAXST]; static _Atomic int g_nst;   // never freed: a call on a closed stream is counted, not a crash
static _Atomic int g_fail_open, g_fail_start, g_mock_err;
static void merr(const char *what, AAudioStream *s) { atomic_fetch_add(&g_mock_err, 1); fprintf(stderr, "  MOCK ERROR: %s on stream %p\n", what, (void *)s); }
static void *mock_cb_thread(void *p) {
    AAudioStream *s = p; int16_t buf[96 * 2];
    while (atomic_load(&s->run)) {
        if (!atomic_load(&s->started)) { usleep(500); continue; }
        usleep(3000);   // the callback lands 3 ms after the thread saw the stream started: usually after a requestStop made meanwhile
        s->dcb(s, s->duser, buf, 96);
        atomic_fetch_add(&s->cbs, 1);
    }
    return NULL;
}
const char *AAudio_convertResultToText(aaudio_result_t r) { return r == AAUDIO_OK ? "OK" : "mock error"; }
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b) { *b = calloc(1, sizeof **b); return AAUDIO_OK; }
void AAudioStreamBuilder_setDirection(AAudioStreamBuilder *b, aaudio_direction_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setSampleRate(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setChannelCount(AAudioStreamBuilder *b, int32_t v) { b->ch = v; }
void AAudioStreamBuilder_setFormat(AAudioStreamBuilder *b, aaudio_format_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, aaudio_performance_mode_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, aaudio_usage_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, aaudio_content_type_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *u) { b->dcb = cb; b->duser = u; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb, void *u) { b->ecb = cb; b->euser = u; }
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **out) {
    int f = atomic_load(&g_fail_open); if (f > 0 && atomic_compare_exchange_strong(&g_fail_open, &f, f - 1)) { *out = NULL; return AAUDIO_ERROR_UNAVAILABLE; }
    int n = atomic_fetch_add(&g_nst, 1); if (n >= MAXST) { merr("too many streams", NULL); return AAUDIO_ERROR_INTERNAL; }
    AAudioStream *s = calloc(1, sizeof *s); s->ch = b->ch; s->dcb = b->dcb; s->duser = b->duser; s->ecb = b->ecb; s->euser = b->euser;
    atomic_store(&s->run, 1); g_st[n] = s; pthread_create(&s->th, NULL, mock_cb_thread, s);
    *out = s; return AAUDIO_OK;
}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { free(b); return AAUDIO_OK; }
int32_t AAudioStream_getChannelCount(AAudioStream *s) { return s->ch; }
int32_t AAudioStream_getSampleRate(AAudioStream *s) { (void)s; return 48000; }
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *s) { (void)s; return AAUDIO_PERFORMANCE_MODE_LOW_LATENCY; }
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s) { (void)s; return 96; }
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s) { (void)s; return 192; }
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s) { (void)s; return 1920; }
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) {
    if (atomic_load(&s->closed)) { merr("requestStart after close", s); return AAUDIO_ERROR_INVALID_STATE; }
    int f = atomic_load(&g_fail_start); if (f > 0 && atomic_compare_exchange_strong(&g_fail_start, &f, f - 1)) return AAUDIO_ERROR_UNAVAILABLE;
    atomic_store(&s->started, 1); return AAUDIO_OK;
}
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) {
    if (atomic_load(&s->closed)) { merr("requestStop after close", s); return AAUDIO_ERROR_INVALID_STATE; }
    atomic_store(&s->started, 0); return AAUDIO_OK;   // asynchronous: a callback already on its way still lands
}
aaudio_result_t AAudioStream_close(AAudioStream *s) {
    if (atomic_exchange(&s->closed, 1)) { merr("close twice", s); return AAUDIO_ERROR_INVALID_STATE; }
    atomic_store(&s->started, 0); atomic_store(&s->run, 0); pthread_join(s->th, NULL);   // AAudio: no callback after close returns
    return AAUDIO_OK;
}
static void *mock_disconnect_th(void *p) { AAudioStream *s = p; atomic_store(&s->started, 0); s->ecb(s, s->euser, AAUDIO_ERROR_DISCONNECTED); return NULL; }
static void mock_disconnect(AAudioStream *s) { pthread_t th; pthread_create(&th, NULL, mock_disconnect_th, s); pthread_join(th, NULL); }
static void mock_cleanup(void) { for (int i = 0; i < atomic_load(&g_nst); i++) { if (!atomic_load(&g_st[i]->closed)) AAudioStream_close(g_st[i]); free(g_st[i]); } }

// ---------- the game side: 8 blocks, each appended again as soon as it comes back ----------
enum { NB = 8, BSZ = 960 };
typedef struct {
    void *out; pthread_t th; _Atomic int run;
    gbuf b[NB]; int16_t data[NB][BSZ / 2]; _Atomic int inflight[NB];
    _Atomic uint64_t released, doubles;
} game;
static void *game_main(void *p) {
    game *g = p;
    for (int i = 0; i < NB; i++) { g->b[i] = (gbuf){g->data[i], BSZ, BSZ}; atomic_store(&g->inflight[i], 1); if (!h_au_Append(g->out, &g->b[i])) atomic_store(&g->inflight[i], 0); }
    while (atomic_load(&g->run)) {
        gbuf *b = h_au_Released(g->out);
        if (!b) { usleep(200); continue; }
        int i = (int)(b - g->b);
        if (i < 0 || i >= NB || !atomic_exchange(&g->inflight[i], 0)) { atomic_fetch_add(&g->doubles, 1); continue; }   // came back without being in flight
        atomic_fetch_add(&g->released, 1);
        atomic_store(&g->inflight[i], 1); if (!h_au_Append(g->out, b)) atomic_store(&g->inflight[i], 0);
    }
    return NULL;
}
static void game_start(game *g, void *out) { memset(g, 0, sizeof *g); g->out = out; atomic_store(&g->run, 1); pthread_create(&g->th, NULL, game_main, g); }
static void game_stop(game *g) { atomic_store(&g->run, 0); pthread_join(g->th, NULL); }

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL "); } else printf("  ok   "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static void ms(int n) { usleep((useconds_t)n * 1000); }
static uint64_t rel_in(game *g, int n) { uint64_t r0 = atomic_load(&g->released); ms(n); return atomic_load(&g->released) - r0; }
static AAudioStream *stream_of(void *out) { pthread_mutex_lock(&g_aos_lock); AAudioStream *s = ao(out)->au; pthread_mutex_unlock(&g_aos_lock); return s; }
static int dev_on_of(void *out) { pthread_mutex_lock(&g_aos_lock); int d = ao(out)->dev_on, n = ao(out)->null_on; pthread_mutex_unlock(&g_aos_lock); return d * 2 + n; }   // 2 = sound card, 1 = silent sink, 3 = both (never)

// C: the held recovery job
static sem_t g_hook_in, g_hook_go; static _Atomic int g_hold;
static void hold_hook(uint64_t id) { (void)id; if (!atomic_load(&g_hold)) return; sem_post(&g_hook_in); sem_wait(&g_hook_go); }

int main(void) {
    setenv("DM_AUDIO", "1", 1);
    uint8_t prm[16]; h_au_InitParam(prm); prm[4] = 2;   // stereo
    static char key1[16], key2[16], key3[16]; game g;

    printf("A: 10 background / foreground cycles while playing (review 20)\n");
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK && stream_of(key1), "the output opens with a sound card stream");
    game_start(&g, key1); h_au_Start(key1);
    CHECK(rel_in(&g, 60) > 0 && dev_on_of(key1) == 2, "playing: blocks come back, the sound card is the only consumer");
    int bad_bg = 0, bad_fg = 0, bad_own = 0, bad_cb = 0;
    for (int c = 0; c < 10; c++) {
        dm_audio_suspend(1);
        if (dev_on_of(key1) != 1) bad_own++;
        if (!rel_in(&g, 40)) bad_bg++;
        uint64_t rc = dm_audio_render_calls();
        dm_audio_suspend(0);
        if (dev_on_of(key1) != 2) bad_own++;
        if (!rel_in(&g, 40)) bad_fg++;
        if (dm_audio_render_calls() == rc) bad_cb++;
    }
    CHECK(!bad_bg && !bad_fg, "blocks come back in every phase (background misses %d, foreground misses %d)", bad_bg, bad_fg);
    CHECK(!bad_own, "exactly one consumer after every switch (%d wrong)", bad_own);
    CHECK(!bad_cb, "the sound card callback consumes again after every return (%d cycles without)", bad_cb);
    CHECK(atomic_load(&g.doubles) == 0, "no block came back twice (%llu, released %llu)", (unsigned long long)atomic_load(&g.doubles), (unsigned long long)atomic_load(&g.released));

    printf("B: a disconnect whose new stream will not start (review 19)\n");
    g_recov_test_us = 60000;   // tries 60 ms apart instead of 0.5 s .. 4 s
    atomic_store(&g_fail_start, 2);
    AAudioStream *s0 = stream_of(key1); mock_disconnect(s0); ms(30);
    CHECK(atomic_load(&s0->closed), "the disconnected stream is closed by the recovery job");
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 40) > 0, "start failed: the silent sink took the queue, blocks keep coming back");
    ms(200);
    AAudioStream *s1 = stream_of(key1);
    uint64_t c1 = s1 ? atomic_load(&s1->cbs) : 0;
    CHECK(s1 && s1 != s0 && dev_on_of(key1) == 2 && rel_in(&g, 60) > 0 && atomic_load(&s1->cbs) > c1, "a later try started the device again: the sound card consumes, the silent sink is gone");
    atomic_store(&g_fail_open, 2);
    s0 = stream_of(key1); mock_disconnect(s0); ms(30);
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 40) > 0, "reopen failed: the silent sink consumes");
    ms(250);
    CHECK(stream_of(key1) && dev_on_of(key1) == 2 && rel_in(&g, 40) > 0, "after the failed opens the device is back and consumes alone");
    CHECK(atomic_load(&g.doubles) == 0, "no block came back twice (released %llu)", (unsigned long long)atomic_load(&g.released));
    dm_audio_suspend(1); s0 = stream_of(key1); mock_disconnect(s0); ms(40);
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 40) > 0, "a disconnect while in the background: reopened, the silent sink stays the consumer");
    dm_audio_suspend(0); ms(20);
    CHECK(dev_on_of(key1) == 2 && rel_in(&g, 40) > 0, "back in the foreground the reopened stream consumes");
    game_stop(&g);
    h_au_Stop(key1);
    CHECK(dev_on_of(key1) == 0, "stopped: nobody consumes");
    h_au_Close(key1);

    printf("C: a recovery job held until its output is closed (review 05)\n");
    sem_init(&g_hook_in, 0, 0); sem_init(&g_hook_go, 0, 0); g_recov_test_hook = hold_hook; atomic_store(&g_hold, 1);
    CHECK(h_au_Open(key2, NULL, NULL, prm) == RES_OK, "output 2 opens");
    game_start(&g, key2); h_au_Start(key2); ms(30);
    AAudioStream *s2 = stream_of(key2); mock_disconnect(s2); sem_wait(&g_hook_in);
    game_stop(&g); h_au_Close(key2);
    CHECK(atomic_load(&s2->closed), "closing the output closed its stream while the job waited");
    CHECK(h_au_Open(key3, NULL, NULL, prm) == RES_OK, "output 3 opens (may reuse the freed memory)");
    game_start(&g, key3); h_au_Start(key3); ms(20);
    AAudioStream *s3 = stream_of(key3);
    atomic_store(&g_hold, 0); sem_post(&g_hook_go); ms(80);
    CHECK(s3 && stream_of(key3) == s3 && !atomic_load(&s3->closed) && atomic_load(&s3->started), "the released job left output 3 and its stream alone");
    CHECK(dev_on_of(key3) == 2 && rel_in(&g, 40) > 0 && atomic_load(&g.doubles) == 0, "output 3 plays through its sound card");
    // a disconnect of output 3 whose job is then outrun by a second error of the same stream: one reopen, not two
    s3 = stream_of(key3); mock_disconnect(s3); mock_disconnect(s3); ms(60);
    CHECK(stream_of(key3) && stream_of(key3) != s3 && dev_on_of(key3) == 2 && rel_in(&g, 40) > 0, "two errors of one stream: one reopen, the device consumes");
    game_stop(&g); h_au_Close(key3);

    CHECK(atomic_load(&g_mock_err) == 0, "no call on a closed stream, no double close (%d)", atomic_load(&g_mock_err));
    mock_cleanup();
    printf("== %d checks, %d failed ==\n", checks, fails);
    return fails != 0;
}
