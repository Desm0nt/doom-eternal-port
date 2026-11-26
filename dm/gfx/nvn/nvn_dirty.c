// 客体内存写保护脏页跟踪：预排布贴图（CPU 写、GPU 读）的池页上传后设只读，游戏一写即缺页 → 标脏、解保护；
// 使用前查覆盖页的写代号，比上传时新就重传。NVN 语义：贴图描述符指向池内存，GPU 每次读的是当前内容
// （实测游戏会把流式素材写进仍被采样的贴图存储，不重新登记）。
// 信号处理约束：缺页路径只用原子操作与 mprotect，不分配、不加锁。
// Write-protect dirty-page tracking for guest memory: pool pages of packaged textures (CPU writes, GPU reads) are set read-only after upload, and as soon as the game writes it faults -> mark dirty, unprotect;
// before use, check the write generation of the covered pages and re-upload if newer than at upload time. NVN semantics: a texture descriptor points to pool memory, and the GPU reads the current content every time
// (measured: the game writes streamed assets into texture storage that is still being sampled, without re-registering).
// Signal handler constraint: the page-fault path uses only atomic operations and mprotect, no allocation, no locks.
#include "nvn_dirty.h"
#include "../../host/dm.h"
#include <stdatomic.h>
#include <errno.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#include <mach/mach_time.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

// 页状态与 mprotect 的次序（改保护的一方先把状态改成 BUSY，mprotect 落地后才改成终态；别的线程见 BUSY 就等）：
//   设只读：NONE → BUSY → mprotect(只读) → PROT；解保护：PROT → BUSY → mprotect(可写) → NONE。
// 不变式：状态是 NONE 的页一定可写、是 PROT 的页一定只读。原先设只读是「先记 PROT、攒一段再 mprotect」，这段时间里另一线程的写前解保护
// 会把状态改回 NONE，随后攒批的 mprotect 落地 ⇒ 页只读而状态 NONE：游戏线程写它时缺页处理只回「重执行」永远空转；
// 宿主用系统调用往里读文件时 prep_write 看状态 NONE 跳过，系统调用不走缺页处理，直接 EFAULT、数据读不全。
// BUSY 最长持续 = 一次 mprotect 的时间（设只读时再加上给这一段逐页改状态的几次原子写）。等待有上限 BUSY_WAIT_MS，超限报红：
// 缺页处理里超限按「不是我们的页」返回，交给崩溃处理如实报崩，不静默空转。等待只读原子量、不拿任何锁。
// Order of page state and mprotect (the side changing protection first sets the state to BUSY and sets the final state only after mprotect has landed; other threads wait when they see BUSY):
//   set read-only: NONE -> BUSY -> mprotect(read-only) -> PROT; unprotect: PROT -> BUSY -> mprotect(writable) -> NONE.
// Invariant: a page whose state is NONE is always writable, and one whose state is PROT is always read-only. Setting read-only used to be "record PROT first, batch up a run, then mprotect"; during that time another thread's unprotect-before-write
// could set the state back to NONE, and then the batched mprotect landed => the page read-only with state NONE: when the game thread wrote to it the page-fault handler only returned "re-execute" and spun forever;
// when the host read a file into it with a system call, prep_write saw state NONE and skipped, the system call did not go through the page-fault handler and failed with EFAULT, leaving the data incomplete.
// BUSY lasts at most one mprotect (plus, when setting read-only, the few atomic writes that change the state of the pages in the run). The wait has an upper limit BUSY_WAIT_MS and reports red beyond it:
// in the page-fault handler, exceeding it returns "not our page" and lets the crash handler report the crash truthfully instead of spinning silently. The wait only reads atomics and takes no lock.
enum { PG_NONE = 0, PG_PROT = 1, PG_BUSY = 2 };
enum { BUSY_WAIT_MS = 2000 };
// 跟踪区间 = 各内存池（MemoryPoolInitialize 登记）。池销毁后复用 live=0 的槽，信号处理里无锁扫描。
// Tracked ranges = the memory pools (registered by MemoryPoolInitialize). After a pool is destroyed its live=0 slot is reused; the signal handler scans without locks.
#define MAX_RANGE 4096   // 原为 256：内存池多于它时超出的池不跟踪，里面的贴图每次取用都当成脏的重传（暗黑实测峰值见内存读数行的「内存池」；塞尔达约 300 个，踩过）。扫描只到已用的槽数，容量大不增加开销 | was 256: with more memory pools than that the excess pools are untracked and their textures are treated as dirty and re-uploaded on every use (for Diablo's measured peak see "memory pools" in the memory readout line; Zelda has about 300 and hit this). The scan only covers slots in use, so a larger capacity costs nothing
// [ETERNAL] broken: an mprotect on this range failed, so its pages' protection can no longer be trusted to catch every write:
// nvn_dirty_since reports the whole range as written (always re-upload) and nvn_dirty_protect leaves it alone. The range stays
// live and the fault hook still serves it (pages that are read-only keep faulting into it and are opened as before).
// [ETERNAL xlat] blk: per block of 64 pages the newest gen of any page in it (atomic max, written where gen is), so nvn_dirty_since
// skips 64 unwritten pages with one load (DM_DIRTY_SUMMARY, default 1; 0 = the page loop; 2 = both, a disagreement logged in red).
typedef struct { uintptr_t base, end; _Atomic uint8_t *state; _Atomic uint64_t *gen; _Atomic uint64_t *blk; size_t cap; _Atomic int live, broken; } range_t;
static range_t g_r[MAX_RANGE];
static _Atomic int g_nr;
static uintptr_t g_pg, g_shift;
static _Atomic uint64_t g_now = 1;
static _Atomic uint64_t g_faults, g_preps;
static _Atomic uint64_t g_resets, g_reset_pages, g_reset_stale;   // [ETERNAL] nvn_dirty_reset_pages: calls, tracked pages reset, of which the tracker thought read-only
static _Atomic uint64_t g_adds_total;
static _Atomic int g_live, g_live_peak;   // 在册的池数与峰值（内存读数行用） | number of registered pools and peak (for the memory readout line)
void nvn_dirty_stat(int *live, int *peak, int *cap) { *live = atomic_load(&g_live); *peak = atomic_load(&g_live_peak); *cap = MAX_RANGE; }
static _Atomic int g_overflow_logged;
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // 建池 / 销池（客体线程，可能并发）互斥选槽；缺页处理路径不碰它 | Pool creation / destruction (guest threads, possibly concurrent) pick slots under a mutex; the page-fault handling path does not touch it
static _Atomic uint64_t g_mp_calls, g_mp_pages, g_mp_ticks;   // 本模块的 mprotect：调用次数、覆盖页数、耗时（mach 时基，缺页路径里也安全） | This module's mprotect: call count, pages covered, time spent (mach timebase, safe in the page-fault path too)
// [ETERNAL] Returns 0 or the errno of a failed mprotect (ENOMEM once the kernel runs out of VMAs / mapping metadata while splitting
// a region): callers publish the new page state only after success. The first failure is reported once with write(2), which
// is async-signal-safe (this also runs in the fault handler).
static _Atomic uint64_t g_mp_errors;
static _Atomic int g_mp_err_told;
static void say(char **o, const char *s) { while (*s) *(*o)++ = *s++; }
static void say_num(char **o, uint64_t v, unsigned base) { char t[24]; int n = 0; do { t[n++] = "0123456789abcdef"[v % base]; v /= base; } while (v); if (base == 16) say(o, "0x"); while (n) *(*o)++ = t[--n]; }
static void mp_told(uintptr_t a, size_t len, int prot, int err) {
    if (atomic_exchange(&g_mp_err_told, 1)) return;
    char b[256], *o = b; say(&o, "[dm] [RED] dirty-page tracker: mprotect "); say_num(&o, a, 16); say(&o, "+"); say_num(&o, len, 16);
    say(&o, prot & PROT_WRITE ? " RW" : " RO"); say(&o, " failed errno "); say_num(&o, (uint64_t)err, 10);
    say(&o, " (reported once; that range falls back to always-dirty)\n");
    ssize_t w = write(2, b, (size_t)(o - b)); (void)w;
}
// DM_DIRTY_MP_FAIL=<n> (fault injection, off by default): every n-th mprotect of this module fails with ENOMEM without being made
// (n = 1: all fail -> a game write to a protected page reaches the crash report; n = 2: the whole-range retry succeeds -> broken)
static unsigned g_mp_fail_every; static _Atomic unsigned g_mp_inject;
static int mp(uintptr_t a, size_t len, int prot) {
    uint64_t t = mach_absolute_time(); int rc, err;
    if (g_mp_fail_every && atomic_fetch_add(&g_mp_inject, 1) % g_mp_fail_every == g_mp_fail_every - 1) { rc = -1; err = ENOMEM; }
    else { rc = mprotect((void *)a, len, prot); err = rc ? errno : 0; }
    atomic_fetch_add(&g_mp_ticks, mach_absolute_time() - t); atomic_fetch_add(&g_mp_calls, 1); atomic_fetch_add(&g_mp_pages, len >> g_shift);
    if (err) { atomic_fetch_add(&g_mp_errors, 1); mp_told(a, len, prot, err); }
    return err;
}
// [ETERNAL] failed mprotect calls so far and the live ranges that fell back to always-dirty
void nvn_dirty_mp_errors(uint64_t *errors, int *broken_ranges) {
    int n = atomic_load(&g_nr), b = 0; for (int i = 0; i < n; i++) b += atomic_load(&g_r[i].live) && atomic_load(&g_r[i].broken);
    *errors = atomic_load(&g_mp_errors); *broken_ranges = b;
}

static mach_timebase_info_data_t g_tb;   // 首次登记池时取好（缺页路径里只做乘除） | Obtained when a pool is first registered (the fault path only multiplies and divides)
static _Atomic int g_busy_red;
// 等这一页离开 BUSY。返回 1 = 已离开；0 = 等过了上限（报红一次）。信号处理里可用：只有原子读、mach_absolute_time、sched_yield
// Wait for this page to leave BUSY. Returns 1 = it has left; 0 = waited past the limit (reported red once). Usable in a signal handler: only atomic reads, mach_absolute_time and sched_yield
static int busy_wait(range_t *r, uintptr_t p) {
    uint64_t t0 = 0;
    for (unsigned n = 1; atomic_load(&r->state[p]) == PG_BUSY; n++) {
        if (n & 0x3ff) continue;
        uint64_t now = mach_absolute_time(); if (!t0) t0 = now;
        if ((now - t0) * g_tb.numer / g_tb.denom > (uint64_t)BUSY_WAIT_MS * 1000000ull) {
            if (!atomic_exchange(&g_busy_red, 1)) LOG("【红】脏页跟踪：页 %p 停在「忙」超过 %d 毫秒（改保护的线程没走完），不再等", (void *)(r->base + (p << g_shift)), BUSY_WAIT_MS);
            return 0; }
        sched_yield();
    }
    return 1;
}
// [ETERNAL] bindless-events: ring of host ranges whose protection a game/host write has opened (so their gen moved). The translation
// thread reads it once per presented frame and visits only the images that overlap (xbg_game.cpp bindless::sync) instead of asking
// every mirrored texture. Lock-free and signal-safe (publishing runs inside the fault handler): a writer claims an index with one
// fetch_add and publishes the slot last (seq = index + 1); a reader that finds the slot overwritten reports the loss (-1) and the
// caller falls back to its full scan. Published AFTER the pages' gen moved and BEFORE the faulting write re-executes / the host
// write begins, so a write that has happened is always either in the ring or newer than the stamp a visitor compares with.
#define EV_CAP 16384   // power of 2; ~4.5 fault events a frame in a level, ~40k during a level load (loss = one full scan)
typedef struct { _Atomic uint64_t seq; _Atomic uintptr_t lo; _Atomic size_t len; } ev_slot;
static ev_slot g_ev[EV_CAP];
static _Atomic uint64_t g_ev_head;
void nvn_dirty_event_publish(const void *addr, size_t len) {
    uint64_t i = atomic_fetch_add_explicit(&g_ev_head, 1, memory_order_relaxed);
    ev_slot *e = &g_ev[i & (EV_CAP - 1)];
    atomic_store_explicit(&e->seq, 0, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&e->lo, (uintptr_t)addr, memory_order_relaxed); atomic_store_explicit(&e->len, len, memory_order_relaxed);
    atomic_store_explicit(&e->seq, i + 1, memory_order_release);
}
uint64_t nvn_dirty_event_head(void) { return atomic_load(&g_ev_head); }
// Reads events [*cursor, head) into out[0..max): returns how many (the cursor advances past them); -1: some were overwritten (or torn)
// before they were read - *cursor is set to the head and the caller must treat everything as changed. A slot whose writer is still
// publishing is waited for briefly, then left for the next call: its write has not happened yet (publishing precedes the write).
int nvn_dirty_event_read(uint64_t *cursor, nvn_dirty_ev *out, int max) {
    uint64_t head = atomic_load(&g_ev_head), c = *cursor;
    if (c > head) { *cursor = head; return -1; }
    if (head - c > EV_CAP) { *cursor = head; return -1; }
    int n = 0;
    while (c < head && n < max) {
        ev_slot *e = &g_ev[c & (EV_CAP - 1)]; uint64_t s; unsigned spin = 0;
        for (;;) { s = atomic_load_explicit(&e->seq, memory_order_acquire); if (s == c + 1) break; if (s > c + 1) { *cursor = head; return -1; } if (++spin > 20000) { *cursor = c; return n; } }
        uintptr_t lo = atomic_load_explicit(&e->lo, memory_order_relaxed); size_t len = atomic_load_explicit(&e->len, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (atomic_load_explicit(&e->seq, memory_order_relaxed) != c + 1) { *cursor = head; return -1; }
        out[n].lo = lo; out[n].len = len; n++; c++;
    }
    *cursor = c; return n;
}
static _Atomic int g_find_hint;   // [ETERNAL] last range found: most lookups hit the same pool again (signal-safe: atomics only)
static range_t *find(uintptr_t a) {
    int n = atomic_load(&g_nr), h = atomic_load_explicit(&g_find_hint, memory_order_relaxed);
    if (h < n && atomic_load_explicit(&g_r[h].live, memory_order_acquire) && a >= g_r[h].base && a < g_r[h].end) return &g_r[h];
    for (int i = 0; i < n; i++) if (atomic_load_explicit(&g_r[i].live, memory_order_acquire) && a >= g_r[i].base && a < g_r[i].end) { atomic_store_explicit(&g_find_hint, i, memory_order_relaxed); return &g_r[i]; }
    return NULL;
}
// 调用方已把状态从 PROT 改成 BUSY | The caller has already changed the state from PROT to BUSY
// [ETERNAL] Returns 1 when the page is writable afterwards. A failed page mprotect (splitting the VMA can fail with ENOMEM) is
// retried once over the whole range, which changes existing VMAs instead of creating new ones; on success the range is marked
// broken (always dirty: other pages in it may now be writable while their state still says PROT, harmless because prep_write
// and the fault hook simply re-open them). If that fails too the page goes back to PROT (it is still read-only) and 0 is
// returned: the fault path then lets the crash handler report it instead of re-executing the write forever.
// [ETERNAL] Pages [lo, hi) are BUSY (the caller's page plus neighbours it claimed); they are opened with one mprotect.
static int unprotect_run(range_t *r, uintptr_t lo, uintptr_t hi) {
    if (mp(r->base + (lo << g_shift), (hi - lo) << g_shift, PROT_READ | PROT_WRITE)) {
        if (mp(r->base, r->end - r->base, PROT_READ | PROT_WRITE)) { for (uintptr_t k = lo; k < hi; k++) atomic_store(&r->state[k], PG_PROT); return 0; }
        atomic_store(&r->broken, 1); nvn_dirty_event_publish((void *)r->base, r->end - r->base);   // [ETERNAL] bindless-events: the whole range stops being event-safe
    }
    uint64_t g = atomic_fetch_add(&g_now, 1) + 1;
    // [ETERNAL xlat] block summary first (a reader that sees the page's gen must not find its block older): atomic max, lock-free
    for (uintptr_t k = lo >> 6; k <= (hi - 1) >> 6; k++) { uint64_t o = atomic_load(&r->blk[k]); while (o < g && !atomic_compare_exchange_weak(&r->blk[k], &o, g)) {} }
    for (uintptr_t k = lo; k < hi; k++) { atomic_store(&r->gen[k], g); atomic_store(&r->state[k], PG_NONE); }
    return 1;
}
static int unprotect_page(range_t *r, uintptr_t p) { return unprotect_run(r, p, p + 1); }
// [ETERNAL] A game write fault opens the still-protected neighbours in its aligned block of DM_DIRTY_BLOCK pages (default 16 =
// 64 KiB with 4 KiB pages) together with it. Pool memory is dma-buf (zero-copy) mappings, whose VMAs the kernel does not merge
// back: every page opened alone between read-only neighbours stayed a VMA of its own (23.6k VMAs, 13.5k of them single 4 KiB
// pages on 30.10, growing with every page ever written towards vm.max_map_count, where mprotect fails with ENOMEM). Opening
// blocks splits ~16x fewer VMAs; the neighbours count as written (re-uploaded once more), never as clean.
static uintptr_t g_blk = 16;
static int unprotect_fault(range_t *r, uintptr_t p) {
    uintptr_t np = (r->end - r->base) >> g_shift, b0 = p & ~(g_blk - 1), b1 = b0 + g_blk < np ? b0 + g_blk : np, lo = p, hi = p + 1;
    while (lo > b0) { uint8_t st = PG_PROT; if (!atomic_compare_exchange_strong(&r->state[lo - 1], &st, PG_BUSY)) break; lo--; }
    while (hi < b1) { uint8_t st = PG_PROT; if (!atomic_compare_exchange_strong(&r->state[hi], &st, PG_BUSY)) break; hi++; }
    int ok = unprotect_run(r, lo, hi);
    if (ok) nvn_dirty_event_publish((void *)(r->base + (lo << g_shift)), (hi - lo) << g_shift);   // [ETERNAL] bindless-events
    return ok;
}
// [ETERNAL route B 1.5] DM_VK_NATIVE_TEXSIG=2 (host/hle_etr_vkn_tex.c) taps the faults it opens: the writer's pc / lr per write event.
// NULL otherwise (DM_VK_NATIVE=0: never set); called in the signal handler, after the event is published.
void (*nvn_dirty_fault_tap)(const void *addr, const void *uc);
static int on_fault(void *addr, int is_write, void *uc) {
    (void)uc;
    // A tracked page is never less than readable, so its faults are writes: is_write is not needed (and is always 0 where
    // the ucontext carries no ESR, e.g. LDPlayer's ARM translation on x86, which left such writes unhandled -> SIGSEGV)
    (void)is_write;
    range_t *r = find((uintptr_t)addr);
    if (!r) return 0;
    uintptr_t p = ((uintptr_t)addr - r->base) >> g_shift;
    uint8_t st = PG_PROT;
    if (atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) { if (!unprotect_fault(r, p)) return 0; atomic_fetch_add(&g_faults, 1);
        void (*tap)(const void *, const void *) = __atomic_load_n(&nvn_dirty_fault_tap, __ATOMIC_RELAXED); if (tap) tap(addr, uc);   // [ETERNAL route B 1.5]
        return 1; }   // [ETERNAL] still read-only: not handled
    if (st == PG_BUSY) return busy_wait(r, p);   // 别的线程正在改这页的保护：等它改完重执行（改成了只读就再缺页一次、走上面那一支） | Another thread is changing this page's protection: wait for it to finish and re-execute (if it became read-only, it faults once more and takes the branch above)
    return atomic_load(&r->gen[p]) != 0;   // 刚被别的线程解掉（本次缺页发生在解之前）：重执行；从未保护过的页不是我们的 | Just unprotected by another thread (this fault happened before the unprotect): re-execute; pages that were never protected are not ours
}
static void prep_write(void *addr, size_t len) {
    uintptr_t a = (uintptr_t)addr, e = a + len;
    while (len && a < e) {
        range_t *r = find(a);
        if (!r) { a = (a + g_pg) & ~(g_pg - 1); continue; }
        uintptr_t stop = e < r->end ? e : r->end; int opened = 0;
        for (uintptr_t p = (a - r->base) >> g_shift, q = (stop - 1 - r->base) >> g_shift; p <= q; p++) {
            for (;;) { uint8_t st = PG_PROT;   // 见 BUSY 等完要重看：对方可能是在设只读，等完这页是 PROT，照样得解 | After waiting out BUSY, look again: the other side may have been setting read-only, in which case the page is PROT after the wait and still has to be unprotected
                if (atomic_compare_exchange_strong(&r->state[p], &st, PG_BUSY)) { if (unprotect_page(r, p)) { atomic_fetch_add(&g_preps, 1); opened = 1; } break; }   // [ETERNAL] still read-only after a failure: the host write gets EFAULT (reported once)
                if (st != PG_BUSY || !busy_wait(r, p)) break; }
        }
        if (opened) nvn_dirty_event_publish((void *)a, stop - a);   // [ETERNAL] bindless-events: before the host write that follows
        a = stop;
    }
}

// Write-protect tracking needs a resumable SIGSEGV: under an ARM-on-x86 native bridge (LDPlayer's libhoudini) a handled fault
// resumes the guest at a wrong pc, so there pools stay untracked (treated as always dirty). DM_WRITE_PROTECT=1 / 0 forces it.
int nvn_dirty_disabled(void) {
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("DM_WRITE_PROTECT"); int off = 0;
        if (e && *e) off = *e == '0';
#ifdef __ANDROID__
        else { char b[PROP_VALUE_MAX] = ""; __system_property_get("ro.dalvik.vm.native.bridge", b); off = b[0] && strcmp(b, "0") != 0; }
#endif
        if (off) LOG("[nvn] write-protect tracking off (%s): dirty pages, wtrack and the vertex cache copy every use", e && *e ? "DM_WRITE_PROTECT=0" : "native bridge");
        v = off;
    }
    return v;
}
// [ETERNAL route B 3.4] DM_VK_NATIVE=1 + DM_VK_NATIVE_NONVN bit 16 (host/hle_etr_vkn_nonvn.c, set in route B's boot before any pool exists):
// page watching never starts - no fault hook, no range: a request is refused and counted (route B's census names it). dm_nvn_dirty_started:
// 1 once the tracker installed its fault hook (whoever asked first).
int dm_nvn_dirty_off, dm_nvn_dirty_started;
_Atomic uint64_t dm_nvn_dirty_refused;
void nvn_dirty_add_range(const void *mem, size_t size) {
    if (dm_nvn_dirty_off) { atomic_fetch_add(&dm_nvn_dirty_refused, 1); return; }
    if (nvn_dirty_disabled()) return;
    static int inited;
    if (!inited) { inited = 1; dm_nvn_dirty_started = 1; { const char *e = getenv("DM_DIRTY_MP_FAIL"); g_mp_fail_every = e ? (unsigned)atoi(e) : 0; e = getenv("DM_DIRTY_BLOCK"); if (e && atoi(e) > 0 && !(atoi(e) & (atoi(e) - 1))) g_blk = (uintptr_t)atoi(e); if (g_mp_fail_every) LOG("[nvn] DM_DIRTY_MP_FAIL=%u: every %u-th dirty-tracker mprotect fails (fault injection)", g_mp_fail_every, g_mp_fail_every); }
        g_pg = (uintptr_t)getpagesize(); g_shift = __builtin_ctzl(g_pg); mach_timebase_info(&g_tb); dm_fault_hook_register(on_fault); dm_guest_write_prep_register(prep_write); }
    atomic_fetch_add(&g_adds_total, 1);
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    int slot = -1;
    for (int i = 0; i < n; i++) if (!atomic_load_explicit(&g_r[i].live, memory_order_acquire)) { slot = i; break; }
    if (slot < 0) {
        if (n >= MAX_RANGE) {
            int expected = 0;
            if (atomic_compare_exchange_strong(&g_overflow_logged, &expected, 1)) LOG("【红】脏页跟踪区间已满（%d），池 %p 不跟踪", MAX_RANGE, mem);
            pthread_mutex_unlock(&g_slot_mu); return;
        }
        slot = n;
    }
    { int lv = atomic_fetch_add(&g_live, 1) + 1, pk = atomic_load(&g_live_peak); while (lv > pk && !atomic_compare_exchange_weak(&g_live_peak, &pk, lv)) {} }
    range_t *r = &g_r[slot];
    uintptr_t base = (uintptr_t)mem & ~(g_pg - 1), end = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    size_t np = (end - base) >> g_shift;
    _Atomic uint8_t *state = r->state;
    _Atomic uint64_t *gen = r->gen;
    _Atomic uint64_t *blk = r->blk;   // [ETERNAL xlat] block summary
    if (r->cap < np) {
        state = calloc(np, 1); gen = calloc(np, sizeof *gen); blk = calloc((np + 63) / 64, sizeof *blk);
        if (!state || !gen || !blk) die("脏页表分配失败（%zu 页）", np);
        // 旧数组不 free：信号处理里可能仍有极短暂的陈旧读者，泄漏量 = 每页 9 字节。
        // The old array is not freed: the signal handler may still have a very brief stale reader; leak = 9 bytes per page.
        r->cap = np;
    } else {
        memset((void *)state, 0, np); memset((void *)gen, 0, np * sizeof *gen); memset((void *)blk, 0, (np + 63) / 64 * sizeof *blk);
    }
    r->base = base; r->end = end; r->state = state; r->gen = gen; r->blk = blk; atomic_store(&r->broken, 0);
    if (slot == n) atomic_store(&g_nr, n + 1);
    atomic_store_explicit(&r->live, 1, memory_order_release);
    pthread_mutex_unlock(&g_slot_mu);
}
// 池销毁：先把仍受保护的页还原成可写（池内存归还游戏后可能另作他用），再标失效
// Pool destruction: first restore still-protected pages to writable (the pool memory may be reused for something else once returned to the game), then mark invalid
void nvn_dirty_remove_range(const void *mem) {
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = find((uintptr_t)mem);
    if (r) { prep_write((void *)r->base, r->end - r->base); atomic_store_explicit(&r->live, 0, memory_order_release); atomic_fetch_sub(&g_live, 1); }
    pthread_mutex_unlock(&g_slot_mu);
}
int nvn_dirty_tracked(const void *addr, size_t len) {
    range_t *r = find((uintptr_t)addr); return r && (uintptr_t)addr + len <= r->end;
}
// [ETERNAL] bindless-events: tracked and not broken = every write that opens one of its pages is announced in the event ring
int nvn_dirty_event_safe(const void *addr, size_t len) {
    range_t *r = find((uintptr_t)addr); return r && (uintptr_t)addr + len <= r->end && !atomic_load(&r->broken);
}
// [ETERNAL] The guest replaced the host pages behind [addr, addr+len) (hle_svc.c Map/UnmapPhysicalMemory: fresh private pages, then
// PROT_READ|PROT_WRITE) without a fault or a prep_write call, so a tracked page recorded as PROT may now be writable (the game's new
// contents are written without a fault and never noticed) and its gen does not show that the contents changed. For every live range
// overlapping the region this sets each page back to "not protected, written at generation ++now": the page goes PROT/NONE -> BUSY
// (so a concurrent nvn_dirty_protect on the translation thread either finishes first - we wait - or sees BUSY and leaves the page),
// is opened with an explicit PROT_READ|PROT_WRITE (unprotect_run: the state is published as NONE only after the page is writable, the
// invariant of the file header) and gets gen = ++g_now. Call it AFTER the remap and the zeroing, with the pages in their final (writable)
// state: a stamp taken before the call is older than the new gen, so the next check re-reads the new contents. It never touches a page
// outside a registered range, and takes g_slot_mu only (no pool is created or destroyed meanwhile; the fault path stays lock-free).
// apply = 0: only count (DM_ALIAS_TRACK_RESET=2 dry run). Returns the tracked pages covered; *stale = how many of them the tracker
// believed read-only (the hazard above); a page another thread kept BUSY past BUSY_WAIT_MS is skipped (reported once by busy_wait).
uint64_t nvn_dirty_reset_pages(const void *addr, size_t len, int apply, uint64_t *stale) {
    uint64_t seen = 0, prot = 0;
    if (!len || !g_pg || nvn_dirty_disabled()) { if (stale) *stale = 0; return 0; }
    uintptr_t a = (uintptr_t)addr & ~(g_pg - 1), e = ((uintptr_t)addr + len + g_pg - 1) & ~(g_pg - 1);
    pthread_mutex_lock(&g_slot_mu);
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) {
        range_t *r = &g_r[i];
        if (!atomic_load_explicit(&r->live, memory_order_acquire)) continue;
        uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end;
        if (lo >= hi) continue;
        uintptr_t p0 = (lo - r->base) >> g_shift, p1 = (hi - r->base) >> g_shift, run = p0; int open = 0;
        if (!apply) { for (uintptr_t p = p0; p < p1; p++) { uint8_t s = atomic_load(&r->state[p]); if (s != PG_BUSY) { seen++; prot += s == PG_PROT; } } continue; }
        for (uintptr_t p = p0; p <= p1; p++) {
            int took = 0;
            while (p < p1) {   // claim the page from NONE or PROT; a BUSY page is waited out (the other side only runs one mprotect)
                uint8_t s = atomic_load(&r->state[p]);
                if (s == PG_BUSY) { if (!busy_wait(r, p)) break; continue; }
                if (atomic_compare_exchange_strong(&r->state[p], &s, PG_BUSY)) { took = 1; seen++; prot += s == PG_PROT; break; }
            }
            if (took && !open) { run = p; open = 1; }
            // a run is opened with one mprotect; if even that fails the pages go back to PROT inside unprotect_run, which is wrong here
            // (they are writable): the range is marked broken instead (always dirty, never protected again)
            if (!took && open) { if (!unprotect_run(r, run, p)) atomic_store(&r->broken, 1); open = 0; }
        }
    }
    pthread_mutex_unlock(&g_slot_mu);
    if (apply && seen) nvn_dirty_event_publish((void *)a, e - a);   // [ETERNAL] bindless-events: the remapped contents are new
    if (apply) { atomic_fetch_add(&g_resets, 1); atomic_fetch_add(&g_reset_pages, seen); atomic_fetch_add(&g_reset_stale, prot); }
    if (stale) *stale = prot;
    return seen;
}
void nvn_dirty_reset_stats(uint64_t *calls, uint64_t *pages, uint64_t *stale) { *calls = atomic_load(&g_resets); *pages = atomic_load(&g_reset_pages); *stale = atomic_load(&g_reset_stale); }
// 设只读：先把页标成 BUSY，mprotect 落地后才标 PROT（次序与不变式见文件头的状态说明）
// Set read-only: mark the page BUSY first, and mark it PROT only after mprotect has landed (for the order and the invariant see the state notes at the top of the file)
void nvn_dirty_protect(const void *addr, size_t len) {
    if (!len || !nvn_dirty_tracked(addr, len)) return;
    range_t *r = find((uintptr_t)addr);
    if (atomic_load(&r->broken)) return;   // [ETERNAL] always dirty: no more protection here
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    // 连续置成 PROT 的页合成一次 mprotect（逐页调用在首传大贴图时一帧上千次；选角页启动帧 5：4888 次）。
    // 已是 PROT / BUSY 的页断开连续段：不重复保护，也不碰别的线程正在改的页
    // Consecutive pages set to PROT are merged into one mprotect (per-page calls ran to over a thousand per frame when large textures were first uploaded; character select, startup frame 5: 4888 calls).
    // Pages already PROT / BUSY break a run: they are not protected again, and pages another thread is changing are left alone
    uintptr_t run = 0; int open = 0;
    for (uintptr_t i = p; i <= q + 1; i++) {
        uint8_t st = PG_NONE;
        int took = i <= q && atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
        if (took && !open) { run = i; open = 1; }
        // [ETERNAL] A failed read-only mprotect leaves the run writable: its pages go back to NONE (the invariant holds) and the range
        // becomes broken, so writes there that never fault cannot leave stale content behind (nvn_dirty_since reports it written).
        if (!took && open) { int bad = mp(r->base + (run << g_shift), (i - run) << g_shift, PROT_READ); if (bad) { atomic_store(&r->broken, 1); nvn_dirty_event_publish((void *)r->base, r->end - r->base); }   // [ETERNAL] bindless-events
                             for (uintptr_t k = run; k < i; k++) atomic_store(&r->state[k], bad ? PG_NONE : PG_PROT); open = 0; }
    }
}
uint64_t nvn_dirty_now(void) { return atomic_load(&g_now); }
static int dirty_summary_mode(void) { static int m = -1; if (m < 0) { const char *e = getenv("DM_DIRTY_SUMMARY"); m = e ? atoi(e) : 1; LOG("[nvn] DM_DIRTY_SUMMARY=%d (nvn_dirty_since: 64-page block summary; 0 page loop, 2 verify)", m); } return m; }
static _Atomic uint64_t g_sum_bad;
static int since_pages(range_t *r, uintptr_t p, uintptr_t q, uint64_t stamp) { for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) return 1; return 0; }
static int since_blocks(range_t *r, uintptr_t p, uintptr_t q, uint64_t stamp) {
    for (uintptr_t i = p; i <= q;) {
        if (!(i & 63) && i + 63 <= q) { if (atomic_load(&r->blk[i >> 6]) <= stamp) { i += 64; continue; } }   // a whole block unwritten since the stamp
        if (atomic_load(&r->gen[i]) > stamp) return 1;
        ++i;
    }
    return 0;
}
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) {
    if (!len) return 0;
    // [ETERNAL xlat] one range lookup (was nvn_dirty_tracked + find: two linear scans when the hint misses)
    range_t *r = find((uintptr_t)addr);
    if (!r || (uintptr_t)addr + len > r->end) return 1;   // 未跟踪时保守视为脏，宁可多传也不显示旧内容 | When untracked, conservatively treat as dirty: better to upload more than to show stale content
    if (atomic_load(&r->broken)) return 1;   // [ETERNAL] an mprotect on this range failed: protection no longer catches every write
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    // 上传前最后一次写的代号 ≤ 戳；之后的写必 > 戳 | The generation of the last write before upload is <= the stamp; any later write must be > the stamp
    const int m = dirty_summary_mode();
    if (!m || !r->blk) return since_pages(r, p, q, stamp);
    const int fast = since_blocks(r, p, q, stamp);
    if (m == 2) { const int slow = since_pages(r, p, q, stamp); if (slow != fast && atomic_fetch_add(&g_sum_bad, 1) < 8) LOG("【红】[nvn] DM_DIRTY_SUMMARY verify: %p+%zu stamp %llu: blocks %d pages %d", addr, len, (unsigned long long)stamp, fast, slow); return slow; }
    return fast;
}
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total) {
    int n = atomic_load(&g_nr), active = 0;
    for (int i = 0; i < n; i++) active += atomic_load_explicit(&g_r[i].live, memory_order_acquire) != 0;
    *live = active; *used_slots = n; *adds_total = atomic_load(&g_adds_total);
}
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps) { *faults = atomic_load(&g_faults); *preps = atomic_load(&g_preps); }
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns) {
    static mach_timebase_info_data_t tb; if (!tb.denom) mach_timebase_info(&tb);
    *calls = atomic_load(&g_mp_calls); *pages = atomic_load(&g_mp_pages); *ns = atomic_load(&g_mp_ticks) * tb.numer / tb.denom;
}
// [DOOM] Writer/reader exclusion for CPU texel writes vs. the renderer's partial re-upload (see nvn_dirty.h). Without it a
// re-upload can race a WriteTexels on another thread: it protects and reads while the writer is mid-memcpy (torn page for
// one submission), and a page that was BUSY during protect stays writable with gen <= the new stamp, so the rest of that
// write is never re-uploaded. One plain mutex: WriteTexels calls are short (one VT page) and uncontended almost always.
static pthread_mutex_t g_texel_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_texel_on = -1;
int nvn_texel_sync_on(void) { if (g_texel_on < 0) { const char *e = getenv("DM_GFX_VT_ATOMIC"); g_texel_on = e && atoi(e) ? 1 : 0; LOG("[nvn] DM_GFX_VT_ATOMIC=%d (WriteTexels vs partial re-upload exclusion)", g_texel_on); } return g_texel_on; }
void nvn_texel_lock(void) { pthread_mutex_lock(&g_texel_mu); }
void nvn_texel_unlock(void) { pthread_mutex_unlock(&g_texel_mu); }
// [ETERNAL] crash report: every tracked range (live or not) that holds addr, with the page's state and stamp
void nvn_dirty_describe(const void *addr) {
    uintptr_t a = (uintptr_t)addr; int n = atomic_load(&g_nr), shown = 0;
    for (int i = 0; i < n; i++) if (a >= g_r[i].base && a < g_r[i].end) {
        uintptr_t p = (a - g_r[i].base) >> g_shift; shown++;
        fprintf(stderr, "[dm]   dirty range %d %#lx-%#lx live %d broken %d: page state %u gen %llu (mprotect errors %llu)\n", i, (unsigned long)g_r[i].base, (unsigned long)g_r[i].end,
                (int)atomic_load(&g_r[i].live), (int)atomic_load(&g_r[i].broken), (unsigned)atomic_load(&g_r[i].state[p]), (unsigned long long)atomic_load(&g_r[i].gen[p]), (unsigned long long)atomic_load(&g_mp_errors));
    }
    if (!shown) fprintf(stderr, "[dm]   no dirty-tracker range holds %p (%d ranges)\n", addr, n);
}
