// [ETERNAL route B] Package 3.3 (docs/NATIVE_PLAN_2026-11-25.md stage 3, row 3.3; 3.7 "Сборка конвейера"): the warm-up and the seed.
// DM_VK_NATIVE=1 only. Goal: a second launch builds ~0 pipelines inside frames (no first-use hitches).
//
// Where the hitches were. A graphics program's modules and layouts are made on the draw path's program worker when the game sets its
// shaders (at load, hle_etr_vkn_draw.c gbuild); its PIPELINES were built by the first draw that needs each one (vkn_pso_get from
// etr_vkn_state_draw, on the recording thread, inside the frame), against an EMPTY VkPipelineCache that died with the process; compute
// pipelines (hle_etr_vkn_comp.c, at load) had no cache at all. Nothing survived a run.
// Now (all of it new behaviour of DM_VK_NATIVE=1, default on):
//   1. THE DRIVER CACHE. vkn_pso's one VkPipelineCache is created from etr-vkn-pipeline-cache.bin (the loader below; header checked as
//      the translator checks vk-pipeline-cache.bin: header version one, vendor, device, pipelineCacheUUID - another device or driver:
//      not loaded) and written back by the main worker (tmp file + rename) when new pipelines were built and the builds have been quiet
//      for 3 s, or every 30 s while they go on. The compute pipelines are built with the same cache (etr_vkn_warm_cache).
//   2. THE LIST BY CONTENT. Every pipeline a draw builds (vkn_pso's build hook) is appended to etr-vkn-pipeline-list.bin as content that
//      is stable across runs: the stage bundle keys of its program (instead of the program pointer the key carries), the state word as
//      the key holds it, the vertex layout's content (instead of its run-time id), the targets' NVN formats, the primitive, restart,
//      the "в" writer variant, and the render pass's VkFormats / sample count (checked against the texture path's rule, below).
//      Header bound to the device (vendor, device; another device's list is read as a seed and started anew), fixed 384-byte records
//      with a checksum, deduplicated, at most 16384.
//   3. THE REPLAY. When the draw path's program worker has a program ready (etr_vkn_warm_prog_ready, before the program is published),
//      the listed records of its stage keys are queued; the warm-up threads (DM_VK_NATIVE_WARM_JOBS, default 2, nice 10: low priority,
//      never on a recording thread) build them through vkn_pso_get with the key a draw of that program will ask for (the program
//      pointer, this run's vertex layout id of the content) and the SAME objects the draw would hand over (the program's modules and
//      layout, a render pass of the same formats: vkn_rp_compatible; the "в" variant: the writer's fragment module + the program's
//      writer layout). The draw then finds the key built (a lookup), or waits for the build in flight (vkn_pso: never built twice).
//      Exact by construction: the pipeline under a key is the one the draw would have built itself - same key, same modules, same
//      layout definition, a compatible pass. The pass formats a draw of a key renders in are a function of the key's NVN formats on
//      this device (the pipeline table already relies on it); a record is listed only if its pass matches the texture path's rule
//      (etr_vkn_tex_target_format) and is replayed only with passes made from that rule (a record whose recorded formats differ from
//      the rule on this device is refused, counted) - so a warm pipeline can never be bound in a pass of other formats than a draw
//      of the same key would have built it for.
//   4. THE SEED (DM_VK_NATIVE_SEED). etr-vkn-seed.bin (the shader directory, else its parent; dm/android/tools/etr_vkn_seed.py merges
//      phones' lists into one) = list records made device-independent; read after the device's own list, records it already has are
//      skipped, the others enter the list as pending (never written to the device's file) and are replayed like listed ones, their
//      passes made from this device's rule. =2 verify: nothing of the seed is built; every in-frame build is looked up ("the seed had
//      it" / "the seed has its program, other state" / "unknown program").
// Switches (read once at install): DM_VK_NATIVE_WARM 1 (default) all of the above; 2 = cache file + list kept, no replay (the A/B of
// the pre-builds); 0 = off: the 3.2 behaviour (empty cache, no files, no threads, compute pipelines without a cache).
// DM_VK_NATIVE_SEED 1 (default) / 2 verify / 0 off. DM_VK_NATIVE_WARM_JOBS 2 (1..4) warm-up threads. DM_VK_NATIVE_WARM_DIR: another
// directory for the files (tests, experiments). DM_GFX_PIPE_CACHE_LOAD=0 (the translator's PowerVR switch): the cache file is not read
// (it is still written).
// Census [vkn] warm (3.3) every 10 s: builds in frames (count, ms, max, fast <= 2 ms = driver cache hits by their time), by the warm-up,
// draws that waited for a build in flight (vkn_pso), programs, the list (loaded / new / seed / refused / not listable by reason), the
// cache file (loaded, saved, sizes), the list file's size.
// No game addresses. Locks: g_mu (lists, programs, queues, counters of the worker) is never held while calling vkn_pso / vkn_rpass /
// the draw path's doors or Vulkan; the build hook runs on the building thread after vkn_pso published the entry (no vkn_pso lock held).
#ifdef DM_GAME_ETERNAL
#include "hle.h"
#include "hle_etr_vkn_policy.h"   // [4.1 27.11] the family policy table (defaults of the route B switches)
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "../gfx/vkn/vkn.h"
#include "../gfx/vkn/vkn_pso.h"
#include "../gfx/vkn/vkn_rpass.h"
#include "hle_etr_vkn.h"
#include "hle_etr_vkn_mode.h"
#include "hle_etr_vkn_warm.h"

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
#define RLX memory_order_relaxed
const char *dm_vk_shader_directory(void) __attribute__((weak));                        // android/vulkan_present.cpp
VkFormat etr_vkn_tex_target_format(int nvn_fmt) __attribute__((weak));                  // hle_etr_vkn_tex.c
int etr_vkn_draw_prog_parts(const void *gprog, etr_vkn_draw_parts *out) __attribute__((weak));        // hle_etr_vkn_draw.c
VkPipelineLayout etr_vkn_draw_writer_layout(const void *gprog, VkDescriptorSetLayout wdsl) __attribute__((weak));
int etr_vkn_draw_merged_src(const void *gprog, uint8_t wvar, struct vkn_pso_src *src) __attribute__((weak));   // [5.15 30.11]
int etr_vkn_draw_merged_src2(const void *gprog, uint8_t variant, uint32_t vtx, struct vkn_pso_src *src) __attribute__((weak));   // [5.15д 1.12] (+ 0x20: a pulled program's)
VkShaderModule vkn_vis_v_module(uint32_t set_index) __attribute__((weak));               // dm/gfx/vkn/vkn_vis.c ("в": the writer's module)
VkShaderModule vkn_vis_v_module_kind(uint32_t set_index, int kind) __attribute__((weak)); // (package 3.5: by writer kind = variant - 1)
VkDescriptorSetLayout vkn_vis_v_dsl(void) __attribute__((weak));
int etr_vkn_vis_scheme(void) __attribute__((weak));   // hle_etr_vkn_vis.c: -1 until decided (an acquire: the writer's objects are made then)
static int writer_state(void) {   // -1 the scheme not decided yet, 0 no writer this run (not "в"), 1 the writer exists
    if (!etr_vkn_vis_scheme || !vkn_vis_v_dsl) return 0;
    const int s = etr_vkn_vis_scheme();
    if (s < 0) return -1;
    return s >= 2 && vkn_vis_v_dsl() ? 1 : 0;
}

enum { WMAX = 16384, DEDUP = 1 << 16, PMAX = 1 << 14, PH = 1 << 15, KH = 1 << 14, NOTE_Q = 1024, JOB_Q = 1 << 17, DEFER = 8192, DIRB = 900, JOBS_MAX = 4 };
enum { FAST_NS = 2000000, QUIET_NS = 3000000000ull, SAVE_EVERY_NS = 30000000000ull };

// ---------------------------------------------------------------- the record (content stable across runs)
typedef struct wrec {
    uint64_t skey[5];            // the program's bundle key per translator stage (VS, TCS, TES, GS, FS), 0 = no stage
    uint64_t word;               // vkn_pso_key.word (normalised)
    uint16_t fmt[8];             // vkn_pso_key.fmt (NVN formats of the colour targets)
    uint16_t depth_fmt, pass;    // vkn_pso_key.depth_fmt, .pass
    uint8_t nrt, prim, restart, variant;   // vkn_pso_key
    uint8_t stages, has_vtx, pncolor, psamples;   // the program's stage bits; a vertex layout; the render pass: colour slots, samples
    uint32_t pcolor[8], pdepth;  // the render pass's VkFormats (VK_FORMAT_UNDEFINED = unbound / none); a seed's are not used
    vkn_pso_vtx vtx;             // the vertex layout's content (vkn_pso_vtx_get of the key's id)
    uint32_t pad;
    uint64_t sum;                // vkn_fnv of everything above (a torn or foreign record is dropped)
} wrec;
_Static_assert(sizeof(vkn_pso_vtx) == 260, "vkn_pso_vtx layout");
_Static_assert(sizeof(wrec) == 384, "wrec layout (the files and dm/android/tools/etr_vkn_seed.py)");
typedef struct whdr { char magic[8]; uint32_t version, rec_size, vendor, device, driver, nrec; uint8_t uuid[16]; } whdr;
_Static_assert(sizeof(whdr) == 48, "whdr");
static const char k_list_magic[8] = {'E', 'T', 'R', 'V', 'K', 'N', 'P', 'L'}, k_seed_magic[8] = {'E', 'T', 'R', 'V', 'K', 'N', 'S', 'D'};
enum { LIST_VERSION = 1 };
#define LIST_FILE "etr-vkn-pipeline-list.bin"
#define CACHE_FILE "etr-vkn-pipeline-cache.bin"
#define SEED_FILE "etr-vkn-seed.bin"
static uint64_t rec_sum(const wrec *r) { return vkn_fnv(r, offsetof(wrec, sum)); }
static uint64_t rec_ident(const wrec *r) {   // portable identity: the recorded pass formats left out (made from the rule on any device)
    wrec c = *r; memset(c.pcolor, 0, sizeof c.pcolor); c.pdepth = 0; c.sum = 0;
    return vkn_fnv(&c, offsetof(wrec, sum)) | 1;
}
static uint64_t keys_hash(const uint64_t skey[5], uint8_t stages) { uint64_t b[6]; memcpy(b, skey, 40); b[5] = stages; return vkn_fnv(b, sizeof b) | 1; }

// ---------------------------------------------------------------- state
static _Atomic int g_inst;   // set last at install (release): g_mode / g_seed_mode / g_dir are complete when a reader sees it
static int g_mode, g_seed_mode, g_jobs = 2;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cv = PTHREAD_COND_INITIALIZER, g_idle_cv = PTHREAD_COND_INITIALIZER;
static __thread int t_warm;   // 1 on a warm-up thread: the build hook leaves its builds to the worker's counters
// the list (g_mu)
static wrec *g_list; static uint8_t *g_list_seed; static int32_t *g_rnext; static uint64_t *g_rkh; static uint32_t g_nlist;
static int32_t g_rk[KH];                               // keys hash -> first record + 1 (chain g_rnext)
static uint64_t *g_ident; static uint32_t g_nident;   // identities of the list (dedup; the seed's known check)
static uint64_t *g_sident; static uint32_t g_nsident;  // DM_VK_NATIVE_SEED=2: the seed's identities (nothing of it enters the list)
static uint64_t *g_skeys; static uint32_t g_nskeys;    // DM_VK_NATIVE_SEED=2: the seed's program keys hashes
static int g_loaded;                                   // the list (and the seed) read: programs get their jobs
// programs (g_mu)
typedef struct preg { const void *g; etr_vkn_draw_parts parts; uint64_t kh; int32_t next; uint8_t matched; } preg;
static preg *g_p; static uint32_t g_np; static uint32_t *g_ph; static int32_t g_pk[KH];
// queues (g_mu)
static wrec g_notes[NOTE_Q]; static uint32_t g_notes_p[NOTE_Q], g_nnotes;   // the in-frame builds' records + the program that built each
// jobs (program, record): 32 FIFO buckets by the program's SPIR-V size (log2 of its words: small modules first, they compile fast),
// except that a job waiting for more than 2 s goes first (the oldest such head) - nodes from one pool, links = index + 1
typedef struct { uint32_t p, r; } job;
typedef struct { job j; uint64_t t; uint32_t next; } jnode;
enum { JB = 32, JOB_OLD_NS = 2000000000u };
static jnode *g_jn; static uint32_t g_jfree, g_jhd[JB], g_jtl[JB], g_njobs, g_busy; static job g_defer[DEFER]; static uint32_t g_ndefer;
static _Atomic uint64_t g_prog_ns;   // the last program ready (load = one within 3 s)
static pthread_mutex_t g_one_mu = PTHREAD_MUTEX_INITIALIZER;   // outside the load: one warm-up build at a time
static _Atomic uint32_t a_winfl; static _Atomic uint64_t a_yield, a_yield_ns, a_old; static _Atomic int a_kick;
// files (the main worker; g_dir is set once before the worker starts)
static char g_dir[DIRB], g_shdir[DIRB]; static _Atomic int g_files;
static pthread_mutex_t g_save_mu = PTHREAD_MUTEX_INITIALIZER;
// counters
static etr_vkn_warm_stats g_st;   // the g_mu part
static _Atomic uint64_t a_fb, a_fns, a_fmax, a_ffast, a_ffail, a_wb, a_wns, a_wfail, a_whad, a_cs, a_nl[ETR_WARM_NL_N], a_sh, a_sd, a_su;
static _Atomic uint64_t a_cache_loaded, a_cache_saved, a_saves, a_save_fail, a_list_bytes; static _Atomic int a_cache_state;
static int g_reds;

static int env_int(const char *n, int d) { const char *e = getenv(n); return e && *e ? (int)strtol(e, NULL, 0) : d; }
static uint32_t ph_of(const void *g) { return (uint32_t)(((uint64_t)(uintptr_t)g >> 4) * 0x9e3779b97f4a7c15ull >> (64 - 15)); }
static int set_add(uint64_t *set, uint32_t *n, uint32_t cap, uint64_t v) {   // 1 = new (open addressing, v != 0)
    if (!set || *n >= cap * 3 / 4) return set ? 0 : 1;
    for (uint32_t i = (uint32_t)(v ^ v >> 29) & (cap - 1);; i = (i + 1) & (cap - 1)) {
        if (set[i] == v) return 0;
        if (!set[i]) { set[i] = v; (*n)++; return 1; }
    }
}
static int set_has(const uint64_t *set, uint32_t cap, uint64_t v) {
    if (!set) return 0;
    for (uint32_t i = (uint32_t)(v ^ v >> 29) & (cap - 1), k = 0; k < cap; k++, i = (i + 1) & (cap - 1)) { if (set[i] == v) return 1; if (!set[i]) return 0; }
    return 0;
}
static int preg_find(const void *g) {   // under g_mu; index or -1
    if (!g_ph) return -1;
    for (uint32_t i = ph_of(g), k = 0; k < PH; k++, i = (i + 1) & (PH - 1)) { const uint32_t v = g_ph[i]; if (!v) return -1; if (g_p[v - 1].g == g) return (int)v - 1; }
    return -1;
}
static uint32_t bucket_of(uint32_t words) { uint32_t b = 0; while (words > 1 && b < JB - 1) { words >>= 1; b++; } return b; }
static void job_put(uint32_t p, uint32_t r) {   // under g_mu
    if (!g_jfree) { g_st.jobs_lost++; return; }
    const uint32_t n = g_jfree - 1; g_jfree = g_jn[n].next;
    g_jn[n].j = (job){p, r}; g_jn[n].t = vkn_now_ns(); g_jn[n].next = 0;
    const uint32_t b = bucket_of(g_p[p].parts.spv_words);
    if (g_jtl[b]) g_jn[g_jtl[b] - 1].next = n + 1; else g_jhd[b] = n + 1;
    g_jtl[b] = n + 1; g_njobs++;
}
static int take_job(job *j) {   // under g_mu
    if (!g_njobs) return 0;
    const uint64_t now = vkn_now_ns(); int pick = -1, old = -1; uint64_t ot = ~0ull;
    for (int b = 0; b < JB; b++) {
        if (!g_jhd[b]) continue;
        const jnode *h = &g_jn[g_jhd[b] - 1];
        if (pick < 0) pick = b;
        if (now - h->t > JOB_OLD_NS && h->t < ot) { ot = h->t; old = b; }
    }
    if (old >= 0) { pick = old; atomic_fetch_add_explicit(&a_old, 1, RLX); }
    const uint32_t n = g_jhd[pick] - 1;
    g_jhd[pick] = g_jn[n].next; if (!g_jhd[pick]) g_jtl[pick] = 0;
    *j = g_jn[n].j; g_jn[n].next = g_jfree; g_jfree = n + 1; g_njobs--; g_busy++;
    return 1;
}
static int g_replay;   // DM_VK_NATIVE_WARM=1 with DM_VK_NATIVE_WARM_JOBS > 0: the pre-builds
static void jobs_of_prog(uint32_t p) {   // under g_mu: every record of the program's keys
    if (!g_replay) return;
    preg *e = &g_p[p];
    for (int32_t r = g_rk[e->kh & (KH - 1)] - 1; r >= 0; r = g_rnext[r] - 1)
        if (g_rkh[r] == e->kh && !memcmp(g_list[r].skey, e->parts.skey, 40) && g_list[r].stages == e->parts.stages) { job_put(p, (uint32_t)r); if (!e->matched) { e->matched = 1; g_st.progs_matched++; } }
}
static int list_add(const wrec *r, int seed, uint32_t skip_prog) {   // under g_mu: 1 = new entry (+ jobs for the ready programs of its keys)
    const uint64_t id = rec_ident(r);
    if (set_has(g_ident, DEDUP, id)) return 0;
    if (g_nlist >= WMAX) { g_st.not_listable[ETR_WARM_NL_FULL]++; return 0; }
    set_add(g_ident, &g_nident, DEDUP, id);
    const uint32_t i = g_nlist++;
    g_list[i] = *r; g_list_seed[i] = (uint8_t)seed;
    const uint64_t kh = keys_hash(r->skey, r->stages); g_rkh[i] = kh;
    g_rnext[i] = g_rk[kh & (KH - 1)]; g_rk[kh & (KH - 1)] = (int32_t)i + 1;
    g_st.listed = g_nlist;
    if (g_loaded && g_replay)
        for (int32_t p = g_pk[kh & (KH - 1)] - 1; p >= 0; p = g_p[p].next - 1)
            if ((uint32_t)p != skip_prog && g_p[p].kh == kh && !memcmp(g_p[p].parts.skey, r->skey, 40)) { job_put((uint32_t)p, i); if (!g_p[p].matched) { g_p[p].matched = 1; g_st.progs_matched++; } }
    return 1;
}

// ---------------------------------------------------------------- the rule: the pass a key renders in on this device
static VkFormat rule(uint16_t nvn) { return nvn && etr_vkn_tex_target_format ? etr_vkn_tex_target_format(nvn) : VK_FORMAT_UNDEFINED; }
static int pass_by_rule(const wrec *r, vkn_rp_info *o) {   // 0 = every bound slot has a target format here
    memset(o, 0, sizeof *o);
    if (r->pncolor > VKN_RP_COLORS) return -1;
    o->ncolor = r->pncolor; o->samples = VK_SAMPLE_COUNT_1_BIT;
    for (uint32_t c = 0; c < r->pncolor; c++) {
        const uint16_t f = c < r->nrt && c < 8 ? r->fmt[c] : 0;
        o->color[c] = rule(f);
        if (f && !o->color[c]) return -1;
    }
    o->depth = rule(r->depth_fmt);
    if (r->depth_fmt && !o->depth) return -1;
    return 0;
}
static int pass_matches(const wrec *r, const vkn_rp_info *p) {
    for (uint32_t c = 0; c < 8; c++) if (r->pcolor[c] != (uint32_t)(c < p->ncolor ? p->color[c] : 0)) return 0;
    return r->pdepth == (uint32_t)p->depth;
}

// ---------------------------------------------------------------- the build hook (any thread that built a pipeline)
static void hook(const vkn_pso_key *k, const vkn_pso_src *src, VkPipeline p, uint64_t ns) {
    if (t_warm) return;   // (the worker counts its own builds)
    atomic_fetch_add_explicit(&a_fb, 1, RLX); atomic_fetch_add_explicit(&a_fns, ns, RLX);
    for (uint64_t m = atomic_load(&a_fmax); ns > m && !atomic_compare_exchange_weak(&a_fmax, &m, ns);) {}
    if (ns <= FAST_NS) atomic_fetch_add_explicit(&a_ffast, 1, RLX);
    if (!p) { atomic_fetch_add_explicit(&a_ffail, 1, RLX); return; }
    // [3.15 26.11] a DM_VK_NATIVE_TRICULL=2 frame that took the geometry stage back (variant bit ETR_TC_VARIANT_GS): a diagnostic pipeline,
    // not listed (its program's parts have no geometry module: the warm-up builds what =1 draws - parts.mod as the draw's g->mod)
    if (k->ceil) return;   // [5.1 29.11] a DM_VK_NATIVE_CEIL pipeline (diagnostics): never listed for the next launch
    if (k->variant & 0x10) return;   // [3.15] (the geometry stage back: TRICULL=2 diagnostics)
    if (k->variant & 0x80) return;   // [5.20 V0 1.12] (DM_VK_NATIVE_VISBUF=3: the id writer's pipelines, diagnostics)
    // [5.15 30.11] 0x40: a merged pipeline (the record draws of 5.15, the series of 5.4, the runs of 3.6б) - listed; the replay builds it from the
    // program's merged modules (etr_vkn_draw_merged_src). [3.6б 27.11] left them out.
    if (k->variant) atomic_store(&a_kick, 1);   // the writer exists now: the deferred writer variants again at once
    if (k->pass) { atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_PASSID], 1, RLX); return; }
    wrec r; memset(&r, 0, sizeof r);
    vkn_rp_info pi;
    if (!src || vkn_rp_desc(src->pass, &pi)) { atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_RP], 1, RLX); return; }
    if (pi.samples != VK_SAMPLE_COUNT_1_BIT) { atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_MSAA], 1, RLX); return; }
    r.word = k->word; memcpy(r.fmt, k->fmt, sizeof r.fmt); r.depth_fmt = k->depth_fmt; r.pass = k->pass;
    r.nrt = k->nrt; r.prim = k->prim; r.restart = k->restart; r.variant = k->variant;
    r.pncolor = (uint8_t)pi.ncolor; r.psamples = 1;
    for (uint32_t c = 0; c < pi.ncolor && c < 8; c++) r.pcolor[c] = (uint32_t)pi.color[c];
    r.pdepth = (uint32_t)pi.depth;
    vkn_rp_info want;
    if (pass_by_rule(&r, &want) || !pass_matches(&r, &want)) { atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_FMT], 1, RLX); return; }
    if (k->vtx) { const vkn_pso_vtx *v = vkn_pso_vtx_get(k->vtx); if (!v) { atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_PROG], 1, RLX); return; } r.vtx = *v; r.has_vtx = 1; }
    pthread_mutex_lock(&g_mu);
    const int pi_ = preg_find((const void *)(uintptr_t)k->prog);
    if (pi_ < 0) { pthread_mutex_unlock(&g_mu); atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_PROG], 1, RLX); return; }
    memcpy(r.skey, g_p[pi_].parts.skey, sizeof r.skey); r.stages = g_p[pi_].parts.stages;
    r.sum = rec_sum(&r);
    if (g_nnotes < NOTE_Q) { g_notes_p[g_nnotes] = (uint32_t)pi_; g_notes[g_nnotes++] = r; pthread_cond_broadcast(&g_cv); }
    else atomic_fetch_add_explicit(&a_nl[ETR_WARM_NL_QUEUE], 1, RLX);
    pthread_mutex_unlock(&g_mu);
}

// ---------------------------------------------------------------- the draw path: a program is ready
void etr_vkn_warm_prog_ready(const void *gp) {
    if (!atomic_load(&g_inst) || !g_mode || !gp || !etr_vkn_draw_prog_parts) return;
    etr_vkn_draw_parts parts;
    if (etr_vkn_draw_prog_parts(gp, &parts)) return;
    atomic_store(&g_prog_ns, vkn_now_ns());
    pthread_mutex_lock(&g_mu);
    if (g_p && g_np < PMAX && preg_find(gp) < 0) {
        const uint32_t i = g_np++;
        preg *e = &g_p[i]; memset(e, 0, sizeof *e); e->g = gp; e->parts = parts; e->kh = keys_hash(parts.skey, parts.stages);
        e->next = g_pk[e->kh & (KH - 1)]; g_pk[e->kh & (KH - 1)] = (int32_t)i + 1;
        for (uint32_t h = ph_of(gp);; h = (h + 1) & (PH - 1)) if (!g_ph[h]) { g_ph[h] = i + 1; break; }
        g_st.progs = g_np;
        if (g_loaded) jobs_of_prog(i);
        pthread_cond_broadcast(&g_cv);
    }
    pthread_mutex_unlock(&g_mu);
}

// ---------------------------------------------------------------- files
static uint8_t *read_all(const char *path, size_t *n, size_t max) {
    *n = 0;
    FILE *f = fopen(path, "rb"); if (!f) return NULL;
    uint8_t *buf = NULL;
    if (!fseek(f, 0, SEEK_END)) {
        const long sz = ftell(f);
        if (sz > 0 && (size_t)sz <= max && !fseek(f, 0, SEEK_SET) && (buf = (uint8_t *)malloc((size_t)sz))) {
            if (fread(buf, 1, (size_t)sz, f) == (size_t)sz) *n = (size_t)sz; else { free(buf); buf = NULL; }
        }
    }
    fclose(f);
    return buf;
}
static int write_atomic(const char *path, const void *a, size_t na, const void *b, size_t nb) {
    char tmp[DIRB + 80]; snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "wb"); if (!f) return -1;
    int ok = (!na || fwrite(a, 1, na, f) == na) && (!nb || fwrite(b, 1, nb, f) == nb);
    ok = !fclose(f) && ok;
    if (ok) ok = !rename(tmp, path);
    if (!ok) remove(tmp);
    return ok ? 0 : -1;
}
static void path_of(char *out, size_t n, const char *dir, const char *name) { snprintf(out, n, "%s/%s", dir, name); }
static int dir_exists(const char *d) { struct stat st; return !stat(d, &st) && S_ISDIR(st.st_mode); }
static void dirs_init(void) {   // install: the files' directory = DM_VK_NATIVE_WARM_DIR, else the shader directory's parent
    const char *e = getenv("DM_VK_NATIVE_WARM_DIR"), *sd = dm_vk_shader_directory ? dm_vk_shader_directory() : NULL;
    if (sd && *sd) snprintf(g_shdir, sizeof g_shdir, "%s", sd);
    if (e && *e) snprintf(g_dir, sizeof g_dir, "%s", e);
    else if (sd && *sd) {
        snprintf(g_dir, sizeof g_dir, "%s", sd);
        char *cut = strrchr(g_dir, '/');
        if (cut && cut != g_dir) *cut = 0;
    }
    g_files = g_dir[0] != 0 && dir_exists(g_dir);   // (an absent directory: nothing kept, said once at install; an unwritable one is red)
}
static void hdr_fill(whdr *h, const char *magic) {
    const vkn_dev *d = vkn_device();
    memset(h, 0, sizeof *h); memcpy(h->magic, magic, 8); h->version = LIST_VERSION; h->rec_size = sizeof(wrec);
    if (d) { h->vendor = d->props.vendorID; h->device = d->props.deviceID; h->driver = d->props.driverVersion; memcpy(h->uuid, d->props.pipelineCacheUUID, 16); }
}
// The driver cache's bytes (vkn_pso's loader: the first thread that needs the cache, under vkn_pso's cache mutex; data NULL = the driver
// refused what we gave it).
static size_t cache_loader(void **data) {
    if (!data) { atomic_store(&a_cache_state, 3); atomic_store(&a_cache_loaded, 0); vkn_logf(RED "warm (3.3): the driver refused the pipeline cache file: an empty cache"); return 0; }
    *data = NULL;
    const vkn_dev *d = vkn_device(); const char *e = getenv("DM_GFX_PIPE_CACHE_LOAD");
    if (!g_files || !d || (e && *e == '0')) { atomic_store(&a_cache_state, 2); return 0; }
    char p[DIRB + 80]; path_of(p, sizeof p, g_dir, CACHE_FILE);
    size_t n = 0; uint8_t *b = read_all(p, &n, 512u << 20);
    if (b && n >= 32) {
        uint32_t h[4]; memcpy(h, b, 16);
        if (h[0] < 32 || h[1] != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || h[2] != d->props.vendorID || h[3] != d->props.deviceID || memcmp(b + 16, d->props.pipelineCacheUUID, VK_UUID_SIZE)) {
            vkn_logf("warm (3.3): %s is of another device or driver: not loaded", p); free(b); b = NULL; n = 0;
        }
    } else { free(b); b = NULL; n = 0; }
    atomic_store(&a_cache_state, n ? 1 : 2); atomic_store(&a_cache_loaded, n);
    *data = b;
    return n;
}
static uint64_t compiles(void) { vkn_pso_stats s; vkn_pso_stats_get(&s); return s.builds + atomic_load(&a_cs); }
static uint64_t g_saved_at = ~0ull, g_last_save_ns, g_change_ns, g_seen;
static void cache_save(int force) {   // the main worker (or the test door): under g_save_mu
    pthread_mutex_lock(&g_save_mu);
    const uint64_t c = compiles(), now = vkn_now_ns();
    if (c != g_seen) { g_seen = c; g_change_ns = now; }
    const int due = force || (c != g_saved_at && (now - g_change_ns >= QUIET_NS || now - g_last_save_ns >= SAVE_EVERY_NS));
    const vkn_dev *d = vkn_device(); const VkPipelineCache pc = d ? vkn_pso_cache() : VK_NULL_HANDLE;
    if (!due || !g_files || !pc) { pthread_mutex_unlock(&g_save_mu); return; }
    g_saved_at = c; g_last_save_ns = now;
    size_t n = 0; uint8_t *data = NULL; int ok = 0;
    if (vkGetPipelineCacheData(d->dev, pc, &n, NULL) == VK_SUCCESS && n && (data = (uint8_t *)malloc(n))) {
        if (vkGetPipelineCacheData(d->dev, pc, &n, data) == VK_SUCCESS) {   // (VK_INCOMPLETE: it grew meanwhile - the next time)
            char p[DIRB + 80]; path_of(p, sizeof p, g_dir, CACHE_FILE);
            ok = !write_atomic(p, data, n, NULL, 0);
        }
    }
    free(data);
    if (ok) { atomic_fetch_add(&a_saves, 1); atomic_store(&a_cache_saved, n); }
    else { atomic_fetch_add(&a_save_fail, 1); if (g_reds++ < 4) vkn_logf(RED "warm (3.3): the pipeline cache could not be written to %s (%zu bytes)", g_dir, n); }
    pthread_mutex_unlock(&g_save_mu);
}
// The device's list and the seed (the main worker, once, with the device known)
static uint32_t recs_of(const uint8_t *b, size_t n, wrec *out, uint32_t cap, uint32_t *bad) {   // the good records after a header
    uint32_t k = 0; const size_t m = (n - sizeof(whdr)) / sizeof(wrec);
    for (size_t i = 0; i < m && k < cap; i++) {
        wrec r; memcpy(&r, b + sizeof(whdr) + i * sizeof(wrec), sizeof r);
        if (r.sum != rec_sum(&r) || r.nrt > 8 || r.pncolor > 8 || r.vtx.nattr > VKN_PSO_LOCS || r.vtx.nstream > VKN_PSO_STREAMS) { (*bad)++; continue; }
        out[k++] = r;
    }
    return k;
}
static void lists_load(void) {
    wrec *tmp = (wrec *)malloc(sizeof(wrec) * WMAX); uint32_t bad = 0, own = 0, foreign = 0, seed = 0, seed_known = 0; int rewrite = 0, torn = 0;
    whdr want; hdr_fill(&want, k_list_magic);
    if (g_files && tmp) {
        char p[DIRB + 80]; path_of(p, sizeof p, g_dir, LIST_FILE);
        size_t n = 0; uint8_t *b = read_all(p, &n, sizeof(whdr) + sizeof(wrec) * (size_t)WMAX * 2);
        whdr h; memset(&h, 0, sizeof h); if (b && n >= sizeof h) memcpy(&h, b, sizeof h);
        if (b && n >= sizeof h && !memcmp(h.magic, k_list_magic, 8) && h.version == LIST_VERSION && h.rec_size == sizeof(wrec)) {
            const int mine = h.vendor == want.vendor && h.device == want.device;
            const uint32_t k = recs_of(b, n, tmp, WMAX, &bad);
            torn = (n - sizeof(whdr)) % sizeof(wrec) != 0;
            pthread_mutex_lock(&g_mu);
            for (uint32_t i = 0; i < k; i++) { if (list_add(&tmp[i], !mine, UINT32_MAX)) { if (mine) own++; else foreign++; } }
            g_st.loaded = own; g_st.bad += bad;
            pthread_mutex_unlock(&g_mu);
            rewrite = !mine || bad || torn || h.driver != want.driver;   // (a new driver: the same records under this header)
        } else rewrite = 1;
        if (b && n && (n < sizeof h || memcmp(h.magic, k_list_magic, 8) || h.version != LIST_VERSION || h.rec_size != sizeof(wrec))) vkn_logf("warm (3.3): %s is no pipeline list of this version: started anew", p);
        free(b);
        if (rewrite) {   // header + this device's own records (a foreign list's records stay in memory only, as a seed's)
            pthread_mutex_lock(&g_mu);
            uint32_t c = 0; for (uint32_t i = 0; i < g_nlist; i++) if (!g_list_seed[i]) tmp[c++] = g_list[i];
            pthread_mutex_unlock(&g_mu);
            if (write_atomic(p, &want, sizeof want, tmp, c * sizeof(wrec))) { vkn_logf(RED "warm (3.3): cannot write %s: the list is not kept", p); g_files = 0; }
            else atomic_store(&a_list_bytes, sizeof want + c * sizeof(wrec));
        } else atomic_store(&a_list_bytes, n);
        // the seed: the shader directory's file wins over the parent's
        if (g_seed_mode) {
            char sp[DIRB + 80]; size_t sn = 0; uint8_t *sb = NULL;
            if (g_shdir[0]) { path_of(sp, sizeof sp, g_shdir, SEED_FILE); sb = read_all(sp, &sn, sizeof(whdr) + sizeof(wrec) * (size_t)WMAX * 2); }
            if (!sb) { path_of(sp, sizeof sp, g_dir, SEED_FILE); sb = read_all(sp, &sn, sizeof(whdr) + sizeof(wrec) * (size_t)WMAX * 2); }
            whdr sh; memset(&sh, 0, sizeof sh); if (sb && sn >= sizeof sh) memcpy(&sh, sb, sizeof sh);
            if (sb && sn >= sizeof sh && !memcmp(sh.magic, k_seed_magic, 8) && sh.version == LIST_VERSION && sh.rec_size == sizeof(wrec)) {
                uint32_t sbad = 0; const uint32_t k = recs_of(sb, sn, tmp, WMAX, &sbad);
                pthread_mutex_lock(&g_mu);
                for (uint32_t i = 0; i < k; i++) {
                    if (g_seed_mode == 2) { set_add(g_sident, &g_nsident, DEDUP, rec_ident(&tmp[i])); set_add(g_skeys, &g_nskeys, DEDUP, keys_hash(tmp[i].skey, tmp[i].stages)); seed++; continue; }
                    if (list_add(&tmp[i], 1, UINT32_MAX)) seed++; else seed_known++;
                }
                g_st.seed_loaded = seed; g_st.seed_known = seed_known; g_st.bad += sbad;
                pthread_mutex_unlock(&g_mu);
                vkn_logf("warm (3.3): seed %s: %u records, %u taken%s, %u the device's list had, %u bad", sp, k, seed, g_seed_mode == 2 ? " for the comparison only (DM_VK_NATIVE_SEED=2)" : "", seed_known, sbad);
            } else if (sb && sn) vkn_logf(RED "warm (3.3): seed %s is no seed of this version: not used", sp);
            free(sb);
        }
    }
    free(tmp);
    pthread_mutex_lock(&g_mu);
    g_loaded = 1;
    for (uint32_t i = 0; i < g_np; i++) jobs_of_prog(i);   // the programs that were ready before the list was read
    pthread_cond_broadcast(&g_cv); pthread_cond_broadcast(&g_idle_cv);
    pthread_mutex_unlock(&g_mu);
    vkn_logf("warm (3.3): pipeline list %s/%s: %u records of this device, %u of another device (as a seed), %u bad%s",
             g_files ? g_dir : "(no directory)", LIST_FILE, own, foreign, bad, torn ? ", a torn tail cut" : "");
}
static void notes_write(const wrec *add, uint32_t n) {   // the main worker
    if (!n || !g_files) return;
    char p[DIRB + 80]; path_of(p, sizeof p, g_dir, LIST_FILE);
    FILE *f = fopen(p, "ab");
    const int ok = f && fwrite(add, sizeof(wrec), n, f) == n;
    if (f && fclose(f) && ok && g_reds++ < 4) vkn_logf(RED "warm (3.3): closing %s failed", p);
    if (!ok) { if (g_reds++ < 4) vkn_logf(RED "warm (3.3): appending %u records to %s failed (errno %d)", n, p, errno); }
    else atomic_fetch_add(&a_list_bytes, (uint64_t)n * sizeof(wrec));
}

// ---------------------------------------------------------------- the replay
static int writer_parts(const etr_vkn_draw_parts *pp, const void *gp, uint8_t variant, VkShaderModule *fs, VkPipelineLayout *pl) {   // 0 ok, 1 not yet, -1 never
    if (!vkn_vis_v_dsl || !etr_vkn_draw_writer_layout || (!vkn_vis_v_module_kind && variant != 1) || (!vkn_vis_v_module_kind && !vkn_vis_v_module)) return -1;
    if (pp->mod[4]) return -1;   // (the draw path takes the writer only for a program without its own fragment stage)
    const int ws = writer_state();
    if (ws <= 0) return ws < 0 ? 1 : -1;   // (read the writer's objects only after the decision published them)
    const uint32_t set_index = pp->heaps ? 3 : 1;
    const VkDescriptorSetLayout dsl = vkn_vis_v_dsl();
    *fs = vkn_vis_v_module_kind ? vkn_vis_v_module_kind(set_index, (int)variant - 1) : vkn_vis_v_module(set_index);
    if (!dsl || !*fs) return 1;
    *pl = etr_vkn_draw_writer_layout(gp, dsl);
    return *pl ? 0 : 1;
}
static void run_job(job j) {   // a warm-up thread, no lock held
    pthread_mutex_lock(&g_mu);
    const wrec r = g_list[j.r]; const int seed = g_list_seed[j.r]; const preg e = g_p[j.p];
    pthread_mutex_unlock(&g_mu);
    int why = -1, defer = 0;
    vkn_rp_info pi; VkRenderPass rp = VK_NULL_HANDLE;
    vkn_pso_key k; memset(&k, 0, sizeof k);
    vkn_pso_src src; memset(&src, 0, sizeof src);
    if (pass_by_rule(&r, &pi) || (!seed && !pass_matches(&r, &pi))) why = ETR_WARM_R_FMT;
    else if (!(rp = vkn_rp_compatible(&pi))) why = ETR_WARM_R_PASS;
    else {
        k.word = r.word; k.prog = (uint64_t)(uintptr_t)e.g; memcpy(k.fmt, r.fmt, sizeof k.fmt); k.depth_fmt = r.depth_fmt; k.pass = r.pass;
        k.nrt = r.nrt; k.prim = r.prim; k.restart = r.restart; k.variant = r.variant;
        k.vtx = r.has_vtx ? vkn_pso_vtx_id(&r.vtx) : 0;
        memcpy(src.mod, e.parts.mod, sizeof src.mod); src.layout = e.parts.layout; src.pass = rp; src.subpass = 0; src.vs_inputs = e.parts.vs_inputs;
        if (r.has_vtx && !k.vtx) why = ETR_WARM_R_VTX;
        else if (r.variant & 0x1f) {   // [5.15] (without the merged bit: the writer's kind; [5.15д] nor the pulled bit 0x20)
            const int w = writer_parts(&e.parts, e.g, (uint8_t)(r.variant & 0x1f), &src.mod[4], &src.layout);
            if (w > 0) defer = 1; else if (w < 0) why = ETR_WARM_R_WRITER;
        }
        if (!defer && why < 0 && (r.variant & 0x40) && (etr_vkn_draw_merged_src2 ? etr_vkn_draw_merged_src2(e.g, r.variant, k.vtx, &src)
                                                                              : !etr_vkn_draw_merged_src || (r.variant & 0x20) || etr_vkn_draw_merged_src(e.g, (uint8_t)(r.variant & 0x1f), &src)))
            why = ETR_WARM_R_MERGED;   // [5.15 30.11] ([5.15д] 0x20: a pulled program's pipeline - its layout specialized)
    }
    if (!defer && why < 0) {
        if (vkn_pso_ready(&k)) atomic_fetch_add_explicit(&a_whad, 1, RLX);
        else {
            // [peanuts 26.11] outside the load (no program ready for 3 s) the warm-up never builds alongside a frame's build: it waits
            // (<= 250 ms) until no draw builds, and builds one at a time; at the load the threads build in parallel
            const int load = vkn_now_ns() - atomic_load(&g_prog_ns) < 3000000000ull;
            if (!load) {
                pthread_mutex_lock(&g_one_mu);
                const uint64_t y0 = vkn_now_ns(); int yielded = 0;
                while (vkn_pso_inflight(NULL) > atomic_load(&a_winfl) && vkn_now_ns() - y0 < 250000000ull) { struct timespec ts = {0, 1000000}; nanosleep(&ts, NULL); yielded = 1; }
                if (yielded) { atomic_fetch_add_explicit(&a_yield, 1, RLX); atomic_fetch_add_explicit(&a_yield_ns, vkn_now_ns() - y0, RLX); }
            }
            int built = 0; uint64_t ns = 0;
            atomic_fetch_add(&a_winfl, 1);
            const VkPipeline p = vkn_pso_get(&k, &src, &built, &ns);
            atomic_fetch_sub(&a_winfl, 1);
            if (!load) pthread_mutex_unlock(&g_one_mu);
            if (built) { atomic_fetch_add_explicit(&a_wb, 1, RLX); atomic_fetch_add_explicit(&a_wns, ns, RLX); if (!p) atomic_fetch_add_explicit(&a_wfail, 1, RLX); }
            else if (p) atomic_fetch_add_explicit(&a_whad, 1, RLX);
            else atomic_fetch_add_explicit(&a_wfail, 1, RLX);
        }
    }
    pthread_mutex_lock(&g_mu);
    if (defer) { if (g_ndefer < DEFER) g_defer[g_ndefer++] = j; else g_st.refused[ETR_WARM_R_WRITER]++; }
    else if (why >= 0) g_st.refused[why]++;
    else g_st.replayed++;
    g_st.deferred = g_ndefer;
    pthread_mutex_unlock(&g_mu);
}
static void job_done(void) { pthread_mutex_lock(&g_mu); g_busy--; pthread_cond_broadcast(&g_idle_cv); pthread_mutex_unlock(&g_mu); }
static void low_priority(void) {
#ifdef SYS_gettid
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10);   // (Linux: per thread)
#endif
}
static void *helper(void *arg) {
    (void)arg; t_warm = 1; low_priority();
    for (;;) {
        job j;
        pthread_mutex_lock(&g_mu);
        while (!take_job(&j)) pthread_cond_wait(&g_cv, &g_mu);
        pthread_mutex_unlock(&g_mu);
        run_job(j); job_done();
    }
    return NULL;
}
static void notes_drain(void) {   // the main worker: the in-frame builds into the list, the file, the other programs of the same keys
    wrec q[64], add[64]; uint32_t qp[64], n, na = 0;
    pthread_mutex_lock(&g_mu);
    n = g_nnotes < 64 ? g_nnotes : 64;
    memcpy(q, g_notes, n * sizeof *q); memcpy(qp, g_notes_p, n * sizeof *qp);
    memmove(g_notes, g_notes + n, (g_nnotes - n) * sizeof *g_notes); memmove(g_notes_p, g_notes_p + n, (g_nnotes - n) * sizeof *g_notes_p); g_nnotes -= n;
    for (uint32_t i = 0; i < n; i++) {
        if (g_seed_mode == 2 && g_sident) {   // the seed verify: did the seed have this in-frame build?
            if (set_has(g_sident, DEDUP, rec_ident(&q[i]))) atomic_fetch_add(&a_sh, 1);
            else if (set_has(g_skeys, DEDUP, keys_hash(q[i].skey, q[i].stages))) atomic_fetch_add(&a_sd, 1);
            else atomic_fetch_add(&a_su, 1);
        }
        if (list_add(&q[i], 0, qp[i])) add[na++] = q[i];   // (the program that built it has it: no job for that one)
    }
    g_st.appended += na; g_busy++;   // (busy until the file has them: the drain door waits for the write)
    pthread_mutex_unlock(&g_mu);
    notes_write(add, na);
    job_done();
}
static void *main_worker(void *arg) {
    (void)arg; t_warm = 1; low_priority();
    while (!vkn_device()) { struct timespec ts = {0, 20000000}; nanosleep(&ts, NULL); }   // (the front end makes the device before the game draws)
    if (g_mode) (void)vkn_pso_cache();   // the cache from its file now, before the first build asks (the loader runs once)
    lists_load();
    pthread_mutex_lock(&g_save_mu); g_saved_at = g_seen = compiles(); g_change_ns = g_last_save_ns = vkn_now_ns(); pthread_mutex_unlock(&g_save_mu);
    uint64_t last_defer = vkn_now_ns(); uint32_t defer_rounds = 0;
    for (;;) {
        job j; int have = 0;
        pthread_mutex_lock(&g_mu);
        if (!g_nnotes && !g_njobs) {
            struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 250000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&g_cv, &g_mu, &ts);
        }
        const int notes = g_nnotes != 0;
        if (!notes) have = take_job(&j);
        if (g_ndefer && (atomic_exchange(&a_kick, 0) || vkn_now_ns() - last_defer > 500000000ull)) {   // writer variants that waited for the writer: again (2 min at most)
            if (++defer_rounds > 240) g_st.refused[ETR_WARM_R_WRITER] += g_ndefer;
            else for (uint32_t i = 0; i < g_ndefer; i++) job_put(g_defer[i].p, g_defer[i].r);
            g_ndefer = 0; last_defer = vkn_now_ns(); pthread_cond_broadcast(&g_cv);
        }
        pthread_mutex_unlock(&g_mu);
        if (notes) notes_drain();
        if (have) { run_job(j); job_done(); }
        cache_save(0);
        pthread_mutex_lock(&g_mu); pthread_cond_broadcast(&g_idle_cv); pthread_mutex_unlock(&g_mu);
    }
    return NULL;
}

// ---------------------------------------------------------------- install, census, doors
VkPipelineCache etr_vkn_warm_cache(void) {
    if (!atomic_load(&g_inst) || !g_mode) return VK_NULL_HANDLE;
    atomic_fetch_add_explicit(&a_cs, 1, RLX);
    return vkn_pso_cache();
}
void etr_vkn_warm_install(void) {
    if (atomic_load(&g_inst) || etr_vkn_mode() != VKN_NATIVE) return;
    g_mode = env_int("DM_VK_NATIVE_WARM", 1); if (g_mode < 0 || g_mode > 2) g_mode = 1;
    g_seed_mode = env_int("DM_VK_NATIVE_SEED", 1); if (g_seed_mode < 0 || g_seed_mode > 2) g_seed_mode = 1;
    g_jobs = etr_vkn_pol_int(VKN_RB_WARM_JOBS, "DM_VK_NATIVE_WARM_JOBS", 2);   /* [4.1] */ if (g_jobs < 0) g_jobs = 0; if (g_jobs > JOBS_MAX) g_jobs = JOBS_MAX;
    g_replay = g_mode == 1 && g_jobs > 0;   // (JOBS=0: the safe-mode step after a device lost at load - cache + list, no pre-builds)
    if (!g_mode) {
        atomic_store(&g_inst, 1);
        LOG("[vkn] warm (3.3): DM_VK_NATIVE_WARM=0: off - an empty driver cache, no files, every pipeline built at its first draw (the 3.2 behaviour)");
        return;
    }
    g_list = (wrec *)calloc(WMAX, sizeof *g_list); g_list_seed = (uint8_t *)calloc(WMAX, 1); g_rnext = (int32_t *)calloc(WMAX, 4); g_rkh = (uint64_t *)calloc(WMAX, 8);
    g_ident = (uint64_t *)calloc(DEDUP, 8); g_p = (preg *)calloc(PMAX, sizeof *g_p); g_ph = (uint32_t *)calloc(PH, 4); g_jn = (jnode *)calloc(JOB_Q, sizeof *g_jn);
    if (g_jn) { for (uint32_t i = 0; i + 1 < JOB_Q; i++) g_jn[i].next = i + 2; g_jfree = 1; }
    if (g_seed_mode == 2) { g_sident = (uint64_t *)calloc(DEDUP, 8); g_skeys = (uint64_t *)calloc(DEDUP, 8); }
    if (!g_list || !g_list_seed || !g_rnext || !g_rkh || !g_ident || !g_p || !g_ph || !g_jn) { LOG(RED "[vkn] warm (3.3): no memory: off"); g_mode = 0; atomic_store(&g_inst, 1); return; }
    dirs_init();
    vkn_pso_set_cache_loader(cache_loader);
    vkn_pso_set_build_hook(hook);
    atomic_store(&g_inst, 1);
    pthread_t t; int bad = 0;
    if (pthread_create(&t, NULL, main_worker, NULL)) bad = 1; else pthread_detach(t);
    for (int i = 1; i < g_jobs && g_replay; i++) { if (pthread_create(&t, NULL, helper, NULL)) bad = 1; else pthread_detach(t); }
    LOG("%s[vkn] warm (3.3): DM_VK_NATIVE_WARM=%d (%s), DM_VK_NATIVE_SEED=%d, DM_VK_NATIVE_WARM_JOBS=%d; files in %s (%s, %s, seed %s)%s",
        bad ? RED : "", g_mode, g_replay ? "driver cache file + list by content + pre-builds" : "driver cache file + list, no pre-builds", g_seed_mode, g_jobs,
        g_dir[0] ? g_dir : "(no directory)", CACHE_FILE, LIST_FILE, SEED_FILE, bad ? ": a worker thread could not start" : !g_files ? ": the directory is absent - nothing kept" : "");
}
void etr_vkn_warm_stats_get(etr_vkn_warm_stats *s) {
    pthread_mutex_lock(&g_mu); *s = g_st; s->deferred = g_ndefer; pthread_mutex_unlock(&g_mu);
    s->frame_builds = atomic_load(&a_fb); s->frame_build_ns = atomic_load(&a_fns); s->frame_build_max_ns = atomic_load(&a_fmax); s->frame_fast = atomic_load(&a_ffast);
    s->frame_fail = atomic_load(&a_ffail); s->warm_builds = atomic_load(&a_wb); s->warm_build_ns = atomic_load(&a_wns); s->warm_fail = atomic_load(&a_wfail);
    s->warm_had = atomic_load(&a_whad); s->compute_builds = atomic_load(&a_cs);
    for (int i = 0; i < ETR_WARM_NL_N; i++) s->not_listable[i] += (uint32_t)atomic_load(&a_nl[i]);
    s->seed_had = atomic_load(&a_sh); s->seed_differ = atomic_load(&a_sd); s->seed_unknown = atomic_load(&a_su);
    s->cache_loaded = atomic_load(&a_cache_loaded); s->cache_saved = atomic_load(&a_cache_saved); s->saves = atomic_load(&a_saves); s->save_fail = atomic_load(&a_save_fail);
    s->cache_state = atomic_load(&a_cache_state); s->files = g_files; s->list_bytes = atomic_load(&a_list_bytes);
    (void)vkn_pso_inflight(&s->inflight_peak); s->yields = atomic_load(&a_yield); s->yield_ns = atomic_load(&a_yield_ns); s->jobs_old = atomic_load(&a_old);
}
void etr_vkn_warm_census(void) {
    if (!atomic_load(&g_inst) || !g_mode) return;
    static uint64_t last_fb, last_wb;
    etr_vkn_warm_stats s; etr_vkn_warm_stats_get(&s);
    vkn_pso_stats ps; vkn_pso_stats_get(&ps);
    static const char *const k_nl[ETR_WARM_NL_N] = {"program unknown", "pass id", "render pass unknown", "multisampled", "formats outside the rule", "queue full", "list full"};
    static const char *const k_r[ETR_WARM_R_N] = {"formats", "no pass", "writer", "vertex table", "program", "no merged modules [5.15]"};
    char nl[320] = "", rf[200] = ""; int o = 0, q = 0;
    for (int i = 0; i < ETR_WARM_NL_N; i++) if (s.not_listable[i]) o += snprintf(nl + o, sizeof nl - (size_t)o, "%s%s %u", o ? ", " : "", k_nl[i], s.not_listable[i]);
    for (int i = 0; i < ETR_WARM_R_N; i++) if (s.refused[i]) q += snprintf(rf + q, sizeof rf - (size_t)q, "%s%s %u", q ? ", " : "", k_r[i], s.refused[i]);
    static const char *const k_cs[4] = {"not made yet", "loaded", "empty", "REFUSED by the driver"};
    char seed[200] = "";
    if (g_seed_mode == 2) snprintf(seed, sizeof seed, "; seed verify (=2): in-frame builds the seed had %llu, its program with other state %llu, unknown program %llu",
                                   (unsigned long long)s.seed_had, (unsigned long long)s.seed_differ, (unsigned long long)s.seed_unknown);
    LOG("[vkn] warm (3.3): in frames: pipeline builds %llu (+%llu), %.1f ms, max %.1f ms, fast (<= 2 ms, driver cache) %llu, failed %llu; by the warm-up: built %llu (+%llu), %.1f ms, "
        "there already %llu, failed %llu, waited for a frame's build %llu (%.1f ms), jobs taken by age %llu; graphics builds at once: peak %u; waits for a build in flight %llu; "
        "compute builds with the cache %llu; programs ready %u (with records %u); list %u (of this device's file %u, "
        "new %u, seed %u, the device had %u, bad %u): replayed %u, waiting for the writer %u, refused %u%s%s%s; not listable: %s; cache file %s %.1f KB, saved %.1f KB (saves %llu, failed %llu); "
        "list file %.1f KB%s%s",
        (unsigned long long)s.frame_builds, (unsigned long long)(s.frame_builds - last_fb), s.frame_build_ns / 1e6, s.frame_build_max_ns / 1e6, (unsigned long long)s.frame_fast,
        (unsigned long long)s.frame_fail, (unsigned long long)s.warm_builds, (unsigned long long)(s.warm_builds - last_wb), s.warm_build_ns / 1e6, (unsigned long long)s.warm_had,
        (unsigned long long)s.warm_fail, (unsigned long long)s.yields, s.yield_ns / 1e6, (unsigned long long)s.jobs_old, s.inflight_peak, (unsigned long long)ps.waits, (unsigned long long)s.compute_builds, s.progs, s.progs_matched, s.listed, s.loaded, s.appended,
        s.seed_loaded, s.seed_known, s.bad, s.replayed, s.deferred, s.refused[0] + s.refused[1] + s.refused[2] + s.refused[3] + s.refused[4] + s.refused[5], q ? " (" : "", rf, q ? ")" : "",
        o ? nl : "none", k_cs[s.cache_state >= 0 && s.cache_state < 4 ? s.cache_state : 0], s.cache_loaded / 1024.0, s.cache_saved / 1024.0, (unsigned long long)s.saves,
        (unsigned long long)s.save_fail, s.list_bytes / 1024.0, s.jobs_lost ? "; JOBS LOST" : "", seed);
    last_fb = s.frame_builds; last_wb = s.warm_builds;
}
void etr_vkn_warm_drain(void) {
    if (!atomic_load(&g_inst) || !g_mode) return;
    const uint64_t t0 = vkn_now_ns();
    pthread_mutex_lock(&g_mu);
    for (;;) {
        if (g_loaded && !g_nnotes && !g_njobs && !g_busy && (!g_ndefer || writer_state() <= 0)) break;   // (deferred: only once the writer exists)
        if (vkn_now_ns() - t0 > 10000000000ull) break;
        struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 20000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&g_idle_cv, &g_mu, &ts);
    }
    pthread_mutex_unlock(&g_mu);
}
void etr_vkn_warm_save(void) { if (atomic_load(&g_inst) && g_mode) cache_save(1); }
#endif
