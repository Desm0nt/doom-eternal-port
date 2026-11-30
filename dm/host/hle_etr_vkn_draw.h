// [ETERNAL route B] Package 2.3 (docs/NATIVE_PLAN_2026-11-25.md 3.3, stage 2 table row 2.3): the draws of our own driver
// (hle_etr_vkn_draw.c), DM_VK_NATIVE=1 only. The interface to hle_etr_vkn.c (install, census) and the host-test doors.
#ifndef DM_HLE_ETR_VKN_DRAW_H
#define DM_HLE_ETR_VKN_DRAW_H
#include <stdint.h>
#include <vulkan/vulkan.h>

// hle_etr_vkn.c etr_vkn_after_load, DM_VK_NATIVE=1, after the state install (2.2) and before the game resolves NVN names: the switches,
// the native entries (draws, vertex buffers, the 16-byte block, the dynamic-state setters, the state-object binds), the program worker.
void etr_vkn_draw_install(const void *main_base, uint64_t main_size);
void etr_vkn_draw_census(void);   // the 10 s census thread
// [P3] recorder `to` goes on where `from` stands (engine bindings kept / copied), in buffer cb (a VkCommandBuffer) with recording serial rid
void etr_vkn_draw_fork(int from, int to, void *cb, uint64_t rid);

// DM_VK_NATIVE_COST (default 0x3f, every trick on; 0 = every bind recorded again at every draw, for bisecting):
enum {
    ETR_COST_SET = 1,      // the program's descriptor set (and its dynamic offsets) is not bound again when it equals the bound one
    ETR_COST_VB = 2,       // a vertex buffer binding equal to the bound one is not bound again
    ETR_COST_IB = 4,       // the same for the index buffer
    ETR_COST_FAST = 8,     // a draw whose bindings did not change since the last draw (same program, binding table generation, 16-byte
                           // blocks, viewport size) takes the last draw's set and offsets without resolving them again
    ETR_COST_HEAP = 16,    // the texture / sampler heap sets are bound once per command buffer (else before every draw)
    ETR_COST_SETCACHE = 32 // descriptor sets are cached per context by content (else a new set for every resolved draw)
};
int etr_vkn_draw_cost(void);
int etr_vkn_drawfast(void);   // [3.14 26.11] DM_VK_NATIVE_DRAWFAST as installed: 1 the set by content + lookup caches (default), 0 as before, 2 verify
int etr_vkn_draw_ib1(void);   // [5.12 30.11] DM_VK_NATIVE_IB1 as installed: 1 direct draws bind the index buffer from its start + firstIndex (default), 0 as before, 2 verify

// [2.1 27.11] hle_etr_vkn_wrap.c (the C twins of the engine's draw wrappers): ONE call for the draw's NVN sequence - UpdateUniformBuffer
// (has_ubo), BindVertexBuffers(cb, 0, nvb, vb) (has_vb) and DrawElements / DrawElementsIndirect (ind) - with one recorder lookup; the
// same effects as n_update_ubo + n_bind_vbufs + n_draw_elements(_ind) in this order (a command buffer of no context: those three).
typedef struct { uint64_t ubo_buf, ubo_size; int64_t ubo_off; uint64_t ubo_n; const void *ubo_data; int has_ubo;
                 int has_vb, nvb; const void *vb;   // NVNbufferRange[nvb]
                 int ind, prim, itype, count; uint64_t ib, ind_addr; } etr_vkn_wdraw;
void etr_vkn_draw_wrapped(void *nvn_cb, const etr_vkn_wdraw *d);
// [dl 28.11] DM_VK_NATIVE_DIRECTDRAW (hle_etr_vkn_wrap.c): the context of a wrapper call looked up ONCE, then each of its draws written
// straight into our recording (= etr_vkn_draw_wrapped without its lookup). open: 1 = a context buffer of ours (h filled), 0 = not (the
// cells' way). same: 1 = the per-draw lookup would give h (DIRECTDRAW=2).
typedef struct { void *c, *r; int i; void *cb; void *nc; } etr_vkn_ddraw;
int etr_vkn_draw_direct_open(void *nvn_cb, etr_vkn_ddraw *h);
void etr_vkn_draw_direct(const etr_vkn_ddraw *h, const etr_vkn_wdraw *d);
int etr_vkn_draw_direct_same(void *nvn_cb, const etr_vkn_ddraw *h);

// ---- host-test doors ----
void *etr_vkn_draw_native_fn(const char *name);     // the native function of an entry (NULL = not this package's)
uint64_t etr_vkn_draw_stat(const char *name);       // a counter by name (0 = unknown)
// [хвосты 26.11] for the profiler (hle_etr_vkn_prof.c pass names): while a draw of context ctx opens its pass, the fragment key of the
// draw's program (VKN_MP_KEY_NOFS = no fragment stage); 0 = no draw of ctx is opening a pass now
uint64_t etr_vkn_draw_pass_key(int ctx);
void etr_vkn_draw_drain(void);                      // wait until the program worker is idle
// The graphics descriptor-set rewrite of a module (DescriptorSet / Binding decorations): every variable of set 0 whose Binding is one of
// pool_bind[k] -> set pool_set[k], binding 0; every other variable of set 0 -> set `other`. Returns the decorations changed, -1 malformed.
int etr_vkn_draw_spv_sets(uint32_t *w, size_t n, const uint32_t *pool_bind, const uint32_t *pool_set, int npool, uint32_t other);
// [2.13] The pool array of set 0 / `binding` declared longer than `cap` gets length `cap` (new array + pointer types; *w / *n replaced):
// 1 rewritten, 0 nothing to do (fits, runtime array, no such variable), -1 not rewritable. Also used by package 2.5 (hle_etr_vkn_comp.c).
int etr_vkn_spv_fit_array(uint32_t **w, size_t *n, uint32_t binding, uint32_t cap);
#endif
