// [ETERNAL route B 2.8] The target dump of vkn_mprof (vkn_mprof.h, DM_VK_NATIVE_DUMP): the colour attachments of one presented frame read back
// and written as the old path's debug dump writes its images (dm/gfx/vulkan/engine/xbg_game.cpp debug_dump_frame: mip 0, layer 0, tightly
// packed, <serial>_n<nvn fmt>_v<vk fmt>_<w>x<h>x<d>[_present].raw + index.txt), so tools/dump2png.py shows both and tools/etr_dump_compare.py
// pairs them by the HLE texture serial. No game addresses.
// The frame rule (the same at DM_VK_NATIVE=0, where xbg_game.cpp reads the switch): present #N (1-based count of presents since boot).
// Route B: from present #N-1 on, every pass begun (vkn_mprof_pass_begin) notes its colour attachments; at present #N (after the present's
// submit: everything of frame N is queued before it) the copies go into the frame prologue (vkn_mtf_prologue: it runs first in the next
// submit, i.e. after all of frame N on the one queue and before anything queued after the present): each image rest -> TRANSFER_SRC ->
// copy into one host-visible buffer -> rest (the resting-layout rule of vkn_rpass), then a host barrier. The files are written at a later
// present, once the submit that carried the prologue is done (vkn_mtf_done of the next item serial), from the present thread.
// Not dumped (as the old path): depth / stencil, multisampled, compressed images; more than 64 images or 256 MB in all.
#if defined(DM_GAME_DOS2) || defined(DM_VKN_CORE)
#include "vkn_mprof.h"
#include "vkn.h"
#include "vkn_mtf.h"
#include "vkn_rpass.h"
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define RED "\xe3\x80\x90\xe7\xba\xa2\xe3\x80\x91"
enum { DIMG = 64, IDLE = 0, COLLECT = 1, WAIT = 2 };
static const uint64_t CAP = 256ull << 20;
int vkn_mprof_dump_collect;   // 1 while the frame to dump records (read by vkn_mprof_pass_begin_, relaxed)
static struct {
    pthread_mutex_t mu; int armed, state; uint64_t at[4]; uint32_t nat, next; char dir[400];
    vkn_img *img[DIMG]; uint32_t nimg, npass[DIMG], ctx[DIMG], bpp[DIMG], w[DIMG], h[DIMG], fmt[DIMG]; uint64_t tag[DIMG], off[DIMG], bytes[DIMG];
    const vkn_img *present; uint64_t frame, serial, total;
    VkBuffer buf; VkDeviceMemory mem; void *cpu;
    uint64_t written, images;
} d = {.mu = PTHREAD_MUTEX_INITIALIZER};

void vkn_mprof_dump_arm(const uint64_t frames[4], const char *dir) {
    pthread_mutex_lock(&d.mu);
    d.nat = 0;
    for (int i = 0; i < 4; i++) if (frames[i] > 1 && (!d.nat || frames[i] > d.at[d.nat - 1])) d.at[d.nat++] = frames[i];
    snprintf(d.dir, sizeof d.dir, "%s", dir ? dir : "");
    d.armed = d.nat && dir && *dir; d.next = 0; d.state = IDLE;
    pthread_mutex_unlock(&d.mu);
    if (d.armed) vkn_logf("dump: DM_VK_NATIVE_DUMP: the colour targets of presents #%llu%s%s%s -> %s/dump-vkn-<N>/ (the old path's naming; same frame rule at DM_VK_NATIVE=0)",
                          (unsigned long long)d.at[0], d.nat > 1 ? ", more" : "", "", "", d.dir);
}
int vkn_mprof_dump_pending(void) { pthread_mutex_lock(&d.mu); const int r = d.state == WAIT; pthread_mutex_unlock(&d.mu); return r; }

static void note_img(vkn_img *im, uint32_t ctx) {   // under d.mu
    if (!im) return;
    for (uint32_t i = 0; i < d.nimg; i++) if (d.img[i] == im) { d.npass[i]++; return; }
    if (d.nimg >= DIMG) return;
    d.img[d.nimg] = im; d.npass[d.nimg] = 1; d.ctx[d.nimg] = ctx; d.nimg++;
}
void vkn_mprof_dump_note_(uint32_t ctx, const vkn_mprof_pass *p) {
    pthread_mutex_lock(&d.mu);
    if (d.state == COLLECT) for (uint32_t i = 0; i < p->ncolor && i < VKN_MP_COLORS; i++) note_img(p->img[i], ctx);
    pthread_mutex_unlock(&d.mu);
}

static void rec_copies(VkCommandBuffer cb, void *arg) {   // the prologue (vkn_mtf's lock)
    (void)arg;
    for (uint32_t i = 0; i < d.nimg; i++) {
        if (!d.bytes[i]) continue;
        vkn_img *im = d.img[i]; const VkImageLayout rest = vkn_rp_rest(im);
        VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                                  .oldLayout = rest, .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                  .image = im->img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        const VkBufferImageCopy c = {.bufferOffset = d.off[i], .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {d.w[i], d.h[i], 1}};
        vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, d.buf, 1, &c);
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; b.newLayout = rest;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    }
    const VkMemoryBarrier hb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, NULL, 0, NULL);
}
static void free_buf(void) {   // under d.mu
    const vkn_dev *dv = vkn_device();
    if (dv && d.cpu) vkUnmapMemory(dv->dev, d.mem);
    if (dv && d.buf) vkDestroyBuffer(dv->dev, d.buf, NULL);
    if (dv && d.mem) vkFreeMemory(dv->dev, d.mem, NULL);
    d.buf = VK_NULL_HANDLE; d.mem = VK_NULL_HANDLE; d.cpu = NULL;
}
static int record_locked(void) {   // 0 = recorded
    const vkn_dev *dv = vkn_device();
    if (!dv) return -1;
    d.total = 0; uint32_t n = 0, skipped = 0;
    for (uint32_t i = 0; i < d.nimg; i++) {
        vkn_img *im = d.img[i]; d.bytes[i] = 0;
        const uint32_t bpp = vkn_mprof_fmt_bytes(im->d.format);
        if (!bpp || vkn_fmt_is_depth(im->d.format) || vkn_fmt_is_compressed(im->d.format) || im->d.samples > VK_SAMPLE_COUNT_1_BIT || !im->bound ||
            !(im->d.usage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) || im->d.type == VK_IMAGE_TYPE_3D) { skipped++; continue; }
        const uint64_t bytes = (uint64_t)im->d.w * im->d.h * bpp;
        if (!bytes || bytes > (64ull << 20) || d.total + bytes > CAP) { skipped++; continue; }
        d.off[i] = d.total; d.bytes[i] = bytes; d.bpp[i] = bpp; d.w[i] = im->d.w; d.h[i] = im->d.h; d.fmt[i] = (uint32_t)im->d.format; d.tag[i] = im->tag;
        d.total = (d.total + bytes + 255) & ~255ull; n++;
    }
    if (!n) { vkn_logf(RED "dump: frame %llu: none of the %u colour targets can be read back (%u skipped)", (unsigned long long)d.frame, d.nimg, skipped); return -1; }
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = d.total, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(dv->dev, &bi, NULL, &d.buf) != VK_SUCCESS) { d.buf = VK_NULL_HANDLE; vkn_logf(RED "dump: no read-back buffer of %llu MB", (unsigned long long)(d.total >> 20)); return -1; }
    VkMemoryRequirements r; vkGetBufferMemoryRequirements(dv->dev, d.buf, &r);
    const int t = vkn_mem_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    const VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = r.size, .memoryTypeIndex = (uint32_t)(t < 0 ? 0 : t)};
    if (t < 0 || vkAllocateMemory(dv->dev, &ai, NULL, &d.mem) != VK_SUCCESS) { d.mem = VK_NULL_HANDLE; free_buf(); vkn_logf(RED "dump: no read-back memory"); return -1; }
    if (vkBindBufferMemory(dv->dev, d.buf, d.mem, 0) != VK_SUCCESS || vkMapMemory(dv->dev, d.mem, 0, VK_WHOLE_SIZE, 0, &d.cpu) != VK_SUCCESS || !d.cpu) { d.cpu = NULL; free_buf(); vkn_logf(RED "dump: map failed"); return -1; }
    const uint64_t q = vkn_mtf_queued();
    if (vkn_mtf_prologue(rec_copies, NULL)) { free_buf(); vkn_logf(RED "dump: the prologue refused the copies"); return -1; }
    d.serial = q + 1;   // the first submit after this carries the prologue; one that carries item q + 1 is that one or later (one queue)
    vkn_logf("dump: frame %llu: %u colour targets (%u skipped: depth, msaa, compressed, 3D, unbound or over the cap), %.1f MB recorded for read-back",
             (unsigned long long)d.frame, n, skipped, (double)d.total / 1048576.0);
    return 0;
}
static void write_locked(void) {
    char dir[512]; snprintf(dir, sizeof dir, "%s/dump-vkn-%llu", d.dir, (unsigned long long)d.frame);
    if (mkdir(dir, 0775) && errno != EEXIST) { vkn_logf(RED "dump: cannot make %s (errno %d)", dir, errno); return; }
    char ip[600]; snprintf(ip, sizeof ip, "%s/index.txt", dir);
    FILE *ix = fopen(ip, "wb"); uint32_t nw = 0;
    for (uint32_t i = 0; i < d.nimg; i++) {
        if (!d.bytes[i]) continue;
        const int pres = d.img[i] == d.present;
        char name[200], path[800];
        snprintf(name, sizeof name, "%llu_n0_v%u_%ux%ux1%s.raw", (unsigned long long)d.tag[i], d.fmt[i], d.w[i], d.h[i], pres ? "_present" : "");
        snprintf(path, sizeof path, "%s/%s", dir, name);
        FILE *f = fopen(path, "wb");
        if (!f) { vkn_logf(RED "dump: cannot write %s", path); continue; }
        fwrite((const uint8_t *)d.cpu + d.off[i], 1, (size_t)d.bytes[i], f); fclose(f); nw++;
        if (ix) fprintf(ix, "path=native %s bpp=%u levels=%u layers=%u passes=%u first_ctx=%u\n", name, d.bpp[i], d.img[i]->d.levels, d.img[i]->d.layers, d.npass[i], d.ctx[i]);
    }
    if (ix) fclose(ix);
    d.written++; d.images += nw;
    vkn_logf("dump: frame %llu: %u targets, %.1f MB -> %s (tools/dump2png.py, tools/etr_dump_compare.py <old dump> %s)", (unsigned long long)d.frame, nw, (double)d.total / 1048576.0, dir, dir);
}
void vkn_mprof_dump_present(uint64_t frame, const vkn_img *presented) {
    if (!d.armed) return;
    pthread_mutex_lock(&d.mu);
    if (d.state == WAIT && frame >= d.frame + 2 && vkn_mtf_done(d.serial)) { write_locked(); free_buf(); d.state = IDLE; d.next++; }
    if (d.state == COLLECT && frame >= d.at[d.next]) {
        __atomic_store_n(&vkn_mprof_dump_collect, 0, __ATOMIC_RELAXED);
        if (frame == d.at[d.next]) { note_img((vkn_img *)presented, 0); d.present = presented; d.frame = frame; }
        if (frame == d.at[d.next] && !record_locked()) d.state = WAIT;
        else { if (frame != d.at[d.next]) vkn_logf(RED "dump: present #%llu missed (now #%llu)", (unsigned long long)d.at[d.next], (unsigned long long)frame); d.state = IDLE; d.next++; }
    }
    while (d.state == IDLE && d.next < d.nat && frame + 1 > d.at[d.next]) { vkn_logf(RED "dump: present #%llu already passed: skipped", (unsigned long long)d.at[d.next]); d.next++; }
    if (d.state == IDLE && d.next < d.nat && frame + 1 == d.at[d.next]) { d.state = COLLECT; d.nimg = 0; __atomic_store_n(&vkn_mprof_dump_collect, 1, __ATOMIC_RELAXED); }
    if (d.next >= d.nat && d.state == IDLE) d.armed = 0;
    pthread_mutex_unlock(&d.mu);
}
#endif
