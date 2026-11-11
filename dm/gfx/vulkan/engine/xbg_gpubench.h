// [ETERNAL gpucost] DM_GFX_GPUBENCH: a GPU microbenchmark of what one draw costs on this driver, measured with Vulkan timestamps in one command
// buffer of its own (docs/GPUCOST_2026-11-05.md section 6). Textually included by xbg_game.cpp before perf_frame (needs cfg, properties,
// memory_type, vkrec, ctl_num, xbg_logf); not a standalone header.
//
// Why: in-game gpu_ms is elastic under DCVS and the KGSL perf counters are denied to apps on HyperOS (PERFCOUNTER_READ: EPERM, 06.11), so the
// per-draw cost of each thing our stream does around a draw was never measured in isolation. Here every case is N tiny depth-only draws (one
// small triangle each, a 32 x 32 grid of distinct cells, 512 x 512 D32 target, sysmem like the game) inside one render pass, between two
// bottom-of-pipe timestamps; a case differs from "plain" by exactly one thing the game's stream does per draw. A compute canary (one workgroup,
// a dependent FMA chain) runs after every case: its time scales with 1 / GPU clock, so "cu" = case time / canary time is clock-free and the
// canary itself shows the clock moving (DCVS) during the run.
//
// DM_GFX_GPUBENCH (live through DM_CTL; default 0): every change to a new non-zero value runs the benchmark once at the next PERF window end on
// the translation thread (the game stalls ~0.2-1 s; the queue is drained before and after). DM_GFX_GPUBENCH_N draws per case (default 512,
// 32..4096), DM_GFX_GPUBENCH_REPS rounds (default 3; the case order is the same each round, the min and the median are reported),
// DM_GFX_GPUBENCH_CANARY FMA steps (default 4096).
// Output: NVN gpubench lines: per case us/draw (min / median over rounds), extra over plain, cu (case / canary, per draw x 1000), and the canary
// us of every round (clock drift). Cases:
//   plain      vkCmdDraw only (firstInstance = draw index, the cell)
//   pc         + vkCmdPushConstants per draw (16 B, VS)
//   dyn        + vkCmdBindDescriptorSets per draw with a new dynamic UBO offset (Turnip: new reserved-set copy, DESC_SETS group, SP_UPDATE_CNTL 0xff)
//   query      pc + occlusion query begin / end per draw (PRECISE)
//   query_ts   query + vkCmdWriteTimestamp(BOTTOM_OF_PIPE) after each end (= DM_GFX_SAMPLES_TS=1)
//   ts         pc + a bottom-of-pipe timestamp per draw, no query
//   ts_top     pc + a top-of-pipe timestamp per draw
//   dyn_query  dyn + query (the counted pre-pass draw with SAMPLES_TS=0)
//   dyn_q_ts   dyn + query + bottom timestamp (the counted pre-pass draw as shipped)
//   pipe       pc + vkCmdBindPipeline per draw, alternating two depth pipelines (different depth compare)
//   ib         vkCmdBindIndexBuffer at a new offset per draw + vkCmdDrawIndexed
//   tex        color + depth pass, a fragment shader sampling 4 textures, pc per draw
//   tex_dyn    tex + dynamic-offset rebind per draw (the texture descriptors are refetched after each invalidation)
//   big        plain with 8-cell (128 px) triangles (~8000 pixels each): a pixel-work reference
//   pass       N / 8 render passes (LOAD, ALL_COMMANDS external dependencies like DM_GFX_RP_DEPS=0) of 8 plain draws each; "per draw" is per pass here
//   barrier    pass + a full ALL_COMMANDS memory barrier between the passes (per pass)
//   dyn_cc     dyn with the UBO in HOST_CACHED | COHERENT memory (type 6 = 0xf, the arenas' type: IO-coherent GPU reads); dyn / ib use an uncached type
//   ib_cc      ib with the index buffer in that cached-coherent memory
//   geo        1176-index draws (14 x 14 grid, 392 triangles, half back-facing and culled), vec4 float position stride 16, every draw its own mesh
//              copy (1024 copies: cold fetch like the game's pre-pass), uncached memory; geo_cc: cached-coherent (the zero-copy pools' type 6);
//              geo_dl: device-local (no host access); geo_w64: stride 64 (only 16 bytes used, like an interleaved vertex); geo_q: geo_cc + dynamic
//              rebind + occlusion query per draw (the pre-pass with DM_GFX_SAMPLES_TS=0); geo_qts: + the bottom-of-pipe timestamp (TS=1)
//   rvs        the game's own pre-pass vertex module (DM_GFX_GPUBENCH_VS, default 2d648f247a14270d, taken from the engine's shader table) on the
//              geo meshes: its constant-indexed UBO reads (vp_c13 vec4 4..256, ~4 KB) become the preamble's const loads per draw; rvs_dyn: all
//              its dynamic UBO offsets move to a cold 4 KB window every draw (as the game's per-object uniforms); rvs_dq: + query;
//              rvs_dqts: + bottom timestamp = the shipped pre-pass draw. Gap to geo_qts = what the game's shader / uniforms add.
//   geo_f6 / geo_f6_qts / rvs_f6 / rvs_f6_dqts: the same with the game's position format R16G16B16_UNORM at stride 6 (cached-coherent)
//   vbib       geo_f6 + vkCmdBindVertexBuffers and vkCmdBindIndexBuffer per draw at the copy's own byte offset (the game: vb_draws ~ draws,
//              every draw another buffer offset); rvs_vb_dqts: rvs_f6_dqts + that = every command the engine records for a shipped pre-pass
//              draw except the pipeline binds (their share: NVN PERF prepass_cmds pipe_binds x the "pipe" case)
//   hd         geo_f6 on a 1280 x 720 D24S8 target (the game's pre-pass attachment, GPROF fmts=129): the same meshes are 40 x 22 px there, so
//              the ~200 front-facing triangles per draw are ~2 px each and write ~450 depth pixels (the 512 x 512 cases draw 16 px meshes:
//              sub-pixel triangles, nothing rasterized); hd_q: + dynamic rebind + query; hd_qts: + bottom timestamp; hd_vb_qts: + VB / IB
//              rebind; hd_occ_qts: hd_qts with every pixel failing the depth test (cleared to 0: the ~70% of the game's counted draws
//              whose report reads 0). hd vs geo_f6 = pixels without serialization, hd_qts vs geo_f6_qts = the same under a drain per draw.
//   Every line also prints "tail": the time from the case's last timestamp to the canary's first one (pass end + full barrier). A tail far
//   above plain's means work that the in-pass bottom-of-pipe stamp did not wait for; add it to that case.
namespace gpubench {
#include "xbg_gpubench_spv.h"
struct Res{
    bool made=false,bad=false;VkImage depth{},color{},tex[4]{};VkDeviceMemory mem[6]{};VkImageView dview{},cview{},tview[4]{};VkSampler samp{};
    VkBuffer ubo{},ssbo{},ibuf{},ubo_cc{},ibuf_cc{};VkDeviceMemory umem{},smem{},imem{},umem_cc{},imem_cc{};uint32_t type_unc=0,type_cc=0;VkRenderPass rp_d{},rp_dl{},rp_c{};VkFramebuffer fb_d{},fb_dl{},fb_c{};
    VkDescriptorSetLayout dsl{},csl{};VkPipelineLayout pl{},cpl{};VkDescriptorPool dp{};VkDescriptorSet set{},cset{},set_cc{};
    VkShaderModule vs{},fs{},cs{};VkPipeline p_d{},p_d2{},p_c{},p_cs{};VkQueryPool tsq{},occ{},tsn{};VkCommandPool pool{};VkCommandBuffer cb{};VkFence fence{};
    uint32_t align=256,n=0;
    // [ETERNAL gpucost] geometry cases: vertex buffers 0 uncached stride 16, 1 cached-coherent 16, 2 device-local 16, 3 uncached stride 64; index buffers 0 / 1 / 2
    // [ETERNAL gpucost] the game's own depth pre-pass vertex module (DM_GFX_GPUBENCH_VS, default 2d648f247a14270d) with a layout of its UBO bindings, all dynamic
    VkDescriptorSetLayout rdsl{};VkPipelineLayout rpl{};VkDescriptorSet rset{};VkDescriptorPool rdp{};VkBuffer rubo{};VkDeviceMemory rumem{};VkPipeline p_rvs{},p_rvs6{};int rvs=-1;uint32_t rvs_n=0;std::string rvs_key;
    // vb[4]: R16G16B16_UNORM stride 6 (the game pre-pass position format, NVN PERF prepass_vi 11.11: 3581 of 3605 draws), cached-coherent
    VkShaderModule gvs{};VkPipeline p_g16{},p_g64{},p_g6{};VkBuffer vb[5]{},ib3[3]{},stage{};VkDeviceMemory vbm[5]{},ibm[3]{},stagem{};bool uploaded=false;uint32_t type_dl=0;
    // hd: the game's pre-pass target (1280 x 720, D24_UNORM_S8_UINT; D32_SFLOAT_S8_UINT if the driver has no D24S8) with the stride-6 geometry pipeline
    VkImage depth_hd{};VkDeviceMemory mem_hd{};VkImageView dview_hd{};VkRenderPass rp_hd{};VkFramebuffer fb_hd{};VkPipeline p_g6_hd{};VkFormat fmt_hd=VK_FORMAT_UNDEFINED;int hd=-1;
} R;
constexpr uint32_t GEO_G=14,GEO_VERTS=(GEO_G+1)*(GEO_G+1),GEO_IDX=GEO_G*GEO_G*6,GEO_COPIES=1024;   // 1176 indices (392 triangles, half back-facing) per draw, a fresh copy per draw
uint64_t last_run=0;
constexpr uint32_t W=512,H=512,UBO_SLOTS=256,HW=1280,HH=720;
#define GB_OK(x) do{VkResult r_=(x);if(r_!=VK_SUCCESS){xbg_logf("NVN gpubench: %s failed: %d (benchmark off)",#x,int(r_));R.bad=true;return false;}}while(0)
inline bool image(VkImage &img,VkDeviceMemory &mem,VkFormat f,uint32_t w,uint32_t h,VkImageUsageFlags u){
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ic.imageType=VK_IMAGE_TYPE_2D;ic.format=f;ic.extent={w,h,1};ic.mipLevels=1;ic.arrayLayers=1;ic.samples=VK_SAMPLE_COUNT_1_BIT;
    ic.tiling=VK_IMAGE_TILING_OPTIMAL;ic.usage=u;ic.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;GB_OK(vkCreateImage(cfg.device,&ic,nullptr,&img));
    VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,img,&r);VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.allocationSize=r.size;
    a.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);GB_OK(vkAllocateMemory(cfg.device,&a,nullptr,&mem));GB_OK(vkBindImageMemory(cfg.device,img,mem,0));return true;}
inline bool view(VkImageView &v,VkImage img,VkFormat f,VkImageAspectFlags asp){
    VkImageViewCreateInfo vc{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vc.image=img;vc.viewType=VK_IMAGE_VIEW_TYPE_2D;vc.format=f;vc.subresourceRange={asp,0,1,0,1};GB_OK(vkCreateImageView(cfg.device,&vc,nullptr,&v));return true;}
inline bool buffer(VkBuffer &b,VkDeviceMemory &m,VkDeviceSize n,VkBufferUsageFlags u,bool cc=false){
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bc.size=n;bc.usage=u;bc.sharingMode=VK_SHARING_MODE_EXCLUSIVE;GB_OK(vkCreateBuffer(cfg.device,&bc,nullptr,&b));
    VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,b,&r);VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.allocationSize=r.size;
    // cc: HOST_CACHED | COHERENT (type 6 = 0xf on the A750, what the arenas use: the GPU reads it IO-coherently); else the first coherent type without CACHED (0x7)
    a.memoryTypeIndex=UINT32_MAX;
    for(uint32_t i=0;i<memories.memoryTypeCount && a.memoryTypeIndex==UINT32_MAX;i++){const VkMemoryPropertyFlags f=memories.memoryTypes[i].propertyFlags;const VkMemoryPropertyFlags w=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if((r.memoryTypeBits>>i&1) && (f&w)==w && bool(f&VK_MEMORY_PROPERTY_HOST_CACHED_BIT)==cc)a.memoryTypeIndex=i;}
    if(a.memoryTypeIndex==UINT32_MAX)a.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    (cc?R.type_cc:R.type_unc)=a.memoryTypeIndex;
    GB_OK(vkAllocateMemory(cfg.device,&a,nullptr,&m));GB_OK(vkBindBufferMemory(cfg.device,b,m,0));
    void *p=nullptr;GB_OK(vkMapMemory(cfg.device,m,0,VK_WHOLE_SIZE,0,&p));memset(p,0,size_t(n));vkUnmapMemory(cfg.device,m);return true;}
// render pass: depth only (load: CLEAR from UNDEFINED / LOAD from attachment-optimal), or color + depth; external dependencies as DM_GFX_RP_DEPS=0
inline bool pass(VkRenderPass &rp,bool color,bool load,VkFormat df=VK_FORMAT_D32_SFLOAT){
    VkAttachmentDescription a[2]{};uint32_t n=0;VkAttachmentReference cr{0,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},dr{color?1u:0u,VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    if(color){a[n].format=VK_FORMAT_R8G8B8A8_UNORM;a[n].samples=VK_SAMPLE_COUNT_1_BIT;a[n].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;a[n].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
        a[n].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a[n].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;a[n].initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;a[n].finalLayout=VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;n++;}
    a[n].format=df;a[n].samples=VK_SAMPLE_COUNT_1_BIT;a[n].loadOp=load?VK_ATTACHMENT_LOAD_OP_LOAD:VK_ATTACHMENT_LOAD_OP_CLEAR;a[n].storeOp=VK_ATTACHMENT_STORE_OP_STORE;
    a[n].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;a[n].stencilStoreOp=VK_ATTACHMENT_STORE_OP_DONT_CARE;a[n].initialLayout=load?VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:VK_IMAGE_LAYOUT_UNDEFINED;
    a[n].finalLayout=VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;n++;
    VkSubpassDescription s{};s.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;s.colorAttachmentCount=color?1:0;s.pColorAttachments=color?&cr:nullptr;s.pDepthStencilAttachment=&dr;
    VkSubpassDependency d[2]{};d[0].srcSubpass=VK_SUBPASS_EXTERNAL;d[0].dstSubpass=0;d[1].srcSubpass=0;d[1].dstSubpass=VK_SUBPASS_EXTERNAL;
    for(auto &x:d){x.srcStageMask=x.dstStageMask=VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;x.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;x.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;}
    VkRenderPassCreateInfo rc{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rc.attachmentCount=n;rc.pAttachments=a;rc.subpassCount=1;rc.pSubpasses=&s;rc.dependencyCount=2;rc.pDependencies=d;
    GB_OK(vkCreateRenderPass(cfg.device,&rc,nullptr,&rp));return true;}
inline bool module(VkShaderModule &m,const uint32_t *code,size_t bytes){VkShaderModuleCreateInfo c{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};c.codeSize=bytes;c.pCode=code;GB_OK(vkCreateShaderModule(cfg.device,&c,nullptr,&m));return true;}
inline bool gfx_pipe(VkPipeline &p,VkRenderPass rp,bool tex,VkCompareOp cmp){
    VkPipelineShaderStageCreateInfo st[2]{};st[0].sType=st[1].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;st[0].stage=VK_SHADER_STAGE_VERTEX_BIT;st[0].module=R.vs;st[0].pName="main";
    st[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT;st[1].module=R.fs;st[1].pName="main";
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp{0,0,float(W),float(H),0,1};VkRect2D sc{{0,0},{W,H}};VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vs.viewportCount=1;vs.pViewports=&vp;vs.scissorCount=1;vs.pScissors=&sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_NONE;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;rs.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};ds.depthTestEnable=VK_TRUE;ds.depthWriteEnable=VK_TRUE;ds.depthCompareOp=cmp;
    VkPipelineColorBlendAttachmentState ba{};ba.colorWriteMask=0xf;VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};cb.attachmentCount=tex?1:0;cb.pAttachments=&ba;
    VkGraphicsPipelineCreateInfo gc{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};gc.stageCount=tex?2:1;gc.pStages=st;gc.pVertexInputState=&vi;gc.pInputAssemblyState=&ia;gc.pViewportState=&vs;
    gc.pRasterizationState=&rs;gc.pMultisampleState=&ms;gc.pDepthStencilState=&ds;gc.pColorBlendState=&cb;gc.layout=R.pl;gc.renderPass=rp;gc.subpass=0;
    GB_OK(vkCreateGraphicsPipelines(cfg.device,VK_NULL_HANDLE,1,&gc,nullptr,&p));return true;}
// mode 0 uncached host-coherent, 1 cached-coherent (the zero-copy pools' type), 2 device-local (filled from a staging copy at the first round)
inline bool geo_buffer(VkBuffer &b,VkDeviceMemory &m,VkDeviceSize n,VkBufferUsageFlags u,int mode){
    if(mode<2)return buffer(b,m,n,u,mode==1);
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bc.size=n;bc.usage=u|VK_BUFFER_USAGE_TRANSFER_DST_BIT;bc.sharingMode=VK_SHARING_MODE_EXCLUSIVE;GB_OK(vkCreateBuffer(cfg.device,&bc,nullptr,&b));
    VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,b,&r);VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.allocationSize=r.size;
    a.memoryTypeIndex=UINT32_MAX;for(uint32_t i=0;i<memories.memoryTypeCount && a.memoryTypeIndex==UINT32_MAX;i++)if((r.memoryTypeBits>>i&1) && memories.memoryTypes[i].propertyFlags==VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)a.memoryTypeIndex=i;
    if(a.memoryTypeIndex==UINT32_MAX)a.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);R.type_dl=a.memoryTypeIndex;
    GB_OK(vkAllocateMemory(cfg.device,&a,nullptr,&m));GB_OK(vkBindBufferMemory(cfg.device,b,m,0));return true;}
// vertices: GEO_COPIES copies of a (G+1)^2 grid (x / G, y / G, tiny z per copy, 1) at `stride`; indices: per quad two triangles, quad rows alternate
// the winding (odd rows back-facing, culled), replicated per copy so every draw reads its own memory
inline void geo_fill_vb(uint8_t *dst,uint32_t stride){for(uint32_t c=0;c<GEO_COPIES;c++)for(uint32_t y=0;y<=GEO_G;y++)for(uint32_t x=0;x<=GEO_G;x++){
    float *v=reinterpret_cast<float*>(dst+(size_t(c)*GEO_VERTS+y*(GEO_G+1)+x)*stride);v[0]=float(x)/GEO_G;v[1]=float(y)/GEO_G;v[2]=float(c&15)*1e-5f;v[3]=1;}}
inline void geo_fill_vb6(uint8_t *dst){for(uint32_t c=0;c<GEO_COPIES;c++)for(uint32_t y=0;y<=GEO_G;y++)for(uint32_t x=0;x<=GEO_G;x++){
    uint16_t *v=reinterpret_cast<uint16_t*>(dst+(size_t(c)*GEO_VERTS+y*(GEO_G+1)+x)*6);v[0]=uint16_t(65535u*x/GEO_G);v[1]=uint16_t(65535u*y/GEO_G);v[2]=uint16_t(c&15);}}
inline void geo_fill_ib(uint16_t *dst){for(uint32_t c=0;c<GEO_COPIES;c++){uint16_t *o=dst+size_t(c)*GEO_IDX;
    for(uint32_t y=0;y<GEO_G;y++)for(uint32_t x=0;x<GEO_G;x++){const uint16_t a=uint16_t(y*(GEO_G+1)+x),b=uint16_t(a+1),cc=uint16_t(a+GEO_G+1),d=uint16_t(cc+1);
        if(!(y&1)){*o++=a;*o++=b;*o++=d;*o++=a;*o++=d;*o++=cc;}else{*o++=a;*o++=d;*o++=b;*o++=a;*o++=cc;*o++=d;}}}}
// The real vertex module: looked up in the engine's shader table (gpubench_game_vs, xbg_game.cpp); its UBO bindings get a set layout of
// UNIFORM_BUFFER_DYNAMIC (as the engine binds them, offsets per draw), the bench's stride-16 vec4 position at location 0, no fragment stage.
// The UBO memory (8 MB, cached-coherent like the zero-copy pools) is zero: the positions collapse, so this measures the per-draw cost of
// the module's preamble (constant-indexed UBO reads promoted to consts) and VS, not pixels.
inline bool rvs_make(){
    std::string key="2d648f247a14270d";{std::string v;if(ctl_env("DM_GFX_GPUBENCH_VS",v) && !v.empty())key=v;}
    if(R.rvs>=0 && key==R.rvs_key)return R.rvs>0;
    R.rvs_key=key;R.rvs=0;VkShaderModule mod{};std::vector<xbg_shader_binding> b;
    {const char *e=getenv("DM_GFX_STAGE_SETS");if(e && atoi(e)>=3){xbg_logf("NVN gpubench: DM_GFX_STAGE_SETS>=3 remaps the modules' descriptor sets: rvs cases skipped");return false;}}
    if(!gpubench_game_vs(key.c_str(),mod,b) || !mod){xbg_logf("NVN gpubench: vertex module %s not loaded yet (rvs cases skipped; run again after the game drew with it)",key.c_str());R.rvs=-1;return false;}
    std::vector<VkDescriptorSetLayoutBinding> lb;for(const auto &x:b){if(x.type!=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER){xbg_logf("NVN gpubench: %s binding %u type %u is not a uniform buffer (rvs cases skipped)",key.c_str(),x.binding,x.type);return false;}
        lb.push_back({x.binding,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_VERTEX_BIT,nullptr});}
    std::sort(lb.begin(),lb.end(),[](const VkDescriptorSetLayoutBinding &a,const VkDescriptorSetLayoutBinding &c){return a.binding<c.binding;});R.rvs_n=uint32_t(lb.size());
    VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};l.bindingCount=R.rvs_n;l.pBindings=lb.data();GB_OK(vkCreateDescriptorSetLayout(cfg.device,&l,nullptr,&R.rdsl));
    VkPipelineLayoutCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pc.setLayoutCount=1;pc.pSetLayouts=&R.rdsl;GB_OK(vkCreatePipelineLayout(cfg.device,&pc,nullptr,&R.rpl));
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,std::max<uint32_t>(1,R.rvs_n)};VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};dp.maxSets=1;dp.poolSizeCount=1;dp.pPoolSizes=&ps;
    GB_OK(vkCreateDescriptorPool(cfg.device,&dp,nullptr,&R.rdp));VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};da.descriptorPool=R.rdp;da.descriptorSetCount=1;da.pSetLayouts=&R.rdsl;
    GB_OK(vkAllocateDescriptorSets(cfg.device,&da,&R.rset));
    if(!buffer(R.rubo,R.rumem,8u<<20,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,true))return false;
    std::vector<VkDescriptorBufferInfo> bi(R.rvs_n,VkDescriptorBufferInfo{R.rubo,0,65536});std::vector<VkWriteDescriptorSet> w(R.rvs_n);
    for(uint32_t i=0;i<R.rvs_n;i++){w[i]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};w[i].dstSet=R.rset;w[i].dstBinding=lb[i].binding;w[i].descriptorCount=1;w[i].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;w[i].pBufferInfo=&bi[i];}
    vkUpdateDescriptorSets(cfg.device,R.rvs_n,w.data(),0,nullptr);
    VkPipelineShaderStageCreateInfo st{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};st.stage=VK_SHADER_STAGE_VERTEX_BIT;st.module=mod;st.pName="main";
    for(int f6=0;f6<2;f6++){
    VkVertexInputBindingDescription bd{0,f6?6u:16u,VK_VERTEX_INPUT_RATE_VERTEX};VkVertexInputAttributeDescription ad{0,0,f6?VK_FORMAT_R16G16B16_UNORM:VK_FORMAT_R32G32B32A32_SFLOAT,0};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};vi.vertexBindingDescriptionCount=1;vi.pVertexBindingDescriptions=&bd;vi.vertexAttributeDescriptionCount=1;vi.pVertexAttributeDescriptions=&ad;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport vp{0,0,float(W),float(H),0,1};VkRect2D sc{{0,0},{W,H}};VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vs.viewportCount=1;vs.pViewports=&vp;vs.scissorCount=1;vs.pScissors=&sc;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_BACK_BIT;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;rs.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};ds.depthTestEnable=VK_TRUE;ds.depthWriteEnable=VK_TRUE;ds.depthCompareOp=VK_COMPARE_OP_LESS_OR_EQUAL;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    VkGraphicsPipelineCreateInfo gc{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};gc.stageCount=1;gc.pStages=&st;gc.pVertexInputState=&vi;gc.pInputAssemblyState=&ia;gc.pViewportState=&vs;
    gc.pRasterizationState=&rs;gc.pMultisampleState=&ms;gc.pDepthStencilState=&ds;gc.pColorBlendState=&cb;gc.layout=R.rpl;gc.renderPass=R.rp_d;gc.subpass=0;
    GB_OK(vkCreateGraphicsPipelines(cfg.device,VK_NULL_HANDLE,1,&gc,nullptr,f6?&R.p_rvs6:&R.p_rvs));}
    xbg_logf("NVN gpubench: game vertex module %s: %u dynamic UBO bindings, pipeline made",key.c_str(),R.rvs_n);R.rvs=1;return true;}
// the geometry pipeline (xbg_gpubench_geo.vert, one position attribute at `stride`: 6 = R16G16B16_UNORM, else vec4 float; back-face culled,
// LESS_OR_EQUAL, no fragment stage) for a render pass and a viewport
inline bool geo_pipe(VkPipeline &out,uint32_t stride,VkRenderPass rp,uint32_t w,uint32_t h){
        VkPipelineShaderStageCreateInfo st{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};st.stage=VK_SHADER_STAGE_VERTEX_BIT;st.module=R.gvs;st.pName="main";
        VkVertexInputBindingDescription bd{0,stride,VK_VERTEX_INPUT_RATE_VERTEX};VkVertexInputAttributeDescription ad{0,0,stride==6?VK_FORMAT_R16G16B16_UNORM:VK_FORMAT_R32G32B32A32_SFLOAT,0};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};vi.vertexBindingDescriptionCount=1;vi.pVertexBindingDescriptions=&bd;vi.vertexAttributeDescriptionCount=1;vi.pVertexAttributeDescriptions=&ad;
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkViewport vp{0,0,float(w),float(h),0,1};VkRect2D sc{{0,0},{w,h}};VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vs.viewportCount=1;vs.pViewports=&vp;vs.scissorCount=1;vs.pScissors=&sc;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_BACK_BIT;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};ds.depthTestEnable=VK_TRUE;ds.depthWriteEnable=VK_TRUE;ds.depthCompareOp=VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        VkGraphicsPipelineCreateInfo gc{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};gc.stageCount=1;gc.pStages=&st;gc.pVertexInputState=&vi;gc.pInputAssemblyState=&ia;gc.pViewportState=&vs;
        gc.pRasterizationState=&rs;gc.pMultisampleState=&ms;gc.pDepthStencilState=&ds;gc.pColorBlendState=&cb;gc.layout=R.pl;gc.renderPass=rp;gc.subpass=0;
        GB_OK(vkCreateGraphicsPipelines(cfg.device,VK_NULL_HANDLE,1,&gc,nullptr,&out));return true;}
inline bool geo_make(){
    const VkDeviceSize vb16=VkDeviceSize(GEO_COPIES)*GEO_VERTS*16,vb64=vb16*4,ibn=VkDeviceSize(GEO_COPIES)*GEO_IDX*2;
    for(int k=0;k<3;k++)if(!geo_buffer(R.vb[k],R.vbm[k],vb16,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,k) || !geo_buffer(R.ib3[k],R.ibm[k],ibn,VK_BUFFER_USAGE_INDEX_BUFFER_BIT,k))return false;
    if(!geo_buffer(R.vb[3],R.vbm[3],vb64,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,0))return false;
    if(!geo_buffer(R.vb[4],R.vbm[4],VkDeviceSize(GEO_COPIES)*GEO_VERTS*6+64,VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,1))return false;
    {void *p=nullptr;GB_OK(vkMapMemory(cfg.device,R.vbm[4],0,VK_WHOLE_SIZE,0,&p));geo_fill_vb6(static_cast<uint8_t*>(p));vkUnmapMemory(cfg.device,R.vbm[4]);}
    if(!buffer(R.stage,R.stagem,vb16+ibn,VK_BUFFER_USAGE_TRANSFER_SRC_BIT))return false;
    auto fill=[&](VkDeviceMemory m,bool vbuf,uint32_t stride)->bool{void *p=nullptr;GB_OK(vkMapMemory(cfg.device,m,0,VK_WHOLE_SIZE,0,&p));if(vbuf)geo_fill_vb(static_cast<uint8_t*>(p),stride);else geo_fill_ib(static_cast<uint16_t*>(p));vkUnmapMemory(cfg.device,m);return true;};
    if(!fill(R.vbm[0],true,16) || !fill(R.vbm[1],true,16) || !fill(R.vbm[3],true,64) || !fill(R.ibm[0],false,0) || !fill(R.ibm[1],false,0))return false;
    {void *p=nullptr;GB_OK(vkMapMemory(cfg.device,R.stagem,0,VK_WHOLE_SIZE,0,&p));geo_fill_vb(static_cast<uint8_t*>(p),16);geo_fill_ib(reinterpret_cast<uint16_t*>(static_cast<uint8_t*>(p)+vb16));vkUnmapMemory(cfg.device,R.stagem);}
    if(!module(R.gvs,xbg_gpubench_geo_vs,sizeof xbg_gpubench_geo_vs))return false;
    for(uint32_t stride:{16u,64u,6u})if(!geo_pipe(stride==16?R.p_g16:stride==64?R.p_g64:R.p_g6,stride,R.rp_d,W,H))return false;
    return true;}
// hd: soft failure (the hd cases are skipped, the rest of the benchmark runs) when no packed depth-stencil format is an attachment here
inline bool hd_make(){
    if(R.hd>=0)return R.hd>0;
    R.hd=0;
    for(VkFormat f:{VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT}){VkFormatProperties fp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,f,&fp);
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT){R.fmt_hd=f;break;}}
    if(R.fmt_hd==VK_FORMAT_UNDEFINED){xbg_logf("NVN gpubench: no D24S8 / D32S8 attachment format (hd cases skipped)");return false;}
    if(!image(R.depth_hd,R.mem_hd,R.fmt_hd,HW,HH,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))return false;
    if(!view(R.dview_hd,R.depth_hd,R.fmt_hd,VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT))return false;
    if(!pass(R.rp_hd,false,false,R.fmt_hd))return false;
    {VkFramebufferCreateInfo f{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};f.width=HW;f.height=HH;f.layers=1;f.attachmentCount=1;f.pAttachments=&R.dview_hd;f.renderPass=R.rp_hd;GB_OK(vkCreateFramebuffer(cfg.device,&f,nullptr,&R.fb_hd));}
    if(!geo_pipe(R.p_g6_hd,6,R.rp_hd,HW,HH))return false;
    xbg_logf("NVN gpubench: hd target %ux%u format %u made",HW,HH,unsigned(R.fmt_hd));R.hd=1;return true;}
inline bool make(){
    if(R.made)return true;if(R.bad)return false;
    R.align=std::max<uint32_t>(256,uint32_t(properties.limits.minUniformBufferOffsetAlignment));
    if(!image(R.depth,R.mem[0],VK_FORMAT_D32_SFLOAT,W,H,VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))return false;
    if(!image(R.color,R.mem[1],VK_FORMAT_R8G8B8A8_UNORM,W,H,VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))return false;
    for(int i=0;i<4;i++)if(!image(R.tex[i],R.mem[2+i],VK_FORMAT_R8G8B8A8_UNORM,64,64,VK_IMAGE_USAGE_SAMPLED_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT))return false;
    if(!view(R.dview,R.depth,VK_FORMAT_D32_SFLOAT,VK_IMAGE_ASPECT_DEPTH_BIT) || !view(R.cview,R.color,VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT))return false;
    for(int i=0;i<4;i++)if(!view(R.tview[i],R.tex[i],VK_FORMAT_R8G8B8A8_UNORM,VK_IMAGE_ASPECT_COLOR_BIT))return false;
    {VkSamplerCreateInfo s{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};s.magFilter=s.minFilter=VK_FILTER_LINEAR;s.addressModeU=s.addressModeV=s.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;s.maxLod=0;GB_OK(vkCreateSampler(cfg.device,&s,nullptr,&R.samp));}
    if(!buffer(R.ubo,R.umem,VkDeviceSize(R.align)*UBO_SLOTS,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) || !buffer(R.ssbo,R.smem,4096,VK_BUFFER_USAGE_STORAGE_BUFFER_BIT))return false;
    if(!buffer(R.ibuf,R.imem,65536,VK_BUFFER_USAGE_INDEX_BUFFER_BIT) || !buffer(R.ibuf_cc,R.imem_cc,65536,VK_BUFFER_USAGE_INDEX_BUFFER_BIT,true))return false;
    if(!buffer(R.ubo_cc,R.umem_cc,VkDeviceSize(R.align)*UBO_SLOTS,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,true))return false;
    for(VkDeviceMemory m:{R.imem,R.imem_cc}){void *p=nullptr;GB_OK(vkMapMemory(cfg.device,m,0,VK_WHOLE_SIZE,0,&p));uint16_t *ix=static_cast<uint16_t*>(p);for(uint32_t i=0;i<32768;i++)ix[i]=uint16_t(i%3);vkUnmapMemory(cfg.device,m);}
    if(!pass(R.rp_d,false,false) || !pass(R.rp_dl,false,true) || !pass(R.rp_c,true,false))return false;
    {VkFramebufferCreateInfo f{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};f.width=W;f.height=H;f.layers=1;f.attachmentCount=1;f.pAttachments=&R.dview;
     f.renderPass=R.rp_d;GB_OK(vkCreateFramebuffer(cfg.device,&f,nullptr,&R.fb_d));f.renderPass=R.rp_dl;GB_OK(vkCreateFramebuffer(cfg.device,&f,nullptr,&R.fb_dl));
     VkImageView both[2]{R.cview,R.dview};f.renderPass=R.rp_c;f.attachmentCount=2;f.pAttachments=both;GB_OK(vkCreateFramebuffer(cfg.device,&f,nullptr,&R.fb_c));}
    {VkDescriptorSetLayoutBinding b[5]{};b[0]={0,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1,VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
     for(uint32_t i=1;i<5;i++)b[i]={i,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_FRAGMENT_BIT,nullptr};
     VkDescriptorSetLayoutCreateInfo l{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};l.bindingCount=5;l.pBindings=b;GB_OK(vkCreateDescriptorSetLayout(cfg.device,&l,nullptr,&R.dsl));
     VkDescriptorSetLayoutBinding c{0,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};l.bindingCount=1;l.pBindings=&c;GB_OK(vkCreateDescriptorSetLayout(cfg.device,&l,nullptr,&R.csl));
     VkPushConstantRange pr{VK_SHADER_STAGE_VERTEX_BIT,0,16};VkPipelineLayoutCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pc.setLayoutCount=1;pc.pSetLayouts=&R.dsl;pc.pushConstantRangeCount=1;pc.pPushConstantRanges=&pr;
     GB_OK(vkCreatePipelineLayout(cfg.device,&pc,nullptr,&R.pl));
     VkPushConstantRange cr{VK_SHADER_STAGE_COMPUTE_BIT,0,4};pc.pSetLayouts=&R.csl;pc.pPushConstantRanges=&cr;GB_OK(vkCreatePipelineLayout(cfg.device,&pc,nullptr,&R.cpl));
     VkDescriptorPoolSize ps[3]{{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,2},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,8},{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1}};
     VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};dp.maxSets=3;dp.poolSizeCount=3;dp.pPoolSizes=ps;GB_OK(vkCreateDescriptorPool(cfg.device,&dp,nullptr,&R.dp));
     VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};da.descriptorPool=R.dp;da.descriptorSetCount=1;da.pSetLayouts=&R.dsl;GB_OK(vkAllocateDescriptorSets(cfg.device,&da,&R.set));
     GB_OK(vkAllocateDescriptorSets(cfg.device,&da,&R.set_cc));da.pSetLayouts=&R.csl;GB_OK(vkAllocateDescriptorSets(cfg.device,&da,&R.cset));
     VkDescriptorBufferInfo ub{R.ubo,0,16},sb{R.ssbo,0,4096};VkDescriptorImageInfo ii[4];for(int i=0;i<4;i++)ii[i]={R.samp,R.tview[i],VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
     VkWriteDescriptorSet w[3]{};for(auto &x:w)x.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
     w[0].dstSet=R.set;w[0].dstBinding=0;w[0].descriptorCount=1;w[0].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;w[0].pBufferInfo=&ub;
     w[1].dstSet=R.set;w[1].dstBinding=1;w[1].descriptorCount=4;w[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;w[1].pImageInfo=ii;
     w[2].dstSet=R.cset;w[2].dstBinding=0;w[2].descriptorCount=1;w[2].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w[2].pBufferInfo=&sb;
     vkUpdateDescriptorSets(cfg.device,3,w,0,nullptr);
     VkDescriptorBufferInfo ucc{R.ubo_cc,0,16};w[0].dstSet=R.set_cc;w[0].pBufferInfo=&ucc;w[1].dstSet=R.set_cc;vkUpdateDescriptorSets(cfg.device,2,w,0,nullptr);}
    if(!module(R.vs,xbg_gpubench_vs,sizeof xbg_gpubench_vs) || !module(R.fs,xbg_gpubench_fs,sizeof xbg_gpubench_fs) || !module(R.cs,xbg_gpubench_cs,sizeof xbg_gpubench_cs))return false;
    if(!gfx_pipe(R.p_d,R.rp_d,false,VK_COMPARE_OP_LESS_OR_EQUAL) || !gfx_pipe(R.p_d2,R.rp_d,false,VK_COMPARE_OP_ALWAYS) || !gfx_pipe(R.p_c,R.rp_c,true,VK_COMPARE_OP_LESS_OR_EQUAL))return false;
    {VkComputePipelineCreateInfo cc{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};cc.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;cc.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;
     cc.stage.module=R.cs;cc.stage.pName="main";cc.layout=R.cpl;GB_OK(vkCreateComputePipelines(cfg.device,VK_NULL_HANDLE,1,&cc,nullptr,&R.p_cs));}
    {VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=512;GB_OK(vkCreateQueryPool(cfg.device,&q,nullptr,&R.tsq));
     q.queryCount=4096;GB_OK(vkCreateQueryPool(cfg.device,&q,nullptr,&R.tsn));q.queryType=VK_QUERY_TYPE_OCCLUSION;GB_OK(vkCreateQueryPool(cfg.device,&q,nullptr,&R.occ));}
    {VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};pc.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;pc.queueFamilyIndex=cfg.queue_family;GB_OK(vkCreateCommandPool(cfg.device,&pc,nullptr,&R.pool));
     VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=R.pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=1;GB_OK(vkAllocateCommandBuffers(cfg.device,&ca,&R.cb));
     VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};GB_OK(vkCreateFence(cfg.device,&fc,nullptr,&R.fence));}
    if(!geo_make())return false;
    if(!hd_make() && R.bad)return false;
    R.made=true;return true;}
enum Case{C_PLAIN,C_PC,C_DYN,C_QUERY,C_QUERY_TS,C_TS,C_TS_TOP,C_DYN_QUERY,C_DYN_Q_TS,C_PIPE,C_IB,C_TEX,C_TEX_DYN,C_BIG,C_PASS,C_BARRIER,C_DYN_CC,C_IB_CC,C_GEO,C_GEO_CC,C_GEO_DL,C_GEO_W64,C_GEO_Q,C_GEO_QTS,C_RVS,C_RVS_DYN,C_RVS_DQ,C_RVS_DQTS,C_GEO_F6,C_GEO_F6_QTS,C_RVS_F6,C_RVS_F6_DQTS,C_VBIB,C_RVS_VB_DQTS,C_HD,C_HD_Q,C_HD_QTS,C_HD_VB_QTS,C_HD_OCC_QTS,C_N};
const char *const case_name[C_N]={"plain","pc","dyn","query","query_ts","ts","ts_top","dyn_query","dyn_q_ts","pipe","ib","tex","tex_dyn","big","pass","barrier","dyn_cc","ib_cc","geo","geo_cc","geo_dl","geo_w64","geo_q","geo_qts","rvs","rvs_dyn","rvs_dq","rvs_dqts","geo_f6","geo_f6_qts","rvs_f6","rvs_f6_dqts","vbib","rvs_vb_dqts","hd","hd_q","hd_qts","hd_vb_qts","hd_occ_qts"};
inline void full_barrier_cb(VkCommandBuffer cb){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);}
// one case: timestamps q0 / q1 of R.tsq around it (bottom of pipe, so each starts on an idle GPU)
// [ETERNAL gpucost] geometry cases: N indexed draws of GEO_IDX indices, each from its own mesh copy (vertexOffset / firstIndex), back-face culled
inline bool hd_case(int c){return c>=C_HD && c<=C_HD_OCC_QTS;}
inline bool geo_case(int c){return (c>=C_GEO && c<=C_GEO_QTS) || c==C_GEO_F6 || c==C_GEO_F6_QTS || c==C_VBIB || hd_case(c);}
inline bool rvs_case(int c){return (c>=C_RVS && c<=C_RVS_DQTS) || c==C_RVS_F6 || c==C_RVS_F6_DQTS || c==C_RVS_VB_DQTS;}
inline void record_geo(VkCommandBuffer cb,int c,uint32_t n,uint32_t q0){
    // hd: the 1280 x 720 D24S8 target (skipped when it could not be made); vb: VB + IB rebind per draw at the copy's byte offset; occ: depth cleared to 0, every pixel fails
    const bool hd=hd_case(c),vb=c==C_VBIB || c==C_HD_VB_QTS,occ=c==C_HD_OCC_QTS;
    if(hd && R.hd<=0){vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);return;}
    const bool f6=c==C_GEO_F6 || c==C_GEO_F6_QTS || c==C_VBIB || hd;
    const int vbk=f6?4:c==C_GEO_CC || c==C_GEO_Q || c==C_GEO_QTS?1:c==C_GEO_DL?2:c==C_GEO_W64?3:0,ibk=vbk==3?0:vbk==4?1:vbk;
    const bool q=c==C_GEO_Q || c==C_GEO_QTS || c==C_GEO_F6_QTS || (hd && c!=C_HD),ts=c==C_GEO_QTS || c==C_GEO_F6_QTS || c==C_HD_QTS || c==C_HD_VB_QTS || c==C_HD_OCC_QTS;
    if(q)vkCmdResetQueryPool(cb,R.occ,0,n);if(ts)vkCmdResetQueryPool(cb,R.tsn,0,n);
    VkClearValue dclr;dclr.depthStencil={occ?0.0f:1.0f,0};VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=hd?R.rp_hd:R.rp_d;b.framebuffer=hd?R.fb_hd:R.fb_d;b.renderArea.extent=hd?VkExtent2D{HW,HH}:VkExtent2D{W,H};b.clearValueCount=1;b.pClearValues=&dclr;
    vkCmdBeginRenderPass(cb,&b,VK_SUBPASS_CONTENTS_INLINE);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,hd?R.p_g6_hd:vbk==4?R.p_g6:vbk==3?R.p_g64:R.p_g16);
    uint32_t uoff=0;vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.pl,0,1,&R.set_cc,1,&uoff);float p[4]={0,0,1,0.5f};vkCmdPushConstants(cb,R.pl,VK_SHADER_STAGE_VERTEX_BIT,0,16,p);
    VkDeviceSize zero=0;vkCmdBindVertexBuffers(cb,0,1,&R.vb[vbk],&zero);vkCmdBindIndexBuffer(cb,R.ib3[ibk],0,VK_INDEX_TYPE_UINT16);
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);
    for(uint32_t i=0;i<n;i++){const uint32_t copy=i%GEO_COPIES;
        if(q){uoff=(i%UBO_SLOTS)*R.align;vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.pl,0,1,&R.set_cc,1,&uoff);vkCmdBeginQuery(cb,R.occ,i,VK_QUERY_CONTROL_PRECISE_BIT);}
        else{p[0]=float(i&7)*1e-4f;vkCmdPushConstants(cb,R.pl,VK_SHADER_STAGE_VERTEX_BIT,0,16,p);}
        if(vb){const VkDeviceSize vo=VkDeviceSize(copy)*GEO_VERTS*6;vkCmdBindVertexBuffers(cb,0,1,&R.vb[4],&vo);vkCmdBindIndexBuffer(cb,R.ib3[1],VkDeviceSize(copy)*GEO_IDX*2,VK_INDEX_TYPE_UINT16);
            vkCmdDrawIndexed(cb,GEO_IDX,1,0,0,i);}
        else vkCmdDrawIndexed(cb,GEO_IDX,1,copy*GEO_IDX,int32_t(copy*GEO_VERTS),i);
        if(q)vkCmdEndQuery(cb,R.occ,i);
        if(ts)vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsn,i);}
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);vkCmdEndRenderPass(cb);
}
// rvs: the game's pre-pass vertex module on the geo meshes (cached-coherent copy), its UBO offsets fixed; rvs_dyn: every draw rebinds the set
// with all its dynamic offsets moved to a fresh 4 KB window (1024 windows over 4 MB: cold, as the game's per-object uniforms); rvs_dq: + occlusion
// query; rvs_dqts: + bottom-of-pipe timestamp (the shipped DM_GFX_SAMPLES_TS=1 pre-pass draw)
inline void record_rvs(VkCommandBuffer cb,int c,uint32_t n,uint32_t q0){
    if(R.rvs<=0){vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);return;}
    const bool vb=c==C_RVS_VB_DQTS;   // + VB / IB rebind per draw at the copy's byte offset
    const bool f6=c==C_RVS_F6 || c==C_RVS_F6_DQTS || vb,dyn=c!=C_RVS && c!=C_RVS_F6,q=c==C_RVS_DQ || c==C_RVS_DQTS || c==C_RVS_F6_DQTS || vb,ts=c==C_RVS_DQTS || c==C_RVS_F6_DQTS || vb;
    if(q)vkCmdResetQueryPool(cb,R.occ,0,n);if(ts)vkCmdResetQueryPool(cb,R.tsn,0,n);
    VkClearValue dclr;dclr.depthStencil={1.0f,0};VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=R.rp_d;b.framebuffer=R.fb_d;b.renderArea.extent={W,H};b.clearValueCount=1;b.pClearValues=&dclr;
    vkCmdBeginRenderPass(cb,&b,VK_SUBPASS_CONTENTS_INLINE);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,f6?R.p_rvs6:R.p_rvs);
    uint32_t off[32]{};const uint32_t nb=std::min<uint32_t>(R.rvs_n,32);vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.rpl,0,1,&R.rset,nb,off);
    VkDeviceSize zero=0;vkCmdBindVertexBuffers(cb,0,1,&R.vb[f6?4:1],&zero);vkCmdBindIndexBuffer(cb,R.ib3[1],0,VK_INDEX_TYPE_UINT16);
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);
    for(uint32_t i=0;i<n;i++){const uint32_t copy=i%GEO_COPIES;
        if(dyn){for(uint32_t k=0;k<nb;k++)off[k]=((i+k*97)%1024)*4096u;vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.rpl,0,1,&R.rset,nb,off);}
        if(q)vkCmdBeginQuery(cb,R.occ,i,VK_QUERY_CONTROL_PRECISE_BIT);
        if(vb){const VkDeviceSize vo=VkDeviceSize(copy)*GEO_VERTS*6;vkCmdBindVertexBuffers(cb,0,1,&R.vb[4],&vo);vkCmdBindIndexBuffer(cb,R.ib3[1],VkDeviceSize(copy)*GEO_IDX*2,VK_INDEX_TYPE_UINT16);
            vkCmdDrawIndexed(cb,GEO_IDX,1,0,0,i);}
        else vkCmdDrawIndexed(cb,GEO_IDX,1,copy*GEO_IDX,int32_t(copy*GEO_VERTS),i);
        if(q)vkCmdEndQuery(cb,R.occ,i);
        if(ts)vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsn,i);}
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);vkCmdEndRenderPass(cb);
}
inline void record_case(VkCommandBuffer cb,int c,uint32_t n,uint32_t q0){
    if(geo_case(c)){record_geo(cb,c,n,q0);return;}
    if(rvs_case(c)){record_rvs(cb,c,n,q0);return;}
    const VkClearValue clr[2]{{{{0,0,0,0}}},{{{1.0f,0}}}};VkClearValue dclr;dclr.depthStencil={1.0f,0};
    const bool tex=c==C_TEX || c==C_TEX_DYN,query=c==C_QUERY || c==C_QUERY_TS || c==C_DYN_QUERY || c==C_DYN_Q_TS,ts_bottom=c==C_QUERY_TS || c==C_TS || c==C_DYN_Q_TS;
    const bool cc=c==C_DYN_CC || c==C_IB_CC,ib=c==C_IB || c==C_IB_CC;const VkDescriptorSet set=c==C_DYN_CC?R.set_cc:R.set;const VkBuffer ibuf=c==C_IB_CC?R.ibuf_cc:R.ibuf;(void)cc;
    const bool dyn=c==C_DYN || c==C_DYN_QUERY || c==C_DYN_Q_TS || c==C_TEX_DYN || c==C_DYN_CC,pc=c!=C_PLAIN && !ib && c!=C_BIG && c!=C_PASS && c!=C_BARRIER && !dyn;
    if(query)vkCmdResetQueryPool(cb,R.occ,0,n);
    if(ts_bottom || c==C_TS_TOP)vkCmdResetQueryPool(cb,R.tsn,0,n);
    float p[4]={0,0,c==C_BIG?8.0f:0.5f,0.5f};
    if(c==C_PASS || c==C_BARRIER){
        // the depth image is in DEPTH_STENCIL_ATTACHMENT_OPTIMAL from the clear pass of the case before (plain runs first in a round)
        vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);
        uint32_t uoff=0;
        for(uint32_t i=0;i<n;i+=8){
            if(c==C_BARRIER && i)full_barrier_cb(cb);
            VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=R.rp_dl;b.framebuffer=R.fb_dl;b.renderArea.extent={W,H};
            vkCmdBeginRenderPass(cb,&b,VK_SUBPASS_CONTENTS_INLINE);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.p_d);
            vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.pl,0,1,&R.set,1,&uoff);vkCmdPushConstants(cb,R.pl,VK_SHADER_STAGE_VERTEX_BIT,0,16,p);
            for(uint32_t k=0;k<8 && i+k<n;k++)vkCmdDraw(cb,3,1,0,i+k);
            vkCmdEndRenderPass(cb);}
        vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);return;}
    VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=tex?R.rp_c:R.rp_d;b.framebuffer=tex?R.fb_c:R.fb_d;b.renderArea.extent={W,H};
    b.clearValueCount=tex?2:1;b.pClearValues=tex?clr:&dclr;
    vkCmdBeginRenderPass(cb,&b,VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,tex?R.p_c:R.p_d);
    uint32_t uoff=0;vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.pl,0,1,&set,1,&uoff);vkCmdPushConstants(cb,R.pl,VK_SHADER_STAGE_VERTEX_BIT,0,16,p);
    if(ib)vkCmdBindIndexBuffer(cb,ibuf,0,VK_INDEX_TYPE_UINT16);
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);
    for(uint32_t i=0;i<n;i++){
        if(pc){p[0]=float(i&7)*1e-4f;vkCmdPushConstants(cb,R.pl,VK_SHADER_STAGE_VERTEX_BIT,0,16,p);}
        if(dyn){uoff=(i%UBO_SLOTS)*R.align;vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,R.pl,0,1,&set,1,&uoff);}
        if(c==C_PIPE)vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,(i&1)?R.p_d2:R.p_d);
        if(query)vkCmdBeginQuery(cb,R.occ,i,VK_QUERY_CONTROL_PRECISE_BIT);
        if(ib){vkCmdBindIndexBuffer(cb,ibuf,VkDeviceSize((i*6)%60000),VK_INDEX_TYPE_UINT16);vkCmdDrawIndexed(cb,3,1,0,0,i);}
        else vkCmdDraw(cb,3,1,0,i);
        if(query)vkCmdEndQuery(cb,R.occ,i);
        if(ts_bottom)vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsn,i);
        if(c==C_TS_TOP)vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,R.tsn,i);
    }
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);
    vkCmdEndRenderPass(cb);
}
inline void record_canary(VkCommandBuffer cb,uint32_t steps,uint32_t q0){
    full_barrier_cb(cb);vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_COMPUTE,R.p_cs);vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_COMPUTE,R.cpl,0,1,&R.cset,0,nullptr);
    vkCmdPushConstants(cb,R.cpl,VK_SHADER_STAGE_COMPUTE_BIT,0,4,&steps);
    vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0);vkCmdDispatch(cb,1,1,1);vkCmdWriteTimestamp(cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,R.tsq,q0+1);full_barrier_cb(cb);}
// One round = every case, each followed by a canary: 4 timestamps per case, C_N * 4 per round, one round at a time in the 512-entry pool (C_N <= 128).
// tail: from the case's last stamp (in its pass) to the canary's first (after the pass end and a full barrier)
inline bool run_round(uint32_t n,uint32_t steps,double us[C_N],double can[C_N],double tail[C_N]){
    VkCommandBuffer cb=R.cb;GB_OK(vkResetCommandBuffer(cb,0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;GB_OK(vkBeginCommandBuffer(cb,&bi));
    vkCmdResetQueryPool(cb,R.tsq,0,4*C_N);
    if(!R.uploaded){R.uploaded=true;const VkDeviceSize vb16=VkDeviceSize(GEO_COPIES)*GEO_VERTS*16,ibn=VkDeviceSize(GEO_COPIES)*GEO_IDX*2;   // [ETERNAL gpucost] device-local geometry
        VkBufferCopy a{0,0,vb16},b{vb16,0,ibn};vkCmdCopyBuffer(cb,R.stage,R.vb[2],1,&a);vkCmdCopyBuffer(cb,R.stage,R.ib3[2],1,&b);full_barrier_cb(cb);}
    {VkImageMemoryBarrier ib[4]{};for(int i=0;i<4;i++){ib[i].sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;ib[i].srcAccessMask=0;ib[i].dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;ib[i].oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        ib[i].newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib[i].srcQueueFamilyIndex=ib[i].dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;ib[i].image=R.tex[i];ib[i].subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};}
     vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,4,ib);
     for(int i=0;i<4;i++){VkClearColorValue cv{{0.1f*float(i+1),0.2f,0.3f,1.0f}};VkImageSubresourceRange r{VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};vkCmdClearColorImage(cb,R.tex[i],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&cv,1,&r);}
     for(int i=0;i<4;i++){ib[i].srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;ib[i].dstAccessMask=VK_ACCESS_SHADER_READ_BIT;ib[i].oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;ib[i].newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;}
     vkCmdPipelineBarrier(cb,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,4,ib);}
    for(int c=0;c<C_N;c++){record_case(cb,c,n,uint32_t(4*c));record_canary(cb,steps,uint32_t(4*c+2));full_barrier_cb(cb);}
    GB_OK(vkEndCommandBuffer(cb));
    GB_OK(vkResetFences(cfg.device,1,&R.fence));VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&cb;
    GB_OK(vkQueueSubmit(cfg.queue,1,&si,R.fence));GB_OK(vkWaitForFences(cfg.device,1,&R.fence,VK_TRUE,10000000000ull));
    uint64_t t[4*C_N];GB_OK(vkGetQueryPoolResults(cfg.device,R.tsq,0,4*C_N,sizeof t,t,8,VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WAIT_BIT));
    const double tick_us=double(properties.limits.timestampPeriod)/1000.0;
    for(int c=0;c<C_N;c++){us[c]=double(t[4*c+1]-t[4*c])*tick_us;can[c]=double(t[4*c+3]-t[4*c+2])*tick_us;tail[c]=double(t[4*c+2]-t[4*c+1])*tick_us;}
    return true;}
inline double median(std::vector<double> v){if(v.empty())return 0;std::sort(v.begin(),v.end());return v[v.size()/2];}
// perf_frame at a window end (translation thread)
inline void maybe_run(){
    const long long id=ctl_num("DM_GFX_GPUBENCH",0);if(id<=0 || uint64_t(id)==last_run)return;last_run=uint64_t(id);
    const uint32_t n=uint32_t(std::clamp(ctl_num("DM_GFX_GPUBENCH_N",512),32ll,4096ll))&~7u,reps=uint32_t(std::clamp(ctl_num("DM_GFX_GPUBENCH_REPS",3),1ll,7ll));
    const uint32_t steps=uint32_t(std::clamp(ctl_num("DM_GFX_GPUBENCH_CANARY",4096),64ll,1ll<<20));
    if(!timestamp_bits){xbg_logf("NVN gpubench: the queue has no timestamps");return;}
    vkrec::sync(vkrec::W_ALLOC);   // the record thread owns the queue otherwise
    vkQueueWaitIdle(cfg.queue);
    const auto t0=std::chrono::steady_clock::now();
    if(!make())return;
    rvs_make();   // [ETERNAL gpucost] the rvs cases record nothing when the game module is not loaded
    std::vector<double> us[C_N],can[C_N],tail[C_N];
    for(uint32_t r=0;r<reps;r++){double u[C_N],k[C_N],tl[C_N];if(!run_round(n,steps,u,k,tl))return;for(int c=0;c<C_N;c++){us[c].push_back(u[c]);can[c].push_back(k[c]);tail[c].push_back(tl[c]);}}
    vkQueueWaitIdle(cfg.queue);
    const double wall=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t0).count();
    std::vector<double> allcan;for(int c=0;c<C_N;c++)for(double k:can[c])allcan.push_back(k);
    const double can_med=median(allcan),can_min=*std::min_element(allcan.begin(),allcan.end()),can_max=*std::max_element(allcan.begin(),allcan.end());
    xbg_logf("NVN gpubench run=%lld N=%u reps=%u canary=%u steps (memory types: uncached %u, cached-coherent %u, device-local %u): canary us median %.1f min %.1f max %.1f (max/min %.2f = clock change during the run) wall %.0f ms driver=%s TU_DM_OPT=%s",
             id,n,reps,steps,R.type_unc,R.type_cc,R.type_dl,can_med,can_min,can_max,can_min>0?can_max/can_min:0.0,wall,getenv("DM_VK_DRIVER")?getenv("DM_VK_DRIVER"):"system",getenv("TU_DM_OPT")?getenv("TU_DM_OPT"):"(unset)");
    double plain_min=0,plain_cu=0;
    for(int c=0;c<C_N;c++){
        const bool per_pass=c==C_PASS || c==C_BARRIER;const double div=per_pass?double((n+7)/8):double(n);
        double mn=*std::min_element(us[c].begin(),us[c].end()),md=median(us[c]);
        std::vector<double> cu;for(size_t r=0;r<us[c].size();r++)cu.push_back(can[c][r]>0?us[c][r]/can[c][r]:0.0);const double cum=median(cu);
        if(c==C_PLAIN){plain_min=mn/div;plain_cu=cum/div;}
        // per pass cases: the pass cost without its 8 draws (plain's per draw x 8)
        const double extra=per_pass?mn/div-8.0*plain_min:mn/div-plain_min,extra_cu=per_pass?cum/div-8.0*plain_cu:cum/div-plain_cu;
        xbg_logf("NVN gpubench %-11s %s min %.2f us median %.2f us | extra over plain %+.2f us | cu %.2f (extra %+.2f) | tail %.0f us%s | rounds us:%s",case_name[c],per_pass?"per pass":"per draw",
                 mn/div,md/div,c==C_PLAIN?0.0:extra,1000.0*cum/div,c==C_PLAIN?0.0:1000.0*extra_cu,median(tail[c]),
                 geo_case(c)?[&]{static char g[96];snprintf(g,sizeof g," | %u indices: %.2f ns/index",GEO_IDX,1000.0*md/div/GEO_IDX);return g;}():"",[&]{static char b[160];int o=0;for(double v:us[c])o+=snprintf(b+o,sizeof b-o," %.0f",v);return b;}());
    }
    xbg_logf("NVN gpubench done (cu = 1000 x case time / canary time next to it: clock-free; compare cases of one run, and runs by cu)");
}
// DM_GFX_GPUCLK (live, default 0): a GPU clock meter for normal play. At every PERF window end one canary (its own small command buffer: barrier,
// timestamp, dispatch, timestamp) is queued behind the game's work without waiting; the next window end reads it (if its fence is done) and logs
// NVN PERF gpuclk canary_us, rel (= the fastest canary seen / this one: 1.00 = the highest clock seen so far) and est_mhz when
// DM_GFX_GPUCLK_CAL_MHZ_US is set (= MHz x canary_us of one calibration, e.g. from a perfetto gpu_frequency trace taken at the same time). Costs
// one ~20-60 us dispatch per 60 frames on the GPU and a record-thread sync on the CPU. It samples the clock between two of the game's slots.
VkCommandBuffer clk_cb{};VkFence clk_fence{};VkQueryPool clk_q{};bool clk_pending=false;double clk_best=0;uint32_t clk_steps=0;
inline void clock_tick(){
    const long long m=ctl_num("DM_GFX_GPUCLK",0);if(m<=0 && !clk_pending)return;
    if(!make())return;
    if(!clk_cb){VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=R.pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=1;
        if(vkAllocateCommandBuffers(cfg.device,&ca,&clk_cb)){clk_cb=VK_NULL_HANDLE;return;}VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};if(vkCreateFence(cfg.device,&fc,nullptr,&clk_fence))return;
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=2;if(vkCreateQueryPool(cfg.device,&q,nullptr,&clk_q))return;}
    if(clk_pending){
        if(vkGetFenceStatus(cfg.device,clk_fence)!=VK_SUCCESS)return;   // still queued: next window
        uint64_t t[2];clk_pending=false;
        if(vkGetQueryPoolResults(cfg.device,clk_q,0,2,sizeof t,t,8,VK_QUERY_RESULT_64_BIT)==VK_SUCCESS){
            const double us=double(t[1]-t[0])*double(properties.limits.timestampPeriod)/1000.0;if(us>0 && (clk_best<=0 || us<clk_best))clk_best=us;
            const double cal=double(ctl_num("DM_GFX_GPUCLK_CAL_MHZ_US",0));
            xbg_logf("NVN PERF gpuclk canary_us=%.2f steps=%u rel=%.2f best_us=%.2f est_mhz=%.0f (DM_GFX_GPUCLK_CAL_MHZ_US=%.0f; rel 1.00 = the highest clock seen)",us,clk_steps,us>0?clk_best/us:0.0,clk_best,cal>0 && us>0?cal/us:-1.0,cal);}}
    if(m<=0)return;
    clk_steps=uint32_t(std::clamp(ctl_num("DM_GFX_GPUBENCH_CANARY",4096),64ll,1ll<<20));
    if(vkResetCommandBuffer(clk_cb,0))return;VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;if(vkBeginCommandBuffer(clk_cb,&bi))return;
    vkCmdResetQueryPool(clk_cb,clk_q,0,2);full_barrier_cb(clk_cb);vkCmdBindPipeline(clk_cb,VK_PIPELINE_BIND_POINT_COMPUTE,R.p_cs);
    vkCmdBindDescriptorSets(clk_cb,VK_PIPELINE_BIND_POINT_COMPUTE,R.cpl,0,1,&R.cset,0,nullptr);vkCmdPushConstants(clk_cb,R.cpl,VK_SHADER_STAGE_COMPUTE_BIT,0,4,&clk_steps);
    vkCmdWriteTimestamp(clk_cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,clk_q,0);vkCmdDispatch(clk_cb,1,1,1);vkCmdWriteTimestamp(clk_cb,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,clk_q,1);
    if(vkEndCommandBuffer(clk_cb) || vkResetFences(cfg.device,1,&clk_fence))return;
    vkrec::sync(vkrec::W_ALLOC);   // the record thread owns the queue otherwise
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&clk_cb;if(vkQueueSubmit(cfg.queue,1,&si,clk_fence)==VK_SUCCESS)clk_pending=true;
}
#undef GB_OK
}
