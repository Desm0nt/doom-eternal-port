// [ETERNAL] Runs the engine's GPU deswizzle shader (xbg_deswizzle_spv.h) on a host Vulkan GPU over random textures and compares the staging with
// nvn_deswizzle (dm/gfx/tex/nvn_deswizzle.c), with the engine's descriptor layout (3 storage buffers, staging bound twice), push constants and
// dispatch sizes (xbg_deswizzle_plan.h), CPU-fallback levels written into the same staging. Optional: needs a Vulkan loader, not the device.
// Build (host, from this directory; Vulkan headers on the include path, e.g. a copy of the NDK sysroot's usr/include/vulkan + vk_video):
//   clang -O2 -c ../../../tex/nvn_deswizzle.c ../../../nvn/nvn_tex.c
//   clang++ -std=c++17 -O2 -I<vulkan headers> gpu_deswizzle_vk_test.cpp nvn_deswizzle.o nvn_tex.o -o gpu_deswizzle_vk_test
// Run: gpu_deswizzle_vk_test [iterations]   (loads vulkan-1.dll / libvulkan.so.1; prints PASS / FAIL, exit code = failures, 77 = no Vulkan)
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "../xbg_deswizzle_spv.h"
#include "../xbg_deswizzle_plan.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <random>
#include <vector>

static int failures;
#define CHECK(e,...) do{if(!(e)){if(failures++<20){printf("FAIL line %d: %s: ",__LINE__,#e);printf(__VA_ARGS__);printf("\n");}}}while(0)
#define VKOK(call) do{VkResult r_=(call);if(r_!=VK_SUCCESS){printf("FAIL %s = %d\n",#call,int(r_));exit(1);}}while(0)
#define FNS(X) X(vkCreateInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkGetPhysicalDeviceProperties) X(vkCreateDevice) X(vkGetDeviceQueue) X(vkCreateBuffer) X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) \
    X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkCreateShaderModule) X(vkCreateComputePipelines) \
    X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdDispatch) X(vkCmdPipelineBarrier) \
    X(vkEndCommandBuffer) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetCommandBuffer)
#define DECL(f) static PFN_##f f;
FNS(DECL)

struct Mem{VkBuffer buffer;uint8_t *mapped;VkDeviceSize size;};
static Mem make_buffer(VkDevice dev,const VkPhysicalDeviceMemoryProperties &mp,VkDeviceSize n){
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=n;bi.usage=VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;Mem m{};m.size=n;VKOK(vkCreateBuffer(dev,&bi,nullptr,&m.buffer));
    VkMemoryRequirements r;vkGetBufferMemoryRequirements(dev,m.buffer,&r);uint32_t type=0;const VkMemoryPropertyFlags want=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while(type<mp.memoryTypeCount && !((r.memoryTypeBits>>type&1) && (mp.memoryTypes[type].propertyFlags&want)==want))type++;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=type;VkDeviceMemory mem;VKOK(vkAllocateMemory(dev,&ai,nullptr,&mem));
    VKOK(vkBindBufferMemory(dev,m.buffer,mem,0));void *p;VKOK(vkMapMemory(dev,mem,0,VK_WHOLE_SIZE,0,&p));m.mapped=static_cast<uint8_t*>(p);return m;
}

int main(int argc,char **argv){
    const int iters=argc>1?atoi(argv[1]):300;
#ifdef _WIN32
    HMODULE lib=LoadLibraryA("vulkan-1.dll");auto gipa=lib?(PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(lib,"vkGetInstanceProcAddr"):nullptr;
#else
    void *lib=dlopen("libvulkan.so.1",RTLD_NOW);auto gipa=lib?(PFN_vkGetInstanceProcAddr)dlsym(lib,"vkGetInstanceProcAddr"):nullptr;
#endif
    if(!gipa){printf("SKIP: no Vulkan loader\n");return 77;}
    vkCreateInstance=(PFN_vkCreateInstance)gipa(nullptr,"vkCreateInstance");
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};app.apiVersion=VK_API_VERSION_1_1;VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};ici.pApplicationInfo=&app;
    VkInstance inst;if(vkCreateInstance(&ici,nullptr,&inst)!=VK_SUCCESS){printf("SKIP: vkCreateInstance failed\n");return 77;}
#define LOAD(f) f=(PFN_##f)gipa(inst,#f);if(!f){printf("FAIL: no %s\n",#f);return 1;}
    FNS(LOAD)
    uint32_t n=0;vkEnumeratePhysicalDevices(inst,&n,nullptr);if(!n){printf("SKIP: no Vulkan device\n");return 77;}std::vector<VkPhysicalDevice> pds(n);vkEnumeratePhysicalDevices(inst,&n,pds.data());
    VkPhysicalDevice pd=pds[0];VkPhysicalDeviceProperties props;vkGetPhysicalDeviceProperties(pd,&props);VkPhysicalDeviceMemoryProperties mp;vkGetPhysicalDeviceMemoryProperties(pd,&mp);
    uint32_t qn=0;vkGetPhysicalDeviceQueueFamilyProperties(pd,&qn,nullptr);std::vector<VkQueueFamilyProperties> qf(qn);vkGetPhysicalDeviceQueueFamilyProperties(pd,&qn,qf.data());
    uint32_t family=0;while(family<qn && !(qf[family].queueFlags&VK_QUEUE_COMPUTE_BIT))family++;
    float prio=1;VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};qi.queueFamilyIndex=family;qi.queueCount=1;qi.pQueuePriorities=&prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};dci.queueCreateInfoCount=1;dci.pQueueCreateInfos=&qi;VkDevice dev;VKOK(vkCreateDevice(pd,&dci,nullptr,&dev));
    VkQueue queue;vkGetDeviceQueue(dev,family,0,&queue);
    printf("device: %s minStorageBufferOffsetAlignment=%llu maxStorageBufferRange=%u\n",props.deviceName,(unsigned long long)props.limits.minStorageBufferOffsetAlignment,props.limits.maxStorageBufferRange);
    // the engine's objects (gpudesw::prepare)
    VkDescriptorSetLayoutBinding b[3]{};for(uint32_t i=0;i<3;i++)b[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=3;dl.pBindings=b;VkDescriptorSetLayout set_layout;VKOK(vkCreateDescriptorSetLayout(dev,&dl,nullptr,&set_layout));
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(XbgDeswPush)};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&set_layout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&push;
    VkPipelineLayout layout;VKOK(vkCreatePipelineLayout(dev,&li,nullptr,&layout));
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.codeSize=sizeof(xbg_deswizzle_cs);mi.pCode=xbg_deswizzle_cs;VkShaderModule module;VKOK(vkCreateShaderModule(dev,&mi,nullptr,&module));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=module;ci.stage.pName="main";ci.layout=layout;
    VkPipeline pipeline;VKOK(vkCreateComputePipelines(dev,VK_NULL_HANDLE,1,&ci,nullptr,&pipeline));
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3};VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};pi.maxSets=1;pi.poolSizeCount=1;pi.pPoolSizes=&ps;VkDescriptorPool pool;VKOK(vkCreateDescriptorPool(dev,&pi,nullptr,&pool));
    VkDescriptorSetAllocateInfo sa{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};sa.descriptorPool=pool;sa.descriptorSetCount=1;sa.pSetLayouts=&set_layout;VkDescriptorSet set;VKOK(vkAllocateDescriptorSets(dev,&sa,&set));
    VkCommandPoolCreateInfo cpi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cpi.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;cpi.queueFamilyIndex=family;VkCommandPool cpool;VKOK(vkCreateCommandPool(dev,&cpi,nullptr,&cpool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};cai.commandPool=cpool;cai.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;cai.commandBufferCount=1;VkCommandBuffer cmd;VKOK(vkAllocateCommandBuffers(dev,&cai,&cmd));
    const VkDeviceSize cap=96ull<<20;Mem src=make_buffer(dev,mp,cap+4096),dst=make_buffer(dev,mp,cap+4096);
    const VkDeviceSize align=props.limits.minStorageBufferOffsetAlignment>16?props.limits.minStorageBufferOffsetAlignment:16;

    std::mt19937 rng(777);auto rnd=[&](uint32_t lo,uint32_t hi){return lo+uint32_t(rng()%(uint64_t(hi)-lo+1));};
    const int formats[]={0x01,0x0D,0x25,0x29,0x2E,0x42,0x43,0x4F,0x79,0x7D,0x80,0x84,0x86};
    const int targets[]={0,1,2,3,4,7,8,9};
    uint64_t textures=0,gpu_levels=0,cpu_levels=0,dispatches=0,gpu_bytes_all=0;
    for(int it=0;it<iters;it++){
        nvn_texdesc d{};d.format=formats[rnd(0,sizeof formats/sizeof *formats-1)];d.target=targets[rnd(0,sizeof targets/sizeof *targets-1)];d.samples=1;
        int bw,bh,bpb=nvn_fmt_bpb(d.format,&bw,&bh);const bool native=bw>1 || bh>1;if(d.target==2 && native)d.target=1;
        const uint32_t big=rnd(0,7)==0?4096:d.target==2?128:900;
        d.width=rnd(1,big);d.height=d.target==0?1:d.target==3?rnd(1,6):rnd(1,big);d.depth=d.target==2?rnd(1,64):d.target==4?rnd(1,5):d.target==9?6*rnd(1,2):1;
        if(d.target==8 || d.target==9)d.height=d.width;
        uint32_t maxl=1;while(((d.width|(d.target==2?d.depth:0)|(d.target==0 || d.target==3?0:d.height))>>maxl))maxl++;d.levels=rnd(1,maxl);
        if(rnd(0,3)==0)d.pkg_block_h=rnd(1,5);
        nvn_texlayout L;nvn_tex_layout(&d,&L);if(!L.size || L.size+4096>cap){--it;continue;}
        const uint32_t width=d.width,height=(d.target==0 || d.target==3)?1:d.height,depth=d.target==2?d.depth:1;
        // the storage at delta inside the bound source range, which starts at a storage-buffer-aligned offset (zero-copy view: aligned down)
        const uint32_t delta=rnd(0,2)==0?0:rnd(0,3)?uint32_t(16*rnd(0,uint32_t(align/16)-1)):rnd(0,255);
        const VkDeviceSize src_off=align*rnd(0,3),range=(delta+L.size+15)&~uint64_t(15);
        for(VkDeviceSize i=0;i<delta+L.size;i++)src.mapped[src_off+i]=uint8_t(rng());
        std::vector<XbgDeswLevel> plan;uint64_t gpu_bytes=0;
        const uint64_t total=xbg_desw_plan(&d,width,height,depth,d.levels,L.layers,uint32_t(bpb),native,delta,delta+L.size,plan,&gpu_bytes);
        CHECK(total && total+16<=cap,"plan fmt=%#x target=%d",d.format,d.target);if(!total || total+16>cap)continue;
        const VkDeviceSize dst_range=(total+15)&~uint64_t(15);memset(dst.mapped,0xA5,size_t(dst_range));
        const uint8_t *storage=src.mapped+src_off+delta;
        for(const auto &l:plan)if(!l.gpu){nvn_deswizzle(&d,l.level,l.layer,storage,dst.mapped+l.begin,l.pitch);++cpu_levels;}
        VkDescriptorBufferInfo bi[3]={{src.buffer,src_off,range},{dst.buffer,0,dst_range},{dst.buffer,0,dst_range}};VkWriteDescriptorSet w[3]{};
        for(uint32_t i=0;i<3;i++){w[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w[i].dstSet=set;w[i].dstBinding=i;w[i].descriptorCount=1;w[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w[i].pBufferInfo=&bi[i];}
        vkUpdateDescriptorSets(dev,3,w,0,nullptr);
        VKOK(vkResetCommandBuffer(cmd,0));VkCommandBufferBeginInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};cb.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;VKOK(vkBeginCommandBuffer(cmd,&cb));
        vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
        for(const auto &l:plan)if(l.gpu){uint32_t gx,gy;xbg_desw_groups(l.push.total,&gx,&gy);vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(XbgDeswPush),&l.push);vkCmdDispatch(cmd,gx,gy,1);++gpu_levels;++dispatches;}
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};mb.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;mb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&mb,0,nullptr,0,nullptr);VKOK(vkEndCommandBuffer(cmd));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&cmd;VKOK(vkQueueSubmit(queue,1,&si,VK_NULL_HANDLE));VKOK(vkQueueWaitIdle(queue));
        std::vector<uint8_t> ref(static_cast<size_t>(total));
        for(const auto &l:plan){nvn_deswizzle(&d,l.level,l.layer,storage,ref.data()+l.begin,l.pitch);const size_t at=size_t(l.begin);
            if(memcmp(ref.data()+at,dst.mapped+at,size_t(l.bytes))){size_t i=0;while(ref[at+i]==dst.mapped[at+i])i++;
                CHECK(false,"MISMATCH fmt=%#x target=%d %ux%ux%u levels=%u layers=%u level=%u layer=%u gpu=%d wide=%u first_diff=%zu delta=%u",d.format,d.target,d.width,d.height,d.depth,d.levels,L.layers,l.level,l.layer,int(l.gpu),l.push.wide,i,delta);}}
        {size_t end=0;for(const auto &l:plan){for(size_t i=end;i<l.begin;i++)CHECK(dst.mapped[i]==0xA5,"padding written at %zu",i);end=size_t(l.begin+l.bytes);}
         for(size_t i=end;i<dst_range;i++)CHECK(dst.mapped[i]==0xA5,"tail written at %zu",i);}
        ++textures;gpu_bytes_all+=gpu_bytes;
    }
    printf("textures=%llu dispatches=%llu gpu_levels=%llu cpu_levels=%llu gpu_MB=%.1f\n",(unsigned long long)textures,(unsigned long long)dispatches,(unsigned long long)gpu_levels,(unsigned long long)cpu_levels,gpu_bytes_all/1048576.0);
    printf(failures?"FAIL (%d)\n":"PASS\n",failures);return failures;
}
