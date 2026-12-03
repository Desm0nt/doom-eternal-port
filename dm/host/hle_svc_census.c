// [6.1 3.12] The gate census: hle_svc_census.h. DM_SVC_CENSUS=1 (default 0). Every 10 s with [vkn] frame/10s (frames of the window):
//   [os] gate/10s [6.1]: gate entries a frame (SVCs, cntpct / cntvct reads), the SVCs by count a frame (time in them a frame, avg us)
//   [os] nativeos/10s [6.1]: the DM_NATIVE_OS primitives a frame (hle_nativeos.c)
//   [os] G/10s [6.1]: the scheduler lock (hle_thread.c dm_thread_g_census)
//   [os] svc direct/10s [6.2]: the SVCs that went to their host functions without the gate (DM_NATIVE_SVC, hle_nsvc.c), by number and by caller
// and, when DM_HLECOUNT is set, the HLE entries a frame by name (hle_count.c) with the TSV rewritten (a force-stop never reaches exit).
#include "dm.h"
#include "hle_svc_census.h"
int dm_nsvc_on(void) __attribute__((weak));   // [6.2] hle_nsvc.c (weak: tests that link this file without it)
#include <string.h>

static const char *sc_svc_name(int n) {
    switch (n) {
    case 0x01: return "SetHeapSize"; case 0x02: return "SetMemoryPermission"; case 0x03: return "SetMemoryAttribute"; case 0x04: return "MapMemory";
    case 0x05: return "UnmapMemory"; case 0x06: return "QueryMemory"; case 0x07: return "ExitProcess"; case 0x08: return "CreateThread";
    case 0x09: return "StartThread"; case 0x0A: return "ExitThread"; case 0x0B: return "SleepThread"; case 0x0C: return "GetThreadPriority";
    case 0x0D: return "SetThreadPriority"; case 0x0E: return "GetThreadCoreMask"; case 0x0F: return "SetThreadCoreMask";
    case 0x10: return "GetCurrentProcessorNumber"; case 0x11: return "SignalEvent"; case 0x12: return "ClearEvent"; case 0x13: return "MapSharedMemory";
    case 0x14: return "UnmapSharedMemory"; case 0x15: return "CreateTransferMemory"; case 0x16: return "CloseHandle"; case 0x17: return "ResetSignal";
    case 0x18: return "WaitSynchronization"; case 0x19: return "CancelSynchronization"; case 0x1A: return "ArbitrateLock"; case 0x1B: return "ArbitrateUnlock";
    case 0x1C: return "WaitProcessWideKeyAtomic"; case 0x1D: return "SignalProcessWideKey"; case 0x1E: return "GetSystemTick"; case 0x1F: return "ConnectToNamedPort";
    case 0x21: return "SendSyncRequest"; case 0x22: return "SendSyncRequestWithUserBuffer"; case 0x24: return "GetProcessId"; case 0x25: return "GetThreadId";
    case 0x26: return "Break"; case 0x27: return "OutputDebugString"; case 0x29: return "GetInfo"; case 0x2C: return "MapPhysicalMemory";
    case 0x2D: return "UnmapPhysicalMemory"; case 0x32: return "SetThreadActivity"; case 0x34: return "WaitForAddress"; case 0x35: return "SignalToAddress";
    case 0x40: return "CreateSession"; case 0x43: return "ReplyAndReceive"; case 0x45: return "CreateEvent"; case 0x50: return "CreateSharedMemory";
    case 0x51: return "MapTransferMemory"; case 0x52: return "UnmapTransferMemory";
    default: return n >= 0x80 ? "host call" : "?";
    }
}
const char *dm_sc_svc_name(int num) { return sc_svc_name(num); }
// [6.2 3.12] the direct SVCs by caller: key = the wrapper's return address << 8 | the SVC number, open addressing, never removed (the
// SDK has a few dozen call sites of the wrappers); a window takes the counts with exchange
#define SC_CALLERS 1024
static _Atomic uint64_t g_ck[SC_CALLERS], g_cn[SC_CALLERS], g_c_lost;
void dm_sc_svcd_caller(int num, uint64_t lr) {
    const uint64_t key = lr << 8 | (uint64_t)(num & 0xff);
    unsigned h = (unsigned)((key * 0x9E3779B97F4A7C15ull) >> 54);
    for (int p = 0; p < 32; p++, h = (h + 1) & (SC_CALLERS - 1)) {
        uint64_t k = atomic_load_explicit(&g_ck[h], memory_order_acquire);
        if (!k && atomic_compare_exchange_strong(&g_ck[h], &k, key)) k = key;
        if (k == key) { atomic_fetch_add_explicit(&g_cn[h], 1, memory_order_relaxed); return; }
    }
    atomic_fetch_add_explicit(&g_c_lost, 1, memory_order_relaxed);
}
static void sc_sum(uint64_t *svc_n, uint64_t *svc_ns, uint64_t *k, uint64_t *svcd_n, uint64_t *svcd_ns) {
    memset(svc_n, 0, 256 * sizeof *svc_n); memset(svc_ns, 0, 256 * sizeof *svc_ns); memset(k, 0, SC_N * sizeof *k);
    memset(svcd_n, 0, 128 * sizeof *svcd_n); memset(svcd_ns, 0, 128 * sizeof *svcd_ns);
    for (int s = 0; s < 16; s++) {
        for (int i = 0; i < 256; i++) { svc_n[i] += atomic_load_explicit(&dm_sc[s].svc_n[i], memory_order_relaxed); svc_ns[i] += atomic_load_explicit(&dm_sc[s].svc_ns[i], memory_order_relaxed); }
        for (int i = 0; i < 128; i++) { svcd_n[i] += atomic_load_explicit(&dm_sc[s].svcd_n[i], memory_order_relaxed); svcd_ns[i] += atomic_load_explicit(&dm_sc[s].svcd_ns[i], memory_order_relaxed); }
        for (int i = 0; i < SC_N; i++) k[i] += atomic_load_explicit(&dm_sc[s].k[i], memory_order_relaxed);
    }
}
// the top 12 by count of a window's deltas (n entries) into top[], returns how many
static int sc_top(const uint64_t *d, int n, int *top) {
    int nt = 0;
    for (int i = 0; i < n; i++) {
        if (!d[i]) continue;
        int at;
        if (nt < 12) at = nt++; else if (d[i] > d[top[11]]) at = 11; else continue;
        top[at] = i;
        for (int j = at; j > 0 && d[top[j]] > d[top[j - 1]]; j--) { const int x = top[j]; top[j] = top[j - 1]; top[j - 1] = x; }
    }
    return nt;
}
static int sc_list(char *b, size_t cap, const uint64_t *d_n, const uint64_t *d_ns, const int *top, int nt, double fr) {
    int o = 0; b[0] = 0;
    for (int j = 0; j < nt && o < (int)cap - 160; j++) {
        const int i = top[j];
        o += snprintf(b + o, cap - (size_t)o, "%s%#x %s %.2f (%.3f ms, %.1f us each%s)", j ? "; " : "", i, sc_svc_name(i), d_n[i] / fr, d_ns[i] / fr / 1e6,
                      d_ns[i] / 1e3 / (double)d_n[i], i == 0x0B ? ", sleeps and yields" : "");
    }
    return o;
}
// the direct SVCs' busiest callers of the window (the counts are taken), "sdk+0x... 0xb SleepThread 4.10; ..."
static void sc_callers(char *b, size_t cap, double fr) {
    struct { uint64_t n, key; } top[8] = {{0, 0}};
    for (int i = 0; i < SC_CALLERS; i++) {
        const uint64_t key = atomic_load_explicit(&g_ck[i], memory_order_acquire); if (!key) continue;
        const uint64_t n = atomic_exchange_explicit(&g_cn[i], 0, memory_order_relaxed); if (!n) continue;
        for (int k = 0; k < 8; k++) if (n > top[k].n) { memmove(&top[k + 1], &top[k], (size_t)(7 - k) * sizeof top[0]); top[k].n = n; top[k].key = key; break; }
    }
    int o = 0; b[0] = 0;
    for (int k = 0; k < 8 && top[k].n && o < (int)cap - 120; k++) {
        const uint64_t lr = top[k].key >> 8; const int num = (int)(top[k].key & 0xff);
        module_t *m = module_of((const void *)(uintptr_t)lr);
        if (m) o += snprintf(b + o, cap - (size_t)o, "%s%s+%#llx %#x %s %.2f", k ? "; " : "", m->name, (unsigned long long)(lr - (uint64_t)(uintptr_t)m->base), num, sc_svc_name(num), top[k].n / fr);
        else o += snprintf(b + o, cap - (size_t)o, "%s%#llx %#x %s %.2f", k ? "; " : "", (unsigned long long)lr, num, sc_svc_name(num), top[k].n / fr);
    }
}
void hlecount_census(double frames);   // hle_count.c (DM_HLECOUNT)
void dm_svc_census(uint64_t frames) {
    if (!dm_sc_enabled() || !frames) return;
    static uint64_t p_n[256], p_ns[256], p_k[SC_N], p_dn[128], p_dns[128]; static int have;
    uint64_t n[256], ns[256], k[SC_N], dn[128], dns[128]; sc_sum(n, ns, k, dn, dns);
    const double fr = (double)frames;
    if (have) {
        uint64_t d_n[256], d_ns[256], d_k[SC_N], svc = 0, svc_ns = 0, dd_n[128], dd_ns[128], svcd = 0, svcd_ns = 0;
        for (int i = 0; i < 256; i++) { d_n[i] = n[i] - p_n[i]; d_ns[i] = ns[i] - p_ns[i]; svc += d_n[i]; svc_ns += d_ns[i]; }
        for (int i = 0; i < 128; i++) { dd_n[i] = dn[i] - p_dn[i]; dd_ns[i] = dns[i] - p_dns[i]; svcd += dd_n[i]; svcd_ns += dd_ns[i]; }
        for (int i = 0; i < SC_N; i++) d_k[i] = k[i] - p_k[i];
        int top[12], nt = sc_top(d_n, 256, top);
        char b[1600]; sc_list(b, sizeof b, d_n, d_ns, top, nt, fr);
        const uint64_t gates = svc + d_k[SC_GATE_CNTPCT] + d_k[SC_GATE_CNTVCT];
        LOG("[os] gate/10s [6.1] (DM_SVC_CENSUS): %llu frames; gate entries a frame %.1f (SVC %.1f, %.3f ms in them; cntpct reads %.1f, cntvct %.1f); SleepThread yields %.2f; "
            "direct SVCs a frame %.1f ([6.2] DM_NATIVE_SVC, next line); SVCs through the gate by count a frame: %s", (unsigned long long)frames, gates / fr, svc / fr, svc_ns / fr / 1e6,
            d_k[SC_GATE_CNTPCT] / fr, d_k[SC_GATE_CNTVCT] / fr, d_k[SC_YIELD] / fr, svcd / fr, nt ? b : "none");
        {   // [6.2 3.12] the SVCs that went to their host functions directly, and from where
            int dtop[12], dnt = sc_top(dd_n, 128, dtop); char db[1600], cb[900];
            sc_list(db, sizeof db, dd_n, dd_ns, dtop, dnt, fr); sc_callers(cb, sizeof cb, fr);
            const uint64_t lost = atomic_exchange(&g_c_lost, 0);
            LOG("[os] svc direct/10s [6.2] (DM_NATIVE_SVC=%d): direct SVCs a frame %.1f (%.3f ms in them) by count: %s; busiest callers a frame (the wrapper's return address): %s%s",
                dm_nsvc_on ? dm_nsvc_on() : 0, svcd / fr, svcd_ns / fr / 1e6, dnt ? db : "none", cb[0] ? cb : "none", lost ? " (caller table full: some lost)" : "");
        }
        LOG("[os] nativeos/10s [6.1] (a frame): critical sections entered %.1f (mutexes and the objects' own; missed the first try %.2f, futex sleeps %.2f); condition waits %.2f, signals %.2f, broadcasts %.2f; "
            "semaphore acquires %.2f (sleeps %.2f, woken to a count of 0 %.2f), releases %.2f (with no waiter %.2f, threads woken %.2f); "
            "event signals %.2f, waits %.2f (sleeps %.2f, woken to a clear event %.2f); rw locks %.2f (sleeps %.2f); op ring entries %.1f",
            d_k[SC_LOCK] / fr, d_k[SC_LOCK_SLOW] / fr, d_k[SC_LOCK_SLEEP] / fr, d_k[SC_CV_WAIT] / fr, d_k[SC_CV_SIGNAL] / fr, d_k[SC_CV_BCAST] / fr,
            d_k[SC_SEM_ACQ] / fr, d_k[SC_SEM_SLEEP] / fr, d_k[SC_SEM_SPURIOUS] / fr, d_k[SC_SEM_REL] / fr, d_k[SC_SEM_REL_NOWAIT] / fr, d_k[SC_SEM_WAKE] / fr,
            d_k[SC_EV_SIG] / fr, d_k[SC_EV_WAIT] / fr, d_k[SC_EV_SLEEP] / fr, d_k[SC_EV_SPURIOUS] / fr, d_k[SC_RW] / fr, d_k[SC_RW_SLEEP] / fr, d_k[SC_OPS_RING] / fr);
        dm_thread_g_census(fr);
        if (getenv("DM_HLECOUNT")) hlecount_census(fr);
    } else dm_thread_g_census(0);   // (the first window only starts the counts)
    memcpy(p_n, n, sizeof p_n); memcpy(p_ns, ns, sizeof p_ns); memcpy(p_k, k, sizeof p_k); memcpy(p_dn, dn, sizeof p_dn); memcpy(p_dns, dns, sizeof p_dns); have = 1;
}
