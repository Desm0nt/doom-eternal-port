// [ETERNAL] Plan of a GPU-deswizzled whole texture upload (gpudesw::upload in xbg_game.cpp; tests/gpu_deswizzle_test.cpp runs the
// same plan through a C++ copy of xbg_deswizzle.comp). The staging layout is exactly the CPU upload path's (get_image_slow): layers
// outer, levels inner, every level / layer at a 16-byte aligned offset, rows of blocks (compressed) or texels pitch bytes apart, so the
// VkBufferImageCopy regions are the CPU path's. Per level: either the shader (gpu) or nvn_deswizzle on the CPU into the same staging.
#pragma once
#include <stdint.h>
#include <vector>
extern "C" {
#include "../../tex/nvn_deswizzle.h"
}
// = xbg_deswizzle.comp's push constants (48 bytes): offsets in bytes from the starts of the bound source / staging ranges
struct XbgDeswPush{uint32_t src_off,src_end,row_bytes,rows,th,td,dst_off,pitch,segs,total,wide,pad;};
static_assert(sizeof(XbgDeswPush)==48,"XbgDeswPush must match xbg_deswizzle.comp");
struct XbgDeswLevel{uint32_t level,layer,w,h,depth,pitch;uint64_t begin,bytes;bool gpu;XbgDeswPush push;};
// The texture as the CPU path sees it: width/height/depth/levels/layers/bpp of the Image (bpp = bytes per texel or per block), native
// (ASTC/BC copied as blocks) or not; src_delta = bytes from the bound source start to the texture storage, src_bytes = bytes bound from
// that start. Returns the staging bytes (the CPU path's linear.size()), 0 when nvn_deswizzle_geom refuses a level (the CPU path fails
// as well). gpu_bytes: bytes of the levels the shader does. A level goes to the CPU when its geometry is not the CPU path's pitch/rows,
// its pitch is not a multiple of 4 (4-byte stores), its source is not 16-byte aligned, or anything reaches 2^31 bytes (32-bit shader math).
inline uint64_t xbg_desw_plan(const nvn_texdesc *d,uint32_t width,uint32_t height,uint32_t depth,uint32_t levels,uint32_t layers,uint32_t bpp,bool native_blocks,
                              uint64_t src_delta,uint64_t src_bytes,std::vector<XbgDeswLevel> &out,uint64_t *gpu_bytes){
    out.clear();*gpu_bytes=0;uint64_t size=0;int bw=1,bh=1;nvn_fmt_bpb(d->format,&bw,&bh);if(!native_blocks)bw=bh=1;
    const uint64_t lim=1ull<<31;
    for(uint32_t layer=0;layer<layers;layer++)for(uint32_t level=0;level<levels;level++){
        XbgDeswLevel L{};L.level=level;L.layer=layer;L.w=width>>level?width>>level:1;L.h=height>>level?height>>level:1;L.depth=depth>>level?depth>>level:1;
        const uint64_t pitch=uint64_t((L.w+bw-1)/bw)*bpp,rows=(L.h+bh-1)/bh;L.pitch=uint32_t(pitch);L.begin=(size+15)&~uint64_t(15);L.bytes=pitch*rows*L.depth;size=L.begin+L.bytes;
        uint32_t row_bytes,grows,slices,gbpb;uint64_t base;unsigned th,td;
        if(nvn_deswizzle_geom(d,level,layer,&row_bytes,&grows,&slices,&base,&th,&td,&gbpb))return 0;
        L.gpu=row_bytes==pitch && grows==rows && slices==L.depth && L.bytes && !(pitch&3) && !((src_delta+base)&15) && src_bytes<lim && src_delta+base<src_bytes && size<lim;
        if(L.gpu){XbgDeswPush &p=L.push;p.src_off=uint32_t(src_delta+base);p.src_end=uint32_t(src_bytes);p.row_bytes=row_bytes;p.rows=grows;p.th=th;p.td=td;
            p.dst_off=uint32_t(L.begin);p.pitch=uint32_t(pitch);p.segs=(row_bytes+15)/16;p.total=p.segs*grows*slices;p.wide=!(pitch&15) && !(L.begin&15);p.pad=0;*gpu_bytes+=L.bytes;}
        out.push_back(L);
    }
    return size;
}
// Workgroups (64 invocations) of one level's dispatch: x at most 32768 (the device minimum is 65535), the rest in y; the shader drops idx >= total
inline void xbg_desw_groups(uint32_t total,uint32_t *gx,uint32_t *gy){const uint32_t g=(total+63)/64;*gx=!g?1:g<32768?g:32768;*gy=g?(g+*gx-1)/ *gx:0;}
