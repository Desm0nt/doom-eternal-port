// [5.5f.4, 6.6] hle_audio.c on a mock AAudio (aaudio_mock/aaudio/AAudio.h, implemented here): one consumer of the output queue at a time, every block
// released exactly once, a device recovery never outlives its output (review 05, 19, 20); [6.6] the keeper of D16's audioout-keeper (HLE-17) on top of
// it: stalls, the wall-clock bridge, the hand-back at the first callback, the low-latency fallback, the session word, out of sessions. Built with WSL
// gcc plain / ASan+UBSan / TSan by fs_audio_wsl_test.sh. The mock: each stream has its own callback thread; a data callback is delivered 3 ms after the
// thread saw the stream started, so a requestStop nearly always has one more callback land after it (AAudio's stop is asynchronous); a disconnect or
// another error is raised from a thread of its own (as AAudio does); an open or a start can be made to fail; [6.6] a stream can be stuck (no callbacks,
// no error: D16 issues #12/#20, a stalled MMAP stream), every low-latency stream can be opened stuck (the Samsung S23+), the first callback after a start
// can come late (D16 #32, POCO F5 Pro), an open can be slow; a callback returning STOP stops the stream; the buffer size is recorded.
// Checks (expected values from the semantics, not from the implementation):
//   A (review 20) 10 background / foreground cycles while playing: blocks keep coming back in both phases, none comes back twice, the sound card
//     callback runs again after each return, no call on a closed stream;
//   B (review 19) a disconnect whose reopened stream will not start: blocks keep coming back (the silent sink), and once the device starts again
//     the sound card consumes and the silent sink is gone; the same with a reopen that fails twice;
//   C (review 05) a recovery job held until its output is closed and a new output is open: the job then touches neither (ASan: no use after free;
//     the new output's stream stays open and started).
//   D [6.6] a low-latency stream stalls while playing (no callback, no error): the silent sink takes the queue within the stall time + a tick, the
//     longest gap without a released block stays short, the stream is closed and reopened as NONE, and the queue goes back to the new stream;
//   E [6.6] an error other than a disconnect (TIMEOUT of a stuck MMAP stream) with stall detection off: the same recovery;
//   F [6.6] a slow first callback after a start (400 ms): the silent sink covers, the SAME stream gets the queue at its first callback, no NONE fallback;
//   G [6.6] requestStart fails at Start ("stolen"): the silent sink consumes at once, a reopened NONE stream plays;
//   H [6.6] every reopened stream stays silent (all LL and NONE streams stuck): after 3 hand-backs that never came the output stays on the silent sink,
//     blocks keep coming back; a resume opens a new stream again;
//   I [6.6] the session word: the AudioOut's first 8 bytes are non-zero after Open and 0 after Close; a 9th open returns 0xa99 (no die), a close frees
//     the slot; DM_AUDIO_FAKE_STALL exercises the whole path; the buffer floor raises a 768-frame buffer to 1536 (32 ms);
//   J [6.6] Close while a recovery job opens a new stream slowly outside the lock: Close waits, the job leaves the freed output alone (ASan).
#include "../hle_audio.c"
#include <sched.h>
#include <time.h>

uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t om_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { const void *k; void *v; } om[32];
void *objmap_get(const void *k) { void *v = NULL; pthread_mutex_lock(&om_mu); for (int i = 0; i < 32; i++) if (om[i].k == k) v = om[i].v; pthread_mutex_unlock(&om_mu); return v; }
void objmap_put(const void *k, void *v) { pthread_mutex_lock(&om_mu); for (int i = 0; i < 32; i++) if (!om[i].k) { om[i].k = k; om[i].v = v; break; } pthread_mutex_unlock(&om_mu); }
void *objmap_del(const void *k) { void *v = NULL; pthread_mutex_lock(&om_mu); for (int i = 0; i < 32; i++) if (om[i].k == k) { om[i].k = 0; v = om[i].v; } pthread_mutex_unlock(&om_mu); return v; }
void hle_signal_system_event(void *g) { (void)g; }
void hle_bind_system_event(void *g, int autoclear) { (void)g; (void)autoclear; }
static _Atomic int g_pc_notes;
void pc_note(const char *id, int applied, const char *fmt, ...) { (void)id; (void)applied; (void)fmt; atomic_fetch_add(&g_pc_notes, 1); }

// ---------- the mock AAudio ----------
struct AAudioStreamBuilderStruct { int ch, perf, cb_frames; AAudioStream_dataCallback dcb; void *duser; AAudioStream_errorCallback ecb; void *euser; };
struct AAudioStreamStruct {
    int ch, perf; AAudioStream_dataCallback dcb; void *duser; AAudioStream_errorCallback ecb; void *euser;
    pthread_t th; _Atomic int run, started, closed, stuck, cbstop; _Atomic uint64_t cbs, start_ns; _Atomic int32_t buf;
};
enum { MAXST = 256 };
static AAudioStream *g_st[MAXST]; static _Atomic int g_nst;   // never freed: a call on a closed stream is counted, not a crash
static _Atomic int g_fail_open, g_fail_start, g_mock_err;
static _Atomic int g_stuck_ll, g_stuck_all, g_first_delay_ms, g_open_delay_ms, g_mock_buf = 192;   // [6.6]
static pthread_mutex_t g_mock_mu = PTHREAD_MUTEX_INITIALIZER;
static void merr(const char *what, AAudioStream *s) { atomic_fetch_add(&g_mock_err, 1); fprintf(stderr, "  MOCK ERROR: %s on stream %p\n", what, (void *)s); }
static void *mock_cb_thread(void *p) {
    AAudioStream *s = p; int16_t buf[96 * 2];
    while (atomic_load(&s->run)) {
        if (!atomic_load(&s->started) || atomic_load(&s->stuck) || atomic_load(&s->cbstop)) { usleep(500); continue; }
        if (now_ns() - atomic_load(&s->start_ns) < (uint64_t)atomic_load(&g_first_delay_ms) * 1000000ull) { usleep(500); continue; }   // a late first callback
        usleep(3000);   // the callback lands 3 ms after the thread saw the stream started: usually after a requestStop made meanwhile
        if (s->dcb(s, s->duser, buf, 96) == AAUDIO_CALLBACK_RESULT_STOP) atomic_store(&s->cbstop, 1);   // STOP: the stream stops, no error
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
void AAudioStreamBuilder_setPerformanceMode(AAudioStreamBuilder *b, aaudio_performance_mode_t v) { b->perf = v; }
void AAudioStreamBuilder_setUsage(AAudioStreamBuilder *b, aaudio_usage_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setContentType(AAudioStreamBuilder *b, aaudio_content_type_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setSharingMode(AAudioStreamBuilder *b, aaudio_sharing_mode_t v) { if (v != AAUDIO_SHARING_MODE_SHARED) merr("sharing mode not SHARED", NULL); (void)b; }
void AAudioStreamBuilder_setFramesPerDataCallback(AAudioStreamBuilder *b, int32_t v) { b->cb_frames = v; }
void AAudioStreamBuilder_setBufferCapacityInFrames(AAudioStreamBuilder *b, int32_t v) { (void)b; (void)v; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *u) { b->dcb = cb; b->duser = u; }
void AAudioStreamBuilder_setErrorCallback(AAudioStreamBuilder *b, AAudioStream_errorCallback cb, void *u) { b->ecb = cb; b->euser = u; }
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **out) {
    if (atomic_load(&g_open_delay_ms)) usleep((useconds_t)atomic_load(&g_open_delay_ms) * 1000);
    int f = atomic_load(&g_fail_open); if (f > 0 && atomic_compare_exchange_strong(&g_fail_open, &f, f - 1)) { *out = NULL; return AAUDIO_ERROR_UNAVAILABLE; }
    int n = atomic_fetch_add(&g_nst, 1); if (n >= MAXST) { merr("too many streams", NULL); return AAUDIO_ERROR_INTERNAL; }
    AAudioStream *s = calloc(1, sizeof *s); s->ch = b->ch; s->dcb = b->dcb; s->duser = b->duser; s->ecb = b->ecb; s->euser = b->euser;
    s->perf = b->perf == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY ? AAUDIO_PERFORMANCE_MODE_LOW_LATENCY : AAUDIO_PERFORMANCE_MODE_NONE;
    atomic_store(&s->buf, atomic_load(&g_mock_buf));
    if (atomic_load(&g_stuck_all) || (atomic_load(&g_stuck_ll) && s->perf == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY)) atomic_store(&s->stuck, 1);
    atomic_store(&s->run, 1); g_st[n] = s; pthread_create(&s->th, NULL, mock_cb_thread, s);
    *out = s; return AAUDIO_OK;
}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { free(b); return AAUDIO_OK; }
int32_t AAudioStream_getChannelCount(AAudioStream *s) { return s->ch; }
int32_t AAudioStream_getSampleRate(AAudioStream *s) { (void)s; return 48000; }
aaudio_performance_mode_t AAudioStream_getPerformanceMode(AAudioStream *s) { return s->perf; }
int32_t AAudioStream_getFramesPerBurst(AAudioStream *s) { (void)s; return 96; }
int32_t AAudioStream_getBufferSizeInFrames(AAudioStream *s) { return atomic_load(&s->buf); }
int32_t AAudioStream_getBufferCapacityInFrames(AAudioStream *s) { (void)s; return 1920; }
aaudio_result_t AAudioStream_setBufferSizeInFrames(AAudioStream *s, int32_t v) { if (v > 1920) v = 1920; atomic_store(&s->buf, v); return v; }
int32_t AAudioStream_getFramesPerDataCallback(AAudioStream *s) { (void)s; return 0; }
int32_t AAudioStream_getXRunCount(AAudioStream *s) { (void)s; return 0; }
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) {
    if (atomic_load(&s->closed)) { merr("requestStart after close", s); return AAUDIO_ERROR_INVALID_STATE; }
    int f = atomic_load(&g_fail_start); if (f > 0 && atomic_compare_exchange_strong(&g_fail_start, &f, f - 1)) return AAUDIO_ERROR_UNAVAILABLE;
    atomic_store(&s->start_ns, now_ns()); atomic_store(&s->cbstop, 0); atomic_store(&s->started, 1); return AAUDIO_OK;
}
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) {
    if (atomic_load(&s->closed)) { merr("requestStop after close", s); return AAUDIO_ERROR_INVALID_STATE; }
    atomic_store(&s->started, 0); return AAUDIO_OK;   // asynchronous: a callback already on its way still lands
}
aaudio_result_t AAudioStream_close(AAudioStream *s) {
    if (atomic_exchange(&s->closed, 1)) { merr("close twice", s); return AAUDIO_ERROR_INVALID_STATE; }
    atomic_store(&s->started, 0); atomic_store(&s->run, 0); pthread_join(s->th, NULL);   // AAudio: no callback after close returns
    pthread_mutex_lock(&g_mock_mu); pthread_mutex_unlock(&g_mock_mu);   // the cleanup frees streams after this (a detached job may close the last one)
    return AAUDIO_OK;
}
typedef struct { AAudioStream *s; aaudio_result_t e; } merr_arg;
static void *mock_error_th(void *p) { merr_arg *m = p; atomic_store(&m->s->started, 0); m->s->ecb(m->s, m->s->euser, m->e); return NULL; }
static void mock_error(AAudioStream *s, aaudio_result_t e) { merr_arg m = {s, e}; pthread_t th; pthread_create(&th, NULL, mock_error_th, &m); pthread_join(th, NULL); }
static void mock_disconnect(AAudioStream *s) { if (!s) { merr("disconnect of no stream (the test lost the race)", NULL); return; } mock_error(s, AAUDIO_ERROR_DISCONNECTED); }
static void mock_cleanup(void) { pthread_mutex_lock(&g_mock_mu); pthread_mutex_unlock(&g_mock_mu); for (int i = 0; i < atomic_load(&g_nst); i++) { if (!atomic_load(&g_st[i]->closed)) AAudioStream_close(g_st[i]); free(g_st[i]); } }

// ---------- the game side: 8 blocks, each appended again as soon as it comes back ----------
enum { NB = 8, BSZ = 960 };
typedef struct {
    void *out; pthread_t th; _Atomic int run;
    gbuf b[NB]; int16_t data[NB][BSZ / 2]; _Atomic int inflight[NB];
    _Atomic uint64_t released, doubles, last_ns, maxgap_ns;
} game;
static void *game_main(void *p) {
    game *g = p;
    for (int i = 0; i < NB; i++) { g->b[i] = (gbuf){g->data[i], BSZ, BSZ}; atomic_store(&g->inflight[i], 1); if (!h_au_Append(g->out, &g->b[i])) atomic_store(&g->inflight[i], 0); }
    atomic_store(&g->last_ns, now_ns());
    while (atomic_load(&g->run)) {
        gbuf *b = h_au_Released(g->out);
        if (!b) { usleep(200); continue; }
        int i = (int)(b - g->b);
        if (i < 0 || i >= NB || !atomic_exchange(&g->inflight[i], 0)) { atomic_fetch_add(&g->doubles, 1); continue; }   // came back without being in flight
        atomic_fetch_add(&g->released, 1);
        uint64_t t = now_ns(), gap = t - atomic_load(&g->last_ns); atomic_store(&g->last_ns, t); if (gap > atomic_load(&g->maxgap_ns)) atomic_store(&g->maxgap_ns, gap);
        atomic_store(&g->inflight[i], 1); if (!h_au_Append(g->out, b)) atomic_store(&g->inflight[i], 0);
    }
    return NULL;
}
static void game_start(game *g, void *out) { memset(g, 0, sizeof *g); g->out = out; atomic_store(&g->run, 1); pthread_create(&g->th, NULL, game_main, g); }
static void game_stop(game *g) { atomic_store(&g->run, 0); pthread_join(g->th, NULL); }
static uint64_t gap_reset(game *g) { atomic_store(&g->last_ns, now_ns()); atomic_store(&g->maxgap_ns, 0); return 0; }
static double gap_ms(game *g) { return (double)atomic_load(&g->maxgap_ns) / 1e6; }

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("  FAIL "); } else printf("  ok   "); printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)
static void ms(int n) { usleep((useconds_t)n * 1000); }
static uint64_t rel_in(game *g, int n) { uint64_t r0 = atomic_load(&g->released); ms(n); return atomic_load(&g->released) - r0; }
static AAudioStream *stream_of(void *out) { pthread_mutex_lock(&g_aos_lock); AAudioStream *s = ao(out)->au; pthread_mutex_unlock(&g_aos_lock); return s; }
static int dev_on_of(void *out) { pthread_mutex_lock(&g_aos_lock); int d = ao(out)->dev_on && atomic_load(&ao(out)->cb_own), n = ao(out)->null_on; pthread_mutex_unlock(&g_aos_lock); return d * 2 + n; }   // 2 = sound card, 1 = silent sink, 3 = both (never)
static int wait_for(void *out, int want, int max_ms) { for (int t = 0; t < max_ms; t += 5) { if (dev_on_of(out) == want) return 1; ms(5); } return dev_on_of(out) == want; }
static int wait_new(void *out, AAudioStream *old, int max_ms) {   // a stream other than old consumes alone
    for (int t = 0; t < max_ms; t += 5) { AAudioStream *s = stream_of(out); if (s && s != old && dev_on_of(out) == 2) return 1; ms(5); }
    AAudioStream *s = stream_of(out); return s && s != old && dev_on_of(out) == 2; }
static int perf_of(void *out) { AAudioStream *s = stream_of(out); return s ? s->perf : -1; }
static void set_safe(int v) { atomic_store(&g_aa_safe, v); }   // the low-latency fallback is per process: each scenario starts from its own state

// C: the held recovery job
static sem_t g_hook_in, g_hook_go; static _Atomic int g_hold;
static void hold_hook(uint64_t id) { (void)id; if (!atomic_load(&g_hold)) return; sem_post(&g_hook_in); sem_wait(&g_hook_go); }

int main(void) {
    setenv("DM_AUDIO", "1", 1);
    g_keep_test_ms = 10;   // the keeper ticks every 10 ms (50 on the phone)
    uint8_t prm[16]; h_au_InitParam(prm); prm[4] = 2;   // stereo
    static char key1[16], key2[16], key3[16]; game g;
    set_safe(0);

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
    CHECK(wait_new(key1, s0, 1500), "a later try started the device again: the sound card consumes, the silent sink is gone");
    AAudioStream *s1 = stream_of(key1);
    uint64_t c1 = s1 ? atomic_load(&s1->cbs) : 0;
    CHECK(s1 && rel_in(&g, 60) > 0 && atomic_load(&s1->cbs) > c1, "its callbacks consume");
    atomic_store(&g_fail_open, 2);
    s0 = stream_of(key1); mock_disconnect(s0); ms(30);
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 40) > 0, "reopen failed: the silent sink consumes");
    CHECK(wait_new(key1, s0, 1500) && rel_in(&g, 40) > 0, "after the failed opens the device is back and consumes alone");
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
    s3 = stream_of(key3); int n0 = atomic_load(&g_nst); mock_disconnect(s3); mock_disconnect(s3); ms(60);
    CHECK(stream_of(key3) && stream_of(key3) != s3 && wait_for(key3, 2, 200) && rel_in(&g, 40) > 0 && atomic_load(&g_nst) == n0 + 1, "two errors of one stream: one reopen (%d new), the device consumes", atomic_load(&g_nst) - n0);
    game_stop(&g); h_au_Close(key3);
    g_recov_test_hook = NULL;

    printf("D: a low-latency stream stalls while playing: no callback, no error (D16 issues #12/#20)\n");
    set_safe(0);
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK && perf_of(key1) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY, "the output opens a low-latency stream");
    game_start(&g, key1); h_au_Start(key1); ms(60);
    s0 = stream_of(key1); gap_reset(&g);
    atomic_store(&s0->stuck, 1);
    ms(200);
    CHECK(dev_on_of(key1) == 2 && stream_of(key1) == s0, "within the stall time (250 ms) nothing changes yet");
    CHECK(wait_new(key1, s0, 600), "the stream was replaced and the new one consumes alone");
    CHECK(atomic_load(&s0->closed), "the stalled stream is closed");
    CHECK(perf_of(key1) == AAUDIO_PERFORMANCE_MODE_NONE && atomic_load(&g_aa_safe) == 1, "the new stream is NONE: the process left low latency");
    CHECK(rel_in(&g, 60) > 0 && gap_ms(&g) < 400, "blocks never stopped for long: longest gap %.0f ms (stall 250 ms + one tick + one block)", gap_ms(&g));
    CHECK(atomic_load(&g.doubles) == 0, "no block came back twice (released %llu)", (unsigned long long)atomic_load(&g.released));
    pthread_mutex_lock(&g_aos_lock); int inc = ao(key1)->incidents; pthread_mutex_unlock(&g_aos_lock);
    CHECK(inc == 1, "one incident (%d)", inc);
    game_stop(&g); h_au_Close(key1);

    printf("E: an error other than a disconnect (TIMEOUT of a stuck MMAP stream), stall detection off\n");
    set_safe(0); atomic_store(&g_stall_ms, 0);
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK, "output opens");
    game_start(&g, key1); h_au_Start(key1); ms(40);
    s0 = stream_of(key1); atomic_store(&s0->stuck, 1); ms(300);
    CHECK(stream_of(key1) == s0 && dev_on_of(key1) == 2, "stall detection off: a silent stream is left alone until it reports");
    gap_reset(&g); mock_error(s0, AAUDIO_ERROR_TIMEOUT);
    CHECK(wait_new(key1, s0, 400) && atomic_load(&s0->closed), "the TIMEOUT closed and replaced the stream, the new one consumes");
    CHECK(perf_of(key1) == AAUDIO_PERFORMANCE_MODE_NONE, "an error on a low-latency stream: NONE");
    CHECK(rel_in(&g, 60) > 0 && atomic_load(&g.doubles) == 0, "blocks come back, none twice");
    game_stop(&g); h_au_Close(key1);
    atomic_store(&g_stall_ms, 250);

    printf("F: a slow first callback after the start (D16 #32: 400 ms)\n");
    set_safe(0); atomic_store(&g_first_delay_ms, 400);
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK, "output opens");
    game_start(&g, key1); s0 = stream_of(key1); gap_reset(&g); h_au_Start(key1);
    ms(320);
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 40) > 0, "no callback yet after the stall time: the silent sink consumes");
    CHECK(wait_for(key1, 2, 400) && stream_of(key1) == s0 && !atomic_load(&s0->closed), "the first callback came: the SAME stream got the queue back");
    CHECK(atomic_load(&g_aa_safe) == 0 && perf_of(key1) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY, "no fallback to NONE");
    CHECK(gap_ms(&g) < 400 && atomic_load(&g.doubles) == 0, "longest gap %.0f ms, no block twice", gap_ms(&g));
    atomic_store(&g_first_delay_ms, 0);
    // the same on a resume: a late first callback after the return is bridged too
    dm_audio_suspend(1); ms(20); atomic_store(&g_first_delay_ms, 400); gap_reset(&g); dm_audio_suspend(0);
    ms(320);
    CHECK(dev_on_of(key1) == 1, "after a resume with a late first callback the silent sink covers");
    CHECK(wait_for(key1, 2, 400) && stream_of(key1) == s0, "the stream gets the queue back at its first callback");
    CHECK(gap_ms(&g) < 400 && atomic_load(&g_aa_safe) == 0, "longest gap %.0f ms, still low latency", gap_ms(&g));
    atomic_store(&g_first_delay_ms, 0);
    game_stop(&g); h_au_Close(key1);

    printf("G: requestStart fails at Start (\"stream was probably stolen\")\n");
    set_safe(0);
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK, "output opens");
    g_recov_test_hook = hold_hook; atomic_store(&g_hold, 1);   // the job waits until the bridge is checked
    game_start(&g, key1); s0 = stream_of(key1); atomic_store(&g_fail_start, 1); h_au_Start(key1); sem_wait(&g_hook_in);
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 30) > 0, "start failed: the silent sink consumes at once");
    atomic_store(&g_hold, 0); sem_post(&g_hook_go);
    CHECK(wait_new(key1, s0, 500) && atomic_load(&s0->closed), "a reopened stream consumes, the failed one is closed");
    CHECK(perf_of(key1) == AAUDIO_PERFORMANCE_MODE_NONE && rel_in(&g, 40) > 0 && atomic_load(&g.doubles) == 0, "NONE, blocks come back, none twice");
    game_stop(&g); h_au_Close(key1);

    printf("H: every stream stays silent (all stuck): give up after 3 reopened streams never called back\n");
    set_safe(0);
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK, "output opens");
    game_start(&g, key1); h_au_Start(key1); ms(40);
    atomic_store(&g_stuck_all, 1); gap_reset(&g);
    atomic_store(&stream_of(key1)->stuck, 1);
    ms(300 + 3 * 2200);   // the stall, then 3 reopened streams waiting 2 s each for their first callback
    pthread_mutex_lock(&g_aos_lock); aout *ah = ao(key1); int h_rec = ah->recovering, h_null = ah->null_on, h_inc = ah->incidents; AAudioStream *h_au = ah->au; pthread_mutex_unlock(&g_aos_lock);
    CHECK(!h_rec && !h_au && h_null && h_inc == 4, "gave up: no stream, the silent sink consumes, no job (incidents %d)", h_inc);
    CHECK(rel_in(&g, 60) > 0 && gap_ms(&g) < 400 && atomic_load(&g.doubles) == 0, "blocks kept coming back the whole time: longest gap %.0f ms", gap_ms(&g));
    atomic_store(&g_stuck_all, 0);
    dm_audio_suspend(1); ms(20); dm_audio_suspend(0);
    CHECK(stream_of(key1) && wait_for(key1, 2, 200) && rel_in(&g, 40) > 0, "a resume opened a new stream and it consumes");
    game_stop(&g); h_au_Close(key1);

    printf("I: the session word, out of sessions, DM_AUDIO_FAKE_STALL, the buffer floor\n");
    set_safe(0); atomic_store(&g_mock_buf, 768);
    static char keys[AOMAX + 1][16];
    for (int i = 0; i < AOMAX; i++) h_au_Open(keys[i], NULL, NULL, prm);
    CHECK(*(void **)keys[0] != NULL && *(void **)keys[AOMAX - 1] != NULL, "Open wrote the session word into the AudioOut's first 8 bytes");
    CHECK(h_au_Open(keys[AOMAX], NULL, NULL, prm) == RES_AUDOUT_OUT_OF_SESSIONS && *(void **)keys[AOMAX] == NULL, "the 9th open returns 0xa99 and writes nothing (no die)");
    CHECK(atomic_load(&stream_of(keys[0])->buf) == 1536, "a 768-frame buffer was raised to the 32 ms floor (%d)", atomic_load(&stream_of(keys[0])->buf));
    h_au_Close(keys[3]);
    CHECK(*(void **)keys[3] == NULL, "Close cleared the session word");
    CHECK(h_au_Open(keys[AOMAX], NULL, NULL, prm) == RES_OK, "a close freed the slot");
    for (int i = 0; i <= AOMAX; i++) if (i != 3) h_au_Close(keys[i]);
    atomic_store(&g_mock_buf, 192);
    CHECK(atomic_load(&g_pc_notes) == 1, "one [pc] line");
    atomic_store(&g_fake_ms, 150);
    CHECK(h_au_Open(key1, NULL, NULL, prm) == RES_OK, "output opens (DM_AUDIO_FAKE_STALL=150)");
    atomic_store(&g_hold, 1);
    game_start(&g, key1); s0 = stream_of(key1); h_au_Start(key1); gap_reset(&g);
    CHECK(wait_for(key1, 2, 50), "the low-latency stream plays");
    sem_wait(&g_hook_in);   // the keeper saw the fake stall and sent the job (held here)
    CHECK(dev_on_of(key1) == 1 && rel_in(&g, 30) > 0, "the low-latency stream fakes a stall: the silent sink took over");
    atomic_store(&g_hold, 0); sem_post(&g_hook_go);
    CHECK(wait_new(key1, s0, 600) && perf_of(key1) == AAUDIO_PERFORMANCE_MODE_NONE, "reopened as NONE (not affected by the fake), consumes");
    CHECK(rel_in(&g, 300) > 0 && dev_on_of(key1) == 2 && gap_ms(&g) < 400 && atomic_load(&g.doubles) == 0, "the NONE stream keeps playing: longest gap %.0f ms", gap_ms(&g));
    atomic_store(&g_fake_ms, 0); g_recov_test_hook = NULL;
    game_stop(&g); h_au_Close(key1);

    printf("J: Close while a recovery job opens a new stream slowly outside the lock\n");
    set_safe(0);
    CHECK(h_au_Open(key2, NULL, NULL, prm) == RES_OK, "output opens");
    game_start(&g, key2); h_au_Start(key2); ms(30);
    s2 = stream_of(key2); atomic_store(&g_open_delay_ms, 150);
    mock_disconnect(s2); ms(40);   // the job closed the stream and is inside the slow open
    pthread_mutex_lock(&g_aos_lock); int busy = ao(key2)->busy; pthread_mutex_unlock(&g_aos_lock);
    uint64_t t0 = now_ns(); game_stop(&g); h_au_Close(key2); double waited = (double)(now_ns() - t0) / 1e6;
    CHECK(busy == 1 && waited > 50, "Close waited for the job's open (busy %d, %.0f ms)", busy, waited);
    int nj = atomic_load(&g_nst); ms(250);
    AAudioStream *last = g_st[nj - 1];
    CHECK(atomic_load(&last->closed) && !atomic_load(&last->started), "the job closed the stream it opened for the closed output, never started it");
    atomic_store(&g_open_delay_ms, 0);

    atomic_store(&g_keep_run, 0); if (g_keep_live) pthread_join(g_keep_th, NULL);
    ms(50);
    CHECK(atomic_load(&g_mock_err) == 0, "no call on a closed stream, no double close, always SHARED (%d)", atomic_load(&g_mock_err));
    mock_cleanup();
    printf("== %d checks, %d failed ==\n", checks, fails);
    return fails != 0;
}
