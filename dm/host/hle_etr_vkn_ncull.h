// [ETERNAL route B] Package 3.15б (docs/NATIVE_PLAN_2026-11-25.md 4.7 "[3.15б 27.11]", stage 3 row 3.15б): our compute triangle culling
// for the SHADING pass, DM_VK_NATIVE=1 only (hle_etr_vkn_ncull.c, kernel hle_etr_vkn_ncull.comp).
//
// What the Switch does (plan 4.4 "[3.15 26.11]", CSCULL_2026-11-06.md 1, RE of 27.11 in 4.7): r_initGPUTriangleCulling 1 = the pre-pass
// draws each culled surface through a geometry shader that emits EVERY triangle to the depth pre-pass and appends the visible ones (frustum
// out-codes, back face under the word's 0x4000 / 0x8000 = single-sided material / mirrored view, "no pixel centre covered") as 16-bit
// indices to the compacted list s1 (from record.firstIndex) while adding their number to the surface's DrawElementsIndirect record
// (s0 + slot * 20, word 0; the CPU wrote {0, 1, firstIndex} at 0x331f420). The shading pass (RB_DrawModelSurfaces, six sites) then draws
// RB_DrawElementsIndirect_A from those records. Our game patch fwd_direct made the shading pass draw the full lists directly, and 3.15
// dropped the geometry stage, whose records nobody read any more.
//
// This package brings the Switch's culling back without the geometry stage: every pre-pass draw of a program whose (proven pass-through)
// culling GS left the pipelines is noted here (its index list, position attribute, the uniform rows its vertex shader reads - gathered at
// draw time - the GS word, the record and s1), and the context's batch is culled by ONE compute dispatch right after the render pass that
// holds the pre-pass draws ends (vkn_rpass's after-end hook; also before any indirect draw of the context while packets are pending, and at
// the end of the recording). The kernel writes the game's own records and s1 through buffer device addresses, so the engine's own indirect
// shading path draws the culled lists. fwd_direct is therefore NOT applied at DM_VK_NATIVE=1 with DM_VK_NATIVE_CULL != 0 (loader.c asks
// etr_vkn_ncull_loader_skip), and 3.15's tricull drops the geometry stage because the records have a writer (etr_vkn_ncull_writer).
// If the kernel cannot run on this device (no bufferDeviceAddress, no subgroup ballot in compute, the pipeline fails) the writer is absent:
// the geometry stage stays in the pre-pass pipelines (3.15's "records read" verdict) and the Switch's own GS writes the records - exact,
// slower (counted, a red line).
//
// DM_VK_NATIVE_CULL (read once): 1 (default) the compute cull; 2 = 1 + verify: 1 packet in DM_VK_NATIVE_CULL_EVERY (16) also gets the
// kernel's per-triangle visibility bits; when the recording's GPU work is done (the slot's next recording) the CPU reference
// (hle_etr_vkn_ncull_ref.cpp: the same decompiled vertex shader + the GS's tests) re-evaluates the packet from the bytes captured at draw
// time; mismatches away from a rounding threshold and "a culled triangle that covers a pixel centre" (a reference rasteriser on the
// reference vertex shader's clip-space positions, the screen of the packet's resolution, top-left rule) are counted, the first ones red;
// the kernel counters (in / kept / culled by test) are on. 0 = fast33: fwd_direct as DM_GAME_PATCH says, no kernel.
// DM_VK_NATIVE_CULL_STATS=1: the kernel counters at =1 too (off by default: five atomics per subgroup on one memory word).
// Census every 10 s: "[vkn] ncull/10s [3.15б]".
#ifndef DM_HLE_ETR_VKN_NCULL_H
#define DM_HLE_ETR_VKN_NCULL_H
#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

// = hle_etr_vkn_ncull.comp's Packet (72 bytes; the old path's cscull::Packet byte for byte: tools/cscull_host runs the kernel)
typedef struct etr_vkn_ncull_packet {
    uint64_t idx, vtx, consts, rec, s1, verify;   // device addresses (consts: an offset into the batch's rows until the flush)
    uint32_t tri_count, flags, stride;            // flags: bits 0-1 index type (0 u8, 1 u16, 2 u32), 4-7 epilogue kind, 8-15 position format, 16-23 constant rows
    int32_t base_vertex;                          // stride: bits 0-7 bytes, 8-31 vertices of the bound range (0 = unchecked)
    uint32_t cull_word, s1_slots;
} etr_vkn_ncull_packet;
typedef struct { uint64_t packets, wgmap, stats; uint32_t tests, pad; } etr_vkn_ncull_push;   // = the kernel's push constants (32 bytes)
enum { ETR_NC_WG = 64 };                     // triangles per workgroup
enum { ETR_NC_T_VISIBLE = 0, ETR_NC_T_FRUSTUM = 1, ETR_NC_T_BACK = 2, ETR_NC_T_SMALL = 3 };
// position format codes (Packet.flags bits 8-15; 0 = unsupported: an identity packet)
enum { ETR_NC_F_NONE = 0, ETR_NC_F_RGB32F, ETR_NC_F_RGBA32F, ETR_NC_F_RG32F, ETR_NC_F_RGBA16F, ETR_NC_F_RGBA16_SNORM, ETR_NC_F_RGBA16_UNORM,
       ETR_NC_F_RGB16F, ETR_NC_F_RGB16_SNORM, ETR_NC_F_RG16F, ETR_NC_F_RGBA8_UNORM, ETR_NC_F_RGBA8_SNORM, ETR_NC_F_A2B10G10R10_UNORM,
       ETR_NC_F_RGB16_UNORM };   // [3.15б finish 27.11] 13: the engine's packed positions (NVN format 0x1e, layout creator 0x3269d30)
// identity reasons (the packet's triangles all appended, untested) and lost-packet reasons (nothing written: the shading pass loses it)
enum { ETR_NC_I_VS, ETR_NC_I_FMT, ETR_NC_I_INST, ETR_NC_I_VTX, ETR_NC_I_STRIDE, ETR_NC_I_ROWS, ETR_NC_I_AFFINE, ETR_NC_I_N };   // [3.15б finish] fmt split into fmt / stride / rows / affine
enum { ETR_NC_L_REC, ETR_NC_L_S1, ETR_NC_L_IDX, ETR_NC_L_ROOM, ETR_NC_L_N };
enum { ETR_NC_W_PASS, ETR_NC_W_INDIRECT, ETR_NC_W_END, ETR_NC_W_N };   // why a batch was dispatched

// ---- pure (host-tested) ----
uint32_t etr_vkn_ncull_fmt_code(VkFormat f);
uint32_t etr_vkn_ncull_fmt_bytes(uint32_t code);
// The culling GS families of the pack (CSCULL 5.1): 44 keep the word in their uniform slot 1 (c4[0].y), the 39 with the Hi-Z probe in slot 0
// (c3[0].y). in: the GS stage's uniform-buffer binding slots (n of them). Returns the word's uniform slot (0 / 1).
int etr_vkn_ncull_word_slot(const uint32_t *uniform_slots, int n);
// The loader's question (loader.c apply_game_patches): 1 = do not apply fwd_direct (DM_VK_NATIVE=1 and DM_VK_NATIVE_CULL not 0).
int etr_vkn_ncull_loader_skip(const char *dm_vk_native, const char *dm_vk_native_cull);
// The GS's tests on the vertex shader's outputs (out-codes oc[k] = loc0.x as int, screen xy[2k], xy[2k+1] = loc1.xy): ETR_NC_T_*.
int etr_vkn_ncull_tests(const int oc[3], const float xy[6], uint32_t word, uint32_t tests);
// Within rounding of a threshold (a sliver, or a small-triangle bound on an integer): two implementations may decide differently.
int etr_vkn_ncull_near(const float xy[6]);
// Pixel centres (x + 0.5, y + 0.5) of a w x h screen a triangle covers (screen coordinates; edge functions in double, top-left rule;
// cull: 0 none, 1 = drop when the signed area (as the GS computes it, times sgn) <= 0, sgn +1 / -1). The reference rasteriser of the tests
// and of the verify mode.
uint32_t etr_vkn_ncull_covers(const float xy[6], int w, int h, int cull, float sgn);
// The CPU model of one workgroup's compaction, the kernel's arithmetic: `vis` bits of n triangles (u16 vertex indices ix[3 n]) appended to
// the record words rec[0..4] (word 0 += 3 * visible, firstIndex = rec[2]) and the 16-bit list s1 (s1_slots halves): the run starts at
// rec[2] + the old word 0. Returns the indices appended (0: a run past s1 is counted but not stored, as the kernel).
uint32_t etr_vkn_ncull_model_append(uint32_t rec[5], uint16_t *s1, uint32_t s1_slots, const uint16_t *ix, const uint8_t *vis, uint32_t n);
// A packet from resolved device addresses. s1_run_dev = the device address of s1 + (first & ~1) * 2 with run_len bytes contiguous from
// there (first = record word 2 as the CPU sees it); s1_bytes = the bound s1 size. Returns 0, or -1 when the run cannot be written.
int etr_vkn_ncull_packet_s1(etr_vkn_ncull_packet *p, uint64_t s1_run_dev, uint64_t run_len, uint32_t first, uint64_t s1_bytes);
uint32_t etr_vkn_ncull_stride_word(uint32_t stride, uint64_t vb_bytes, uint32_t attr_offset, uint32_t fmt_bytes);   // 0 = unusable

// ---- the CPU reference (hle_etr_vkn_ncull_ref.cpp: the generated vertex shader as C++) ----
typedef struct { int oc[3]; float xy[6]; float pos[3][4]; } etr_vkn_ncull_dbg;
int etr_vkn_ncull_vs_kind(uint64_t vs_key);                              // 1-based kind of a decompiled pre-pass VS, 0 = none (identity)
int etr_vkn_ncull_vs_rows(int kind, const uint16_t (**rows)[2]);         // its {NVN vertex uniform slot (255 = c1), row} table; rows
int etr_vkn_ncull_vs_kinds(void);
// [3.15б finish 27.11] The kernel runs the VS's AFFINE LEAVES (its values that are affine in the position: the generator proved it from the
// operations) and the generated epilogue of the VS's kind (o0.x / o1.xy from the leaves; 38 VS share 3 epilogues). The packet's constant
// block: leaf coefficient rows, leaf offset rows, the epilogue's rows - etr_vkn_ncull_block makes it from the gathered rows (probes of the
// whole VS in double, 0 = the probes disagree: identity). etr_vkn_ncull_kern_classify = the kernel's path on the CPU (host tests).
int etr_vkn_ncull_vs_ek(int kind);                                       // the VS's epilogue kind (Packet.flags bits 4-7), 0 = none
int etr_vkn_ncull_block_rows(int kind);                                  // vec4 rows of its constant block
int etr_vkn_ncull_block(int kind, const float *rows, float *block);      // rows written, 0 = not usable
int etr_vkn_ncull_block_probe5(int kind, const float *rows, float *block);   // the same from five probes in double (host tests: the cross-check)
int etr_vkn_ncull_kern_classify(int ek, const float *block, const float a[3][4], const int v[3], uint32_t word, uint32_t tests, etr_vkn_ncull_dbg *d);
void etr_vkn_ncull_ref_fetch(const uint8_t *a, uint32_t fmt, float out[4]);   // a: >= 8 readable bytes (16 for RGBA32F)
// One triangle through the kernel's path (consts = the gathered rows): ETR_NC_T_*; d (optional) = the VS outputs.
int etr_vkn_ncull_ref_classify(int kind, const float *consts, const float a[3][4], const int v[3], uint32_t word, uint32_t tests, etr_vkn_ncull_dbg *d);

// ---- the engine (hle_etr_vkn_draw.c, vkn_rpass's hook, the census) ----
typedef struct { uint64_t addr, size; } etr_vkn_ncull_range;
typedef struct etr_vkn_ncull_in {
    uint64_t vs_key;                     // the program's vertex bundle
    uint32_t vs_kind1;                   // [5.15ж 1.12] etr_vkn_ncull_vs_kind(vs_key) + 1 when the caller knows it (0: looked up from vs_key)
    uint32_t word;                       // the GS word as this draw's GS would read it (0 = the GS appends nothing)
    etr_vkn_ncull_range s0, s1;          // the GS's storage slots 0 (records) / 1 (compacted lists) as bound
    uint64_t ib; uint32_t isz, count;    // the index list (guest address), 1 / 2 / 4 bytes an index ([3.15б fix 27.11] 1: u8 lists), indices
    uint32_t not_list;                   // [3.15б fix 27.11] the draw's topology is not a triangle list (not culled: counted)
    uint32_t prim, restart, rindex;      // [cull3 28.11] its NVN topology (5 strip, 6 fan: assembled into a list, an identity packet), primitive restart on, its index
    uint32_t nvn_fmt, attr_offset, stride, divisor;   // position attribute (location 0) and its stream
    etr_vkn_ncull_range vb;              // the stream's bound range
    const float *rows; uint32_t nrows;   // the VS's uniform rows (etr_vkn_ncull_vs_rows order), read now
    uint32_t screen_w, screen_h;         // verify: the pass's size
    float vp[4];                         // verify: the draw's viewport (x, y, w, h)
} etr_vkn_ncull_in;
int etr_vkn_ncull_mode(void);            // 0 / 1 / 2 (after install)
void etr_vkn_ncull_install(void);        // hle_etr_vkn.c with the draw install (=1): the switch; the kernel is made at the first writer() call
// 3.15's tricull asks while building a program: 1 = our kernel writes the records (the culling GS may leave the pipelines although
// fwd_direct is not applied). Makes the kernel on the first call (needs the device); 0 forever when it cannot run.
int etr_vkn_ncull_writer(void);
int etr_vkn_ncull_noting(void);   // [5.15ж] 1 = _note / _gs_fed keep what they are given (no pthread_once)
// A pre-pass draw of context ctx (recording serial, its command buffer) whose culling GS left the pipeline, recorded now.
void etr_vkn_ncull_note(int ctx, VkCommandBuffer cb, uint64_t serial, const etr_vkn_ncull_in *in);
int etr_vkn_ncull_pending(int ctx);                         // packets wait for a dispatch
void etr_vkn_ncull_flush(int ctx, VkCommandBuffer cb, int why);   // outside a render pass: the dispatch of the batch
void etr_vkn_ncull_census(void);
// [cullperf 29.11] The cost cuts (docs/CULLPERF_2026-11-29.md):
// DM_VK_NATIVE_CULL_MIN (default 256): a pre-pass draw of fewer indices than 3 x MIN is not handed to the kernel at all (no note, no
// record write) and the shading draws that surface's full list DIRECTLY (W_Draw_B, the fwd_direct form) - both sides decide by the same
// number, the surface's index count (the pre-pass list is the surface's own: cull5 census "same address" 100 %). 0 = every draw (old).
// small: 1 = a list of `count` indices is below the bar (counted for recorder ctx; ctx < 0: not counted - the shading side).
int etr_vkn_ncull_small(int ctx, uint32_t count);
int etr_vkn_ncull_small_run(const uint8_t *geo, int32_t n);   // the shading loop: any of n surfaces (geo + 0x148 i, index count at +0xc4) below the bar
// DM_VK_NATIVE_CULL_PARREC (default 1): the P3 chunk recorders of the pre-pass note their packets in their own batches (no dispatch at
// their pass ends); after the split the parent calls this on its tail buffer: ONE barrier, one pipeline bind, the chunks' dispatches, one
// barrier (=0: the pre-pass is not split while the cull is on, as before). Returns the chunks dispatched.
int etr_vkn_ncull_chunks_flush(int parent, const uint32_t *chunk_ctx, uint32_t n, VkCommandBuffer tail_cb);
int etr_vkn_ncull_par(void);   // DM_VK_NATIVE_CULL_PARREC as read (0 / 1)
// [3.15б fix 27.11] an indirect draw (the shading pass): 1 = ib is the s1 of records the kernel writes and ind one of them: bind the index
// buffer at (*buf, *off), the view of that record's list (the pieces the kernel's runs use; s1 of a virtual pool need not be one piece);
// 0 = the usual resolution; -1 = such a record whose view cannot be bound (the kernel lost its packets: count 0)
int etr_vkn_ncull_draw_ib(uint64_t ib, uint64_t ind, VkBuffer *buf, uint64_t *off);
// [cull3 28.11] The record ledger: what the shading pass reads against what was written in the same frame (frame = presents so far).
// ind_read: EVERY indirect draw of route B (any thread; ib / isz as the draw binds them) - a record of a registered s0 read with s1 as a u16
// list is logged for the frame, one read with another index buffer / size is counted (red); gs_fed: a pre-pass draw whose culling GS stayed
// in its pipeline (it writes its record itself). The frame is checked 8 frames later (every recording of it is done by then; the engine
// records the pre-pass and the shading on different threads at once, so a read can come before the note of the same frame): reads of
// records nobody wrote that frame = "NEVER WRITTEN" (red; DM_VK_NATIVE_CULL=2 names the first ones).
void etr_vkn_ncull_ind_read(uint64_t ib, uint32_t isz, uint64_t ind);
void etr_vkn_ncull_gs_fed(const etr_vkn_ncull_in *in);
// [cull4 28.11] Our shading loop (hle_etr_vkn_loop_shade.c, RB_DrawModelSurfaces' six sites: by definition reads of culling records) before
// its W_DrawInd of n surfaces whose records are ind0 + 20 i: a record outside every (s0, s1) pair a pre-pass packet / culling GS fed is
// logged for its frame ("unfed": a pre-pass path that never reached the note - nothing would ever write it), checked with the frame as
// NEVER WRITTEN. Returns 1 = draw the full lists instead (W_Draw_B, the loader's fwd_direct form): the safety latch is on - at
// DM_VK_NATIVE_CULL=1 (DM_VK_NATIVE_CULL_SAFE=1, default) records nobody wrote (no neighbouring-frame write) in 3 checked frames turn the
// six sites to full lists for the rest of the run (red line); CULL=2 only reports (its verify stays on the cull's path). 0 = draw the records.
int etr_vkn_ncull_site(uint64_t ind0, int32_t n);
// [cull4 28.11] the 2.1 twin of W_DrawInd (the game's own loop, other callers): 1 = the latch is on and ind is a record of a fed pair:
// draw this surface's full list (W_Draw_B form) instead. etr_vkn_ncull_full_on: the latch (one load; 0 = never ask full_at).
int etr_vkn_ncull_full_on(void);
int etr_vkn_ncull_full_at(uint64_t ind);
// [cull5 28.11] DM_VK_NATIVE_CULL=2: the per-surface identity check. The twin of W_DrawInd (hle_etr_vkn_wrap.c tw_bci, every shading
// draw of a record; sampled 1 in DM_VK_NATIVE_CULL_EVERY) tells what the surface itself is: its record ind, its own index list (ib, count,
// NVN index type - the list fwd_direct's W_Draw_B form draws) and its vertex ranges (vb16: nvb x {u64 address, u64 bytes}, the engine's
// BindVertexBuffers array). Checked against the pre-pass packet that fed that record this frame (its list as the kernel read it, its
// position stream): the same list (address or content, 16 bits an index as the GS stores them) = the record is this surface's; else the
// kernel's indices of ANOTHER surface are drawn with this surface's vertices (EQUAL fails: white). Census "ncull surfaces/10s [cull5]".
void etr_vkn_ncull_surf(uint64_t ind, uint64_t ib, uint32_t count, int nvn_itype, const uint8_t *vb16, int nvb);
// [cull6 28.11] DM_VK_NATIVE_CULL=2: the draw path (hle_etr_vkn_draw.c draw_body, every indirect draw of a kernel record; 1 in
// DM_VK_NATIVE_CULL_EVERY of a context) notes the record's words as the CPU sees them now; right after the render pass that drew it the
// GPU copies the record as it then is (vkn_rpass after-end hook), checked when the part is reused: a firstIndex that changed = the CPU
// rewrote the record before the GPU drew it (the ring of two record buffers reused early). Census "ncull drawn records/10s [cull6]".
// [cull7 28.11] + ib / ibuf / ioff: the draw's index buffer (guest address) and its resolved binding. A slot in DM_VK_NATIVE_CULL_S1EVERY (64)
// of the kernel's records also gets the s1 window check: the window as the GPU left it right after the kernel (the flush), as it is after the
// shading pass, the drawn triangles against the pre-pass list that fed the record, the binding's device address against the kernel's.
// Census "ncull s1 check/10s [cull7]".
void etr_vkn_ncull_shade_probe(int ctx, VkCommandBuffer cb, uint64_t serial, uint64_t ind, uint64_t ib, VkBuffer ibuf, uint64_t ioff);
void etr_vkn_ncull_test_s1every(int n);      // host tests: DM_VK_NATIVE_CULL_S1EVERY
void etr_vkn_ncull_test_s1check(void);       // host tests: check the shading parts' window snapshots now
// pure: 1 = the pre-pass list (pib, pisz bytes an index) and the surface's list (sib, sisz) hold the same n indices modulo 2^16 (the GS
// stores VertexIndex & 0xffff)
int etr_vkn_ncull_same_list(const void *pib, uint32_t pisz, const void *sib, uint32_t sisz, uint32_t n);
// pure: a strip (NVN 5) / fan (6) of n indices of isz bytes as the triangle list the GS would see (restart: an index equal to rindex cut to
// isz bytes starts a new one); out holds up to 3 * n indices of the same size. Returns the indices written (a multiple of 3).
uint32_t etr_vkn_ncull_assemble(uint32_t prim, int restart, uint32_t rindex, const void *ix, uint32_t isz, uint32_t n, void *out);
void etr_vkn_ncull_ledger_flush(void);                      // host tests: check every frame logged so far now
uint64_t etr_vkn_ncull_stat(const char *name);
void etr_vkn_ncull_test_reset(int mode, int writer);        // host tests
void etr_vkn_ncull_test_safe(int on);                       // host tests: DM_VK_NATIVE_CULL_SAFE
void etr_vkn_ncull_test_every(int n);                       // host tests: DM_VK_NATIVE_CULL_EVERY
#endif
