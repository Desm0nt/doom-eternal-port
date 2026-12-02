// nn::audio AudioOut：游戏（FMOD nx 输出层）按块追加 PCM 缓冲，播完由系统放回「已释放」队列并触发事件。
// 宿主：真出声 = CoreAudio AudioUnit（Mac DefaultOutput / iOS RemoteIO）、安卓 AAudio；静音接收端 = 按真实时间消耗缓冲（不出声，节奏与真机一致）。
//       iOS 缺省真出声（产品必须有声音），测试要静音显式 DM_AUDIO=0；Mac 命令行宿主缺省静音接收端（回放 / 闸门不出声），DM_AUDIO=1 真出声；
//       Mac App（app_mac.m）是产品，启动时设 DM_AUDIO=1（「没有声音」：之前 App 也走了命令行的缺省，从来不出声）。
//       声卡打不开（没有输出设备等）不再退出：记红，这一路改由静音接收端按实时消耗，游戏照常跑。
// AudioOut / AudioOutBuffer / AudioOutParameter 的内容只经下列接口读写，宿主自定内部布局，只写结构体前部。
// nn::audio AudioOut: the game (FMOD's nx output layer) appends PCM buffers in blocks; once played the system puts them back on the "released" queue and signals an event.
// Host: real sound = CoreAudio AudioUnit (Mac DefaultOutput / iOS RemoteIO), Android AAudio; silent sink = buffers consumed in real time (no sound, same pacing as the device).
// iOS plays real sound by default (the product must have sound), tests set DM_AUDIO=0 explicitly for silence; the Mac command-line host defaults to the silent sink (replays / gates are silent), DM_AUDIO=1 for real sound;
// the Mac App (app_mac.m) is the product and sets DM_AUDIO=1 at launch ("no sound": the App used to take the command-line default and never played sound).
// If the sound card cannot be opened (no output device etc.) it no longer exits: logs red, and this channel is consumed in real time by the silent sink while the game runs on.
// The contents of AudioOut / AudioOutBuffer / AudioOutParameter are read and written only through the interfaces below; the host defines its own internal layout and writes only the front part of each struct.
#include "hle.h"
#include <pthread/qos.h>
#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#include <TargetConditionals.h>
#include <dispatch/dispatch.h>
typedef AudioUnit dm_audev;            // 声卡（出声端）句柄 | Sound card (output side) handle
typedef dispatch_semaphore_t dm_sem;
static dm_sem sem_new(void) { return dispatch_semaphore_create(0); }
static void sem_up(dm_sem s) { dispatch_semaphore_signal(s); }
static void sem_down(dm_sem s) { dispatch_semaphore_wait(s, DISPATCH_TIME_FOREVER); }
static void sem_free(dm_sem s) { dispatch_release(s); }
#elif defined(__OHOS__)
#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <semaphore.h>
typedef OH_AudioRenderer *dm_audev;
typedef sem_t *dm_sem;
static dm_sem sem_new(void) { dm_sem s = malloc(sizeof *s); if (!s || sem_init(s, 0, 0)) die("音频信号量"); return s; }
static void sem_up(dm_sem s) { sem_post(s); }
static void sem_down(dm_sem s) { while (sem_wait(s)) {} }
static void sem_free(dm_sem s) { sem_destroy(s); free(s); }
#else
#include <aaudio/AAudio.h>
#include <semaphore.h>
typedef AAudioStream *dm_audev;
typedef sem_t *dm_sem;
static dm_sem sem_new(void) { dm_sem s = malloc(sizeof *s); if (!s || sem_init(s, 0, 0)) die("音频信号量"); return s; }
static void sem_up(dm_sem s) { sem_post(s); }
static void sem_down(dm_sem s) { while (sem_wait(s)) {} }
static void sem_free(dm_sem s) { sem_destroy(s); free(s); }
#endif
#include <stdatomic.h>
#include <errno.h>
#include <sched.h>
#include <unistd.h>
#include <time.h>
// Timed wait on the release semaphore (dm_pcmout_wait); a timeout or a spurious return is fine, the caller checks again
static void sem_down_ms(dm_sem s, int ms) {
#ifdef __APPLE__
    dispatch_semaphore_wait(s, dispatch_time(DISPATCH_TIME_NOW, (int64_t)ms * 1000000));
#else
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_nsec += (long)ms * 1000000L; dl.tv_sec += dl.tv_nsec / 1000000000L; dl.tv_nsec %= 1000000000L;
    while (sem_timedwait(s, &dl) && errno == EINTR) {}
#endif
}

enum { FMT_PCM16 = 2, STATE_STARTED = 0, STATE_STOPPED = 1, RATE = 48000 };

typedef struct { void *ptr; uint64_t cap, size; } gbuf;     // 写进客体 AudioOutBuffer 的前 24 字节 | The first 24 bytes written into the guest AudioOutBuffer
#define QMAX 64
#define RELMAX QMAX                    // 已释放最多 = 在途缓冲数（游戏收回缓冲才能再追加），与待播同上限 | Released max = number of in-flight buffers (the game must take a buffer back before it can append again), same limit as pending
typedef struct {
    pthread_mutex_t m;
    void *event;                       // 客体 SystemEvent：有缓冲被释放就触发 | Guest SystemEvent: signaled whenever a buffer is released
    int ch;
    _Atomic int state;
    gbuf *q[QMAX]; _Atomic uint32_t q_head, q_tail;       // 待播：游戏侧写，出声端读 | Pending: written by the game side, read by the output side
    gbuf *rel[RELMAX]; _Atomic uint32_t rel_head, rel_tail; // 已释放：出声端写，游戏侧读 | Released: written by the output side, read by the game side
    uint64_t pos;                      // 当前块已播字节 | Bytes already played of the current block
    dm_audev au;                       // 声卡；NULL = 没开成（走静音接收端） | Sound card; NULL = not opened (the silent sink is used)
    int mix;                           // 1 = 游戏给 5.1（6 声道），交给 CoreAudio 前我们自己下混成双声道（au_render） | 1 = the game gives 5.1 (6 channels), downmixed to stereo by us before handing to CoreAudio (au_render)
    int16_t *mixbuf;                   // 下混用的 6 声道暂存（MIXMAX 帧） | 6-channel staging for the downmix (MIXMAX frames)
    pthread_t null_th; _Atomic int null_run;
    dm_sem notify_sem;
    pthread_t notify_th; _Atomic int notify_run, notify_pending, notify_armed;
    _Atomic uint64_t notify_ns;        // 最近一次「有缓冲释放、要通知」的时刻（量通知线程被叫醒的延迟） | Time of the most recent "buffer released, needs notifying" event (to measure the notification thread's wake-up latency)
    int dry;                           // 这次声卡回调里待播队列空了（在播放态）= 一次欠载（断音） | The pending playback queue was empty in this audio callback (while playing) = one underrun (audio dropout)
    dm_audio_fill_fn src; void *src_ctx;
    dm_sem rel_sem;                    // host PCM outputs only (dm_pcmout_open): posted for each released block, so a producer blocks instead of polling   // 宿主音源（DOOM AudioRenderer 混音器）：非空时样本由它现算，不走客体缓冲队列 | Host source (DOOM AudioRenderer mixer): when set, samples come from it instead of the guest buffer queue
    // [5.5f.4 / review 05, 19, 20] one consumer of the queue at a time. The sound card callback consumes only while cb_own is set; a switch to the silent
    // sink (backgrounding, a device that will not start) first clears cb_own and waits until no callback is inside render (cb_in), then starts the sink -
    // AAudioStream_requestStop is asynchronous, and a callback still running after it used to pull from the same queue as the silent sink (a->pos, the
    // released ring: one block released twice). The callback never waits: it only reads the flag. dev_on / null_on / au change only under g_aos_lock.
    _Atomic int cb_own, cb_in;
    int dev_on, null_on;               // the started sound card owns the queue / the silent sink thread runs
    int want_au;                       // real sound asked for (DM_AUDIO): a resume may open a sound card that could not be opened before
    uint64_t id;                       // registry id: a device-recovery job finds its output by it under g_aos_lock, never by a pointer it kept (review 05)
    // [6.6 / HLE-17] The AAudio keeper (Android; D16 port-common/audioout-keeper on top of the 5.5f.4 consumer model). On the Switch audout hands
    // the buffers back at 48 kHz whatever happens downstream; here a stream that reports an error or stops calling back hands the queue to the
    // silent sink at once (the wall-clock bridge), a recovery job closes / reopens it outside g_aos_lock, and the queue goes back to the sound card
    // at the new stream's first callback (hand). Everything but the atomics under g_aos_lock.
    char name[16];
    _Atomic uint64_t renders, last_render_ns, rel_n, drys;   // callbacks of this output's streams (owning or not), time of the latest, blocks released, callbacks that found the queue empty while playing
    _Atomic uint64_t dev_start_ns;     // the last start of the stream (the keeper; DM_AUDIO_FAKE_SLOW_START reads it in the callback)
    _Atomic uint64_t fake_t0; _Atomic int fake_logged;   // DM_AUDIO_FAKE_STALL: the current stream's first callback
    int ll;                            // the current stream got low latency (performance mode 12)
    int hand;                          // 0; 1 = a reopened stream started under the bridge; 2 = a started stream whose first callback is late (D16 #32): the queue goes back at its first callback
    uint64_t hand_renders, bridge_ns, bridge_rel0;
    int fails, incidents;              // reopens in a row that never got the queue back / incidents of this output (log rate limit; 50 = no more reopens)
    int recovering;                    // a recovery job owns the reopen: the keeper and a resume leave the output to it
    int busy;                          // a recovery job works on this output outside g_aos_lock (closing the old stream, opening a new one): Close waits for 0
    uintptr_t kicked_st;               // the stream the keeper already sent a recovery job for
    uint64_t dg_t0, dg_r0, dg_d0, dg_x; uintptr_t dg_st; int32_t dg_xlast; int dg_quiet;   // the 10 s line (D16 #32)
} aout;

// 打开中的输出登记表：前端生命周期（切后台）一次性暂停 / 恢复
// Registry of open outputs: suspended / resumed all at once by the front-end lifecycle (going to background)
#define AOMAX 8
static aout *g_aos[AOMAX];
static pthread_mutex_t g_aos_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_suspended;
static uint64_t g_ao_ids;              // under g_aos_lock
static pthread_cond_t g_aos_cv = PTHREAD_COND_INITIALIZER;   // [6.6] a->busy dropped (with g_aos_lock): Close waits for the recovery job's work outside the lock
// [6.6 / D16 HLE-17] Horizon's OpenAudioOut answer when all sessions are in use: audio module 153, description 5 = 0xa99 (what the SDK's
// AddDeviceSink returns without a free slot; audout's "out of sessions" is audio 5 too per yuzu / Ryujinx). This used to die
#define RES_AUDOUT_OUT_OF_SESSIONS 0xa99u
static aout *ao(const void *g) { aout *a = objmap_get(g); if (!a) die("AudioOut %p 不是宿主建的", g); return a; }
static aout *ao_by_id(uint64_t id) { for (int i = 0; i < AOMAX; i++) if (g_aos[i] && g_aos[i]->id == id) return g_aos[i]; return NULL; }   // under g_aos_lock

// 通知线程 QoS 对照（公开 iPhone 15 Pro Max 移动时断音，提议把这条线程提到交互级、与混音线程一致）。
// 缺省交互级（真机 iPhone18,2 野外移动 240 秒同进程交替：叫醒延迟平均约减半、超过 2 ms 的 16 → 0，7 段配对 7/7；欠载两相都是 0，没有可测的退步）。
// DM_AUDIO_NQOS：不设 / 1 = 交互级；0 = 旧行为（继承建线程者的 QoS）；alt:<秒> = 同一进程里每 <秒> 交替一次，每段结束记一行这段的欠载次数与通知延迟——
// 真机移动时同进程交替比，不用两次启动（热态、场景都不同）对比
// Notification thread QoS comparison (public report of audio dropouts while moving on iPhone 15 Pro Max; proposal: raise this thread to interactive level, same as the mixer thread).
// Default is interactive (device iPhone18,2, 240 s of wilderness movement with in-process alternation: wake-up latency roughly halved on average, cases over 2 ms 16 → 0, 7/7 paired segments; underruns 0 in both phases, no measurable regression).
// DM_AUDIO_NQOS: unset / 1 = interactive; 0 = old behavior (inherits the QoS of the thread's creator); alt:<seconds> = alternate every <seconds> within the same process, logging at the end of each segment its underrun count and notification latency;
// compare by in-process alternation while moving on the device, not across two launches (thermal state and scene both differ)
static _Atomic int g_nq_mode = -1, g_nq_alt; static qos_class_t g_nq_base = QOS_CLASS_UNSPECIFIED;   // [5.5f.4] atomic: the callback and the notification thread both read the lazy setting (TSan)
static _Atomic uint64_t g_nq_dry[2], g_nq_calls[2], g_nq_wake[2], g_nq_lat_sum[2], g_nq_lat_max[2], g_nq_lat_2ms[2];
static int nq_phase(void) { int m = atomic_load_explicit(&g_nq_mode, memory_order_acquire);
    if (m < 0) { const char *e = getenv("DM_AUDIO_NQOS"); m = e && !strcmp(e, "0") ? 0 : e && !strncmp(e, "alt:", 4) ? 2 : 1;
        if (m == 2) { int alt = atoi(e + 4); atomic_store_explicit(&g_nq_alt, alt < 1 ? 30 : alt, memory_order_relaxed); }   // the period before the mode: a reader of mode 2 sees it
        atomic_store_explicit(&g_nq_mode, m, memory_order_release); }
    return m < 2 ? m : (int)((now_ns() / 1000000000ull / (uint64_t)atomic_load_explicit(&g_nq_alt, memory_order_relaxed)) & 1); }
static void nq_report(int ph) {
    uint64_t c = atomic_exchange(&g_nq_calls[ph], 0), d = atomic_exchange(&g_nq_dry[ph], 0), w = atomic_exchange(&g_nq_wake[ph], 0), ls = atomic_exchange(&g_nq_lat_sum[ph], 0), lm = atomic_exchange(&g_nq_lat_max[ph], 0), l2 = atomic_exchange(&g_nq_lat_2ms[ph], 0);
    if (!c) return;
    if (ph) LOG("音频通知线程 QoS 对照：相 交互级：声卡回调 %llu 次、欠载（断音）%llu 次；通知 %llu 次，叫醒延迟 平均 %.3f ms、最大 %.3f ms、超过 2 ms %llu 次", (unsigned long long)c, (unsigned long long)d, (unsigned long long)w, w ? ls / 1e6 / (double)w : 0.0, lm / 1e6, (unsigned long long)l2);
    else LOG("音频通知线程 QoS 对照：相 现状：声卡回调 %llu 次、欠载（断音）%llu 次；通知 %llu 次，叫醒延迟 平均 %.3f ms、最大 %.3f ms、超过 2 ms %llu 次", (unsigned long long)c, (unsigned long long)d, (unsigned long long)w, w ? ls / 1e6 / (double)w : 0.0, lm / 1e6, (unsigned long long)l2);
}
static void notify_release(aout *a) {
    atomic_store_explicit(&a->notify_ns, now_ns(), memory_order_relaxed);
    atomic_store_explicit(&a->notify_pending, 1, memory_order_release);
    if (atomic_exchange_explicit(&a->notify_armed, 1, memory_order_acq_rel) == 0)
        sem_up(a->notify_sem);
}

static pthread_once_t g_nq_base_once = PTHREAD_ONCE_INIT;
static void nq_base_init(void) { g_nq_base = qos_class_self(); }
static void *event_notify(void *p) {
    aout *a = p; int applied = -1;
    pthread_once(&g_nq_base_once, nq_base_init);   // [6.6] once: several outputs open at a time raced on it (TSan)
#ifdef __OHOS__
    { void front_gtx_register(int); front_gtx_register(2); }   // OpenGTX 关键线程 | OpenGTX key thread
#endif
    for (;;) {
        int ph = nq_phase();
        if (ph != applied) {   // 换相：先报上一相这段的读数，再改本线程 QoS | Phase switch: first report the readings of the previous phase's segment, then change this thread's QoS
            if (applied >= 0) nq_report(applied);
            int e = pthread_set_qos_class_self_np(ph ? QOS_CLASS_USER_INTERACTIVE : (g_nq_base == QOS_CLASS_UNSPECIFIED ? QOS_CLASS_DEFAULT : g_nq_base), 0);
            if (e) LOG("【红】音频通知线程：设 QoS 失败（%d）", e);
            else if (g_nq_mode && ph) LOG("音频通知线程：QoS → 交互级"); else if (g_nq_mode) LOG("音频通知线程：QoS → 现状");
            applied = ph; }
        sem_down(a->notify_sem);
        { uint64_t t0 = atomic_load_explicit(&a->notify_ns, memory_order_relaxed), dt = t0 ? now_ns() - t0 : 0; int q = applied < 0 ? 0 : applied;
          atomic_fetch_add(&g_nq_wake[q], 1); atomic_fetch_add(&g_nq_lat_sum[q], dt); if (dt > 2000000) atomic_fetch_add(&g_nq_lat_2ms[q], 1);
          uint64_t mx = atomic_load(&g_nq_lat_max[q]); while (dt > mx && !atomic_compare_exchange_weak(&g_nq_lat_max[q], &mx, dt)) {} }
        if (atomic_exchange_explicit(&a->notify_pending, 0, memory_order_acq_rel) && a->event)
            hle_signal_system_event(a->event);
        atomic_store_explicit(&a->notify_armed, 0, memory_order_release);
        if (!atomic_load_explicit(&a->notify_run, memory_order_acquire)) break;
        if (atomic_load_explicit(&a->notify_pending, memory_order_acquire) &&
            atomic_exchange_explicit(&a->notify_armed, 1, memory_order_acq_rel) == 0)
            sem_up(a->notify_sem);
    }
    return NULL;
}

// 从待播队列取 n 字节交给出声端；整块播完就挪到已释放并通知普通线程。
// Take n bytes from the pending queue and hand them to the output side; once a whole block has played, move it to released and notify the ordinary thread.
static void pull(aout *a, uint8_t *dst, uint64_t n) {
    if (a->src) {   // 宿主音源：播放态现算，其余静音 | Host source: rendered on demand while started, silence otherwise
        if (atomic_load_explicit(&a->state, memory_order_acquire) == STATE_STARTED) a->src(a->src_ctx, (int16_t *)dst, (unsigned)(n / (2u * (unsigned)a->ch)));
        else memset(dst, 0, n);
        return;
    }
    int released = 0;
    uint32_t qh = atomic_load_explicit(&a->q_head, memory_order_relaxed);
    while (n) {
        uint32_t qt = atomic_load_explicit(&a->q_tail, memory_order_acquire);
        if (qh == qt || atomic_load_explicit(&a->state, memory_order_acquire) != STATE_STARTED) { if (qh == qt && atomic_load_explicit(&a->state, memory_order_acquire) == STATE_STARTED) a->dry = 1; memset(dst, 0, n); break; }
        gbuf *b = a->q[qh & (QMAX - 1)];
        uint64_t k = b->size - a->pos; if (k > n) k = n;
        memcpy(dst, (uint8_t *)b->ptr + a->pos, k);
        dst += k; n -= k; a->pos += k;
        if (a->pos >= b->size) {
            uint32_t rw = atomic_load_explicit(&a->rel_tail, memory_order_relaxed);
            uint32_t rr = atomic_load_explicit(&a->rel_head, memory_order_acquire);
            if (rw - rr == RELMAX) die("AudioOut 已释放队列溢出");
            a->rel[rw & (RELMAX - 1)] = b;
            atomic_store_explicit(&a->rel_tail, rw + 1, memory_order_release);
            qh++;
            atomic_store_explicit(&a->q_head, qh, memory_order_release);
            a->pos = 0; released++;
        }
    }
    if (released) { atomic_fetch_add_explicit(&a->rel_n, (uint64_t)released, memory_order_relaxed); notify_release(a); if (a->rel_sem) sem_up(a->rel_sem); }
}

static _Atomic uint64_t g_render_calls;   // 声卡回调累计（生命周期验证：恢复后须继续增长） | Cumulative sound card callbacks (lifecycle verification: must keep growing after resume)
uint64_t dm_audio_render_calls(void) { return atomic_load_explicit(&g_render_calls, memory_order_relaxed); }
// 5.1 → 双声道（公开 的：原先把游戏的 6 声道原样交给 AudioUnit、不设声道布局，系统隐式转换只取前两路，中置——NPC 对白——整路丢掉）。
// 游戏的声道顺序（Mac App 走到阿卡拉跟前、对白开口那半秒按声道量能量实测：只有第 3 路跳起来）：左前、右前、中置、低音、左后、右后。
// 系数照 ITU-R BS.775 的 Lo/Ro：L = 左前 + 0.707·中置 + 0.707·左后，R 对称；低音不并入（标准下混不含 LFE，并进去会让低频发闷）；
// 整体再乘 0.707 留 3 dB 余量，仍超出 16 位的饱和截断。Q15 定点：0.707 = 23170，0.707 × 0.707 = 16384
// 5.1 -> stereo (previously: the game's 6 channels were handed to the AudioUnit as is without a channel layout; the system's implicit conversion took only the first two, and the centre - NPC dialogue - was dropped entirely).
// The game's channel order (measured in the Mac App by per-channel energy during the half second Akara starts speaking: only channel 3 jumps): front left, front right, centre, LFE, rear left, rear right.
// Coefficients from the ITU-R BS.775 Lo/Ro downmix: L = front left + 0.707*centre + 0.707*rear left, R symmetric; LFE is not mixed in (the standard downmix excludes LFE, and mixing it in muddies the low end);
// the whole is multiplied by 0.707 again for 3 dB of headroom, and anything still beyond 16 bits is saturated. Q15 fixed point: 0.707 = 23170, 0.707 x 0.707 = 16384
#define MIXMAX 4096
static void downmix51(const int16_t *in, int16_t *out, unsigned frames) {
    for (unsigned i = 0; i < frames; i++, in += 6, out += 2) {
        int32_t l = (23170 * in[0] + 16384 * in[2] + 16384 * in[4]) >> 15, r = (23170 * in[1] + 16384 * in[2] + 16384 * in[5]) >> 15;
        out[0] = (int16_t)(l > 32767 ? 32767 : l < -32768 ? -32768 : l); out[1] = (int16_t)(r > 32767 ? 32767 : r < -32768 ? -32768 : r); }
}
// 声卡回调的公共部分（两个平台同一份）：填满 bytes 字节的输出缓冲
// Common part of the sound card callback (one copy for both platforms): fill an output buffer of bytes bytes
static void render(aout *a, void *data, uint32_t bytes) {
    atomic_fetch_add_explicit(&g_render_calls, 1, memory_order_relaxed);
    a->dry = 0;
    if (!a->mix) pull(a, data, bytes);
    else { int16_t *o = data; unsigned left = bytes / 4;   // 双声道 16 位：每帧 4 字节 | stereo 16-bit: 4 bytes per frame
        while (left) { unsigned k = left < MIXMAX ? left : MIXMAX; pull(a, (uint8_t *)a->mixbuf, (uint64_t)k * 12); downmix51(a->mixbuf, o, k); o += 2 * k; left -= k; } }
    // 诊断开关 DM_AUDIO_OUT_DUMP=<文件>：交给 CoreAudio 的那份数据原样续写（下混后是双声道）。本机没有回环设备录不到系统输出，判「对白有没有交出去」看这份
    // Diagnostic switch DM_AUDIO_OUT_DUMP=<file>: append the data handed to CoreAudio as is (stereo after the downmix). This machine has no loopback device and cannot record the system output; to tell whether the dialogue was handed over, look at this file
    { static FILE *df; static int on = -1; if (on < 0) { const char *e = getenv("DM_AUDIO_OUT_DUMP"); on = e != NULL; if (on && !(df = fopen(e, "wb"))) LOG("【红】DM_AUDIO_OUT_DUMP 打不开 %s", e); }
      if (df) fwrite(data, 1, bytes, df); }
    { int q = nq_phase(); atomic_fetch_add_explicit(&g_nq_calls[q], 1, memory_order_relaxed); if (a->dry) atomic_fetch_add_explicit(&g_nq_dry[q], 1, memory_order_relaxed); }   // 通知线程 QoS 对照：按当前相记 | Notification thread QoS comparison: recorded per current phase
    if (a->dry) atomic_fetch_add_explicit(&a->drys, 1, memory_order_relaxed);   // [6.6] per output, for the keeper's 10 s line
}
// [5.5f.4] The sound card callback of every platform: consumes the queue only while it owns it (cb_own), else silence. cb_in and cb_own are sequentially
// consistent (a Dekker pair with cb_release): either the switch sees this callback inside, or the callback sees cb_own already cleared
static void render_gated(aout *a, void *data, uint32_t bytes) {
    atomic_fetch_add_explicit(&a->renders, 1, memory_order_relaxed); atomic_store_explicit(&a->last_render_ns, now_ns(), memory_order_relaxed);   // [6.6] the keeper's progress reading: every callback, owning or not
    atomic_fetch_add(&a->cb_in, 1);
    if (atomic_load(&a->cb_own)) render(a, data, bytes);
    else memset(data, 0, bytes);
    atomic_fetch_sub(&a->cb_in, 1);
}
static void cb_release(aout *a) {   // take the queue away from the callback: returns when no callback is still inside render (one callback, a few ms at most)
    atomic_store(&a->cb_own, 0);
    uint64_t t0 = 0; int said = 0;
    for (int i = 0; atomic_load(&a->cb_in); i++) {
        if (i < 64) { sched_yield(); continue; }
        if (!t0) t0 = now_ns();
        if (!said && now_ns() - t0 > 200000000ull) { said = 1; LOG("【红】audio: the sound card callback is still inside render 200 ms after the queue was taken from it; waiting"); }
        usleep(200);
    }
}
#ifndef __APPLE__
static int recov_spawn(uint64_t id, dm_audev st, int err, uint64_t quiet);   // [5.5f.4] device recovery on an ordinary thread (Android / HarmonyOS error callbacks; [6.6] Android: also stalls and failed starts)
#endif
#ifdef __APPLE__
static OSStatus au_render(void *ctx, AudioUnitRenderActionFlags *f, const AudioTimeStamp *ts, UInt32 bus, UInt32 frames, AudioBufferList *bl) {
    (void)f; (void)ts; (void)bus; (void)frames;
    render_gated(ctx, bl->mBuffers[0].mData, bl->mBuffers[0].mDataByteSize);
    return noErr;
}
#if !TARGET_OS_IPHONE
static void dev_name(AudioObjectID id, char *o, size_t n) {   // 输出设备名（日志用） | output device name (for the log)
    CFStringRef nm = NULL; UInt32 sz = sizeof nm; AudioObjectPropertyAddress pa = { kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
    o[0] = 0; if (!AudioObjectGetPropertyData(id, &pa, 0, NULL, &sz, &nm) && nm) { CFStringGetCString(nm, o, (CFIndex)n, kCFStringEncodingUTF8); CFRelease(nm); } }
#endif
static int au_open(aout *a) {   // 0 = 声卡开好了；-1 = 开不了（a->au 置空，调用方走静音接收端） | 0 = the sound card is open; -1 = it cannot be opened (a->au set to null, the caller uses the silent sink)
    AudioComponentDescription d = {.componentType = kAudioUnitType_Output,
#if TARGET_OS_IPHONE
                                   .componentSubType = kAudioUnitSubType_RemoteIO,
#else
                                   .componentSubType = kAudioUnitSubType_DefaultOutput,
#endif
                                   .componentManufacturer = kAudioUnitManufacturer_Apple};
    AudioComponent c = AudioComponentFindNext(NULL, &d);
    if (!c || AudioComponentInstanceNew(c, &a->au)) { a->au = NULL; LOG("【红】AudioUnit 建不出来：这一路改用静音接收端（不出声）"); return -1; }
    a->mix = a->ch == 6; if (a->mix && !a->mixbuf) a->mixbuf = malloc(MIXMAX * 12);   // 5.1：我们自己下混，AudioUnit 只收双声道（单 / 双声道照旧原样交） | 5.1: we downmix ourselves and the AudioUnit only takes stereo (mono / stereo are passed through as before)
    if (a->mix && !a->mixbuf) { AudioComponentInstanceDispose(a->au); a->au = NULL; LOG("【红】下混暂存申请不到：这一路改用静音接收端（不出声）"); return -1; }
    int och = a->mix ? 2 : a->ch;
    AudioStreamBasicDescription f = {.mSampleRate = RATE, .mFormatID = kAudioFormatLinearPCM,
                                     .mFormatFlags = kLinearPCMFormatFlagIsSignedInteger | kLinearPCMFormatFlagIsPacked,
                                     .mBytesPerPacket = 2u * och, .mFramesPerPacket = 1, .mBytesPerFrame = 2u * och,
                                     .mChannelsPerFrame = (UInt32)och, .mBitsPerChannel = 16};
    if (a->mix) LOG("audio：游戏给 6 声道（5.1）→ 交给声卡前自己下混成双声道（中置 / 后环绕 ×0.707 并入左右，低音不并入，整体 −3 dB、饱和截断）");
    AURenderCallbackStruct cb = {au_render, a};
    if (AudioUnitSetProperty(a->au, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, sizeof f) ||
        AudioUnitSetProperty(a->au, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0, &cb, sizeof cb) ||
        AudioUnitInitialize(a->au)) { AudioComponentInstanceDispose(a->au); a->au = NULL; LOG("【红】AudioUnit 设置失败（没有输出设备？）：这一路改用静音接收端（不出声）"); return -1; }
#if !TARGET_OS_IPHONE
    {   // 缺省输出单元跟随系统缺省输出设备：两个都记下来，核「声音从系统选的那个设备出」 | the default output unit follows the system default output device: record both, to check that "the sound comes out of the device the system chose"
        AudioObjectID cur = 0, def = 0; UInt32 sz = sizeof cur; char cn[128], dn[128];
        AudioUnitGetProperty(a->au, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0, &cur, &sz);
        AudioObjectPropertyAddress pa = { kAudioHardwarePropertyDefaultOutputDevice, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain }; sz = sizeof def;
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &pa, 0, NULL, &sz, &def); dev_name(cur, cn, sizeof cn); dev_name(def, dn, sizeof dn);
        LOG("audio：输出设备「%s」（%u），系统缺省输出「%s」（%u）%s", cn, (unsigned)cur, dn, (unsigned)def, cur == def ? "，一致" : "【红】不一致"); }
#endif
    return 0;
}
static int dev_start(aout *a) { return AudioOutputUnitStart(a->au) ? -1 : 0; }
static void dev_stop(aout *a) { AudioOutputUnitStop(a->au); }
static void dev_close(aout *a) { AudioUnitUninitialize(a->au); AudioComponentInstanceDispose(a->au); a->au = NULL; }
#elif defined(__OHOS__)
// 鸿蒙：OHAudio 低时延渲染流（16 位、48 kHz、游戏用途），写数据回调直接调 render。
// 系统报错（音频服务重启等）时与安卓一样交给普通线程关掉重开，原来在播就接着播；路由切换（耳机、蓝牙）由 OHAudio 自行跟随。
// HarmonyOS: OHAudio low-latency renderer (16-bit, 48 kHz, game usage); the write-data callback calls render directly.
// On a system error (e.g. the audio service restarting) an ordinary thread closes and reopens it, as on Android, resuming if it
// was playing; route changes (headphones, Bluetooth) are followed by OHAudio itself.
static int32_t oh_write(OH_AudioRenderer *r, void *ctx, void *data, int32_t length) {
    (void)r; render_gated(ctx, data, (uint32_t)length); return 0;
}
static int32_t oh_event(OH_AudioRenderer *r, void *ctx, OH_AudioStream_Event e) { (void)r; (void)ctx; LOG("audio：OHAudio 流事件 %d", (int)e); return 0; }
static int32_t oh_interrupt(OH_AudioRenderer *r, void *ctx, OH_AudioInterrupt_ForceType t, OH_AudioInterrupt_Hint h) {
    (void)r; (void)ctx; LOG("audio：音频焦点中断 type=%d hint=%d", (int)t, (int)h); return 0;
}
static int32_t oh_error(OH_AudioRenderer *r, void *ctx, OH_AudioStream_Result err) {   // [5.5f.4] the shared recovery (recover_main): by id, owns the stream it reopens
    LOG("【红】OHAudio 流错误 %d，交给线程重开", (int)err);
    recov_spawn(((aout *)ctx)->id, r, (int)err, 0);
    return 0;
}
static int au_open(aout *a) {   // 0 = 声卡开好了；-1 = 开不了（a->au 置空，调用方走静音接收端） | 0 = the sound card is open; -1 = it cannot be opened (a->au set to null, the caller uses the silent sink)
    a->mix = a->ch == 6; if (a->mix && !a->mixbuf) a->mixbuf = malloc(MIXMAX * 12);   // 5.1：我们自己下混，声卡只收双声道 | 5.1: we downmix ourselves, the sound card only takes stereo
    if (a->mix && !a->mixbuf) { a->au = NULL; LOG("【红】下混暂存申请不到：这一路改用静音接收端（不出声）"); return -1; }
    int och = a->mix ? 2 : a->ch;
    OH_AudioStreamBuilder *b = NULL;
    if (OH_AudioStreamBuilder_Create(&b, AUDIOSTREAM_TYPE_RENDERER) != AUDIOSTREAM_SUCCESS) { a->au = NULL; LOG("【红】OHAudio 建不出来：这一路改用静音接收端（不出声）"); return -1; }
    OH_AudioStreamBuilder_SetSamplingRate(b, RATE);
    OH_AudioStreamBuilder_SetChannelCount(b, och);
    OH_AudioStreamBuilder_SetSampleFormat(b, AUDIOSTREAM_SAMPLE_S16LE);
    OH_AudioStreamBuilder_SetEncodingType(b, AUDIOSTREAM_ENCODING_TYPE_RAW);
    OH_AudioStreamBuilder_SetRendererInfo(b, AUDIOSTREAM_USAGE_GAME);
    OH_AudioStreamBuilder_SetLatencyMode(b, AUDIOSTREAM_LATENCY_MODE_FAST);
    OH_AudioRenderer_Callbacks cb = {.OH_AudioRenderer_OnWriteData = oh_write, .OH_AudioRenderer_OnStreamEvent = oh_event,
                                     .OH_AudioRenderer_OnInterruptEvent = oh_interrupt, .OH_AudioRenderer_OnError = oh_error};
    OH_AudioStreamBuilder_SetRendererCallback(b, cb, a);
    OH_AudioStream_Result r = OH_AudioStreamBuilder_GenerateRenderer(b, &a->au);
    OH_AudioStreamBuilder_Destroy(b);
    if (r != AUDIOSTREAM_SUCCESS) { a->au = NULL; LOG("【红】OHAudio 打开失败 %d：这一路改用静音接收端（不出声）", (int)r); return -1; }
    if (a->mix) LOG("audio：游戏给 6 声道（5.1）→ 交给声卡前自己下混成双声道（中置 / 后环绕 ×0.707 并入左右，低音不并入，整体 −3 dB、饱和截断）");
    int32_t rate = 0, chn = 0, fpc = 0; OH_AudioRenderer_GetSamplingRate(a->au, &rate); OH_AudioRenderer_GetChannelCount(a->au, &chn); OH_AudioRenderer_GetFrameSizeInCallback(a->au, &fpc);
    LOG("audio：OHAudio 流 %d Hz %d 声道，每次回调 %d 帧", (int)rate, (int)chn, (int)fpc);
    return 0;
}
static int dev_start(aout *a) { return OH_AudioRenderer_Start(a->au) == AUDIOSTREAM_SUCCESS ? 0 : -1; }
static void dev_stop(aout *a) { OH_AudioRenderer_Stop(a->au); }
static void dev_close(aout *a) { OH_AudioRenderer_Release(a->au); a->au = NULL; }
#else
// 安卓：AAudio 输出流（16 位、48 kHz、游戏用途），回调直接调 render。缺省低延迟（性能模式 12）；出过卡死 / 超时 / 启动失败后本进程改用
// 性能模式 NONE（AudioTrack 那条路，不走 MMAP），见 aa_keep_tick / recover_main。
// 流断开（耳机插拔、蓝牙切换、系统音频服务重启）或出错时 AAudio 在错误回调里通知：回调里不能关流，交给一条普通线程关掉重开，原来在播就接着播。
// Android: AAudio output stream (16-bit, 48 kHz, game usage), the callback calls render directly. Low latency by default (performance mode 12); after a
// stall / timeout / start failure this process switches to performance mode NONE (the AudioTrack path, no MMAP), see aa_keep_tick / recover_main.
// When the stream is disconnected (headphones plugged / unplugged, Bluetooth switch, system audio service restart) or fails, AAudio notifies in the error
// callback: the stream must not be closed inside the callback, so an ordinary thread closes and reopens it, and resumes playback if it was playing.
//
// [6.6 / D16 HLE-17, issues #12/#20] Samsung S23+ (Android 17): two MMAP low-latency streams, one requestStart reported "stream was probably stolen",
// then every MMAP stream stalled in processData on its first write, got AAUDIO_ERROR_TIMEOUT after 1 s and its callback thread exited; runs that got
// Legacy (perf = NONE) were all fine. Without a keeper the stream just died: guest buffers were no longer released and the game rebuilt its sink.
// DM_AUDIO_LOWLATENCY: unset / 1 = low latency (automatic fallback after a failure); 0 = NONE from the start
static _Atomic int g_aa_safe = -1;
static int aa_safe(void) {
    int s = atomic_load(&g_aa_safe);
    if (s < 0) { const char *e = getenv("DM_AUDIO_LOWLATENCY"); s = e && !atoi(e);
                 int exp = -1; if (atomic_compare_exchange_strong(&g_aa_safe, &exp, s) && s) LOG("audio: DM_AUDIO_LOWLATENCY=0: AAudio streams use performance mode NONE (no MMAP low latency)"); s = atomic_load(&g_aa_safe); }
    return s;
}
static void aa_go_safe(const char *why) {
    aa_safe();
    if (atomic_exchange(&g_aa_safe, 1) == 0) LOG("【红】audio: a low-latency AAudio stream %s: this process opens its next streams with performance mode NONE (the AudioTrack path, no MMAP; HLE-17)", why);
}
// DM_AUDIO_STALL_MS: a playing stream without a callback for this long counts as stalled (default 250; 0 = only error callbacks)
static _Atomic int g_stall_ms = -1;
static uint64_t aa_stall_ns(void) {
    int s = atomic_load(&g_stall_ms);
    if (s < 0) { const char *e = getenv("DM_AUDIO_STALL_MS"); s = e && *e ? atoi(e) : 250; if (s < 0) s = 0; if (e) LOG("audio: DM_AUDIO_STALL_MS=%d", s); atomic_store(&g_stall_ms, s); }
    return (uint64_t)s * 1000000ull;
}
// [D16 issue #32] (POCO F5 Pro): streams take 250-300 ms to the first callback after a start or a resume, which the stall check read as a stall and
// dropped the process to NONE. DM_AUDIO_START_STALL_MS: how long a started stream may wait for its first callback (default 1000; while it waits the
// silent sink consumes); a stream that really hangs (issues #12/#20) reports a 1 s timeout too
static _Atomic int g_start_ms = -1;
static uint64_t aa_start_stall_ns(void) {
    int s = atomic_load(&g_start_ms);
    if (s < 0) { const char *e = getenv("DM_AUDIO_START_STALL_MS"); s = e && *e ? atoi(e) : 1000; if (s < 0) s = 0; if (e) LOG("audio: DM_AUDIO_START_STALL_MS=%d", s); atomic_store(&g_start_ms, s); }
    return (uint64_t)s * 1000000ull;
}
// [D16 issue #32] a NONE stream came up with 4810-frame callbacks (100 ms) while the producer keeps 40 ms in flight: 2 of 3 callbacks ran the queue dry
// (crackling). DM_AUDIO_SAFE_CB=<frames>: callback size of NONE streams (default 480 = 10 ms; 0 = the system's); capacity asked for 8 of them
static _Atomic int g_safe_cb = -1;
static int aa_safe_cb(void) { int s = atomic_load(&g_safe_cb); if (s < 0) { const char *e = getenv("DM_AUDIO_SAFE_CB"); s = e && *e ? atoi(e) : 480; if (s < 0) s = 0; if (s > 4800) s = 4800; atomic_store(&g_safe_cb, s); } return s; }
// [D16 issue #32] DM_AUDIO_BUFFER_MS=<ms>: floor of every AAudio stream's buffer (default 32; 0 = keep the system's size). The Mi 14 Ultra's low-latency
// streams come up at 1536 / 1536 frames (32 ms: unchanged), the Samsung S23's MMAP streams at 768 / 1536 (16 ms): a smaller buffer is raised to the floor
// (at most the capacity), so a late callback has the same margin everywhere. Latency +16 ms at most, where it was raised
static _Atomic int g_buf_ms = -1;
static int aa_buf_ms(void) { int s = atomic_load(&g_buf_ms); if (s < 0) { const char *e = getenv("DM_AUDIO_BUFFER_MS"); s = e && *e ? atoi(e) : 32; if (s < 0) s = 0; if (s > 200) s = 200; atomic_store(&g_buf_ms, s); } return s; }
// Diagnostic DM_AUDIO_FAKE_STALL=<ms>: every low-latency stream pretends to stall after its callbacks have run this long (the callback returns STOP, the
// stream stops without an error): exercises "stall detection -> wall-clock bridge -> reopen as NONE -> hand back" on any phone; NONE streams are not affected
static _Atomic int g_fake_ms = -1;
static int aa_fake_ms(void) { int s = atomic_load(&g_fake_ms); if (s < 0) { const char *e = getenv("DM_AUDIO_FAKE_STALL"); s = e ? atoi(e) : 0; if (s < 0) s = 0; atomic_store(&g_fake_ms, s); } return s; }
// Diagnostic DM_AUDIO_FAKE_SLOW_START=<ms>: for this long after every start the callbacks output silence and do not count as callbacks (the POCO's
// late first callback): exercises the start bridge on any phone
static _Atomic int g_fake_slow = -1;
static int aa_fake_slow(void) { int s = atomic_load(&g_fake_slow); if (s < 0) { const char *e = getenv("DM_AUDIO_FAKE_SLOW_START"); s = e ? atoi(e) : 0; if (s < 0) s = 0; atomic_store(&g_fake_slow, s); } return s; }
static aaudio_data_callback_result_t aa_render(AAudioStream *st, void *ctx, void *data, int32_t frames) {
    aout *a = ctx; uint32_t bytes = (uint32_t)frames * (uint32_t)AAudioStream_getChannelCount(st) * 2u;
    if (aa_fake_slow() && now_ns() - atomic_load_explicit(&a->dev_start_ns, memory_order_relaxed) < (uint64_t)aa_fake_slow() * 1000000ull) { memset(data, 0, bytes); return AAUDIO_CALLBACK_RESULT_CONTINUE; }
    if (aa_fake_ms() && AAudioStream_getPerformanceMode(st) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY) {
        uint64_t t = now_ns(), t0 = atomic_load_explicit(&a->fake_t0, memory_order_relaxed);
        if (!t0) atomic_store_explicit(&a->fake_t0, t, memory_order_relaxed);
        else if (t - t0 > (uint64_t)aa_fake_ms() * 1000000ull) {
            if (!atomic_exchange(&a->fake_logged, 1)) LOG("【红】audio: DM_AUDIO_FAKE_STALL: a low-latency stream pretends to stall after %d ms of callbacks (the callback returns STOP)", aa_fake_ms());
            return AAUDIO_CALLBACK_RESULT_STOP;
        }
    }
    render_gated(a, data, bytes);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}
// [5.5f.4 / review 05] the error callback's context is the output's registry id, not the aout pointer: the recovery job looks the output up by id under
// g_aos_lock (a closed output is simply not found) and acts only while the stream that reported the error is still the output's stream.
// [6.6 / D16] every error makes the stream unusable (AAudio: disconnect, or e.g. the TIMEOUT of a stuck MMAP stream whose callback thread then exits):
// all of them go to the recovery job, not only DISCONNECTED (before, any other error only logged and the stream stayed dead)
static void aa_error(AAudioStream *st, void *ctx, aaudio_result_t err) {
    if (err != AAUDIO_ERROR_DISCONNECTED) LOG("【红】音频流错误 %d（%s）：交给线程关掉重开", (int)err, AAudio_convertResultToText(err));
    recov_spawn((uint64_t)(uintptr_t)ctx, st, err ? (int)err : AAUDIO_ERROR_DISCONNECTED, 0);
}
// Open one stream into *out (a->au untouched: a recovery job opens new streams outside g_aos_lock; reads only a->ch / a->mix / a->id, set at Open);
// *ll = it got low latency. 0 = opened
static int aa_open(aout *a, dm_audev *out, int *ll) {
    int och = a->mix ? 2 : a->ch, safe = aa_safe();
    AAudioStreamBuilder *b = NULL;
    if (AAudio_createStreamBuilder(&b) != AAUDIO_OK) { *out = NULL; LOG("【红】AAudio 建不出来"); return -1; }
    AAudioStreamBuilder_setDirection(b, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(b, RATE);
    AAudioStreamBuilder_setChannelCount(b, och);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, safe ? AAUDIO_PERFORMANCE_MODE_NONE : AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setSharingMode(b, AAUDIO_SHARING_MODE_SHARED);   // the default anyway; spelled out: never ask for MMAP exclusive
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setContentType(b, AAUDIO_CONTENT_TYPE_SONIFICATION);
    if (safe && aa_safe_cb()) { AAudioStreamBuilder_setFramesPerDataCallback(b, aa_safe_cb()); AAudioStreamBuilder_setBufferCapacityInFrames(b, aa_safe_cb() * 8); }
    AAudioStreamBuilder_setDataCallback(b, aa_render, a);
    AAudioStreamBuilder_setErrorCallback(b, aa_error, (void *)(uintptr_t)a->id);
    aaudio_result_t r = AAudioStreamBuilder_openStream(b, out);
    AAudioStreamBuilder_delete(b);
    if (r != AAUDIO_OK) { *out = NULL; LOG("【红】AAudio 打开失败 %d（%s）", (int)r, AAudio_convertResultToText(r)); return -1; }
    {   // [6.6 / D16 #32] the buffer floor DM_AUDIO_BUFFER_MS
        int ms = aa_buf_ms(); int32_t cur = AAudioStream_getBufferSizeInFrames(*out), cap = AAudioStream_getBufferCapacityInFrames(*out), want = ms * (RATE / 1000);
        if (want > cap) want = cap;
        if (ms > 0 && cur > 0 && cur < want) {
            int32_t got = AAudioStream_setBufferSizeInFrames(*out, want);
            static _Atomic int told; if (atomic_fetch_add(&told, 1) < 4) LOG("audio: AAudio buffer %d -> %d frames (floor %d ms, DM_AUDIO_BUFFER_MS; capacity %d)", (int)cur, (int)(got > 0 ? got : cur), ms, (int)cap);
        }
    }
    *ll = AAudioStream_getPerformanceMode(*out) == AAUDIO_PERFORMANCE_MODE_LOW_LATENCY;
    LOG("audio：AAudio 流 %d Hz %d 声道，性能模式 %d%s，每次回调 %d 帧，缓冲 %d / %d 帧（data callback %d）", AAudioStream_getSampleRate(*out), AAudioStream_getChannelCount(*out),
        (int)AAudioStream_getPerformanceMode(*out), safe ? "（NONE：安全模式）" : "", AAudioStream_getFramesPerBurst(*out), AAudioStream_getBufferSizeInFrames(*out),
        AAudioStream_getBufferCapacityInFrames(*out), (int)AAudioStream_getFramesPerDataCallback(*out));
    return 0;
}
static int au_open(aout *a) {   // 0 = 声卡开好了；-1 = 开不了（a->au 置空，调用方走静音接收端） | 0 = the sound card is open; -1 = it cannot be opened (a->au set to null, the caller uses the silent sink)
    int ll = 0, r = aa_open(a, &a->au, &ll); a->ll = ll; a->kicked_st = 0;
    atomic_store(&a->fake_t0, 0); atomic_store(&a->fake_logged, 0);
    if (r) LOG("【红】这一路改用静音接收端（不出声）");
    return r;
}
static int dev_start(aout *a) { return AAudioStream_requestStart(a->au) == AAUDIO_OK ? 0 : -1; }
static void dev_stop(aout *a) { AAudioStream_requestStop(a->au); }
static void dev_close(aout *a) { AAudioStream_close(a->au); a->au = NULL; }
#endif
// 静音接收端：每 5 ms 按 48 kHz 实时消耗
// Silent sink: consumes in real time at 48 kHz every 5 ms
static void *null_sink(void *p) {
    aout *a = p; uint8_t scratch[RATE / 200 * 2 * 8];
    uint64_t bytes = (uint64_t)RATE / 200 * 2 * a->ch, t = now_ns();
    while (atomic_load_explicit(&a->null_run, memory_order_acquire)) {
        t += 5000000; uint64_t now = now_ns(); if (t > now) usleep((useconds_t)((t - now) / 1000));
        pull(a, scratch, bytes);
    }
    return NULL;
}
// [5.5f.4] Who consumes the queue - all of these under g_aos_lock. At most one consumer: the started sound card (dev_on, its callback owns the queue)
// or the silent sink thread (null_on). A switch takes the queue from the old consumer completely (cb_release / join) before the new one starts.
static void null_on_(aout *a) {
    if (a->null_on) return;
    atomic_store_explicit(&a->null_run, 1, memory_order_release);
    if (pthread_create(&a->null_th, NULL, null_sink, a)) { atomic_store_explicit(&a->null_run, 0, memory_order_release); LOG("【红】audio: no silent sink thread"); return; }
    a->null_on = 1;
}
static void null_off_(aout *a) {
    if (!a->null_on) return;
    atomic_store_explicit(&a->null_run, 0, memory_order_release); pthread_join(a->null_th, NULL); a->null_on = 0;
}
static void dev_off_(aout *a) {   // the callback stops consuming at once (cb_release), then the stream is asked to stop (asynchronous: a late callback outputs silence)
    a->hand = 0;
    if (!a->dev_on) return;
    cb_release(a); dev_stop(a); a->dev_on = 0;
}
static int dev_on_(aout *a) {     // 0 = the started sound card owns the queue; -1 = it did not start (nobody consumes: the caller decides)
    if (!a->au) return -1;
    if (a->dev_on) return 0;
    null_off_(a); a->hand = 0;
    atomic_store(&a->cb_own, 1);
    atomic_store(&a->dev_start_ns, now_ns());   // [6.6] the keeper's stall check counts from here
    if (dev_start(a)) { cb_release(a); return -1; }
    a->dev_on = 1; return 0;
}
#if !defined(__APPLE__) && !defined(__OHOS__)
// [6.6 / D16 HLE-17] The keeper (Android). One thread for all outputs ("dm-audio-keep", every 50 ms, under g_aos_lock). On the Switch audout hands the
// buffers back at 48 kHz whatever happens downstream and the guest never sees "the device stopped"; this does the same:
//  - a playing stream without a callback for DM_AUDIO_STALL_MS (250) is stalled: the queue goes to the silent sink at once (the wall-clock bridge) and a
//    recovery job closes the stream outside the lock, reopens it (trouble on low latency -> this process uses NONE) and starts it under the bridge;
//  - a started stream that has not called back yet (D16 #32: some phones take 250-300 ms after a start or a resume) is bridged as well but kept: the
//    queue goes back at its first callback; no callback within DM_AUDIO_START_STALL_MS (1000) = stalled;
//  - a reopened stream gets the queue at its first callback (hand = 1); none within 2 s = stalled again, counted as a failure: after 3 in a row (or 50
//    incidents of the output) it is not reopened any more (the silent sink keeps the pacing; a resume tries again);
//  - every 10 s while the sound card plays: callbacks, how many found the queue empty (the producer late) and the stream's own underruns (D16 #32).
enum { AA_STALL = 1, AA_START_FAIL = 2, AA_RESUME_FAIL = 3 };   // pseudo errors of a recovery job (AAudio's own errors are negative)
static pthread_t g_keep_th; static int g_keep_live; static _Atomic int g_keep_run;   // g_keep_live under g_aos_lock
static unsigned g_keep_test_ms;                  // tests only: the keeper's period (0 = 50 ms)
static void aa_keep_tick(void);
static void *aa_keeper(void *p) {
    (void)p; pthread_setname_np(pthread_self(), "dm-audio-keep");
    while (atomic_load_explicit(&g_keep_run, memory_order_acquire)) { usleep((g_keep_test_ms ? g_keep_test_ms : 50u) * 1000u); aa_keep_tick(); }
    return NULL;
}
static void keep_start_(void) {   // under g_aos_lock: the first real output starts the keeper
    if (g_keep_live) return;
    atomic_store(&g_keep_run, 1);
    if (pthread_create(&g_keep_th, NULL, aa_keeper, NULL)) { atomic_store(&g_keep_run, 0); LOG("【红】audio: no keeper thread (a stalled stream will not recover by itself)"); return; }
    g_keep_live = 1;
}
// Start a (re)opened stream while the silent sink keeps consuming; the keeper hands the queue back at the stream's first callback (hand = 1)
static int dev_on_bridged_(aout *a) {
    if (!a->au) return -1;
    if (a->dev_on) return 0;
    null_on_(a); atomic_store(&a->cb_own, 0);
    atomic_store(&a->dev_start_ns, now_ns()); a->hand_renders = atomic_load(&a->renders);
    if (dev_start(a)) return -1;
    a->dev_on = 1; a->hand = 1; return 0;
}
static void incident_(aout *a, int why, uint64_t quiet) {   // under g_aos_lock: bridge now, the recovery job closes and reopens the stream
    if (a->dev_on) cb_release(a);
    if (!a->null_on) { a->bridge_ns = now_ns(); a->bridge_rel0 = atomic_load(&a->rel_n); }
    null_on_(a);
    a->kicked_st = (uintptr_t)a->au;
    if (recov_spawn(a->id, a->au, why, quiet)) a->kicked_st = 0;   // no job thread: the next tick tries again (the silent sink consumes meanwhile)
}
static void aa_keep_tick(void) {
    uint64_t stall = aa_stall_ns(), start_stall = aa_start_stall_ns();
    pthread_mutex_lock(&g_aos_lock);
    uint64_t now = now_ns();
    for (int i = 0; i < AOMAX; i++) {
        aout *a = g_aos[i];
        if (!a || !a->au || a->recovering || a->kicked_st == (uintptr_t)a->au) continue;
        if (!a->dev_on || g_suspended || atomic_load_explicit(&a->state, memory_order_acquire) != STATE_STARTED) { a->dg_t0 = 0; continue; }
        uint64_t t0 = atomic_load(&a->dev_start_ns), rn = atomic_load(&a->renders);
        if (a->hand) {
            if (rn != a->hand_renders) {   // the stream's first callback: the queue goes back to the sound card
                null_off_(a); atomic_store(&a->cb_own, 1);
                if (a->hand == 2) { static _Atomic int told; if (atomic_fetch_add(&told, 1) < 8) LOG("audio: %s first callback %.0f ms after the start: the silent sink covered %.0f ms, the stream is kept",
                                    a->name, (double)(now - t0) / 1e6, (double)(now - a->bridge_ns) / 1e6); }
                else { a->fails = 0;
                       if (a->incidents <= 10 || a->incidents % 100 == 0) LOG("audio：音频流已重开并接上：墙钟桥接 %.0f ms，期间按实时释放客体缓冲 %llu 块", (double)(now - a->bridge_ns) / 1e6,
                                                                               (unsigned long long)(atomic_load(&a->rel_n) - a->bridge_rel0)); }
                a->hand = 0;
            } else if (now > t0 && now - t0 > (a->hand == 2 ? start_stall : 2000000000ull)) incident_(a, AA_STALL, now - t0);
            continue;
        }
        if (stall) {
            uint64_t last = atomic_load(&a->last_render_ns); int first = last < t0;
            if (first) last = t0;
            if (now > last && now - last > stall) {
                if (first && start_stall > stall) {   // no callback since the start yet: bridge, keep the stream (D16 #32)
                    cb_release(a); null_on_(a); a->hand = 2; a->hand_renders = rn; a->bridge_ns = now; a->bridge_rel0 = atomic_load(&a->rel_n);
                } else incident_(a, AA_STALL, now - last);
                continue;
            }
        }
        {   // the 10 s line: logged when some callbacks found the queue empty while others had data, or the device had underruns; else once a minute
            uint64_t dn = atomic_load(&a->drys); int32_t xr = AAudioStream_getXRunCount(a->au);
            if ((uintptr_t)a->au != a->dg_st) { a->dg_st = (uintptr_t)a->au; a->dg_xlast = xr > 0 ? xr : 0; }
            else if (xr > a->dg_xlast) { a->dg_x += (uint64_t)(xr - a->dg_xlast); a->dg_xlast = xr; }
            if (!a->dg_t0) { a->dg_t0 = now; a->dg_r0 = rn; a->dg_d0 = dn; a->dg_x = 0; }
            else if (now - a->dg_t0 >= 10000000000ull) {
                uint64_t d = dn - a->dg_d0, calls = rn - a->dg_r0; int idle = d && d == calls;   // every callback empty = an idle output (opened, nothing written), not a gap
                if ((d && !idle) || a->dg_x || ++a->dg_quiet >= 6) {
                    LOG("%saudio: %s %dch last %.1f s: %llu callbacks, %llu found the queue empty (%s), %llu device underruns (callback late); buffer %d / %d frames, burst %d, perf %d",
                        (d && !idle) || a->dg_x ? "【红】" : "", a->name, a->ch, (double)(now - a->dg_t0) / 1e9, (unsigned long long)calls, (unsigned long long)d,
                        idle ? "idle: nothing written" : "producer late", (unsigned long long)a->dg_x, (int)AAudioStream_getBufferSizeInFrames(a->au),
                        (int)AAudioStream_getBufferCapacityInFrames(a->au), (int)AAudioStream_getFramesPerBurst(a->au), (int)AAudioStream_getPerformanceMode(a->au));
                    a->dg_quiet = 0;
                }
                a->dg_t0 = now; a->dg_r0 = rn; a->dg_d0 = dn; a->dg_x = 0;
            }
        }
    }
    pthread_mutex_unlock(&g_aos_lock);
}
#endif
#ifndef __APPLE__
// [5.5f.4 / review 05, 19] Device recovery after a stream error (Android: disconnected - headphones, Bluetooth, audio server restart; HarmonyOS: a stream
// error). The error callback must not close the stream, so a detached job does it. The job holds only the output's id and the stream that reported the
// error: under g_aos_lock it finds the output by id (closed = gone: the job ends without touching it) and acts only while that stream is still the
// output's (another job already reopened it = not ours). A stream that reopens but will not start, or will not reopen at all, hands the queue to the
// silent sink (before, a failed start only logged: the four output blocks were never released again and the FMOD output thread waited forever) and
// the job tries again a few times (0.5 s .. 4 s apart); the next error, start or resume tries again as well.
enum { RECOV_TRIES = 8 };
static void (*g_recov_test_hook)(uint64_t id);   // tests only: holds a job before it looks for its output (t_aaudio.c)
static unsigned g_recov_test_us;                 // tests only: the pause between tries (0 = 0.5 s .. 4 s)
typedef struct { uint64_t id; dm_audev st; int err; uint64_t quiet; } recov_job;
#ifdef __OHOS__
static void *recover_main(void *p) {
    recov_job j = *(recov_job *)p; free(p);
    if (g_recov_test_hook) g_recov_test_hook(j.id);
    for (int tries = 0;; tries++) {
        pthread_mutex_lock(&g_aos_lock);
        aout *a = ao_by_id(j.id);
        if (!a || a->au != j.st) { pthread_mutex_unlock(&g_aos_lock); break; }   // closed, or already reopened by another job
        int playing = atomic_load_explicit(&a->state, memory_order_acquire) == STATE_STARTED;
        dev_off_(a);
        if (a->au) dev_close(a);
        int opened = !au_open(a), live = playing && !g_suspended;
        if (live && opened && !dev_on_(a)) LOG("audio：音频流断开（输出设备变化），已重开");
        else if (playing) { null_on_(a);   // nobody else consumes now: the silent sink keeps the blocks coming back (suspended: it already runs)
            if (live) LOG("【红】音频流断开后%s：这一路暂由静音接收端消耗（不出声），第 %d 次", opened ? "重开了但启动失败" : "重开失败", tries + 1);
            else LOG("audio：音频流断开，%s（在后台：静音接收端照常消耗，回前台时启动）", opened ? "已重开" : "重开失败"); }
        else LOG("audio：音频流断开，已%s（未在播放）", opened ? "重开" : "关闭，重开失败");
        int again = live && !a->dev_on && tries + 1 < RECOV_TRIES;
        j.st = a->au;                     // the stream this job owns now (NULL: none could be opened)
        pthread_mutex_unlock(&g_aos_lock);
        if (!again) break;
        usleep(g_recov_test_us ? g_recov_test_us : 500000u << (tries < 3 ? tries : 3));
    }
    return NULL;
}
#else
// [6.6] Android: the job bridges first (the silent sink takes the queue at once), then closes the old stream and opens the new one OUTSIDE g_aos_lock
// (a stalled MMAP stream's close may take a second; before, it ran under the lock every Start / Stop / resume waits on), and starts the new stream under
// the bridge: the keeper hands the queue back at its first callback. While the job works outside the lock it holds a->busy (Close waits for it); it
// looks its output up by id again after every step. Errors other than a disconnect, stalls and failed starts on a low-latency stream switch the
// process to performance mode NONE first (D16 issues #12/#20); a failed resume does not (a phone call may hold the device)
static void close_out_(aout *a, dm_audev st) {   // under g_aos_lock, returns under it: close a stream of this output outside the lock; Close waits for it
    a->busy++; pthread_mutex_unlock(&g_aos_lock);
    AAudioStream_close(st);
    pthread_mutex_lock(&g_aos_lock); if (!--a->busy) pthread_cond_broadcast(&g_aos_cv);
}
static void *recover_main(void *p) {
    recov_job j = *(recov_job *)p; free(p);
    if (g_recov_test_hook) g_recov_test_hook(j.id);
    pthread_mutex_lock(&g_aos_lock);
    aout *a = ao_by_id(j.id);
    if (!a || !j.st || a->au != j.st) { pthread_mutex_unlock(&g_aos_lock); return NULL; }   // closed, or this stream was already replaced
    int started = atomic_load_explicit(&a->state, memory_order_acquire) == STATE_STARTED, was_ll = a->ll, hand = a->hand, soft = j.err == AA_RESUME_FAIL;
    if (a->dev_on) { cb_release(a); a->dev_on = 0; }   // not stopped here: the close stops it, outside the lock
    a->hand = 0;
    if (started && !a->null_on) { a->bridge_ns = now_ns(); a->bridge_rel0 = atomic_load(&a->rel_n); }
    if (started) null_on_(a);   // the wall-clock bridge: guest blocks keep coming back at 48 kHz, as the Switch's audout does (suspended: it already runs)
    a->au = NULL; a->recovering = 1;
    if (hand == 1) a->fails++;   // a reopened stream that never called back
    int nth = ++a->incidents;
    if (nth <= 10 || nth % 100 == 0) {
        if (j.err == AAUDIO_ERROR_DISCONNECTED) LOG("audio：音频流断开（输出设备变化）：墙钟接手，重开（第 %d 次）", nth);
        else if (j.err == AA_STALL) LOG("【红】audio：音频流%s卡死（%s %.0f ms 没有回调）：墙钟接手释放客体缓冲，关掉重开（第 %d 次；HLE-17）", was_ll ? "（低延迟）" : "",
                                       hand == 1 ? "重开的流启动后" : hand == 2 ? "启动后" : "在播却", (double)j.quiet / 1e6, nth);
        else if (j.err == AA_START_FAIL) LOG("【红】audio: the sound card did not start: the silent sink consumes, reopen (incident %d)", nth);
        else if (j.err == AA_RESUME_FAIL) LOG("【红】audio: the sound card did not start on resume: the silent sink consumes, reopen (incident %d)", nth);
        else LOG("audio：音频流错误 %d：墙钟接手释放客体缓冲，关掉重开（第 %d 次）", j.err, nth);
    }
    if (j.err != AAUDIO_ERROR_DISCONNECTED && !soft && was_ll) aa_go_safe(j.err == AA_STALL ? "stalled" : j.err == AA_START_FAIL ? "did not start" : "reported an error");
    close_out_(a, j.st);
    for (int tries = 0;; tries++) {
        if (!(a = ao_by_id(j.id))) { pthread_mutex_unlock(&g_aos_lock); return NULL; }   // closed meanwhile
        if (a->fails >= 3 || a->incidents >= 50) {
            LOG("【红】audio: %s: %s: no more reopens, the silent sink keeps the pacing (no sound; a resume tries again)", a->name,
                a->fails >= 3 ? "3 reopened streams in a row never called back" : "50 incidents");
            a->fails = 0; a->recovering = 0; pthread_mutex_unlock(&g_aos_lock); return NULL;
        }
        a->busy++; pthread_mutex_unlock(&g_aos_lock);
        dm_audev nu = NULL; int ll = 0, r = aa_open(a, &nu, &ll);
        pthread_mutex_lock(&g_aos_lock); if (!--a->busy) pthread_cond_broadcast(&g_aos_cv);
        if (ao_by_id(j.id) != a) { pthread_mutex_unlock(&g_aos_lock); if (!r) AAudioStream_close(nu); return NULL; }   // closed meanwhile: the new stream never started, no callback reaches the output
        if (!r) {
            a->au = nu; a->ll = ll; a->kicked_st = 0; atomic_store(&a->fake_t0, 0); atomic_store(&a->fake_logged, 0);
            started = atomic_load_explicit(&a->state, memory_order_acquire) == STATE_STARTED;
            if (!started || g_suspended) {   // keep the idle stream: Start / the resume starts it
                LOG("audio：音频流已重开（%s）", g_suspended ? "在后台：回前台时启动" : "未在播放");
                a->recovering = 0; pthread_mutex_unlock(&g_aos_lock); return NULL;
            }
            if (!dev_on_bridged_(a)) {
                LOG("audio: the reopened stream started; the silent sink covers until its first callback");
                a->recovering = 0; pthread_mutex_unlock(&g_aos_lock); return NULL;
            }
            LOG("【红】audio：重开的音频流启动失败（第 %d 次）：静音接收端照常消耗", tries + 1);
            if (ll && !soft) aa_go_safe("did not start");
            a->au = NULL; close_out_(a, nu);
            if (!(a = ao_by_id(j.id))) { pthread_mutex_unlock(&g_aos_lock); return NULL; }
        } else LOG("【红】audio：音频流重开失败（第 %d 次）：静音接收端照常消耗", tries + 1);
        if (tries + 1 >= RECOV_TRIES) {
            LOG("【红】audio: %s: %d reopens failed: the silent sink keeps the pacing (no sound; a resume tries again)", a->name, RECOV_TRIES);
            a->recovering = 0; pthread_mutex_unlock(&g_aos_lock); return NULL;
        }
        pthread_mutex_unlock(&g_aos_lock);
        usleep(g_recov_test_us ? g_recov_test_us : 500000u << (tries < 3 ? tries : 3));
        pthread_mutex_lock(&g_aos_lock);
    }
}
#endif
static int recov_spawn(uint64_t id, dm_audev st, int err, uint64_t quiet) {   // 0 = a job runs
    recov_job *j = malloc(sizeof *j); if (!j) { LOG("【红】audio: no memory for the device recovery"); return -1; }
    j->id = id; j->st = st; j->err = err; j->quiet = quiet;
    pthread_t th; if (pthread_create(&th, NULL, recover_main, j)) { free(j); LOG("【红】audio: no device recovery thread"); return -1; }
    pthread_detach(th);
    return 0;
}
#endif
static int real_audio(void) { const char *e = getenv("DM_AUDIO"); return e ? atoi(e) != 0 : DM_PHONE; }

// AudioOutParameter = { int32 sampleRate; uint16 channelCount; uint16 _r; ... }，0 = 系统默认（48 kHz / 2 声道）
// AudioOutParameter = { int32 sampleRate; uint16 channelCount; uint16 _r; ... }, 0 = system default (48 kHz / 2 channels)
HLE_FORCE("_ZN2nn5audio27InitializeAudioOutParameterEPNS0_17AudioOutParameterE", "音频输出参数默认值", void, h_au_InitParam, uint8_t *p) { memset(p, 0, 8); }
// AudioOutInfo = { char name[256] }
HLE_FORCE("_ZN2nn5audio13ListAudioOutsEPNS0_12AudioOutInfoEi", "音频输出设备列表；宿主 1 个", int, h_au_List, char *info, int n) {
    if (n < 1) return 0;
    memset(info, 0, 256); strcpy(info, "DeviceOut"); return 1;
}
HLE_FORCE("_ZN2nn5audio12OpenAudioOutEPNS0_8AudioOutEPNS_2os11SystemEventEPKcRKNS0_17AudioOutParameterE", "连 audout 服务；宿主 AudioUnit / 静音接收端",
          Result, h_au_Open, void *g, void *ev, const char *name, const uint8_t *param) {
    int ch = *(const uint16_t *)(param + 4); int rate = *(const int32_t *)param;
    if (!ch) ch = 2;
    if (rate && rate != RATE) die("AudioOut 采样率 %d 不支持（只做 48 kHz）", rate);
    aout *a = calloc(1, sizeof *a);
    if (!a) die("AudioOut alloc");
    pthread_mutex_init(&a->m, NULL); a->event = ev; a->ch = ch;
    atomic_init(&a->state, STATE_STOPPED);
    atomic_init(&a->q_head, 0); atomic_init(&a->q_tail, 0);
    atomic_init(&a->rel_head, 0); atomic_init(&a->rel_tail, 0);
    atomic_init(&a->null_run, 0); atomic_init(&a->notify_run, 1);
    atomic_init(&a->notify_pending, 0); atomic_init(&a->notify_armed, 0);
    snprintf(a->name, sizeof a->name, "%s", name ? name : "default");
    // [6.6] 5.1 is set up once here (not in au_open): a recovery job opens streams outside g_aos_lock and reads it
    a->mix = ch == 6; if (a->mix) a->mixbuf = malloc(MIXMAX * 12);   // 5.1：我们自己下混，声卡只收双声道 | 5.1: we downmix ourselves, the sound card only takes stereo
    a->want_au = real_audio();
    if (a->want_au && a->mix && !a->mixbuf) { a->want_au = 0; LOG("【红】下混暂存申请不到：这一路改用静音接收端（不出声）"); }
    pthread_mutex_lock(&g_aos_lock);
    int slot = -1; for (int i = 0; i < AOMAX; i++) if (!g_aos[i]) { slot = i; break; }
    if (slot < 0) {   // [6.6 / D16 HLE-17] no die: Horizon's out-of-sessions Result; the game keeps its sink closed and tries again later
        pthread_mutex_unlock(&g_aos_lock);
        static _Atomic unsigned n_full; unsigned k = atomic_fetch_add(&n_full, 1);
        if (k < 3 || k % 60 == 0) LOG("【红】audio::OpenAudioOut: %d outputs already open: %#x (out of sessions; time %u; HLE-17)", AOMAX, RES_AUDOUT_OUT_OF_SESSIONS, k + 1);
        free(a->mixbuf); pthread_mutex_destroy(&a->m); free(a);
        return RES_AUDOUT_OUT_OF_SESSIONS;
    }
    a->id = ++g_ao_ids;
    g_aos[slot] = a;   // the slot is taken; a->au is null and the state STOPPED until the end of Open: suspend / resume / the keeper skip it
    pthread_mutex_unlock(&g_aos_lock);
    a->notify_sem = sem_new();
    pthread_create(&a->notify_th, NULL, event_notify, a);
    if (ev) hle_bind_system_event(ev, 1);   // 缓冲释放事件：客体线程上绑内核事件（自动清除），之后由音频线程触发 | Buffer release event: bind a kernel event on the guest thread (auto-clear), afterwards signaled by the audio thread
    objmap_put(g, a);
    // [6.6 / D16 HLE-17] Horizon's OpenAudioOut writes its session object into the first 8 bytes of the AudioOut; D16's Wwise sink Term calls
    // GetAudioOutState / StopAudioOut / CloseAudioOut only when that word is non-zero, and with nothing written every sink rebuild left the old
    // output open (D16 issues #12/#20: 8 opens without a close, then the die). Write the host object (the game only tests it); Close clears it
    *(void **)g = a;
    pthread_mutex_lock(&g_aos_lock);
    LOG("audio::OpenAudioOut %s 声道 %d %s", name ? name : "(默认)", ch, a->want_au ? "真出声" : "静音接收端");
    { static int pcd; if (!pcd) { pcd = 1; void pc_note(const char *, int, const char *, ...);   // [pc]
#if !defined(__APPLE__) && !defined(__OHOS__)
        if (a->want_au) pc_note("audioout-keeper", 1, "AAudio keeper (stall %d ms, first callback %d ms, buffer floor %d ms, low latency %s), session word, out of sessions = %#x; HLE-17 (6.6)",
                                (int)(aa_stall_ns() / 1000000), (int)(aa_start_stall_ns() / 1000000), aa_buf_ms(), aa_safe() ? "off" : "on", RES_AUDOUT_OUT_OF_SESSIONS);
#else
        if (a->want_au) pc_note("audioout-keeper", 1, "session word, out of sessions = %#x; HLE-17 (6.6)", RES_AUDOUT_OUT_OF_SESSIONS);
#endif
        else pc_note("audioout-keeper", 0, "%s", "silent sink, no real audio output"); } }
    if (a->want_au) {
        au_open(a);   // 开不了就 a->au 为空，开始播放时走静音接收端 | if it cannot be opened, a->au is null, and playback goes to the silent sink when it starts
#if !defined(__APPLE__) && !defined(__OHOS__)
        keep_start_();
#endif
    }
    pthread_mutex_unlock(&g_aos_lock);
    return RES_OK;
}
HLE_FORCE("_ZN2nn5audio13StartAudioOutEPNS0_8AudioOutE", "开始播放", Result, h_au_Start, void *g) {
    aout *a = ao(g);
    pthread_mutex_lock(&a->m); int was = atomic_load_explicit(&a->state, memory_order_relaxed); atomic_store_explicit(&a->state, STATE_STARTED, memory_order_release); pthread_mutex_unlock(&a->m);
    if (was == STATE_STARTED) return RES_OK;
    pthread_mutex_lock(&g_aos_lock);   // [5.5f.4] consumer switches only under g_aos_lock (a device recovery may run at the same time)
    if (a->au && !g_suspended && dev_on_(a)) {
#if !defined(__APPLE__) && !defined(__OHOS__)
        // [6.6 / D16 issues #12/#20] an MMAP low-latency stream's requestStart reported "stolen": the silent sink consumes, a recovery job reopens it
        // (low latency -> NONE) and starts it under the bridge
        null_on_(a);
        if (recov_spawn(a->id, a->au, AA_START_FAIL, 0)) { LOG("【红】声卡启动失败：这一路改用静音接收端（不出声）"); dev_close(a); }
        else a->kicked_st = (uintptr_t)a->au;
#else
        LOG("【红】声卡启动失败：这一路改用静音接收端（不出声）"); dev_close(a);
#endif
    }
    if (!a->dev_on) null_on_(a);
    pthread_mutex_unlock(&g_aos_lock);
    return RES_OK;
}
HLE_FORCE("_ZN2nn5audio12StopAudioOutEPNS0_8AudioOutE", "停止播放", void, h_au_Stop, void *g) {
    aout *a = ao(g);
    pthread_mutex_lock(&a->m); int was = atomic_load_explicit(&a->state, memory_order_relaxed); atomic_store_explicit(&a->state, STATE_STOPPED, memory_order_release); pthread_mutex_unlock(&a->m);
    if (was != STATE_STARTED) return;
    pthread_mutex_lock(&g_aos_lock);   // [5.5f.4] whichever consumer runs stops: the sound card, or the silent sink (incl. one that took over while suspended)
    dev_off_(a); null_off_(a);
    pthread_mutex_unlock(&g_aos_lock);
}
HLE_FORCE("_ZN2nn5audio13CloseAudioOutEPNS0_8AudioOutE", "关闭音频输出", void, h_au_Close, void *g) {
    h_au_Stop(g);
    aout *a = objmap_del(g);
    LOG("audio::CloseAudioOut %s 声道 %d", a->name, a->ch);   // [6.6] pairs with OpenAudioOut (D16 issues #12/#20 never had a Close)
    atomic_store_explicit(&a->notify_run, 0, memory_order_release);
    sem_up(a->notify_sem);
    pthread_join(a->notify_th, NULL);
    pthread_mutex_lock(&g_aos_lock);   // [5.5f.4 / review 05] out of the registry under the lock: a recovery job either finished before or finds nothing
    for (int i = 0; i < AOMAX; i++) if (g_aos[i] == a) g_aos[i] = NULL;
    while (a->busy) pthread_cond_wait(&g_aos_cv, &g_aos_lock);   // [6.6] a recovery job closing / opening a stream of this output outside the lock
    dev_off_(a); null_off_(a);
    pthread_mutex_unlock(&g_aos_lock);
    if (a->au) dev_close(a);   // [6.6] outside g_aos_lock (a stalled stream's close may take a second); out of the registry, nobody else touches it
    *(void **)g = NULL;        // [6.6] the AudioOut no longer holds a session (see h_au_Open)
    sem_free(a->notify_sem);
    if (a->rel_sem) sem_free(a->rel_sem);
    free(a->mixbuf); pthread_mutex_destroy(&a->m); free(a);
}
HLE_FORCE("_ZN2nn5audio16GetAudioOutStateEPKNS0_8AudioOutE", "播放状态", int, h_au_State, const void *g) { return atomic_load_explicit(&ao(g)->state, memory_order_acquire); }
HLE_FORCE("_ZN2nn5audio21GetAudioOutSampleRateEPKNS0_8AudioOutE", "采样率", int, h_au_Rate, const void *g) { (void)ao(g); return RATE; }
HLE_FORCE("_ZN2nn5audio23GetAudioOutChannelCountEPKNS0_8AudioOutE", "声道数", int, h_au_Ch, const void *g) { return ao(g)->ch; }
HLE_FORCE("_ZN2nn5audio23GetAudioOutSampleFormatEPKNS0_8AudioOutE", "采样格式；只做 PCM16", int, h_au_Fmt, const void *g) { (void)ao(g); return FMT_PCM16; }

HLE_FORCE("_ZN2nn5audio21SetAudioOutBufferInfoEPNS0_14AudioOutBufferEPvmm", "缓冲描述；写进客体结构体前 24 字节", void, h_au_SetBuf, gbuf *b, void *p, uint64_t cap, uint64_t size) {
    b->ptr = p; b->cap = cap; b->size = size;
}
HLE_FORCE("_ZN2nn5audio28GetAudioOutBufferDataPointerEPKNS0_14AudioOutBufferE", "缓冲数据指针", void *, h_au_BufPtr, const gbuf *b) { return b->ptr; }
HLE_FORCE("_ZN2nn5audio25GetAudioOutBufferDataSizeEPKNS0_14AudioOutBufferE", "缓冲数据大小", uint64_t, h_au_BufSize, const gbuf *b) { return b->size; }
HLE_FORCE("_ZN2nn5audio20AppendAudioOutBufferEPNS0_8AudioOutEPNS0_14AudioOutBufferE", "追加待播缓冲", unsigned, h_au_Append, void *g, gbuf *b) {
    aout *a = ao(g);
    // 诊断开关 DM_AUDIO_DUMP=<文件>：游戏追加的每块 PCM 原样续写（16 位、48 kHz、声道数见 OpenAudioOut 日志，常见 6）。判「某个音播没播」用：
    // 拿原版音频对它做互相关（一档掉落音就这么验的）。只在设了变量时打开文件，没设时这里只多一次已缓存的判断
    // Diagnostic switch DM_AUDIO_DUMP=<file>: every PCM block the game appends is written out as is (16-bit, 48 kHz, channel count per the OpenAudioOut log, usually 6). Used to judge "did a given sound play or not":
    // cross-correlate the original game's audio against it (this is how the tier-one drop sound was verified). The file is opened only when the variable is set; when unset this costs only one extra cached check
    { static FILE *df; static int on = -1; if (on < 0) { const char *e = getenv("DM_AUDIO_DUMP"); on = e != NULL; if (on && !(df = fopen(e, "wb"))) LOG("【红】DM_AUDIO_DUMP 打不开 %s", e); }
      if (df && b && b->ptr && b->size) fwrite(b->ptr, 1, (size_t)b->size, df); }
    pthread_mutex_lock(&a->m);
    uint32_t qt = atomic_load_explicit(&a->q_tail, memory_order_relaxed);
    uint32_t qh = atomic_load_explicit(&a->q_head, memory_order_acquire);
    int ok = qt - qh < QMAX;
    if (ok) { a->q[qt & (QMAX - 1)] = b; atomic_store_explicit(&a->q_tail, qt + 1, memory_order_release); }
    pthread_mutex_unlock(&a->m);
    return ok;      // bool：队列满时 false（真机同样有上限） | bool: false when the queue is full (the real device has a limit too)
}
HLE_FORCE("_ZN2nn5audio25GetReleasedAudioOutBufferEPNS0_8AudioOutE", "取已播完的缓冲；没有则 NULL", gbuf *, h_au_Released, void *g) {
    aout *a = ao(g); gbuf *b = NULL;
    pthread_mutex_lock(&a->m);
    uint32_t rr = atomic_load_explicit(&a->rel_head, memory_order_relaxed);
    uint32_t rw = atomic_load_explicit(&a->rel_tail, memory_order_acquire);
    if (rr != rw) { b = a->rel[rr & (RELMAX - 1)]; atomic_store_explicit(&a->rel_head, rr + 1, memory_order_release); }
    pthread_mutex_unlock(&a->m);
    return b;
}

// 前端生命周期 / 音频会话打断：暂停真出声，期间由静音接收端接手按实时消耗（节奏不断）；恢复时切回 AudioUnit。
// 前端在 切后台 / 打断开始 时调 1，回前台 / 打断结束（shouldResume）时调 0。
// Front-end lifecycle / audio session interruption: suspend real audio output, with the silent sink taking over real-time consumption meanwhile (pacing unbroken); switch back to the AudioUnit on resume.
// The front end calls with 1 on going to background / interruption began, and with 0 on returning to foreground / interruption ended (shouldResume).
void dm_audio_suspend(int on) {
    pthread_mutex_lock(&g_aos_lock);
    if (g_suspended != on) {
        g_suspended = on; int failed = 0;
        for (int i = 0; i < AOMAX; i++) {
            aout *a = g_aos[i];
            if (!a || atomic_load_explicit(&a->state, memory_order_acquire) != STATE_STARTED) continue;
            // 暂停期间改由静音接收端按实时消耗：否则缓冲不再释放，FMOD 输出线程永久等待、游戏音频节奏卡死（来电打断同理）
            // While suspended the silent sink consumes in real time instead: otherwise buffers are no longer released, the FMOD output thread waits forever and the game's audio pacing stalls (same for an incoming call interruption)
            // [5.5f.4 / review 20] the callback gives the queue up (cb_release) before the silent sink starts: never two consumers
            if (on) { dev_off_(a); null_on_(a); }
            else {
                if (!a->au && a->want_au && !a->recovering) au_open(a);   // [5.5f.4] a sound card that could not be opened (or reopened) before: try again on the way back
                if (!a->au) continue;                   // no sound card (or a recovery job reopens it): the silent sink goes on
                if (dev_on_(a)) {
#if !defined(__APPLE__) && !defined(__OHOS__)
                    // [6.6] Android: a recovery job reopens and restarts it (0.5 s .. 4 s apart) instead of waiting for the next resume
                    null_on_(a);
                    if (!a->recovering && !recov_spawn(a->id, a->au, AA_RESUME_FAIL, 0)) { a->kicked_st = (uintptr_t)a->au; continue; }
#endif
                    // 会话还被别人占着（通话没挂就切回游戏、打断结束时人还在别的 App）：不致命，继续由静音接收端顶着，等下一次恢复再试 | The session is still held by someone else (switched back to the game with a call not yet hung up, or the user is still in another app when the interruption ends): not fatal, the silent sink keeps covering, and we retry at the next resume
                    LOG("【红】声卡恢复失败：保持静音接收端，等下次恢复重试");
                    null_on_(a); failed = 1; } }
        }
        if (failed) g_suspended = 1;   // 没恢复成：状态留在「暂停」，下次调 0 会再试 | Resume did not succeed: the state stays "suspended", and the next call with 0 will retry
        LOG("audio %s", on ? "暂停（切后台 / 被打断）" : failed ? "恢复未成" : "恢复（回前台 / 打断结束）");
    }
    pthread_mutex_unlock(&g_aos_lock);
}

// ---- 给其他 HLE 文件用的入口 | Entry points for other HLE files ----
// OpenAudioOut 的宿主实现（DOOM 的 OpenDefaultAudioOut 转到这里）
// Host implementation of OpenAudioOut (DOOM's OpenDefaultAudioOut forwards here)
Result dm_audio_open_out(void *g, void *ev, const char *name, const void *param) { return h_au_Open(g, ev, name, param); }
// 宿主音源输出：与 AudioOut 同一条出声路径（AAudio / 静音接收端 / 5.1 下混 / 切后台），样本由 fill 回调现算。
// fill 在声卡回调线程（或静音接收端线程）上调，一次只有一个线程。返回的句柄只给下面三个函数用。
// Host source output: the same output path as AudioOut (AAudio / silent sink / 5.1 downmix / backgrounding), samples rendered by the fill callback.
// fill is called on the audio callback thread (or the silent sink thread), one thread at a time. The returned handle is only for the three functions below.
void *dm_audio_source_open(int ch, dm_audio_fill_fn fill, void *ctx, const char *name) {
    void *key = malloc(16); if (!key) die("audio source key");
    int32_t param[2] = { RATE, ch };   // AudioOutParameter：采样率 + 声道数（低 16 位） | AudioOutParameter: sample rate + channel count (low 16 bits)
    h_au_Open(key, NULL, name, (const uint8_t *)param);
    aout *a = ao(key); a->src_ctx = ctx; a->src = fill;
    return key;
}
void dm_audio_source_start(void *h) { h_au_Start(h); }
void dm_audio_source_stop(void *h) { h_au_Stop(h); }
void dm_audio_source_close(void *h) { h_au_Close(h); free(h); }

// Host PCM output (nxnative dm/host/hle_audio.c dm_pcmout_*, Copyright (c) 2026 seedds, MIT): an AudioOut the host feeds itself with
// AudioOutBuffer-shaped blocks ({ptr, cap, size}) of 48 kHz int16 interleaved PCM; same output path (AAudio / silent sink /
// backgrounding). The producer appends blocks, takes released ones back and sleeps in dm_pcmout_wait until the output releases one,
// so its pacing follows the sound card clock (hle_audren.c: the SDK's own audio renderer)
void *dm_pcmout_open(int ch) {
    void *key = malloc(16); if (!key) die("pcm out key");
    int32_t param[2] = { RATE, ch };
    h_au_Open(key, NULL, "HostPcmOut", (const uint8_t *)param);
    ao(key)->rel_sem = sem_new();
    return key;
}
void dm_pcmout_wait(void *k, int ms) { sem_down_ms(ao(k)->rel_sem, ms); }
void dm_pcmout_start(void *k) { h_au_Start(k); }
void dm_pcmout_close(void *k) { h_au_Close(k); free(k); }
int dm_pcmout_append(void *k, void *b) { return (int)h_au_Append(k, b); }
void *dm_pcmout_released(void *k) { return h_au_Released(k); }
