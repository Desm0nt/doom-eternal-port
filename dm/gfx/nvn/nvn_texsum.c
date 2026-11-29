// [ghost5 28.11] Texture content checksums by texture id on both paths (nvn_texsum.h).
#include "nvn_texsum.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TS_MAX 16
#define TS_HASH_MAX (4ull << 20)
#define TS_LINES 400   // per id
typedef struct {
    uint32_t id; uint64_t serial; const uint8_t *mem; uint64_t size; uint32_t fmt, w, h, levels;
    uint32_t crc; int have_crc, checks, lines; uint64_t last_frame, reg_frame, fill_frame; uint32_t fill_crc; int fills;
} ts_ent;
typedef struct { int init, n; ts_ent e[TS_MAX]; pthread_mutex_t mu; uint64_t frame; } ts_path;
static ts_path g_p[2] = {{0, 0, {{0}}, PTHREAD_MUTEX_INITIALIZER, 0}, {0, 0, {{0}}, PTHREAD_MUTEX_INITIALIZER, 0}};
static const char *k_name[2] = {"old", "vkn"};

static uint32_t g_tab[256]; static pthread_once_t g_tab_once = PTHREAD_ONCE_INIT;
static void tab_init(void) { for (uint32_t i = 0; i < 256; i++) { uint32_t c = i; for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320u ^ (c >> 1) : c >> 1; g_tab[i] = c; } }
uint32_t dm_texsum_crc32(const void *p, uint64_t n) {
    pthread_once(&g_tab_once, tab_init);
    const uint8_t *b = (const uint8_t *)p; uint32_t c = 0xffffffffu;
    for (uint64_t i = 0; i < n; i++) c = g_tab[(c ^ b[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xffffffffu;
}
static ts_path *path_of(int path) {
    if (path < 0 || path > 1) return NULL;
    ts_path *p = &g_p[path];
    if (!__atomic_load_n(&p->init, __ATOMIC_ACQUIRE)) {
        pthread_mutex_lock(&p->mu);
        if (!p->init) {
            const char *e = getenv(path ? "DM_VK_NATIVE_TEXSUM" : "DM_GFX_TEXSUM");
            for (const char *s = e; s && *s && p->n < TS_MAX;) {
                char *end; const unsigned long v = strtoul(s, &end, 0);
                if (end == s) { s++; continue; }
                p->e[p->n++].id = (uint32_t)v; s = end;
            }
            if (p->n) {
                char l[200]; int o = 0; l[0] = 0;
                for (int i = 0; i < p->n && o < (int)sizeof l - 12; i++) o += snprintf(l + o, sizeof l - (size_t)o, "%s%u", i ? "," : "", p->e[i].id);
                fprintf(stderr, "[dm] texsum %s [ghost5 28.11]: %s=%s - crc32 of the storage of these texture ids at registration / fill / upload, every 15 frames when it changes\n",
                        k_name[path], path ? "DM_VK_NATIVE_TEXSUM" : "DM_GFX_TEXSUM", l);
            }
            __atomic_store_n(&p->init, 1, __ATOMIC_RELEASE);
        }
        pthread_mutex_unlock(&p->mu);
    }
    return p;
}
int dm_texsum_on(int path) { const ts_path *p = path_of(path); return p && p->n; }
static void hex32(char *o, const void *mem, uint64_t n) {
    const uint8_t *b = (const uint8_t *)mem; const uint64_t k = n < 32 ? n : 32; o[0] = 0;
    for (uint64_t i = 0; b && i < k; i++) snprintf(o + i * 2, 3, "%02x", b[i]);
}
static int allzero(const void *mem, uint64_t n) { const uint8_t *b = (const uint8_t *)mem; for (uint64_t i = 0; i < n; i++) if (b[i]) return 0; return 1; }

void dm_texsum_reg(int path, uint32_t id, uint64_t serial, const void *mem, uint64_t size, uint32_t fmt, uint32_t w, uint32_t h, uint32_t levels) {
    ts_path *p = path_of(path);
    if (!p || !p->n) return;
    pthread_mutex_lock(&p->mu);
    for (int i = 0; i < p->n; i++) {
        ts_ent *e = &p->e[i];
        if (e->id != id) continue;
        const int same = e->serial == serial && e->mem == (const uint8_t *)mem;
        e->serial = serial; e->mem = (const uint8_t *)mem; e->size = size; e->fmt = fmt; e->w = w; e->h = h; e->levels = levels;
        if (!same) { e->checks = 0; e->reg_frame = p->frame; e->fills = 0; }
        char hx[72]; hex32(hx, mem, size);
        const uint32_t c = mem && size <= TS_HASH_MAX ? dm_texsum_crc32(mem, size) : 0;
        e->crc = c; e->have_crc = mem && size <= TS_HASH_MAX;
        if (e->lines++ < TS_LINES)
            fprintf(stderr, "[dm] texsum %s reg (frame %llu): id %u = serial %#llx%s nvn fmt %#x %ux%u levels %u, storage %p+%#llx crc32 %08x%s first %s\n", k_name[path],
                    (unsigned long long)p->frame, id, (unsigned long long)serial, same ? " (again)" : "", fmt, w, h, levels, mem, (unsigned long long)size, c,
                    mem && size <= TS_HASH_MAX && allzero(mem, size) ? " ALL ZERO" : "", hx);
    }
    pthread_mutex_unlock(&p->mu);
}
void dm_texsum_fill(int path, const char *what, uint64_t serial, const void *mem, uint64_t size, const void *out, uint64_t nout, unsigned level, unsigned layer) {
    ts_path *p = path_of(path);
    if (!p || !p->n || !serial) return;
    pthread_mutex_lock(&p->mu);
    for (int i = 0; i < p->n; i++) {
        ts_ent *e = &p->e[i];
        if (e->serial != serial) continue;
        const uint32_t c = mem && size <= TS_HASH_MAX ? dm_texsum_crc32(mem, size) : 0;
        if (mem && size <= TS_HASH_MAX) { e->crc = c; e->have_crc = 1; }
        e->fill_frame = p->frame; e->fills++;
        char hx[72], ho[72]; hex32(hx, mem, size); ho[0] = 0;
        char img[200]; img[0] = 0;
        if (out && nout) { hex32(ho, out, nout); e->fill_crc = dm_texsum_crc32(out, nout);
            snprintf(img, sizeof img, "; into the image (level %u layer %u) %#llx bytes crc32 %08x%s first %s", level, layer, (unsigned long long)nout, e->fill_crc, allzero(out, nout) ? " ALL ZERO" : "", ho); }
        if (e->lines++ < TS_LINES)
            fprintf(stderr, "[dm] texsum %s %s (frame %llu, %llu after reg, fill #%d): id %u serial %#llx nvn fmt %#x %ux%u, storage %p+%#llx crc32 %08x%s first %s%s\n", k_name[path], what ? what : "fill",
                    (unsigned long long)p->frame, (unsigned long long)(p->frame - e->reg_frame), e->fills, e->id, (unsigned long long)serial, e->fmt, e->w, e->h, mem, (unsigned long long)size, c,
                    mem && size <= TS_HASH_MAX && allzero(mem, size) ? " ALL ZERO" : "", hx, img);
    }
    pthread_mutex_unlock(&p->mu);
}
void dm_texsum_release(int path, uint64_t serial) {
    ts_path *p = path_of(path);
    if (!p || !p->n || !serial) return;
    pthread_mutex_lock(&p->mu);
    for (int i = 0; i < p->n; i++) {
        ts_ent *e = &p->e[i];
        if (e->serial != serial || !e->mem) continue;
        if (e->lines++ < TS_LINES)
            fprintf(stderr, "[dm] texsum %s release (frame %llu): id %u serial %#llx finalized (storage no longer read; last crc32 %08x, fills %d)\n", k_name[path],
                    (unsigned long long)p->frame, e->id, (unsigned long long)serial, e->crc, e->fills);
        e->mem = NULL; e->size = 0;
    }
    pthread_mutex_unlock(&p->mu);
}
void dm_texsum_frame(int path, uint64_t frame) {
    ts_path *p = path_of(path);
    if (!p || !p->n) return;
    pthread_mutex_lock(&p->mu);
    p->frame = frame;
    if (frame % 15 == 0)
        for (int i = 0; i < p->n; i++) {
            ts_ent *e = &p->e[i];
            if (!e->mem || !e->size || e->size > TS_HASH_MAX) continue;
            const uint32_t c = dm_texsum_crc32(e->mem, e->size);
            const int changed = !e->have_crc || c != e->crc, early = e->checks < 8, beat = frame - e->last_frame >= 300;
            e->checks++;
            if (!changed && !early && !beat) continue;
            char hx[72]; hex32(hx, e->mem, e->size);
            if (e->lines++ < TS_LINES)
                fprintf(stderr, "[dm] texsum %s frame %llu: id %u serial %#llx storage crc32 %08x (%s%08x)%s, %llu frames after reg, last fill %s%llu frames ago (fills %d, image crc %08x) first %s\n", k_name[path],
                        (unsigned long long)frame, e->id, (unsigned long long)e->serial, c, changed ? "CHANGED from " : "same as ", e->crc, allzero(e->mem, e->size) ? " ALL ZERO" : "",
                        (unsigned long long)(frame - e->reg_frame), e->fills ? "" : "none: ", (unsigned long long)(e->fills ? frame - e->fill_frame : 0), e->fills, e->fill_crc, hx);
            e->crc = c; e->have_crc = 1; e->last_frame = frame;
        }
    pthread_mutex_unlock(&p->mu);
}
