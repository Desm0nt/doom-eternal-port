// [ETERNAL route B 0.7 27.11] Texture memory census (docs/NATIVE_ROADMAP_2026-11-27.md step 0.7): what the ~5.8 GB of route B's images
// are made of - by kind, storage pool type, format, size of one image, filled subresources, whether a draw ever selected the texture - and the
// 20 largest by serial. Step 3.1 (images by what is loaded) is designed from these lines.
//   DM_VK_NATIVE_TEXMEM   0 (default: diagnostics stay off) / 1 = the "[vkn] tex mem" lines from the texture census (hle_etr_vkn_tex.c,
//                         every 10 s): the first census with images, then every 30 s; N >= 5 = every N seconds. Costs one copy of the texture
//                         table under its lock each time (24 k records ~ 2 MB, a few ms on the census thread), nothing else.
// Not the same switch as DM_VK_NATIVE_TEXMEM_MB (the image memory cap).
// hle_etr_vkn_tex.c copies its records into etr_texmem_rec and calls etr_vkn_texmem_report; the report is pure (the host test feeds it a table).
#ifndef DM_HLE_ETR_VKN_TEXMEM_H
#define DM_HLE_ETR_VKN_TEXMEM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct etr_texmem_rec {
    uint64_t bytes;             // the image's memory (vkn_img.need); 0 = no image of its own (none / another texture's over the same storage)
    uint64_t serial, storage;   // the texture's serial, its storage bytes in the game's pool
    uint32_t w, h, d, levels, layers, fills;   // image size, subresources filled from storage so far (route B's fill)
    int32_t vf;                 // VkFormat of the image
    int8_t ptype;               // the engine's pool type 0..7, 8 virtual, -1 unknown
    uint8_t has_img, alias, bound, rt, storage_img, sub;   // sub: substitute class (hle_etr_vkn_tex.c SUB_*: 0 none, 1 BC, 2 ASTC, 3 RGB, 4 depth, 5 usage)
    uint8_t in_heap, drawn;     // registered in a texture heap / fetched by a draw's descriptor set (id_view)
    uint8_t grp;                // [3.1 29.11] its image is bound in a group's shared memory (bytes = the group's size on ONE of its images, 0 on the others)
} etr_texmem_rec;

int etr_vkn_texmem_period(void);   // 0 = off, else seconds between reports (DM_VK_NATIVE_TEXMEM, read once)
// Due now (t_ns = monotonic now): 1 = make a report (the census then copies the table). nimg = images alive (the first report waits for some).
int etr_vkn_texmem_due(uint64_t t_ns, uint64_t nimg);
// The lines, each through out(line, u); returns the number of lines.
int etr_vkn_texmem_report(const etr_texmem_rec *r, uint32_t n, void (*out)(const char *line, void *u), void *u);
const char *etr_vkn_texmem_fmt_name(int32_t vk_format, char buf[16]);

#ifdef __cplusplus
}
#endif
#endif
