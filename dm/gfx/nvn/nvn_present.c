// [7.3б 3.12] The present service, moved out of hle_nvn.c unchanged (DOOM Eternal builds without the HLE NVN; route B and the HLE present
// both run it): the frame counter (dm_nvn_frame_mark / dm_nvn_frame_count, the per-frame TSV DM_NVN_TSV, the memory line and watchdog every
// 300 frames, the DM_DETCLOCK step), the on-screen counter (dm_frame_stats(_n) for the Java counter, dm_frame_cpu_feed, the GPU ring),
// the pacing of an acquire (dm_nvn_pace_now / _acquire: the sleep to the slot, the time-constraint declaration = APerformanceHint on
// Android, DM_DETCLOCK_PACE), the present period (DM_PRESENT_HZ / DM_PRESENT_INTERVAL / the screen's tier / eco 30 / the adaptive tier
// DM_PACE_ADAPT, dm_nvn_pace_period, dm_pace_cap_hz for the ADPF target and the window's vote), the display / presented intervals
// (@display_ms, @presented_ms, perf.txt through dm_perf_present), [slowframe] (DM_SLOWFRAME) and the long-frame hook (DM_LONGFRAME).
// Callers: route B (host/hle_etr_vkn_pace.c, _frame.c), the HLE present (hle_nvn.c nvnWindowAcquireTexture / nvnQueuePresentTexture,
// through nvn_present.h), the front end (jni nativeFrameStats, perf_android.c dm_pace_cap_hz), the host (diag.c, hle_oe.c).
// The HLE's own parts stay in hle_nvn.c: its per-frame NVN call table (nvn_hle_frame_calls), the timing summary, the long-frame ring.
// Portions ported from nxnative (https://github.com/seedds/nxnative) dm/gfx/nvn/hle_nvn.c, Copyright (c) 2026 seedds, MIT License (as hle_nvn.c).
#include "../../host/hle.h"
#include "nvn_protos.h"
#include "longframe_diag.h"   // [longframe-diag] PNH-C11: DM_LONGFRAME=1 names the busiest threads of a long frame (port-common/modules/longframe-diag)
#include "nvn_obj.h"
#include "nvn_mtl.h"
#include "nvn_pace.h"
#include "nvn_adaptive_pace.h"
#include "nvn_present.h"
#ifdef DM_GAME_ETERNAL
#include "../../host/hle_etr_vkn.h"   // etr_vkn_mode (dm_pace_cap_hz)
#endif
#include <mach/mach_time.h>
#include <mach/mach.h>
#include <TargetConditionals.h>
#include <unistd.h>
#if TARGET_OS_OSX
#define DM_MEM_CAP_DEFAULT_GB 24
#else
#define DM_MEM_CAP_DEFAULT_GB 0
#endif
#include <pthread/qos.h>
#include <sys/resource.h>
#ifdef __APPLE__
#include <mach/thread_policy.h>
#endif
#include <stdatomic.h>
// 一条实时线程的声明状态：游戏主线程（取图处）与翻译线程（帧边界）各一份，按各自每帧 CPU 自动调整（见 set_time_constraint_comp）
// Declaration state of one real-time thread: one each for the game main thread (at acquire) and the translation thread (at frame boundaries), each adjusted automatically from its own per-frame CPU (see set_time_constraint_comp)
nvn_rt_decl nvn_ps_rt_main = {.who = "出图线程"};   // the acquiring (game) thread; the HLE keeps its translation thread's own (hle_nvn.c g_rt_xlat)
_Atomic double nvn_ps_xcpu_ms = -1;   // [moved from hle_nvn.c g_pa_xcpu_ms] the HLE translation thread's real CPU a frame over its latest 60 frames (-1 none)
static void trow(uint64_t f, const char *name, double v);
static void sleep_until_ns(uint64_t dl);
static uint64_t present_period(const win_t *o);
static void set_time_constraint(nvn_rt_decl *d, uint64_t period_ns);
static void rt_comp_tick(nvn_rt_decl *d, uint64_t period_ns);
uint64_t nvn_ps_frame;   // (was hle_nvn.c g_frame) the frame counter: moves on at dm_nvn_frame_mark
static uint64_t g_pa_wait;   // 本帧取图里节拍等待（自适应出图档用） | pacing wait inside acquire this frame (for the adaptive present tier)
uint64_t nvn_ps_acq_wait_ns, nvn_ps_pq_wait_ns;   // 取图里节拍等待 / 等出图队列归还的累计，出图时按帧记（一帧内可有多次取图） | Accumulated display-link wait / wait for the present queue to return inside acquire, recorded per frame at present (there can be several acquires within one frame)
uint64_t dm_nvn_frame_count(void) { return nvn_ps_frame; }
extern uint64_t g_t0_ns;   // 宿主进程起点（main.c；UIMSG 时间戳同基） | Host process start point (main.c; same base as the UIMSG timestamps)
// [ETERNAL route B pace 26.11] The pacing wait of an acquire, moved out of nvnWindowAcquireTexture unchanged so that our own driver
// (DM_VK_NATIVE=1, host/hle_etr_vkn_pace.c) waits exactly as the HLE does: the texture can be acquired again at `at` (its display slot +
// one period, nvn_pace_present); the acquiring thread sleeps until then (no spin), declares itself a time-constraint thread, and under
// DM_DETCLOCK does not sleep for `at` (DM_DETCLOCK_PACE steps instead). now: dm_nvn_pace_now(). Returns the wait (ns, 0 = none).
uint64_t dm_nvn_pace_now(void) { return dm_detclock_enabled() ? guest_ns() : now_ns(); }
uint64_t dm_nvn_pace_acquire(NVNwindow *w, uint64_t at, uint64_t now) {
    win_t *o = (win_t *)w; const uint64_t wait = nvn_pace_wait_ns(at, now);
    if (!dm_detclock_enabled()) {   // 取图线程登记为时间约束线程（不再只在「来早了」时才登记：热态一直落后时也要声明） | Register the acquire thread as a time-constraint thread (no longer registered only when it "arrived early": it must also declare itself when it is constantly behind in the hot state)
        static uint64_t rt_period; uint64_t period = present_period(o);
        if (period && rt_period != period) { rt_period = period; set_time_constraint(&nvn_ps_rt_main, period); }
        rt_comp_tick(&nvn_ps_rt_main, period);
        if (mtl_link_active()) { if (!mtl_link_wait_tick(period ? 2 * period : 33333333ull) && wait) sleep_until_ns(at); }   // DM_PRESENT_LINK：节拍完全跟显示节拍（跑得快就等下一拍，落后立刻走）；自己的 60 Hz 时钟只作等不到节拍时的兜底 | DM_PRESENT_LINK: pacing fully follows the display link (wait for the next display-link tick when running fast, go immediately when behind); our own 60 Hz clock is only the fallback when no display-link tick arrives
        else if (wait) sleep_until_ns(at);
    } else {   // DM_DETCLOCK_PACE=1（画面闸门用）：客体时钟按帧走的同时，每帧墙钟不短于一个步长——帧数与游戏内时间确定，后台加载线程每帧至少有一个步长的墙钟可用； | DM_DETCLOCK_PACE=1 (used by the screenshot gate): while the guest clock advances per frame, each frame's wall clock is no shorter than one step -- frame count and in-game time are deterministic, and the background loading thread has at least one step of wall clock available per frame;
               // 机器满载时帧只会更慢、后台得到的墙钟只会更多，所以「消息后第 N 帧」截到的画面与负载无关
               // When the machine is fully loaded frames only get slower and the background only gets more wall clock, so the picture captured at "the Nth frame after the message" is independent of load
        static int pace = -1; static uint64_t step, last;
        if (pace < 0) { const char *e = getenv("DM_DETCLOCK_PACE"), *d = getenv("DM_DETCLOCK"); step = d ? strtoull(d, 0, 0) : 0; pace = e && atoi(e) && step; }
        if (pace) { if (last && now_ns() < last + step) sleep_until_ns(last + step); last = now_ns(); }
    }
    nvn_ps_acq_wait_ns += wait; g_pa_wait += wait; trow(nvn_ps_frame, "@late_ms", wait ? (now_ns() - at) / 1e6 : 0);
    return wait;
}
// 帧边界：每次出图打印 / 落盘本帧各 NVN 函数调用次数
// Frame boundary: on each present, print / write to disk the call count of each NVN function for this frame
// [7.3б 3.12] the HLE's part of a frame boundary (hle_nvn.c: its per-frame NVN call table, the command-memory stats). Weak: absent in a
// build without the HLE NVN (DOOM Eternal's default, dm/android/CMakeLists.txt DM_WITH_HLE_NVN=OFF).
void nvn_hle_frame_calls(uint64_t frame, FILE *tsv) __attribute__((weak));
static FILE *g_tsv;
static void dump_frame(void) {
    static int inited;
    if (!inited) {
        inited = 1;
        const char *t = getenv("DM_NVN_TSV"); if (t && !(g_tsv = fopen(t, "w"))) LOG("【红】打不开 %s", t);
        if (g_tsv) fprintf(g_tsv, "# kind: nvn-per-frame  name 为 NVN 函数名时值 = 调用次数；@ 开头为计时埋点（ms / 个）\nframe\tname\tvalue\n");
    }
    if (nvn_hle_frame_calls) nvn_hle_frame_calls(nvn_ps_frame, g_tsv);
    else if (g_tsv) fflush(g_tsv);
    nvn_ps_frame++;
    // 每 300 帧读一次常驻内存，交图形层打内存读数行（mtl_mem_stat，低频封顶）。内存看门狗：常驻超过上限就报红自行退出——只在 Mac 宿主上缺省开（24 GB：宿主内存失控
    // 会把整机拖进内核崩溃，同机别的程序两次如此），或测试时用 DM_MEM_CAP_GB=<整数> 指定；玩家的 iOS 包不设上限（被系统杀之前自己退没有意义，反而多一种闪退）
    // Every 300 frames read resident memory and hand it to the graphics layer to print the memory readout line (mtl_mem_stat, low frequency, capped). Memory watchdog: when resident memory exceeds the cap, log a failure and exit on its own. On by default only on the Mac host (24 GB: runaway host memory
    // drags the whole machine into a kernel panic, which happened twice with other programs on the same machine), or set for tests with DM_MEM_CAP_GB=<integer>; the player's iOS app has no cap (exiting before the system kills it is pointless and only adds another kind of crash)
    if (nvn_ps_frame % 300 == 0) { task_vm_info_data_t vi; mach_msg_type_number_t cnt = TASK_VM_INFO_COUNT;
        if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &cnt) == KERN_SUCCESS) { unsigned long long mb = (unsigned long long)(vi.phys_footprint >> 20); unsigned long long ht = 0, hf = 0, hm = 0; int dm_guest_heap_stat(unsigned long long *, unsigned long long *, unsigned long long *); int hok = dm_guest_heap_stat(&ht, &hf, &hm);
            void mtl_mem_stat(unsigned long long, unsigned long long, int, unsigned long long, unsigned long long, unsigned long long); mtl_mem_stat(nvn_ps_frame, mb, hok, ht, hf, hm);
            static long cap = -1; if (cap < 0) { const char *e = getenv("DM_MEM_CAP_GB"); cap = e ? atol(e) : DM_MEM_CAP_DEFAULT_GB; }
            if (cap > 0 && mb > (unsigned long long)cap * 1024) { LOG("【红】内存看门狗：常驻 %llu MB 超过上限 %ld GB（帧 %llu），自行退出", mb, cap, (unsigned long long)nvn_ps_frame); _exit(86); } } }
    dm_guest_frame_tick();   // 确定性客体时钟（DM_DETCLOCK，宿主 hle_os.c）：每次出图推进固定步长；未开为空操作 | Deterministic guest clock (DM_DETCLOCK, host hle_os.c): each present advances a fixed step; a no-op when not enabled
}
// ---------- 计时埋点（逐帧行写进 DM_NVN_TSV：frame / @指标 / 值；每 300 帧汇总 p50 / p95 / 最大） ----------
// ---------- Timing instrumentation (per-frame rows written to DM_NVN_TSV: frame / @metric / value; every 300 frames a summary of p50 / p95 / max) ----------
#define TWIN NVN_PS_TWIN
double nvn_ps_pres_iv[TWIN]; unsigned nvn_ps_presn;   // 上屏间隔（ms；−1 = 被系统丢弃，0 = 无读数） | Present interval (ms; -1 = dropped by the system, 0 = no reading); the HLE's tsummary reports them
__attribute__((weak)) void dm_perf_present(double iv_ms) { (void)iv_ms; }   // 缺省（单测）；宿主 diag.c 的强定义：常开性能记录 perf.txt | Default (unit tests); strong definition in the host's diag.c: always-on performance record perf.txt
// 发热归因（iOS DM_HEAT）：每帧 GPU 毫秒另存一圈，取「上次取数以来」的均值 / p95（最多最近 HRN 帧），与计时汇总的 300 帧窗口互不干扰
// Thermal attribution (iOS DM_HEAT): per-frame GPU milliseconds are kept in a separate ring, taking the mean / p95 "since the last read" (at most the last HRN frames), without interfering with the timing summary's 300-frame window
#define HRN 1024
static double g_hr[HRN]; static uint64_t g_hn, g_hn_read;
// [DOOM] On-screen frame counter (DoomPadView via jni nativeFrameStats): every 0.5 s of presents -> fps, mean / max frame interval
// and mean GPU time of the frames completed in that window.
// [fps-counter] (KB FE-FPS3, port-common/modules/fps-counter) six numbers: + [4] the CPU time of the frames finished in the window
// (dm_frame_cpu_feed: the port's frame start -> its last submit, minus the waits it could take out; < 0 unknown) and [5] what [4] is (0 =
// the waits for GPU / present / pacing taken out, 1 = with some waits in: an upper bound, the counter prints "C<="). GPU [3]: the frame's GPU
// busy time (the translator: hud::gpu of xbg_game.cpp, the union of its slot spans with fps-counter; route B: vkn_mprof_gpu_last).
enum { FS_N = 6 };
static _Atomic float g_fs[FS_N] = {0, 0, 0, -1, -1, 0}; static double g_fs_gsum, g_fs_csum; static unsigned g_fs_gn, g_fs_cn; static int g_fs_ckind;
void dm_frame_stats(float out[4]);
// [fps-counter] the first n (<= 6) numbers (jni nativeFrameStats: as many as the Java array holds; the rest -1); the first 4 through
// dm_frame_stats, so a port's own source of them (DOS2 route B: dm_vkn_nonvn_frame_stats) still answers
void dm_frame_stats_n(float *out, int n) { float v[4]; dm_frame_stats(v); for (int i = 0; i < n && i < FS_N; i++) out[i] = i < 4 ? v[i] : atomic_load(&g_fs[i]); for (int i = FS_N; i < n; i++) out[i] = -1.f; }
// [fps-counter] one frame's CPU time (ms) into the window, kind as g_fs[5]; the presenting thread (fstat_present's), as the GPU time
void dm_frame_cpu_feed(double ms, int kind) { if (ms >= 0) { g_fs_csum += ms; g_fs_cn++; g_fs_ckind = kind; } }
static void fstat_present(void) {
    static int64_t last, win0; static unsigned n; static double sum, mx;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t t = ts.tv_sec * 1000000000LL + ts.tv_nsec;
    if (last) { double ms = (t - last) / 1e6; sum += ms; if (ms > mx) mx = ms; n++; }
    last = t; if (!win0) win0 = t;
    if (t - win0 >= 500000000LL && n) {
        atomic_store(&g_fs[0], (float)(n * 1e9 / (t - win0))); atomic_store(&g_fs[1], (float)(sum / n)); atomic_store(&g_fs[2], (float)mx);
        atomic_store(&g_fs[3], g_fs_gn ? (float)(g_fs_gsum / g_fs_gn) : -1.f);
        atomic_store(&g_fs[4], g_fs_cn ? (float)(g_fs_csum / g_fs_cn) : -1.f); atomic_store(&g_fs[5], (float)g_fs_ckind);   // [fps-counter]
        { static int pcd; if (!pcd) { pcd = 1; void pc_note(const char *id, int applied, const char *fmt, ...); pc_note("fps-counter", 1, "the counter: frame, CPU %s (%s), GPU %s", g_fs_cn ? "known" : "unknown", g_fs_ckind ? "an upper bound" : "waits taken out", g_fs_gn ? "known" : "unknown"); } }   // [pc]
        win0 = t; n = 0; sum = mx = 0; g_fs_gsum = 0; g_fs_gn = 0; g_fs_csum = 0; g_fs_cn = 0;
    }
}
void dm_frame_stats(float out[4]) { for (int i = 0; i < 4; i++) out[i] = atomic_load(&g_fs[i]); }

static int dcmp(const void *a, const void *b);
void nvn_gpu_recent(double *avg, double *p95, unsigned *n) {
    uint64_t hi = g_hn, lo = g_hn_read > hi ? hi : g_hn_read; if (hi - lo > HRN) lo = hi - HRN; g_hn_read = hi;
    unsigned c = (unsigned)(hi - lo); static double v[HRN]; double s = 0;
    for (unsigned i = 0; i < c; i++) { v[i] = g_hr[(lo + i) % HRN]; s += v[i]; }
    qsort(v, c, sizeof *v, dcmp); *n = c; *avg = c ? s / c : -1; *p95 = c ? v[(c * 95) / 100 < c ? (c * 95) / 100 : c - 1] : -1;
}
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
// DM_SLOWFRAME=1（测试开关，真机经日志端口读）：逐帧计时先存近 16 帧环；滞后 8 帧（GPU / 上屏时刻已回）判掉帧，
// 只对掉帧写一行「[slowframe]\t帧号\t@名=值…」进日志，另每 300 帧一行分母。不写逐帧文件：日志 tee 每行 fsync，逐行写会扰动读数
// DM_SLOWFRAME=1 (test switch, read over the log port on a real device): per-frame timings are first stored in a ring of the last 16 frames; dropped frames are judged 8 frames late (GPU / on-screen present times are back by then),
// and only for dropped frames is one line "[slowframe]\t<frame number>\t@<name>=<value>..." written to the log, plus one denominator line every 300 frames. No per-frame file is written: the log tee fsyncs every line, and writing line by line would disturb the readings
#define SRN 16
static struct { uint64_t f; int n; const char *k[64]; double v[64]; } g_sr[SRN];
static int g_slow = -1;
static int slow_on(void) { if (g_slow < 0) g_slow = getenv("DM_SLOWFRAME") != NULL; return g_slow; }
static int frame_rec(void) { return g_tsv || slow_on(); }
static void trow(uint64_t f, const char *name, double v) {
    if (g_tsv) fprintf(g_tsv, "%llu\t%s\t%.3f\n", (unsigned long long)f, name, v);
    if (slow_on()) { __typeof__(g_sr[0]) *r = &g_sr[f % SRN]; if (r->f != f) { r->f = f; r->n = 0; } if (r->n < 64) { r->k[r->n] = name; r->v[r->n++] = v; } }
}
static double srow(uint64_t f, const char *name, double dflt) {
    __typeof__(g_sr[0]) *r = &g_sr[f % SRN];
    if (r->f == f) for (int i = 0; i < r->n; i++) if (!strcmp(r->k[i], name)) return r->v[i];
    return dflt;
}
// 掉帧口径：上屏间隔 > 16.7×1.5 ms 或 −1；无窗口（无上屏时刻）退回出图调用间隔
// Dropped-frame definition: on-screen present interval > 16.7×1.5 ms or −1; without a window (no on-screen present time) fall back to the present call interval
static void slow_emit(uint64_t f) {
    static uint64_t judged, slow;
    double pm = srow(f, "@presented_ms", 0), fr = srow(f, "@frame_ms", 0), lim = 1000.0 / 60 * 1.5;
    int has = mtl_has_window(), bad = has ? (pm > lim || pm < 0) : fr > lim;
    if (has ? pm != 0 : fr != 0) judged++;
    if (bad) {
        slow++;
        char b[4096]; size_t o = snprintf(b, sizeof b, "[slowframe]\t%llu", (unsigned long long)f);
        __typeof__(g_sr[0]) *r = &g_sr[f % SRN];
        for (int i = 0; i < r->n && o < sizeof b - 64; i++) o += snprintf(b + o, sizeof b - o, "\t%s=%.3f", r->k[i], r->v[i]);
        double m = 0; for (uint64_t p = f >= 3 ? f - 3 : 0; p < f; p++) { double x = srow(p, "@frame_ms", 0); if (x > m) m = x; }
        snprintf(b + o, sizeof b - o, "\t@prev3_max_frame_ms=%.3f", m);
        fprintf(stderr, "%s\n", b);
    }
    if (f % 300 == 0) fprintf(stderr, "[slowframe]\t#\t至帧 %llu\tjudged=%llu\tslow=%llu\t判据=%s\n", (unsigned long long)f, (unsigned long long)judged, (unsigned long long)slow, has ? "上屏间隔" : "出图调用间隔（无窗口）");
}
// 时间约束（实时）线程的声明：周期 = 出图周期，约束 = 周期，计算 = 这条线程每帧实际要用的 CPU 时间。
// 原先计算量写死 2 ms，而游戏主线程（游戏逻辑 + 录制 + 提交回放）热态每帧约 10 ms——声明与实际差 5 倍：
// 实时线程超出自己声明的计算量会被系统降级处理，性能控制器也按声明定频（系统就是靠这份声明得知帧期限和工作量的）。
// DM_RT_COMP=<毫秒> 固定声明；缺省 auto = 每 120 帧取本线程每帧 CPU 时间的 p90，与已声明值差 > 15% 就重新声明（上限 0.9 × 周期）。
// Declaration for the time-constraint (real-time) thread: period = present period, constraint = period, computation = the CPU time this thread actually needs per frame.
// The computation used to be hard-coded at 2 ms, while the game main thread (game logic + recording + submit replay) takes about 10 ms per frame when hot - a 5× gap between declared and actual:
// a real-time thread that exceeds its declared computation gets demoted by the system, and the performance controller also sets frequency from the declaration (this declaration is how the system learns the frame deadline and the workload).
// DM_RT_COMP=<ms> fixes the declaration; default auto = every 120 frames take the p90 of this thread's per-frame CPU time and re-declare if it differs from the declared value by > 15% (capped at 0.9 × period).
static void set_time_constraint_comp(nvn_rt_decl *d, uint64_t period_ns, uint64_t comp_ns) {
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    if (comp_ns < 1000000ull) comp_ns = 1000000ull; if (comp_ns > period_ns * 9 / 10) comp_ns = period_ns * 9 / 10;
#ifdef __APPLE__
    thread_time_constraint_policy_data_t p = {
        .period = (uint32_t)(period_ns * tb.denom / tb.numer), .computation = (uint32_t)(comp_ns * tb.denom / tb.numer),
        .constraint = (uint32_t)(period_ns * tb.denom / tb.numer), .preemptible = 1};
    kern_return_t kr = thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&p, THREAD_TIME_CONSTRAINT_POLICY_COUNT);
#else
    // 安卓没有时间约束线程策略：同一份声明（帧期限 + 每帧工作量）交给前端走系统性能提示（APerformanceHint），未实现时视为失败
    // Android has no time-constraint thread policy: the same declaration (frame deadline + per-frame workload) is handed to the front end for the system performance hint (APerformanceHint); treated as failure when not implemented
    int front_perf_hint(uint64_t period_ns, uint64_t comp_ns) __attribute__((weak));
    kern_return_t kr = front_perf_hint && !front_perf_hint(period_ns, comp_ns) ? KERN_SUCCESS : KERN_FAILURE;
#endif
    if (kr == KERN_SUCCESS) { d->comp_ms = comp_ns / 1e6; d->period_ms = period_ns / 1e6; }
    LOG("[nvn] %s时间约束策略（周期 %.3f ms、计算 %.3f ms）%s", d->who, period_ns / 1e6, comp_ns / 1e6, kr == KERN_SUCCESS ? "已设" : "设置失败");
}
static int rt_comp_fixed_ms(void) { static int v = -2; if (v == -2) { const char *e = getenv("DM_RT_COMP"); v = e && *e && strcmp(e, "auto") ? atoi(e) : -1; } return v; }   // −1 = auto
static void set_time_constraint(nvn_rt_decl *d, uint64_t period_ns) { int f = rt_comp_fixed_ms(); set_time_constraint_comp(d, period_ns, f > 0 ? (uint64_t)f * 1000000ull : 2000000ull); }   // 首次：固定值，或 auto 的起始值 2 ms | first time: the fixed value, or auto's starting value of 2 ms
// 每帧在取图处调：记本线程自上次以来的 CPU 时间；auto 模式下按 p90 重新声明
// Called every frame at acquire: records this thread's CPU time since the last call; in auto mode re-declares based on p90
static void rt_comp_tick(nvn_rt_decl *d, uint64_t period_ns) {   // 在被声明的那条线程上调（读本线程 CPU 时钟） | Call on the thread being declared (reads this thread's CPU clock)
    if (rt_comp_fixed_ms() > 0 || !period_ns || !d->comp_ms) return;
    uint64_t c = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); if (!d->last) { d->last = c; return; }
    d->win[d->n++] = (double)(c - d->last) / 1e6; d->last = c;
    if (d->n < 120) return;
    double v[120]; memcpy(v, d->win, sizeof v); qsort(v, 120, sizeof *v, dcmp); d->n = 0;
    double p90 = v[107], comp = p90 * 1.25, cap = period_ns * 0.9 / 1e6; if (comp > cap) comp = cap; if (comp < 1) comp = 1;
    if (comp > d->comp_ms * 1.15 || comp < d->comp_ms * 0.85) set_time_constraint_comp(d, period_ns, (uint64_t)(comp * 1e6));
}
static void sleep_until_ns(uint64_t dl) {   // 单调时钟上的绝对时刻 | absolute time on the monotonic clock
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    uint64_t now = now_ns(); if (dl <= now) return;
    mach_wait_until(mach_absolute_time() + (dl - now) * tb.denom / tb.numer);
}
// 出图固定 60 Hz：自适应机制在 24/24 份真机日志第 60 帧退档且不再回升，本期先以 60 帧为硬底。
// DM_PRESENT_HZ=0（不限帧率）只作显式的性能剖析开关：游戏部分界面逻辑按帧计数（同存档不限帧率时
// SaveIndicatorPanel 4181 条、限 60 帧时 0 条，与真值一致），不限帧率在语义上是错的跑法，不能作判据 / 对拍 / 缺省。单测用 nvn_present_config 直接设
// Present is fixed at 60 Hz: the adaptive mechanism stepped down at frame 60 in 24/24 real-device logs and never came back up, so for this phase 60 fps is the hard floor.
// DM_PRESENT_HZ=0 (uncapped frame rate) serves only as an explicit performance profiling switch: some of the game's UI logic counts frames (with the same save, uncapped gives
// 4181 SaveIndicatorPanel entries and capped at 60 fps gives 0, which matches the ground truth), so uncapped is a semantically wrong way to run and must not be used as a criterion / cross-check / default. Unit tests set it directly with nvn_present_config
static _Atomic int g_pa = -1; static int g_pa_k; static double g_pa_ema, g_pa_screen_hz; static uint64_t g_pa_last;
static int pace_adapt_enabled(void) {
    // [ETERNAL nx2a] DM_FRAME_PACING=1 (vulkan_present.cpp: display-timed presents that count real misses) turns the adaptive tier on unless DM_PACE_ADAPT says otherwise
    if (g_pa < 0) { const char *e = getenv("DM_PACE_ADAPT"); if (e) g_pa = *e == '1'; else { const char *fp = getenv("DM_FRAME_PACING"); g_pa = fp && atoi(fp) > 0; } }
    return g_pa;
}
static double present_auto_hz(double screen_hz) {
#ifdef __ANDROID__
    // Android has no Metal display-link pacer, so apply the power-saving target here.
    if (mtl_fps_target() == 30) return dm_pace_hz(screen_hz, 30);
#endif
    // 自适应目标是最高60，而旧Apple策略是至少60；两者不共用取整方向。首帧/刷新率改变也受上限约束。
    // Adaptive pacing caps at 60; the legacy Apple policy has a floor of 60. Cap the first frame and refresh changes too.
    if (pace_adapt_enabled() && screen_hz > 0) return screen_hz / nvn_adaptive_divisor(screen_hz, g_pa_k, g_pa_screen_hz);
    return dm_pace_hz(screen_hz, 60);
}
static int g_hz = -1, g_display_mode, g_hz_auto;   // g_hz_auto：有窗口、没用 DM_PRESENT_HZ 钉住——帧率跟着窗口所在屏的刷新率取整除档（每帧重读，换屏即换） | g_hz_auto: has a window and not pinned by DM_PRESENT_HZ; the frame rate takes the evenly dividing tier of the refresh rate of the screen the window is on (re-read every frame, changes with the screen)
void nvn_present_config(int hz, int display_mode) { g_hz = hz; g_display_mode = display_mode; g_hz_auto = 0; }
// [pace-vote] The frame cap the player / the game chose (Hz; 0 = uncapped), not the tier the pacer runs at now (DM_PACE_ADAPT's adaptive tier
// is not a cap: 60 here): the ADPF target's period and the window's vote (perf_android.c, port-common/modules/pace-vote). [ETERNAL] own
// version (the module's reads DM_PRESENT_MAX_HZ, which Eternal does not have): DM_PRESENT_HZ pinned = that rate (0 = uncapped), eco 30, else 60;
// DM_VK_NATIVE=1 unpaced (DM_VK_NATIVE_PACE=0, the default; owner 26.11: no frame cap) = 0, so =1 keeps the marker vote and a 16.67 ms target.
// [fps-limit 3.12] ... unless the player set the gear's limit (host/hle_etr_vkn_pace.c etr_vkn_pace_limit_hz): then that limit (the ADPF target is
// its period; the vote 60 Hz for 30, the 90 Hz mode for 45 / 90 in perf_android.c).
int etr_vkn_pace_level(void) __attribute__((weak));
int etr_vkn_pace_limit_hz(void) __attribute__((weak));
double dm_pace_cap_hz(void) {
#ifdef DM_GAME_ETERNAL
    if (etr_vkn_mode() == 1 && !(etr_vkn_pace_level && etr_vkn_pace_level())) return etr_vkn_pace_limit_hz ? etr_vkn_pace_limit_hz() : 0;
#endif
    if (g_hz >= 0 && !g_hz_auto) return g_hz;
#ifdef __ANDROID__
    if (mtl_fps_target() == 30) return 30;
#endif
    return 60;
}
double front_display_refresh(char *name, size_t n);
static void present_cfg(const win_t *o) {
    if (g_hz >= 0) return;
    // 有窗口仍缺省 display 间隔模式；无窗口缺省 game 模式。环境变量可覆盖固定 60 Hz。
    // With a window the default is still display interval mode; without a window the default is game mode. Environment variables can override the fixed 60 Hz.
    int scr = mtl_display_hz();
    const char *e = getenv("DM_PRESENT_HZ"); g_hz = e ? atoi(e) : 60; g_hz_auto = !e && scr > 0;
    if (!g_hz) LOG("[nvn] 【警告】DM_PRESENT_HZ=0：不限帧率，帧节奏非真机，界面逻辑可能偏离（仅供性能剖析，不能用于判据 / 对拍）");
    // 剪口（有意偏离原版行为）：DM_PRESENT_INTERVAL=display 时不按游戏设的出图间隔，每个节拍出一帧，
    // 固定 60 帧硬底；逻辑 25 拍不变，且客户端按帧计数的界面逻辑不受影响——
    // 同存档同输入下两模式 UI 消息流逐条一致。证明（选角前）：r9 game / display 60 ×3 / display 120 ×2 共 6 组 uicmp 一致
    // （存档指示按时序竞态豁免），关键消息时刻差在 game 自身噪声带内；进局后的证明尚缺，待动作脚本覆盖
    // Cut (intentional deviation from the original game's behavior): with DM_PRESENT_INTERVAL=display the present interval set by the game is not followed and one frame is presented per display-link tick,
    // with a fixed hard floor of 60 fps; the logic stays at 25 ticks, and the client's frame-counted UI logic is unaffected -
    // with the same save and the same input, the UI message streams of the two modes match message by message. Proof (before character select): r9 game / display 60 ×3 / display 120 ×2, 6 groups in total, uicmp consistent
    // (the save indicator is exempted as a timing race), and the timing differences of key messages are within game mode's own noise band; proof after entering a run is still missing, pending action script coverage
    const char *m = getenv("DM_PRESENT_INTERVAL"); g_display_mode = m ? !strcmp(m, "display") : scr > 0;
    char name[128]; front_display_refresh(name, sizeof name);
    if (g_hz_auto) LOG("[nvn] 出图节拍 %.2f Hz，间隔模式 %s（游戏设的出图间隔 %d；屏幕 %s，刷新率 %.2f Hz，取整除的一档）", present_auto_hz(mtl_display_refresh()), g_display_mode ? "display（每节拍一帧，剪口）" : "game（原版语义）", o->interval,
        *name ? name : "主屏", mtl_display_refresh());
    else LOG("[nvn] 出图节拍 %d Hz，间隔模式 %s（游戏设的出图间隔 %d；%s）", g_hz, g_display_mode ? "display（每节拍一帧，剪口）" : "game（原版语义）", o->interval,
        e ? "DM_PRESENT_HZ 钉住" : "无窗口，固定 60 Hz");
}
// 自适应出图档（DM_PACE_ADAPT=1；鸿蒙缺省开）：跑不到 60 档时，原节拍器从不起作用，游戏帧的开始时刻跟着 GPU 栅栏忽早忽晚（实测 8 / 48 ms 交替），
// 游戏按墙钟推进动画，屏上就是「卡一下、快进一下」。这里按屏幕刷新率的整数分之一（120 Hz：60 / 40 / 30 / 24 / 20）选当前撑得住的最高一档，
// 让节拍器按这一档均匀放行游戏帧。撑不住的判据取整条流水线的瓶颈：max（游戏线程每帧 CPU 的均值，翻译线程真实每帧 CPU，GPU 每帧时间）。
// 降档：瓶颈超过本档周期 3% 立即降；升档：瓶颈低于上一档周期的 88%、连续 90 帧才升，避免来回跳。
// Adaptive present tier (DM_PACE_ADAPT=1; on by default on HarmonyOS): below the 60 tier the original pacer never engages, so game frame starts follow the GPU fences early
// or late (measured alternating 8 / 48 ms); the game advances animation by wall clock, so the screen shows "stall, then fast-forward". This picks, among integer fractions of
// the screen refresh (120 Hz: 60 / 40 / 30 / 24 / 20), the highest tier currently sustainable and lets the pacer release game frames evenly at it. "Sustainable" uses the
// whole pipeline's bottleneck: max(mean game-thread CPU per frame, actual translation-thread CPU per frame, GPU time per frame).
// Step down at once when the bottleneck exceeds this tier's period by 3%; step up only after 90 consecutive frames below 88% of the faster tier's period, to avoid flapping.
__attribute__((weak)) uint64_t dm_present_late_count(void) { return 0; } __attribute__((weak)) double xbg_recent_gpu_ms(void) { return -1; }   // 空的弱定义（不是弱声明）：苹果链接器要求弱引用链接时有定义；Vulkan 后端 / 鸿蒙平台层给强定义 | empty weak definitions (not declarations): Apple's linker needs a weak reference to resolve; the Vulkan backend / HarmonyOS platform give the strong ones
static void pace_adapt_tick(double screen_hz) {
    if (!pace_adapt_enabled() || screen_hz <= 0) return;
    // 游戏侧取本线程 CPU 时间（不含任何等待）：墙钟减节拍等待会把下游等待（合成器按时放帧 → 翻译线程等交换链 → 游戏等翻译）算进去，形成越降越慢的正反馈
    // Game side uses this thread's CPU time (no waits at all): wall clock minus pacing wait would count downstream waits (compositor releasing frames on time → translation waits for
    // the swapchain → game waits for translation), a positive feedback loop that keeps lowering the tier
    uint64_t now = now_ns(), cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); static uint64_t pcpu; g_pa_wait = 0;
    if (!g_pa_last || !pcpu || !cpu || cpu < pcpu) { g_pa_last = now; pcpu = cpu; return; }   // 差值前校验，避免无符号下溢 | Validate before unsigned subtraction
    double iv = (now - g_pa_last) / 1e6, busy = (cpu - pcpu) / 1e6; g_pa_last = now; pcpu = cpu;
    if (iv > 250) return;   // 读取画面 / 卡住的帧不计 | loading-screen / stuck frames are not counted
    g_pa_ema += (busy - g_pa_ema) / 16;
    // 同步翻译运行在游戏线程上，其CPU已含在游戏帧CPU里，不再作为另一条流水线重复统计。
    // Synchronous translation runs on the game thread and is already included in the game's frame CPU.
    double need = g_pa_ema, gm = xbg_recent_gpu_ms ? xbg_recent_gpu_ms() : -1, cm = atomic_load(&nvn_ps_xcpu_ms);   // [7.3б] (-1 while the HLE translates in place: it writes it only from its own thread)
    if (gm > need) need = gm; if (cm > need) need = cm;
    int kmin = nvn_adaptive_min_divisor(screen_hz), kmax = nvn_adaptive_max_divisor(screen_hz);
    g_pa_k = nvn_adaptive_divisor(screen_hz, g_pa_k, g_pa_screen_hz);   // 刷新率变了（LTPO）：保持周期不变 | refresh rate changed (LTPO): keep the period
    g_pa_screen_hz = screen_hz;
    double per = g_pa_k * 1000.0 / screen_hz;
    // 按「实际是否赶上上屏节拍」决定档位，不按负载时间：降到慢档后系统会降 GPU / CPU 频率，负载时间随之拉长（Mate90：GPU 15 → 28 ms），
    // 按负载判升档就永远回不去（DVFS 锁死）。降档：最近 60 帧里错过节拍 ≥ 6 帧；升档：稳定一段时间后试快一档，先放 20 帧让频率爬升，
    // 再看 60 帧，错过 ≥ 4 帧就退回且下次试升间隔翻倍（3 s 起，最多 60 s）。错过节拍由平台出图计数（dm_present_late_count），没有就按游戏帧间隔超出周期 25% 计。
    // Decide the tier by whether frames actually make their display slots, not by load times: after stepping down the system lowers GPU / CPU clocks and load times stretch
    // (Mate90: GPU 15 → 28 ms), so a load-based step-up never fires again (DVFS lock-in). Step down: >= 6 of the last 60 frames missed their slot; step up: after a stable period try
    // the faster tier, skip 20 frames while clocks ramp, then judge 60 frames; >= 4 misses reverts and doubles the next probe interval (from 3 s, at most 60 s). Misses come from the
    // platform present counter (dm_present_late_count); without it, a game frame interval 25% over the period counts as a miss.
    static unsigned wn, skip, misses_local; static int probing; static uint64_t late0, stable_since, backoff = 3000000000ull;
    uint64_t lc = dm_present_late_count ? dm_present_late_count() : 0;
    if (!dm_present_late_count && iv > per * 1.25) misses_local++;
    if (!stable_since) { stable_since = now; late0 = lc; }
    if (skip) { skip--; late0 = lc; wn = 0; misses_local = 0; return; }
    if (++wn < 60) return;
    unsigned misses = dm_present_late_count ? (unsigned)(lc - late0) : misses_local; wn = 0; late0 = lc; misses_local = 0;
    if (probing) {
        probing = 0; stable_since = now;
        if (misses >= 4 && g_pa_k < kmax) { g_pa_k++; backoff = backoff * 2 > 60000000000ull ? 60000000000ull : backoff * 2; LOG("[nvn] 出图档 试升失败，退回 %.1f FPS（60 帧错过 %u 帧；下次 %.0f s 后再试）", screen_hz / g_pa_k, misses, backoff / 1e9); }
        else { backoff = 3000000000ull; LOG("[nvn] 出图档 ↑ %.1f FPS 站稳（60 帧错过 %u 帧；游戏 %.1f / 翻译 %.1f / GPU %.1f ms）", screen_hz / g_pa_k, misses, g_pa_ema, cm, gm); }
    } else if (misses >= 6 && g_pa_k < kmax) { g_pa_k++; stable_since = now; LOG("[nvn] 出图档 ↓ %.1f FPS（60 帧错过 %u 帧；游戏 %.1f / 翻译 %.1f / GPU %.1f ms）", screen_hz / g_pa_k, misses, g_pa_ema, cm, gm); }
    else if (g_pa_k > kmin && now - stable_since > backoff) { g_pa_k--; probing = 1; skip = 20; LOG("[nvn] 出图档 试升 %.1f FPS", screen_hz / g_pa_k); }
    (void)need; (void)per;
}
static uint64_t present_period(const win_t *o) {
    present_cfg(o);
    int itv = g_display_mode ? 1 : o->interval > 0 ? o->interval : 1; double hz = g_hz_auto ? present_auto_hz(mtl_display_refresh()) : g_hz;
    return hz > 0 ? (uint64_t)(itv * 1e9 / hz) : 0;
}
// [ETERNAL route B pace 26.11] The pacing and statistics steps of nvnQueuePresentTexture as functions, so that DM_VK_NATIVE=1 (our own
// present, host/hle_etr_vkn_pace.c) runs the same ones. dm_nvn_pace_period: the period of the next present (DM_PRESENT_HZ / the screen's
// tier, DM_PRESENT_INTERVAL, the window's interval, eco 30 fps, the adaptive tier: tick = 1 once a present moves it on).
uint64_t dm_nvn_pace_period(const NVNwindow *w, int tick) { if (tick && g_hz_auto && !dm_detclock_enabled()) pace_adapt_tick(mtl_display_refresh()); return present_period((const win_t *)w); }
static void display_feed(uint64_t f, uint64_t slot, uint64_t period) {
    static uint64_t prev_slot; if (prev_slot && period) trow(f, "@display_ms", (slot - prev_slot) / 1e6); prev_slot = slot;   // 屏幕上相邻两帧的显示间隔（掉帧看这个） | display interval between two adjacent frames on screen (this is the one to look at for dropped frames)
}
// the presented times (s) of presents n-8 / n-9 (0 = no reading, a_ < 0 = dropped): @presented_ms, the ring tsummary reports, DM_NVN_UB,
// dm_perf_present (perf.txt, dm_3d_scale_feed)
static void presented_feed(uint64_t f, double a_, double b_) {
    if (a_ < 0) trow(f - 8, "@presented_ms", -1); else if (a_ > 0 && b_ > 0) trow(f - 8, "@presented_ms", (a_ - b_) * 1e3);
    nvn_ps_pres_iv[nvn_ps_presn++ % TWIN] = a_ < 0 ? -1 : (a_ > 0 && b_ > 0 ? (a_ - b_) * 1e3 : 0);
    { double iv_ = a_ < 0 ? -1 : (a_ > 0 && b_ > 0 ? (a_ - b_) * 1e3 : 0); mtl_ub_present(iv_); }   // 同进程交替测量（DM_NVN_UB）按相统计上屏间隔；没开时只是一次原子读 | same-process alternating measurement (DM_NVN_UB) tallies on-screen present intervals per phase; when off it is just one atomic read
    dm_perf_present(a_ < 0 ? -1 : (a_ > 0 && b_ > 0 ? (a_ - b_) * 1e3 : 0));   // 上屏间隔另存一圈，tsummary 每 300 帧报掉帧（M1 判据） | on-screen present intervals are also kept in a separate ring; tsummary reports dropped frames every 300 frames (M1 criterion)
    if (a_ > 0) trow(f - 8, "@pres_at_ms", a_ * 1e3 - g_t0_ns / 1e6);   // 上屏时刻（进程起点 ms；presentedTime 与 mach_absolute_time 同基） | on-screen present time (ms since process start; presentedTime shares a time base with mach_absolute_time)
}
// DM_VK_NATIVE=1: a present of our own driver (nvnQueuePresentTexture of the HLE does not run): the on-screen counter (fstat_present ->
// dm_frame_stats -> jni nativeFrameStats; gpu_ms: GPU time of a completed frame, < 0 = none), @display_ms, and with have the presented
// interval of the present 8 back (a_ / b_ as mtl_presented_time gives them). Call before dm_nvn_frame_mark (the frame number).
void dm_nvn_present_feed(uint64_t slot, uint64_t period, int have, double a_, double b_, double gpu_ms) {
    const uint64_t f = nvn_ps_frame;
    // [longframe-diag] [ETERNAL route B] DM_VK_NATIVE=1 never runs the HLE present's @frame_ms row: the same hook on our presents (the interval
    // between two feeds; period 0 = uncapped, judged against 60 fps as the header does)
    { static uint64_t lf_prev; const uint64_t lf_now = now_ns(); if (dm_lfd_on() && lf_prev) dm_lfd_frame(f, lf_now - lf_prev, period); lf_prev = lf_now;
      static int pcd; if (!pcd) { pcd = 1; void pc_note(const char *id, int applied, const char *fmt, ...); pc_note("longframe-diag", dm_lfd_on(), "%s (route B presents)", dm_lfd_why()); } }   // [pc]
    fstat_present();
    if (gpu_ms >= 0) nvn_ps_gpu_feed(gpu_ms);
    display_feed(f, slot, period);
    if (have && f >= 8) presented_feed(f, a_, b_);
}
// [ETERNAL route B 2.1] DM_VK_NATIVE=1 presents without nvnQueuePresentTexture of the HLE (host/hle_etr_vkn_frame.c): the frame boundary
// (frame counter, per-frame dumps; the host command segments are reclaimed by it) still moves on
void dm_nvn_frame_mark(void) { dump_frame(); }

// ---------- [7.3б 3.12] the doors of the HLE present (hle_nvn.c, nvn_present.h): the same steps it ran on this state before the move ----------
int nvn_ps_pace_adapt_enabled(void) { return pace_adapt_enabled(); }
void nvn_ps_rt_declare(nvn_rt_decl *d, uint64_t period_ns) { set_time_constraint(d, period_ns); }
void nvn_ps_rt_tick(nvn_rt_decl *d, uint64_t period_ns) { rt_comp_tick(d, period_ns); }
void nvn_ps_present_cfg(const void *win) { present_cfg((const win_t *)win); }
uint64_t nvn_ps_present_period(const void *win) { return present_period((const win_t *)win); }
void nvn_ps_trow(uint64_t f, const char *name, double v) { trow(f, name, v); }
int nvn_ps_frame_rec(void) { return frame_rec(); }
int nvn_ps_slow_on(void) { return slow_on(); }
void nvn_ps_slow_emit(uint64_t f) { slow_emit(f); }
void nvn_ps_fstat_present(void) { fstat_present(); }
void nvn_ps_gpu_feed(double gpu_ms) { g_hr[g_hn++ % HRN] = gpu_ms; g_fs_gsum += gpu_ms; g_fs_gn++; }
void nvn_ps_display_feed(uint64_t f, uint64_t slot, uint64_t period) { display_feed(f, slot, period); }
void nvn_ps_presented_feed(uint64_t f, double a_, double b_) { presented_feed(f, a_, b_); }
// [longframe-diag] the HLE present's hook (its frame: the interval between two presents), one sampler for both paths
void nvn_ps_longframe(uint64_t f, uint64_t frame_ns, uint64_t period) {
    if (dm_lfd_on()) dm_lfd_frame(f, frame_ns, period);   // a frame >= DM_LONGFRAME_X (2) x the period: the sampler logs its top 3 threads
    static int pcd; if (!pcd) { pcd = 1; void pc_note(const char *id, int applied, const char *fmt, ...); pc_note("longframe-diag", dm_lfd_on(), "%s", dm_lfd_why()); }   // [pc]
}
