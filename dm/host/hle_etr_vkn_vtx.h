// [ETERNAL route B 5.15д 1.12] VERTEX PULLING in the merged vertex stage (docs/NATIVE_ROADMAP_2026-11-27.md step 5.15д,
// docs/STAGE5_15F_HANDOFF.md). The record draws of 5.15 / the series of 5.16 / PRE2's series end at every stream bind (fast60-62: ~1939
// series ends a frame are "other binds" - a stream at another base of its buffer / in another buffer: a mesh's streams sit in their buffer
// at independent offsets, no single vertexOffset carries them). Here the merged VS reads its vertex attributes itself:
//   - the record carries the streams' DEVICE ADDRESSES (buffer address + the stream's bound offset): slot 0 as two words (bits 0..31,
//     bits 32..47), slots 1..n-1 as one signed 32-bit word each (their address - slot 0's); n <= ETR_VTX_SLOTS;
//   - the merged VS's vertex inputs (vec4 float, Location) become Private variables, stored at the entry point's start from
//     pull(VertexIndex, slot address, the location's format): the attribute's bytes read through PhysicalStorageBuffer pointers (aligned
//     32-bit words; an unaligned attribute - a 6-byte stride - two words funnel-shifted), decoded as the vertex fetch of its VkFormat would;
//   - WHAT each location reads (its format, stream slot, stride, offset) are SPECIALIZATION CONSTANTS of the merged pipeline (the key's
//     vertex layout decides them: etr_vkn_vtx_layout): the driver folds every select / switch on them - the code per location is the format's
//     own decode, nothing chosen at run time;
//   - the pipeline has no vertex attribute of the engine (only the record binding): no stream is bound for such a draw, its command has
//     vertexOffset 0 (VertexIndex = the index, as the unmerged draw sees it - no VertexIndex compensation word).
// So a series / a run of the record draws ends only at the pipeline, the window set, the record chunk or the index buffer.
//
// Per location l (SPIR-V SpecId ETR_VTX_SPEC_BASE + ETR_VTX_SPEC_PER x l + j; j = ETR_VTX_J_*): the kind (ETR_VTX_K_*; 0 = the location
// is not in the layout: (0, 0, 0, 0) as the null binding gives), the stream slot, the attribute's bytes, "aligned" (stride and offset are
// multiples of 4 and the stream's address is 4-aligned: one word per 4 bytes), the stride, the offset, and per component c its bits | its
// bit offset << 8 (bits 0: missing - 0, alpha 1 / integer 1). The decode (etr_vkn_vtx_decode on the CPU, the same arithmetic as the
// shader): raw = the component's bits; UNORM raw / (2^b - 1), SNORM max(signed / (2^(b-1) - 1), -1), UINT / SINT the integer's bits (the
// translated VS reads integer attributes as float bits and casts them), FLOAT the bits (32) / unpackHalf2x16 (16), USCALED / SSCALED float().
//
// Switch DM_VK_NATIVE_REC1_VTX (read at install with REC1; needs bufferDeviceAddress of route B as 5.15в - Mali and others without it: the
// old binding): 1 (default) programs whose merged VS can be pulled get the pulled modules (else the merged modules as before); a draw of such
// a program whose layout or streams cannot be pulled (a format outside the table, more streams than slots, a stream not in our pools, an
// unaligned stream, slots farther apart than 2 GB) goes the old path (counted by reason); 2 = verify: the merged modules as before (streams
// bound), the pulled plan made for every record draw - the record's stream words decoded back against the bound buffers / offsets, each
// (program, layout)'s format plan checked against the reference conversion of its VkFormat (MISMATCHES); 0 = as before 5.15д.
// DM_VK_NATIVE_REC1_VTX_PASS (3): bit 0 the VS-only programs (the pre-pass), bit 1 programs with a fragment stage (OPAQUE and others) - which
// programs get the pulled modules (a run can measure the GPU price of each pass on its own).
// Census `[vkn] vtx [5.15д]/10s`.
#ifndef DM_HLE_ETR_VKN_VTX_H
#define DM_HLE_ETR_VKN_VTX_H
#include <stdint.h>
#include <vulkan/vulkan.h>
#include "../gfx/vkn/vkn_pso.h"

enum { ETR_VTX_SLOTS = 4, ETR_VTX_LOCS = 16, ETR_VTX_SPEC_PER = 10, ETR_VTX_SPEC_BASE = 0x4400, ETR_VTX_SPEC_N = ETR_VTX_LOCS * ETR_VTX_SPEC_PER };
enum { ETR_VTX_K_ZERO, ETR_VTX_K_UNORM, ETR_VTX_K_SNORM, ETR_VTX_K_UINT, ETR_VTX_K_SINT, ETR_VTX_K_FLOAT, ETR_VTX_K_USCALED, ETR_VTX_K_SSCALED, ETR_VTX_K_N };
enum { ETR_VTX_J_KIND, ETR_VTX_J_SLOT, ETR_VTX_J_SIZE, ETR_VTX_J_AL, ETR_VTX_J_STRIDE, ETR_VTX_J_OFF, ETR_VTX_J_C0 };   // + c: component c
// the record words of n stream slots (0 slots: none)
static inline uint32_t etr_vkn_vtx_nwords(uint32_t n) { return n ? n + 1 : 0; }

// ---- pure ----
// A VkFormat's decode (1 = in the table): kind, bytes, per component bits / bit offset (bits 0 = missing)
typedef struct { uint8_t kind, size, bits[4], boff[4]; } etr_vtx_fmt;
int etr_vkn_vtx_fmt(VkFormat f, etr_vtx_fmt *o);
// Why a (program, layout) cannot be pulled
enum { ETR_VTX_L_OK, ETR_VTX_L_FMT, ETR_VTX_L_STREAMS, ETR_VTX_L_INST, ETR_VTX_L_LOC, ETR_VTX_L_N };
typedef struct {
    uint8_t ok, why, nslot, pad;
    uint8_t sstream[ETR_VTX_SLOTS];   // the stream of slot k
    uint16_t locs;                    // the locations read from a stream (kind != 0)
    uint16_t alst;                    // the streams whose address must be 4-aligned (a location of theirs reads aligned words)
    uint16_t badfmt;                  // ETR_VTX_L_FMT: the NVN format (and its VkFormat in badvk)
    uint32_t badvk;
    uint16_t fmtn[ETR_VTX_LOCS];      // the NVN format of each location in locs (the census)
    uint8_t words[ETR_VTX_LOCS];      // 32-bit loads a vertex for each location in locs (the census: the GPU's price)
} etr_vtx_lay;
// The plan of the VS input locations `locs` (the merged module's) against vertex layout v (NULL: no vertex input) with at most nslot_max
// stream slots; spec (NULL: not wanted) = the ETR_VTX_SPEC_N specialization words. Returns ETR_VTX_L_OK or the reason (o->why).
int etr_vkn_vtx_layout(const vkn_pso_vtx *v, uint16_t locs, uint32_t nslot_max, etr_vtx_lay *o, uint32_t *spec);
// The record words of slot addresses a[0..n-1] (w: etr_vkn_vtx_nwords(n)): 0 = made, -1 = a slot more than 2 GB from slot 0 / past 2^48
int etr_vkn_vtx_words(const uint64_t *a, uint32_t n, uint32_t *w);
// The address of slot k from the record words w (the shader's arithmetic)
uint64_t etr_vkn_vtx_slot_addr(const uint32_t *w, uint32_t n, uint32_t k);
// The shader's decode of one location (spec10: its ETR_VTX_SPEC_PER words) on the CPU: bytes = the attribute's first byte (spec size
// bytes readable); out = the 4 components' float bits
void etr_vkn_vtx_decode(const uint32_t *spec10, const uint8_t *bytes, uint32_t out[4]);
// The reference: what the vertex fetch of VkFormat f gives a vec4-of-float input (Vulkan's conversion rules; integer formats: their bits;
// missing components 0, 0, 0 and 1 / integer 1). 0 = done, -1 = a format the reference does not know.
int etr_vkn_vtx_ref(VkFormat f, const uint8_t *bytes, uint32_t out[4]);
// =2: the format plan of layout v checked against the reference on n pseudo-random byte patterns each location (0 = every location equal,
// else the first location + 1 that differs); ulp: the allowed distance of UNORM / SNORM results (the shader divides)
int etr_vkn_vtx_check_fmt(const vkn_pso_vtx *v, uint16_t locs, const uint32_t *spec, uint32_t n, uint32_t ulp);

// ---- the switch and the census ----
int etr_vkn_vtx_mode(void);        // DM_VK_NATIVE_REC1_VTX (0 / 1 / 2)
int etr_vkn_vtx_pass(void);        // DM_VK_NATIVE_REC1_VTX_PASS (bit 0 VS-only programs, bit 1 programs with a fragment stage)
void etr_vkn_vtx_install(void);    // with REC1's install
void etr_vkn_vtx_test_set(int mode, int pass);
// why a draw of a pulled program goes the old path (beyond the layout's ETR_VTX_L_*: ETR_VTX_D_*)
enum { ETR_VTX_D_NOADDR = ETR_VTX_L_N, ETR_VTX_D_ALIGN, ETR_VTX_D_FAR, ETR_VTX_D_NOPIPE, ETR_VTX_D_N };
// why a program has no pulled modules
enum { ETR_VTX_P_OK, ETR_VTX_P_PASS, ETR_VTX_P_NOBDA, ETR_VTX_P_WORDS, ETR_VTX_P_SPV, ETR_VTX_P_OTHER, ETR_VTX_P_N };
void etr_vkn_vtx_note_prog(int why);                     // a built program (ETR_VTX_P_*)
// a record / series draw of a pulled program: pulled (why 0) or not (ETR_VTX_L_* / ETR_VTX_D_*); lay: its layout plan (NULL: none); idx: its
// indices (the GPU's work: vertices fetched by the shader)
void etr_vkn_vtx_note_draw(int ctx, int why, const etr_vtx_lay *lay, uint32_t idx);
void etr_vkn_vtx_note_check(int ctx, int bad_addr, int bad_fmt);   // =2: one draw checked (its address / format mismatches)
uint64_t etr_vkn_vtx_stat(const char *name);   // "pulled", "old", "old:<why>", "checks", "bad_addr", "bad_fmt", "prog:<why>", "idx", "fmt:<VkFormat>"
void etr_vkn_vtx_census(void);    // every 10 s (with REC1's)
#endif
