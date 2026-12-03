// NVN 接口层：接管 main 导入的 nvnBootstrapLoader，sdk 里的 NVN 驱动整块不执行。
// 523 个 NVN 名字一律返回计数跳板（nvn_thunks.S），跳板再转到这里的实现：
//   · 有语义的（设备 / 内存池 / 贴图与采样器 / 队列 / 窗口 / 同步 / 事件 / 命令缓冲内存）按 NVN 语义实现，对象是真的；
//   · 只改 GPU 状态、没有 CPU 可见结果的（状态对象、绑定、绘制、清除…）录成命令，提交时回放；
//   · 其余（main 只加载不调用的 307 个 + 头文件无原型的）接 nvn_unimpl_entry：被调到即报红打印名字。
// GPU 地址 = CPU 地址（内存池用游戏给的真内存，同时建成零拷贝 MTLBuffer）。命令录进游戏给的命令内存，提交时回放成
// Metal 命令缓冲（nvn_mtl.m）：缓冲拷贝 / uniform 更新走 blit（GPU 时序），事件写值 / 计数器在 GPU 完成后写；
// 同步对象 = 提交栅栏值，等待只在 GPU 完成后放行。
// 每个实现都按 nvn_protos.h 的原型做编译期签名检查（NVNboolean 参数按 uint32_t 收、只看低 8 位）。
// 环境开关：DM_NVN_FRAMES=N 前 N 帧逐帧打印调用表（默认 3）；DM_NVN_TSV=路径 每帧调用表与计时写 TSV（DM_NVN_TSV_CALLS=0 只写计时）；DM_SLOWFRAME=1 只把掉帧的逐帧分项写进日志；DM_NVN_LOG=1 记对象创建。
// Portions ported from nxnative (https://github.com/seedds/nxnative) dm/gfx/nvn/hle_nvn.c (DM_GAME_DOOM block: swizzle / depth-stencil mode /
// reduction state, QueueAcquireTexture, FenceSync, ClearBuffer, command-memory getters), Copyright (c) 2026 seedds, MIT License.
// NVN interface layer: takes over the nvnBootstrapLoader imported by main; the NVN driver in sdk is not executed at all.
// All 523 NVN names return counting thunks (nvn_thunks.S), and the thunks forward to the implementations here:
//   - those with semantics (device / memory pools / textures and samplers / queue / window / sync / events / command buffer memory) are implemented per NVN semantics, and the objects are real;
//   - those that only change GPU state and have no CPU-visible result (state objects, bindings, draws, clears...) are recorded as commands and replayed at submit;
//   - the rest (the 307 that main only loads but never calls + those without a prototype in the header) go to nvn_unimpl_entry: reports a failure and prints the name when called.
// GPU address = CPU address (memory pools use the real memory given by the game, also built as zero-copy MTLBuffer). Commands are recorded into the command memory given by the game and replayed at submit into a
// Metal command buffer (nvn_mtl.m): buffer copies / uniform updates go through blit (GPU ordering), event value writes / counters are written after the GPU completes;
// sync object = submit fence value, and waits are released only after the GPU completes.
// Every implementation gets a compile-time signature check against the prototypes in nvn_protos.h (NVNboolean parameters are received as uint32_t, only the low 8 bits are looked at).
// Environment switches: DM_NVN_FRAMES=N prints the call table per frame for the first N frames (default 3); DM_NVN_TSV=path writes the per-frame call table and timing to a TSV (DM_NVN_TSV_CALLS=0 writes timing only); DM_SLOWFRAME=1 writes only the per-frame breakdown of dropped frames to the log; DM_NVN_LOG=1 logs object creation.
#include "../../host/hle.h"
#include "nvn_protos.h"
#include "nvn_pool_flags_registry.h"
#include "nvn_count.h"
#include "nvn_tex.h"
#include "../xtrace.h"
#include "nvn_mtl.h"
#include "nvn_pace.h"
#include "nvn_adaptive_pace.h"
#include "../../host/front.h"
#include "nvn_dirty.h"
#include "nvn_present.h"   // [7.3б] the present service (nvn_present.c)
#include "../tex/nvn_deswizzle.h"
#include "../../host/dm_cpu.h"   // [DOOM] LSE or ARMv8.0 thunks (GitHub issue #10)
#ifdef DM_GAME_DOOM
#include "../vulkan/engine/xbg_draw_plan.h"   // xbg_draw_call record (OP_X_DRAW_CALL)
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
#include <assert.h>
#include <stdatomic.h>
#ifdef __ANDROID__
#include <sched.h>
int sched_getcpu(void);   // [ETERNAL][measure] bionic declares it only under _GNU_SOURCE (translation thread core histogram)
#endif
#include <sys/mman.h>
#include <sys/stat.h>

// ---------- 槽表、跳板、未实现桩 ----------
// ---------- Slot table, thunks, unimplemented stubs ----------
typedef struct { _Atomic uint64_t cnt; void *fn; } nvn_slot_t;
nvn_slot_t nvn_slot[NVN_NFUNC];                 // 跳板按 i*16 访问，布局不可改 | The thunk accesses it by i*16; the layout must not change
_Static_assert(sizeof(nvn_slot_t) == 16, "跳板按 16 字节步长寻址");
extern void *nvn_thunk[NVN_NFUNC];
// [DOOM] The same thunks without LSE (plain counter) for ARMv8.0 cores; nvn_lookup picks the table (dm_cpu_lse(), host/dm_cpu.h)
extern void *nvn_thunk_v80[NVN_NFUNC];
extern const char *nvn_names[NVN_NFUNC];
extern void nvn_unimpl_entry(void);
extern void nvn_prof_entry(void);
extern void nvn_prof_entry_v80(void);    // [DOOM] DM_NVN_PROF wrapper with an LL/SC add instead of stadd (nvn_entry.S)
void *nvn_real[NVN_NFUNC];               // DM_NVN_PROF：计时包装调用的真实现 | DM_NVN_PROF: the real implementation called by the timing wrapper
_Atomic uint64_t nvn_prof_ticks[NVN_NFUNC]; // DM_NVN_PROF：各函数累计耗时（cntvct 计数） | DM_NVN_PROF: cumulative time of each function (cntvct counts)
static uint8_t g_unimpl_seen[NVN_NFUNC];

#ifdef DM_GAME_ETERNAL
void nvn_trace_entry(void);
#define NVN_TRACE_N 64
static struct { uint32_t i, tid; uint64_t a, b, c, ra; } g_trace[NVN_TRACE_N]; static _Atomic uint32_t g_trace_at;
void nvn_bigstack_entry(void);
void *nvn_real_big[NVN_NFUNC];
// [7.3б 3.12] a guest thread's host stack (nvn_bigstack_adopt / _owned / _on / _top: 1.1's registry, the big-stack thunk nvn_entry.S): nvn_host.c
// [1.1b 27.11] calls that went through the counting thunks so far (at DM_VK_NATIVE_DIRECT=1: only the entries the game did not get as
// our functions), the most called one and its count (host/hle_etr_vkn_direct.c census)
uint64_t nvn_thunk_calls(const char **top, uint64_t *top_n);
uint64_t nvn_thunk_calls(const char **top, uint64_t *top_n) {
    uint64_t t = 0, m = 0; const char *nm = NULL;
    for (unsigned i = 0; i < NVN_NFUNC; i++) { const uint64_t c = atomic_load_explicit(&nvn_slot[i].cnt, memory_order_relaxed); t += c; if (c > m) { m = c; nm = nvn_names[i]; } }
    if (top) *top = nm;
    if (top_n) *top_n = m;
    return t;
}
void nvn_trace_c(uint64_t i, uint64_t a, uint64_t b, uint64_t c, uint64_t ra) {
    uint32_t k = atomic_fetch_add(&g_trace_at, 1) % NVN_TRACE_N;
    g_trace[k].i = (uint32_t)i; g_trace[k].tid = (uint32_t)gettid(); g_trace[k].a = a; g_trace[k].b = b; g_trace[k].c = c; g_trace[k].ra = ra;
}
void dm_nvn_trace_dump(void) {   // crash handler: no locks, no allocation
    uint32_t end = atomic_load(&g_trace_at), n = end < NVN_TRACE_N ? end : NVN_TRACE_N;
    for (uint32_t j = end - n; j != end; j++) {
        uint32_t k = j % NVN_TRACE_N; module_t *m = module_of((void *)(uintptr_t)g_trace[k].ra);
        fprintf(stderr, "[dm] nvn trace %u tid %u %s(%#llx, %#llx, %#llx) from %s+%#llx\n", j, g_trace[k].tid, g_trace[k].i < NVN_NFUNC ? nvn_names[g_trace[k].i] : "?",
                (unsigned long long)g_trace[k].a, (unsigned long long)g_trace[k].b, (unsigned long long)g_trace[k].c, m ? m->name : "?",
                (unsigned long long)(m ? g_trace[k].ra - (uint64_t)(uintptr_t)m->base : g_trace[k].ra));
    }
}
#endif
uint64_t nvn_unimpl_c(nvn_slot_t *slot, uint64_t x0, uint64_t x1, uint64_t x2) {
    unsigned i = (unsigned)(slot - nvn_slot);
    if (!g_unimpl_seen[i]++) LOG("【红】NVN 未实现被调用：%s (x0=%#llx x1=%#llx x2=%#llx)", nvn_names[i], x0, x1, x2);
    return 0;
}

typedef struct { const char *name; void *fn; } nvn_impl;
#define NVN(name, ret, ...)                                                                       \
    static ret h_##name(__VA_ARGS__);                                                             \
    static const NVNT_##name chk_##name __attribute__((unused)) = h_##name;                       \
    DM_SECT(swnvn) static const nvn_impl e_##name = {#name, (void *)h_##name}; \
    static ret h_##name(__VA_ARGS__)
// 无原型的新版接口：不做签名检查
// Newer interfaces without prototypes: no signature check
#define NVN_NOPROTO(name, ret, ...)                                                               \
    static ret h_##name(__VA_ARGS__);                                                             \
    DM_SECT(swnvn) static const nvn_impl e_##name = {#name, (void *)h_##name}; \
    static ret h_##name(__VA_ARGS__)

static int g_log;
uint64_t nvn_new_serial(void);   // nvn_host.c (7.3б)
static unsigned g_nsem;                          // 语义实现个数（nvn_init_slots 填） | Number of semantic implementations (filled by nvn_init_slots)
#define OLOG(...) do { if (g_log) LOG("[nvn] " __VA_ARGS__); } while (0)

static void nvn_init_slots(void) {
    static int done; if (done) return; done = 1;
    g_log = getenv("DM_NVN_LOG") != NULL;
    unsigned long sz; const nvn_impl *im;
    DM_SECT_GET(swnvn, const nvn_impl, im, sz);
    unsigned nim = im ? (unsigned)(sz / sizeof *im) : 0, hit = 0;
    for (unsigned i = 0; i < NVN_NFUNC; i++) nvn_slot[i].fn = (void *)nvn_unimpl_entry;
    for (unsigned k = 0; k < nim; k++) {
        unsigned i = 0;
        while (i < NVN_NFUNC && strcmp(nvn_names[i], im[k].name)) i++;
        if (i == NVN_NFUNC) die("NVN 实现 %s 不在 main 的名字表里", im[k].name);
        nvn_slot[i].fn = im[k].fn; hit++;
    }
    g_nsem = hit;
}

#ifdef DM_GAME_DOOM
// DM_NVN_COUNT=1 (bring-up): every 10 s log the NVN functions called most since the last report, independent of
// presents, so a loop that never reaches nvnQueuePresentTexture can be identified.
static void *nvn_count_thread(void *arg) {
    (void)arg; static uint64_t last[NVN_NFUNC], prev[NVN_NFUNC];
    for (;;) {
        sleep(10);
        unsigned top[12] = {0}; uint64_t d[NVN_NFUNC];
        for (unsigned i = 0; i < NVN_NFUNC; i++) { uint64_t c = atomic_load(&nvn_slot[i].cnt); d[i] = c - last[i]; last[i] = c; }
        char line[1200]; int n = snprintf(line, sizeof line, "[nvn] calls/10s:");
        for (int k = 0; k < 12; k++) {
            unsigned best = 0; uint64_t bv = 0;
            for (unsigned i = 0; i < NVN_NFUNC; i++) if (d[i] > bv) { bv = d[i]; best = i; }
            if (!bv) break;
            top[k] = best; d[best] = 0;
            n += snprintf(line + n, sizeof line - (size_t)n, " %s=%llu", nvn_names[best] + 3, (unsigned long long)bv);
            if (n >= (int)sizeof line) break;
        }
        (void)top; LOG("%s", line);
        // [DOOM] texture / copy / compute / barrier traffic of the same window, however rare (virtual texturing page uploads,
        // page table updates, feedback readback): every such function called in the window
        n = snprintf(line, sizeof line, "[nvn] tex/copy/compute/10s:");
        for (unsigned i = 0; i < NVN_NFUNC && n < (int)sizeof line - 64; i++) {
            const char *nm = nvn_names[i]; uint64_t c = atomic_load(&nvn_slot[i].cnt) - prev[i]; prev[i] += c;
            if (c && (strstr(nm, "Copy") || strstr(nm, "Texels") || strstr(nm, "Dispatch") || strstr(nm, "Barrier") || strstr(nm, "Invalidate")
                      || strstr(nm, "Downsample") || strstr(nm, "Resolve") || strstr(nm, "Discard") || strstr(nm, "ClearTexture") || strstr(nm, "MemoryPoolFlush")))
                n += snprintf(line + n, sizeof line - (size_t)n, " %s=%llu", nm + 3, (unsigned long long)c);
        }
        LOG("%s", line);
        n = snprintf(line, sizeof line, "[nvn] totals:");
        for (unsigned i = 0; i < NVN_NFUNC && n < (int)sizeof line - 64; i++) {
            const char *nm = nvn_names[i]; uint64_t c = atomic_load(&nvn_slot[i].cnt);
            if (c && (strstr(nm, "Sync") || strstr(nm, "Acquire") || strstr(nm, "Present") || strstr(nm, "Submit") || strstr(nm, "Flush") || strstr(nm, "Finish")))
                n += snprintf(line + n, sizeof line - (size_t)n, " %s=%llu", nm + 3, (unsigned long long)c);
        }
        LOG("%s", line);
    }
    return NULL;
}
static void nvn_count_start(void) {
    static int started; if (started || !getenv("DM_NVN_COUNT")) return; started = 1;
    pthread_t t; if (!pthread_create(&t, NULL, nvn_count_thread, NULL)) pthread_detach(t);
}
#endif

#ifdef DM_GAME_ETERNAL
// [ETERNAL] NVN entry points newer than DOOM (2016)'s SDK 6.4 (tiled-cache "subtile" control, checkpoints, view offsets). Signatures
// guessed from the names; each logs its first calls so a wrong guess shows up. Not in the generated thunk table (names.txt).
static uint64_t et_nvn_log(const char *f, uint64_t a, uint64_t b, uint64_t c) {
    static _Atomic int n; if (atomic_fetch_add(&n, 1) < 64) LOG("[nvn] %s(%#llx, %#llx, %#llx) -> 0 (Eternal stub)", f, (unsigned long long)a, (unsigned long long)b, (unsigned long long)c);
    return 0;
}
static uint64_t et_ProgramGetSubtileSize(uint64_t a, uint64_t b, uint64_t c) { return et_nvn_log("nvnProgramGetSubtileSize", a, b, c); }
static uint64_t et_TextureBuilderGetViewOffset(uint64_t a, uint64_t b, uint64_t c) { return et_nvn_log("nvnTextureBuilderGetViewOffset", a, b, c); }
static uint64_t et_CommandBufferOverrideSubtileSize(uint64_t a, uint64_t b, uint64_t c) { return et_nvn_log("nvnCommandBufferOverrideSubtileSize", a, b, c); }
static uint64_t et_DeviceSetAutomaticCheckpointsMask(uint64_t a, uint64_t b, uint64_t c) { return et_nvn_log("nvnDeviceSetAutomaticCheckpointsMask", a, b, c); }
static const struct { const char *name; void *fn; } k_et_nvn[] = {
    {"nvnProgramGetSubtileSize", (void *)et_ProgramGetSubtileSize}, {"nvnTextureBuilderGetViewOffset", (void *)et_TextureBuilderGetViewOffset},
    {"nvnCommandBufferOverrideSubtileSize", (void *)et_CommandBufferOverrideSubtileSize}, {"nvnDeviceSetAutomaticCheckpointsMask", (void *)et_DeviceSetAutomaticCheckpointsMask},
};
#endif
#ifdef DM_GAME_ETERNAL
// [ETERNAL route B] (host/hle_etr_vkn.c) the pointer that holds entry i's implementation under the wrappers nvn_lookup puts on the
// slots (big stack, then trace / prof): where route B's native function for the entry goes.
#include "../../host/hle_etr_vkn.h"
static void **nvn_impl_slot(unsigned i) {
    void **p = &nvn_slot[i].fn;
    if (*p == (void *)nvn_bigstack_entry) p = &nvn_real_big[i];
    if (*p == (void *)nvn_trace_entry || *p == (void *)nvn_prof_entry) p = &nvn_real[i];
    return p;
}
#endif
#ifdef DM_GAME_ETERNAL
int etr_vkn_direct_calls(void) __attribute__((weak));   // [1.1 27.11] host/hle_etr_vkn_direct.c
void *etr_vkn_direct_entry(unsigned i, const char *name, void **impl) __attribute__((weak));
// [ETERNAL route B 7.3 3.12] DM_VK_NATIVE=1 + DM_VK_NATIVE_NVNDIRECT bit 1 (host/hle_etr_vkn_nvnd.c): route B answers the game's loader
// itself (NULL = off: the HLE below); for the names it has no function of its own it asks the HLE through dm_nvn_lookup_hle
void *etr_vkn_nvnd_lookup(const char *name) __attribute__((weak));
static void *nvn_lookup_hle(const char *name);
void *dm_nvn_lookup_hle(const char *name);
void *dm_nvn_lookup_hle(const char *name) { return nvn_lookup_hle(name); }
#endif
static void *nvn_lookup(const char *name) {
#ifdef DM_GAME_ETERNAL
    { void *r = etr_vkn_nvnd_lookup ? etr_vkn_nvnd_lookup(name) : NULL; if (r) return r; }
    return nvn_lookup_hle(name);
}
static void *nvn_lookup_hle(const char *name) {
#endif
    nvn_init_slots();
#ifdef DM_GAME_ETERNAL
    const int direct = etr_vkn_direct_calls && etr_vkn_direct_calls();   // [1.1] DM_VK_NATIVE_DIRECT=1 at DM_VK_NATIVE=1 (decided at boot)
    { static int traced; if (!traced) { traced = 1;
    // [ETERNAL] DM_NVN_TRACE=1: implemented functions get the trace wrapper; the last calls are printed on a crash (dm_nvn_trace_dump)
    if (getenv("DM_NVN_TRACE") && !getenv("DM_NVN_PROF"))
        for (unsigned i = 0; i < NVN_NFUNC; i++)
            if (nvn_slot[i].fn != (void *)nvn_unimpl_entry) { nvn_real[i] = nvn_slot[i].fn; nvn_slot[i].fn = (void *)nvn_trace_entry; }
    // big host stack for every implemented NVN call (DM_NVN_BIGSTACK=0 turns it off)
    // [1.1] not with DM_VK_NATIVE_DIRECT=1: every guest thread runs on its own host stack already, the game gets our functions
    { const char *e = getenv("DM_NVN_BIGSTACK"); if (!(e && *e == '0') && !direct)
        for (unsigned i = 0; i < NVN_NFUNC; i++)
            if (nvn_slot[i].fn != (void *)nvn_unimpl_entry) { nvn_real_big[i] = nvn_slot[i].fn; nvn_slot[i].fn = (void *)nvn_bigstack_entry; } }
    } }
#endif
#ifdef DM_GAME_DOOM
    nvn_count_start();
#endif
    // [DOOM] LSE phones get the same thunk addresses as before; ARMv8.0 cores (no HWCAP_ATOMICS) the stadd-free set
    // [relmods 3.12, port-common lse-select manual merge] Eternal: the table is chosen here, after the trace / big-stack wrapping above
    // (both thunk sets jump through the same slots) and before route B's direct entries and k_et_nvn below
    void *const *tab = dm_cpu_lse() ? nvn_thunk : nvn_thunk_v80;
    { static int said; if (!said++) LOG("[nvn] thunks: %s", tab == nvn_thunk ? "LSE stadd (ARMv8.1+)" : "ARMv8.0 (no LSE: plain counter)"); }
    { void pc_note(const char *, int, const char *, ...); pc_note("lse-select", tab != nvn_thunk, "%s", tab == nvn_thunk ? "CPU has LSE: the LSE code runs unchanged" : dm_cpu_hw_lse() ? "ARMv8.0 thunks / entry / stubs, forced by DM_CPU_NOLSE" : "no LSE: ARMv8.0 thunks / entry / stubs; APP-04"); }   // [pc]
    for (unsigned i = 0; i < NVN_NFUNC; i++)
        if (!strcmp(nvn_names[i], name)) {
#ifdef DM_GAME_ETERNAL
            if (etr_vkn_mode()) { void **p = nvn_impl_slot(i); etr_vkn_nvn_resolved(i, name, p, *p != (void *)nvn_unimpl_entry);   // route B (DM_VK_NATIVE != 0 only)
                // [1.1] the game's table cell gets the function itself (a native entry of route B, as its slot holds it now); never an
                // entry that needs the thunk's x16 (red stub, timing / trace / big-stack wrappers)
                if (direct && etr_vkn_direct_entry && *p != (void *)nvn_unimpl_entry && *p != (void *)nvn_prof_entry && *p != (void *)nvn_prof_entry_v80 && *p != (void *)nvn_trace_entry
                    && *p != (void *)nvn_bigstack_entry) { void *d = etr_vkn_direct_entry(i, name, p); if (d) return d; } }
#endif
            return tab[i];
        }
#ifdef DM_GAME_ETERNAL
    for (unsigned i = 0; name && i < sizeof k_et_nvn / sizeof k_et_nvn[0]; i++) if (!strcmp(k_et_nvn[i].name, name)) return k_et_nvn[i].fn;
#endif
    LOG("【红】NVN 取址未知名字：%s", name ? name : "(null)");
    return NULL;
}

// nvnBootstrapLoader 由 main 导入（sdk 定义）；强制接管后 sdk 的 NVN 驱动不再被引用
// nvnBootstrapLoader is imported by main (defined in sdk); after it is forcibly taken over, the NVN driver in sdk is no longer referenced
HLE_FORCE("nvnBootstrapLoader", "NVN 图形接口整块换成宿主空设备（后续 Metal），sdk 的 NVN 驱动不执行",
          void *, h_nvnBootstrapLoader, const char *name) { return nvn_lookup(name); }

// ---------- 布尔参数：Switch 调用方不扩展，只看低 8 位 ----------
// ---------- Boolean parameters: Switch callers do not extend them, only look at the low 8 bits ----------
#define B(x) ((x) & 0xff)

#include "nvn_obj.h"

// ---------- 设备 ----------
// ---------- Device ----------
NVN(nvnDeviceBuilderSetDefaults, void, NVNdeviceBuilder *b) { memset(b, 0, sizeof(dev_builder_t)); }
NVN(nvnDeviceBuilderSetFlags, void, NVNdeviceBuilder *b, int f) { ((dev_builder_t *)b)->flags = f; }
NVN(nvnDeviceInitialize, NVNboolean, NVNdevice *d, const NVNdeviceBuilder *b) {
    dev_t_ *o = (dev_t_ *)d; memset(o, 0, sizeof *o);
    o->magic = MAGIC('D', 'E', 'V', 0); o->flags = ((const dev_builder_t *)b)->flags;
    OLOG("DeviceInitialize %p flags=%#x", (void *)d, o->flags);
    return 1;
}
NVN(nvnDeviceFinalize, void, NVNdevice *d) { ((dev_t_ *)d)->magic = 0; }
NVN(nvnDeviceGetProcAddress, PFNNVNGENERICFUNCPTRPROC, const NVNdevice *d, const char *name) {
    (void)d; return (PFNNVNGENERICFUNCPTRPROC)nvn_lookup(name);
}

// 设备属性：Tegra X1 实测值（nnheaders nvn_DeviceConstantsNX.h，在 SMO 上逐项调 nvnDeviceGetInteger 得到）
// Device properties: values measured on Tegra X1 (nnheaders nvn_DeviceConstantsNX.h, obtained by calling nvnDeviceGetInteger item by item on SMO)
static const int g_devinfo[] = {
    [0x00] = 53, [0x01] = 311,   // API 版本：游戏读了不比较（main 0x173cbd8），此值未核 | API version: the game reads it without comparing (main 0x173cbd8); this value is unverified
    [0x02] = 14, [0x03] = 65536, [0x04] = 256, [0x05] = 8, [0x06] = 16, [0x07] = 4, [0x08] = 16, [0x09] = 32,
    [0x0A] = 16, [0x0B] = 4, [0x0C] = 4, [0x0D] = 4, [0x0E] = 16, [0x0F] = 32, [0x10] = 32, [0x11] = 256, [0x12] = 256,
    [0x13] = 4, [0x14] = 8, [0x15] = 512, [0x16] = 256, [0x17] = 2, [0x18] = 256, [0x19] = 4096, [0x1A] = 131072,
    [0x1B] = 16, [0x1C] = 1536, [0x1D] = 1024, [0x1E] = 64, [0x1F] = 1536, [0x20] = 65535, [0x21] = 65535, [0x22] = 65535,
    [0x23] = 8, [0x24] = 1048576, [0x25] = 4096, [0x26] = 16, [0x27] = 4096, [0x28] = 1, [0x29] = 1, [0x2A] = 1,
    [0x2B] = 262144, [0x2C] = 15, [0x2D] = 2048, [0x2E] = 1, [0x2F] = 1, [0x30] = 14, [0x31] = 5, [0x32] = 1, [0x33] = 8,
    [0x34] = 8, [0x35] = 4, [0x36] = 32, [0x37] = 128, [0x38] = 32, [0x39] = 128, [0x3A] = 65536, [0x3B] = 1, [0x3C] = 4,
    [0x3D] = 16384, [0x3E] = 134217728, [0x3F] = 2048, [0x40] = 16384, [0x41] = 16384, [0x42] = 1, [0x43] = 1, [0x44] = 1,
    [0x45] = 1, [0x46] = 5, [0x47] = 1, [0x48] = 1, [0x49] = 1, [0x4A] = 1, [0x4B] = 1, [0x4C] = 1, [0x4D] = 16,
    [0x4E] = 1024, [0x4F] = 32, [0x50] = 4096, [0x51] = 65536, [0x52] = 65536, [0x53] = 256, [0x54] = 16384,
    [0x55] = 262144, [0x56] = 4096, [0x57] = 1, [0x58] = 4, [0x59] = 2, [0x5A] = 0, [0x5B] = 4096, [0x5C] = 16384,
    [0x5D] = 4096, [0x5E] = 128, [0x5F] = 4096,
};
NVN(nvnDeviceGetInteger, void, const NVNdevice *d, NVNdeviceInfo what, int *out) {
    (void)d;
    unsigned w = (unsigned)what;
    // 0x5F 分离采样器绑定数、0x60/0x61 在 SMO 实测表里没有：0x5F 按采样器池上限给 4096 未核，0x60/0x61 报红给 0
    // 0x5F separate sampler binding count and 0x60/0x61 are not in the table measured on SMO: 0x5F is given 4096 per the sampler pool limit, unverified; 0x60/0x61 report a failure and return 0
    if (w >= sizeof g_devinfo / sizeof *g_devinfo) { LOG("【红】nvnDeviceGetInteger 未知项 %#x，给 0", w); *out = 0; return; }
    *out = g_devinfo[w];
    OLOG("DeviceGetInteger %#x -> %d", w, *out);
}
NVN(nvnDeviceGetImageHandle, NVNimageHandle, const NVNdevice *d, int id) { (void)d; return (NVNimageHandle)id; }
// 分离贴图 / 采样器句柄：值 = 描述符号（采样器号放 20 位以上，与组合句柄的位布局一致）
// Separate texture / sampler handles: value = descriptor index (the sampler index goes in bit 20 and above, consistent with the bit layout of combined handles)
NVN(nvnDeviceGetSeparateTextureHandle, NVNseparateTextureHandle, const NVNdevice *d, int id) { (void)d; return (NVNseparateTextureHandle){(uint64_t)id}; }
NVN(nvnDeviceGetSeparateSamplerHandle, NVNseparateSamplerHandle, const NVNdevice *d, int id) { (void)d; return (NVNseparateSamplerHandle){(uint64_t)id << 20}; }
NVN(nvnDeviceInstallDebugCallback, void, NVNdevice *d, const PFNNVNDEBUGCALLBACKPROC cb, void *data, uint32_t enable) {
    dev_t_ *o = (dev_t_ *)d; o->dbg_cb = B(enable) ? (void *)cb : NULL; o->dbg_data = data;
}
// The window origin / depth mode the game chose (nvn_host.c since 7.3б: route B sets them too)
extern int dm_nvn_window_origin, dm_nvn_queue_origin, dm_nvn_depth_mode;
NVN(nvnDeviceSetWindowOriginMode, void, NVNdevice *d, NVNwindowOriginMode m) { ((dev_t_ *)d)->origin = m; dm_nvn_window_origin = (int)m; LOG("[nvn] 窗口原点 %s", m ? "左上（同 D3D / Metal）" : "左下（GL）"); }
NVN(nvnDeviceSetDepthMode, void, NVNdevice *d, NVNdepthMode m) { ((dev_t_ *)d)->depth_mode = m; dm_nvn_depth_mode = (int)m; LOG("[nvn] 深度模式 %s", m ? "近=0（同 D3D / Metal）" : "近=-w（GL）"); }
NVN(nvnDeviceFinalizeCommandHandle, void, NVNdevice *d, NVNcommandHandle h) { (void)d; (void)h; }

// ---------- 内存池 ----------
// ---------- Memory pools ----------
NVN(nvnMemoryPoolBuilderSetDefaults, void, NVNmemoryPoolBuilder *b) { memset(b, 0, sizeof(pool_builder_t)); }
NVN(nvnMemoryPoolBuilderSetDevice, void, NVNmemoryPoolBuilder *b, NVNdevice *d) { ((pool_builder_t *)b)->dev = d; }
NVN(nvnMemoryPoolBuilderSetStorage, void, NVNmemoryPoolBuilder *b, void *m, size_t n) { ((pool_builder_t *)b)->mem = m; ((pool_builder_t *)b)->size = n; }
NVN(nvnMemoryPoolBuilderSetFlags, void, NVNmemoryPoolBuilder *b, int f) { ((pool_builder_t *)b)->flags = f; }
// 池标志表：图形后端可查询一段客体内存所在池的标志（Vulkan 引擎据 CPU_NO_ACCESS 省掉被更新的 GPU 结果覆盖的存储写回）。
// 建池、销池在客体线程，查询在渲染线程；用互斥量（不在信号处理里用）。按池对象删除，重叠alias不证明CPU_NO_ACCESS。
// 表满或非法范围后全表持续返回未知，避免未登记的可读alias被忽略。
// Pool flags: a graphics backend may ask for the flags of the pool that holds a guest range (the Vulkan engine drops storage
// writebacks into CPU_NO_ACCESS pools that newer GPU results supersede). Pools are created and destroyed on guest threads
// and queried from the render thread, so use a mutex (never in signal context). Remove by pool identity; overlapping aliases cannot prove CPU_NO_ACCESS.
// A full table or invalid range makes all later queries unknown, so an untracked CPU-readable alias cannot be ignored.
static nvn_pool_flags_registry g_pool_flags;
static pthread_mutex_t g_pool_flags_mu = PTHREAD_MUTEX_INITIALIZER;
static void pool_flags_add(const void *owner,const void *mem, uint64_t size, int flags) {
    pthread_mutex_lock(&g_pool_flags_mu);
    nvn_pool_flags_registry_add(&g_pool_flags,owner,mem,size,flags);
    pthread_mutex_unlock(&g_pool_flags_mu);
}
static void pool_flags_del(const void *owner) {
    pthread_mutex_lock(&g_pool_flags_mu);
    nvn_pool_flags_registry_del(&g_pool_flags,owner);
    pthread_mutex_unlock(&g_pool_flags_mu);
}
// [addr, addr+len) 所在池的标志；不在任何登记的池里 → -1
// Flags of the pool holding [addr, addr+len); -1 when no registered pool holds it
int nvn_pool_flags(const void *addr, size_t len) {
    pthread_mutex_lock(&g_pool_flags_mu);
    int f=nvn_pool_flags_registry_get(&g_pool_flags,addr,len);
    pthread_mutex_unlock(&g_pool_flags_mu);
    return f;
}
void xbg_zc_pool_map(const void *owner, void *p, size_t n);
void xbg_zc_pool_unmap(const void *owner, void *p, size_t n);
#ifdef DM_GAME_ETERNAL
// [ETERNAL] sparse pools (gfx/nvn/nvn_sparse.c since 7.3б): op 0 a virtual pool's host range, 1 a physical pool's shared pages, 2 / 3 their finalize
int nvn_sparse_pool(void *pool, int op);
uint8_t *nvn_vpool_host(const void *pool, int64_t off, uint64_t n);
NVNboolean nvn_sparse_mapv(NVNmemoryPool *p, int n, const NVNmappingRequest *rq);
#endif
NVN(nvnMemoryPoolInitialize, NVNboolean, NVNmemoryPool *p, const NVNmemoryPoolBuilder *b) {
    const pool_builder_t *s = (const pool_builder_t *)b; pool_t *o = (pool_t *)p;
    o->magic = MAGIC('P', 'O', 'O', 'L'); o->flags = s->flags; o->mem = s->mem; o->size = s->size;
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] virtual pool: an address range of its own (registers itself); physical pool: shared memory, so MapVirtual can alias
    // its pages into virtual ranges. Physical pools have no GPU address of their own: no zero-copy mapping (it would replace the
    // shared pages the aliases point at). See the sparse pools at nvnMemoryPoolMapVirtual.
    o->vp = NULL;
    if (!o->mem && (o->flags & NVN_MEMORY_POOL_FLAGS_VIRTUAL)) nvn_sparse_pool(o, 0);
    else if (o->mem && (o->flags & NVN_MEMORY_POOL_FLAGS_PHYSICAL)) nvn_sparse_pool(o, 1);
    else if (o->mem) xbg_zc_pool_map(p, o->mem, o->size);
    if (o->mem && !o->vp) { mtl_pool_add(o->mem, o->size); nvn_dirty_add_range(o->mem, o->size); pool_flags_add(p,o->mem, o->size, o->flags); }
#else
    if (o->mem) xbg_zc_pool_map(p, o->mem, o->size);   // [DOOM] zero-copy guest memory (xbg_game.cpp zc, DM_GFX_ZEROCOPY)
    if (o->mem) { mtl_pool_add(o->mem, o->size); nvn_dirty_add_range(o->mem, o->size); pool_flags_add(p,o->mem, o->size, o->flags); }
#endif
    if (!o->mem && !(o->flags & 0x200)) LOG("【红】MemoryPoolInitialize 非虚拟池没有存储 flags=%#x size=%#llx", o->flags, o->size);
    OLOG("MemoryPool %p mem=%p size=%#llx flags=%#x", (void *)p, (void *)o->mem, o->size, o->flags);
    return 1;
}
#ifdef DM_GAME_ETERNAL
NVN(nvnMemoryPoolFinalize, void, NVNmemoryPool *p) { pool_t *o = (pool_t *)p; pool_flags_del(p);
    // Synchronous ownership release: a deferred pool-delete by VA could otherwise delete a newer pool generation.
    if (o->mem) xbg_zc_pool_unmap(p, o->mem, o->size);
    if (o->vp) nvn_sparse_pool(o, 2);   // [ETERNAL] its range, aliases and page table (it was never dirty-tracked)
    else if (o->mem) { nvn_dirty_remove_range(o->mem); mtl_pool_del(o->mem); if (o->flags & NVN_MEMORY_POOL_FLAGS_PHYSICAL) nvn_sparse_pool(o, 3); }
    o->magic = 0; }
#else
NVN(nvnMemoryPoolFinalize, void, NVNmemoryPool *p) { pool_flags_del(p); if (((pool_t *)p)->mem) { xbg_zc_pool_unmap(p, ((pool_t *)p)->mem, ((pool_t *)p)->size); nvn_dirty_remove_range(((pool_t *)p)->mem); mtl_pool_del(((pool_t *)p)->mem); } ((pool_t *)p)->magic = 0; }
#endif
NVN(nvnMemoryPoolFlushMappedRange, void, const NVNmemoryPool *p, ptrdiff_t off, size_t n) { (void)p; (void)off; (void)n; }
NVN(nvnMemoryPoolGetBufferAddress, NVNbufferAddress, const NVNmemoryPool *p) { return (NVNbufferAddress)((const pool_t *)p)->mem; }

// ---------- 描述符池 ----------
// ---------- Descriptor pools ----------
NVN(nvnTexturePoolInitialize, NVNboolean, NVNtexturePool *tp, const NVNmemoryPool *p, ptrdiff_t off, int n) {
    *(dpool_t *)tp = (dpool_t){(const pool_t *)p, off, n}; OLOG("TexturePool n=%d", n); mtl_set_tex_pool_n(n); return 1;
}
NVN(nvnTexturePoolFinalize, void, NVNtexturePool *tp) { (void)tp; }
#ifdef DM_GAME_ETERNAL
// [ETERNAL] The game keeps NVNtextureView in 16 bytes (e.g. main+0x3338228 puts one at [sp] and its saved x29 / x30 at [sp + 0x10]);
// our 36-byte view_t written there overwrote the return address (crash at 0x10000000000 = set_dsmode). The guest object holds
// this packed form; every entry unpacks it into a view_t (the rest of the engine is unchanged) and setters pack it back.
typedef struct { uint8_t flags, base_level, nlevels, target; uint16_t min_layer, nlayers, format; uint8_t swz[4], pad[2]; } view16_t;
_Static_assert(sizeof(view16_t) == 16, "packed NVNtextureView");
enum { V16_LEVELS = 1, V16_LAYERS = 2, V16_FORMAT = 4, V16_TARGET = 8, V16_SWIZZLE = 16, V16_DSMODE = 32, V16_STENCIL = 64 };
static view_t view_unpack(const NVNtextureView *g) {
    const view16_t *p = (const view16_t *)g; view_t w; memset(&w, 0, sizeof w);
    w.set_levels = !!(p->flags & V16_LEVELS); w.set_layers = !!(p->flags & V16_LAYERS); w.set_format = !!(p->flags & V16_FORMAT);
    w.set_target = !!(p->flags & V16_TARGET); w.set_swizzle = !!(p->flags & V16_SWIZZLE); w.set_dsmode = !!(p->flags & V16_DSMODE);
    w.dsmode = !!(p->flags & V16_STENCIL); w.base_level = p->base_level; w.nlevels = p->nlevels; w.min_layer = p->min_layer;
    w.nlayers = p->nlayers; w.format = p->format; w.target = p->target; memcpy(w.swz, p->swz, 4);
    return w;
}
static void view_pack(NVNtextureView *g, const view_t *w) {
    view16_t p; memset(&p, 0, sizeof p);
    p.flags = (w->set_levels ? V16_LEVELS : 0) | (w->set_layers ? V16_LAYERS : 0) | (w->set_format ? V16_FORMAT : 0) | (w->set_target ? V16_TARGET : 0)
            | (w->set_swizzle ? V16_SWIZZLE : 0) | (w->set_dsmode ? V16_DSMODE : 0) | (w->dsmode ? V16_STENCIL : 0);
    p.base_level = (uint8_t)w->base_level; p.nlevels = (uint8_t)w->nlevels; p.min_layer = (uint16_t)w->min_layer; p.nlayers = (uint16_t)w->nlayers;
    p.format = (uint16_t)w->format; p.target = (uint8_t)w->target; memcpy(p.swz, w->swz, 4);
    memcpy(g, &p, sizeof p);
}
static const view_t *view_in(const NVNtextureView *g, view_t *tmp) { if (!g) return NULL; *tmp = view_unpack(g); return tmp; }
#define GVIEW(v) view_in((v), &(view_t){0})
#define VEDIT(v, body) do { view_t vw_ = view_unpack(v); view_t *w = &vw_; body; view_pack((v), &vw_); } while (0)
#define VIEW_GUEST_SIZE sizeof(view16_t)
#else
#define GVIEW(v) ((const view_t *)(v))
#define VEDIT(v, body) do { view_t *w = (view_t *)(v); body; } while (0)
#define VIEW_GUEST_SIZE sizeof(view_t)
#endif
NVN(nvnTexturePoolRegisterTexture, void, const NVNtexturePool *tp, int id, const NVNtexture *t, const NVNtextureView *v) { (void)tp; mtl_reg_tex(id, (const tex_t *)t, GVIEW(v)); }
NVN(nvnSamplerPoolInitialize, NVNboolean, NVNsamplerPool *sp, const NVNmemoryPool *p, ptrdiff_t off, int n) {
    *(dpool_t *)sp = (dpool_t){(const pool_t *)p, off, n}; OLOG("SamplerPool n=%d", n); return 1;
}
NVN(nvnSamplerPoolFinalize, void, NVNsamplerPool *sp) { (void)sp; }
NVN(nvnSamplerPoolRegisterSampler, void, const NVNsamplerPool *sp, int id, const NVNsampler *s) { (void)sp; mtl_reg_samp(id, &((const samp_t *)s)->p); }

// ---------- 贴图 ----------
// ---------- Textures ----------
#define TB(b) ((tex_builder_t *)(b))
NVN(nvnTextureBuilderSetDefaults, void, NVNtextureBuilder *b) {
    NVNdevice *dev = TB(b)->dev; memset(b, 0, sizeof(tex_builder_t)); TB(b)->dev = dev;
    TB(b)->d.target = NVN_TEXTURE_TARGET_2D; TB(b)->d.width = TB(b)->d.height = TB(b)->d.depth = TB(b)->d.levels = 1;
}
NVN(nvnTextureBuilderSetDevice, void, NVNtextureBuilder *b, NVNdevice *d) { TB(b)->dev = d; }
NVN(nvnTextureBuilderSetFlags, void, NVNtextureBuilder *b, int f) { TB(b)->d.flags = f; }
NVN(nvnTextureBuilderSetTarget, void, NVNtextureBuilder *b, NVNtextureTarget t) { TB(b)->d.target = t; }
NVN(nvnTextureBuilderSetWidth, void, NVNtextureBuilder *b, int v) { TB(b)->d.width = v; }
NVN(nvnTextureBuilderSetHeight, void, NVNtextureBuilder *b, int v) { TB(b)->d.height = v; }
NVN(nvnTextureBuilderSetDepth, void, NVNtextureBuilder *b, int v) { TB(b)->d.depth = v; }
NVN(nvnTextureBuilderSetSize1D, void, NVNtextureBuilder *b, int w) { TB(b)->d.width = w; TB(b)->d.height = TB(b)->d.depth = 1; }
NVN(nvnTextureBuilderSetLevels, void, NVNtextureBuilder *b, int v) { TB(b)->d.levels = v; }
NVN(nvnTextureBuilderSetFormat, void, NVNtextureBuilder *b, NVNformat f) { TB(b)->d.format = f; }
NVN(nvnTextureBuilderSetSamples, void, NVNtextureBuilder *b, int s) { TB(b)->d.samples = s; }
NVN(nvnTextureBuilderSetStride, void, NVNtextureBuilder *b, ptrdiff_t s) { TB(b)->d.stride = (uint32_t)s; }
NVN(nvnTextureBuilderSetStorage, void, NVNtextureBuilder *b, NVNmemoryPool *p, ptrdiff_t off) { TB(b)->pool = (pool_t *)p; TB(b)->off = off; }
NVN(nvnTextureBuilderSetPackagedTextureLayout, void, NVNtextureBuilder *b, const NVNpackagedTextureLayout *l) {
    TB(b)->has_layout = l != NULL; if (l) memcpy(TB(b)->layout, l->layout, 8);
    TB(b)->d.pkg_block_h = l ? l->layout[0] + 1 : 0;
}
NVN(nvnTextureBuilderGetFlags, NVNtextureFlags, const NVNtextureBuilder *b) { return (NVNtextureFlags)((const tex_builder_t *)b)->d.flags; }
static uint64_t g_layout_logged;
static void log_layout(const tex_builder_t *b, const nvn_texlayout *L) {
    if (b->has_layout && g_layout_logged++ < 16)
        LOG("[nvn] 预排布贴图 %ux%ux%u 级%u 格式%#x 目标%d 布局字节 %02x%02x%02x%02x%02x%02x%02x%02x → 块高 log2=%u（取布局第 0 字节）尺寸 %#llx",
            b->d.width, b->d.height, b->d.depth, b->d.levels, b->d.format, b->d.target, b->layout[0], b->layout[1], b->layout[2],
            b->layout[3], b->layout[4], b->layout[5], b->layout[6], b->layout[7], L->tileH, L->size);
}
NVN(nvnTextureBuilderGetStorageSize, size_t, const NVNtextureBuilder *b) {
    nvn_texlayout L; nvn_tex_layout(&((const tex_builder_t *)b)->d, &L);
    if (!L.bpb) LOG("【红】TextureBuilderGetStorageSize 未知格式 %#x", ((const tex_builder_t *)b)->d.format);
    log_layout((const tex_builder_t *)b, &L);
    return L.size;
}
NVN(nvnTextureBuilderGetStorageAlignment, size_t, const NVNtextureBuilder *b) {
    nvn_texlayout L; nvn_tex_layout(&((const tex_builder_t *)b)->d, &L); return L.align;
}
#define TX(t) ((tex_t *)(t))
#define CTX(t) ((const tex_t *)(t))
// ---------- 对象副本：录制时按序号留一份贴图 / 程序对象，命令载荷存副本地址 ----------
// 同一序号的对象内容不变（Initialize / SetShaders 才换序号），游戏提交后可以改写或重建自己的对象（真机上 GPU 只看录进命令内存的值），
// 回放层读副本就不受影响。游戏对象里记着副本地址，按值拷来的对象序号相同、直接共用。副本在对象 Finalize / 换序号后再过 SNAP_KEEP 次提交才回收；
// 槽位内存只增不还给系统，回收时清零（序号 0 不与任何有效序号相等），过期的副本地址只会读到不相等的序号、重新取副本。
// ---------- Object snapshots: when recording, keep one copy of each texture / program object per serial; command payloads store the snapshot address ----------
// An object with the same serial has the same content (only Initialize / SetShaders change the serial); after submitting, the game may rewrite or rebuild its own objects (on the real device the GPU only sees the values recorded into command memory),
// and the replay layer reading snapshots is unaffected. The game object records the snapshot address, and objects copied by value have the same serial and share it directly. A snapshot is reclaimed only SNAP_KEEP submits after the object is Finalized / changes serial;
// slot memory only grows and is never returned to the system; reclaimed slots are zeroed (serial 0 never equals a valid serial), so a stale snapshot address only reads a non-matching serial and takes a new snapshot.
typedef union snap_slot { tex_t t; prog_t p; union snap_slot *next; } snap_slot;
#define SNAP_KEEP 8
static pthread_mutex_t g_snap_mu = PTHREAD_MUTEX_INITIALIZER;
static snap_slot *g_snap_free;
static struct { snap_slot *s; uint64_t at; } *g_snap_ret; static size_t g_snap_nret, g_snap_capret, g_snap_live, g_snap_slots;
static uint64_t g_snap_sub;   // 已执行（翻译完）的提交数：回收时刻 | Number of submits executed (translated): the reclaim clock
static _Atomic uint64_t g_x_subs;   // 已入队的提交数（翻译队列，见 nvnQueueSubmitCommands 前）：退役盖戳用它，回收按已执行数，翻译线程落后时副本不会提前回收 | Number of submits enqueued (translation queue, see before nvnQueueSubmitCommands): used for the retire stamp, while reclaim goes by the number executed, so snapshots are not reclaimed early when the translation thread falls behind
static snap_slot *snap_alloc(void) {   // 持 g_snap_mu | Holds g_snap_mu
    if (!g_snap_free) {
        snap_slot *c = calloc(256, sizeof *c); if (!c) { LOG("【红】对象副本分配失败"); abort(); }
        for (int i = 255; i >= 0; i--) { c[i].next = g_snap_free; g_snap_free = &c[i]; }
        g_snap_slots += 256;   // 读数：槽位只在在用 + 待回收占满时才扩，扩槽停住即有上界 | Reading: slots grow only when in-use + pending-reclaim fill them all; slot growth stops, so there is an upper bound
        LOG("[nvn] 对象副本槽位扩到 %zu 个（%zu KB）：在用 %zu，其中待回收 %zu，第 %llu 次提交", g_snap_slots, g_snap_slots * sizeof *c >> 10, g_snap_live, g_snap_nret, (unsigned long long)g_snap_sub);
    }
    snap_slot *n = g_snap_free; g_snap_free = n->next; memset(n, 0, sizeof *n); g_snap_live++;
    return n;
}
static void snap_retire(const void *s) {   // 持 g_snap_mu | Holds g_snap_mu
    if (g_snap_nret == g_snap_capret) { g_snap_capret = g_snap_capret ? g_snap_capret * 2 : 256; g_snap_ret = realloc(g_snap_ret, g_snap_capret * sizeof *g_snap_ret); }
    g_snap_ret[g_snap_nret].s = (snap_slot *)s; g_snap_ret[g_snap_nret++].at = atomic_load(&g_x_subs);
}
static void snap_tick(uint64_t done) {   // 翻译线程每执行完一次提交：回收退役时已入队的提交都执行完、且又过了 SNAP_KEEP 次提交的副本 | Each time the translation thread finishes a submit: reclaim snapshots whose submits enqueued at retirement have all executed and that have passed SNAP_KEEP more submits
    pthread_mutex_lock(&g_snap_mu);
    g_snap_sub = done; size_t k = 0;
    for (size_t i = 0; i < g_snap_nret; i++) {
        if (g_snap_ret[i].at + SNAP_KEEP <= g_snap_sub) { snap_slot *n = g_snap_ret[i].s; memset(n, 0, sizeof *n); n->next = g_snap_free; g_snap_free = n; g_snap_live--; }
        else g_snap_ret[k++] = g_snap_ret[i];
    }
    g_snap_nret = k;
    pthread_mutex_unlock(&g_snap_mu);
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL] tex_t / prog_t have no `snap` field (NVN 55 objects are too small, see nvn_obj.h), so the snapshot of a serial lives in a
// host table keyed by the serial (serials are unique and never reused). Objects copied by value share the serial and so the snapshot,
// as before. Hits go through a small per-thread cache, validated like the old in-object pointer (magic + serial read from the slot);
// misses and inserts take g_snap_mu. snap_drop_serial removes the entry and retires the slot (same lifetime rule as snap_drop).
#include "nvn_hmap.h"
static nvn_hmap g_snap_map;   // serial (8-byte key) -> snap_slot *; under g_snap_mu
static const void *snap_by_serial(const void *o, size_t sz, uint64_t ser, uint32_t magic, size_t ser_off, int kind) {
    static __thread struct { uint64_t ser; const uint8_t *s; } cache[2][64];
    unsigned h = (unsigned)((ser * 0x9e3779b97f4a7c15ull) >> 58);
    const uint8_t *c = cache[kind][h].s;
    if (c && cache[kind][h].ser == ser && __atomic_load_n((const uint32_t *)c, __ATOMIC_RELAXED) == magic
        && __atomic_load_n((const uint64_t *)(c + ser_off), __ATOMIC_ACQUIRE) == ser) return c;
    pthread_mutex_lock(&g_snap_mu);
    if (!g_snap_map.klen) nvn_hm_init(&g_snap_map, 8);
    snap_slot *n = nvn_hm_get(&g_snap_map, &ser);
    if (!n) { n = snap_alloc(); memcpy(n, o, sz); nvn_hm_put(&g_snap_map, &ser, n); }
    pthread_mutex_unlock(&g_snap_mu);
    cache[kind][h].ser = ser; cache[kind][h].s = (const uint8_t *)n;
    return n;
}
static const tex_t *snap_tex(const NVNtexture *t) {
    tex_t *o = TX(t); if (!o || !o->serial) return o;   // never initialized: store the original address as before
    return snap_by_serial(o, sizeof *o, o->serial, o->magic, offsetof(tex_t, serial), 0);
}
static const prog_t *snap_prog(const NVNprogram *p) {
    prog_t *o = (prog_t *)p; if (!o || !o->serial) return o;
    return snap_by_serial(o, sizeof *o, o->serial, o->magic, offsetof(prog_t, serial), 1);
}
#else
static const tex_t *snap_tex(const NVNtexture *t) {
    tex_t *o = TX(t); if (!o || !o->serial) return o;   // 没初始化过的对象没有可留的内容，照旧存原址 | An object that was never initialized has no content to keep; store the original address as before
    const tex_t *s = __atomic_load_n((const tex_t **)&o->snap, __ATOMIC_ACQUIRE);
    if (s && s->serial == o->serial) return s;
    pthread_mutex_lock(&g_snap_mu);
    s = o->snap;
    if (!s || s->serial != o->serial) { snap_slot *n = snap_alloc(); n->t = *o; n->t.snap = NULL; s = &n->t; __atomic_store_n((const tex_t **)&o->snap, s, __ATOMIC_RELEASE); }
    pthread_mutex_unlock(&g_snap_mu);
    return s;
}
static const prog_t *snap_prog(const NVNprogram *p) {
    prog_t *o = (prog_t *)p; if (!o || !o->serial) return o;
    const prog_t *s = __atomic_load_n((const prog_t **)&o->snap, __ATOMIC_ACQUIRE);
    if (s && s->serial == o->serial) return s;
    pthread_mutex_lock(&g_snap_mu);
    s = o->snap;
    if (!s || s->serial != o->serial) { snap_slot *n = snap_alloc(); n->p = *o; n->p.snap = NULL; s = &n->p; __atomic_store_n((const prog_t **)&o->snap, s, __ATOMIC_RELEASE); }
    pthread_mutex_unlock(&g_snap_mu);
    return s;
}
#endif
static void x_drain(void);
static uint64_t x_fence(void);
// 对象 Finalize / 换序号前调：本序号的副本退役（按值拷来的同序号对象之后再录会重新取副本）
// Called before an object is Finalized / changes serial: retire this serial's snapshot (an object with the same serial copied by value takes a new snapshot when recorded later)
static void snap_drop(const void **pp, uint64_t ser, uint64_t snap_ser_off) {
    pthread_mutex_lock(&g_snap_mu);
    const uint8_t *s = *pp; uint64_t ss; if (s) memcpy(&ss, s + snap_ser_off, 8);
    if (s && ser && ss == ser) snap_retire(s);
    *pp = NULL;
    pthread_mutex_unlock(&g_snap_mu);
}
#ifdef DM_GAME_ETERNAL
static void snap_drop_serial(uint64_t ser) {   // [ETERNAL] see snap_by_serial
    if (!ser) return;
    pthread_mutex_lock(&g_snap_mu);
    snap_slot *n = g_snap_map.klen ? nvn_hm_del(&g_snap_map, &ser) : NULL;
    if (n) snap_retire(n);
    pthread_mutex_unlock(&g_snap_mu);
}
#define SNAP_DROP(o, T) snap_drop_serial((o)->serial)
#else
#define SNAP_DROP(o, T) snap_drop(&(o)->snap, (o)->serial, offsetof(T, serial))
#endif
// [from DOOM 2016 port] Live texture storage (sum of GetStorageSize of initialized, not finalized textures) and the share of cube
// map arrays: the game sub-allocates them from its own VRAM pools, so a size we overstate fills those pools early (DOOM 2016: a 6x
// cube map array overcount in nvn_tex.c ran its TextureBuffer pool dry -> yellow out-of-memory screen). Logged with the 300-frame stats.
static _Atomic uint64_t g_tex_live, g_tex_peak, g_tex_cube_live; static _Atomic int64_t g_tex_n;
static void tex_live_add(const tex_t *o, int sign) {
    if (!o->L.size) return;
    uint64_t sz = o->L.size;
    if (sign > 0) { uint64_t v = atomic_fetch_add(&g_tex_live, sz) + sz, pk = atomic_load(&g_tex_peak); while (v > pk && !atomic_compare_exchange_weak(&g_tex_peak, &pk, v)) {}
                    atomic_fetch_add(&g_tex_n, 1); if (o->d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY) atomic_fetch_add(&g_tex_cube_live, sz); }
    else { atomic_fetch_sub(&g_tex_live, sz); atomic_fetch_sub(&g_tex_n, 1); if (o->d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY) atomic_fetch_sub(&g_tex_cube_live, sz); }
}
NVN(nvnTextureInitialize, NVNboolean, NVNtexture *t, const NVNtextureBuilder *b) {
    const tex_builder_t *s = (const tex_builder_t *)b; tex_t *o = TX(t);
    if (o->magic == MAGIC('T', 'E', 'X', 0)) tex_live_add(o, -1);   // re-initialized without Finalize
    memset(o, 0, sizeof *o);
    o->magic = MAGIC('T', 'E', 'X', 0); o->d = s->d; o->pool = s->pool; o->off = s->off;
    o->has_layout = s->has_layout; memcpy(o->layout, s->layout, 8);
#ifdef DM_GAME_DOOM
    o->set_swz = s->set_swz; o->stencil = s->stencil; o->swz = s->swz;
#endif
    nvn_tex_layout(&o->d, &o->L);
    o->mem = s->pool && s->pool->mem ? s->pool->mem + s->off : NULL;
#ifdef DM_GAME_ETERNAL
    if (s->pool && s->pool->vp) o->mem = nvn_vpool_host(s->pool, s->off, o->L.size);   // [ETERNAL] NULL beyond the virtual pool's host range (left empty, logged by the engine)
#endif
    o->serial = nvn_new_serial();
    OLOG("Texture %p %ux%ux%u lv%u fmt=%#x tgt=%d flags=%#x size=%#llx", (void *)t, o->d.width, o->d.height, o->d.depth,
         o->d.levels, o->d.format, o->d.target, o->d.flags, o->L.size);
    tex_live_add(o, 1);
    { static _Atomic int ncube; if (o->d.target == NVN_TEXTURE_TARGET_CUBEMAP_ARRAY && atomic_fetch_add(&ncube, 1) < 8)
        LOG("[nvn] cube map array %ux%u layer-faces %u levels %u fmt %#x -> storage %.2f MB", o->d.width, o->d.height, o->d.depth, o->d.levels, o->d.format, o->L.size / 1048576.0); }
    return 1;
}
NVN(nvnTextureFinalize, void, NVNtexture *t) { if (TX(t)->magic == MAGIC('T', 'E', 'X', 0)) tex_live_add(TX(t), -1); SNAP_DROP(TX(t), tex_t); mtl_tex_release(TX(t)); TX(t)->magic = 0; }
NVN(nvnTextureGetFlags, NVNtextureFlags, const NVNtexture *t) { return (NVNtextureFlags)CTX(t)->d.flags; }
NVN(nvnTextureGetWidth, int, const NVNtexture *t) { return (int)CTX(t)->d.width; }
NVN(nvnTextureGetHeight, int, const NVNtexture *t) { return (int)CTX(t)->d.height; }
NVN(nvnTextureGetDepth, int, const NVNtexture *t) { return (int)CTX(t)->d.depth; }
NVN(nvnTextureGetStorageSize, int, const NVNtexture *t) { return (int)CTX(t)->L.size; }
NVN(nvnTextureCompare, NVNboolean, const NVNtexture *a, const NVNtexture *b) {
    const tex_t *x = CTX(a), *y = CTX(b);
    return !memcmp(&x->d, &y->d, sizeof x->d) && x->mem == y->mem;
}
// 头文件无原型；main 0x174899c 一类调用点把返回值与 1 比，不等则置某状态位 0x100。含义未核，先给 1
// No prototype in the header; call sites such as main 0x174899c compare the return value with 1 and set some status bit 0x100 if not equal. Meaning unverified; return 1 for now
NVN_NOPROTO(nvnTextureGetRawStorageClass, int, const NVNtexture *t) { (void)t; return 1; }
#define VW(v) ((view_t *)(v))
NVN(nvnTextureViewSetDefaults, void, NVNtextureView *v) { memset(v, 0, VIEW_GUEST_SIZE); }
NVN(nvnTextureViewSetLevels, void, NVNtextureView *v, int base, int n) { VEDIT(v, w->set_levels = 1; w->base_level = base; w->nlevels = n); }
NVN(nvnTextureViewSetLayers, void, NVNtextureView *v, int min, int n) { VEDIT(v, w->set_layers = 1; w->min_layer = min; w->nlayers = n); }
NVN(nvnTextureViewSetFormat, void, NVNtextureView *v, NVNformat f) { VEDIT(v, w->set_format = 1; w->format = f); }
NVN(nvnTextureViewSetTarget, void, NVNtextureView *v, NVNtextureTarget t) { VEDIT(v, w->set_target = 1; w->target = t); }
NVN(nvnTextureViewGetLayers, NVNboolean, const NVNtextureView *v, int *min, int *n) {
    const view_t *o = GVIEW(v); *min = o->min_layer; *n = o->nlayers; return o->set_layers;
}
NVN(nvnTextureGetViewOffset, ptrdiff_t, const NVNtexture *t, const NVNtextureView *v) {
    const tex_t *o = CTX(t); const view_t *w = GVIEW(v);
    if (!w) return 0;
    uint64_t off = w->set_levels ? nvn_tex_level_offset(&o->d, (unsigned)w->base_level) : 0;
    if (w->set_layers) off += (uint64_t)w->min_layer * o->L.layer_size;
    return (ptrdiff_t)off;
}
// CPU 读贴图（NVN ReadTexels）：预排布贴图以池内存为真值（解排布直读），GPU 写出的贴图从 MTLTexture 读回（nvn_mtl.m）
// CPU texture read (NVN ReadTexels): for packaged textures the pool memory is the ground truth (de-layout and read directly); GPU-written textures are read back from the MTLTexture (nvn_mtl.m)
static void read_texels(const tex_t *o, const view_t *v, const NVNcopyRegion *r, uint8_t *dst, ptrdiff_t row, ptrdiff_t img) {
    int bw, bh, bpb = nvn_fmt_bpb(o->d.format, &bw, &bh);
    uint32_t wb = (uint32_t)((r->width + bw - 1) / bw) * bpb, hb = (uint32_t)(r->height + bh - 1) / bh;
    if (!row) row = wb;
    if (!img) img = row * hb;
    unsigned level = v && v->set_levels ? (unsigned)v->base_level : 0, layer0 = v && v->set_layers ? (unsigned)v->min_layer : 0;
    x_drain();   // CPU 读贴图：已入队的提交先翻译完 | CPU texture read: submits already enqueued are translated first
    mtl_read_texels(o, level, layer0, r, dst, (size_t)row, (size_t)img);
}
NVN(nvnTextureReadTexels, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, void *dst) {
    read_texels(CTX(t), GVIEW(v), r, dst, 0, 0);
}
NVN(nvnTextureReadTexelsStrided, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, void *dst, ptrdiff_t row, ptrdiff_t img) {
    read_texels(CTX(t), GVIEW(v), r, dst, row, img);
}
NVN(nvnTextureInvalidateTexels, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r) { (void)t; (void)v; (void)r; }

// ---------- 采样器 ----------
// ---------- Samplers ----------
#define SB(b) (&((samp_builder_t *)(b))->p)
NVN(nvnSamplerBuilderSetDefaults, void, NVNsamplerBuilder *b) {
    NVNdevice *dev = ((samp_builder_t *)b)->dev; memset(b, 0, sizeof(samp_builder_t)); ((samp_builder_t *)b)->dev = dev;
    samp_par *o = SB(b);
    o->minf = NVN_MIN_FILTER_NEAREST_MIPMAP_LINEAR; o->magf = NVN_MAG_FILTER_LINEAR;   // GL 默认 | GL defaults
    o->ws = o->wt = o->wr = NVN_WRAP_MODE_REPEAT; o->cmp_func = NVN_COMPARE_FUNC_LESS;
    o->lod_min = -1000.f; o->lod_max = 1000.f; o->aniso = 1.f;
}
NVN(nvnSamplerBuilderSetDevice, void, NVNsamplerBuilder *b, NVNdevice *d) { ((samp_builder_t *)b)->dev = d; }
NVN(nvnSamplerBuilderSetMinMagFilter, void, NVNsamplerBuilder *b, NVNminFilter mi, NVNmagFilter ma) { SB(b)->minf = mi; SB(b)->magf = ma; }
NVN(nvnSamplerBuilderSetWrapMode, void, NVNsamplerBuilder *b, NVNwrapMode s, NVNwrapMode t, NVNwrapMode r) { SB(b)->ws = s; SB(b)->wt = t; SB(b)->wr = r; }
NVN(nvnSamplerBuilderSetLodClamp, void, NVNsamplerBuilder *b, float lo, float hi) { SB(b)->lod_min = lo; SB(b)->lod_max = hi; }
NVN(nvnSamplerBuilderSetLodBias, void, NVNsamplerBuilder *b, float v) { SB(b)->lod_bias = v; }
NVN(nvnSamplerBuilderSetCompare, void, NVNsamplerBuilder *b, NVNcompareMode m, NVNcompareFunc f) { SB(b)->cmp_mode = m; SB(b)->cmp_func = f; }
NVN(nvnSamplerBuilderSetBorderColor, void, NVNsamplerBuilder *b, const float *c) { memcpy(SB(b)->border, c, 16); }
NVN(nvnSamplerBuilderSetMaxAnisotropy, void, NVNsamplerBuilder *b, float v) { SB(b)->aniso = v; }
NVN(nvnSamplerBuilderSetLodSnap, void, NVNsamplerBuilder *b, float v) { (void)b; (void)v; }   // Metal 无对应，忽略 | No Metal equivalent, ignored
NVN(nvnSamplerBuilderGetMinMagFilter, void, const NVNsamplerBuilder *b, NVNminFilter *mi, NVNmagFilter *ma) {
    const samp_par *o = &((const samp_builder_t *)b)->p; *mi = (NVNminFilter)o->minf; *ma = (NVNmagFilter)o->magf;
}
NVN(nvnSamplerBuilderGetWrapMode, void, const NVNsamplerBuilder *b, NVNwrapMode *s, NVNwrapMode *t, NVNwrapMode *r) {
    const samp_par *o = &((const samp_builder_t *)b)->p; *s = (NVNwrapMode)o->ws; *t = (NVNwrapMode)o->wt; *r = (NVNwrapMode)o->wr;
}
NVN(nvnSamplerInitialize, NVNboolean, NVNsampler *s, const NVNsamplerBuilder *b) {
    samp_t *o = (samp_t *)s; o->magic = MAGIC('S', 'M', 'P', 0); o->p = ((const samp_builder_t *)b)->p; return 1;
}
NVN(nvnSamplerFinalize, void, NVNsampler *s) { ((samp_t *)s)->magic = 0; }

// ---------- 程序 ----------
// ---------- Programs ----------
extern void xbg_game_program_hint(const void *const *controls, int n) __attribute__((weak));   // [ETERNAL async] xbg_game.cpp; absent in the graphics unit tests
NVN(nvnProgramInitialize, NVNboolean, NVNprogram *p, NVNdevice *d) {
    (void)d; memset(p, 0, sizeof(prog_t)); ((prog_t *)p)->magic = MAGIC('P', 'R', 'O', 'G'); return 1;
}
NVN(nvnProgramFinalize, void, NVNprogram *p) { prog_t *o = (prog_t *)p; SNAP_DROP(o, prog_t); mtl_prog_release(o); o->magic = 0; }
NVN(nvnProgramSetShaders, NVNboolean, NVNprogram *p, int n, const NVNshaderData *sd) {
    prog_t *o = (prog_t *)p;
    if (n < 0 || n > 6) { LOG("【红】ProgramSetShaders 阶段数 %d", n); return 0; }
    SNAP_DROP(o, prog_t); mtl_prog_release(o); o->nstage = n; memcpy(o->sd, sd, n * sizeof *sd); o->serial = nvn_new_serial();
    OLOG("ProgramSetShaders %p n=%d data0=%#llx", (void *)p, n, n ? (unsigned long long)sd[0].data : 0ull);
    // [ETERNAL async] 引擎在首次绘制之前就后台预建这个程序的着色器（xbg_game.cpp warm::hint，DM_GFX_PREP_SHADERS）| the engine prebuilds this program's shaders in the background before its first draw
    { const void *c[6]; for (int i = 0; i < n; i++) c[i] = sd[i].control; if (xbg_game_program_hint) xbg_game_program_hint(c, n); }
    return 1;
}

// ---------- 同步 / 事件 ----------
// [ETERNAL nx2b] DM_CTL (xbg_game.cpp namespace ctl): a live value of a key, else the boot environment; dm_ctl_gen moves with every ctl line
__attribute__((weak)) int dm_ctl_get(const char *k, char *out, size_t n); __attribute__((weak)) uint64_t dm_ctl_gen(void);
__attribute__((unused)) static const char *ctl_getenv(const char *k, char *buf, size_t n) { if (dm_ctl_get && dm_ctl_gen && dm_ctl_gen() && dm_ctl_get(k, buf, n)) return buf; return getenv(k); }
// [ETERNAL cmp16] Pacing counters (NVN PERF pace, xbg_game.cpp perf report via dm_nvn_pace_take): acquires, translation wait ns and timeouts,
// GPU wait ns and timeouts, swapchain-ticket wait ns; nvnSyncWait translation waits (DM_NVN_SYNC_XWAIT): calls, ns, timeouts, untranslated targets seen.
enum { PC_ACQ, PC_XWAIT_NS, PC_XWAIT_TO, PC_GWAIT_NS, PC_GWAIT_TO, PC_TICKET_NS, PC_SX_CALLS, PC_SX_NS, PC_SX_TO, PC_SX_UNTR, PC_N };
static _Atomic uint64_t g_pace_ctr[PC_N];
static _Atomic int g_pace_mode;   // the DM_NVN_AHEAD value in use (for the PERF line)
void dm_nvn_pace_take(uint64_t out[PC_N + 1]) { for (int i = 0; i < PC_N; i++) out[i] = atomic_exchange(&g_pace_ctr[i], 0); out[PC_N] = (uint64_t)atomic_load(&g_pace_mode); }
// [ETERNAL cmp16] GPU wait without the engine lock: the translation thread holds the engine mutex for a whole guest submit (one heavy-spot
// submit takes up to ~60 ms), so mtl_wait(fence, timeout) from the game thread would queue behind it. A poll (timeout 0) only reads
// `completed` or try_locks; between polls sleep 250 us. 1 = done, 0 = timeout.
static int gpu_wait_poll(uint64_t fence, uint64_t timeout_ns) {
    const uint64_t t0 = now_ns();
    for (;;) { if (mtl_wait(fence, 0)) return 1; if (now_ns() - t0 >= timeout_ns) return 0; struct timespec d = {0, 250000}; nanosleep(&d, NULL); }
}
// ---------- Sync / events ----------
NVN(nvnSyncInitialize, NVNboolean, NVNsync *s, NVNdevice *d) { (void)d; *(sync_t *)s = (sync_t){MAGIC('S', 'Y', 'N', 'C'), 0, 0}; return 1; }
NVN(nvnSyncFinalize, void, NVNsync *s) { ((sync_t *)s)->magic = 0; }
// 围栏 = 「此前提交到队列的命令全部完成」：记下最近一次提交的栅栏值
// Fence = "all commands previously submitted to the queue have completed": record the fence value of the most recent submit
NVN(nvnQueueFenceSync, void, NVNqueue *q, NVNsync *s, NVNsyncCondition c, int f) { (void)q; (void)c; (void)f; ((sync_t *)s)->fenced = 1; ((sync_t *)s)->fence = x_fence(); }
// 没围栏过的同步对象按真机行为等到超时；已围栏的只在 GPU 真正完成到该栅栏值后放行
// 诊断：游戏每帧在 SyncWait / 读事件上等了多久、等的是落后最新提交几次的栅栏（每 300 帧一行）
// A sync object that was never fenced waits until the timeout, as on the device; a fenced one is released only once the GPU has really completed up to that fence value
// Diagnostics: how long the game waits per frame in SyncWait / event reads, and how many submits behind the newest the waited fence is (one line per 300 frames)
uint64_t dm_nvn_frame_count(void);
static _Atomic uint64_t g_gw_sync_n, g_gw_sync_ns, g_gw_sync_lag, g_gw_ev_n, g_gw_ev_ns, g_gw_sync_hit, g_gw_acq_n;
static const void *volatile g_acq_sync;   // 最近一次取图带回的同步对象（诊断：游戏等的是不是它）| The sync handed back by the latest acquire (diagnostics: is this what the game waits on)
static void gw_report(void) {
    static uint64_t last; uint64_t f = dm_nvn_frame_count(); if (f < last + 300) return; last = f;
    uint64_t sn = atomic_exchange(&g_gw_sync_n, 0), sns = atomic_exchange(&g_gw_sync_ns, 0), lag = atomic_exchange(&g_gw_sync_lag, 0), hit = atomic_exchange(&g_gw_sync_hit, 0);
    uint64_t en = atomic_exchange(&g_gw_ev_n, 0), ens = atomic_exchange(&g_gw_ev_ns, 0), an = atomic_exchange(&g_gw_acq_n, 0);
    LOG("[nvn] 游戏等 GPU（300 帧）：SyncWait %.2f 次/帧（已完成 %.2f，其中取图同步 %.2f），共 %.2f ms/帧，平均落后最新提交 %.2f 次；读事件 %.2f 次/帧，共 %.2f ms/帧",
        sn / 300.0, hit / 300.0, an / 300.0, sns / 300e6, sn ? (double)lag / sn : 0, en / 300.0, ens / 300e6);
}
static int x_wait_sub(uint64_t sub, uint64_t timeout);
static int x_sub_translated(uint64_t sub);   // [ETERNAL cmp16] 1 = submit `sub` is translated (DM_NVN_SYNC_XWAIT)
// [ETERNAL cmp16] defaults since device run 2: Eternal 1 (with AHEAD=4 GetQueryResult's nvnSyncWait(inf) on the previous frame's queries found
// them untranslated 4-17 times a frame and got TIMEOUT at once = "not visible" for lights; with 1 one wait a frame, ~35 ms on that game thread,
// same fps). Other games 0.
#ifdef DM_GAME_ETERNAL
#define DM_NVN_SYNC_XWAIT_DEFAULT 1
#define DM_NVN_WAIT_EVENT_DEFAULT 1
#else
#define DM_NVN_SYNC_XWAIT_DEFAULT 0
#define DM_NVN_WAIT_EVENT_DEFAULT 0
#endif
#ifndef __OHOS__
// [Android] Fence of the last present (p0) and of the one before (p1), set in nvnQueuePresentTexture. A SyncWait target is
// classed by frame age: 0 = <= p1 (two+ frames old), 1 = (p1, p0] (the frame just presented), 2 = > p0 (frame being built).
// DOOM polls SyncWait ~400k times a second ([nvn] calls/10s SyncWait=3.8-4.1M) and frame time = translation + GPU, i.e. it
// spins on the newest presented frame; these knobs (all default off = old behaviour) attack that:
//  DM_NVN_GW_STATS=1  log per class: calls, not-done results, spin span until satisfied (ms/frame), every 300 frames.
//  DM_NVN_SYNC_LAG=1  a wait on class 1 waits for p1 instead (BOTWRecompAndroid 82b71e2 "sync lag", +10% there): the GPU
//                     renders frame N while the game records N+1. The target's commands must still be translated (command
//                     memory reuse). Risk: GPU reads guest memory in place (zero-copy) one frame longer and CPU readbacks
//                     are one frame older -> A/B also with DM_GFX_ZEROCOPY=0.
//  DM_NVN_POLL_US=N   a poll (timeout 0) that is not done sleeps N us before returning: the spinning game thread stops
//                     hammering the engine lock / vkGetFenceStatus and leaves CPU power budget to the GPU on the SoC.
static _Atomic uint64_t g_pf0, g_pf1;
static int gw_env(const char *name) { const char *e = getenv(name); return e ? atoi(e) : 0; }
static int g_gw_on = -1, g_sync_lag, g_poll_us;
static _Atomic uint64_t g_gwa_calls[3], g_gwa_notdone[3], g_gwa_span_ns[3], g_gwa_lagged;
static void gwa_report(void) {
    static _Atomic uint64_t last; uint64_t f = dm_nvn_frame_count(), l = atomic_load(&last); if (f < l + 300 || !atomic_compare_exchange_strong(&last, &l, f)) return;
    double n = l ? (double)(f - l) : 300.0; uint64_t c[3], nd[3], sp[3];
    for (int i = 0; i < 3; i++) { c[i] = atomic_exchange(&g_gwa_calls[i], 0); nd[i] = atomic_exchange(&g_gwa_notdone[i], 0); sp[i] = atomic_exchange(&g_gwa_span_ns[i], 0); }
    LOG("[nvn] GW per frame: old calls=%.0f notdone=%.0f span_ms=%.2f | last calls=%.0f notdone=%.0f span_ms=%.2f | cur calls=%.0f notdone=%.0f span_ms=%.2f | lagged=%.2f lag=%d poll_us=%d",
        c[0] / n, nd[0] / n, sp[0] / n / 1e6, c[1] / n, nd[1] / n, sp[1] / n / 1e6, c[2] / n, nd[2] / n, sp[2] / n / 1e6, atomic_exchange(&g_gwa_lagged, 0) / n, g_sync_lag, g_poll_us);
}
#endif
NVN(nvnSyncWait, NVNsyncWaitResult, const NVNsync *s, uint64_t timeout) {
    const sync_t *o = (const sync_t *)s;
#ifdef DM_GAME_DOOM
    if (!o->fenced) {   // bring-up: name the never-fenced sync and the game call site once per sync
        static const void *seen[16]; static int nseen;
        int k = 0; while (k < nseen && seen[k] != s) k++;
        if (k == nseen && nseen < 16) { seen[nseen++] = s; const void *ra = __builtin_return_address(0); module_t *m = module_of(ra);
            LOG("[nvn] SyncWait on never-fenced sync %p magic %#x timeout %llu from %s+%#llx", (const void *)s, o->magic, (unsigned long long)timeout, m ? m->name : "?", m ? (unsigned long long)((const uint8_t *)ra - m->base) : (unsigned long long)(uintptr_t)ra); }
    }
#endif
#ifdef DM_GAME_DOOM
    // A sync is a syncpoint threshold; a freshly initialised one has threshold 0, which is already reached, so waiting on
    // a never-fenced sync succeeds at once (DOOM polls its previous-frame sync before the first frame was ever fenced).
    if (!o->fenced) return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
#else
    if (!o->fenced) return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
#endif
#ifndef __OHOS__
    // [ETERNAL cmp16] DM_NVN_SYNC_XWAIT=1 (default 0; live via DM_CTL; DM_NVN_SYNC_XWAIT_MS cap, default 100): a wait with a timeout on a fence whose
    // submit is not translated yet first waits on the translation queue (as the OHOS path does), bounded by min(timeout, cap), then asks the GPU with
    // the rest of the timeout. Without it xbg_legacy_wait answers such a wait at once with TIMEOUT_EXPIRED (fence > submitted), even for an
    // infinite timeout; on the Switch the call blocks. That matters once the game runs a frame ahead of translation (DM_NVN_AHEAD=4): the
    // game's own fence waits (frame contexts, GetQueryResult with r_waitForQuery = nvnSyncWait(inf)) must hold it like on the hardware.
    // Counted in NVN PERF pace (sx_calls / sx_ms / sx_timeouts / untranslated: waits that found the target untranslated, with or without the switch).
    { static int sx = -1; static uint64_t sx_cap, sx_gen; const uint64_t cg = dm_ctl_gen ? dm_ctl_gen() : 0;
      if (sx < 0 || cg != sx_gen) { sx_gen = cg; char b1[32], b2[32]; const char *e = ctl_getenv("DM_NVN_SYNC_XWAIT", b1, sizeof b1), *m = ctl_getenv("DM_NVN_SYNC_XWAIT_MS", b2, sizeof b2);
          const int nv = e ? atoi(e) : DM_NVN_SYNC_XWAIT_DEFAULT; const uint64_t nc = (uint64_t)(m ? atoi(m) : 100) * 1000000ull;
          if (sx < 0 || nv != sx || nc != sx_cap) LOG("[nvn] DM_NVN_SYNC_XWAIT=%d (cap %llu ms)", nv, (unsigned long long)(nc / 1000000)); sx = nv; sx_cap = nc; }
      if (timeout && !x_sub_translated(o->fence)) { atomic_fetch_add(&g_pace_ctr[PC_SX_UNTR], 1);
          if (sx) { const uint64_t t0 = now_ns(), cap = timeout < sx_cap ? timeout : sx_cap; atomic_fetch_add(&g_pace_ctr[PC_SX_CALLS], 1);
              const int ok = x_wait_sub(o->fence, cap); const uint64_t used = now_ns() - t0; atomic_fetch_add(&g_pace_ctr[PC_SX_NS], used);
              if (!ok) atomic_fetch_add(&g_pace_ctr[PC_SX_TO], 1);
              if (timeout < 3600000000000ull) timeout = used >= timeout ? 0 : timeout - used; } } }
#endif
#ifdef __OHOS__   // 鸿蒙：先在翻译队列上等目标提交译完再问 GPU，并记等待统计（其他平台保持原逻辑）| HarmonyOS: wait on the translation queue for the target submit first, then ask the GPU, with wait statistics (other platforms keep the original logic)
    atomic_fetch_add(&g_gw_sync_n, 1); atomic_fetch_add(&g_gw_sync_lag, x_fence() - o->fence); if ((const void *)s == g_acq_sync) atomic_fetch_add(&g_gw_acq_n, 1); gw_report();
    if (mtl_wait(o->fence, 0)) { atomic_fetch_add(&g_gw_sync_hit, 1); return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED; }
    // 目标提交还没翻译到：先在翻译队列上睡等（不去反复抢引擎锁），再问引擎 GPU 做完没有
    // Target submit not yet translated: sleep on the translation queue first (instead of repeatedly taking the engine lock), then ask the engine whether the GPU is done
    XTRACE_BEGIN("dm-game-syncwait"); XTRACE_COUNT("dm-game-wait-target", o->fence); uint64_t t0 = now_ns(); int ok = !timeout || x_wait_sub(o->fence, timeout);
    if (ok) { uint64_t used = now_ns() - t0; ok = mtl_wait(o->fence, timeout >= 3600000000000ull ? timeout : used >= timeout ? 0 : timeout - used); }
    atomic_fetch_add(&g_gw_sync_ns, now_ns() - t0); XTRACE_END();
    return ok ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
#else
    if (g_gw_on < 0) { g_sync_lag = gw_env("DM_NVN_SYNC_LAG"); g_poll_us = gw_env("DM_NVN_POLL_US"); g_gw_on = gw_env("DM_NVN_GW_STATS") || g_sync_lag || g_poll_us > 0;
                       if (g_gw_on) LOG("[nvn] SyncWait knobs: stats=1 lag=%d poll_us=%d", g_sync_lag, g_poll_us); }
    if (!g_gw_on) {   // default: unchanged
        if (mtl_wait(o->fence, 0)) return NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED;
        return mtl_wait(o->fence, timeout) ? NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED : NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
    }
    uint64_t f = o->fence, p0 = atomic_load(&g_pf0), p1 = atomic_load(&g_pf1); int cls = p1 && f <= p1 ? 0 : p0 && f <= p0 ? 1 : 2;
    atomic_fetch_add(&g_gwa_calls[cls], 1); gwa_report();
    // Spin span: from the first not-done call on (sync, fence) to the call that sees it done, per waiting thread.
    static _Thread_local const void *sp_sync; static _Thread_local uint64_t sp_fence, sp_t0; static _Thread_local int sp_cls;
    if (cls == 1 && g_sync_lag && p1) {
        if (!x_wait_sub(f, timeout)) { atomic_fetch_add(&g_gwa_notdone[cls], 1); return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED; }   // still being translated
        f = p1; atomic_fetch_add(&g_gwa_lagged, 1);
    }
    int ok = mtl_wait(f, 0), immediate = ok;
    if (!ok && timeout) ok = mtl_wait(f, timeout);
    if (ok) { if (sp_sync == (const void *)s && sp_fence == o->fence) { atomic_fetch_add(&g_gwa_span_ns[sp_cls], now_ns() - sp_t0); sp_sync = NULL; }
              return immediate ? NVN_SYNC_WAIT_RESULT_ALREADY_SIGNALED : NVN_SYNC_WAIT_RESULT_CONDITION_SATISFIED; }
    atomic_fetch_add(&g_gwa_notdone[cls], 1);
    if (sp_sync != (const void *)s || sp_fence != o->fence) { sp_sync = s; sp_fence = o->fence; sp_t0 = now_ns(); sp_cls = cls; }
    if (!timeout && g_poll_us > 0) usleep((useconds_t)g_poll_us);
    return NVN_SYNC_WAIT_RESULT_TIMEOUT_EXPIRED;
#endif
}
// CPU 访问事件前解析覆盖该地址的延后 SignalEvent（安卓 Vulkan 后端 dm/gfx/vulkan/nvn_vk.c 给强定义）。这里是空的弱定义、不是弱声明：
// 苹果的链接器要求弱引用在链接时也要有定义，否则 Mac 宿主与 iOS 链接失败（_mtl_event_read 未定义）
// Resolves deferred SignalEvents covering the address before the CPU accesses an event (the Android Vulkan backend dm/gfx/vulkan/nvn_vk.c
// gives the strong definition). This is an empty weak definition, not a weak declaration: Apple's linker requires even a weak reference
// to resolve at link time, or the Mac host and the iOS app fail to link (_mtl_event_read undefined)
__attribute__((weak)) void mtl_event_read(const volatile uint32_t *val) { (void)val; }
NVN(nvnEventBuilderSetDefaults, void, NVNeventBuilder *b) { memset(b, 0, sizeof(ev_builder_t)); }
NVN(nvnEventBuilderSetStorage, void, NVNeventBuilder *b, const NVNmemoryPool *p, int64_t off) { *(ev_builder_t *)b = (ev_builder_t){(const pool_t *)p, off}; }
NVN(nvnEventInitialize, NVNboolean, NVNevent *e, const NVNeventBuilder *b) {
    const ev_builder_t *s = (const ev_builder_t *)b;
    if (!s->pool || !s->pool->mem) { LOG("【红】EventInitialize 没有存储"); return 0; }
    if (mtl_event_read) mtl_event_read((volatile uint32_t *)(s->pool->mem + s->off));
    *(ev_t *)e = (ev_t){MAGIC('E', 'V', 'N', 'T'), (volatile uint32_t *)(s->pool->mem + s->off)}; return 1;
}
NVN(nvnEventFinalize, void, NVNevent *e) { if (mtl_event_read) mtl_event_read(((ev_t *)e)->val); ((ev_t *)e)->magic = 0; }
// 后端若延后发布命令缓冲里的 SignalEvent（安卓 Vulkan，gfx-defer-events），读值前先让它落地；Metal 后端没有这个钩子
// 读事件计时只在鸿蒙做（只有鸿蒙汇报这些计数），其余平台照旧
// If the backend defers publishing command-buffer SignalEvents (Android Vulkan, gfx-defer-events), let it land before the read; the Metal backend has no such hook
// The event-read timing runs on HarmonyOS only (only HarmonyOS reports these counters); other platforms as before
#ifdef __OHOS__
NVN(nvnEventGetValue, uint32_t, const NVNevent *e) { if (mtl_event_read) { uint64_t t0 = now_ns(); mtl_event_read(((const ev_t *)e)->val); atomic_fetch_add(&g_gw_ev_ns, now_ns() - t0); atomic_fetch_add(&g_gw_ev_n, 1); } return *((const ev_t *)e)->val; }
#else
NVN(nvnEventGetValue, uint32_t, const NVNevent *e) { if (mtl_event_read) mtl_event_read(((const ev_t *)e)->val); return *((const ev_t *)e)->val; }
#endif
static void ev_signal(const ev_t *e, int mode, uint32_t v) { if (mtl_event_read) mtl_event_read(e->val); if (mode == NVN_EVENT_SIGNAL_MODE_ADD) *e->val += v; else *e->val = v; }
NVN(nvnEventSignal, void, NVNevent *e, NVNeventSignalMode m, uint32_t v) { ev_signal((const ev_t *)e, m, v); }

// ---------- 队列 ----------
// ---------- Queue ----------
#define QB(b) ((queue_builder_t *)(b))
NVN(nvnQueueBuilderSetDefaults, void, NVNqueueBuilder *b) {
    NVNdevice *dev = QB(b)->dev; memset(b, 0, sizeof(queue_builder_t)); QB(b)->dev = dev;
    QB(b)->cmd_sz = 65536; QB(b)->comp_sz = 262144; QB(b)->ctl_sz = 16384; QB(b)->flush = 4096;   // 设备默认值 | Device defaults
}
NVN(nvnQueueBuilderSetDevice, void, NVNqueueBuilder *b, NVNdevice *d) { QB(b)->dev = d; }
NVN(nvnQueueBuilderSetFlags, void, NVNqueueBuilder *b, int f) { QB(b)->flags = f; }
NVN(nvnQueueBuilderSetCommandMemorySize, void, NVNqueueBuilder *b, size_t n) { QB(b)->cmd_sz = n; }
NVN(nvnQueueBuilderSetComputeMemorySize, void, NVNqueueBuilder *b, size_t n) { QB(b)->comp_sz = n; }
NVN(nvnQueueBuilderSetControlMemorySize, void, NVNqueueBuilder *b, size_t n) { QB(b)->ctl_sz = n; }
NVN(nvnQueueBuilderSetCommandFlushThreshold, void, NVNqueueBuilder *b, size_t n) { QB(b)->flush = n; }
// 队列内存：命令 + 计算 + 控制三块之和按 4 KiB 取整（宿主不使用，只需游戏按此大小分配）
// Queue memory: the sum of the command + compute + control blocks rounded to 4 KiB (the host does not use it; the game only needs to allocate this size)
NVN(nvnQueueBuilderGetQueueMemorySize, size_t, const NVNqueueBuilder *b) {
    const queue_builder_t *o = (const queue_builder_t *)b;
    return (o->cmd_sz + o->comp_sz + o->ctl_sz + 4095) & ~(size_t)4095;
}
NVN(nvnQueueBuilderSetQueueMemory, void, NVNqueueBuilder *b, void *m, size_t n) { QB(b)->mem = m; QB(b)->mem_sz = n; }
NVN(nvnQueueInitialize, NVNboolean, NVNqueue *q, const NVNqueueBuilder *b) {
    *(queue_t *)q = (queue_t){MAGIC('Q', 'U', 'E', 'U'), ((const queue_builder_t *)b)->dev, 0};
    // [ETERNAL] NVN latches the raster flip (window origin) when a queue is initialized (nxnative: g_queue_origin_ll), not when
    // the device origin changes later: record the device origin seen here.
    { extern int dm_nvn_queue_origin; const dev_t_ *dv = (const dev_t_ *)((const queue_builder_t *)b)->dev; dm_nvn_queue_origin = dv ? (int)dv->origin : dm_nvn_window_origin;
      LOG("[nvn] QueueInitialize %p: window origin at queue init %s (device now %s)", (void *)q, dm_nvn_queue_origin ? "UPPER_LEFT" : "LOWER_LEFT", dm_nvn_window_origin ? "UPPER_LEFT" : "LOWER_LEFT"); }
    OLOG("QueueInitialize %p", (void *)q); return 1;
}
NVN(nvnQueueFinalize, void, NVNqueue *q) { ((queue_t *)q)->magic = 0; }
NVN(nvnQueueGetError, NVNqueueGetErrorResult, NVNqueue *q, NVNqueueErrorInfo *info) {
    (void)q; if (info) memset(info, 0, sizeof *info); return NVN_QUEUE_GET_ERROR_RESULT_GPU_NO_ERROR;
}
NVN(nvnQueueFlush, void, NVNqueue *q) { (void)q; }
NVN(nvnQueueFinish, void, NVNqueue *q) { (void)q; x_drain(); mtl_finish(); }

// ---------- 命令缓冲：录进游戏的命令内存，提交时执行 CPU 可见副作用 ----------
// ---------- Command buffer: record into the game's command memory, perform CPU-visible side effects at submit ----------
#define CB(c) ((cmd_t *)(c))
#define OP_RESERVE 24                             // 段尾永远留够一条 JUMP / END | Always keep enough room at the segment end for one JUMP / END

NVN(nvnCommandBufferInitialize, NVNboolean, NVNcommandBuffer *c, NVNdevice *d) {
    memset(c, 0, sizeof(cmd_t)); CB(c)->magic = MAGIC('C', 'M', 'D', 'B'); CB(c)->dev = d; return 1;
}
NVN(nvnCommandBufferFinalize, void, NVNcommandBuffer *c) { CB(c)->magic = 0; }
NVN(nvnCommandBufferSetMemoryCallback, void, NVNcommandBuffer *c, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC cb) { CB(c)->cb = cb; }
NVN(nvnCommandBufferSetMemoryCallbackData, void, NVNcommandBuffer *c, void *d) { CB(c)->cb_data = d; }
static uint8_t *align8(uint8_t *p) { return (uint8_t *)(((uintptr_t)p + 7) & ~(uintptr_t)7); }
// 诊断 DM_NVN_CMDSTAT=1：每 300 帧记一行命令录制的用量——每帧录了多少字节 / 多少条、游戏每次给多大一段命令内存、每帧补内存回调几次、宿主补段几次、
// 各类命令的条数与字节（找「我们的记录比真机命令大多少」）。只计数，不改录制 / 回放
// Diagnostic DM_NVN_CMDSTAT=1: every 300 frames log one line of command recording usage -- how many bytes / records were recorded per frame, how large a command memory segment the game gives each time, how many out-of-memory callbacks per frame, how many host-supplied segments,
// and the count and bytes of each command type (to find "how much larger our records are than real-device commands"). Counts only; does not change recording / replay
static struct { int on; uint64_t bytes, recs, grants, grant_bytes, grant_min, grant_max, cbs, hostseg, op_n[64], op_b[64], frame0, waste; } g_cs = { .on = -1 };
static pthread_mutex_t g_cs_mu = PTHREAD_MUTEX_INITIALIZER;
uint64_t dm_nvn_frame_count(void);
static int cs_on(void) { if (g_cs.on < 0) g_cs.on = getenv("DM_NVN_CMDSTAT") != NULL; return g_cs.on; }
static void cs_op(uint32_t op, uint32_t size) { if (!cs_on() || op >= 64) return; pthread_mutex_lock(&g_cs_mu); g_cs.op_n[op]++; g_cs.op_b[op] += size; pthread_mutex_unlock(&g_cs_mu); }
static void cs_dump(void) {   // 每帧调一次（出图处） | Called once per frame (at present)
    if (!cs_on()) return; uint64_t f = dm_nvn_frame_count(); if (f - g_cs.frame0 < 300) return;
    pthread_mutex_lock(&g_cs_mu); double n = (double)(f - g_cs.frame0); char top[700]; int k = 0; uint8_t used[64] = {0};
    for (int r = 0; r < 8; r++) { int bi = -1; for (int i = 0; i < 64; i++) if (!used[i] && g_cs.op_b[i] && (bi < 0 || g_cs.op_b[i] > g_cs.op_b[bi])) bi = i; if (bi < 0) break; used[bi] = 1;
        k += snprintf(top + k, sizeof top - k, " 命令%d：%.0f 条×%.0f 字节=%.1f KB；", bi, g_cs.op_n[bi] / n, (double)g_cs.op_b[bi] / (double)g_cs.op_n[bi], g_cs.op_b[bi] / n / 1024.0); }
    LOG("[nvn] 命令内存 至帧 %llu：每帧录 %.1f KB / %.0f 条；游戏给段 每帧 %.2f 次，每段 均 %.1f KB（最小 %.1f / 最大 %.1f）；补内存回调 每帧 %.2f 次；宿主补段 每帧 %.3f 次；换段丢弃的段尾 每帧 %.1f KB｜每帧%s",
        (unsigned long long)f, g_cs.bytes / n / 1024.0, g_cs.recs / n, g_cs.grants / n, g_cs.grants ? g_cs.grant_bytes / (double)g_cs.grants / 1024.0 : 0, g_cs.grant_min / 1024.0, g_cs.grant_max / 1024.0, g_cs.cbs / n, g_cs.hostseg / n, g_cs.waste / n / 1024.0, top);
    int on = g_cs.on; memset(&g_cs, 0, sizeof g_cs); g_cs.on = on; g_cs.frame0 = f; pthread_mutex_unlock(&g_cs_mu);
}
static void put_hdr(uint8_t *p, uint32_t op, uint32_t size) { op_hdr h = {op, size}; memcpy(p, &h, sizeof h); if (op) cs_op(op, size); }
// 新段：录制中则在旧段尾写 JUMP 接上
// New segment: if recording is in progress, write a JUMP at the end of the old segment to link it
static void cmd_new_segment(cmd_t *o, uint8_t *mem, size_t n) {
    uint8_t *start = align8(mem), *end = mem + n;
    if (o->recording && o->cur) { if (cs_on() && o->end > o->cur) { pthread_mutex_lock(&g_cs_mu); g_cs.waste += (uint64_t)(o->end - o->cur); pthread_mutex_unlock(&g_cs_mu); } put_hdr(o->cur, OP_JUMP, 16); memcpy(o->cur + 8, &start, 8); }
    o->cur = start; o->end = end;
#ifdef DM_GAME_DOOM
    o->seg = start;
#endif
}
// 游戏自己的命令内存用完时的宿主补段：游戏的补内存回调在它那块命令内存池分不出来时，会拿空池（p = NULL、n = 0）调 AddCommandMemory
//（88 级法师档开高级属性页：一帧里列表项很多，原实现在这里读 NULL+8 段错误）。我们的记录比真机 NVN 的命令大，游戏按真机用量留的预算不一定够，
// 所以这不是游戏的错误状态而是我们要兜住的：给一段宿主内存接着录。段在提交时就地回放，留 8 帧后回收（提交在录制之后同帧或下一帧）。
// Host-supplied segment when the game's own command memory runs out: when the game's out-of-memory callback cannot allocate from its command memory pool, it calls AddCommandMemory with an empty pool (p = NULL, n = 0)
// (opening the advanced stats page on the level 88 sorceress save: many list items in one frame, and the original implementation segfaulted here reading NULL+8). Our records are larger than real-device NVN commands, so the budget the game reserved for real-device usage is not necessarily enough,
// so this is not an error state of the game but something we must catch: provide a segment of host memory to keep recording. The segment is replayed in place at submit and reclaimed after being kept for 8 frames (submit is in the same frame as recording or the next one).
#define HOSTSEG_SZ (1u << 20)
#define HOSTSEG_MAX 64
uint64_t dm_nvn_frame_count(void);
static struct { uint8_t *mem; uint64_t frame; int busy; } g_hostseg[HOSTSEG_MAX];
static pthread_mutex_t g_hostseg_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *hostseg_take(void) {
    static unsigned total; uint64_t f = dm_nvn_frame_count(); uint8_t *m = NULL;
    pthread_mutex_lock(&g_hostseg_mu);
    for (int i = 0; i < HOSTSEG_MAX; i++) if (g_hostseg[i].busy && g_hostseg[i].frame + 8 < f) g_hostseg[i].busy = 0;
    for (int i = 0; i < HOSTSEG_MAX && !m; i++) if (!g_hostseg[i].busy) {
        if (!g_hostseg[i].mem) g_hostseg[i].mem = malloc(HOSTSEG_SZ);
        g_hostseg[i].busy = 1; g_hostseg[i].frame = f; m = g_hostseg[i].mem; }
    unsigned t = ++total;
    pthread_mutex_unlock(&g_hostseg_mu);
    if (!m) die("NVN 命令内存：游戏池已空，宿主补段 %d 段也用完（8 帧内）", HOSTSEG_MAX);
    if (t == 1 || t % 256 == 0) LOG("[nvn] 游戏的命令内存池已空，宿主补段（累计 %u 次，帧 %llu）", t, (unsigned long long)f);
    return m;
}
NVN(nvnCommandBufferAddCommandMemory, void, NVNcommandBuffer *c, const NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    const pool_t *pl = (const pool_t *)p;
    if (!pl || n < 64) { if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.hostseg++; pthread_mutex_unlock(&g_cs_mu); } cmd_new_segment(CB(c), hostseg_take(), HOSTSEG_SZ); return; }
    if (!pl->mem) { LOG("【红】AddCommandMemory 池没有 CPU 存储"); return; }
    if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.grants++; g_cs.grant_bytes += n; if (!g_cs.grant_min || n < g_cs.grant_min) g_cs.grant_min = n; if (n > g_cs.grant_max) g_cs.grant_max = n; pthread_mutex_unlock(&g_cs_mu); }
    cmd_new_segment(CB(c), pl->mem + off, n);
}
NVN(nvnCommandBufferAddControlMemory, void, NVNcommandBuffer *c, void *m, size_t n) { (void)c; (void)m; (void)n; }
// 取一条记录的空间；不够则按 NVN 约定回调游戏补命令内存
// Get space for one record; if not enough, call back into the game per the NVN convention to add command memory
static uint8_t *cmd_alloc(cmd_t *o, uint32_t size) {
    size = (size + 7) & ~7u;
    for (int tries = 0; !o->cur || o->cur + size + OP_RESERVE > o->end; tries++) {
        if (!o->cb || tries == 2) die("NVN 命令内存耗尽且无法补充（cb=%p）", (void *)o->cb);
        if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.cbs++; pthread_mutex_unlock(&g_cs_mu); }
        o->cb((NVNcommandBuffer *)o, NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY, size + OP_RESERVE, o->cb_data);
    }
    if (cs_on()) { pthread_mutex_lock(&g_cs_mu); g_cs.bytes += size; g_cs.recs++; pthread_mutex_unlock(&g_cs_mu); }
    uint8_t *p = o->cur; o->cur += size; put_hdr(p, 0, size); return p;
}
NVN(nvnCommandBufferBeginRecording, void, NVNcommandBuffer *c) {
    cmd_t *o = CB(c);
    if (o->recording) LOG("【红】BeginRecording 重入");
    o->recording = 1;
    uint8_t *p = cmd_alloc(o, 8); put_hdr(p, OP_BEGIN, 8); o->begin = p;
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL recxl] xbg_game.cpp (xbg_recxl_engine.h): record-time pre-translation of the handle just recorded, on this (game) thread; a no-op
// while DM_GFX_RECXL is off. Weak: absent in the Metal build and the graphics unit tests.
extern void xbg_recxl_record(const uint8_t *begin) __attribute__((weak));
#endif
NVN(nvnCommandBufferEndRecording, NVNcommandHandle, NVNcommandBuffer *c) {
    cmd_t *o = CB(c);
    uint8_t *p = cmd_alloc(o, 8); put_hdr(p, OP_END, 8);
    o->recording = 0;
#ifdef DM_GAME_ETERNAL
    if (xbg_recxl_record) xbg_recxl_record(o->begin);
#endif
    return (NVNcommandHandle)o->begin;
}
NVN(nvnCommandBufferIsRecording, NVNboolean, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->recording != 0; }
NVN(nvnCommandBufferCopyCommands, void, NVNcommandBuffer *c, int n, const NVNcommandHandle *h) {
    for (int i = 0; i < n; i++) { uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_CALL, 16); memcpy(p + 8, &h[i], 8); }
}
NVN(nvnCommandBufferSignalEvent, void, NVNcommandBuffer *c, const NVNevent *e, NVNeventSignalMode m, NVNeventSignalLocation loc, int flags, uint32_t v) {
    (void)loc; (void)flags;
    uint8_t *p = cmd_alloc(CB(c), 24); put_hdr(p, OP_SIGNAL_EVENT, 24);
    const ev_t *ev = (const ev_t *)e; volatile uint32_t *val = ev->val; uint32_t mm = m;
    memcpy(p + 8, &val, 8); memcpy(p + 16, &mm, 4); memcpy(p + 20, &v, 4);
}
NVN(nvnCommandBufferResetCounter, void, NVNcommandBuffer *c, NVNcounterType t) {
    uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_RESET_COUNTER, 16); uint64_t tt = t; memcpy(p + 8, &tt, 8);
}
NVN(nvnCommandBufferReportCounter, void, NVNcommandBuffer *c, NVNcounterType t, NVNbufferAddress a) {
    uint8_t *p = cmd_alloc(CB(c), 24); put_hdr(p, OP_REPORT_COUNTER, 24); uint64_t tt = t; memcpy(p + 8, &tt, 8); memcpy(p + 16, &a, 8);
}
NVN(nvnCommandBufferCopyBufferToBuffer, void, NVNcommandBuffer *c, NVNbufferAddress src, NVNbufferAddress dst, size_t n, int flags) {
    (void)flags;
    uint8_t *p = cmd_alloc(CB(c), 32); put_hdr(p, OP_COPY_B2B, 32); uint64_t nn = n;
    memcpy(p + 8, &src, 8); memcpy(p + 16, &dst, 8); memcpy(p + 24, &nn, 8);
}
// uniform 更新：数据在录制时拷进命令内存（NVN 语义：录制后调用方可改原数据），提交时写进缓冲
// uniform update: the data is copied into command memory at record time (NVN semantics: the caller may modify the original data after recording) and written into the buffer at submit
NVN(nvnCommandBufferUpdateUniformBuffer, void, NVNcommandBuffer *c, NVNbufferAddress buf, size_t bufsz, ptrdiff_t off, size_t n, const void *data) {
    (void)bufsz;
    uint32_t sz = (uint32_t)(24 + n);
    uint8_t *p = cmd_alloc(CB(c), sz); put_hdr(p, OP_UPDATE_UB, (sz + 7) & ~7u);
    uint64_t dst = buf + off, nn = n; memcpy(p + 8, &dst, 8); memcpy(p + 16, &nn, 8); memcpy(p + 24, data, n);
}

// ---------- 渲染命令：参数按 nvn_obj.h 的载荷格式录进命令内存，回放见 nvn_mtl.m ----------
// ---------- Render commands: parameters are recorded into command memory in the payload format of nvn_obj.h; for replay see nvn_mtl.m ----------
static void *rec(NVNcommandBuffer *c, uint32_t op, size_t payload) {
    uint32_t sz = (uint32_t)((8 + payload + 7) & ~(size_t)7);
    uint8_t *p = cmd_alloc(CB(c), sz); put_hdr(p, op, sz);
    memset(p + 8, 0, sz - 8);
    return p + 8;
}
#define REC(c, OP, T) ((T *)rec((c), (OP), sizeof(T)))
// [ETERNAL cmp16] DM_NVN_WAIT_EVENT=1 (default 0, read at record time, live via DM_CTL): record nvnCommandBufferWaitEvent as OP_X_WAIT_EVENT, which the
// engine replays as a wait for the event value (as the Switch GPU front end does). Eternal's render backend end-frame (main 0x3297924) records
// WaitEvent(event[n & 3], EQUAL, ++n) before its 13 submits and queues an upload record whose CPU worker (0x33a717c -> 0x33a7490: memcpy of
// textures / buffers from the staging ring, then nvnEventSignal) runs after submit: the GPU must not read that frame's uploaded data before the
// signal. A no-op wait let the GPU (and our snapshots) read the destinations before or while the worker rewrote them; DM_NVN_AHEAD=3 hid it with
// a ~20 ms translator gap per frame, AHEAD=4 removes the gap (flicker of lights / shadows / the weapon on the device, 2026-11-06).
NVN(nvnCommandBufferWaitEvent, void, NVNcommandBuffer *c, const NVNevent *e, NVNeventWaitMode m, uint32_t v) {
    static int on = -1; static uint64_t gen; const uint64_t cg = dm_ctl_gen ? dm_ctl_gen() : 0;
    if (on < 0 || cg != gen) { gen = cg; char b[16]; const char *x = ctl_getenv("DM_NVN_WAIT_EVENT", b, sizeof b); const int nv = x ? atoi(x) : DM_NVN_WAIT_EVENT_DEFAULT; if (on != nv) LOG("[nvn] DM_NVN_WAIT_EVENT=%d (command-buffer event waits %s)", nv, nv ? "replayed" : "ignored"); on = nv; }
    if (!on || !e) return;
    const ev_t *ev = (const ev_t *)e; *REC(c, OP_X_WAIT_EVENT, xbg_wait_event) = (xbg_wait_event){(uint64_t)(uintptr_t)ev->val, (uint32_t)m, v};
}
// 带数组的绑定记录按实际个数分配：前缀字段 + n 个元素（回放端只读前 n 个）。原先按最大个数定长记（绑顶点缓冲 272 字节、绑贴图 / 采样器 280 字节，
// 实际常只有 1–2 个），空尾占每帧命令字节的四到五成；88 级法师的高级属性页每帧录 12.5 MB，把游戏自己的命令内存池（约每帧 105 段 × 128 KB）用空
// Binding records with arrays are allocated by the actual count: prefix fields + n elements (the replay side reads only the first n). Previously they were recorded at fixed length for the maximum count (bind vertex buffers 272 bytes, bind textures / samplers 280 bytes,
// while there are usually only 1–2 in practice), and the empty tail took 40–50% of the command bytes per frame; the advanced stats page of the level 88 sorceress recorded 12.5 MB per frame, using up the game's own command memory pool (about 105 segments x 128 KB per frame)
#define RECN(c, OP, T, ARR, N) ((T *)rec((c), (OP), offsetof(T, ARR) + sizeof(((T *)0)->ARR[0]) * (size_t)(N)))
static void copy_view(view_t *dst, uint8_t *has, const NVNtextureView *v) { *has = v != NULL; if (v) *dst = *GVIEW(v); }
NVN(nvnCommandBufferSetRenderTargets, void, NVNcommandBuffer *c, int n, const NVNtexture *const *ct, const NVNtextureView *const *cv,
    const NVNtexture *dt, const NVNtextureView *dv) {
    if (n < 0 || n > 8) { LOG("【红】SetRenderTargets 数量 %d", n); n = n < 0 ? 0 : 8; }
    p_set_rt *r = REC(c, OP_SET_RT, p_set_rt); r->n = n;
    for (int i = 0; i < n; i++) { r->color[i] = ct ? snap_tex(ct[i]) : NULL; copy_view(&r->cview[i], &r->has_cview[i], cv ? cv[i] : NULL); }
    r->depth = snap_tex(dt); copy_view(&r->dview, &r->has_dview, dv);
}
NVN(nvnCommandBufferClearColor, void, NVNcommandBuffer *c, int index, const float *rgba, int mask) {
    p_clear_color *r = REC(c, OP_CLEAR_COLOR, p_clear_color); r->index = index; r->mask = mask; memcpy(r->rgba, rgba, 16);
}
NVN(nvnCommandBufferClearDepthStencil, void, NVNcommandBuffer *c, float depth, uint32_t dmask, int stencil, int smask) {
    p_clear_ds *r = REC(c, OP_CLEAR_DS, p_clear_ds); *r = (p_clear_ds){depth, (int)B(dmask), stencil, smask};
}
NVN(nvnCommandBufferSetViewports, void, NVNcommandBuffer *c, int first, int n, const float *v) {
    if (n < 0 || first + n > 16) { LOG("【红】SetViewports first=%d n=%d", first, n); return; }
#ifdef DM_GAME_DOOM
    // [DOOM] The Vulkan engine replays viewport 0 only (one viewport per pipeline): keep it, drop the others (logged once).
    if (first > 0 || n > 1) { static int once; if (!once++) LOG("[nvn] SetViewports first=%d n=%d: only viewport 0 is replayed", first, n); }
    if (first > 0 || n < 1) return;
    n = 1;
#endif
    p_viewports *r = REC(c, OP_VIEWPORTS, p_viewports); r->first = first; r->n = n;
    for (int i = 0; i < n; i++) memcpy(r->v[i], v + 4 * i, 16);
}
NVN(nvnCommandBufferSetScissor, void, NVNcommandBuffer *c, int x, int y, int w, int h) { *REC(c, OP_SCISSOR, p_scissor) = (p_scissor){x, y, w, h}; }
NVN(nvnCommandBufferSetDepthRange, void, NVNcommandBuffer *c, float n, float f) { *REC(c, OP_DEPTH_RANGE, p_depth_range) = (p_depth_range){n, f}; }
NVN(nvnCommandBufferBindProgram, void, NVNcommandBuffer *c, const NVNprogram *p, int stages) {
    *REC(c, OP_BIND_PROGRAM, p_bind_program) = (p_bind_program){snap_prog(p), stages};
}
static void bind_state(NVNcommandBuffer *c, int kind, const void *st, size_t n) { p_bind_state *r = REC(c, OP_BIND_STATE, p_bind_state); r->kind = kind; memcpy(r->bytes, st, n); }
NVN(nvnCommandBufferBindBlendState, void, NVNcommandBuffer *c, const NVNblendState *st) { bind_state(c, 0, st, sizeof(blend_st)); }
NVN(nvnCommandBufferBindColorState, void, NVNcommandBuffer *c, const NVNcolorState *st) { bind_state(c, 1, st, sizeof(color_st)); }
NVN(nvnCommandBufferBindChannelMaskState, void, NVNcommandBuffer *c, const NVNchannelMaskState *st) { bind_state(c, 2, st, sizeof(chmask_st)); }
NVN(nvnCommandBufferBindMultisampleState, void, NVNcommandBuffer *c, const NVNmultisampleState *st) { bind_state(c, 3, st, sizeof(ms_st)); }
NVN(nvnCommandBufferBindPolygonState, void, NVNcommandBuffer *c, const NVNpolygonState *st) { bind_state(c, 4, st, sizeof(poly_st)); }
NVN(nvnCommandBufferBindDepthStencilState, void, NVNcommandBuffer *c, const NVNdepthStencilState *st) { bind_state(c, 5, st, sizeof(ds_st)); }
NVN(nvnCommandBufferBindVertexAttribState, void, NVNcommandBuffer *c, int n, const NVNvertexAttribState *st) {
    if (n < 0 || n > 16) { LOG("【红】BindVertexAttribState n=%d", n); return; }
    p_bind_vattr *r = RECN(c, OP_BIND_VATTR, p_bind_vattr, st, n); r->first = 0; r->n = n; memcpy(r->st, st, 4 * n);
}
NVN(nvnCommandBufferBindVertexStreamState, void, NVNcommandBuffer *c, int n, const NVNvertexStreamState *st) {
    if (n < 0 || n > 16) { LOG("【红】BindVertexStreamState n=%d", n); return; }
    p_bind_vstream *r = RECN(c, OP_BIND_VSTREAM, p_bind_vstream, st, n); r->first = 0; r->n = n; memcpy(r->st, st, 8 * n);
}
NVN(nvnCommandBufferBindVertexBuffers, void, NVNcommandBuffer *c, int first, int n, const NVNbufferRange *rg) {
    if (n < 0 || first + n > 16) { LOG("【红】BindVertexBuffers first=%d n=%d", first, n); return; }
    p_bind_vbuf *r = RECN(c, OP_BIND_VBUF, p_bind_vbuf, r, n); r->first = first; r->n = n; memcpy(r->r, rg, sizeof *rg * n);
}
NVN(nvnCommandBufferBindUniformBuffer, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    *REC(c, OP_BIND_UBO, p_bind_buf) = (p_bind_buf){st, i, a, n};
}
NVN(nvnCommandBufferBindUniformBuffers, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *rg) {
    for (int i = 0; i < n; i++) *REC(c, OP_BIND_UBO, p_bind_buf) = (p_bind_buf){st, first + i, rg[i].address, rg[i].size};
}
NVN(nvnCommandBufferBindStorageBuffer, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNbufferAddress a, size_t n) {
    *REC(c, OP_BIND_SSBO, p_bind_buf) = (p_bind_buf){st, i, a, n};
}
NVN(nvnCommandBufferBindStorageBuffers, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNbufferRange *rg) {
    for (int i = 0; i < n; i++) *REC(c, OP_BIND_SSBO, p_bind_buf) = (p_bind_buf){st, first + i, rg[i].address, rg[i].size};
}
static void bind_handles(NVNcommandBuffer *c, int op, int st, int first, int n, const uint64_t *h) {
    if (n < 0 || n > 32) { LOG("【红】绑定句柄数 %d", n); return; }
    p_bind_handles *r = RECN(c, op, p_bind_handles, h, n); r->stage = st; r->first = first; r->n = n; memcpy(r->h, h, 8 * n);
}
// 图像（可写贴图）：句柄 = 贴图池号（GetImageHandle 原样返回；游戏不调 RegisterImage，图像与贴图共用登记）
// Image (writable texture): handle = texture pool index (GetImageHandle returns it as-is; the game does not call RegisterImage, images and textures share registration)
NVN(nvnCommandBufferBindImages, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNimageHandle *h) {
    bind_handles(c, OP_BIND_IMG, st, first, n, (const uint64_t *)h);
}
NVN(nvnCommandBufferBindSeparateTextures, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateTextureHandle *h) {
    bind_handles(c, OP_BIND_TEX, st, first, n, (const uint64_t *)h);
}
NVN(nvnCommandBufferBindSeparateSamplers, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNseparateSamplerHandle *h) {
    bind_handles(c, OP_BIND_SAMP, st, first, n, (const uint64_t *)h);
}
NVN(nvnCommandBufferBindSeparateSampler, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNseparateSamplerHandle h) {
    bind_handles(c, OP_BIND_SAMP, st, i, 1, &h.value);
}
NVN(nvnCommandBufferSetStencilValueMask, void, NVNcommandBuffer *c, NVNface f, int m) { *REC(c, OP_STENCIL, p_stencil) = (p_stencil){f, m, 0, 0, 0}; }
NVN(nvnCommandBufferSetStencilMask, void, NVNcommandBuffer *c, NVNface f, int m) { *REC(c, OP_STENCIL, p_stencil) = (p_stencil){f, 0, m, 0, 1}; }
NVN(nvnCommandBufferSetStencilRef, void, NVNcommandBuffer *c, NVNface f, int v) { *REC(c, OP_STENCIL, p_stencil) = (p_stencil){f, 0, 0, v, 2}; }
NVN(nvnCommandBufferSetPolygonOffsetClamp, void, NVNcommandBuffer *c, float fa, float un, float cl) {
    *REC(c, OP_POLY_OFFSET, p_poly_offset) = (p_poly_offset){fa, un, cl};
}
NVN(nvnCommandBufferDrawArrays, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, int first, int n) { *REC(c, OP_DRAW, p_draw) = (p_draw){pr, first, n}; }
NVN(nvnCommandBufferDrawElementsInstanced, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib,
    int bv, int bi, int inst) {
    *REC(c, OP_DRAW_IDX, p_draw_idx) = (p_draw_idx){pr, it, n, bv, bi, inst, ib};
}
NVN(nvnCommandBufferDispatchCompute, void, NVNcommandBuffer *c, int x, int y, int z) {
    // 跳板是尾跳（br），这里的返回地址就是游戏里的调用点
    // The thunk is a tail jump (br), so the return address here is the call site in the game
    *REC(c, OP_DISPATCH, p_dispatch) = (p_dispatch){x, y, z, (uint64_t)__builtin_return_address(0)};
}
NVN(nvnCommandBufferBarrier, void, NVNcommandBuffer *c, int bits) { *(int32_t *)rec(c, OP_BARRIER, 8) = bits; }
NVN(nvnCommandBufferSetTexturePool, void, NVNcommandBuffer *c, const NVNtexturePool *p) { REC(c, OP_SET_TEX_POOL, p_set_pool)->pool = (const dpool_t *)p; }
NVN(nvnCommandBufferSetSamplerPool, void, NVNcommandBuffer *c, const NVNsamplerPool *p) { REC(c, OP_SET_SAMP_POOL, p_set_pool)->pool = (const dpool_t *)p; }

NVN(nvnCommandBufferCopyBufferToTexture, void, NVNcommandBuffer *c, NVNbufferAddress src, const NVNtexture *t, const NVNtextureView *v,
    const NVNcopyRegion *r, int flags) {
    p_copy_b2t *o = REC(c, OP_COPY_B2T, p_copy_b2t); o->src = src; o->tex = snap_tex(t); copy_view(&o->view, &o->has_view, v); o->r = *r; o->flags = flags;
}
NVN(nvnCommandBufferCopyTextureToBuffer, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r,
    NVNbufferAddress dst, int flags) {
    p_copy_b2t *o = REC(c, OP_COPY_T2B, p_copy_b2t); o->src = dst; o->tex = snap_tex(t); copy_view(&o->view, &o->has_view, v); o->r = *r; o->flags = flags;
}
// 用给定值清贴图区域（浮点 / 无符号整数两版；mask = 通道写掩码）
// Clear a texture region with the given value (float / unsigned integer versions; mask = channel write mask)
NVN(nvnCommandBufferClearTexture, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const float *rgba, int mask) {
    p_clear_tex *o = REC(c, OP_CLEAR_TEX, p_clear_tex); o->tex = snap_tex(t); copy_view(&o->view, &o->has_view, v); o->r = *r; o->mask = mask; o->is_uint = 0; memcpy(o->c.f, rgba, 16);
}
NVN(nvnCommandBufferClearTextureui, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const uint32_t *rgba, int mask) {
    p_clear_tex *o = REC(c, OP_CLEAR_TEX, p_clear_tex); o->tex = snap_tex(t); copy_view(&o->view, &o->has_view, v); o->r = *r; o->mask = mask; o->is_uint = 1; memcpy(o->c.u, rgba, 16);
}
NVN(nvnCommandBufferCopyTextureToTexture, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNcopyRegion *sr,
    const NVNtexture *d, const NVNtextureView *dv, const NVNcopyRegion *dr, int flags) {
    p_copy_t2t *o = REC(c, OP_COPY_T2T, p_copy_t2t); o->src = snap_tex(s); o->dst = snap_tex(d);
    copy_view(&o->sv, &o->has_sv, sv); copy_view(&o->dv, &o->has_dv, dv); o->sr = *sr; o->dr = *dr; o->flags = flags;
}
#ifdef DM_GAME_DOOM
#define COPY_STRIDE_NOTE(c, f, st) (CB(c)->f = (int64_t)(st))   // [DOOM] GetCopyRowStride / GetCopyImageStride read them back
#else
#define COPY_STRIDE_NOTE(c, f, st) ((void)0)
#endif
NVN(nvnCommandBufferSetCopyRowStride, void, NVNcommandBuffer *c, ptrdiff_t st) { REC(c, OP_COPY_STRIDE, p_copy_stride)->stride = st; COPY_STRIDE_NOTE(c, row_stride, st); }
NVN(nvnCommandBufferSetCopyImageStride, void, NVNcommandBuffer *c, ptrdiff_t st) { REC(c, OP_COPY_IMAGE_STRIDE, p_copy_stride)->stride = st; COPY_STRIDE_NOTE(c, image_stride, st); }
NVN(nvnCommandBufferSetBlendColor, void, NVNcommandBuffer *c, const float *v) { memcpy(REC(c, OP_BLEND_COLOR, p_blend_color)->rgba, v, 16); }

// ---------- 状态对象：就地打包（nvn_obj.h） ----------
// ---------- State objects: packed in place (nvn_obj.h) ----------
#define ST(T, x) ((T *)(x))
NVN(nvnBlendStateSetDefaults, void, NVNblendState *s) { *ST(blend_st, s) = (blend_st){0, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_FUNC_ONE, NVN_BLEND_FUNC_ZERO, NVN_BLEND_EQUATION_ADD, NVN_BLEND_EQUATION_ADD}; }
NVN(nvnBlendStateSetBlendTarget, void, NVNblendState *s, int t) { ST(blend_st, s)->target = t; }
NVN(nvnBlendStateSetBlendFunc, void, NVNblendState *s, NVNblendFunc sr, NVNblendFunc dr, NVNblendFunc sa, NVNblendFunc da) {
    blend_st *o = ST(blend_st, s); o->src_rgb = sr; o->dst_rgb = dr; o->src_a = sa; o->dst_a = da;
}
NVN(nvnBlendStateSetBlendEquation, void, NVNblendState *s, NVNblendEquation er, NVNblendEquation ea) { ST(blend_st, s)->eq_rgb = er; ST(blend_st, s)->eq_a = ea; }
NVN(nvnColorStateSetDefaults, void, NVNcolorState *s) { *ST(color_st, s) = (color_st){0, NVN_LOGIC_OP_COPY, NVN_ALPHA_FUNC_ALWAYS}; }
NVN(nvnColorStateSetBlendEnable, void, NVNcolorState *s, int i, uint32_t en) {
    color_st *o = ST(color_st, s); if (i < 0 || i > 7) return;
    o->blend_en = B(en) ? (o->blend_en | 1u << i) : (o->blend_en & ~(1u << i));
}
NVN(nvnChannelMaskStateSetDefaults, void, NVNchannelMaskState *s) { ST(chmask_st, s)->mask = 0xffffffffu; }
NVN(nvnChannelMaskStateSetChannelMask, void, NVNchannelMaskState *s, int i, uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    if (i < 0 || i > 7) return;
    uint32_t m = (B(r) ? 1 : 0) | (B(g) ? 2 : 0) | (B(b) ? 4 : 0) | (B(a) ? 8 : 0);
    chmask_st *o = ST(chmask_st, s); o->mask = (o->mask & ~(0xfu << (4 * i))) | m << (4 * i);
}
NVN(nvnMultisampleStateSetDefaults, void, NVNmultisampleState *s) { memset(s, 0, sizeof(ms_st)); ST(ms_st, s)->enable = 1; }
NVN(nvnMultisampleStateSetMultisampleEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_st, s)->enable = B(e) != 0; }
NVN(nvnMultisampleStateSetSamples, void, NVNmultisampleState *s, int n) { ST(ms_st, s)->samples = (uint8_t)n; }
NVN(nvnMultisampleStateSetAlphaToCoverageEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_st, s)->a2c = B(e) != 0; }
NVN(nvnMultisampleStateSetSampleLocationsEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_st, s)->sl_en = B(e) != 0; }
NVN(nvnMultisampleStateSetSampleLocations, void, NVNmultisampleState *s, int start, int n, const float *v) { (void)s; (void)start; (void)n; (void)v; }
NVN(nvnPolygonStateSetDefaults, void, NVNpolygonState *s) { *ST(poly_st, s) = (poly_st){NVN_FACE_NONE, NVN_FRONT_FACE_CCW, NVN_POLYGON_MODE_FILL, 0}; }
NVN(nvnPolygonStateSetCullFace, void, NVNpolygonState *s, NVNface f) { ST(poly_st, s)->cull = f; }
NVN(nvnPolygonStateSetFrontFace, void, NVNpolygonState *s, NVNfrontFace f) { ST(poly_st, s)->front = f; }
NVN(nvnPolygonStateSetPolygonMode, void, NVNpolygonState *s, NVNpolygonMode m) { ST(poly_st, s)->mode = m; }
NVN(nvnPolygonStateSetPolygonOffsetEnables, void, NVNpolygonState *s, int e) { ST(poly_st, s)->offset_en = e; }
NVN(nvnDepthStencilStateSetDefaults, void, NVNdepthStencilState *s) {
    *ST(ds_st, s) = (ds_st){0, 1, NVN_DEPTH_FUNC_LESS, 0, NVN_STENCIL_FUNC_ALWAYS, NVN_STENCIL_FUNC_ALWAYS,
                            NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP, NVN_STENCIL_OP_KEEP};
}
NVN(nvnDepthStencilStateSetDepthTestEnable, void, NVNdepthStencilState *s, uint32_t e) { ST(ds_st, s)->dt = B(e) != 0; }
NVN(nvnDepthStencilStateSetDepthWriteEnable, void, NVNdepthStencilState *s, uint32_t e) { ST(ds_st, s)->dw = B(e) != 0; }
NVN(nvnDepthStencilStateSetDepthFunc, void, NVNdepthStencilState *s, NVNdepthFunc f) { ST(ds_st, s)->df = f; }
NVN(nvnDepthStencilStateSetStencilTestEnable, void, NVNdepthStencilState *s, uint32_t e) { ST(ds_st, s)->st = B(e) != 0; }
NVN(nvnDepthStencilStateSetStencilFunc, void, NVNdepthStencilState *s, NVNface f, NVNstencilFunc fn) {
    ds_st *o = ST(ds_st, s); if (f & NVN_FACE_FRONT) o->sf_f = fn; if (f & NVN_FACE_BACK) o->sf_b = fn;
}
NVN(nvnDepthStencilStateSetStencilOp, void, NVNdepthStencilState *s, NVNface f, NVNstencilOp fail, NVNstencilOp zfail, NVNstencilOp zpass) {
    ds_st *o = ST(ds_st, s);
    if (f & NVN_FACE_FRONT) { o->fail_f = fail; o->zfail_f = zfail; o->zpass_f = zpass; }
    if (f & NVN_FACE_BACK) { o->fail_b = fail; o->zfail_b = zfail; o->zpass_b = zpass; }
}
NVN(nvnVertexAttribStateSetDefaults, void, NVNvertexAttribState *s) { *ST(va_st, s) = (va_st){0, 0, 0}; }
NVN(nvnVertexAttribStateSetFormat, void, NVNvertexAttribState *s, NVNformat f, ptrdiff_t off) {
    if (off < 0 || off >= (1 << 19)) LOG("【红】顶点属性偏移 %td 超出打包范围", off);
    ST(va_st, s)->fmt = f; ST(va_st, s)->offset = (uint32_t)off;
}
NVN(nvnVertexAttribStateSetStreamIndex, void, NVNvertexAttribState *s, int i) { ST(va_st, s)->stream = i; }
NVN(nvnVertexStreamStateSetDefaults, void, NVNvertexStreamState *s) { *ST(vs_st, s) = (vs_st){0, 0}; }
NVN(nvnVertexStreamStateSetStride, void, NVNvertexStreamState *s, ptrdiff_t st) { ST(vs_st, s)->stride = (uint32_t)st; }
NVN(nvnVertexStreamStateSetDivisor, void, NVNvertexStreamState *s, int d) { ST(vs_st, s)->divisor = d; }

static _Atomic uint64_t g_sub_wall_ns, g_sub_cpu_ns, g_sub_instr;   // 提交（不含出图）的墙钟 / 本线程 CPU 时间 / 本线程退休指令数（逐帧取走） | Wall clock / this thread's CPU time / this thread's retired instruction count for submit (excluding present) (taken away per frame)
static _Atomic uint64_t g_cum_sub_instr, g_cum_sub_cpu_ns;   // 同上累计（每 300 帧汇总「翻译」行取差，真机经日志口读：每次绘制指令数 / 每帧提交 CPU） | Cumulative versions of the above (the 「翻译」(translation) summary row every 300 frames takes the difference; on a real device read through the log port: instructions per draw / submit CPU per frame)
extern int thread_selfcounts(int type, void *buf, size_t nbytes);   // 本线程累计 {指令, 周期}（libSystem 私有接口，Mac / iOS 都有） | This thread's cumulative {instructions, cycles} (libSystem private interface, present on both Mac and iOS)
static uint64_t thr_instr(void) { uint64_t c[2] = {0, 0}; thread_selfcounts(1, c, sizeof c); return c[0]; }
// 提交路径的补充读数（真机 Metal 4 指令数 −18% 而提交 CPU 时间 +49%，要分清是内核态、执行效率还是被降频）：
// 本线程周期数（同一接口的第二项）、内核态 CPU 时间（THREAD_BASIC_INFO）、墙钟
// Supplementary readings for the submit path (on a real device Metal 4 instruction count is -18% while submit CPU time is +49%; need to tell apart kernel mode, execution efficiency, or frequency throttling):
// this thread's cycle count (the second item of the same interface), kernel-mode CPU time (THREAD_BASIC_INFO), wall clock
static void thr_counts(uint64_t *instr, uint64_t *cyc) { uint64_t c[2] = {0, 0}; thread_selfcounts(1, c, sizeof c); *instr = c[0]; *cyc = c[1]; }
static uint64_t thr_sys_ns(void) {
    thread_basic_info_data_t bi; mach_msg_type_number_t n = THREAD_BASIC_INFO_COUNT; mach_port_t me = mach_thread_self(); uint64_t r = 0;
    if (thread_info(me, THREAD_BASIC_INFO, (thread_info_t)&bi, &n) == KERN_SUCCESS) r = (uint64_t)bi.system_time.seconds * 1000000000ull + (uint64_t)bi.system_time.microseconds * 1000ull;
    mach_port_deallocate(mach_task_self(), me); return r;
}
static _Atomic uint64_t g_cum_sub_cyc, g_cum_sub_sys_ns, g_cum_sub_wall_ns;
static _Atomic uint64_t g_nvn_ns;   // 本帧在提交 / 出图里花的宿主时间（回放编码 + 出图），计时埋点用 | Host time spent in submit / present this frame (replay encoding + present), used by the timing instrumentation

// ---------- 生命周期：dm_gfx_suspend（nvn_host.c since 7.3б）：the HLE's submits / presents pass its gate (nvn_gfx_enter / _leave) ----------
void nvn_gfx_enter(void); void nvn_gfx_leave(void);
#define gfx_enter nvn_gfx_enter
#define gfx_leave nvn_gfx_leave
// 一条实时线程的声明状态：游戏主线程（取图处）与翻译线程（帧边界）各一份，按各自每帧 CPU 自动调整（见 nvn_present.c set_time_constraint_comp）
// Declaration state of one real-time thread: one each for the game main thread (at acquire, nvn_present.c nvn_ps_rt_main) and the translation thread (at frame boundaries), each adjusted automatically from its own per-frame CPU
static nvn_rt_decl g_rt_xlat = {.who = "翻译线程"};
// ---------- 翻译队列（B 方案第二期）：提交 / 出图 / 设帧号按序排给翻译线程，游戏线程只登记、立刻返回 ----------
// 游戏逻辑与上一帧的翻译（回放 + Metal 编码）重叠。栅栏值 = 已入队的提交数：Metal 层每次提交恰好 ++g_fence、g_done 只在已提交的命令缓冲
// 完成时推进，所以等栅栏 f 就是等「f 翻译完且 GPU 做完」——游戏按栅栏回收命令内存、改写对象时翻译线程早已读完。
// 出图票号换成本队列的任务号：取图处先等该任务执行完，再按它换来的出图线程票号等。设帧号也排队：回放按帧号重置泛光取样等状态，
// 不能在翻译途中被游戏线程改掉。DM_NVN_SYNC=1：任务在调用线程上当场执行（同一个执行函数），作对照与量测基准。
// ---------- Translation queue (plan B, phase 2): submit / present / set-frame-number are queued in order to the translation thread; the game thread only records them and returns at once ----------
// Game logic overlaps the previous frame's translation (replay + Metal encoding). Fence value = number of submits enqueued: the Metal layer does ++g_fence exactly once per submit and g_done advances only when a committed command buffer
// completes, so waiting for fence f means waiting until "f is translated and the GPU is done"; by the time the game reclaims command memory or rewrites objects by fence, the translation thread has long finished reading them.
// Present tickets become this queue's job numbers: acquire first waits for that job to run, then waits on the present thread ticket it was swapped for. Setting the frame number is queued too: replay resets bloom sampling and other state by frame number,
// which must not be changed by the game thread in the middle of translation. DM_NVN_SYNC=1: jobs run in place on the calling thread (the same execution function), as the control and measurement baseline.
enum { XJ_SUBMIT, XJ_PRESENT, XJ_FRAME };
typedef struct { int kind, n; uint64_t *h; const tex_t *tex; double period; int crop[4]; uint64_t frame, sub, host; } xjob;   // host：入队时锁存的宿主画法开关 | host: host drawing switches latched at enqueue
#define XQ 32
#define XTK 1024
static xjob g_xq[XQ]; static uint64_t g_xq_in, g_xq_done, g_xsub_done;   // g_xsub_done：已翻译完的提交号（栅栏值） | g_xsub_done: the last submit number translated (fence value)   // 入队任务数 / 已执行任务数（任务号从 1 计） | Jobs enqueued / jobs executed (job numbers start at 1)
static struct { uint64_t job, tk; } g_xtk[XTK];               // 出图任务号 → 出图线程票号 | Present job number -> present thread ticket
static pthread_mutex_t g_xmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_xcv = PTHREAD_COND_INITIALIZER;
#ifdef __OHOS__
// 只在队列锁下传递诊断帧号，不从翻译线程读取游戏线程的 nvn_ps_frame。
// Propagate the diagnostic frame epoch under the queue lock; never read the game's nvn_ps_frame from translation.
static uint64_t g_x_trace_frame;
#endif
static int g_x_sync; static pthread_t g_x_thr; static mach_port_t g_x_port;   // 翻译线程（策略读数用） | Translation thread (for policy readings)
#ifdef __ANDROID__
// [ETERNAL][cpu-pin] vulkan_present.cpp: re-pin the translation thread at the start of every submit (DM_PIN_KICK, default on) and register it for DM_PIN_TRACE. Weak: absent builds skip it.
void dm_pin_kick(void) __attribute__((weak)); void dm_pin_translator_start(void) __attribute__((weak));
#endif
#ifdef __ANDROID__
// [ETERNAL][measure] A0: where the translation thread runs and at what clock. Per submit: the core it finished on (sched_getcpu), a migration if it
// started elsewhere, the CPU time it used there; dm_cpu_cur_khz (perf_android.c, re-read at most once a second per core) weights into an average clock
// (the Apple cycle counters behind "平均主频" read 0 on Android). Written by the translation thread only, read by tsummary (every 300 frames).
int dm_cpu_cur_khz(int cpu) __attribute__((weak)); int dm_sysfs_window(char *out, size_t cap) __attribute__((weak));
#define XCORES 16
static _Atomic uint64_t g_xc_n[XCORES], g_xc_ns[XCORES], g_xc_mig, g_xc_fw, g_xc_fwns;
static void xlat_core_note(int c0, uint64_t dc) {
    int c1 = sched_getcpu(); if (c1 < 0 || c1 >= XCORES) c1 = XCORES - 1;
    atomic_fetch_add_explicit(&g_xc_n[c1], 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_xc_ns[c1], dc, memory_order_relaxed);
    if (c0 != c1) atomic_fetch_add_explicit(&g_xc_mig, 1, memory_order_relaxed);
    int k = dm_cpu_cur_khz ? dm_cpu_cur_khz(c1) : -1;
    if (k > 0) { atomic_fetch_add_explicit(&g_xc_fw, (uint64_t)k * dc, memory_order_relaxed); atomic_fetch_add_explicit(&g_xc_fwns, dc, memory_order_relaxed); }
}
#endif
static void x_submit(const uint64_t *h, int n, uint64_t sub, uint64_t host) {
    mtl_host_apply(host);
#ifdef __ANDROID__
    if (dm_pin_kick) dm_pin_kick();   // HyperOS hands the mask back within about a frame, so the once-per-present check left a whole frame on the mid cores | HyperOS resets the mask within a frame; the once-per-present check left whole frames on mid cores
    int xcpu0 = sched_getcpu();   // [ETERNAL][measure] the core this submit started on (after the re-pin)
#endif
#ifdef __OHOS__
    { void front_pin_check(void); front_pin_check(); }   // 系统改回可用核就再绑 | re-pin if the system changed the allowed cores
#endif
    uint64_t t0 = now_ns(), c0 = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID), i0, y0, s0 = thr_sys_ns(); thr_counts(&i0, &y0);
    mtl_sub_begin();
    mtl_sub_index(h, n);
    for (int i = 0; i < n; i++) { mtl_exec_rest(h + i + 1, n - i - 1); mtl_exec((const uint8_t *)h[i]); }
    mtl_exec_rest(NULL, 0);
    uint64_t f = mtl_sub_commit();
    if (f != sub) { static int red; if (!red++) LOG("【红】翻译队列：第 %llu 次提交的 Metal 栅栏是 %llu，栅栏与提交数对不上，游戏等同步会提前 / 推迟放行", (unsigned long long)sub, (unsigned long long)f); }
    snap_tick(sub);
    uint64_t dw = now_ns() - t0;
    atomic_fetch_add(&g_nvn_ns, dw); atomic_fetch_add(&g_sub_wall_ns, dw);
    uint64_t i1, y1; thr_counts(&i1, &y1); uint64_t c1 = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID), dc = c1 - c0, di = i1 - i0;
    XTRACE_COUNT("dm-x-submit-cpu-us", c0 && c1 >= c0 ? (int64_t)(dc / 1000) : -1);
    atomic_fetch_add(&g_cum_sub_cyc, y1 - y0); atomic_fetch_add(&g_cum_sub_sys_ns, thr_sys_ns() - s0); atomic_fetch_add(&g_cum_sub_wall_ns, dw);
    atomic_fetch_add(&g_sub_cpu_ns, dc); atomic_fetch_add(&g_cum_sub_cpu_ns, dc);
#ifdef __ANDROID__
    xlat_core_note(xcpu0, dc);
#endif
    atomic_fetch_add(&g_sub_instr, di); atomic_fetch_add(&g_cum_sub_instr, di);
}
static void x_run(const xjob *j, uint64_t job) {
    XTRACE_COUNT("dm-x-run-job", job); XTRACE_COUNT("dm-x-run-sub", j->sub); XTRACE_COUNT("dm-x-run-frame", j->frame);
    if (j->kind == XJ_SUBMIT) { XTRACE_BEGIN("dm-x-submit"); x_submit(j->h, j->n, j->sub, j->host); free(j->h); XTRACE_END(); }
    else if (j->kind == XJ_PRESENT) {
#ifdef __OHOS__
        { void front_gtx_frame(void); front_gtx_frame(); }
#endif
        XTRACE_BEGIN("dm-x-present"); uint64_t tk = mtl_present(j->tex, j->period, j->crop); XTRACE_END(); pthread_mutex_lock(&g_xmu); g_xtk[job % XTK].job = job; g_xtk[job % XTK].tk = tk; pthread_mutex_unlock(&g_xmu); }
    else {
        XTRACE_BEGIN("dm-x-frame");
        // 按同一线程的累计CPU差统计整个翻译帧（回放、出图均含）；不把GPU/交换链等待当CPU负载。
        // Difference this thread's cumulative CPU across whole translation frames (replay and present); GPU/swapchain waits are not CPU load.
        if (!g_x_sync && nvn_ps_pace_adapt_enabled()) {
            static nvn_frame_cpu_window sample; double ms;
            uint64_t cpu = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID);
            if (!cpu || cpu < sample.previous) atomic_store(&nvn_ps_xcpu_ms, -1);   // 读钟失败/重置后不沿用旧负载 | Do not retain stale load after clock failure/reset
            if (nvn_frame_cpu_sample(&sample, cpu, &ms)) atomic_store(&nvn_ps_xcpu_ms, ms);
        }
        mtl_set_frame(j->frame);
        // 翻译线程与游戏主线程同级：时间约束（实时）线程，周期 = 出图周期，计算量按本线程每帧 CPU 的 p90 自动声明（同取图处的主线程；确定性时钟下不声明）
        // The translation thread has the same standing as the game main thread: a time-constraint (real-time) thread, period = present period, computation declared automatically from the p90 of this thread's per-frame CPU (same as the main thread at acquire; not declared under the deterministic clock)
        uint64_t pn = (uint64_t)(j->period * 1e9); static uint64_t rt_p;
        if (!g_x_sync && !dm_detclock_enabled()) { if (pn && rt_p != pn) { rt_p = pn; nvn_ps_rt_declare(&g_rt_xlat, pn); } nvn_ps_rt_tick(&g_rt_xlat, pn); }
        XTRACE_END();
    }
}
static void *x_thread(void *a) {
    (void)a;
#ifdef __APPLE__
    pthread_setname_np("nvn-translate");
#else
    // 安卓命名接口要求线程句柄，优先级在目标线程设置。
    // Android naming takes a thread handle; apply priority on the target thread.
    pthread_setname_np(pthread_self(), "nvn-translate");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#ifdef __ANDROID__
    if (dm_pin_translator_start) dm_pin_translator_start();   // [ETERNAL][cpu-pin] tid for DM_PIN_TRACE / the ADPF session, one-shot uclamp try
#endif
#ifdef __OHOS__
    { void front_pin_fast(const char *who); void front_gtx_register(int); front_pin_fast("nvn-translate"); front_gtx_register(1); }   // 鸿蒙：翻译线程绑到最高频的核（调度器一直放在中核）| HarmonyOS: pin the translation thread to the fastest cores (the scheduler kept it on mid cores)
#endif
#endif
    g_x_port = pthread_mach_thread_np(pthread_self());
    pthread_mutex_lock(&g_xmu);
    for (;;) {
        while (g_xq_done == g_xq_in) pthread_cond_wait(&g_xcv, &g_xmu);
        uint64_t job = g_xq_done + 1; xjob j = g_xq[job % XQ];
        pthread_mutex_unlock(&g_xmu);
        x_run(&j, job);
        pthread_mutex_lock(&g_xmu);
        g_xq_done = job; XTRACE_COUNT("dm-x-done-job", job);
        if (j.kind == XJ_SUBMIT) { g_xsub_done = j.sub; XTRACE_COUNT("dm-x-sub-done", g_xsub_done); } pthread_cond_broadcast(&g_xcv);
    }
    return NULL;
}
// [ETERNAL route B 3.4] DM_VK_NATIVE=1 + DM_VK_NATIVE_NONVN bit 8 (host/hle_etr_vkn_nonvn.c, set in route B's boot): the translation thread is
// never started; a job that still reaches the queue runs in place on the caller (as DM_NVN_SYNC=1) and is counted (dm_nvn_x_jobs_inline).
// dm_nvn_x_started: 1 once the thread exists (route B's census line "translator thread not started" reads it).
int dm_nvn_x_nothread, dm_nvn_x_started;
_Atomic uint64_t dm_nvn_x_jobs_inline;
static void x_start(void) {
    if (dm_nvn_x_nothread) { g_x_sync = 1; LOG("【红】[nvn] DM_VK_NATIVE_NONVN: a job reached the translator's queue: the translation thread is NOT started, the job runs in place (route B counts it)"); return; }
    const char *e = getenv("DM_NVN_SYNC"); g_x_sync = e && atoi(e);
    if (g_x_sync) { LOG("[nvn] DM_NVN_SYNC=1：翻译在提交线程上同步做（对照档）"); return; }
    pthread_attr_t at; pthread_attr_init(&at);
#ifdef __APPLE__
    pthread_attr_set_qos_class_np(&at, QOS_CLASS_USER_INTERACTIVE, 0);
#endif
    pthread_attr_setstacksize(&at, 8 << 20);
    pthread_t t; if (pthread_create(&g_x_thr, &at, x_thread, NULL)) { LOG("【红】翻译线程起不来，改为同步翻译"); g_x_sync = 1; } else { dm_nvn_x_started = 1; LOG("[nvn] 翻译线程已起：提交 / 出图在翻译线程上按序执行（队列 %d 项）", XQ); }
    pthread_attr_destroy(&at);
}
static uint64_t x_push(xjob *j) {   // 返回任务号 | Returns the job number
    static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, x_start);
    pthread_mutex_lock(&g_xmu);
    while (g_xq_in - g_xq_done >= XQ) pthread_cond_wait(&g_xcv, &g_xmu);
    if (j->kind == XJ_SUBMIT) j->sub = atomic_fetch_add(&g_x_subs, 1) + 1;
    uint64_t job = ++g_xq_in;
#ifdef __OHOS__
    if (j->kind == XJ_FRAME) g_x_trace_frame = j->frame; else j->frame = g_x_trace_frame;
#endif
    XTRACE_COUNT("dm-x-enqueue-job", job); XTRACE_COUNT("dm-x-enqueue-kind", j->kind);
    XTRACE_COUNT("dm-x-enqueue-sub", j->sub); XTRACE_COUNT("dm-x-enqueue-frame", j->frame);
    if (g_x_sync) {   // 当场执行：单线程提交时与旧路径同序 | Run in place: with single-thread submission the order is the same as the old path
        if (dm_nvn_x_nothread) atomic_fetch_add(&dm_nvn_x_jobs_inline, 1);   // [ETERNAL route B 3.4]
        pthread_mutex_unlock(&g_xmu); x_run(j, job); pthread_mutex_lock(&g_xmu);
        g_xq_done = job; XTRACE_COUNT("dm-x-done-job", job); pthread_cond_broadcast(&g_xcv);
    } else { g_xq[job % XQ] = *j; pthread_cond_broadcast(&g_xcv); }
    pthread_mutex_unlock(&g_xmu);
    return job;
}
static void x_wait(uint64_t job) { pthread_mutex_lock(&g_xmu); while (g_xq_done < job) pthread_cond_wait(&g_xcv, &g_xmu); pthread_mutex_unlock(&g_xmu); }
// [ETERNAL] x_wait with a timeout (ns): 1 = the job was executed (DM_NVN_AHEAD). Translation can itself wait for the GPU (slot reuse), and
// GPU work can wait for something the game does next: an unbounded wait here could stall all three (seen: VK_ERROR_DEVICE_LOST).
static int x_wait_for(uint64_t job, uint64_t timeout) {
    pthread_mutex_lock(&g_xmu); int ok = 1;
    if (g_xq_done < job) { struct timespec d; clock_gettime(CLOCK_REALTIME, &d); uint64_t ns = (uint64_t)d.tv_nsec + timeout % 1000000000ull; d.tv_sec += (time_t)(timeout / 1000000000ull + ns / 1000000000ull); d.tv_nsec = (long)(ns % 1000000000ull);
        while (g_xq_done < job) if (pthread_cond_timedwait(&g_xcv, &g_xmu, &d)) { ok = g_xq_done >= job; break; } }
    pthread_mutex_unlock(&g_xmu); return ok;
}
static void x_drain(void) { pthread_mutex_lock(&g_xmu); uint64_t job = g_xq_in; pthread_mutex_unlock(&g_xmu); x_wait(job); }
void nvn_hle_gfx_drain(void);
void nvn_hle_gfx_drain(void) { x_drain(); mtl_drain(); }   // [7.3б] nvn_host.c dm_gfx_suspend (the HLE path): the translation queue + the translator's GPU work
static uint64_t x_fence(void) { return atomic_load(&g_x_subs); }
// 等翻译线程把第 sub 次提交翻完（栅栏值 ≤ 已翻译数才去问引擎）；timeout 纳秒，超时返回 0。同步翻译模式提交当场执行，不用等
// Wait until the translation thread has translated submit number `sub` (the engine is asked about a fence only once it has been translated); timeout in ns, returns 0 on timeout.
// In synchronous translation mode submits execute in place, so there is nothing to wait for
static int x_wait_sub(uint64_t sub, uint64_t timeout) {
    if (g_x_sync) return 1;
    XTRACE_BEGIN("dm-x-wait-sub"); XTRACE_COUNT("dm-x-wait-target", sub);
    pthread_mutex_lock(&g_xmu); int ok = 1;
    XTRACE_COUNT("dm-x-wait-done-in", g_xsub_done);
    if (g_xsub_done < sub) {
        if (timeout >= 3600000000000ull) while (g_xsub_done < sub) pthread_cond_wait(&g_xcv, &g_xmu);
        else { struct timespec d; clock_gettime(CLOCK_REALTIME, &d); uint64_t ns = (uint64_t)d.tv_nsec + timeout % 1000000000ull; d.tv_sec += (time_t)(timeout / 1000000000ull + ns / 1000000000ull); d.tv_nsec = (long)(ns % 1000000000ull);
            while (g_xsub_done < sub) if (pthread_cond_timedwait(&g_xcv, &g_xmu, &d)) { ok = g_xsub_done >= sub; break; } }
    }
    XTRACE_COUNT("dm-x-wait-done-out", g_xsub_done);
    pthread_mutex_unlock(&g_xmu); XTRACE_END(); return ok;
}
static int x_sub_translated(uint64_t sub) { if (g_x_sync) return 1; pthread_mutex_lock(&g_xmu); const int ok = g_xsub_done >= sub; pthread_mutex_unlock(&g_xmu); return ok; }   // [ETERNAL cmp16]
static uint64_t x_present_ticket(uint64_t job) {   // 出图任务执行完后换来的出图线程票号（0 = 那次出图被丢弃，不用等） | Present thread ticket obtained after the present job runs (0 = that present was dropped, nothing to wait for)
    x_wait(job);
    pthread_mutex_lock(&g_xmu); uint64_t tk = g_xtk[job % XTK].job == job ? g_xtk[job % XTK].tk : 0; int lost = g_xtk[job % XTK].job != job; pthread_mutex_unlock(&g_xmu);
    if (lost) { static int red; if (!red++) LOG("【红】翻译队列：出图任务 %llu 的票号已被覆盖（票号表 %d 项不够），这次取图不等出图线程", (unsigned long long)job, XTK); }
    return tk;
}
#ifdef DM_GAME_DOOM
static _Atomic int g_fs_seen;
static void fs_scan(const uint8_t *pc, uint64_t fence, int depth);
#endif
NVN(nvnQueueSubmitCommands, void, NVNqueue *q, int n, const NVNcommandHandle *h) {
    gfx_enter();
    ((queue_t *)q)->submits++;
    xjob j = {XJ_SUBMIT, n, n > 0 ? malloc((size_t)n * sizeof *h) : NULL};   // 句柄数组是游戏的，入队时拷一份 | The handle array belongs to the game; copy it when enqueuing
    if (n > 0) memcpy(j.h, h, (size_t)n * sizeof *h);
    j.host = mtl_host_latch();
    x_push(&j);
#ifdef DM_GAME_DOOM
    // [DOOM] nvnCommandBufferFenceSync records: fence their syncs with this submit (j.sub, set by x_push). The game's handle array is
    // still ours during the call (the queued copy may already be freed by the translation thread).
    if (atomic_load(&g_fs_seen)) for (int i = 0; i < n; i++) fs_scan((const uint8_t *)(uintptr_t)h[i], j.sub, 0);
#endif
    gfx_leave();
}

// 只影响 GPU 状态 / 只在 GPU 上执行的命令：空设备只计数（跳板已计）。
// SetPatchSize、MultiDrawArrays / ElementsIndirectCount、DownsampleTextureView 不在这里：营地 / 野外 / NPC 对话 / 秘境 90 层共约 4.2 万帧调用 0 次，
// 改走未实现桩（调到即报红），免得哪天真被调到时静默漏画。
// Commands that only affect GPU state / only run on the GPU: the null device only counts them (the trampoline already counted).
// SetPatchSize, MultiDrawArrays / ElementsIndirectCount and DownsampleTextureView are not here: across camp / wilderness / NPC dialog / Rift level 90, about 42,000 frames in total, they were called 0 times,
// so they go to unimplemented stubs (red when called), to avoid silently missing draws if they are ever really called.
static void nvn_nop(void) {}
static const char *const g_nops[] = {
#ifndef DM_GAME_DOOM   // [DOOM] recorded for real (hle_nvn.c DOOM block: OP_X_DISPATCH_INDIRECT / OP_X_DEPTH_BOUNDS)
    "nvnCommandBufferDispatchComputeIndirect",
    "nvnCommandBufferSetDepthBounds",
#else   // [DOOM] debug markers / labels, tiled-cache and compression hints, zcull save/restore: no GPU-visible effect on the host
    "nvnCommandBufferInsertDebugMarker", "nvnCommandBufferInsertDebugMarkerStatic", "nvnCommandBufferPushDebugGroup",
    "nvnCommandBufferPushDebugGroupStatic", "nvnCommandBufferPopDebugGroupId", "nvnCommandBufferSetDebugLabel",
    "nvnCommandBufferSetTiledCacheAction", "nvnCommandBufferSetTiledCacheTileSize", "nvnCommandBufferSetColorReductionEnable",
    "nvnCommandBufferSetColorReductionThresholds", "nvnCommandBufferSaveZCullData", "nvnCommandBufferRestoreZCullData",
    "nvnCommandBufferDiscardColor", "nvnCommandBufferDiscardDepthStencil", "nvnCommandBufferSetSubpixelPrecisionBias",
    "nvnCommandBufferSetConservativeRasterDilate", "nvnCommandBufferSetStencilCullCriteria", "nvnCommandBufferBindCoverageModulationTable",
    "nvnCommandBufferResolveDepthBuffer",
    "nvnDeviceSetDebugLabel", "nvnDeviceSetIntermediateShaderCache", "nvnDeviceApplyDeferredFinalizes",
    "nvnMemoryPoolSetDebugLabel", "nvnMemoryPoolInvalidateMappedRange", "nvnTexturePoolSetDebugLabel", "nvnSamplerPoolSetDebugLabel",
    "nvnTextureSetDebugLabel", "nvnSamplerSetDebugLabel", "nvnProgramSetDebugLabel", "nvnSyncSetDebugLabel", "nvnQueueSetDebugLabel",
    "nvnWindowSetDebugLabel", "nvnTextureFlushTexels", "nvnQueueBuilderSetQueuePriority", "nvnQueueResetMemoryUsageCounts",
#endif
    "nvnCommandBufferWaitSync",    // 每帧 1 次。GPU 侧等一个同步对象，不是 CPU 读回（CPU 等 GPU 走 nvnSyncWait，已按栅栏真等）。同步对象只有两种来源： | 1 time per frame. A GPU-side wait on a sync object, not a CPU readback (CPU waits on the GPU via nvnSyncWait, which already truly waits on the fence). Sync objects have only two sources:
                                   // QueueFenceSync 与 WindowAcquireTexture，栅栏值都取「记录时已提交的最大值」，含 WaitSync 的命令缓冲必在其后提交到同一条队列。
                                   // 翻译层只有一条 Metal 队列（游戏各帧与出图都提交到它）：Metal 4 每个编码器开头都设「等队列上此前全部阶段」的屏障，
                                   // 旧接口（iOS 18）资源都是跟踪模式、参数块引用的逐个 useResource，读写先后由 Metal 保证——两支都已按序，空跑即正确。
                                   // 前提是只有一条队列：哪天加第二条（如异步计算），这里必须改成真等
                                   // For QueueFenceSync and WindowAcquireTexture, the fence value is "the max already submitted at recording time", and a command buffer containing WaitSync is always submitted after it to the same queue.
                                   // The translation layer has only one Metal queue (all game frames and presents are submitted to it): Metal 4 sets a barrier at the start of each encoder that "waits for all previous stages on the queue",
                                   // and on the legacy API (iOS 18) resources are all tracked and argument block references are useResource one by one, so Metal guarantees read/write order. Both paths are already ordered, so a no-op is correct.
                                   // This assumes a single queue: if a second one is ever added (e.g. async compute), this must become a real wait
    "nvnCommandBufferSetShaderScratchMemory",
    "nvnCommandBufferPushDebugGroupDynamic",
    "nvnCommandBufferPopDebugGroup",
    "nvnCommandBufferInsertDebugMarkerDynamic",
    // [ETERNAL cmp16] nvnCommandBufferWaitEvent is no longer a no-op here: implemented below (DM_NVN_WAIT_EVENT); the old note:
    //  每帧 2 次。等的是同一命令流里更早的 SignalEvent（每帧 4 次）或 CPU 的 EventSignal（只在初始化时 6 次，早已到位）； | 2 times per frame. Waits on an earlier SignalEvent in the same command stream (4 times per frame) or a CPU EventSignal (only 6 times at init, long since reached);
                                   // 单队列按序执行，GPU 不会越过前面的命令，空跑即正确（若等的是其后才发的信号，Switch 真机单队列会卡死，不可能）
                                   // A single queue executes in order and the GPU never passes earlier commands, so a no-op is correct (if it waited on a signal issued later, a single queue on real Switch hardware would deadlock, which cannot happen)
    "nvnWindowFinalize",
};
__attribute__((constructor)) static void nvn_nops_register(void) {
    // 空实现在槽表初始化后覆盖未实现桩；名字写错（不在 main 名字表里）启动即报红中止
    // Empty implementations overwrite the unimplemented stubs after the slot table is initialized; a misspelled name (not in main's name table) reports a failure and aborts at startup
    nvn_init_slots();
    for (unsigned k = 0; k < sizeof g_nops / sizeof *g_nops; k++) {
        unsigned i = 0;
        while (i < NVN_NFUNC && strcmp(nvn_names[i], g_nops[k])) i++;
        if (i == NVN_NFUNC) die("NVN 空实现名 %s 不在 main 名字表里", g_nops[k]);
        if (nvn_slot[i].fn != (void *)nvn_unimpl_entry) die("NVN %s 既有实现又列为空实现", g_nops[k]);
        nvn_slot[i].fn = (void *)nvn_nop;
    }
    unsigned nnop = sizeof g_nops / sizeof *g_nops;
    // DM_NVN_PROF=1：已实现的函数（未实现桩与出图除外：出图含节拍等待，单独计）套计时包装，用于拆「翻译层录制期」耗时
    // DM_NVN_PROF=1: implemented functions (except unimplemented stubs and present: present includes the display-link wait and is counted separately) get a timing wrapper, used to break down the time spent in the "translation layer recording phase"
    if (getenv("DM_NVN_PROF")) {
        void *prof = dm_cpu_lse() ? (void *)nvn_prof_entry : (void *)nvn_prof_entry_v80;   // [DOOM] no stadd on ARMv8.0 cores
        for (unsigned i = 0; i < NVN_NFUNC; i++)
            if (nvn_slot[i].fn != (void *)nvn_unimpl_entry && strcmp(nvn_names[i], "nvnQueuePresentTexture")) { nvn_real[i] = nvn_slot[i].fn; nvn_slot[i].fn = prof; }
    }
    LOG("[nvn] 空设备：名字 %u，已实现 %u（语义 %u + 空实现 %u），其余 %u 个接报红桩",
        NVN_NFUNC, g_nsem + nnop, g_nsem, nnop, NVN_NFUNC - g_nsem - nnop);
}

// ---------- 窗口 / 出图 ----------
// ---------- Window / present ----------
#define WB(b) ((win_builder_t *)(b))
NVN(nvnWindowBuilderSetDefaults, void, NVNwindowBuilder *b) { NVNdevice *dev = WB(b)->dev; memset(b, 0, sizeof(win_builder_t)); WB(b)->dev = dev; WB(b)->interval = 1; }
NVN(nvnWindowBuilderSetDevice, void, NVNwindowBuilder *b, NVNdevice *d) { WB(b)->dev = d; }
NVN(nvnWindowBuilderSetNativeWindow, void, NVNwindowBuilder *b, NVNnativeWindow w) { WB(b)->native = w; }
NVN(nvnWindowBuilderSetTextures, void, NVNwindowBuilder *b, int n, NVNtexture *const *t) {
    if (n < 0 || n > 4) { LOG("【红】WindowBuilderSetTextures 数量 %d", n); n = n < 0 ? 0 : 4; }
    WB(b)->ntex = n; for (int i = 0; i < n; i++) WB(b)->tex[i] = t[i];
}
NVN(nvnWindowBuilderSetPresentInterval, void, NVNwindowBuilder *b, int v) { WB(b)->interval = v; }
NVN(nvnWindowInitialize, NVNboolean, NVNwindow *w, const NVNwindowBuilder *b) {
    const win_builder_t *s = (const win_builder_t *)b; win_t *o = (win_t *)w;
    memset(o, 0, sizeof *o); o->magic = MAGIC('W', 'I', 'N', 'D'); o->native = s->native; o->ntex = s->ntex; o->interval = s->interval;
    memcpy(o->tex, s->tex, sizeof o->tex);
    for (int i = 0; i < o->ntex; i++) if (o->tex[i]) mtl_xv_window_tex(CTX(o->tex[i])->serial);
    LOG("[nvn] WindowInitialize 交换链 %d 张 间隔 %d 首张 %dx%d 格式 %#x", o->ntex, o->interval,
        o->ntex ? (int)CTX(o->tex[0])->d.width : 0, o->ntex ? (int)CTX(o->tex[0])->d.height : 0, o->ntex ? CTX(o->tex[0])->d.format : 0);
    return 1;
}
NVN(nvnWindowSetPresentInterval, void, NVNwindow *w, int v) { if (((win_t *)w)->interval != v) LOG("[nvn] 游戏设出图间隔 %d → %d", ((win_t *)w)->interval, v); ((win_t *)w)->interval = v; }
NVN(nvnWindowSetCrop, void, NVNwindow *w, int x, int y, int ww, int hh) {
    win_t *o = (win_t *)w; int v[4] = {x, y, ww, hh};
    if (memcmp(o->crop, v, sizeof v)) LOG("[nvn] WindowCrop %d,%d %dx%d", x, y, ww, hh);
    memcpy(o->crop, v, sizeof v);
}
uint64_t dm_nvn_pace_now(void); uint64_t dm_nvn_pace_acquire(NVNwindow *w, uint64_t at, uint64_t now); uint64_t dm_nvn_pace_period(const NVNwindow *w, int tick);   // nvn_present.c
void dm_nvn_frame_mark(void); void dm_frame_cpu_feed(double ms, int kind);
__attribute__((weak)) void dm_main_yield_stats(uint64_t *n, uint64_t *ns) { *n = 0; *ns = 0; }   // 宿主 hle_thread.c 提供真值；图形单测里为 0 | The host's hle_thread.c provides the ground truth; 0 in graphics unit tests
__attribute__((weak)) uint32_t dm_guest_work_qos(unsigned *count) { if (count) *count = 0; return QOS_CLASS_UNSPECIFIED; }
__attribute__((weak)) void dm_hle_wake_counts(uint64_t *wakes, uint64_t *skips) { *wakes = 0; *skips = 0; }
extern uint32_t mtl_present_qos(void);
extern uint64_t g_t0_ns;   // 宿主进程起点（main.c；UIMSG 时间戳同基） | Host process start point (main.c; same base as the UIMSG timestamps)
// [ETERNAL] DM_NVN_AHEAD=3 (one frame of GPU run-ahead, bounded 50 ms) is the default since the owner's 2026-11-03 test: the white one-frame
// flashes on walls (the game rewriting per-frame uniform rings the zero-copy GPU still reads) nearly vanished, waits ~0 ms per acquire.
#ifdef DM_GAME_ETERNAL
// [ETERNAL cmp16] default 4 since device run 2 (2026-11-06, fast5, ~6150 draws): AHEAD=3 11.2-11.4 fps (the game sat ~50 ms in every acquire),
// AHEAD=4 + WAIT_EVENT + SYNC_XWAIT 12.8-13.2 fps with only rare flashes left (run 1's heavy flicker was mostly the BDA atomic-loop bug).
// DM_NVN_AHEAD=3 restores the old pacing.
#define DM_NVN_AHEAD_DEFAULT 4
#define DM_NVN_AHEAD_MS_DEFAULT 50
#else
#define DM_NVN_AHEAD_DEFAULT 0
#define DM_NVN_AHEAD_MS_DEFAULT 100
#endif
static _Atomic uint64_t g_last_present_job;   // [ETERNAL] translation job of the latest present (DM_NVN_AHEAD)
static _Atomic uint64_t g_prev_present_job;   // [ETERNAL cmp16] translation job of the present before the latest (DM_NVN_AHEAD=4)
// [ETERNAL nx2b] DM_CTL helpers (dm_ctl_get / dm_ctl_gen / ctl_getenv): declared with the sync section above ([ETERNAL cmp16] moved, nvnSyncWait uses them)
// [ETERNAL route B pace 26.11] The pacing wait of an acquire is dm_nvn_pace_acquire (nvn_present.c since 7.3б): route B calls the same one.
NVN(nvnWindowAcquireTexture, NVNwindowAcquireTextureResult, NVNwindow *w, NVNsync *s, int *idx) {
    win_t *o = (win_t *)w;
    *idx = o->ntex ? o->next++ % o->ntex : 0;
    // 垂直同步阻塞在这里（真机 NVN：交换链里的贴图都在等显示时，等下一张被释放），不在出图里——游戏常持锁调出图
    // Vsync blocks here (real-device NVN: when all textures in the swapchain are waiting for display, wait for the next one to be released), not in present -- the game often calls present while holding a lock
    // [ETERNAL route B pace 26.11] the wait itself is dm_nvn_pace_acquire (just above): DM_VK_NATIVE=1 calls the same one
    dm_nvn_pace_acquire(w, nvn_pace_avail(o->avail, *idx), dm_nvn_pace_now());
    // 该张上一次出图还没被出图线程处理完（显示跟不上、落后一整轮交换链）：等它归还，再交给游戏画
    // The previous present of this texture has not yet been processed by the present thread (display cannot keep up, a whole swapchain round behind): wait for it to be returned, then hand it to the game to draw
    uint64_t tk = *idx < 4 ? o->ticket[*idx] : 0;
    if (tk) { uint64_t w0 = now_ns(), rt = x_present_ticket(tk); if (rt) mtl_present_wait(rt); nvn_ps_pq_wait_ns += now_ns() - w0; atomic_fetch_add(&g_pace_ctr[PC_TICKET_NS], now_ns() - w0); }   // [cmp16 counter] tk 是翻译队列的出图任务号 | tk is the translation queue's present job number
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] DM_NVN_AHEAD (default 0 = off: with it the title -> menu transition hit VK_ERROR_DEVICE_LOST 3 of 4 times, and in game it
    // only capped the frame rate; kept for experiments) = 1: the game starts a frame only once translation has taken in the previous frame's present.
    // The wait above lets it run a whole swapchain round (2-3 frames) ahead of translation, which is the bottleneck here; id Tech 7
    // then rewrites rings of per-frame uniform blocks (light / shadow tables, 64 KB each) that zero-copy reads when the GPU runs,
    // frames later (NVN zc-ubo race: hundreds a window): lights and shadows of another frame, hard-edged lit patches. On the Switch
    // the GPU is at most about a frame behind. 0 = the old pacing.
    // The wait is bounded (DM_NVN_AHEAD_MS, default 100): translation may itself wait for GPU work that waits for what the game does
    // next; an unbounded wait stalled all three (VK_ERROR_DEVICE_LOST at the title -> menu transition).
    // [ETERNAL nx2b] re-read when a DM_CTL line arrived (dm_ctl_gen moved): DM_NVN_AHEAD / _MS are live switches
    { static int ahead = -1; static uint64_t ahead_ns, ahead_gen; const uint64_t cg = dm_ctl_gen ? dm_ctl_gen() : 0;
      if (ahead < 0 || cg != ahead_gen) { ahead_gen = cg; char b1[32], b2[32]; const char *e = ctl_getenv("DM_NVN_AHEAD", b1, sizeof b1), *m = ctl_getenv("DM_NVN_AHEAD_MS", b2, sizeof b2);
          const int na = e ? atoi(e) : DM_NVN_AHEAD_DEFAULT; const uint64_t nn = (uint64_t)(m ? atoi(m) : DM_NVN_AHEAD_MS_DEFAULT) * 1000000ull;
          if (ahead < 0) LOG("[nvn] DM_NVN_AHEAD=%d (at most %llu ms)", na, (unsigned long long)(nn / 1000000));
          else if (na != ahead || nn != ahead_ns) LOG("[nvn] DM_CTL: DM_NVN_AHEAD %d -> %d (at most %llu -> %llu ms)", ahead, na, (unsigned long long)(ahead_ns / 1000000), (unsigned long long)(nn / 1000000));
          ahead = na; ahead_ns = nn; }
      // [ETERNAL cmp16] DM_NVN_AHEAD=4: the Switch bound only. At acquire of frame K the GPU must have finished frame K-2 (pf1, as AHEAD=3), but
      // translation may still work on frame K-1: the wait is for the present job *before* the latest (K-2), which a 1-frame lead keeps done.
      // AHEAD=1..3 wait for the latest present (K-1) to be translated, so the game builds nothing while the translator finishes K-1 and the
      // translator then idles for the game's lead before its first submit of K (~20 ms a frame at the 4400-draw spot: 76 ms = 20 + 56).
      atomic_store(&g_pace_mode, ahead); atomic_fetch_add(&g_pace_ctr[PC_ACQ], 1);
      const uint64_t xjob = ahead == 4 ? atomic_load(&g_prev_present_job) : atomic_load(&g_last_present_job);
      int xok = 1;   // [ETERNAL cmp16] AHEAD=4 skips the GPU poll when the translation wait already timed out (its fence would not be translated)
      static _Atomic uint64_t timeouts; if (ahead > 0 && !g_x_sync && xjob) { uint64_t w0 = now_ns(); xok = x_wait_for(xjob, ahead_ns); if (!xok) atomic_fetch_add(&g_pace_ctr[PC_XWAIT_TO], 1);
          if (!xok && atomic_fetch_add(&timeouts, 1) % 100 == 0) LOG("[nvn] DM_NVN_AHEAD=%d: translation still behind after %llu ms (%llu times)", ahead, (unsigned long long)(ahead_ns / 1000000), (unsigned long long)atomic_load(&timeouts));
          const uint64_t dw = now_ns() - w0; nvn_ps_pq_wait_ns += dw; atomic_fetch_add(&g_pace_ctr[PC_XWAIT_NS], dw); }
#ifndef __OHOS__
      // [ETERNAL light-flicker] DM_NVN_AHEAD=2 / 3: besides translation, wait until the GPU has finished the previous present's frame (2) or the one before it (3,
      // one frame of run-ahead), bounded by DM_NVN_AHEAD_MS. The game then rewrites its per-frame uniform rings (light / shadow tables the zero-copy GPU reads in place)
      // at most 0 / 1 frames before the GPU has read them, as on the Switch; 1 only bounds the game by translation, which finishes long before the GPU reads the tables.
      // Costs the CPU/GPU overlap of the game thread (it is idle most of the frame anyway while translation is the bottleneck). Log every 300 acquires: "[nvn] AHEAD".
      static uint64_t st_n, st_gpu_ns, st_gpu_to;
      if (ahead >= 2 && !g_x_sync && (ahead != 4 || (xok && xjob))) { uint64_t fence = ahead == 2 ? atomic_load(&g_pf0) : atomic_load(&g_pf1), g0 = now_ns();
          if (fence && !(ahead == 4 ? gpu_wait_poll(fence, ahead_ns) : mtl_wait(fence, ahead_ns))) { st_gpu_to++; atomic_fetch_add(&g_pace_ctr[PC_GWAIT_TO], 1); }   // [ETERNAL cmp16] 4: lock-free poll
          const uint64_t dg = now_ns() - g0; st_gpu_ns += dg; nvn_ps_pq_wait_ns += dg; atomic_fetch_add(&g_pace_ctr[PC_GWAIT_NS], dg); }
      if (ahead >= 2 && ++st_n >= 300) { LOG("[nvn] AHEAD=%d gpu wait %.2f ms/acquire, %llu timeouts of %llu", ahead, st_gpu_ns / 1e6 / (double)st_n, (unsigned long long)st_gpu_to, (unsigned long long)st_n); st_n = st_gpu_ns = st_gpu_to = 0; }
#endif
    }
#endif
    // [DOOM] The acquire sync is fenced at the texture's last present (as nx2android 1c6177d, MIT): fenced at all work so far,
    // a game that waits on it right after presenting waited for its whole frame on the GPU, so the GPU never ran one frame while
    // the next was recorded. DM_NVN_ACQ_NOW=1: the old fence (all work so far).
    if (s) { static int acq_now = -1; if (acq_now < 0) { const char *an = getenv("DM_NVN_ACQ_NOW"); acq_now = an && atoi(an); }
             ((sync_t *)s)->fenced = 1; ((sync_t *)s)->fence = acq_now || *idx >= 4 || !o->done[*idx] ? x_fence() : o->done[*idx]; g_acq_sync = s; }   // 交换链贴图在此前的提交完成后可用 | The swapchain texture becomes available once the commits before this point have completed
    return NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS;
}

// 帧边界：每次出图打印 / 落盘本帧各 NVN 函数调用次数
// Frame boundary: on each present, print / write to disk the call count of each NVN function for this frame
// [7.3б 3.12] the frame counter, the TSV file and the rest of the boundary are the present service's (nvn_present.c dump_frame, which calls
// this first; frame = the number before it moves on)
static uint64_t g_prev[NVN_NFUNC];
void nvn_hle_frame_calls(uint64_t frame, FILE *g_tsv);
void nvn_hle_frame_calls(uint64_t frame, FILE *g_tsv) {
    static int inited, nframes = 3, calls = 1;
    if (!inited) {
        inited = 1;
        const char *e = getenv("DM_NVN_FRAMES"); if (e) nframes = atoi(e);
        const char *c = getenv("DM_NVN_TSV_CALLS"); if (c) calls = atoi(c);   // 0 = 只写 @ 计时行（真机拉文件有大小上限，调用计数行占约 2/3） | 0 = write only the @ timing rows (pulling files from a real device has a size limit, and the call-count rows take about 2/3)
    }
    uint64_t total = 0; unsigned nfn = 0;
    char line[8192]; size_t o = 0; line[0] = 0;
    for (unsigned i = 0; i < NVN_NFUNC; i++) {
        uint64_t c = atomic_load(&nvn_slot[i].cnt), d = c - g_prev[i];
        g_prev[i] = c;
        if (!d) continue;
        total += d; nfn++;
        if (g_tsv && calls) fprintf(g_tsv, "%llu\t%s\t%llu\n", frame, nvn_names[i], d);
        if (frame <= (uint64_t)nframes && o < sizeof line - 96) o += snprintf(line + o, sizeof line - o, " %s=%llu", nvn_names[i] + 3, d);
    }
    if (g_tsv) fflush(g_tsv);
    if (frame <= (uint64_t)nframes) LOG("[nvn] %s %llu：%u 个函数 %llu 次调用 |%s", frame ? "帧" : "初始化", frame, nfn, total, line);
    else if (frame % 300 == 0) LOG("[nvn] 帧 %llu：%u 个函数 %llu 次调用", frame, nfn, total);
    cs_dump();
}
// ---------- 计时埋点（逐帧行写进 DM_NVN_TSV：frame / @指标 / 值；每 300 帧汇总 p50 / p95 / 最大） ----------
// ---------- Timing instrumentation (per-frame rows written to DM_NVN_TSV: frame / @metric / value; every 300 frames a summary of p50 / p95 / max) ----------
#define TWIN NVN_PS_TWIN
static double g_tw[6][TWIN]; static unsigned g_tn[6];
__attribute__((weak)) double dm_brightness_now(void) { return -1; }
uint64_t dm_nvn_sub_cpu_ns(void) { return atomic_load(&g_cum_sub_cpu_ns); }   // 提交（不含出图）累计 CPU 纳秒 | Cumulative CPU nanoseconds of submit (excluding present)
static uint64_t sub_cyc(void) { return atomic_load(&g_cum_sub_cyc); }
extern uint64_t (*g_ub_sub_cpu_ns)(void), (*g_ub_sub_cyc)(void);
__attribute__((constructor)) static void ub_sub_register(void) { g_ub_sub_cpu_ns = dm_nvn_sub_cpu_ns; g_ub_sub_cyc = sub_cyc; }   // 同进程交替测量（nvn_mtl.m ub_frame）按相取翻译 CPU / 周期 | In-process alternating measurement (nvn_mtl.m ub_frame) takes translation CPU / cycles per phase
__attribute__((weak)) int dm_thermal_now(void) { return -1; }   // 缺省（Mac）；iOS front_ios.m 覆盖   // 缺省（Mac）；iOS 前端 front_ios.m 的强定义覆盖它 | Default (Mac); overridden by iOS front_ios.m   // default (Mac); the strong definition in the iOS front end front_ios.m overrides it
// 长帧日志的逐帧环（GPU 时间滞后 8 帧才有，所以先存后判）
// Per-frame ring for the long-frame log (GPU time only arrives 8 frames late, so store first and judge later)
#define LFN 16
typedef struct { uint64_t f; double fr, nv, t_s, make_ms, up_mb, up_ms; unsigned pso, lib, up, rup; int ls; } lf_rec;   // ls：这一帧出图时读取画面是否盖着 | ls: whether the loading screen was covering the picture when this frame was presented
static lf_rec g_lf[LFN];
__attribute__((weak)) void dm_longframe_note(const char *what) { LOG("[长帧] %s", what); }   // 缺省（图形单测）；宿主 diag.c 的强定义补上场景上下文并写 perf.txt | Default (graphics unit tests); the strong definition in the host's diag.c adds scene context and writes perf.txt
extern void mtl_create_ns(uint64_t *lib_ns, uint64_t *pso_ns); extern uint64_t mtl_upload_bytes(void); extern void mtl_pkg_stats(uint64_t *uploads, uint64_t *reuploads);
static const char *const g_tname[6] = {"帧时间", "出帧工作", "NVN 提交+出图", "GPU", "翻译层录制期", "翻译层提交期"};
static void tpush(int k, double v) { g_tw[k][g_tn[k]++ % TWIN] = v; }
static int dcmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void tsummary(uint64_t frame) {
    char line[1024]; size_t o = 0;
    for (int k = 0; k < 6; k++) {
        unsigned n = g_tn[k] < TWIN ? g_tn[k] : TWIN; if (!n) continue;
        double v[TWIN]; memcpy(v, g_tw[k], n * sizeof *v); qsort(v, n, sizeof *v, dcmp);
        o += snprintf(line + o, sizeof line - o, " %s p50 %.2f / p95 %.2f / 最大 %.2f ms（%u 帧）；", g_tname[k], v[n / 2], v[(n * 95) / 100 < n ? (n * 95) / 100 : n - 1], v[n - 1], n);
    }
    LOG("[nvn] 计时 至帧 %llu：%s", frame, line);
    { unsigned n = g_tn[0] < TWIN ? g_tn[0] : TWIN, over = 0; double v[TWIN];   // 帧间隔另起一行（M1 基线）：本窗口 > 16.7 ms 帧数与 p99 | frame interval gets its own line (M1 baseline): number of frames > 16.7 ms in this window and p99
      if (n) { memcpy(v, g_tw[0], n * sizeof *v); qsort(v, n, sizeof *v, dcmp); for (unsigned i = 0; i < n; i++) over += v[i] > 16.7;
        LOG("[nvn] 帧间隔 至帧 %llu：>16.7ms %u / %u 帧，p99 %.2f ms", frame, over, n, v[(n * 99) / 100 < n ? (n * 99) / 100 : n - 1]); } }
    { unsigned n = nvn_ps_presn < TWIN ? nvn_ps_presn : TWIN, k = 0, drop = 0, discard = 0; double v[TWIN];   // 上屏：掉帧 = 间隔 > 16.7 × 1.5 ms 或被丢弃 | on-screen present: dropped frame = interval > 16.7 × 1.5 ms or discarded
      for (unsigned i = 0; i < n; i++) { double x = nvn_ps_pres_iv[i]; if (x < 0) { drop++; discard++; } else if (x > 0) { v[k++] = x; drop += x > 25.0; } }
      task_vm_info_data_t vi; mach_msg_type_number_t vc = TASK_VM_INFO_COUNT; double fp = task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vi, &vc) == KERN_SUCCESS ? vi.phys_footprint / 1048576.0 : -1;
      double br = dm_brightness_now();   // footprint / 亮度随上屏行带出：不依赖拍入口观测门（营地局也有） | footprint / brightness are carried on the on-screen present row: does not depend on the tick-entry observation gate (camp runs have it too)
      // 上屏间隔 p5 / p50 / p95：整除的帧率三个数相同（144 Hz 屏 72 帧都是 13.9）；不整除时两档交替（60 帧在 144 Hz 屏上 13.9 / 20.8）
      // Present interval p5 / p50 / p95: with an evenly dividing frame rate all three are equal (72 fps on a 144 Hz screen is 13.9 for all); otherwise two tiers alternate (60 fps on a 144 Hz screen gives 13.9 / 20.8)
      if (k) { qsort(v, k, sizeof *v, dcmp); LOG("[nvn] 上屏 至帧 %llu：%u 帧，掉帧 %u（丢弃 %u），间隔 p5 %.2f / p50 %.2f / p95 %.2f，p99 %.2f ms；footprint %.0f MiB；亮度 %.2f；温控 %d", frame, k + discard, drop, discard,
          v[(k * 5) / 100], v[k / 2], v[(k * 95) / 100 < k ? (k * 95) / 100 : k - 1], v[(k * 99) / 100 < k ? (k * 99) / 100 : k - 1], fp, br, dm_thermal_now()); }
      nvn_ps_presn = 0; }
    { static uint64_t pi, pc, pd, pf; uint64_t ci = atomic_load(&g_cum_sub_instr), cc = atomic_load(&g_cum_sub_cpu_ns), ps_, dr_; mtl_stats(&ps_, &dr_);   // 翻译层 | translation layer
      if (pf && frame > pf && dr_ > pd) LOG("[nvn] 翻译 至帧 %llu：每次绘制 %.0f 条指令，每帧提交 %.2f M 条 / CPU %.3f ms，每帧绘制 %.0f", frame,
          (double)(ci - pi) / (double)(dr_ - pd), (ci - pi) / 1e6 / (double)(frame - pf), (cc - pc) / 1e6 / (double)(frame - pf), (double)(dr_ - pd) / (double)(frame - pf));
      { static uint64_t py, pk, pw; uint64_t cy = atomic_load(&g_cum_sub_cyc), ck = atomic_load(&g_cum_sub_sys_ns), cw = atomic_load(&g_cum_sub_wall_ns);
        if (pf && frame > pf && ci > pi && cy > py) { double nf = (double)(frame - pf), cyc = (double)(cy - py), cpu = (double)(cc - pc);
          qos_class_t qc = QOS_CLASS_UNSPECIFIED; int rp = 0; pthread_get_qos_class_np(pthread_self(), &qc, &rp);
          uint64_t aw = 0, ag = 0; int an = 0; void mtl_alloc_stats(uint64_t *, uint64_t *, int *); mtl_alloc_stats(&aw, &ag, &an);
          static uint64_t pyn, pyns; uint64_t yn = 0, yns = 0; dm_main_yield_stats(&yn, &yns);
          LOG("[nvn] 翻译细项 至帧 %llu：每帧提交 周期 %.2f M（每条指令 %.2f 周期）、CPU %.3f ms 其中内核态 %.3f ms、墙钟 %.3f ms；平均主频 %.2f GHz（周期 / CPU 时间）；本线程 QoS %#x；分配器池 %d 个、累计等 GPU %llu 次；实时声明计算 %.2f ms；主线程让出 每帧 %.0f 次 / %.3f ms", frame,
              cyc / 1e6 / nf, cyc / (double)(ci - pi), cpu / 1e6 / nf, (double)(ck - pk) / 1e6 / nf, (double)(cw - pw) / 1e6 / nf, cpu > 0 ? cyc / cpu : 0, (unsigned)qc, an, (unsigned long long)aw, nvn_ps_rt_main.comp_ms, (double)(yn - pyn) / nf, (double)(yns - pyns) / 1e6 / nf); pyn = yn; pyns = yns; }
#ifdef __APPLE__
        if (frame % 300 == 0) { unsigned wn = 0; uint32_t wq = dm_guest_work_qos(&wn); thread_extended_info_data_t xi; mach_msg_type_number_t xc = THREAD_EXTENDED_INFO_COUNT; int okx = thread_info(pthread_mach_thread_np(pthread_self()), THREAD_EXTENDED_INFO, (thread_info_t)&xi, &xc) == KERN_SUCCESS;
            thread_time_constraint_policy_data_t tp; mach_msg_type_number_t tc = THREAD_TIME_CONSTRAINT_POLICY_COUNT; boolean_t def = 0; int rt_live = thread_policy_get(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&tp, &tc, &def) == KERN_SUCCESS && !def;   // def = 1：实时策略没在生效（没设上 / 被撤） | def = 1: the real-time policy is not in effect (never set / revoked)
            LOG("[nvn] 线程策略：主线程 实时 计算 %.2f ms / 周期 %.2f ms，实时策略%s，当前优先级 %d（基础 %d，调度类 %d）；工作线程 %u 条 QoS %#x；出图 QoS %#x", nvn_ps_rt_main.comp_ms, nvn_ps_rt_main.period_ms, rt_live ? "在生效" : "未生效", okx ? xi.pth_curpri : -1, okx ? xi.pth_priority : -1, okx ? xi.pth_policy : -1, wn, wq, mtl_present_qos());
            if (g_x_port) {   // 翻译线程：声明、实时策略在不在生效、当前 / 基础优先级、QoS（降级看这几项；在不在大核看「翻译细项」行的平均主频） | Translation thread: declaration, whether the real-time policy is in effect, current / base priority, QoS (check these for demotion; for whether it is on a performance core, see the average clock on the "translation detail" line)
                thread_extended_info_data_t yi; mach_msg_type_number_t yc = THREAD_EXTENDED_INFO_COUNT; int oky = thread_info(g_x_port, THREAD_EXTENDED_INFO, (thread_info_t)&yi, &yc) == KERN_SUCCESS;
                thread_time_constraint_policy_data_t yp; mach_msg_type_number_t ytc = THREAD_TIME_CONSTRAINT_POLICY_COUNT; boolean_t ydef = 0; int y_live = thread_policy_get(g_x_port, THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&yp, &ytc, &ydef) == KERN_SUCCESS && !ydef;
                qos_class_t yq = QOS_CLASS_UNSPECIFIED; int yr = 0; pthread_get_qos_class_np(g_x_thr, &yq, &yr);
                LOG("[nvn] 线程策略：翻译线程 实时 计算 %.2f ms / 周期 %.2f ms，实时策略%s，当前优先级 %d（基础 %d，调度类 %d）；QoS %#x", g_rt_xlat.comp_ms, g_rt_xlat.period_ms, y_live ? "在生效" : "未生效",
                    oky ? yi.pth_curpri : -1, oky ? yi.pth_priority : -1, oky ? yi.pth_policy : -1, (unsigned)yq); } }
#endif
        py = cy; pk = ck; pw = cw; }
#ifdef __ANDROID__
      { static uint64_t sn[XCORES], sns[XCORES], smig, sfw, sfwns, swall; uint64_t n_[XCORES], ns_[XCORES], mig = atomic_load(&g_xc_mig), fw = atomic_load(&g_xc_fw), fwns = atomic_load(&g_xc_fwns), wall = atomic_load(&g_cum_sub_wall_ns);   // [ETERNAL][measure] A0
        uint64_t tn = 0, tns = 0; for (int i = 0; i < XCORES; i++) { n_[i] = atomic_load(&g_xc_n[i]); ns_[i] = atomic_load(&g_xc_ns[i]); tn += n_[i] - sn[i]; tns += ns_[i] - sns[i]; }
        if (pf && frame > pf && tn) {
          double nf = (double)(frame - pf); char cores[160]; size_t o = 0; cores[0] = 0;
          for (int k = 0; k < 4; k++) {   // the four cores that carried most of its CPU time
            int best = -1; uint64_t bu = 0; for (int i = 0; i < XCORES; i++) { uint64_t u = ns_[i] - sns[i]; if (u > bu) { bu = u; best = i; } }
            if (best < 0 || bu * 200 < tns) break;
            o += (size_t)snprintf(cores + o, sizeof cores - o, " cpu%d %.0f%%", best, 100.0 * (double)bu / (double)tns); sns[best] = ns_[best];   // (sns is rewritten below)
          }
          char sy[300]; sy[0] = 0; int sn_ = dm_sysfs_window ? dm_sysfs_window(sy, sizeof sy) : 0;
          LOG("[nvn] 翻译线程 至帧 %llu：每帧 CPU %.2f ms（CLOCK_THREAD_CPUTIME_ID）/ 墙钟 %.2f ms、CPU/墙钟 %.0f%%，每帧提交 %.1f 次、迁移核心 %.2f 次；落核（按 CPU 时间）:%s；平均主频 %.0f MHz（cpufreq 每核每秒读一次，按 CPU 时间加权）；%s", (unsigned long long)frame,
              (cc - pc) / 1e6 / nf, (wall - swall) / 1e6 / nf, wall > swall ? 100.0 * (double)(cc - pc) / (double)(wall - swall) : 0, (double)tn / nf, (double)(mig - smig) / nf, cores,
              fwns > sfwns ? (double)(fw - sfw) / (double)(fwns - sfwns) / 1000.0 : -1.0, sn_ ? sy : "sysfs 读数关闭 / 不可读");
        }
        for (int i = 0; i < XCORES; i++) { sn[i] = n_[i]; sns[i] = ns_[i]; } smig = mig; sfw = fw; sfwns = fwns; swall = wall; }
#endif
      pi = ci; pc = cc; pd = dr_; pf = frame; }
    uint64_t up, re, fa, pr; mtl_pkg_stats(&up, &re); nvn_dirty_stats(&fa, &pr);
    LOG("[nvn] 预排布贴图 首传 %llu 张、池内容变化重传 %llu 次；写保护缺页 %llu 次、宿主写前解保护 %llu 页；漏检 %llu（累计）", up, re, fa, pr, mtl_pkg_miss());
    LOG("[nvn] live textures %lld: %.1f MB (peak %.1f MB, cube map arrays %.1f MB)",   // [from DOOM 2016 port] sum of GetStorageSize, see tex_live_add
        (long long)atomic_load(&g_tex_n), atomic_load(&g_tex_live) / 1048576.0, atomic_load(&g_tex_peak) / 1048576.0, atomic_load(&g_tex_cube_live) / 1048576.0);
    memset(g_tn, 0, sizeof g_tn);
}
int (*g_nvn_loadscreen_up)(void);   // 宿主登记：读取画面此刻是否开着（diag.c 订阅界面消息时填；图形单测里为空 = 不设闸） | host registration: whether the loading screen is up right now (filled in when diag.c subscribes to UI messages; null in graphics unit tests = no gate)
NVN(nvnQueuePresentTexture, void, NVNqueue *q, NVNwindow *w, int idx) {
    (void)q; win_t *o = (win_t *)w; o->presents++;
#ifdef DM_GAME_DOOM
    if (o->presents == 1 || o->presents % 300 == 0) LOG("[nvn] present #%llu (texture %d)", (unsigned long long)o->presents, idx);   // bring-up heartbeat
    // [from DOOM 2016 port] On-demand dump while the game runs (e.g. stuck behind a loading screen): creating DM_RUNTIME_DIR/dump makes the next
    // check (every 300 presents, ~5 s) print what every guest thread waits on plus the graphics wait points; the file is removed.
    if (o->presents % 300 == 0) { static char dump_path[1200]; const char *rd = getenv("DM_RUNTIME_DIR");
        if (rd && !dump_path[0]) snprintf(dump_path, sizeof dump_path, "%s/dump", rd);
        // Only a regular file triggers it (and is removed): a stray directory named "dump" made it fire every ~5 s for a whole run.
        struct stat dst; if (dump_path[0] && !stat(dump_path, &dst) && S_ISREG(dst.st_mode)) { unlink(dump_path); crash_dump_now("dm/dump"); } }
#endif
    static uint64_t prev_in, prev_out, prev_pass, prev_draw;
    // 第一次进局的读取画面：后台管线预热没跑完就在这里等它（读取画面多停一会儿），进局后不在提交线程现编管线。预热早已完成时一次判断即过
    // Loading screen on first entering a run: if the background pipeline warm-up has not finished, wait for it here (the loading screen stays a bit longer), so that after entering the run no pipelines are compiled on the fly on the submit thread. When warm-up finished long ago this passes with a single check
    { static int gate;
      if (!gate && g_nvn_loadscreen_up && g_nvn_loadscreen_up()) { gate = 1; int ms = mtl_warm_wait(15000); if (ms) LOG("[nvn] 进局读取画面等管线预热 %d ms", ms); } }
    nvn_ps_present_cfg(o);
    gfx_enter();
    uint64_t t0 = now_ns();
    if (idx >= 0 && idx < o->ntex && idx < 4) {   // 只入队，立即返回；ticket 存翻译队列的任务号 | Enqueue only and return at once; ticket holds the translation queue's job number
        xjob j = {XJ_PRESENT, 0, NULL, snap_tex(o->tex[idx]), nvn_ps_present_period(o) / 1e9}; memcpy(j.crop, o->crop, sizeof j.crop);
        o->ticket[idx] = x_push(&j); o->done[idx] = x_fence(); atomic_store(&g_prev_present_job, atomic_load(&g_last_present_job)); g_last_present_job = o->ticket[idx];   // [ETERNAL cmp16] prev: DM_NVN_AHEAD=4
#ifndef __OHOS__
        atomic_store(&g_pf1, atomic_load(&g_pf0)); atomic_store(&g_pf0, o->done[idx]);   // frame-age classes for nvnSyncWait (DM_NVN_SYNC_LAG / GW stats)
#endif
    }
    gfx_leave();
    atomic_fetch_add(&g_nvn_ns, now_ns() - t0);
    uint64_t f = nvn_ps_frame, ps, dr; mtl_stats(&ps, &dr);
    if (nvn_real[0] || nvn_real[1]) {   // DM_NVN_PROF：录制期 = 除提交外全部已实现函数耗时；提交期 = QueueSubmitCommands | DM_NVN_PROF: record phase = time of all implemented functions except submit; submit phase = QueueSubmitCommands
        static unsigned isub = ~0u; static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
        if (isub == ~0u) for (isub = 0; isub < NVN_NFUNC && strcmp(nvn_names[isub], "nvnQueueSubmitCommands"); isub++) {}
        uint64_t rec = 0, sub = 0;
        static uint64_t acc[NVN_NFUNC];
        for (unsigned i = 0; i < NVN_NFUNC; i++) { uint64_t t = atomic_exchange(&nvn_prof_ticks[i], 0); acc[i] += t; if (i == isub) sub = t; else rec += t; }
        if ((nvn_ps_frame + 1) % TWIN == 0) {   // 每 300 帧列出耗时最多的 5 个函数 | every 300 frames list the 5 most time-consuming functions
            char line[1024]; size_t o = 0;
            for (int k = 0; k < 5; k++) { unsigned best = 0; for (unsigned i = 1; i < NVN_NFUNC; i++) if (acc[i] > acc[best]) best = i;
                if (!acc[best]) break; o += snprintf(line + o, sizeof line - o, " %s %.2f ms；", nvn_names[best] + 3, acc[best] * tb.numer / tb.denom / 1e6); acc[best] = 0; }
            LOG("[nvn] 翻译层耗时前 5（近 300 帧合计）：%s", line); memset(acc, 0, sizeof acc);
        }
        nvn_ps_trow(nvn_ps_frame, "@rec_ms", rec * tb.numer / tb.denom / 1e6); nvn_ps_trow(nvn_ps_frame, "@submit_ms", sub * tb.numer / tb.denom / 1e6);
        tpush(4, rec * tb.numer / tb.denom / 1e6); tpush(5, sub * tb.numer / tb.denom / 1e6);
    }
    if (prev_in) {
        double fr = (t0 - prev_in) / 1e6, wk = (t0 - prev_out) / 1e6, nv = atomic_exchange(&g_nvn_ns, 0) / 1e6;
        tpush(0, fr); tpush(1, wk); tpush(2, nv); XTRACE_COUNT("dm-game-frame", f); XTRACE_COUNT("dm-frame-ms", (int64_t)fr);
        nvn_ps_trow(f, "@frame_ms", fr); nvn_ps_trow(f, "@work_ms", wk); nvn_ps_trow(f, "@nvn_ms", nv);
        dm_frame_cpu_feed(wk - (nvn_ps_acq_wait_ns + nvn_ps_pq_wait_ns) / 1e6, 1);   // [fps-counter] the game thread's frame (end of the last present -> this one)
        // minus its pacing sleep and its wait for the present queue; the game's SyncWait polls stay in (timing them would cost): an upper bound, "C<="
        nvn_ps_longframe(f, t0 - prev_in, nvn_ps_present_period(o));   // [longframe-diag] a frame >= DM_LONGFRAME_X (2) x the period: the sampler logs its top 3 threads (nvn_present.c)
        // 慢帧归因（只在开 DM_NVN_TSV 时取）：本帧出图线程 CPU 时间（换线程记 −1）、进程全部线程 CPU、取图等待按帧累计、出图调用时刻（与 GPU / 上屏时刻同基：进程起点 ms）
        // Slow-frame attribution (taken only when DM_NVN_TSV is on): this frame's present-thread CPU time (−1 if the thread changed), CPU of all threads in the process, acquire wait accumulated per frame, present call time (same base as the GPU / on-screen present times: ms since process start)
        nvn_ps_trow(f, "@wait_ms", nvn_ps_acq_wait_ns / 1e6); nvn_ps_trow(f, "@pq_wait_ms", nvn_ps_pq_wait_ns / 1e6);
        if (nvn_ps_frame_rec()) {
            static pthread_t pth; static uint64_t pcpu, pproc;
            uint64_t c = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); pthread_t th = pthread_self();
            nvn_ps_trow(f, "@cpu_ms", pcpu && pthread_equal(th, pth) ? (c - pcpu) / 1e6 : -1); pth = th; pcpu = c;
            struct rusage ru; getrusage(RUSAGE_SELF, &ru);
            uint64_t pc = (uint64_t)(ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1000000000ull + (uint64_t)(ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1000ull;
            if (pproc) nvn_ps_trow(f, "@proc_cpu_ms", (pc - pproc) / 1e6); pproc = pc;
            nvn_ps_trow(f, "@call_ms", (t0 - g_t0_ns) / 1e6);
        }
        nvn_ps_trow(f, "@passes", (double)(ps - prev_pass)); nvn_ps_trow(f, "@draws", (double)(dr - prev_draw));
        static uint64_t pl, pst, pf, pudc; uint64_t l, st, fu; mtl_bw(&l, &st, &fu);
        nvn_ps_trow(f, "@rt_load_mb", (l - pl) / 1048576.0); nvn_ps_trow(f, "@rt_store_mb", (st - pst) / 1048576.0); nvn_ps_trow(f, "@pass_full_rw", (double)(fu - pf));
        uint64_t udc = mtl_udc_saved_bytes(); nvn_ps_trow(f, "@unwritten_dc_mb", (udc - pudc) / 1048576.0);
        pl = l; pst = st; pf = fu; pudc = udc;
        static uint64_t pae, par; uint64_t ae_, ar_; mtl_args_stats(&ae_, &ar_);
        nvn_ps_trow(f, "@args_enc", (double)(ae_ - pae)); nvn_ps_trow(f, "@args_reuse", (double)(ar_ - par)); pae = ae_; par = ar_;
        static uint64_t puc, pus; uint64_t uc_, us_; mtl_use_stats(&uc_, &us_);
        static uint64_t pdo; uint64_t do_ = mtl_ds_omit(); nvn_ps_trow(f, "@ds_omit", (double)(do_ - pdo)); pdo = do_;
        nvn_ps_trow(f, "@use_call", (double)(uc_ - puc)); nvn_ps_trow(f, "@use_skip", (double)(us_ - pus)); puc = uc_; pus = us_;
        static uint64_t pfa, pre_; uint64_t fa_, pr_, up_, re_; nvn_dirty_stats(&fa_, &pr_); mtl_pkg_stats(&up_, &re_);
        nvn_ps_trow(f, "@faults", (double)(fa_ - pfa)); nvn_ps_trow(f, "@reuploads", (double)(re_ - pre_)); pfa = fa_; pre_ = re_;
        static uint64_t pmc, pmp, pmn; uint64_t mc_, mpg_, mn_; nvn_dirty_mp_stats(&mc_, &mpg_, &mn_);
        nvn_ps_trow(f, "@mprotect_calls", (double)(mc_ - pmc)); nvn_ps_trow(f, "@mprotect_pages", (double)(mpg_ - pmp)); nvn_ps_trow(f, "@mprotect_ms", (mn_ - pmn) / 1e6); pmc = mc_; pmp = mpg_; pmn = mn_;
        double up_ms = mtl_upload_ns_take() / 1e6; nvn_ps_trow(f, "@upload_ms", up_ms);
        nvn_ps_trow(f, "@upload_gpu_ms", mtl_upload_gpu_ns_take() / 1e6);
        // 分账：本帧提交线程同步创建数 + 与 UIMSG 同一时钟的时刻（离线按读取画面区间把帧分成 前端 / 读取 / 局内）
        // Accounting: number of synchronous creations on the submit thread this frame + a timestamp on the same clock as UIMSG (offline, frames are split into front end / loading / in-run by the loading screen intervals)
        static uint64_t plib, ppso; uint64_t lib_, pso_; mtl_create_stats(&lib_, &pso_);
        nvn_ps_trow(f, "@lib_new", (double)(lib_ - plib)); nvn_ps_trow(f, "@pso_new", (double)(pso_ - ppso));
        {   // 长帧日志：本帧各项先记进环，等 8 帧后 GPU 时间到了再决定打不打（见下） | long-frame log: this frame's items are first recorded into the ring; whether to print is decided 8 frames later, once the GPU time has arrived (see below)
            static uint64_t plns, ppns, pup, prup, pub; uint64_t lns, pns, up, rup, ub; mtl_create_ns(&lns, &pns); mtl_pkg_stats(&up, &rup); ub = mtl_upload_bytes();
            lf_rec *r = &g_lf[f % LFN]; r->f = f; r->fr = fr; r->nv = nv; r->ls = g_nvn_loadscreen_up ? g_nvn_loadscreen_up() : 0; r->t_s = (now_ns() - g_t0_ns) / 1e9; r->pso = (unsigned)(pso_ - ppso); r->lib = (unsigned)(lib_ - plib);
            r->make_ms = ((lns - plns) + (pns - ppns)) / 1e6; r->up = (unsigned)(up - pup); r->rup = (unsigned)(rup - prup); r->up_mb = (ub - pub) / 1048576.0; r->up_ms = up_ms;
            plns = lns; ppns = pns; pup = up; prup = rup; pub = ub;
        }
        plib = lib_; ppso = pso_;
        nvn_ps_trow(f, "@t_s", (now_ns() - g_t0_ns) / 1e9);
        // 单调时钟的绝对秒数：按时间轮换的进程内对照（gfx-ab-toggle、DM_HLE_SPIN_AB）据此给每帧分相位
        // absolute monotonic seconds, so time-based in-process A/B runs (gfx-ab-toggle, DM_HLE_SPIN_AB) can split frames by phase
        { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); nvn_ps_trow(f, "@mono_s", ts.tv_sec + ts.tv_nsec / 1e9); }
        // 客体线程唤醒次数，及其中目标在自旋、省掉信号的次数（hle_thread.c 的 wake）
        // Guest thread wakes, and those whose target was spinning so no signal was sent (hle_thread.c's wake)
        { static uint64_t pw, pk; uint64_t w, k; dm_hle_wake_counts(&w, &k); nvn_ps_trow(f, "@wakes", (double)(w - pw)); nvn_ps_trow(f, "@wake_skips", (double)(k - pk)); pw = w; pk = k; }
        nvn_ps_trow(f, "@drawable_ms", mtl_drawable_ns_take() / 1e6);
        nvn_ps_trow(f, "@sub_wall_ms", atomic_exchange(&g_sub_wall_ns, 0) / 1e6); nvn_ps_trow(f, "@sub_cpu_ms", atomic_exchange(&g_sub_cpu_ns, 0) / 1e6); nvn_ps_trow(f, "@sub_instr", (double)atomic_exchange(&g_sub_instr, 0));
    } else atomic_store(&g_nvn_ns, 0);
    nvn_ps_acq_wait_ns = nvn_ps_pq_wait_ns = 0;
    nvn_ps_fstat_present();
    if (f >= 8) { double g = mtl_gpu_ms(f - 8); if (g >= 0) { tpush(3, g); nvn_ps_trow(f - 8, "@gpu_ms", g); nvn_ps_gpu_feed(g); }   // GPU 时间滞后 8 帧取（已完成） | GPU time is taken 8 frames late (already completed)
        { lf_rec *r = &g_lf[(f - 8) % LFN];   // 长帧日志（缺省开，DM_LONGFRAME=0 关）：整帧 > 20 ms 或 GPU > 16.7 ms、且明显高于近况，才打一行 | long-frame log (on by default, DM_LONGFRAME=0 turns it off): a line is printed only when the whole frame > 20 ms or GPU > 16.7 ms, and it is clearly above recent conditions
          static int on = -1; if (on < 0) { const char *e = getenv("DM_LONGFRAME"); on = !(e && !strcmp(e, "0")); }
          // 「长」是相对近况说的：稳定跑在 30 帧（菜单 / 无窗口宿主）或持续过载时每帧都 > 20 ms，那不是长帧，不刷屏——要比近 16 帧的滑动均值高出四成才算
          // "Long" is relative to recent conditions: when running steadily at 30 fps (menus / windowless host) or under sustained overload, every frame is > 20 ms; those are not long frames and must not flood the log - a frame has to be 40% above the sliding mean of the last 16 frames to count
          static double ef = 16.7, eg = 8; int lf = r->fr > 20.0 && r->fr > 1.4 * ef, lg = g > 16.7 && g > 1.3 * eg;
          if (r->f == f - 8) { ef += ((r->fr < 3 * ef ? r->fr : 3 * ef) - ef) / 16; eg += ((g < 3 * eg ? g : 3 * eg) - eg) / 16; }
          if (on && r->f == f - 8 && f - 8 > 0 && (lf || lg)) { char b[512];
              snprintf(b, sizeof b, "帧 %llu（%.2f s）整帧 %.1f ms，提交+出图 %.1f ms，GPU %.1f ms；新建管线 %u 条 + 着色器库 %u 个共 %.1f ms；上传贴图 首传 %u 张 + 重传 %u 次 %.1f MB / %.1f ms",
                       (unsigned long long)r->f, r->t_s, r->fr, r->nv, g, r->pso, r->lib, r->make_ms, r->up, r->rup, r->up_mb, r->up_ms);
              // 整帧不长、只因 GPU 才记的行标出来：没有 GPU 读数的后端（安卓原先如此）只记得到整帧长的那种，分开数才能和旧记录比
              // Lines logged only because of the GPU, for a frame that was not long, are marked: a backend without GPU readings (Android until
              // now) logged only frames that were long, so counting the two apart keeps comparisons with older logs possible
              if (!lf) strlcat(b, "；整帧不长，GPU 长", sizeof b);
              // 可见性：长帧「晚出来」的那段时间屏幕上停着的是上一帧；上一帧若是读取画面（或本帧自己就是），玩家看到的只是读取画面多停了一下，没有运动被打断
              // Visibility: during the time a long frame "comes out late", what stays on screen is the previous frame; if the previous frame was a loading screen (or this frame itself is one), all the player sees is the loading screen staying a bit longer, with no motion interrupted
              const lf_rec *pv = &g_lf[(f - 9) % LFN]; int hidden = r->ls || (f >= 9 && pv->f == f - 9 && pv->ls);
              if (hidden) strlcat(b, "；接读取画面，不可见", sizeof b);
              dm_longframe_note(b); } }
        uint64_t g0, g1; if (nvn_ps_frame_rec() && mtl_gpu_span(f - 8, &g0, &g1)) { nvn_ps_trow(f - 8, "@gpu_beg_ms", (g0 - g_t0_ns) / 1e6); nvn_ps_trow(f - 8, "@gpu_end_ms", (g1 - g_t0_ns) / 1e6); } }
    prev_in = t0; prev_pass = ps; prev_draw = dr;
    dm_nvn_frame_mark();
    if (nvn_ps_frame % TWIN == 0) tsummary(nvn_ps_frame);
    { static uint64_t pc, py, pf; uint64_t i_, y_, c_ = clock_gettime_nsec_np(CLOCK_THREAD_CPUTIME_ID); thr_counts(&i_, &y_);   // 主线程（游戏线程）的每帧 CPU 与平均主频：与「翻译细项」行的翻译线程对照，分「整机降频」还是「翻译线程被放小核」 | Per-frame CPU and average clock of the main (game) thread: compared with the translation thread on the "translation detail" line, to tell "whole-chip downclocking" from "translation thread placed on an efficiency core"
      if (nvn_ps_frame % TWIN == 0) { if (pf && nvn_ps_frame > pf && c_ > pc) { double gh = (double)(y_ - py) / (double)(c_ - pc); const char *src = "周期 / CPU 时间";
#ifdef __ANDROID__
          if (y_ == py && dm_cpu_cur_khz) { int k = dm_cpu_cur_khz(sched_getcpu()); if (k > 0) { gh = k / 1e6; src = "当前核 cpufreq，无周期计数器"; } }   // [ETERNAL][measure] A0: the cycle counters read 0 on Android
#endif
          LOG("[nvn] 主线程 至帧 %llu：每帧 CPU %.2f ms，平均主频 %.2f GHz（%s）", (unsigned long long)nvn_ps_frame, (c_ - pc) / 1e6 / (double)(nvn_ps_frame - pf), gh, src); } pc = c_; py = y_; pf = nvn_ps_frame; } }
    { xjob j = {XJ_FRAME}; j.frame = nvn_ps_frame; j.period = nvn_ps_present_period(o) / 1e9; x_push(&j); }   // 帧号随队列生效（见翻译队列说明） | The frame number takes effect in queue order (see the translation queue notes)
    // 真机语义：出图只入队、立即返回；本帧显示时刻按节拍器排，该贴图到「显示时刻 + 一个周期」才可再获取（阻塞在 AcquireTexture）
    // Real-device semantics: present only enqueues and returns immediately; this frame's display time is scheduled by the pacer, and the texture can be acquired again only at "display time + one period" (blocking in AcquireTexture)
    // [ETERNAL route B pace 26.11] the same steps, shared with DM_VK_NATIVE=1 (host/hle_etr_vkn_pace.c): dm_nvn_pace_period (adaptive tier +
    // the period), nvn_pace_present (the slot, avail), display_feed / presented_feed (above)
    const uint64_t period = dm_nvn_pace_period(w, 1), slot = nvn_pace_present(&o->pace, o->avail, idx, dm_nvn_pace_now(), period);
    nvn_ps_display_feed(f, slot, period);
    // 实际呈现间隔（窗口模式）：滞后 8 次出图取（呈现回调已到），第 n 次与第 n−1 次之差；−1 = 被丢弃
    // Actual presentation interval (windowed mode): taken 8 presents late (the presented callback has arrived by then), as the difference between the n-th and the (n−1)-th; −1 = discarded
    if (o->presents > 9) { uint64_t n = o->presents - 8; nvn_ps_presented_feed(f, mtl_presented_time(n), mtl_presented_time(n - 1)); }
    if (f >= 8 && nvn_ps_slow_on()) nvn_ps_slow_emit(f - 8);
    prev_out = now_ns();
}

#ifdef DM_GAME_DOOM
// ---------- DOOM: NVN entry points the D2R renderer never used ----------
// GPU addresses are host pointers (see nvnMemoryPoolGetBufferAddress), so a buffer is just {pool, offset, size}.
typedef struct { NVNdevice *dev; pool_t *pool; int64_t off; uint64_t size; } buf_builder_t;   FITS(buf_builder_t, NVNbufferBuilder);
#ifdef DM_GAME_ETERNAL
// [ETERNAL] 32 bytes, the buffer record size nxnative runs NVN 55 games with (the 40-byte one below is unproven there): no magic (nothing reads it)
typedef struct { uint8_t *mem; pool_t *pool; int64_t off; uint64_t size; } buf_t;  FITS(buf_t, NVNbuffer);
FITS55(buf_builder_t, 32, "BOTWRecomp writes dev@0 .. size@0x18"); FITS55(buf_t, 32, "nxnative");
#define BUF_MAGIC(o, v) ((void)(o))
#else
typedef struct { uint32_t magic; pool_t *pool; int64_t off; uint64_t size; uint8_t *mem; } buf_t;  FITS(buf_t, NVNbuffer);
#define BUF_MAGIC(o, v) ((o)->magic = (v))
#endif
NVN(nvnBufferBuilderSetDefaults, void, NVNbufferBuilder *b) { NVNdevice *d = ((buf_builder_t *)b)->dev; memset(b, 0, sizeof(buf_builder_t)); ((buf_builder_t *)b)->dev = d; }
NVN(nvnBufferBuilderSetDevice, void, NVNbufferBuilder *b, NVNdevice *d) { ((buf_builder_t *)b)->dev = d; }
NVN(nvnBufferBuilderSetStorage, void, NVNbufferBuilder *b, NVNmemoryPool *p, ptrdiff_t off, size_t n) {
    buf_builder_t *s = (buf_builder_t *)b; s->pool = (pool_t *)p; s->off = off; s->size = n;
}
NVN(nvnBufferBuilderGetMemoryOffset, ptrdiff_t, const NVNbufferBuilder *b) { return ((const buf_builder_t *)b)->off; }
NVN(nvnBufferBuilderGetSize, size_t, const NVNbufferBuilder *b) { return ((const buf_builder_t *)b)->size; }
NVN(nvnBufferInitialize, NVNboolean, NVNbuffer *buf, const NVNbufferBuilder *b) {
    const buf_builder_t *s = (const buf_builder_t *)b; buf_t *o = (buf_t *)buf;
    if (!s->pool || !s->pool->mem || s->off < 0 || (uint64_t)s->off + s->size > s->pool->size) {
        LOG("【红】BufferInitialize: storage outside its pool (pool=%p off=%#llx size=%#llx)", (void *)s->pool, (long long)s->off, (unsigned long long)s->size);
        return 0;
    }
#ifdef DM_GAME_ETERNAL
    if (s->pool->vp && !nvn_vpool_host(s->pool, s->off, s->size)) {   // [ETERNAL] beyond the host range reserved for a virtual pool (see vpool_init)
        LOG("【红】BufferInitialize: virtual pool %p has no host range at %#llx+%#llx", (void *)s->pool, (long long)s->off, (unsigned long long)s->size);
        return 0;
    }
#endif
    BUF_MAGIC(o, MAGIC('B', 'U', 'F', 'F')); o->pool = s->pool; o->off = s->off; o->size = s->size; o->mem = s->pool->mem + s->off;
    OLOG("Buffer %p mem=%p size=%#llx", (void *)buf, (void *)o->mem, (unsigned long long)o->size);
    return 1;
}
NVN(nvnBufferSetDebugLabel, void, NVNbuffer *b, const char *l) { (void)b; (void)l; }
NVN(nvnBufferFinalize, void, NVNbuffer *b) { BUF_MAGIC((buf_t *)b, 0); }
NVN(nvnBufferMap, void *, const NVNbuffer *b) { return ((const buf_t *)b)->mem; }
NVN(nvnBufferGetAddress, NVNbufferAddress, const NVNbuffer *b) { return (NVNbufferAddress)((const buf_t *)b)->mem; }
NVN(nvnBufferFlushMappedRange, void, const NVNbuffer *b, ptrdiff_t off, size_t n) { (void)b; (void)off; (void)n; }
NVN(nvnBufferInvalidateMappedRange, void, const NVNbuffer *b, ptrdiff_t off, size_t n) { (void)b; (void)off; (void)n; }
NVN(nvnBufferGetMemoryPool, NVNmemoryPool *, const NVNbuffer *b) { return (NVNmemoryPool *)((const buf_t *)b)->pool; }
NVN(nvnBufferGetMemoryOffset, ptrdiff_t, const NVNbuffer *b) { return ((const buf_t *)b)->off; }
NVN(nvnBufferGetSize, size_t, const NVNbuffer *b) { return ((const buf_t *)b)->size; }

NVN(nvnMemoryPoolMap, void *, const NVNmemoryPool *p) { return ((const pool_t *)p)->mem; }
NVN(nvnMemoryPoolGetSize, size_t, const NVNmemoryPool *p) { return ((const pool_t *)p)->size; }
NVN(nvnMemoryPoolGetFlags, NVNmemoryPoolFlags, const NVNmemoryPool *p) { return (NVNmemoryPoolFlags)((const pool_t *)p)->flags; }

// Combined texture handle: texture index in bits 0..19, sampler index from bit 20 (same layout as the separate handles above).
NVN(nvnDeviceGetTextureHandle, NVNtextureHandle, const NVNdevice *d, int tex, int samp) { (void)d; return (NVNtextureHandle)((uint64_t)tex | (uint64_t)samp << 20); }
NVN(nvnTextureGetTextureAddress, NVNtextureAddress, const NVNtexture *t) { return (NVNtextureAddress)((const tex_t *)t)->mem; }
// Images share the texture pool's index space; image handle == index (nvnDeviceGetImageHandle), so register like a texture.
NVN(nvnTexturePoolRegisterImage, void, const NVNtexturePool *tp, int id, const NVNtexture *t, const NVNtextureView *v) { (void)tp; mtl_reg_tex(id, (const tex_t *)t, GVIEW(v)); }
// Fast-clear colour/depth registration is a Maxwell compression hint; Vulkan clears need no registry.
NVN(nvnDeviceRegisterFastClearColor, NVNboolean, NVNdevice *d, const float *c, NVNformat f) { (void)d; (void)c; (void)f; return 1; }
NVN(nvnDeviceRegisterFastClearColori, NVNboolean, NVNdevice *d, const int *c, NVNformat f) { (void)d; (void)c; (void)f; return 1; }
NVN(nvnDeviceRegisterFastClearColorui, NVNboolean, NVNdevice *d, const uint32_t *c, NVNformat f) { (void)d; (void)c; (void)f; return 1; }
NVN(nvnDeviceRegisterFastClearDepth, NVNboolean, NVNdevice *d, float z) { (void)d; (void)z; return 1; }
// Min/max reduction samplers (depth pyramids, Hi-Z): carried to the Vulkan sampler as VkSamplerReductionModeCreateInfo when the device
// enabled samplerFilterMinmax (xbg_game.cpp sampler_slow), otherwise sampled as average (logged once there).
NVN(nvnSamplerBuilderSetReductionFilter, void, NVNsamplerBuilder *b, NVNsamplerReduction r) { SB(b)->reduction = (uint8_t)(r <= NVN_SAMPLER_REDUCTION_MAX ? r : 0); }
NVN(nvnSamplerBuilderGetReductionFilter, NVNsamplerReduction, const NVNsamplerBuilder *b) { return (NVNsamplerReduction)((const samp_builder_t *)b)->p.reduction; }
NVN(nvnSamplerGetReductionFilter, NVNsamplerReduction, const NVNsampler *s) { return (NVNsamplerReduction)((const samp_t *)s)->p.reduction; }
// Integer border colours: the engine only knows the canonical borders (0,0,0,0 / 0,0,0,1 / 1,1,1,1), which read the same as floats
static void border_from_int(samp_par *o, const int32_t *c, int is_signed) {
    for (int i = 0; i < 4; i++) o->border[i] = is_signed ? (float)c[i] : (float)(uint32_t)c[i];
}
NVN(nvnSamplerBuilderSetBorderColori, void, NVNsamplerBuilder *b, const int *c) { border_from_int(SB(b), c, 1); }
NVN(nvnSamplerBuilderSetBorderColorui, void, NVNsamplerBuilder *b, const uint32_t *c) { border_from_int(SB(b), (const int32_t *)c, 0); }
NVN(nvnSamplerBuilderGetBorderColor, void, const NVNsamplerBuilder *b, float *c) { memcpy(c, ((const samp_builder_t *)b)->p.border, 16); }
NVN(nvnSamplerBuilderGetLodClamp, void, const NVNsamplerBuilder *b, float *lo, float *hi) { const samp_par *o = &((const samp_builder_t *)b)->p; *lo = o->lod_min; *hi = o->lod_max; }
NVN(nvnSamplerBuilderGetLodBias, float, const NVNsamplerBuilder *b) { return ((const samp_builder_t *)b)->p.lod_bias; }
NVN(nvnSamplerBuilderGetCompare, void, const NVNsamplerBuilder *b, NVNcompareMode *m, NVNcompareFunc *f) { const samp_par *o = &((const samp_builder_t *)b)->p; *m = (NVNcompareMode)o->cmp_mode; *f = (NVNcompareFunc)o->cmp_func; }
NVN(nvnSamplerBuilderGetMaxAnisotropy, float, const NVNsamplerBuilder *b) { return ((const samp_builder_t *)b)->p.aniso; }
#define SP(s) (&((const samp_t *)(s))->p)
NVN(nvnSamplerGetMinMagFilter, void, const NVNsampler *s, NVNminFilter *mi, NVNmagFilter *ma) { *mi = (NVNminFilter)SP(s)->minf; *ma = (NVNmagFilter)SP(s)->magf; }
NVN(nvnSamplerGetWrapMode, void, const NVNsampler *s, NVNwrapMode *a, NVNwrapMode *b, NVNwrapMode *c) { *a = (NVNwrapMode)SP(s)->ws; *b = (NVNwrapMode)SP(s)->wt; *c = (NVNwrapMode)SP(s)->wr; }
NVN(nvnSamplerGetLodClamp, void, const NVNsampler *s, float *lo, float *hi) { *lo = SP(s)->lod_min; *hi = SP(s)->lod_max; }
NVN(nvnSamplerGetLodBias, float, const NVNsampler *s) { return SP(s)->lod_bias; }
NVN(nvnSamplerGetCompare, void, const NVNsampler *s, NVNcompareMode *m, NVNcompareFunc *f) { *m = (NVNcompareMode)SP(s)->cmp_mode; *f = (NVNcompareFunc)SP(s)->cmp_func; }
NVN(nvnSamplerGetBorderColor, void, const NVNsampler *s, float *c) { memcpy(c, SP(s)->border, 16); }
NVN(nvnSamplerGetMaxAnisotropy, float, const NVNsampler *s) { return SP(s)->aniso; }
NVN(nvnSamplerCompare, NVNboolean, const NVNsampler *a, const NVNsampler *b) { return !memcmp(SP(a), SP(b), sizeof(samp_par)); }
NVN(nvnSamplerPoolRegisterSamplerBuilder, void, const NVNsamplerPool *sp, int id, const NVNsamplerBuilder *b) { (void)sp; mtl_reg_samp(id, &((const samp_builder_t *)b)->p); }
NVN(nvnSamplerPoolGetMemoryPool, const NVNmemoryPool *, const NVNsamplerPool *sp) { return (const NVNmemoryPool *)((const dpool_t *)sp)->pool; }
NVN(nvnSamplerPoolGetMemoryOffset, ptrdiff_t, const NVNsamplerPool *sp) { return (ptrdiff_t)((const dpool_t *)sp)->off; }
NVN(nvnSamplerPoolGetSize, int, const NVNsamplerPool *sp) { return ((const dpool_t *)sp)->n; }
NVN(nvnTexturePoolGetMemoryPool, const NVNmemoryPool *, const NVNtexturePool *tp) { return (const NVNmemoryPool *)((const dpool_t *)tp)->pool; }
NVN(nvnTexturePoolGetMemoryOffset, ptrdiff_t, const NVNtexturePool *tp) { return (ptrdiff_t)((const dpool_t *)tp)->off; }
NVN(nvnTexturePoolGetSize, int, const NVNtexturePool *tp) { return ((const dpool_t *)tp)->n; }

// Component swizzle / depth-stencil sampling mode: stored on the texture (builder) and on views, applied by the Vulkan engine as
// VkImageViewCreateInfo.components / the stencil aspect (xbg_game.cpp Image::view). A view's swizzle replaces the texture's own.
// (Same model as nxnative dm/gfx/nvn/hle_nvn.c TextureBuilderSetSwizzle / TextureViewSetSwizzle.)
#define SWZ_IDENTITY (2u | 3u << 3 | 4u << 6 | 5u << 9)
static unsigned tex_swz(const tex_t *t) { return t->set_swz ? t->swz : SWZ_IDENTITY; }
NVN(nvnTextureBuilderSetSwizzle, void, NVNtextureBuilder *b, NVNtextureSwizzle r, NVNtextureSwizzle g, NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    tex_builder_t *o = TB(b); o->swz = (uint16_t)((r & 7) | (g & 7) << 3 | (bl & 7) << 6 | (a & 7) << 9); o->set_swz = o->swz != SWZ_IDENTITY;
}
NVN(nvnTextureBuilderSetDepthStencilMode, void, NVNtextureBuilder *b, NVNtextureDepthStencilMode m) { TB(b)->stencil = m == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL; }
NVN(nvnTextureGetSwizzle, void, const NVNtexture *t, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) {
    unsigned w = tex_swz(CTX(t));
    if (r) *r = (NVNtextureSwizzle)(w & 7);
    if (g) *g = (NVNtextureSwizzle)(w >> 3 & 7);
    if (b) *b = (NVNtextureSwizzle)(w >> 6 & 7);
    if (a) *a = (NVNtextureSwizzle)(w >> 9 & 7);
}
NVN(nvnTextureGetDepthStencilMode, NVNtextureDepthStencilMode, const NVNtexture *t) { return CTX(t)->stencil ? NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; }
NVN(nvnTextureViewSetSwizzle, void, NVNtextureView *v, NVNtextureSwizzle r, NVNtextureSwizzle g, NVNtextureSwizzle bl, NVNtextureSwizzle a) {
    VEDIT(v, w->set_swizzle = 1; w->swz[0] = (uint8_t)r; w->swz[1] = (uint8_t)g; w->swz[2] = (uint8_t)bl; w->swz[3] = (uint8_t)a);
}
NVN(nvnTextureViewSetDepthStencilMode, void, NVNtextureView *v, NVNtextureDepthStencilMode m) { VEDIT(v, w->set_dsmode = 1; w->dsmode = m == NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL); }
NVN(nvnTextureViewGetSwizzle, NVNboolean, const NVNtextureView *v, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *b, NVNtextureSwizzle *a) {
    const view_t *w = GVIEW(v); NVNtextureSwizzle *o[4] = {r, g, b, a};
    for (int c = 0; c < 4; c++) if (o[c]) *o[c] = (NVNtextureSwizzle)(w->set_swizzle ? w->swz[c] : NVN_TEXTURE_SWIZZLE_R + c);
    return w->set_swizzle;
}
NVN(nvnTextureViewGetDepthStencilMode, NVNboolean, const NVNtextureView *v, NVNtextureDepthStencilMode *m) {
    const view_t *w = GVIEW(v); if (m) *m = (NVNtextureDepthStencilMode)w->dsmode; return w->set_dsmode;
}
NVN(nvnTextureViewGetLevels, NVNboolean, const NVNtextureView *v, int *base, int *n) { const view_t *w = GVIEW(v); *base = w->base_level; *n = w->nlevels; return w->set_levels; }
NVN(nvnTextureViewGetFormat, NVNboolean, const NVNtextureView *v, NVNformat *f) { const view_t *w = GVIEW(v); *f = (NVNformat)w->format; return w->set_format; }
NVN(nvnTextureViewGetTarget, NVNboolean, const NVNtextureView *v, NVNtextureTarget *t) { const view_t *w = GVIEW(v); *t = (NVNtextureTarget)w->target; return w->set_target; }
NVN(nvnTextureBuilderSetSize3D, void, NVNtextureBuilder *b, int w, int h, int dp) { TB(b)->d.width = w; TB(b)->d.height = h; TB(b)->d.depth = dp; }
NVN(nvnTextureBuilderSetSize2D, void, NVNtextureBuilder *b, int w, int h) { TB(b)->d.width = w; TB(b)->d.height = h; TB(b)->d.depth = 1; }
#define CTB(b) ((const tex_builder_t *)(b))
NVN(nvnTextureBuilderGetTarget, NVNtextureTarget, const NVNtextureBuilder *b) { return (NVNtextureTarget)CTB(b)->d.target; }
NVN(nvnTextureBuilderGetWidth, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.width; }
NVN(nvnTextureBuilderGetHeight, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.height; }
NVN(nvnTextureBuilderGetDepth, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.depth; }
NVN(nvnTextureBuilderGetLevels, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.levels; }
NVN(nvnTextureBuilderGetFormat, NVNformat, const NVNtextureBuilder *b) { return (NVNformat)CTB(b)->d.format; }
NVN(nvnTextureBuilderGetSamples, int, const NVNtextureBuilder *b) { return (int)CTB(b)->d.samples; }
NVN(nvnTextureBuilderGetStride, ptrdiff_t, const NVNtextureBuilder *b) { return (ptrdiff_t)CTB(b)->d.stride; }
NVN_NOPROTO(nvnTextureBuilderGetMemoryPool, const NVNmemoryPool *, const NVNtextureBuilder *b) { return (const NVNmemoryPool *)CTB(b)->pool; }
NVN(nvnTextureBuilderGetMemoryOffset, ptrdiff_t, const NVNtextureBuilder *b) { return (ptrdiff_t)CTB(b)->off; }
NVN(nvnTextureBuilderGetDepthStencilMode, NVNtextureDepthStencilMode, const NVNtextureBuilder *b) { return CTB(b)->stencil ? NVN_TEXTURE_DEPTH_STENCIL_MODE_STENCIL : NVN_TEXTURE_DEPTH_STENCIL_MODE_DEPTH; }
NVN_NOPROTO(nvnTextureBuilderGetDevice, const NVNdevice *, const NVNtextureBuilder *b) { return CTB(b)->dev; }
#ifdef DM_GAME_ETERNAL
// [ETERNAL] Eternal allocates ZCull save storage from this size and aborts on a 0-byte allocation ("Failed to allocate 0 bytes ...
// Alloc-tag: IMAGE"). The host has no ZCull (Save/RestoreZCullData are no-ops), so any plausible size works: 1 byte per 8x8 tile x4,
// 4 KiB aligned (~58 KiB at 1280x720).
NVN(nvnTextureBuilderGetZCullStorageSize, size_t, const NVNtextureBuilder *b) {
    size_t w = (size_t)(TB(b)->d.width > 0 ? TB(b)->d.width : 1), h = (size_t)(TB(b)->d.height > 0 ? TB(b)->d.height : 1);
    return ((w + 7) / 8 * ((h + 7) / 8) * 4 + 0xFFF) & ~(size_t)0xFFF;
}
#else
NVN(nvnTextureBuilderGetZCullStorageSize, size_t, const NVNtextureBuilder *b) { (void)b; return 0; }   // no zcull on the host
#endif
NVN(nvnTextureGetTarget, NVNtextureTarget, const NVNtexture *t) { return (NVNtextureTarget)CTX(t)->d.target; }
NVN(nvnTextureGetFormat, NVNformat, const NVNtexture *t) { return (NVNformat)CTX(t)->d.format; }
NVN(nvnTextureGetSamples, int, const NVNtexture *t) { return (int)CTX(t)->d.samples; }
NVN(nvnTextureGetStride, ptrdiff_t, const NVNtexture *t) { return (ptrdiff_t)CTX(t)->d.stride; }
NVN_NOPROTO(nvnTextureGetMemoryPool, const NVNmemoryPool *, const NVNtexture *t) { return (const NVNmemoryPool *)CTX(t)->pool; }
NVN(nvnTextureGetMemoryOffset, ptrdiff_t, const NVNtexture *t) { return (ptrdiff_t)CTX(t)->off; }
#ifdef DM_GAME_ETERNAL
NVN(nvnTextureGetZCullStorageSize, size_t, const NVNtexture *t) {   // same plausible size as the builder query
    size_t w = (size_t)(CTX(t)->d.width > 0 ? CTX(t)->d.width : 1), h = (size_t)(CTX(t)->d.height > 0 ? CTX(t)->d.height : 1);
    return ((w + 7) / 8 * ((h + 7) / 8) * 4 + 0xFFF) & ~(size_t)0xFFF;
}
#else
NVN(nvnTextureGetZCullStorageSize, size_t, const NVNtexture *t) { (void)t; return 0; }
#endif
NVN(nvnTextureGetLevels, int, const NVNtexture *t) { return (int)((const tex_t *)t)->d.levels; }
// CPU texel upload into the texture's own storage (block-linear or pitch-linear), one block at a time; the written storage
// range is announced to dirty tracking first so the renderer re-uploads it.
static void write_texels(const tex_t *o, const view_t *v, const NVNcopyRegion *r, const uint8_t *src, ptrdiff_t row, ptrdiff_t img) {
    int bw, bh, bpb = nvn_fmt_bpb(o->d.format, &bw, &bh);
    if (!bpb || !o->mem) { LOG("【红】TextureWriteTexels: format %d / storage unsupported", o->d.format); return; }
    uint32_t bx0 = (uint32_t)r->xoffset / bw, by0 = (uint32_t)r->yoffset / bh;
    uint32_t nbx = (uint32_t)(r->width + bw - 1) / bw, nby = (uint32_t)(r->height + bh - 1) / bh;
    if (!row) row = (ptrdiff_t)nbx * bpb;
    if (!img) img = row * nby;
    unsigned level = v && v->set_levels ? (unsigned)v->base_level : 0, layer0 = v && v->set_layers ? (unsigned)v->min_layer : 0;
    int is3d = o->d.target == NVN_TEXTURE_TARGET_3D;
    unsigned nz = (unsigned)(r->depth > 0 ? r->depth : 1);
    for (unsigned k = 0; k < nz; k++) {
        unsigned layer = is3d ? layer0 : layer0 + (unsigned)r->zoffset + k, z = is3d ? (unsigned)r->zoffset + k : 0;
        const uint8_t *s = src + (ptrdiff_t)k * img;
        if (o->d.flags & NVN_TEXTURE_FLAGS_LINEAR) {
            uint8_t *base = o->mem + nvn_tex_level_offset(&o->d, level) + (uint64_t)layer * o->L.layer_size;
            for (uint32_t y = 0; y < nby; y++) {
                uint8_t *dst = base + (uint64_t)(by0 + y) * o->d.stride + (uint64_t)bx0 * bpb;
                dm_guest_write_prepare(dst, (size_t)nbx * bpb); memcpy(dst, s + y * row, (size_t)nbx * bpb);
            }
            continue;
        }
        uint32_t row_bytes, rows, slices, ubpb; uint64_t base; unsigned tH, tD;
        if (nvn_deswizzle_geom(&o->d, level, layer, &row_bytes, &rows, &slices, &base, &tH, &tD, &ubpb)) { LOG("【红】TextureWriteTexels: layout unsupported"); return; }
        uint8_t *lvl = o->mem + base;
        {   // [DOOM] unprotect only the GOB blocks the rectangle touches (was the whole level: 89 MB / ~21k pages per VT page write)
            const uint64_t block = 512ull << (tH + tD); const uint32_t brows = 8u << tH;
            for (uint32_t y = by0 - by0 % brows; y < by0 + nby; y += brows) {
                uint32_t yy = y < by0 ? by0 : y;
                uint64_t lo = nvn_bl_offset(bx0 * bpb, yy, z, row_bytes, rows, tH, tD) & ~(block - 1);
                uint64_t hi = (nvn_bl_offset((bx0 + nbx - 1) * bpb, yy, z, row_bytes, rows, tH, tD) | (block - 1)) + 1;
                dm_guest_write_prepare(lvl + lo, (size_t)(hi - lo));
            }
        }
        for (uint32_t y = 0; y < nby; y++)
            for (uint32_t x = 0; x < nbx; x++)
                memcpy(lvl + nvn_bl_offset((bx0 + x) * bpb, by0 + y, z, row_bytes, rows, tH, tD), s + y * row + (ptrdiff_t)x * bpb, (size_t)bpb);
    }
}
// DM_GFX_VT_ATOMIC=1: the whole write (unprotect + memcpy) excludes the renderer's protect + partial re-upload (nvn_dirty.h).
NVN(nvnTextureWriteTexels, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const void *src) {
    x_drain(); int lk = nvn_texel_sync_on(); if (lk) nvn_texel_lock(); write_texels(CTX(t), GVIEW(v), r, src, 0, 0); if (lk) nvn_texel_unlock();
}
NVN(nvnTextureWriteTexelsStrided, void, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const void *src, ptrdiff_t row, ptrdiff_t img) {
    x_drain(); int lk = nvn_texel_sync_on(); if (lk) nvn_texel_lock(); write_texels(CTX(t), GVIEW(v), r, src, row, img); if (lk) nvn_texel_unlock();
}
// ---------- state-object getters / setters D2R never used ----------
NVN(nvnBlendStateGetBlendTarget, int, const NVNblendState *s) { return (int)((const blend_st *)s)->target; }
NVN(nvnBlendStateGetBlendFunc, void, const NVNblendState *s, NVNblendFunc *sr, NVNblendFunc *dr, NVNblendFunc *sa, NVNblendFunc *da) {
    const blend_st *o = (const blend_st *)s; *sr = (NVNblendFunc)o->src_rgb; *dr = (NVNblendFunc)o->dst_rgb; *sa = (NVNblendFunc)o->src_a; *da = (NVNblendFunc)o->dst_a;
}
NVN(nvnBlendStateGetBlendEquation, void, const NVNblendState *s, NVNblendEquation *er, NVNblendEquation *ea) { *er = (NVNblendEquation)((const blend_st *)s)->eq_rgb; *ea = (NVNblendEquation)((const blend_st *)s)->eq_a; }
NVN(nvnColorStateSetLogicOp, void, NVNcolorState *s, NVNlogicOp op) { ST(color_st, s)->logic_op = op; }
NVN(nvnColorStateSetAlphaTest, void, NVNcolorState *s, NVNalphaFunc f) {
    ST(color_st, s)->alpha_func = f;
    if (f != NVN_ALPHA_FUNC_ALWAYS) { static int once; if (!once++) LOG("[nvn] ColorStateSetAlphaTest %d: no fixed-function alpha test on Vulkan (shaders discard)", (int)f); }
}
NVN(nvnColorStateGetBlendEnable, NVNboolean, const NVNcolorState *s, int i) { return i >= 0 && i < 8 && (((const color_st *)s)->blend_en >> i & 1); }
NVN(nvnColorStateGetLogicOp, NVNlogicOp, const NVNcolorState *s) { return (NVNlogicOp)((const color_st *)s)->logic_op; }
NVN(nvnColorStateGetAlphaTest, NVNalphaFunc, const NVNcolorState *s) { return (NVNalphaFunc)((const color_st *)s)->alpha_func; }
NVN(nvnChannelMaskStateGetChannelMask, void, const NVNchannelMaskState *s, int i, NVNboolean *r, NVNboolean *g, NVNboolean *b, NVNboolean *a) {
    uint32_t m = i >= 0 && i < 8 ? ((const chmask_st *)s)->mask >> (4 * i) & 15 : 15; *r = m & 1; *g = (m >> 1) & 1; *b = (m >> 2) & 1; *a = (m >> 3) & 1;
}
NVN(nvnMultisampleStateSetAlphaToCoverageDither, void, NVNmultisampleState *s, uint32_t e) { ST(ms_st, s)->a2c_dither = B(e) != 0; }
NVN(nvnMultisampleStateSetRasterSamples, void, NVNmultisampleState *s, int n) { ST(ms_st, s)->raster_samples = (uint8_t)n; }
NVN(nvnMultisampleStateSetCoverageModulationMode, void, NVNmultisampleState *s, NVNcoverageModulationMode m) { ST(ms_st, s)->cov_mod = (uint8_t)m; }
NVN(nvnMultisampleStateSetCoverageToColorEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_st, s)->cov2color_en = B(e) != 0; }
NVN(nvnMultisampleStateSetCoverageToColorOutput, void, NVNmultisampleState *s, int o) { ST(ms_st, s)->cov2color_out = (uint8_t)o; }
NVN(nvnMultisampleStateSetSampleLocationsGridEnable, void, NVNmultisampleState *s, uint32_t e) { ST(ms_st, s)->sl_grid = B(e) != 0; }
NVN(nvnMultisampleStateGetMultisampleEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_st *)s)->enable; }
NVN(nvnMultisampleStateGetSamples, int, const NVNmultisampleState *s) { return ((const ms_st *)s)->samples; }
NVN(nvnMultisampleStateGetAlphaToCoverageEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_st *)s)->a2c; }
NVN(nvnMultisampleStateGetAlphaToCoverageDither, NVNboolean, const NVNmultisampleState *s) { return ((const ms_st *)s)->a2c_dither; }
NVN(nvnMultisampleStateGetRasterSamples, int, NVNmultisampleState *s) { return ((const ms_st *)s)->raster_samples; }
NVN(nvnMultisampleStateGetCoverageModulationMode, NVNcoverageModulationMode, const NVNmultisampleState *s) { return (NVNcoverageModulationMode)((const ms_st *)s)->cov_mod; }
NVN(nvnMultisampleStateGetCoverageToColorEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_st *)s)->cov2color_en; }
NVN(nvnMultisampleStateGetCoverageToColorOutput, int, const NVNmultisampleState *s) { return ((const ms_st *)s)->cov2color_out; }
NVN(nvnMultisampleStateGetSampleLocationsEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_st *)s)->sl_en; }
NVN(nvnMultisampleStateGetSampleLocationsGridEnable, NVNboolean, const NVNmultisampleState *s) { return ((const ms_st *)s)->sl_grid; }
NVN(nvnPolygonStateGetCullFace, NVNface, const NVNpolygonState *s) { return (NVNface)((const poly_st *)s)->cull; }
NVN(nvnPolygonStateGetFrontFace, NVNfrontFace, const NVNpolygonState *s) { return (NVNfrontFace)((const poly_st *)s)->front; }
NVN(nvnPolygonStateGetPolygonMode, NVNpolygonMode, const NVNpolygonState *s) { return (NVNpolygonMode)((const poly_st *)s)->mode; }
NVN(nvnPolygonStateGetPolygonOffsetEnables, NVNpolygonOffsetEnable, const NVNpolygonState *s) { return (NVNpolygonOffsetEnable)((const poly_st *)s)->offset_en; }
NVN(nvnDepthStencilStateGetDepthTestEnable, NVNboolean, const NVNdepthStencilState *s) { return ((const ds_st *)s)->dt; }
NVN(nvnDepthStencilStateGetDepthWriteEnable, NVNboolean, const NVNdepthStencilState *s) { return ((const ds_st *)s)->dw; }
NVN(nvnDepthStencilStateGetDepthFunc, NVNdepthFunc, const NVNdepthStencilState *s) { return (NVNdepthFunc)((const ds_st *)s)->df; }
NVN(nvnDepthStencilStateGetStencilTestEnable, NVNboolean, const NVNdepthStencilState *s) { return ((const ds_st *)s)->st; }
NVN(nvnDepthStencilStateGetStencilFunc, NVNstencilFunc, const NVNdepthStencilState *s, NVNface f) { const ds_st *o = (const ds_st *)s; return (NVNstencilFunc)(f == NVN_FACE_BACK ? o->sf_b : o->sf_f); }
NVN(nvnDepthStencilStateGetStencilOp, void, const NVNdepthStencilState *s, NVNface f, NVNstencilOp *fail, NVNstencilOp *zf, NVNstencilOp *zp) {
    const ds_st *o = (const ds_st *)s; int b = f == NVN_FACE_BACK;
    *fail = (NVNstencilOp)(b ? o->fail_b : o->fail_f); *zf = (NVNstencilOp)(b ? o->zfail_b : o->zfail_f); *zp = (NVNstencilOp)(b ? o->zpass_b : o->zpass_f);
}
NVN(nvnVertexAttribStateGetFormat, void, const NVNvertexAttribState *s, NVNformat *f, ptrdiff_t *off) { *f = (NVNformat)((const va_st *)s)->fmt; *off = ((const va_st *)s)->offset; }
NVN(nvnVertexAttribStateGetStreamIndex, int, const NVNvertexAttribState *s) { return (int)((const va_st *)s)->stream; }
NVN(nvnVertexStreamStateGetStride, ptrdiff_t, const NVNvertexStreamState *s) { return (ptrdiff_t)((const vs_st *)s)->stride; }
NVN(nvnVertexStreamStateGetDivisor, int, const NVNvertexStreamState *s) { return (int)((const vs_st *)s)->divisor; }
NVN(nvnSamplerBuilderGetBorderColori, void, const NVNsamplerBuilder *b, int *c) { for (int i = 0; i < 4; i++) c[i] = (int)((const samp_builder_t *)b)->p.border[i]; }
NVN(nvnSamplerBuilderGetBorderColorui, void, const NVNsamplerBuilder *b, uint32_t *c) { for (int i = 0; i < 4; i++) c[i] = (uint32_t)((const samp_builder_t *)b)->p.border[i]; }
NVN(nvnSamplerGetBorderColori, void, const NVNsampler *s, int *c) { for (int i = 0; i < 4; i++) c[i] = (int)SP(s)->border[i]; }
NVN(nvnSamplerGetBorderColorui, void, const NVNsampler *s, uint32_t *c) { for (int i = 0; i < 4; i++) c[i] = (uint32_t)SP(s)->border[i]; }
NVN(nvnTextureViewCompare, NVNboolean, const NVNtextureView *a, const NVNtextureView *b) { return !memcmp(a, b, VIEW_GUEST_SIZE); }
NVN(nvnTextureBuilderGetSwizzle, void, const NVNtextureBuilder *b, NVNtextureSwizzle *r, NVNtextureSwizzle *g, NVNtextureSwizzle *bl, NVNtextureSwizzle *a) {
    unsigned w = CTB(b)->set_swz ? CTB(b)->swz : SWZ_IDENTITY;
    if (r) *r = (NVNtextureSwizzle)(w & 7);
    if (g) *g = (NVNtextureSwizzle)(w >> 3 & 7);
    if (bl) *bl = (NVNtextureSwizzle)(w >> 6 & 7);
    if (a) *a = (NVNtextureSwizzle)(w >> 9 & 7);
}

// ---------- device / queue / window ----------
// Counter timestamps are NVN's 614.4 MHz ticks (384 per 625 ns; nxnative nvn_timestamp.h, MIT), written by the Vulkan engine
// (xbg_game.cpp write_report). They were 19.2 MHz ticks: a game subtracting raw reports saw its GPU time 32x too short.
NVN(nvnDeviceGetTimestampInNanoseconds, uint64_t, const NVNdevice *d, const NVNcounterData *c) { (void)d; return (uint64_t)((__uint128_t)c->timestamp * 625 / 384); }
NVN(nvnDeviceGetCurrentTimestampInNanoseconds, uint64_t, const NVNdevice *d) { (void)d; return guest_ns(); }
NVN(nvnDeviceGetTexelFetchHandle, NVNtextureHandle, const NVNdevice *d, int tex) { (void)d; return (NVNtextureHandle)(uint64_t)(uint32_t)tex; }
NVN(nvnDeviceGetDepthMode, NVNdepthMode, const NVNdevice *d) { return (NVNdepthMode)((const dev_t_ *)d)->depth_mode; }
NVN(nvnDeviceGetWindowOriginMode, NVNwindowOriginMode, const NVNdevice *d) { return (NVNwindowOriginMode)((const dev_t_ *)d)->origin; }
// The older API (NVN 53): the queue waits for the texture on the GPU and no sync object is handed out; replay is in submission order,
// so this is WindowAcquireTexture without a sync (nxnative dm/gfx/nvn/hle_nvn.c).
NVN(nvnQueueAcquireTexture, NVNqueueAcquireTextureResult, NVNqueue *q, NVNwindow *w, int *idx) {
    (void)q; return h_nvnWindowAcquireTexture(w, NULL, idx) == NVN_WINDOW_ACQUIRE_TEXTURE_RESULT_SUCCESS ? NVN_QUEUE_ACQUIRE_TEXTURE_RESULT_SUCCESS : NVN_QUEUE_ACQUIRE_TEXTURE_RESULT_NATIVE_ERROR;
}
// GPU-side wait on a sync: one in-order queue, so every sync this queue fenced is already behind (see nvnCommandBufferWaitSync above)
NVN(nvnQueueWaitSync, NVNboolean, NVNqueue *q, const NVNsync *s) { (void)q; (void)s; return 1; }
NVN(nvnWindowGetPresentInterval, int, const NVNwindow *w) { return ((const win_t *)w)->interval; }
NVN_NOPROTO(nvnWindowGetCrop, void, const NVNwindow *w, NVNrectangle *r) { const win_t *o = (const win_t *)w; *r = (NVNrectangle){o->crop[0], o->crop[1], o->crop[2], o->crop[3]}; }
NVN_NOPROTO(nvnWindowSetNumActiveTextures, void, NVNwindow *w, int n) {   // all textures stay in rotation; only reported
    if (n != ((const win_t *)w)->ntex) { static int once; if (!once++) LOG("[nvn] WindowSetNumActiveTextures %d of %d: all stay in rotation", n, ((const win_t *)w)->ntex); }
}
NVN_NOPROTO(nvnWindowBuilderSetNumActiveTextures, void, NVNwindowBuilder *b, int n) { (void)b; (void)n; }

// ReportValue = write `v` to `addr` when the GPU reaches this point: an in-stream event in WRITE mode.
// [ETERNAL ui2] NVN's ReportValue writes a 16-byte report: the value, then the GPU timestamp at +8 (a semaphore release with timestamp).
// Eternal's dynamic resolution takes its GPU time from such pairs (main+0x3289898 / 0x328cd70: ReportValue 0x10 at the frame's start,
// 0 at its end; main+0x3288cb4: (end+8 - start+8) x 1.6667 ns), exactly as DOOM 2016 (its 0x1c71310) -- and we wrote only the value, so
// the DRS saw a GPU time of 0 and never lowered the resolution. DM_GFX_REPORT_VALUE_TS (default 1 in Eternal) records it as a timestamp
// counter report carrying the value (xbg_game.cpp: counter = value, timestamp on the DRS busy clock, DM_GFX_TS_BUSY).
static int report_value_ts(void) {
    static int on = -1;
#ifdef DM_GAME_ETERNAL
    if (on < 0) { const char *e = getenv("DM_GFX_REPORT_VALUE_TS"); on = !(e && *e == '0'); LOG("[nvn] ReportValue %s (DM_GFX_REPORT_VALUE_TS)", on ? "with the GPU timestamp at +8" : "value only"); }
#else
    if (on < 0) { const char *e = getenv("DM_GFX_REPORT_VALUE_TS"); on = e && *e == '1'; }
#endif
    return on;
}
NVN(nvnCommandBufferReportValue, void, NVNcommandBuffer *c, uint32_t v, NVNbufferAddress addr) {
    if (report_value_ts()) {
        uint8_t *q = cmd_alloc(CB(c), 32); put_hdr(q, OP_REPORT_COUNTER, 32); uint64_t tt = NVN_COUNTER_TYPE_TIMESTAMP, a = addr, vv = (uint64_t)v | 1ull << 63;
        memcpy(q + 8, &tt, 8); memcpy(q + 16, &a, 8); memcpy(q + 24, &vv, 8); return;
    }
    uint8_t *p = cmd_alloc(CB(c), 24); put_hdr(p, OP_SIGNAL_EVENT, 24);
    uint64_t a = addr; uint32_t mm = NVN_EVENT_SIGNAL_MODE_WRITE;
    memcpy(p + 8, &a, 8); memcpy(p + 16, &mm, 4); memcpy(p + 20, &v, 4);
}

// ---------- command buffer: records D2R never needed (formats in nvn_obj.h, replay in xbg_game.cpp execute) ----------
// Some semantics follow nxnative dm/gfx/nvn/hle_nvn.c (QueueAcquireTexture, FenceSync, ClearBuffer, the memory getters); the records are ours.
// Combined texture handles (texture id | sampler id << 20, nvnDeviceGetTextureHandle) go into the same per-stage table as separate texture
// handles: DOOM's shaders name combined slots 0..31 (dmsh_vk_doom.py), and the engine reads the sampler id from the handle when the
// binding has no separate sampler slot.
static void bind_handles_n(NVNcommandBuffer *c, int op, int st, int first, int n, const uint64_t *h) {
    for (int k = 0; k < n; k += 32) bind_handles(c, op, st, first + k, n - k < 32 ? n - k : 32, h + k);
}
NVN(nvnCommandBufferBindTexture, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNtextureHandle h) { uint64_t v = h; bind_handles(c, OP_BIND_TEX, st, i, 1, &v); }
NVN(nvnCommandBufferBindTextures, void, NVNcommandBuffer *c, NVNshaderStage st, int first, int n, const NVNtextureHandle *h) { bind_handles_n(c, OP_BIND_TEX, st, first, n, h); }
NVN(nvnCommandBufferBindSeparateTexture, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNseparateTextureHandle h) { bind_handles(c, OP_BIND_TEX, st, i, 1, &h.value); }
NVN(nvnCommandBufferBindImage, void, NVNcommandBuffer *c, NVNshaderStage st, int i, NVNimageHandle h) { uint64_t v = h; bind_handles(c, OP_BIND_IMG, st, i, 1, &v); }
NVN(nvnCommandBufferBindVertexBuffer, void, NVNcommandBuffer *c, int i, NVNbufferAddress a, size_t n) {
    if (i < 0 || i >= 16) { LOG("【红】BindVertexBuffer %d", i); return; }
    p_bind_vbuf *r = RECN(c, OP_BIND_VBUF, p_bind_vbuf, r, 1); r->first = i; r->n = 1; r->r[0] = (NVNbufferRange){a, n};
}
NVN(nvnCommandBufferDrawElements, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib) {
    *REC(c, OP_DRAW_IDX, p_draw_idx) = (p_draw_idx){pr, it, n, 0, 0, 1, ib};
}
NVN(nvnCommandBufferDrawElementsBaseVertex, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, int n, NVNbufferAddress ib, int bv) {
    *REC(c, OP_DRAW_IDX, p_draw_idx) = (p_draw_idx){pr, it, n, bv, 0, 1, ib};
}
NVN(nvnCommandBufferDrawArraysInstanced, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, int first, int n, int bi, int inst) {
    *REC(c, OP_X_DRAW_CALL, xbg_draw_call) = (xbg_draw_call){pr, -1, first, n, inst, bi, 0, 0};
}
NVN(nvnCommandBufferDrawArraysIndirect, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNbufferAddress ind) {
    *REC(c, OP_X_DRAW_INDIRECT, xbg_indirect) = (xbg_indirect){ind, 0, 0, pr, -1, 1, 0};
}
NVN(nvnCommandBufferDrawElementsIndirect, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, NVNbufferAddress ib, NVNbufferAddress ind) {
    *REC(c, OP_X_DRAW_INDIRECT, xbg_indirect) = (xbg_indirect){ind, 0, ib, pr, it, 1, 0};
}
NVN(nvnCommandBufferMultiDrawArraysIndirectCount, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNbufferAddress ind, NVNbufferAddress cnt, int max, ptrdiff_t stride) {
    *REC(c, OP_X_MULTI_DRAW_INDIRECT, xbg_indirect) = (xbg_indirect){ind, cnt, 0, pr, -1, max, (int32_t)stride};
}
NVN(nvnCommandBufferMultiDrawElementsIndirectCount, void, NVNcommandBuffer *c, NVNdrawPrimitive pr, NVNindexType it, NVNbufferAddress ib, NVNbufferAddress ind,
    NVNbufferAddress cnt, int max, ptrdiff_t stride) {
    *REC(c, OP_X_MULTI_DRAW_INDIRECT, xbg_indirect) = (xbg_indirect){ind, cnt, ib, pr, it, max, (int32_t)stride};
}
NVN(nvnCommandBufferDispatchComputeIndirect, void, NVNcommandBuffer *c, NVNbufferAddress ind) { *REC(c, OP_X_DISPATCH_INDIRECT, uint64_t) = ind; }
NVN(nvnCommandBufferSetPatchSize, void, NVNcommandBuffer *c, int n) { *REC(c, OP_X_PATCH_SIZE, uint32_t) = (uint32_t)n; }
NVN(nvnCommandBufferSetDepthBounds, void, NVNcommandBuffer *c, uint32_t en, float lo, float hi) { *REC(c, OP_X_DEPTH_BOUNDS, xbg_depth_bounds) = (xbg_depth_bounds){B(en) != 0, lo, hi}; }
// Downsample = multisample resolve into a single-sample texture
NVN(nvnCommandBufferDownsample, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtexture *d) {
    p_copy_t2t *o = REC(c, OP_X_RESOLVE, p_copy_t2t); o->src = snap_tex(s); o->dst = snap_tex(d);
}
NVN(nvnCommandBufferDownsampleTextureView, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNtexture *d, const NVNtextureView *dv) {
    p_copy_t2t *o = REC(c, OP_X_RESOLVE, p_copy_t2t); o->src = snap_tex(s); o->dst = snap_tex(d); copy_view(&o->sv, &o->has_sv, sv); copy_view(&o->dv, &o->has_dv, dv);
}
// Tiled variants are the same resolve for the host (no tiled cache)
NVN(nvnCommandBufferTiledDownsample, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtexture *d) { h_nvnCommandBufferDownsample(c, s, d); }
NVN(nvnCommandBufferTiledDownsampleTextureView, void, NVNcommandBuffer *c, const NVNtexture *s, const NVNtextureView *sv, const NVNtexture *d, const NVNtextureView *dv) { h_nvnCommandBufferDownsampleTextureView(c, s, sv, d, dv); }
NVN(nvnCommandBufferClearColori, void, NVNcommandBuffer *c, int index, const int *v, int mask) {
    xbg_typed_clear *r = REC(c, OP_X_TYPED_CLEAR, xbg_typed_clear); r->color.index = index; r->color.mask = mask; memcpy(r->color.rgba, v, 16); r->scalar = 1;
}
NVN(nvnCommandBufferClearColorui, void, NVNcommandBuffer *c, int index, const uint32_t *v, int mask) {
    xbg_typed_clear *r = REC(c, OP_X_TYPED_CLEAR, xbg_typed_clear); r->color.index = index; r->color.mask = mask; memcpy(r->color.rgba, v, 16); r->scalar = 2;
}
NVN(nvnCommandBufferClearTexturei, void, NVNcommandBuffer *c, const NVNtexture *t, const NVNtextureView *v, const NVNcopyRegion *r, const int *rgba, int mask) {
    p_clear_tex *o = REC(c, OP_CLEAR_TEX, p_clear_tex); o->tex = snap_tex(t); copy_view(&o->view, &o->has_view, v); o->r = *r; o->mask = mask; o->is_uint = 2; memcpy(o->c.u, rgba, 16);
}
NVN(nvnCommandBufferSetViewport, void, NVNcommandBuffer *c, int x, int y, int w, int h) {
    p_viewports *r = REC(c, OP_VIEWPORTS, p_viewports); r->first = 0; r->n = 1; r->v[0][0] = (float)x; r->v[0][1] = (float)y; r->v[0][2] = (float)w; r->v[0][3] = (float)h; r->v[0][5] = 1.f;
}
NVN(nvnCommandBufferSetScissors, void, NVNcommandBuffer *c, int first, int n, const int *v) {
    if (first > 0 || n > 1) { static int once; if (!once++) LOG("[nvn] SetScissors first=%d n=%d: only scissor 0 is replayed", first, n); }
    if (first == 0 && n >= 1) *REC(c, OP_SCISSOR, p_scissor) = (p_scissor){v[0], v[1], v[2], v[3]};
}
NVN(nvnCommandBufferSetDepthRanges, void, NVNcommandBuffer *c, int first, int n, const float *v) {
    if (first == 0 && n >= 1) *REC(c, OP_DEPTH_RANGE, p_depth_range) = (p_depth_range){v[0], v[1]};
}
NVN(nvnCommandBufferSetDepthClamp, void, NVNcommandBuffer *c, uint32_t en) { REC(c, OP_X_DEPTH_CLAMP, p_flag)->on = B(en) != 0; }
NVN(nvnCommandBufferSetRasterizerDiscard, void, NVNcommandBuffer *c, uint32_t en) { REC(c, OP_X_RAST_DISCARD, p_flag)->on = B(en) != 0; }
// Primitive restart: Vulkan only restarts on the all-ones index of the index type, and only for strip / fan topologies without
// primitiveTopologyListRestart; the engine enables it per draw where both hold (xbg_game.cpp draw), others are reported once there.
NVN(nvnCommandBufferSetPrimitiveRestart, void, NVNcommandBuffer *c, uint32_t en, int index) { *REC(c, OP_X_PRIM_RESTART, p_prim_restart) = (p_prim_restart){B(en) != 0, (uint32_t)index}; }
NVN(nvnCommandBufferSetLineWidth, void, NVNcommandBuffer *c, float w) { (void)c; static int once; if (w != 1.f && !once++) LOG("[nvn] SetLineWidth %.2f ignored (1.0 used)", w); }
NVN(nvnCommandBufferSetPointSize, void, NVNcommandBuffer *c, float w) { (void)c; static int once; if (w != 1.f && !once++) LOG("[nvn] SetPointSize %.2f ignored (shaders write gl_PointSize)", w); }
NVN(nvnCommandBufferSetSampleMask, void, NVNcommandBuffer *c, int m) { (void)c; static int once; if ((m & 0xffff) != 0xffff && !once++) LOG("[nvn] SetSampleMask %#x ignored", m); }
NVN(nvnCommandBufferSetAlphaRef, void, NVNcommandBuffer *c, float r) { (void)c; (void)r; }   // reported with ColorStateSetAlphaTest
#ifdef DM_GAME_ETERNAL
// [ETERNAL] recorded for the engine (xbg_game.cpp OP_X_RENDER_COND): it always counts the draws between an enable and the next disable, and
// with DM_GFX_COND_RENDER=1 / 2 applies them (VK_EXT_conditional_rendering / host skip). Default 0 = every draw is made, as before.
NVN(nvnCommandBufferSetRenderEnable, void, NVNcommandBuffer *c, uint32_t en) { *REC(c, OP_X_RENDER_COND, p_render_cond) = (p_render_cond){B(en) ? 0 : 1, 0, 0}; }
NVN(nvnCommandBufferSetRenderEnableConditional, void, NVNcommandBuffer *c, NVNconditionalRenderMode m, NVNbufferAddress a) { *REC(c, OP_X_RENDER_COND, p_render_cond) = (p_render_cond){2, (int32_t)m, a}; }
#else
NVN(nvnCommandBufferSetRenderEnable, void, NVNcommandBuffer *c, uint32_t en) { (void)c; static int once; if (!B(en) && !once++) LOG("【红】SetRenderEnable(false): the host draws anyway"); }
NVN(nvnCommandBufferSetRenderEnableConditional, void, NVNcommandBuffer *c, NVNconditionalRenderMode m, NVNbufferAddress a) {
    (void)c; (void)a; static int once; if (!once++) LOG("【红】SetRenderEnableConditional mode %d: the host draws unconditionally", (int)m);
}
#endif
NVN(nvnCommandBufferSetViewportSwizzles, void, NVNcommandBuffer *c, int first, int n, const NVNviewportSwizzle *s) {
    (void)c; static int once;
    for (int i = 0; i < n && !once; i++) if (s[4 * i] != 0 || s[4 * i + 1] != 2 || s[4 * i + 2] != 4 || s[4 * i + 3] != 6) { once = 1; LOG("【红】SetViewportSwizzles (viewport %d) not identity: ignored", first + i); }
}
NVN(nvnCommandBufferSetConservativeRasterEnable, void, NVNcommandBuffer *c, uint32_t en) { (void)c; static int once; if (B(en) && !once++) LOG("[nvn] SetConservativeRasterEnable ignored"); }
NVN(nvnCommandBufferClearBuffer, void, NVNcommandBuffer *c, NVNbufferAddress a, size_t n, uint32_t v) { *REC(c, OP_X_CLEAR_BUF, p_clear_buf) = (p_clear_buf){a, n, v, 0}; }
// A fence recorded in a command buffer: the sync is fenced with the submit that carries this record (nvnQueueSubmitCommands scans for it).
// Until then it holds a provisional "next submit" fence.
NVN(nvnCommandBufferFenceSync, void, NVNcommandBuffer *c, NVNsync *s, NVNsyncCondition cond, int flags) {
    (void)cond; (void)flags;
    *REC(c, OP_X_FENCE_SYNC, sync_t *) = (sync_t *)s;
    ((sync_t *)s)->fenced = 1; ((sync_t *)s)->fence = x_fence() + 1; atomic_store(&g_fs_seen, 1);
}
// [ETERNAL route B 2.2] DM_VK_NATIVE_PIPECHECK=2 at DM_VK_NATIVE=2 (dm/host/hle_etr_vkn_state.c, gfx/vulkan/engine/xbg_pipecheck.h): a tag record
// in front of the next draw - OP_X_FENCE_SYNC with a NULL sync (fs_scan and the replay skip it as a fence) and the tag. Called on the recording
// thread, inside route B's note of that draw (before this file records the draw). Never called otherwise.
void nvn_hle_pipecheck_tag(NVNcommandBuffer *c, uint64_t tag) {
    uint8_t *q = rec(c, OP_X_FENCE_SYNC, 16); memcpy(q + 8, &tag, 8);   // q[0..7] = 0: no sync
}
static void fs_scan(const uint8_t *pc, uint64_t fence, int depth) {
    if (!pc || depth > 16) return;
    for (unsigned guard = 0; guard < 4000000; guard++) {
        op_hdr h; memcpy(&h, pc, 8);
        if (h.op == OP_END) return;
        if (h.op == OP_JUMP) { uint64_t t; memcpy(&t, pc + 8, 8); pc = (const uint8_t *)(uintptr_t)t; continue; }
        if (h.op == OP_CALL) { uint64_t t; memcpy(&t, pc + 8, 8); fs_scan((const uint8_t *)(uintptr_t)t, fence, depth + 1); }
        else if (h.op == OP_X_FENCE_SYNC) { sync_t *s; memcpy(&s, pc + 8, 8); if (s) { s->fence = fence; s->fenced = 1; } }
        if (h.size < 8 || (h.size & 7)) return;
        pc += h.size;
    }
}
NVN(nvnCommandBufferCallCommands, void, NVNcommandBuffer *c, int n, const NVNcommandHandle *h) {
    for (int i = 0; i < n; i++) { uint8_t *p = cmd_alloc(CB(c), 16); put_hdr(p, OP_CALL, 16); memcpy(p + 8, &h[i], 8); }
}
NVN(nvnCommandBufferGetCommandMemoryUsed, size_t, const NVNcommandBuffer *c) { const cmd_t *o = (const cmd_t *)c; return o->seg && o->cur > o->seg ? (size_t)(o->cur - o->seg) : 0; }
NVN(nvnCommandBufferGetCommandMemoryFree, size_t, const NVNcommandBuffer *c) { const cmd_t *o = (const cmd_t *)c; return o->cur && o->end > o->cur + OP_RESERVE ? (size_t)(o->end - o->cur - OP_RESERVE) : 0; }
NVN(nvnCommandBufferGetCommandMemorySize, size_t, const NVNcommandBuffer *c) { const cmd_t *o = (const cmd_t *)c; return o->seg && o->end > o->seg ? (size_t)(o->end - o->seg) : 0; }
NVN(nvnCommandBufferGetControlMemoryUsed, size_t, const NVNcommandBuffer *c) { (void)c; return 0; }
NVN(nvnCommandBufferGetControlMemoryFree, size_t, const NVNcommandBuffer *c) { (void)c; return 1u << 20; }   // control memory is not used by the host
NVN(nvnCommandBufferGetControlMemorySize, size_t, const NVNcommandBuffer *c) { (void)c; return 1u << 20; }
NVN(nvnCommandBufferGetMemoryCallback, PFNNVNCOMMANDBUFFERMEMORYCALLBACKPROC, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->cb; }
NVN_NOPROTO(nvnCommandBufferGetMemoryCallbackData, void *, const NVNcommandBuffer *c) { return ((const cmd_t *)c)->cb_data; }
NVN_NOPROTO(nvnCommandBufferSetCommandMemoryCallbackEnabled, void, NVNcommandBuffer *c, uint32_t en) { (void)c; (void)en; }
NVN(nvnCommandBufferGetCopyRowStride, ptrdiff_t, const NVNcommandBuffer *c) { return (ptrdiff_t)((const cmd_t *)c)->row_stride; }
NVN(nvnCommandBufferGetCopyImageStride, ptrdiff_t, const NVNcommandBuffer *c) { return (ptrdiff_t)((const cmd_t *)c)->image_stride; }

// ---------- builder / object getters (several header prototypes are wrong, hence NOPROTO) ----------
NVN_NOPROTO(nvnDeviceBuilderGetFlags, int, const NVNdeviceBuilder *b) { return (int)((const dev_builder_t *)b)->flags; }
NVN(nvnDeviceIsExternalDebuggerAttached, NVNboolean, const NVNdevice *d) { (void)d; return 0; }
NVN(nvnDeviceGenerateDebugDomainId, NVNdebugDomainId, const NVNdevice *d, const char *name) { (void)d; (void)name; static _Atomic int n; return (NVNdebugDomainId)++n; }
NVN_NOPROTO(nvnMemoryPoolBuilderGetDevice, const NVNdevice *, const NVNmemoryPoolBuilder *b) { return ((const pool_builder_t *)b)->dev; }
NVN(nvnMemoryPoolBuilderGetFlags, NVNmemoryPoolFlags, const NVNmemoryPoolBuilder *b) { return (NVNmemoryPoolFlags)((const pool_builder_t *)b)->flags; }
NVN_NOPROTO(nvnMemoryPoolBuilderGetMemory, void *, const NVNmemoryPoolBuilder *b) { return ((const pool_builder_t *)b)->mem; }
NVN(nvnMemoryPoolBuilderGetSize, size_t, const NVNmemoryPoolBuilder *b) { return (size_t)((const pool_builder_t *)b)->size; }
NVN_NOPROTO(nvnQueueBuilderGetDevice, const NVNdevice *, const NVNqueueBuilder *b) { return ((const queue_builder_t *)b)->dev; }
NVN_NOPROTO(nvnQueueBuilderGetFlags, int, const NVNqueueBuilder *b) { return (int)((const queue_builder_t *)b)->flags; }
NVN_NOPROTO(nvnQueueBuilderGetCommandMemorySize, NVNboolean, const NVNqueueBuilder *b, int *n) { *n = (int)((const queue_builder_t *)b)->cmd_sz; return 1; }
NVN_NOPROTO(nvnQueueBuilderGetComputeMemorySize, NVNboolean, const NVNqueueBuilder *b, int *n) { *n = (int)((const queue_builder_t *)b)->comp_sz; return 1; }
NVN_NOPROTO(nvnQueueBuilderGetControlMemorySize, NVNboolean, const NVNqueueBuilder *b, int *n) { *n = (int)((const queue_builder_t *)b)->ctl_sz; return 1; }
NVN_NOPROTO(nvnQueueBuilderGetCommandFlushThreshold, NVNboolean, const NVNqueueBuilder *b, int *n) { *n = (int)((const queue_builder_t *)b)->flush; return 1; }
NVN_NOPROTO(nvnQueueBuilderGetMemorySize, int, const NVNqueueBuilder *b) { return (int)((const queue_builder_t *)b)->mem_sz; }
NVN_NOPROTO(nvnQueueBuilderGetMemory, void *, const NVNqueueBuilder *b) { return ((const queue_builder_t *)b)->mem; }
NVN_NOPROTO(nvnWindowBuilderGetDevice, const NVNdevice *, const NVNwindowBuilder *b) { return ((const win_builder_t *)b)->dev; }
NVN(nvnWindowBuilderGetNativeWindow, NVNnativeWindow, const NVNwindowBuilder *b) { return (NVNnativeWindow)((const win_builder_t *)b)->native; }
NVN_NOPROTO(nvnWindowBuilderGetNumTextures, int, const NVNwindowBuilder *b) { return ((const win_builder_t *)b)->ntex; }
NVN_NOPROTO(nvnWindowBuilderGetTexture, const NVNtexture *, const NVNwindowBuilder *b, int i) { const win_builder_t *o = (const win_builder_t *)b; return i >= 0 && i < o->ntex && i < 4 ? o->tex[i] : NULL; }
NVN(nvnWindowBuilderGetPresentInterval, int, const NVNwindowBuilder *b) { return ((const win_builder_t *)b)->interval; }
NVN_NOPROTO(nvnWindowBuilderGetNumActiveTextures, int, const NVNwindowBuilder *b) { return ((const win_builder_t *)b)->ntex; }
NVN(nvnWindowGetNativeWindow, NVNnativeWindow, const NVNwindow *w) { return (NVNnativeWindow)((const win_t *)w)->native; }
NVN_NOPROTO(nvnWindowGetNumTextures, int, const NVNwindow *w) { return ((const win_t *)w)->ntex; }
NVN_NOPROTO(nvnWindowGetNumActiveTextures, int, const NVNwindow *w) { return ((const win_t *)w)->ntex; }
NVN_NOPROTO(nvnEventBuilderGetStorage, const NVNmemoryPool *, const NVNeventBuilder *b, int64_t *off) { const ev_builder_t *o = (const ev_builder_t *)b; if (off) *off = o->off; return (const NVNmemoryPool *)o->pool; }
NVN(nvnSamplerBuilderGetLodSnap, float, const NVNsamplerBuilder *b) { (void)b; return 0.f; }
NVN_NOPROTO(nvnSamplerBuilderGetDevice, const NVNdevice *, const NVNsamplerBuilder *b) { return ((const samp_builder_t *)b)->dev; }
NVN_NOPROTO(nvnProgramSetSampleShading, void, NVNprogram *p, int mode) { (void)p; static int once; if (mode && !once++) LOG("[nvn] ProgramSetSampleShading %d ignored", mode); }
#endif

#ifdef DM_GAME_ETERNAL
// ---------- [ETERNAL] Sparse (virtual) memory pools ----------
// [7.3б 3.12] The host memory of the sparse pools is gfx/nvn/nvn_sparse.c (DOOM Eternal builds without this file; route B keeps it). What
// stays here is the translator's part of them, the doors nvn_sparse.c asks when the HLE NVN is built (nvn_hle_sparse_*, weak there):
// the translator's pool list (mtl_pool_add / _del), the pool-flags registry, its zero-copy sparse buffer (DM_GFX_ZC_VIRTUAL) and the
// physical pools' AHardwareBuffer chunks, its write tracker. dm_nvn_sparse_notr = 1 (route B's install) leaves them out (nvn_sparse.c).
// [ETERNAL] DM_GFX_ZC_VIRTUAL (xbg_game.cpp namespace zcv): zero-copy GPU access to virtual pools through sparse buffers. The Vulkan engine gives the strong
// definitions; these weak empty ones keep a build without it on the memfd / copy path (weak definitions, not declarations: see xbg_wtrack_remapped).
//  xbg_zcv_enabled: mapping ops wanted; xbg_zcv_phys_map: a physical pool on AHardwareBuffer chunks, their dma-buf fds out (0 = keep the memfd path);
//  xbg_zcv_vpool_map: a virtual pool's sparse buffer; xbg_zcv_ops: the mapping requests, called under g_vp_mu (the engine takes only a leaf lock there).
__attribute__((weak)) int xbg_zcv_enabled(void) { return 0; }
__attribute__((weak)) int xbg_zcv_phys_map(const void *owner, void *p, size_t n, int *fds, int cap, size_t *chunk_bytes) { (void)owner; (void)p; (void)n; (void)fds; (void)cap; (void)chunk_bytes; return 0; }
__attribute__((weak)) void xbg_zcv_vpool_map(const void *owner, void *base, size_t len, size_t size) { (void)owner; (void)base; (void)len; (void)size; }
__attribute__((weak)) void xbg_zcv_ops(const void *vbase, const uint64_t (*op)[4], int n) { (void)vbase; (void)op; (void)n; }
// weak empty definition, not a weak declaration (see mtl_event_read: Apple linkers want every reference resolved); the Vulkan engine (xbg_game.cpp) gives the strong one
__attribute__((weak)) size_t xbg_wtrack_remapped(void *addr, size_t len, int apply) { (void)addr; (void)len; (void)apply; return 0; }
// a virtual pool got its host range (nvn_sparse.c vpool_init): the translator's pool list, the pool flags (CPU_NO_ACCESS is dropped: the range
// aliases physical pools the CPU reads, so GPU results written here must reach memory), its sparse buffer (nothing when off; Finalize's
// xbg_zc_pool_unmap drops it)
void nvn_hle_sparse_vpool_made(const void *owner, void *base, uint64_t len, uint64_t size, uint32_t flags);
void nvn_hle_sparse_vpool_made(const void *owner, void *base, uint64_t len, uint64_t size, uint32_t flags) {
    mtl_pool_add(base, len);
    pool_flags_add(owner, base, len, (int)(flags & ~(uint32_t)NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS));
    xbg_zcv_vpool_map(owner, base, len, size);
}
void nvn_hle_sparse_vpool_gone(void *base);
void nvn_hle_sparse_vpool_gone(void *base) { mtl_pool_del(base); }
int nvn_hle_sparse_phys_chunks(const void *owner, void *p, size_t n, int *fds, int cap, size_t *chunk_bytes);
int nvn_hle_sparse_phys_chunks(const void *owner, void *p, size_t n, int *fds, int cap, size_t *chunk_bytes) { return xbg_zcv_phys_map(owner, p, n, fds, cap, chunk_bytes); }
int nvn_hle_sparse_ops_on(void);
int nvn_hle_sparse_ops_on(void) { return xbg_zcv_enabled(); }
void nvn_hle_sparse_ops(const void *vbase, const uint64_t (*op)[4], int n);
void nvn_hle_sparse_ops(const void *vbase, const uint64_t (*op)[4], int n) { xbg_zcv_ops(vbase, op, n); }
size_t nvn_hle_wtrack_remapped(void *addr, size_t len, int apply);
size_t nvn_hle_wtrack_remapped(void *addr, size_t len, int apply) { return xbg_wtrack_remapped(addr, len, apply); }
NVN(nvnMemoryPoolMapVirtual, NVNboolean, NVNmemoryPool *p, int n, const NVNmappingRequest *rq) { return nvn_sparse_mapv(p, n, rq); }   // [7.3б] nvn_sparse.c
// Storage class: the host has no page kinds (MapVirtual ignores the request's class); 0 as nxnative returns for the builder and the
// texture. The raw class matches nvnTextureGetRawStorageClass (1).
NVN(nvnTextureBuilderGetStorageClass, NVNstorageClass, const NVNtextureBuilder *b) { (void)b; return 0; }
NVN(nvnTextureGetStorageClass, NVNstorageClass, const NVNtexture *t) { (void)t; return 0; }
NVN_NOPROTO(nvnTextureBuilderGetRawStorageClass, int, const NVNtextureBuilder *b) { (void)b; return 1; }
#endif
