// [ETERNAL] Host check of the GPU deswizzle against the CPU one (dm/gfx/tex/nvn_deswizzle.c): no Vulkan or GPU.
//  1. xbg_deswizzle_math.h (the very text xbg_deswizzle.comp compiles) == nvn_bl_offset at random points of random geometries.
//  2. Random textures (formats, targets, sizes, mips, layers, source misalignment): xbg_desw_plan + a C++ copy of xbg_deswizzle.comp's
//     main() run over the plan's dispatches == the CPU path's staging (nvn_deswizzle per level / layer, same layout); nothing written
//     outside a level's range, CPU-fallback levels included.
// Build (host, from this directory; any C11 / C++17 compiler):
//   clang -O2 -c ../../../tex/nvn_deswizzle.c ../../../nvn/nvn_tex.c
//   clang++ -std=c++17 -O2 gpu_deswizzle_test.cpp nvn_deswizzle.o nvn_tex.o -o gpu_deswizzle_test
// Run: gpu_deswizzle_test [iterations]   (prints PASS / FAIL lines, exit code = failures)
#include "../xbg_deswizzle_math.h"
#include "../xbg_deswizzle_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <random>
#include <vector>

static int failures;
#define CHECK(e,...) do{if(!(e)){if(failures++<20){printf("FAIL line %d: %s: ",__LINE__,#e);printf(__VA_ARGS__);printf("\n");}}}while(0)

// xbg_deswizzle.comp main() for every invocation of one dispatch (groups as gpudesw records them); bounds-checked buffers
static void shader(const XbgDeswPush &pc,const std::vector<uint8_t> &src,std::vector<uint8_t> &dst,uint32_t gx,uint32_t gy){
    for(uint32_t wy=0;wy<gy;wy++)for(uint32_t wx=0;wx<gx;wx++)for(uint32_t li=0;li<64;li++){
        uint idx=(wy*gx+wx)*64u+li;if(idx>=pc.total)continue;
        uint x=desw_x(idx,pc.segs),y=desw_y(idx,pc.segs,pc.rows),z=desw_z(idx,pc.segs,pc.rows);
        uint at=pc.src_off+desw_bl(x,y,z,pc.row_bytes,pc.rows,pc.th,pc.td);
        uint32_t v[4]={0,0,0,0};if(at+16u<=pc.src_end){CHECK((at&15)==0 && size_t(at)+16<=src.size(),"read at=%u",at);if(size_t(at)+16<=src.size())memcpy(v,src.data()+at,16);}
        uint n=pc.row_bytes-x<16u?pc.row_bytes-x:16u,o=pc.dst_off+desw_dst(x,y,z,pc.rows,pc.pitch);
        if(pc.wide!=0u && n==16u){CHECK((o&15)==0 && size_t(o)+16<=dst.size(),"wide write o=%u",o);if(size_t(o)+16<=dst.size())memcpy(dst.data()+o,v,16);}
        else{CHECK((o&3)==0 && size_t(o)+n<=dst.size(),"write o=%u n=%u",o,n);uint i=o>>2;for(uint k=0;k*4u<n;k++)if(size_t(i+k)*4+4<=dst.size())memcpy(dst.data()+size_t(i+k)*4,&v[k],4);}
    }
}

int main(int argc,char **argv){
    const int iters=argc>1?atoi(argv[1]):400;std::mt19937 rng(12345);
    auto rnd=[&](uint32_t lo,uint32_t hi){return lo+uint32_t(rng()%(uint64_t(hi)-lo+1));};
    // 1. point checks
    uint64_t points=0;
    for(int g=0;g<20000;g++){
        uint32_t row_bytes=rnd(1,70000),rows=rnd(1,9000),slices=rnd(1,40);unsigned th=rnd(0,5),td=rnd(0,5);
        for(int k=0;k<16;k++){uint32_t x=rnd(0,(row_bytes-1)/16)*16,y=rnd(0,rows-1),z=rnd(0,slices-1);
            uint64_t ref=nvn_bl_offset(x,y,z,row_bytes,rows,th,td);if(ref+16>=(1ull<<31))continue;++points;
            uint got=desw_bl(x,y,z,row_bytes,rows,th,td);CHECK(got==ref,"bl(%u,%u,%u rb=%u rows=%u th=%u td=%u) gpu=%u cpu=%llu",x,y,z,row_bytes,rows,th,td,got,(unsigned long long)ref);}
        // the piece index decomposition visits every (x, y, z) of the destination once
        if(g<200){uint32_t segs=(row_bytes+15)/16;uint64_t total=uint64_t(segs)*rows*slices;if(total<2000000)for(int k=0;k<8;k++){uint idx=uint(rng()%total);
            CHECK(desw_x(idx,segs)==idx%segs*16 && desw_y(idx,segs,rows)==idx/segs%rows && desw_z(idx,segs,rows)==idx/segs/rows && (desw_z(idx,segs,rows)*rows+desw_y(idx,segs,rows))*segs+desw_x(idx,segs)/16==idx,"idx %u",idx);}}
    }
    printf("points checked: %llu\n",(unsigned long long)points);
    // 2. whole textures: formats {format, bpb} (block sizes from nvn_fmt_bpb)
    const int formats[]={0x01,0x0D,0x25,0x29,0x2E,0x19,0x42,0x43,0x4F,0x79,0x7D,0x80,0x84,0x86};   // R8 RG8 RGBA8 RGBA16F RGBA32F RGB8 BC1 BC2 BC7 ASTC 4x4/6x5../10x10/12x12
    const int targets[]={0,1,2,3,4,7,8,9};
    uint64_t textures=0,gpu_levels=0,cpu_levels=0,wide_levels=0,gpu_bytes_all=0;
    for(int it=0;it<iters;it++){
        nvn_texdesc d{};d.format=formats[rnd(0,sizeof formats/sizeof *formats-1)];d.target=targets[rnd(0,sizeof targets/sizeof *targets-1)];d.samples=1;
        int bw,bh,bpb=nvn_fmt_bpb(d.format,&bw,&bh);const bool native=bw>1 || bh>1;
        if(d.target==2 && native)d.target=1;   // block-compressed volumes do not occur
        const uint32_t big=rnd(0,9)==0?2048:d.target==2?96:700;
        d.width=rnd(1,big);d.height=d.target==0?1:d.target==3?rnd(1,6):rnd(1,big);d.depth=d.target==2?rnd(1,48):d.target==4?rnd(1,5):d.target==9?6*rnd(1,2):1;
        if(d.target==8 || d.target==9)d.height=d.width;
        uint32_t maxl=1;while(((d.width|(d.target==2?d.depth:0)|(d.target==0 || d.target==3?0:d.height))>>maxl))maxl++;d.levels=rnd(1,maxl);
        if(rnd(0,3)==0)d.pkg_block_h=rnd(1,5);
        nvn_texlayout L;nvn_tex_layout(&d,&L);if(!L.size || L.size>(256u<<20)){--it;continue;}
        const uint32_t width=d.width,height=(d.target==0 || d.target==3)?1:d.height,depth=d.target==2?d.depth:1,layers=L.layers,bpp=uint32_t(bpb);
        // source: the storage at src_delta inside the bound range (0 / 16-aligned / misaligned like an unaligned zc view)
        const uint32_t delta=rnd(0,2)==0?0:rnd(0,1)?16*rnd(0,15):rnd(0,255);
        std::vector<uint8_t> src(size_t(delta)+L.size+16);for(auto &b:src)b=uint8_t(rng());
        std::vector<XbgDeswLevel> plan;uint64_t gpu_bytes=0;
        const uint64_t total=xbg_desw_plan(&d,width,height,depth,d.levels,layers,bpp,native,delta,delta+L.size,plan,&gpu_bytes);
        CHECK(total,"plan refused fmt=%#x target=%d %ux%ux%u",d.format,d.target,d.width,d.height,d.depth);if(!total)continue;
        // CPU path (get_image_slow): nvn_deswizzle per level / layer into the same layout
        std::vector<uint8_t> ref(total,0xA5),out(total,0xA5);
        for(const auto &l:plan)CHECK(nvn_deswizzle(&d,l.level,l.layer,src.data()+delta,ref.data()+l.begin,l.pitch)==0,"cpu deswizzle level=%u",l.level);
        // GPU path: the shader for gpu levels, nvn_deswizzle into the staging for the rest
        for(const auto &l:plan){
            if(!l.gpu){nvn_deswizzle(&d,l.level,l.layer,src.data()+delta,out.data()+l.begin,l.pitch);++cpu_levels;continue;}
            uint32_t gx,gy;xbg_desw_groups(l.push.total,&gx,&gy);CHECK(gx && gy && uint64_t(gx)*gy*64>=l.push.total,"groups");
            shader(l.push,src,out,gx,gy);++gpu_levels;wide_levels+=l.push.wide!=0;}
        gpu_bytes_all+=gpu_bytes;++textures;
        for(const auto &l:plan){const size_t at=size_t(l.begin);
            if(memcmp(ref.data()+at,out.data()+at,size_t(l.bytes))){size_t i=0;while(ref[at+i]==out[at+i])i++;
                CHECK(false,"MISMATCH fmt=%#x target=%d %ux%ux%u levels=%u layers=%u level=%u layer=%u gpu=%d first_diff=%zu delta=%u",d.format,d.target,d.width,d.height,d.depth,d.levels,layers,l.level,l.layer,int(l.gpu),i,delta);}}
        // padding between levels untouched (no write outside a level's range)
        {size_t end=0;for(const auto &l:plan){for(size_t i=end;i<l.begin;i++)CHECK(out[i]==0xA5,"padding written at %zu",i);end=size_t(l.begin+l.bytes);}}
    }
    printf("textures=%llu gpu_levels=%llu (wide %llu) cpu_levels=%llu gpu_MB=%.1f\n",(unsigned long long)textures,(unsigned long long)gpu_levels,(unsigned long long)wide_levels,(unsigned long long)cpu_levels,gpu_bytes_all/1048576.0);
    printf(failures?"FAIL (%d)\n":"PASS\n",failures);return failures;
}
