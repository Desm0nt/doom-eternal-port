// [ETERNAL route B acache 3.12] The lazy ASTC cache of the GPU BC route on the device's flash (vkn_acache.h: key, files, switches).
// No Vulkan here: keys, the index table, the segment files, the writer thread.
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_acache.h"
#include "vkn.h"
#include "vkn_astc.h"   // vkn_astc_sanitize (KB TEX-04)
#define XXH_INLINE_ALL
#include "../../third_party/xxhash/xxhash.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX __ATOMIC_RELAXED
enum { HDR = 64, VERSION = 1, PATHB = 640 };
typedef struct rec_t { vkn_acache_key k; uint32_t seg, bytes; uint64_t off, sum; uint32_t op, check; } rec_t;
_Static_assert(sizeof(rec_t) == 64, "acache record layout");
typedef struct seg_t { uint32_t id; int fd; uint64_t bytes, live; atomic_int readers; } seg_t;
typedef struct ent_t { vkn_acache_key k; uint64_t off, sum; seg_t *seg; uint32_t bytes; uint8_t st; } ent_t;   // st: 0 empty, 1 used, 2 deleted
typedef struct item_t { struct item_t *next; vkn_acache_key k; const void *data; uint64_t bytes; void (*done)(void *); void *ctx; int promote; } item_t;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER, g_idle = PTHREAD_COND_INITIALIZER;
static atomic_int g_state;                 // 0 undecided, 1 on, 2 verify, -1 off
static char g_dir[PATHB];
static uint64_t g_limit, g_seg_max, g_qmax, g_free_min;
static ent_t *g_tab; static uint32_t g_cap, g_used, g_tomb;
static seg_t **g_seg; static uint32_t g_nseg, g_segcap; static uint64_t g_total;
static int g_ifd = -1; static uint64_t g_irecs;   // index file: fd (append), records in it
static item_t *g_qh, *g_qt; static uint64_t g_qbytes; static int g_busy, g_stop, g_thr_on, g_paused;
static pthread_t g_thr;
static vkn_acache_stats g_st;              // counters: atomics (RLX); the "now" fields under g_mu

static void cnt(uint64_t *c, uint64_t v) { __atomic_add_fetch(c, v, RLX); }
static uint64_t al16(uint64_t n) { return (n + 15) & ~15ull; }
static uint32_t rec_check(const rec_t *r) { return (uint32_t)XXH3_64bits(r, offsetof(rec_t, check)); }

// ---- keys ----
uint64_t vkn_acache_hash64(const void *p, uint64_t n, uint64_t seed) { return XXH3_64bits_withSeed(p, (size_t)n, seed); }
void vkn_acache_key_of(vkn_acache_key *k, const void *bc, uint64_t n, uint32_t nvn, uint32_t w, uint32_t h, uint32_t code) {
    const uint64_t t0 = vkn_now_ns();
    const XXH128_hash_t x = XXH3_128bits(bc, (size_t)n);
    memset(k, 0, sizeof *k);
    k->h0 = x.low64; k->h1 = x.high64; k->w = w; k->h = h; k->nvn = (uint16_t)nvn; k->fmtv = VKN_ACACHE_FORMAT; k->code = code;
    cnt(&g_st.keys, 1); cnt(&g_st.key_bytes, n); cnt(&g_st.key_ns, vkn_now_ns() - t0);
}

// ---- the index table (g_mu): open addressing over h0, deleted slots kept until a rehash ----
static int key_eq(const vkn_acache_key *a, const vkn_acache_key *b) { return !memcmp(a, b, sizeof *a); }
static ent_t *tab_find(const vkn_acache_key *k) {
    if (!g_cap) return NULL;
    for (uint32_t i = (uint32_t)(k->h0 ^ (k->h0 >> 29)) & (g_cap - 1), n = 0; n < g_cap; i = (i + 1) & (g_cap - 1), n++) {
        ent_t *e = &g_tab[i];
        if (!e->st) return NULL;
        if (e->st == 1 && key_eq(&e->k, k)) return e;
    }
    return NULL;
}
static int tab_rehash(uint32_t cap) {
    ent_t *n = (ent_t *)calloc(cap, sizeof *n); if (!n) return -1;
    ent_t *o = g_tab; const uint32_t oc = g_cap;
    g_tab = n; g_cap = cap; g_used = 0; g_tomb = 0;
    for (uint32_t i = 0; i < oc; i++) if (o[i].st == 1) {
        uint32_t j = (uint32_t)(o[i].k.h0 ^ (o[i].k.h0 >> 29)) & (cap - 1);
        while (n[j].st) j = (j + 1) & (cap - 1);
        n[j] = o[i]; g_used++;
    }
    free(o);
    return 0;
}
static ent_t *tab_put(const vkn_acache_key *k, int *existed) {   // the slot of k (existing, else a fresh used one); NULL = no memory
    ent_t *e = tab_find(k);
    if (existed) *existed = e != NULL;
    if (e) return e;
    if ((uint64_t)(g_used + g_tomb + 1) * 10 > (uint64_t)g_cap * 7 && tab_rehash(g_cap ? (g_used * 2 + 2 > g_cap ? g_cap * 2 : g_cap) : 1024)) return NULL;
    uint32_t i = (uint32_t)(k->h0 ^ (k->h0 >> 29)) & (g_cap - 1);
    while (g_tab[i].st == 1) i = (i + 1) & (g_cap - 1);
    e = &g_tab[i];
    if (e->st == 2) g_tomb--;
    memset(e, 0, sizeof *e); e->k = *k; e->st = 1; g_used++;
    return e;
}
static void tab_del(ent_t *e) { if (e->seg) e->seg->live -= e->bytes; e->st = 2; e->seg = NULL; g_used--; g_tomb++; }

// ---- files ----
static void seg_path(char *out, size_t n, uint32_t id) { snprintf(out, n, "%s/seg-%08u.bin", g_dir, id); }
static void dir_path(char *out, size_t n, const char *name) { snprintf(out, n, "%s/%s", g_dir, name); }
static int mkdirs(const char *p) {
    char b[PATHB]; snprintf(b, sizeof b, "%s", p);
    for (char *s = b + 1; *s; s++) if (*s == '/') { *s = 0; if (mkdir(b, 0770) && errno != EEXIST) return -1; *s = '/'; }
    return mkdir(b, 0770) && errno != EEXIST ? -1 : 0;
}
static int pwrite_all(int fd, const void *p, uint64_t n, uint64_t off) {
    const uint8_t *b = (const uint8_t *)p;
    while (n) { const ssize_t k = pwrite(fd, b, n > (1u << 30) ? (1u << 30) : (size_t)n, (off_t)off); if (k < 0 && errno == EINTR) continue; if (k <= 0) return -1; b += k; n -= (uint64_t)k; off += (uint64_t)k; }
    return 0;
}
static int pread_all(int fd, void *p, uint64_t n, uint64_t off) {
    uint8_t *b = (uint8_t *)p;
    while (n) { const ssize_t k = pread(fd, b, n > (1u << 30) ? (1u << 30) : (size_t)n, (off_t)off); if (k < 0 && errno == EINTR) continue; if (k <= 0) return -1; b += k; n -= (uint64_t)k; off += (uint64_t)k; }
    return 0;
}
static int write_all(int fd, const void *p, uint64_t n) {
    const uint8_t *b = (const uint8_t *)p;
    while (n) { const ssize_t k = write(fd, b, (size_t)n); if (k < 0 && errno == EINTR) continue; if (k <= 0) return -1; b += k; n -= (uint64_t)k; }
    return 0;
}
static void hdr_of(uint8_t h[HDR]) { memset(h, 0, HDR); memcpy(h, "DMAC", 4); const uint32_t v[2] = {VERSION, sizeof(rec_t)}; memcpy(h + 4, v, 8); }
static seg_t *seg_by_id(uint32_t id) {   // (g_mu) the list is sorted by id
    uint32_t lo = 0, hi = g_nseg;
    while (lo < hi) { const uint32_t m = (lo + hi) / 2; if (g_seg[m]->id < id) lo = m + 1; else hi = m; }
    return lo < g_nseg && g_seg[lo]->id == id ? g_seg[lo] : NULL;
}
static int seg_add(seg_t *s) {   // (g_mu) appended: ids only grow
    if (g_nseg == g_segcap) { const uint32_t nc = g_segcap ? g_segcap * 2 : 16; seg_t **n = (seg_t **)realloc(g_seg, sizeof *n * nc); if (!n) return -1; g_seg = n; g_segcap = nc; }
    g_seg[g_nseg++] = s;
    return 0;
}
static int seg_cmp(const void *a, const void *b) { const uint32_t x = (*(seg_t *const *)a)->id, y = (*(seg_t *const *)b)->id; return x < y ? -1 : x > y; }
static void seg_close(seg_t *s, int unlink_it) {   // no reader may be inside (caller waited)
    if (s->fd >= 0) close(s->fd);
    if (unlink_it) { char p[PATHB + 32]; seg_path(p, sizeof p, s->id); unlink(p); }
    free(s);
}

// Rewrites index.bin from `n` records (index.part -> fsync -> rename) and reopens it for appends. The caller is the only appender
// (load under g_mu, or the writer thread). 0 = ok.
static int index_rewrite(const rec_t *r, uint64_t n) {
    char part[PATHB + 32], path[PATHB + 32]; dir_path(part, sizeof part, "index.part"); dir_path(path, sizeof path, "index.bin");
    const int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660); if (fd < 0) return -1;
    uint8_t h[HDR]; hdr_of(h);
    int ok = !write_all(fd, h, HDR) && (!n || !write_all(fd, r, n * sizeof *r)) && !fsync(fd);
    ok = !close(fd) && ok;
    if (!ok || rename(part, path)) { unlink(part); return -1; }
    const int nfd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (nfd < 0) return -1;
    pthread_mutex_lock(&g_mu);
    const int old = g_ifd; g_ifd = nfd; g_irecs = n;
    pthread_mutex_unlock(&g_mu);
    if (old >= 0) close(old);
    cnt(&g_st.compactions, 1);
    return 0;
}
static rec_t *live_records(uint64_t *n) {   // (g_mu) a record per live entry
    rec_t *r = (rec_t *)malloc(sizeof *r * (g_used ? g_used : 1)); *n = 0; if (!r) return NULL;
    for (uint32_t i = 0; i < g_cap; i++) if (g_tab[i].st == 1 && g_tab[i].seg) {
        rec_t *o = &r[(*n)++]; memset(o, 0, sizeof *o);
        o->k = g_tab[i].k; o->seg = g_tab[i].seg->id; o->bytes = g_tab[i].bytes; o->off = g_tab[i].off; o->sum = g_tab[i].sum; o->op = 1; o->check = rec_check(o);
    }
    return r;
}

// Once (g_mu): segments by readdir, then the index records over them. Returns the records dropped.
static uint64_t load_locked(char *why, size_t wn) {
    DIR *d = opendir(g_dir);
    if (d) {
        struct dirent *de; unsigned id; char tail;
        while ((de = readdir(d))) {
            if (sscanf(de->d_name, "seg-%8u.bi%c", &id, &tail) != 2 || tail != 'n' || strlen(de->d_name) != 16) continue;
            char p[PATHB + 32]; seg_path(p, sizeof p, id);
            const int fd = open(p, O_RDWR | O_CLOEXEC); if (fd < 0) continue;
            struct stat st; seg_t *s = fstat(fd, &st) ? NULL : (seg_t *)calloc(1, sizeof *s);
            if (!s || seg_add(s)) { free(s); close(fd); continue; }
            s->id = id; s->fd = fd; s->bytes = (uint64_t)st.st_size;
        }
        closedir(d);
        if (g_nseg > 1) qsort(g_seg, g_nseg, sizeof *g_seg, seg_cmp);
    }
    char path[PATHB + 32]; dir_path(path, sizeof path, "index.bin");
    uint64_t dropped = 0, nrec = 0; int rewrite = 0;
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    if (fd >= 0 && !fstat(fd, &st) && st.st_size >= HDR) {
        uint8_t h[HDR], want[HDR]; hdr_of(want);
        if (pread_all(fd, h, HDR, 0) || memcmp(h, want, 12)) { rewrite = 1; snprintf(why, wn, "index header of another version: started over"); }
        else {
            const uint64_t n = ((uint64_t)st.st_size - HDR) / sizeof(rec_t);
            if (((uint64_t)st.st_size - HDR) % sizeof(rec_t)) rewrite = 1;   // a torn tail
            enum { CH = 4096 }; rec_t *buf = (rec_t *)malloc(sizeof(rec_t) * CH);
            for (uint64_t at = 0; buf && at < n; at += CH) {
                const uint64_t k = n - at < CH ? n - at : CH;
                if (pread_all(fd, buf, k * sizeof(rec_t), HDR + at * sizeof(rec_t))) { rewrite = 1; break; }
                for (uint64_t i = 0; i < k; i++) {
                    const rec_t *r = &buf[i]; nrec++;
                    seg_t *s = r->op == 1 && r->check == rec_check(r) ? seg_by_id(r->seg) : NULL;
                    if (!s || !r->bytes || (r->bytes & 15) || r->off + r->bytes > s->bytes || r->k.fmtv != VKN_ACACHE_FORMAT) { dropped++; rewrite = 1; continue; }
                    int ex = 0; ent_t *e = tab_put(&r->k, &ex); if (!e) { dropped++; continue; }
                    if (ex && e->seg) e->seg->live -= e->bytes;
                    e->seg = s; e->off = r->off; e->sum = r->sum; e->bytes = r->bytes; s->live += r->bytes;
                }
            }
            free(buf);
        }
    } else if (fd >= 0 || errno != ENOENT) rewrite = 1;
    if (fd >= 0) close(fd);
    // segments nothing points to (a crash between payload and record, or every entry superseded): gone, except the newest (appended to)
    for (uint32_t i = 0; i + 1 < g_nseg;) {
        if (g_seg[i]->live) { i++; continue; }
        seg_close(g_seg[i], 1); memmove(g_seg + i, g_seg + i + 1, sizeof *g_seg * (g_nseg - i - 1)); g_nseg--;
    }
    g_total = 0; for (uint32_t i = 0; i < g_nseg; i++) g_total += g_seg[i]->bytes;
    if (nrec > (uint64_t)g_used * 2 + 1024) rewrite = 1;   // superseded records
    if (rewrite || fd < 0) {
        uint64_t n = 0; rec_t *r = live_records(&n);
        pthread_mutex_unlock(&g_mu);   // (index_rewrite takes it for the fd swap; nobody else runs yet: g_state is still 0 and the caller holds g_init)
        if (!r || index_rewrite(r, n)) snprintf(why + strlen(why), wn - strlen(why), "%sindex rewrite failed (errno %d)", why[0] ? "; " : "", errno);
        pthread_mutex_lock(&g_mu);
        free(r);
    } else {
        g_ifd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC); g_irecs = nrec;
    }
    return dropped;
}

// ---- the writer ----
static int fs_room(uint64_t need) {
    struct statvfs v; if (statvfs(g_dir, &v)) return 1;   // (unknown: write)
    return (uint64_t)v.f_bavail * v.f_frsize >= need;
}
static seg_t *seg_current(uint64_t bytes) {   // the segment to append `bytes` to (a new one when the newest is full); NULL = paused
    pthread_mutex_lock(&g_mu);
    seg_t *s = g_nseg ? g_seg[g_nseg - 1] : NULL;
    const uint32_t id = s ? s->id + 1 : 1;
    pthread_mutex_unlock(&g_mu);
    if (s && (!s->bytes || al16(s->bytes) + bytes <= g_seg_max)) return s;
    if (!fs_room(g_free_min + g_seg_max)) { cnt(&g_st.paused, 1); g_paused = 1; vkn_logf("bc astc cache: less than %llu MB free on the cache's file system: writing paused", (unsigned long long)((g_free_min + g_seg_max) >> 20)); return NULL; }
    char p[PATHB + 32]; seg_path(p, sizeof p, id);
    const int fd = open(p, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
    seg_t *n = fd >= 0 ? (seg_t *)calloc(1, sizeof *n) : NULL;
    if (!n) {   // (the directory gone under us - the system's "Clear cache" - or no memory: writing stops for this run)
        if (fd >= 0) { close(fd); unlink(p); }
        vkn_logf("bc astc cache: cannot create %s (errno %d): writing paused", p, errno); g_paused = 1; cnt(&g_st.paused, 1);
        return NULL;
    }
    n->id = id; n->fd = fd;
    pthread_mutex_lock(&g_mu); const int bad = seg_add(n); pthread_mutex_unlock(&g_mu);
    if (bad) { seg_close(n, 1); return NULL; }
    return n;
}
static void evict(void) {   // oldest segments while over the limit (never the newest)
    pthread_mutex_lock(&g_mu);
    while (g_total > g_limit && g_nseg > 1) {
        seg_t *s = g_seg[0];
        memmove(g_seg, g_seg + 1, sizeof *g_seg * (g_nseg - 1)); g_nseg--;
        for (uint32_t i = 0; i < g_cap; i++) if (g_tab[i].st == 1 && g_tab[i].seg == s) tab_del(&g_tab[i]);
        g_total -= s->bytes;
        cnt(&g_st.evicted_segs, 1); cnt(&g_st.evicted_bytes, s->bytes);
        pthread_mutex_unlock(&g_mu);
        while (atomic_load(&s->readers)) sched_yield();   // (a read in flight: microseconds)
        seg_close(s, 1);
        pthread_mutex_lock(&g_mu);
    }
    pthread_mutex_unlock(&g_mu);
}
static void write_item(const item_t *it) {
    const uint64_t t0 = vkn_now_ns();
    pthread_mutex_lock(&g_mu);
    const ent_t *e = tab_find(&it->k);
    // a promote copies an entry forward only while it still sits in the oldest quarter; a put of a key already there is a duplicate
    const int skip = e && (!it->promote || !e->seg || g_nseg < 4 || e->seg->id > g_seg[g_nseg / 4 - 1]->id);
    pthread_mutex_unlock(&g_mu);
    if (skip) { if (!it->promote) cnt(&g_st.dups, 1); return; }
    const uint8_t *b = (const uint8_t *)it->data;
    for (uint64_t o = 0; o + 16 <= it->bytes; o += 16) {   // FN-61: an all-zero block is a stale read-back, never an encoder result
        uint64_t x, y; memcpy(&x, b + o, 8); memcpy(&y, b + o + 8, 8);
        if (!(x | y)) { cnt(&g_st.rejected, 1); return; }
    }
    if (g_paused) { cnt(&g_st.dropped, 1); return; }
    seg_t *s = seg_current(it->bytes);
    if (!s) return;
    rec_t r; memset(&r, 0, sizeof r);
    r.k = it->k; r.seg = s->id; r.bytes = (uint32_t)it->bytes; r.off = al16(s->bytes); r.sum = XXH3_64bits(it->data, (size_t)it->bytes); r.op = 1; r.check = rec_check(&r);
    if (pwrite_all(s->fd, it->data, it->bytes, r.off) || write_all(g_ifd, &r, sizeof r)) {
        cnt(&g_st.errors, 1);
        if (!g_paused) vkn_logf(RED "bc astc cache: write failed (errno %d, %s): writing paused for this run", errno, g_dir);
        g_paused = 1; cnt(&g_st.paused, 1);
        return;
    }
    pthread_mutex_lock(&g_mu);
    int ex = 0; ent_t *n = tab_put(&r.k, &ex);
    const uint64_t grow = r.off + r.bytes - s->bytes;
    s->bytes = r.off + r.bytes; g_total += grow; g_irecs++;
    if (n) {
        if (ex && n->seg) n->seg->live -= n->bytes;
        n->seg = s; n->off = r.off; n->sum = r.sum; n->bytes = r.bytes; s->live += r.bytes;
    }
    rec_t *live = NULL; uint64_t nlive = 0;
    if (g_irecs > (uint64_t)g_used * 2 + 4096) live = live_records(&nlive);   // superseded / evicted records outnumber the live ones
    pthread_mutex_unlock(&g_mu);
    if (it->promote) cnt(&g_st.promoted, 1); else { cnt(&g_st.written, 1); cnt(&g_st.written_bytes, it->bytes); }
    evict();
    if (live) { if (index_rewrite(live, nlive)) cnt(&g_st.errors, 1); free(live); }
    cnt(&g_st.write_ns, vkn_now_ns() - t0);
}
static void *writer(void *arg) {
    (void)arg;
#ifdef __linux__
    pthread_setname_np(pthread_self(), "dm-acache");
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);   // below the game's threads
#endif
    pthread_mutex_lock(&g_mu);
    for (;;) {
        while (!g_qh && !g_stop) { g_busy = 0; pthread_cond_broadcast(&g_idle); pthread_cond_wait(&g_cv, &g_mu); }
        if (!g_qh) break;
        item_t *it = g_qh; g_qh = it->next; if (!g_qh) g_qt = NULL;
        g_busy = 1;
        pthread_mutex_unlock(&g_mu);
        write_item(it);
        if (it->done) it->done(it->ctx);
        pthread_mutex_lock(&g_mu);
        g_qbytes -= it->bytes;
        free(it);
    }
    g_busy = 0; pthread_cond_broadcast(&g_idle);
    pthread_mutex_unlock(&g_mu);
    return NULL;
}
static int enqueue_locked(item_t *it) {   // (g_mu) 0 = queued
    if (g_stop || !g_thr_on || g_qbytes + it->bytes > g_qmax) return -1;
    it->next = NULL; if (g_qt) g_qt->next = it; else g_qh = it; g_qt = it;
    g_qbytes += it->bytes;
    pthread_cond_signal(&g_cv);
    return 0;
}

// ---- the decision ----
static pthread_mutex_t g_init = PTHREAD_MUTEX_INITIALIZER;
static uint64_t env_mb(const char *n, uint64_t def, uint64_t lo, uint64_t hi) {
    const char *e = getenv(n); uint64_t v = e && *e ? strtoull(e, NULL, 10) : def; if (v < lo) v = lo; if (v > hi) v = hi; return v;
}
int vkn_acache_mode(void) {
    int s = atomic_load(&g_state);
    if (s) return s > 0 ? s : 0;
    pthread_mutex_lock(&g_init);
    if ((s = atomic_load(&g_state))) { pthread_mutex_unlock(&g_init); return s > 0 ? s : 0; }
    const uint64_t t0 = vkn_now_ns();
    const char *e = getenv("DM_GFX_BC_ASTC_CACHE");
    int mode = e && *e == '0' ? 0 : e && *e == '2' ? 2 : 1;
    char why[256] = "";
    const char *d = getenv("DM_GFX_BC_ASTC_CACHE_DIR"), *c = getenv("DM_CACHE_DIR");
    if (d && *d) snprintf(g_dir, sizeof g_dir, "%s", d);
    else if (c && *c) snprintf(g_dir, sizeof g_dir, "%s/astc", c);
    else g_dir[0] = 0;
    g_limit = env_mb("DM_GFX_BC_ASTC_CACHE_MB", 4096, 1, 1u << 20) << 20;
    g_seg_max = env_mb("DM_GFX_BC_ASTC_CACHE_SEG_KB", 65536, 64, 1u << 20) << 10;
    g_qmax = env_mb("DM_GFX_BC_ASTC_CACHE_QUEUE_MB", 64, 1, 4096) << 20;
    g_free_min = env_mb("DM_GFX_BC_ASTC_CACHE_FREE_MB", 2048, 0, 1u << 20) << 20;
    uint64_t dropped = 0;
    if (!mode) snprintf(why, sizeof why, "DM_GFX_BC_ASTC_CACHE=0");
    else if (!g_dir[0]) { mode = 0; snprintf(why, sizeof why, "no cache directory (DM_GFX_BC_ASTC_CACHE_DIR / DM_CACHE_DIR)"); }
    else if (mkdirs(g_dir)) { mode = 0; snprintf(why, sizeof why, "cannot create %.200s (errno %d)", g_dir, errno); }
    else {
        pthread_mutex_lock(&g_mu);
        g_stop = 0; g_paused = 0;
        dropped = load_locked(why, sizeof why);
        const int ifd = g_ifd;
        pthread_mutex_unlock(&g_mu);
        if (ifd < 0) { mode = 0; snprintf(why + strlen(why), sizeof why - strlen(why), "%sno index file", why[0] ? "; " : ""); }
        else if (pthread_create(&g_thr, NULL, writer, NULL)) { mode = 0; snprintf(why + strlen(why), sizeof why - strlen(why), "%sno writer thread", why[0] ? "; " : ""); }
        else { pthread_mutex_lock(&g_mu); g_thr_on = 1; pthread_mutex_unlock(&g_mu); }
        evict();   // (a smaller limit than last time)
    }
    g_st.load_ns = vkn_now_ns() - t0; g_st.load_dropped = dropped;
    pthread_mutex_lock(&g_mu);
    const uint64_t ents = g_used, total = g_total, nseg = g_nseg;
    pthread_mutex_unlock(&g_mu);
    if (mode) vkn_logf("bc astc cache: %s (DM_GFX_BC_ASTC_CACHE=%d) in %s: %llu entries, %.1f MB in %llu segments, limit %llu MB, loaded in %.1f ms%s%s",
                       mode == 2 ? "verify" : "on", mode, g_dir, (unsigned long long)ents, total / 1048576.0, (unsigned long long)nseg, (unsigned long long)(g_limit >> 20),
                       g_st.load_ns / 1e6, why[0] ? "; " : "", why);
    if (mode && dropped) vkn_logf("bc astc cache: %llu index records dropped (bad check / no segment / past its end / superseded)", (unsigned long long)dropped);
    if (!mode) vkn_logf("bc astc cache: off (%s): every ASTC fill encodes on the GPU", why);
    g_st.mode = mode;
    atomic_store(&g_state, mode ? mode : -1);
    pthread_mutex_unlock(&g_init);
    return mode;
}

// ---- reads / writes ----
int vkn_acache_has(const vkn_acache_key *k) {
    if (atomic_load(&g_state) <= 0) return 0;
    pthread_mutex_lock(&g_mu); const int h = tab_find(k) != NULL; pthread_mutex_unlock(&g_mu);
    return h;
}
static void free_done(void *p) { free(p); }
int vkn_acache_get(const vkn_acache_key *k, void *dst, uint64_t bytes) {
    if (atomic_load(&g_state) <= 0 || !dst || !bytes) return 0;
    const uint64_t t0 = vkn_now_ns();
    cnt(&g_st.lookups, 1);
    pthread_mutex_lock(&g_mu);
    ent_t *e = tab_find(k);
    if (!e || e->bytes != bytes) {
        if (e) { tab_del(e); cnt(&g_st.bad, 1); }
        pthread_mutex_unlock(&g_mu); cnt(&g_st.misses, 1); return 0;
    }
    seg_t *s = e->seg; const uint64_t off = e->off, sum = e->sum;
    atomic_fetch_add(&s->readers, 1);
    const int old = g_nseg >= 4 && s->id <= g_seg[g_nseg / 4 - 1]->id;   // in the oldest quarter: copy it forward
    pthread_mutex_unlock(&g_mu);
    int ok = !pread_all(s->fd, dst, bytes, off);
    atomic_fetch_sub(&s->readers, 1);
    ok = ok && XXH3_64bits(dst, (size_t)bytes) == sum;
    if (!ok) {
        pthread_mutex_lock(&g_mu);
        e = tab_find(k); if (e && e->seg == s && e->off == off) tab_del(e);
        pthread_mutex_unlock(&g_mu);
        cnt(&g_st.bad, 1); cnt(&g_st.misses, 1);
        static atomic_int told; if (atomic_fetch_add(&told, 1) < 4) vkn_logf("bc astc cache: entry %016llx in segment %u failed its checksum: dropped, encoded again", (unsigned long long)k->h0, s->id);
        return 0;
    }
    cnt(&g_st.zero_fixed, vkn_astc_sanitize((uint8_t *)dst, bytes));
    if (old) {
        item_t *it = (item_t *)calloc(1, sizeof *it); void *cp = it ? malloc((size_t)bytes) : NULL;
        if (cp) {
            memcpy(cp, dst, (size_t)bytes);
            it->k = *k; it->data = cp; it->bytes = bytes; it->done = free_done; it->ctx = cp; it->promote = 1;
            pthread_mutex_lock(&g_mu); const int q = enqueue_locked(it); pthread_mutex_unlock(&g_mu);
            if (q) { free(cp); free(it); }
        } else free(it);
    }
    cnt(&g_st.hits, 1); cnt(&g_st.hit_bytes, bytes); cnt(&g_st.read_ns, vkn_now_ns() - t0);
    return 1;
}
int vkn_acache_put(const vkn_acache_key *k, const void *data, uint64_t bytes, void (*done)(void *ctx), void *ctx) {
    item_t *it = atomic_load(&g_state) > 0 && data && bytes && bytes <= UINT32_MAX ? (item_t *)calloc(1, sizeof *it) : NULL;
    if (it) {
        it->k = *k; it->data = data; it->bytes = bytes; it->done = done; it->ctx = ctx;
        pthread_mutex_lock(&g_mu); const int q = enqueue_locked(it); pthread_mutex_unlock(&g_mu);
        if (!q) { cnt(&g_st.queued, 1); return 1; }
        free(it);
    }
    if (atomic_load(&g_state) > 0) cnt(&g_st.dropped, 1);
    if (done) done(ctx);
    return 0;
}
void vkn_acache_verified(int equal) { cnt(equal ? &g_st.verify_equal : &g_st.verify_differ, 1); }

// ---- census, stats, tests ----
void vkn_acache_get_stats(vkn_acache_stats *s) {
    vkn_acache_stats o;
    uint64_t *d = (uint64_t *)&o.lookups; const uint64_t *src = (const uint64_t *)&g_st.lookups;
    for (size_t i = 0; i < (sizeof o - offsetof(vkn_acache_stats, lookups)) / 8; i++) d[i] = __atomic_load_n(&src[i], RLX);
    o.mode = atomic_load(&g_state); if (o.mode < 0) o.mode = 0;
    pthread_mutex_lock(&g_mu); o.entries = g_used; o.bytes = g_total; o.segments = g_nseg; o.limit = g_limit; pthread_mutex_unlock(&g_mu);
    *s = o;
}
void vkn_acache_census(void) {
    if (atomic_load(&g_state) <= 0) return;
    vkn_acache_stats s; vkn_acache_get_stats(&s);
    static uint64_t last;
    const uint64_t sum = s.lookups + s.queued + s.dropped + s.written + s.evicted_segs + s.errors + s.verify_equal + s.verify_differ + s.promoted;
    if (sum == last) return;
    last = sum;
    vkn_logf("%sbc astc cache (acache): %s, %llu entries %.1f MB in %llu segments (limit %llu MB) | lookups %llu: hits %llu (%.1f MB, read %.1f ms = %.2f ms/MB), "
             "misses %llu, bad %llu, zero blocks fixed %llu | keys %llu (%.1f MB hashed in %.1f ms) | written %llu (%.1f MB, writer %.1f ms), queued %llu, "
             "skipped: queue full / paused %llu, duplicate %llu, zero read-back %llu; errors %llu | evicted %llu segments (%.1f MB), copied forward %llu, "
             "index rewrites %llu%s",
             s.bad || s.errors || s.verify_differ ? RED : "", s.mode == 2 ? "verify" : "on", (unsigned long long)s.entries, s.bytes / 1048576.0, (unsigned long long)s.segments,
             (unsigned long long)(s.limit >> 20), (unsigned long long)s.lookups, (unsigned long long)s.hits, s.hit_bytes / 1048576.0, s.read_ns / 1e6,
             s.hit_bytes ? s.read_ns / 1e6 / (s.hit_bytes / 1048576.0) : 0.0, (unsigned long long)s.misses, (unsigned long long)s.bad, (unsigned long long)s.zero_fixed,
             (unsigned long long)s.keys, s.key_bytes / 1048576.0, s.key_ns / 1e6, (unsigned long long)s.written, s.written_bytes / 1048576.0, s.write_ns / 1e6,
             (unsigned long long)s.queued, (unsigned long long)s.dropped, (unsigned long long)s.dups, (unsigned long long)s.rejected, (unsigned long long)s.errors,
             (unsigned long long)s.evicted_segs, s.evicted_bytes / 1048576.0, (unsigned long long)s.promoted, (unsigned long long)s.compactions,
             s.mode == 2 ? (s.verify_differ ? " | verify: GPU results DIFFER from entries" : " | verify: GPU results equal to entries") : "");
    if (s.mode == 2) vkn_logf("bc astc cache verify: equal %llu, different %llu", (unsigned long long)s.verify_equal, (unsigned long long)s.verify_differ);
}
void vkn_acache_flush(void) {
    pthread_mutex_lock(&g_mu);
    while (g_thr_on && (g_qh || g_busy)) pthread_cond_wait(&g_idle, &g_mu);
    pthread_mutex_unlock(&g_mu);
}
void vkn_acache_reset(void) {
    pthread_mutex_lock(&g_init);
    pthread_mutex_lock(&g_mu);
    const int on = g_thr_on; g_stop = 1; pthread_cond_broadcast(&g_cv);
    pthread_mutex_unlock(&g_mu);
    if (on) pthread_join(g_thr, NULL);
    pthread_mutex_lock(&g_mu);
    for (item_t *it = g_qh, *n; it; it = n) { n = it->next; if (it->done) it->done(it->ctx); free(it); }
    g_qh = g_qt = NULL; g_qbytes = 0; g_thr_on = 0; g_busy = 0;
    for (uint32_t i = 0; i < g_nseg; i++) seg_close(g_seg[i], 0);
    free(g_seg); g_seg = NULL; g_nseg = g_segcap = 0; g_total = 0;
    free(g_tab); g_tab = NULL; g_cap = g_used = g_tomb = 0;
    if (g_ifd >= 0) close(g_ifd);
    g_ifd = -1; g_irecs = 0; g_paused = 0; g_stop = 0;
    memset(&g_st, 0, sizeof g_st);
    atomic_store(&g_state, 0);
    pthread_mutex_unlock(&g_mu);
    pthread_mutex_unlock(&g_init);
}
#endif
