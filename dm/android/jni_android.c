// App 形态的 JNI 入口（Java 侧 app/src/main/java/com/xiaoboluo/d2r/DmActivity.java）：对应 iOS 的 main.m 启动链 + front_ios.m 的生命周期 / 触屏转发。
//   nativeStart：备好目录与环境变量（同 iOS boot_prepare：DM_ROMFS / DM_SAVE / DM_TEMP、cwd），stderr 接到日志文件 + logcat，起宿主线程跑 dm_main。
//   nativeSurface：交来 / 收回 ANativeWindow（front_android.c）；nativeTouch：整组触点（front.h dm_touch_set）；nativeFocus：场景生命周期（同 iOS 1 / 2 / 3 + 后台挂起）。
// 目录约定（都不进 APK，见 dm/android/README）：
//   <外部私有目录>/dm/out/   改写产物（*.patched.bin 与各表，patch_nso.py DM_TARGET=android 出），开发时 adb push
//   资源目录（缺省 /sdcard/Download/S2X/D2R Mobile/data）  玩家的 18 个 .data 档案 + .build.config；App 在内部目录建 romfs/data/ 逐个链接过去
//   <内部目录>/save、temp            存档与临时文件
// JNI entry of the App form (Java side app/src/main/java/com/xiaoboluo/d2r/DmActivity.java): counterpart of iOS's main.m startup chain + front_ios.m's lifecycle / touch forwarding.
//   nativeStart: prepare directories and environment variables (as iOS boot_prepare: DM_ROMFS / DM_SAVE / DM_TEMP, cwd), connect stderr to a log file + logcat, start the host thread running dm_main.
//   nativeSurface: hand over / take back the ANativeWindow (front_android.c); nativeTouch: the whole set of touch points (front.h dm_touch_set); nativeFocus: scene lifecycle (as iOS 1 / 2 / 3 + background suspend).
// Directory conventions (none of these go into the APK, see dm/android/README):
//   <external private dir>/dm/out/   rewriter products (*.patched.bin and tables, from patch_nso.py DM_TARGET=android), adb push during development
//   resource dir (default /sdcard/Download/S2X/D2R Mobile/data)  the player's 18 .data archives + .build.config; the App creates romfs/data/ in the internal dir linking to each of them
//   <internal dir>/save, temp        saves and temporary files
#include "../host/dm.h"
#include "../host/front.h"
#include "../host/hle.h"
#include <android/log.h>
#include <android/native_window_jni.h>
#include <dirent.h>
#include <errno.h>
#include <jni.h>
#include "vulkan_present.h"
#include "touch_android.h"
#include "lifecycle_dispatch.h"
#ifndef DM_GAME_DOOM   // [DOOM] D2R overlay contract is not built
#include "overlay_validate.h"
#include "dm_overlay_contract.h"
#endif
#include <sys/stat.h>
#include <unistd.h>
#include "../host/dm_cpu.h"   // [DOOM] getauxval + dm_cpu_lse() for the boot cpu line

void front_android_set_window(void *win, int w, int h);
void front_android_set_refresh(float hz);
int dm_main(int argc, char **argv);
void front_android_boot_failed(int code);
void dm_stall_watch_start(void); void dm_stall_quiet(int bit, int on);   // [anrfix] stall_android.c: the frame stall watch

static char g_files[1024], g_ext[1024], g_src[1024], g_runtime[1100];
static FILE *g_logf;

#ifdef DM_ANDROID_DEBUG_ENV
#include "debug_env.h"
/* 专用调试文件只供性能A/B，不读取游戏通用env，也不开放同步等危险键。
 * This dedicated performance A/B file is separate from the game's general env and never exposes synchronization keys. */
static void debug_environment(void) {
    char path[1200];snprintf(path,sizeof path,"%s/dm/android-debug.env",g_files);
    dm_android_debug_values values;
    int result=dm_android_debug_load(path,&values);
    if(result<0) { LOG("boot: debug environment rejected");return; }
    if(!result)return;
    for(unsigned i=0;i<3;++i)if(values.present&(1u<<i))setenv(dm_android_debug_keys[i],values.value[i],1);
    LOG("boot: debug environment allowlist applied");
}
#endif

// 挂起只能在原生pthread栈上执行；UI只登记最新状态，不能等正在等待Surface的呈现调用。
// Suspend only on a native pthread stack; UI posts latest state without waiting for a present that needs a Surface.
static dm_lifecycle_dispatch g_lifecycle;
static pthread_once_t g_lifecycle_once = PTHREAD_ONCE_INIT;
static int g_lifecycle_error;
static void lifecycle_graphics(int on) {
    __android_log_print(ANDROID_LOG_INFO, "dm-lifecycle", "graphics suspend=%d begin", on);
    void dm_hold_bg_graphics(int on); dm_hold_bg_graphics(on);   // [front] = dm_gfx_suspend unless the pause menu holds it (hle_hold.c)
    __android_log_print(ANDROID_LOG_INFO, "dm-lifecycle", "graphics suspend=%d complete", on);
}
static void lifecycle_init(void) {
    void dm_hold_bg_audio(int on);   // [front] the pause menu holds audio / graphics too (hle_hold.c): the effective state is either
    dm_lifecycle_ops ops = {dm_focus_set, dm_hold_bg_audio, lifecycle_graphics};
    g_lifecycle_error = dm_lifecycle_start(&g_lifecycle, ops);
    if (!g_lifecycle_error) pthread_setname_np(g_lifecycle.thread, "dm-lifecycle");
    if (g_lifecycle_error) __android_log_print(ANDROID_LOG_ERROR, "dm-lifecycle", "worker start failed rc=%d", g_lifecycle_error);
}
static int lifecycle_ready(void) { pthread_once(&g_lifecycle_once, lifecycle_init); return !g_lifecycle_error; }

// stderr → 管道 → 本线程：逐行写日志文件（adb pull 取）并转 logcat（标签 dm）
// stderr → pipe → this thread: write line by line to the log file (fetched with adb pull) and forward to logcat (tag dm)
static void *log_pump(void *arg) {
    int fd = (int)(intptr_t)arg; char buf[4096]; size_t have = 0; ssize_t k;
    while ((k = read(fd, buf + have, sizeof buf - 1 - have)) > 0) {
        have += (size_t)k; buf[have] = 0; char *s = buf, *nl;
        while ((nl = strchr(s, '\n'))) { *nl = 0; __android_log_write(ANDROID_LOG_INFO, "dm", s); if (g_logf) { fputs(s, g_logf); fputc('\n', g_logf); fflush(g_logf); } s = nl + 1; }
        have = strlen(s); memmove(buf, s, have);
        if (have == sizeof buf - 1) { __android_log_write(ANDROID_LOG_INFO, "dm", buf); if (g_logf) { fputs(buf, g_logf); fflush(g_logf); } have = 0; }
    }
    return NULL;
}
// [DOOM] One boot line with the CPU features that matter for the machine code we ship (GitHub issue #10: SIGILL on the NVN thunks'
// stadd on a Snapdragon 680 = Cortex-A73/A53, ARMv8.0 without LSE): AT_HWCAP / AT_HWCAP2 bits, the cores' implementer:part and the
// variant our hand-written code runs (host/dm_cpu.h). Called after the env files, so a forced DM_CPU_NOLSE=1 shows here too.
static const char *cpu_part_name(unsigned impl, unsigned part) {
    static const struct { unsigned short impl, part; const char *name; } t[] = {
        {0x41, 0xd03, "A53"}, {0x41, 0xd04, "A35"}, {0x41, 0xd05, "A55"}, {0x41, 0xd07, "A57"}, {0x41, 0xd08, "A72"}, {0x41, 0xd09, "A73"},
        {0x41, 0xd0a, "A75"}, {0x41, 0xd0b, "A76"}, {0x41, 0xd0d, "A77"}, {0x41, 0xd41, "A78"}, {0x41, 0xd44, "X1"}, {0x41, 0xd46, "A510"},
        {0x41, 0xd47, "A710"}, {0x41, 0xd48, "X2"}, {0x41, 0xd4d, "A715"}, {0x41, 0xd4e, "X3"}, {0x41, 0xd80, "A520"}, {0x41, 0xd81, "A720"},
        {0x41, 0xd82, "X4"}, {0x41, 0xd85, "X925"}, {0x41, 0xd87, "A725"}, {0x51, 0x800, "Kryo-gold/A73"}, {0x51, 0x801, "Kryo-silver/A53"},
        {0x51, 0x802, "Kryo-gold/A75"}, {0x51, 0x803, "Kryo-silver/A55"}, {0x51, 0x804, "Kryo-gold/A76"}, {0x51, 0x805, "Kryo-silver/A55"},
        {0x51, 0x001, "Oryon"}};
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) if (t[i].impl == impl && t[i].part == part) return t[i].name;
    return "?";
}
static void log_cpu(void) {
    unsigned long hw = getauxval(AT_HWCAP), hw2 = getauxval(AT_HWCAP2);
    // cores: "N x impl:part (name)" per distinct pair, from /proc/cpuinfo (CPU implementer comes before CPU part in each block)
    struct { unsigned impl, part, n; } k[8]; unsigned nk = 0, impl = 0;
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char l[256]; unsigned v;
        while (fgets(l, sizeof l, f)) {
            if (sscanf(l, "CPU implementer : %x", &v) == 1) impl = v;
            else if (sscanf(l, "CPU part : %x", &v) == 1) {
                unsigned j = 0; while (j < nk && !(k[j].impl == impl && k[j].part == v)) j++;
                if (j < nk) k[j].n++; else if (nk < 8) { k[nk].impl = impl; k[nk].part = v; k[nk].n = 1; nk++; }
            }
        }
        fclose(f);
    }
    char cores[320] = ""; size_t o = 0;
    for (unsigned j = 0; j < nk && o < sizeof cores - 48; j++)
        o += (size_t)snprintf(cores + o, sizeof cores - o, "%s%ux 0x%02x:0x%03x (%s)", j ? " + " : "", k[j].n, k[j].impl, k[j].part, cpu_part_name(k[j].impl, k[j].part));
#define B(w, n) (int)(((w) >> (n)) & 1)
    LOG("boot: cpu hwcap=%#lx hwcap2=%#lx atomics(LSE)=%d lrcpc=%d ilrcpc=%d dotprod=%d crc32=%d aes=%d pmull=%d sha2=%d fphp=%d asimdhp=%d "
        "rdm=%d jscvt=%d fhm=%d sve=%d sve2=%d i8mm=%d bf16=%d bti=%d mte=%d; cores %s; our asm: %s",
        hw, hw2, B(hw, 8), B(hw, 15), B(hw, 26), B(hw, 20), B(hw, 7), B(hw, 3), B(hw, 4), B(hw, 6), B(hw, 9), B(hw, 10),
        B(hw, 12), B(hw, 13), B(hw, 23), B(hw, 22), B(hw2, 1), B(hw2, 13), B(hw2, 14), B(hw2, 17), B(hw2, 18), nk ? cores : "?",
        dm_cpu_lse() ? "LSE (ARMv8.1+)" : dm_cpu_hw_lse() ? "ARMv8.0 fallback, forced by DM_CPU_NOLSE" : "ARMv8.0 fallback (no LSE)");
#undef B
}
static void log_init(void) {
    static int initialized; if (initialized) return; initialized = 1;
    char p[1200]; snprintf(p, sizeof p, "%s/boot.log", g_runtime); g_logf = fopen(p, "a");
    int fds[2]; if (pipe(fds)) return;
    dup2(fds[1], 2); close(fds[1]); setvbuf(stderr, NULL, _IOLBF, 0);
    pthread_t th; if (!pthread_create(&th, NULL, log_pump, (void *)(intptr_t)fds[0])) pthread_detach(th);
}

static void mkdirs(const char *p) {
    char b[1100]; snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(b, 0700); *s = '/'; }
    mkdir(b, 0700);
}
// 内部目录 romfs/data/ 下逐个链接到资源目录的文件（游戏按 rom:/data/… 读；链接让资源留在玩家放的位置，不复制 5 GB）
// Under the internal dir romfs/data/, link each file of the resource dir (the game reads rom:/data/...; links keep the resources where the player put them instead of copying 5 GB)
// 剔零档案的「.holes」区段表也要链过去：hle_fs.c 在档案旁边（即 romfs/data/ 下）找它；缺了就按物理偏移读剔过零的档案，第一个零段之后读到的全错位（解压失败、随后崩溃）
// The ".holes" extent tables of zero-stripped archives are linked too: hle_fs.c looks for them next to the archive (in romfs/data/); without them a zero-stripped archive is read at physical offsets, and everything after its first stripped range comes from the wrong place (decompression failures, then a crash)
#ifndef DM_GAME_DOOM   // [DOOM] D2R CASC layout (.data archives + .build.config); Doom uses the extracted RomFS directory as is
static int link_romfs(const char *romfs) {
    char data[1100]; snprintf(data, sizeof data, "%s/data", romfs); mkdirs(data);
    DIR *d = opendir(g_src); if (!d) { LOG("【红】资源目录打不开 %s：errno %d（没给「所有文件访问」权限？）", g_src, errno); return -1; }
    struct dirent *e; int n = 0;
    while ((e = readdir(d))) {
        const char *nm = e->d_name; size_t l = strlen(nm);
        if (!(l > 5 && !strcmp(nm + l - 5, ".data")) && !(l > 11 && !strcmp(nm + l - 11, ".data.holes")) && strcmp(nm, ".build.config") && strcmp(nm, "build.config")) continue;
        char from[1100], to[1100]; snprintf(from, sizeof from, "%s/%s", g_src, nm);
        snprintf(to, sizeof to, "%s/%s", data, strcmp(nm, "build.config") ? nm : ".build.config");   // 电脑上常被存成无点名 | often saved without the leading dot on a computer
        unlink(to); if (!symlink(from, to)) n++;
    }
    closedir(d);
    return n;
}
#endif

#ifdef DM_GAME_ETERNAL
// [relmods 3.12, port-common start-files-check / KB APP-12 + HLE-36] The start checks the files setup made and the player copied
// (etr_start_check.h): a misplaced RomFS / shader folder is used where it is, a missing one stops on its screen (-2 / -4), RomFS files
// missing or cut short stop on a screen naming them (-11). g_shaders = the shader folder the Vulkan start and route B use;
// nativeStartDetail = the start screen's file names. DM_SHADER_CHECK=0: no shaders -> log only and start (draws nothing);
// DM_PAK_CHECK=0: damaged RomFS files -> log only and start (the game may crash or hang where it reads them). Defaults 1.
#include "etr_start_check.h"
static char g_shaders[1200];
static char g_start_detail[2048];
JNIEXPORT jstring JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeStartDetail(JNIEnv *env, jclass cls) { (void)cls; return (*env)->NewStringUTF(env, g_start_detail); }
static void etr_rf_log(const char *path, int optional, int64_t have, uint64_t want, void *u) {
    (void)u; char w[32], a[32]; etr_size_text(want, w, sizeof w); if (have >= 0) etr_size_text((uint64_t)have, a, sizeof a);
    if (optional) LOG("boot: files: romfs%s %s (%s expected; not read by the port: ignored)", path, have == -1 ? "is missing" : have == -2 ? "cannot be read" : "has another size", w);
    else if (have == -2) LOG("boot: files: romfs%s cannot be read (errno %d; not judged)", path, errno);
    else if (have < 0) LOG("【红】boot: files: romfs%s is missing (%s, %llu bytes)", path, w, (unsigned long long)want);
    else LOG("【红】boot: files: romfs%s is damaged: %lld bytes (%s), not %llu (%s): the copy was cut off, or another version", path, (long long)have, a, (unsigned long long)want, w);
}
// The RomFS: romfs = the folder nativeStart picked (misplaced copies already looked for). Returns 0 or -11.
static int etr_check_files(const char *romfs) {
    const char *pm = getenv("DM_PAK_CHECK"); const int stop = !(pm && *pm == '0');
    const size_t sl = strlen(g_src);
    char shown[1200]; snprintf(shown, sizeof shown, "%s", !strncmp(romfs, g_src, sl) && romfs[sl] == '/' ? romfs + sl + 1 : romfs);
    g_start_detail[0] = 0; sc_list bad = {g_start_detail, sizeof g_start_detail, 0, 0};
    etr_rf_stats st; const uint64_t t0 = now_ns();
    etr_romfs_check(romfs, shown, etr_romfs_files, ETR_ROMFS_N, &bad, 14, &st, etr_rf_log, NULL);
    LOG("boot: files: %d RomFS files checked in %.0f ms (sizes against update v983040's list, %.2f GB in place): %d missing, %d of another size, "
        "%d not readable, %d not needed by the port off the list", st.checked, (now_ns() - t0) / 1e6, (double)st.bytes / 1e9, st.missing, st.wrong, st.unreadable, st.optional_bad);
    if (!st.missing && !st.wrong) { g_start_detail[0] = 0; return 0; }
    if (!stop) { LOG("【红】boot: files: starting anyway (DM_PAK_CHECK=0): the game may crash or hang where it reads a missing / cut-off file"); g_start_detail[0] = 0; return 0; }
    LOG("【红】boot: files: stopping with the damaged-files screen (%d file(s) to copy again; DM_PAK_CHECK=0 starts anyway)", st.missing + st.wrong);
    return -11;
}
#endif

static void *host_thread(void *arg) {
    (void)arg;
    char out[1200]; snprintf(out, sizeof out, "%s/out", g_runtime);
    // 图形初始化在宿主线程进行；着色器由玩家在包外提供，失败时停止启动。
    // Initialize graphics on the host thread; shaders stay external, and failure stops startup.
    char shaders[1200], error[512] = {0};
    snprintf(shaders, sizeof shaders, "%s/shaders", g_runtime);
#ifdef DM_GAME_ETERNAL
    if (g_shaders[0]) snprintf(shaders, sizeof shaders, "%s", g_shaders);   // [relmods 3.12 start-files-check] a misplaced copy found at start
    // [ETERNAL route B 3.4б 27.11] DM_VK_NATIVE and its switches before the device: the presenter's init below runs dm_vk_initialize
    // (xbg_game_initialize unless route B's boot set DM_VK_NATIVE_NONVN bit 4) BEFORE dm_main -> host_preload -> etr_vkn_boot, so at =1 the
    // translator was still initialised on the phone (С11) and the 2.7 switches came after it. etr_vkn_boot runs once (host_preload's call is then a no-op).
    // [ETERNAL 7.4 3.12] route B only (a build without the translator) and the GPU safe-mode ladder, before etr_vkn_boot and every reader
    // (host/hle_etr_safe.c: DM_VK_NATIVE forced to 1 without the translator; the step's switches from <files>/gfx-safe-mode)
    { void etr_safe_boot(void); etr_safe_boot(); }
    { void etr_vkn_boot(void); etr_vkn_boot(); }
#endif
    int graphics_rc = dm_android_vk_initialize(shaders, error, sizeof error);
    if (graphics_rc) { LOG("boot: Vulkan initialization failed %d: %s", graphics_rc, error); front_android_boot_failed(-6); return NULL; }
    char *argv[] = {"dmhost", out, "main", "sdk", NULL};
    LOG("boot: dm_main %s", out);
    int rc = dm_main(4, argv);
    LOG("boot: dm_main 返回 %d", rc);
    front_android_boot_failed(-7);
    return NULL;
}

// 测试用：files/dm/env 每行 KEY=VALUE（# 开头为注释），在下面的缺省值之前设进环境，让 run-as 能改 DM_* 开关（iOS / Mac 用启动环境变量做同样的事）；没有这个文件就什么都不做
// For testing: each KEY=VALUE line of files/dm/env (# starts a comment) is set before the defaults below, so run-as can change DM_* switches (iOS / Mac do the same with launch environment variables); without the file nothing happens
#ifdef DM_GAME_ETERNAL
// [ETERNAL 7.4 3.12] The keys that are the player's own (DOS2 jni_android.c dm_env_player): the launch environment as nativeStart found it
// and every key of files/dm/env. The safe-mode ladder (host/hle_etr_safe.c) keeps their values; the app's own defaults below are not the
// player's and a safe step replaces them. Players never edit the environment (owner rule): in practice these are the test runs' env files.
enum { PLAYER_KEYS = 256 };
static char g_player_keys[PLAYER_KEYS][64]; static int g_nplayer_keys;
static void player_key_add(const char *k) {
    if (strncmp(k, "DM_", 3) || strlen(k) >= sizeof g_player_keys[0]) return;
    for (int i = 0; i < g_nplayer_keys; i++) if (!strcmp(g_player_keys[i], k)) return;
    if (g_nplayer_keys < PLAYER_KEYS) snprintf(g_player_keys[g_nplayer_keys++], sizeof g_player_keys[0], "%s", k);
}
extern char **environ;
static void player_keys_from_environ(void) {
    for (char **e = environ; e && *e; e++) { const char *eq = strchr(*e, '='); if (!eq || eq - *e >= 64) continue; char k[64]; memcpy(k, *e, (size_t)(eq - *e)); k[eq - *e] = 0; player_key_add(k); }
}
int dm_env_player(const char *key);
int dm_env_player(const char *key) { for (int i = 0; i < g_nplayer_keys; i++) if (!strcmp(g_player_keys[i], key)) return 1; return 0; }
#endif
static void load_env_file(const char *dir) {
    char path[1300]; snprintf(path, sizeof path, "%s/env", dir);
    FILE *fp = fopen(path, "r"); if (!fp) return;
    char line[512];
    while (fgets(line, sizeof line, fp)) {
        line[strcspn(line, "\r\n")] = 0;
        char *eq = strchr(line, '=');
        if (!line[0] || line[0] == '#' || !eq || eq == line) continue;
        *eq = 0; setenv(line, eq + 1, 1); LOG("boot: 环境 %s=%s（来自 %s）", line, eq + 1, path);
#ifdef DM_GAME_ETERNAL
        player_key_add(line);   // [ETERNAL 7.4] the safe-mode ladder keeps it (dm_env_player)
#endif
    }
    fclose(fp);
}

JNIEXPORT jint JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeStart(JNIEnv *env, jclass cls, jstring files, jstring ext, jstring src, jstring lang) {
    (void)cls;
    static int started; if (started) return 0;
    const char *f = (*env)->GetStringUTFChars(env, files, NULL), *x = (*env)->GetStringUTFChars(env, ext, NULL), *s = (*env)->GetStringUTFChars(env, src, NULL), *lg = (*env)->GetStringUTFChars(env, lang, NULL);
    snprintf(g_files, sizeof g_files, "%s", f); snprintf(g_ext, sizeof g_ext, "%s", x); snprintf(g_src, sizeof g_src, "%s", s);
    // 启动时间线零点：Process.getStartUptimeMillis() 是 SystemClock.uptimeMillis（CLOCK_MONOTONIC），与 now_ns 同一时钟（见 main.c proc_start_mono_ns）
    // Boot timeline zero: Process.getStartUptimeMillis() is SystemClock.uptimeMillis (CLOCK_MONOTONIC), the same clock as now_ns (see main.c proc_start_mono_ns)
    jclass proc = (*env)->FindClass(env, "android/os/Process");
    g_proc_start_ns = (uint64_t)(*env)->CallStaticLongMethod(env, proc, (*env)->GetStaticMethodID(env, proc, "getStartUptimeMillis", "()J")) * 1000000ull;
    // 调试包可用 run-as 导入内部目录；有完整主程序时优先选内部目录。
    // Debug builds can import via run-as; prefer internal storage when the main module exists.
    char p[1200]; snprintf(g_runtime, sizeof g_runtime, "%s/dm", g_files);
    snprintf(p, sizeof p, "%s/out/main.patched.bin", g_runtime);
    if (access(p, R_OK)) snprintf(g_runtime, sizeof g_runtime, "%s/dm", g_ext);
    mkdirs(g_runtime);
    log_init();
#ifdef DM_GAME_ETERNAL
    player_keys_from_environ();   // [ETERNAL 7.4] before any setenv of ours: the launch environment is the player's (the gear's keys)
    setenv("DM_SAFE_DIR", g_files, 1);   // [ETERNAL 7.4] <files>/gfx-safe-mode: the ladder's counter (host/hle_etr_safe.c; SafeMode.java / DmGuard read it)
#endif
    load_env_file(g_runtime);
    LOG("boot: 内部目录 %s，外部目录 %s，资源 %s，系统语言 %s", g_files, g_ext, g_src, lg);
    char romfs[1100], save[1100], temp[1100];
    snprintf(romfs, sizeof romfs, "%s/romfs", g_files); snprintf(save, sizeof save, "%s/save", g_files); snprintf(temp, sizeof temp, "%s/temp", g_files);
    mkdirs(save); mkdirs(temp);
#ifdef DM_GAME_DOOM
    // [DOOM] DM_ROMFS = the player's extracted RomFS directory itself (no CASC archives to link)
    snprintf(romfs, sizeof romfs, "%s/romfs", g_src);
    snprintf(p, sizeof p, "%s/out/main.patched.bin", g_runtime);
    if (access(p, R_OK)) { snprintf(g_runtime, sizeof g_runtime, "%s/dm", g_src); LOG("boot: runtime %s", g_runtime); load_env_file(g_runtime); }
    setenv("DM_RUNTIME_DIR", g_runtime, 1);   // [ETERNAL] for host-side reports written next to env (hle_svc.c job-wait report)
    int n = 1;
#ifdef DM_GAME_ETERNAL
    // [relmods 3.12 start-files-check] romfs/ without base/: the usual misplaced copies (unless the env file names the RomFS itself)
    if (!getenv("DM_ROMFS")) { char pick[1100];
        if (etr_romfs_pick(romfs, g_src, pick, sizeof pick)) { if (strcmp(pick, romfs)) { LOG("boot: files: using the RomFS found in %s (a misplaced copy: %s/base is missing)", pick, romfs); snprintf(romfs, sizeof romfs, "%s", pick); } }
        else LOG("【红】boot: files: no RomFS (base/) in %s or a misplaced copy", romfs); }
#endif
    if (access(romfs, R_OK | X_OK)) { LOG("【红】RomFS directory not accessible %s: errno %d", romfs, errno); n = -1; }
#else
    int n = link_romfs(romfs);
    LOG("boot: 资源链接 %d 个文件", n);
#endif
    setenv("DM_RUNTIME_DIR", g_runtime, 1);   // [from DOOM 2016 port] hle_nvn.c polls <it>/dump for an on-demand thread dump
    log_cpu();                                // [DOOM] after the env files (DM_CPU_NOLSE), before any NVN thunk is handed out
    setenv("DM_ROMFS", romfs, 0); setenv("DM_SAVE", save, 0); setenv("DM_TEMP", temp, 0);
    // [acache 3.12] the app's cache directory (Context.getCacheDir() = the sibling "cache" of getFilesDir()): the lazy ASTC texture cache of
    // route B lives in <it>/astc (dm/gfx/vkn/vkn_acache.h) - removed with the app, emptied by the system's "Clear cache", the save untouched
    { char cd[1100]; snprintf(cd, sizeof cd, "%s", g_files); char *sl = strrchr(cd, '/');
      if (sl && sl != cd) { snprintf(sl, sizeof cd - (size_t)(sl - cd), "/cache"); setenv("DM_CACHE_DIR", cd, 0); } }
#if defined(DM_GAME_ETERNAL) && defined(DM_NO_HLE_NVN)
    // [relmods 3.12] route B has no NVN thunks (no HLE NVN in the build), so the module's [pc] line (nvn_lookup) never comes: report the
    // choice here. Our own LSE words in this build: the job slot / job trace / queue trace trampolines (hle_svc.c), the jobs2 prio count
    // (hle_etr_jobs2.c; its chain census stays off without LSE), the dup =2 count (hle_etr_dup.c), the DM_HLECOUNT stubs (hle_count.c)
    { void pc_note(const char *, int, const char *, ...);
      pc_note("lse-select", !dm_cpu_lse(), "%s", dm_cpu_lse() ? "CPU has LSE: the LSE code runs unchanged" : dm_cpu_hw_lse()
              ? "ARMv8.0 trampolines (job slot / job trace / queue trace / jobs2 / dup / DM_HLECOUNT), forced by DM_CPU_NOLSE"
              : "no LSE: ARMv8.0 trampolines (job slot / job trace / queue trace / jobs2 / dup / DM_HLECOUNT); APP-04"); }   // [pc]
#endif
#ifdef DM_ANDROID_DEBUG_ENV
    debug_environment();
#endif
    // 被更新的 GPU 结果覆盖、又只有 GPU 读的存储写回不做（引擎的 gfx-wb-skip；标记文件仍优先）：营地每帧省 1.37 MB、约 1 ms 的回读。
    // Storage writebacks that a newer GPU result supersedes and only the GPU reads are dropped (the engine's gfx-wb-skip; a
    // marker file still wins): 1.37 MB and about 1 ms of readback per camp frame.
    setenv("DM_GFX_WB_SKIP", "1", 0);
    // 绘制状态与上一次绘制相同时直接沿用上一次的管线，不再序列化建管线信息去查（引擎的 gfx-pipe-memo；标记文件仍优先）。
    // A draw whose pipeline state equals the previous draw's reuses its pipeline without serializing the create info for a
    // lookup (the engine's gfx-pipe-memo; a marker file still wins).
    setenv("DM_GFX_PIPE_MEMO", "1", 0);
    // 3D 渲染比例上限 0.85（其他手机平台缺省 0.75，见 hle_oe.c；env 文件仍优先）：Redmi K50 Ultra 营地和 9 分钟战斗都稳 60 帧，比 0.75
    // 多 28% 像素，打 9 分钟多热约 2 °C；重场景或机身过热掉帧时，动态比例每次退 0.05。
    // 3D render scale ceiling 0.85 (other phone platforms default to 0.75, see hle_oe.c; the env file still wins): on the Redmi K50
    // Ultra the camp and a 9-minute fight hold 60 fps with 28% more pixels than 0.75 and about 2 C more heat; when heavy scenes or
    // a hot phone drop frames, the dynamic scale steps down 0.05 at a time.
    setenv("DM_3D_SCALE", "0.85", 0);
    // Vulkan 适配器先沿用同步提交；上游新增翻译线程需独立验证对象生命周期。
    // Keep synchronous submission until the new upstream translation thread's object lifetimes are verified with Vulkan.
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] as the DOOM 2016 port since 29.10: translation on its own thread (DOOM A/B: heavy scenes 25 -> 33 fps); in the Eternal
    // menu the game's render thread waited out every translation inline (CPU < 1 core busy at 7 fps). DM_NVN_SYNC=1 restores it.
    setenv("DM_NVN_SYNC", "0", 0);
#else
    setenv("DM_NVN_SYNC", "1", 0);
#endif
    // BC 贴图按原格式采样（引擎的 gfx-native-bc；设备支持时；标记文件仍优先）：Redmi K50 Ultra 营地 GPU 少 0.5 ms，图像内存 827 → 320 MB。
    // BC textures sampled in their own formats where the device can (the engine's gfx-native-bc; a marker file still wins):
    // on the Redmi K50 Ultra camp GPU -0.5 ms and live image memory 827 -> 320 MB.
    setenv("DM_GFX_NATIVE_BC", "1", 0);
    // 片元着色器的四元组邻居交换改用精细导数（引擎的 gfx-quad-derivatives；标记文件仍优先）：Adreno 上辅助调用在子组洗牌里取到垃圾，
    // 罪恶洞穴打斗时单位周围出现黑方块。Adreno 740/750 上引擎缺省关掉它（那两个驱动会丢掉设备，见 xbg_adreno_policy.h）。
    // Fragment-shader quad-neighbour shuffles go through fine derivatives (the engine's gfx-quad-derivatives; a marker file
    // still wins): on Adreno helper invocations read garbage in subgroup shuffles, and black squares appeared around units in
    // the Den of Evil fight. On Adreno 740/750 the engine defaults it off (those drivers drop the device; see xbg_adreno_policy.h).
    setenv("DM_GFX_QUAD_DERIVATIVES", "1", 0);
    // 按 32 道线程束翻译的计算着色器，在 64 道的子组里每 32 道各当一个线程束（引擎的 gfx-warp32；标记文件仍优先）：Adreno 上
    // 杂物、草地、流体与 PPR 着色器的线程束聚合追加丢了 32–63 号车道、条目互相覆盖。Adreno 740/750 上引擎缺省关掉它。
    // Compute shaders translated for 32-lane warps run every 32 lanes of a 64-lane subgroup as their own warp (the engine's
    // gfx-warp32; a marker file still wins): on Adreno the clutter, grass, fluid and PPR shaders' warp-aggregated appends lost
    // lanes 32-63 and overwrote entries. On Adreno 740/750 the engine defaults it off.
    setenv("DM_GFX_WARP32", "1", 0);
    // 翻译器输出的两项等价整理（引擎的 gfx-ldc-fold 与 gfx-forward-temps；标记文件仍优先）：常量缓冲区按字寻址时可推出的分量下标
    // 换成常量，只写一次的临时变量直接转发。Redmi K50 Ultra 营地（比例 0.75）GPU 每帧 15.70 → 14.34 ms，结果不变。
    // Two exact clean-ups of the translator's output (the engine's gfx-ldc-fold and gfx-forward-temps; a marker file still
    // wins): constant-buffer component indexes that follow from known low bits become constants, and single-store temporaries
    // are forwarded. Redmi K50 Ultra camp at scale 0.75: GPU 15.70 -> 14.34 ms a frame, with the same results.
    setenv("DM_GFX_LDC_FOLD", "1", 0);
    setenv("DM_GFX_FORWARD_TEMPS", "1", 0);
    // 浮点 min / max / clamp 照 Maxwell 的规矩遇 NaN 取另一个操作数（引擎的 gfx-nan-minmax；标记文件仍优先）。不开时一加 13
    // （Adreno 830）上恰莎打铁的火花靠近画面上沿时，周围一块矩形会黑一帧。
    // Float min / max / clamp take the other operand when one is NaN, as on Maxwell (the engine's gfx-nan-minmax; a marker file
    // still wins). Without it, on the OnePlus 13 (Adreno 830) a rectangle around Charsi goes black for a frame when her hammer
    // sparks come near the top edge of the screen.
    setenv("DM_GFX_NAN_MINMAX", "1", 0);
    // 帧重叠缺省开：命令缓冲里的 SignalEvent 不提交、留到所在槽退役时再公布（引擎的 gfx-defer-events = 2；标记文件仍优先）。
    // 与呈现端的 gfx-present-overlap 一起，Redmi K50 Ultra 营地从 7.7 fps 到 19.5 fps。
    // Frame overlap on by default: command-buffer SignalEvents do not submit and are published when their slot retires (the
    // engine's gfx-defer-events = 2; a marker file still wins). With the presenter's gfx-present-overlap the Redmi K50 Ultra
    // camp went from 7.7 to 19.5 fps.
    setenv("DM_GFX_DEFER_EVENTS", "2", 0);
    // 不在每个绘制、计算和拷贝前先完成全部待写回与报告（引擎的 gfx-read-preflight；标记文件仍优先）。延后事件下几乎总有报告待写，
    // 开着就等于每个绘制前同步一次 GPU；营地与 Den of Evil 战斗里 CPU 读从未碰到待写结果（NVN PERF why=a0）。
    // CPU reads are not all resolved before every draw, dispatch and copy (the engine's gfx-read-preflight; a marker file still
    // wins). With deferred events a report is nearly always pending, so it would sync the GPU before every draw; in the camp
    // and the Den of Evil fight no CPU read ever met a pending result (NVN PERF why=a0).
    setenv("DM_GFX_READ_PREFLIGHT", "0", 0);
    // 另一个槽还在读的回读缓冲改由 GPU 在它之后写入（引擎的 gfx-xview-guard；标记文件仍优先）：营地、Den of Evil、奶牛关每帧都有一次
    // 这种重用；Redmi K50 Ultra 上每帧约 6 个、1.37 MB，进程内对比测不出代价。
    // Readback buffers the other slot still reads are written by the GPU after it (the engine's gfx-xview-guard; a marker
    // file still wins): such a reuse happens once a frame in the camp, the Den of Evil and the Cow Level; on the Redmi K50
    // Ultra about 6 buffers, 1.37 MB, a frame, at no cost measurable in-process.
    setenv("DM_GFX_XVIEW_GUARD", "1", 0);
    // 本次提交还没用过的图像，整份上传排到提交之前（引擎的 gfx-upload-prologue；标记文件仍优先），不再在帧中间打断通道：Redmi K50 Ultra
    // 进营地时打断通道的上传由每次 382-558 个变为 0，第一帧 GPU 85-107 ms（8 次，均值约 96）对关时 106-115 ms（3 次，均值约 109），
    // 这一帧的上传 CPU 由约 20 ms 降到 12 ms；平常的帧没有上传，不受影响。
    // Whole uploads of images the current submission has not used yet go ahead of it (the engine's gfx-upload-prologue; a
    // marker file still wins) instead of breaking the open pass mid-frame: entering the camp on the Redmi K50 Ultra, uploads that
    // broke a pass went from 382-558 a run to 0, the first frame took 85-107 ms of GPU time (8 runs, mean about 96) against
    // 106-115 ms off (3 runs, mean about 109), and its upload CPU dropped from about 20 to 12 ms; ordinary frames upload nothing.
    setenv("DM_GFX_UPLOAD_PROLOGUE", "1", 0);
    // 着色器载入直接用预热线程改写好的 SPIR-V（引擎的 gfx-shader-reuse；标记文件仍优先）：与现场改写逐字相同，每次进营地少约 100 ms 的
    // 改写 CPU（菜单、进营地、新怪物或新法术出现的帧）；代价是预热留着的、这一局没用到的着色器，约 6-13 MB。
    // Shader loads take the SPIR-V the warm-up threads already rewrote (the engine's gfx-shader-reuse; a marker file still wins):
    // word for word what rewriting on the spot gives, it saves about 100 ms of rewrite CPU per camp entry (menus, entering the
    // camp, frames where a new monster or spell appears); the cost is the kept shaders a session does not load, about 6-13 MB.
    setenv("DM_GFX_SHADER_REUSE", "1", 0);   // [ETERNAL route B 2.7] at DM_VK_NATIVE=1 hle_etr_vkn.c etr_vkn_boot forces this and the warm-up switches off (after these defaults, before every reader)
    // 顶点与索引的跨帧副本缺省开（引擎的 gfx-vcache；靠 nvn_dirty.c 的写保护脏页跟踪，标记文件仍优先）：营地 CPU 少约 0.7 ms。
    // Cross-frame vertex and index copies on by default (the engine's gfx-vcache, through nvn_dirty.c's write-protect
    // tracking; a marker file still wins): about 0.7 ms less CPU per camp frame on the Redmi K50 Ultra.
    setenv("DM_GFX_VCACHE", "1", 0);
    // 贴图内容检查走同一个写保护脏页跟踪（引擎的 gfx-tex-dirty；标记文件仍优先），同 iOS nvn_mtl.m：上传后设只读，游戏写过
    // 才重新散列；原先每张贴图每 16 次提交整张重算一次（Redmi K50 Ultra 洞穴打斗渲染线程每帧约 0.27 ms）。
    // Texture content checks through the same write-protect tracking (the engine's gfx-tex-dirty; a marker file still wins),
    // as nvn_mtl.m does on iOS: write-protected after upload and re-hashed only after a guest write; before, every texture was
    // re-hashed whole on every 16th submission (~0.27 ms of the render thread per Den of Evil fight frame).
    setenv("DM_GFX_TEX_DIRTY", "1", 0);
    // 命令池在另一线程上重置（引擎的 gfx-async-pool-reset；标记文件仍优先）：Redmi K50 Ultra 上 vkResetCommandPool 每帧约占渲染线程 0.4 ms。
    // Command pools reset on another thread (the engine's gfx-async-pool-reset; a marker file still wins): vkResetCommandPool
    // took about 0.4 ms of every frame on the Redmi K50 Ultra's render thread.
    setenv("DM_GFX_ASYNC_POOL_RESET", "1", 0);
    // 不对 NVN PERF 分项逐帧计时（引擎的 gfx-perf-sample；标记文件仍优先）：被计时的那帧渲染线程要多花约 4 ms，在营地里每 32 帧
    // 必误一次垂直同步。测量时用标记打开。
    // No NVN PERF parts timing (the engine's gfx-perf-sample; a marker file still wins): a timed frame took ~4 ms more of the
    // render thread and missed its vsync in the camp, one hitch every 32 frames. Measurement runs turn it on with the marker.
#ifdef DM_GAME_ETERNAL
    // [ETERNAL][measure] Eternal: leave the engine's default (time 1 frame in 32, adaptive up to 64 to stay under DM_GFX_PERF_BUDGET_US) so every device log carries
    // NVN PERF parts_ms_per_frame / desc_ns_per_frame; DM_GFX_PERF_SAMPLE=0 / the marker still turn it off.
#else
    setenv("DM_GFX_PERF_SAMPLE", "0", 0);
#endif
    // 客体主线程的短等待先自旋至多 30 µs 再睡（HLE 的 DM_HLE_SPIN_US）：D2R 主线程每帧约 45 次短暂地等工作线程持有的锁。
    // The guest main thread spins up to 30 us before a wait sleeps (the HLE's DM_HLE_SPIN_US): D2R's main thread waits ~45
    // times a frame, briefly, on locks its job workers hold.
    setenv("DM_HLE_SPIN_US", "30", 0);
    if (!getenv("DM_LANG") && *lg) setenv("DM_LANG", lg, 0);   // 首次安装的语言按系统首选（同 iOS CFLocaleCopyPreferredLanguages，见 dm_i18n.c） | first-install language follows the system preference (as iOS CFLocaleCopyPreferredLanguages, see dm_i18n.c)
    if (chdir(g_files)) LOG("【红】chdir %s 失败 errno %d", g_files, errno);
    (*env)->ReleaseStringUTFChars(env, files, f); (*env)->ReleaseStringUTFChars(env, ext, x); (*env)->ReleaseStringUTFChars(env, src, s); (*env)->ReleaseStringUTFChars(env, lang, lg);
    if (n <= 0) return -2;
    char required[1300];
    const char *modules[] = {"main.patched.bin", "main.fixups.tsv", "main.gates.tsv", "sdk.patched.bin", "sdk.fixups.tsv", "sdk.gates.tsv"};
    for (unsigned i = 0; i < sizeof modules / sizeof modules[0]; i++) {
        snprintf(required, sizeof required, "%s/out/%s", g_runtime, modules[i]);
        if (access(required, R_OK)) { LOG("boot: missing %s", required); return -3; }
    }
#ifndef DM_GAME_DOOM   // [DOOM] .build.config is D2R CASC
    snprintf(required, sizeof required, "%s/data/.build.config", romfs);
    if (access(required, R_OK)) { LOG("boot: missing build configuration"); return -5; }
#endif
    snprintf(required, sizeof required, "%s/shaders", g_runtime);
    DIR *shaders = opendir(required); int have_shader = 0;
    if (shaders) { struct dirent *entry; while ((entry = readdir(shaders))) {
        size_t len = strlen(entry->d_name);
        if (len > 4 && !strcmp(entry->d_name + len - 4, ".xgs")) { have_shader = 1; break; }
    } closedir(shaders); }
#ifdef DM_GAME_ETERNAL   // [relmods 3.12 start-files-check] route B draws nothing without its bundles: the misplaced copies, else the missing-shaders screen
    (void)have_shader;
    { const char *m = getenv("DM_SHADER_CHECK"); const int shader_check = !(m && *m == '0');
      const int nb = etr_shaders_pick(required, g_runtime, g_src, g_ext, g_files, g_shaders, sizeof g_shaders);
      if (nb > 0 && strcmp(g_shaders, required)) LOG("boot: shaders: using the %d bundles found in %s (a misplaced copy: %s has none)", nb, g_shaders, required);
      else if (nb > 0) LOG("boot: shaders: %d bundles in %s", nb, g_shaders);
      else {
          g_shaders[0] = 0;
          LOG("【红】boot: shaders: no shader bundles (*.xgs) in %s (folder %s) or a misplaced copy: the game would draw nothing", required, access(required, F_OK) ? "missing" : "present");
          if (shader_check) { LOG("【红】boot: shaders: stopping with the missing-shaders screen (DM_SHADER_CHECK=0 starts anyway)"); return -4; }
          LOG("【红】boot: shaders: starting anyway (DM_SHADER_CHECK=0)");
      } }
    { const char *rf = getenv("DM_ROMFS"); const int rc = etr_check_files(rf && *rf ? rf : romfs); if (rc) return rc; }
#else
    if (!have_shader) { LOG("boot: no shader bundles in %s", required); return -4; }
#endif
#ifndef DM_GAME_DOOM   // [DOOM] no D2R touch overlay / overlay contract
    snprintf(required, sizeof required, "%s/overlay", g_runtime);
    // 启动前核必需覆盖层；旧资源不能自动补指纹，也不能带着错误资源进入游戏。
    // Validate the required overlay before starting; never stamp old resources or enter with mismatched content.
    char overlay_reason[256];
    dm_overlay_result overlay = dm_overlay_validate(required, DM_OVERLAY_SOURCE_SHA256, overlay_reason, sizeof overlay_reason);
    if (overlay == DM_OVERLAY_OK) overlay = dm_overlay_require_touch_art(required, overlay_reason, sizeof overlay_reason);
    if (overlay != DM_OVERLAY_OK) {
        LOG("boot: overlay rejected (%d): %s", overlay, overlay_reason);
        return overlay == DM_OVERLAY_MISSING ? -9 : -10;
    }
    LOG("boot: overlay verified source=%s", DM_OVERLAY_SOURCE_SHA256);
    setenv("DM_ROMFS_OVERLAY", required, 1);
#endif
    if (!lifecycle_ready()) return -8;
    dm_aperf_start();             // thermal status listener (perf_android.c)
    dm_haptics_android_start();   // rumble thread, after the env file (DM_RUMBLE...) and before the game asks for vibration devices
    pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 8u << 20);
    pthread_t th; int rc = pthread_create(&th, &a, host_thread, NULL); pthread_attr_destroy(&a);
    if (!rc) { started = 1; pthread_detach(th); dm_stall_watch_start(); }   // [anrfix] stall_android.c: 【红】 thread report when a frame takes > 2 s
    return rc ? -1 : n;
}

static ANativeWindow *g_win;
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeRefresh(JNIEnv *env, jclass cls, jfloat hz) {
    (void)env; (void)cls;
    front_android_set_refresh(hz);
}
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeSurface(JNIEnv *env, jclass cls, jobject surface, jint w, jint h) {
    (void)cls;
    ANativeWindow *old = g_win;
    g_win = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    dm_android_vk_set_window(g_win);
    front_android_set_window(g_win, w, h);
    if (old) ANativeWindow_release(old);
    LOG("前端：画面 %s %dx%d", g_win ? "就绪" : "收回", w, h);
}

// [anrfix] PadSurface (the on-screen pad's own surface, drawn on its own thread): a second Java Surface over the same native window. The draw
// thread locks this one; SurfaceView's own Surface object, whose Java lock the UI thread takes on surface changes, is never held by a draw
// that waits for a buffer while the GPU / compositor is stalled.
JNIEXPORT jobject JNICALL Java_com_xiaoboluo_d2r_PadSurface_nativeWrap(JNIEnv *env, jclass cls, jobject surface) {
    (void)cls;
    ANativeWindow *w = surface ? ANativeWindow_fromSurface(env, surface) : NULL;
    if (!w) return NULL;
    jobject out = ANativeWindow_toSurface(env, w);   // holds its own reference
    ANativeWindow_release(w);
    return out;
}

// 触点：Java 按手指槽号（最小空槽，抬起前不变）交整组归一化坐标，n = 0 = 全抬起
// Touch points: Java hands over the whole set of normalized coordinates by finger slot number (lowest free slot, unchanged until lifted), n = 0 = all lifted
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeTouch(JNIEnv *env, jclass cls, jint n, jintArray ids, jfloatArray xs, jfloatArray ys) {
    (void)cls;
    dm_touch t[16]; if (n > 16) n = 16; if (n < 0) n = 0;
    jint id[16]; jfloat x[16], y[16];
    if (n) { (*env)->GetIntArrayRegion(env, ids, 0, n, id); (*env)->GetFloatArrayRegion(env, xs, 0, n, x); (*env)->GetFloatArrayRegion(env, ys, 0, n, y); }
    for (int i = 0; i < n; i++) t[i] = (dm_touch){(uint32_t)id[i], x[i], y[i]};
    dm_touch_set(t, n);
}

// UI只入队：0失焦，1后台，2前台，3激活；激活也声明前台，合并2/3时不会漏恢复。
// UI posts only: 0 unfocused, 1 background, 2 foreground, 3 active; active also declares foreground so merging 2/3 cannot lose resume.
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeFocus(JNIEnv *env, jclass cls, jint ev) {
    (void)env; (void)cls;
    dm_android_touch_focus(ev == 2 || ev == 3);
    dm_stall_quiet(2, ev <= 1);                          // [anrfix] no stall reports while unfocused / in the background
    front_android_sensors(ev == 2 || ev == 3);          // motion sensors only while in front
    dm_haptics_android_foreground(ev == 2 || ev == 3);  // no rumble left running in the background
    if (lifecycle_ready()) {
        dm_lifecycle_post(&g_lifecycle, ev);
        __android_log_print(ANDROID_LOG_INFO, "dm-lifecycle", "UI posted event=%d", ev);
    }
}

// Application Context for the rumble thread (haptics_android.c), before nativeStart: the JavaVM and a global reference kept for the process.
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeContext(JNIEnv *env, jclass cls, jobject ctx) {
    (void)cls;
    static jobject g_ctx; JavaVM *vm = NULL;
    if (g_ctx || !ctx || (*env)->GetJavaVM(env, &vm) != JNI_OK) return;
    g_ctx = (*env)->NewGlobalRef(env, ctx);
    dm_haptics_android_context(vm, g_ctx);
}
// Display.getRotation() (0..3): the motion sensors are turned to the screen's frame with it (front_android.c).
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeRotation(JNIEnv *env, jclass cls, jint rotation) {
    (void)env; (void)cls;
    front_android_set_rotation(rotation);
}
// Game controllers (DmActivity forwards gamepad / joystick / d-pad sources only). Key: true when the game took it (else the system handles it).
JNIEXPORT jboolean JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativePadKey(JNIEnv *env, jclass cls, jint device, jint keycode, jboolean down) {
    (void)env; (void)cls;
    return front_android_pad_key(device, keycode, down) ? JNI_TRUE : JNI_FALSE;
}
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativePadAxes(JNIEnv *env, jclass cls, jint device, jfloat x, jfloat y, jfloat z, jfloat rz,
                                                                       jfloat lt, jfloat rt, jfloat hx, jfloat hy) {
    (void)env; (void)cls;
    const float axes[8] = {x, y, z, rz, lt, rt, hx, hy};
    front_android_pad_axes(device, axes);
}
// [DOOM] frame counter for the on-screen overlay: {fps, mean frame ms, max frame ms, mean GPU ms (-1 unknown)} over the last 0.5 s
void dm_frame_stats(float out[4]);
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeFrameStats(JNIEnv *env, jclass cls, jfloatArray out) {
    (void)cls; float v[6]; void dm_frame_stats_n(float *o, int n); dm_frame_stats_n(v, 6);   // [fps-counter] + CPU ms, CPU kind: as many as the array holds
    jsize nv_ = out ? (*env)->GetArrayLength(env, out) : 0; if (nv_ > 6) nv_ = 6; if (nv_ > 0) (*env)->SetFloatArrayRegion(env, out, 0, nv_, v);
}
// [replay 27.11] game anchors for frontend-common TouchReplay (hle_eternal_ui.c, the console Printf hook): kind 0 launch / 1 load / 2 map /
// 3 video; n = 0: count so far, n >= 1: CLOCK_MONOTONIC ns of the n-th (= SystemClock.uptimeMillis() x 1e6), -1 = not yet / no hook in this build
long long dm_anchor_get(int kind, int n) __attribute__((weak));
JNIEXPORT jlong JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeAnchor(JNIEnv *env, jclass cls, jint kind, jint n) {
    (void)env; (void)cls; return dm_anchor_get ? (jlong)dm_anchor_get(kind, n) : -1;
}
void dm_replay_done(int ok) __attribute__((weak));   // [replay 28.11] hle_eternal_ui.c: DM_REPLAY_END_CMD after the touch replay
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeReplayDone(JNIEnv *env, jclass cls, jboolean ok) {
    (void)env; (void)cls; if (dm_replay_done) dm_replay_done(ok ? 1 : 0);
}
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativePadRemoved(JNIEnv *env, jclass cls, jint device) {
    (void)env; (void)cls;
    front_android_pad_removed(device);
}
#ifdef DM_GAME_DOOM
// [DOOM] On-screen look (DoomPadView): a finger delta in dp and the stick tilt-seconds per dp (look sensitivity / 500). The host turns it
// through the game's gyro aim channel (hle_hid.c dm_touch_look_add, DM_TOUCH_LOOK); false = not taken, DoomPadView plays it out on the stick.
int dm_touch_look_add(float dx_dp, float dy_dp, float k);   // hle_hid.c
JNIEXPORT jboolean JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeLookDelta(JNIEnv *env, jclass cls, jfloat dx, jfloat dy, jfloat k) {
    (void)env; (void)cls;
    return dm_touch_look_add(dx, dy, k) ? JNI_TRUE : JNI_FALSE;
}
// [map 27.11] The game's map screen is open (DOOM Eternal: hle_eternal_ui.c dm_eternal_map_open, the automap's own flag); DoomPadView.MapHost asks
// at every touch: touch look then drives the right stick and a pinch holds ZR / ZL (zoom). Another game: never.
int dm_eternal_map_open(void) __attribute__((weak));
JNIEXPORT jboolean JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeMapOpen(JNIEnv *env, jclass cls) {
    (void)env; (void)cls;
    return dm_eternal_map_open && dm_eternal_map_open() ? JNI_TRUE : JNI_FALSE;
}
#endif

// [front] The unified front end (frontend-common, docs/FRONTEND_UNIFIED.md); the same names and signatures as nx2android's front_android.c and DOOM
// Eternal's branch. nativeHold: the pause menu is open: the game is held as the Switch holds it behind HOME (hle_hold.c: graphics, audio, guest clock);
// the Java side stops sending input. nativeQuit: the graceful exit (hle_lifecycle.c dm_host_shutdown: audio and graphics stopped, then _exit(0)).
#ifdef DM_GAME_ETERNAL
// [ETERNAL 7.4 3.12] the safe-mode ladder for the app (frontend-common SafeMode.java through GearHost.safeModeStatus / safeModeEvent):
// this start's decision "<eligible> / <step> / <how> / <family> / <count> / <last why> / <switches set>" and the next in-process note
const char *xbg_safe_mode_status(void) __attribute__((weak));
int xbg_safe_mode_event(char *out, size_t n) __attribute__((weak));
JNIEXPORT jstring JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeSafeModeStatus(JNIEnv *env, jclass cls) {
    (void)cls; char b[1024]; snprintf(b, sizeof b, "%s", xbg_safe_mode_status ? xbg_safe_mode_status() : ""); return (*env)->NewStringUTF(env, b);
}
JNIEXPORT jstring JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeSafeModeEvent(JNIEnv *env, jclass cls) {
    (void)cls; char b[512] = ""; if (xbg_safe_mode_event && !xbg_safe_mode_event(b, sizeof b)) b[0] = 0; return (*env)->NewStringUTF(env, b);
}
#endif
// nativeOpmode / nativeSetOpmode: the Switch operation mode, 0 handheld / 1 docked, switched live (hle_oe.c dm_set_opmode: notifications 30 / 31).
void dm_hold_menu(int on); void dm_host_shutdown(const char *why); void dm_haptics_android_foreground(int on);
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeHold(JNIEnv *env, jclass cls, jboolean on) {
    (void)env; (void)cls;
    dm_haptics_android_foreground(on ? 0 : 1);   // no rumble left running under the menu
    front_android_pad_release_all();             // [ETERNAL ui2] nothing held across the menu (the menu takes the controller meanwhile)
    dm_hold_menu(on ? 1 : 0);
    dm_stall_quiet(1, on);                       // [anrfix] the held game presents nothing: not a stall
}
// [ETERNAL ui2] nativeQuit waits for a save in progress (hle_hold.c dm_hold_quit: the game runs on muted until the save is committed and
// quiet, at most DM_QUIT_SAVE_WAIT_MS), then exits gracefully; it does not return (Java's System.exit after it is never reached).
void dm_hold_quit(void);
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeQuit(JNIEnv *env, jclass cls) { (void)env; (void)cls; LOG("[java] the app ends (pause menu)"); dm_hold_quit(); }
JNIEXPORT jint JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeOpmode(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_opmode_want(); }   // [hh 3.12] a pick not applied yet (the game held by the menu) counts
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeSetOpmode(JNIEnv *env, jclass cls, jint m) { (void)env; (void)cls; dm_set_opmode(m ? 1 : 0); }
#ifdef DM_GAME_ETERNAL
// [ETERNAL ui2] The gear's dynamic resolution, live (hle_eternal_ui.c), with DOOM 2016's names: rs_enable (-1 = not known yet), set, target fps.
int dm_eternal_drs_get(void); int dm_eternal_drs_set(int on); void dm_eternal_drs_fps(int fps);
JNIEXPORT jint JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeGetDrs(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_eternal_drs_get(); }
JNIEXPORT jboolean JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeSetDrs(JNIEnv *env, jclass cls, jboolean on) { (void)env; (void)cls; return dm_eternal_drs_set(on ? 1 : 0) ? JNI_TRUE : JNI_FALSE; }
JNIEXPORT void JNICALL Java_com_xiaoboluo_d2r_DmActivity_nativeSetDrsFps(JNIEnv *env, jclass cls, jint fps) { (void)env; (void)cls; dm_eternal_drs_fps(fps); }
#endif
