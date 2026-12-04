// [DOOM] Portions (DM_GAME_DOOM paths: SetHeapSize result, MapMemory argument / source checks, QueryMemory over the alias page
// bitmap and module segments, MapPhysicalMemory page bitmap + zeroing, GetInfo 16/17/20/24) ported from nxnative
// (https://github.com/seedds/nxnative) dm/host/hle_svc.c, Copyright (c) 2026 seedds, MIT License.
// Horizon 内核系统调用（装 SDK 后由 SDK 运行时触发）。只实现 P1 启动链要的：内存布局 + 堆 + 查询 + 调试输出 + 计时。
// 寄存器约定：入参 w1.. / 出参 w0=Result、x1=值（GetInfo / SetHeapSize），与公开 Horizon ABI 一致。
// Horizon kernel system calls (triggered by the SDK runtime once the SDK is loaded). Only what the P1 boot chain needs is implemented: memory layout + heap + query + debug output + timing.
// Register convention: inputs w1.. / outputs w0=Result, x1=value (GetInfo / SetHeapSize), consistent with the public Horizon ABI.
#include "dm.h"
#include "hle.h"
#include "hle_ram.h"   // [7.1 3.12] the RAM class (DM_ALIAS_KEEP_MB default)
#include "hle_svc_census.h"   // [6.1 3.12]
#include "hle_ntime.h"
#include "dm_cpu.h"   // [relmods 3.12] port-common lse-select (APP-04): the trampolines below count with LSE ldadd only where the CPU has it
#include <stdatomic.h>
#include <sys/mman.h>
#include <errno.h>
#include <unistd.h>
#include <unistd.h>
#include <sched.h>
#include <time.h>
#include <mach/mach.h>

// 预留一整块客体地址空间，按 Horizon 分区（地址值直接用宿主 mmap 得到的真地址）。只占地址、不占内存。
// 大小从 5 GB 起降档重试（部分设备预留 5 GB 返回 ENOMEM(12)），下限 4864 MiB（游戏要 1 GB 别名+栈 + 3728 MB 堆，4864 − 1024 = 3840 > 3728 + 余量）。
// iOS 上不带「扩展虚拟寻址」权限时上限随设备型号不同（实测：有的 6 GB 成、有的 5120 MiB 不成，需要降到 4864 MiB）——
// 留到 8 GB 的话，签不了那项权限的开发者账号（免费账号）出的包在这一步就退出。
// Reserve one contiguous guest address space, partitioned like Horizon (address values are the real addresses returned by the host mmap). It only takes address space, not memory.
// The size starts at 5 GB and steps down on retry (on some devices reserving 5 GB returns ENOMEM(12)), floor 4864 MiB (the game needs 1 GB alias+stack + a 3728 MB heap; 4864 − 1024 = 3840 > 3728 + margin).
// On iOS without the extended virtual addressing entitlement the limit depends on the device model (measured: 6 GB works on some, 5120 MiB fails on others and must drop to 4864 MiB) —
// reserving up to 8 GB would make builds from developer accounts that cannot sign that entitlement (free accounts) exit at this step.
static size_t g_reserve;           // 实际预留大小（逐档降级后成功的值） | Actual reserved size (the value that succeeded after stepping down)
static uint8_t *g_as;              // ASLR 区基址 = 整块 | ASLR region base = the whole block
static uint8_t *g_heap; static size_t g_heap_cur, g_heap_cap; static int g_heap_rejects;
// 地址段整个落在客体堆当前已开放（可读写）的范围内：这种读不用陷内核核对，直接 memcpy（diag.c tk_rd 等每拍读客体内存的地方用）
// The address range lies entirely within the currently opened (readable and writable) part of the guest heap: such reads need no kernel trap to check, memcpy directly (used where guest memory is read every tick, such as diag.c tk_rd)
int dm_guest_heap_readable(uint64_t a, size_t n) { uint64_t b = (uint64_t)(uintptr_t)g_heap; size_t cur = g_heap_cur; return g_heap && a >= b && n <= cur && a - b <= cur - n; }
static uint8_t *g_alias; static size_t g_alias_cap;
// [ETERNAL] NVN GPU addresses are 40-bit on the Switch, and the game keeps them that way (it masks buffer addresses to 40 bits
// before binding: bindless UBO reads at 0x674d4e0110 for the host pointer 0x7a674d4e0110). Our GPU addresses are host pointers,
// so the guest address space and the virtual pool ranges are placed below 1 TiB, probing hint addresses (no MAP_FIXED).
void *dm_mmap_low40(size_t len, int prot, int flags) {
    for (uint64_t hint = 0x1000000000ull; hint + len <= (1ull << 40); hint += 0x400000000ull) {
        void *p = mmap((void *)(uintptr_t)hint, len, prot, flags, -1, 0);
        if (p == MAP_FAILED) continue;
        if ((uint64_t)(uintptr_t)p + len <= (1ull << 40)) return p;
        munmap(p, len);
    }
    return MAP_FAILED;
}

static uint8_t *g_stack; static size_t g_stack_cap;

static void mem_init(void) {
    if (g_as) return;
    // 从 5120 MiB 起逐档降级（每档减 128 MiB），下限 4864 MiB（堆容量 = reserve − 1 GB ≥ 3728 MB + 余量）
    // Step down from 5120 MiB (128 MiB per step), floor 4864 MiB (heap capacity = reserve − 1 GB ≥ 3728 MB + margin)
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] nninitStartup reserves a 4 GiB virtual range through the VammManager (nn::os::AllocateAddressRegion, main+0x345a3ac),
    // which lives in the alias region (32 GiB here, at the end of the block; only address space until MapPhysicalMemory).
    const size_t ALIAS_BIG = 32ull << 30;   // 4 GiB (nninitStartup) + 2 GiB (after Havok PreInit) + room; Horizon gives 39-bit processes 64 GiB
#else
    const size_t ALIAS_BIG = 0;
#endif
    const size_t start = (5ull << 30) + ALIAS_BIG, step = 128ull << 20, limit = (4864ull << 20) + ALIAS_BIG;
    for (size_t sz = start; sz >= limit; sz -= step) {
#ifdef DM_GAME_ETERNAL
        g_as = dm_mmap_low40(sz, PROT_NONE, MAP_PRIVATE | MAP_ANON);
        if (g_as == MAP_FAILED) { LOG("【红】reserve %zu MiB below 1 TiB failed: anywhere (40-bit GPU addresses will be truncated)", sz >> 20); g_as = mmap(NULL, sz, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0); }
#else
        g_as = mmap(NULL, sz, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
#endif
        if (g_as != MAP_FAILED) { g_reserve = sz; break; }
        int err = errno; LOG("【红】reserve %zu MiB: mmap 失败 errno=%d (%s)，降档重试", sz >> 20, err, strerror(err));
        if (sz == limit) die("reserve guest AS: 试过 %zu–%zu MiB，全部失败", limit >> 20, start >> 20);
    }
    // 固定划分（都在预留块内）：alias 512MB、stack 256MB、heap 其余从 2GB 处起
    // Fixed partition (all inside the reserved block): alias 512MB, stack 256MB, heap the rest starting at 2GB
    g_alias = g_as + 0x10000000; g_alias_cap = 0x20000000;
    g_stack = g_as + 0x30000000; g_stack_cap = 0x10000000;
    g_heap  = g_as + 0x40000000; g_heap_cap  = g_reserve - 0x40000000;
    if (ALIAS_BIG) { g_alias = g_as + g_reserve - ALIAS_BIG; g_alias_cap = ALIAS_BIG; g_heap_cap -= ALIAS_BIG; }
#ifdef DM_GAME_DOOM
    { void doom_alias_init(void); doom_alias_init(); }
#endif
    LOG("guest AS %p +%zu MiB（降档后实际预留 %zu MiB）  heap %p alias %p stack %p", g_as, g_reserve >> 20, g_reserve >> 20, g_heap, g_alias, g_stack);
}

// 应用内存池 = Switch（4 GB 机型）给应用的 3285 MB。游戏启动（main+0x1b66160）把 QueryMemoryInfo 报的总量整块设成堆、失败就减 2 MB 重试，
// 整块交给自己的 StandardAllocator（main+0x32137a0）——所以堆大小 = 池 − 映像占用，宿主报多少它就只有多少。
// 之前这里报 3 GB 且 SetHeapSize 从不失败：堆比真机少约 150 MB，进局高峰主堆只剩约 18 MB，本机负载高时时序一偏申请 128 KB 返回空、
// 客体不判空直接写（CRASH main+0x1b36138，合入后复核 inv_tap）。
// Application memory pool = the 3285 MB the Switch (4 GB model) gives applications. At startup (main+0x1b66160) the game sets the whole total reported by QueryMemoryInfo as the heap, retrying with 2 MB less on failure,
// and hands the whole block to its own StandardAllocator (main+0x32137a0) -- so heap size = pool − image footprint, it has only as much as the host reports.
// Previously 3 GB was reported here and SetHeapSize never failed: the heap was about 150 MB smaller than on the real device, at the run entry peak the main heap had only about 18 MB left, and under high local load a timing shift made a 128 KB request return null,
// which the guest writes to without a null check (CRASH main+0x1b36138, re-verified after merge with inv_tap).
#define APP_POOL 0xCD500000ull
// 报给游戏的池 = Switch 的 3285 MB + 512 MB（DM_APP_POOL_ADD_MB=<整数> 可调，可为负——往小调用来造「主堆用尽」的现场）。
// 为什么多给：游戏自己固定划走约 3.08 GB，主堆余量进局只有 100–180 MB、换图时地板三四十 MB、最大可分配块二十几 MB；用尽时原版多处不判空直接写
// （公开仓库，另见下面 dm_guest_heap_stat）。实测多给的量一比一变成主堆余量（138 → 649 MB），游戏划走的不跟着变；
// 没碰过的堆页不计入常驻内存，余量真被用掉时常驻才涨。堆区上限是预留里的 4 GB（mem_init），3728 MB 放得下；再加要先动预留。
// 取 +512 而不是更大：给 6 GB 内存的机型留余地，真机上限有读数后再定。
// Pool reported to the game = the Switch's 3285 MB + 512 MB (adjustable with DM_APP_POOL_ADD_MB=<integer>, may be negative -- lowering it is how to stage a "main heap exhausted" scene).
// Why more is given: the game carves out a fixed 3.08 GB or so for itself, leaving the main heap only 100–180 MB of free space on entering a game, a floor of thirty to forty MB when changing maps and a largest allocatable block of twenty-odd MB; when it runs out the original game writes through null without checking in many places
// (see also dm_guest_heap_stat below). Measured: the extra amount turns one-to-one into main heap free space (138 -> 649 MB), while what the game carves out does not change with it;
// heap pages never touched do not count toward resident memory, which grows only when the free space is actually used. The heap region limit is the 4 GB in the reservation (mem_init), which fits 3728 MB; adding more means changing the reservation first.
// +512 rather than more: to leave room for devices with 6 GB of RAM; to be revisited once there are readings of the limit on real devices.
#ifdef DM_GAME_DOOM
#define APP_POOL_ADD_MB 0     // [DOOM] the console's pool as is (the +512 MB is a D2R main-heap workaround); DM_APP_POOL_ADD_MB still overrides
#else
#define APP_POOL_ADD_MB 512
#endif
#ifdef DM_GAME_ETERNAL
int dm_etr_wide_pool_add(void);   // [wide 3.12] hle_etr_wide.c: headroom for the wider screen targets (0 at 16:9)
#define APP_POOL_ADD_WIDE() dm_etr_wide_pool_add()
#else
#define APP_POOL_ADD_WIDE() 0
#endif
static uint64_t app_pool(void) { static uint64_t v; if (!v) { const char *e = getenv("DM_APP_POOL_ADD_MB"); long add = e ? atol(e) : APP_POOL_ADD_MB + APP_POOL_ADD_WIDE(); v = APP_POOL + ((uint64_t)add << 20); if (e) LOG("DM_APP_POOL_ADD_MB：应用内存池报 %llu MB（Switch 的 3285 MB %+ld）", (unsigned long long)(v >> 20), add); } return v; }
static size_t image_bytes(void) { size_t n = 0; for (int i = 0; i < g_nmod; i++) n += g_mod[i].size; return (n + 0x1fffff) & ~(size_t)0x1fffff; }

// 游戏主堆读数：主堆 = main+0x32137a0 那个 nn::mem::StandardAllocator（启动时把整块堆交给它）。申请失败返回空，原版多处不判空直接写
// （公开仓库 连战 82 分钟后异步读盘回调 main+0x27ecdc 要 765 KB 连续块得空，memset 写 0 地址；进程常驻内存看不出这件事）。
// 余量 / 最大可分配块调的是分配器自己的查询（sdk+0x2f9d78 / +0x2f9dbc，内部走 CentralHeap::Query、自己加锁），只许在客体线程上调。
// 读到的数留一份在 g_gheap_last 里，分配返回空时的报红直接带上次读数（那一刻不再进分配器）。单位：总量 / 余量 MB，最大块 KB
// Game main heap readout: the main heap = the nn::mem::StandardAllocator at main+0x32137a0 (the whole heap block is handed to it at startup). A failed allocation returns null, and the original game writes through it without a null check in many places
// (after 82 minutes of boss rush, the asynchronous disk-read callback main+0x27ecdc asked for a contiguous 765 KB block, got null, and memset wrote to address 0; the process resident memory does not show this).
// Free space / largest allocatable block call the allocator's own queries (sdk+0x2f9d78 / +0x2f9dbc, which go through CentralHeap::Query and take their own lock) and may only be called on a guest thread.
// The values read are kept in g_gheap_last, and the red report on a null allocation carries the last readout directly (the allocator is not entered again at that moment). Units: total / free in MB, largest block in KB
static module_t *mod_named(const char *n) { for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, n)) return &g_mod[i]; return NULL; }
static _Atomic unsigned long long g_gheap_last[3];
int dm_guest_heap_stat(unsigned long long *total_mb, unsigned long long *free_mb, unsigned long long *maxblk_kb) {
#ifdef DM_GAME_DOOM   // [DOOM] main+0x32137a0 / sdk+0x2f9d78 / sdk+0x2f9dbc are D2R main + SDK 11.4.3 offsets: no heap readout
    (void)total_mb; (void)free_mb; (void)maxblk_kb; (void)mod_named; return 0;
#else
    module_t *mm = mod_named("main"), *ms = mod_named("sdk"); if (!mm || !ms || !g_heap_cur) return 0;
    uint8_t *al = mm->base + 0x32137a0; if (!al[0]) return 0;   // 首字节 = 已初始化（sdk+0x2f9898 写） | First byte = initialized (written by sdk+0x2f9898)
    uint64_t fr = ((uint64_t (*)(void *))(ms->base + 0x2f9d78))(al), mx = ((uint64_t (*)(void *))(ms->base + 0x2f9dbc))(al);
    *total_mb = g_heap_cur >> 20; *free_mb = fr >> 20; *maxblk_kb = mx >> 10;
    g_gheap_last[0] = *total_mb; g_gheap_last[1] = *free_mb; g_gheap_last[2] = *maxblk_kb; return 1;
#endif
}
// 上次读到的主堆读数（总量 MB、余量 MB、最大可分配块 KB；没读过全 0）。任何线程可调——不进分配器（iOS 壳在主线程上记内存告警那一行用）
// The last main-heap readout (total MB, free MB, largest allocatable block KB; all 0 if never read). Callable from any thread - does not enter the allocator (the iOS shell uses it on the main thread for the memory-warning log line)
void dm_guest_heap_last(unsigned long long v[3]) { for (int i = 0; i < 3; i++) v[i] = atomic_load(&g_gheap_last[i]); }
#ifndef DM_GAME_DOOM   // [DOOM] orig = sdk+0x2f9974 (SDK 11.4.3 offset); Doom's SDK exports this symbol, so the takeover would jump into garbage
HLE_FORCE("_ZN2nn3mem17StandardAllocator8AllocateEmm", "照原版分配，只在返回空时报红（原版调用方多处不判空）", void *, hle_stdalloc_allocate, void *self, size_t size, size_t align) {
    static void *(*orig)(void *, size_t, size_t); if (!orig) { module_t *ms = mod_named("sdk"); orig = (void *(*)(void *, size_t, size_t))(ms->base + 0x2f9974); }
    void *p = orig(self, size, align);
    if (!p && size) { static _Atomic int n; if (atomic_fetch_add(&n, 1) < 8) LOG("【红】游戏堆分配返回空：申请 %zu 字节（对齐 %zu），分配器 %p；上次读数 主堆 %llu MB、余量 %llu MB、最大可分配块 %llu KB", size, align, self,
        (unsigned long long)g_gheap_last[0], (unsigned long long)g_gheap_last[1], (unsigned long long)g_gheap_last[2]); }
    return p;
}
#endif

// 内存账（memstat.m）用：客体地址空间整块范围（未初始化时 base = NULL）
// For memory accounting (memstat.m): the range of the whole guest address space block (base = NULL when not initialized)
void svc_guest_range(uint8_t **base, size_t *size) { *base = g_as; *size = g_reserve; }

enum { I_CoreMask=0, I_PriorityMask=1, I_AliasAddr=2, I_AliasSize=3, I_HeapAddr=4, I_HeapSize=5,
       I_TotalMem=6, I_UsedMem=7, I_DebuggerAttached=8, I_ResourceLimit=9, I_IdleTick=10, I_RandomEntropy=11,
       I_AslrAddr=12, I_AslrSize=13, I_StackAddr=14, I_StackSize=15, I_SysResTotal=16, I_SysResUsed=17,
       I_ProgramId=18, I_InitProcIdRange=19, I_UserExcAddr=20, I_TotalNonSys=21, I_UsedNonSys=22, I_IsApplication=23 };

static uint8_t g_seen[256];

// 已映射区间登记（MapMemory 栈、MapPhysicalMemory alias 页），QueryMemory 据此回报；SDK 靠它找空位
// Registry of mapped ranges (MapMemory stacks, MapPhysicalMemory alias pages), QueryMemory reports from it; the SDK relies on it to find free space
#define MAX_MAP 4096
static struct { uint64_t base, size, src; uint32_t state; } g_map[MAX_MAP];
static int g_nmap;
static pthread_mutex_t g_map_lock = PTHREAD_MUTEX_INITIALIZER;
static int map_find(uint64_t a, uint64_t n) {       // 返回 1 基下标，0 = 无重叠 | returns a 1-based index, 0 = no overlap
    for (int i = 0; i < g_nmap; i++) if (a < g_map[i].base + g_map[i].size && g_map[i].base < a + n) return i + 1;
    return 0;
}
static void map_add(uint64_t b, uint64_t n, uint64_t src, uint32_t st) {
    pthread_mutex_lock(&g_map_lock);
    if (g_nmap >= MAX_MAP) die("映射表满");
    g_map[g_nmap++] = (typeof(g_map[0])){b, n, src, st};
    pthread_mutex_unlock(&g_map_lock);
}
static void map_del(int i) { pthread_mutex_lock(&g_map_lock); g_map[i] = g_map[--g_nmap]; pthread_mutex_unlock(&g_map_lock); }
// [ETERNAL route B 1.1 27.11] hle_thread.c CreateThread (DM_VK_NATIVE_DIRECT=1): the size of the stack the SDK gave a thread = the part of
// its MapMemory mapping below the stack top (0 = the top is not in a mapping: not known)
uint64_t dm_svc_stack_size(uint64_t top);
uint64_t dm_svc_stack_size(uint64_t top) {
    uint64_t n = 0;
    if (!top) return 0;
    pthread_mutex_lock(&g_map_lock);
    const int k = map_find(top - 1, 1);
    if (k && g_map[k - 1].src) n = top - g_map[k - 1].base;
    pthread_mutex_unlock(&g_map_lock);
    return n;
}

#ifdef DM_GAME_DOOM
// ---- [DOOM] nxnative memory semantics (hle_svc.c there): all registry access under g_map_lock ----
static void map_add_l(uint64_t b, uint64_t n, uint64_t src, uint32_t st) {   // caller holds g_map_lock
    if (g_nmap >= MAX_MAP) die("mapping table full");
    g_map[g_nmap++] = (typeof(g_map[0])){b, n, src, st};
}
static void map_del_l(int i) { g_map[i] = g_map[--g_nmap]; }   // caller holds g_map_lock
// Alias region page bitmap (4 KiB Horizon pages): which pages MapPhysicalMemory has committed. QueryMemory reports mapped runs as
// Heap and free runs as Free (the SDK walks the alias region with QueryMemory to find space); MapPhysicalMemory hands out zeroed
// pages as Horizon does (a page unmapped with MADV_FREE can keep its old contents until the kernel reclaims it).
static _Atomic uint64_t *g_alias_bits;
static uint64_t *g_alias_exposed;   // one bit per host page ever opened (g_map_lock)
static int memory_contains(uint64_t base, uint64_t capacity, uint64_t addr, uint64_t size);
void dm_hostwrite_log(uint64_t a, uint64_t n, uint32_t kind);   // [ETERNAL] below
static uint64_t *g_alias_shared;    // [ETERNAL] one bit per host page an NVN physical pool put on a memfd (g_map_lock)
static _Atomic int64_t g_alias_mapped;
#ifdef DM_GAME_ETERNAL
// [ETERNAL] DM_ALIAS_TRACK_RESET (default 0), read once in doom_alias_init. After a MapPhysicalMemory has committed, zeroed and opened pages, tell the
// graphics write trackers (hle_nvn.c dm_nvn_alias_remapped): every page in their ranges that the Map newly committed becomes "writable, written now".
// How this differs from DM_ALIAS_PREP=1/2 (dm_guest_write_prepare over the whole request; PREP=2 turned the level black, HUD only - the phone run
// showed 22k tracked pages PROT at Map time, i.e. the hazard is real, and ~1000 extra texture re-uploads, flat in PREP=0 runs): (1) it covers every page of the
// request, committed ones too, where this covers only the pages the Map newly committed; (2) PREP=1 runs BEFORE the remap, so a re-protect by the translation
// thread between prepare and remap restores the stale read-only state; (3) prepare walks the request page by page and looks each page up in all
// dirty ranges (O(pages x ranges) under g_map_lock); (4) prepare only opens PROT pages (a NONE page keeps its old gen) and the wtrack side marks whole regions;
// (5) it did not exclude live physical pool pages. Value 2 only counts and logs what would be reset (to see the hit pattern on the phone before enabling it).
static int g_alias_track_reset;
#endif
void doom_alias_init(void) {
    size_t pg = (size_t)getpagesize();
    if (!(g_alias_bits = calloc((g_alias_cap >> 18) + 1, sizeof *g_alias_bits))) die("alias region page bitmap calloc");
    if (!(g_alias_exposed = calloc(g_alias_cap / pg / 64 + 1, sizeof *g_alias_exposed))) die("alias exposure bitmap calloc");
    if (!(g_alias_shared = calloc(g_alias_cap / pg / 64 + 1, sizeof *g_alias_shared))) die("alias shared bitmap calloc");
#ifdef DM_GAME_ETERNAL
    { const char *e = getenv("DM_ALIAS_TRACK_RESET"); g_alias_track_reset = e ? atoi(e) : 0;
      LOG("[mem] DM_ALIAS_TRACK_RESET=%d (0 off, 1 reset the write trackers' pages of memory MapPhysicalMemory commits, 2 dry run: count and log only)", g_alias_track_reset); }
#endif
}
// [ETERNAL] hle_nvn's phys_share: [p, p+n) of the alias region is now a MAP_SHARED memfd that virtual pools alias. Unmapping such
// pages must keep that mapping (a fresh private mapping would cut the aliases off), so they are zeroed with MADV_REMOVE instead.
void dm_alias_unmark_shared(const void *p, size_t n);
void dm_alias_mark_shared(const void *p, size_t n) {
    uintptr_t a = (uintptr_t)p, pg = (uintptr_t)getpagesize();
    if (!g_alias_shared || !n || !memory_contains((uintptr_t)g_alias, g_alias_cap, a, n)) return;
    pthread_mutex_lock(&g_map_lock);
    for (uintptr_t h = (a - (uintptr_t)g_alias) / pg, e = (a + n - 1 - (uintptr_t)g_alias) / pg; h <= e; ++h)
        g_alias_shared[h >> 6] |= UINT64_C(1) << (h & 63);
    pthread_mutex_unlock(&g_map_lock);
}
// [ETERNAL] hle_nvn's phys_unshare: the pool is finalized, its pages are plain guest memory (detached at the next unmap)
void dm_alias_unmark_shared(const void *p, size_t n) {
    uintptr_t a = (uintptr_t)p, pg = (uintptr_t)getpagesize();
    if (!g_alias_shared || !n || !memory_contains((uintptr_t)g_alias, g_alias_cap, a, n)) return;
    pthread_mutex_lock(&g_map_lock);
    for (uintptr_t h = (a - (uintptr_t)g_alias) / pg, e = (a + n - 1 - (uintptr_t)g_alias) / pg; h <= e; ++h)
        g_alias_shared[h >> 6] &= ~(UINT64_C(1) << (h & 63));
    pthread_mutex_unlock(&g_map_lock);
}
// [ETERNAL] g_map_lock held: host pages of [lo, hi) still marked shared (a memfd page left over) become fresh private pages with prot
static void alias_detach_shared(uintptr_t lo, uintptr_t hi, int prot) {
    uintptr_t pg = (uintptr_t)getpagesize();
    for (uintptr_t h = (lo - (uintptr_t)g_alias) / pg, e = (hi - (uintptr_t)g_alias) / pg; h < e; ++h) {
        if (!((g_alias_shared[h >> 6] >> (h & 63)) & 1)) continue;
        void *q = g_alias + h * pg;
        { extern int dm_nvn_phys_live(const void *p, size_t n); if (dm_nvn_phys_live(q, pg)) continue; }   // a live pool's page stays its memfd page
        if (mmap(q, pg, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == q) g_alias_shared[h >> 6] &= ~(UINT64_C(1) << (h & 63));
    }
}
// [ETERNAL] ring of the last MapPhysicalMemory / UnmapPhysicalMemory calls: a crash inside the alias region names the calls that covered its page
static struct { uint64_t a, n; int map; unsigned tid; } g_alias_ring[1024]; static _Atomic unsigned g_alias_ring_n;
static void alias_ring_add(uint64_t a, uint64_t n, int map) { unsigned i = atomic_fetch_add(&g_alias_ring_n, 1) & 1023; g_alias_ring[i].a = a; g_alias_ring[i].n = n; g_alias_ring[i].map = map; g_alias_ring[i].tid = (unsigned)gettid(); }
void dm_alias_describe(uint64_t addr) {
    if (!g_alias_bits || addr < (uintptr_t)g_alias || addr >= (uintptr_t)g_alias + g_alias_cap) return;
    uint64_t p = (addr - (uintptr_t)g_alias) >> 12;
    fprintf(stderr, "[dm] alias page +%#llx: %s (mapped %.1f MB)\n", (unsigned long long)(p << 12), (atomic_load(&g_alias_bits[p >> 6]) >> (p & 63)) & 1 ? "committed" : "NOT committed", atomic_load(&g_alias_mapped) / 1048576.0);
    unsigned n = atomic_load(&g_alias_ring_n), shown = 0;
    for (unsigned k = 0; k < 1024 && k < n; k++) {
        unsigned i = (n - 1 - k) & 1023;
        if (addr >= g_alias_ring[i].a && addr < g_alias_ring[i].a + g_alias_ring[i].n && shown++ < 8)
            fprintf(stderr, "[dm]   -%u: %sPhysicalMemory %#llx+%#llx tid %u\n", k, g_alias_ring[i].map ? "Map" : "Unmap", (unsigned long long)g_alias_ring[i].a, (unsigned long long)g_alias_ring[i].n, g_alias_ring[i].tid);
    }
    {   // the host mappings around the page (a MAP_FIXED or mprotect from elsewhere shows here)
        FILE *f = fopen("/proc/self/maps", "r"); char ln[256];
        while (f && fgets(ln, sizeof ln, f)) { unsigned long long lo, hi; if (sscanf(ln, "%llx-%llx", &lo, &hi) == 2 && hi + 0x100000 > addr && lo < addr + 0x100000) fprintf(stderr, "[dm]   maps %s", ln); }
        if (f) fclose(f);
    }
    if (!shown) fprintf(stderr, "[dm]   no Map/Unmap of this page among the last %u calls\n", n < 1024 ? n : 1024);
}
static int64_t alias_pages(uint64_t off, uint64_t n, int map) {
    int64_t ch = 0;
    for (uint64_t p = off >> 12, e = (off + n + 0xFFF) >> 12; p < e; ) {
        uint64_t sh = p & 63, k = 64 - sh < e - p ? 64 - sh : e - p, m = (k == 64 ? ~0ull : (1ull << k) - 1) << sh;
        uint64_t old = map ? atomic_fetch_or(&g_alias_bits[p >> 6], m) : atomic_fetch_and(&g_alias_bits[p >> 6], ~m);
        ch += __builtin_popcountll((map ? ~old : old) & m);
        p += k;
    }
    return map ? ch : -ch;
}
static int64_t alias_unmapped(uint64_t off, uint64_t n) {
    int64_t c = 0;
    for (uint64_t p = off >> 12, e = (off + n + 0xFFF) >> 12; p < e; ) {
        uint64_t sh = p & 63, k = 64 - sh < e - p ? 64 - sh : e - p, m = (k == 64 ? ~0ull : (1ull << k) - 1) << sh;
        c += __builtin_popcountll(~atomic_load(&g_alias_bits[p >> 6]) & m);
        p += k;
    }
    return c;
}
static uint64_t alias_mask(unsigned n) { return n == 64 ? UINT64_MAX : (UINT64_C(1) << n) - 1; }
static uint64_t alias_run_end(uint64_t p, uint64_t end, int mapped) {
    for (uint64_t first = p + 1; first < end;) {
        unsigned shift = first & 63, n = (unsigned)(end - first < 64 - shift ? end - first : 64 - shift);
        uint64_t bits = atomic_load(&g_alias_bits[first >> 6]);
        uint64_t different = (mapped ? ~bits : bits) & (alias_mask(n) << shift);
        if (different) return (first & ~UINT64_C(63)) + __builtin_ctzll(different);
        first += n;
    }
    return end;
}
#ifdef DM_GAME_ETERNAL
// g_map_lock held, bitmap not yet updated: the 4 KiB pages of [off, off+size) that this Map commits, as runs, rounded out to host pages
static void alias_track_reset(uint64_t off, uint64_t size, int apply) {
    extern void dm_nvn_alias_remapped(const void *p, size_t n, int apply);
    uintptr_t pg = (uintptr_t)getpagesize(); uint64_t end = (off + size + 0xFFF) >> 12;
    for (uint64_t p = off >> 12; p < end; ) {
        int mapped = (atomic_load(&g_alias_bits[p >> 6]) >> (p & 63)) & 1;
        uint64_t next = alias_run_end(p, end, mapped);
        if (!mapped) {
            uintptr_t lo = ((uintptr_t)g_alias + (p << 12)) & ~(pg - 1), hi = ((uintptr_t)g_alias + (next << 12) + pg - 1) & ~(pg - 1);
            dm_nvn_alias_remapped((const void *)lo, hi - lo, apply);
        }
        p = next;
    }
}
#endif
static void alias_query(uint64_t addr, uint64_t *base, uint64_t *size, int *mapped) {
    uint64_t p = (addr - (uintptr_t)g_alias) >> 12, lo = p;
    *mapped = (atomic_load(&g_alias_bits[p >> 6]) >> (p & 63)) & 1;
    while (lo) {
        uint64_t first = (lo - 1) & ~UINT64_C(63);
        uint64_t bits = atomic_load(&g_alias_bits[first >> 6]);
        uint64_t different = (*mapped ? ~bits : bits) & alias_mask((unsigned)(lo - first));
        if (different) { lo = first + 64 - __builtin_clzll(different); break; }
        lo = first;
    }
    uint64_t hi = alias_run_end(p, g_alias_cap >> 12, *mapped);
    *base = (uintptr_t)g_alias + (lo << 12); *size = (hi - lo) << 12;
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL 6.5, 3.12; from DOS2 433db3d9 + c814bda3, KB HLE-43] The game's VAMM maps and unmaps physical memory in the alias region
// (MapPhysicalMemory / UnmapPhysicalMemory) while it loads and, per the DM_ALIAS_FRESH note below, every frame. Here: an Unmap gives the
// pages a fresh private mapping (mmap MAP_FIXED, PROT_NONE: a syscall, the pages freed) and the next Map opens them (mprotect) and the
// guest's first touch faults in a zeroed page every 4 KiB. DOS2 had the same shape (a level load: 300 map / unmap cycles a second of
// ~7 MB, 23 GB zeroed through faults; keeping the pages took its load from 32-34 s to 21.8 s).
// DM_ALIAS_KEEP_MB (default 256, as DOS2; 0 = off): an Unmap of private pages leaves them resident and accessible (no mmap, no fault later)
// while the kept pages total at most that much; QueryMemory still reports them free (g_alias_bits). The next Map of them takes the usual
// path (mprotect read-write, the same tracker contract as before) and alias_initialize clears them with one memset (their host pages stay
// "exposed"). Pages an NVN physical pool ever put on a memfd (g_alias_shared) are never kept: the fresh mapping detaches them (audit 30.10).
// Beyond the cap an Unmap takes the fresh path as before. A guest write into unmapped memory no longer faults (Horizon would fault).
// DM_ALIAS_STAT_S (default 10, 0 = off): one line "[mem] alias N s: ..." per window with calls: maps / unmaps (calls, MB), MB newly
// committed, memset MB and ms, the remap syscalls' ms, kept MB, unmaps kept / maps that reused kept pages, mapped now, calls by size.
static _Atomic uint64_t g_alias_zeroed;   // bytes alias_initialize cleared with memset
#define ALIAS_ZEROED(n) atomic_fetch_add_explicit(&g_alias_zeroed, (uint64_t)(n), memory_order_relaxed)
static uint64_t *g_alias_keep;            // one bit per host page: unmapped by the guest but kept resident and accessible (g_map_lock)
static uint64_t g_alias_kept, g_alias_keep_cap;   // bytes kept now / the cap (0 = off)
static unsigned long long g_alias_nkeep, g_alias_nreuse, g_alias_nkeep_full, g_alias_nkeep_shared;
static uint64_t g_als_win_ns;             // DM_ALIAS_STAT_S in ns (0 = off)
static struct { uint64_t t0, nmap, nunmap, bmap, bnew, bunmap, zero0, zns, rns, sz[6], kept_calls, reuse_calls; } g_als;
static void alias_keep_init(void) {   // g_map_lock held
    static int done; if (done) return; done = 1;
    // [7.1 3.12] small RAM (hle_ram.h: MemTotal < 7000 MB, the owner's 4-6 GB Adreno 618 phones): 64 MB by default, else 256 as before
    const int small = dm_ram_small();
    const char *e = getenv("DM_ALIAS_KEEP_MB"); long mb = e && *e ? atol(e) : dm_ram_alias_keep_default(small);
    if (mb > 0) { g_alias_keep = calloc(g_alias_cap / (size_t)getpagesize() / 64 + 1, sizeof *g_alias_keep); if (!g_alias_keep) mb = 0; }
    g_alias_keep_cap = mb > 0 ? (uint64_t)mb << 20 : 0;
    const char *w = getenv("DM_ALIAS_STAT_S"); long ws = w && *w ? atol(w) : 10;
    g_als_win_ns = ws > 0 ? (uint64_t)ws * 1000000000ull : 0;
    LOG("[mem] UnmapPhysicalMemory keeps up to %ld MB resident for the next MapPhysicalMemory (DM_ALIAS_KEEP_MB%s, 0 = every unmap gives the pages back); "
        "alias line every %ld s (DM_ALIAS_STAT_S, 0 = off)", mb > 0 ? mb : 0L, e && *e ? "" : small ? ": small-RAM default (7.1)" : "", ws > 0 ? ws : 0L);
}
static void alias_stat(int commit, uint64_t size, int64_t changed, uint64_t zns, uint64_t rns) {   // g_map_lock held
    if (!g_als_win_ns) return;
    const uint64_t t = now_ns();
    if (!g_als.t0) { g_als.t0 = t; g_als.zero0 = atomic_load(&g_alias_zeroed); }
    if (commit) { g_als.nmap++; g_als.bmap += size; g_als.bnew += (uint64_t)(changed > 0 ? changed : 0); }
    else { g_als.nunmap++; g_als.bunmap += size; }
    g_als.zns += zns; g_als.rns += rns;
    g_als.sz[size < 0x10000 ? 0 : size < 0x100000 ? 1 : size < 0x400000 ? 2 : size < 0x1000000 ? 3 : size < 0x4000000 ? 4 : 5]++;
    if (t - g_als.t0 < g_als_win_ns) return;
    const uint64_t z = atomic_load(&g_alias_zeroed);
    LOG("[mem] alias %.0f s: map %llu calls / %.1f MB (%.1f MB not mapped before), unmap %llu / %.1f MB, memset %.1f MB in %.1f ms, remap syscalls %.1f ms, "
        "mapped now %.0f MB; kept resident %.1f MB of %llu (unmaps kept %llu, maps reusing kept pages %llu; total kept %llu, reused %llu, over the cap %llu, shared pages %llu); "
        "calls by size <64K %llu <1M %llu <4M %llu <16M %llu <64M %llu more %llu",
        (t - g_als.t0) / 1e9, (unsigned long long)g_als.nmap, g_als.bmap / 1048576.0, g_als.bnew / 1048576.0, (unsigned long long)g_als.nunmap, g_als.bunmap / 1048576.0,
        (z - g_als.zero0) / 1048576.0, g_als.zns / 1e6, g_als.rns / 1e6, atomic_load(&g_alias_mapped) / 1048576.0,
        g_alias_kept / 1048576.0, (unsigned long long)(g_alias_keep_cap >> 20), (unsigned long long)g_als.kept_calls, (unsigned long long)g_als.reuse_calls,
        g_alias_nkeep, g_alias_nreuse, g_alias_nkeep_full, g_alias_nkeep_shared,
        (unsigned long long)g_als.sz[0], (unsigned long long)g_als.sz[1], (unsigned long long)g_als.sz[2], (unsigned long long)g_als.sz[3], (unsigned long long)g_als.sz[4], (unsigned long long)g_als.sz[5]);
    memset(&g_als, 0, sizeof g_als); g_als.t0 = t; g_als.zero0 = z;
}
// g_map_lock held, before the bitmap update. Unmap: keep [mlo, mhi) resident if no page of it is (or was) on a shared memfd and the cap
// allows; returns 1 = kept (the caller skips the remap). Map: the kept pages of the range leave the cache (the usual Map path follows).
static int alias_keep(int commit, uintptr_t mlo, uintptr_t mhi) {
    alias_keep_init();
    if (!g_alias_keep_cap || mhi <= mlo) return 0;
    const uintptr_t pg = (uintptr_t)getpagesize(); const uint64_t h0 = (mlo - (uintptr_t)g_alias) / pg, h1 = (mhi - (uintptr_t)g_alias) / pg;
    if (commit) {
        uint64_t nk = 0;
        for (uint64_t h = h0; h < h1; ++h) if (g_alias_keep[h >> 6] & (UINT64_C(1) << (h & 63))) { nk++; g_alias_keep[h >> 6] &= ~(UINT64_C(1) << (h & 63)); }
        g_alias_kept -= nk * pg < g_alias_kept ? nk * pg : g_alias_kept;
        if (nk) { g_alias_nreuse++; g_als.reuse_calls++; }
        return 0;
    }
    for (uint64_t h = h0; h < h1; ++h) if ((g_alias_shared[h >> 6] >> (h & 63)) & 1) { g_alias_nkeep_shared++; return 0; }
    uint64_t add = 0;   // host pages of the range still mapped (an Unmap may also cover pages already unmapped: those stay as they are)
    for (uint64_t h = h0; h < h1; ++h) if (!(g_alias_keep[h >> 6] & (UINT64_C(1) << (h & 63))) && alias_unmapped(h * pg, pg) < (int64_t)(pg >> 12)) add += pg;
    if (g_alias_kept + add > g_alias_keep_cap) { g_alias_nkeep_full++; return 0; }
    for (uint64_t h = h0; h < h1; ++h) if (!(g_alias_keep[h >> 6] & (UINT64_C(1) << (h & 63))) && alias_unmapped(h * pg, pg) < (int64_t)(pg >> 12)) g_alias_keep[h >> 6] |= UINT64_C(1) << (h & 63);
    g_alias_kept += add; g_alias_nkeep++; g_als.kept_calls++;
    return 1;
}
#else
#define ALIAS_ZEROED(n) ((void)0)
#endif
// Zero the pages of [off, off+size) that are not mapped yet but whose host page was opened before (never-opened pages are still the
// mmap's zero pages)
static void alias_initialize(uint64_t off, size_t size) {
    size_t pg = (size_t)getpagesize(), ratio = pg >> 12;
    uint64_t end = (off + size) >> 12;
    for (uint64_t p = off >> 12; p < end;) {
        int mapped = (atomic_load(&g_alias_bits[p >> 6]) >> (p & 63)) & 1;
        uint64_t next = alias_run_end(p, end, mapped);
        if (!mapped) {
            uint64_t clear = p;
            for (uint64_t q = p; q < next;) {
                uint64_t host = q / ratio, stop = (host + 1) * ratio;
                if (stop > next) stop = next;
                if (!(g_alias_exposed[host >> 6] & (UINT64_C(1) << (host & 63)))) {
                    if (clear < q) { memset(g_alias + (clear << 12), 0, (q - clear) << 12); ALIAS_ZEROED((q - clear) << 12); }
                    clear = stop;
                }
                q = stop;
            }
            if (clear < next) { memset(g_alias + (clear << 12), 0, (next - clear) << 12); ALIAS_ZEROED((next - clear) << 12); }
        }
        p = next;
    }
    for (uint64_t h = off / pg, last = (off + size - 1) / pg; h <= last; ++h)
        g_alias_exposed[h >> 6] |= UINT64_C(1) << (h & 63);
}
static int memory_contains(uint64_t base, uint64_t capacity, uint64_t addr, uint64_t size) {
    return addr >= base && size <= capacity && addr - base <= capacity - size;
}
// MapMemory / UnmapMemory argument checks as the kernel makes them: 4 KiB alignment (InvalidAddress 0xCC01), nonzero aligned size
// (InvalidSize 0xCA01), no wrap (InvalidCurrentMemory 0xD401), destination inside the stack region (InvalidMemoryRegion 0xDC01)
static uint32_t map_arguments(uint64_t dst, uint64_t src, uint64_t size) {
    if ((dst | src) & 0xfff) return 0xCC01;
    if (!size || (size & 0xfff)) return 0xCA01;
    if (size > UINT64_MAX - src || size > UINT64_MAX - dst) return 0xD401;
    return memory_contains((uintptr_t)g_stack, g_stack_cap, dst, size) ? 0 : 0xDC01;
}
static int map_source_busy(uint64_t addr, uint64_t size) {   // g_map_lock held: the range is (part of) a source already lent to MapMemory
    for (int i = 0; i < g_nmap; ++i)
        if (addr < g_map[i].src + g_map[i].size && g_map[i].src < addr + size) return 1;
    return 0;
}
// A borrowed source (MapMemory) reads as Locked with no permission (Horizon: IsBorrowed, the range is inaccessible while mapped)
static void map_source_query(uint64_t addr, uint64_t *base, uint64_t *size, uint32_t *attr, uint64_t *perm) {
    uint64_t lo = *base, remaining = *size;
    for (int i = 0; i < g_nmap; ++i) {
        uint64_t src = g_map[i].src, end = src + g_map[i].size;
        uint64_t lower = lo, upper = remaining;
        if (addr >= src && addr < end) {
            if (src > lower) lower = src;
            if (end - lo < upper) upper = end - lo;
            *attr = 1; *perm = 0;
        } else if (end <= addr && end > lower) lower = end;
        else if (src > addr && src - lo < upper) upper = src - lo;
        remaining = upper - (lower - lo); lo = lower;
    }
    *base = lo; *size = remaining;
}
// Module segments as the loader maps them: .text r-x (Code), .rodata r-- (Code), .data/.bss rw- (CodeData), the rewriter's patch
// area r-x; the loader's key page inside the data segment is read-only
static void module_readonly_run(uint64_t off, uint64_t start, uint64_t end, uint64_t *lo, uint64_t *hi, uint64_t *perm) {
    if (start >= end) return;
    if (off < start) { if (start < *hi) *hi = start; }
    else if (off >= end) { if (end > *lo) *lo = end; }
    else { if (start > *lo) *lo = start; if (end < *hi) *hi = end; *perm &= ~UINT64_C(2); }
}
static void module_query(const module_t *mm, uint64_t addr, uint64_t *base, uint64_t *size, uint64_t *state, uint64_t *perm) {
    uint64_t off = addr - (uint64_t)mm->base, mb = (uint64_t)mm->base;
    uint64_t ro = mm->ro_off ? mm->ro_off : mm->text_end, da = mm->data_off ? mm->data_off : ro, pa = mm->patch_off && (int64_t)mm->patch_off > 0 ? mm->patch_off : mm->size;   // [ETERNAL] < 0: patch area in front of the image
    if (off < ro)      { *base = mb;      *size = ro;            *state = 3/*Code*/;     *perm = 5; }
    else if (off < da) { *base = mb + ro; *size = da - ro;       *state = 3/*Code*/;     *perm = 1; }
    else if (off < pa) { *base = mb + da; *size = pa - da;       *state = 4/*CodeData*/; *perm = 3; }
    else               { *base = mb + pa; *size = mm->size - pa; *state = 4/*CodeData*/; *perm = 5; }
    if (*state == 4 && *perm == 3 && mm->key_page_size) {
        uint64_t lo = *base - mb, hi = lo + *size;
        module_readonly_run(off, mm->key_page_off, mm->key_page_off + mm->key_page_size, &lo, &hi, perm);
        *base = mb + lo; *size = hi - lo;
    }
}
#endif

int svc_thread(int num, uint64_t *regs);   // hle_thread.c：线程与同步类 | hle_thread.c: thread and synchronization kind

static uint64_t svc_dispatch_body(int num, uint64_t *regs, uint64_t orig_addr);
// [6.1 3.12] DM_SVC_CENSUS=1 (hle_svc_census.h): every SVC counted by number before it runs (ExitThread never returns) and timed after
uint64_t svc_dispatch(int num, uint64_t *regs, uint64_t orig_addr) {
    if (!dm_sc_enabled()) return svc_dispatch_body(num, regs, orig_addr);
    dm_sc_shard *sh = dm_sc_me(); const int i = num & 0xff;
    atomic_fetch_add_explicit(&sh->svc_n[i], 1, memory_order_relaxed);
    if (num == 0x0B && (int64_t)regs[0] <= 0) atomic_fetch_add_explicit(&sh->k[SC_YIELD], 1, memory_order_relaxed);
    const uint64_t t0 = now_ns(), r = svc_dispatch_body(num, regs, orig_addr);
    atomic_fetch_add_explicit(&sh->svc_ns[i], now_ns() - t0, memory_order_relaxed);
    return r;
}
// [6.2 3.12] DM_NATIVE_SVC (hle_nsvc.c dm_svc_direct, which counts it itself): the same handler, entered from an SDK wrapper without the gate
uint64_t svc_dispatch_direct(int num, uint64_t *regs);
uint64_t svc_dispatch_direct(int num, uint64_t *regs) { return svc_dispatch_body(num, regs, 0); }
static uint64_t svc_dispatch_body(int num, uint64_t *regs, uint64_t orig_addr) {
    { void hlecount_svc(int); hlecount_svc(num); }   // DM_HLECOUNT：svc 按号计数 | DM_HLECOUNT: svc counts by number
    mem_init();
    if (svc_thread(num, regs)) return regs[0];
    { uint64_t svc_host_call(int, uint64_t *); if (num >= 0x80 && svc_host_call(num, regs)) return regs[0]; }   // 0x80 起：剪口约定的宿主调用（hle_tact.c） | from 0x80: host calls by cut convention (hle_tact.c)
    switch (num) {
    case 0x01: {  // SetHeapSize(out_addr*, size)  → x1 = heap base
        size_t size = regs[1];
#ifdef DM_GAME_DOOM
        // Beyond the heap region: ResultOutOfMemory (0xD001) as KPageTable::SetHeapSize returns, which the SDK's SetMemoryHeapSize turns into
        // os::ResultOutOfMemory; InvalidCurrentMemory made the SDK abort (nxnative memory.md). Shrinking over a range lent to MapMemory: 0xD401
        if (size > g_heap_cap) { LOG("SetHeapSize OOM: req %#zx > cap %#zx", size, g_heap_cap); regs[0] = 0xD001; return 0; }
        { pthread_mutex_lock(&g_map_lock); int busy = size < g_heap_cur && map_source_busy((uintptr_t)g_heap + size, g_heap_cur - size); pthread_mutex_unlock(&g_map_lock);
          if (busy) { regs[0] = 0xD401; return 0; } }
#else
        if (size > g_heap_cap) { LOG("SetHeapSize OOM: req %#zx > cap %#zx", size, g_heap_cap); regs[0] = 0xD401; return 0; }
#endif
        if (size + image_bytes() > app_pool()) { g_heap_rejects++; regs[0] = 0x10801; return 0; }   // 超出应用内存池：ResultLimitReached。游戏启动时按 2 MB 递减重试直到放得下（main+0x1b66184） | exceeds the application memory pool: ResultLimitReached. At startup the game retries in 2 MB decrements until it fits (main+0x1b66184)
        int rc = 0, err = 0;
        if (size > g_heap_cur) rc = mprotect(g_heap + g_heap_cur, size - g_heap_cur, PROT_READ | PROT_WRITE);
        else if (size < g_heap_cur) rc = mprotect(g_heap + size, g_heap_cur - size, PROT_NONE);
        if (rc) err = errno;
        if (g_flag.svc) LOG("SetHeapSize %#zx -> base %p mprotect=%d errno=%d", size, g_heap, rc, err);
        if (rc) {
            // [ETERNAL] The size is published only after the protection change: a failed grow left the new pages inaccessible
            // (the game would fault on memory it was told it has), a failed shrink may have closed part of a range the game still
            // owns. Undo what may have changed (mprotect can stop part way) and keep the old size; ResultOutOfMemory (0xD001) is
            // what KPageTable::SetHeapSize returns when it cannot commit, and the game's startup already retries smaller sizes.
            int undo = size > g_heap_cur ? mprotect(g_heap + g_heap_cur, size - g_heap_cur, PROT_NONE) : mprotect(g_heap + size, g_heap_cur - size, PROT_READ | PROT_WRITE);
            static _Atomic int told; if (atomic_fetch_add(&told, 1) < 8)
                LOG("【红】SetHeapSize %#zx (current %#zx): mprotect failed errno %d (%s); size kept, 0xD001 returned (undo %s errno %d)", size, g_heap_cur, err, strerror(err), undo ? "FAILED" : "ok", undo ? errno : 0);
            if (undo && size < g_heap_cur) die("SetHeapSize: shrink to %#zx failed (errno %d) and the heap could not be reopened (errno %d)", size, err, errno);
            regs[0] = 0xD001; return 0;
        }
        { static int said; if (!said && size) { said = 1; LOG("SetHeapSize：首次设堆成功 %zu MB（应用内存池 %llu MB − 映像 %zu MB；此前被拒 %d 次）", size >> 20, (unsigned long long)(app_pool() >> 20), image_bytes() >> 20, g_heap_rejects); } }
        g_heap_cur = size;
        regs[0] = 0; regs[1] = (uint64_t)g_heap; return 0;
    }
#ifdef DM_GAME_DOOM
    case 0x02: case 0x03: {   // SetMemoryPermission / SetMemoryAttribute: bookkeeping only, but a range lent to MapMemory cannot be changed (0xD401)
        uint64_t addr = regs[0], size = regs[1];
        pthread_mutex_lock(&g_map_lock);
        int busy = size > UINT64_MAX - addr || (size && map_source_busy(addr, size));
        pthread_mutex_unlock(&g_map_lock);
        {   // [ETERNAL] neither permission nor attribute is applied on the host: the first calls are logged, so a game that relies on
            // either (e.g. a heap range made read-only, or uncached) shows up in the log instead of silently getting success
            static _Atomic int told[2]; module_t *mm = module_of((void *)(uintptr_t)addr);
            const char *where = (uint8_t *)(uintptr_t)addr >= g_heap && (uint8_t *)(uintptr_t)addr < g_heap + g_heap_cur ? "heap" : mm ? mm->name
                              : addr >= (uintptr_t)g_alias && addr < (uintptr_t)g_alias + g_alias_cap ? "alias region" : "other";
            if (atomic_fetch_add(&told[num - 2], 1) < 16)
                LOG("[mem] %s %#llx+%#llx (%s) %s %#llx/%#llx -> %s, not applied on the host", num == 2 ? "SetMemoryPermission" : "SetMemoryAttribute",
                    (unsigned long long)addr, (unsigned long long)size, where, num == 2 ? "perm" : "mask/attr", (unsigned long long)regs[2], (unsigned long long)(num == 2 ? 0 : regs[3]), busy ? "0xD401" : "success");
        }
        regs[0] = busy ? 0xD401 : 0; return 0;
    }
    case 0x04: {  // MapMemory(dst, src, size): the SDK moves a thread's stack into the stack region
        uint64_t dst = regs[0], src = regs[1], size = regs[2];
        uint32_t result = map_arguments(dst, src, size);
        if (result) { LOG("[RED] MapMemory refused (%#x): %#llx <- %#llx +%#llx", result, (unsigned long long)dst, (unsigned long long)src, (unsigned long long)size); regs[0] = result; return 0; }
        pthread_mutex_lock(&g_map_lock);
        // The source is not checked for guest backing (nxnative's map_source_backed): host-spawned guest threads (hle_guestthread.c)
        // lend host-allocated stacks
        if (map_find(dst, size) || map_source_busy(src, size)) result = 0xD401;
        else if (g_nmap == MAX_MAP) result = 0xCE01;
        if (result) { pthread_mutex_unlock(&g_map_lock); LOG("[RED] MapMemory refused (%#x): %#llx <- %#llx +%#llx", result, (unsigned long long)dst, (unsigned long long)src, (unsigned long long)size); regs[0] = result; return 0; }
        uint64_t mask = (uint64_t)getpagesize() - 1;   // host page (4 KiB or 16 KiB on Android): the extra bytes opened are unused pages of the same region
        uint64_t lo = dst & ~mask, hi = (dst + size + mask) & ~mask;
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) die("MapMemory mprotect errno=%d", errno);
        dm_hostwrite_log(dst, size, 5);
        memcpy((void *)dst, (void *)src, size);   // move semantics: the source is inaccessible while mapped (QueryMemory reports it Locked)
        map_add_l(dst, size, src, 0x0B /*MappedMemory*/);
        pthread_mutex_unlock(&g_map_lock);
        if (g_flag.svc) LOG("MapMemory %#llx <- %#llx +%#llx", (unsigned long long)dst, (unsigned long long)src, (unsigned long long)size);
        regs[0] = 0; return 0;
    }
    case 0x05: {  // UnmapMemory(dst, src, size): contents move back to the source
        uint64_t dst = regs[0], src = regs[1], size = regs[2];
        uint32_t result = map_arguments(dst, src, size);
        if (result) { regs[0] = result; return 0; }
        pthread_mutex_lock(&g_map_lock);
        int k = map_find(dst, size);
        if (!k || g_map[k - 1].base != dst || g_map[k - 1].size != size || g_map[k - 1].src != src) {
            pthread_mutex_unlock(&g_map_lock); LOG("UnmapMemory does not match a mapping %#llx+%#llx", (unsigned long long)dst, (unsigned long long)size); regs[0] = 0xD401; return 0; }
        dm_hostwrite_log(src, size, 6);
        memcpy((void *)src, (void *)dst, size);
        map_del_l(k - 1);
        pthread_mutex_unlock(&g_map_lock);
        regs[0] = 0; return 0;
    }
    case 0x06: {  // QueryMemory(MemoryInfo* out, PageInfo* pout, addr) → x1 = pageinfo
        uint64_t mi = regs[0], addr = regs[2];
        uint8_t *a = (uint8_t *)addr;
        uint64_t base, size, state, perm; uint32_t attr = 0;
        int k; module_t *mm;
        pthread_mutex_lock(&g_map_lock);
        uint64_t ab = (uintptr_t)g_alias, ae = ab + g_alias_cap, rb = 0, rn = 0;
        int mapped = 0, in_alias = addr >= ab && addr < ae;
        if (in_alias) alias_query(addr, &rb, &rn, &mapped);
        if (a >= g_heap && a < g_heap + g_heap_cur) { base = (uint64_t)g_heap; size = g_heap_cur; state = 5/*Heap*/; perm = 3; }
        else if ((k = map_find(addr, 1))) { base = g_map[k-1].base; size = g_map[k-1].size; state = g_map[k-1].state; perm = 3; }
        else if (in_alias && mapped) { base = rb; size = rn; state = 5; perm = 3; }
        else if (a >= g_as && a < g_as + g_reserve) {   // free: up to the adjacent mapping / mapped alias run / heap boundary
            uint64_t lo = (uint64_t)g_as, hi = (uint64_t)g_as + g_reserve;
            if (a >= g_heap) lo = (uint64_t)g_heap + g_heap_cur;
            else if (hi > (uint64_t)g_heap) hi = (uint64_t)g_heap;
            if (in_alias) {
                if (rb > ab && rb > lo) lo = rb;
                if (rb + rn < ae && rb + rn < hi) hi = rb + rn;
            } else if (addr < ab) {
                alias_query(ab, &rb, &rn, &mapped);
                uint64_t edge = mapped ? ab : rb + rn;
                if ((mapped || edge < ae) && edge < hi) hi = edge;
            } else {
                alias_query(ae - 1, &rb, &rn, &mapped);
                uint64_t edge = mapped ? ae : rb;
                if ((mapped || edge > ab) && edge > lo) lo = edge;
            }
            for (int i = 0; i < g_nmap; i++) {
                uint64_t e = g_map[i].base + g_map[i].size;
                if (e <= addr && e > lo) lo = e;
                if (g_map[i].base > addr && g_map[i].base < hi) hi = g_map[i].base;
            }
            base = lo; size = hi - lo; state = 0; perm = 0; }
        else if ((mm = module_of(a)) && a >= mm->base) module_query(mm, addr, &base, &size, &state, &perm);
        else {
            uint64_t top = (uint64_t)pthread_get_stackaddr_np(pthread_self()), ssz = pthread_get_stacksize_np(pthread_self());
            if (addr < top && addr >= top - ssz) { base = top - ssz; size = ssz; state = 0xB/*Stack*/; perm = 3; }
            else { base = addr & ~0xFFFull; size = 0x1000; state = 0/*Free*/; perm = 0; } }
        map_source_query(addr, &base, &size, &attr, &perm);
        pthread_mutex_unlock(&g_map_lock);
        if (mi) {
            struct { uint64_t base, size; uint32_t state, attr, perm, ipc, device, reserved; } out = {base, size, (uint32_t)state, attr, (uint32_t)perm, 0, 0, 0};
            _Static_assert(sizeof out == 40, "MemoryInfo ABI size");
            memcpy((void *)(uintptr_t)mi, &out, sizeof out);
        }
        regs[0] = 0; regs[1] = 0; return 0;
    }
    case 0x2C: case 0x2D: {  // MapPhysicalMemory / UnmapPhysicalMemory(addr, size): alias region only, tracked per 4 KiB page
        uintptr_t a = regs[0]; size_t size = regs[1];
        if (!size || ((a | size) & 0xfff) || !memory_contains((uintptr_t)g_alias, g_alias_cap, a, size)) {
            LOG("SVC %#x outside the alias region %p+%#zx", num, (void *)a, size); regs[0] = 0xD401; return 0; }
        pthread_mutex_lock(&g_map_lock);
        if (num == 0x2D && map_source_busy(a, size)) { pthread_mutex_unlock(&g_map_lock); regs[0] = 0xD401; return 0; }
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] Horizon refuses to unmap pages a device still maps (InvalidCurrentMemory): a live NVN physical pool's pages are
        // on a memfd that virtual pools alias, and dropping or detaching them under it would lose its contents.
        { extern int dm_nvn_phys_live(const void *p, size_t n);
          if (num == 0x2D && dm_nvn_phys_live((const void *)a, size)) { pthread_mutex_unlock(&g_map_lock);
              static _Atomic unsigned told; if (atomic_fetch_add(&told, 1) < 16) LOG("[mem] UnmapPhysicalMemory %p+%#zx overlaps a live NVN physical pool: refused (0xD401), as Horizon does", (void *)a, size);
              regs[0] = 0xD401; return 0; } }
#endif
        uint64_t off = a - (uintptr_t)g_alias;
        int64_t need = alias_unmapped(off, size) * 4096;
        uintptr_t pg = (uintptr_t)getpagesize(), lo = a, hi = a + size, mlo = lo & ~(pg - 1), mhi = (hi + pg - 1) & ~(pg - 1);
        int commit = num == 0x2C;
        int64_t changed = commit ? need : (int64_t)size - need;
        if (!commit) {   // a host page shared with a still-mapped neighbour stays open
            if ((lo - mlo) / 4096 != (uint64_t)alias_unmapped(mlo - (uintptr_t)g_alias, lo - mlo)) mlo += pg;
            if ((mhi - hi) / 4096 != (uint64_t)alias_unmapped(hi - (uintptr_t)g_alias, mhi - hi)) mhi -= pg;
        }
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] The graphics write trackers (nvn_dirty, xbg_wtrack) keep pool pages read-only to notice CPU writes; the remap below
        // (fresh pages on Unmap, PROT_READ|PROT_WRITE on Map) changes the pages behind their back: a page they still think read-only is
        // writable afterwards, so the game's new contents (the lobby's textures after a level) were never seen and the GPU kept the
        // old ones (black lobby with white text, 30.10). On Horizon the GPU sees the same physical pages, so tell the trackers first:
        // they open the pages and mark them written. DM_ALIAS_PREP=1 enables it (31.10: with it the level went black, HUD only - not right yet).
        // DM_ALIAS_PREP=2: only after a Map, once the pages are live (opened and zeroed): mark them written (the trackers' state then
        // matches the writable pages and contents are re-read); Unmapped pages are unreachable anyway.
        static int prep = -1; if (prep < 0) { const char *e = getenv("DM_ALIAS_PREP"); prep = e ? atoi(e) : 0; }   /* default OFF: =1 on 31.10 turned the level black (HUD only) */
        if (prep == 1 && changed && mhi > mlo) dm_guest_write_prepare((void *)mlo, mhi - mlo);
        const int kept = changed && mhi > mlo ? alias_keep(commit, mlo, mhi) : 0;   // [6.5] DM_ALIAS_KEEP_MB: an Unmap kept resident skips the remap
        const uint64_t rt0 = now_ns();
#else
        const int kept = 0;
#endif
        if (changed && mhi > mlo && !kept) {
#ifdef DM_GAME_ETERNAL
            // [ETERNAL] Unmap: a fresh private anonymous mapping instead of PROT_NONE + MADV_FREE. MADV_FREE keeps the old bytes until the
            // kernel reclaims them (and a page that once held a physical NVN pool stays a MAP_SHARED memfd mapping, where neither
            // advice zeroes it), so every MapPhysicalMemory of reused pages ran memset: 13% of the game's main thread on the phone, the
            // VAMM unmapping and mapping per frame. Fresh pages read as zero by themselves; their host pages are no longer "exposed".
            // Pages an NVN physical pool put on a memfd (virtual pools alias them) keep that shared mapping: MADV_REMOVE punches the
            // memfd pages out (zero in every view) and PROT_NONE closes them. DM_ALIAS_FRESH=0 restores PROT_NONE + MADV_FREE + memset.
            static int fresh = -1; if (fresh < 0) { const char *e = getenv("DM_ALIAS_FRESH"); fresh = !e || atoi(e) != 0; }
            if (!commit && fresh) {
                uintptr_t h = (mlo - (uintptr_t)g_alias) / pg, e = (mhi - (uintptr_t)g_alias) / pg;
                static _Atomic unsigned fallbacks;
                while (h < e) {
                    int sh = (g_alias_shared[h >> 6] >> (h & 63)) & 1; uintptr_t k = h + 1;
                    while (k < e && (int)((g_alias_shared[k >> 6] >> (k & 63)) & 1) == sh) ++k;
                    void *p = g_alias + h * pg; size_t n = (k - h) * pg;
                    // [ETERNAL] audit 30.10: a once-shared page (its pool is gone: live pools were refused above) is detached too. The old
                    // MADV_REMOVE zeroed it in every view and the next Map reopened the SAME memfd page, so fresh guest memory (the job
                    // system's records) stayed shared with a virtual pool's view that host writebacks write into
                    (void)sh;
                    int ok = mmap(p, n, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == p;
                    if (ok) for (uintptr_t q = h; q < k; ++q) { g_alias_exposed[q >> 6] &= ~(UINT64_C(1) << (q & 63)); g_alias_shared[q >> 6] &= ~(UINT64_C(1) << (q & 63)); }
                    else {   // keep the old contract: closed, contents dropped lazily, zeroed by the next MapPhysicalMemory
                        if (atomic_fetch_add(&fallbacks, 1) < 8) LOG("[mem] alias unmap %p+%#zx (%s): errno %d, PROT_NONE + MADV_FREE", p, n, sh ? "shared" : "private", errno);
                        if (mprotect(p, n, PROT_NONE)) die("SVC %#x mprotect %p+%#zx errno=%d", num, p, n, errno);
                        (void)madvise(p, n, MADV_FREE);
                    }
                    h = k;
                }
            } else
#endif
            {
#ifdef DM_GAME_ETERNAL
            alias_detach_shared(mlo, mhi, commit ? PROT_READ | PROT_WRITE : PROT_NONE);   // no live pool here (refused above): a left-over memfd page is detached
#endif
            if (mprotect((void *)mlo, mhi - mlo, commit ? PROT_READ | PROT_WRITE : PROT_NONE)) die("SVC %#x mprotect %p+%#zx errno=%d", num, (void *)a, size, errno);
            if (!commit) (void)madvise((void *)mlo, mhi - mlo, MADV_FREE);
            }
        }
#ifdef DM_GAME_ETERNAL
        const uint64_t rns = now_ns() - rt0;
#endif
        if (commit && changed) { dm_hostwrite_log(a, size, 7); alias_initialize(off, size); }   // newly committed pages read as zero, as on Horizon
#ifdef DM_GAME_ETERNAL
        alias_stat(commit, size, changed, now_ns() - rt0 - rns, rns);   // [6.5] the "[mem] alias" line
#endif
#ifdef DM_GAME_ETERNAL
        if (prep == 2 && commit && changed && mhi > mlo) dm_guest_write_prepare((void *)mlo, mhi - mlo);
#endif
#ifdef DM_GAME_ETERNAL
        if (g_alias_track_reset && commit && changed && mhi > mlo) alias_track_reset(off, size, g_alias_track_reset == 1);   // after the remap and the zeroing, before the bitmap update
#endif
        if (g_flag.svc) LOG("%sPhysicalMemory %p+%#zx", commit ? "Map" : "Unmap", (void *)a, size);
        alias_ring_add(a, size, commit);
        { int64_t d = alias_pages(off, size, commit) * 4096, before = atomic_fetch_add(&g_alias_mapped, d), after = before + d;
          pthread_mutex_unlock(&g_map_lock);
          if (before >> 28 != after >> 28) LOG("[mem] alias region mapped %.2f GB (alias region %.2f GB)", after / 1073741824.0, g_alias_cap / 1073741824.0); }
        regs[0] = 0; return 0;
    }
#else
    case 0x02: regs[0] = 0; return 0;   // SetMemoryPermission
    case 0x03: regs[0] = 0; return 0;   // SetMemoryAttribute
    case 0x04: {  // MapMemory(dst, src, size)：SDK 建线程时把堆上的栈搬进栈区 | MapMemory(dst, src, size): when creating a thread the SDK moves the stack on the heap into the stack region
        uint64_t dst = regs[0], src = regs[1], size = regs[2];
        if ((uint8_t *)dst < g_stack || (uint8_t *)dst + size > g_stack + g_stack_cap || map_find(dst, size)) {
            LOG("MapMemory 目标非法或已占用 %#llx+%#llx", dst, size); regs[0] = 0xDC01; return 0; }
        // 苹果页 16K、Horizon 页 4K：可访问区扩到 16K 边界（多放开的是同区未用页，不影响语义）
        // Apple pages are 16K, Horizon pages 4K: the accessible region is extended to a 16K boundary (the extra pages opened are unused pages of the same region, semantics unaffected)
        uint64_t lo = dst & ~0x3FFFull, hi = (dst + size + 0x3FFF) & ~0x3FFFull;
        if (mprotect((void *)lo, hi - lo, PROT_READ | PROT_WRITE)) die("MapMemory mprotect errno=%d", errno);
        memcpy((void *)dst, (void *)src, size);   // 搬移语义：映射期间源区不被访问（Horizon 把它设为不可访问） | move semantics: the source region is not accessed while mapped (Horizon makes it inaccessible)
        map_add(dst, size, src, 0x0B /*MappedMemory*/);
        if (g_flag.svc) LOG("MapMemory %#llx <- %#llx +%#llx", dst, src, size);
        regs[0] = 0; return 0;
    }
    case 0x05: {  // UnmapMemory(dst, src, size)：内容搬回源区；16K 页可能与相邻映射共用，不收回权限 | UnmapMemory(dst, src, size): contents are moved back to the source region; a 16K page may be shared with an adjacent mapping, permissions are not revoked
        uint64_t dst = regs[0], src = regs[1], size = regs[2];
        int k = map_find(dst, size);
        if (!k || g_map[k - 1].base != dst || g_map[k - 1].size != size || g_map[k - 1].src != src) {
            LOG("UnmapMemory 与映射不符 %#llx+%#llx", dst, size); regs[0] = 0xD401; return 0; }
        memcpy((void *)src, (void *)dst, size);
        map_del(k - 1);
        regs[0] = 0; return 0;
    }
    case 0x06: {  // QueryMemory(MemoryInfo* out, PageInfo* pout, addr) → x1 = pageinfo
        uint64_t mi = regs[0], addr = regs[2];
        // MemoryInfo: base(0) size(8) state(0x10) attr(0x14) perm(0x18) ...
        uint8_t *a = (uint8_t *)addr;
        uint64_t base, size, state, perm;
        int k;
        if (a >= g_heap && a < g_heap + g_heap_cur) { base=(uint64_t)g_heap; size=g_heap_cur; state=5/*Heap*/; perm=3; }
        else if ((k = map_find(addr, 1))) { base=g_map[k-1].base; size=g_map[k-1].size; state=g_map[k-1].state; perm=3; }
        else if (a >= g_as && a < g_as + g_reserve) {   // 空闲：到相邻映射/堆边界为止 | free: up to the adjacent mapping/heap boundary
            uint64_t lo = (uint64_t)g_as, hi = (uint64_t)g_as + g_reserve;
            if (a >= g_heap) lo = (uint64_t)g_heap + g_heap_cur;
            else if (hi > (uint64_t)g_heap) hi = (uint64_t)g_heap;
            for (int i = 0; i < g_nmap; i++) {
                uint64_t e = g_map[i].base + g_map[i].size;
                if (e <= addr && e > lo) lo = e;
                if (g_map[i].base > addr && g_map[i].base < hi) hi = g_map[i].base;
            }
            base=lo; size=hi-lo; state=0; perm=0; }
        else {
            // 地址落在「当前宿主线程的栈」里：回报整段栈（状态 0xB = 栈）。SDK 初始化主线程记录时拿当时的 sp 查这里，把回报的区间当主线程栈；
            // 之后 nn::os::GetCurrentStackInfo 会断言 sp 仍在那个区间里，不在就中止。原先对客体地址空间之外的地址一律回报「它所在的 4 KiB 页」，
            // 主线程栈于是被记成一页——初始化时的 sp 与后来的 sp 是否同页，取决于宿主栈顶的绝对位置，而它随环境变量 / 启动参数总长移动（换个环境偶发启动即中止）。
            // 暗黑这一版不调 GetCurrentStackInfo（main / subsdk0 没有导入它，SDK 内部也没有调用点；宿主垫 12 档环境变量长度都起得到主菜单），所以没踩到；回报「一页」本身是错的，照改。
            // The address lies in "the current host thread's stack": report the whole stack (state 0xB = stack). When the SDK initializes the main thread record it queries here with the sp at that moment and takes the reported range as the main thread stack;
            // later nn::os::GetCurrentStackInfo asserts that sp is still inside that range and aborts if not. Previously every address outside the guest address space was reported as "the 4 KiB page containing it",
            // so the main thread stack was recorded as one page. Whether the sp at init and a later sp share a page depends on the absolute position of the host stack top, which moves with the total length of environment variables / launch arguments (a different environment occasionally aborts at startup).
            // This Diablo build does not call GetCurrentStackInfo (main / subsdk0 do not import it and the SDK has no internal call site; the host reaches the main menu with 12 different environment padding lengths), so it was never hit; reporting "one page" is wrong in itself, so fix it anyway.
            uint64_t top = (uint64_t)pthread_get_stackaddr_np(pthread_self()), ssz = pthread_get_stacksize_np(pthread_self());
            if (addr < top && addr >= top - ssz) { base = top - ssz; size = ssz; state = 0xB/*Stack*/; perm = 3; }
            else { base=addr & ~0xFFFull; size=0x1000; state=3/*Code*/; perm=5; } }
        if (mi) { uint64_t *m=(uint64_t*)mi; m[0]=base; m[1]=size; ((uint32_t*)mi)[4]=state; ((uint32_t*)mi)[5]=0; ((uint32_t*)mi)[6]=perm; ((uint32_t*)mi)[7]=0; ((uint32_t*)mi)[8]=0; }
        regs[0] = 0; regs[1] = 0; return 0;
    }
    case 0x2C: case 0x2D: {  // MapPhysicalMemory / UnmapPhysicalMemory(addr, size)：只许在 alias 区内（SDK 的 VammManager 用） | MapPhysicalMemory / UnmapPhysicalMemory(addr, size): only allowed inside the alias region (used by the SDK's VammManager)
        uint8_t *a = (uint8_t *)regs[0]; size_t size = regs[1];
        if (a < g_alias || a + size > g_alias + g_alias_cap) { LOG("SVC %#x 越出 alias 区 %p+%#zx", num, a, size); regs[0] = 0xD401; return 0; }
        int rc = num == 0x2C ? mprotect(a, size, PROT_READ | PROT_WRITE)
                             : (madvise(a, size, MADV_FREE), mprotect(a, size, PROT_NONE));
        if (rc) die("SVC %#x mprotect %p+%#zx errno=%d", num, a, size, errno);
        if (g_flag.svc) LOG("%sPhysicalMemory %p+%#zx", num == 0x2C ? "Map" : "Unmap", a, size);
        regs[0] = 0; return 0;
    }
#endif
    case 0x26: {  // Break(reason, ptr, size)：SDK 致命中止 | Break(reason, ptr, size): SDK fatal abort
        uint32_t res = (regs[1] && regs[2] >= 4) ? *(uint32_t *)regs[1] : 0;
        module_t *mm = module_of((void *)regs[30]);
        static int nb;
        LOG("Break#%d reason=%#llx Result=%#x svc 位于 %s+%#llx", ++nb, regs[0], res, mm ? mm->name : "?", orig_addr);
        dm_backtrace(regs[29]);
#ifdef DM_GAME_ETERNAL
        { void dm_nvn_trace_dump(void) __attribute__((weak)); if (nb == 1 && dm_nvn_trace_dump) dm_nvn_trace_dump(); }   // DM_NVN_TRACE: the NVN calls before an abort
#endif
        if (regs[0] & 0x80000000ull) return 0;   // 仅通知，可继续 | notification only, can continue
        _exit(42);
    }
    case 0x1E: guest_clock_read_wait(); regs[0] = 0; regs[1] = dm_guest_tick(); if (dm_ntime_census_on()) dm_ntime_count_svc(); return 0;   // GetSystemTick ([6.3] the same tick as the counter reads)
    case 0x27: {  // OutputDebugString(str, len)
        if (g_flag.dbg) fprintf(stderr, "[guest] %.*s\n", (int)regs[1], (char *)regs[0]);
        regs[0] = 0; return 0;
    }
    case 0x29: {  // GetInfo(out*, id, handle, subid) → x1 = value
        uint64_t id = regs[1], v = 0;
        switch (id) {
        case I_CoreMask: v = 7; break;
        case I_PriorityMask: v = 0; break;
        case I_AliasAddr: v = (uint64_t)g_alias; break;   case I_AliasSize: v = g_alias_cap; break;
        case I_HeapAddr:  v = (uint64_t)g_heap;  break;   case I_HeapSize:  v = g_heap_cap;  break;
        case I_AslrAddr:  v = (uint64_t)g_as;    break;   case I_AslrSize:  v = g_reserve;     break;
        case I_StackAddr: v = (uint64_t)g_stack; break;   case I_StackSize: v = g_stack_cap; break;
        case I_TotalMem: case I_TotalNonSys: v = app_pool(); break;
        case I_UsedMem:  case I_UsedNonSys:  v = g_heap_cur + image_bytes(); break;   // 已用 = 堆 + 映像，与 SetHeapSize 的核对同一口径（原先写死 64 MB）。sdk 的 QueryMemoryInfo（sdk+0x34f4ec）只拿它算「程序占用」那一格； | Used = heap + image, the same accounting as the check in SetHeapSize (it used to be hard-coded to 64 MB). The sdk's QueryMemoryInfo (sdk+0x34f4ec) only uses it to compute the "program usage" field;
                                                 // 「可用总量」那一格直接是池总量，所以游戏启动设堆仍要从整池起按 2 MB 往下减到 池 − 映像（约 34 次被拒）——这是原版在真机上的走法，不是我们的口径错
                                                 // The "total available" field is simply the pool total, so at startup the game still has to step down from the whole pool by 2 MB at a time until pool - image (about 34 refusals) when setting its heap -- this is how the original behaves on the real device, not a mistake in our accounting
#ifdef DM_GAME_DOOM
        // [DOOM] the system resource DOOM's main.npdm declares (META +0x14) is 0: no virtual address memory, as on hardware
        // (the SDK's IsVirtualAddressMemoryEnabled is "total != 0"; nxnative memory.md)
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] Eternal's main.npdm declares 0x800000 (8 MB): the SDK's VammManager is on, and nninitStartup reserves address
        // regions through nn::os::AllocateAddressRegion (MapPhysicalMemory inside the alias region, as D2R does)
        case I_SysResTotal: v = 0x800000; break; case I_SysResUsed: v = 0; break;
#else
        case I_SysResTotal: v = 0; break; case I_SysResUsed: v = 0; break;
#endif
        // FreeThreadCount (Horizon 11+): the application's 96-thread limit less the game's live threads (Atmosphère kern_svc_info.cpp)
        case 24: { int thr_limit_used(void); int u = thr_limit_used(); v = u < 96 ? 96 - u : 0; break; }
#else
        case I_SysResTotal: v = 0x2000000; break; case I_SysResUsed: v = 0x400000; break;
#endif
        case I_DebuggerAttached: v = 0; break;
        case I_RandomEntropy: { uint64_t dm_entropy64(void); v = dm_entropy64(); break; }   // DM_DETCLOCK 开时为确定流（hle_os.c） | a deterministic stream when DM_DETCLOCK is on (hle_os.c)
#ifdef DM_GAME_DOOM
#ifdef DM_GAME_ETERNAL
        case I_ProgramId: v = 0x0100B1A00D8CE000ull; break;   // [ETERNAL] DOOM Eternal program id
#else
        case I_ProgramId: v = 0x0100416004C00000ull; break;   // [DOOM] program id from main.npdm (ACI0)
#endif
#else
        case I_ProgramId: v = 0x0100726014352000ull; break;
#endif
        case I_IsApplication: v = 1; break;
#ifdef DM_GAME_DOOM
        case I_UserExcAddr: { static _Alignas(0x1000) uint8_t ctx[0x1000]; v = (uint64_t)ctx; break; }   // user exception context area (SetDyingMessageRegion writes into it; 0 would be a null write)
#else
        case I_UserExcAddr: v = 0; break;
#endif
        default: v = 0; break;
        }
        regs[0] = 0; regs[1] = v; return 0;
    }
    default:
        if (!g_seen[num & 0xff]) { g_seen[num & 0xff] = 1; LOG("SVC %#x x0=%#llx x1=%#llx x2=%#llx (占位返回成功)", num, regs[0], regs[1], regs[2]); }
        regs[0] = 0; return 0;
    }
}

#ifdef DM_GAME_ETERNAL
#include <libkern/OSCacheControl.h>
#include "hle_etr_defaults.h"   // [defaults 3.12] etr_def_acquire_ms
// [ETERNAL] Guest code patches applied after the modules are mapped (checked against the original instructions; skipped on mismatch).
// 1. The shared-mode worker's job slot (main+0x32b6c70, the Run() of the LoadScreen worker V, docs/ETERNAL_PORT.md "Bink"):
//    while (nn::os::TryWaitEvent(ev at +0x70)) { job = [+0x60]; job([+0x68]); [+0x60] = [+0x68] = 0; }
//    On the Switch the poster clears or re-arms the event before the worker loops again (they share a core); on the host both run at
//    once and the worker can find the event still set with the slot already emptied: blr to 0 (CRASH pc=0 lr=main+0x32b6c90 around
//    menu -> loading, ~1 in 5 boots). The blr goes through a trampoline in the .text tail padding that re-reads an empty slot
//    (the job may still be on its way) and only skips it after ~1M polls: skipping at once lost jobs the poster then waited for
//    (the level stayed black after the load, then hung).
// [ETERNAL] Render-context acquire with a time limit. The render-context acquire (main+0x3291cf0 / +0x32920xx) of a thread that is
// not the shared render thread V asks V to yield (V+0x60) and waits, without a limit, for V to finish its Run (nn::os::WaitEvent on
// V+0x48). The load-screen job (main+0xd44630) flushes its draw list at once (main+0x32912b8 with flush=1 -> +0x32a678c -> acquire)
// from a job worker; when V is itself inside Run waiting for its job list (main+0x3302750), the job waits for V and V for the jobs:
// main stays in idLoadScreen::LevelLoadCompleted() forever ("TELEPORTING", most cold boots on 30.10; Horizon-like core scheduling
// did not avoid it). Both WaitEvent calls become nn::os::TimedWaitEvent with DM_RENDER_ACQUIRE_MS (0 = unpatched, the default since 3.12 - was 2000):
// a normal acquire waits for one V frame as before, the cycle costs one timeout instead of the process. On timeout the caller goes
// on as if V had yielded (the following code clears V+0x60 and marks the context taken); V finishes its Run afterwards.
// [defaults 3.12] unset = 0 (unpatched; hle_etr_defaults.h etr_def_acquire_ms): every run and game since 2.11 had DM_RENDER_ACQUIRE_MS=0, the
// deadlock is gone with DM_RENDER_HANDOFF_FIX (default on), and a timeout went on as if V had yielded. DM_RENDER_ACQUIRE_MS=2000 = the old default.
static void eternal_render_acquire_patch(module_t *m) {
    const long ms = etr_def_acquire_ms(getenv("DM_RENDER_ACQUIRE_MS"));
    if (ms <= 0) { LOG("[patch] render acquire: DM_RENDER_ACQUIRE_MS=0 (the default since 3.12), not patched"); return; }
    uint8_t *b = (uint8_t *)m->base;
    // every WaitEvent of the render-context acquire / yield functions on the render thread's events (V+0x48 Run finished x3, V+0x3c8):
    // 30.10 16:51 the load-screen job waited at +0x3291f00 on V+0x3c8 once the other two had the limit
    enum { NS = 4 }; const uint64_t sites[NS] = {0x3291e7c, 0x3291f00, 0x3292150, 0x3292260}, wait_event = 0x356c980, timed_wait_event = 0x356d920, tramp = 0x356eb40;
    uint32_t *t = (uint32_t *)(b + tramp);
    for (int i = 0; i < NS; i++) { uint32_t want = 0x94000000u | (uint32_t)(((wait_event - sites[i]) >> 2) & 0x3FFFFFF), have = *(uint32_t *)(b + sites[i]);
        if (have != want) { LOG("[patch] render acquire: main+%#llx = %08x (expected bl WaitEvent %08x): not the expected build, not patched", (unsigned long long)sites[i], have, want); return; } }
    for (int i = 0; i < 4; i++) if (t[i]) { LOG("[patch] render acquire: main+%#llx not free, not patched", (unsigned long long)tramp); return; }
    const uint64_t ns = (uint64_t)ms * 1000000ull;
    const uint32_t code[4] = {
        0xD2800001u | (uint32_t)((ns & 0xFFFF) << 5),                  // movz x1, #ns[15:0]
        0xF2A00001u | (uint32_t)(((ns >> 16) & 0xFFFF) << 5),          // movk x1, #ns[31:16], lsl #16
        0xF2C00001u | (uint32_t)(((ns >> 32) & 0xFFFF) << 5),          // movk x1, #ns[47:32], lsl #32
        0x14000000u | (uint32_t)(((timed_wait_event - (tramp + 12)) >> 2) & 0x3FFFFFF),   // b nn::os::TimedWaitEvent (returns to the call site)
    };
    uintptr_t pg = (uintptr_t)getpagesize();
    uint8_t *pages[NS + 1]; for (int i = 0; i < NS; i++) pages[i] = b + sites[i]; pages[NS] = b + tramp;
    for (int i = 0; i < NS + 1; i++) if (mprotect((void *)((uintptr_t)pages[i] & ~(pg - 1)), pg, PROT_READ | PROT_WRITE)) { LOG("[patch] render acquire: mprotect errno %d", errno); return; }
    for (int i = 0; i < 4; i++) t[i] = code[i];
    for (int i = 0; i < NS; i++) *(uint32_t *)(b + sites[i]) = 0x94000000u | (uint32_t)(((tramp - sites[i]) >> 2) & 0x3FFFFFF);   // bl tramp
    for (int i = 0; i < NS + 1; i++) mprotect((void *)((uintptr_t)pages[i] & ~(pg - 1)), pg, PROT_READ | PROT_EXEC);
    for (int i = 0; i < NS; i++) sys_icache_invalidate(b + sites[i], 4);
    sys_icache_invalidate(t, sizeof code);
    LOG("[patch] render acquire: main+%#llx / +%#llx / +%#llx / +%#llx WaitEvent(render thread) -> TimedWaitEvent %ld ms via main+%#llx", (unsigned long long)sites[0], (unsigned long long)sites[1], (unsigned long long)sites[2], (unsigned long long)sites[3], ms, (unsigned long long)tramp);
}
static uint64_t *g_jobslot_skips;
// [ETERNAL] Host writes into guest memory (DM_HOSTWRITE_LOG, default 1): every host-side store over guest bytes that is not the game's own
// (GPU writebacks / buffer copies / uniform updates through xbg invalidate_cpu_range, image writebacks, virtual-pool page copies, zero
// pages, Map / UnmapMemory moves, MapPhysicalMemory zeroing) appends {address, bytes, kind, tick}. The native semaphore reports a count
// that went back to 0 after a release with nobody taking it and prints the host writes over the semaphore since: the 30.10 job-wait
// hangs kept count 0 0.4 ms after Release(1), with native futex semaphores, so something overwrote the guest bytes.
typedef struct { uint64_t a, n, tick; uint32_t kind, tid; } hw_ev_t;
#define HW_N 262144
static hw_ev_t g_hw[HW_N]; static _Atomic uint64_t g_hw_n; static int g_hw_on = -1;
static const char *const hw_kind[] = {"?", "gfx cpu-range (writeback / copy / uniform update)", "image writeback", "virtual-pool page copy", "zero pages", "MapMemory", "UnmapMemory", "MapPhysicalMemory zero"};
void dm_hostwrite_log(uint64_t a, uint64_t n, uint32_t kind) {
    if (g_hw_on < 0) { const char *e = getenv("DM_HOSTWRITE_LOG"); g_hw_on = !(e && *e == '0'); }
    if (!g_hw_on || !n) return;
    hw_ev_t *e = &g_hw[atomic_fetch_add_explicit(&g_hw_n, 1, memory_order_relaxed) & (HW_N - 1)];
    uint64_t t; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
    e->a = a; e->n = n; e->kind = kind; e->tid = (uint32_t)gettid(); e->tick = t;
}
// host writes overlapping [a, a+n) newer than tick0 (0: the last 16 at all), printed with their age
void dm_hostwrite_dump(uint64_t a, uint64_t n, uint64_t tick0) {
    uint64_t cnt = atomic_load(&g_hw_n), lo = cnt > HW_N ? cnt - HW_N : 0, now, frq; int c = 0;
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now)); __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq)); if (!frq) frq = 19200000;
    for (uint64_t k = cnt; k > lo && c < 16; k--) { hw_ev_t *e = &g_hw[(k - 1) & (HW_N - 1)];
        if (e->a >= a + n || e->a + e->n <= a) continue;
        if (tick0 && e->tick < tick0) break;
        c++; LOG("[hostwrite]   -%.3f ms %s %#llx+%#llx (host tid %u)", (double)(now - e->tick) * 1000.0 / (double)frq, e->kind < 8 ? hw_kind[e->kind] : "?", (unsigned long long)e->a, (unsigned long long)e->n, e->tid); }
    if (!c) LOG("[hostwrite]   none recorded over %#llx+%#llx (of %llu host writes)", (unsigned long long)a, (unsigned long long)n, (unsigned long long)cnt);
}
// [ETERNAL] Job-system semaphore trace (DM_JOBTRACE, default 1; 0 = unpatched). Every nn::os::AcquireSemaphore /
// TimedAcquireSemaphore / ReleaseSemaphore call of the job manager (main+0x2d155ac..0x2d17588: job-handle waits, counter waits,
// completions, worker wake-ups) goes through a text-tail trampoline that appends {semaphore, thread pointer, site | x20 << 16,
// CNTVCT} to a host ring (lock-free: ldadd on the ring index, x16 / x17 only, which a bl may clobber anyway) and branches on to
// the SDK function with the caller's lr. The thread dump prints the entries of the semaphores blocked threads wait on: who
// should have woken whom (30.10: the main thread waited 51 s on a job-wait slot nobody released).
#define JT_N 262144
typedef struct { uint64_t sem, tp, lr, arg, tick, fn, x19, x24; } jt_ev_t;   // 64 bytes
static struct { uint64_t idx; uint64_t pad[7]; jt_ev_t ev[JT_N]; } g_jt;   // entries start at +64
const void *dm_jobtrace_ring(uint64_t *entries);   // [dup 3.12] read-only for the job profiler (hle_etr_jobprof.c, DM_ETR_JOBPROF)
const void *dm_jobtrace_ring(uint64_t *entries) { if (entries) *entries = JT_N; return &g_jt; }
// [relmods 3.12, port-common lse-select / APP-04] The trampolines' ring-index take (x16 = &g_jt.idx; out: x17 = the index before the
// increment; x16 / x17 only). LSE: movz x17, #1; ldadd x17, x17, [x16] (2 words, as before). ARMv8.0 cores (Cortex-A53 / A57 / A72 /
// A73: ldadd raises SIGILL): ldr / add / str / sub (4 words). Not atomic there - an LL/SC loop needs a third register these sites do not
// have: two threads can take the same entry (one of the two is lost or mixed) and a late store can set the index back a little; the
// entries stay inside the ring (the readers mask the index), the ring is a diagnostic (hang reports, the job watch's manager search,
// DM_ETR_JOBPROF), and the job watch's queue kicks read the queue words, not the ring. Returns the words written.
static int dm_ring_take(uint32_t *c, int lse) {
    if (lse) { c[0] = 0xD2800031u; c[1] = 0xF8310211u; return 2; }   // movz x17, #1; ldadd x17, x17, [x16]
    c[0] = 0xF9400211u; c[1] = 0x91000631u; c[2] = 0xF9000211u; c[3] = 0xD1000631u;   // ldr x17, [x16]; add x17, x17, #1; str x17, [x16]; sub x17, x17, #1
    return 4;
}
static const char *const jt_names[] = {"Acquire", "TryAcquire", "TimedAcquire", "Release", "Push", "Pop", "Run", "RunPar", "Throw", "RunEnd", "Done", "WaitHold", "WaitDrop", "Hold", "Inner", "?", "?"};   // [jobs2] 14 Inner (hle_etr_jobs2.c)
static uint64_t g_jt_main_base;
// [jobs2 3.12] the trace mode in force (0 = DM_JOBTRACE=0 nothing traced, 1 = everything, 2 = the semaphores only: the hang reports keep who
// woke whom, no per-job hooks; the job census DM_ETR_JOBPROF needs 1)
static int g_jt_mode;
int dm_jobtrace_mode(void) { return g_jt_mode; }
void dm_jobtrace_dump(uint64_t (*want)[2], int nwant) {   // want[i] = {semaphore address, thread handle}
    uint64_t n = __atomic_load_n(&g_jt.idx, __ATOMIC_ACQUIRE); if (!n) return;
    uint64_t lo = n > JT_N ? n - JT_N : 0, last = g_jt.ev[(n - 1) & (JT_N - 1)].tick, frq = 0; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq)); if (!frq) frq = 19200000;
    fprintf(stderr, "[dm] job trace: %llu nn::os semaphore calls from main (caller main+offset, arg = release count / timeout ns, ms before the last)\n", (unsigned long long)n);
    for (int i = 0; i < nwant; i++) { int c = 0;
        for (uint64_t k = n; k > lo && c < 40; k--) { jt_ev_t *e = &g_jt.ev[(k - 1) & (JT_N - 1)]; if (e->sem != want[i][0]) continue;
            if (!c++) fprintf(stderr, "[dm] job trace sem %#llx (thread %#llx waits):\n", (unsigned long long)want[i][0], (unsigned long long)want[i][1]);
            fprintf(stderr, "[dm]   -%.3f ms tp=%#llx %s from main+%#llx arg=%#llx\n", (double)(last - e->tick) * 1000.0 / (double)frq, (unsigned long long)e->tp, jt_names[e->fn & 15], (unsigned long long)(e->lr - g_jt_main_base), (unsigned long long)e->arg); } }
    // [ETERNAL] a thread blocked in the job wait (main+0x2d16138): its job record (x24 - 0x80: +0 header, +8 waiter / dependency word,
    // +0x10 function, +0x18 argument) and every traced call from 20 ms before its Acquire to 200 ms after (who submitted / woke what)
    for (int i = 0; i < nwant; i++) {
        for (uint64_t k = n; k > lo; k--) { jt_ev_t *e = &g_jt.ev[(k - 1) & (JT_N - 1)]; if (e->sem != want[i][0]) continue;
            if (e->fn != 0 || e->lr - g_jt_main_base != 0x2d16138) continue;   // the slot semaphore is shared over time (timed counter waits of other threads): the newest job-wait Acquire on it
            const uint64_t *r = (const uint64_t *)(uintptr_t)(e->x24 - 0x80);
            fprintf(stderr, "[dm] job wait of thread %#llx: manager %#llx record %p: %016llx %016llx fn main+%#llx arg %#llx | %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx\n",
                (unsigned long long)want[i][1], (unsigned long long)e->x19, (const void *)r, (unsigned long long)r[0], (unsigned long long)r[1], (unsigned long long)(r[2] - g_jt_main_base), (unsigned long long)r[3],
                (unsigned long long)r[4], (unsigned long long)r[5], (unsigned long long)r[6], (unsigned long long)r[7], (unsigned long long)r[8], (unsigned long long)r[9], (unsigned long long)r[10], (unsigned long long)r[11], (unsigned long long)r[12], (unsigned long long)r[13], (unsigned long long)r[14], (unsigned long long)r[15]);
            {   // the manager's job queues (6 priorities: +0x100 + p * 8 = tail | head << 24, 22-bit count; slots at + p << 17 + 0x180 + index * 8)
                // and the worker pool (+0xc0180: +0 state = pending priorities 0-5 | searching 6-11 | sleepers per group 12-17 / 18-23 / 24-29,
                // +0x18 / +0x20 / +0x28 group semaphores, +0x38 + p * 8 groups allowed per priority)
                const uint8_t *mg = (const uint8_t *)(uintptr_t)e->x19; const uint64_t *pool = (const uint64_t *)(mg + 0xc0180);
                fprintf(stderr, "[dm] job pool state %016llx | %016llx %016llx %016llx %016llx %016llx | masks %016llx %016llx %016llx %016llx %016llx %016llx\n",
                    (unsigned long long)pool[0], (unsigned long long)pool[1], (unsigned long long)pool[2], (unsigned long long)pool[3], (unsigned long long)pool[4], (unsigned long long)pool[5],
                    (unsigned long long)pool[7], (unsigned long long)pool[8], (unsigned long long)pool[9], (unsigned long long)pool[10], (unsigned long long)pool[11], (unsigned long long)pool[12]);
                for (int q = 0; q < 6; q++) { const uint64_t w = *(const uint64_t *)(mg + 0x100 + q * 8); const uint64_t *sl = (const uint64_t *)(mg + ((uint64_t)q << 17) + 0x180);
                    int cnt = (int)((uint32_t)((uint32_t)w - (uint32_t)(w >> 24)) << 10) >> 10, nz = 0; char buf[512]; int o = 0;
                    for (int k = 0; k < 16384; k++) if (sl[k]) { if (nz < 8 && o < 440) o += snprintf(buf + o, sizeof buf - o, " [%d]=%llx", k, (unsigned long long)sl[k]); nz++; }
                    buf[o] = 0;
                    fprintf(stderr, "[dm] job queue %d: word %016llx (head %llu tail %llu count %d), %d non-empty slots:%s\n", q, (unsigned long long)w,
                        (unsigned long long)((w >> 24) & 0x3fff), (unsigned long long)(w & 0x3fff), cnt, nz, buf); } }
            const uint64_t t0 = e->tick - frq / 50, t1 = e->tick + frq / 5; int c = 0;
            for (uint64_t j = lo; j < n && c < 400; j++) { jt_ev_t *x = &g_jt.ev[j & (JT_N - 1)]; if (x->tick < t0 || x->tick > t1) continue; c++;
                fprintf(stderr, "[dm]   %+.3f ms sem=%#llx tp=%#llx %s from main+%#llx arg=%#llx x19=%#llx x24=%#llx\n", (double)((int64_t)(x->tick - e->tick)) * 1000.0 / (double)frq, (unsigned long long)x->sem, (unsigned long long)x->tp, jt_names[x->fn & 15], (unsigned long long)(x->lr - g_jt_main_base), (unsigned long long)x->arg, (unsigned long long)x->x19, (unsigned long long)x->x24); }
            break; } }
    fprintf(stderr, "[dm] job trace last 32:\n");
    for (uint64_t k = n; k > lo && k + 32 > n; k--) { jt_ev_t *e = &g_jt.ev[(k - 1) & (JT_N - 1)];
        fprintf(stderr, "[dm]   -%.3f ms sem=%#llx tp=%#llx %s from main+%#llx arg=%#llx\n", (double)(last - e->tick) * 1000.0 / (double)frq, (unsigned long long)e->sem, (unsigned long long)e->tp, jt_names[e->fn & 15], (unsigned long long)(e->lr - g_jt_main_base), (unsigned long long)e->arg); }
}
// [ETERNAL] Job queue push / pop trace (in the same ring: fn 4 Push / 5 Pop; sem = the queued value = record index | priority << 18,
// arg = the queue slot address, x19 = the manager, x24 = the priority). The two push functions (main+0x2d138a4 submit,
// main+0x2d150b8) after the slot write (their common `mov w8, #0x180` before the wake) and the worker after taking a value
// (main+0x2d1bfe4 `lsr x8, x2, #0x38`) bl a trampoline in the .text tail that appends the entry and runs the displaced instruction.
// 30.10: main waited on a job that was in no queue and never ran: who took it?
static void eternal_queuetrace_patch(module_t *m) {
    uint8_t *b = (uint8_t *)m->base; const uint64_t tramp0 = 0x356eb60, tsz = 24 * 4;
    enum { NH = 12 };
    // [jobs2 3.12] pre: the displaced word runs FIRST (Run: ldp x8, x0, [x28, #0x10] -> the function at run in the +56 field, read by the job
    // census DM_JOB_PROF); ldfn: the +56 field = [x28 + 0x10] (RunPar: the record's function)
    static const struct { uint64_t site; uint32_t word; int job, slot, mgr, prio, fn, br, pre, ldfn; } h[NH] = {
        {0x2d139d8, 0x52803008u, 22, 24, 19, 20, 4},   // submit: x22 value, x24 slot, x19 manager, x20 priority
        {0x2d151f0, 0x52803008u, 21, 24, 20, 19, 4},   // push:   x21 value, x24 slot, x20 manager, x19 priority
        {0x2d1bfe4, 0xD378FC48u,  2, 20, 19, 22, 5},   // pop:    x2 value,  x20 slot, x19 manager, x22 priority
        // the executor (main+0x2d1ad28, entry 0 of the manager's executor table): its record (x28 = [ctx + 8] + index * 128 - 0x80)
        {0x2d1ad74, 0xA9410388u, 27, 28, 23,  8, 6, 0, 1},      // simple job, before fn(arg): x27 value, x28 record, x23 context, x8 fn (after the ldp)
        {0x2d1adc4, 0x394012D4u,  2, 28, 23, 22, 7, 0, 0, 1},   // header & 3 != 0 (parallel job): x2 value, x28 record, x23 context, [x28 + 0x10] fn
        // after fn returned (ldaxr x9, [x28] of the completion): x28 must still be the record Run logged; if not, a callee-saved
        // register was clobbered and the executor completes some other memory (main's record never completes)
        {0x2d1ad7c, 0xC85FFF89u, 27, 28, 23, 22, 9},
        // the record header CASes, each right AFTER the successful store-exclusive (sem = old header, arg = record, x19 = new header,
        // x24 = value / handle): the executor's completion (-0x4000), the waiter taking its hold (+0x4000) and dropping it (-0x4000)
        {0x2d1ad8c, 0xF2722D3Fu,  9, 28,  8, 27, 10},  // Done:     tst x9, #0x3ffc000   (x9 old, x8 new, x28 record, x27 value)
        {0x2d16074, 0xF9406AA8u,  9,  8,  9, 20, 11},  // WaitHold: ldr x8, [x21, #0xd0] (x9 new = old + 0x4000, x8 record, x20 handle)
        {0x2d16114, 0xF2722D5Fu, 10,  9,  8, 20, 12},  // WaitDrop: tst x10, #0x3ffc000  (x10 old, x8 new, x9 record, x20 handle)
        // Hold (fn 13): a dependency took a hold on a record (sem = the held record, arg = the other record: its predecessor / the
        // child it waits for, lr = the CALLER: reached by b, not bl, so x30 still holds the return address of the job-manager call)
        {0x2d12d3c, 0x52B00008u,  8,  1, 19, 20, 13, 1},  // vfunc 0x28 (B depends on A): x8 = B held, x1 = A
        {0x2d12e40, 0x52010142u, 11,  9, 19, 20, 13, 1},  // vfunc 0x40: x11 = the thread's current job held, x9 = child
        {0x2d12ee8, 0x52010122u, 10,  8, 19, 20, 13, 1},  // vfunc 0x48: x10 = the thread's current job held, x8 = child
    };
    for (int i = 0; i < NH; i++) if (*(uint32_t *)(b + h[i].site) != h[i].word) { LOG("[patch] queue trace: main+%#llx = %08x, not the expected build", (unsigned long long)h[i].site, *(uint32_t *)(b + h[i].site)); return; }
    for (uint64_t k = 0; k < NH * tsz / 4; k++) if (((uint32_t *)(b + tramp0))[k]) { LOG("[patch] queue trace: main+%#llx not free", (unsigned long long)tramp0); return; }
    if (tramp0 + NH * tsz > 0x356f000) return;
    const int lse = dm_cpu_lse();   // [relmods 3.12, APP-04] a hook is 16 words + the take (2 / 4) + its +56 field (1 / 2): at most 22 before the literal
    for (int i = 0; i < NH; i++) if (16 + (lse ? 2 : 4) + (h[i].ldfn ? 2 : 1) > 22) { LOG("[patch] queue trace: hook %d does not fit its trampoline: not patched", i); return; }
    uintptr_t pg = (uintptr_t)getpagesize(); const uint64_t ring = (uint64_t)(uintptr_t)&g_jt;
    for (int i = 0; i < NH; i++) mprotect((void *)((uintptr_t)(b + h[i].site) & ~(pg - 1)), pg, PROT_READ | PROT_WRITE);
    for (uintptr_t a = (uintptr_t)(b + tramp0) & ~(pg - 1); a < (uintptr_t)(b + tramp0 + NH * tsz); a += pg) mprotect((void *)a, pg, PROT_READ | PROT_WRITE);
#define STR16(t, off) (0xF9000000u | ((uint32_t)((off) / 8) << 10) | (16u << 5) | (uint32_t)(t))
    for (int i = 0; i < NH; i++) {
        const uint64_t t = tramp0 + (uint64_t)i * tsz; uint32_t *c = (uint32_t *)(b + t); int k = 0;
        if (h[i].pre) c[k++] = h[i].word;        // [jobs2] the displaced instruction first (its result is stored below)
        c[k] = 0x58000000u | ((uint32_t)(22 - k) << 5) | 16; k++;   // ldr x16, ring    (c[22])
        k += dm_ring_take(c + k, lse);           // x17 = the old index: ldadd, or ldr / add / str / sub (APP-04; at most 22 words then)
        c[k++] = 0x92404631u;                    // and x17, x17, #0x3ffff
        c[k++] = 0x91010210u;                    // add x16, x16, #64
        c[k++] = 0x8B111A10u;                    // add x16, x16, x17, lsl #6
        c[k++] = STR16(h[i].job, 0);             // value
        c[k++] = 0xD53BD051u;                    // mrs x17, tpidr_el0
        c[k++] = STR16(17, 8);
        c[k++] = STR16(30, 16);                  // lr = site + 4
        c[k++] = STR16(h[i].slot, 24);
        c[k++] = 0xD53BE051u;                    // mrs x17, cntvct_el0
        c[k++] = STR16(17, 32);
        c[k++] = 0xD2800011u | ((uint32_t)h[i].fn << 5);   // movz x17, #fn
        c[k++] = STR16(17, 40);
        c[k++] = STR16(h[i].mgr, 48);
        if (h[i].ldfn) { c[k++] = 0xF9400B91u; c[k++] = STR16(17, 56); }   // [jobs2] ldr x17, [x28, #0x10] (the record's function)
        else c[k++] = STR16(h[i].prio, 56);
        if (!h[i].pre) c[k++] = h[i].word;       // the displaced instruction
        c[k] = h[i].br ? 0x14000000u | (uint32_t)(((h[i].site + 4 - (t + (uint64_t)k * 4)) >> 2) & 0x3FFFFFF)   // b back (x30 untouched)
                       : 0xD65F03C0u;                     // ret
        for (k++; k < 22; k++) c[k] = 0xD503201Fu;
        c[22] = (uint32_t)ring; c[23] = (uint32_t)(ring >> 32);
        *(uint32_t *)(b + h[i].site) = (h[i].br ? 0x14000000u : 0x94000000u) | (uint32_t)(((t - h[i].site) >> 2) & 0x3FFFFFF);   // b / bl tramp (bl: x30 is saved by these functions)
    }
#undef STR16
    for (int i = 0; i < NH; i++) { mprotect((void *)((uintptr_t)(b + h[i].site) & ~(pg - 1)), pg, PROT_READ | PROT_EXEC); sys_icache_invalidate(b + h[i].site, 4); }
    for (uintptr_t a = (uintptr_t)(b + tramp0) & ~(pg - 1); a < (uintptr_t)(b + tramp0 + NH * tsz); a += pg) mprotect((void *)a, pg, PROT_READ | PROT_EXEC);
    sys_icache_invalidate(b + tramp0, NH * tsz);
    LOG("[patch] queue trace: job pushes (main+0x2d139d8 / +0x2d151f0) and pops (main+0x2d1bfe4) traced via main+%#llx", (unsigned long long)tramp0);
}
// [ETERNAL] Every nn::os semaphore call of main goes through its PLT stub (adrp x16 / ldr x17 / br x17 over a GOT slot): the GOT slots
// of Acquire / TryAcquire / TimedAcquire / ReleaseSemaphore point to host-made trampolines (x16 / x17 only, which a PLT call may
// clobber anyway) that append {semaphore, thread pointer, caller lr, x1, CNTVCT, function} and jump on to the SDK function.
static void eternal_jobtrace_patch(module_t *m) {
    const char *e = getenv("DM_JOBTRACE"); if (e && *e == '0') { LOG("[patch] job trace: DM_JOBTRACE=0, not patched"); return; }
    uint8_t *b = (uint8_t *)m->base; g_jt_main_base = (uint64_t)(uintptr_t)b;
    g_jt_mode = e && *e == '2' ? 2 : 1;   // [jobs2 3.12] =2: the semaphores only (no per-job push / pop / run hooks below)
    // Acquire, TryAcquire, TimedAcquire, Release, and __cxa_throw (fn 8: x0 = exception, arg = x1 = its type_info): a job that throws
    // is left by the unwinder without its completion (30.10: the frame job main+0xd408a8 ran, never completed, and was on no stack)
    static const uint64_t stubs[5] = {0x356cf50, 0x356dd50, 0x356dd40, 0x356cf60, 0x356c610};
    static const uint32_t fcode[5] = {0, 1, 2, 3, 8};
    uint32_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) { LOG("[patch] job trace: mmap errno %d", errno); return; }
    const int lse = dm_cpu_lse();   // [relmods 3.12, APP-04]
    const uint64_t ring = (uint64_t)(uintptr_t)&g_jt; uintptr_t pg = (uintptr_t)getpagesize(); int done = 0;
    for (int f = 0; f < 5; f++) {
        const uint32_t *st = (const uint32_t *)(b + stubs[f]);
        if ((st[0] & 0x9F00001Fu) != 0x90000010u || (st[1] & 0xFFC003FFu) != 0xF9400211u) { LOG("[patch] job trace: main+%#llx is not adrp x16 / ldr x17 (%08x %08x)", (unsigned long long)stubs[f], st[0], st[1]); continue; }
        int64_t imm = ((int64_t)((st[0] >> 5) & 0x7FFFF) << 2 | ((st[0] >> 29) & 3)) << 12; imm = (imm << 31) >> 31;   // 33-bit signed
        uint64_t *slot = (uint64_t *)((((uintptr_t)st) & ~(uintptr_t)0xFFF) + imm + ((st[1] >> 10) & 0xFFF) * 8);
        uint32_t *c = code + f * 32; int k = 0;
        c[k] = 0x58000000u | ((uint32_t)(24 - k) << 5) | 16; k++;   // ldr x16, ring      (c[24])
        k += dm_ring_take(c + k, lse);           // x17 = the old index (+1 in the ring word): ldadd, or ldr / add / str / sub (APP-04)
        c[k++] = 0x92404631u;                    // and x17, x17, #0x3ffff   (JT_N - 1)
        c[k++] = 0x91010210u;                    // add x16, x16, #64        first entry
        c[k++] = 0x8B111A10u;                    // add x16, x16, x17, lsl #6
        c[k++] = 0xF9000200u;                    // str x0, [x16]
        c[k++] = 0xD53BD051u;                    // mrs x17, tpidr_el0
        c[k++] = 0xF9000611u;                    // str x17, [x16, #8]
        c[k++] = 0xF9000A1Eu;                    // str x30, [x16, #16]
        c[k++] = 0xF9000E01u;                    // str x1, [x16, #24]
        c[k++] = 0xD53BE051u;                    // mrs x17, cntvct_el0
        c[k++] = 0xF9001211u;                    // str x17, [x16, #32]
        c[k++] = 0xD2800011u | (fcode[f] << 5);  // movz x17, #fn
        c[k++] = 0xF9001611u;                    // str x17, [x16, #40]
        c[k++] = 0xF9001A13u;                    // str x19, [x16, #48]  the caller's x19 / x24 (job wait main+0x2d16134:
        c[k++] = 0xF9001E18u;                    // str x24, [x16, #56]  the job manager / the job record + 0x80)
        c[k] = 0x58000000u | ((uint32_t)(26 - k) << 5) | 16; k++;   // ldr x16, orig      (c[26])
        c[k++] = 0xD61F0200u;                    // br x16
        for (; k < 24; k++) c[k] = 0xD503201Fu;  // (LSE: 19 words, ARMv8.0: 21)
        c[24] = (uint32_t)ring; c[25] = (uint32_t)(ring >> 32);
        const uint64_t orig = *slot; c[26] = (uint32_t)orig; c[27] = (uint32_t)(orig >> 32);
        const uintptr_t sp = (uintptr_t)slot & ~(pg - 1);
        int was_ro = mprotect((void *)sp, pg, PROT_READ | PROT_WRITE);
        __atomic_store_n(slot, (uint64_t)(uintptr_t)c, __ATOMIC_RELEASE);   // published after the code below is executable
        (void)was_ro; ++done;
        __atomic_store_n(slot, orig, __ATOMIC_RELAXED);   // restored until the page is executable
        c[28] = (uint32_t)((uintptr_t)slot); c[29] = (uint32_t)((uintptr_t)slot >> 32);   // remember the slot (not executed)
    }
    if (mprotect(code, 4096, PROT_READ | PROT_EXEC)) { LOG("[patch] job trace: mprotect errno %d", errno); return; }
    sys_icache_invalidate(code, 4096);
    for (int f = 0; f < 5; f++) { uint32_t *c = code + f * 32; uint64_t *slot = (uint64_t *)(uintptr_t)((uint64_t)c[28] | (uint64_t)c[29] << 32);
        if (slot) __atomic_store_n(slot, (uint64_t)(uintptr_t)c, __ATOMIC_RELEASE); }
    LOG("[patch] job trace: %d nn::os semaphore imports of main hooked through their GOT slots (ring %d)%s%s", done, JT_N, g_jt_mode == 2 ? "; DM_JOBTRACE=2: the semaphores only, no per-job hooks" : "",
        lse ? "" : "; ARMv8.0 (no LSE): the ring index taken with ldr / add / str");
}
uint64_t dm_jobslot_skips(void) { return g_jobslot_skips ? __atomic_load_n(g_jobslot_skips, __ATOMIC_RELAXED) : 0; }
// [ETERNAL] Job-queue watchdog (DM_JOB_WATCH: 2 = report and wake (default), 1 = report only, 0 = off). The job manager (found from
// the trace: x19 / x24 of the workers' sleep at main+0x2d1c16c) keeps 6 priority queues (+0x100 + q * 8: tail | head << 24, slots at
// + q << 17 + 0x180) and a worker pool (+0xc0180: +0 state = pending priorities 0-5 | searching 6-11 | sleepers of groups 0-2 at
// 12 / 18 / 24, 6 bits each; +0x18 + g * 8 group semaphores; +0x38 + q * 8 groups allowed for priority q). A submit pushes the job,
// sets the pending bit and wakes one sleeper (main+0x2d17408). 30.10: main waited forever on a job that never ran while the workers
// slept and kept taking other jobs; the dark world / lobby may be the same loss without a waiter. Every 50 ms: a queue whose head
// has not moved for 150 ms with jobs in it while a worker allowed for it sleeps is reported, and (2) woken as main+0x2d17408 does.
static _Atomic uint64_t g_jw_kicks, g_jw_stuck;
static const uint8_t *g_jw_main;   // [jobs2 3.12] main's base: without a trace (DM_JOBTRACE=0) the manager is its global main+0x6b2f000
// [ETERNAL] Job-wait report: a thread whose newest traced call is an Acquire in the job wait (main+0x2d16138) older than 1.5 s gets
// one report in <runtime>/jobhang.txt (logcat drops lines in bursts, and the trace ring is overwritten ~17 s on): the job record
// (+0 header, +8 waiter / dependency word, +0x10 function, +0x18 argument), the manager's queues, the worker pool and every traced call
// from 50 ms before the Acquire to 1 s after it. Followed incrementally: only the trace entries new since the last look are read.
#define JWW_N 64
static struct { uint64_t tp, tick, sem, x24, x19, caller; int done; } g_jww[JWW_N];
// JOBGRAPH_DECODER_BEGIN -- pure bounded decoder, exercised by the offline harness.
#define JG_MAX_RECORDS 0x3800u  // main+2d1b2d8: count at manager+c0408, allocation count*128
#define JG_MAX_POOL (0x80000u) // main+2d1b70c: external successor allocation
#define JG_NODES 64
#define JG_EDGES 128
#define JG_SCAN_WORDS 1048576u
#define JG_COMPARE_BYTES (16u * 1024u * 1024u)
typedef struct { uint64_t w[16]; } jg_record;
typedef struct {
    const jg_record *a, *b;
    const uint32_t *pa, *pb;
    uint32_t count, pool_bytes;
    uint64_t compared_bytes;
    unsigned compare_limited;
} jg_view;
typedef struct { uint32_t index, parent, depth, incoming; } jg_node;
typedef struct { uint32_t from, to, entry, flags; } jg_edge;
typedef struct {
    jg_node node[JG_NODES]; jg_edge edge[JG_EDGES];
    unsigned nn, ne, unstable, invalid, stale, cycles, truncated, scanned;
} jg_graph;
enum { JG_LIST_OK, JG_LIST_UNSTABLE, JG_LIST_BOUNDS, JG_LIST_LIMIT };
enum { JG_EDGE_STALE = 1, JG_EDGE_CYCLE = 2 };
static int jg_equal(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (size_t k = 0; k < n; k++) if (x[k] != y[k]) return 0;
    return 1;
}
static int jg_compare(jg_view *v, const void *a, const void *b, size_t n) {
    // Charge the full requested span BEFORE comparing, including unequal lists and repeated scans.
    if (v->compare_limited || n > JG_COMPARE_BYTES - v->compared_bytes) { v->compare_limited = 1; return -1; }
    v->compared_bytes += n;
    return jg_equal(a, b, n);
}
static int jg_stable(jg_view *v, uint32_t i) {
    return i && i <= v->count && jg_compare(v, v->a + i - 1, v->b + i - 1, sizeof(jg_record)) > 0;
}
static int jg_free(const jg_record *r) { return (r->w[0] & UINT64_C(0x3fffffc)) == UINT64_C(0x3ffc000); }
static int jg_list(jg_view *v, uint32_t i, const uint32_t **p, uint32_t *n) {
    *p = NULL; *n = 0;
    if (!i || i > v->count) return JG_LIST_BOUNDS;
    if (!jg_stable(v, i)) return v->compare_limited ? JG_LIST_LIMIT : JG_LIST_UNSTABLE;
    const jg_record *r = v->a + i - 1;
    uint64_t w = r->w[1], off = (w >> 32) & 0xfffff;
    uint32_t cnt = (uint32_t)(w & 0x7ffffff), cap = 1u << ((w >> 27) & 15);
    if (cnt > cap) return JG_LIST_BOUNDS;
    if (!off) {
        if (cnt > 8) return JG_LIST_BOUNDS;
        *p = (const uint32_t *)&r->w[12];
    } else {
        uint64_t byte = (off - 1) * 4, bytes = (uint64_t)cnt * 4;
        if (byte > v->pool_bytes || bytes > v->pool_bytes - byte || !v->pa || !v->pb) return JG_LIST_BOUNDS;
        int equal = jg_compare(v, (const unsigned char *)v->pa + byte, (const unsigned char *)v->pb + byte, (size_t)bytes);
        if (equal < 0) return JG_LIST_LIMIT;
        if (!equal) return JG_LIST_UNSTABLE;
        *p = (const uint32_t *)((const unsigned char *)v->pa + byte);
    }
    *n = cnt; return JG_LIST_OK;
}
static void jg_walk(jg_view *v, uint32_t seed, jg_graph *g) {
    // Caller zeroes g. No guest reads, allocations, locks, or recursion in this decoder.
    if (!seed || seed > v->count) return;
    g->node[0] = (jg_node){seed, 0, 0, 0}; g->nn = 1;
    for (unsigned q = 0; q < g->nn; q++) {
        for (uint32_t i = 1; i <= v->count; i++) {
            const uint32_t *p; uint32_t n; int st = jg_list(v, i, &p, &n);
            if (st == JG_LIST_LIMIT) { g->truncated++; return; }
            if (st != JG_LIST_OK) { if (!q) { if (st == JG_LIST_UNSTABLE) g->unstable++; else g->invalid++; } continue; }
            for (uint32_t k = 0; k < n; k++) {
              if (g->scanned++ == JG_SCAN_WORDS) { g->truncated++; return; }
              if ((p[k] & 0x3ffff) == g->node[q].index) {
                unsigned flags = jg_free(v->a + i - 1) ? JG_EDGE_STALE : 0;
                if (!flags) {
                    unsigned a = q;
                    for (;;) { if (g->node[a].index == i) { flags |= JG_EDGE_CYCLE; break; } if (!a) break; a = g->node[a].parent; }
                    g->node[q].incoming++;
                }
                // Old free records retain successor bytes. Keep a few examples without letting
                // stale index matches exhaust the edge budget before a live predecessor is found.
                if (flags & JG_EDGE_STALE) { g->stale++; if (g->stale > 8) continue; }
                if (g->ne == JG_EDGES) { g->truncated++; continue; }
                g->edge[g->ne++] = (jg_edge){i, g->node[q].index, p[k], flags};
                if (flags & JG_EDGE_STALE) continue;
                if (flags & JG_EDGE_CYCLE) { g->cycles++; continue; }
                unsigned j; for (j = 0; j < g->nn && g->node[j].index != i; j++) {}
                if (j < g->nn) continue;
                if (g->nn == JG_NODES || g->node[q].depth >= 16) { g->truncated++; continue; }
                g->node[g->nn++] = (jg_node){i, q, g->node[q].depth + 1, 0};
              }
            }
        }
    }
}
// JOBGRAPH_DECODER_END
static int jg_read(uint64_t a, void *p, size_t n) {
    vm_size_t got = 0;
    return a && a <= UINT64_MAX - n && !vm_read_overwrite(mach_task_self(), (vm_address_t)a, n, (vm_address_t)p, &got) && got == n;
}
// JOBGRAPH_RENDER_CAPTURE_BEGIN -- fixed-size safe reads, also exercised with a mock reader.
#define JG_RENDER_BYTES 0x420u
#define JG_RENDER_MAX 4u
typedef struct {
    uint64_t index, header, owner, record_status; // 0=different, 1=equal, 2=not compared/work limit
    uint64_t before[2], after[2], status[2];
    unsigned char data[2][JG_RENDER_BYTES];
} jg_render_snapshot;
static void jg_render_capture(jg_render_snapshot *s) {
    // status: bit0 pointer-before readable, bit1 V bytes readable, bit2 pointer-after
    // readable, bit3 same nonzero V before/after. Equal reads are not an atomic snapshot.
    if (!s->owner || s->owner > UINT64_MAX - 0xac8) return;
    for (unsigned k = 0; k < 2; k++) {
        if (jg_read(s->owner + 0xac0, &s->before[k], sizeof s->before[k])) {
            s->status[k] |= 1;
            if (!(s->before[k] & 7) && jg_read(s->before[k], s->data[k], JG_RENDER_BYTES)) s->status[k] |= 2;
        }
        if (jg_read(s->owner + 0xac0, &s->after[k], sizeof s->after[k])) s->status[k] |= 4;
        if ((s->status[k] & 5) == 5 && s->before[k] && s->before[k] == s->after[k]) s->status[k] |= 8;
    }
}
// JOBGRAPH_RENDER_CAPTURE_END
static uint64_t jg_render_word(const jg_render_snapshot *s, unsigned sample, unsigned offset) {
    uint64_t value; memcpy(&value, s->data[sample] + offset, sizeof value); return value;
}
static void jobgraph_render_report(FILE *f, jg_view *v, const jg_graph *g, uint64_t tick) {
    jg_render_snapshot *snap = calloc(JG_RENDER_MAX, sizeof *snap);
    if (!snap) { fprintf(f, "render_owner snapshot unavailable: host allocation failed\n"); return; }
    unsigned count = 0, omitted = 0;
    for (unsigned j = 0; j < g->nn; j++) {
        uint32_t index = g->node[j].index; const jg_record *r = v->a + index - 1;
        // main+32a6530 is the acquire task created at3292064, arg=owner. Its creator
        // stores a RET barrier in [owner->V+68] under V+3d0 at3292004. main+329885c
        // submits that handle via manager+78 at32988cc, clears it and +3c2, then
        // signals V+3c8. This is distinct from the LoadScreen callback-slot patch.
        if (!g_jt_main_base || r->w[2] < g_jt_main_base || r->w[2] - g_jt_main_base != 0x32a6530 || jg_free(r)) continue;
        unsigned k; for (k = 0; k < count && snap[k].owner != r->w[3]; k++) {}
        if (k < count) continue;
        if (count == JG_RENDER_MAX) { omitted++; continue; }
        jg_render_snapshot *s = snap + count++; s->index = index; s->header = r->w[0]; s->owner = r->w[3]; s->record_status = jg_stable(v, index) ? 1 : v->compare_limited ? 2 : 0;
        jg_render_capture(s);
        fprintf(f, "render_owner node=%#llx header=%016llx generation=%#llx record_comparison=%s owner=%#llx V_source=owner+ac0; bounded two read observations, not atomic; status bits=pointer_before/V_bytes/pointer_after/same_nonzero_V\n",
            (unsigned long long)s->index, (unsigned long long)s->header, (unsigned long long)(s->header & UINT64_C(0xfffffffffc000000)), s->record_status == 1 ? "equal" : s->record_status == 2 ? "unknown_work_limit" : "different", (unsigned long long)s->owner);
        for (unsigned n = 0; n < 2; n++) {
            fprintf(f, "  V_sample=%u status=%#llx before=%#llx after=%#llx", n, (unsigned long long)s->status[n], (unsigned long long)s->before[n], (unsigned long long)s->after[n]);
            if (s->status[n] & 2) {
                uint64_t handle = jg_render_word(s, n, 0x68); uint32_t hi = (uint32_t)(handle & 0x3ffff);
                fprintf(f, " vptr_raw=%#llx event48_ptr_raw=%#llx slot60_raw=%#llx barrier68_handle=%#llx flag3c2_raw=%u event3c8_ptr_raw=%#llx mutex3d0_ptr_raw=%#llx",
                    (unsigned long long)jg_render_word(s, n, 0), (unsigned long long)jg_render_word(s, n, 0x48), (unsigned long long)jg_render_word(s, n, 0x60), (unsigned long long)handle,
                    s->data[n][0x3c2], (unsigned long long)jg_render_word(s, n, 0x3c8), (unsigned long long)jg_render_word(s, n, 0x3d0));
                if (handle && hi && hi <= v->count) {
                    const jg_record *h = v->a + hi - 1; unsigned in_graph = 0;
                    for (unsigned q = 0; q < g->nn; q++) if (g->node[q].index == hi) in_graph = 1;
                    fprintf(f, " handle_index=%#x priority=%u generation=%#llx record_generation_equal=%d record_complete_or_free=%d record_fn=%#llx in_graph=%u (record from earlier table observation)", hi, (unsigned)((handle >> 18) & 7),
                        (unsigned long long)(handle & UINT64_C(0xfffffffffc000000)), (handle & UINT64_C(0xfffffffffc000000)) == (h->w[0] & UINT64_C(0xfffffffffc000000)), jg_free(h), (unsigned long long)h->w[2], in_graph);
                } else if (handle) fprintf(f, " handle_index_out_of_table=1");
            }
            fputc('\n', f);
        }
        fprintf(f, "  V_observations_equal=%d identity_unchanged=%d; equality does not prove a committed transition or exclude ABA\n",
            (s->status[0] & 2) && (s->status[1] & 2) && jg_equal(s->data[0], s->data[1], JG_RENDER_BYTES),
            s->status[0] == 15 && s->status[1] == 15 && s->before[0] == s->before[1]);
    }
    if (count) {
        static unsigned saved; fprintf(f, "render_owner snapshot_count=%u omitted_over_cap=%u max=%u\n", count, omitted, JG_RENDER_MAX);
        // Fixed <9 KiB, at most two files/process. Failed reads remain explicitly flagged.
        if (saved < 2) {
            char path[1300]; const char *dir = getenv("DM_RUNTIME_DIR"); snprintf(path, sizeof path, "%s/render-owner-%llu.bin", dir ? dir : ".", (unsigned long long)tick);
            FILE *out = fopen(path, "wb");
            if (out) { uint64_t h[8] = {UINT64_C(0x3156524a4d44), 1, tick, count, JG_RENDER_BYTES, sizeof *snap, JG_RENDER_MAX, omitted};
                saved++; int wrote = fwrite(h, sizeof h, 1, out) == 1 && fwrite(snap, sizeof *snap, count, out) == count; if (fclose(out)) wrote = 0;
                fprintf(f, "render_owner binary %s complete=%d (eight LE u64 header: magic/version/tick/count/V_bytes/entry_bytes/max/omitted; entries: index/header/owner/record_status[0=different,1=equal,2=unknown_work_limit]/before[2]/after[2]/status[2], then V[2][0x420])\n", path, wrote);
            }
        }
    }
    free(snap);
}
static void jobgraph_report(FILE *f, uint64_t mgr, uint64_t rec, uint64_t tick) {
    uint64_t m[27], m2[27]; jg_graph graph = {0};
    // c0348: external allocator mutex/start/cursor/end; c0408: record count; c0410: base.
    if (mgr > UINT64_MAX - 0xc0420 || !jg_read(mgr + 0xc0348, m, sizeof m)) { fprintf(f, "jobgraph unavailable: manager unreadable\n"); return; }
    uint32_t count = (uint32_t)m[24]; uint64_t base = m[25], pool = m[1], cursor = m[2], end = m[3];
    if (!count || count > JG_MAX_RECORDS || !base || (base & 127) || base > UINT64_MAX - (uint64_t)count * 128 || rec < base || (rec - base) % 128 || (rec - base) / 128 >= count) {
        fprintf(f, "jobgraph unavailable: invalid record bounds base=%#llx count=%u rec=%#llx\n", (unsigned long long)base, count, (unsigned long long)rec); return;
    }
    uint32_t pool_bytes = 0; int pool_valid = pool && pool <= cursor && cursor <= end && end - pool <= JG_MAX_POOL;
    if (pool_valid) pool_bytes = (uint32_t)(cursor - pool);
    size_t bytes = (size_t)count * sizeof(jg_record), total = bytes * 2 + (size_t)pool_bytes * 2;
    unsigned char *buf = malloc(total);
    if (!buf) { fprintf(f, "jobgraph unavailable: host allocation %zu failed\n", total); return; }
    jg_view v = {(const jg_record *)buf, (const jg_record *)(buf + bytes), (const uint32_t *)(buf + bytes * 2), (const uint32_t *)(buf + bytes * 2 + pool_bytes), count, pool_bytes};
    uint64_t t0, t1, hz; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t0)); __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(hz));
    int ok = jg_read(base, (void *)v.a, bytes) && (!pool_bytes || jg_read(pool, (void *)v.pa, pool_bytes)) &&
             jg_read(base, (void *)v.b, bytes) && (!pool_bytes || jg_read(pool, (void *)v.pb, pool_bytes)) && jg_read(mgr + 0xc0348, m2, sizeof m2);
    __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t1));
    if (!ok || m[24] != m2[24] || m[25] != m2[25] || m[1] != m2[1]) { fprintf(f, "jobgraph unavailable: read failed or table identity changed\n"); free(buf); return; }
    uint32_t seed = (uint32_t)((rec - base) / 128 + 1);
    jg_walk(&v, seed, &graph);
    fprintf(f, "jobgraph snapshot base=%#llx count=%u bytes=%zu external=%#llx/%u valid=%d metadata_changed=%d capture_ms=%.3f; two read observations, not an atomic global snapshot; trace ring publication is heuristic\n",
        (unsigned long long)base, count, bytes, (unsigned long long)pool, pool_bytes, pool_valid, !jg_equal(m, m2, sizeof m), hz ? (double)(t1 - t0) * 1000 / hz : 0);
    for (unsigned j = 0; j < graph.nn; j++) {
        const jg_node *node = graph.node + j; const jg_record *r = v.a + node->index - 1; const uint32_t *p; uint32_t n; int ls = jg_list(&v, node->index, &p, &n);
        fprintf(f, "  node idx=%#x rec=%#llx depth=%u stable=%d complete_or_free=%d header=%016llx word=%016llx generation=%#llx fn=%#llx main_offset=%#llx arg=%#llx dependencies=%u holds_raw=%u wait_slot=%u waiters=%u incoming_active=%u list_status=%d successors=%u",
            node->index, (unsigned long long)(base + (node->index - 1) * 128), node->depth, jg_stable(&v, node->index), jg_free(r),
            (unsigned long long)r->w[0], (unsigned long long)r->w[1], (unsigned long long)(r->w[0] & UINT64_C(0xfffffffffc000000)),
            (unsigned long long)r->w[2], (unsigned long long)(r->w[2] >= g_jt_main_base ? r->w[2] - g_jt_main_base : UINT64_MAX), (unsigned long long)r->w[3],
            (unsigned)((r->w[0] >> 2) & 4095), (unsigned)((r->w[0] >> 14) & 4095), (unsigned)((r->w[1] >> 52) & 63), (unsigned)((r->w[1] >> 58) & 7), node->incoming, ls, n);
        if (ls == JG_LIST_OK) for (uint32_t k = 0; k < n && k < 8; k++) fprintf(f, " %08x", p[k]);
        if (!node->incoming && (r->w[0] & 0x3ffc) && !jg_free(r)) {
            if (graph.truncated || v.compare_limited) fprintf(f, " [scan incomplete/work limit: predecessor unknown]");
            else fprintf(f, " [no stable active predecessor found: missing edge / explicit gate / snapshot race remain possible]");
        }
        fputc('\n', f);
        // Bounded per-node history complements the snapshot. These ring entries are NOT committed events;
        // pointer/index matches may belong to older generations, which remain visible in Done headers.
        uint64_t tn = __atomic_load_n(&g_jt.idx, __ATOMIC_ACQUIRE), lo = tn > JT_N ? tn - JT_N : 0, at = base + (node->index - 1) * 128;
        unsigned shown = 0;
        for (uint64_t k = tn; k > lo && shown < 4; k--) { jt_ev_t x = g_jt.ev[(k - 1) & (JT_N - 1)];
            if (!((x.fn >= 10 && x.fn <= 12 && x.arg == at) || (x.fn == 13 && x.sem == at) ||
                  (x.fn >= 4 && x.fn <= 9 && (x.sem & 0x3ffff) == node->index))) continue;
            shown++;
            fprintf(f, "    history_heuristic %+.3f ms %s tp=%#llx caller=main+%#llx value=%#llx arg=%#llx new_or_context=%#llx handle_or_context=%#llx\n",
                hz ? (double)(int64_t)(x.tick - tick) * 1000 / hz : 0, jt_names[x.fn & 15], (unsigned long long)x.tp,
                (unsigned long long)(x.lr - g_jt_main_base), (unsigned long long)x.sem, (unsigned long long)x.arg, (unsigned long long)x.x19, (unsigned long long)x.x24);
        }
    }
    for (unsigned j = 0; j < graph.ne; j++) { const jg_edge *e = graph.edge + j; unsigned kind = e->entry >> 30;
        fprintf(f, "  edge %#x -> %#x raw=%08x kind=%s stale_or_free_candidate=%u cycle_candidate=%u (successor entries contain no generation)\n", e->from, e->to, e->entry,
            kind == 0 ? "release4004/unblock" : kind == 1 ? "schedule" : "release4000", !!(e->flags & JG_EDGE_STALE), !!(e->flags & JG_EDGE_CYCLE)); }
    jobgraph_render_report(f, &v, &graph, tick);
    fprintf(f, "jobgraph summary nodes=%u edges=%u unstable_records=%u invalid_lists=%u stale_candidates=%u cycle_candidates=%u truncated=%u inspected_successors=%u compared_bytes=%llu compare_budget=%u validation_limited=%u\n", graph.nn, graph.ne, graph.unstable, graph.invalid, graph.stale, graph.cycles, graph.truncated, graph.scanned, (unsigned long long)v.compared_bytes, JG_COMPARE_BYTES, v.compare_limited);
    // At most two <=2.25 MiB files per process, only while the waited record is still stable and pending.
    static unsigned saved;
    if (saved < 2 && jg_stable(&v, seed) && !jg_free(v.a + seed - 1)) {
        char path[1300]; const char *dir = getenv("DM_RUNTIME_DIR");
        snprintf(path, sizeof path, "%s/jobgraph-%llu.bin", dir ? dir : ".", (unsigned long long)tick);
        FILE *out = fopen(path, "wb");
        if (out) { uint64_t header[8] = {UINT64_C(0x48504152474a4d44), 1, base, count, pool, pool_bytes, tick, !jg_equal(m, m2, sizeof m)};
            saved++; int wrote = fwrite(header, sizeof header, 1, out) == 1 && fwrite(v.a, bytes, 1, out) == 1 && (!pool_bytes || fwrite(v.pa, pool_bytes, 1, out) == 1);
            if (fclose(out)) wrote = 0;
            fprintf(f, "jobgraph binary %s complete=%d (header eight LE u64: magic/version/base/count/pool/pool_bytes/tick/metadata_changed; then records[128] and external bytes; first observation only)\n", path, wrote); }
    }
    free(buf);
}
extern void dm_thread_wait_snapshot(FILE *f);
static void jobhang_report(int i, uint8_t *mg, uint64_t *pool, uint64_t frq) {
    char path[1300]; const char *d = getenv("DM_RUNTIME_DIR"); snprintf(path, sizeof path, "%s/jobhang.txt", d ? d : ".");
    FILE *f = fopen(path, "a"); if (!f) { LOG("[jobwatch] cannot write %s: errno %d", path, errno); return; }
    uint64_t now; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
    const int record_wait = g_jww[i].caller == 0x2d16138;
    const uint64_t rec = g_jww[i].x24 >= 0x80 ? g_jww[i].x24 - 0x80 : 0;
    uint64_t r[16]; int32_t sem_count = -1;
    if (g_jww[i].sem <= UINT64_MAX - 0x14) jg_read(g_jww[i].sem + 0x14, &sem_count, sizeof sem_count);
    const int have_record = record_wait && jg_read(rec, r, sizeof r);
    fprintf(f, "=== %s wait of tp %#llx on semaphore %#llx for %.1f ms; semaphore count %d caller main+%#llx\n", record_wait ? "job" : "counter", (unsigned long long)g_jww[i].tp, (unsigned long long)g_jww[i].sem,
        (double)(now - g_jww[i].tick) * 1000.0 / (double)frq, sem_count, (unsigned long long)g_jww[i].caller);
    if (have_record) {
        fprintf(f, "record %p: header %016llx word %016llx fn main+%#llx arg %#llx\n", (const void *)(uintptr_t)rec, (unsigned long long)r[0], (unsigned long long)r[1], (unsigned long long)(r[2] - g_jt_main_base), (unsigned long long)r[3]);
        for (int k = 4; k < 16; k++) fprintf(f, " %016llx", (unsigned long long)r[k]); fputc('\n', f);
    } else if (!record_wait) {
        uint64_t raw[8]; fprintf(f, "counter object %#llx (not a job record):", (unsigned long long)g_jww[i].x24);
        if (jg_read(g_jww[i].x24, raw, sizeof raw)) for (unsigned k = 0; k < 8; k++) fprintf(f, " %016llx", (unsigned long long)raw[k]);
        else fprintf(f, " unreadable");
        fputc('\n', f);
    } else fprintf(f, "record %#llx unreadable\n", (unsigned long long)rec);
    if (mg) {
        fprintf(f, "pool %p state %016llx", (void *)pool, (unsigned long long)pool[0]); for (int k = 1; k < 13; k++) fprintf(f, " %016llx", (unsigned long long)pool[k]); fputc('\n', f);
        for (int q = 0; q < 6; q++) { const uint64_t w = *(const volatile uint64_t *)(mg + 0x100 + q * 8); const uint64_t *sl = (const uint64_t *)(mg + ((uint64_t)q << 17) + 0x180);
            int cnt = (int)((uint32_t)((uint32_t)w - (uint32_t)(w >> 24)) << 10) >> 10, nz = 0;
            fprintf(f, "queue %d word %016llx count %d slots:", q, (unsigned long long)w, cnt);
            for (int k = 0; k < 16384; k++) if (sl[k]) { if (nz < 16) fprintf(f, " [%d]=%llx", k, (unsigned long long)sl[k]); nz++; }
            fprintf(f, " (%d non-empty)\n", nz); }
        // slot table (job / counter waits): +0xc4780 + s * 16 = {semaphore, waiters left}; free list count at +0xc4b78
        fprintf(f, "slot free count %u; slots:", *(const volatile uint16_t *)(mg + 0xc4b78));
        for (int s = 0; s < 64; s++) { const uint64_t *e = (const uint64_t *)(mg + 0xc4780 + s * 16); if (e[0] == g_jww[i].sem || (uint32_t)e[1]) fprintf(f, " [%d]=%llx/%u", s + 1, (unsigned long long)e[0], (uint32_t)e[1]); }
        fputc('\n', f);
    }
    if (mg && have_record) {   // index 1 is at base; counter waits have no record at x24-0x80
        const uint64_t base = *(const uint64_t *)(mg + 0xc0410), idx = (rec + 0x80 - base) / 128;
        uint64_t n = __atomic_load_n(&g_jt.idx, __ATOMIC_ACQUIRE), lo = n > JT_N ? n - JT_N : 0; int c = 0;
        fprintf(f, "record index %#llx: newest pushes / pops / runs of it (slot = the record a run read; records base %#llx):\n", (unsigned long long)idx, (unsigned long long)base);
        for (uint64_t k = n; k > lo && c < 24; k--) { const jt_ev_t *x = &g_jt.ev[(k - 1) & (JT_N - 1)];
            if (x->fn == 13 && x->sem == rec) { c++; uint64_t a[4];
                if (!jg_read(x->arg, a, sizeof a)) { fprintf(f, "  Hold other record %#llx unreadable\n", (unsigned long long)x->arg); continue; }
                fprintf(f, "  %+9.3f ms Hold on it by tp=%#llx from main+%#llx; other record %#llx now: header %016llx word %016llx fn main+%#llx\n",
                    (double)(int64_t)(x->tick - g_jww[i].tick) * 1000.0 / (double)frq, (unsigned long long)x->tp, (unsigned long long)(x->lr - g_jt_main_base),
                    (unsigned long long)x->arg, (unsigned long long)a[0], (unsigned long long)a[1], (unsigned long long)(a[2] - g_jt_main_base)); continue; }
            if ((x->fn >= 10 && x->fn <= 12 && x->arg == rec) || (x->fn >= 4 && x->fn <= 9 && (x->sem & 0x3ffff) == idx)) { c++;
                if (x->fn >= 10) fprintf(f, "  %+9.3f ms %s header %016llx -> %016llx tp=%#llx (value / handle %#llx)\n", (double)(int64_t)(x->tick - g_jww[i].tick) * 1000.0 / (double)frq,
                    jt_names[x->fn & 15], (unsigned long long)x->sem, (unsigned long long)x->x19, (unsigned long long)x->tp, (unsigned long long)x->x24); else
                fprintf(f, "  %+9.3f ms %s value %#llx tp=%#llx main+%#llx slot %#llx prio %llu\n", (double)(int64_t)(x->tick - g_jww[i].tick) * 1000.0 / (double)frq, jt_names[x->fn & 15],
                    (unsigned long long)x->sem, (unsigned long long)x->tp, (unsigned long long)(x->lr - g_jt_main_base), (unsigned long long)x->arg, (unsigned long long)x->x24); } }
    }
    if (mg && have_record) jobgraph_report(f, (uint64_t)(uintptr_t)mg, rec, g_jww[i].tick);
    dm_thread_wait_snapshot(f);
    fprintf(f, "trace notes: ring reservation precedes entry publication; raw events are heuristic; RunEnd repeats on completion CAS retry and also follows RunPar\n");
    const uint64_t t0 = g_jww[i].tick - frq / 20, t1 = g_jww[i].tick + frq;
    uint64_t n = __atomic_load_n(&g_jt.idx, __ATOMIC_ACQUIRE), lo = n > JT_N ? n - JT_N : 0; int c = 0;
    for (uint64_t j = lo; j < n && c < 3000; j++) { const jt_ev_t *x = &g_jt.ev[j & (JT_N - 1)]; if (x->tick < t0 || x->tick > t1) continue; c++;
        fprintf(f, "%+9.3f ms sem=%#llx tp=%#llx %s main+%#llx arg=%#llx x19=%#llx x24=%#llx\n", (double)(int64_t)(x->tick - g_jww[i].tick) * 1000.0 / (double)frq,
            (unsigned long long)x->sem, (unsigned long long)x->tp, jt_names[x->fn & 15], (unsigned long long)(x->lr - g_jt_main_base), (unsigned long long)x->arg, (unsigned long long)x->x19, (unsigned long long)x->x24); }
    fclose(f);
    LOG("[jobwatch] thread tp %#llx waits in %s wait for over 1.5 s: report in %s", (unsigned long long)g_jww[i].tp, record_wait ? "job" : "counter", path);
}
// RunEnd is the completion LDAXR retry head, not a unique function-return event; RunPar also converges there.
// Keep the raw evidence, but suppress the former x28-clobber verdict: retries, parallel jobs, and uncommitted ring entries
// can all produce an apparent mismatched stack. A future assertion needs committed events and complete per-thread coverage.
static void runend_check(const jt_ev_t *x) {
    (void)x;
}
static void jobhang_follow(uint64_t *seen, uint8_t *mg, uint64_t *pool, uint64_t frq, int check) {
    uint64_t n = __atomic_load_n(&g_jt.idx, __ATOMIC_ACQUIRE), j = *seen; if (n - j > JT_N / 2) j = n - JT_N / 2;
    for (; j < n; j++) { const jt_ev_t *x = &g_jt.ev[j & (JT_N - 1)]; const uint64_t tp = x->tp; int k = 0;
        if (x->fn == 6 || x->fn == 9) runend_check(x);
        if (x->fn == 8) { static unsigned thrown; if (thrown++ < 200) {
            const uint64_t ti = x->arg; module_t *tm = module_of((const void *)(uintptr_t)ti); const char *nm = NULL;
            if (tm && ti) { const uint64_t np = ((const uint64_t *)(uintptr_t)ti)[1]; if (module_of((const void *)(uintptr_t)np)) nm = (const char *)(uintptr_t)np; }
            LOG("[jobwatch] C++ exception #%u thrown from main+%#llx by tp %#llx: object %#llx type %s", thrown, (unsigned long long)(x->lr - g_jt_main_base), (unsigned long long)tp, (unsigned long long)x->sem, nm ? nm : "?"); } }
        while (k < JWW_N && g_jww[k].tp && g_jww[k].tp != tp) k++;
        if (k == JWW_N) continue;
        if (x->fn == 0 && (x->lr - g_jt_main_base == 0x2d16138 || x->lr - g_jt_main_base == 0x2d162f0)) { if (g_jww[k].tp != tp || g_jww[k].tick != x->tick) { int dn = g_jww[k].tp == tp ? g_jww[k].done : 0;
            g_jww[k].tp = tp; g_jww[k].tick = x->tick; g_jww[k].sem = x->sem; g_jww[k].x24 = x->x24; g_jww[k].x19 = x->x19; g_jww[k].caller = x->lr - g_jt_main_base; g_jww[k].done = dn & 2; } }
        else if (g_jww[k].tp == tp) g_jww[k].tick = 0; }
    *seen = n;
    if (!check) return;   // [Р28] held: follow the trace, report nothing
    uint64_t now; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(now));
    for (int k = 0; k < JWW_N && g_jww[k].tp; k++) if (g_jww[k].tick && !(g_jww[k].done & 1) && now - g_jww[k].tick > frq * 3 / 2) {
        static unsigned job_reports, counter_reports; g_jww[k].done |= 1;
        unsigned *reports = g_jww[k].caller == 0x2d16138 ? &job_reports : &counter_reports;
        unsigned cap = g_jww[k].caller == 0x2d16138 ? 4u : 1u;
        if ((*reports)++ < cap) jobhang_report(k, mg, pool, frq); }
}
uint64_t dm_jobwatch_kicks(void) { return atomic_load(&g_jw_kicks); }
// [Р28 3.12] The watch is quiet while the game is held: the pause menu (hle_hold.c dm_hold_active), any guest clock freeze (hle_os.c:
// background, keyboard, tests) or the app in the background (hle_oe.c focus 3). Its queues and job waits stand still then by design (the
// owner's fast73 game: "[jobwatch] queue 3 ... not taken" on every gear open, and the mode-2 kick woke a worker of a held game), and the
// held span does not count toward its thresholds afterwards (150 ms / 1 s for a queue, 1.5 s for a job wait). Weak: the host tests link
// this file alone
int dm_hold_active(void) __attribute__((weak));
int dm_guest_clock_frozen(void) __attribute__((weak));
int dm_focus_now(void) __attribute__((weak));
static int jw_held(void) {
    return (dm_hold_active && dm_hold_active()) || (dm_guest_clock_frozen && dm_guest_clock_frozen()) || (dm_focus_now && dm_focus_now() == 3);
}
// A job wait that began at tick (0 = none), seen across a hold from h0 to h1: the held part taken out (began before: moved on by the
// hold; began during it: counted from its end)
uint64_t dm_jw_unhold(uint64_t tick, uint64_t h0, uint64_t h1);
uint64_t dm_jw_unhold(uint64_t tick, uint64_t h0, uint64_t h1) {
    if (!tick || h1 <= h0) return tick;
    if (tick < h0) return tick + (h1 - h0);
    return tick < h1 ? h1 : tick;
}
static void *jobwatch_thread(void *arg) {
    const int mode = (int)(intptr_t)arg; uint8_t *mg = NULL; uint64_t *pool = NULL;
    uint64_t lastw[6] = {0}; int same[6] = {0}; unsigned told = 0; uint64_t last_sum = 0, frq, seen = 0; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(frq));
    uint64_t held0 = 0, held_n = 0, held_ticks = 0;   // [Р28] the hold in progress (its start tick), holds and their ticks so far
    for (;;) {
        usleep(50000);
        if (jw_held()) {   // [Р28] quiet while held: the trace is followed, nothing is reported or kicked, the queues' counts restart
            if (!held0) { uint64_t t; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t)); held0 = t ? t : 1; }
            jobhang_follow(&seen, mg, pool, frq, 0);
            memset(same, 0, sizeof same); memset(lastw, 0, sizeof lastw);
            continue;
        }
        if (held0) {   // released: the job waits seen across the hold do not count it
            uint64_t t; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
            for (int k = 0; k < JWW_N; k++) g_jww[k].tick = dm_jw_unhold(g_jww[k].tick, held0, t);
            held_n++; held_ticks += t > held0 ? t - held0 : 0; held0 = 0;
            if (held_n <= 8 || !(held_n & 63)) LOG("[jobwatch] the game was held (pause menu / frozen clock / background) %llu time(s), %.1f s in all: the watch was quiet, the held time not counted",
                (unsigned long long)held_n, frq ? (double)held_ticks / (double)frq : 0.0);
        }
        jobhang_follow(&seen, mg, pool, frq, 1);
        { static uint64_t last_sk; extern uint64_t dm_jobslot_skips(void); const uint64_t sk = dm_jobslot_skips();   // job-slot worker: empty slot after its event, slept 1 ms
          static uint64_t t_sk; uint64_t t_now; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t_now));
          if (sk != last_sk && t_now - t_sk > frq * 5) { t_sk = t_now; LOG("[jobwatch] job-slot worker found its slot still empty after the event %llu time(s) in all (waited for the late job instead of dropping it)", (unsigned long long)sk); last_sk = sk; } }
        if (!mg) {   // the manager: the newest worker sleep in the trace
            uint64_t n = __atomic_load_n(&g_jt.idx, __ATOMIC_ACQUIRE), lo = n > 4096 ? n - 4096 : 0;
            for (uint64_t k = n; k > lo; k--) { const jt_ev_t *e = &g_jt.ev[(k - 1) & (JT_N - 1)];
                if (e->lr - g_jt_main_base == 0x2d1c16c && e->x24 == e->x19 + 0xc0180) { mg = (uint8_t *)(uintptr_t)e->x19; pool = (uint64_t *)(uintptr_t)e->x24; break; } }
            if (!mg && !g_jt_mode && g_jw_main) {   // [jobs2 3.12] no trace: the global, once its Init ran (5 workers at +0x88, worker records at +0x98)
                uint8_t *c = (uint8_t *)(uintptr_t)(g_jw_main + 0x6b2f000);
                if (__atomic_load_n((const uint32_t *)(c + 0x88), __ATOMIC_ACQUIRE) == 5 && __atomic_load_n((const uint64_t *)(c + 0x98), __ATOMIC_ACQUIRE)) { mg = c; pool = (uint64_t *)(c + 0xc0180); } }
            if (mg) LOG("[jobwatch] job manager %p, worker pool %p (mode %d: %s)", (void *)mg, (void *)pool, mode, mode >= 2 ? "report and wake" : "report only");
            continue;
        }
        for (int q = 0; q < 6; q++) {
            const uint64_t w = __atomic_load_n((uint64_t *)(mg + 0x100 + q * 8), __ATOMIC_ACQUIRE);
            const int cnt = (int)((uint32_t)((uint32_t)w - (uint32_t)(w >> 24)) << 10) >> 10;
            if (cnt <= 0 || ((w ^ lastw[q]) >> 24 & 0x3fffff)) { same[q] = 0; lastw[q] = w; continue; }   // empty, or the head moved
            if (++same[q] < 3) continue;
            const uint64_t st = __atomic_load_n(pool, __ATOMIC_ACQUIRE); const uint32_t mask = *(const volatile uint32_t *)((const uint8_t *)pool + 0x38 + q * 8);
            int g = -1; for (int k = 0; k < 3 && g < 0; k++) if (((st & mask) >> (12 + 6 * k)) & 63) g = k;
            if (g < 0) {   // no allowed worker sleeps: busy, unless it stays so; report a queue standing still for 1 s anyway
                if (same[q] == 20) { static unsigned told2; if (told2++ < 32) { const uint64_t *sl = (const uint64_t *)(mg + ((uint64_t)q << 17) + 0x180);
                    LOG("[jobwatch] queue %d: %d job(s) not taken for 1 s and no worker allowed for it sleeps (word %016llx, head slot %016llx, pool state %016llx mask %08x%s)",
                        q, cnt, (unsigned long long)w, (unsigned long long)sl[(w >> 24) & 0x3fff], (unsigned long long)st, mask, (st >> q) & 1 ? "" : ", pending bit clear"); } }
                continue; }
            atomic_fetch_add(&g_jw_stuck, 1);
            if (told < 64) { told++; const uint64_t *sl = (const uint64_t *)(mg + ((uint64_t)q << 17) + 0x180);
                LOG("[jobwatch] queue %d: %d job(s) not taken for %d ms (word %016llx, head slot %016llx) while group %d sleeps: pool state %016llx mask %08x%s",
                    q, cnt, same[q] * 50, (unsigned long long)w, (unsigned long long)sl[(w >> 24) & 0x3fff], g, (unsigned long long)st, mask,
                    (st >> q) & 1 ? "" : " (pending bit clear)"); }
            if (mode < 2) { same[q] = 0; continue; }
            uint64_t o = __atomic_load_n(pool, __ATOMIC_ACQUIRE), nw; int gg;
            do { gg = -1; for (int k = 0; k < 3 && gg < 0; k++) if (((o & mask) >> (12 + 6 * k)) & 63) gg = k;
                 if (gg < 0) break;
                 nw = (o | (UINT64_C(1) << q)) - (UINT64_C(1) << (12 + 6 * gg));
            } while (!__atomic_compare_exchange_n(pool, &o, nw, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE));
            if (gg >= 0) { extern int dm_nativeos_sem_release(void *s, int n); void *sem = (void *)(uintptr_t)pool[3 + gg];
                if (dm_nativeos_sem_release(sem, 1)) atomic_fetch_add(&g_jw_kicks, 1); }
            same[q] = 0;
        }
        { uint64_t s = atomic_load(&g_jw_stuck); if (s != last_sum) { static uint64_t t0; uint64_t t; __asm__ volatile("mrs %0, cntvct_el0" : "=r"(t));
            if (t - t0 > frq * 10) { t0 = t; last_sum = s; LOG("[jobwatch] %llu stuck queue observations, %llu worker wake-ups so far", (unsigned long long)s, (unsigned long long)atomic_load(&g_jw_kicks)); } } }
    }
    return NULL;
}
static void eternal_jobwatch_start(void) {
    const char *e = getenv("DM_JOB_WATCH"); const int mode = e ? atoi(e) : 2;
    if (mode <= 0) { LOG("[jobwatch] DM_JOB_WATCH=0: off"); return; }
    pthread_t t; if (pthread_create(&t, NULL, jobwatch_thread, (void *)(intptr_t)mode) == 0) pthread_detach(t);
}
static void eternal_render_handoff_patch(module_t *m) {
    const char *e = getenv("DM_RENDER_HANDOFF_FIX");
    if (e && !strcmp(e, "0")) { LOG("[patch] render handoff: DM_RENDER_HANDOFF_FIX=0, not patched"); return; }
    // The render callback publishes V+5b0 through Submit, which wakes a worker before
    // returning. That worker can complete the old child and run the next producer,
    // overwriting V+5b0 before the old consumer's final clear. Take ownership BEFORE
    // enqueueing, in both callback and synchronous paths. Keep the full handle in x1;
    // no forced completion, new trampoline, register clobber, or source-file mutation.
    static const uint64_t site[2] = {0x3298434, 0x3299038};
    static const uint32_t original[4] = {0xf9400008, 0xf9403d08, 0xd63f0100, 0xf902da7f};
    static const uint32_t replacement[4] = {0xf902da7f, 0xf9400008, 0xf9403d08, 0xd63f0100};
    if (!m->base || m->size < site[1] + sizeof original || (m->text_end && m->text_end < site[1] + sizeof original)) {
        LOG("[patch] render handoff: invalid main text bounds, not patched"); return;
    }
    // Validate BOTH sites before changing either page or instruction.
    for (unsigned j = 0; j < 2; j++) {
        uint32_t *w = (uint32_t *)(m->base + site[j]);
        if (memcmp(w, original, sizeof original)) {
            LOG("[patch] render handoff: main+%#llx = %08x %08x %08x %08x, unexpected build, neither site patched", (unsigned long long)site[j], w[0], w[1], w[2], w[3]); return;
        }
    }
    uintptr_t pg = (uintptr_t)getpagesize(), page[2];
    if (!pg || (pg & (pg - 1))) { LOG("[patch] render handoff: invalid page size, not patched"); return; }
    page[0] = (uintptr_t)(m->base + site[0]) & ~(pg - 1); page[1] = (uintptr_t)(m->base + site[1]) & ~(pg - 1);
    unsigned np = page[0] == page[1] ? 1 : 2, opened = 0;
    for (; opened < np; opened++) if (mprotect((void *)page[opened], pg, PROT_READ | PROT_WRITE)) {
        int saved_errno = errno, restore_ok = 1;
        for (unsigned k = 0; k < opened; k++) if (mprotect((void *)page[k], pg, PROT_READ | PROT_EXEC)) {
            LOG("[patch] render handoff: failed to restore RX page %#llx errno %d", (unsigned long long)page[k], errno); restore_ok = 0;
        }
        if (!restore_ok) die("render handoff: RX rollback failed; refusing to execute non-executable guest text");
        LOG("[patch] render handoff: RW protection errno %d, no instructions changed", saved_errno); return;
    }
    for (unsigned j = 0; j < 2; j++) { memcpy(m->base + site[j], replacement, sizeof replacement); sys_icache_invalidate(m->base + site[j], sizeof replacement); }
    int rx_ok = 1;
    for (unsigned k = 0; k < np; k++) if (mprotect((void *)page[k], pg, PROT_READ | PROT_EXEC)) {
        // Always attempt RX for every page, including when a previous restoration failed.
        LOG("[patch] render handoff: failed to restore RX page %#llx errno %d", (unsigned long long)page[k], errno); rx_ok = 0;
    }
    if (!rx_ok) die("render handoff: RX restoration failed; refusing to execute non-executable guest text");
    LOG("[patch] render handoff: V+5b0 taken before submit at main+3298434 and main+3299038 (DM_RENDER_HANDOFF_FIX=0 disables)");
}
#include "eternal_phase_sync.h"
void eternal_runtime_patches(void) {
    module_t *m = NULL; for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) m = &g_mod[i];
    if (!m || !m->base) return;
    { void dm_etr_wide_patch(uint8_t *base, size_t size); dm_etr_wide_patch(m->base, m->size); }
    { void dm_etr_lang_patch(uint8_t *base, size_t size); dm_etr_lang_patch(m->base, m->size); }   // [lang 4.12] Polish via the Korean row (hle_etr_wide.c)   // [wide 3.12] Hor+ output W x 720 (hle_etr_wide.c, DM_ETERNAL_ASPECT)
    { void dm_etr_jobs_patch(module_t *m); dm_etr_jobs_patch(m); }   // [6.7] job worker layout DM_JOB_THREADS (default 0 = Switch) + DM_JOB_CENSUS (hle_etr_jobs.c)
    { void dm_eternal_gprintf_patch(void); dm_eternal_gprintf_patch(); }   // [replay 27.11] console Printf anchors (hle_eternal_ui.c; only with DM_TOUCH_REPLAY / _RECORD / DM_ANCHORS / DM_GAME_LOG)
    eternal_render_handoff_patch(m);
    eternal_phase_completion_patch(m);
    uint8_t *b = (uint8_t *)m->base;
    const uint64_t call = 0x32b6c8c, tramp = 0x356eae0;   // text ends at 0x356ead0, .rodata starts at 0x356f000
    uint32_t *w = (uint32_t *)(b + call), *t = (uint32_t *)(b + tramp);
    if (m->text_end && m->text_end > tramp) { LOG("[patch] job slot: main text ends at %#llx, not patched", (unsigned long long)m->text_end); return; }
    static uint64_t skips_cell;   // host counter the trampoline increments (dm_jobslot_skips, printed by the [mem] line)
    const uint64_t skips_addr = (uint64_t)(uintptr_t)&skips_cell; g_jobslot_skips = &skips_cell;
    // [ETERNAL] 30.10 evening: never skip. Skipping after the polls lost a job posted late (the poster descheduled between its
    // Signal and the slot write; on the Switch they share a core, so the worker cannot run in between): the job-slot worker went
    // back to WaitEvent 35-50 ms before every job-wait / intro-video hang. An empty slot is now polled ~1M times, then re-read
    // after nn::os::SleepThread(1 ms) until the job arrives (skips_cell counts the sleeps).
    const uint64_t sleep_thread = 0x356c8e0;   // PLT nn::os::SleepThread(TimeSpan)
    uint32_t code[] = {
        0xB5000208u,   //    cbnz x8, call
        0x52A00209u,   // 1: movz w9, #0x10, lsl #16     (~1M polls, tens of ms)
        0xA9460268u,   // 2: ldp x8, x0, [x19, #0x60]    reload the slot: the poster may still be writing it
        0xB50001A8u,   //    cbnz x8, call
        0xD503203Fu,   //    yield
        0x71000529u,   //    subs w9, w9, #1
        0x54FFFF81u,   //    b.ne 2b
        0x580001A9u,   //    ldr x9, skips               still empty: count the sleep (x9 / x10 are free temporaries here)
        0xD280002Au,   //    movz x10, #1
        0xF82A012Au,   //    ldadd x10, x10, [x9]
        0xA9BF7BFDu,   //    stp x29, x30, [sp, #-16]!   (lr = the worker loop)
        0xD2884800u,   //    movz x0, #0x4240
        0xF2A001E0u,   //    movk x0, #0xf, lsl #16      1 ms
        0x94000000u | (uint32_t)(((sleep_thread - (tramp + 13 * 4)) >> 2) & 0x3FFFFFF),   // bl nn::os::SleepThread
        0xA8C17BFDu,   //    ldp x29, x30, [sp], #16
        0x14000000u | (uint32_t)((uint32_t)(1 - 15) & 0x3FFFFFF),   //    b 1b
        0xA9067E7Fu,   // call: stp xzr, xzr, [x19, #0x60] take the job out of the slot BEFORE running it
        0xD61F0100u,   //    br x8                       (the job returns to the original return address)
        0xD503201Fu,   //    nop
        0xD503201Fu,   //    nop                         (aligns the literal)
        (uint32_t)skips_addr, (uint32_t)(skips_addr >> 32),   // skips: .quad &skips_cell
    };
    // [relmods 3.12, APP-04] ARMv8.0 cores without LSE (Cortex-A53 / A57 / A72 / A73): ldadd raises SIGILL. The same trampoline with
    // the sleep count as ldr / add / str (x9 / x10 are free here; a diagnostic count, a rare lost increment is fine): one word longer,
    // so every branch / literal offset after it moves by one (24 words: ends at main+0x356eb40, the queue trace starts at +0x356eb60)
    const uint32_t code80[] = {
        0xB5000228u,   //    cbnz x8, call (17)
        0x52A00209u,   // 1: movz w9, #0x10, lsl #16
        0xA9460268u,   // 2: ldp x8, x0, [x19, #0x60]
        0xB50001C8u,   //    cbnz x8, call (17)
        0xD503203Fu,   //    yield
        0x71000529u,   //    subs w9, w9, #1
        0x54FFFF81u,   //    b.ne 2b
        0x580001E9u,   //    ldr x9, skips (22)
        0xF940012Au,   //    ldr x10, [x9]
        0x9100054Au,   //    add x10, x10, #1
        0xF900012Au,   //    str x10, [x9]
        0xA9BF7BFDu,   //    stp x29, x30, [sp, #-16]!
        0xD2884800u,   //    movz x0, #0x4240
        0xF2A001E0u,   //    movk x0, #0xf, lsl #16      1 ms
        0x94000000u | (uint32_t)(((sleep_thread - (tramp + 14 * 4)) >> 2) & 0x3FFFFFF),   // bl nn::os::SleepThread
        0xA8C17BFDu,   //    ldp x29, x30, [sp], #16
        0x14000000u | (uint32_t)((uint32_t)(1 - 16) & 0x3FFFFFF),   //    b 1b
        0xA9067E7Fu,   // call: stp xzr, xzr, [x19, #0x60]
        0xD61F0100u,   //    br x8
        0xD503201Fu, 0xD503201Fu, 0xD503201Fu,   //    nop x3 (aligns the literal)
        (uint32_t)skips_addr, (uint32_t)(skips_addr >> 32),   // skips: .quad &skips_cell
    };
    const int lse = dm_cpu_lse();
    const uint32_t *cw = lse ? code : code80;
    // [ETERNAL] 30.10: the worker cleared the slot AFTER the job (main+0x32b6c90 stp xzr, xzr, [x20]). A job posted while the previous
    // one ran was wiped by that clear: the original then called address 0 (the crash), the skip above lost the job and
    // idLoadScreen::LevelLoadCompleted() waited for it forever (nn::os::WaitEvent; "TELEPORTING" hang, 2 boots in 3 on 30.10).
    // The clear moves into the trampoline before the call and the one after it becomes a nop.
    const unsigned nc = lse ? sizeof code / sizeof *code : sizeof code80 / sizeof *code80;
    int clean = 1; for (unsigned i = 0; i < nc; i++) clean &= t[i] == 0;
    if (w[0] != 0xD63F0100u || w[-1] != 0xA9460268u || w[1] != 0xA9007E9Fu || !clean) {   // ldp x8, x0, [x19, #0x60]; blr x8; stp xzr, xzr, [x20]; zero padding
        LOG("[patch] job slot: main+%#llx = %08x %08x %08x, tail %08x %08x %08x: not the expected build, not patched", (unsigned long long)call, w[-1], w[0], w[1], t[0], t[1], t[2]);
        return;
    }
    uintptr_t pg = (uintptr_t)getpagesize(), p0 = (uintptr_t)w & ~(pg - 1), p1 = (uintptr_t)t & ~(pg - 1);
    if (mprotect((void *)p0, pg, PROT_READ | PROT_WRITE) || (p1 != p0 && mprotect((void *)p1, pg, PROT_READ | PROT_WRITE))) { LOG("[patch] job slot: mprotect errno %d", errno); return; }
    for (unsigned i = 0; i < nc; i++) t[i] = cw[i];
    w[0] = 0x94000000u | (uint32_t)(((tramp - call) >> 2) & 0x3FFFFFF);   // bl tramp
    w[1] = 0xD503201Fu;                                                    // nop (was the clear after the job)
    mprotect((void *)p0, pg, PROT_READ | PROT_EXEC); if (p1 != p0) mprotect((void *)p1, pg, PROT_READ | PROT_EXEC);
    sys_icache_invalidate(w, 8); sys_icache_invalidate(t, nc * 4);
    LOG("[patch] job slot: main+%#llx blr x8 -> bl main+%#llx (the job is taken out of the slot before it runs; an empty slot is re-read, skipped after a while)%s", (unsigned long long)call, (unsigned long long)tramp, lse ? "" : "; ARMv8.0 trampoline (no LSE)");
    eternal_render_acquire_patch(m);
    eternal_jobtrace_patch(m);
    if (g_jt_mode == 1) eternal_queuetrace_patch(m);   // [jobs2 3.12] (DM_JOBTRACE=2: not)
    g_jw_main = m->base;                               // [jobs2 3.12] the job watch finds the manager without the trace too
    { void dm_etr_jobs2_patch(module_t *m); dm_etr_jobs2_patch(m); }   // [jobs2 3.12] DM_JOB_PARK_US / _PRIO_LIST, the chain census with DM_ETR_JOBPROF (hle_etr_jobs2.c)
    eternal_jobwatch_start();
}
#endif
