// DM_HLECOUNT=<输出文件，可含 %d = 进程号>（Mac 诊断，HLE 覆盖审计用）：统计每条 HLE 被客体调用的次数，退出时写 TSV「类别 名字 次数」（含 0 次）。
// 做法：装载时把客体对宿主实现的引用（强制接管 / HLE 表 / libc 直通 / 未实现桩）解析到一个计数桩：
//   ldr x16, =&计数; movz x17, #1; stadd x17, [x16]; ldr x16, =实现; br x16
// 只动调用间可破坏的 x16 / x17，参数与返回值原样。桩写在可写页里，装载结束封成只读可执行（hlecount_seal）。
// svc 按号单独计（hle_svc.c 分派入口调 hlecount_svc）。iOS 不可用（运行时写出的代码不能执行）。
// DM_HLECOUNT=<output file, may contain %d = process id> (Mac diagnostic, for HLE coverage audit): count how many times each HLE is called by the guest and write a TSV "category name count" on exit (including 0 counts).
// Method: at load time, resolve guest references to host implementations (forced takeover / HLE table / libc passthrough / unimplemented stubs) to a counting stub:
//   ldr x16, =&count; movz x17, #1; stadd x17, [x16]; ldr x16, =implementation; br x16
// Touches only x16 / x17, which may be clobbered between calls; arguments and return values pass through unchanged. Stubs are written in a writable page and sealed read-only executable when loading ends (hlecount_seal).
// svc is counted separately by number (the hle_svc.c dispatch entry calls hlecount_svc). Unavailable on iOS (code written at runtime cannot execute).
#include "dm.h"
#include "dm_cpu.h"   // [DOOM] LSE or ARMv8.0 stub (GitHub issue #10)
#include <stdatomic.h>
#include <sys/mman.h>
#include <unistd.h>
#include <libkern/OSCacheControl.h>
#if !TARGET_OS_IPHONE
#define HC_MAX 8192
static struct { const char *kind, *name; void *fn; _Atomic uint64_t n; } g_hc[HC_MAX];
static unsigned g_nhc; static uint32_t *g_hcode; static int g_hon = -1, g_hsealed; static const char *g_hpath;
static _Atomic uint64_t g_hsvc[256];
static int hc_on(void) { if (g_hon < 0) { g_hpath = getenv("DM_HLECOUNT"); g_hon = g_hpath != NULL; } return g_hon; }
static void hc_write(void) {
    char pth[1024]; snprintf(pth, sizeof pth, g_hpath, (int)getpid());   // 路径里的 %d 换成进程号（并行多局各写一份） | %d in the path is replaced with the process id (parallel runs each write their own copy)
    FILE *f = fopen(pth, "w"); if (!f) { LOG("【红】DM_HLECOUNT 写不了 %s", pth); return; }
    fprintf(f, "类别\t名字\t次数\n");
    for (unsigned i = 0; i < g_nhc; i++) fprintf(f, "%s\t%s\t%llu\n", g_hc[i].kind, g_hc[i].name, (unsigned long long)atomic_load(&g_hc[i].n));
    for (int k = 0; k < 256; k++) if (atomic_load(&g_hsvc[k])) fprintf(f, "SVC\t%#x\t%llu\n", k, (unsigned long long)atomic_load(&g_hsvc[k]));
    fclose(f); LOG("DM_HLECOUNT：%u 条入口 → %s", g_nhc, pth);
}
void *hlecount_wrap(const char *kind, const char *name, void *fn) {
    if (!hc_on() || !fn) return fn;
    if (g_hsealed) { static int once; if (!once++) LOG("【红】DM_HLECOUNT：封页后还有解析（%s），此后的入口不计数", name); return fn; }
    for (unsigned i = 0; i < g_nhc; i++) if (g_hc[i].fn == fn && !strcmp(g_hc[i].name, name)) return g_hcode + 12 * i;   // 同名同实现复用一个桩 | Same name and same implementation reuse one stub
    if (g_nhc == HC_MAX) die("DM_HLECOUNT 入口超过 %d", HC_MAX);
    if (!g_hcode) { g_hcode = mmap(NULL, HC_MAX * 48, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); if (g_hcode == MAP_FAILED) die("DM_HLECOUNT mmap"); atexit(hc_write); }
    unsigned i = g_nhc++; g_hc[i].kind = kind; g_hc[i].name = name; g_hc[i].fn = fn;
    uint32_t *w = g_hcode + 12 * i;                                  // 48 字节：5 条指令 + 1 空 + 两个 8 字节字面量（偏移 0x18 / 0x20） | 48 bytes: 5 instructions + 1 empty + two 8-byte literals (offsets 0x18 / 0x20)
    w[0] = 0x58000000 | ((0x18 / 4) << 5) | 16;                      // ldr x16, [pc+0x18]   → &计数 | ldr x16, [pc+0x18]   → &count
    if (dm_cpu_lse()) {
    w[1] = 0xD2800031;                                                // movz x17, #1
    w[2] = 0xF8200000 | (17u << 16) | (16u << 5) | 31;               // stadd x17, [x16]（ldadd 目标 xzr） | stadd x17, [x16] (ldadd with destination xzr)
    w[3] = 0x58000000 | (((0x20 - 0xc) / 4) << 5) | 16;              // ldr x16, [pc+0x14]   → 实现 | ldr x16, [pc+0x14]   → implementation
    w[4] = 0xD61F0200;                                                // br x16
    w[5] = 0xD503201F;                                                // nop
    } else {
    // [DOOM] ARMv8.0 core without LSE (stadd = SIGILL): plain ldr/add/str in the same 6 words. A diagnostic count; a rare lost
    // increment between two threads is fine (LL/SC would need a third register for the stxr status; only x16/x17 are free).
    w[1] = 0xF9400211;                                                // ldr x17, [x16]
    w[2] = 0x91000631;                                                // add x17, x17, #1
    w[3] = 0xF9000211;                                                // str x17, [x16]
    w[4] = 0x58000000 | (((0x20 - 0x10) / 4) << 5) | 16;             // ldr x16, [pc+0x10]   -> implementation
    w[5] = 0xD61F0200;                                                // br x16
    }
    uint64_t a = (uint64_t)&g_hc[i].n, b = (uint64_t)fn; memcpy(w + 6, &a, 8); memcpy(w + 8, &b, 8);
    return w;
}
void hlecount_seal(void) {
    if (!hc_on() || !g_hcode) return;
    if (mprotect(g_hcode, HC_MAX * 48, PROT_READ | PROT_EXEC)) die("DM_HLECOUNT mprotect");
    g_hsealed = 1;
    sys_icache_invalidate(g_hcode, HC_MAX * 48);
    LOG("DM_HLECOUNT：计数桩 %u 个已封", g_nhc);
}
void hlecount_svc(int num) { if (g_hon > 0 && num >= 0 && num < 256) atomic_fetch_add(&g_hsvc[num], 1); }
void hlecount_flush(void) { if (hc_on() && g_hcode) hc_write(); }   // 优雅退出路径（SIGTERM / 场景断开）也写一份 | Also write a copy on the graceful exit path (SIGTERM / scene disconnect)
// [6.1 3.12] every 10 s with DM_SVC_CENSUS=1 (hle_svc_census.c): the 16 entries called most a frame in the window, and the TSV rewritten
// (the phone's runs end in a force-stop, which runs neither atexit nor the graceful path)
void hlecount_census(double frames) {
    if (!hc_on() || !g_hcode || frames <= 0) return;
    static uint64_t prev[HC_MAX], d[HC_MAX];   // (static: the census may run on a guest thread's stack; one caller at a time)
    int top[16], nt = 0; uint64_t all = 0;
    const unsigned n = g_nhc;
    for (unsigned i = 0; i < n; i++) {
        const uint64_t v = atomic_load(&g_hc[i].n); d[i] = v - prev[i]; prev[i] = v; all += d[i];
        if (!d[i]) continue;
        int at;
        if (nt < 16) at = nt++; else if (d[i] > d[top[15]]) at = 15; else continue;
        top[at] = (int)i;
        for (int j = at; j > 0 && d[top[j]] > d[top[j - 1]]; j--) { const int x = top[j]; top[j] = top[j - 1]; top[j - 1] = x; }
    }
    char b[2400]; int o = 0;
    for (int j = 0; j < nt && o < (int)sizeof b - 200; j++)
        o += snprintf(b + o, sizeof b - (size_t)o, "%s%s %s %.2f", j ? "; " : "", g_hc[top[j]].kind, g_hc[top[j]].name, d[top[j]] / frames);
    LOG("[os] hlecount/10s [6.1] (DM_HLECOUNT): host entries called a frame %.1f; by count: %s", all / frames, nt ? b : "none");
    hc_write();
}
#else
void hlecount_census(double frames) { (void)frames; }
void *hlecount_wrap(const char *kind, const char *name, void *fn) { (void)kind; (void)name; return fn; }
void hlecount_seal(void) {}
void hlecount_svc(int num) { (void)num; }
void hlecount_flush(void) {}
#endif
