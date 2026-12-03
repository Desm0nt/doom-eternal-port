// [nonadreno] bc-astc-gpu (DM_GFX_BC_ASTC, port-common/modules/bc-astc-gpu): host-side rules and the self-test of the GPU ASTC encoder
// that stores GPU-decoded BC1 / BC2 / BC3 / BC7 textures as ASTC 4x4 instead of RGBA8 (8 bits a texel instead of 32: 4x less memory and
// sampling bandwidth than the decoded texture; BC1's own 4 bits become 8). No Vulkan calls: the engine
// (xbg_bc_astc.inc, namespace bcastc) runs the GPU side, engine/tests/bc_astc_encode_test.cpp runs all of this on the host with the
// encoder compiled as C++ and writes xbg_bc_astc_kat.h (the expected error of every self-test block).
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <vector>
#include "xbg_texture.h"
#include "xbg_bc_gpu.h"
#include "xbg_astc_ref_decode.h"
#include "xbg_bc_astc_kat.h"

// The NVN BC formats that may be stored as ASTC 4x4 and their family (a linear format and its sRGB partner: copies and views stay
// inside a family, xbg_bc_view_compatible), -1 for the others (BC4 / BC5 / BC6H keep the decode path's formats).
static inline int xbg_bc_astc_family(uint32_t nvn) {
    switch(nvn){case 0x41:case 0x45:return 0;case 0x42:case 0x46:return 1;case 0x43:case 0x47:return 2;case 0x44:case 0x48:return 3;case 0x4d:case 0x4e:return 4;default:return -1;}
}
static inline const char *xbg_bc_astc_family_name(int f) {static const char *const n[5]={"bc1","bc1a","bc2","bc3","bc7"};return f>=0 && f<5?n[f]:"-";}
static inline uint32_t xbg_bc_astc_linear(int family) {static const uint32_t l[5]={0x41,0x42,0x43,0x44,0x4d};return family>=0 && family<5?l[family]:0;}
static inline uint32_t xbg_bc_astc_srgb(int family) {static const uint32_t s[5]={0x45,0x46,0x47,0x48,0x4e};return family>=0 && family<5?s[family]:0;}
static inline bool xbg_bc_astc_is_srgb(uint32_t nvn) {return (nvn>=0x45 && nvn<=0x48) || nvn==0x4e;}
// The ASTC 4x4 format of an NVN BC format of these families (sRGB stays sRGB: the decoder's bytes are sRGB-encoded either way).
static inline VkFormat xbg_bc_astc_vk_format(uint32_t nvn) {
    return xbg_bc_astc_family(nvn)<0?VK_FORMAT_UNDEFINED:xbg_bc_astc_is_srgb(nvn)?VK_FORMAT_ASTC_4x4_SRGB_BLOCK:VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
}
// The encoder's direct mode for a format (xbg_bc_astc.glsl xbg_astc_direct): 1 BC1 colour block in words 0-1, 2 BC2 / BC3 colour block
// in words 2-3, 0 none (BC7).
static inline uint32_t xbg_bc_astc_direct(uint32_t nvn) {const int f=xbg_bc_astc_family(nvn);return f==0 || f==1?1u:f==2 || f==3?2u:0u;}
// Push-constant flags of one encode dispatch: direct | words per BC block << 8.
static inline uint32_t xbg_bc_astc_flags(uint32_t nvn) {return xbg_bc_astc_direct(nvn)|((xbg_bc_astc_family(nvn)<=1?2u:4u)<<8);}

// Per image: why a texture of an encoded family stays RGBA8 (NULL: it may be ASTC). NVN flags 0x4 = image (storage) use, 0x10 = linear
// (uploaded through the single-buffer path, CPU-decoded). The overlay's keep rules (xbg_astc_overlay.h xbg_astc_keep_bc, same text) are
// kept: not 2D (1D, 3D, 1D array), the virtual-texture cache shape (one level, 4096 x 4096 or more), BC3 arrays.
// vt: DM_GFX_BC_ASTC_VT=1 lifts the VT-cache-shape and BC3-array rules (those textures are written by the game at run time; with the
// GPU encoder that only costs encode time per partial upload).
static inline const char *xbg_bc_astc_shape(uint32_t nvn, int target, uint32_t w, uint32_t h, uint32_t levels, uint32_t layers, int samples,
                                            uint32_t nvn_flags, bool vt) {
    if(samples>1)return "multisample";
    if(nvn_flags&0x4)return "storage";
    if(nvn_flags&0x10)return "linear";
    if(target==0 || target==2 || target==3)return "not-2d";
    if(!vt && levels==1 && w>=4096 && h>=4096)return "vt-cache-shape";
    if(!vt && xbg_bc_astc_family(nvn)==3 && (target==4 || layers>1))return "bc3-array";
    return nullptr;
}

// ---------------------------------------------------------------- self-test blocks (identical on the device and the host)
// Categories: RGBA blocks given as texels (gradients, flat, alpha edges, GameNative's self-test block; no BC source, direct 0), then for
// each family random BC blocks (xbg_bc_kat_blocks; BC2 / BC3 half with one alpha value, so the direct path runs) decoded by the CPU
// decoder (the bytes the GPU decoder writes, bc_gpu_decode_test). Texels: 16 x RGBA8 per block, row-major.
struct XbgAstcKatSet {
    struct Cat { const char *name; uint32_t nvn, first, count; };
    std::vector<Cat> cats; std::vector<uint8_t> rgba; std::vector<uint32_t> bc;   // bc: 4 words per block (BC1: words 2-3 zero)
    uint32_t blocks() const {return uint32_t(rgba.size()/64);}
};
static inline void xbg_bc_astc_kat_rgba(std::vector<uint8_t> &o) {
    auto blk=[&](auto f){for(int i=0;i<16;i++){uint8_t p[4];f(i&3,i>>2,i,p);o.insert(o.end(),p,p+4);}};
    // GameNative's ASTC self-test block (varying alpha; wrapper_bcn_gpu.c, golden 0xffc10253 0xb57f7460 0xd9d04b38 0x01256a2b)
    blk([](int,int,int i,uint8_t *p){p[0]=uint8_t(i*17);p[1]=uint8_t(255-i*15);p[2]=uint8_t((i&3)*80);p[3]=uint8_t(40+i*13);});
    // gradients: horizontal, vertical, diagonal, per channel, opaque and with alpha
    for(int k=0;k<12;k++)blk([k](int x,int y,int,uint8_t *p){const int s=k%3==0?x:k%3==1?y:x+y,step=4+k*5;
        p[0]=uint8_t(std::min(255,20+s*step));p[1]=uint8_t(std::max(0,200-s*step/2));p[2]=uint8_t((k*37+s*step/3)&255);p[3]=uint8_t(k<6?255:std::min(255,64+s*24));});
    // flat (void extent): black, white, transparent, mid colours
    static const uint8_t flat[6][4]={{0,0,0,255},{255,255,255,255},{0,0,0,0},{128,64,32,255},{17,200,99,128},{255,0,255,1}};
    for(const auto &f:flat)blk([&f](int,int,int,uint8_t *p){memcpy(p,f,4);});
    // alpha edges: hard 0 / 255 splits (foliage cut-outs) at every column / row, colour constant and varying
    for(int k=0;k<8;k++)blk([k](int x,int y,int,uint8_t *p){const bool in=k<4?x>=k:y>=(k-4);p[0]=uint8_t(90+x*20);p[1]=uint8_t(160-y*10);p[2]=uint8_t(k*30);p[3]=in?255:0;});
    // two-colour checker and a hard colour edge (single partition worst cases)
    blk([](int x,int y,int,uint8_t *p){const bool c=(x^y)&1;p[0]=c?250:10;p[1]=c?240:20;p[2]=c?5:220;p[3]=255;});
    blk([](int x,int,int,uint8_t *p){p[0]=x<2?255:0;p[1]=x<2?0:255;p[2]=40;p[3]=255;});
}
static inline void xbg_bc_astc_kat(XbgAstcKatSet &s) {
    s.cats.clear();s.rgba.clear();s.bc.clear();
    xbg_bc_astc_kat_rgba(s.rgba);s.bc.assign(size_t(s.blocks())*4,0u);s.cats.push_back({"rgba",0,0,s.blocks()});
    static const uint32_t fmts[5]={0x41,0x42,0x43,0x44,0x4d};
    for(uint32_t f:fmts){
        const uint32_t bb=f<=0x42?8:16,n=f==0x4d?64:48;std::vector<uint8_t> raw;xbg_bc_kat_blocks(f,bb,n,raw);
        for(uint32_t i=0;i<n;i++){uint8_t *b=raw.data()+size_t(i)*bb;
            if((f==0x43 || f==0x44) && (i&1)){if(f==0x43){const uint8_t a=uint8_t(b[0]&15);for(int k=0;k<8;k++)b[k]=uint8_t(a|a<<4);}else{b[1]=b[0];memset(b+2,0,6);}}   // one alpha value
            if(f<=0x42 && (i&3)==3){uint16_t c0,c1;memcpy(&c0,b,2);memcpy(&c1,b+2,2);if(c0>c1){memcpy(b,&c1,2);memcpy(b+2,&c0,2);}}   // some three-colour blocks
        }
        const uint32_t first=s.blocks();s.cats.push_back({xbg_bc_astc_family_name(xbg_bc_astc_family(f)),f,first,n});
        for(uint32_t i=0;i<n;i++){uint8_t px[128];xbg_decode_block(f,raw.data()+size_t(i)*bb,bb,px,sizeof px);s.rgba.insert(s.rgba.end(),px,px+64);
            uint32_t w[4]={0,0,0,0};memcpy(w,raw.data()+size_t(i)*bb,bb);s.bc.insert(s.bc.end(),w,w+4);}
    }
}

// ---------------------------------------------------------------- checks
// Block decoded with the reference decoder (LDR profile, top byte of the UNORM16 result = the UNORM8 texel); error: an ASTC error block.
static inline bool xbg_bc_astc_decode(const uint8_t blk[16], uint8_t out[64]) {
    uint16_t px[64];AstcRefInfo info{};astcref::decode_block(blk,4,4,0,px,&info);
    for(int i=0;i<64;i++)out[i]=uint8_t(px[i]>>8);
    return !info.error;
}
static inline double xbg_bc_astc_mse(const uint8_t *a, const uint8_t *b) {double s=0;for(int i=0;i<64;i++){const double d=double(a[i])-double(b[i]);s+=d*d;}return s/64.0;}
static inline double xbg_bc_astc_psnr(double mse) {return mse<=1e-9?99.0:10.0*log10(255.0*255.0/mse);}
// The self-test verdict of one set of encoded blocks (16 bytes each, in the set's order). A block fails when it is an ASTC error block,
// all zero, or its error exceeds the host's (xbg_bc_astc_kat_mse3 / _mse1 for 3 / 1 candidates; expected = null: not compared) * 1.25 + 10
// (GameNative's tolerance for its golden block: room for an endpoint rounded one level the other way by the GPU's float arithmetic).
static inline const float *xbg_bc_astc_kat_expected(uint32_t cands) {return XBG_BC_ASTC_KAT_N?(cands>=3?xbg_bc_astc_kat_mse3:xbg_bc_astc_kat_mse1):nullptr;}
struct XbgAstcKatResult {
    uint32_t blocks=0,bad=0,error=0,zero=0,worse=0,first_bad=UINT32_MAX;double mse_sum=0,min_psnr=99;
    struct Cat { double psnr_sum=0,min_psnr=99;uint32_t n=0,bad=0; } cat[8];
};
static inline XbgAstcKatResult xbg_bc_astc_check(const XbgAstcKatSet &s, const uint8_t *enc, const float *expected) {
    XbgAstcKatResult r;r.blocks=s.blocks();
    for(uint32_t i=0;i<s.blocks();i++){
        const uint8_t *b=enc+size_t(i)*16;static const uint8_t z[16]={};uint8_t out[64];
        const bool zero=!memcmp(b,z,16),ok=xbg_bc_astc_decode(b,out);const double mse=xbg_bc_astc_mse(out,s.rgba.data()+size_t(i)*64);
        const bool worse=expected && i<XBG_BC_ASTC_KAT_N && !(mse<=double(expected[i])*1.25+10.0);
        const bool bad=zero || !ok || worse;
        r.zero+=zero;r.error+=!ok;r.worse+=worse;
        if(bad){++r.bad;if(r.first_bad==UINT32_MAX)r.first_bad=i;}
        const double p=xbg_bc_astc_psnr(mse);r.mse_sum+=mse;if(p<r.min_psnr)r.min_psnr=p;
        for(size_t c=0;c<s.cats.size() && c<8;c++)if(i>=s.cats[c].first && i<s.cats[c].first+s.cats[c].count){
            XbgAstcKatResult::Cat &k=r.cat[c];k.psnr_sum+=p;++k.n;if(p<k.min_psnr)k.min_psnr=p;k.bad+=bad;}
    }
    return r;
}

// ================================================================ [bcx 3.12] kinds 1..3: BC4 / BC5 / unsigned BC6H (ETR route B, vkn_bcgpu.c)
// The encoder kind of an NVN BC format (xbg_bc_astc.glsl XBG_ASTC_KIND): 0 the RGBA families above, 1 BC4 UNORM, 2 BC5 UNORM, 3 BC6H
// UFLOAT; -1 = no ASTC form (BC4 / BC5 SNORM: ASTC has no signed LDR endpoints; signed BC6H: ASTC HDR has no negative values).
// xbg_bc_astc_family / _vk_format above stay kind 0 only (the translator's integration of other ports routes by them).
static inline int xbg_bc_astc_kind(uint32_t nvn) {if(xbg_bc_astc_family(nvn)>=0)return 0;return nvn==0x49?1:nvn==0x4b?2:nvn==0x50?3:-1;}
static inline const char *xbg_bc_astc_kind_name(int k) {static const char *const n[4]={"bc1-3/7","bc4","bc5","bc6h"};return k>=0 && k<4?n[k]:"-";}
// What the encoder of a kind reads: the GPU decoder's output (xbg_bc_decode.comp) with options opt (bit 0: BC4 / BC5 to 8-bit channels),
// bpp bytes a texel: RGBA8 4, R8 1, RG8 2, RGBA16F 8.
static inline uint32_t xbg_bc_astc_kind_bpp(int k) {return k==1?1u:k==2?2u:k==3?8u:4u;}
static inline uint32_t xbg_bc_astc_kind_opt(int k) {return k==1 || k==2?1u:0u;}
static inline VkFormat xbg_bc_astc_kind_vk_format(uint32_t nvn) {
    const int k=xbg_bc_astc_kind(nvn);
    return k==0?xbg_bc_astc_vk_format(nvn):k==1 || k==2?VK_FORMAT_ASTC_4x4_UNORM_BLOCK:k==3?VK_FORMAT_ASTC_4x4_SFLOAT_BLOCK:VK_FORMAT_UNDEFINED;
}
// The view swizzle (NVNtextureSwizzle: 0 zero, 1 one, 2 R, 3 G, 4 B, 5 A) that makes the ASTC image of a kind read as the decoded format:
// BC4 (L, L, L, 1) -> (R, 0, 0, 1), BC5 (L, L, L, A) -> (R, G, 0, 1) = (R, A, 0, 1); identity for kinds 0 / 3.
static inline void xbg_bc_astc_kind_swizzle(int k, uint8_t s[4]) {
    s[0]=2;s[1]=3;s[2]=4;s[3]=5;
    if(k==1){s[1]=0;s[2]=0;s[3]=1;}
    if(k==2){s[1]=5;s[2]=0;s[3]=1;}
}
// The GPU decoder's 8-bit BC4 / BC5 channel (xbg_bc_gpu.glsl bc_channel16 >> 8 = xbg_texture.c channel() with xbg_bc_8bit_channels).
static inline void xbg_bc_astc_bc4_8bit(const uint8_t b[8], uint8_t out[16]) {
    const uint32_t v0=b[0]*257u,v1=b[1]*257u;uint64_t bits=0;for(int k=0;k<6;k++)bits|=uint64_t(b[k+2])<<(8*k);
    for(int i=0;i<16;i++){const uint32_t k=uint32_t(bits>>(3*i))&7u;uint32_t v;
        if(k==0)v=v0;else if(k==1)v=v1;else if(b[0]>b[1])v=((8-k)*v0+(k-1)*v1+3)/7;else if(k<6)v=((6-k)*v0+(k-1)*v1+2)/5;else v=k==6?0u:65535u;
        out[i]=uint8_t(v>>8);}
}
// FP16 bits -> 12-bit LNS (the encoder's xbg_h2l; the HDR error unit: 128 a doubling, 1 unit = 0.54 %)
static inline double xbg_bc_astc_h2l(uint16_t h) {
    if((h&0x8000) || !h)return 0.0;
    if(h>0x7bff)h=0x7bff;
    const uint32_t e=h>>10,m=h&1023;const double mt=double(m*8+4);
    const double lm=mt<1536?mt/3:mt<5632?(mt+512)/4:(mt+2048)/5;
    return (double(e)*2048+(lm<2047?lm:2047))/16.0;
}
static inline uint16_t xbg_bc_astc_f2h(float f) {return astcref::f32_to_f16_rne(f<0?0.0f:f>65504.0f?65504.0f:f);}

// Self-test sets of kinds 1..3 (identical on the device and the host): texels in the decoder's output format (bpp bytes, row-major, 16 a
// block): synthetic blocks (gradients, flat = void extent, hard edges; BC5 with uncorrelated channels; HDR over 1e-4..6e4) and random BC
// blocks (xbg_bc_kat_blocks; BC4 / BC5 half in the six-value mode) decoded as the GPU decoder does.
struct XbgAstcKatSetK {
    struct Cat { const char *name; uint32_t first, count; };
    int kind=1; uint32_t bpp=1; std::vector<Cat> cats; std::vector<uint8_t> tex;
    uint32_t blocks() const {return uint32_t(tex.size()/(16*bpp));}
};
static inline void xbg_bc_astc_kat_k(int kind, XbgAstcKatSetK &s) {
    s.kind=kind;s.bpp=xbg_bc_astc_kind_bpp(kind);s.cats.clear();s.tex.clear();
    auto begin=[&](const char *name){s.cats.push_back({name,s.blocks(),0});};
    auto end=[&](){s.cats.back().count=s.blocks()-s.cats.back().first;};
    auto put8=[&](double v){s.tex.push_back(uint8_t(v<0?0:v>255?255:v+0.5));};
    auto put16=[&](uint16_t v){s.tex.push_back(uint8_t(v));s.tex.push_back(uint8_t(v>>8));};
    if(kind==1 || kind==2){
        begin("synthetic");
        for(int k=0;k<12;k++)for(int i=0;i<16;i++){const int x=i&3,y=i>>2,t=k%3==0?x:k%3==1?y:x+y,step=3+k*7;
            put8(20+t*step);if(kind==2)put8(k<6?230-t*step/2:40+(x*y*step)%200);}                    // gradients; BC5: the second channel differs
        static const uint8_t flat[4][2]={{0,0},{255,255},{128,64},{17,200}};
        for(const auto &f:flat)for(int i=0;i<16;i++){put8(f[0]);if(kind==2)put8(f[1]);}
        for(int k=0;k<6;k++)for(int i=0;i<16;i++){const int x=i&3,y=i>>2;const bool in=k<3?x>=k+1:y>=k-2;
            put8(in?250:6);if(kind==2)put8(k&1?(in?10:240):120+x*30);}                                  // hard edges
        if(kind==2)for(int k=0;k<6;k++)for(int i=0;i<16;i++){const int x=i&3,y=i>>2;                  // normal-map-like X / Y
            put8(128+60*sin(0.9*(x+k)+0.3*y));put8(128+70*cos(0.7*(y+k)-0.4*x));}
        end();
        const uint32_t fmt=kind==1?0x49u:0x4bu,bb=kind==1?8u:16u,n=64;std::vector<uint8_t> raw;xbg_bc_kat_blocks(fmt,bb,n,raw);
        begin(kind==1?"bc4":"bc5");
        for(uint32_t i=0;i<n;i++){uint8_t *b=raw.data()+size_t(i)*bb;
            for(uint32_t h=0;h<bb;h+=8)if((i&1)!=((b[h]>b[h+1])?1u:0u)){const uint8_t t=b[h];b[h]=b[h+1];b[h+1]=t;}   // odd: eight-value, even: six-value
            uint8_t r[16],g[16];xbg_bc_astc_bc4_8bit(b,r);if(kind==2)xbg_bc_astc_bc4_8bit(b+8,g);
            for(int t=0;t<16;t++){s.tex.push_back(r[t]);if(kind==2)s.tex.push_back(g[t]);}}
        end();
        return;
    }
    // kind 3: RGBA16F (alpha 1.0)
    auto px=[&](double r,double g,double b){put16(xbg_bc_astc_f2h(float(r)));put16(xbg_bc_astc_f2h(float(g)));put16(xbg_bc_astc_f2h(float(b)));put16(0x3c00);};
    begin("synthetic");
    static const double mag[6]={1e-3,0.05,1.0,7.5,180.0,20000.0};
    for(int k=0;k<12;k++)for(int i=0;i<16;i++){const int x=i&3,y=i>>2;const double m=mag[k%6],t=(k<6?x+y:x*1.0)/6.0;
        px(m*(0.2+t),m*(0.5+0.4*(y/3.0)),m*(1.0-0.8*t*(k&1)));}                                        // gradients at six magnitudes
    for(int k=0;k<4;k++)for(int i=0;i<16;i++)px(k==0?0.0:mag[k]*0.7,k==0?0.0:mag[k]*0.3,k==0?0.0:mag[k]);   // flat (void extent), black
    for(int k=0;k<4;k++)for(int i=0;i<16;i++){const int x=i&3,y=i>>2;const bool in=k<2?x>=2:y>=2;     // hard edges: dark / bright, hue
        px(in?(k&1?1200.0:3.0):0.02,in?(k&1?900.0:0.1):0.02,in?(k&1?400.0:2.5):0.03);}
    for(int i=0;i<16;i++)px(1e-4*(1+i),2e-4*(16-i),6e-5*(i%5+1));                                    // tiny values (subnormal FP16)
    for(int i=0;i<16;i++)px(0.0,i==5?60000.0:0.0,i==9?0.5:0.0);                                       // the widest range
    end();
    std::vector<uint8_t> raw;const uint32_t n=96;xbg_bc_kat_blocks(0x50,16,n,raw);
    begin("bc6h");
    for(uint32_t i=0;i<n;i++){uint16_t o[64];xbg_decode_block(0x50,raw.data()+size_t(i)*16,16,o,sizeof o);for(int t=0;t<64;t++)put16(o[t]);}
    end();
}
// One block of kind k against its texels: 0 = an error block (LDR: the error colour; HDR: NaN / Inf / alpha other than 1.0), else 1 and
// *mse: LDR kinds in 8-bit units over the coded channels (BC4: R; BC5: R and G = the image's L and A), HDR in 12-bit LNS units over RGB.
static inline int xbg_bc_astc_err_k(int kind, const uint8_t blk[16], const uint8_t *tex, double *mse) {
    uint16_t px[64];AstcRefInfo info{};astcref::decode_block(blk,4,4,kind==3?1:0,px,&info);
    double s=0;int ok=!info.error;
    if(kind==3){for(int i=0;i<16;i++){uint16_t src[4];memcpy(src,tex+size_t(i)*8,8);
            for(int c=0;c<3;c++){if((px[4*i+c]&0x7c00)==0x7c00 || (px[4*i+c]&0x8000))ok=0;const double d=xbg_bc_astc_h2l(px[4*i+c])-xbg_bc_astc_h2l(src[c]);s+=d*d;}
            if(px[4*i+3]!=0x3c00)ok=0;}
        *mse=s/48.0;}
    else{const int ch=kind==2?2:1;for(int i=0;i<16;i++){
            double d=double(px[4*i]>>8)-tex[size_t(i)*ch];s+=d*d;if(ch==2){d=double(px[4*i+3]>>8)-tex[size_t(i)*2+1];s+=d*d;}}
        *mse=s/(16.0*ch);}
    return ok;
}
static inline double xbg_bc_astc_psnr_k(int kind, double mse) {const double peak=kind==3?4095.0:255.0;return mse<=1e-9?99.0:10.0*log10(peak*peak/mse);}
// Expected errors of the set of kind k (xbg_bc_astc_kat.h, written by the host test; the kinds use every candidate whatever
// DM_GFX_BC_ASTC_CANDS says): null while the table has no entry for the kind.
static inline const float *xbg_bc_astc_kat_expected_k(int kind, uint32_t *n) {
#ifdef XBG_BC_ASTC_KAT_K1_N
    if(kind==1){*n=XBG_BC_ASTC_KAT_K1_N;return xbg_bc_astc_kat_k1;}
    if(kind==2){*n=XBG_BC_ASTC_KAT_K2_N;return xbg_bc_astc_kat_k2;}
    if(kind==3){*n=XBG_BC_ASTC_KAT_K3_N;return xbg_bc_astc_kat_k3;}
#endif
    (void)kind;*n=0;return nullptr;
}
// The verdict of kind k's encoded set (blocks x 16 bytes, the set's order), as xbg_bc_astc_check: a block fails as an error block, all
// zero, or with an error above expected * 1.25 + 10 (expected null: not compared).
static inline XbgAstcKatResult xbg_bc_astc_check_k(const XbgAstcKatSetK &s, const uint8_t *enc, const float *expected, uint32_t expected_n) {
    XbgAstcKatResult r;r.blocks=s.blocks();
    for(uint32_t i=0;i<s.blocks();i++){
        const uint8_t *b=enc+size_t(i)*16;static const uint8_t z[16]={};double mse=0;
        const bool zero=!memcmp(b,z,16),ok=xbg_bc_astc_err_k(s.kind,b,s.tex.data()+size_t(i)*16*s.bpp,&mse)!=0;
        const bool worse=expected && i<expected_n && !(mse<=double(expected[i])*1.25+10.0);
        const bool bad=zero || !ok || worse || (expected && expected_n!=s.blocks());
        r.zero+=zero;r.error+=!ok;r.worse+=worse;
        if(bad){++r.bad;if(r.first_bad==UINT32_MAX)r.first_bad=i;}
        const double p=xbg_bc_astc_psnr_k(s.kind,mse);r.mse_sum+=mse;if(p<r.min_psnr)r.min_psnr=p;
        for(size_t c=0;c<s.cats.size() && c<8;c++)if(i>=s.cats[c].first && i<s.cats[c].first+s.cats[c].count){
            XbgAstcKatResult::Cat &k=r.cat[c];k.psnr_sum+=p;++k.n;if(p<k.min_psnr)k.min_psnr=p;k.bad+=bad;}
    }
    return r;
}
