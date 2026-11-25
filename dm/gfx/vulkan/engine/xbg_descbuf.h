// [ETERNAL descbuf] NVN_NATIVE_DRIVER_PLAN S4: DM_GFX_DESC_BUF (boot-only, default 0 = descriptor sets exactly as before). Included by xbg_game.cpp after
// namespace pushd (needs LayoutEntry, DescEntry, Descriptors, bindless::heap_mode / fb_on, vkrec); the bind (needs BindCache) is xbg_descbuf_bind.h.
// What NVN does on the Switch: the texture / sampler pools are one table in GPU memory that nvnTexturePoolRegisterTexture writes; a constant-buffer bind is
// an address + size method. Here: VK_EXT_descriptor_buffer (vulkan_present.cpp enables it with this switch) and
//  - set 1 (the bindless pool arrays): a descriptor buffer, one region per bindless mirror (one with DM_GFX_BINDLESS_HEAP=1, else one per frame slot), written
//    with vkGetDescriptorEXT where the mirror writes its VkDescriptorSet (bindless::sync_impl: registration / creation / erasure, in command order). The mirror
//    sets stay for compute (dispatches keep ordinary sets: a pipeline layout cannot mix both kinds, compute layouts keep the classic set 1);
//  - set 0 of every graphics tuple (descriptors_build): a layout with DESCRIPTOR_BUFFER_BIT (dynamic uniform blocks as plain ones, like DM_GFX_PUSH_DESC), its
//    descriptors written per draw into the frame slot's ring (xbg_descbuf_core.h dbc::Ring) straight from the payload's addresses (vkGetBufferDeviceAddress +
//    offset, range), no VkDescriptorSet at all; vkCmdBindDescriptorBuffersEXT once per command buffer (ring chunk + heap), vkCmdSetDescriptorBufferOffsetsEXT per
//    changed block. Same payload + layout as the last block of this command buffer: nothing recorded; same layout: the previous block copied, the changed
//    entries patched. These layouts are new pipeline keys (the layout words carry the flag), pipelines get DESCRIPTOR_BUFFER_BIT, the warm list is
//    vk-pipeline-list*-db.bin.
// DM_GFX_DESC_BUF_MEMO (live, default 0): 0 = no descriptor memo for graphics (every draw builds its payload from the state: the plan's "function of the
// address, no memo"); 1 = the memo as with DM_GFX_PUSH_DESC (a hit hands over its payload with the current dynamic buffers). A/B both.
// DM_GFX_DESC_BUF=2 (verify): every DM_GFX_DESC_BUF_VERIFY_EVERY-th block (default 1) each entry's bytes in the ring are compared with a fresh
// vkGetDescriptorEXT of the payload entry the old descriptors() path would write into its set (no cache, the classic write with the dynamic offset folded
// in); every heap write likewise; every cache hit against the driver; and per PERF window 256 random heap ids against the mirror's entries.
// 【红】NVN descbuf verify ... = a difference (stop: a wrong descriptor reaches the GPU). DM_GFX_DESC_BUF_CACHE (live, default 1): the descriptor bytes of
// each image view / sampler, kept from their first vkGetDescriptorEXT (registration) until the view / sampler is destroyed (risk R4: the cost of the call).
// Refused (logged, descriptor sets as before) when: the device has no VK_EXT_descriptor_buffer / bufferDeviceAddress, DM_GFX_STAGE_SETS=3, a property
// limit below what the heap + ring need (bindings < 2, offset alignment > 256, a descriptor size of 0 or > 256, address space < heap + rings).
// Turnip 1c3a936 (tu_cmd_buffer.cc:5051): each SetOffsets also dirties SHADER_CONSTS when the driver runs with enable_ssbo_emulation (drirc, off by default)
// or a layout holds inline uniforms (none here): counted as setoff calls, visible as CPU in the PERF line.
// NVN PERF descbuf (per frame): blocks / full / patched / skipped (same payload), getdesc calls / cache hits / ns per block (sampled), buffer binds /
// offset calls, heap writes, ring KiB, chunks / peak KiB; verify checks / bad.
// [ETERNAL descfix] DB2 (the first device run, fast14: flicker + GPU time):
//  - the bind (xbg_descbuf_bind.h, dbc::plan): buffer index 1 is the heap whenever the heap exists. Before, a non-pool draw that bound the buffers put
//    the ring chunk there and later pool draws of that command buffer read set 1 (the pool arrays) from ring chunk + 0. DM_GFX_DESC_BUF_HEAPBIND (live,
//    default 1; 0 = that old rule, only to reproduce it). old_wrong = pool draws the old rule leaves on the ring chunk (counted in either mode).
//  - a block is built in the bind cache's copy (the patch source) and stored into the ring once: the ring is never read back (verify aside), so it may
//    be write-combined memory. DM_GFX_DESC_BUF_MEM (live, default 0): 0 = HOST_CACHED | COHERENT (as before: the GPU reads it IO-coherently),
//    1 = the first HOST_VISIBLE | COHERENT type without HOST_CACHED (what Turnip's own descriptor pools are). A slot takes the kind when it retires; the
//    heap of the other kind is made on demand as a copy and both are written from then on (command buffers recorded before the change stay valid).
//  - the heap layout passes VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT (boot DM_GFX_DESC_BUF_HEAP_PB, default 1), set 0 none: stock Turnip ignores it
//    (every descriptor-buffer binding is partially bound there: no UBO load is speculatable, see tools/turnip_build patches/0002); with turnip27-occ4
//    and TU_DM_OPT=...,dbspec set 0 is compiled like a classic set (its blocks are fully written, as the classic sets are).
//  - DM_GFX_DESC_BUF=2 also checks the binding itself (verify compared descriptor bytes only, which is why it stayed clean in fast14): after every
//    draw, the set-0 address the recorded calls leave in the driver = this draw's block, and a pool draw's set-1 address = heap + region
//    (bind_checks / bind_bad, 【红】NVN descbuf verify bind). With DM_GFX_DESC_BUF_HEAPBIND=0 bind_bad must count (= heap_miss).
//  - counters: heap_rw (a heap entry that held a descriptor got other bytes) / heap_rw_live (while a submission is pending or parts of the recording
//    slot were sent: the GPU may still read the old entry; same store as the classic heap mirror's) / heap_same (identical bytes, not stored);
//    ring_resets, age_min (submissions made after a slot's own before its ring was reset; the reset is behind the slot's fence wait), foreign (a block
//    written for a command buffer that is not the recording slot's: its ring would be reset under it; must be 0).
#include "xbg_descbuf_core.h"
namespace descbuf{
std::atomic<int> mode{-1};bool memo=false,cache_on=true;int verify_every=1;uint32_t ring_bytes=4u<<20;const char *why_off="not asked";
bool heapbind=true,heap_pb=true;int mem_want=0;   // [ETERNAL descfix] DM_GFX_DESC_BUF_HEAPBIND / _HEAP_PB / _MEM
uint64_t bchecks=0,bbad=0,old_wrong=0,heap_miss=0,heap_rw=0,heap_rw_live=0,heap_same=0,ring_resets=0,ring_age_min=UINT64_MAX,ring_foreign=0;
VkPhysicalDeviceDescriptorBufferPropertiesEXT props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
PFN_vkGetDescriptorSetLayoutSizeEXT p_size=nullptr;PFN_vkGetDescriptorSetLayoutBindingOffsetEXT p_boff=nullptr;PFN_vkGetDescriptorEXT p_get=nullptr;
PFN_vkCmdBindDescriptorBuffersEXT p_bind=nullptr;PFN_vkCmdSetDescriptorBufferOffsetsEXT p_offs=nullptr;PFN_vkGetBufferDeviceAddress p_addr=nullptr;
uint64_t blocks=0,full=0,patched=0,skipped=0,getdesc=0,cache_hits=0,write_ns=0,write_n=0,buf_binds=0,setoffs=0,heap_writes=0,ring_used=0,whole=0,noview=0,vchecks=0,vbad=0,hchecks=0,hbad=0,builds=0,memo_hits=0;
uint64_t sample_tick=0,verify_tick=0,gd_ns=0,gd_n=0;bool audit_due=false;   // audit_due: DM_GFX_DESC_BUF=2, the next bindless sync audits its region (xbg_descbuf_bind.h audit)
bool addr_boot(){static const bool v=[]{const char *e=getenv("DM_GFX_DESC_BUF");return e && atoi(e)>0 && &dm_vk_desc_buf && dm_vk_desc_buf>0;}();return v;}   // bda::usage: buffers get SHADER_DEVICE_ADDRESS
uint32_t dsize(VkDescriptorType t){const bool rb=cfg.enabled_core.robustBufferAccess;switch(t){
    case VK_DESCRIPTOR_TYPE_SAMPLER:return uint32_t(props.samplerDescriptorSize);case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:return uint32_t(props.combinedImageSamplerDescriptorSize);
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:return uint32_t(props.sampledImageDescriptorSize);case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:return uint32_t(props.storageImageDescriptorSize);
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:return uint32_t(rb?props.robustUniformTexelBufferDescriptorSize:props.uniformTexelBufferDescriptorSize);
    case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:return uint32_t(rb?props.robustStorageTexelBufferDescriptorSize:props.storageTexelBufferDescriptorSize);
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:return uint32_t(rb?props.robustUniformBufferDescriptorSize:props.uniformBufferDescriptorSize);
    case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:return uint32_t(rb?props.robustStorageBufferDescriptorSize:props.storageBufferDescriptorSize);
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:return uint32_t(props.inputAttachmentDescriptorSize);default:return 0;}}
inline VkDescriptorType plain(VkDescriptorType t){return t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC?VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:t;}
bool on(){if(mode>=0)return mode>0;static std::mutex om;std::lock_guard<std::mutex> g(om);if(mode>=0)return mode>0;   // warm threads may ask first (make_layout)
    auto num=[](const char *n,long long d){const char *e=getenv(n);return e && *e?strtoll(e,nullptr,0):d;};
    const int want=int(num("DM_GFX_DESC_BUF",0));memo=num("DM_GFX_DESC_BUF_MEMO",1)!=0;   /* [f17 25.11] default 1: fast17 ABA at the heavy spot 15.7 -> 19.9 -> 15.7 fps, thread 61 -> 48 ms, GPU 47.4 -> 38.9 */cache_on=num("DM_GFX_DESC_BUF_CACHE",1)!=0;verify_every=int(std::max(1ll,num("DM_GFX_DESC_BUF_VERIFY_EVERY",1)));
    heapbind=num("DM_GFX_DESC_BUF_HEAPBIND",1)!=0;heap_pb=num("DM_GFX_DESC_BUF_HEAP_PB",1)!=0;mem_want=num("DM_GFX_DESC_BUF_MEM",0)!=0?1:0;   // [ETERNAL descfix]
    ring_bytes=uint32_t(std::clamp(num("DM_GFX_DESC_BUF_RING_KB",4096),256ll,65536ll))<<10;int m=0;
    auto refuse=[&](const char *w){why_off=w;m=0;};
    if(want<=0)refuse("DM_GFX_DESC_BUF=0");
    else if(!(&dm_vk_desc_buf && dm_vk_desc_buf))refuse("the device was created without VK_EXT_descriptor_buffer (vulkan_present.cpp: not listed / no feature / no bufferDeviceAddress)");
    else if(num("DM_GFX_STAGE_SETS",0)>=3)refuse("DM_GFX_STAGE_SETS=3 (per-stage sets)");
    else{p_size=(PFN_vkGetDescriptorSetLayoutSizeEXT)vkGetDeviceProcAddr(cfg.device,"vkGetDescriptorSetLayoutSizeEXT");p_boff=(PFN_vkGetDescriptorSetLayoutBindingOffsetEXT)vkGetDeviceProcAddr(cfg.device,"vkGetDescriptorSetLayoutBindingOffsetEXT");
        p_get=(PFN_vkGetDescriptorEXT)vkGetDeviceProcAddr(cfg.device,"vkGetDescriptorEXT");p_bind=(PFN_vkCmdBindDescriptorBuffersEXT)vkGetDeviceProcAddr(cfg.device,"vkCmdBindDescriptorBuffersEXT");
        p_offs=(PFN_vkCmdSetDescriptorBufferOffsetsEXT)vkGetDeviceProcAddr(cfg.device,"vkCmdSetDescriptorBufferOffsetsEXT");
        p_addr=(PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(cfg.device,"vkGetBufferDeviceAddress");if(!p_addr)p_addr=(PFN_vkGetBufferDeviceAddress)vkGetDeviceProcAddr(cfg.device,"vkGetBufferDeviceAddressKHR");
        VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};p2.pNext=&props;vkGetPhysicalDeviceProperties2(cfg.physical,&p2);props.pNext=nullptr;
        const VkDescriptorType need_t[]={VK_DESCRIPTOR_TYPE_SAMPLER,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER};
        bool sizes_ok=true;for(auto t:need_t){const uint32_t s=dsize(t);if(!s || s>256)sizes_ok=false;}
        const uint64_t heap_need=uint64_t(slot_max)*(3ull*bindless::POOL*256+4096),ring_need=uint64_t(slot_max)*ring_bytes*8;   // upper bounds (256 B per descriptor, 8 chunks a slot)
        if(!p_size || !p_boff || !p_get || !p_bind || !p_offs || !p_addr)refuse("a VK_EXT_descriptor_buffer / vkGetBufferDeviceAddress entry point is missing");
        else if(props.maxDescriptorBufferBindings<2 || props.maxResourceDescriptorBufferBindings<2 || props.maxSamplerDescriptorBufferBindings<2)refuse("fewer than 2 descriptor buffer bindings (ring + heap, both with samplers)");
        else if(!props.descriptorBufferOffsetAlignment || props.descriptorBufferOffsetAlignment>256 || (props.descriptorBufferOffsetAlignment&(props.descriptorBufferOffsetAlignment-1)))refuse("descriptorBufferOffsetAlignment not a power of two <= 256");
        else if(!sizes_ok)refuse("a descriptor size is 0 or above 256 bytes");
        else if(props.descriptorBufferAddressSpaceSize<heap_need+ring_need || props.samplerDescriptorBufferAddressSpaceSize<heap_need+ring_need || props.resourceDescriptorBufferAddressSpaceSize<heap_need+ring_need
            || props.maxSamplerDescriptorBufferRange<heap_need || props.maxResourceDescriptorBufferRange<heap_need)refuse("descriptor buffer address space / range below heap + rings");
        else m=want>=2?2:1;}
    mode=m;
    if(m)xbg_logf("NVN descbuf: heapbind=%d (DM_GFX_DESC_BUF_HEAPBIND: 1 buffer index 1 is the heap whenever it exists, 0 the rule of fast14) mem=%d (DM_GFX_DESC_BUF_MEM: 0 cached coherent, 1 uncached) heap_pb=%d (DM_GFX_DESC_BUF_HEAP_PB: the heap layout's bindings flagged PARTIALLY_BOUND)",int(heapbind),mem_want,int(heap_pb));
    xbg_logf("NVN descbuf DM_GFX_DESC_BUF=%d -> %s%s%s (memo=%d DM_GFX_DESC_BUF_MEMO, cache=%d, verify every %d, ring %u KiB a chunk) props: align=%llu bindings=%u/%u/%u sizes ubo=%zu ssbo=%zu img=%zu simg=%zu samp=%zu comb=%zu utex=%zu stex=%zu robust=%u bufferless_push=%u",
        want,m==2?"VERIFY":m?"on":"off",m?"":": ",m?"":why_off,int(memo),int(cache_on),verify_every,ring_bytes>>10,(unsigned long long)props.descriptorBufferOffsetAlignment,props.maxDescriptorBufferBindings,props.maxResourceDescriptorBufferBindings,props.maxSamplerDescriptorBufferBindings,
        props.uniformBufferDescriptorSize,props.storageBufferDescriptorSize,props.sampledImageDescriptorSize,props.storageImageDescriptorSize,props.samplerDescriptorSize,props.combinedImageSamplerDescriptorSize,props.uniformTexelBufferDescriptorSize,props.storageTexelBufferDescriptorSize,
        unsigned(cfg.enabled_core.robustBufferAccess),unsigned(props.bufferlessPushDescriptors));
    return m>0;}
inline bool verify_now(){return mode==2 && (++verify_tick%uint64_t(verify_every))==0;}
inline bool nomemo(){return mode>0 && !memo;}   // descriptors(): the graphics memo is skipped
// ---- memory: host-visible coherent, DESCRIPTOR_BUFFER usage + device address. kind 0: HOST_CACHED too if the device has such a type (as before DB2);
// kind 1: the first such type without HOST_CACHED (write-combined on Turnip / KGSL; the ring and the heap are only stored into, verify aside)
struct Mem{VkBuffer buf=VK_NULL_HANDLE;VkDeviceMemory mem=VK_NULL_HANDLE;uint8_t *map=nullptr;VkDeviceAddress dev=0;VkDeviceSize size=0;};
constexpr VkBufferUsageFlags usage_bits=VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT|VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT|VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
uint64_t mem_bytes=0;
Mem make_mem(VkDeviceSize n,const char *what,int kind=0){Mem m;m.size=n;VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=n;bi.usage=usage_bits;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VK(vkCreateBuffer(cfg.device,&bi,nullptr,&m.buf));
    VkMemoryRequirements rq{};vkGetBufferMemoryRequirements(cfg.device,m.buf,&rq);const VkMemoryPropertyFlags want=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;uint32_t type=UINT32_MAX;
    for(uint32_t i=0;i<memories.memoryTypeCount && type==UINT32_MAX;i++)if((rq.memoryTypeBits>>i&1) && (memories.memoryTypes[i].propertyFlags&(want|VK_MEMORY_PROPERTY_HOST_CACHED_BIT))==(kind?want:(want|VK_MEMORY_PROPERTY_HOST_CACHED_BIT)))type=i;
    if(type==UINT32_MAX)type=memory_type(rq.memoryTypeBits,want);   // no type of that kind: any coherent one (logged below with its flags)
    VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};fl.flags=VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.pNext=&fl;ai.allocationSize=rq.size;ai.memoryTypeIndex=type;
    VK(vkAllocateMemory(cfg.device,&ai,nullptr,&m.mem));VK(vkBindBufferMemory(cfg.device,m.buf,m.mem,0));void *p=nullptr;VK(vkMapMemory(cfg.device,m.mem,0,VK_WHOLE_SIZE,0,&p));m.map=static_cast<uint8_t*>(p);memset(m.map,0,size_t(n));
    VkBufferDeviceAddressInfo a{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};a.buffer=m.buf;m.dev=p_addr(cfg.device,&a);mem_bytes+=n;
    xbg_logf("NVN descbuf: %s %llu KiB at %#llx (kind %d: memory type %u flags %#x; %llu KiB of descriptor buffers)",what,(unsigned long long)(n>>10),(unsigned long long)m.dev,kind,type,unsigned(memories.memoryTypes[type].propertyFlags),(unsigned long long)(mem_bytes>>10));
    need(m.dev && (m.dev%props.descriptorBufferOffsetAlignment)==0,"Descriptor buffer address not aligned");return m;}
inline VkDeviceAddress addr(VkBuffer b){if(!b)return 0;VkBufferDeviceAddressInfo a{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};a.buffer=b;return p_addr(cfg.device,&a);}   // no cache: Turnip reuses destroyed handles (bda::forget's lesson); its call is a field read
// ---- the descriptor bytes of a payload entry (one classic write's content: buffer info with the dynamic offset folded in / image info / texel view)
std::mutex vmu;std::unordered_map<VkBufferView,VkBufferViewCreateInfo> views;   // texel views: their buffer / offset / range / format (descriptor buffers take addresses)
void note_view(VkBufferView v,const VkBufferViewCreateInfo &ci){if(!addr_boot() || !v)return;std::lock_guard<std::mutex> g(vmu);VkBufferViewCreateInfo c=ci;c.pNext=nullptr;views[v]=c;}
std::mutex cmu;std::unordered_map<uint64_t,std::array<uint8_t,64>> cache;   // (handle << 3 | kind) -> bytes: kind 0 sampled image, 1 storage image, 2 sampler, 3 input attachment
inline uint64_t ckey(uint64_t h,unsigned kind){return (h<<3)|kind;}
void forget_view(VkImageView v){if(!v || mode<=0)return;std::lock_guard<std::mutex> g(cmu);for(unsigned k:{0u,1u,3u})cache.erase(ckey(uint64_t(v),k));}
void forget_samplers(){if(mode<=0)return;std::lock_guard<std::mutex> g(cmu);for(auto it=cache.begin();it!=cache.end();)if((it->first&7)==2)it=cache.erase(it);else ++it;}
// fresh: the driver's bytes (verify); otherwise images / samplers come from the cache when it is on.
void get(VkDescriptorType t,const DescEntry &e,uint8_t *dst,uint32_t n,bool fresh=false){
    VkDescriptorGetInfoEXT gi{VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT};gi.type=plain(t);VkDescriptorAddressInfoEXT ad{VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT};int kind=-1;uint64_t h=0;
    switch(gi.type){
    case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:{const VkDescriptorBufferInfo &b=e.buffer;
        if(!b.buffer){if(gi.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)gi.data.pUniformBuffer=nullptr;else gi.data.pStorageBuffer=nullptr;break;}
        ad.address=addr(b.buffer)+b.offset;ad.range=b.range;if(b.range==VK_WHOLE_SIZE){++whole;ad.range=gi.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER?properties.limits.maxUniformBufferRange:std::min<VkDeviceSize>(properties.limits.maxStorageBufferRange,1u<<20);}
        if(gi.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)gi.data.pUniformBuffer=&ad;else gi.data.pStorageBuffer=&ad;break;}
    case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:{const VkDescriptorAddressInfoEXT *pa=nullptr;
        if(e.view){std::lock_guard<std::mutex> g(vmu);auto f=views.find(e.view);if(f!=views.end()){ad.address=addr(f->second.buffer)+f->second.offset;ad.range=f->second.range;ad.format=f->second.format;pa=&ad;}else ++noview;}
        if(gi.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER)gi.data.pUniformTexelBuffer=pa;else gi.data.pStorageTexelBuffer=pa;break;}
    case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:gi.data.pSampledImage=&e.image;kind=0;h=uint64_t(e.image.imageView);break;
    case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:gi.data.pStorageImage=&e.image;kind=1;h=uint64_t(e.image.imageView);break;
    case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT:gi.data.pInputAttachmentImage=&e.image;kind=3;h=uint64_t(e.image.imageView);break;
    case VK_DESCRIPTOR_TYPE_SAMPLER:gi.data.pSampler=&e.image.sampler;kind=2;h=uint64_t(e.image.sampler);break;
    case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:gi.data.pCombinedImageSampler=&e.image;break;
    default:memset(dst,0,n);return;}
    const bool cacheable=kind>=0 && h && n<=64 && cache_on && !fresh;
    if(cacheable){std::lock_guard<std::mutex> g(cmu);auto f=cache.find(ckey(h,unsigned(kind)));if(f!=cache.end()){memcpy(dst,f->second.data(),n);++cache_hits;
        if(mode==2 && (cache_hits&63)==0){uint8_t chk[256];p_get(cfg.device,&gi,n,chk);++getdesc;++vchecks;if(memcmp(chk,dst,n)){++vbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify: cached descriptor of %s %#llx differs from the driver's (a destroyed handle reused without forget?)",kind==2?"sampler":"image view",(unsigned long long)h);memcpy(dst,chk,n);}}
        return;}}
    if((getdesc&63)==0){const uint64_t t0=timing_clock();p_get(cfg.device,&gi,n,dst);gd_ns+=timing_clock()-t0;++gd_n;}else p_get(cfg.device,&gi,n,dst);++getdesc;   // 1 in 64 timed (the clock read is in it)
    if(cacheable){std::array<uint8_t,64> c{};memcpy(c.data(),dst,n);std::lock_guard<std::mutex> g(cmu);cache[ckey(h,unsigned(kind))]=c;}}
// ---- set 0 layouts: per LayoutEntry (db) the slot layout of its block, made from the first build's writes (like pushd::ensure_tmpl: later builds of the
// tuple make the same writes in the same order, checked by the signature)
struct Lay{VkDescriptorSetLayout l=VK_NULL_HANDLE;uint32_t size=0;std::vector<uint64_t> sig;dbc::SlotLayout sl;};
std::unordered_map<const LayoutEntry*,Lay> lays;uint64_t lay_made=0,lay_uncovered=0,lay_refused=0;
// A graphics tuple's binding key (binding, type, count, stageFlags per binding): every type has a descriptor size here (no inline uniform blocks, nothing
// the driver reports 0 bytes for). False: this tuple keeps the classic set 0 + classic bindless set 1 (the mirrors stay written for it), logged.
bool types_ok(const std::vector<uint32_t> &key){for(size_t i=0;i+4<=key.size();i+=4){const VkDescriptorType t=VkDescriptorType(key[i+1]);if(t==VK_DESCRIPTOR_TYPE_INLINE_UNIFORM_BLOCK || !dsize(t) || dsize(t)>256){
    if(lay_refused++<8)xbg_logf("NVN descbuf: tuple with binding %u type %u (no descriptor-buffer size) keeps classic descriptor sets",key[i],unsigned(t));return false;}}return true;}
VkDescriptorSetLayoutCreateFlags layout_flags(){return VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT;}
bool ensure_lay(const LayoutEntry &e,const std::vector<VkWriteDescriptorSet> &writes){
    static std::vector<uint64_t> sig;sig.clear();for(auto &w:writes)sig.push_back((uint64_t(w.dstBinding)<<40)|(uint64_t(w.dstArrayElement)<<8)|uint64_t(plain(w.descriptorType)));
    auto f=lays.find(&e);if(f!=lays.end())return f->second.sig==sig;
    Lay L;L.l=e.layout;VkDeviceSize sz=0;p_size(cfg.device,e.layout,&sz);const VkDeviceSize al=props.descriptorBufferOffsetAlignment;L.size=uint32_t(std::max<VkDeviceSize>((sz+al-1)/al*al,al));L.sig=sig;   // a tuple without set-0 descriptors still gets an (empty) aligned block
    std::vector<dbc::Entry> en;for(auto &w:writes)en.push_back({w.dstBinding,w.dstArrayElement,uint32_t(plain(w.descriptorType))});
    std::unordered_map<uint32_t,uint32_t> bo;for(auto &w:writes)if(!bo.count(w.dstBinding)){VkDeviceSize o=0;p_boff(cfg.device,e.layout,w.dstBinding,&o);bo[w.dstBinding]=uint32_t(o);}
    const bool ok=L.sl.build(L.size,en.data(),en.size(),[&](uint32_t b){auto x=bo.find(b);return x==bo.end()?UINT32_MAX:x->second;},[](uint32_t t){return dsize(VkDescriptorType(t));});
    if(!ok){xbg_logf("【红】NVN descbuf: set-0 layout %p (%zu writes, %u bytes) refused by the slot layout: %s",(void*)e.layout,writes.size(),L.size,L.sl.why);return false;}
    ++lay_made;if(L.sl.covered_bytes<sz)++lay_uncovered;
    if(lay_made<=8 || (lay_made&63)==0)xbg_logf("NVN descbuf: set-0 layout #%llu %p: %zu descriptors, block %u bytes (%u written, the rest null), %zu bindings",(unsigned long long)lay_made,(void*)e.layout,writes.size(),L.size,L.sl.covered_bytes,bo.size());
    lays.emplace(&e,std::move(L));return true;}
const Lay *lay_of(const LayoutEntry *e){auto f=lays.find(e);return f==lays.end()?nullptr:&f->second;}
void layouts_cleared(){lays.clear();}   // clear_descriptor_caches: the LayoutEntry objects go
// Writes a block. blk is the command buffer's copy of its last block (the bind cache's): patch = it holds a block of this layout whose payload was
// prev_pay, so only the changed entries are got again; else every entry over zeros. Then one store into the ring (never read back: verify aside).
void write_block(uint8_t *dst,const Lay &L,const DescEntry *pay,size_t n,std::vector<uint8_t> &blk,bool patch,const DescEntry *prev_pay){
    const bool timed=(++sample_tick&15)==0;const uint64_t t0=timed?timing_clock():0;
    if(patch && prev_pay && blk.size()==L.size){static std::vector<uint32_t> ch;ch.resize(n);const size_t k=dbc::changed(reinterpret_cast<const uint8_t*>(prev_pay),reinterpret_cast<const uint8_t*>(pay),n,sizeof(DescEntry),ch.data());
        for(size_t j=0;j<k;j++){const uint32_t i=ch[j];get(VkDescriptorType(L.sl.type[i]),pay[i],blk.data()+L.sl.off[i],L.sl.bytes[i]);}++patched;}
    else{patch=false;blk.assign(L.size,0);for(size_t i=0;i<n;i++)get(VkDescriptorType(L.sl.type[i]),pay[i],blk.data()+L.sl.off[i],L.sl.bytes[i]);++full;}
    memcpy(dst,blk.data(),L.size);
    if(timed){write_ns+=(timing_clock()-t0)*16;write_n+=16;}
    if(verify_now()){uint8_t chk[256];for(size_t i=0;i<n;i++){get(VkDescriptorType(L.sl.type[i]),pay[i],chk,L.sl.bytes[i],true);++vchecks;   // the ring's bytes (what the GPU reads), not the copy
        if(memcmp(chk,dst+L.sl.off[i],L.sl.bytes[i])){++vbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify set0: layout %p entry %zu binding %u element %u type %u at +%u differs from the classic write's descriptor (%s block)",
            (void*)L.l,i,unsigned(L.sig[i]>>40),unsigned((L.sig[i]>>8)&0xffffffffu),L.sl.type[i],L.sl.off[i],patch?"patched":"full");}}}}
// ---- the heap (set 1): one region per bindless mirror, the layout of bindless::layout() with DESCRIPTOR_BUFFER_BIT (no update-after-bind flags)
std::mutex hmu;VkDescriptorSetLayout heap_l=VK_NULL_HANDLE;uint32_t heap_region=0,heap_off[4]={},heap_n=0;
Mem heaps[2];Mem heap;   // [ETERNAL descfix] heaps[kind] (DM_GFX_DESC_BUF_MEM), both written once both exist; heap = the kind new slots bind (nrec's recipes read heap.dev)
VkDescriptorSetLayout heap_layout(){if(!on())return VK_NULL_HANDLE;std::lock_guard<std::mutex> g(hmu);
    if(!heap_l && bindless::available){using namespace bindless;const VkShaderStageFlags all=VK_SHADER_STAGE_ALL_GRAPHICS|VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutBinding b[BINDINGS+1]={{TEX2D,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,POOL,all,nullptr},{TEX3D,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,POOL,all,nullptr},{SAMP,VK_DESCRIPTOR_TYPE_SAMPLER,POOL,all,nullptr},{FB,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,all,nullptr}};
        const uint32_t nb=fb_on()?BINDINGS+1:BINDINGS;VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};li.flags=layout_flags();li.bindingCount=nb;li.pBindings=b;
        // [ETERNAL descfix] the pool arrays are partially bound (as bindless::layout() says for the classic mirror); said explicitly, so a driver that
        // takes descriptor-buffer layouts at their word (turnip27-occ4 TU_DM_OPT dbspec) keeps treating the heap so while set 0 becomes fully bound
        VkDescriptorBindingFlags pbf[BINDINGS+1];for(auto &x:pbf)x=VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
        VkDescriptorSetLayoutBindingFlagsCreateInfo bfi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};bfi.bindingCount=nb;bfi.pBindingFlags=pbf;if(heap_pb)li.pNext=&bfi;
        if(vkCreateDescriptorSetLayout(cfg.device,&li,nullptr,&heap_l)!=VK_SUCCESS){heap_l=VK_NULL_HANDLE;xbg_logf("【红】NVN descbuf: heap layout creation failed (heap_pb=%d: DM_GFX_DESC_BUF_HEAP_PB=0 leaves the binding flags out)",int(heap_pb));return heap_l;}
        VkDeviceSize sz=0;p_size(cfg.device,heap_l,&sz);const VkDeviceSize al=props.descriptorBufferOffsetAlignment;heap_region=uint32_t((sz+al-1)/al*al);
        for(uint32_t i=0;i<nb;i++){VkDeviceSize o=0;p_boff(cfg.device,heap_l,i,&o);heap_off[i]=uint32_t(o);}
        xbg_logf("NVN descbuf: heap layout %u bindings, region %u KiB (2D +%u 3D +%u samplers +%u fb +%u) partially_bound flags=%d",nb,heap_region>>10,heap_off[0],heap_off[1],heap_off[2],nb>3?heap_off[3]:0,int(heap_pb));}
    return heap_l;}
inline unsigned regions(){return bindless::heap_mode()?1u:slot_max;}
// The heap of a kind: made on demand; the second one starts as a copy of the first (every entry written so far).
void heap_ensure(int kind){kind=kind?1:0;if(heaps[kind].buf)return;need(heap_layout()!=VK_NULL_HANDLE,"Descriptor-buffer heap layout unavailable");if(!heap_n)heap_n=regions();
    Mem m=make_mem(VkDeviceSize(heap_region)*heap_n,kind?"heap (set 1, uncached)":"heap (set 1)",kind);const Mem &o=heaps[kind^1];if(o.buf)memcpy(m.map,o.map,size_t(m.size));
    heaps[kind]=m;if(kind==mem_want || !heap.buf)heap=m;}
inline const Mem &heap_ref(){return heaps[0].buf?heaps[0]:heaps[1];}   // read side (rewrite counters, audit): the cached one when it exists
inline VkDeviceSize region_off(unsigned mi){return VkDeviceSize(mi<heap_n?mi:0)*heap_region;}
// The GPU may still read the heap: a submission not retired, or parts of the recording slot already sent.
inline bool heap_in_flight(){for(unsigned i=0;i<slot_count;i++)if(slots[i].pending)return true;return slots[slot_index].parts_sent!=0;}
// bindless::sync_impl's writes to mirror mi (dstBinding = TEX2D / TEX3D / SAMP / FB, dstArrayElement = pool id): the same descriptors into its region.
void heap_put(unsigned mi,const VkWriteDescriptorSet *w,size_t n){if(mode<=0)return;heap_ensure(mem_want);if(heap.buf!=heaps[mem_want].buf)heap=heaps[mem_want];const bool live=heap_in_flight();const Mem &rd=heap_ref();
    for(size_t i=0;i<n;i++){const uint32_t b=w[i].dstBinding;if(b>3 || !w[i].descriptorCount)continue;const VkDescriptorType t=w[i].descriptorType;const uint32_t s=dsize(t);
        for(uint32_t k=0;k<w[i].descriptorCount;k++){DescEntry e{};if(w[i].pBufferInfo)e.buffer=w[i].pBufferInfo[k];else if(w[i].pImageInfo)e.image=w[i].pImageInfo[k];else if(w[i].pTexelBufferView)e.view=w[i].pTexelBufferView[k];
            const VkDeviceSize at=region_off(mi)+heap_off[b]+uint64_t(w[i].dstArrayElement+k)*s;uint8_t tmp[256];get(t,e,tmp,s);++heap_writes;
            const uint8_t *old=rd.map+at;
            if(!memcmp(old,tmp,s))++heap_same;   // the entry already holds these bytes: no store (nothing changes under a submission that reads it)
            else{bool had=false;for(uint32_t z=0;z<s && !had;z++)had=old[z]!=0;if(had){++heap_rw;if(live)++heap_rw_live;}
                for(Mem &h:heaps)if(h.buf)memcpy(h.map+at,tmp,s);}
            if(mode==2 && (heap_writes%uint64_t(verify_every))==0){uint8_t chk[256];get(t,e,chk,s,true);
                for(Mem &h:heaps)if(h.buf){++hchecks;if(memcmp(chk,h.map+at,s)){++hbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify heap: mirror %u binding %u id %u differs from the driver's descriptor (heap kind %d)",mi,b,w[i].dstArrayElement+k,int(&h-heaps));}}}}}}
// ---- the frame slots' rings (set 0 blocks); reset when the slot retires (its submissions finished on the GPU)
struct SlotRing{dbc::Ring r;std::vector<Mem> chunks[2];int kind=0;};SlotRing rings[slot_max];uint64_t chunk_made=0;   // chunks[kind]; kind: what this slot's recording uses (taken at its retire)
SlotRing &ring(unsigned si){SlotRing &s=rings[si];if(!s.r.chunk_bytes){s.r.init(ring_bytes,uint32_t(props.descriptorBufferOffsetAlignment));s.kind=mem_want;}return s;}
// retire_slot, after the slot's fence wait: nothing of this slot runs on the GPU any more. age: submissions made after this slot's own.
void slot_retired(unsigned si,uint64_t age){if(mode<=0 || si>=slot_max)return;SlotRing &s=rings[si];if(!s.r.chunk_bytes)return;
    if(s.r.used){++ring_resets;ring_age_min=std::min(ring_age_min,age);}ring_used+=s.r.used;s.r.reset();s.kind=mem_want;}
// DM_CTL (live): DM_GFX_DESC_BUF_MEMO / _CACHE / _VERIFY_EVERY; DM_GFX_DESC_BUF itself is boot-only.
const char *ctl(const char *k,long long n,bool has){if(!strcmp(k,"DM_GFX_DESC_BUF"))return "refused: boot-only (device extension, layouts and pipelines are made for it)";
    on();if(mode<=0)return "refused: DM_GFX_DESC_BUF is off";
    if(!strcmp(k,"DM_GFX_DESC_BUF_MEMO")){memo=n!=0;return "applied (graphics descriptor memo)";}
    if(!strcmp(k,"DM_GFX_DESC_BUF_CACHE")){cache_on=has?n!=0:true;if(!cache_on){std::lock_guard<std::mutex> g(cmu);cache.clear();}return "applied";}
    if(!strcmp(k,"DM_GFX_DESC_BUF_VERIFY_EVERY")){verify_every=int(std::max(1ll,n));return mode==2?"applied":"applied (verify needs DM_GFX_DESC_BUF=2 at boot)";}
    if(!strcmp(k,"DM_GFX_DESC_BUF_HEAPBIND")){heapbind=has?n!=0:true;bind_cache_reset();return heapbind?"applied (buffer index 1 = the heap whenever it exists)":"applied (0: the rule of fast14, pool draws after a non-pool buffer bind read set 1 from the ring chunk; diagnosis only)";}
    if(!strcmp(k,"DM_GFX_DESC_BUF_MEM")){mem_want=has && n!=0?1:0;return "applied (each slot takes the kind at its next retire: 0 cached coherent, 1 uncached)";}
    if(!strcmp(k,"DM_GFX_DESC_BUF_HEAP_PB"))return "refused: boot-only (the heap layout is made once)";
    return "unknown DM_GFX_DESC_BUF_* name";}
}
