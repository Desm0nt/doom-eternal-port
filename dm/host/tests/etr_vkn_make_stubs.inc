// [ETERNAL route B 3.1] What gfx/nvn/hle_nvn.c reaches outside itself, for the host tests that link the real HLE (etr_vkn_make_test.c,
// etr_vkn_make_chain_test.c): stubs; the translator / page-watch ones count their calls (g_tr).
#include <sys/mman.h>
enum { T_TEX_REL, T_PROG_REL, T_REG_TEX, T_REG_SAMP, T_TEXPOOL_N, T_POOL_ADD, T_POOL_DEL, T_ZC_MAP, T_ZC_UNMAP, T_DIRTY_ADD, T_DIRTY_DEL, T_ZCV_VPOOL, T_EVENT_READ, T_N };
static const char *const k_tn[T_N] = {"mtl_tex_release", "mtl_prog_release", "mtl_reg_tex", "mtl_reg_samp", "mtl_set_tex_pool_n", "mtl_pool_add", "mtl_pool_del", "xbg_zc_pool_map",
                                      "xbg_zc_pool_unmap", "nvn_dirty_add_range", "nvn_dirty_remove_range", "xbg_zcv_vpool_map", "mtl_event_read"};
static int g_tr[T_N];
static int tr_sum(void) { int s = 0; for (int i = 0; i < T_N; i++) s += g_tr[i]; return s; }
void mtl_tex_release(tex_t *t) { (void)t; g_tr[T_TEX_REL]++; }
void mtl_prog_release(prog_t *p) { (void)p; g_tr[T_PROG_REL]++; }
void mtl_reg_tex(int id, const tex_t *t, const view_t *v) { (void)id; (void)t; (void)v; g_tr[T_REG_TEX]++; }
void mtl_reg_samp(int id, const samp_par *p) { (void)id; (void)p; g_tr[T_REG_SAMP]++; }
void mtl_set_tex_pool_n(int n) { (void)n; g_tr[T_TEXPOOL_N]++; }
void mtl_pool_add(const void *mem, uint64_t size) { (void)mem; (void)size; g_tr[T_POOL_ADD]++; }
void mtl_pool_del(const void *mem) { (void)mem; g_tr[T_POOL_DEL]++; }
void xbg_zc_pool_map(const void *owner, void *p, size_t n) { (void)owner; (void)p; (void)n; g_tr[T_ZC_MAP]++; }
void xbg_zc_pool_unmap(const void *owner, void *p, size_t n) { (void)owner; (void)p; (void)n; g_tr[T_ZC_UNMAP]++; }
void nvn_dirty_add_range(const void *mem, size_t size) { (void)mem; (void)size; g_tr[T_DIRTY_ADD]++; }
void nvn_dirty_remove_range(const void *mem) { (void)mem; g_tr[T_DIRTY_DEL]++; }
void xbg_zcv_vpool_map(const void *owner, void *base, size_t len, size_t size) { (void)owner; (void)base; (void)len; (void)size; g_tr[T_ZCV_VPOOL]++; }
void mtl_event_read(const volatile uint32_t *val) { (void)val; g_tr[T_EVENT_READ]++; }
int nvn_texel_sync_on(void) { return 0; }
void nvn_texel_lock(void) {}
void nvn_texel_unlock(void) {}
void nvn_dirty_event_publish(const void *a, size_t n) { (void)a; (void)n; }
static int g_prep; void dm_guest_write_prepare(void *addr, size_t len) { (void)addr; (void)len; g_prep++; }
void dm_hostwrite_log(uint64_t a, uint64_t n, uint32_t kind) { (void)a; (void)n; (void)kind; }
void dm_alias_mark_shared(const void *p, size_t n) { (void)p; (void)n; }
void dm_alias_unmark_shared(const void *p, size_t n) { (void)p; (void)n; }
void *dm_mmap_low40(size_t len, int prot, int flags) { return mmap(NULL, len, prot, flags, -1, 0); }
uint64_t (*g_ub_sub_cpu_ns)(void), (*g_ub_sub_cyc)(void);   // (hle_nvn.c's constructor writes them)
module_t g_mod[MAX_MOD]; int g_nmod;
module_t *module_of(const void *p) { (void)p; return NULL; }
#include "nvn_names_gen.inc"   // const char *nvn_names[] = {...} from gfx/nvn/names.txt (etr_vkn_test.sh makes it); hle_nvn.c's constructor needs them

