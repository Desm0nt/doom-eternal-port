#include <android/hardware_buffer.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_android.h>
#include <sys/socket.h>
#include <sys/mman.h>
#include <unistd.h>
#include <errno.h>
#include <new>
#include "../../nvn/nvn_copy_pitch.h"
#include "../../xtrace.h"
#include <pthread.h>
#include "xbg_game_internal.h"
#include "xbg_cpu_timing.h"
#include "xbg_completion_wait.h"
#ifdef DM_COMPLETION_WAIT_SELFTEST
extern "C" int xbg_completion_wait_selftest(char *report,size_t bytes);
#endif
#include "xbg_descriptor_timing.h"
#include "xbg_draw_timing.h"
#include "xbg_provenance.h"
#include "xbg_pipeline_key.h"
#include "xbg_vulkan.h"
#include "xbg_depth.h"
#include "xbg_sampler.h"
#include "xbg_framebuffer.h"
#include "xbg_clear.h"
#include "xbg_blit.h"
#include "xbg_adreno_policy.h"
#include "xbg_bc_policy.h"
#include "xbg_writeback_policy.h"
#include "xbg_clear_spv.h"
#include "xbg_bright_spv.h"
#include "xbg_deswizzle_spv.h"   // [ETERNAL] gpudesw: block-linear -> linear upload staging on the GPU (xbg_deswizzle.comp)
#include "xbg_spirv_quad.h"
#include "xbg_spirv_lone.h"
#include "xbg_spirv_gscull.h"
#include "xbg_spirv_warp.h"
#include "xbg_spirv_ldc.h"
#include "xbg_spirv_peep.h"   // [ETERNAL gpu-ports] DM_GFX_F2I_NOTRUNC / DM_GFX_NO_PSIZE (ported from DOOM 2016)
#include "xbg_spirv_temps.h"
#include "xbg_spirv_raster.h"
#include "xbg_spirv_gspass.h"
#include "xbg_spirv_poolidx.h"   // [ETERNAL] bindless residency: pool indices a draw can take
#include "../../nvn/nvn_cover.h"
extern "C" {
#include "../../tex/nvn_deswizzle.h"
// The HLE's write-protect dirty-page tracker over the guest memory pools (dm/gfx/nvn/nvn_dirty.c). Weak: hosts and tests
// without it simply do not get the cross-frame vertex/index cache.
__attribute__((weak)) int nvn_dirty_tracked(const void *addr,size_t len);
__attribute__((weak)) void nvn_dirty_protect(const void *addr,size_t len);
__attribute__((weak)) uint64_t nvn_dirty_now(void);
__attribute__((weak)) int nvn_dirty_since(const void *addr,size_t len,uint64_t stamp);
__attribute__((weak)) void nvn_dirty_slot_stats(int *live,int *used_slots,uint64_t *adds_total);
// DM_GFX_VT_ATOMIC: WriteTexels vs. partial re-upload exclusion (nvn_dirty.h); weak like the rest of the tracker.
__attribute__((weak)) int nvn_texel_sync_on(void);
__attribute__((weak)) void nvn_texel_lock(void);
__attribute__((weak)) void nvn_texel_unlock(void);
#ifdef DM_GAME_ETERNAL
// [ETERNAL] Virtual (sparse) memory pools (hle_nvn.c, nvnMemoryPoolMapVirtual; design from nxnative, MIT): by host address. Weak like the tracker.
__attribute__((weak)) int nvn_sparse_at(const void *a);
__attribute__((weak)) int nvn_pool_kind(const void *a);   // [ETERNAL snap-reasons] 1 virtual pool, 2 physical memfd pool (diagnostics for zc::miss_note)
__attribute__((weak)) uint64_t nvn_sparse_gen(void);
__attribute__((weak)) int nvn_sparse_since(const void *a,uint64_t n,uint64_t gen,uint64_t stamp);
__attribute__((weak)) void nvn_sparse_protect(const void *a,uint64_t n);
__attribute__((weak)) uint64_t nvn_sparse_refresh(const void *a,uint64_t n);
__attribute__((weak)) int nvn_sparse_alias(uint64_t lo,uint64_t hi);
// [ETERNAL] bindless-events (bindless::sync): the tracker's write-event ring and the sparse reverse map (nvn_dirty.c / hle_nvn.c). Weak like the rest.
struct nvn_dirty_ev{uintptr_t lo;size_t len;};
__attribute__((weak)) int nvn_dirty_event_read(uint64_t *cursor,nvn_dirty_ev *out,int max);
__attribute__((weak)) uint64_t nvn_dirty_event_head(void);
__attribute__((weak)) int nvn_dirty_event_safe(const void *addr,size_t len);
__attribute__((weak)) int nvn_sparse_phys_users(const void *p,uint64_t n,uint64_t (*out)[2],int cap);
__attribute__((weak)) int nvn_sparse_cov(const void *a,uint64_t n);
#endif
// 3D 画面加亮的曝光 k（宿主 dm/host/dm_bright.c）；弱：不链宿主的图形单测不加亮
// Exposure k of the 3D picture brightening (the host's dm/host/dm_bright.c); weak: graphics unit tests without the host do not brighten
__attribute__((weak)) float dm_bright_k(void);
}
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <sys/mman.h>
#include <sys/resource.h>
#include <signal.h>
#if defined(__ANDROID__)
#include <ucontext.h>
#endif
#include <cerrno>
#include <unistd.h>
#include <dlfcn.h>
#include <map>
#include <new>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <memory>
#include <mutex>
#include <sys/stat.h>
#include <string>
#include <vector>
#include <chrono>
#include <thread>
#include <functional>
#include <deque>
#include <condition_variable>
#include <set>
#include <dirent.h>
#include "xbg_deswizzle_plan.h"   // [ETERNAL] gpudesw: staging layout and per-level push constants (shared with tests/gpu_deswizzle_test.cpp)
extern "C" uint64_t mtl_addr_avail(uint64_t addr);
extern "C" void mtl_addr_near(uint64_t addr,uint64_t *lo,uint64_t *size);
extern "C" unsigned long long mtl_pool_gen(void);
extern "C" int mtl_pool_events(unsigned long long since,uint64_t *lo,uint64_t *hi,int cap,unsigned long long *now);   // [ETERNAL] nvn_vk.c: pool ranges behind the generations (since, now]; -1: more than cap or too old
extern "C" int mtl_addr_range(uint64_t addr,uint64_t len,uint64_t *lo,uint64_t *hi);
extern "C" int mtl_addr(uint64_t addr,uint64_t len,void **buf,uint64_t *off);   // nvn_vk.c: live GPU pools
extern "C" int mtl_pool_snapshot(uint64_t *lo,uint64_t *size,int cap,unsigned long long *gen);   // [ETERNAL] nvn_vk.c: sorted-snapshot source for DM_GFX_FAST_LOOKUPS
#include <unwind.h>
#include <dlfcn.h>
#ifdef DM_GAME_ETERNAL   // [ETERNAL] safety net: textures without host storage (beyond a virtual pool's host range) get no content checks
#define ETERNAL_TEX_STORAGE_OK(t) ((t)->mem && (t)->pool && (t)->off>=0 && uint64_t((t)->off)<=(t)->pool->size && (t)->L.size<=(t)->pool->size-uint64_t((t)->off))
#else
#define ETERNAL_TEX_STORAGE_OK(t) true
#endif
#include <algorithm>

// Flags of the NVN memory pool that holds a guest range (dm/gfx/nvn/hle_nvn.c), or -1. Weak: hosts without it keep every
// storage writeback.
extern "C" __attribute__((weak)) int nvn_pool_flags(const void *addr,size_t len);
// 真全屏界面下移（同 nvn_mtl.m 的 g_ui_rect_fn / ui_mat_patch；鸿蒙平台层登记，其他平台不登记 = 一切照旧）：屏幕比 16:9 窄时宿主把界面按 16:9
// 摆在画面底部（dm/host/dm_uiscreen.c），前端登记界面矩形的纵向位置与高（画面高的比例）；界面绘制（4 顶点、2 个属性、顶点 20 字节）的投影矩阵加纵向偏移、
// 剪裁跟着下移，盖满整个界面矩形的无贴图块（开面板压暗、转场黑幕）视口纵向放大到整个画面。
// True-fullscreen UI shift (as nvn_mtl.m g_ui_rect_fn / ui_mat_patch; registered by the HarmonyOS platform layer, nothing changes where nobody registers): on screens
// narrower than 16:9 the host lays the UI out at 16:9 at the bottom of the picture (dm/host/dm_uiscreen.c); the front end registers the UI rectangle's vertical position
// and height (fractions of the picture height). UI draws (4 vertices, 2 attributes, 20-byte vertices) get a vertical offset in the projection matrix and a shifted
// scissor; the untextured block covering the whole UI rectangle (panel dimming, transition curtain) gets its viewport scaled to the whole picture.
static void (*g_ui_rect_fn)(double *y,double *h);
static double g_ui_moff;static uint64_t g_ui_moff_addr;
extern "C" void xbg_set_ui_rect_fn(void (*fn)(double *y,double *h)){g_ui_rect_fn=fn;}
namespace {
xbg_game_config cfg{};
std::recursive_mutex mutex;
uint32_t deferred_live_profile=0;
// ---- Asynchronous translation (Claude, C076): the game thread queues submits/presents/resource updates;
// one graphics thread translates NVN -> Vulkan and owns the VkQueue, in order. Calls that need results
// (fence waits, readback, finish, command-memory allocation) drain the queue first. Like a real GPU,
// guest memory is read at execution; the game only reuses it after the fence (waits drain).
// files/gfx-sync-submit containing '1' restores synchronous translation.
bool gfx_async=false;std::atomic<uint64_t> gfx_enqueued{0},gfx_executed{0};std::atomic<int> gfx_presents_queued{0};
std::mutex gfx_job_mutex;std::condition_variable gfx_job_cv,gfx_idle_cv;std::deque<std::function<void()>> gfx_jobs;bool gfx_busy=false,gfx_stop=false;std::thread gfx_worker;std::thread::id gfx_worker_id;
void gfx_worker_loop(){
    gfx_worker_id=std::this_thread::get_id();
    pthread_setname_np(pthread_self(),"dm-gfx");
    // Graphics thread on performance cores (QoS USER_INTERACTIVE, as for the audio thread).
    {void *h=dlopen("libqos.so",RTLD_NOW);auto set=h?reinterpret_cast<int(*)(int)>(dlsym(h,"OH_QoS_SetThreadQoS")):nullptr;int r=set?set(5):-1;xbg_logf("NVN async graphics thread QoS=USER_INTERACTIVE rc=%d",r);}
    for(;;){std::function<void()> job;
        {std::unique_lock<std::mutex> l(gfx_job_mutex);gfx_job_cv.wait(l,[]{return gfx_stop||!gfx_jobs.empty();});if(gfx_jobs.empty())return;job=std::move(gfx_jobs.front());gfx_jobs.pop_front();gfx_busy=true;}
        job();
        {std::lock_guard<std::mutex> l(gfx_job_mutex);gfx_busy=false;}gfx_idle_cv.notify_all();
    }
}
void gfx_enqueue(std::function<void()> job){
    if(!gfx_async || std::this_thread::get_id()==gfx_worker_id){job();return;}
    {std::lock_guard<std::mutex> l(gfx_job_mutex);gfx_jobs.push_back(std::move(job));}gfx_job_cv.notify_one();
}
std::atomic<uint64_t> gfx_drain_calls{0},gfx_drain_ns{0},gfx_pace_ns{0},gfx_wait_calls{0};
void gfx_drain(){
    if(!gfx_async || std::this_thread::get_id()==gfx_worker_id)return;
    uint64_t t0=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());
    {std::unique_lock<std::mutex> l(gfx_job_mutex);gfx_idle_cv.wait(l,[]{return gfx_jobs.empty() && !gfx_busy;});}
    ++gfx_drain_calls;gfx_drain_ns+=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())-t0;
}
void gfx_async_stop(){if(!gfx_worker.joinable())return;{std::lock_guard<std::mutex> l(gfx_job_mutex);gfx_stop=true;}gfx_job_cv.notify_all();gfx_worker.join();gfx_stop=false;gfx_async=false;}
char error_text[1024]{};
bool initialized=false,failed=false;
VkBool32 sampler_mirror_clamp_enabled=VK_FALSE;
VkBool32 sampler_minmax_enabled=VK_FALSE;   // [DOOM] samplerFilterMinmax (VK_EXT_sampler_filter_minmax / 1.2) actually enabled on the device
// Formatless storage access per format needs VK_KHR_format_feature_flags2 (core in Vulkan 1.3). Without it (Vulkan 1.1 drivers
// such as Adreno 730 512.615) the spec's "Formats Without Shader Storage Format" rule applies: the shaderStorageImage{Read,Write}
// WithoutFormat features cover exactly these formats, where the format also supports VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT.
bool format_feature_flags2=false;
// NVN DEPTH16 (0x32) is stored as X8_D24 when the driver cannot linearly filter D16_UNORM but can filter X8_D24: the game samples
// shadow maps with linear depth comparison, and Adreno 730 512.615 reports no SAMPLED_IMAGE_FILTER_LINEAR for D16_UNORM (or
// D32_SFLOAT). Transfers convert 16 <-> 24-bit depth with exact rounding; constant depth bias is rescaled to the finer depth unit.
bool depth16_as_d24=false;
uint32_t d16_to_d24(uint32_t k){return uint32_t((uint64_t(k)*2*16777215u+65535u)/(2*65535u));}
uint32_t d24_to_d16(uint32_t v){return uint32_t((uint64_t(v&0xffffffu)*2*65535u+16777215u)/(2*16777215u));}
bool storage_without_format_listed(VkFormat f){
    switch(f){
    case VK_FORMAT_R8G8B8A8_UNORM:case VK_FORMAT_R8G8B8A8_SNORM:case VK_FORMAT_R8G8B8A8_UINT:case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R32_UINT:case VK_FORMAT_R32_SINT:case VK_FORMAT_R32_SFLOAT:case VK_FORMAT_R32G32_UINT:case VK_FORMAT_R32G32_SINT:
    case VK_FORMAT_R32G32_SFLOAT:case VK_FORMAT_R32G32B32A32_UINT:case VK_FORMAT_R32G32B32A32_SINT:case VK_FORMAT_R32G32B32A32_SFLOAT:
    case VK_FORMAT_R16G16B16A16_UINT:case VK_FORMAT_R16G16B16A16_SINT:case VK_FORMAT_R16G16B16A16_SFLOAT:case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32:case VK_FORMAT_R16_SFLOAT:case VK_FORMAT_R16G16B16A16_UNORM:case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_R16G16_UNORM:case VK_FORMAT_R8G8_UNORM:case VK_FORMAT_R16_UNORM:case VK_FORMAT_R8_UNORM:case VK_FORMAT_R16G16B16A16_SNORM:
    case VK_FORMAT_R16G16_SNORM:case VK_FORMAT_R8G8_SNORM:case VK_FORMAT_R16_SNORM:case VK_FORMAT_R8_SNORM:case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R16_SINT:case VK_FORMAT_R8_SINT:case VK_FORMAT_A2B10G10R10_UINT_PACK32:case VK_FORMAT_R16G16_UINT:
    case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R16_UINT:case VK_FORMAT_R8_UINT:return true;
    default:return false;
    }
}
uint64_t last_attachment_trace=UINT64_MAX;
bool capture_details_enabled(){
    static const bool enabled=[](){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');if(cut!=std::string::npos)dir.resize(cut);
        FILE *f=fopen((dir+"/gfx-capture-details").c_str(),"rb");if(!f)return false;fclose(f);return true;}();return enabled;
}
struct CaptureRange {
    bool enabled=false;uint32_t binding=0,base_layer=0,layers=0,base_mip=0,mips=0;uint64_t serial=0;
    bool matches(uint32_t b,uint64_t s)const{return enabled && binding==b && (!serial || serial==s);}
};
bool capture_range_parse(const char *selector,uint32_t layer,uint32_t layers,uint32_t mip,uint32_t mips,CaptureRange &out){
    out=CaptureRange{};if(!selector || !*selector || !layers || !mips || layers>64 || mips>64 || uint64_t(layers)*mips>64 || layer>1048576 || mip>31)return false;
    const char *p=selector;uint64_t binding=0,serial=0;
    while(*p>='0' && *p<='9'){binding=binding*10+unsigned(*p++-'0');if(binding>4095)return false;}
    if(p==selector)return false;
    if(*p=='@'){const char *start=++p;while(*p>='0' && *p<='9'){unsigned digit=unsigned(*p++-'0');if(serial>(UINT64_MAX-digit)/10)return false;serial=serial*10+digit;}if(p==start || !serial)return false;}
    if(*p)return false;
    out={true,uint32_t(binding),layer,layers,mip,mips,serial};return true;
}
struct Capture {
    std::string directory;FILE *trace=nullptr;uint64_t frame=0,bytes=0;
    unsigned events=0,skip=0,seen=0,maxev=16;bool active=false;
    std::string match;bool matched=false;   // optional shader-key prefix: capture starts at the (skip+1)-th draw using it
    CaptureRange range; // optional diagnostic input subrange; the actual descriptor view is unchanged
    ~Capture(){if(trace)fclose(trace);}
} capture;
uint64_t capture_limit=64ull*1024*1024;   // in-game capture: third number of gfx-capture-now (MiB) overrides it
// [ETERNAL] Indirect-draw / culling trace (diagnostic): dm/gfx-indlog-now holding a line budget arms it (checked with
// gfx-capture-now). In replay order it logs presents, dispatches, buffer copies, small uniform updates, draws with a geometry
// shader (the culling pre-pass: object slot from the GS uniform, its argument record) or 4+ colour targets, and every indirect
// draw (argument address, slot, words; path cpu = read after synchronizing, gpu = guest words before the GPU result lands).
// The lines go to dm/indlog.txt (logcat drops lines at this rate).
// Second number in the trigger file: a mask of the line kinds (1 draws, 2 indirect, 4 dispatches, 8 copies, 16 uniform updates,
// 32 GPU argument read-backs), default 0x2f (no uniform updates: thousands a frame in a level).
unsigned indlog_left=0,indlog_mask=0x2f;FILE *indlog_fp=nullptr;
void indlog_printf(const char *format,...){
    if(!indlog_fp){indlog_left=0;return;}va_list args;va_start(args,format);vfprintf(indlog_fp,format,args);va_end(args);fputc('\n',indlog_fp);
    if(!--indlog_left){fclose(indlog_fp);indlog_fp=nullptr;xbg_logf("NVN IND done");}
}
#define INDLOG(...) do{if(indlog_left)indlog_printf(__VA_ARGS__);}while(0)
#define INDLOGK(k,...) do{if(indlog_left && (indlog_mask&(k)))indlog_printf(__VA_ARGS__);}while(0)
void capture_log(const char *format,...){
    if(!capture.trace)return;va_list args;va_start(args,format);vfprintf(capture.trace,format,args);va_end(args);fputc('\n',capture.trace);fflush(capture.trace);
}
bool capture_begin(const char *kind,uint64_t present,const char *vs=nullptr,const char *ps=nullptr){
    capture.active=false;if(!capture.trace || !(capture.frame==present+1 || capture.frame==UINT64_MAX))return false;
    if(!capture.match.empty() && !capture.matched){
        auto hit=[](const char *k){return k && !std::strncmp(k,capture.match.c_str(),capture.match.size());};
        if(!hit(vs) && !hit(ps))return false;if(capture.seen++<capture.skip)return false;capture.matched=true;
    } else if(capture.match.empty() && capture.seen++<capture.skip)return false;
    if(capture.frame==UINT64_MAX)capture.frame=present+1; // resolve the trigger wildcard only after prefix/skip matched
    capture.active=capture.events<capture.maxev;
    if(capture.active){++capture.events;capture_log("EVENT frame=%llu event=%u kind=%s",(unsigned long long)capture.frame,capture.events,kind);}
    return capture.active;
}
void capture_data(const char *label,const void *data,size_t bytes){
    if(!capture.active || !bytes)return;
    if(bytes>capture_limit-capture.bytes){capture_log("SKIP label=%s bytes=%zu reason=budget",label,bytes);return;}
    char leaf[256];snprintf(leaf,sizeof(leaf),"f%llu-e%u-%s.bin",(unsigned long long)capture.frame,capture.events,label);
    std::string path=capture.directory+"/"+leaf;FILE *file=fopen(path.c_str(),"wb");
    if(!file){capture_log("IO_ERROR file=%s",leaf);return;}
    size_t written=fwrite(data,1,bytes,file);int closed=fclose(file);capture.bytes+=written;
    capture_log("FILE name=%s bytes=%zu requested=%zu closed=%d",leaf,written,bytes,closed);
}
void capture_complete(uint64_t present,uint64_t serial,VkImage presented){
    if(!capture.trace || present!=capture.frame)return;
    capture_log("END frame=%llu events=%u bytes=%llu presentedSerial=%llu image=%p",(unsigned long long)capture.frame,capture.events,(unsigned long long)capture.bytes,(unsigned long long)serial,(void*)presented);
    fclose(capture.trace);capture.trace=nullptr;capture.active=false;
    xbg_logf("NVN one-frame capture complete frame=%llu events=%u bytes=%llu",(unsigned long long)capture.frame,capture.events,(unsigned long long)capture.bytes);
}
// Diagnostic reads must remain available after runtime's fatal callback performs
// a nonlocal exit with the backend mutex held. Counters do not own GPU state.
struct Stats {
    std::atomic<uint64_t> submissions{0},draws{0},dispatches{0},presents{0},shader_loads{0};
    void reset(){submissions=0;draws=0;dispatches=0;presents=0;shader_loads=0;}
} stats;

// All access is under the existing recursive gfx mutex. No resource ownership.
XbgProvenance provenance;
FILE *provenance_file=nullptr;
void provenance_close(const char *reason){
    if(!provenance_file){provenance.armed=false;return;}
    FILE *f=provenance_file;provenance_file=nullptr;provenance.armed=false;
    char tail[128];int n=snprintf(tail,sizeof(tail),"STOP reason=%s events=%u draws=%u\n",reason,provenance.events,provenance.draws);
    bool bad=n<0||size_t(n)>=sizeof(tail);
    if(!bad)bad=fwrite(tail,1,size_t(n),f)!=size_t(n);
    if(fflush(f))bad=true;if(fclose(f))bad=true;
    xbg_logf("NVN PROVENANCE_CLOSE reason=%s io=%s",reason,bad?"FAIL":"OK");
}
void provenance_log(const char *format,...){
    if(!provenance_file || !provenance.window(stats.presents.load()))return;
    char line[2048];va_list a;va_start(a,format);int n=vsnprintf(line,sizeof(line)-1,format,a);va_end(a);
    if(n<0||size_t(n)>=sizeof(line)-1){provenance_close("FORMAT");return;}
    line[n++]='\n';if(!provenance.accept(unsigned(n))){provenance_close("LIMIT");return;}
    if(fwrite(line,1,size_t(n),provenance_file)!=size_t(n)||fflush(provenance_file))provenance_close("IO_FAIL");
}
void provenance_draw(){
    if(!provenance_file || !provenance.window(stats.presents.load()))return;
    if(!provenance.draw()){provenance_close("DRAW_LIMIT");return;}
    provenance_log("DRAW ordinal=%u frame=%llu submit=%llu",provenance.draws,(unsigned long long)provenance.target,(unsigned long long)stats.submissions.load());
}

uint64_t timing_clock(){return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
XbgCpuTiming timing(timing_clock);
thread_local XbgCpuTiming *timing_current=nullptr;
uint64_t timing_first=0,timing_last=0,timing_start_ns=0;
xbg_game_stats timing_before{};
bool timing_active=false;
// thread_local reads in a dlopen'ed libdm.so go through the dynamic TLS resolver: every CPU_SCOPE, perf_clock() and detail
// root paid one on every call, about 0.6% of the D2R camp's game thread in the resolver alone. timing_any counts the
// TimingRoots that set a timer on any thread; while it is 0 every timing_current is null, so the hot paths skip the
// thread_local. A/B target tlsgate reads it every time (tls_gate false). img_fast: get_image's inline front path (A/B
// target imgfast). Both are refreshed once a frame.
std::atomic<int> timing_any{0};bool tls_gate=true,img_fast=true;
// Color images are created without MUTABLE_FORMAT, which on Adreno keeps UBWC compression for render targets (Redmi K50 Ultra
// camp: GPU 42 -> 36 ms, 21.2 -> 23.8 fps). A view in a different format upgrades the image in place (upgrade_mutable), as
// nvn_mtl.m tex_upgrade_pfv does for Metal's lossless compression. Marker gfx-mutable-images = '1' creates every color
// image mutable, as before.
// Sample BC textures in their own formats where the device can (marker gfx-native-bc = 1 / 0, else DM_GFX_NATIVE_BC, which
// the Android app sets to 1). Otherwise they are decoded on upload to RGBA8 / R16 / RG16 / RGBA16F (bcdec): 4-8x the bytes
// in memory and in every texture fetch. Adreno 730 samples all of BC1-7. Exception kept: the iOS ASTC pack copies ASTC
// blocks into the game's BC arrays, which needs a decoded destination.
bool native_bc=false;uint64_t native_bc_images=0,decoded_bc_images=0;int64_t image_bytes_live=0,bc_image_bytes_live=0,bc_data_bytes_live=0;   // live image memory (driver sizes) and BC payload
bool no_mutable_images=true;uint64_t mutable_upgrades=0;unsigned mutable_test=0; // mutable_test (marker gfx-mutable-test = N): force the upgrade on every Nth color image when first sampled (test)
struct Image;void upgrade_mutable(Image &im,VkFormat want=VK_FORMAT_UNDEFINED);
extern "C" int dm_vk_format_list __attribute__((weak));
extern "C" int dm_vk_descriptor_indexing __attribute__((weak));   // [ETERNAL] vulkan_present.cpp: VK_EXT_descriptor_indexing enabled (partially bound + sampled-image update-after-bind)
extern "C" int dm_vk_cond_render __attribute__((weak));   // [ETERNAL gpu-sync] vulkan_present.cpp: VK_EXT_conditional_rendering enabled (only with DM_GFX_COND_RENDER=1)
bool perf_timing=true; // always-on wall-time breakdown for NVN PERF (exclusive deltas)
// Every scope reads the clock twice (~85k reads per D2R camp frame; ~105 ns each through the vDSO on Adreno 730
// phones, ~19% of the render thread when every frame was timed, still ~4% at one frame in 8). Time one frame in
// perf_sample (marker gfx-perf-sample = N; 1 = every frame, 0 = off; else DM_GFX_PERF_SAMPLE, else 32): 32 leaves about
// two timed frames per 60-frame window. Parts and descriptor lines are averaged over the timed frames. A timed frame still
// took ~4 ms more of the render thread in the D2R camp on the Redmi K50 Ultra and so missed its vsync: one visible hitch
// every 32 frames. The Android app turns it off (DM_GFX_PERF_SAMPLE=0); measurement runs set the marker.
unsigned perf_sample=32;bool perf_frame_timed=true;uint64_t perf_timed_frames=0;
XbgCpuTiming::Counter perf_timing_before[XbgCpuTiming::Count];uint64_t timing_gen=0;   // [ETERNAL] bumped when `timing` is recreated: the PERF parts baselines go with it
bool descriptor_detail=false;
XbgDescriptorTiming descriptor_timing;
thread_local XbgCpuTiming::Scope *descriptor_root=nullptr;
struct DescriptorRoot {
    bool on=descriptor_detail || !tls_gate;XbgCpuTiming::Scope *previous=nullptr;
    DescriptorRoot(XbgCpuTiming::Scope *scope){if(on){previous=descriptor_root;descriptor_root=descriptor_detail?scope:nullptr;}}
    ~DescriptorRoot(){if(on)descriptor_root=previous;}
};
#define DESC_SCOPE(kind) XbgDescriptorTiming::Scope descriptor_scope(descriptor_detail?&descriptor_timing:nullptr,(descriptor_detail || !tls_gate)?descriptor_root:nullptr,XbgDescriptorTiming::kind)
#define DESC_CALL(kind, expr) [&](){DESC_SCOPE(kind);return (expr);}()

bool draw_detail=false;
XbgDrawTiming draw_timing;
thread_local XbgCpuTiming::Scope *draw_root=nullptr;
struct DrawRoot {
    bool on=draw_detail || !tls_gate;XbgCpuTiming::Scope *previous=nullptr;
    DrawRoot(XbgCpuTiming::Scope *scope){if(on){previous=draw_root;draw_root=draw_detail?scope:nullptr;}}
    ~DrawRoot(){if(on)draw_root=previous;}
};
// [perf4, from DOOM 2016 port] inclusive wall time of draw() sections between DRAW_MARK(k) checkpoints (k-1 = section ending at mark k; mark 0 starts
// a draw). Only while the live draw profile runs; printed as NVN DRAW_TIMING section=... (includes nested descriptor/pass time).
uint64_t draw_sec_ns[9]={},draw_sec_calls[9]={},draw_sec_t=0;
#define DRAW_MARK(k) do{if(draw_detail){const uint64_t now_=timing_clock();if((k)>0 && draw_sec_t){draw_sec_ns[(k)-1]+=now_-draw_sec_t;++draw_sec_calls[(k)-1];}draw_sec_t=now_;}}while(0)
#define DRAW_SCOPE(kind) XbgDrawTiming::Scope draw_scope(draw_detail?&draw_timing:nullptr,(draw_detail || !tls_gate)?draw_root:nullptr,XbgDrawTiming::kind)
bool live_profile_used=false;
struct PipelineCounts {uint64_t hits=0,misses=0,evictions=0,bypass=0;} pipeline_counts,pipeline_before;
void report_pipeline_cache();
struct TimingRoot {
    XbgCpuTiming *previous=timing_current;bool counted=false;
    TimingRoot(){timing_current=(timing_active||(perf_timing&&perf_frame_timed))?&timing:nullptr;if(timing_current){++timing_any;counted=true;}}
    ~TimingRoot(){timing_current=previous;if(counted)--timing_any;}
};
inline XbgCpuTiming *timing_now(){return (!tls_gate || timing_any.load(std::memory_order_relaxed))?timing_current:nullptr;}
#define CPU_SCOPE(kind) XbgCpuTiming::Scope cpu_scope(timing_now(),XbgCpuTiming::kind)
// Hot-path sub-timers: free on untimed frames.
inline uint64_t perf_clock(){return timing_now()?timing_clock():0;}
void timing_start(){
    timing_active=true;timing_start_ns=timing_clock();pipeline_before=pipeline_counts;
    timing_before={stats.submissions.load(),stats.draws.load(),stats.dispatches.load(),stats.presents.load(),stats.shader_loads.load()};
}
void descriptor_report();
void draw_report();
void timing_report(const char *reason){
    if(!timing_active)return;
    uint64_t elapsed=timing_clock()-timing_start_ns;timing_active=false;timing_first=0;
    uint64_t measured=0;for(const auto &c:timing.counters)measured+=c.exclusive_ns;
    xbg_logf("NVN CPU_TIMING v=1 reason=%s first=%llu last=%llu frames=%llu wall_ns=%llu measured_ns=%llu uncovered_ns=%llu draws=%llu dispatches=%llu submissions=%llu shaders=%llu",reason,
        (unsigned long long)(timing_before.presents+1),(unsigned long long)stats.presents.load(),(unsigned long long)(stats.presents-timing_before.presents),
        (unsigned long long)elapsed,(unsigned long long)measured,(unsigned long long)(elapsed>=measured?elapsed-measured:0),
        (unsigned long long)(stats.draws-timing_before.draws),(unsigned long long)(stats.dispatches-timing_before.dispatches),
        (unsigned long long)(stats.submissions-timing_before.submissions),(unsigned long long)(stats.shader_loads-timing_before.shader_loads));
    report_pipeline_cache();
    static const char *names[]={"other","draw","dispatch","descriptor","pass","buffer","pipeline","submit","fence","present","cleanup","hash","image","log","program","cpuwrite","snapshot"};
    for(unsigned i=0;i<XbgCpuTiming::Count;i++){const auto &c=timing.counters[i];xbg_logf("NVN CPU_TIMING part=%s calls=%llu exclusive_ns=%llu inclusive_ns=%llu max_ns=%llu",names[i],(unsigned long long)c.calls,(unsigned long long)c.exclusive_ns,(unsigned long long)c.inclusive_ns,(unsigned long long)c.max_ns);}
    descriptor_report();
    draw_report();
}
void descriptor_report(){
    if(!descriptor_detail)return;
    const uint64_t total=timing.counters[XbgCpuTiming::Descriptor].exclusive_ns;
    const uint64_t tagged=descriptor_timing.sum();
    xbg_logf("NVN DESC_TIMING v=2 first=%llu last=%llu descriptor_ns=%llu tagged_ns=%llu remaining_ns=%llu coverage=%s clock_reads=%llu",(unsigned long long)(timing_before.presents+1),(unsigned long long)stats.presents.load(),(unsigned long long)total,(unsigned long long)tagged,(unsigned long long)(tagged<=total?total-tagged:0),tagged<=total && !descriptor_timing.invalid && !descriptor_timing.top?"OK":"INVALID",(unsigned long long)descriptor_timing.reads);
    const char *names[]={"setup","buffer_bind","image_lookup","image_transition","image_view","sampler_bind","element_rest"};
    for(unsigned i=0;i<XbgDescriptorTiming::Count;++i)xbg_logf("NVN DESC_TIMING part=%s calls=%llu exclusive_ns=%llu",names[i],(unsigned long long)descriptor_timing.counters[i].calls,(unsigned long long)descriptor_timing.counters[i].ns);
    xbg_logf("NVN DESC_TIMING part=remaining calls=0 exclusive_ns=%llu",(unsigned long long)(tagged<=total?total-tagged:0));
}
void draw_report(){
    if(!draw_detail)return;
    const uint64_t total=timing.counters[XbgCpuTiming::Draw].exclusive_ns;
    const uint64_t tagged=draw_timing.finish(total);
    const uint64_t remaining=tagged<=total?total-tagged:0;
    xbg_logf("NVN DRAW_TIMING v=1 first=%llu last=%llu draw_ns=%llu tagged_ns=%llu remaining_ns=%llu coverage=%s clock_reads=%llu flags=%u",(unsigned long long)(timing_before.presents+1),(unsigned long long)stats.presents.load(),(unsigned long long)total,(unsigned long long)tagged,(unsigned long long)remaining,draw_timing.flags?"INVALID":"OK",(unsigned long long)draw_timing.reads,draw_timing.flags);
    const char *names[]={"writeback","vertex_prepare"};
    for(unsigned i=0;i<XbgDrawTiming::Count;++i)xbg_logf("NVN DRAW_TIMING part=%s calls=%llu exclusive_ns=%llu",names[i],(unsigned long long)draw_timing.counters[i].calls,(unsigned long long)draw_timing.counters[i].ns);
    xbg_logf("NVN DRAW_TIMING part=remaining calls=0 exclusive_ns=%llu",(unsigned long long)remaining);
    {const char *sec[8]={"prolog(gs,preflight,stages,ui)","commands+descriptors+create_pass","state_build(vertex_attrs,raster,blend)","pipeline_lookup","vertex_index_prepare","occlusion_query+binds+vkCmdDraw","post_draw(storage_marks,lazy_barrier)","writeback"};
     for(unsigned i=0;i<8;i++)if(draw_sec_calls[i])xbg_logf("NVN DRAW_TIMING section=%s calls=%llu inclusive_ns=%llu ns_per_call=%.0f",sec[i],(unsigned long long)draw_sec_calls[i],(unsigned long long)draw_sec_ns[i],double(draw_sec_ns[i])/double(draw_sec_calls[i]));}
    xbg_logf("NVN DRAW_TIMING counters storage_ranges=%llu images_visited=%llu writeback_bytes=%llu index_expand_calls=%llu index_expand_bytes=%llu",(unsigned long long)draw_timing.storage_ranges,(unsigned long long)draw_timing.images_visited,(unsigned long long)draw_timing.writeback_bytes,(unsigned long long)draw_timing.index_expand_calls,(unsigned long long)draw_timing.index_expand_bytes);
}
void timing_boundary(){
    if(timing_active){if(stats.presents>=timing_last)timing_report("frames");else if(timing_clock()-timing_start_ns>=60000000000ull)timing_report("60s-next-present");}
    else if(timing_first && stats.presents+1==timing_first)timing_start();
}
// 最近一个统计窗的每帧 GPU / 翻译 CPU 毫秒（宿主 hle_oe.c 的 GPU 时间 3D 比例控制器、hle_nvn.c 的自适应出图档读）| per-frame GPU / translation CPU ms of the last
std::atomic<double> perf_gpu_ms{-1},perf_cpu_ms{-1};
extern "C" double xbg_recent_gpu_ms(void){return perf_gpu_ms.load();}
extern "C" double xbg_recent_cpu_ms(void){return perf_cpu_ms.load();}
bool sync_mode=false; // diagnostic: marker files/gfx-sync-mode resolves all GPU results at each submit end
std::atomic<uint64_t> completed{0};uint64_t submitted=0; // guest fence values: submitted xbg_submit calls / GPU-complete ones (see Slot::covers)
// 完成通知（鸿蒙缺省开，DM_GFX_COMPLETION_WAIT=0/1 改）：游戏线程等 fence 时，目标批次一完成就从发布点被唤醒返回，不必排在后续提交后面等引擎锁。
// 关着时发布点与原来一样直接写 completed。
// Completion notification (on by default on HarmonyOS; DM_GFX_COMPLETION_WAIT=0/1 overrides): a game thread waiting on a fence is woken at the publish point as soon as its
// batch completes, instead of queueing for the engine lock behind later submits. Off, the publish point writes completed directly, as before.
// ifdef __OHOS__
#ifdef __OHOS__
constexpr bool completion_wait_default=true;
#else
constexpr bool completion_wait_default=false;
#endif
bool completion_wait_enabled=completion_wait_default;
// 栅栏等待是否持引擎锁（旧路径）：鸿蒙缺省不持，标记 gfx-legacy-waitall = 1 退回
// ifdef __OHOS__
#if defined(__OHOS__) || defined(DM_GAME_DOOM)   // [DOOM] the game polls an older fence every frame; the locked wait-all path serialized it (~35 ms a frame)
bool legacy_waitall=false;
#else
bool legacy_waitall=true;
#endif
xbg_completion::Completion completion_wait(completed);
void publish_completed(uint64_t value){
    // 只在原写回完成点发布；关着时不取 completion 小锁，开关仅初始化时读取。
    // Publish only at the original writeback-complete points; off, the small lock is never taken; the mode is fixed at initialization.
    if(completion_wait_enabled)completion_wait.publish(value);else completed=value;
}
VkCommandPool command_pool{};
VkPipelineCache pipeline_cache{};
VkPhysicalDeviceProperties properties{};
VkPhysicalDeviceMemoryProperties memories{};
uint32_t timestamp_bits=0;
VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
void need(bool condition,const char *text) { if (!condition) xbg_fatalf("%s",text); }
void check(VkResult r,const char *call) { if(r!=VK_SUCCESS) xbg_fatalf("%s failed: %d",call,int(r)); }
#define VK(call) check((call),#call)
uint32_t memory_type(uint32_t bits,VkMemoryPropertyFlags flags) {
    for(uint32_t i=0;i<memories.memoryTypeCount;i++)
        if((bits&(1u<<i)) && (memories.memoryTypes[i].propertyFlags&flags)==flags) return i;
    xbg_fatalf("No Vulkan memory type for flags %#x",flags);
}
// ---------------------------------------------------------------------------
// Deferred submission. All GPU work of a guest submission is recorded into one
// command buffer (per frame slot) instead of submit+wait per operation. Every
// operation still starts with a full memory barrier, so GPU-side ordering and
// visibility match the former one-submit-per-operation model. The CPU waits
// only where it needs GPU results (storage writeback, readback, queries).
// Guest memory read by the GPU (uniform/storage/vertex/index data, uploads) is
// snapshotted into host arenas at record time, exactly as before.
// ---------------------------------------------------------------------------
uint32_t find_memory(uint32_t bits,VkMemoryPropertyFlags required,VkMemoryPropertyFlags preferred){
    for(uint32_t i=0;i<memories.memoryTypeCount;i++)
        if((bits&(1u<<i)) && (memories.memoryTypes[i].propertyFlags&(required|preferred))==(required|preferred)) return i;
    return memory_type(bits,required);
}
std::map<VkFormat,VkFormatProperties> format_property_cache;
// Core formats (< 256) answer from a flat table: format_properties is asked for every vertex attribute of every draw.
VkFormatProperties format_flat[256];bool format_flat_known[256];
const VkFormatProperties &format_properties(VkFormat f){
    if(uint32_t(f)<256){if(!format_flat_known[f]){vkGetPhysicalDeviceFormatProperties(cfg.physical,f,&format_flat[f]);format_flat_known[f]=true;}return format_flat[f];}
    auto it=format_property_cache.find(f);if(it!=format_property_cache.end())return it->second;
    VkFormatProperties p{};vkGetPhysicalDeviceFormatProperties(cfg.physical,f,&p);return format_property_cache.emplace(f,p).first->second;
}
struct ArenaChunk{VkBuffer buffer{};VkDeviceMemory memory{};uint8_t *mapped{};VkDeviceSize size=0,used=0;bool coherent=true;};
constexpr VkBufferUsageFlags arena_usage=VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT|VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_INDEX_BUFFER_BIT|VK_BUFFER_USAGE_VERTEX_BUFFER_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
constexpr VkDeviceSize arena_chunk_bytes=32ull*1024*1024;
constexpr VkDeviceSize arena_flush_bytes=96ull*1024*1024;
VkDeviceSize arena_alignment=256;
struct Buffer {
    // A view into an arena chunk. Arena memory lives until the owning frame slot
    // is retired after its fence, so no per-buffer destruction is needed.
    VkBuffer buffer{}; VkDeviceMemory memory{}; VkDeviceSize offset=0; size_t size{}; void *mapped{}; bool coherent=true;
    void flush(){if(coherent)return;VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};r.memory=memory;r.size=VK_WHOLE_SIZE;VK(vkFlushMappedMemoryRanges(cfg.device,1,&r));}
    void invalidate(){if(coherent)return;VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};r.memory=memory;r.size=VK_WHOLE_SIZE;VK(vkInvalidateMappedMemoryRanges(cfg.device,1,&r));}
};
struct Arena {
    std::vector<ArenaChunk> chunks;size_t current=0;bool cached=false;VkDeviceSize used_total=0,peak=0;
    ArenaChunk make(VkDeviceSize bytes){
        CPU_SCOPE(Buffer);ArenaChunk c;c.size=bytes;
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};ci.size=bytes;ci.usage=arena_usage;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VK(vkCreateBuffer(cfg.device,&ci,nullptr,&c.buffer));
        VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,c.buffer,&r);
        uint32_t type=cached?find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT):find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if(cached && !(memories.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_CACHED_BIT))type=find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
        // [perf5, from DOOM 2016 port] DM_GFX_ARENA_UNCACHED=1 (default 0): the per-draw arenas (uniform snapshots, vertex/index streams, staging) on a
        // HOST_VISIBLE|COHERENT type *without* HOST_CACHED when the buffer allows one. On the Mi 14 Ultra the first coherent type
        // is 6 = 0xf (cached): the GPU reads those pages IO-coherently (snooping the CPU caches) for every UBO/vertex fetch.
        if(!cached){static int unc=-1;if(unc<0){const char *e=getenv("DM_GFX_ARENA_UNCACHED");unc=e?atoi(e):0;xbg_logf("NVN DM_GFX_ARENA_UNCACHED=%d buffer memory bits=%#x",unc,r.memoryTypeBits);}
            if(unc)for(uint32_t i=0;i<memories.memoryTypeCount;i++){const VkMemoryPropertyFlags f=memories.memoryTypes[i].propertyFlags;
                if((r.memoryTypeBits>>i&1) && (f&(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))==(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) && !(f&VK_MEMORY_PROPERTY_HOST_CACHED_BIT)){type=i;break;}}}
        c.coherent=(memories.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;
        {static int logged[2];if(!logged[cached]++)xbg_logf("NVN arena chunk cached=%d memoryType=%u flags=%#x heap=%u",int(cached),type,unsigned(memories.memoryTypes[type].propertyFlags),memories.memoryTypes[type].heapIndex);}
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=type;
        VK(vkAllocateMemory(cfg.device,&ai,nullptr,&c.memory));VK(vkBindBufferMemory(cfg.device,c.buffer,c.memory,0));
        void *p=nullptr;VK(vkMapMemory(cfg.device,c.memory,0,VK_WHOLE_SIZE,0,&p));c.mapped=static_cast<uint8_t*>(p);return c;
    }
    Buffer alloc(size_t n){
        need(n && n<=256ull*1024*1024,"Invalid or excessive buffer size");
        for(size_t i=current;;++i){
            if(i==chunks.size())chunks.push_back(make(std::max<VkDeviceSize>(arena_chunk_bytes,(n+arena_alignment-1)&~(arena_alignment-1))));
            ArenaChunk &c=chunks[i];VkDeviceSize at=(c.used+arena_alignment-1)&~(arena_alignment-1);
            if(at+n>c.size)continue;
            current=i; // leftovers in skipped chunks are abandoned until reset
            c.used=at+n;used_total+=n;peak=std::max(peak,used_total);
            Buffer b;b.buffer=c.buffer;b.memory=c.memory;b.offset=at;b.size=n;b.mapped=c.mapped+at;b.coherent=c.coherent;return b;
        }
    }
    // reset() keeps all memory mapped (a synchronous reader may still copy out
    // of it); trim() releases oversized/extra chunks before the next recording.
    size_t keep_chunks=3;
    void reset(){for(auto &c:chunks)c.used=0;current=0;used_total=0;}
    void trim(){
        size_t kept=0;std::vector<ArenaChunk> keep;
        for(auto &c:chunks){if(c.size==arena_chunk_bytes && kept<std::max<size_t>(keep_chunks,6)){keep.push_back(c);++kept;}else destroy(c);}   // [DOOM] keep what a frame uses (~100 MB): allocate/free per frame cost kgsl ioctls
        chunks.swap(keep);current=0;
    }
    static void destroy(ArenaChunk &c){if(c.mapped)vkUnmapMemory(cfg.device,c.memory);if(c.buffer)vkDestroyBuffer(cfg.device,c.buffer,nullptr);if(c.memory)vkFreeMemory(cfg.device,c.memory,nullptr);c=ArenaChunk{};}
    void release(){for(auto &c:chunks)destroy(c);chunks.clear();current=0;used_total=0;}
};
// Deferred destruction until the GPU finished the slot that referenced objects.
struct Retire {
    std::vector<std::function<void()>> handles;std::vector<std::shared_ptr<void>> objects;
    void run(){for(auto &h:handles)h();handles.clear();objects.clear();}
};
// Deferred GPU->CPU results. Storage writebacks and counter reports are
// resolved at the end of each guest submission (when the guest may observe
// completion) or earlier if anything touches the affected guest memory.
struct EpochQuery {const void *slot;VkQueryPool pool;uint32_t index;uint64_t value;bool known;};
// Occlusion counters accumulate from the last reset; the game may never reset, so queries are kept
// incrementally: known prefix and folded prefix sum advance once, consumed entries are dropped (C103).
struct EpochState{std::deque<EpochQuery> q;uint64_t base=0,known_upto=0,summed_upto=0,sum=0;uint64_t size()const{return base+q.size();}
    void advance_known(){while(known_upto<size() && q[known_upto-base].known)++known_upto;}
    uint64_t prefix(uint64_t count){while(summed_upto<count && summed_upto<size()){sum+=q[summed_upto-base].value;++summed_upto;}return sum;}
    void trim(){while(base<summed_upto && !q.empty()){q.pop_front();++base;}}};
uint64_t counter_epoch=0;std::map<uint64_t,EpochState> epochs;
struct PendingReport {uint64_t addr,type,epoch;size_t count;const void *slot;VkQueryPool ts;uint32_t ts_index;uint64_t ts_value;bool ts_known;};
std::vector<PendingReport> pending_reports;
// [ETERNAL gpu-sync] render-thread counters logged with NVN PERF: draws made between a SetRenderEnable* condition and its end (condr), dispatches
// that ran without their own full barriers / COMPUTE->HOST barrier (DM_GFX_DISPATCH_LAZY)
uint64_t cond_ops=0,cond_draws=0,cond_draws_total=0,cond_skipped=0,cond_gpu=0,cond_stale=0,cond_left_open=0,disp_lazy=0,disp_lazy_chain=0,disp_host_gated=0;
bool cs_unbarriered=false;   // a DM_GFX_DISPATCH_LAZY=2 dispatch left its writeback without a barrier (cleared where an in-place chain barriers it; may be stale-true, which only costs one extra barrier)
namespace condr{extern int mode;}int dispatch_lazy_mode();
// Command-buffer SignalEvent (4 per frame in D2R) completes when the GPU reaches it. Completing all work at the signal stalls
// the CPU on the GPU at every signal; marker file gfx-defer-events = '1' instead submits the work so far without waiting and
// publishes the value when that submission's slot retires (as the Metal backend writes it from a completion handler).
// '2' does not submit at the signal: the value waits in the slot being recorded and is published when that slot retires,
// so a frame stays one submission and the 2-slot ring does not wrap inside it.
// The game reads event values only through nvnEventGetValue, and the host's CPU event initialize, finalize and signal land a
// pending value first (xbg_game_event_read); a command-buffer wait on an event with a pending value completes the GPU work
// first (main's 07ea121). Without the marker the host may set the default through DM_GFX_DEFER_EVENTS (the Android app sets
// 2); a marker '0' turns deferral off.
struct PendingEvent {uint64_t addr;uint32_t mode,v;const void *slot;};
std::vector<PendingEvent> pending_events,recording_events;   // recording_events: mode 2, slot not yet submitted
int defer_events=0;uint64_t events_deferred=0,event_reads=0;
std::string last_writer;
struct PendingWriteback {uint64_t addr,bytes;Buffer buffer;const void *slot;bool viewed=false;};   // viewed: a GPU read was handed out (storage chaining must not write over it)
int storage_chain=-1;uint64_t storage_chained=0,storage_merges=0,barriers_avoided=0;int guest_barrier=-1;uint64_t guest_barriers_skipped=0;bool storage_image_draw=false;   // a draw bound a storage image since the last honoured guest barrier
struct Image;std::vector<Image*> storage_images_bound;void mark_storage_images();
std::vector<PendingWriteback> pending_writebacks;
// [ETERNAL] Supersets of the pending writeback / report ranges: grown on every push, recomputed or reset when a list shrinks.
// The overlap scans (cpu_access on every CPU access, texel / storage / snapshot checks) reject on them first; in game ~2400
// occlusion reports a frame are pending, so the plain scans were O(reports) per access (12% of the translation thread).
// Besides the bounding range, the 64 KiB chunks the entries touch (ranges over 16 MiB only widen the bounds).
struct PendBox{uint64_t lo=UINT64_MAX,hi=0;bool wide=false;std::unordered_set<uint64_t> chunks;
    void add(uint64_t a,uint64_t n){if(!n)n=1;if(a<lo)lo=a;if(a+n>hi)hi=a+n;if(n>(16u<<20)){wide=true;return;}for(uint64_t c=a>>16,e=(a+n-1)>>16;c<=e;c++)chunks.insert(c);}
    void reset(){lo=UINT64_MAX;hi=0;wide=false;chunks.clear();}
    bool may(uint64_t a,uint64_t n)const{if(!n)n=1;if(!(a<hi && lo<a+n))return false;if(wide || n>(1u<<20))return true;
        for(uint64_t c=a>>16,e=(a+n-1)>>16;c<=e;c++)if(chunks.count(c))return true;return false;}};
PendBox wb_box,rep_box;
// [DOOM] Lazy storage barrier: a draw that writes storage buffers no longer ends the render pass and barriers right away (DOOM's
// depth pre-pass culling geometry shaders write disjoint ranges from ~180 draws a frame, so that split the pass ~180 times).
// The barrier is placed before the first GPU read of a pending range (pending_view) and before the command buffer ends.
// DM_GFX_LAZY_STORAGE=0 restores the per-draw barrier.
bool storage_unbarriered=false;std::vector<std::pair<uint64_t,uint64_t>> storage_dirty;   // [DOOM] ranges written since the last barrier (a read elsewhere needs none)
int lazy_storage=-1;uint64_t lazy_storage_saved=0;
void full_barrier(VkCommandBuffer cmd);void end_open_pass(int line=__builtin_LINE());std::map<int,uint64_t> pass_end_lines;   // [DOOM] which call site ends the open pass (NVN PERF pass_end_lines)
// [ETERNAL gpu-ports, from DOOM 2016 r3] DM_GFX_LAZY_CLEAR (default 1; marker gfx-lazy-clear): a clear of the whole framebuffer that would begin its own pass
// leaves open_pass naming that pass without beginning it (lazy_pending); the next draw in it begins it with loadOp CLEAR (lazy_clear_begin), anything that
// ends the pass first begins it the old way, begin + vkCmdClearAttachments (lazy_clear_flush from end_open_pass). Turnip turns LRZ off for a pass with
// vkCmdClearAttachments at draw 0 and for the later LOAD passes on that depth image. lazy_clear_flush is defined after begin_pass.
bool lazy_clear_on=false,lazy_pending=false;void lazy_clear_flush();uint64_t gp_lazy_folded=0,gp_lazy_flushed=0,gp_lazy_appended=0,gp_clear_att=0;std::atomic<uint64_t> gp_canon{0},gp_canon_merges{0},gp_f2i{0},gp_psize{0},gp_nan_sat_kept{0};
// [ETERNAL light-flicker] Lighting flickers between wrong and correct (docs/PERF_RESEARCH item "light flicker"). Two env switches, both default 0, one startup log line:
//   DM_FLK_DIAG=1    one "NVN FLK" line every 300 presents (+ a "NVN FLK zc-ubo" line, see zcubo) that tells which hypothesis holds: size_changes / set_changes = the frame's
//                    render-target sizes move between frames (dynamic resolution; history and light buffers sampled at another scale), passes_unbar / disp_unbar = render passes and
//                    dispatches begun while a lazy storage barrier is still owed (compute light culling -> shading hazard window), light_cs = how the lighting compute 035b70bc is run
//                    (1 warp32 rewrite, 2 lone-lane, 4 native), depth_fb_* = the depth-feedback shortcut state, zc-ubo = the CPU rewrote a uniform block the GPU may still read.
//   DM_FLK_BARRIER=1 flush the lazy storage barrier (end the open pass, full barrier) before every render pass and every dispatch while one is owed: removes any compute -> shading
//                    hazard window at the price of more pass splits. A/B: flicker gone = a missing barrier.
namespace flk{
int diag=-1,barrier=-1,cs_mode=0;uint64_t passes=0,passes_unbar=0,disp=0,disp_unbar=0,flushes=0,size_changes=0,set_changes=0,frames=0,last_log=0;
uint32_t max_w=0,max_h=0,prev_w=0,prev_h=0;std::set<uint64_t> fset,prev_fset;std::map<uint64_t,uint64_t> top;
void init(){if(diag>=0)return;const char *e=getenv("DM_FLK_DIAG");diag=e?atoi(e)!=0:0;e=getenv("DM_FLK_BARRIER");barrier=e?atoi(e)!=0:0;
    if(diag || barrier)xbg_logf("NVN FLK diag=%d barrier=%d (DM_FLK_DIAG / DM_FLK_BARRIER)",diag,barrier);}
void on_pass(uint32_t w,uint32_t h){init();if(!diag)return;++passes;if(storage_unbarriered)++passes_unbar;fset.insert(uint64_t(w)<<32|h);if(uint64_t(w)*h>uint64_t(max_w)*max_h){max_w=w;max_h=h;}}
}
// Storage writebacks superseded by a newer GPU result (gfx-wb-skip). In the D2R camp five compute outputs, 1.37 MB a frame
// (1.25 MB of it a buffer that changes by a few KB), were written back at every retire although nothing read them from guest
// memory: the next frame's dispatches and draws take them from the pending GPU copy (pending_view), and by the time a slot
// retires the next frame has recorded a newer writeback of the same ranges. Reading them back took ~1 ms a frame on Adreno
// 730, whose host-visible memory reads at 1.3 GB/s. A writeback is dropped when a newer pending writeback covers its range,
// the range lies in a pool the game's CPU never reads (NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS) and no image aliases it (image
// uploads read guest memory directly). Engine reads still get the newest result: the newer pending writeback until its slot
// retires, guest memory after. Off unless the host asks (DM_GFX_WB_SKIP, which the Android app sets to 1); marker
// gfx-wb-skip = 1 / 0; A/B target wbskip.
bool wb_skip=false;uint64_t wb_skipped=0,wb_skipped_bytes=0;
// [ETERNAL] DM_GFX_WB_NARROW (default 0): wb_skip drops an older writeback only when ONE newer pending writeback covers all of it; a retire/resolve also copied the
// parts of an older writeback that newer ones (same CPU_NO_ACCESS pool, no image alias) overwrite anyway (24.9 MB a frame in the level, mostly whole SSBO ranges).
// On, only the uncovered pieces are read back from the (uncached) readback buffer and copied; the final guest memory is identical, since the covering writebacks are applied
// later in the same loop or at their own retire, and the game's CPU never reads such a pool. Counters: NVN PERF wbnarrow.
bool wb_narrow_enabled(){static const bool v=[]{const char *e=getenv("DM_GFX_WB_NARROW");const bool on=e && atoi(e)!=0;xbg_logf("NVN DM_GFX_WB_NARROW=%d (partly overwritten storage writebacks are copied in pieces)",int(on));return on;}();return v;}
uint64_t wb_narrowed=0,wb_narrow_whole=0,wb_narrow_copied=0,wb_narrow_pieces=0;
void cpu_access(uint64_t address,uint64_t bytes,unsigned why=0);   // resolve pending GPU results overlapping a CPU access
void resolve_pending();
void resolve_slot_writebacks(const void *slot);
struct PendingImageWriteback{uint64_t serial;Buffer buffer;const void *slot;uint32_t w,h,pitch;uint64_t sub=0;};   // sub: stats.submissions at the copy (DM_GFX_VT_DIAG latency)
std::vector<PendingImageWriteback> pending_image_writebacks;void apply_image_writebacks(const void *slot);
extern "C" void dm_hostwrite_log(uint64_t a,uint64_t n,uint32_t kind);   // [ETERNAL] hle_svc.c host-write ring
void resolve_known_reports();
extern bool resolving_pending,read_preflight;
// perf, by caller (0 other, 1 vertex, 2 index, 3 storage, 4 texel, 5 uniform): snap_site_bytes = bytes copied in full,
// snap_site_req = bytes asked for, before the vertex cache, write tracking and pending-result views (their copies are logged
// on their own lines: vcache fills, wtrack copied_kb).
uint64_t snap_site_bytes[6]={},snap_site_req[6]={};unsigned snap_site=0;
std::unordered_set<uint64_t> storage_pages;uint64_t storage_snap_count=0;
constexpr unsigned slot_max=3;   // [DOOM r1] frame slots allocated; slot_count of them are used (DM_GFX_SLOTS, 3 by default; see ring_slot)
namespace wtrack{extern uint64_t copied_bytes,dirty_pages,mismatches,fallbacks;}
extern std::atomic<uint64_t> memo_epoch,buffer_memo_epoch;extern uint64_t key_diff[14];extern uint64_t memo_bump[5];extern uint64_t xmemo_hits,xmemo_drops;struct PinRef{VkDescriptorSetLayout layout;uint32_t refs;};extern std::unordered_map<VkDescriptorSet,PinRef> memo_pinned[slot_max];
extern bool pipe_stats;   // [perf4, from DOOM 2016 port] warm builds capture statistics too (DM_GFX_PIPE_STATS)
extern bool memo_bindless();extern uint64_t desc_stale[9],desc_variant_hits,desc_variant_new,desc_memo_cold;extern bool desc_reuse();extern uint64_t desc_stream_gen[3];   // [ETERNAL] descriptor memo stale causes (DM_GFX_DESC_REUSE)
extern uint64_t memo_front_hits;extern uint64_t desc_memo_hits,desc_memo_misses,desc_memo_why[12],memo_bl[6],desc_ns[6],noload_passes,img_cache_hits,img_cache_misses,noload_why[8],binds_skipped,set_binds,set_bind_offsets,set_binds_offsets_only,offset_changes[10],offset_changed_at[32];
namespace warm{extern uint64_t hits,creates,create_ns,create_max_ns;extern std::atomic<uint64_t> built,failed,build_ns,async_built,async_skips,compiled;extern bool async_on;void flush();void register_module(VkShaderModule m,const std::string &key);
    extern bool keep_rewritten;bool take_rewritten(const std::string &key,std::vector<uint32_t> &out);
    extern bool compute_on,compute_reuse;extern uint64_t cs_hits,cs_creates,cs_create_ns,cs_create_max_ns;extern std::atomic<uint64_t> cs_built;void tick(uint64_t presents);}   // [ETERNAL] compute warm-up (DM_GFX_WARM_COMPUTE), periodic list flush
// 长帧日志的读数（nvn_vk.c 把它们接到 hle_nvn.c 的 mtl_create_* / mtl_pkg_stats / mtl_upload_* / mtl_gpu_ms）：自启动起的累计，图形线程写、
// 游戏线程读。只算帧里同步做的：管线现建（预热和后台建的不算）、着色器载入（读文件、SPIR-V 改写、建模块）、贴图整份上传（含解交错与 BC 解码）。
// Readings for the long-frame log (nvn_vk.c wires them to hle_nvn.c's mtl_create_* / mtl_pkg_stats / mtl_upload_* / mtl_gpu_ms): totals since
// start, written on the graphics thread and read on the game thread. Only work done synchronously in a frame counts: pipelines created on the
// spot (not warm-up or background builds), shader loads (file read, SPIR-V rewrites, module creation) and whole texture uploads (with the
// deswizzle and BC decode).
namespace hud{
std::atomic<uint64_t> pipelines{0},pipeline_ns{0},shaders{0},shader_ns{0},uploads{0},reuploads{0},upload_bytes{0},upload_ns{0},frame{0};
// 每帧的 GPU 时间：每个槽的时间戳跨度记到提交它时的 HLE 帧（xbg_game_set_frame）；读的是 8 帧以前的帧，与正在写的不是同一格。
// GPU time per frame: each slot's timestamp span goes to the HLE frame current when it was submitted (xbg_game_set_frame); readers ask for a
// frame 8 frames back, never the entry being written.
struct Gpu{std::atomic<uint64_t> frame{~0ull},ns{0};};Gpu gpu[64];
void gpu_add(uint64_t f,uint64_t ns){Gpu &g=gpu[f%64];if(g.frame.load(std::memory_order_relaxed)!=f){g.ns.store(0,std::memory_order_relaxed);g.frame.store(f,std::memory_order_release);}g.ns.fetch_add(ns,std::memory_order_release);}
}
uint64_t cleanup_ns[5]={},writeback_bytes=0; // perf: cleanup phase split
// Driver/support constant buffers are rebuilt only when their inputs change (iOS: reuse parameter
// blocks for identical inputs). Generations bump on binding ops; slot_serial on every frame-slot switch.
uint64_t tex_gen[6]={},buf_gen[6]={},slot_serial=1;
struct DriverCache{uint64_t gen=0,slot=0;Buffer buffer;};DriverCache driver_cache[6][2];
struct SupportCache{float w=-1,h=-1;uint64_t slot=0;Buffer buffer;};SupportCache support_cache;
struct SetKeyHash{size_t operator()(const std::vector<uint64_t> &k)const{uint64_t h=1469598103934665603ull;for(uint64_t v:k){h^=v;h*=1099511628211ull;h^=h>>32;}return size_t(h);}};
uint64_t set_cache_hits=0,set_cache_misses=0,uniform_trimmed=0;bool template_enabled=true;uint64_t template_updates=0,plain_updates=0;bool set_cache_enabled=true; // same-process A/B showed no gain on Maleoon
// In-process A/B (iOS method: alternate in the same process, same thermal state). files/gfx-ab-toggle holding
// N (seconds) flips ab_on every N seconds; ab_on=false disables the optimization under test. Perf lines carry ab=.
int ab_period=0;bool ab_on=true;
bool ab_frame_on=true;
// Which optimization gfx-ab-toggle switches off in its off phase (marker gfx-ab-target: wtrack, pipefast, query or timestamps).
char ab_target[16]={0};
inline bool ab_off(const char *name){return ab_period>0 && !ab_frame_on && !strcmp(ab_target,name);}
bool ab_enabled(){if(ab_period<=0)return true;ab_on=((std::chrono::steady_clock::now().time_since_epoch().count()/1000000000ll/ab_period)&1)==0;return ab_on;}
struct Slot {
    bool reset_queued=false,reset_busy=false;VkResult reset_result=VK_SUCCESS;   // poolreset: a reset job was queued for this submission / still runs (under poolreset::mu)
    // xview: this submission read a pending result of the other slot through pending_view (from its readback arena).
    bool xview=false;
    // 提交时的 HLE 帧：退休时这次提交的 GPU 时间记到它名下（hud::gpu_add）。
    // The HLE frame at submission: on retire this submission's GPU time is added to it (hud::gpu_add).
    uint64_t hud_frame=0,zc_serial=0; // zc_serial: this slot's own recording generation, including after slot_index moves
    struct WaitCount{std::atomic<int> n{0};WaitCount()=default;WaitCount(const WaitCount&){}WaitCount &operator=(const WaitCount&){n.store(0);return *this;}} waiters;   // 不持引擎锁等本槽栅栏的线程数（xbg_legacy_wait）；复位栅栏前须等它们离开 | threads waiting on this slot's fence without the engine lock (xbg_legacy_wait); the fence is reset only after they leave
    VkCommandBuffer cmd{};VkCommandPool pool{};VkFence fence{};VkQueryPool timestamps{};bool recording=false,pending=false;uint64_t ops=0,covers=0,serial=0; // covers: guest fence value complete once this slot retires
    std::vector<VkQueryPool> occlusion_pools,timestamp_pools;uint32_t occlusion_used=0,timestamp_used=0;
    Retire retire;Arena stream,readback;std::vector<VkDescriptorPool> pools;size_t pool_next=0;
    // gfx-xview-guard (recording_slot, readback_buffer): ranges of this slot's readback buffers the other slot read through
    // pending views (viewed), the ranges guarded during this recording, and the copies and fills that write guarded
    // buffers from the GPU in a prologue command buffer submitted ahead of cmd.
    struct XRange{VkBuffer buffer;VkDeviceSize begin,end;};struct ProOp{VkBuffer src,dst;VkDeviceSize src_off,dst_off,size;};
    std::vector<XRange> viewed,guard;std::vector<ProOp> pro_ops;VkCommandBuffer pro{};
    // gfx-upload-prologue：序言命令缓冲里整份上传的图像（from：这次提交开始时它的布局）。
    // gfx-upload-prologue: whole image uploads the prologue command buffer performs (from: the image's layout when this submission starts).
    struct ProImage{VkImage image;VkImageLayout from;VkImageAspectFlags aspects;uint32_t levels,layers;VkBuffer buffer;std::vector<VkBufferImageCopy> copies;};
    std::vector<ProImage> pro_images;
    // [ETERNAL] gpudesw: whole uploads whose staging xbg_deswizzle.comp writes in the prologue, ahead of pro_images' copies (gpudesw::prologue).
    // src: the texture storage, a zero-copy view of the guest pool (zc: guest range [lo, lo+src_range)) or a stream copy; push: one dispatch per level / layer.
    struct ProDesw{VkBuffer src{},dst{};VkDeviceSize src_off=0,src_range=0,dst_off=0,dst_range=0;uint64_t lo=0;bool zc=false;std::vector<XbgDeswPush> push;};
    std::vector<ProDesw> pro_desw;
    std::map<std::vector<uint64_t>,VkFramebuffer> framebuffers;
    std::map<std::array<uint64_t,4>,VkBufferView> texel_views; // per-frame texel views (same snapshot -> one view)
    Buffer query_results;size_t query_copied=0; // occlusion results copied by the GPU at the end of the frame
    std::vector<std::pair<uint64_t,uint64_t>> query_refs; // (epoch, absolute index) per used occlusion query, in result order
    std::unordered_map<std::vector<uint64_t>,VkDescriptorSet,SetKeyHash> set_cache; // identical descriptor contents -> one set per frame
    std::unordered_map<VkDescriptorSetLayout,std::vector<VkDescriptorSet>> spare_sets; // batch-allocated, reset with the pools
    struct PassRec {
        uint32_t q0=0,q1=0,w=0,h=0,att=0,fmt=0,draws0=0,draws1=0,x=0,y=0,z=0;uint64_t verts0=0,verts1=0;int end_line=0;   // end_line: end_open_pass call site (perf4)
        bool compute=false,complete=false,mixed=false,dz=false;std::string first,last;
    };
    bool prof=false;VkQueryPool prof_pool{};uint32_t prof_used=0,prof_slot=0,prof_skipped=0;uint64_t prof_frame=0;
    std::vector<PassRec> prof_recs;int prof_open=-1;
    std::unordered_map<VkDescriptorSetLayout,std::vector<VkDescriptorSet>> used_sets;
    std::vector<struct Descriptors*> desc_used; // pooled per-draw descriptor records, returned after this slot's fence // handed out this frame; recycled into spare_sets after the slot fence (no per-frame pool reset)
};
// [DOOM r1, ported to Eternal] Deeper GPU queue. With the 2-slot ring a chunk was cut only at the end of a guest submit and only
// once the other slot had signalled, so at every cut the GPU was already empty; and an Eternal guest submit carries ~100 ms of
// translation, so there was hardly a cut at all (~3.3 Vulkan submissions a frame). Switches, read at initialization (log "NVN submit:"):
//  DM_GFX_SLOTS=3 (default; 2 = the former ring): a 3-slot ring. A cut needs only the oldest submission (the slot recorded next) to
//    have signalled, so a submission can wait queued behind the running one. Slots are used and retired in ring (= submission) order.
//  DM_GFX_SUBMIT_CHUNK_US=4000 (default; 0 = one submission per present, other values = the budget of translation per chunk). [ETERNAL] DOOM's
//    default is 1000 for ~12 ms of translation a frame (~12 cuts); Eternal translates ~86-100 ms a frame, so 1000 would mean ~90 submissions a frame,
//    each paying a bindless mirror sync, snapshot / memo reset, a full barrier and (mid-submit) a render pass split: 4000 keeps ~20 cuts.
//  DM_GFX_CHUNK_MID=1 (default; 0 off; N = draws between forced checks, 1 = 32): a cut may also happen inside a guest submit
//    (chunk_mid_check), at pass ends or every N draws/dispatches.
//  [ETERNAL] DM_GFX_CHUNK_OPEN_US=0 (default): extra translation budget a cut needs while a render pass is still open (it ends the
//    pass: on a tiler a store and a reload of every attachment); 0 = DOOM behaviour.
// DM_GFX_SLOTS=2 DM_GFX_SUBMIT_CHUNK_US=2000 DM_GFX_CHUNK_MID=0 is the old Eternal behaviour.
Slot slots[slot_max];unsigned slot_index=0,slot_count=2;
// ring_slot(k), k < slot_count, in submission order: ring_slot(0) = slots[slot_index], recorded now or reused next (its
// submission, if still pending, is the oldest); ring_slot(slot_count-1) holds the newest. With 2 slots ring_slot(1) is the
// former slots[slot_index^1].
inline Slot &ring_slot(unsigned k){unsigned i=slot_index+k;return slots[i>=slot_count?i-slot_count:i];}
Slot *oldest_pending(){for(unsigned k=0;k<slot_count;k++){Slot &s=ring_slot(k);if(s.pending)return &s;}return nullptr;}
Slot *newest_pending(){for(unsigned k=slot_count;k-->0;){Slot &s=ring_slot(k);if(s.pending)return &s;}return nullptr;}
namespace chunk {
long long us=-1;unsigned mid=0;bool diag=false;uint64_t next_try=0;   // us: DM_GFX_SUBMIT_CHUNK_US; mid: draws between forced checks inside a guest submit (0 = off); next_try: after a cut found the oldest slot busy, no fence poll before this time
// [ETERNAL] Submissions per frame (average of the last ~10 presents). Several lifetimes below are counted in submissions (slot_serial) and were tuned for
// ~4 a frame; scaled() keeps them about as long in frames when chunking makes a frame 20-90 submissions.
double subs_ema=4;uint64_t frame_serial=0;
inline uint64_t scaled(uint64_t v){return subs_ema>4.5?uint64_t(double(v)*subs_ema/4.0):v;}
long long open_extra_us=0;   // [ETERNAL] DM_GFX_CHUNK_OPEN_US
// acc_ns: translation since the last submission, up to t0 (start of this guest submit, or the last mid check that restarted
// the budget); seen_*: perf.submits / draws+dispatches at the last check; was_open: a render pass was open at the last boundary.
uint64_t acc_ns=0,seen_submits=0,t0=0,seen_draws=0;bool was_open=false;
uint64_t mid_cuts=0,end_cuts=0,not_ready=0,checks=0;   // NVN PERF chunk, per window
// [ETERNAL] why cuts are rare (NVN PERF chunk): budget_short = checks that found the budget unspent, open_short = checks that wanted
// to cut but an open pass was not worth ending yet, mid_open = mid cuts that ended an open pass; guest_* = the guest submits themselves.
uint64_t budget_short=0,open_short=0,mid_open=0,guest_submits=0,guest_ns=0,guest_max_ns=0;
// Overlap-free GPU busy time. A slot timestamps (top of pipe .. bottom of pipe) start when the command processor reaches
// it, so a submission queued behind a running one (3 slots; present) starts its span before that one ends and gpu_ms counts
// the overlap twice. Spans are folded in submission order (Slot::serial; slots may retire out of order) and each counts
// only past the end of the previous one. A missing serial (no timestamps) resyncs after 16.
// The GPU clock can go backwards: after a long stall (a load, the menu) the always-on counter that Turnip/KGSL timestamps
// come from restarted lower (GPU power collapse). On one queue a later submission never ends before an earlier one, so a span
// that ends before last_end means a new clock base: start over from it (rebases). A span longer than 1 s is not slot work
// (a garbage stamp) and is skipped (bad).
uint64_t rebases=0,bad_spans=0,max_ticks=0;   // max_ticks: 1 s in timestamp ticks (set at initialization)
struct Span{uint64_t serial=0,t0=0,t1=0;};Span spans[16];uint64_t next_serial=0,last_end=0,busy_ticks=0;
void gpu_span(uint64_t serial,uint64_t t0,uint64_t t1){
    if(!serial || serial<next_serial)return;if(!next_serial || serial>=next_serial+16)next_serial=serial;
    spans[serial&15]={serial,t0,t1};
    for(;;){Span &s=spans[next_serial&15];if(s.serial!=next_serial)break;
        if(s.t1>s.t0 && max_ticks && s.t1-s.t0>max_ticks)++bad_spans;
        else if(s.t1>s.t0){if(s.t1<last_end){++rebases;last_end=0;}const uint64_t b=std::max(s.t0,last_end);if(s.t1>b)busy_ticks+=s.t1-b;last_end=std::max(last_end,s.t1);}
        s.serial=0;++next_serial;}
}
}
namespace gpudesw{void prologue(Slot &s,VkCommandBuffer cmd);void cpu_write(uint64_t address,uint64_t bytes);void shutdown();}   // [ETERNAL] defined before get_image
// Pending views of the other slot's results (xviews), and arena reuse while a slot with such views was in flight (races).
// gfx-xview-guard (marker 1 / 0, else DM_GFX_XVIEW_GUARD; A/B target xguard): at such a reuse, a new readback buffer that
// overlaps a range the reader viewed is not written by the CPU; its contents go to a stream buffer and a prologue command
// buffer copies them in after a barrier, so the reader's work is done first (guarded allocations a frame and their KB). The
// buffers stay where they were: moving them to another arena or another half of the chunk cost 1.72-1.85 ms of CPU a frame,
// because about 145 memoized descriptor sets a frame bind read-only storage at a fixed buffer and offset.
uint64_t xviews=0,xview_races=0,xview_guarded=0,xview_guarded_bytes=0;bool xview_guard=false;
// gfx-upload-prologue（标记 1 / 0，否则 DM_GFX_UPLOAD_PROLOGUE；A/B 目标 uppro）：这次提交里还没用过的图像，整份上传改由序言命令缓冲在提交之前做，
// 不再在帧中间结束打开的通道再加两道全屏障（每结束一次，分块 GPU 就要把通道的附件写出再读回）。计数：进序言的、仍在命令缓冲里做的、其中打断了通道的。
// gfx-upload-prologue (marker 1 / 0, else DM_GFX_UPLOAD_PROLOGUE; A/B target uppro): a whole upload of an image not yet used in this
// submission is done by the prologue command buffer ahead of it, instead of ending the open pass in mid-frame with two full barriers
// (each end makes a tiling GPU write the pass's attachments out and read them back). Counted: uploads in the prologue, uploads still in
// the command buffer, and those of them that ended an open pass.
uint64_t uploads_prologue=0,uploads_inpass=0,uploads_broke_pass=0;bool upload_prologue=false;
// [perf4, from DOOM 2016 port] upload-path CPU per PERF window (NVN PERF uploads ... cpu_ms): full uploads (deswizzle+staging+hash), partial uploads, dirty checks.
uint64_t upl_full_ns=0,upl_full_bytes=0,upl_full_n=0,upl_part_ns=0,upl_check_ns=0,upl_check_n=0;
// [ETERNAL] gpudesw (the namespace before get_image): whole uploads de-swizzled on the GPU / on the CPU per PERF window (NVN PERF gpudesw), and the
// CPU path's cumulative ns per staging byte over comparable textures (colour, not decoded, block-linear) for the estimate of the CPU time saved.
namespace gpudesw{int mode=-1;uint64_t gpu_n=0,gpu_bytes=0,gpu_ns=0,cpu_n=0,cpu_bytes=0,cpu_ns=0,src_zc=0,src_copy=0,to_copy=0,cpu_levels=0,verified=0,mismatches=0,skipped[4]={};double rate_ns=0,rate_bytes=0;}
std::atomic<uint64_t> regwait_calls{0},regwait_blocked{0},regwait_ns{0},regwait_deferred{0};   // [perf4, from DOOM 2016 port] see RegLock
// gfx-shader-reuse（标记 1 / 0 / 2，否则 DM_GFX_SHADER_REUSE；A/B 目标 shreuse）：着色器载入直接用预热线程改写好的 SPIR-V（quad、warp、
// tidy 之后），不在提交线程上再改写；Redmi K50 Ultra 上改写占载入时间的约 80%，大的片段着色器一个 6-9 ms。2：照样改写并比对，用改写的结果。
// gfx-shader-reuse (marker 1 / 0 / 2, else DM_GFX_SHADER_REUSE; A/B target shreuse): a shader load takes the SPIR-V the warm-up threads
// already rewrote (after quad, warp and tidy) instead of rewriting it again on the submit thread; on the Redmi K50 Ultra the rewrites
// are about 80% of a load, 6-9 ms for a large fragment shader. 2: rewrite as well and compare, using the rewritten result.
int shader_reuse=0;uint64_t shaders_reused=0,shader_reuse_mismatches=0;
// Command pool resets off the render thread. vkResetCommandPool took ~0.4 ms of every frame on the Redmi K50 Ultra's render
// thread. After a slot is submitted, the reset thread waits for its fence and resets its pool; retiring the slot first waits
// for that job, so vkResetFences never overlaps the thread's wait (concurrent waits are allowed), and reusing the slot skips
// its reset. Marker gfx-async-pool-reset = 1 / 0, else DM_GFX_ASYNC_POOL_RESET (the Android app sets 1); A/B target
// poolreset, decided per submission. NVN PERF poolreset: resets queued, retirements that had to wait for one, and how long.
namespace poolreset {
bool enabled=false,stop=false;std::thread *worker=nullptr;std::mutex mu;std::condition_variable cv;   // never destroyed: a joinable std::thread left at exit would terminate
struct Job{Slot *slot;VkFence fence;VkCommandPool pool;};std::vector<Job> jobs;
uint64_t queued=0,waits=0,wait_ns=0;   // render thread only
void run(){
    for(;;){Job j;{std::unique_lock<std::mutex> l(mu);cv.wait(l,[]{return stop || !jobs.empty();});if(jobs.empty())return;j=jobs.front();jobs.erase(jobs.begin());}
        const uint64_t timeout=std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull);
        VkResult r=vkWaitForFences(cfg.device,1,&j.fence,VK_TRUE,timeout);
        // 栅栏一直不亮而驱动又不报 DEVICE_LOST 时，这里只剩 VK_TIMEOUT；把它说清楚，别让崩在后面的检查里只留下一个 2。
        // When the fence never signals and the driver does not report DEVICE_LOST, all that is left here is VK_TIMEOUT; say so,
        // so the fatal check later does not leave just a 2 in the crash report.
        if(r==VK_TIMEOUT)xbg_logf("NVN command pool reset: the slot's fence did not signal within %llu ms (GPU hang)",(unsigned long long)(timeout/1000000ull));
        if(r==VK_SUCCESS)r=vkResetCommandPool(cfg.device,j.pool,0);
        {std::lock_guard<std::mutex> l(mu);j.slot->reset_result=r;j.slot->reset_busy=false;}cv.notify_all();}
}
void start(){if(enabled && !worker){stop=false;worker=new std::thread(run);}}
void queue(Slot &s){if(!s.pool || !worker || ab_off("poolreset"))return;{std::lock_guard<std::mutex> l(mu);s.reset_busy=true;s.reset_queued=true;jobs.push_back({&s,s.fence,s.pool});}cv.notify_one();++queued;}
// Wait for this slot's job, if one is queued: before its fence is reset and before its pool is reused.
void finish(Slot &s){if(!s.reset_queued)return;std::unique_lock<std::mutex> l(mu);if(s.reset_busy){uint64_t t0=timing_clock();cv.wait(l,[&]{return !s.reset_busy;});wait_ns+=timing_clock()-t0;++waits;}}
void drain(){if(!worker)return;{std::lock_guard<std::mutex> l(mu);stop=true;}cv.notify_all();worker->join();delete worker;worker=nullptr;}
}
// Where the CPU blocks on a busy slot fence, and why slots are submitted (NVN PERF block_ms).
// The outermost site wins, except that a ring wrap in recording_slot is always counted as ring.
enum SyncSite{SITE_OTHER,SITE_RING,SITE_PRESENT,SITE_EVENT,SITE_ARENA,SITE_GPU_SYNC,SITE_COMPLETE,SITE_POLL,SITE_LEGACY_WAIT,SITE_CHUNK,SITE_COUNT};   // SITE_CHUNK: DM_GFX_CHUNK_MID cuts
int sync_site=SITE_OTHER;uint64_t block_ns[SITE_COUNT],block_calls[SITE_COUNT],submit_by[SITE_COUNT],legacy_wait_ns=0;
// [ETERNAL gpu-sync] Command-slot ring depth as configured by the round-1 ring (DM_GFX_SLOTS, slot_count; see ring_slot): only reported here.
unsigned ring_depth_note(){return slot_count;}
void fold_completion_wait_stats(){
    // 调用者持 engine；ns/calls 在同一 completion 小锁下成对取清，快返路径不写普通统计。
    // Caller holds engine; take/reset ns and calls as a pair under completion's lock, never writing plain counters on a lock-free return.
    const auto pending=completion_wait.take_gpu_waits();
    block_ns[SITE_LEGACY_WAIT]+=pending.ns;block_calls[SITE_LEGACY_WAIT]+=pending.calls;legacy_wait_ns+=pending.ns;
}
struct SiteScope{int old;explicit SiteScope(int site,bool force=false):old(sync_site){if(force || sync_site==SITE_OTHER)sync_site=site;}~SiteScope(){sync_site=old;}};
uint64_t write_seq=1,barrier_seq=0; // image writes vs. last full barrier (render-pass merging)
// Render-pass merging: consecutive draws into the same framebuffer share one
// render pass. Any non-draw operation, a texture read of something written
// since the last barrier, or a layout change ends the open pass first.
struct Image;
void bind_cache_reset();
// Attachment images of a pass (8 color + depth): fixed capacity, so building a Pass per draw does not allocate.
struct ImageList{Image *v[9];uint32_t n=0;void push_back(Image *i){if(n<9)v[n++]=i;}Image **begin(){return v;}Image **end(){return v+n;}Image *const *begin()const{return v;}Image *const *end()const{return v+n;}
    size_t size()const{return n;}bool empty()const{return !n;}Image *operator[](size_t i)const{return v[i];}};
// depth_attached / depth_used (NVN PERF pass_ends depth_idle, NVN GPASS dz=1): a pass that carries a depth attachment no
// draw tests and no clear touches; a tiler loads and stores that attachment for nothing.
struct OpenPass {VkRenderPass pass{};VkFramebuffer framebuffer{};VkCommandBuffer cmd{};ImageList images;bool depth_attached=false,depth_used=false,depth_written=false,color_targets=false,depth_cleared=false,dirty_begin=false;} open_pass;
// Framebuffers of cached render passes, kept across frames (creating and destroying one per pass per frame was ~5% of the
// render thread on Adreno 730). Each attachment Image lists the keys of the framebuffers that use its views; the first of
// them to be destroyed (all GPU work that used it is complete by then) takes the framebuffer along. gfx-no-persistent-fb
// keeps the former per-slot cache.
std::map<std::vector<uint64_t>,VkFramebuffer> persistent_framebuffers;bool persistent_fb_enabled=true;uint64_t fb_hits=0,fb_creates=0;
void forget_framebuffers(Image &im,std::vector<VkFramebuffer> *deferred=nullptr);
// Per-slot command pools reset whole (vkResetCommandPool) instead of resetting the command buffer: the buffer reset was
// 3.6% of the render thread on Adreno 730. gfx-no-slot-pools keeps the shared pool. Readback arenas in host-cached memory
// (gfx-readback-cached = '1'): GPU results read back by the CPU (storage writebacks) come from uncached memory otherwise.
bool slot_pools_enabled=true,readback_cached=false;
// Experiment (marker gfx-no-occlusion = '1'): no occlusion queries at all; counter reports then read 0 samples. Measures
// what the per-draw precise queries cost the GPU (count_samples stays on after the game's first counter reset). A/B
// target occ does the same in the off half (on the Redmi K50 Ultra bench the GPU then took 1.75 ms a frame more).
// samples_report_seen: the game has recorded a samples-passed report (D2R never does: its ~8 pending reports a frame are
// all timestamps).
bool heavy_timestamps=false;extern uint64_t pass_fast_hits;   // gfx-heavy-timestamps = '1': timestamp reports end the pass with full barriers, as before
bool no_occlusion_queries=false,samples_report_seen=false;uint64_t samples_reports=0,samples_reported=0,counter_ops[3]={};extern uint64_t pipeline_fast_hits;extern bool pipe_memo;extern uint64_t pipe_draw_fast_hits;extern uint64_t pipe_memo_hits,pipe_memo_misses;extern uint64_t snap_front_hits,snap_map_hits,snap_invalidations,snap_invalidated;extern uint64_t snap_fast_skips;extern std::atomic<uint64_t> quad_rewrites,warp_rewrites,ldc_folds,temps_forwarded,nan_minmax_swaps;namespace vcache{extern bool enabled;extern uint64_t hits,hit_bytes,fills,fill_bytes,refills,volatiles,untracked,flushes;size_t live();VkDeviceSize arena_bytes();}   // counter_ops: resets, timestamp reports, samples reports recorded
// Resident uniform texel copies (texel_acquire, before descriptors()).
struct TexelKey{uint64_t base,bytes;uint32_t format;bool operator==(const TexelKey &o)const{return base==o.base&&bytes==o.bytes&&format==o.format;}};
struct TexelKeyHash{size_t operator()(const TexelKey &k)const{uint64_t x=k.base*0x9E3779B97F4A7C15ull^k.bytes*0xC2B2AE3D27D4EB4Full^k.format;x^=x>>29;return size_t(x*0xBF58476D1CE4E5B9ull);}};
struct TexelResident{Buffer buffer;VkBufferView view{};uint64_t hash=0,used=0,gen=0,checked=0,check_epoch=0;};   // checked: verified in this submission
std::unordered_map<TexelKey,TexelResident,TexelKeyHash> texel_resident[slot_max];Arena texel_arena[slot_max];uint64_t texel_hole_bytes[slot_max]={},texel_live_bytes[slot_max]={};
bool texel_memo_enabled=true;uint64_t texel_gen=0,texel_refreshes=0,texel_fallbacks=0,texel_evictions=0,texel_hits=0;
// A copy verified earlier in this submission stays valid until an in-stream CPU write overlaps it (snapshot_invalidate
// bumps texel_write_epoch), so a ~1 MB range bound by 558 draws is hashed once per frame, not per draw.
uint64_t texel_write_epoch=1,texel_lo=UINT64_MAX,texel_hi=0;void texel_touch(uint64_t address,uint64_t bytes);
void texel_evict(unsigned si,bool all);
// Diagnostic (NVN PERF texel): distinct uniform texel ranges per frame and how many the previous frame also used.
std::unordered_set<uint64_t> texel_frame_keys,texel_prev_keys;uint64_t texel_binds=0,texel_distinct=0,texel_reused=0;
// 显式gfx-pass-profile：每600次呈现采完整一帧的所有slot；整帧上限1024查询/32slot。
// Opt-in gfx-pass-profile: sample all slots of one frame every 600 presents,
// bounded to 1024 timestamp queries and 32 slots per selected frame.
// 标记文件里写「起始 间隔 [帧数]」时按它采样，例如 2115 1 60 = 第 2115 起逐帧采 60 帧（进营地的第一帧落在其中）；空文件同上。
// When the marker holds "FROM PERIOD [COUNT]" frames are sampled by it, e.g. 2115 1 60 = every frame for 60 frames from 2115
// (the camp's first frame falls among them); an empty file samples as above.
constexpr uint32_t pass_prof_query_limit=1024,pass_prof_slot_limit=32;
bool pass_prof_enabled=false;uint64_t pass_prof_next=300,pass_prof_draws=0,pass_prof_frame=UINT64_MAX,pass_prof_period=600,pass_prof_until=UINT64_MAX;
// Vertices (or indices) times instances drawn, for the per-pass verts= of NVN GPASS.
uint64_t pass_prof_verts=0;
uint32_t pass_prof_queries=0,pass_prof_slots=0,pass_prof_skipped_slots=0;
void pass_prof_end(VkCommandBuffer cmd,int line=0);
void pass_prof_depth_idle(VkCommandBuffer cmd);
uint64_t depth_idle_passes=0;
// Diagnostic (NVN PERF pass_ends): render-pass ends and full barriers per frame, by the guest op being executed
// (pseudo-ops: 60 submit, 61 present, 62 storage-writing draw).
unsigned cur_op=0;uint64_t pass_end_by[64],barrier_by[64];
// Samples-passed counting: one precise occlusion query per run of counted draws inside a pass (Metal counts per pass,
// nvn_mtl.m), not one per draw. A run ends with its pass, at a counter reset, and at a report (which ends the pass), so a
// report still sums exactly the draws since its reset. ~2200 begin/end pairs per D2R camp frame cost the Adreno 730
// ~10 ms of GPU time and ~4 ms of CPU. gfx-query-per-draw = '1' restores one query per draw.
// The run helpers and names are main's (1b5465e); occlusion_batch_enabled is false with gfx-query-per-draw = '1' or a
// gfx-no-query-batch marker.
struct OpenOcclusion {VkCommandBuffer cmd{};VkQueryPool pool{};uint32_t index=0;} open_occlusion;
bool occlusion_batch_enabled=true;uint64_t occlusion_queries_started=0;
// [ETERNAL] DM_GFX_SAMPLES_INPASS (default 1): samples-passed reports inside the open pass (see OP_REPORT_COUNTER)
uint64_t samples_inpass_n=0;int samples_inpass_flag=-1;
bool samples_inpass(){if(samples_inpass_flag<0){const char *e=getenv("DM_GFX_SAMPLES_INPASS");samples_inpass_flag=e?atoi(e)!=0:1;xbg_logf("NVN DM_GFX_SAMPLES_INPASS=%d",samples_inpass_flag);}return samples_inpass_flag!=0;}
void end_occlusion_query(){
    if(open_occlusion.cmd){vkCmdEndQuery(open_occlusion.cmd,open_occlusion.pool,open_occlusion.index);open_occlusion=OpenOcclusion{};}
}
void begin_occlusion_query(VkCommandBuffer cmd,VkQueryPool pool,uint32_t index){
    need(!open_occlusion.cmd,"Nested occlusion query");
    vkCmdBeginQuery(cmd,pool,index,VK_QUERY_CONTROL_PRECISE_BIT);open_occlusion={cmd,pool,index};++occlusion_queries_started;
}
void end_open_pass(int line){if(open_pass.cmd){if(lazy_pending)lazy_clear_flush();++pass_end_lines[line];end_occlusion_query();vkCmdEndRenderPass(open_pass.cmd);if(open_pass.depth_attached && !open_pass.depth_used){++depth_idle_passes;pass_prof_depth_idle(open_pass.cmd);}pass_prof_end(open_pass.cmd,line);open_pass=OpenPass{};++pass_end_by[cur_op<64?cur_op:63];}}
void full_barrier(VkCommandBuffer cmd){storage_unbarriered=false;storage_dirty.clear();VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);barrier_seq=write_seq;++barrier_by[cur_op<64?cur_op:63];}
struct PerfCounts{size_t pipelines,layouts,samplers,passes,images,host_segments,host_bytes;};
PerfCounts perf_counts();
struct Perf {
    uint64_t frames=0,submits=0,waits=0,sync_writeback=0,sync_readback=0,sync_query=0,sync_other=0,gpu_ns=0,gpu_samples=0,
        submit_cpu_ns=0,present_cpu_ns=0,passes=0,draws=0,dispatches=0,snapshot_hits=0,snapshot_misses=0,pending_views=0,access_by[12]={},folded_clears=0,why_wait=0,why_poll=0,why_access=0,why_cmdwait=0,why_finish=0,why_slot=0,snapshot_bytes=0,arena_peak=0,window_start=0,ops=0;
} perf;
void snapshot_reset();void last_pass_reset();
void release_descriptors(Slot &s);
void snapshot_invalidate(uint64_t address,uint64_t bytes);
// Diagnostic (marker gfx-event-guard): while a SignalEvent's value is deferred (gfx-defer-events), the page holding the event
// word is made inaccessible, so a read of it that bypasses nvnEventGetValue faults and is counted (NVN PERF evguard), then
// the page is opened again. Applying the event opens it first. Pages the dirty tracker or wtrack protect would conflict:
// run it with gfx-vcache=0, gfx-tex-dirty=0 and gfx-wtrack=0.
namespace evguard {
bool enabled=false;constexpr int slots_n=64;
std::atomic<uintptr_t> page[slots_n],word[slots_n];   // guarded page; the pending event word in it (one per slot)
std::atomic<uint64_t> exact{0},other{0},writes{0},guards{0};std::atomic<uintptr_t> last_pc{0},last_addr{0};
// The first faulting access of a guarded page and who made it: the caller (LR; bionic's memcpy is a leaf), x0-x5 at the fault,
// and the pending event word on that page, so a bulk copy that crosses the word can be told from one that stops before it.
std::atomic<uintptr_t> last_lr{0},last_word{0},last_x[6];std::atomic<uintptr_t> callers[8];std::atomic<uint64_t> caller_hits[8];
inline uintptr_t pg(uintptr_t a){return a&~uintptr_t(4095);}
void reclose();
void guard(uint64_t addr){if(!enabled)return;uintptr_t p=pg(uintptr_t(addr));
    for(int i=0;i<slots_n;i++)if(page[i].load()==p && word[i].load()==uintptr_t(addr))return;
    bool shut=false;for(int i=0;i<slots_n;i++)if(page[i].load()==p)shut=true;
    for(int i=0;i<slots_n;i++){uintptr_t z=0;if(word[i].compare_exchange_strong(z,uintptr_t(addr))){page[i]=p;break;}}
    if(!shut){mprotect(reinterpret_cast<void*>(p),4096,PROT_NONE);++guards;}reclose();}
void open(uintptr_t p){mprotect(reinterpret_cast<void*>(p),4096,PROT_READ|PROT_WRITE);for(int i=0;i<slots_n;i++)if(page[i].load()==p){page[i]=0;word[i]=0;}}
// A faulting access opens its page but keeps the pending words; reclose() shuts such pages again (at every guard(), and
// after each engine copy), so later reads of a word that is still pending fault too.
std::atomic<bool> reopened[slots_n];std::atomic<uint64_t> engine_opens{0},recloses{0};
void reclose(){for(int i=0;i<slots_n;i++)if(reopened[i].exchange(false)){uintptr_t p=page[i].load();if(p){mprotect(reinterpret_cast<void*>(p),4096,PROT_NONE);++recloses;}}}
// The engine's own copies of guest memory (stream_buffer) open the guarded pages they cover for the copy and shut them
// after, so the guard stays on for guest reads; they are counted (engine_opens), not reported as faults.
struct EngineRead{uintptr_t pages[8];int n=0;
    EngineRead(const void *src,size_t bytes){if(!enabled || !bytes)return;uintptr_t lo=pg(uintptr_t(src)),hi=pg(uintptr_t(src)+bytes-1);
        for(int i=0;i<slots_n && n<8;i++){uintptr_t q=page[i].load();if(!q || q<lo || q>hi)continue;bool dup=false;for(int k=0;k<n;k++)if(pages[k]==q)dup=true;
            if(!dup){mprotect(reinterpret_cast<void*>(q),4096,PROT_READ|PROT_WRITE);pages[n++]=q;++engine_opens;}}}
    ~EngineRead(){for(int k=0;k<n;k++){bool still=false;for(int i=0;i<slots_n;i++)if(page[i].load()==pages[k])still=true;if(still)mprotect(reinterpret_cast<void*>(pages[k]),4096,PROT_NONE);}}
};
void unguard(uint64_t addr){if(!enabled)return;uintptr_t p=pg(uintptr_t(addr));for(int i=0;i<slots_n;i++)if(page[i].load()==p){open(p);return;}}
int fault(void *a,int w,void *uc){uintptr_t x=uintptr_t(a),p=pg(x);bool mine=false,hit=false;
    uintptr_t near=0;
    for(int i=0;i<slots_n;i++)if(page[i].load()==p){mine=true;uintptr_t e=word[i].load();near=e;if(x>=e && x<e+4)hit=true;}
    if(!mine)return 0;
    ++(hit?exact:other);if(w)++writes;last_addr=x;last_word=near;
#if defined(__aarch64__) && defined(__ANDROID__)
    if(uc){auto &mc=static_cast<ucontext_t*>(uc)->uc_mcontext;last_pc=uintptr_t(mc.pc);uintptr_t lr=uintptr_t(mc.regs[30]);last_lr=lr;
        for(int i=0;i<6;i++)last_x[i]=uintptr_t(mc.regs[i]);
        for(int i=0;i<8;i++){uintptr_t z=0;if(callers[i].load()==lr || callers[i].compare_exchange_strong(z,lr) || callers[i].load()==lr){++caller_hits[i];break;}}}
#endif
    mprotect(reinterpret_cast<void*>(p),4096,PROT_READ|PROT_WRITE);for(int i=0;i<slots_n;i++)if(page[i].load()==p)reopened[i]=true;return 1;}
}
void apply_event(uint64_t addr,uint32_t mode,uint32_t v){
    evguard::unguard(addr);snapshot_invalidate(addr,4);auto ptr=reinterpret_cast<uint32_t*>(addr);
    if(mode==NVN_EVENT_SIGNAL_MODE_ADD)__atomic_fetch_add(ptr,v,__ATOMIC_SEQ_CST);else{need(mode==NVN_EVENT_SIGNAL_MODE_WRITE,"Unknown event mode");__atomic_store_n(ptr,v,__ATOMIC_SEQ_CST);}
}
// Deferred events in recording order; stop at the first whose slot is still in flight (slots retire in submission order).
void apply_ready_events(){
    size_t k=0;for(;k<pending_events.size();++k){const PendingEvent &e=pending_events[k];if(static_cast<const Slot*>(e.slot)->pending)break;apply_event(e.addr,e.mode,e.v);}
    pending_events.erase(pending_events.begin(),pending_events.begin()+k);
}
void retire_slot(Slot &s){
    if(!s.pending)return;
    poolreset::finish(s);
    {CPU_SCOPE(Fence);bool busy=vkGetFenceStatus(cfg.device,s.fence)==VK_NOT_READY;uint64_t b0=busy?timing_clock():0;
     VK(vkWaitForFences(cfg.device,1,&s.fence,VK_TRUE,std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull)));
     if(busy){block_ns[sync_site]+=timing_clock()-b0;++block_calls[sync_site];}}
    ++perf.waits;
    if(s.prof){
        s.prof=false;
        // 栅栏不替代查询可用性检查；按有效位数计算环绕差，只报告完整查询对。
        // Check availability as well as the fence; mask timestamp wrap to valid bits.
        struct Stamp{uint64_t value=0,available=0;};std::vector<Stamp> t(s.prof_used);
        VkResult status=s.prof_used?vkGetQueryPoolResults(cfg.device,s.prof_pool,0,s.prof_used,t.size()*sizeof(Stamp),t.data(),sizeof(Stamp),VK_QUERY_RESULT_64_BIT|VK_QUERY_RESULT_WITH_AVAILABILITY_BIT):VK_SUCCESS;
        const uint64_t mask=timestamp_bits<64?(uint64_t(1)<<timestamp_bits)-1:~0ull;
        double per=properties.limits.timestampPeriod/1000.0,pass_us=0,compute_us=0,span_us=-1;size_t complete=0;
        uint64_t first=0,last=0;
        if(status==VK_SUCCESS || status==VK_NOT_READY)for(size_t i=0;i<s.prof_recs.size();++i){const auto &r=s.prof_recs[i];
            if(!r.complete || r.q0>=t.size() || r.q1>=t.size() || !t[r.q0].available || !t[r.q1].available)continue;
            double us=double((t[r.q1].value-t[r.q0].value)&mask)*per;
            if(!complete)first=t[r.q0].value;last=t[r.q1].value;++complete;
            if(r.compute){compute_us+=us;xbg_logf("NVN GPASS frame=%llu slot=%u ring=%u i=%zu kind=compute us=%.0f cs=%s groups=%u,%u,%u",(unsigned long long)s.prof_frame,s.prof_slot,unsigned(&s-slots),i,us,r.first.c_str(),r.x,r.y,r.z);}
            else{pass_us+=us;xbg_logf("NVN GPASS frame=%llu slot=%u ring=%u i=%zu kind=pass us=%.0f %ux%u att=%u fmt=%u draws=%u verts=%llu first=%s last=%s mixed=%u dz=%u end=L%d",(unsigned long long)s.prof_frame,s.prof_slot,unsigned(&s-slots),i,us,r.w,r.h,r.att,r.fmt,r.draws1-r.draws0,(unsigned long long)(r.verts1-r.verts0),r.first.empty()?"builtin-clear/no-game-draw":r.first.c_str(),r.last.empty()?"builtin-clear/no-game-draw":r.last.c_str(),unsigned(r.mixed),unsigned(r.dz),r.end_line);}
        }
        if(complete)span_us=double((last-first)&mask)*per;
        xbg_logf("NVN GPASS frame=%llu slot=%u ring=%u summary recorded=%zu complete=%zu skipped=%u queries=%u result=%d pass_us=%.0f compute_us=%.0f span_us=%.0f",(unsigned long long)s.prof_frame,s.prof_slot,unsigned(&s-slots),s.prof_recs.size(),complete,s.prof_skipped,s.prof_used,int(status),pass_us,compute_us,span_us);
    }
    if(s.timestamps){uint64_t t[2]{};if(vkGetQueryPoolResults(cfg.device,s.timestamps,0,2,sizeof(t),t,8,VK_QUERY_RESULT_64_BIT)==VK_SUCCESS && t[1]>=t[0]){uint64_t mask=timestamp_bits<64?(uint64_t(1)<<timestamp_bits)-1:~0ull;const uint64_t ns=uint64_t(double((t[1]-t[0])&mask)*properties.limits.timestampPeriod);perf.gpu_ns+=ns;++perf.gpu_samples;hud::gpu_add(s.hud_frame,ns);if(chunk::diag)chunk::gpu_span(s.serial,t[0],t[1]);}else if(chunk::diag)chunk::gpu_span(s.serial,0,0);}
    else if(chunk::diag)chunk::gpu_span(s.serial,0,0);   // an empty span keeps the submission order moving
    CPU_SCOPE(Cleanup);uint64_t c0=timing_clock();
    // One readback per occlusion pool (the fence has signalled, so every used query is available).
    {static std::vector<uint64_t> results;size_t used=s.occlusion_used;results.assign(used,0);
     if(s.query_copied==used && used){s.query_results.invalidate();memcpy(results.data(),s.query_results.mapped,used*8);}
     else for(size_t i=0;i*256<used;i++){uint32_t n=uint32_t(std::min<size_t>(256,used-i*256));if(vkGetQueryPoolResults(cfg.device,s.occlusion_pools[i],0,n,n*sizeof(uint64_t),results.data()+i*256,sizeof(uint64_t),VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS)for(uint32_t k=0;k<n;k++)results[i*256+k]=0;}
     s.query_copied=0;
     for(size_t i=0;i<s.query_refs.size();i++){auto e=epochs.find(s.query_refs[i].first);if(e==epochs.end())continue;uint64_t a=s.query_refs[i].second;
         if(a>=e->second.base && a<e->second.size()){auto &q=e->second.q[a-e->second.base];q.value=i<used?results[i]:0;q.known=true;}}
     s.query_refs.clear();for(auto &e:epochs)e.second.advance_known();}
    for(auto &r:pending_reports)if(r.slot==&s && !r.ts_known){uint64_t v=0;if(vkGetQueryPoolResults(cfg.device,r.ts,r.ts_index,1,sizeof(v),&v,sizeof(v),VK_QUERY_RESULT_64_BIT)==VK_SUCCESS)r.ts_value=v;r.ts_known=true;}
    s.occlusion_used=0;s.timestamp_used=0;uint64_t c1=timing_clock();
    if(!resolving_pending){resolve_slot_writebacks(&s);resolve_known_reports();
        bool waiting=false;for(auto &r:pending_reports)if(r.slot==&s)waiting=true;if(!waiting)publish_completed(std::max(completed.load(),s.covers));}
    uint64_t c2=timing_clock();while(s.waiters.n.load())std::this_thread::yield();VK(vkResetFences(cfg.device,1,&s.fence));   // 栅栏已发信号，等待者马上返回 | the fence has signalled, so waiters return at once
    for(auto &f:s.framebuffers)vkDestroyFramebuffer(cfg.device,f.second,nullptr);s.framebuffers.clear();
    for(auto &v:s.texel_views)vkDestroyBufferView(cfg.device,v.second,nullptr);s.texel_views.clear();
    uint64_t c3=timing_clock();s.retire.run();release_descriptors(s);uint64_t c4=timing_clock();
    perf.arena_peak=std::max<uint64_t>(perf.arena_peak,s.stream.peak+s.readback.peak);s.stream.peak=s.readback.peak=0;
    s.stream.reset();s.readback.reset();
    // Every set is fully rewritten before use, so sets are recycled instead of resetting pools (vkAllocateDescriptorSets cost ~15 us/set on Maleoon).
    for(auto &u:s.used_sets){auto &sp=s.spare_sets[u.first];sp.insert(sp.end(),u.second.begin(),u.second.end());u.second.clear();}s.set_cache.clear();
    cleanup_ns[0]+=c1-c0;cleanup_ns[1]+=c2-c1;cleanup_ns[2]+=c3-c2;cleanup_ns[3]+=c4-c3;cleanup_ns[4]+=timing_clock()-c4;
    s.pending=false;s.xview=false;
    if(!resolving_pending)apply_ready_events();   // after this slot's writebacks; inside resolve_pending its own copy runs first
}
Slot &recording_slot(){
    Slot &s=slots[slot_index];
    if(!s.recording){
        {SiteScope site(SITE_RING,true);retire_slot(s);}
        // From here on this slot reuses its readback arena while the other slot, still in flight, may read it through pending
        // views (xview): its GPU reads then race the CPU copies of this submission.
        // [DOOM r1] With 3 slots either newer slot may be such a reader (both were recorded while this slot results were pending);
        // both are reused, so retired, before this slot is reused again, so guarding for this one recording still suffices.
        {bool busy=false,race=false;for(unsigned k=1;k<slot_count;k++){const Slot &o=ring_slot(k);if(o.pending){busy=true;if(o.xview)race=true;}}if(race)++xview_races;
         s.guard.clear();if(busy && xview_guard && !ab_off("xguard"))s.guard.swap(s.viewed);s.viewed.clear();s.pro_ops.clear();s.pro_images.clear();s.pro_desw.clear();}   // [ETERNAL] pro_desw: gpudesw
        // Pending writebacks still read this slot's readback arena; finish them before trimming.
        for(auto &w:pending_writebacks)if(w.slot==&s){++perf.why_slot;resolve_pending();break;}
        {const size_t sc=s.stream.chunks.size();s.stream.trim();if(s.stream.chunks.size()!=sc)++desc_stream_gen[slot_index];}   // [ETERNAL] a destroyed stream chunk may come back under the same VkBuffer handle: DM_GFX_DESC_REUSE variants of this slot older than that are dropped
        s.readback.keep_chunks=s.guard.empty()?1:s.readback.chunks.size();s.readback.trim();
        if(texel_memo_enabled && (slot_serial&15)<slot_count)texel_evict(slot_index,false);   // this slot's copies: its previous submission retired (each ring slot once per 16 serials)
        if(!s.cmd){if(slot_pools_enabled){VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cp.queueFamilyIndex=cfg.queue_family;VK(vkCreateCommandPool(cfg.device,&cp,nullptr,&s.pool));}
            VkCommandBufferAllocateInfo a{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};a.commandPool=s.pool?s.pool:command_pool;a.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;a.commandBufferCount=1;VK(vkAllocateCommandBuffers(cfg.device,&a,&s.cmd));}
        s.readback.cached=readback_cached;
        if(!s.fence){VkFenceCreateInfo f{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};VK(vkCreateFence(cfg.device,&f,nullptr,&s.fence));}
        if(!s.timestamps && timestamp_bits){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=2;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&s.timestamps));}
        bind_cache_reset();if(s.pool){if(s.reset_queued){poolreset::finish(s);s.reset_queued=false;if(s.reset_result==VK_TIMEOUT)xbg_fatalf("The GPU did not finish this slot's work within %llu ms (fence wait timed out), so the device is hung",(unsigned long long)(std::max<uint64_t>(cfg.fence_timeout_ns,10000000000ull)/1000000ull));else VK(s.reset_result);}else VK(vkResetCommandPool(cfg.device,s.pool,0));}else{VK(vkResetCommandBuffer(s.cmd,0));if(s.pro)VK(vkResetCommandBuffer(s.pro,0));}VkCommandBufferBeginInfo b{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};b.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;VK(vkBeginCommandBuffer(s.cmd,&b));
        if(s.timestamps){vkCmdResetQueryPool(s.cmd,s.timestamps,0,2);vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,s.timestamps,0);}
        s.recording=true;s.ops=0;s.zc_serial=slot_serial;
        const uint64_t frame=stats.presents.load()+1;
        if(pass_prof_enabled && timestamp_bits){
            if(stats.presents.load()>=pass_prof_next && stats.presents.load()<pass_prof_until && pass_prof_frame!=frame){pass_prof_frame=frame;pass_prof_next=stats.presents.load()+pass_prof_period;pass_prof_queries=pass_prof_slots=pass_prof_skipped_slots=0;}
            if(frame==pass_prof_frame){
                if(pass_prof_slots<pass_prof_slot_limit){
                    if(!s.prof_pool){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=pass_prof_query_limit;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&s.prof_pool));}
                    vkCmdResetQueryPool(s.cmd,s.prof_pool,0,pass_prof_query_limit);s.prof=true;s.prof_used=0;s.prof_recs.clear();s.prof_open=-1;s.prof_skipped=0;s.prof_frame=frame;s.prof_slot=pass_prof_slots++;
                }else ++pass_prof_skipped_slots;
            }
        }
        // Order against work of earlier submissions on this queue.
        {VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);barrier_seq=write_seq;}
        for(auto q:s.occlusion_pools)vkCmdResetQueryPool(s.cmd,q,0,256);
        for(auto q:s.timestamp_pools)vkCmdResetQueryPool(s.cmd,q,0,64);
    }
    return s;
}
// Submit the recording slot. With wait, block until all submitted work is done.
extern int in_descriptors;int desc_submit_site=-1;   // sync site of the last submission inside descriptors() (desc_abandon's log)
static _Unwind_Reason_Code bt_step(struct _Unwind_Context *c,void *arg){auto *v=static_cast<std::vector<uintptr_t>*>(arg);v->push_back(_Unwind_GetIP(c));return v->size()<14?_URC_NO_REASON:_URC_END_OF_STACK;}
void submit_slots(bool wait){
    if(in_descriptors){desc_submit_site=sync_site;static int n=0;if(n++<6){std::vector<uintptr_t> f;_Unwind_Backtrace(bt_step,&f);char line[900];int at=snprintf(line,sizeof line,"NVN submit inside descriptors() site=%d wait=%d bt:",sync_site,int(wait));
        for(uintptr_t a:f){Dl_info di;if(dladdr((void*)a,&di)&&di.dli_fname)at+=snprintf(line+at,sizeof line-at," %s+%#lx",strrchr(di.dli_fname,'/')?strrchr(di.dli_fname,'/')+1:di.dli_fname,(unsigned long)(a-(uintptr_t)di.dli_fbase));if(at>800)break;}
        xbg_logf("%s",line);}}
    Slot &s=slots[slot_index];
    if(s.recording){
        if(open_pass.cmd==s.cmd){unsigned saved=cur_op;cur_op=60;end_open_pass();cur_op=saved;}barrier_seq=0;
        // Occlusion results: GPU copies them into mapped memory (vkGetQueryPoolResults is slow on this driver).
        s.query_copied=0;if(s.occlusion_used){size_t used=s.occlusion_used;s.query_results=s.readback.alloc(used*8);
            for(size_t i=0;i*256<used;i++){uint32_t n=uint32_t(std::min<size_t>(256,used-i*256));vkCmdCopyQueryPoolResults(s.cmd,s.occlusion_pools[i],0,n,s.query_results.buffer,s.query_results.offset+i*256*8,8,VK_QUERY_RESULT_64_BIT);}
            VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};hb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;hb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&hb,0,nullptr,0,nullptr);
            s.query_copied=used;}
        if(storage_unbarriered){storage_unbarriered=false;full_barrier(s.cmd);VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};hb.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;hb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(s.cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&hb,0,nullptr,0,nullptr);}
        if(s.timestamps)vkCmdWriteTimestamp(s.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,s.timestamps,1);
        VK(vkEndCommandBuffer(s.cmd));
        VkCommandBuffer cbs[2]{s.cmd,VK_NULL_HANDLE};uint32_t ncb=1;
        if(!s.pro_ops.empty() || !s.pro_images.empty()){
            if(!s.pro){VkCommandBufferAllocateInfo pa{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};pa.commandPool=s.pool?s.pool:command_pool;pa.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;pa.commandBufferCount=1;VK(vkAllocateCommandBuffers(cfg.device,&pa,&s.pro));}
            VkCommandBufferBeginInfo pb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};pb.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;VK(vkBeginCommandBuffer(s.pro,&pb));
            // Earlier submissions first (the other slot still reads these ranges), then the copies, then this submission.
            VkMemoryBarrier before{VK_STRUCTURE_TYPE_MEMORY_BARRIER};before.srcAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;before.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
            VkPipelineStageFlags before_dst=VK_PIPELINE_STAGE_TRANSFER_BIT;if(!s.pro_desw.empty()){before_dst|=VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;before.dstAccessMask|=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT;}   // [ETERNAL] gpudesw dispatches
            vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,before_dst,0,1,&before,0,nullptr,0,nullptr);
            for(const auto &op:s.pro_ops){VkBufferCopy r{op.src_off,op.dst_off,op.size};vkCmdCopyBuffer(s.pro,op.src,op.dst,1,&r);}
            gpudesw::prologue(s,s.pro);   // [ETERNAL] de-swizzle into the staging buffers the image copies below read (compute write -> transfer read barrier)
            // gfx-upload-prologue：所有图像一道屏障转成传输目标、各自拷贝、再一道屏障回到 GENERAL。
            // gfx-upload-prologue: one barrier takes every image to a transfer destination, the copies, then one barrier back to GENERAL.
            if(!s.pro_images.empty()){
                std::vector<VkImageMemoryBarrier> ib(s.pro_images.size(),VkImageMemoryBarrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER});
                for(size_t i=0;i<ib.size();i++){const auto &u=s.pro_images[i];auto &b=ib[i];b.oldLayout=u.from;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.image=u.image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
                    b.subresourceRange={u.aspects,0,u.levels,0,u.layers};b.srcAccessMask=u.from==VK_IMAGE_LAYOUT_UNDEFINED?0:VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;}
                vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,uint32_t(ib.size()),ib.data());
                for(const auto &u:s.pro_images)vkCmdCopyBufferToImage(s.pro,u.buffer,u.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,uint32_t(u.copies.size()),u.copies.data());
                for(auto &b:ib){b.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;}
                vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,uint32_t(ib.size()),ib.data());
                s.pro_images.clear();}
            VkMemoryBarrier after{VK_STRUCTURE_TYPE_MEMORY_BARRIER};after.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;after.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
            vkCmdPipelineBarrier(s.pro,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&after,0,nullptr,0,nullptr);
            VK(vkEndCommandBuffer(s.pro));cbs[0]=s.pro;cbs[1]=s.cmd;ncb=2;s.pro_ops.clear();}
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=ncb;si.pCommandBuffers=cbs;
        {CPU_SCOPE(Submit);VK(vkQueueSubmit(cfg.queue,1,&si,s.fence));}++submit_by[sync_site];poolreset::queue(s);
        s.recording=false;s.pending=true;s.covers=submitted;s.serial=slot_serial;s.hud_frame=hud::frame.load(std::memory_order_relaxed);slot_index=slot_index+1<slot_count?slot_index+1:0;++perf.submits;snapshot_reset();++slot_serial;
        pending_events.insert(pending_events.end(),recording_events.begin(),recording_events.end());recording_events.clear();
    }
    if(wait)for(unsigned k=0;k<slot_count;k++)retire_slot(ring_slot(k));   // oldest first: writebacks land in submission order
}
// Pipelines persist across launches (the driver validates the header and
// ignores incompatible data), so later launches skip shader compilation.
size_t pipelines_unsaved=0;uint64_t pipeline_save_frame=0;constexpr uint64_t compile_ns=2000000;
std::string pipeline_cache_path(){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');return (cut==std::string::npos?dir:dir.substr(0,cut))+"/vk-pipeline-cache.bin";}
std::vector<uint8_t> load_pipeline_cache(){
    std::vector<uint8_t> data;FILE *f=fopen(pipeline_cache_path().c_str(),"rb");if(!f)return data;
    fseek(f,0,SEEK_END);long n=ftell(f);fseek(f,0,SEEK_SET);
    if(n>32 && n<(256l<<20)){data.resize(size_t(n));if(fread(data.data(),1,data.size(),f)!=data.size())data.clear();}
    fclose(f);
    if(data.size()>=32){uint32_t header[4];memcpy(header,data.data(),16);if(header[1]!=1 || header[2]!=properties.vendorID || header[3]!=properties.deviceID || memcmp(data.data()+16,properties.pipelineCacheUUID,16))data.clear();}
    xbg_logf("NVN pipeline cache load bytes=%zu",data.size());return data;
}
// The cache is written by its own thread: a save serializes the whole cache (17.7 MB on the Redmi K50 Ultra) and writes
// it, which ran on the graphics thread every 300 frames while pipelines were new. Marker gfx-sync-cache-save = '1' saves on
// the graphics thread as before. Only real compiles count as unsaved: a creation under 2 ms came from the driver's cache,
// and with a warm cache each start counted its ~200 warm-up builds as new and rewrote the cache about six times.
bool sync_cache_save=false;std::thread cache_saver;std::atomic<bool> cache_save_busy{false};
void write_pipeline_cache(size_t unsaved){
    uint64_t t0=timing_clock();size_t n=0;bool ok=false;
    if(vkGetPipelineCacheData(cfg.device,pipeline_cache,&n,nullptr)==VK_SUCCESS && n){std::vector<uint8_t> data(n);
        if(vkGetPipelineCacheData(cfg.device,pipeline_cache,&n,data.data())==VK_SUCCESS){std::string path=pipeline_cache_path(),tmp=path+".tmp";
            if(FILE *f=fopen(tmp.c_str(),"wb")){ok=fwrite(data.data(),1,n,f)==n;ok=fclose(f)==0&&ok;if(ok)ok=rename(tmp.c_str(),path.c_str())==0;}}}
    xbg_logf("NVN pipeline cache save bytes=%zu new=%zu ok=%d ms=%.1f on=%s",n,unsaved,int(ok),double(timing_clock()-t0)/1e6,sync_cache_save?"graphics":"saver");
}
void cache_save_join(){if(cache_saver.joinable())cache_saver.join();}
void save_pipeline_cache(){
    if(!pipeline_cache || !pipelines_unsaved || cache_save_busy.load())return;
    warm::flush();const size_t unsaved=pipelines_unsaved;pipelines_unsaved=0;
    if(sync_cache_save){write_pipeline_cache(unsaved);return;}
    cache_save_join();cache_save_busy=true;
    cache_saver=std::thread([unsaved]{setpriority(PRIO_PROCESS,0,10);write_pipeline_cache(unsaved);cache_save_busy=false;});
}
extern bool tex_dirty;extern uint64_t tex_dirty_tracked,tex_dirty_checks,tex_dirty_changed;extern uint64_t hash_site_bytes[4],hash_site_calls[4];extern std::map<int,uint64_t> pass_end_lines;extern uint64_t read_break_why[8],depth_feedback_reads;namespace zc{extern int enabled;extern uint64_t hits,sticky_misses,align_misses,pending_misses,mapped_bytes;void lifecycle_stats();}
namespace zc{void miss_report(double f);}   // [ETERNAL snap-reasons] NVN PERF snap-miss line
int snap_trim_mode();int snap_front_mode();extern uint64_t snap_front_early,snap_sub_views,snap_sub_bytes,snap_trim_binds,snap_trim_saved,snap_trim_scans,snap_trim_scan_idx,snap_trim_full;
extern uint64_t guest_barriers_skipped,storage_chained,storage_merges,barriers_avoided,pro_copies,partial_blocks,partial_bytes,partial_uploads,partial_prologue,gpu_indirect_draws,gpu_indirect_fallbacks,gpu_indirect_cpu;   // texture checks through the dirty tracker (get_image)
// 3D 画面加亮的读数（定义在 dispatch 前的 namespace bright）
// Readings of the 3D picture brightening (defined in namespace bright before dispatch)
namespace bright{extern bool enabled;extern uint64_t applied;extern float last_k;}
// [ETERNAL fix2/holes] hole-hunt counters (NVN PERF holes, per window): pre = depth-only draws, eq = EQUAL-test draws, eq_nomatch = EQUAL draws whose raster / viewport / scissor state equals no depth-only draw of the frame on the same depth image (by field), a2c = draws with alpha-to-coverage on, a2c_off = of those turned off on a 1-sample pass (DM_GFX_HOLES_FIX bit 2), restart_list = draws with primitive restart on a list topology (Vulkan does not restart lists), bypass_overwrite = GS-bypass records written twice in one frame (diff = with another list), nontrivial = records of draws with instances != 1 / base instance != 0, extra_lists / inst_replay = bypass replays made by bits 8 / 4.
namespace holes_dx{uint64_t pre=0,eq=0,eq_nomatch=0,a2c=0,a2c_off=0,restart_list=0,byp_over=0,byp_over_diff=0,byp_nontriv=0,byp_extra=0,byp_inst=0,eq_bias=0;uint64_t nomatch_field[10]={};}
void perf_frame(){
    {const uint64_t d=slot_serial-chunk::frame_serial;if(chunk::frame_serial && d)chunk::subs_ema+=(double(std::min<uint64_t>(d,512))-chunk::subs_ema)*0.1;chunk::frame_serial=slot_serial;}   // [ETERNAL] submissions this frame
    {texel_distinct+=texel_frame_keys.size();for(auto k:texel_frame_keys)if(texel_prev_keys.count(k))++texel_reused;texel_prev_keys.swap(texel_frame_keys);texel_frame_keys.clear();}
    if(completion_wait_enabled)fold_completion_wait_stats();
    if(perf_frame_timed)++perf_timed_frames;perf_frame_timed=perf_sample && stats.presents.load()%perf_sample==0;   // the next frame
    {bool was=ab_frame_on;ab_frame_on=ab_enabled();tls_gate=!ab_off("tlsgate");img_fast=!ab_off("imgfast");if(was!=ab_frame_on && ab_period>0){perf=Perf{};perf.window_start=timing_clock();set_cache_hits=set_cache_misses=0;chunk::end_cuts=chunk::mid_cuts=chunk::not_ready=chunk::checks=chunk::busy_ticks=chunk::budget_short=chunk::open_short=chunk::mid_open=chunk::guest_submits=chunk::guest_ns=chunk::guest_max_ns=0;return;}}
    pipelines_unsaved+=size_t(warm::compiled.exchange(0));warm::tick(stats.presents.load());   // [ETERNAL] new list records reach the disk even when no pipeline compiled slowly (cache hits < 2 ms never counted as unsaved)
    if(pipelines_unsaved && stats.presents.load()>=pipeline_save_frame+300){pipeline_save_frame=stats.presents.load();save_pipeline_cache();}
    uint64_t now=timing_clock();if(!perf.window_start){perf.window_start=now;perf.frames=0;return;}
    if(++perf.frames<60)return;
    double wall=double(now-perf.window_start)/1e6,f=double(perf.frames);
    if(poolreset::enabled){xbg_logf("NVN PERF poolreset queued=%.2f waits=%.2f wait_ms=%.3f",poolreset::queued/f,poolreset::waits/f,poolreset::wait_ns/1e6/f);poolreset::queued=poolreset::waits=poolreset::wait_ns=0;}
    // [ETERNAL gpu-sync] ring = fence waits for a slot to be reused (the "ring=ms/calls" of the sync line below, cleared there), depth is fixed at 2
    xbg_logf("NVN PERF ring depth=%u fence_wait_ms=%.2f waits=%.2f (DM_GFX_SLOTS)",ring_depth_note(),block_ns[SITE_RING]/1e6/f,block_calls[SITE_RING]/f);
    if(cond_ops || cond_draws || cond_left_open){xbg_logf("NVN PERF condrender mode=%d conditions=%.1f draws_inside=%.1f skipped=%.1f gpu=%.1f stale=%.1f left_open=%llu total_draws_inside=%llu",condr::mode,cond_ops/f,cond_draws/f,cond_skipped/f,cond_gpu/f,cond_stale/f,(unsigned long long)cond_left_open,(unsigned long long)cond_draws_total);cond_ops=cond_draws=cond_skipped=cond_gpu=cond_stale=0;}
    if(disp_lazy || disp_lazy_chain || disp_host_gated){xbg_logf("NVN PERF dispatch_lazy mode=%d lazy=%.1f chained_barrier=%.1f host_barrier_gated=%.1f",dispatch_lazy_mode(),disp_lazy/f,disp_lazy_chain/f,disp_host_gated/f);disp_lazy=disp_lazy_chain=disp_host_gated=0;}
    const double tf=perf_timed_frames?double(perf_timed_frames):1.0;   // parts and descriptor timers come from the timed frames only
    xbg_logf("NVN PERF v=1 sync=%d frames=%llu wall_ms=%.1f fps=%.2f submit_cpu_ms=%.2f present_cpu_ms=%.2f gpu_ms=%.2f gpu_samples=%llu submits=%.2f waits=%.2f sync_wb=%llu sync_rb=%llu sync_q=%llu ops=%.1f folded=%.1f passes=%.1f draws=%.1f dispatches=%.1f why=w%llu/p%llu/a%llu(%llu,%llu,%llu,%llu,%llu,%llu|%llu,%llu,%llu,%llu)/c%llu/f%llu/s%llu views=%llu snap_hit=%llu snap_miss=%llu snap_mb=%.1f arena_peak_mb=%.1f pipelines=%zu layouts=%zu samplers=%zu passes=%zu images=%zu host_segments=%zu host_mb=%.1f",
        int(sync_mode),(unsigned long long)perf.frames,wall,f*1000.0/wall,double(perf.submit_cpu_ns)/1e6/f,double(perf.present_cpu_ns)/1e6/f,perf.gpu_samples?double(perf.gpu_ns)/1e6/f:-1.0,(unsigned long long)perf.gpu_samples,
        double(perf.submits)/f,double(perf.waits)/f,(unsigned long long)perf.sync_writeback,(unsigned long long)perf.sync_readback,(unsigned long long)perf.sync_query,double(perf.ops)/f,double(perf.folded_clears)/f,double(perf.passes)/f,double(perf.draws)/f,double(perf.dispatches)/f,
        (unsigned long long)perf.why_wait,(unsigned long long)perf.why_poll,(unsigned long long)perf.why_access,(unsigned long long)perf.access_by[1],(unsigned long long)perf.access_by[2],(unsigned long long)perf.access_by[3],(unsigned long long)perf.access_by[4],(unsigned long long)perf.access_by[5],(unsigned long long)perf.access_by[6],(unsigned long long)perf.access_by[8],(unsigned long long)perf.access_by[9],(unsigned long long)perf.access_by[10],(unsigned long long)perf.access_by[11],(unsigned long long)perf.why_cmdwait,(unsigned long long)perf.why_finish,(unsigned long long)perf.why_slot,(unsigned long long)perf.pending_views,(unsigned long long)perf.snapshot_hits,(unsigned long long)perf.snapshot_misses,double(perf.snapshot_bytes)/1048576.0,double(perf.arena_peak)/1048576.0,perf_counts().pipelines,perf_counts().layouts,perf_counts().samplers,perf_counts().passes,perf_counts().images,perf_counts().host_segments,double(perf_counts().host_bytes)/1048576.0);
    if(!timing_active){
        static const char *names[]={"other","draw","dispatch","descriptor","pass","buffer","pipeline","submit","fence","present","cleanup","hash","image","log","program","cpuwrite","snapshot"};
        // [ETERNAL] A live profile recreates `timing` in the middle of a window: a counter whose calls grew past the old baseline while
        // its time had not gave unsigned-underflowed parts (~3e11 ms). The baselines are dropped with the recorder (timing_gen), and
        // per counter whenever calls or time went back; such a window is marked reset=1 (it covers only the time since).
        static uint64_t seen_gen=0;const bool reset=seen_gen!=timing_gen;if(reset){for(auto &b:perf_timing_before)b=XbgCpuTiming::Counter{};seen_gen=timing_gen;}
        char line[1024];int at=snprintf(line,sizeof(line),"NVN PERF parts_ms_per_frame timed=%llu reset=%d",(unsigned long long)perf_timed_frames,int(reset));
        uint64_t tot_calls=0;
        for(unsigned i=0;i<XbgCpuTiming::Count && at<int(sizeof(line))-48;i++){const auto &c=timing.counters[i];if(c.calls<perf_timing_before[i].calls || c.exclusive_ns<perf_timing_before[i].exclusive_ns)perf_timing_before[i]=XbgCpuTiming::Counter{};uint64_t ns=c.exclusive_ns-perf_timing_before[i].exclusive_ns,calls=c.calls-perf_timing_before[i].calls;tot_calls+=calls;at+=snprintf(line+at,sizeof(line)-at," %s=%.2f/%.1f",names[i],double(ns)/1e6/tf,double(calls)/tf);perf_timing_before[i]=c;}
        // [ETERNAL][measure] A0: what the sampling itself costs per frame of the window (2 clock reads per scope call x the measured clock read, spread over all frames),
        // so a device run shows it stays under ~0.2 ms. With the default sample (32, no marker / env) a window over DM_GFX_PERF_BUDGET_US (default 200; 0 = never adapt) doubles
        // the interval up to 64: 6000 draws x ~25 scopes at 32 would otherwise cost ~0.3 ms/frame. Switches: marker gfx-perf-sample / DM_GFX_PERF_SAMPLE (explicit = fixed).
        {static double clk_ns=0;static long budget_us=-1;static bool autosample=false;
         if(clk_ns==0){uint64_t t0=timing_clock(),x=0;for(int k=0;k<2000;k++)x+=timing_clock();clk_ns=std::max(1.0,double(timing_clock()-t0)/2000.0);(void)x;
            const char *b=getenv("DM_GFX_PERF_BUDGET_US");budget_us=b?atol(b):200;autosample=perf_sample==32 && !getenv("DM_GFX_PERF_SAMPLE") && budget_us>0;
            xbg_logf("NVN perf sample cost model: clock read %.0f ns, DM_GFX_PERF_BUDGET_US=%ld adapt=%d (sample %u)",clk_ns,budget_us,int(autosample),perf_sample);}
         const double est=double(tot_calls)*2.0*clk_ns/1e6/f;
         at+=snprintf(line+at,sizeof(line)-at," sample=%u est_cost_ms=%.3f",perf_sample,est);
         if(autosample && perf_sample && perf_sample<64 && est*1000.0>double(budget_us)){perf_sample*=2;xbg_logf("NVN perf sample interval -> %u (estimated %.3f ms/frame over DM_GFX_PERF_BUDGET_US=%ld)",perf_sample,est,budget_us);}}
        xbg_logf("%s",line);
    }
    xbg_logf("NVN PERF storage_snapshots_per_frame=%.1f union_mb_per_frame=%.2f",storage_snap_count/f,storage_pages.size()*4096.0/1048576.0/tf);storage_pages.clear();storage_snap_count=0;
    xbg_logf("NVN PERF wtrack copied_kb_per_frame=%.1f dirty_pages_per_frame=%.1f mismatches=%llu fallbacks=%llu",wtrack::copied_bytes/1024.0/f,wtrack::dirty_pages/f,(unsigned long long)wtrack::mismatches,(unsigned long long)wtrack::fallbacks);wtrack::copied_bytes=wtrack::dirty_pages=0;
    xbg_logf("NVN PERF uniform_trimmed_bindings=%llu snap_mb_per_frame other=%.2f vertex=%.2f index=%.2f storage=%.2f texel=%.2f uniform=%.2f requested vertex=%.2f index=%.2f storage=%.2f",(unsigned long long)uniform_trimmed,snap_site_bytes[0]/1048576.0/f,snap_site_bytes[1]/1048576.0/f,snap_site_bytes[2]/1048576.0/f,snap_site_bytes[3]/1048576.0/f,snap_site_bytes[4]/1048576.0/f,snap_site_bytes[5]/1048576.0/f,snap_site_req[1]/1048576.0/f,snap_site_req[2]/1048576.0/f,snap_site_req[3]/1048576.0/f);for(auto &b:snap_site_bytes)b=0;for(auto &b:snap_site_req)b=0;
    xbg_logf("NVN PERF quad_rewrites=%llu warp_rewrites=%llu ldc_folds=%llu temps_forwarded=%llu nan_minmax=%llu",(unsigned long long)quad_rewrites.load(std::memory_order_relaxed),(unsigned long long)warp_rewrites.load(std::memory_order_relaxed),(unsigned long long)ldc_folds.load(std::memory_order_relaxed),(unsigned long long)temps_forwarded.load(std::memory_order_relaxed),(unsigned long long)nan_minmax_swaps.load(std::memory_order_relaxed));
    xbg_logf("NVN PERF gpu-ports ldc_canon=%llu canon_merges=%llu f2i_notrunc=%llu psize_modules=%llu nan_sat_kept=%llu lazy_clear folded=%.2f flushed=%.2f appended=%.2f clear_attachments=%.2f",(unsigned long long)gp_canon.load(std::memory_order_relaxed),(unsigned long long)gp_canon_merges.load(std::memory_order_relaxed),(unsigned long long)gp_f2i.load(std::memory_order_relaxed),(unsigned long long)gp_psize.load(std::memory_order_relaxed),(unsigned long long)gp_nan_sat_kept.load(std::memory_order_relaxed),gp_lazy_folded/f,gp_lazy_flushed/f,gp_lazy_appended/f,gp_clear_att/f);gp_lazy_folded=gp_lazy_flushed=gp_lazy_appended=gp_clear_att=0;
    xbg_logf("NVN PERF snapfront front_hits=%.1f map_hits=%.1f invalidations=%.1f erased=%.1f fast_skips=%.1f",snap_front_hits/f,snap_map_hits/f,snap_invalidations/f,snap_invalidated/f,snap_fast_skips/f);snap_fast_skips=0;zc::miss_report(f);
    if(snap_trim_mode() || snap_front_mode()){xbg_logf("NVN PERF snap-trim mode=%d trimmed_binds=%.1f saved_mb=%.2f untrimmed_binds=%.1f index_scans=%.1f scanned_kidx=%.1f | front mode=%d early_hits=%.1f sub_views=%.1f sub_mb=%.2f",snap_trim_mode(),snap_trim_binds/f,snap_trim_saved/1048576.0/f,snap_trim_full/f,snap_trim_scans/f,snap_trim_scan_idx/1000.0/f,snap_front_mode(),snap_front_early/f,snap_sub_views/f,snap_sub_bytes/1048576.0/f);snap_trim_binds=snap_trim_saved=snap_trim_full=snap_trim_scans=snap_trim_scan_idx=snap_front_early=snap_sub_views=snap_sub_bytes=0;}xbg_logf("NVN PERF textures bc_native=%llu bc_decoded=%llu live_images=%.1fMB bc_images=%.1fMB bc_payload=%.1fMB",(unsigned long long)native_bc_images,(unsigned long long)decoded_bc_images,image_bytes_live/1048576.0,bc_image_bytes_live/1048576.0,bc_data_bytes_live/1048576.0);snap_front_hits=snap_map_hits=snap_invalidations=snap_invalidated=0;
    if(bright::enabled){xbg_logf("NVN PERF bright applied=%.2f k=%.2f",bright::applied/f,bright::last_k);bright::applied=0;}
    if(holes_dx::pre || holes_dx::eq || holes_dx::a2c || holes_dx::restart_list || holes_dx::byp_over){using namespace holes_dx;xbg_logf("NVN PERF holes pre=%.1f eq=%.1f eq_nomatch=%.1f[mode=%.1f cull=%.1f front=%.1f bias=%.1f clamp=%.1f discard=%.1f bounds=%.1f vp=%.1f sc=%.1f nopre=%.1f] a2c=%.1f a2c_off=%.1f restart_list=%.1f bypass_overwrite=%.1f diff=%.1f nontrivial=%.1f extra_lists=%.1f inst_replay=%.1f eq_bias=%.1f",pre/f,eq/f,eq_nomatch/f,nomatch_field[0]/f,nomatch_field[1]/f,nomatch_field[2]/f,nomatch_field[3]/f,nomatch_field[4]/f,nomatch_field[5]/f,nomatch_field[6]/f,nomatch_field[7]/f,nomatch_field[8]/f,nomatch_field[9]/f,a2c/f,a2c_off/f,restart_list/f,byp_over/f,byp_over_diff/f,byp_nontriv/f,byp_extra/f,byp_inst/f,eq_bias/f);pre=eq=eq_nomatch=a2c=a2c_off=restart_list=byp_over=byp_over_diff=byp_nontriv=byp_extra=byp_inst=eq_bias=0;memset(nomatch_field,0,sizeof nomatch_field);}
    if(tex_dirty){xbg_logf("NVN PERF texdirty tracked=%.1f checks=%.1f changed=%.1f",tex_dirty_tracked/f,tex_dirty_checks/f,tex_dirty_changed/f);tex_dirty_tracked=tex_dirty_checks=tex_dirty_changed=0;}{char buf[512];int at=0;std::vector<std::pair<uint64_t,int>> v;for(auto &e:pass_end_lines)v.push_back({e.second,e.first});std::sort(v.rbegin(),v.rend());for(size_t i=0;i<v.size() && i<8;i++)at+=snprintf(buf+at,sizeof buf-at," L%d=%.1f",v[i].second,v[i].first/f);pass_end_lines.clear();xbg_logf("NVN PERF pass_end_lines%s read_break layout/written/attach=%.1f/%.1f/%.1f/%.1f depth_feedback_reads=%.1f",at?buf:"",read_break_why[1]/f,read_break_why[2]/f,read_break_why[4]/f,(read_break_why[3]+read_break_why[5]+read_break_why[6]+read_break_why[7])/f,depth_feedback_reads/f);memset(read_break_why,0,sizeof read_break_why);depth_feedback_reads=0;}xbg_logf("NVN PERF hash_sites MB/calls other=%.2f/%.0f texcheck=%.2f/%.0f texel=%.2f/%.0f upload=%.2f/%.0f",hash_site_bytes[0]/f/1048576,hash_site_calls[0]/f,hash_site_bytes[1]/f/1048576,hash_site_calls[1]/f,hash_site_bytes[2]/f/1048576,hash_site_calls[2]/f,hash_site_bytes[3]/f/1048576,hash_site_calls[3]/f);memset(hash_site_bytes,0,sizeof hash_site_bytes);memset(hash_site_calls,0,sizeof hash_site_calls);if(zc::enabled>0){xbg_logf("NVN PERF zerocopy hits=%.1f sticky_miss=%.1f align_miss=%.1f pending_miss=%.1f mapped=%.0fMB",zc::hits/f,zc::sticky_misses/f,zc::align_misses/f,zc::pending_misses/f,zc::mapped_bytes/1048576.0);zc::hits=zc::sticky_misses=zc::align_misses=zc::pending_misses=0;zc::lifecycle_stats();}if(storage_chained || guest_barriers_skipped){xbg_logf("NVN PERF storage-chain reused=%.1f gpu_merges=%.1f prologue_copies=%.1f guest_barriers_skipped=%.1f barriers_avoided=%.1f",storage_chained/f,storage_merges/f,pro_copies/f,guest_barriers_skipped/f,barriers_avoided/f);storage_chained=storage_merges=pro_copies=guest_barriers_skipped=barriers_avoided=0;}if(gpu_indirect_draws || gpu_indirect_fallbacks){xbg_logf("NVN PERF gpu-indirect draws=%.1f fallbacks=%.1f cpu=%.1f",gpu_indirect_draws/f,gpu_indirect_fallbacks/f,gpu_indirect_cpu/f);gpu_indirect_draws=gpu_indirect_fallbacks=gpu_indirect_cpu=0;}if(partial_uploads){xbg_logf("NVN PERF partial-tex uploads=%.1f blocks=%.1f KB=%.1f prologue=%.1f",partial_uploads/f,partial_blocks/f,partial_bytes/f/1024,partial_prologue/f);partial_uploads=partial_blocks=partial_bytes=partial_prologue=0;}
    if(vcache::enabled){xbg_logf("NVN PERF vcache hits=%.1f (%.2fMB) fills=%.1f (%.2fMB) refills=%.2f volatile=%llu untracked=%llu flushes=%llu entries=%zu arena=%.1fMB pools=%d",vcache::hits/f,vcache::hit_bytes/1048576.0/f,vcache::fills/f,vcache::fill_bytes/1048576.0/f,vcache::refills/f,(unsigned long long)vcache::volatiles,(unsigned long long)vcache::untracked,(unsigned long long)vcache::flushes,vcache::live(),vcache::arena_bytes()/1048576.0,[]{int live=0,used=0;uint64_t adds=0;if(nvn_dirty_slot_stats)nvn_dirty_slot_stats(&live,&used,&adds);return used;}());vcache::hits=vcache::hit_bytes=vcache::fills=vcache::fill_bytes=vcache::refills=0;}
    {static uint64_t pm=0,pe=0;xbg_logf("NVN PERF pipelines_new=%llu evicted=%llu warm_hits=%llu created=%llu create_ms=%.1f create_max_ms=%.1f warm_built=%llu warm_failed=%llu warm_ms=%.0f async_skips=%llu async_built=%llu",(unsigned long long)(pipeline_counts.misses-pm),(unsigned long long)(pipeline_counts.evictions-pe),(unsigned long long)warm::hits,(unsigned long long)warm::creates,warm::create_ns/1e6,warm::create_max_ns/1e6,(unsigned long long)warm::built.load(),(unsigned long long)warm::failed.load(),warm::build_ns.load()/1e6,(unsigned long long)warm::async_skips.exchange(0),(unsigned long long)warm::async_built.load());warm::hits=warm::creates=warm::create_ns=warm::create_max_ns=0;pm=pipeline_counts.misses;pe=pipeline_counts.evictions;}
    if(warm::cs_creates || warm::cs_hits){xbg_logf("NVN PERF warm_cs hits=%llu created=%llu create_ms=%.1f create_max_ms=%.1f built=%llu",(unsigned long long)warm::cs_hits,(unsigned long long)warm::cs_creates,warm::cs_create_ns/1e6,warm::cs_create_max_ns/1e6,(unsigned long long)warm::cs_built.load());warm::cs_hits=warm::cs_creates=warm::cs_create_ns=warm::cs_create_max_ns=0;}
    xbg_logf("NVN PERF setcache ab=%d hits=%.1f misses=%.1f template=%.1f plain=%.1f memo_hits=%.1f memo_misses=%.1f memo_front=%.1f why=texel%.1f/simg%.1f/dm%.1f/dynbuf%.1f/store%.1f/default%.1f/slot%.1f/tslot%.1f/unstable%.1f/ssbo_local%.1f bindless=%d draws%.1f/hits%.1f/stored%.1f/hpeek%.1f/speek%.1f/zero%.1f hit_pct=%.0f",int(ab_frame_on),set_cache_hits/f,set_cache_misses/f,template_updates/f,plain_updates/f,desc_memo_hits/f,desc_memo_misses/f,memo_front_hits/f,desc_memo_why[0]/f,desc_memo_why[1]/f,desc_memo_why[2]/f,desc_memo_why[3]/f,desc_memo_why[4]/f,desc_memo_why[5]/f,desc_memo_why[6]/f,desc_memo_why[7]/f,desc_memo_why[9]/f,desc_memo_why[10]/f,int(memo_bindless()),memo_bl[0]/f,memo_bl[1]/f,memo_bl[2]/f,memo_bl[3]/f,memo_bl[4]/f,memo_bl[5]/f,100.0*desc_memo_hits/std::max<double>(1,double(desc_memo_hits+set_cache_hits+set_cache_misses)));desc_memo_hits=desc_memo_misses=memo_front_hits=0;for(auto &w:desc_memo_why)w=0;for(auto &w:memo_bl)w=0;xbg_logf("NVN PERF keydiff shader%.0f pool%.0f ubo%.0f uaddr%.0f size%.0f vp%.0f alpha%.0f drv%.0f tex%.0f samp%.0f saddr%.0f same%.0f new%.0f len%.0f",key_diff[0]/tf,key_diff[1]/tf,key_diff[2]/tf,key_diff[3]/tf,key_diff[4]/tf,key_diff[5]/tf,key_diff[6]/tf,key_diff[7]/tf,key_diff[8]/tf,key_diff[9]/tf,key_diff[10]/tf,key_diff[11]/tf,key_diff[12]/tf,key_diff[13]/tf);for(auto &k:key_diff)k=0;   // per timed frame
    // [ETERNAL] desc_memo_why[3] ("dynbuf") counts every stale hit; split by cause. stale = memo entries found by key but rejected, per frame:
    // ubo = dynamic uniform buffer VkBuffer/order, blk = support/driver block buffer, rev/ident/find = image record revision / texture identity / live image,
    // texel = resident texel copy, stbuf/stoff = read-only storage snapshot landed in another buffer / at another offset, fb = feedback-written image;
    // cold = key not in the memo at all; variant hits/new = DM_GFX_DESC_REUSE entries chosen by the dynamic-buffer signature
    xbg_logf("NVN PERF descstale reuse=%d cold=%.1f stale ubo=%.1f/blk=%.1f/rev=%.1f/ident=%.1f/find=%.1f/texel=%.1f/stbuf=%.1f/stoff=%.1f/fb=%.1f variant hits=%.1f new=%.1f",int(desc_reuse()),desc_memo_cold/f,desc_stale[0]/f,desc_stale[1]/f,desc_stale[2]/f,desc_stale[3]/f,desc_stale[4]/f,desc_stale[5]/f,desc_stale[6]/f,desc_stale[7]/f,desc_stale[8]/f,desc_variant_hits/f,desc_variant_new/f);desc_memo_cold=desc_variant_hits=desc_variant_new=0;for(auto &w:desc_stale)w=0;
    xbg_logf("NVN PERF binds_skipped_per_frame=%.1f xmemo_hits=%.1f drops=%llu bumps=%llu/%llu/%llu/%llu/%llu pinned=%zu/%zu",binds_skipped/f,xmemo_hits/f,(unsigned long long)xmemo_drops,(unsigned long long)memo_bump[0],(unsigned long long)memo_bump[1],(unsigned long long)memo_bump[2],(unsigned long long)memo_bump[3],(unsigned long long)memo_bump[4],memo_pinned[0].size(),memo_pinned[1].size());binds_skipped=0;{char top[160]="";int at=0;bool used[32]={};
     for(int r=0;r<4;r++){int best=-1;for(int k=0;k<32;k++)if(!used[k] && offset_changed_at[k] && (best<0 || offset_changed_at[k]>offset_changed_at[best]))best=k;if(best<0)break;used[best]=true;at+=snprintf(top+at,sizeof(top)-size_t(at),"%s%d:%.1f",r?",":"",best,offset_changed_at[best]/f);}
     xbg_logf("NVN PERF binds set_binds=%.1f offsets_per_bind=%.1f offsets_only=%.1f changed n1=%.1f n2=%.1f n3=%.1f n4+=%.1f at=%s",set_binds/f,set_binds?double(set_bind_offsets)/double(set_binds):0.0,set_binds_offsets_only/f,offset_changes[1]/f,offset_changes[2]/f,offset_changes[3]/f,(offset_changes[4]+offset_changes[5]+offset_changes[6]+offset_changes[7]+offset_changes[8]+offset_changes[9])/f,top);}
    set_binds=set_bind_offsets=set_binds_offsets_only=0;for(auto &x:offset_changes)x=0;for(auto &x:offset_changed_at)x=0;xmemo_hits=0;xbg_logf("NVN PERF noload_passes_per_frame=%.2f img_cache_hits=%.1f misses=%.1f why=%.1f/%.1f/%.1f/%.1f/%.1f/%.1f/%.1f/%.1f",noload_passes/f,img_cache_hits/f,img_cache_misses/f,noload_why[0]/f,noload_why[1]/f,noload_why[2]/f,noload_why[3]/f,noload_why[4]/f,noload_why[5]/f,noload_why[6]/f,noload_why[7]/f);for(auto &w:noload_why)w=0;noload_passes=0;img_cache_hits=img_cache_misses=0;xbg_logf("NVN PERF desc_ns_per_frame memo_key=%.2f tmpl_update=%.2f alloc=%.2f setkey=%.2f build=%.2f hit_total=%.2f",desc_ns[0]/1e6/tf,desc_ns[1]/1e6/tf,desc_ns[2]/1e6/tf,desc_ns[3]/1e6/tf,desc_ns[4]/1e6/tf,desc_ns[5]/1e6/tf);for(auto &x:desc_ns)x=0;template_updates=plain_updates=0;set_cache_hits=set_cache_misses=0;
    xbg_logf("NVN PERF async=%d drains=%.2f drain_ms=%.2f pace_ms=%.2f waits=%.2f",int(gfx_async),gfx_drain_calls.exchange(0)/f,gfx_drain_ns.exchange(0)/1e6/f,gfx_pace_ns.exchange(0)/1e6/f,gfx_wait_calls.exchange(0)/f);xbg_logf("NVN PERF events defer=%d deferred=%.2f cpu_reads_pending=%llu epochs=%zu reports=%zu",int(defer_events),events_deferred/f,(unsigned long long)event_reads,epochs.size(),pending_reports.size());if(evguard::enabled){Dl_info di{};uintptr_t pc=evguard::last_pc.load();const char *mod=pc && dladdr(reinterpret_cast<void*>(pc),&di) && di.dli_fname?di.dli_fname:"?";xbg_logf("NVN PERF evguard guards=%llu exact=%llu other=%llu writes=%llu last_addr=%#llx last_pc=%#llx in %s",(unsigned long long)evguard::guards.load(),(unsigned long long)evguard::exact.load(),(unsigned long long)evguard::other.load(),(unsigned long long)evguard::writes.load(),(unsigned long long)evguard::last_addr.load(),(unsigned long long)pc,mod);
     xbg_logf("NVN PERF evguard engine_opens=%llu recloses=%llu",(unsigned long long)evguard::engine_opens.load(),(unsigned long long)evguard::recloses.load());
     xbg_logf("NVN PERF evguard last word=%#llx x0=%#llx x1=%#llx x2=%#llx x3=%#llx x4=%#llx x5=%#llx",(unsigned long long)evguard::last_word.load(),(unsigned long long)evguard::last_x[0].load(),(unsigned long long)evguard::last_x[1].load(),(unsigned long long)evguard::last_x[2].load(),(unsigned long long)evguard::last_x[3].load(),(unsigned long long)evguard::last_x[4].load(),(unsigned long long)evguard::last_x[5].load());
     for(int i=0;i<8;i++){uintptr_t lr=evguard::callers[i].load();if(!lr)break;Dl_info li{};const char *lm="?",*ls="?";uintptr_t base=0,sym=0;
         if(dladdr(reinterpret_cast<void*>(lr),&li)){if(li.dli_fname)lm=li.dli_fname;if(li.dli_sname)ls=li.dli_sname;base=uintptr_t(li.dli_fbase);sym=uintptr_t(li.dli_saddr);}
         xbg_logf("NVN PERF evguard caller lr=%#llx %s+%#llx (%s+%#llx) hits=%llu",(unsigned long long)lr,lm,(unsigned long long)(lr-base),ls,(unsigned long long)(sym?lr-sym:0),(unsigned long long)evguard::caller_hits[i].load());}}events_deferred=0;
    {static const char *site_names[SITE_COUNT]={"other","ring","present","event","arena","gpu_sync","complete","poll","legacy_wait","chunk_mid"};
     char line[768];int at=snprintf(line,sizeof(line),"NVN PERF block_ms");
     for(int i=0;i<SITE_COUNT && at<int(sizeof(line))-40;i++)if(block_calls[i])at+=snprintf(line+at,sizeof(line)-at," %s=%.2f/%.2f",site_names[i],block_ns[i]/1e6/f,block_calls[i]/f);
     at+=snprintf(line+at,sizeof(line)-at," legacy_wait_total=%.2f submit_by",legacy_wait_ns/1e6/f);
     for(int i=0;i<SITE_COUNT && at<int(sizeof(line))-40;i++)if(submit_by[i])at+=snprintf(line+at,sizeof(line)-at," %s=%.2f",site_names[i],submit_by[i]/f);
     xbg_logf("%s",line);for(int i=0;i<SITE_COUNT;i++)block_ns[i]=block_calls[i]=submit_by[i]=0;legacy_wait_ns=0;}
    // [DOOM r1, ported] chunk cuts a frame at the end of a guest submit / inside one, checks that found the next slot still busy, and
    // the GPU busy time without the overlap of queued submissions (idle = wall - it). [ETERNAL] also why cuts did not happen:
    // budget_short (check before the budget was spent), open_short (DM_GFX_CHUNK_OPEN_US), not_ready (oldest slot still running; the
    // wait for it shows in block_ms ring=), and the guest submits themselves (a few huge ones mean few end-of-submit cut chances);
    // mid_open = mid cuts that ended an open render pass. Printed whenever chunks are on (DM_GFX_CHUNK_DIAG=0 silences it).
    if(chunk::diag){const double busy=double(chunk::busy_ticks)*properties.limits.timestampPeriod/1e6/f;
     xbg_logf("NVN PERF chunk slots=%u mid=%u chunk_us=%lld open_extra_us=%lld cuts end=%.2f mid=%.2f mid_open=%.2f not_ready=%.2f budget_short=%.1f open_short=%.1f mid_checks=%.1f guest_submits=%.2f guest_ms avg=%.2f max=%.2f gpu_busy_ms=%.2f gpu_idle_ms=%.2f rebases=%llu bad=%llu (per frame; busy = union of slot spans)",
         slot_count,chunk::mid,chunk::us,chunk::open_extra_us,chunk::end_cuts/f,chunk::mid_cuts/f,chunk::mid_open/f,chunk::not_ready/f,chunk::budget_short/f,chunk::open_short/f,chunk::checks/f,chunk::guest_submits/f,
         chunk::guest_submits?chunk::guest_ns/1e6/double(chunk::guest_submits):0.0,chunk::guest_max_ns/1e6,busy,wall/f-busy,(unsigned long long)chunk::rebases,(unsigned long long)chunk::bad_spans);
     chunk::end_cuts=chunk::mid_cuts=chunk::not_ready=chunk::checks=chunk::busy_ticks=chunk::rebases=chunk::bad_spans=chunk::budget_short=chunk::open_short=chunk::mid_open=chunk::guest_submits=chunk::guest_ns=chunk::guest_max_ns=0;}
    {char line[1024];int at=snprintf(line,sizeof(line),"NVN PERF pass_ends");
     for(int i=0;i<64 && at<int(sizeof(line))-24;i++)if(pass_end_by[i])at+=snprintf(line+at,sizeof(line)-at," op%d=%.1f",i,pass_end_by[i]/f);
     at+=snprintf(line+at,sizeof(line)-at," fb_hits=%.1f fb_creates=%.2f fb_live=%zu texel_binds=%.1f distinct=%.1f reused=%.1f resident=%zu/%zu hits=%.1f refresh=%.1f fallback=%.2f evict=%.2f occlusion=%.1f reports=%.1f samples=%.0f ops=%.1f/%.1f/%.1f pending=%zu pipe_fast=%.1f pass_fast=%.1f barriers",fb_hits/f,fb_creates/f,persistent_framebuffers.size(),texel_binds/f,texel_distinct/f,texel_reused/f,texel_resident[0].size(),texel_resident[1].size(),texel_hits/f,texel_refreshes/f,texel_fallbacks/f,texel_evictions/f,occlusion_queries_started/f,samples_reports/f,samples_reported/f,counter_ops[0]/f,counter_ops[1]/f,counter_ops[2]/f,pending_reports.size(),pipeline_fast_hits/f,pass_fast_hits/f);pipeline_fast_hits=0;pass_fast_hits=0;fb_hits=fb_creates=0;occlusion_queries_started=samples_reports=samples_reported=0;for(auto &c:counter_ops)c=0;texel_binds=texel_distinct=texel_reused=0;texel_hits=texel_refreshes=texel_fallbacks=texel_evictions=0;
     for(int i=0;i<64 && at<int(sizeof(line))-24;i++)if(barrier_by[i])at+=snprintf(line+at,sizeof(line)-at," op%d=%.1f",i,barrier_by[i]/f);
     if(at<int(sizeof(line))-24)at+=snprintf(line+at,sizeof(line)-at," depth_idle=%.1f",depth_idle_passes/f);
     xbg_logf("%s",line);for(int i=0;i<64;i++)pass_end_by[i]=barrier_by[i]=0;depth_idle_passes=0;}
    xbg_logf("NVN PERF cleanup_ms_per_frame queries=%.2f writebacks=%.2f(%.1fMB) views=%.2f retire=%.2f arena_pools=%.2f",cleanup_ns[0]/1e6/f,cleanup_ns[1]/1e6/f,writeback_bytes/1048576.0/f,cleanup_ns[2]/1e6/f,cleanup_ns[3]/1e6/f,cleanup_ns[4]/1e6/f);for(auto &c:cleanup_ns)c=0;writeback_bytes=0;
    xbg_logf("NVN PERF xview views=%.2f races=%.2f guarded=%.2f guarded_kb=%.1f",xviews/f,xview_races/f,xview_guarded/f,xview_guarded_bytes/1024.0/f);xviews=xview_races=xview_guarded=xview_guarded_bytes=0;
    {if(regwait_calls.load()){xbg_logf("NVN PERF regwait calls=%.1f blocked=%.1f deferred=%.1f wait_ms=%.3f (per frame; game-thread registrations waiting for the translation thread)",regwait_calls.load()/f,regwait_blocked.load()/f,regwait_deferred.load()/f,regwait_ns.load()/f/1e6);regwait_calls=0;regwait_blocked=0;regwait_ns=0;regwait_deferred=0;}}
    if(uploads_prologue || uploads_inpass || upl_check_n){xbg_logf("NVN PERF uploads window prologue=%llu inpass=%llu broke_pass=%llu full=%llu full_MB=%.2f cpu_ms_per_frame full=%.2f partial=%.2f checks=%.2f (%.1f/frame)",(unsigned long long)uploads_prologue,(unsigned long long)uploads_inpass,(unsigned long long)uploads_broke_pass,(unsigned long long)upl_full_n,upl_full_bytes/1048576.0,upl_full_ns/f/1e6,upl_part_ns/f/1e6,upl_check_ns/f/1e6,upl_check_n/f);uploads_prologue=uploads_inpass=uploads_broke_pass=0;upl_full_ns=upl_full_bytes=upl_full_n=upl_part_ns=upl_check_ns=upl_check_n=0;}
    // [ETERNAL] gpudesw: textures/MB per frame de-swizzled on the GPU vs the CPU, the CPU ms of both paths, and the CPU ms the GPU path saved
    // (its bytes at the CPU path's cumulative ns/byte minus its own CPU time; -1 before any comparable CPU upload)
    if(gpudesw::gpu_n || gpudesw::cpu_n){namespace g=gpudesw;const double rate=g::rate_bytes>0?g::rate_ns/g::rate_bytes:-1.0;
     xbg_logf("NVN PERF gpudesw mode=%d ab=%d per_frame gpu=%.2f/%.2fMB cpu=%.2f/%.2fMB cpu_ms gpu_path=%.2f cpu_path=%.2f saved_est=%.2f window src_zc=%llu src_copy=%llu to_copy=%llu cpu_levels=%llu skipped(kind/sparse/format/plan)=%llu/%llu/%llu/%llu verify ok=%llu mismatch=%llu",
         g::mode,int(ab_frame_on),g::gpu_n/f,g::gpu_bytes/1048576.0/f,g::cpu_n/f,g::cpu_bytes/1048576.0/f,g::gpu_ns/1e6/f,g::cpu_ns/1e6/f,rate>0?(double(g::gpu_bytes)*rate-double(g::gpu_ns))/1e6/f:-1.0,
         (unsigned long long)g::src_zc,(unsigned long long)g::src_copy,(unsigned long long)g::to_copy,(unsigned long long)g::cpu_levels,(unsigned long long)g::skipped[0],(unsigned long long)g::skipped[1],(unsigned long long)g::skipped[2],(unsigned long long)g::skipped[3],(unsigned long long)g::verified,(unsigned long long)g::mismatches);
     g::gpu_n=g::gpu_bytes=g::gpu_ns=g::cpu_n=g::cpu_bytes=g::cpu_ns=g::src_zc=g::src_copy=g::to_copy=g::cpu_levels=0;for(auto &k:g::skipped)k=0;}
    if(shaders_reused || shader_reuse_mismatches){xbg_logf("NVN PERF shader_reuse window reused=%llu mismatches=%llu",(unsigned long long)shaders_reused,(unsigned long long)shader_reuse_mismatches);shaders_reused=shader_reuse_mismatches=0;}
    if(samples_inpass_n){xbg_logf("NVN PERF samples_inpass=%.1f",samples_inpass_n/f);samples_inpass_n=0;}
    if(wb_skip){xbg_logf("NVN PERF wbskip ab=%d skipped=%.1f (%.2fMB)",int(ab_frame_on),wb_skipped/f,wb_skipped_bytes/1048576.0/f);wb_skipped=wb_skipped_bytes=0;}
    if(wb_narrow_enabled()){xbg_logf("NVN PERF wbnarrow narrowed=%.1f pieces=%.1f whole=%.2fMB copied=%.2fMB saved=%.2fMB",wb_narrowed/f,wb_narrow_pieces/f,wb_narrow_whole/1048576.0/f,wb_narrow_copied/1048576.0/f,(wb_narrow_whole-wb_narrow_copied)/1048576.0/f);wb_narrowed=wb_narrow_whole=wb_narrow_copied=wb_narrow_pieces=0;}
    if(pipe_memo){xbg_logf("NVN PERF pipememo ab=%d hits=%.1f misses=%.1f draw_fast=%.1f",int(ab_frame_on),pipe_memo_hits/f,pipe_memo_misses/f,pipe_draw_fast_hits/f);pipe_memo_hits=pipe_memo_misses=pipe_draw_fast_hits=0;}
    {extern int gs_passthru_on;extern uint64_t gs_passthru_skipped,gs_passthru_kept,memo_simg_hits;extern int memo_simg_on;   // [perf3] per frame
     if(gs_passthru_on>0 || memo_simg_on>0)xbg_logf("NVN PERF perf3 gs_passthru skipped=%.1f kept=%.1f memo_simg hits=%.1f",gs_passthru_skipped/f,gs_passthru_kept/f,memo_simg_hits/f);gs_passthru_skipped=gs_passthru_kept=memo_simg_hits=0;}
    {double gm=perf.gpu_samples?double(perf.gpu_ns)/1e6/f:-1.0,cm=double(perf.submit_cpu_ns)/1e6/f;perf_gpu_ms.store(gm);perf_cpu_ms.store(cm);}
    perf=Perf{};perf.window_start=now;perf_timed_frames=0;
}
void occlusion_query(VkQueryPool &pool,uint32_t &index){
    Slot &s=recording_slot();index=s.occlusion_used%256;
    if(s.occlusion_used/256==s.occlusion_pools.size()){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_OCCLUSION;q.queryCount=256;VkQueryPool p;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&p));s.occlusion_pools.push_back(p);end_open_pass();vkCmdResetQueryPool(s.cmd,p,0,256);}
    pool=s.occlusion_pools[s.occlusion_used/256];{auto &e=epochs[counter_epoch];e.q.push_back({&s,pool,index,0,false});s.query_refs.push_back({counter_epoch,e.size()-1});}++s.occlusion_used;
}
void timestamp_query(VkQueryPool &pool,uint32_t &index,const void *&owner){
    Slot &s=recording_slot();index=s.timestamp_used%64;owner=&s;
    if(s.timestamp_used/64==s.timestamp_pools.size()){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=64;VkQueryPool p;VK(vkCreateQueryPool(cfg.device,&q,nullptr,&p));s.timestamp_pools.push_back(p);end_open_pass();vkCmdResetQueryPool(s.cmd,p,0,64);}
    pool=s.timestamp_pools[s.timestamp_used/64];++s.timestamp_used;
}
// Synchronous point: everything recorded so far has completed on the GPU.
void gpu_sync(uint64_t &reason){++reason;SiteScope site(SITE_GPU_SYNC);submit_slots(true);}
void retire_handle(std::function<void()> f){recording_slot().retire.handles.push_back(std::move(f));}
template<class T>void retire_object(std::shared_ptr<T> p){recording_slot().retire.objects.push_back(std::move(p));}
Buffer stream_buffer(size_t n,const void *data=nullptr,size_t copy=0,bool zero=true){
    Buffer b=recording_slot().stream.alloc(n);
    if(data && copy){need(copy<=n,"Buffer copy overflow");evguard::EngineRead er(data,copy);memcpy(b.mapped,data,copy);}
    if(zero && copy<n)memset(static_cast<uint8_t*>(b.mapped)+copy,0,n-copy);
    b.flush();return b;
}
Buffer readback_buffer(size_t n,const void *data=nullptr,size_t copy=0){
    Slot &s=recording_slot();Buffer b=s.readback.alloc(n);
    for(const auto &g:s.guard)if(g.buffer==b.buffer && b.offset<g.end && g.begin<b.offset+n){
        if(data && copy)need(copy<=n,"Buffer copy overflow");
        Buffer src=stream_buffer(n,data,data?copy:0,true);s.pro_ops.push_back({src.buffer,b.buffer,src.offset,b.offset,VkDeviceSize(n)});
        ++xview_guarded;xview_guarded_bytes+=n;return b;}
    if(data && copy){need(copy<=n,"Buffer copy overflow");memcpy(b.mapped,data,copy);}else copy=0;
    if(copy<n)memset(static_cast<uint8_t*>(b.mapped)+copy,0,n-copy);   // only the bytes the copy leaves
    b.flush();return b;
}
// Per-submission snapshot cache of guest memory ranges. Guest command streams
// cannot change memory between draws except through in-stream CPU operations
// (uniform updates, buffer copies, events, writebacks), which invalidate it.
// Bump arena for the per-submission snapshot maps' nodes. The maps are dropped wholesale every submission: freeing ~3k nodes
// one by one with new/delete (scudo's locking) was ~3% of the render thread, and walking the trees to recycle them still
// ~1% of the D2R camp's on the Redmi K50 Ultra (__tree destroy under snapshot_reset). Nodes are never freed singly now:
// snapshot_reset builds both maps empty in place (keys and Buffer are trivially destructible, and the allocator frees
// nothing) and rewinds the arena. The maps are never destroyed, so no destructor at exit walks the rewound nodes.
// Graphics thread only (engine mutex).
// [ETERNAL] DM_GFX_SNAP_FAST (default 1; Eternal only, other games keep their paths): cheaper snapshot bookkeeping, same rendering.
//  - snapshot_invalidate() asks a per-submission page index first (~3100 CPU writes per frame, two ordered-map scans each, 2/3 of
//    them overlap nothing), - vcache switches itself off after a window of lookups with zero hits (virtual pools are untracked),
//  - spirv_uniform_extent() no longer counts literal operands (capability 25, ExtInst numbers, constant values) as uses of a
//    uniform block, so its UBO bindings are trimmed to the bytes the shader reads (was ~37%, now ~63% of the bindings).
bool snap_fast_on(){static const bool v=[]{
#ifdef DM_GAME_ETERNAL
    const char *e=getenv("DM_GFX_SNAP_FAST");bool on=e?atoi(e)!=0:true;
#else
    bool on=false;
#endif
    xbg_logf("NVN snapshot fast paths=%d (DM_GFX_SNAP_FAST: invalidate page index, vcache auto-off, uniform extent literal fix)",int(on));return on;}();return v;}
struct SnapArena{
    static constexpr size_t chunk_bytes=256*1024;std::vector<uint8_t*> chunks;size_t chunk=0,used=0;
    void *alloc(size_t n){n=(n+15)&~size_t(15);need(n<=chunk_bytes,"Snapshot map node too large");
        if(chunks.empty() || used+n>chunk_bytes){if(!chunks.empty())++chunk;used=0;if(chunk==chunks.size())chunks.push_back(static_cast<uint8_t*>(::operator new(chunk_bytes)));}
        void *p=chunks[chunk]+used;used+=n;return p;}
    void rewind(){chunk=0;used=0;}
};
SnapArena &snap_arena(){static SnapArena *a=new SnapArena;return *a;}
template<class T> struct SnapAlloc {
    using value_type=T;SnapAlloc()=default;template<class U> SnapAlloc(const SnapAlloc<U>&){}
    T *allocate(size_t n){return static_cast<T*>(snap_arena().alloc(n*sizeof(T)));}
    void deallocate(T*,size_t){}   // snapshot_reset rewinds the arena
    template<class U> bool operator==(const SnapAlloc<U>&)const{return true;}template<class U> bool operator!=(const SnapAlloc<U>&)const{return false;}
};
using SnapMapBase=std::map<std::pair<uint64_t,uint64_t>,Buffer,std::less<std::pair<uint64_t,uint64_t>>,SnapAlloc<std::pair<const std::pair<uint64_t,uint64_t>,Buffer>>>;
// [ETERNAL] Which pages hold a snapshot of this submission (both maps): snapshot_invalidate() skips its map scans when a CPU write
// touches none. Hashed page bits (a collision only sends the write down the old scan), snapshots over 64 pages are kept as ranges
// (more than 48 of them: always scan). Emplace marks the key's range, which is also the range the invalidation compares.
struct SnapIndex{
    static constexpr unsigned bits=1u<<16,max_big=48;static constexpr uint64_t small_pages=64;
    uint64_t words[bits/64];struct R{uint64_t lo,hi;} big[max_big];unsigned nbig;bool all;
    void clear(){memset(words,0,sizeof words);nbig=0;all=false;}
    static unsigned h(uint64_t pg){return unsigned((pg*0x9E3779B97F4A7C15ull)>>48);}
    void mark(uint64_t a,uint64_t n){uint64_t p0=a>>12,p1=(a+(n?n-1:0))>>12;
        if(p1-p0>=small_pages){if(nbig<max_big)big[nbig++]={a,a+n};else all=true;return;}
        for(uint64_t p=p0;p<=p1;p++){unsigned x=h(p);words[x>>6]|=1ull<<(x&63);}}
    bool may_overlap(uint64_t a,uint64_t n)const{
        if(all || !n || a+n<a)return true;
        for(unsigned i=0;i<nbig;i++)if(a<big[i].hi && a+n>big[i].lo)return true;
        uint64_t p0=a>>12,p1=(a+n-1)>>12;if(p1-p0>=small_pages)return true;
        for(uint64_t p=p0;p<=p1;p++){unsigned x=h(p);if(words[x>>6]>>(x&63)&1)return true;}
        return false;}
};
SnapIndex snap_index;uint64_t snap_fast_skips=0;
struct SnapMap:SnapMapBase{
    template<class V> auto emplace(const std::pair<uint64_t,uint64_t> &k,V &&v){if(snap_fast_on())snap_index.mark(k.first,k.second);return SnapMapBase::emplace(k,std::forward<V>(v));}
};
static_assert(std::is_trivially_destructible<Buffer>::value,"snapshot_reset skips the map nodes' destructors");
SnapMap &snapshots=*new SnapMap(),&uniform_snapshots=*new SnapMap();
void snapshot_maps_reset(){new(&snapshots) SnapMap();new(&uniform_snapshots) SnapMap();snap_arena().rewind();if(snap_fast_on())snap_index.clear();}
uint64_t snapshot_maxlen=0;
void desc_memo_reset();
// Direct-mapped front for the two snapshot maps: most lookups repeat within a submission (~12k of 15k per D2R camp frame).
// Entries carry snapshot_epoch, which every reset bumps, so a stale entry never matches. Every front entry mirrors a map
// entry of the same key, so an invalidation clears just the front slots of the map entries it erases; bumping the epoch
// there (A/B target snapinval) emptied the whole front on every in-stream CPU write, overlapping or not.
struct SnapFront{uint64_t address=0,bytes=0,epoch=0;Buffer buffer;};SnapFront snap_front[2][2048];uint64_t snapshot_epoch=1;
uint64_t snap_front_hits=0,snap_map_hits=0,snap_invalidations=0,snap_invalidated=0;   // perf (NVN PERF snapfront)
inline SnapFront &snap_front_for(int which,uint64_t a,uint64_t n){uint64_t x=a*0x9E3779B97F4A7C15ull^n*0xC2B2AE3D27D4EB4Full;return snap_front[which][(x^(x>>31))&2047];}
void snapshot_reset(){snapshot_maps_reset();snapshot_maxlen=0;desc_memo_reset();++texel_write_epoch;++snapshot_epoch;last_pass_reset();}   // the guest may write memory between submissions: texel copies are re-verified
void snapshot_invalidate(uint64_t address,uint64_t bytes){
    ++snap_invalidations;if(ab_off("snapinval"))++snapshot_epoch;
    if(address<texel_hi && address+bytes>texel_lo)texel_touch(address,bytes);
    if(snap_fast_on() && !snap_index.may_overlap(address,bytes)){++snap_fast_skips;return;}   // [ETERNAL] no snapshot of this submission on these pages
    uint64_t lo=address>snapshot_maxlen?address-snapshot_maxlen:0;int which=0;
    for(auto *m:{&snapshots,&uniform_snapshots}){
        for(auto it=m->lower_bound({lo,0});it!=m->end() && it->first.first<address+bytes;){uint64_t b=it->first.first,n=it->first.second,e=b+n;
            if(address<e && address+bytes>b){SnapFront &f=snap_front_for(which,b,n);if(f.address==b && f.bytes==n)f.epoch=0;++snap_invalidated;it=m->erase(it);}else ++it;}
        ++which;}
}
// GPU-resident view of a guest range whose newest content is a pending
// (not yet written back) GPU result. The producing operation is followed by a
// full barrier, so later reads of the view observe it in queue order.
bool view_writeback(PendingWriteback *w,uint64_t address,uint64_t bytes,VkDeviceSize align,Buffer &out);
bool pending_view(uint64_t address,uint64_t bytes,VkDeviceSize align,Buffer &out){
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(!(address<w->addr+w->bytes && address+bytes>w->addr))continue;
        return view_writeback(&*w,address,bytes,align,out);}
    return false;
}
// A view of [address, address+bytes) inside one pending writeback's GPU buffer (with the barrier / cross-slot bookkeeping)
bool view_writeback(PendingWriteback *w,uint64_t address,uint64_t bytes,VkDeviceSize align,Buffer &out){
    {   if(address<w->addr || address+bytes>w->addr+w->bytes)return false;
        VkDeviceSize delta=address-w->addr;if(align>1 && (w->buffer.offset+delta)%align)return false;
        if(storage_unbarriered){static unsigned n=0;if(n++<200)xbg_logf("NVN lazy barrier by read site=%u op=%u writer=%s addr=%#llx+%llu writeback=%#llx+%llu",snap_site,cur_op,last_writer.c_str(),(unsigned long long)address,(unsigned long long)bytes,(unsigned long long)w->addr,(unsigned long long)w->bytes);}
        if(storage_unbarriered){bool hit=storage_dirty.empty();for(auto &q:storage_dirty)if(address<q.second && address+bytes>q.first){hit=true;break;}
            if(hit){end_open_pass();full_barrier(slots[slot_index].cmd);}else ++barriers_avoided;}
        w->viewed=true;
        out=w->buffer;out.offset+=delta;out.mapped=static_cast<uint8_t*>(out.mapped)+delta;out.size=bytes;++perf.pending_views;
        if(w->slot!=&slots[slot_index]){++xviews;slots[slot_index].xview=true;
            const_cast<Slot*>(static_cast<const Slot*>(w->slot))->viewed.push_back({out.buffer,out.offset,out.offset+bytes});
            static unsigned n=0;if(n++<24)xbg_logf("NVN XVIEW frame=%llu addr=%#llx bytes=%llu writeback=%#llx+%llu",(unsigned long long)stats.presents.load(),(unsigned long long)address,(unsigned long long)bytes,(unsigned long long)w->addr,(unsigned long long)w->bytes);}
        return true;
    }
    return false;
}
// Write-tracked storage snapshots. Large read-only storage bindings (one 19.5 MB buffer per frame in the field,
// of which only ~7 pages change) used to be copied whole every frame. Guest pages are write-protected after a
// copy; a SIGSEGV on a tracked page marks it dirty and re-enables writes, so each frame copies only dirty pages
// into a persistent per-address buffer (one version per ring slot; a version is reused only once its frame slot retired).
// Every 240th use is verified against guest memory in full. On by default where the host routes faults here
// (xbg_wtrack_use_host_hooks); files/gfx-no-wtrack or gfx-wtrack = '0' disables it.
extern "C" int nvn_dirty_disabled(void) __attribute__((weak));
namespace wtrack {
constexpr size_t min_bytes=1u<<20;constexpr unsigned max_regions=8,versions=slot_max;bool enabled=true;int marker=-1;   // marker: gfx-wtrack 1 / 0 (or gfx-no-wtrack), -1 = none
struct Region{std::atomic<uintptr_t> begin{0},end{0};std::atomic<uint8_t> *dirty=nullptr;};
Region regions[max_regions];std::atomic<unsigned> nregions{0};struct sigaction previous{};bool installed=false,host_hooks=false;
// Re-enable writes to the tracked pages in [a,a+len) and mark them dirty. Signal-safe: atomics and mprotect only.
bool unprotect(uintptr_t a,size_t len){if(!len || a>UINTPTR_MAX-len)return false;bool any=false;unsigned n=nregions.load(std::memory_order_acquire);
    for(unsigned i=0;i<n;i++){uintptr_t b=regions[i].begin.load(std::memory_order_relaxed),e=regions[i].end.load(std::memory_order_relaxed);
        uintptr_t lo=std::max(a,b),hi=std::min(a+len,e);if(lo>=hi)continue;size_t p0=(lo-b)>>12,p1=(hi-1-b)>>12;
        if(mprotect(reinterpret_cast<void*>(b+(p0<<12)),(p1-p0+1)<<12,PROT_READ|PROT_WRITE))continue;
        for(size_t pg=p0;pg<=p1;pg++)regions[i].dirty[pg].store(1,std::memory_order_release);any=true;}
    return any;}
void handler(int sig,siginfo_t *si,void *uc){
    if(unprotect(uintptr_t(si->si_addr),1))return;
    if(previous.sa_flags&SA_SIGINFO){if(previous.sa_sigaction){previous.sa_sigaction(sig,si,uc);return;}}
    else if(previous.sa_handler!=SIG_DFL && previous.sa_handler!=SIG_IGN && previous.sa_handler){previous.sa_handler(sig);return;}
    signal(sig,SIG_DFL); // return and re-fault into the default crash path
}
struct Version{VkBuffer buffer{};VkDeviceMemory memory{};uint8_t *mapped=nullptr;bool coherent=true;uint64_t last_use=0;std::vector<uint8_t> stale;};
struct Tracked{uint64_t address=0;size_t bytes=0;uintptr_t pbegin=0;size_t npages=0;unsigned region=0;Version v[versions];uint64_t uses=0;size_t verify_next=0;};
std::map<std::pair<uint64_t,size_t>,std::unique_ptr<Tracked>> tracked;bool exhausted=false;
uint64_t copied_bytes=0,dirty_pages=0,mismatches=0,fallbacks=0;
bool activate(Tracked &t){
    if(nvn_dirty_disabled && nvn_dirty_disabled())return false;   // no resumable write faults here (native bridge)
    if(!installed){   // a host that routes faults to xbg_wtrack_fault marks this installed (xbg_wtrack_use_host_hooks)
        struct sigaction sa{};sa.sa_sigaction=handler;sa.sa_flags=SA_SIGINFO|SA_ONSTACK|SA_NODEFER;sigemptyset(&sa.sa_mask);if(sigaction(SIGSEGV,&sa,&previous)){enabled=false;return false;}installed=true;}
    unsigned n=nregions.load();if(n>=max_regions)return false;
    t.pbegin=uintptr_t(t.address)&~uintptr_t(4095);uintptr_t pend=(uintptr_t(t.address)+t.bytes+4095)&~uintptr_t(4095);
    for(unsigned i=0;i<n;i++){uintptr_t b=regions[i].begin.load(),e=regions[i].end.load();if(t.pbegin<e && pend>b)return false;} // overlapping regions unsupported
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] a virtual pool's range changes without writes to it (MapVirtual remaps it, the CPU writes the physical pages): not write-trackable
    if(nvn_sparse_alias && nvn_sparse_alias(t.pbegin,pend)){static unsigned nv=0;if(nv++<8)xbg_logf("NVN wtrack region refused addr=%#llx: virtual (sparse) pool range",(unsigned long long)t.address);return false;}
#endif
    // Pages the HLE's dirty-page tracker has ever protected (the vertex/index cache) are its for good: its fault hook runs
    // first and takes a fault on such a page as already handled, so a protection of ours there would re-fault forever.
    if(nvn_dirty_since && nvn_dirty_tracked)for(uintptr_t pg=t.pbegin;pg<pend;pg+=4096){const void *q=reinterpret_cast<const void*>(pg);if(nvn_dirty_tracked(q,1) && nvn_dirty_since(q,1,0)){xbg_logf("NVN wtrack region refused addr=%#llx: page %#llx belongs to the dirty-page tracker",(unsigned long long)t.address,(unsigned long long)pg);return false;}}
    size_t npages=(pend-t.pbegin)>>12;
    auto *dirty=new std::atomic<uint8_t>[npages];for(size_t i=0;i<npages;i++)dirty[i].store(0);
    for(unsigned vi=0;vi<slot_count;vi++){Version &v=t.v[vi];   // [DOOM r1] one version per ring slot
        VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};ci.size=t.bytes;ci.usage=arena_usage;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VK(vkCreateBuffer(cfg.device,&ci,nullptr,&v.buffer));
        VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,v.buffer,&r);uint32_t type=find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        v.coherent=(memories.memoryTypes[type].propertyFlags&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=type;VK(vkAllocateMemory(cfg.device,&ai,nullptr,&v.memory));VK(vkBindBufferMemory(cfg.device,v.buffer,v.memory,0));
        void *p=nullptr;VK(vkMapMemory(cfg.device,v.memory,0,VK_WHOLE_SIZE,0,&p));v.mapped=static_cast<uint8_t*>(p);v.stale.assign(npages,1);
    }
    regions[n].dirty=dirty;regions[n].begin.store(t.pbegin);regions[n].end.store(pend);nregions.store(n+1,std::memory_order_release);t.region=n;
    if(mprotect(reinterpret_cast<void*>(t.pbegin),pend-t.pbegin,PROT_READ)){regions[n].end.store(t.pbegin);return false;}
    t.npages=npages;xbg_logf("NVN wtrack region=%u addr=%#llx bytes=%zu pages=%zu",n,(unsigned long long)t.address,t.bytes,t.npages);return true;
}
void copy_page(Tracked &t,Version &v,size_t pg){
    uint64_t lo=std::max<uint64_t>(t.address,t.pbegin+(pg<<12)),hi=std::min<uint64_t>(t.address+t.bytes,t.pbegin+((pg+1)<<12));
    if(hi>lo){memcpy(v.mapped+(lo-t.address),reinterpret_cast<const void*>(uintptr_t(lo)),size_t(hi-lo));copied_bytes+=hi-lo;}
}
bool snapshot(uint64_t address,size_t bytes,Buffer &out){
    auto &slot=tracked[{address,bytes}];
    if(!slot){if(exhausted)return false;slot=std::make_unique<Tracked>();slot->address=address;slot->bytes=bytes;if(!activate(*slot)){slot->npages=0;exhausted=nregions.load()>=max_regions;}}
    Tracked &t=*slot;if(!t.npages)return false;
    // Clear the flag, re-protect, then copy: a write after the protect faults and re-marks the page.
    Region &r=regions[t.region];
    for(size_t pg=0;pg<t.npages;){
        if(!r.dirty[pg].exchange(0,std::memory_order_acq_rel)){++pg;continue;}
        size_t end=pg+1;while(end<t.npages && r.dirty[end].exchange(0,std::memory_order_acq_rel))++end;
        if(mprotect(reinterpret_cast<void*>(t.pbegin+(pg<<12)),(end-pg)<<12,PROT_READ)){enabled=false;xbg_logf("NVN wtrack mprotect failed errno=%d; disabled",errno);return false;}
        for(size_t i=pg;i<end;i++)for(unsigned vi=0;vi<slot_count;vi++)t.v[vi].stale[i]=1;dirty_pages+=end-pg;pg=end;
    }
    Version *pick=nullptr;
    for(unsigned vi=0;vi<slot_count;vi++){Version &v=t.v[vi];if(v.last_use==slot_serial){pick=&v;break;}}
    if(pick && std::find(pick->stale.begin(),pick->stale.end(),uint8_t(1))!=pick->stale.end())pick=nullptr; // changed within this slot: take another version
    if(!pick)for(unsigned vi=0;vi<slot_count;vi++){Version &v=t.v[vi];if(v.last_use+slot_count<=slot_serial && (!pick || v.last_use>pick->last_use))pick=&v;}   // [DOOM r1] the version of the slot that has retired (slot_count submissions ago)
    if(!pick){++fallbacks;return false;}
    for(size_t pg=0;pg<t.npages;pg++)if(pick->stale[pg]){copy_page(t,*pick,pg);pick->stale[pg]=0;}
    // Spot check for writes the fault path missed: 16 pages per use, cycling through the range (a full pass of a 19.6 MB
    // buffer every ~300 uses, about the old rate). Reading the copy back is slow (arena memory on Adreno 730 reads at
    // ~1.1 GB/s), so the former check of the whole range every 240 uses read 19.6 MB in one frame, ~18 ms at that speed.
    ++t.uses;{size_t bad=0;for(unsigned k=0;k<16 && k<t.npages;k++){size_t pg=t.verify_next++%t.npages;uint64_t lo=std::max<uint64_t>(t.address,t.pbegin+(pg<<12)),hi=std::min<uint64_t>(t.address+t.bytes,t.pbegin+((pg+1)<<12));
            if(hi>lo && memcmp(pick->mapped+(lo-t.address),reinterpret_cast<const void*>(uintptr_t(lo)),size_t(hi-lo))){++bad;copy_page(t,*pick,pg);}}
        if(bad){mismatches+=bad;xbg_logf("NVN wtrack MISMATCH addr=%#llx pages=%zu (untracked writes; resynced)",(unsigned long long)t.address,bad);}}
    if(!pick->coherent){VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};mr.memory=pick->memory;mr.size=VK_WHOLE_SIZE;VK(vkFlushMappedMemoryRanges(cfg.device,1,&mr));}
    pick->last_use=slot_serial;out=Buffer{};out.buffer=pick->buffer;out.memory=pick->memory;out.offset=0;out.size=bytes;out.mapped=pick->mapped;out.coherent=pick->coherent;return true;
}
// Renderer shutdown, once the queue is idle (from main's 65721a2): the tracked guest pages become writable again and the
// tracked copies are freed, so a restarted renderer tracks afresh; a fault handler the engine installed itself is replaced by
// the previous one, while host fault hooks stay with the host. Tracking stays enabled for the next start.
void release(){
    for(unsigned i=0;i<nregions.load();i++){
        uintptr_t b=regions[i].begin.load(),e=regions[i].end.load();
        if(e>b)need(mprotect(reinterpret_cast<void*>(b),e-b,PROT_READ|PROT_WRITE)==0,"Restore tracked guest pages failed");
        delete[] regions[i].dirty;regions[i].dirty=nullptr;regions[i].begin=0;regions[i].end=0;
    }
    nregions=0;
    for(auto &t:tracked)for(auto &v:t.second->v){
        if(v.mapped)vkUnmapMemory(cfg.device,v.memory);
        if(v.buffer)vkDestroyBuffer(cfg.device,v.buffer,nullptr);
        if(v.memory)vkFreeMemory(cfg.device,v.memory,nullptr);
    }
    tracked.clear();exhausted=false;
    if(installed && !host_hooks){sigaction(SIGSEGV,&previous,nullptr);installed=false;}
}
}
// Host fault hooks for write tracking. A host with one SIGSEGV handler of its own (dm crash.c) calls
// xbg_wtrack_use_host_hooks() once and routes faults here instead of letting the engine install a handler;
// xbg_wtrack_prepare is for host writes into guest memory that do not fault (a syscall gets EFAULT).
// With the host owning the fault handler, write tracking is on unless a marker turns it off (Redmi K50 Ultra camp A/B: CPU
// -1.15 ms per frame, no mismatches); without it, it stays opt-in (gfx-wtrack = '1') with the engine's own handler.
extern "C" void xbg_wtrack_use_host_hooks(void){wtrack::installed=wtrack::host_hooks=true;if(wtrack::marker!=0)wtrack::enabled=true;if(nvn_dirty_disabled && nvn_dirty_disabled())wtrack::enabled=false;xbg_logf("NVN wtrack through host hooks enabled=%d",int(wtrack::enabled));}
extern "C" int xbg_wtrack_fault(void *addr){return wtrack::unprotect(uintptr_t(addr),1);}
extern "C" void xbg_wtrack_prepare(void *addr,size_t len){if(len)wtrack::unprotect(uintptr_t(addr),len);}
// [ETERNAL] DM_ALIAS_TRACK_RESET (hle_svc.c, via hle_nvn.c dm_nvn_alias_remapped): MapPhysicalMemory committed fresh zeroed writable pages at [addr,addr+len),
// replacing whatever protection a region had on those pages (Unmap made them PROT_NONE, Map PROT_READ|PROT_WRITE behind the tracker's back).
// Pages of a region inside it become writable and dirty (what a fault would do), so the next snapshot of that storage buffer copies them and protects them again.
// Returns the region pages covered; apply=0 only counts. Called after the remap and the zeroing, so a copy made earlier is always superseded by the dirty flag.
extern "C" size_t xbg_wtrack_remapped(void *addr,size_t len,int apply){size_t pages=0;const uintptr_t a=uintptr_t(addr);if(!len || a>UINTPTR_MAX-len)return 0;
    const unsigned n=wtrack::nregions.load(std::memory_order_acquire);
    for(unsigned i=0;i<n;i++){const uintptr_t b=wtrack::regions[i].begin.load(std::memory_order_relaxed),e=wtrack::regions[i].end.load(std::memory_order_relaxed);
        const uintptr_t lo=std::max(a,b),hi=std::min(a+len,e);if(lo>=hi)continue;pages+=((hi-1-b)>>12)-((lo-b)>>12)+1;}
    if(apply && pages)wtrack::unprotect(a,len);return pages;}
// Texture content checks through the write-protect tracker (nvn_dirty.c), as nvn_mtl.m tex_mtl does on iOS: once a texture
// has been unchanged for 4 checks its pages are write-protected with the tracker's stamp, and a check then hashes it only if
// the guest wrote its pages since. The hash checks re-hashed every bound texture on its 16th submission (~0.27 ms of the
// render thread per D2R fight frame on the Redmi K50 Ultra) and saw a streamed write up to 16 submissions late. Untracked
// pools keep them. Marker gfx-tex-dirty = 1 / 0, else DM_GFX_TEX_DIRTY (the Android app sets 1); A/B target texdirty;
// NVN PERF texdirty: textures that started tracking, checks that hashed after a write, changes found.
bool tex_dirty=false;uint64_t tex_dirty_tracked=0,tex_dirty_checks=0,tex_dirty_changed=0;
// Cross-frame copies of vertex and index ranges (marker gfx-vcache = 1 / 0, else DM_GFX_VCACHE, which the Android app sets
// to 1; A/B target vcache). In the D2R camp 99% of the 6.4 MB of
// vertex data and all 1.45 MB of index data a frame copies are the same as the frame before (diagnostic gfx-snap-census).
// A range is copied once into a persistent arena and reused while the HLE's dirty-page tracker reports no write to its
// pages since the copy: take the stamp, write-protect the pages, then copy, so any later write faults and is newer than the
// stamp. Copies are never rewritten (a changed range gets a new one), so in-flight submissions keep reading theirs. A range
// that changes again within 8 submissions of being copied is volatile: it is left to the per-submission snapshot for 600
// submissions, and its pages are no longer protected. Ranges overlapping write-tracked storage are skipped and write tracking
// refuses pages this tracker has protected: two trackers must never share a page (each would take the other's faults).
// Entries in a deleted pool are dropped, and past the budget the whole arena is handed to the retiring slot and the cache
// starts over.
namespace vcache {
bool enabled=false;uint64_t hits=0,hit_bytes=0,fills=0,fill_bytes=0,refills=0,volatiles=0,untracked=0,flushes=0;
constexpr size_t min_bytes=256;constexpr VkDeviceSize budget=64ull<<20;constexpr uint64_t volatile_window=8,retry_after=600;
enum State:uint8_t{EMPTY,CACHED,VOLATILE,UNTRACKED};
struct Entry{Buffer buffer;uint64_t stamp=0,filled=0,retry=0;State state=EMPTY;};
struct KeyHash{size_t operator()(const std::pair<uint64_t,uint64_t> &k)const{uint64_t x=k.first*0x9E3779B97F4A7C15ull^k.second*0xC2B2AE3D27D4EB4Full;return size_t(x^(x>>29));}};
std::unordered_map<std::pair<uint64_t,uint64_t>,Entry,KeyHash> map;Arena arena;
size_t live(){return map.size();}
VkDeviceSize arena_bytes(){return arena.used_total;}
bool overlaps_wtrack(uint64_t a,uint64_t n){unsigned k=wtrack::nregions.load(std::memory_order_acquire);
    for(unsigned i=0;i<k;i++){uint64_t b=wtrack::regions[i].begin.load(std::memory_order_relaxed),e=wtrack::regions[i].end.load(std::memory_order_relaxed);if(a<e && a+n>b)return true;}return false;}
void flush(){if(arena.chunks.empty() && map.empty())return;std::vector<ArenaChunk> old;old.swap(arena.chunks);arena.current=0;arena.used_total=0;arena.peak=0;map.clear();++flushes;
    retire_handle([old]()mutable{for(auto &c:old)Arena::destroy(c);});}   // after the recording slot retires, no submission reads them
void drop_pool(uint64_t base,uint64_t bytes){for(auto it=map.begin();it!=map.end();){if(it->first.first<base+bytes && it->first.first+it->first.second>base)it=map.erase(it);else ++it;}}
// [ETERNAL] DM_GFX_SNAP_FAST: a window of win_frames presents with >= win_lookups lookups and not one hit switches the cache off for good
// (Eternal: hits=0.0 in every window of every run, the vertex/index pools are virtual and untracked; 12k UNTRACKED map entries and a
// hash + nvn_dirty_tracked per snapshot miss for nothing). The arena goes through flush(), as at the budget.
uint64_t life_hits=0,win_start=0,win_hits=0,win_lookups=0;constexpr uint64_t win_frames=120,win_lookups_min=2000;
bool idle_window(){
    const uint64_t pr=stats.presents.load(std::memory_order_relaxed);++win_lookups;
    if(pr-win_start<win_frames)return false;
    const bool dead=win_lookups>=win_lookups_min && life_hits==win_hits;
    win_start=pr;win_hits=life_hits;win_lookups=0;return dead;}
bool lookup(uint64_t address,size_t bytes,Buffer &out){
    if(bytes<min_bytes || !nvn_dirty_since || !nvn_dirty_tracked || !nvn_dirty_protect || !nvn_dirty_now)return false;
    if(snap_fast_on() && idle_window()){enabled=false;flush();std::unordered_map<std::pair<uint64_t,uint64_t>,Entry,KeyHash>().swap(map);   // snapshot_slow stops asking once enabled is off
        xbg_logf("NVN vcache auto-off: >= %llu lookups in the last %llu presents, 0 hits (DM_GFX_SNAP_FAST)",(unsigned long long)win_lookups_min,(unsigned long long)win_frames);return false;}
    const void *p=reinterpret_cast<const void*>(uintptr_t(address));
    const std::pair<uint64_t,uint64_t> key{address,uint64_t(bytes)};auto fit=map.find(key);Entry &e=fit!=map.end()?fit->second:map.emplace(key,Entry{}).first->second;   // find first: one hash on a hit (operator[] always inserted)
    if(e.state==VOLATILE || e.state==UNTRACKED){if(slot_serial<e.retry)return false;e.state=EMPTY;}
    if(e.state==CACHED){
        if(!nvn_dirty_since(p,bytes,e.stamp)){++hits;++life_hits;hit_bytes+=bytes;out=e.buffer;return true;}
        if(slot_serial-e.filled<volatile_window){e.state=VOLATILE;e.retry=slot_serial+retry_after;++volatiles;return false;}
        ++refills;
    }
    if(!nvn_dirty_tracked(p,bytes) || overlaps_wtrack(address,bytes)){e.state=UNTRACKED;e.retry=slot_serial+retry_after;++untracked;return false;}
    if(arena.used_total+bytes>budget)flush();
    Entry &f=map[{address,uint64_t(bytes)}];   // flush() may have cleared the map
    uint64_t stamp=nvn_dirty_now();nvn_dirty_protect(p,bytes);
    Buffer b=arena.alloc(bytes);memcpy(b.mapped,p,bytes);b.flush();
    f.buffer=b;f.stamp=stamp;f.filled=slot_serial;f.state=CACHED;++fills;fill_bytes+=bytes;out=b;return true;
}
}
// [DOOM] Zero-copy guest memory ("as on Switch"): NVN memory pools are guest memory both the CPU and the GPU address. Here a
// pool's pages are replaced, at nvnMemoryPoolInitialize, by AHardwareBuffer (dma-buf) pages mapped at the very same guest
// addresses, and a VkBuffer is bound over each 64 MB chunk. Buffer reads (vertex, index, uniform, read-only storage, indirect)
// then bind the guest memory itself instead of a per-draw snapshot copy (no copy, hash, page protection or write tracking).
// GPU writes still land through the pending-writeback path. Pages the replay writes on the CPU while earlier recorded draws may
// still read them (UpdateUniformBuffer, CPU buffer copies and clears) become "sticky" and keep the snapshot path.
// DOOM: on by default, DM_GFX_ZEROCOPY=0 turns it off; it needs dma-buf mappings coherent with the GPU (work/zc_test).
void zc_mapping_changed(uint64_t address,uint64_t bytes);
// [ETERNAL] DM_GFX_FAST_LOOKUPS (default 1 for Eternal, 0 elsewhere; 0 = the old paths): the translation thread's hot lookups answered from indexes instead of
// scans: image serial -> Image (flat hash instead of a 1024-entry direct-mapped front + std::map; ~13.7k images), zero-copy chunk by address (sorted
// array + MRU instead of a walk over the chunk table), live GPU pool by range (sorted snapshot rebuilt on mtl_pool_gen instead of a 64-entry cache).
static bool fast_lookups(){static const bool on=[]{const char *e=getenv("DM_GFX_FAST_LOOKUPS");
#ifdef DM_GAME_ETERNAL
    const bool v=e&&*e?atoi(e)!=0:true;
#else
    const bool v=e&&*e?atoi(e)!=0:false;
#endif
    xbg_logf("NVN fast lookups=%d (DM_GFX_FAST_LOOKUPS: image hash, zero-copy chunk index, pool snapshot)",int(v));return v;}();return on;}
namespace zc {
constexpr size_t CHUNK=64u<<20;
// Lifecycle callbacks and all view users hold the engine mutex; the lock order is engine -> mu.
uint64_t backing_alive=0,maps=0,reuses=0,releases=0,capacity_fallbacks=0,generation=0,lifecycle_events=0;
unsigned active=0,high_water=0;
struct Backing {
    VkDevice device=cfg.device;VkBuffer buffer{};VkDeviceMemory memory{};AHardwareBuffer *ahb=nullptr;uint64_t pinned_serial[slot_max]={};
    Backing(){++backing_alive;}
    ~Backing(){if(buffer)vkDestroyBuffer(device,buffer,nullptr);if(memory)vkFreeMemory(device,memory,nullptr);if(ahb)AHardwareBuffer_release(ahb);--backing_alive;}
};
struct Chunk{uintptr_t lo=0;size_t n=0;const void *owner=nullptr;uintptr_t pool_lo=0;size_t pool_n=0;uint64_t generation=0;std::shared_ptr<Backing> backing;std::vector<uint8_t> sticky;};
Chunk table[512];std::atomic<int> count{0};std::mutex mu;int enabled=-1;
// [ETERNAL] DM_GFX_FAST_LOOKUPS: chunks never overlap (map_pool forgets overlapping ones first), so find/mark/tail binary-search a sorted copy of the table.
// Every writer of `table` (map_chunk, drop) bumps `table_ver` (under the engine mutex like all users); the copy is rebuilt lazily on the next lookup.
struct SortedChunk{uintptr_t lo,end;Chunk *c;};SortedChunk sorted[512];int sorted_n=0;uint64_t table_ver=1,sorted_ver=0;Chunk *mru=nullptr;
void rebuild_sorted(){int e=count.load(std::memory_order_acquire);sorted_n=0;for(int i=0;i<e && i<512;i++){Chunk &c=table[i];if(c.n)sorted[sorted_n++]={c.lo,c.lo+c.n,&c};}
    std::sort(sorted,sorted+sorted_n,[](const SortedChunk &a,const SortedChunk &b){return a.lo<b.lo;});sorted_ver=table_ver;mru=nullptr;}
// the first sorted entry whose end is above `address` (the only one that can hold it, or the first one overlapping a range starting there)
int sorted_first(uint64_t address){if(sorted_ver!=table_ver)rebuild_sorted();
    int lo=0,hi=sorted_n;while(lo<hi){const int mid=(lo+hi)>>1;if(sorted[mid].end>address)hi=mid;else lo=mid+1;}return lo;}
bool sample(uint64_t n){return n<=16 || !(n&(n-1));}
uint64_t hits=0,sticky_misses=0,align_misses=0,pending_misses=0,mapped_bytes=0;
PFN_vkGetAndroidHardwareBufferPropertiesANDROID get_props=nullptr;
void lifecycle_stats(){xbg_logf("NVN ZC_LIFETIME active=%u high_water=%u backing_alive=%llu retired=%llu maps=%llu reuses=%llu released_chunks=%llu capacity_fallbacks=%llu mapped_MB=%.1f",
    active,high_water,(unsigned long long)backing_alive,(unsigned long long)(backing_alive-active),(unsigned long long)maps,(unsigned long long)reuses,(unsigned long long)releases,(unsigned long long)capacity_fallbacks,mapped_bytes/1048576.0);}
void drop(Chunk &c){if(!c.n)return;
    // GPU-indirect preparation may obtain a view before a draw is skipped. Such an empty slot has no GPU reference;
    // discard only this backing's speculative pin, so no-draw pool churn cannot wait forever for a future submit.
    Slot &s=slots[slot_index];if(s.recording && !s.pending && !s.ops && s.pro_ops.empty() && s.pro_images.empty() && s.pro_desw.empty()){
        auto &objects=s.retire.objects;objects.erase(std::remove_if(objects.begin(),objects.end(),[&](const std::shared_ptr<void> &p){return p.get()==c.backing.get();}),objects.end());}
    ++table_ver;mapped_bytes-=c.n;--active;++releases;c=Chunk{};}
bool forget(const void *owner,uintptr_t lo,size_t n,bool overlaps){
    bool changed=false;uint64_t first=UINT64_MAX,last=0;for(int i=0,e=count.load();i<e;i++){Chunk &c=table[i];if(!c.n)continue;
        if((owner && c.owner==owner) || (overlaps && lo<c.lo+c.n && c.lo<lo+n)){first=std::min<uint64_t>(first,c.lo);last=std::max<uint64_t>(last,c.lo+c.n);drop(c);changed=true;}}
    if(changed)zc_mapping_changed(first,last-first);
    return changed;
}
void shutdown(){std::lock_guard<std::mutex> l(mu);for(auto &c:table)drop(c);count.store(0);high_water=0;lifecycle_stats();
    maps=reuses=releases=capacity_fallbacks=generation=lifecycle_events=0;hits=sticky_misses=align_misses=pending_misses=0;enabled=-1;get_props=nullptr;}
bool on(){
    if(enabled<0){const char *e=getenv("DM_GFX_ZEROCOPY");
#ifdef DM_GAME_DOOM
        enabled=e?atoi(e)!=0:1;   // [DOOM] on by default (zc_test: AHB pages coherent both ways on Adreno 750)
#else
        enabled=e?atoi(e)!=0:0;
#endif

        if(enabled && !(get_props=(PFN_vkGetAndroidHardwareBufferPropertiesANDROID)vkGetDeviceProcAddr(cfg.device,"vkGetAndroidHardwareBufferPropertiesANDROID"))){enabled=0;xbg_logf("NVN zero-copy: AHardwareBuffer import unavailable, off");}
        xbg_logf("NVN zero-copy guest memory=%d (DM_GFX_ZEROCOPY)",enabled);}
    return enabled>0;
}
int recv_fd(int sock){char buf[512];char ctrl[CMSG_SPACE(sizeof(int)*8)];iovec io{buf,sizeof buf};msghdr m{};m.msg_iov=&io;m.msg_iovlen=1;m.msg_control=ctrl;m.msg_controllen=sizeof ctrl;
    if(recvmsg(sock,&m,0)<0)return -1;int fd=-1;
    for(cmsghdr *c=CMSG_FIRSTHDR(&m);c;c=CMSG_NXTHDR(&m,c))if(c->cmsg_level==SOL_SOCKET && c->cmsg_type==SCM_RIGHTS){int n=int((c->cmsg_len-CMSG_LEN(0))/sizeof(int));for(int i=0;i<n;i++){int f;memcpy(&f,CMSG_DATA(c)+i*sizeof(int),sizeof f);if(fd<0)fd=f;else close(f);}}
    return fd;}
bool map_chunk(const void *owner,uintptr_t pool_lo,size_t pool_n,uint64_t gen,uint8_t *lo,size_t n){
    int i=0,e=count.load();for(;i<e && table[i].n;i++){}if(i>=512){++capacity_fallbacks;if(sample(capacity_fallbacks))lifecycle_stats();return false;}
    // Reserve metadata before MAP_FIXED; failure leaves the original guest storage available to the copy path.
    Chunk next;next.sticky.assign((n+4095)/4096,0);next.backing=std::make_shared<Backing>();Backing &b=*next.backing;
    AHardwareBuffer_Desc d{};d.width=uint32_t(n);d.height=1;d.layers=1;d.format=AHARDWAREBUFFER_FORMAT_BLOB;
    d.usage=AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN|AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN|AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;
    // [perf5, from DOOM 2016 port] DM_GFX_ZC_CPU (default 0): CPU usage of the zero-copy pools. 0 = READ_OFTEN|WRITE_OFTEN (CPU-cached pages; the GPU
    // reaches them IO-coherently, i.e. every vertex fetch / UBO / SSBO read of the game's pools snoops the CPU caches),
    // 1 = READ_RARELY|WRITE_OFTEN (gralloc may hand out write-combined, GPU-friendly pages; CPU reads of the pools get slow).
    {static int zc_cpu=-1;if(zc_cpu<0){const char *e=getenv("DM_GFX_ZC_CPU");zc_cpu=e?atoi(e):0;xbg_logf("NVN zero-copy DM_GFX_ZC_CPU=%d",zc_cpu);}
     if(zc_cpu==1)d.usage=AHARDWAREBUFFER_USAGE_CPU_READ_RARELY|AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN|AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER;}
    AHardwareBuffer *allocated_ahb=nullptr;if(AHardwareBuffer_allocate(&d,&allocated_ahb)){xbg_logf("NVN zero-copy: AHardwareBuffer_allocate(%zu) failed",n);return false;}b.ahb=allocated_ahb;
    int sv[2]={-1,-1};if(socketpair(AF_UNIX,SOCK_STREAM,0,sv))return false;
    int fd=-1;if(!AHardwareBuffer_sendHandleToUnixSocket(b.ahb,sv[0]))fd=recv_fd(sv[1]);close(sv[0]);close(sv[1]);
    if(fd<0){xbg_logf("NVN zero-copy: no dma-buf fd");return false;}
    VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};eb.handleTypes=VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID;
    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bc.pNext=&eb;bc.size=n;bc.usage=arena_usage;
    VkAndroidHardwareBufferPropertiesANDROID props{VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkBuffer created=VK_NULL_HANDLE;if(vkCreateBuffer(cfg.device,&bc,nullptr,&created)){xbg_logf("NVN zero-copy: buffer creation failed");close(fd);return false;}b.buffer=created;
    if(get_props(cfg.device,b.ahb,&props)){xbg_logf("NVN zero-copy: buffer properties failed");close(fd);return false;}
    VkImportAndroidHardwareBufferInfoANDROID imp{VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID};imp.buffer=b.ahb;
    VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};ded.buffer=b.buffer;imp.pNext=&ded;
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};a.pNext=&imp;a.allocationSize=props.allocationSize;a.memoryTypeIndex=0;
    while(a.memoryTypeIndex<32 && !(props.memoryTypeBits&(1u<<a.memoryTypeIndex)))++a.memoryTypeIndex;
    // [ETERNAL] The pages are CPU-cached (READ_OFTEN|WRITE_OFTEN): import them as a HOST_CACHED|HOST_COHERENT type so the GPU reaches
    // them IO-coherently. Qualcomm's driver lists such a type first; Turnip lists 0x7 (uncached) first and 0xf second, so the first
    // allowed type left GPU and CPU caches out of step. DM_GFX_ZC_TYPE=<index> forces a type (A/B).
    {static int forced=-2;if(forced==-2){const char *e=getenv("DM_GFX_ZC_TYPE");forced=e&&*e?atoi(e):-1;}
     const VkMemoryPropertyFlags want=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
     if(forced>=0 && forced<32 && (props.memoryTypeBits>>forced&1))a.memoryTypeIndex=uint32_t(forced);
     else if(d.usage&AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN)for(uint32_t t=0;t<memories.memoryTypeCount;t++)
         if((props.memoryTypeBits>>t&1) && (memories.memoryTypes[t].propertyFlags&want)==want){a.memoryTypeIndex=t;break;}}
    {static unsigned told=0;if(told++<2){VkPhysicalDeviceMemoryProperties mp;vkGetPhysicalDeviceMemoryProperties(cfg.physical,&mp);
        std::string all;for(uint32_t t=0;t<mp.memoryTypeCount;t++){char b[48];snprintf(b,sizeof b," %u:%#x%s",t,unsigned(mp.memoryTypes[t].propertyFlags),props.memoryTypeBits>>t&1?"*":"");all+=b;}
        xbg_logf("NVN zero-copy memory: allowed=%#x picked=%u flags=%#x (1 dev-local 2 host-visible 4 coherent 8 cached); types%s",props.memoryTypeBits,a.memoryTypeIndex,a.memoryTypeIndex<mp.memoryTypeCount?unsigned(mp.memoryTypes[a.memoryTypeIndex].propertyFlags):0u,all.c_str());}}
    VkDeviceMemory allocated=VK_NULL_HANDLE;VkResult r=vkAllocateMemory(cfg.device,&a,nullptr,&allocated);
    if(r){imp.pNext=nullptr;allocated=VK_NULL_HANDLE;r=vkAllocateMemory(cfg.device,&a,nullptr,&allocated);}
    if(r){xbg_logf("NVN zero-copy: import failed %d",int(r));close(fd);return false;}b.memory=allocated;
    if(vkBindBufferMemory(cfg.device,b.buffer,b.memory,0)){xbg_logf("NVN zero-copy: buffer bind failed");close(fd);return false;}
    // carry the current contents over, then put the shared pages at the guest address
    void *tmp=mmap(nullptr,n,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
    if(tmp==MAP_FAILED){xbg_logf("NVN zero-copy: dma-buf mmap failed errno=%d",errno);close(fd);return false;}
    memcpy(tmp,lo,n);
    void *fixed=mmap(lo,n,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,0);munmap(tmp,n);close(fd);
    if(fixed!=lo)xbg_fatalf("NVN zero-copy: MAP_FIXED of guest pool %p+%zu failed errno=%d",(void*)lo,n,errno);   // the range is gone: cannot continue
    next.lo=uintptr_t(lo);next.n=n;next.owner=owner;next.pool_lo=pool_lo;next.pool_n=pool_n;next.generation=gen;
    table[i]=std::move(next);++table_ver;if(i<e)++reuses;else count.store(i+1,std::memory_order_release);++active;high_water=std::max(high_water,active);mapped_bytes+=n;
    return true;
}
// a whole guest pool, called synchronously from nvnMemoryPoolInitialize (before the game uses it as GPU memory)
void map_pool(const void *owner,void *p,size_t n){
    if(!on() || !owner || !p || n>UINTPTR_MAX-uintptr_t(p))return;
    std::lock_guard<std::mutex> l(mu);
    ++maps;const uint64_t gen=++generation;bool changed=forget(owner,uintptr_t(p),n,true);
    if(!(uintptr_t(p)&4095) && n>=(1u<<20) && !(n&4095))for(size_t at=0;at<n;at+=CHUNK){if(!map_chunk(owner,uintptr_t(p),n,gen,static_cast<uint8_t*>(p)+at,std::min(CHUNK,n-at)))break;changed=true;}
    if(changed)zc_mapping_changed(uint64_t(uintptr_t(p)),n);
    if(sample(++lifecycle_events)){xbg_logf("NVN ZC_MAP owner=%p generation=%llu range=%p+%zu",owner,(unsigned long long)gen,p,n);lifecycle_stats();}
}
void unmap_pool(const void *owner,void *p,size_t n){std::lock_guard<std::mutex> l(mu);bool changed=false;
    uint64_t first=UINT64_MAX,last=0;for(int i=0,e=count.load();i<e;i++){Chunk &c=table[i];if(c.n && c.owner==owner && c.pool_lo==uintptr_t(p) && c.pool_n==n){first=std::min<uint64_t>(first,c.lo);last=std::max<uint64_t>(last,c.lo+c.n);drop(c);changed=true;}}
    if(changed)zc_mapping_changed(first,last-first);
    if(sample(++lifecycle_events)){xbg_logf("NVN ZC_UNMAP owner=%p range=%p+%zu changed=%d",owner,p,n,int(changed));lifecycle_stats();}}
Chunk *find(uint64_t address,uint64_t bytes){
    if(fast_lookups()){   // MRU (consecutive draws read the same pool chunk), then binary search
        if(sorted_ver!=table_ver)rebuild_sorted();
        Chunk *c=mru;if(!c || address<c->lo || address-c->lo>=c->n){const int k=sorted_first(address);if(k<sorted_n && sorted[k].lo<=address){c=sorted[k].c;mru=c;}else c=nullptr;}
        return c && bytes<=c->n-(address-c->lo)?c:nullptr;}
    int n=count.load(std::memory_order_acquire);
    for(int i=0;i<n;i++){Chunk &c=table[i];if(address>=c.lo && address-c.lo<c.n){return bytes<=c.n-(address-c.lo)?&c:nullptr;}}
    return nullptr;
}
// replay-time CPU writes: never bind these pages directly again
void mark(uint64_t address,uint64_t bytes){
    if(enabled<=0 || !bytes)return;
    if(fast_lookups()){for(int k=sorted_first(address);k<sorted_n && sorted[k].lo<address+bytes;k++){Chunk &c=*sorted[k].c;   // every chunk overlapping [address, address+bytes)
        const uint64_t a=std::max<uint64_t>(address,c.lo)-c.lo,b=std::min<uint64_t>(address+bytes,c.lo+c.n)-c.lo;for(uint64_t pg=a>>12;pg<=(b-1)>>12;pg++)c.sticky[pg]=1;}return;}
    int n=count.load(std::memory_order_acquire);
    for(int i=0;i<n;i++){Chunk &c=table[i];if(address+bytes>c.lo && address<c.lo+c.n){uint64_t a=std::max<uint64_t>(address,c.lo)-c.lo,b=std::min<uint64_t>(address+bytes,c.lo+c.n)-c.lo;for(uint64_t pg=a>>12;pg<=(b-1)>>12;pg++)c.sticky[pg]=1;}}
}
uint64_t tail(uint64_t address){if(fast_lookups()){const Chunk *c=find(address,0);return c?c->lo+c->n-address:0;}int n=count.load(std::memory_order_acquire);for(int i=0;i<n;i++){Chunk &c=table[i];if(address>=c.lo && address-c.lo<c.n)return c.lo+c.n-address;}return 0;}   // bytes to the end of the chunk holding address
void pin(const std::shared_ptr<Backing> &backing,Slot &slot){const size_t i=size_t(&slot-slots);if(backing->pinned_serial[i]!=slot.zc_serial){slot.retire.objects.push_back(backing);backing->pinned_serial[i]=slot.zc_serial;}}
// Indirect arguments can survive a submission inside draw preparation; pin their actual handles again at command use.
void pin_buffer(VkBuffer buffer,VkCommandBuffer command){if(enabled<=0 || !buffer)return;Slot *target=nullptr;for(auto &s:slots)if(s.cmd==command){target=&s;break;}
    if(!target || !target->recording){static uint64_t stale=0;if(sample(++stale))xbg_logf("NVN ZC indirect command mismatch command=%p target=%d recording=%d pending=%d",(void*)command,target?int(target-slots):-1,target?int(target->recording):0,target?int(target->pending):0);if(!target || !target->pending)return;}
    for(int i=0,e=count.load();i<e;i++){Chunk &c=table[i];if(c.n && c.backing->buffer==buffer){pin(c.backing,*target);return;}}}
// [ETERNAL snap-reasons] DM_GFX_SNAP_REASONS (default 1; 0 off, 2 classify every no-chunk miss): why a snapshot() / uniform_snapshot() was not served zero-copy, per
// snap_site (0 other 1 vertex 2 index 3 storage 4 texel 5 uniform). sticky/align/pending/sync are exact; "nochunk" = the address is in no mapped chunk, "straddle" = it is in one
// but the range runs past the chunk end (pool end or the 64 MB chunk boundary: a bound range larger than what the draw reads, see DM_GFX_SNAP_TRIM). Their pool class
// (virtual / physical memfd / small <1 MiB / unaligned / big normal / none) is sampled 1 in 64 (the lookups take the pool mutex) and printed scaled.
enum Why:uint8_t{ZW_OK,ZW_SYNC,ZW_PEND,ZW_NOCHUNK,ZW_STRADDLE,ZW_ALIGN,ZW_STICKY,ZW_N};
enum Cls:uint8_t{C_VIRT,C_PHYS,C_SMALL,C_UNAL,C_BIG,C_NONE,C_N};
uint8_t why=ZW_OK;uint64_t miss_n[6][ZW_N]={},miss_b[6][ZW_N]={},site_hit[6]={},cls_n[2][6][C_N]={},probe_same[6]={},probe_in[6]={},probe_in_b[6]={},nc_tick=0;
int reasons_mode(){static int m=-1;if(m<0){const char *e=getenv("DM_GFX_SNAP_REASONS");m=e&&*e?atoi(e):1;xbg_logf("NVN snap-reasons=%d (DM_GFX_SNAP_REASONS: zero-copy miss reasons per snap site)",m);}return m;}
void classify(unsigned s,unsigned w,uint64_t a,uint64_t n,uint64_t weight){
    unsigned c=C_NONE;int k=0;
#ifdef DM_GAME_ETERNAL
    if(nvn_pool_kind)k=nvn_pool_kind(reinterpret_cast<const void*>(uintptr_t(a)));   // declared weak only for Eternal (the other games build this file without the virtual pools)
#endif
    if(k==1)c=C_VIRT;else if(k==2)c=C_PHYS;else{uint64_t lo=0,hi=0;if(mtl_addr_range(a,n,&lo,&hi)){const uint64_t sz=hi-lo;c=(lo&4095)||(sz&4095)?C_UNAL:sz<(1u<<20)?C_SMALL:C_BIG;}}
    cls_n[w==ZW_STRADDLE][s][c]+=weight;}
inline void miss_note(uint8_t w,uint64_t a,uint64_t n,unsigned site=snap_site){const int m=reasons_mode();if(!m)return;const unsigned s=site<6?site:0;++miss_n[s][w];miss_b[s][w]+=n;
    if((w==ZW_NOCHUNK || w==ZW_STRADDLE) && (m>=2 || !(++nc_tick&63)))classify(s,w,a,n,m>=2?1:64);}
inline void note_hit(unsigned site=snap_site){++site_hit[site<6?site:0];}
bool view(uint64_t address,uint64_t bytes,VkDeviceSize align,Buffer &out){
    why=ZW_NOCHUNK;
    if(enabled<=0 || !bytes)return false;
    Chunk *c=find(address,bytes);if(!c){why=find(address,0)?ZW_STRADDLE:ZW_NOCHUNK;return false;}
    const uint64_t off=address-c->lo;if(align>1 && off%align){++align_misses;why=ZW_ALIGN;return false;}
    for(uint64_t pg=off>>12;pg<=(off+bytes-1)>>12;pg++)if(c->sticky[pg]){++sticky_misses;why=ZW_STICKY;return false;}
    Slot &s=recording_slot();Backing &b=*c->backing;pin(c->backing,s);
    out=Buffer{};out.buffer=b.buffer;out.memory=b.memory;out.offset=off;out.size=bytes;out.mapped=reinterpret_cast<void*>(address);out.coherent=true;++hits;return true;
}
// one line per NVN PERF block (f frames); counts are per frame
void miss_report(double f){if(enabled<=0 || !reasons_mode())return;static const char *sn[6]={"other","vertex","index","storage","texel","uniform"},*wn[ZW_N]={"","sync","pend","nochunk","straddle","align","sticky"},*cn[C_N]={"virt","phys","small","unal","big","none"};
    char line[1400];int at=snprintf(line,sizeof line,"NVN PERF snap-miss");
    for(unsigned s=0;s<6;s++){uint64_t miss=0;for(unsigned w=1;w<ZW_N;w++)miss+=miss_n[s][w];if(!miss && !site_hit[s])continue;
        at+=snprintf(line+at,sizeof line-at," | %s zc=%.0f miss=%.0f",sn[s],site_hit[s]/f,miss/f);
        for(unsigned w=1;w<ZW_N && at<int(sizeof line)-120;w++)if(miss_n[s][w])at+=snprintf(line+at,sizeof line-at," %s=%.0f(%.2fMB)",wn[w],miss_n[s][w]/f,miss_b[s][w]/1048576.0/f);
        for(unsigned k=0;k<2;k++){bool any=false;for(unsigned c=0;c<C_N;c++)if(cls_n[k][s][c])any=true;if(!any)continue;
            at+=snprintf(line+at,sizeof line-at," %s:",k?"straddle":"nochunk");for(unsigned c=0;c<C_N && at<int(sizeof line)-80;c++)if(cls_n[k][s][c])at+=snprintf(line+at,sizeof line-at," %s=%.0f",cn[c],cls_n[k][s][c]/f);}
        if(probe_same[s] || probe_in[s])at+=snprintf(line+at,sizeof line-at," | miss re-keyed: same-base=%.0f inside-earlier=%.0f(%.2fMB)",probe_same[s]/f,probe_in[s]/f,probe_in_b[s]/1048576.0/f);
        if(at>=int(sizeof line)-120)break;}
    xbg_logf("%s",line);
    memset(miss_n,0,sizeof miss_n);memset(miss_b,0,sizeof miss_b);memset(site_hit,0,sizeof site_hit);memset(cls_n,0,sizeof cls_n);memset(probe_same,0,sizeof probe_same);memset(probe_in,0,sizeof probe_in);memset(probe_in_b,0,sizeof probe_in_b);}
}
// [ETERNAL snap-reasons] DM_GFX_SNAP_TRIM (default 0): vertex snapshots cover what the draw reads instead of the whole bound range (see snap_trim_bytes at the draw).
// 1: non-indexed draws and per-instance streams, 2: also indexed draws (max index scanned in the index snapshot). A shorter range is also likelier to fit the zero-copy chunk.
// DM_GFX_SNAP_FRONT (default 0): 1 = the exact-key snapshot front (SnapFront) is asked before the zero-copy lookup (a repeated miss skips overlaps_pending + chunk find),
// 2 = also a miss whose range lies inside an earlier snapshot of the same submission is a view into it (no new copy).
int snap_trim_mode(){static int m=-1;if(m<0){const char *e=getenv("DM_GFX_SNAP_TRIM");m=e&&*e?atoi(e):0;xbg_logf("NVN snap-trim=%d (DM_GFX_SNAP_TRIM: vertex snapshot limited to the range the draw reads; 1 non-indexed, 2 + indexed)",m);}return m;}
int snap_front_mode(){static int m=-1;if(m<0){const char *e=getenv("DM_GFX_SNAP_FRONT");m=e&&*e?atoi(e):0;xbg_logf("NVN snap-front=%d (DM_GFX_SNAP_FRONT: 1 front before zero-copy lookup, 2 + sub-views of earlier snapshots)",m);}return m;}
uint64_t snap_front_early=0,snap_sub_views=0,snap_sub_bytes=0,snap_trim_binds=0,snap_trim_saved=0,snap_trim_scans=0,snap_trim_scan_idx=0,snap_trim_full=0;
// An earlier snapshot of this submission (key (base,len)) that holds [address, address+bytes): only the few entries just below `address` are looked at.
const Buffer *snap_containing(const SnapMap &m,uint64_t address,uint64_t bytes,uint64_t &base,bool &same_base){
    same_base=false;auto it=m.upper_bound(std::make_pair(address,UINT64_MAX));
    for(int k=0;k<6 && it!=m.begin();k++){--it;const uint64_t b=it->first.first;if(address-b>snapshot_maxlen)break;if(b==address)same_base=true;if(it->first.second>=bytes+(address-b)){base=b;return &it->second;}}
    return nullptr;}
bool overlaps_pending(uint64_t address,uint64_t bytes);
bool snap_no_sync=false;bool gpu_merge_pending(uint64_t base,uint64_t bytes,const std::function<Buffer()> &alloc,Buffer &dst);   // [DOOM] GPU-indirect index range: overlapping pending results are arguments, not indices
Buffer snapshot_slow(uint64_t address,size_t bytes,VkDeviceSize align);
Buffer snapshot(uint64_t address,size_t bytes,VkDeviceSize align=4){CPU_SCOPE(Snapshot);
    SnapFront &f=snap_front_for(0,address,bytes);
    if(snap_front_mode()>=1 && f.epoch==snapshot_epoch && f.address==address && f.bytes==bytes){++perf.snapshot_hits;++snap_front_hits;++snap_front_early;return f.buffer;}   // [ETERNAL snap-reasons] DM_GFX_SNAP_FRONT
    if(zc::enabled>0){if(!snap_no_sync){Buffer z;if(!overlaps_pending(address,bytes)){if(zc::view(address,bytes,align,z)){zc::note_hit();return z;}zc::miss_note(zc::why,address,bytes);}else{if(zc::find(address,bytes))++zc::pending_misses;zc::miss_note(zc::ZW_PEND,address,bytes);}}else zc::miss_note(zc::ZW_SYNC,address,bytes);}
    if(f.epoch==snapshot_epoch && f.address==address && f.bytes==bytes){++perf.snapshot_hits;++snap_front_hits;return f.buffer;}
    Buffer b=snapshot_slow(address,bytes,align);f.address=address;f.bytes=bytes;f.epoch=snapshot_epoch;f.buffer=b;return b;
}
Buffer snapshot_slow(uint64_t address,size_t bytes,VkDeviceSize align){
    auto key=std::make_pair(address,uint64_t(bytes));auto it=snapshots.find(key);
    if(it!=snapshots.end()){++perf.snapshot_hits;++snap_map_hits;return it->second;}
    {Buffer view;if(pending_view(address,bytes,align,view)){snapshots.emplace(key,view);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return view;}}
    // [ETERNAL snap-reasons] a miss whose range lies inside an earlier snapshot of this submission (DM_GFX_SNAP_FRONT=2: a view into it; else counted, sampled 1 in 64)
    if(snap_front_mode()>=2 || zc::reasons_mode()){static unsigned tick=0;if(snap_front_mode()>=2 || zc::reasons_mode()>=2 || !(++tick&63)){uint64_t base=0;bool same=false;const Buffer *e=snap_containing(snapshots,address,bytes,base,same);
        const unsigned st=snap_site<6?snap_site:0,wgt=snap_front_mode()>=2 || zc::reasons_mode()>=2?1:64;
        if(same)zc::probe_same[st]+=wgt;if(e){zc::probe_in[st]+=wgt;zc::probe_in_b[st]+=uint64_t(bytes)*wgt;
            if(snap_front_mode()>=2 && e->buffer && !overlaps_pending(address,bytes)){Buffer sub=*e;const uint64_t delta=address-base;if(!((sub.offset+delta)%std::max<VkDeviceSize>(align,4))){sub.offset+=delta;sub.size=bytes;if(sub.mapped)sub.mapped=static_cast<uint8_t*>(sub.mapped)+delta;
                snapshots.emplace(key,sub);++snap_sub_views;snap_sub_bytes+=bytes;return sub;}}}}}
    ++perf.snapshot_misses;perf.snapshot_bytes+=bytes;snap_site_req[snap_site<6?snap_site:0]+=bytes;if(snap_site==3){static unsigned logged=0;if(logged<40 && bytes>=65536){++logged;xbg_logf("NVN PERF storage_snapshot addr=%#llx bytes=%zu frame=%llu",(unsigned long long)address,bytes,(unsigned long long)stats.presents.load());}++storage_snap_count;if(timing_now())for(uint64_t pg=address>>12;pg<=(address+bytes-1)>>12;pg++)storage_pages.insert(pg);}   // page union: timed frames only (~4.8k inserts per D2R frame)
    {static unsigned n=0;for(auto &w:pending_writebacks)if(xbg_wb_overlaps(address,bytes,w.addr,w.bytes)){if(n++<20)xbg_logf("NVN snapshot partial-cover sync site=%u read=%#llx+%zu writeback=%#llx+%llu align=%llu",snap_site,(unsigned long long)address,bytes,(unsigned long long)w.addr,(unsigned long long)w.bytes,(unsigned long long)align);break;}}
    {Buffer m;if(!snap_no_sync && gpu_merge_pending(address,bytes,[&]{return stream_buffer(bytes,reinterpret_cast<const void*>(address),bytes);},m))return m;}
    if(!snap_no_sync)
    cpu_access(address,bytes,1);   // a pending GPU result that only partly covers the range (or is misaligned for a view) lands first
    if(snap_site==3 && bytes>=wtrack::min_bytes && wtrack::enabled && !ab_off("wtrack")){Buffer t;if(wtrack::snapshot(address,bytes,t)){snapshots.emplace(key,t);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return t;}}
    if((snap_site==1 || snap_site==2) && vcache::enabled && !ab_off("vcache")){Buffer v;if(vcache::lookup(address,bytes,v)){snapshots.emplace(key,v);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return v;}}
    snap_site_bytes[snap_site<6?snap_site:0]+=bytes;
    Buffer b=stream_buffer(bytes,reinterpret_cast<const void*>(address),bytes,false);snapshots.emplace(key,b);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,bytes);return b;
}
struct Commands {
    VkCommandBuffer command{};bool draw=false,lazy=false;
    // Non-draw operations keep the former submit-per-operation semantics: they
    // end any open pass and are fenced by full barriers before and after.
    // line: the constructing call site, so NVN PERF pass_end_lines / GPASS end= tell partial uploads, VT readbacks and other
    // non-draw ops apart (perf4; all of them used to show as this constructor's line).
    // lazy_barriers [ETERNAL gpu-sync, DM_GFX_DISPATCH_LAZY=2 buffer-only dispatches]: the pass still ends (a dispatch cannot run inside
    // one) but no full barrier is recorded; the caller orders hazards like a draw (storage_unbarriered / view_writeback).
    explicit Commands(bool is_draw=false,int line=__builtin_LINE(),bool lazy_barriers=false):draw(is_draw),lazy(lazy_barriers){Slot &s=recording_slot();command=s.cmd;++perf.ops;++s.ops;
        if(!draw){end_open_pass(line);if(!lazy)full_barrier(command);}}
    void finish(){if(!draw){end_open_pass();if(!lazy)full_barrier(command);}}
};
VkFormat format(int f) {
    static const VkFormat table[]={VK_FORMAT_UNDEFINED,
        VK_FORMAT_R8_UNORM,VK_FORMAT_R8_SNORM,VK_FORMAT_R8_UINT,VK_FORMAT_R8_SINT,
        VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16_UNORM,VK_FORMAT_R16_SNORM,VK_FORMAT_R16_UINT,VK_FORMAT_R16_SINT,
        VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32_UINT,VK_FORMAT_R32_SINT,
        VK_FORMAT_R8G8_UNORM,VK_FORMAT_R8G8_SNORM,VK_FORMAT_R8G8_UINT,VK_FORMAT_R8G8_SINT,
        VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_R16G16_UNORM,VK_FORMAT_R16G16_SNORM,VK_FORMAT_R16G16_UINT,VK_FORMAT_R16G16_SINT,
        VK_FORMAT_R32G32_SFLOAT,VK_FORMAT_R32G32_UINT,VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R8G8B8_UNORM,VK_FORMAT_R8G8B8_SNORM,VK_FORMAT_R8G8B8_UINT,VK_FORMAT_R8G8B8_SINT,
        VK_FORMAT_R16G16B16_SFLOAT,VK_FORMAT_R16G16B16_UNORM,VK_FORMAT_R16G16B16_SNORM,VK_FORMAT_R16G16B16_UINT,VK_FORMAT_R16G16B16_SINT,
        VK_FORMAT_R32G32B32_SFLOAT,VK_FORMAT_R32G32B32_UINT,VK_FORMAT_R32G32B32_SINT,
        VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SNORM,VK_FORMAT_R8G8B8A8_UINT,VK_FORMAT_R8G8B8A8_SINT,
        VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R16G16B16A16_UNORM,VK_FORMAT_R16G16B16A16_SNORM,VK_FORMAT_R16G16B16A16_UINT,VK_FORMAT_R16G16B16A16_SINT,
        VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32G32B32A32_UINT,VK_FORMAT_R32G32B32A32_SINT,
        VK_FORMAT_S8_UINT,VK_FORMAT_D16_UNORM,VK_FORMAT_X8_D24_UNORM_PACK32,VK_FORMAT_D32_SFLOAT,VK_FORMAT_D24_UNORM_S8_UINT,VK_FORMAT_D32_SFLOAT_S8_UINT};
    if(f>0 && f<int(sizeof(table)/sizeof(*table))) return table[f];
    // NVN ASTC 0x79-0x86 (LDR) / 0x87-0x94 (sRGB), order 4x4 5x4 5x5 6x5 6x6 8x5 8x6 8x8 10x5 10x6 10x8 10x10 12x10 12x12 = Vulkan order.
    if(f>=0x79 && f<=0x94){int k=(f-0x79)%14;return VkFormat(int(VK_FORMAT_ASTC_4x4_UNORM_BLOCK)+2*k+(f>=0x87?1:0));}
    // NVN BC 0x41-0x50: DXT1 RGB/RGBA, DXT3, DXT5, the same four sRGB, RGTC1 U/S, RGTC2 U/S, BPTC unorm/sRGB, BPTC sfloat/ufloat
    // (the decoder: 0x41 opaque BC1, 0x4f signed BC6H). Used as such only with native_bc; otherwise BC is decoded on upload.
    if(f>=0x41 && f<=0x50){static const VkFormat bc[16]={VK_FORMAT_BC1_RGB_UNORM_BLOCK,VK_FORMAT_BC1_RGBA_UNORM_BLOCK,VK_FORMAT_BC2_UNORM_BLOCK,VK_FORMAT_BC3_UNORM_BLOCK,
        VK_FORMAT_BC1_RGB_SRGB_BLOCK,VK_FORMAT_BC1_RGBA_SRGB_BLOCK,VK_FORMAT_BC2_SRGB_BLOCK,VK_FORMAT_BC3_SRGB_BLOCK,VK_FORMAT_BC4_UNORM_BLOCK,VK_FORMAT_BC4_SNORM_BLOCK,
        VK_FORMAT_BC5_UNORM_BLOCK,VK_FORMAT_BC5_SNORM_BLOCK,VK_FORMAT_BC7_UNORM_BLOCK,VK_FORMAT_BC7_SRGB_BLOCK,VK_FORMAT_BC6H_SFLOAT_BLOCK,VK_FORMAT_BC6H_UFLOAT_BLOCK};return bc[f-0x41];}
    switch(f){case 0x37:case 0x38:return VK_FORMAT_R8G8B8A8_SRGB;case 0x3d:return VK_FORMAT_A2B10G10R10_UNORM_PACK32;case 0x3e:return VK_FORMAT_A2B10G10R10_UINT_PACK32;case 0x3f:return VK_FORMAT_B10G11R11_UFLOAT_PACK32;case 0x40:return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;case 0x6d:return VK_FORMAT_R8G8B8A8_UNORM;case 0x9a:return VK_FORMAT_B8G8R8A8_UNORM;default:xbg_fatalf("Unsupported NVN format %#x",f);}
}
VkImageAspectFlags aspect(int f){if(f==0x31)return VK_IMAGE_ASPECT_STENCIL_BIT;if(f>=0x32 && f<=0x34)return VK_IMAGE_ASPECT_DEPTH_BIT;if(f==0x35 || f==0x36)return VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT;return VK_IMAGE_ASPECT_COLOR_BIT;}
VkFormat decoded_format(uint32_t pixels) {
    switch(pixels){
    case XBG_RGBA8_UNORM:return VK_FORMAT_R8G8B8A8_UNORM;
    case XBG_RGBA8_SRGB:return VK_FORMAT_R8G8B8A8_SRGB;
    case XBG_R16_UNORM:return VK_FORMAT_R16_UNORM;
    case XBG_RG16_UNORM:return VK_FORMAT_R16G16_UNORM;
    case XBG_R16_SNORM:return VK_FORMAT_R16_SNORM;
    case XBG_RG16_SNORM:return VK_FORMAT_R16G16_SNORM;
    case XBG_RGBA16_SFLOAT:return VK_FORMAT_R16G16B16A16_SFLOAT;
    case XBG_R8_UNORM:return VK_FORMAT_R8_UNORM;
    case XBG_RG8_UNORM:return VK_FORMAT_R8G8_UNORM;
    default:xbg_fatalf("Invalid decoded BC pixel format %u",pixels);
    }
}
// Read-only capability report, logged once at initialization: what this device actually supports, so a missing capability can be
// named precisely (a Vulkan 1.1 driver lacks much of what 1.3 drivers report) instead of being read off the first fatal error.
void capability_report(){
    const VkPhysicalDeviceFeatures &f=cfg.enabled_core;const VkPhysicalDeviceLimits &l=properties.limits;
    xbg_logf("NVN caps device=\"%s\" vendor=%#x id=%#x api=%u.%u.%u driver=%#x",properties.deviceName,properties.vendorID,properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),VK_API_VERSION_MINOR(properties.apiVersion),VK_API_VERSION_PATCH(properties.apiVersion),properties.driverVersion);
    xbg_logf("NVN caps features drawParameters=%u storageReadWithoutFormat=%u storageWriteWithoutFormat=%u storageExtendedFormats=%u gatherExtended=%u "
        "tessellation=%u geometry=%u occlusionQueryPrecise=%u depthBounds=%u depthClamp=%u fillModeNonSolid=%u bc=%u astcLdr=%u etc2=%u "
        "anisotropy=%u logicOp=%u dualSrcBlend=%u independentBlend=%u clipDistance=%u cullDistance=%u float64=%u int64=%u int16=%u",
        unsigned(cfg.enabled_shader_draw_parameters),f.shaderStorageImageReadWithoutFormat,f.shaderStorageImageWriteWithoutFormat,f.shaderStorageImageExtendedFormats,
        f.shaderImageGatherExtended,f.tessellationShader,f.geometryShader,f.occlusionQueryPrecise,f.depthBounds,f.depthClamp,f.fillModeNonSolid,
        f.textureCompressionBC,f.textureCompressionASTC_LDR,f.textureCompressionETC2,f.samplerAnisotropy,f.logicOp,f.dualSrcBlend,f.independentBlend,
        f.shaderClipDistance,f.shaderCullDistance,f.shaderFloat64,f.shaderInt64,f.shaderInt16);
    xbg_logf("NVN caps subgroup size=%u stages=%#x ops=%#x quadAllStages=%u",subgroup.subgroupSize,subgroup.supportedStages,subgroup.supportedOperations,subgroup.quadOperationsInAllStages);
    xbg_logf("NVN caps limits ubRange=%u sbRange=%u ubDyn=%u sbDyn=%u ubAlign=%llu sbAlign=%llu texelAlign=%llu stageSamplers=%u stageSampled=%u "
        "stageStorageImages=%u stageUB=%u stageSB=%u boundSets=%u colorAttachments=%u sharedMemory=%u workgroupInvocations=%u viewports=%u maxAnisotropy=%g",
        l.maxUniformBufferRange,l.maxStorageBufferRange,l.maxDescriptorSetUniformBuffersDynamic,l.maxDescriptorSetStorageBuffersDynamic,
        (unsigned long long)l.minUniformBufferOffsetAlignment,(unsigned long long)l.minStorageBufferOffsetAlignment,(unsigned long long)l.minTexelBufferOffsetAlignment,
        l.maxPerStageDescriptorSamplers,l.maxPerStageDescriptorSampledImages,l.maxPerStageDescriptorStorageImages,l.maxPerStageDescriptorUniformBuffers,
        l.maxPerStageDescriptorStorageBuffers,l.maxBoundDescriptorSets,l.maxColorAttachments,l.maxComputeSharedMemorySize,l.maxComputeWorkGroupInvocations,
        l.maxViewports,double(l.maxSamplerAnisotropy));
    // Every core format up to ASTC 12x12 sRGB (BC, ETC2 and ASTC included) as vkformat:optimalTilingFeatures/bufferFeatures
    // (VkFormatFeatureFlagBits); formats with neither are left out.
    std::string line;unsigned n=0;
    for(int v=1;v<=int(VK_FORMAT_ASTC_12x12_SRGB_BLOCK);v++){const VkFormatProperties &p=format_properties(VkFormat(v));if(!p.optimalTilingFeatures && !p.bufferFeatures)continue;
        char item[40];snprintf(item,sizeof(item)," %d:%#x/%#x",v,p.optimalTilingFeatures,p.bufferFeatures);line+=item;
        if(++n%10==0){xbg_logf("NVN caps formats%s",line.c_str());line.clear();}}
    if(!line.empty())xbg_logf("NVN caps formats%s",line.c_str());
}
// [ETERNAL] serials of images moved out of GENERAL (Image::transition): the bindless mirror's per-submission layout pass reads
// only the new entries instead of every mirrored id (~20k ids x 2 x ~7 submissions a frame of hash lookups in game).
std::vector<uint64_t> left_general;uint64_t left_general_base=0;
struct Image {
    tex_t source{}; uint64_t provenance_epoch=0,provenance_writer=0;unsigned provenance_write_site=0; VkImage image{};VkDeviceMemory memory{};VkFormat fmt{};VkImageLayout layout=VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageAspectFlags aspects{};VkImageUsageFlags usage{};uint32_t width{},height{},depth=1,levels{},layers{},bpp{};VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT;bool uploaded=false,gpu_written=false,decoded=false,mutable_format=false;VkImageCreateInfo create{}; // create: as created (no pNext), for upgrade_mutable
    bool sampled_ever=false,storage_dirty=false;uint64_t storage_write=0,prior_write=0;std::vector<VkFormat> view_formats;   // formats listed at the mutable upgrade (empty: no list, any format)
       // [DOOM] storage-only images (VT feedback) need no barrier between draws
    uint64_t cpu_hash=0,checked_submission=UINT64_MAX,last_write=0;uint32_t stable_checks=0;int64_t mem_bytes=0,bc_bytes=0,bc_data=0;
    // 最近一次经 get_image 取用时的 slot_serial：等于当前值，说明这次提交里已有命令用过它（gfx-upload-prologue 据此判断能否提前上传）。
    // slot_serial at the last get_image of this image: equal to the current value means a command of this submission already used it
    // (gfx-upload-prologue decides by it whether an upload may go ahead of the submission).
    uint64_t slot_use=0;
    uint64_t dirty_stamp=0,dirty_seen=0;   // tex_dirty: the tracker stamp of the checked content (0: not tracked yet) and the tracker generation last checked
#ifdef DM_GAME_ETERNAL
    uint64_t sparse_gen=0,sparse_stamp=0;bool sparse=false;   // [ETERNAL] storage in a virtual pool: mapping generation and dirty stamp of the checked content (sparse_check)
    uint64_t ev_mark=0;   // [ETERNAL] bindless-events: bev::mark of the drain this image was last appended to bev::log in
#endif
    std::map<std::array<uint32_t,8>,VkImageView> views;std::vector<std::vector<uint64_t>> fb_keys; // fb_keys: persistent framebuffers using these views
    std::map<VkImageView,VkComponentMapping> capture_components; // startup gfx-capture-details only, actual successful creation values
    ~Image(){image_bytes_live-=mem_bytes;bc_image_bytes_live-=bc_bytes;bc_data_bytes_live-=bc_data;forget_framebuffers(*this);for(auto &v:views)vkDestroyImageView(cfg.device,v.second,nullptr);if(image)vkDestroyImage(cfg.device,image,nullptr);if(memory)vkFreeMemory(cfg.device,memory,nullptr);}
    void transition(VkCommandBuffer cmd,VkImageLayout next){
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};b.oldLayout=layout;b.newLayout=next;b.image=image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        b.subresourceRange={aspects,0,levels,0,layers};b.srcAccessMask=layout==VK_IMAGE_LAYOUT_UNDEFINED?0:VK_ACCESS_MEMORY_WRITE_BIT|VK_ACCESS_MEMORY_READ_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&b);layout=next;
        if(next!=VK_IMAGE_LAYOUT_GENERAL){if(left_general.size()>=(1u<<16)){left_general_base+=left_general.size();left_general.clear();}left_general.push_back(source.serial);}
    }
    VkFormat view_format(const view_t *v) const {
        if(!v || !v->set_format || v->format==source.d.format)return fmt;
        if(decoded){
            need(xbg_bc_view_compatible(source.d.format,v->format),"BC texture view must retain compression and signedness");
            xbg_bc_format info;need(xbg_bc_format_info(v->format,&info)==0,"Invalid BC view format");
            return decoded_format(info.pixels);
        }
        if(source.d.format>=0x41 && source.d.format<=0x50){need(xbg_bc_view_compatible(source.d.format,v->format),"BC texture view must retain compression and signedness");return format(v->format);}   // native BC
        int bw,bh,bytes=nvn_fmt_bpb(v->format,&bw,&bh);
        need(aspects==VK_IMAGE_ASPECT_COLOR_BIT && aspect(v->format)==aspects && bw==1 && bh==1 && bytes==int(bpp),"Incompatible NVN texture view format class");
        return format(v->format);
    }
    // mip / layer range of a sampled view as view() builds it (NVN count 0 = all from the base)
    void view_range(const view_t *v,uint32_t &base,uint32_t &n,uint32_t &layer,uint32_t &ls) const {
        base=v&&v->set_levels?v->base_level:0;n=v&&v->set_levels?v->nlevels:levels;layer=v&&v->set_layers?v->min_layer:0;ls=v&&v->set_layers?v->nlayers:layers;
        if(v&&v->set_levels&&!n&&base<levels)n=levels-base;if(v&&v->set_layers&&!ls&&layer<layers)ls=layers-layer;}
    VkImageView view(const view_t *v,bool attachment=false,bool storage=false,VkFormat force=VK_FORMAT_UNDEFINED,int force_target=-1){
        uint32_t base=v&&v->set_levels?v->base_level:0,n=v&&v->set_levels?v->nlevels:levels;
        uint32_t layer=v&&v->set_layers?v->min_layer:0,ls=v&&v->set_layers?v->nlayers:layers;
        if(v&&v->set_levels&&!n&&base<levels)n=levels-base;      // NVN: a count of 0 = every level / layer from the base (Eternal: SetLevels(v, 0, 0))
        if(v&&v->set_layers&&!ls&&layer<layers)ls=layers-layer;
        need(base<levels && n && n<=levels-base && layer<layers && ls && ls<=layers-layer,"Invalid texture view range");
        if(attachment){need(ls==1,"Layered rendering not implemented");n=1;}
        VkFormat vf=force!=VK_FORMAT_UNDEFINED?force:view_format(v);
        if(vf!=fmt){static std::set<std::pair<int,int>> seen;if(seen.insert({int(fmt),int(vf)}).second)xbg_logf("NVN viewfmt image=%d view=%d nvn=%#x->%#x attachment=%d storage=%d mutable=%d",int(fmt),int(vf),source.d.format,v?v->format:0,int(attachment),int(storage),int(mutable_format));
            if(!mutable_format || (!view_formats.empty() && std::find(view_formats.begin(),view_formats.end(),vf)==view_formats.end()))upgrade_mutable(*this,vf);}
        else if(mutable_test && !mutable_format && !attachment && !storage && aspects==VK_IMAGE_ASPECT_COLOR_BIT && source.serial%mutable_test==0)upgrade_mutable(*this);
        int target=force_target>=0?force_target:v&&v->set_target?v->target:source.d.target;
        VkImageViewType type=target==2?VK_IMAGE_VIEW_TYPE_3D:target==0?VK_IMAGE_VIEW_TYPE_1D:target==3?VK_IMAGE_VIEW_TYPE_1D_ARRAY:target==4||target==6?VK_IMAGE_VIEW_TYPE_2D_ARRAY:VK_IMAGE_VIEW_TYPE_2D;
#ifdef DM_GAME_ETERNAL
        if(source.d.depth>1 && target!=2){static unsigned n3=0;if(n3++<16)xbg_logf("NVN 3D view mismatch serial=%llu d.target=%d depth=%d view set_target=%d target=%d set_levels=%d levels=%d/%d",(unsigned long long)source.serial,source.d.target,source.d.depth,v?v->set_target:-1,v?v->target:-1,v?v->set_levels:-1,v?v->base_level:-1,v?v->nlevels:-1);}
#endif
        need(!attachment || source.d.target!=2,"Rendering directly to volume slices requires 2D compatible views");
        if(!attachment && (target==8 || target==9))type=target==8?VK_IMAGE_VIEW_TYPE_CUBE:VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        if(attachment){need(source.d.target!=0 && source.d.target!=3,"1D render targets require 2D storage adaptation");type=VK_IMAGE_VIEW_TYPE_2D;}
        VkImageAspectFlags view_aspects=!attachment && (aspects&VK_IMAGE_ASPECT_DEPTH_BIT)?VK_IMAGE_ASPECT_DEPTH_BIT:aspects;
#ifdef DM_GAME_DOOM
        // [DOOM] Depth-stencil texturing mode STENCIL (texture builder or view): sample the stencil aspect of a depth-stencil image.
        bool want_stencil=!attachment && !storage && (v && v->set_dsmode?v->dsmode!=0:source.stencil!=0);
        if(want_stencil){need(aspects&VK_IMAGE_ASPECT_STENCIL_BIT,"Stencil texturing on an image without stencil");view_aspects=VK_IMAGE_ASPECT_STENCIL_BIT;}
        // [DOOM] Component swizzle (a view's replaces the texture's), sampled views only; packed 3 bits per channel, 0 = identity.
        uint32_t swz=0;
        if(!attachment && !storage){unsigned w=v && v->set_swizzle?(v->swz[0]&7u)|(v->swz[1]&7u)<<3|(v->swz[2]&7u)<<6|(v->swz[3]&7u)<<9:source.set_swz?source.swz:(2u|3u<<3|4u<<6|5u<<9);
            static int noswz=-1;if(noswz<0){const char *e=getenv("DM_GFX_NO_SWIZZLE");noswz=e&&atoi(e)?1:0;}
            if(w!=(2u|3u<<3|4u<<6|5u<<9) && !noswz)swz=w|1u<<12;}
#else
        const uint32_t swz=0;
#endif
        VkImageUsageFlags view_usage=attachment?(aspects==VK_IMAGE_ASPECT_COLOR_BIT?VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT:VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT):storage?VK_IMAGE_USAGE_STORAGE_BIT:VK_IMAGE_USAGE_SAMPLED_BIT;
        need((usage&view_usage)==view_usage,"Image was not allocated for requested view usage");
        const VkFormatProperties &supported=format_properties(vf);
        VkFormatFeatureFlags feature=attachment?(aspects==VK_IMAGE_ASPECT_COLOR_BIT?VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT:VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT):storage?VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT:VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
        need(supported.optimalTilingFeatures&feature,"Actual view format does not support requested usage");
        std::array<uint32_t,8> key{base,n,layer,ls,uint32_t(vf),uint32_t(type),view_aspects,view_usage|swz<<16};auto it=views.find(key);if(it!=views.end())return it->second;
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=image;vi.viewType=type;vi.format=vf;vi.subresourceRange={aspects,base,n,layer,ls};
        vi.subresourceRange.aspectMask=view_aspects;
        VkImageViewUsageCreateInfo vu{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};vu.usage=view_usage;vi.pNext=&vu;
        unsigned view_code=v&&v->set_format?v->format:source.d.format;
        if(!attachment && !storage && (view_code==0x37 || view_code==0x6d))vi.components.a=VK_COMPONENT_SWIZZLE_ONE;
        if(swz){   // NVN swizzle 0 zero 1 one 2..5 R G B A, composed over the format's own channel mapping (alpha forced to one above)
            const VkComponentSwizzle src[4]={VK_COMPONENT_SWIZZLE_R,VK_COMPONENT_SWIZZLE_G,VK_COMPONENT_SWIZZLE_B,vi.components.a==VK_COMPONENT_SWIZZLE_ONE?VK_COMPONENT_SWIZZLE_ONE:VK_COMPONENT_SWIZZLE_A};
            VkComponentSwizzle out[4];for(unsigned c=0;c<4;c++){unsigned s=swz>>(3*c)&7;out[c]=s==0?VK_COMPONENT_SWIZZLE_ZERO:s==1?VK_COMPONENT_SWIZZLE_ONE:s<=5?src[s-2]:VK_COMPONENT_SWIZZLE_IDENTITY;}
            vi.components={out[0],out[1],out[2],out[3]};
            static unsigned notes=0;if(notes++<8)xbg_logf("NVN view swizzle nvn=%#x code=%#x -> %d,%d,%d,%d",source.d.format,swz&0xfff,int(out[0]),int(out[1]),int(out[2]),int(out[3]));}
        VkImageView result;VK(vkCreateImageView(cfg.device,&vi,nullptr,&result));views[key]=result;if(capture_details_enabled())capture_components[result]=vi.components;return result;
    }
};
void capture_view_info(const Image &im,VkImageView view,const view_t *requested,const char *label){
    if(!capture_details_enabled()){capture_log("VIEW label=%s view=%p available=0 reason=startup-details-disabled",label,(void*)view);return;}
    auto components=im.capture_components.find(view);
    for(const auto &v:im.views)if(v.second==view && components!=im.capture_components.end()){
        const auto &k=v.first;const auto &c=components->second;
        capture_log("VIEW label=%s view=%p available=1 image=%p baseMip=%u mipCount=%u baseLayer=%u layerCount=%u vk=%u type=%u aspect=%u usage=%u swizzleCode=%u components=%u/%u/%u/%u requestedDSModeSet=%u requestedDSMode=%u textureStencil=%u",label,(void*)view,(void*)im.image,k[0],k[1],k[2],k[3],k[4],k[5],k[6],k[7]&0xffffu,k[7]>>16,unsigned(c.r),unsigned(c.g),unsigned(c.b),unsigned(c.a),requested?requested->set_dsmode:0,requested?requested->dsmode:0,im.source.stencil);return;}
    capture_log("VIEW label=%s view=%p available=0 reason=creation-metadata-missing",label,(void*)view);
}
std::map<uint64_t,std::shared_ptr<Image>> images;
// Address-ordered index of image storage, rebuilt lazily when images are erased.
// [ETERNAL] One entry per physical Image (aliases under other serials share it: the walk visited such an image once per serial)
// with one serial that names it (image_owner); a new image is inserted in place and an alias changes nothing, where each of them
// used to re-sort the whole index on the next walk (9% of cycles in one run). DM_GFX_IMAGE_INDEX_INC=0: the old rebuild per change.
struct ImageRange {uint64_t begin,end;Image *image;uint64_t serial;};
std::vector<ImageRange> image_index;bool image_index_dirty=true;uint64_t image_index_maxlen=0,image_index_rebuilds=0;
bool image_index_inc(){static const bool on=[]{const char *e=getenv("DM_GFX_IMAGE_INDEX_INC");const bool v=!(e && *e=='0');if(!v)xbg_logf("NVN DM_GFX_IMAGE_INDEX_INC=0 (image index rebuilt per change)");return v;}();return on;}
void rebuild_image_index(){
    image_index.clear();image_index_maxlen=0;++image_index_rebuilds;std::unordered_set<const Image*> seen;seen.reserve(images.size());
    for(auto &e:images){uint64_t b=uintptr_t(e.second->source.mem);if(!b)continue;if(image_index_inc() && !seen.insert(e.second.get()).second)continue;uint64_t n=e.second->source.L.size;image_index.push_back({b,b+n,e.second.get(),e.first});image_index_maxlen=std::max(image_index_maxlen,n);}
    std::stable_sort(image_index.begin(),image_index.end(),[](const ImageRange &a,const ImageRange &b){return a.begin<b.begin;});image_index_dirty=false;
}
// A new physical image (CREATE): inserted at its address; an alias of an indexed image needs nothing.
void image_index_add(uint64_t serial,Image *im){
    if(image_index_dirty)return;   // the rebuild includes it
    if(!image_index_inc()){image_index_dirty=true;return;}
    const uint64_t b=uintptr_t(im->source.mem);if(!b)return;const uint64_t n=im->source.L.size;
    auto at=std::upper_bound(image_index.begin(),image_index.end(),b,[](uint64_t v,const ImageRange &r){return v<r.begin;});
    image_index.insert(at,{b,b+n,im,serial});image_index_maxlen=std::max(image_index_maxlen,n);
}
void image_index_alias(){if(!image_index_inc())image_index_dirty=true;}
template<class F> void for_images_overlapping(uint64_t address,uint64_t bytes,F f){
    if(image_index_dirty)rebuild_image_index();
    uint64_t lo=address>image_index_maxlen?address-image_index_maxlen:0;
    auto it=std::lower_bound(image_index.begin(),image_index.end(),lo,[](const ImageRange &r,uint64_t v){return r.begin<v;});
    for(;it!=image_index.end() && it->begin<address+bytes;++it)if(it->end>address)f(*it->image);
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL] bindless-events (DM_GFX_BINDLESS_EVENTS, default 1; 0 = bindless::sync's old full per-frame content scan). Images whose guest
// content may have changed since a mirror last looked: appended by bindless::ev_drain (tracker write events, mapped to images by
// address) and by the few places that mark an image for re-upload without a guest write (note). Both slot mirrors replay it from
// their own cursor, so the verdict is computed once per frame, not once per mirror. `base`: logical index of log[0]; `lost` moves
// when events (or log entries) were dropped - every mirror then rebuilds with a full scan; `epoch`: images_epoch the pointers are valid for.
namespace bev{
bool on(){static const bool v=[]{const char *e=getenv("DM_GFX_BINDLESS_EVENTS");const bool on=!(e && *e=='0');xbg_logf("NVN bindless events=%d (DM_GFX_BINDLESS_EVENTS=0: full content scan per frame and mirror)",int(on));return on;}();return v;}
std::vector<Image*> log,carry;uint64_t base=0,mark=1,epoch=0,ring=0,lost=0;bool ring_init=false;   // carry: images a replay could not look at (already checked in this submission), re-noted by the next drain
inline void note(Image &im){if(im.ev_mark==mark || !on())return;im.ev_mark=mark;if(log.size()>=65536){base+=log.size();log.clear();++lost;}log.push_back(&im);}   // nobody draining (or a mirror that stopped syncing): drop it all, the mirrors rebuild
}
#define BEV_NOTE(im) bev::note(im)
#else
#define BEV_NOTE(im) ((void)0)
#endif
// The images entry that owns `im` (by its index serial; a linear walk of all images only when that serial no longer names it)
std::map<uint64_t,std::shared_ptr<Image>>::iterator image_owner(Image *im){
    if(image_index_dirty)rebuild_image_index();
    const uint64_t b=uintptr_t(im->source.mem);
    auto it=std::lower_bound(image_index.begin(),image_index.end(),b,[](const ImageRange &r,uint64_t v){return r.begin<v;});
    for(;it!=image_index.end() && it->begin==b;++it)if(it->image==im){auto f=images.find(it->serial);if(f!=images.end() && f->second.get()==im)return f;break;}
    for(auto e=images.begin();e!=images.end();++e)if(e->second.get()==im)return e;
    return images.end();
}
// A sampled/storage read inside a draw: barrier only if the image may have been
// written since the last full barrier, is an attachment of the open pass, or
// needs a layout change.
// DM_GFX_DEPTH_FEEDBACK: 0 = off (every read of an open-pass attachment ends the pass), 1 = default (shortcut below),
// 2 = shortcut only until the open pass writes depth. Why 2: DOOM copies its static shadow cache into the dynamic sun/spot
// tiles of the same 4096x4096 D16 atlas (rendertexcopy2ddepth ps e5ce9e6261106dd7, texelFetch of serial 28 while serial 28 is
// the bound depth attachment), and on frames where a cached tile was just re-rendered in this very render pass the tiler
// still holds those depth writes in GMEM/caches: the copy reads the previous cache contents bin by bin (one-frame "lattice"
// or vanished sun shadow, shadow_flicker.md round 2). Ending the pass stores the tiles and the full barrier orders the read.
uint64_t read_break_why[8],depth_feedback_reads=0;int depth_feedback_on=-1;
// default 2 since 28.10: the shadow atlas copy read its own just-written depth (desert shadow flicker gone on device)
int depth_feedback_mode(){if(depth_feedback_on<0){const char *e=getenv("DM_GFX_DEPTH_FEEDBACK");depth_feedback_on=e?atoi(e):2;if(depth_feedback_on!=2)xbg_logf("NVN DM_GFX_DEPTH_FEEDBACK=%d",depth_feedback_on);}return depth_feedback_on;}
bool depth_feedback(){return depth_feedback_mode()>0;}
void read_break_log(unsigned why,Image &im,bool in_open);
// storage: 1 = bound as a storage image (unordered with earlier storage writes, like NVN without a barrier), 0 = sampled,
// -1 = unknown (memo replay: an image never sampled is taken as storage-only).
void prepare_read(Image &im,VkCommandBuffer cmd,int storage=-1){
    bool in_open=open_pass.cmd && std::find(open_pass.images.begin(),open_pass.images.end(),&im)!=open_pass.images.end();
    const bool as_storage=storage<0?!im.sampled_ever:storage!=0;
    const bool written=im.last_write>barrier_seq || (!as_storage && im.storage_write>barrier_seq);
    // [DOOM] Depth attachment of the open pass read by a shader (GS occlusion culling in the depth pre-pass, depth reads in
    // later passes): memory holds the depth as of the pass start. That is exact while the pass has neither written nor cleared
    // it, and for a depth-only pass only farther than the truth (culling stays conservative) as long as no clear was folded
    // into it. Writes of earlier passes must already be behind a barrier. ~120 pass splits a frame; DM_GFX_DEPTH_FEEDBACK=0 off.
    if(in_open && im.layout==VK_IMAGE_LAYOUT_GENERAL && (im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT) && depth_feedback() && !open_pass.depth_cleared
       && (!open_pass.depth_written || !open_pass.color_targets) && !open_pass.dirty_begin && im.storage_write<=barrier_seq){
        // "Only farther than the truth" fails when the read texels are not the ones being written (atlas tile -> atlas tile copy):
        // mode 2 falls through to the pass break once this pass has written depth (see depth_feedback_mode).
        if(!(open_pass.depth_written && depth_feedback_mode()==2)){++depth_feedback_reads;return;}
        static unsigned n=0;if(n++<16)xbg_logf("NVN depth-feedback break (DM_GFX_DEPTH_FEEDBACK=2) serial=%llu fmt=%#x %ux%u frame=%llu",(unsigned long long)im.source.serial,im.source.d.format,im.width,im.height,(unsigned long long)stats.presents.load());}
    if(im.layout!=VK_IMAGE_LAYOUT_GENERAL || written || in_open){
        if(open_pass.cmd){unsigned why=(im.layout!=VK_IMAGE_LAYOUT_GENERAL)|written<<1|in_open<<2;++read_break_why[why&7];
            read_break_log(why,im,in_open);}
        end_open_pass();if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)im.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);full_barrier(cmd);
    }
}
void mark_storage_images(){for(Image *im:storage_images_bound){im->storage_write=++write_seq;im->storage_dirty=true;}storage_images_bound.clear();}
void prepare_attachment(Image &im,VkCommandBuffer cmd){
    bool in_open=open_pass.cmd && std::find(open_pass.images.begin(),open_pass.images.end(),&im)!=open_pass.images.end();
    if(im.layout!=VK_IMAGE_LAYOUT_GENERAL && !in_open){end_open_pass();im.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);}
    im.prior_write=im.last_write;im.last_write=++write_seq;
}
void provenance_image(const char *event,const tex_t *t,const Image &im,const view_t *v=nullptr){
    if(!provenance_file || !provenance.window(stats.presents.load()))return;
    provenance_log("IMAGE event=%s requested=%llu source=%llu image=%p mem=%p pool=%p off=%lld bytes=%llu createEpoch=%llu currentEpoch=%llu writer=%llu writeSite=%u writerPhase=declared-or-complete-range-unspecified uploaded=%u gpu=%u fmt=%d target=%d extent=%dx%dx%d levels=%d samples=%d flags=%x stride=%d pkg=%d viewFmt=%d mip=%d/%d layer=%d/%d",
    event,(unsigned long long)t->serial,(unsigned long long)im.source.serial,(void*)im.image,t->mem,(void*)(t->mem && t->off>=0 && uint64_t(t->off)<=uint64_t(t->mem)?uint64_t(t->mem)-uint64_t(t->off):0),(long long)t->off,(unsigned long long)t->L.size,(unsigned long long)im.provenance_epoch,(unsigned long long)provenance.epoch((t->mem && t->off>=0 && uint64_t(t->off)<=uint64_t(t->mem)?uint64_t(t->mem)-uint64_t(t->off):0)),(unsigned long long)im.provenance_writer,im.provenance_write_site,im.uploaded,im.gpu_written,t->d.format,t->d.target,t->d.width,t->d.height,t->d.depth,t->d.levels,t->d.samples,t->d.flags,t->d.stride,t->d.pkg_block_h,v&&v->set_format?v->format:t->d.format,v&&v->set_levels?v->base_level:0,v&&v->set_levels?v->nlevels:int(im.levels),v&&v->set_layers?v->min_layer:0,v&&v->set_layers?v->nlayers:int(im.layers));
}
void provenance_write(Image &im,unsigned site){im.provenance_writer=++provenance.sequence;im.provenance_write_site=site;provenance_image("WRITE",&im.source,im);}

// Invoked only after a completed game draw/clear fence. Read the real Vulkan
// subresources and restore their original layout before guest execution resumes.
struct CaptureLayout {uint32_t block_width=1,block_height=1,block_bytes=0;VkFormat payload_vk=VK_FORMAT_UNDEFINED;uint64_t row_bytes=0,rows=0,bytes=0;};
bool capture_layout(uint32_t nvn_format,VkFormat backing,bool decoded,uint32_t bpp,VkImageAspectFlags plane,uint32_t w,uint32_t h,uint32_t z,CaptureLayout &out){
    out=CaptureLayout{};if(!w || !h || !z)return false;out.payload_vk=backing;
    if(plane==VK_IMAGE_ASPECT_DEPTH_BIT){
        switch(backing){case VK_FORMAT_D16_UNORM:out.block_bytes=2;break;
        case VK_FORMAT_X8_D24_UNORM_PACK32:case VK_FORMAT_D24_UNORM_S8_UINT:out.block_bytes=4;out.payload_vk=VK_FORMAT_X8_D24_UNORM_PACK32;break;
        case VK_FORMAT_D32_SFLOAT:case VK_FORMAT_D32_SFLOAT_S8_UINT:out.block_bytes=4;out.payload_vk=VK_FORMAT_D32_SFLOAT;break;default:return false;}
    }else if(plane==VK_IMAGE_ASPECT_STENCIL_BIT){
        if(backing!=VK_FORMAT_S8_UINT && backing!=VK_FORMAT_D24_UNORM_S8_UINT && backing!=VK_FORMAT_D32_SFLOAT_S8_UINT)return false;
        out.block_bytes=1;out.payload_vk=VK_FORMAT_S8_UINT;
    }else if(plane==VK_IMAGE_ASPECT_COLOR_BIT){
        out.block_bytes=bpp;int bw=1,bh=1,bb=nvn_fmt_bpb(nvn_format,&bw,&bh);
        if(!decoded && bb>0 && bw>0 && bh>0 && (bw>1 || bh>1)){out.block_width=uint32_t(bw);out.block_height=uint32_t(bh);out.block_bytes=uint32_t(bb);}
    }else return false;
    if(!out.block_bytes)return false;
    const uint64_t columns=(uint64_t(w)+out.block_width-1)/out.block_width;out.rows=(uint64_t(h)+out.block_height-1)/out.block_height;
    if(columns>UINT64_MAX/out.block_bytes)return false;out.row_bytes=columns*out.block_bytes;
    if(out.row_bytes>UINT64_MAX/out.rows)return false;const uint64_t slice=out.row_bytes*out.rows;
    if(slice>UINT64_MAX/z)return false;out.bytes=slice*z;return true;
}
void capture_image(Image &im,const view_t *view,const char *role,const char *phase="post-draw",uint32_t binding=UINT32_MAX){
    if(!capture.active)return;
    uint32_t base=view&&view->set_levels?view->base_level:0,levels=view&&view->set_levels?view->nlevels:im.levels;
    uint32_t layer=view&&view->set_layers?view->min_layer:0,layers=view&&view->set_layers?view->nlayers:im.layers;
    if(!levels && base<im.levels)levels=im.levels-base;if(!layers && layer<im.layers)layers=im.layers-layer;   // NVN count 0 = all from the base
    capture_log("IMAGE role=%s serial=%llu image=%p source=%p sourceBytes=%llu format=%#x vk=%u extent=%ux%ux%u levels=%u baseMip=%u count=%u baseLayer=%u layers=%u layout=%u uploaded=%u gpuWritten=%u",role,(unsigned long long)im.source.serial,(void*)im.image,im.source.mem,(unsigned long long)im.source.L.size,im.source.d.format,unsigned(im.fmt),im.width,im.height,im.depth,im.levels,base,levels,layer,layers,unsigned(im.layout),im.uploaded,im.gpu_written);
    if(im.samples!=VK_SAMPLE_COUNT_1_BIT || im.layout==VK_IMAGE_LAYOUT_UNDEFINED){capture_log("SKIP role=%s reason=uninitialized-or-multisample",role);return;}
    if(base>=im.levels || levels>im.levels-base || layer>=im.layers || layers>im.layers-layer){capture_log("SKIP role=%s reason=invalid-view",role);return;}
    unsigned subresources=0;const bool ranged=capture.range.matches(binding,im.source.serial);
    const uint32_t selected_base=base,selected_levels=levels,selected_layer=layer,selected_layers=layers;
    if(ranged){const CaptureRange &r=capture.range;
        if(r.base_mip<base || r.base_mip-base>=levels || r.mips>levels-(r.base_mip-base) || r.base_layer<layer || r.base_layer-layer>=layers || r.layers>layers-(r.base_layer-layer)){
            capture_log("SKIP role=%s reason=diagnostic-range-outside-selected-view",role);return;}
        base=r.base_mip;levels=r.mips;layer=r.base_layer;layers=r.layers;}
    // A layered or mipped view larger than 16 subresources (cube arrays, mip chains of arrays) keeps only its base mip of the
    // first 12 layers. An explicit diagnostic range can select up to 64 subresources elsewhere in that same view.
    uint32_t mips=levels;if(!ranged && uint64_t(levels)*layers>16){mips=1;layers=std::min(layers,12u);}
    capture_log("CAPTURE_RANGE role=%s binding=%u serial=%llu explicit=%u selectedBaseMip=%u selectedMipCount=%u selectedBaseLayer=%u selectedLayerCount=%u diagnosticBaseMip=%u diagnosticMipCount=%u diagnosticBaseLayer=%u diagnosticLayerCount=%u",role,binding,(unsigned long long)im.source.serial,ranged,selected_base,selected_levels,selected_layer,selected_layers,base,mips,layer,layers);
    for(uint32_t l=layer;l<layer+layers;l++)for(uint32_t m=base;m<base+mips;m++){
        if(++subresources>(ranged?64u:16u)){capture_log("SKIP role=%s reason=subresource-limit",role);return;}
        uint32_t w=std::max(1u,im.width>>m),h=std::max(1u,im.height>>m),z=std::max(1u,im.depth>>m);
        for(VkImageAspectFlags plane:{VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT),VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT)})if(im.aspects&plane){
        CaptureLayout packed;if(!capture_layout(im.source.d.format,im.fmt,im.decoded,im.bpp,plane,w,h,z,packed)){capture_log("SKIP role=%s aspect=%u reason=unsupported-copy-layout",role,plane);continue;}const uint64_t bytes=packed.bytes;
        if(!bytes || bytes>capture_limit-capture.bytes){capture_log("SKIP role=%s mip=%u layer=%u bytes=%llu reason=budget",role,m,l,(unsigned long long)bytes);continue;}
        Buffer buffer=readback_buffer(size_t(bytes));Commands command;VkImageLayout saved=im.layout;
        im.transition(command.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);VkBufferImageCopy region{};region.imageSubresource={plane,m,l,1};region.imageExtent={w,h,z};
        region.bufferOffset=buffer.offset;vkCmdCopyImageToBuffer(command.command,im.image,im.layout,buffer.buffer,1,&region);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=buffer.buffer;host.offset=buffer.offset;host.size=buffer.size;
        vkCmdPipelineBarrier(command.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        im.transition(command.command,saved);command.finish();gpu_sync(perf.sync_readback);buffer.invalidate();
        char label[160];snprintf(label,sizeof(label),"%s-s%llu-a%u-m%u-l%u",role,(unsigned long long)im.source.serial,plane,m,l);
        capture_log("PIXELS label=%s vk=%u payload_vk=%u aspect=%u width=%u height=%u depth=%u rowBytes=%llu rows=%llu blockWidth=%u blockHeight=%u blockBytes=%u bytes=%llu restoredLayout=%u phase=%s",label,unsigned(im.fmt),unsigned(packed.payload_vk),plane,w,h,z,(unsigned long long)packed.row_bytes,(unsigned long long)packed.rows,packed.block_width,packed.block_height,packed.block_bytes,(unsigned long long)bytes,unsigned(im.layout),phase);
        capture_data(label,buffer.mapped,size_t(bytes));
        }
    }
}
// [DOOM] Debug frame dump: when <shader dir>/../gfx-dump-now exists at a present, every single-sample colour image the GPU has
// written, every 3D texture and the presented texture are read back (mip 0, all slices of a 3D one, layer 0 otherwise) to
// <..>/dump/<serial>_n<nvn fmt>_v<vk fmt>_<w>x<h>x<d>[_present].raw with index.txt; the trigger file is then removed.
// work/tools: tools/dump2png.py turns them into PNGs. Off unless the file is created (checked every 30th present).
FILE *draw_log_fp=nullptr;unsigned draw_log_n=0;
uint64_t present_count_for_capture=0;
void debug_dump_frame(const tex_t *presented){
    {static uint64_t tk=0;if(((++tk)%30)==0){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');if(cut!=std::string::npos)dir.resize(cut);
        // Optional fields after the shader prefix: binding[@serial] baseLayer layerCount baseMip mipCount.
        const std::string trig=dir+"/gfx-capture-now";if(FILE *t=fopen(trig.c_str(),"rb")){unsigned sk=0,mx=16,mb=64,bl=0,lc=0,bm=0,mc=0;char key[64]={},selector[64]={};int fields=fscanf(t,"%u %u %u %63s %63s %u %u %u %u",&sk,&mx,&mb,key,selector,&bl,&lc,&bm,&mc);if(fields<1)sk=0;fclose(t);CaptureRange range;const bool valid=fields<=4 || (fields==9 && capture_range_parse(selector,bl,lc,bm,mc,range));
            remove(trig.c_str());if(!valid)xbg_logf("NVN capture trigger rejected: invalid input range");else{capture_limit=uint64_t(std::max(1u,mb))<<20;capture.range=range;
            capture.match=key;capture.matched=false;
            const std::string out=dir+"/capture";mkdir(out.c_str(),0775);if(capture.trace)fclose(capture.trace);capture.trace=fopen((out+"/capture.txt").c_str(),"wb");capture.directory=out;
            capture.frame=UINT64_MAX;capture.bytes=0;capture.events=0;capture.seen=0;capture.skip=sk;capture.maxev=mx;capture.active=false;
            xbg_logf("NVN in-game capture: next frame, skip %u %s, capture %u, budget %u MiB -> %s",sk,key[0]?key:"events",mx,mb,out.c_str());}}
        const std::string itrig=dir+"/gfx-indlog-now";if(FILE *t=fopen(itrig.c_str(),"rb")){unsigned n=4000;int mk=0x2f;if(fscanf(t,"%u %i",&n,&mk)<1)n=4000;indlog_mask=unsigned(mk);fclose(t);remove(itrig.c_str());if(indlog_fp)fclose(indlog_fp);indlog_fp=fopen((dir+"/indlog.txt").c_str(),"wb");indlog_left=indlog_fp?n:0;xbg_logf("NVN IND armed: %u lines -> %s/indlog.txt",indlog_left,dir.c_str());}}}
    if(indlog_left)INDLOG("NVN IND present=%llu serial=%llu",(unsigned long long)stats.presents.load(),presented?(unsigned long long)presented->serial:0ull);

    if(draw_log_fp){fprintf(draw_log_fp,"PRESENT serial=%llu\n",presented?(unsigned long long)presented->serial:0ull);fclose(draw_log_fp);draw_log_fp=nullptr;}
    static uint64_t tick=0;if((++tick)%30)return;
    std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');if(cut!=std::string::npos)dir.resize(cut);
    const std::string trigger=dir+"/gfx-dump-now";FILE *t=fopen(trigger.c_str(),"rb");if(!t)return;
    std::set<uint64_t> wanted;{unsigned long long v;while(fscanf(t,"%llu",&v)==1)wanted.insert(v);}fclose(t);remove(trigger.c_str());   // optional serials: dump those (first 12 layers, mip 0) as well
    const std::string out=dir+"/dump";mkdir(out.c_str(),0775);FILE *index=fopen((out+"/index.txt").c_str(),"wb");
    uint64_t total=0;unsigned n=0;
    for(auto &kv:images){Image &im=*kv.second;
        const bool is3d=im.source.d.target==2,present=presented && im.source.serial==presented->serial,asked=wanted.count(im.source.serial)!=0;
        if(!present && !is3d && !im.gpu_written && !asked)continue;
        if(im.samples!=VK_SAMPLE_COUNT_1_BIT || im.layout==VK_IMAGE_LAYOUT_UNDEFINED || !im.image || (im.decoded && !asked))continue;
        if(!(im.aspects&VK_IMAGE_ASPECT_COLOR_BIT))continue;
        uint32_t w=im.width,h=im.height,z=is3d?im.depth:1,nl=asked?std::min(im.layers,12u):1;uint64_t bytes=uint64_t(w)*h*z*im.bpp*nl;
        {int bw=1,bh=1,bb=nvn_fmt_bpb(im.source.d.format,&bw,&bh);if(!im.decoded && (bw>1||bh>1) && bb>0)bytes=uint64_t((w+bw-1)/bw)*((h+bh-1)/bh)*z*uint64_t(bb)*nl;}
        if(!bytes || bytes>64ull<<20 || total+bytes>768ull<<20)continue;total+=bytes;
        Buffer buffer=readback_buffer(size_t(bytes));Commands command;VkImageLayout saved=im.layout;
        im.transition(command.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,nl};region.imageExtent={w,h,z};
        region.bufferOffset=buffer.offset;vkCmdCopyImageToBuffer(command.command,im.image,im.layout,buffer.buffer,1,&region);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=buffer.buffer;host.offset=buffer.offset;host.size=bytes;
        vkCmdPipelineBarrier(command.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        im.transition(command.command,saved);command.finish();gpu_sync(perf.sync_readback);buffer.invalidate();
        char name[200];snprintf(name,sizeof name,"%llu_n%x_v%u_%ux%ux%u%s.raw",(unsigned long long)im.source.serial,im.source.d.format,unsigned(im.fmt),w,h,z*nl,present?"_present":"");
        if(FILE *f=fopen((out+"/"+name).c_str(),"wb")){fwrite(buffer.mapped,1,size_t(bytes),f);fclose(f);++n;}
        if(asked && im.source.mem && im.source.L.size){char gname[200];snprintf(gname,sizeof gname,"%llu_guest_%llu.raw",(unsigned long long)im.source.serial,(unsigned long long)im.source.L.size);
            if(FILE *g=fopen((out+"/"+gname).c_str(),"wb")){fwrite(im.source.mem,1,size_t(std::min<uint64_t>(im.source.L.size,64ull<<20)),g);fclose(g);}}
        if(index)fprintf(index,"uploaded=%u cpu_hash=%#llx stable=%u ",unsigned(im.uploaded),(unsigned long long)im.cpu_hash,im.stable_checks);
        if(index)fprintf(index,"%s bpp=%u levels=%u layers=%u target=%u last_write=%llu\n",name,im.bpp,im.levels,im.layers,unsigned(im.source.d.target),(unsigned long long)im.last_write);
    }
    if(index)fclose(index);
    draw_log_fp=fopen((out+"/draws.txt").c_str(),"wb");draw_log_n=0;   // the next frame's draws / dispatches, in order
    if(FILE *all=fopen((out+"/all.txt").c_str(),"wb")){for(auto &kv:images){Image &im=*kv.second;
        fprintf(all,"serial=%llu fmt=%#x target=%u %ux%ux%u levels=%u layers=%u mem=%p bytes=%llu written=%u last_write=%llu flags=%#x\n",(unsigned long long)im.source.serial,im.source.d.format,unsigned(im.source.d.target),im.width,im.height,im.depth,im.levels,im.layers,(void*)im.source.mem,(unsigned long long)im.source.L.size,unsigned(im.gpu_written),(unsigned long long)im.last_write,im.source.d.flags);}fclose(all);}
    xbg_logf("NVN debug dump: %u images, %llu MiB -> %s",n,(unsigned long long)(total>>20),out.c_str());
}
// [DOOM] DM_GFX_ALIAS_LOG=1: report GPU writes (storage write-backs, buffer copies) and buffer->texture copies that land
// in the guest memory of a texture -- on Switch such memory is shared, so a buffer write there changes the texture.
int alias_log=-1;
void alias_check(uint64_t addr,uint64_t bytes,const char *why){
    if(alias_log<0){const char *e=getenv("DM_GFX_ALIAS_LOG");alias_log=e&&atoi(e)?1:0;}
    if(!alias_log || !addr || !bytes)return;
    // [ETERNAL] through the address index (for_images_overlapping) instead of every image per range: with ~5k storage ranges a
    // frame and ~11k images the walk itself was most of the diagnostic writeback time; distinct (serial, why) pairs capped at 4096
    static std::map<std::pair<uint64_t,std::string>,unsigned> told;
    for_images_overlapping(addr,bytes,[&](Image &im){const uint64_t m=uint64_t(uintptr_t(im.source.mem)),n=im.source.L.size;if(!m||!n)return;
        if(addr<m+n && addr+bytes>m){auto key=std::make_pair(im.source.serial,std::string(why));auto f=told.find(key);if(f==told.end()){if(told.size()>=4096)return;f=told.emplace(key,0u).first;}unsigned &c=f->second;if(c++<3 || (c&255)==0)
            xbg_logf("NVN alias %s addr=%#llx+%llu -> texture serial=%llu fmt=%#x %ux%ux%u layers=%u off=%lld (count %u)",why,(unsigned long long)addr,(unsigned long long)bytes,(unsigned long long)im.source.serial,im.source.d.format,im.width,im.height,im.depth,im.layers,(long long)(int64_t(addr)-int64_t(m)),c);}});
}
// [DOOM] CPU-visible storage images. On Switch the CPU reads GPU-written textures straight from the shared memory pool:
// DOOM's virtual-texture feedback (three 120x90 R32 images, flags IMAGE | LINEAR_RENDER_TARGET = 0x44) is written with
// imageStore by the scene shaders and read by the page streamer from memory, with no ReadTexels / copy. Here the result
// stays in the VkImage, the guest memory keeps zeros, no page is ever requested and the VT caches stay empty (flat albedo,
// garbage BC6H lighting = the green world). Such images (flag 0x40) written as storage are read back after the frame and
// stored to guest memory in the texture's own layout. DM_GFX_CPU_VISIBLE=0 turns it off.
uint64_t hash_memory(const void *memory,size_t n);
std::set<uint64_t> cpu_visible_dirty;int cpu_visible=-1;uint64_t cpu_visible_writebacks=0;
void cpu_visible_mark(Image &im,const tex_t &t){
    if(cpu_visible<0){const char *e=getenv("DM_GFX_CPU_VISIBLE");cpu_visible=e?atoi(e)!=0:1;}
    if(cpu_visible && (t.d.flags&0x40) && t.mem && im.samples==VK_SAMPLE_COUNT_1_BIT && im.aspects==VK_IMAGE_ASPECT_COLOR_BIT && !im.decoded)cpu_visible_dirty.insert(t.serial);
}
void cpu_visible_flush(){
    if(cpu_visible_dirty.empty())return;
    // The copy is recorded into this frame's commands; the texels reach guest memory when the slot's fence has signalled
    // (resolve_slot_writebacks), one frame later, without stalling the GPU. The page streamer tolerates the latency.
    for(uint64_t serial:cpu_visible_dirty){auto found=images.find(serial);if(found==images.end())continue;Image &im=*found->second;const tex_t &t=im.source;if(!t.mem)continue;
        const uint32_t w=im.width,h=im.height,pitch=w*im.bpp;const size_t bytes=size_t(pitch)*h;if(!bytes || bytes>16u<<20)continue;
        Buffer buffer=readback_buffer(bytes);Commands command;VkImageLayout saved=im.layout;
        im.transition(command.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);VkBufferImageCopy region{};region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.imageExtent={w,h,1};region.bufferOffset=buffer.offset;
        vkCmdCopyImageToBuffer(command.command,im.image,im.layout,buffer.buffer,1,&region);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=buffer.buffer;host.offset=buffer.offset;host.size=bytes;
        vkCmdPipelineBarrier(command.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        im.transition(command.command,saved);command.finish();
        pending_image_writebacks.push_back({serial,buffer,&slots[slot_index],w,h,pitch,stats.submissions});
    }
    cpu_visible_dirty.clear();
}
// [DOOM] DM_GFX_VT_FIX (bit mask, default 0 until verified on device).
// 1: record the feedback copy at the end of the guest submit that wrote it instead of at present. The game fences the
//    feedback frame with a sync (QueueFenceSync / CommandBufferFenceSync) that is usually issued before present; a copy
//    recorded at present can land in a later Vulkan slot than the one that sync waits on, so the game's sync completes and
//    its page streamer reads the feedback memory before our write-back of that frame reached it (it reads the content of an
//    older frame, or nothing). Copied at the submit's end, the copy is in the slot that covers the guest fence, and
//    retire_slot applies it before publishing the fence as complete -- the ordering the Switch's shared memory gives.
// DM_GFX_VT_DIAG=1: one log line per 300 feedback write-backs (NVN VT feedback ...): time, latency from copy to guest
// memory in guest submits, whether the game's CPU changed the feedback memory since our last write-back (it read and
// cleared/marked it), zero words found there, distinct values and mip histogram of what we write, plus the partial
// re-uploads per large texture (physical page caches / page table) over the same window.
int vt_fix=-1,vt_diag=-1;
inline int vt_fix_mask(){if(vt_fix<0){const char *e=getenv("DM_GFX_VT_FIX");vt_fix=e?int(strtol(e,nullptr,0)):1;}return vt_fix;}   // default 1 since 28.10: textures sharpen visibly faster (owner)
inline bool vt_diag_on(){if(vt_diag<0){const char *e=getenv("DM_GFX_VT_DIAG");vt_diag=e&&atoi(e)?1:0;}return vt_diag!=0;}
namespace vtdiag{
uint64_t wbs=0,lat_sum=0,lat_max=0,cpu_changed=0,guest_zero_words=0,guest_words=0,distinct_sum=0,mip[16]={},t0=0;
std::map<uint64_t,std::pair<uint64_t,uint64_t>> partial;   // serial -> (uploads, blocks) since the last line
// Ground-flicker probes (work/research/ground_flicker.md). torn: re-uploaded GOB blocks whose pages the CPU wrote again
// while we were reading them (half-new contents on the GPU for >=1 submission). reup_*: the same block of a page cache /
// page table re-uploaded again within <16 / <128 guest submits (~2 / ~16 frames at ~8 submits a frame) -- a physical slot
// recycled that fast means the cache thrashes (hypothesis 1); with VT_ATOMIC=1 torn must be 0.
uint64_t torn=0,reup16=0,reup128=0,blocks_seen=0;std::unordered_map<uintptr_t,uint64_t> block_sub;
void writeback(const tex_t &t,const Image &im,const PendingImageWriteback &p,const uint8_t *src){
    if(im.cpu_hash && hash_memory(t.mem,t.L.size)!=im.cpu_hash)++cpu_changed;   // guest memory changed since our last write-back
    {const uint32_t *g=reinterpret_cast<const uint32_t*>(t.mem);const size_t n=size_t(p.w)*p.h;for(size_t i=0;i<n && (i+1)*4<=t.L.size;i++)guest_zero_words+=g[i]==0;guest_words+=n;}
    {std::vector<uint32_t> v(size_t(p.w)*p.h);for(uint32_t y=0;y<p.h;y++)memcpy(v.data()+size_t(y)*p.w,src+size_t(y)*p.pitch,size_t(p.w)*4);
     for(uint32_t x:v)++mip[(x>>19)&15];std::sort(v.begin(),v.end());distinct_sum+=uint64_t(std::unique(v.begin(),v.end())-v.begin());}
    const uint64_t lat=stats.submissions-p.sub;lat_sum+=lat;lat_max=std::max(lat_max,lat);
    if((++wbs)%300)return;
    const uint64_t now=timing_clock();const double secs=t0?double(now-t0)/1e9:0;t0=now;
    char part[400];int at=0;part[0]=0;for(auto &e:partial)if(at<(int)sizeof part-48)at+=snprintf(part+at,sizeof part-at," %llu:%llu/%llu",(unsigned long long)e.first,(unsigned long long)e.second.first,(unsigned long long)e.second.second);
    xbg_logf("NVN VT feedback wb=300 in %.1fs lat_subs avg=%.1f max=%llu cpu_changed=%llu guest_zero=%.1f%% distinct_avg=%.0f mip0-7=%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu hi=%llu fix=%#x torn=%llu reup<16=%llu reup<128=%llu of %llu blocks partial(serial:uploads/blocks)%s",
        secs,lat_sum/300.0,(unsigned long long)lat_max,(unsigned long long)cpu_changed,guest_words?100.0*guest_zero_words/guest_words:0,distinct_sum/300.0,
        (unsigned long long)mip[0],(unsigned long long)mip[1],(unsigned long long)mip[2],(unsigned long long)mip[3],(unsigned long long)mip[4],(unsigned long long)mip[5],(unsigned long long)mip[6],(unsigned long long)mip[7],
        (unsigned long long)(mip[8]+mip[9]+mip[10]+mip[11]+mip[12]+mip[13]+mip[14]+mip[15]),vt_fix_mask(),(unsigned long long)torn,(unsigned long long)reup16,(unsigned long long)reup128,(unsigned long long)blocks_seen,part);
    lat_sum=lat_max=cpu_changed=guest_zero_words=guest_words=distinct_sum=0;memset(mip,0,sizeof mip);partial.clear();torn=reup16=reup128=blocks_seen=0;
}
}
void apply_image_writebacks(const void *slot){   // [ETERNAL] its guest stores are logged per texture below (dm_hostwrite_log kind 2)
    if(pending_image_writebacks.empty())return;
    std::vector<PendingImageWriteback> keep;
    for(auto &p:pending_image_writebacks){if(slot && p.slot!=slot){keep.push_back(p);continue;}
        auto found=images.find(p.serial);if(found==images.end())continue;Image &im=*found->second;const tex_t &t=im.source;if(!t.mem)continue;
        p.buffer.invalidate();const uint8_t *src=static_cast<const uint8_t*>(p.buffer.mapped);
        if(vt_diag_on() && im.bpp==4)vtdiag::writeback(t,im,p,src);   // before the guest memory is overwritten
        dm_hostwrite_log(uint64_t(uintptr_t(t.mem)),t.L.size,2);
        if(t.d.flags&0x10){size_t stride=t.d.stride?t.d.stride:((size_t(p.pitch)+31)&~size_t(31));for(uint32_t y=0;y<p.h && y*stride+p.pitch<=t.L.size;y++)memcpy(t.mem+y*stride,src+size_t(y)*p.pitch,p.pitch);}
        else if(nvn_swizzle(&t.d,0,0,src,p.pitch,t.mem)){static bool told=false;if(!told){told=true;xbg_logf("NVN cpu-visible write-back: layout unsupported serial=%llu",(unsigned long long)t.serial);}continue;}
        im.cpu_hash=hash_memory(t.mem,t.L.size);++cpu_visible_writebacks;
        {static unsigned n=0;if(n++<3)xbg_logf("NVN cpu-visible write-back serial=%llu fmt=%#x %ux%u flags=%#x (virtual-texture feedback, async)",(unsigned long long)t.serial,t.d.format,p.w,p.h,t.d.flags);}
    }
    pending_image_writebacks.swap(keep);
}
// [DOOM] A storage image the shader declares with an integer scalar format (R32ui / R32i: Maxwell SULD/SUST on the raw bits of
// a packed texel, e.g. DOOM's post-process compute 927db1fc reading the R11G11B10F scene as R32ui) needs a view in that
// format; a view in the image's own float format is undefined behaviour in Vulkan and returned garbage on Adreno (the
// green world). 32-bit colour images get an R32_UINT / R32_SINT view (mutable format, same texel size).
// [ETERNAL] declared: the shader's SPIR-V ImageFormat for this binding (0 unknown). A declared format of the image's texel size
// gets a view in exactly that format (a typed storage image must be viewed in its declared format; R32_UINT under an Rgba8ui /
// Rg16ui declaration returns one channel). With another texel size no compatible view exists (an R8ui access of an RGBA8 image
// is Maxwell raw surface addressing, x in bytes): the translator has to address the image in its texel format, so it keeps the
// old R32 view and is logged once per format pair and shader (DM_GFX_STORAGE_EXACT=0: the old R32 rule for every image).
// Float / normalized declarations keep the image's own format view as before (a formatted Maxwell load converts from the
// surface format; reinterpreting its bits would change values): only integer declarations, which already got a forced view.
uint64_t storage_fmt_exact=0,storage_fmt_mismatch=0;VkFormat spirv_image_format(uint32_t f);unsigned spirv_image_format_bytes(uint32_t f);
static bool vk_format_is_integer(VkFormat f){
    switch(f){
    case VK_FORMAT_R8_UINT:case VK_FORMAT_R8_SINT:case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R8G8B8A8_UINT:case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32:case VK_FORMAT_R16_UINT:case VK_FORMAT_R16_SINT:case VK_FORMAT_R16G16_UINT:case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R16G16B16A16_UINT:case VK_FORMAT_R16G16B16A16_SINT:case VK_FORMAT_R32_UINT:case VK_FORMAT_R32_SINT:case VK_FORMAT_R32G32_UINT:
    case VK_FORMAT_R32G32_SINT:case VK_FORMAT_R32G32B32A32_UINT:case VK_FORMAT_R32G32B32A32_SINT:return true;
    default:return false;}
}
template<class B> VkFormat storage_int_view(const B &b,Image &im,const view_t *v,uint32_t declared=0,const char *shader=""){
    // [ETERNAL] Formatless integer storage reads (translator 30.10: SULD.D.U8 without .BA, the VRS masks of 27 post-process / VRS
    // bundles, now declared Unknown-format with an integer sampled type): an image whose own format is not integer gets the
    // integer view of the same texel size (R8 / R16 / R32 / R32G32 / R32G32B32A32, UINT or SINT), which returns the raw low bits
    // Maxwell's raw read returns; an integer image keeps its own view. DM_GFX_STORAGE_FORMATLESS_INT=0 off.
    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && (b.flags&3)){
        static const bool on=[]{const char *e=getenv("DM_GFX_STORAGE_FORMATLESS_INT");return !(e && *e=='0');}();
        const unsigned scalar=(b.flags>>16)&3;
        if(!on || (scalar!=1 && scalar!=2) || im.decoded || im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT)return VK_FORMAT_UNDEFINED;
        const VkFormat own=im.view_format(v);if(vk_format_is_integer(own))return VK_FORMAT_UNDEFINED;
        const bool u=scalar==1;VkFormat want=VK_FORMAT_UNDEFINED;
        switch(im.bpp){case 1:want=u?VK_FORMAT_R8_UINT:VK_FORMAT_R8_SINT;break;case 2:want=u?VK_FORMAT_R16_UINT:VK_FORMAT_R16_SINT;break;case 4:want=u?VK_FORMAT_R32_UINT:VK_FORMAT_R32_SINT;break;
            case 8:want=u?VK_FORMAT_R32G32_UINT:VK_FORMAT_R32G32_SINT;break;case 16:want=u?VK_FORMAT_R32G32B32A32_UINT:VK_FORMAT_R32G32B32A32_SINT;break;default:break;}
        if(want==VK_FORMAT_UNDEFINED || !(format_properties(want).optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))return VK_FORMAT_UNDEFINED;
        static std::set<std::pair<int,int>> told;if(told.size()<32 && told.insert({int(own),int(want)}).second)xbg_logf("NVN formatless integer storage read on format %d (%u bytes) shader %s binding %u: %s view %d",int(own),im.bpp,shader,b.binding,u?"uint":"sint",int(want));
        return want;
    }
    static const bool exact=[]{const char *e=getenv("DM_GFX_STORAGE_EXACT");const bool on=!(e && *e=='0');if(!on)xbg_logf("NVN DM_GFX_STORAGE_EXACT=0 (R32 integer storage views by scalar kind)");return on;}();
    if(exact && declared && ((b.flags>>16)&3) && !im.decoded && im.aspects==VK_IMAGE_ASPECT_COLOR_BIT){const VkFormat want=spirv_image_format(declared);const unsigned wb=spirv_image_format_bytes(declared);
        const VkFormat own=im.view_format(v);
        if(want!=VK_FORMAT_UNDEFINED && wb==im.bpp){if(want==own)return VK_FORMAT_UNDEFINED;
            if(format_properties(want).optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT){++storage_fmt_exact;static std::set<std::pair<int,int>> told;if(told.insert({int(own),int(want)}).second)xbg_logf("NVN storage image declared format %u on format %d: view %d (shader %s binding %u)",declared,int(own),int(want),shader,b.binding);return want;}}
        ++storage_fmt_mismatch;static std::set<std::tuple<int,uint32_t,std::string>> told;if(told.size()<64 && told.insert(std::make_tuple(int(own),declared,std::string(shader))).second)
            xbg_logf("NVN storage image declared format %u (%u bytes) on format %d (%u bytes) shader %s binding %u: no compatible view, kept the R32 rule (translator must address it in the texel format; count %llu)",declared,wb,int(own),im.bpp,shader,b.binding,(unsigned long long)storage_fmt_mismatch);}
    const unsigned scalar=(b.flags>>16)&3;if(!scalar)return VK_FORMAT_UNDEFINED;
    const VkFormat own=im.view_format(v);
    if(own==VK_FORMAT_R32_UINT || own==VK_FORMAT_R32_SINT || im.bpp!=4 || im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT || im.decoded)return VK_FORMAT_UNDEFINED;
    static std::set<int> told;if(told.insert(int(own)).second)xbg_logf("NVN storage image declared %s on format %d: R32 integer view",scalar==1?"R32ui":"R32i",int(own));
    return scalar==1?VK_FORMAT_R32_UINT:VK_FORMAT_R32_SINT;
}
std::map<uintptr_t,size_t> pools;
uint64_t live_gen=1;   // [ETERNAL] bumped when `pools` or bindless::released change (the mirror's per-frame fast path)
#ifdef DM_GAME_ETERNAL
// [ETERNAL] bindless-gen (DM_GFX_BINDLESS_PRECISE, default 1; 0 = every pool add/del / texture release bumps live_gen and every slot mirror rebuilds
// from scratch, 24-43 ms each). live_gen and the pool generation the mirrors compare now move only when the liveness of a REGISTERED texture can
// have changed, and the serials concerned go into `log`, which every slot mirror replays from its own cursor (bindless::lv_replay): entries of
// other ids stay valid, the concerned ids are looked at in full. Most bumps were none of that: nvn_vk.c registers every direct command record
// (copy / event / counter report, 2-3 a submission) as a pool and removes it at the commit, and heap records never hold a texture.
namespace lvx{
struct Cand{uint64_t serial,size;};
std::multimap<uint64_t,Cand> addrs;std::unordered_set<uint64_t> serials;   // every (storage address -> serial, size) a registration ever named, and the serials: insert-only supersets
std::vector<uint64_t> log;uint64_t base=0;   // serials whose liveness changed (0 = "everything": replayers take the old path); base: logical index of log[0]
uint64_t pg_eff=1,pg_seen=0;   // effective game-thread pool generation (mtl_pool_gen moves for every pool, this one for pools under a registered texture) and the mtl generation consumed
uint64_t n_add=0,n_add_hit=0,n_del=0,n_del_hit=0,n_rel=0,n_rel_hit=0,n_game=0,n_game_hit=0,n_other=0,n_over=0,n_replay=0,n_full=0,n_serials=0,n_restamp=0,n_visit=0,replay_ns=0;   // per bump site: events / those that moved a registered texture
bool on(){static const bool v=[]{const char *e=getenv("DM_GFX_BINDLESS_PRECISE");const bool on=!(e && *e=='0');xbg_logf("NVN bindless precise invalidation=%d (DM_GFX_BINDLESS_PRECISE=0: any pool add/del or texture release rebuilds every mirror)",int(on));return on;}();return v;}
void note(const tex_t &t){if(!t.mem)return;serials.insert(t.serial);const uint64_t a=uint64_t(uintptr_t(t.mem));auto r=addrs.equal_range(a);for(auto i=r.first;i!=r.second;++i)if(i->second.serial==t.serial && i->second.size==uint64_t(t.L.size))return;addrs.emplace(a,Cand{t.serial,uint64_t(t.L.size)});}
void push(const uint64_t *s,size_t n){if(!s || n>4096){s=nullptr;n=1;}   // a marker: too many to replay one by one
    if(log.size()+n>32768){base+=log.size();log.clear();}   // mirrors behind the trim take the old path
    if(!s)log.push_back(0);else log.insert(log.end(),s,s+n);}
}
#endif
struct RegisteredTexture{tex_t texture{};view_t view{};bool has_view=false;uint64_t revision=0;};
// Bumped by every event that can fail a descriptor memo entry's per-image checks: a texture registration that changes, an
// image created or released for a serial. A memo hit repeats those checks only when it moved since the entry's last ones.
uint64_t memo_check_gen=1;
// 只比较可影响图像/视图的语义字段，忽略 padding、snapshot 指针及未启用的 view 字段。
// Compare image/view semantics only, ignoring padding, snapshot pointers and inactive view fields.
static bool registered_texture_equal(const RegisteredTexture &a,const RegisteredTexture &b){
    const tex_t &x=a.texture,&y=b.texture;
    if(x.serial!=y.serial || x.mem!=y.mem || x.pool!=y.pool || x.off!=y.off ||
       x.d.target!=y.d.target || x.d.format!=y.d.format || x.d.flags!=y.d.flags || x.d.samples!=y.d.samples ||
       x.d.width!=y.d.width || x.d.height!=y.d.height || x.d.depth!=y.d.depth || x.d.levels!=y.d.levels || x.d.stride!=y.d.stride || x.d.pkg_block_h!=y.d.pkg_block_h ||
       x.L.size!=y.L.size || x.L.layer_size!=y.L.layer_size ||
       x.L.align!=y.L.align || x.L.layers!=y.L.layers || x.L.bpb!=y.L.bpb || x.L.tileH!=y.L.tileH || x.L.tileD!=y.L.tileD ||
       !!x.has_layout!=!!y.has_layout || (x.has_layout && memcmp(x.layout,y.layout,sizeof(x.layout))))return false;
#ifdef DM_GAME_DOOM
    if(x.set_swz!=y.set_swz || x.stencil!=y.stencil || (x.set_swz && x.swz!=y.swz))return false;
#endif
    const view_t &u=a.view,&v=b.view;
    return a.has_view==b.has_view && (!a.has_view ||
        (!!u.set_levels==!!v.set_levels && (!u.set_levels || (u.base_level==v.base_level && u.nlevels==v.nlevels)) &&
         !!u.set_layers==!!v.set_layers && (!u.set_layers || (u.min_layer==v.min_layer && u.nlayers==v.nlayers)) &&
         !!u.set_format==!!v.set_format && (!u.set_format || u.format==v.format) &&
         !!u.set_target==!!v.set_target && (!u.set_target || u.target==v.target)
#ifdef DM_GAME_DOOM
         && !!u.set_swizzle==!!v.set_swizzle && (!u.set_swizzle || !memcmp(u.swz,v.swz,4)) && !!u.set_dsmode==!!v.set_dsmode && (!u.set_dsmode || u.dsmode==v.dsmode)
#endif
         ));
}
uint64_t tex_reg_gen=0;   // [ETERNAL] bumped when a texture registration changes (the bindless mirror walks in full then)
static bool register_texture_record(RegisteredTexture &slot,const tex_t &texture,const view_t *view){
    RegisteredTexture next;next.texture=texture;
#ifdef DM_GAME_DOOM
    if(view && (view->set_levels || view->set_layers || view->set_format || view->set_target || view->set_swizzle || view->set_dsmode)){next.view=*view;next.has_view=true;}
#else
    if(view && (view->set_levels || view->set_layers || view->set_format || view->set_target)){next.view=*view;next.has_view=true;}
#endif
    bool changed=!slot.revision || !registered_texture_equal(slot,next);
    next.revision=slot.revision+uint64_t(changed);slot=next;if(changed){++memo_check_gen;++tex_reg_gen;
#ifdef DM_GAME_ETERNAL
        lvx::note(texture);   // the storage this registration names: pool events and releases are matched against it (bindless-gen)
#endif
    }return changed;
}
struct MemoImage{const tex_t *first;Image *second;const RegisteredTexture *record;uint64_t revision;uint8_t storage=0;};   // storage: bound as a storage image (perf3 memo_simg replays its write marks)
using PoolKey=std::pair<uintptr_t,int64_t>;
PoolKey pool_key(const dpool_t *p){need(p && p->pool,"Missing descriptor pool");return {uintptr_t(p->pool->mem),p->off};}
std::map<PoolKey,std::map<int,RegisteredTexture>> textures;
std::map<int,RegisteredTexture> legacy_textures;std::map<int,samp_par> legacy_samplers;
std::map<int,RegisteredTexture> *texture_pool_cache=nullptr;PoolKey texture_pool_cache_key{}; // descriptors(): last texture pool (entries are never erased before shutdown)
std::map<PoolKey,std::map<int,samp_par>> samplers;
std::map<uint32_t,RegisteredTexture> null_textures;
struct HostSegment{cmd_t *owner;std::unique_ptr<uint8_t[]> memory;size_t bytes;};
std::vector<HostSegment> host_segments;
std::map<uintptr_t,size_t> host_ranges; // address-ordered index of host_segments
// [ETERNAL] indlog: n guest words at a as "w0,w1,..", or "unreg" outside the registered pools (never faults, never syncs)
std::string indlog_words(uint64_t a,unsigned n){
    size_t avail=0;for(auto *m:{&pools,&host_ranges}){auto it=m->upper_bound(uintptr_t(a));if(it!=m->begin()){--it;if(a>=it->first && a-it->first<it->second){avail=it->second-(a-it->first);break;}}}
    if(!a || avail<size_t(n)*4)return "unreg";std::string o;char b[16];const uint32_t *w=reinterpret_cast<const uint32_t*>(uintptr_t(a));
    for(unsigned i=0;i<n;i++){snprintf(b,sizeof b,"%s%x",i?",":"",w[i]);o+=b;}return o;
}
size_t host_bytes=0;
unsigned hash_site=0;uint64_t hash_site_bytes[4],hash_site_calls[4];   // 0 other, 1 texture change check, 2 texel buffer, 3 texture after upload
uint64_t hash_memory(const void *memory,size_t n){CPU_SCOPE(Hash);hash_site_bytes[hash_site&3]+=n;++hash_site_calls[hash_site&3];hash_site=0;const uint8_t *p=static_cast<const uint8_t*>(memory);
    // Word-at-a-time 4-lane mix: change detection only, never persisted.
    uint64_t h[4]={1469598103934665603ull,0x9e3779b97f4a7c15ull,0xc2b2ae3d27d4eb4full,0x165667b19e3779f9ull};size_t i=0;
    for(;i+32<=n;i+=32){for(unsigned k=0;k<4;k++){uint64_t w;memcpy(&w,p+i+8*k,8);h[k]=(h[k]^w)*0x100000001b3ull;h[k]^=h[k]>>29;}}
    uint64_t hash=h[0]^(h[1]*3)^(h[2]*5)^(h[3]*7)^n;for(;i<n;i++){hash^=p[i];hash*=1099511628211ull;}return hash;}
void invalidate_cpu_range(uint64_t address,uint64_t bytes){CPU_SCOPE(CpuWrite);dm_hostwrite_log(address,bytes,1);   // [ETERNAL] host-write ring (hle_svc.c)
    need(address+bytes>=address,"CPU write range overflow");cpu_access(address,bytes,4);snapshot_invalidate(address,bytes);
    gpudesw::cpu_write(address,bytes);   // [ETERNAL] prologue de-swizzles that would read these bytes from the guest pool later copy the old bytes first
    for_images_overlapping(address,bytes,[&](Image &im){if(draw_detail)draw_timing.image();uint64_t begin=uintptr_t(im.source.mem),end=begin+im.source.L.size;
        // A full storage overwrite replaces the prior GPU contents. A partial
        // overwrite requires GPU-to-NVN readback/merge before applying CPU data.
        need(!im.gpu_written || (address<=begin && address+bytes>=end),"Partial CPU write aliases GPU-written texture; readback/merge required");
        im.gpu_written=false;provenance_write(im,__LINE__);im.uploaded=false;im.checked_submission=UINT64_MAX;BEV_NOTE(im);
    });
}

bool resolving_pending=false;
// 仅后续写回完整覆盖、池明确不允许CPU读且无图像alias时跳过；半开范围溢出不成立。
// Skip only when a later writeback fully covers a known CPU_NO_ACCESS range with no image alias; overflowing half-open ranges never qualify.
bool writeback_superseded(size_t i){
    static_assert(NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS==1,"Writeback pool flag contract changed");
    return xbg_wb_superseded(pending_writebacks,i,wb_skip && nvn_pool_flags && !ab_off("wbskip"),
        [](uint64_t address,uint64_t bytes){return nvn_pool_flags(reinterpret_cast<const void*>(uintptr_t(address)),size_t(bytes));},
        [](uint64_t address,uint64_t bytes){bool image=false;for_images_overlapping(address,bytes,[&](Image &){image=true;});return image;});
}
// [ETERNAL] DM_GFX_WB_NARROW: the writeback list as intervals sorted by start (+ prefix maximum of the ends), built once per resolve call, so "which newer writebacks overlap
// this one" is a binary search plus a short scan instead of a pass over the whole list per writeback.
struct WbIndex{struct E{uint64_t b,e;size_t idx;};std::vector<E> v;std::vector<uint64_t> maxe;
    void build(const std::vector<PendingWriteback> &l){v.clear();for(size_t i=0;i<l.size();i++)if(xbg_wb_range_valid(l[i].addr,l[i].bytes))v.push_back({l[i].addr,l[i].addr+l[i].bytes,i});
        std::sort(v.begin(),v.end(),[](const E &a,const E &b){return a.b<b.b;});maxe.resize(v.size());uint64_t m=0;for(size_t i=0;i<v.size();i++){m=std::max(m,v[i].e);maxe[i]=m;}}
    // the parts of l[i] that no newer entry (index > i) overlaps; false = nothing to narrow (copy whole)
    bool uncovered(const std::vector<PendingWriteback> &l,size_t i,std::vector<std::pair<uint64_t,uint64_t>> &out)const{
        const uint64_t a=l[i].addr,e=a+l[i].bytes;static std::vector<std::pair<uint64_t,uint64_t>> cov;cov.clear();
        size_t k=std::upper_bound(maxe.begin(),maxe.end(),a)-maxe.begin();   // first entry whose prefix maximum end exceeds a
        for(;k<v.size() && v[k].b<e;k++){if(v[k].idx<=i || v[k].e<=a)continue;cov.push_back({std::max(v[k].b,a),std::min(v[k].e,e)});if(cov.size()>256)return false;}
        if(cov.empty())return false;std::sort(cov.begin(),cov.end());out.clear();uint64_t at=a;
        for(auto &c:cov){if(c.first>at)out.push_back({at,c.first});at=std::max(at,c.second);}
        if(at<e)out.push_back({at,e});return true;}};
// Applies l[i] to guest memory: all of it, or (DM_GFX_WB_NARROW, CPU_NO_ACCESS pool, no image alias) only the pieces no newer writeback of l overwrites.
void wb_apply(std::vector<PendingWriteback> &l,size_t i,const WbIndex *index){
    PendingWriteback &w=l[i];writeback_bytes+=w.bytes;w.buffer.invalidate();
    if(index && nvn_pool_flags){static std::vector<std::pair<uint64_t,uint64_t>> pieces;
        if(index->uncovered(l,i,pieces)){const int pf=nvn_pool_flags(reinterpret_cast<const void*>(uintptr_t(w.addr)),size_t(w.bytes));
            bool image=false;if(pf>=0 && !(pf&~0x3ff) && (pf&7)==1 && !(pf&8))for_images_overlapping(w.addr,w.bytes,[&](Image &){image=true;});
            if(pf>=0 && !(pf&~0x3ff) && (pf&7)==1 && !(pf&8) && !image){uint64_t copied=0;
                for(auto &pc:pieces){invalidate_cpu_range(pc.first,pc.second-pc.first);memcpy(reinterpret_cast<void*>(pc.first),static_cast<const uint8_t*>(w.buffer.mapped)+(pc.first-w.addr),size_t(pc.second-pc.first));copied+=pc.second-pc.first;}
                ++wb_narrowed;wb_narrow_pieces+=pieces.size();wb_narrow_whole+=w.bytes;wb_narrow_copied+=copied;return;}}}
    invalidate_cpu_range(w.addr,w.bytes);memcpy(reinterpret_cast<void*>(w.addr),w.buffer.mapped,w.bytes);}
// Writebacks of a slot whose fence has signalled can be applied without waiting.
void resolve_slot_writebacks(const void *slot){
    apply_image_writebacks(slot);
    if(pending_writebacks.empty())return;resolving_pending=true;
    std::vector<PendingWriteback> keep;WbIndex narrow_index;const bool narrow=wb_narrow_enabled();if(narrow)narrow_index.build(pending_writebacks);
    for(size_t i=0;i<pending_writebacks.size();i++){auto &w=pending_writebacks[i];if(w.slot!=slot){keep.push_back(w);continue;}
        if(writeback_superseded(i)){++wb_skipped;wb_skipped_bytes+=w.bytes;continue;}
        wb_apply(pending_writebacks,i,narrow?&narrow_index:nullptr);}
    pending_writebacks.swap(keep);wb_box.reset();for(const auto &w:pending_writebacks)wb_box.add(w.addr,w.bytes);resolving_pending=false;
}
void write_report(const PendingReport &r){
    uint64_t samples=0;auto e=epochs.find(r.epoch);if(e!=epochs.end()){e->second.advance_known();samples=e->second.prefix(r.count);}
    uint64_t value=r.ts_value;if(timestamp_bits<64)value&=(uint64_t(1)<<timestamp_bits)-1;
    if(r.type==NVN_COUNTER_TYPE_SAMPLES_PASSED){++samples_reports;samples_reported+=samples;}
    NVNcounterData result{};result.counter=r.type==NVN_COUNTER_TYPE_SAMPLES_PASSED?samples:0;result.timestamp=uint64_t(double(value)*properties.limits.timestampPeriod*384.0/625.0);   // NVN 614.4 MHz ticks
    snapshot_invalidate(r.addr,sizeof(result));evguard::EngineRead er(reinterpret_cast<void*>(r.addr),sizeof(result));memcpy(reinterpret_cast<void*>(r.addr),&result,sizeof(result));
}
// Reports whose timestamp and samples are all known are written in order.
void resolve_known_reports(){
    size_t done=0;
    for(;done<pending_reports.size();done++){const auto &r=pending_reports[done];if(!r.ts_known)break;auto e=epochs.find(r.epoch);bool known=true;if(e!=epochs.end()){e->second.advance_known();known=e->second.known_upto>=std::min<uint64_t>(r.count,e->second.size());}if(!known)break;write_report(r);}
    if(done){pending_reports.erase(pending_reports.begin(),pending_reports.begin()+done);if(pending_reports.empty())rep_box.reset();}
    // Fold known queries into the running sum up to the earliest count still needed by a pending report, then drop them.
    // [ETERNAL] one pass over the pending reports for every epoch's earliest needed count (was epochs x reports: ~2400 reports a frame in game)
    static std::map<uint64_t,uint64_t> need_upto;need_upto.clear();
    for(auto &r:pending_reports){auto f=need_upto.find(r.epoch);if(f==need_upto.end())need_upto.emplace(r.epoch,r.count);else if(r.count<f->second)f->second=r.count;}
    for(auto &e:epochs){uint64_t limit=e.second.known_upto;auto f=need_upto.find(e.first);if(f!=need_upto.end())limit=std::min<uint64_t>(limit,f->second);e.second.prefix(limit);e.second.trim();}
    // A report only ever names the epoch current when it was recorded, so an older epoch that no pending report names is
    // dead (retire skips query refs to erased epochs). With deferred events a report is always pending, so erasing only
    // when none was pending let the map grow by every counter reset (~13 per D2R frame).
    for(auto it=epochs.begin();it!=epochs.end();){bool used=it->first==counter_epoch || need_upto.count(it->first);
        if(used)++it;else it=epochs.erase(it);}
}
void resolve_pending(){
    if(resolving_pending || (pending_writebacks.empty() && pending_reports.empty()))return;
    resolving_pending=true;
    gpu_sync(pending_writebacks.empty()?perf.sync_query:perf.sync_writeback);
    apply_image_writebacks(nullptr);auto writebacks=std::move(pending_writebacks);pending_writebacks.clear();wb_box.reset();
    {WbIndex narrow_index;const bool narrow=wb_narrow_enabled();if(narrow)narrow_index.build(writebacks);
     for(size_t i=0;i<writebacks.size();i++)wb_apply(writebacks,i,narrow?&narrow_index:nullptr);}
    for(auto &r:pending_reports)write_report(r);
    pending_reports.clear();rep_box.reset();
    for(auto it=epochs.begin();it!=epochs.end();)if(it->first!=counter_epoch)it=epochs.erase(it);else ++it;
    apply_ready_events();
    resolving_pending=false;
}
// 先完成待写回/报告，再取得命令缓冲、描述符、图像或槽引用；同步会提交并退役槽。
// Resolve writebacks/reports before acquiring command, descriptor, image or slot references; synchronization submits and retires slots.
// 保守同步可能减少异步重叠；范围化优化须另验整个调用链。
// Conservative synchronization may reduce asynchronous overlap; range-based optimization needs whole-call-chain validation.
// 默认开启，与 main 相同；宿主可设 DM_GFX_READ_PREFLIGHT=0 关闭（标记 gfx-read-preflight 为 1 / 0 时以标记为准）。
// Android 关闭：延后事件下几乎总有报告待写，每个 draw 前同步会让 GPU 与翻译串行；Redmi K50 Ultra 营地与 Den of Evil
// 战斗的记录中，没有一次 CPU 读碰到待写回或待写报告（NVN PERF 的 why=a0）。
// On by default, as on main; a host sets DM_GFX_READ_PREFLIGHT=0 to turn it off (a gfx-read-preflight marker, 1 / 0,
// wins). Android does: with deferred events a report is nearly always pending, so a sync before every draw would serialize
// the GPU with translation, and in the Redmi K50 Ultra camp and Den of Evil fight logs no CPU read ever met a pending
// writeback or report (why=a0 in NVN PERF).
bool read_preflight=true;
void preflight_cpu_reads(){if(read_preflight)resolve_pending();}
void cpu_access(uint64_t address,uint64_t bytes,unsigned why){
    if(!bytes)return;
    need(xbg_wb_range_valid(address,bytes),"CPU access range overflow");
    if(resolving_pending)return;
    if(wb_box.may(address,bytes))for(auto &w:pending_writebacks)if(xbg_wb_overlaps(address,bytes,w.addr,w.bytes)){++perf.why_access;if(why<12)++perf.access_by[why];resolve_pending();return;}
    // GPU reads of counter memory (snapshots) see the last resolved report, i.e.
    // one frame of latency for occlusion-driven effects instead of a full stall.
    if(why==1 || why==2)return;
    if(rep_box.may(address,bytes))for(auto &r:pending_reports)if(xbg_wb_overlaps(address,bytes,r.addr,sizeof(NVNcounterData))){++perf.why_access;++perf.access_by[7];resolve_pending();return;}
}
// Guest fence completion. Work recorded for submitted guest command buffers is
// complete when every frame slot is retired; deferred results are then resolved.
void complete_all(){SiteScope site(SITE_COMPLETE);resolve_pending();submit_slots(true);publish_completed(submitted);}
// Block until guest fence `fence` is complete, retiring only the slots needed.
void wait_fence(uint64_t fence){
    for(unsigned i=0;i<slot_count && fence>completed;i++){Slot *older=oldest_pending();if(!older || older->covers<fence)break;retire_slot(*older);}
    if(fence>completed)complete_all();
}
bool gpu_poll_complete(){
    SiteScope site(SITE_POLL);
    Slot &cur=slots[slot_index];if(cur.recording && cur.ops)submit_slots(false);
    for(auto &s:slots)if(s.pending){if(vkGetFenceStatus(cfg.device,s.fence)!=VK_SUCCESS)return false;}
    ++perf.why_poll;complete_all(); // everything signaled: retiring/resolving does not block
    return true;
}
// Vulkan buffer/image transfers name exactly one depth/stencil aspect. Keep
// both packed NVN channels, with independent tightly packed planes and copies.
void append_depth_planes(std::vector<uint8_t> &data,std::vector<VkBufferImageCopy> &copies,
    uint32_t format,uint32_t w,uint32_t h,uint32_t slices,const void *packed,size_t packed_bytes,
    size_t row,size_t image,const VkBufferImageCopy &region){
    xbg_depth_format f;need(xbg_depth_format_info(format,&f)==0,"Unknown NVN depth transfer format");
    bool widen=format==0x32 && depth16_as_d24;   // image texels are X8_D24 (4 bytes), guest texels D16 (2 bytes)
    uint64_t pixels=uint64_t(w)*h*slices;need(pixels<=256ull*1024*1024/5,"Depth staging extent exceeds bound");
    size_t begin=(data.size()+15)&~size_t(15),depth_bytes=size_t(pixels)*(widen?4:f.depth_bytes);
    size_t stencil_begin=(begin+depth_bytes+3)&~size_t(3),stencil_bytes=size_t(pixels)*f.stencil_bytes;
    need(stencil_begin+stencil_bytes<=256ull*1024*1024,"Depth staging allocation exceeds bound");data.resize(stencil_begin+stencil_bytes);
    std::vector<uint8_t> d16(packed && widen?size_t(pixels)*2:0);
    if(packed)need(xbg_depth_extract(format,w,h,slices,packed,packed_bytes,row,image,
        f.depth_bytes?(widen?d16.data():data.data()+begin):nullptr,widen?d16.size():depth_bytes,f.stencil_bytes?data.data()+stencil_begin:nullptr,stencil_bytes)==0,"Invalid packed NVN depth upload extent");
    for(size_t i=0;i<d16.size()/2;i++){uint16_t k;memcpy(&k,&d16[i*2],2);uint32_t v=d16_to_d24(k);memcpy(data.data()+begin+i*4,&v,4);}
    if(f.depth_bytes){auto r=region;r.bufferOffset=begin;r.imageSubresource.aspectMask=VK_IMAGE_ASPECT_DEPTH_BIT;copies.push_back(r);}
    if(f.stencil_bytes){auto r=region;r.bufferOffset=stencil_begin;r.imageSubresource.aspectMask=VK_IMAGE_ASPECT_STENCIL_BIT;copies.push_back(r);}
}

void forget_framebuffers(Image &im,std::vector<VkFramebuffer> *deferred){
    for(auto &k:im.fb_keys){auto f=persistent_framebuffers.find(k);if(f==persistent_framebuffers.end())continue;   // already gone with another image
        if(deferred)deferred->push_back(f->second);else vkDestroyFramebuffer(cfg.device,f->second,nullptr);persistent_framebuffers.erase(f);}
    im.fb_keys.clear();
}
// Direct-mapped front for images.find (~12k get_image calls per D2R camp frame): erasing from or clearing images bumps
// images_epoch, so a front entry never outlives its Image.
struct ImgFront{uint64_t serial=0,epoch=0;Image *im=nullptr;};ImgFront img_front[1024];uint64_t images_epoch=1;
// [ETERNAL] DM_GFX_FAST_LOOKUPS: ~13.7k images made the 1024-entry front miss into std::map::find all the time. Instead an exact flat hash serial -> Image*
// (open addressing, linear probing, load <= 1/2, backward-shift deletion), filled on the first lookup of a serial. Unlike img_front it is not flushed by
// images_epoch: its entries are removed one by one by note_erased (every images.erase calls it for the serial it removes) and all at once by img_hash_clear
// (images.clear() at shutdown), so an entry never outlives the map entry that owns its Image (aliases share an Image through the map's shared_ptr).
struct ImgHashSlot{uint64_t serial;Image *im;};
std::vector<ImgHashSlot> img_hash;uint32_t img_hash_n=0,img_hash_shift=0;
static inline uint32_t img_hash_at(uint64_t serial){return uint32_t((serial*0x9E3779B97F4A7C15ull)>>img_hash_shift);}
static Image *img_hash_find(uint64_t serial){if(!serial || img_hash.empty())return nullptr;const uint32_t mask=uint32_t(img_hash.size()-1);
    for(uint32_t i=img_hash_at(serial);img_hash[i].serial;i=(i+1)&mask)if(img_hash[i].serial==serial)return img_hash[i].im;return nullptr;}
static void img_hash_put(uint64_t serial,Image *im){if(!serial)return;
    if((img_hash_n+1)*2>img_hash.size()){std::vector<ImgHashSlot> old;old.swap(img_hash);size_t cap=old.empty()?(size_t(1)<<15):old.size()*2;img_hash.assign(cap,ImgHashSlot{0,nullptr});img_hash_shift=64-uint32_t(__builtin_ctzll(cap));img_hash_n=0;
        for(const ImgHashSlot &e:old)if(e.serial){uint32_t i=img_hash_at(e.serial);const uint32_t mask=uint32_t(cap-1);while(img_hash[i].serial)i=(i+1)&mask;img_hash[i]=e;++img_hash_n;}}
    const uint32_t mask=uint32_t(img_hash.size()-1);uint32_t i=img_hash_at(serial);
    for(;img_hash[i].serial;i=(i+1)&mask)if(img_hash[i].serial==serial){img_hash[i].im=im;return;}
    img_hash[i]={serial,im};++img_hash_n;}
static void img_hash_del(uint64_t serial){if(!serial || img_hash.empty())return;const uint32_t mask=uint32_t(img_hash.size()-1);uint32_t i=img_hash_at(serial);
    while(img_hash[i].serial!=serial){if(!img_hash[i].serial)return;i=(i+1)&mask;}
    img_hash[i]={0,nullptr};--img_hash_n;
    for(uint32_t j=i;;){j=(j+1)&mask;if(!img_hash[j].serial)break;const uint32_t k=img_hash_at(img_hash[j].serial);
        if(i<=j?(i<k && k<=j):(i<k || k<=j))continue;   // its home lies cyclically in (i, j]: it stays reachable
        img_hash[i]=img_hash[j];img_hash[j]={0,nullptr};i=j;}}
static void img_hash_clear(){std::fill(img_hash.begin(),img_hash.end(),ImgHashSlot{0,nullptr});img_hash_n=0;}
// The cached Image of a serial (null: unknown, ask images) and its fill; fast_lookups() picks the hash, otherwise the old direct-mapped front.
static inline Image *front_find(uint64_t serial){if(fast_lookups())return img_hash_find(serial);
    const ImgFront &f=img_front[(serial*0x9E3779B97F4A7C15ull)>>54];return f.epoch==images_epoch && f.serial==serial?f.im:nullptr;}
static inline void front_put(uint64_t serial,Image *im){if(fast_lookups()){img_hash_put(serial,im);return;}
    ImgFront &f=img_front[(serial*0x9E3779B97F4A7C15ull)>>54];f.serial=serial;f.epoch=images_epoch;f.im=im;}
// [ETERNAL] serials of images created since (the bindless mirror points only their ids at them instead of walking every id)
std::vector<uint64_t> created_serials;uint64_t created_base=0;
std::vector<uint64_t> erased_serials;uint64_t erased_base=0;std::vector<uint32_t> reg_ids;uint64_t reg_base=0;   // [ETERNAL] same, for erased images and re-registered ids
static void note_erased(uint64_t serial){img_hash_del(serial);if(erased_serials.size()>=(1u<<16)){erased_base+=erased_serials.size();erased_serials.clear();}erased_serials.push_back(serial);}
static void note_reg(int id){if(reg_ids.size()>=(1u<<16)){reg_base+=reg_ids.size();reg_ids.clear();}reg_ids.push_back(uint32_t(id));}
static void note_created(uint64_t serial){if(created_serials.size()>=(1u<<16)){created_base+=created_serials.size();created_serials.clear();}created_serials.push_back(serial);}
// The Image currently registered for a serial, or null (the same front as get_image).
Image *find_image(uint64_t serial){if(Image *h=front_find(serial))return h;
    auto it=images.find(serial);if(it==images.end())return nullptr;front_put(serial,it->second.get());return it->second.get();}
Image &get_image_slow(const tex_t *t,bool upload);
Image &get_image_read(const tex_t *t,bool upload);
// The common case, about 10k times a D2R camp frame: the image is in the front cache, and either nothing is uploaded or it was
// checked in this submission already, so none of get_image_slow's checks would run. Inline, without the slow path's large
// frame and timing scope. Provenance logging takes the slow path.
// [DOOM] Partial re-upload of large block-linear textures. DOOM's virtual-texture caches (BC7 8192x8192 = 89 MB,
// BC6H 8192x4096 = 33 MB) get a few pages written by the CPU every frame; the change detector hashed the whole texture and
// then de-swizzled and uploaded all of it again (~100+ ms a frame). Such textures are write-protected from their first upload
// (tex_dirty tracker) and only the GOB blocks whose pages were written since the stamp are de-swizzled and copied.
// Single-layer 2D, native (not CPU-decoded) colour textures >= 4 MB; DM_GFX_PARTIAL_TEX=0 turns it off.
int partial_tex=-1;uint64_t partial_blocks=0,partial_bytes=0,partial_uploads=0;
bool partial_eligible(const Image &im,const tex_t *t){
    if(partial_tex<0){const char *e=getenv("DM_GFX_PARTIAL_TEX");partial_tex=e?atoi(e)!=0:1;}
    return partial_tex && tex_dirty && nvn_dirty_tracked && nvn_dirty_protect && nvn_dirty_now && nvn_dirty_since && t->mem && t->L.size>=(4u<<20)
        && (t->d.target!=2 || im.layers==1) && !im.decoded && im.aspects==VK_IMAGE_ASPECT_COLOR_BIT && !(t->d.flags&0x10) && im.samples==VK_SAMPLE_COUNT_1_BIT
        && nvn_dirty_tracked(t->mem,t->L.size);
}
unsigned partial_why(const Image &im,const tex_t *t){return (t->L.size<(4u<<20))|0<<1|(t->d.target==2 && im.layers!=1)<<2|im.decoded<<3|(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT)<<4|((t->d.flags&0x10)!=0)<<5|(im.samples!=VK_SAMPLE_COUNT_1_BIT)<<6|(!(nvn_dirty_tracked && nvn_dirty_tracked(t->mem,t->L.size)))<<7;}
void big_hash_note(const Image &im,const tex_t *t,const char *where){if(t->L.size<(4u<<20))return;static unsigned n=0;if(n++<24)xbg_logf("NVN big texture hash (%s) serial=%llu fmt=%#x %ux%ux%u layers=%u levels=%u target=%d flags=%#x size=%llu stable=%u stamp=%d partial_why=%#x",where,(unsigned long long)t->serial,t->d.format,im.width,im.height,im.depth,im.layers,im.levels,t->d.target,t->d.flags,(unsigned long long)t->L.size,im.stable_checks,int(im.dirty_stamp!=0),partial_why(im,t));}
uint64_t partial_prologue=0;int partial_prologue_flag=-1;
bool partial_prologue_on(){if(partial_prologue_flag<0){const char *e=getenv("DM_GFX_PARTIAL_PROLOGUE");partial_prologue_flag=e?atoi(e)!=0:1;xbg_logf("NVN DM_GFX_PARTIAL_PROLOGUE=%d",partial_prologue_flag);}return partial_prologue_flag!=0;}
// Upload the blocks written since `since`; returns false when the layout is not handled (caller falls back to a full upload).
bool partial_upload(Image &im,const tex_t *t,uint64_t since,uint64_t stamp=0){
    std::vector<uint8_t> linear;std::vector<VkBufferImageCopy> copies;std::vector<std::pair<const uint8_t*,uint64_t>> diag_blocks;   // VT_DIAG: blocks read (torn/re-upload probes)
    int bw=1,bh=1;nvn_fmt_bpb(t->d.format,&bw,&bh);
    for(uint32_t layer=0;layer<im.layers;layer++)for(uint32_t level=0;level<im.levels;level++){
        if(level==0 && im.layers>1 && t->L.layer_size && uint64_t(layer+1)*t->L.layer_size<=t->L.size && !nvn_dirty_since(t->mem+uint64_t(layer)*t->L.layer_size,size_t(t->L.layer_size),since)){level=im.levels;continue;}   // untouched layer
        uint32_t row_bytes,rows,slices,bpb;uint64_t base;unsigned th,td;
        if(nvn_deswizzle_geom(&t->d,level,layer,&row_bytes,&rows,&slices,&base,&th,&td,&bpb) || !slices || !bpb || 64%bpb)return false;
        const uint32_t W=std::max(1u,im.width>>level),H=std::max(1u,im.height>>level),D=t->d.target==2?std::max(1u,im.depth>>level):1;
        if(t->d.target!=2 && slices!=1)return false;
        const uint32_t brows=8u<<th,bdepth=1u<<td,gobs_x=(row_bytes+63)/64,blocks_y=(rows+brows-1)/brows,blocks_z=(slices+bdepth-1)/bdepth;const uint64_t block=512ull<<(th+td);
        for(uint32_t bz=0;bz<blocks_z;bz++)for(uint32_t by=0;by<blocks_y;by++)for(uint32_t bx=0;bx<gobs_x;bx++){
            const uint32_t x0=bx*64,y0=by*brows,z0=bz*bdepth;
            const uint8_t *bl=t->mem+base+(nvn_bl_offset(x0,y0,z0,row_bytes,rows,th,td)&~(block-1));
            if(bl+block>t->mem+t->L.size)continue;
            if(!nvn_dirty_since(bl,size_t(block),since))continue;
            const uint32_t xb=std::min<uint32_t>(64,row_bytes-x0),ny=std::min<uint32_t>(brows,rows-y0),nz=std::min<uint32_t>(bdepth,slices-z0);
            size_t at=(linear.size()+15)&~size_t(15);linear.resize(at+size_t(xb)*ny*nz);
            for(uint32_t z=0;z<nz;z++)for(uint32_t y=0;y<ny;y++)for(uint32_t x=0;x<xb;x+=16){uint32_t n=std::min<uint32_t>(16,xb-x);
                memcpy(linear.data()+at+(size_t(z)*ny+y)*xb+x,t->mem+base+nvn_bl_offset(x0+x,y0+y,z0+z,row_bytes,rows,th,td),n);}
            VkBufferImageCopy c{};c.bufferOffset=at;c.bufferRowLength=(xb/bpb)*bw;c.bufferImageHeight=ny*bh;
            c.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,level,layer,1};
            c.imageOffset={int32_t((x0/bpb)*bw),int32_t(y0*bh),int32_t(z0)};
            c.imageExtent={std::min<uint32_t>((xb/bpb)*bw,W-(x0/bpb)*bw),std::min<uint32_t>(ny*bh,H-y0*bh),std::min<uint32_t>(nz,D-std::min(D,z0))};
            if(!c.imageExtent.width || !c.imageExtent.height || !c.imageExtent.depth){linear.resize(at);continue;}
            copies.push_back(c);++partial_blocks;if(stamp && vt_diag_on())diag_blocks.push_back({bl,block});
        }
    }
    // Probes after every read: a page generation > stamp means the CPU wrote it after our protect, i.e. during/after the read.
    for(auto &b:diag_blocks){++vtdiag::blocks_seen;if(nvn_dirty_since(b.first,size_t(b.second),stamp))++vtdiag::torn;   // upper bound: also counts a write landing just after the read
        uint64_t &last=vtdiag::block_sub[uintptr_t(b.first)];if(last){const uint64_t age=stats.submissions+1-last;vtdiag::reup16+=age<16;vtdiag::reup128+=age<128;}last=stats.submissions+1;}   // +1: 0 = never
    if(!copies.empty()){
        Buffer staging=stream_buffer(linear.size(),linear.data(),linear.size(),false);for(auto &c:copies)c.bufferOffset+=staging.offset;
        // [perf4, from DOOM 2016 port] DM_GFX_PARTIAL_PROLOGUE (default 1): like gfx-upload-prologue for full uploads, when no command of this submission
        // used the image yet its dirty blocks are copied in the slot's prologue command buffer, ahead of the whole submission
        // (no earlier command read the old blocks). The in-pass path ended the open render pass and put two full barriers
        // around the copy: ~5 partial uploads a frame in the VT-streaming scenes (pass_end_lines L1373, prof31).
        if(upload_prologue && partial_prologue_on() && im.slot_use!=slot_serial && !ab_off("partpro")){Slot &s=recording_slot();
            s.pro_images.push_back({im.image,im.layout,im.aspects,im.levels,im.layers,staging.buffer,copies});im.layout=VK_IMAGE_LAYOUT_GENERAL;++partial_prologue;}
        else{Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdCopyBufferToImage(c.command,staging.buffer,im.image,im.layout,uint32_t(copies.size()),copies.data());im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();}
        partial_bytes+=linear.size();++partial_uploads;
        if(vt_diag_on()){auto &e=vtdiag::partial[t->serial];++e.first;e.second+=copies.size();}
        {static unsigned n=0;if(n++<5 || (n&255)==0)xbg_logf("NVN partial texture upload serial=%llu fmt=%#x %ux%ux%u target=%d blocks=%zu bytes=%zu (total uploads %llu)",(unsigned long long)t->serial,t->d.format,im.width,im.height,im.depth,t->d.target,copies.size(),linear.size(),(unsigned long long)partial_uploads);}
    }
    return true;
}
// [ETERNAL] gpudesw: GPU deswizzle of whole texture uploads. The CPU path de-swizzles every level / layer with nvn_deswizzle (a 16-byte memcpy
// per nvn_bl_offset) into a vector and then copies that into a stream buffer; here xbg_deswizzle.comp writes the same staging layout
// (xbg_deswizzle_plan.h) from the raw block-linear storage, so the VkBufferImageCopy regions, the prologue / in-pass choice, the hash and the
// dirty tracking stay as they were. Source: the zero-copy view of the guest pool (zc::view; prologue uploads only) or one memcpy of the storage
// into a stream buffer. Prologue uploads queue their dispatches in Slot::pro_desw, which submit_slots records ahead of pro_images' copies (compute
// write -> transfer read barrier); in-pass uploads record dispatch, barrier and copy in the same non-draw command span.
// Taken: colour, not CPU-decoded (native ASTC/BC blocks or uncompressed), block-linear (not LINEAR), single-sampled, not in a virtual pool
// (im.sparse), 1/2/4/8/16 bytes per texel or block, storage below 255 MB, >= DM_GFX_GPU_DESWIZZLE_MIN bytes (64 KiB) done by the shader. A level
// the shader cannot take (pitch not a multiple of 4, source not 16-byte aligned) is de-swizzled on the CPU into the same staging. The rest
// (depth/stencil, decoded BC, LINEAR, multisample, sparse, small textures, partial re-uploads) keeps the CPU path.
// A zero-copy source is read when the prologue runs, after the whole submission was recorded: a CPU write of the replay in between
// (invalidate_cpu_range: buffer copies, uniform updates, fills, write-backs, texture writes) first copies the job's source as it is (cpu_write),
// and storage under a pending GPU write-back is copied at once. Game threads' writes are seen as with every zero-copy buffer (the dirty tracker or
// the next hash re-uploads, as after a CPU upload).
// DM_GFX_GPU_DESWIZZLE: 0 off, 1 on (default), 2 on without zero-copy sources; A/B target gpudesw. DM_GFX_GPU_DESWIZZLE_VERIFY=1 (or N): the first
// 64 (N) GPU-deswizzled textures are de-swizzled on the CPU as well and compared with the staging after the slot's fence (NVN gpu deswizzle verify).
namespace gpudesw {
int verify_left=0;bool verify_on=false;uint64_t min_bytes=65536;bool failed=false;
VkDescriptorSetLayout set_layout{};VkPipelineLayout layout{};VkPipeline pipeline{};
// Descriptor sets per frame slot, recycled when the slot records again (its last submission has retired; every set is rewritten before use, as
// the engine's own sets: no vkResetDescriptorPool trampoline), allocated SETS at a time from pools that only grow
constexpr uint32_t SETS=64;struct Pools{std::vector<VkDescriptorPool> pools;std::vector<VkDescriptorSet> sets;size_t used=0;uint64_t serial=0;};Pools pools[slot_max];
bool on(){
    if(mode<0){const char *e=getenv("DM_GFX_GPU_DESWIZZLE");mode=e?atoi(e):1;if(const char *m=getenv("DM_GFX_GPU_DESWIZZLE_MIN"))min_bytes=strtoull(m,nullptr,0);
        const char *v=getenv("DM_GFX_GPU_DESWIZZLE_VERIFY");const int n=v?atoi(v):0;verify_left=n==1?64:std::max(0,n);verify_on=verify_left>0;
        xbg_logf("NVN gpu deswizzle mode=%d min_bytes=%llu verify=%d (DM_GFX_GPU_DESWIZZLE / _MIN / _VERIFY)",mode,(unsigned long long)min_bytes,verify_left);}
    return mode>0 && !failed && !ab_off("gpudesw");
}
void shutdown(){
    for(auto &p:pools){for(auto q:p.pools)vkDestroyDescriptorPool(cfg.device,q,nullptr);p=Pools{};}
    if(pipeline)vkDestroyPipeline(cfg.device,pipeline,nullptr);if(layout)vkDestroyPipelineLayout(cfg.device,layout,nullptr);if(set_layout)vkDestroyDescriptorSetLayout(cfg.device,set_layout,nullptr);
    pipeline={};layout={};set_layout={};failed=false;
}
bool prepare(){
    if(pipeline)return true;if(failed)return false;
    VkDescriptorSetLayoutBinding b[3]{};for(uint32_t i=0;i<3;i++)b[i]={i,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=3;dl.pBindings=b;VK(vkCreateDescriptorSetLayout(cfg.device,&dl,nullptr,&set_layout));
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(XbgDeswPush)};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&set_layout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&push;
    VK(vkCreatePipelineLayout(cfg.device,&li,nullptr,&layout));
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.codeSize=sizeof(xbg_deswizzle_cs);mi.pCode=xbg_deswizzle_cs;VkShaderModule module{};VK(vkCreateShaderModule(cfg.device,&mi,nullptr,&module));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=module;ci.stage.pName="main";ci.layout=layout;
    VkResult r=vkCreateComputePipelines(cfg.device,pipeline_cache,1,&ci,nullptr,&pipeline);vkDestroyShaderModule(cfg.device,module,nullptr);
    if(r!=VK_SUCCESS){pipeline={};failed=true;xbg_logf("NVN gpu deswizzle: off (compute pipeline result=%d)",int(r));return false;}
    xbg_logf("NVN gpu deswizzle: ready (minStorageBufferOffsetAlignment=%llu maxStorageBufferRange=%u)",(unsigned long long)properties.limits.minStorageBufferOffsetAlignment,properties.limits.maxStorageBufferRange);return true;
}
VkDescriptorSet alloc_set(unsigned si){
    Pools &p=pools[si];if(p.serial!=slot_serial){p.serial=slot_serial;p.used=0;}
    if(p.used==p.sets.size()){VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,3*SETS};VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};pi.maxSets=SETS;pi.poolSizeCount=1;pi.pPoolSizes=&size;
        VkDescriptorPool q{};VK(vkCreateDescriptorPool(cfg.device,&pi,nullptr,&q));p.pools.push_back(q);
        VkDescriptorSetLayout layouts[SETS];for(auto &l:layouts)l=set_layout;VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=q;ai.descriptorSetCount=SETS;ai.pSetLayouts=layouts;
        p.sets.resize(p.sets.size()+SETS);VK(vkAllocateDescriptorSets(cfg.device,&ai,p.sets.data()+p.sets.size()-SETS));}
    return p.sets[p.used++];
}
// One texture's dispatches, one per level / layer the shader does (the caller binds the pipeline)
void record(VkCommandBuffer cmd,unsigned si,const Slot::ProDesw &j){
    VkDescriptorSet set=alloc_set(si);
    VkDescriptorBufferInfo bi[3]={{j.src,j.src_off,j.src_range},{j.dst,j.dst_off,j.dst_range},{j.dst,j.dst_off,j.dst_range}};VkWriteDescriptorSet w[3]{};
    for(uint32_t i=0;i<3;i++){w[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w[i].dstSet=set;w[i].dstBinding=i;w[i].descriptorCount=1;w[i].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;w[i].pBufferInfo=&bi[i];}
    vkUpdateDescriptorSets(cfg.device,3,w,0,nullptr);vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);
    for(const auto &p:j.push){uint32_t gx,gy;xbg_desw_groups(p.total,&gx,&gy);vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(XbgDeswPush),&p);vkCmdDispatch(cmd,gx,gy,1);}
}
// The shader's staging writes -> the copies into the images (and the host when DM_GFX_GPU_DESWIZZLE_VERIFY reads the staging after the fence)
void written(VkCommandBuffer cmd){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|(verify_on?VK_ACCESS_HOST_READ_BIT:0);
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|(verify_on?VK_PIPELINE_STAGE_HOST_BIT:0),0,1,&b,0,nullptr,0,nullptr);}
// submit_slots: the slot's queued uploads, in its prologue command buffer after the first barrier and before the image copies
void prologue(Slot &s,VkCommandBuffer cmd){
    if(s.pro_desw.empty())return;vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
    for(const auto &j:s.pro_desw)record(cmd,unsigned(&s-slots),j);written(cmd);s.pro_desw.clear();
}
// An in-pass upload: inside its non-draw command span (Commands ended the open pass and put a full barrier), before the copy
void record_now(VkCommandBuffer cmd,const Slot::ProDesw &j){vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);record(cmd,unsigned(&recording_slot()-slots),j);written(cmd);}
// invalidate_cpu_range: the replay is about to write [address, address+bytes). A queued zero-copy source over it gets a copy of the bytes as they
// are now (what the CPU path read at get_image), so the prologue never reads the newer ones.
void cpu_write(uint64_t address,uint64_t bytes){
    Slot &s=slots[slot_index];if(!s.recording || s.pro_desw.empty() || !bytes)return;
    for(auto &j:s.pro_desw)if(j.zc && address<j.lo+j.src_range && j.lo<address+bytes){const void *g=reinterpret_cast<const void*>(uintptr_t(j.lo));
        Buffer b=s.stream.alloc(size_t(j.src_range));{evguard::EngineRead er(g,size_t(j.src_range));memcpy(b.mapped,g,size_t(j.src_range));}b.flush();j.src=b.buffer;j.src_off=b.offset;j.zc=false;++to_copy;}
}
// A pending write-back of a GPU-written image (cpu_visible) over [a, a+n): a zero-copy source could see it half applied
bool image_writeback_over(uint64_t a,uint64_t n){
    for(const auto &p:pending_image_writebacks){auto f=images.find(p.serial);if(f==images.end() || !f->second->source.mem)continue;const tex_t &x=f->second->source;const uint64_t b=uint64_t(uintptr_t(x.mem));if(a<b+x.L.size && b<a+n)return true;}
    return false;
}
// The CPU path's time (get_image_slow): per window and, for comparable textures, the cumulative rate behind saved_est
void note_cpu(const Image &im,const tex_t *t,size_t bytes,uint64_t ns){++cpu_n;cpu_bytes+=bytes;cpu_ns+=ns;
    if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT && !im.decoded && !(t->d.flags&0x10) && bytes){rate_ns+=double(ns);rate_bytes+=double(bytes);}}
// get_image_slow, whole upload: plan the staging, take the source, de-swizzle the levels the shader cannot take on the CPU into the staging, and
// fill job (dispatches) and copies (the CPU path's regions, staging offsets included); bytes = the CPU path's linear.size(). false: the CPU path
// uploads (stream memory taken by a refused plan is dropped with the slot).
bool upload(Image &im,const tex_t *t,bool pro,Slot::ProDesw &job,Buffer &staging,std::vector<VkBufferImageCopy> &copies,size_t &bytes){
    if(!on())return false;
    if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT || im.decoded || (t->d.flags&0x10) || im.samples!=VK_SAMPLE_COUNT_1_BIT || t->d.samples>1 || !t->mem || t->L.size<min_bytes || t->L.size>(255u<<20)){++skipped[0];return false;}
#ifdef DM_GAME_ETERNAL
    if(im.sparse){++skipped[1];return false;}   // virtual pool: read through the host range (aliases, copies, zero pages) on the CPU
#endif
    int bw=1,bh=1;const int bpb=nvn_fmt_bpb(t->d.format,&bw,&bh);
    if(bpb<=0 || bpb>16 || (bpb&(bpb-1)) || uint32_t(bpb)!=im.bpp){++skipped[2];return false;}
    if(!prepare())return false;
    const uint64_t t0=timing_clock(),addr=uint64_t(uintptr_t(t->mem)),size=t->L.size;
    const VkDeviceSize align=std::max<VkDeviceSize>(16,properties.limits.minStorageBufferOffsetAlignment),limit=properties.limits.maxStorageBufferRange;
    // Source: the guest pool itself when the upload goes in the prologue (cpu_write keeps it right) and no pending write-back covers the storage
    Buffer src{};uint64_t lo=addr,delta=0,range=(size+15)&~uint64_t(15);bool zc_src=false;
    if(pro && mode==1 && zc::enabled>0 && !overlaps_pending(addr,size) && !image_writeback_over(addr,size)){
        const uint64_t l=addr&~uint64_t(align-1),r=((addr+size+15)&~uint64_t(15))-l;
        if(r<=limit && zc::view(l,r,align,src)){zc_src=true;lo=l;delta=addr-l;range=r;}}
    std::vector<XbgDeswLevel> plan;uint64_t shader_bytes=0;
    const uint64_t total=xbg_desw_plan(&t->d,im.width,im.height,im.depth,im.levels,im.layers,im.bpp,bw>1 || bh>1,delta,delta+size,plan,&shader_bytes);
    const uint64_t dst_range=(total+15)&~uint64_t(15);
    if(!total || shader_bytes<min_bytes || dst_range>(256u<<20) || dst_range>limit || range>limit){++skipped[3];return false;}
    if(!zc_src)src=stream_buffer(size_t(range),t->mem,size_t(size),true);
    staging=stream_buffer(size_t(dst_range),nullptr,0,false);uint8_t *mapped=static_cast<uint8_t*>(staging.mapped);bool cpu_level=false;
    job=Slot::ProDesw{};job.src=src.buffer;job.src_off=src.offset;job.src_range=range;job.dst=staging.buffer;job.dst_off=staging.offset;job.dst_range=dst_range;job.lo=lo;job.zc=zc_src;
    copies.clear();
    for(const auto &l:plan){
        if(l.gpu)job.push.push_back(l.push);
        else{need(nvn_deswizzle(&t->d,l.level,l.layer,t->mem,mapped+l.begin,l.pitch)==0,"Texture deswizzle failed");cpu_level=true;++cpu_levels;}
        VkBufferImageCopy c{};c.bufferOffset=staging.offset+l.begin;c.imageSubresource={im.aspects,l.level,l.layer,1};c.imageExtent={l.w,l.h,l.depth};copies.push_back(c);}
    if(cpu_level)staging.flush();
    bytes=size_t(total);++gpu_n;gpu_bytes+=total;++(zc_src?src_zc:src_copy);
    if(verify_left>0){--verify_left;   // DM_GFX_GPU_DESWIZZLE_VERIFY: the CPU result of the shader's levels, compared with the staging after the slot's fence
        auto ref=std::make_shared<std::vector<uint8_t>>(size_t(total));std::vector<XbgDeswLevel> gl;
        for(const auto &l:plan)if(l.gpu){nvn_deswizzle(&t->d,l.level,l.layer,t->mem,ref->data()+l.begin,l.pitch);gl.push_back(l);}
        Buffer st=staging;const uint64_t serial=t->serial;const int fmt=t->d.format,target=t->d.target;const uint32_t w=im.width,h=im.height,d=im.depth,lv=im.levels,ly=im.layers;
        retire_handle([ref,gl,st,serial,fmt,target,w,h,d,lv,ly,zc_src,total]()mutable{st.invalidate();const uint8_t *g=static_cast<const uint8_t*>(st.mapped);long long diff=-1;int dl=-1,dy=-1;
            for(const auto &l:gl)if(memcmp(g+l.begin,ref->data()+l.begin,size_t(l.bytes))){size_t i=0;while(g[l.begin+i]==(*ref)[l.begin+i])++i;diff=(long long)(l.begin+i);dl=int(l.level);dy=int(l.layer);break;}
            ++(diff<0?verified:mismatches);
            xbg_logf("NVN gpu deswizzle verify serial=%llu fmt=%#x %ux%ux%u target=%d levels=%u layers=%u src=%s bytes=%llu gpu_levels=%zu %s first_diff=%lld level=%d layer=%d (ok %llu mismatch %llu)",
                (unsigned long long)serial,fmt,w,h,d,target,lv,ly,zc_src?"zc":"copy",(unsigned long long)total,gl.size(),diff<0?"ok":"MISMATCH",diff,dl,dy,(unsigned long long)verified,(unsigned long long)mismatches);});}
    {static unsigned n=0;if(n++<8)xbg_logf("NVN gpu deswizzle upload serial=%llu fmt=%#x %ux%ux%u target=%d levels=%u layers=%u bytes=%llu shader_bytes=%llu dispatches=%zu src=%s %s",(unsigned long long)t->serial,t->d.format,im.width,im.height,im.depth,t->d.target,im.levels,im.layers,(unsigned long long)total,(unsigned long long)shader_bytes,job.push.size(),zc_src?"zc":"copy",pro?"prologue":"inpass");}
    gpu_ns+=timing_clock()-t0;return true;
}
}
inline Image &get_image(const tex_t *t,bool upload){
    if(read_preflight)return get_image_read(t,upload);
    if(img_fast && t && t->serial && t->magic==MAGIC('T','E','X',0) && !provenance_file){
        if(Image *fi=front_find(t->serial)){Image &im=*fi;
            if(!upload || (im.checked_submission==stats.submissions && (im.uploaded || im.gpu_written))){im.slot_use=slot_serial;return im;}}}
    return get_image_slow(t,upload);
}
Image &get_image_slow(const tex_t *t,bool upload){CPU_SCOPE(Image);
    need(t && t->serial && t->magic==MAGIC('T','E','X',0),"Invalid NVN texture");
    Image *hit=front_find(t->serial);
    auto it=hit?images.end():images.find(t->serial);
    if(!hit){
    if(it==images.end() && t->mem){
        // Reinitialized or copied NVN objects with the same storage/layout share
        // GPU contents. Serial-only caches would incorrectly re-upload stale CPU
        // bytes when the new object aliases an already-rendered attachment.
        Image *alias=nullptr;for_images_overlapping(uint64_t(uintptr_t(t->mem)),1,[&](Image &c){if(!alias && c.source.mem==t->mem && !memcmp(&c.source.d,&t->d,sizeof(t->d)))alias=&c;});
        if(alias){auto candidate=image_owner(alias);if(candidate!=images.end()){it=images.emplace(t->serial,candidate->second).first;image_index_alias();++memo_check_gen;++memo_bump[3];note_created(t->serial);provenance_image("ALIAS",t,*it->second);}}
    }
    if(it==images.end()){
        need(t->d.samples<=1 || t->d.samples==2 || t->d.samples==4 || t->d.samples==8,"Unsupported texture sample count");
        need(t->d.target==0 || t->d.target==1 || t->d.target==2 || t->d.target==3 || t->d.target==4 || t->d.target==5 || t->d.target==6 || t->d.target==7 || t->d.target==8 || t->d.target==9,"Unsupported texture target (1D/3D/buffer handled separately)");
        auto p=std::make_shared<Image>();p->source=*t;p->provenance_epoch=provenance.epoch((t->mem && t->off>=0 && uint64_t(t->off)<=uint64_t(t->mem)?uint64_t(t->mem)-uint64_t(t->off):0));p->width=t->d.width;p->height=(t->d.target==0 || t->d.target==3)?1:t->d.height;p->depth=t->d.target==2?t->d.depth:1;p->levels=t->d.levels;p->layers=t->L.layers;p->aspects=aspect(t->d.format);p->samples=VkSampleCountFlagBits(std::max(1,t->d.samples));
        need(p->width && p->height && p->levels && p->levels<=16 && p->layers,"Invalid texture dimensions");
        // 设备不能线性过滤 R16G16_UNORM（Mali-G925 实测：optimalTilingFeatures 缺 FILTER_LINEAR）时，BC4/BC5 解码成 8 位通道，
        // 否则带线性过滤的采样器会拿不到可过滤格式。 | When the device cannot linearly filter R16G16_UNORM (Mali-G925: no FILTER_LINEAR),
        // BC4/BC5 decode to 8-bit channels so linear-filtered samplers stay valid.
        {static int bc8=-1;if(bc8<0){VkFormatProperties q;vkGetPhysicalDeviceFormatProperties(cfg.physical,VK_FORMAT_R16G16_UNORM,&q);bc8=!(q.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);if(bc8)xbg_logf("NVN caps bc 8bit: R16G16_UNORM optimalFeatures=%#x lacks SAMPLED_IMAGE_FILTER_LINEAR",q.optimalTilingFeatures);}if(bc8)xbg_bc_8bit_channels=1;}
        xbg_bc_format info;p->decoded=xbg_bc_format_info(t->d.format,&info)==0;
        if(p->decoded && native_bc && p->samples==VK_SAMPLE_COUNT_1_BIT){const VkFormatFeatureFlags need_bc=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
            VkFormatProperties np;vkGetPhysicalDeviceFormatProperties(cfg.physical,format(t->d.format),&np);if((np.optimalTilingFeatures&need_bc)==need_bc)p->decoded=false;}
        if(xbg_bc_format_info(t->d.format,&info)==0)++(p->decoded?decoded_bc_images:native_bc_images);
        if(p->decoded){p->bpp=info.bytes_per_pixel;p->fmt=decoded_format(info.pixels);need(p->samples==VK_SAMPLE_COUNT_1_BIT,"BC texture cannot be multisampled");}
        else {p->fmt=format(t->d.format);p->bpp=t->L.bpb;if(t->d.format==0x32 && depth16_as_d24)p->fmt=VK_FORMAT_X8_D24_UNORM_PACK32;}
        VkFormatProperties fp;vkGetPhysicalDeviceFormatProperties(cfg.physical,p->fmt,&fp);
        VkImageUsageFlags usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)usage|=VK_IMAGE_USAGE_SAMPLED_BIT;
        if((t->d.flags&0x4) && (fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) && (p->samples==VK_SAMPLE_COUNT_1_BIT || cfg.enabled_core.shaderStorageImageMultisample))usage|=VK_IMAGE_USAGE_STORAGE_BIT;
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)usage|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)usage|=VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ci.imageType=t->d.target==2?VK_IMAGE_TYPE_3D:t->d.target==0||t->d.target==3?VK_IMAGE_TYPE_1D:VK_IMAGE_TYPE_2D;ci.format=p->fmt;ci.extent={p->width,p->height,p->depth};ci.mipLevels=p->levels;ci.arrayLayers=p->layers;ci.samples=p->samples;ci.tiling=VK_IMAGE_TILING_OPTIMAL;ci.usage=usage;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
        p->usage=usage;if(p->aspects==VK_IMAGE_ASPECT_COLOR_BIT && !no_mutable_images)ci.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;p->mutable_format=(ci.flags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)!=0;
        if(t->d.target==8 || t->d.target==9)ci.flags|=VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        VkImageFormatProperties supported;VK(vkGetPhysicalDeviceImageFormatProperties(cfg.physical,ci.format,ci.imageType,ci.tiling,ci.usage,ci.flags,&supported));need(supported.sampleCounts&p->samples,"Texture sample count unsupported for actual format/usage");need(p->samples==VK_SAMPLE_COUNT_1_BIT || p->levels==1,"Multisample textures cannot have mipmaps");
        VK(vkCreateImage(cfg.device,&ci,nullptr,&p->image));p->create=ci;VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,p->image,&r);
        p->mem_bytes=int64_t(r.size);image_bytes_live+=p->mem_bytes;if(xbg_bc_format_info(t->d.format,&info)==0){p->bc_bytes=p->mem_bytes;p->bc_data=int64_t(t->L.size);bc_image_bytes_live+=p->bc_bytes;bc_data_bytes_live+=p->bc_data;}
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);VK(vkAllocateMemory(cfg.device,&ai,nullptr,&p->memory));VK(vkBindImageMemory(cfg.device,p->image,p->memory,0));
        it=images.emplace(t->serial,std::move(p)).first;image_index_add(t->serial,it->second.get());++memo_check_gen;++memo_bump[4];note_created(t->serial);provenance_image("CREATE",t,*it->second);
    }
    hit=it->second.get();front_put(t->serial,hit);}
    Image &im=*hit;
    // NVN CPU-coherent pools may be written without FlushMappedRange. Detect
    // such writes once per submit; command CPU writes also invalidate below.
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] a texture in a virtual pool changes when a mapping in its range changes or the CPU writes a physical page behind it
    // (the virtual range itself is never written by the CPU): the page table answers, the hash confirms (nxnative's nvn_sparse_since)
    if(upload && im.uploaded && !im.gpu_written && im.sparse && im.checked_submission!=stats.submissions){
        im.checked_submission=stats.submissions;
        if(nvn_sparse_since(t->mem,t->L.size,im.sparse_gen,im.sparse_stamp)){
            const uint64_t gen=nvn_sparse_gen();nvn_sparse_protect(t->mem,t->L.size);const uint64_t stamp=nvn_dirty_now();nvn_sparse_refresh(t->mem,t->L.size);++tex_dirty_checks;
            hash_site=1;const uint64_t hash=hash_memory(t->mem,t->L.size);hash_site=0;
            if(hash!=im.cpu_hash){im.uploaded=false;im.stable_checks=0;++tex_dirty_changed;}else{im.sparse_gen=gen;im.sparse_stamp=stamp;}}
    }
    else
#endif
    if(upload && im.uploaded && !im.gpu_written && im.checked_submission!=stats.submissions){
        if(im.dirty_stamp && !ab_off("texdirty")){   // tracked: hash only after a guest write to its pages since the stamp
            uint64_t now=nvn_dirty_now();
            if(now!=im.dirty_seen && nvn_dirty_since(t->mem,t->L.size,im.dirty_stamp)){
                // DM_GFX_VT_ATOMIC=1: hold the texel-write lock over protect + stamp + read, so no WriteTexels is half done
                // while we snapshot (torn VT page) and no page is skipped by protect as BUSY and then written unseen.
                struct TexelGuard{bool on;TexelGuard():on(nvn_texel_sync_on && nvn_texel_lock && nvn_texel_unlock && nvn_texel_sync_on()){if(on)nvn_texel_lock();}~TexelGuard(){if(on)nvn_texel_unlock();}} texel_guard;
                const uint64_t ck0=timing_clock();nvn_dirty_protect(t->mem,t->L.size);uint64_t stamp=nvn_dirty_now();++tex_dirty_checks;   // protect and stamp before reading
                struct UplCheck{uint64_t t0;~UplCheck(){upl_check_ns+=timing_clock()-t0;++upl_check_n;}} upl_check{ck0};
                bool part_ok=false;if(partial_eligible(im,t)){const uint64_t pt0=timing_clock();part_ok=partial_upload(im,t,im.dirty_stamp,stamp);const uint64_t dt=timing_clock()-pt0;upl_part_ns+=dt;upl_check.t0+=dt;}
                if(part_ok){im.dirty_stamp=stamp;}
                else if((big_hash_note(im,t,"tracked"),hash_site=1,hash_memory(t->mem,t->L.size))!=im.cpu_hash){im.uploaded=false;im.stable_checks=0;++tex_dirty_changed;}else im.dirty_stamp=stamp;
                now=stamp;}
            im.dirty_seen=now;}
        // Textures unchanged for 4 checks are re-verified every 16th submission (staggered). With tex_dirty the 4th unchanged
        // check write-protects a tracked texture instead (protect and stamp before the hash), and the tracker answers from then
        // on: protecting at upload faulted ~40k times per level load on the Redmi, as the loader went on writing those pages.
        else if(ETERNAL_TEX_STORAGE_OK(t) && (im.stable_checks<4 || ((stats.submissions+t->serial)&15)==0)){
            const bool track=tex_dirty && im.stable_checks==3 && !ab_off("texdirty") && nvn_dirty_tracked && nvn_dirty_protect && nvn_dirty_now && nvn_dirty_since && nvn_dirty_tracked(t->mem,t->L.size);
            uint64_t stamp=0;if(track){nvn_dirty_protect(t->mem,t->L.size);stamp=nvn_dirty_now();}
            big_hash_note(im,t,"untracked");hash_site=1;uint64_t hash=hash_memory(t->mem,t->L.size);hash_site=0;if(hash!=im.cpu_hash){im.uploaded=false;im.stable_checks=0;}else{++im.stable_checks;if(track){im.dirty_stamp=im.dirty_seen=stamp;++tex_dirty_tracked;}}}
        im.checked_submission=stats.submissions;}
    // Diagnostic: CPU writes into textures whose contents the GPU produced (copies) are invisible to us.
    if(upload && im.gpu_written && im.decoded && t->mem && ((stats.submissions+t->serial)&63)==0 && im.checked_submission!=stats.submissions){im.checked_submission=stats.submissions;uint64_t hash=hash_memory(t->mem,t->L.size);if(im.cpu_hash && hash!=im.cpu_hash){static unsigned n=0;if(n++<40)xbg_logf("NVN CPUGPU texture changed by CPU after GPU write serial=%llu fmt=%#x %ux%u layers=%u levels=%u target=%d",(unsigned long long)t->serial,t->d.format,im.width,im.height,im.layers,im.levels,t->d.target);}im.cpu_hash=hash;}
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] safety net: virtual (sparse) pools now have host storage (nvnMemoryPoolMapVirtual aliases physical pages into it,
    // unmapped pages read zero), so this only catches a texture beyond a virtual pool's host range (hle_nvn.c vpool_host gives it
    // no storage) or another storage-less texture. It stays empty (logged) instead of aborting the upload.
    if(upload && !im.uploaded && !im.gpu_written && !(t->mem && t->pool && t->off>=0 && uint64_t(t->off)<=t->pool->size && t->L.size<=t->pool->size-uint64_t(t->off))){
        static unsigned n=0;if(n++<32)xbg_logf("NVN texture serial=%llu %ux%u fmt=%#x storage outside its pool (off=%lld size=%llu pool=%llu): left empty",(unsigned long long)t->serial,t->d.width,t->d.height,t->d.format,(long long)t->off,(unsigned long long)t->L.size,(unsigned long long)(t->pool?t->pool->size:0));
        im.uploaded=true;
    }
#endif
    if(upload && !im.uploaded && !im.gpu_written){
        const uint64_t up_t0=timing_clock();const bool reupload=im.cpu_hash!=0;
#ifdef DM_GAME_ETERNAL
        if(t->d.format>=0x79 && t->d.format<=0x86 && t->mem){static unsigned na=0;if(na++<24){const uint8_t *q=static_cast<const uint8_t*>(t->mem);char hx[100];int h=0;for(int i=0;i<32;i++)h+=snprintf(hx+h,sizeof hx-h,"%02x",q[i]);
            bool zero=true;for(uint64_t i=0;i<t->L.size && zero;i++)zero=q[i]==0;xbg_logf("NVN astc upload serial=%llu fmt=%#x %ux%ux%u levels=%u size=%llu allzero=%d bytes=%s",(unsigned long long)t->serial,t->d.format,t->d.width,t->d.height,t->d.depth,t->d.levels,(unsigned long long)t->L.size,int(zero),hx);}}
#endif
        im.dirty_stamp=0;   // a new upload starts on the hash checks again
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] virtual pool: protect the physical pages behind it and take the stamps before reading, then bring the copied
        // (not aliased) pages up to date; the read below goes through the host range (aliases, copies, zero for unmapped pages)
        im.sparse=t->mem && nvn_sparse_at && nvn_sparse_gen && nvn_sparse_since && nvn_sparse_protect && nvn_sparse_refresh && nvn_dirty_now && nvn_sparse_at(t->mem);
        if(im.sparse){im.sparse_gen=nvn_sparse_gen();nvn_sparse_protect(t->mem,t->L.size);im.sparse_stamp=nvn_dirty_now();nvn_sparse_refresh(t->mem,t->L.size);
            static unsigned ns=0;if(ns++<16)xbg_logf("NVN sparse texture upload serial=%llu %ux%u fmt=%#x off=%lld size=%llu gen=%llu",(unsigned long long)t->serial,t->d.width,t->d.height,t->d.format,(long long)t->off,(unsigned long long)t->L.size,(unsigned long long)im.sparse_gen);}
#endif
        need(im.samples==VK_SAMPLE_COUNT_1_BIT,"Cannot upload uninitialized multisample image from CPU storage");
        need(t->mem && t->pool && t->off>=0 && uint64_t(t->off)<=t->pool->size && t->L.size<=t->pool->size-uint64_t(t->off),"Texture storage outside memory pool");
        if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT)xbg_logf("NVN depth initial upload serial=%llu format=%#x vkFormat=%u target=%d extent=%ux%ux%u levels=%u layers=%u source=%p bytes=%llu",(unsigned long long)t->serial,t->d.format,unsigned(im.fmt),t->d.target,im.width,im.height,im.depth,im.levels,im.layers,t->mem,(unsigned long long)t->L.size);
        std::vector<uint8_t> linear;std::vector<VkBufferImageCopy> copies;
        // [ETERNAL] gpudesw: the shader de-swizzles into the staging (the layout and regions of the loop below); false leaves the upload to the CPU loop
        const bool pro=upload_prologue && im.slot_use!=slot_serial && !ab_off("uppro");Buffer staging{};size_t staged=0;Slot::ProDesw desw;
        const bool gpu_desw=gpudesw::upload(im,t,pro,desw,staging,copies,staged);const uint64_t cpu_t0=timing_clock();
        if(!gpu_desw){
        for(uint32_t layer=0;layer<im.layers;layer++)for(uint32_t level=0;level<im.levels;level++){
            uint32_t w=std::max(1u,im.width>>level),h=std::max(1u,im.height>>level),depth=std::max(1u,im.depth>>level);
            if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT){
                size_t bytes=size_t(w)*h*depth*im.bpp;need(bytes<=256ull*1024*1024,"Packed depth image too large");std::vector<uint8_t> packed(bytes);
                if(t->d.flags&0x10){need(!layer && !level && depth==1,"Linear depth mip/layer/volume layout unsupported");size_t row=t->d.stride?t->d.stride:(size_t(w)*im.bpp+31)&~size_t(31);need(row>=size_t(w)*im.bpp && row*h<=t->L.size,"Linear depth storage extent invalid");for(uint32_t y=0;y<h;y++)memcpy(packed.data()+size_t(y)*w*im.bpp,t->mem+y*row,size_t(w)*im.bpp);}
                else need(nvn_deswizzle(&t->d,level,layer,t->mem,packed.data(),size_t(w)*im.bpp)==0,"Depth image deswizzle failed");
                VkBufferImageCopy region{};region.imageSubresource={0,level,layer,1};region.imageExtent={w,h,depth};
                append_depth_planes(linear,copies,t->d.format,w,h,depth,packed.data(),packed.size(),0,0,region);continue;
            }
            size_t begin=(linear.size()+15)&~size_t(15);
            int cbw=1,cbh=1;bool native_blocks=!im.decoded && nvn_fmt_bpb(t->d.format,&cbw,&cbh) && (cbw>1 || cbh>1);
            if(native_blocks){ // ASTC etc.: copy whole blocks, rows of blocks
                uint32_t bx=(w+cbw-1)/cbw,by=(h+cbh-1)/cbh;linear.resize(begin+size_t(bx)*by*depth*im.bpp);
                need(nvn_deswizzle(&t->d,level,layer,t->mem,linear.data()+begin,size_t(bx)*im.bpp)==0,"Compressed texture deswizzle failed");
                VkBufferImageCopy c{};c.bufferOffset=begin;c.imageSubresource={im.aspects,level,layer,1};c.imageExtent={w,h,depth};copies.push_back(c);continue;}
            linear.resize(begin+size_t(w)*h*depth*im.bpp);
            if(im.decoded){
                int bw,bh,block_bytes=nvn_fmt_bpb(t->d.format,&bw,&bh);uint32_t blocks_x=(w+bw-1)/bw,blocks_y=(h+bh-1)/bh;
                std::vector<uint8_t> blocks(size_t(blocks_x)*blocks_y*depth*block_bytes);
                need(nvn_deswizzle(&t->d,level,layer,t->mem,blocks.data(),size_t(blocks_x)*block_bytes)==0,"BC image deswizzle failed");
                need(xbg_decode_bc_linear(t->d.format,w,h,depth,blocks.data(),blocks.size(),0,0,linear.data()+begin,size_t(w)*h*depth*im.bpp)==0,"BC image decode failed");
            }else if(t->d.flags&0x10){need(!layer && !level && depth==1,"Linear mip/layer/volume texture not implemented");size_t pitch=t->d.stride?t->d.stride:(w*im.bpp+31)&~size_t(31);for(uint32_t y=0;y<h;y++)memcpy(linear.data()+begin+y*w*im.bpp,t->mem+y*pitch,w*im.bpp);}
            else need(nvn_deswizzle(&t->d,level,layer,t->mem,linear.data()+begin,size_t(w)*im.bpp)==0,"Texture deswizzle failed");
            VkBufferImageCopy c{};c.bufferOffset=begin;c.imageSubresource={im.aspects,level,layer,1};c.imageExtent={w,h,depth};copies.push_back(c);
        }
        staging=stream_buffer(linear.size(),linear.data(),linear.size(),false);for(auto &copy:copies)copy.bufferOffset+=staging.offset;
        staged=linear.size();gpudesw::note_cpu(im,t,staged,timing_clock()-cpu_t0);}   // [ETERNAL] gpudesw: CPU path time
        // gfx-upload-prologue：这次提交里还没有命令用过这张图，它的新内容可以排在整个提交之前，前面没有读到旧内容的命令。
        // gfx-upload-prologue: no command of this submission used this image yet, so its new contents can go ahead of the whole
        // submission; no earlier command read the old contents.
        if(pro){Slot &s=recording_slot();if(gpu_desw)s.pro_desw.push_back(std::move(desw));   // [ETERNAL] gpudesw: its dispatches run ahead of the prologue's copies
            s.pro_images.push_back({im.image,im.layout,im.aspects,im.levels,im.layers,staging.buffer,copies});im.layout=VK_IMAGE_LAYOUT_GENERAL;++uploads_prologue;}
        else{++uploads_inpass;if(open_pass.cmd)++uploads_broke_pass;
            Commands c;if(gpu_desw)gpudesw::record_now(c.command,desw);   // [ETERNAL] gpudesw: dispatch + compute -> transfer barrier ahead of the copy
            im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdCopyBufferToImage(c.command,staging.buffer,im.image,im.layout,copies.size(),copies.data());im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();}
        im.uploaded=true;provenance_write(im,__LINE__);hash_site=3;im.cpu_hash=hash_memory(t->mem,t->L.size);hash_site=0;im.checked_submission=stats.submissions;
        if(partial_eligible(im,t) && !ab_off("texdirty")){nvn_dirty_protect(t->mem,t->L.size);im.dirty_stamp=im.dirty_seen=nvn_dirty_now();im.stable_checks=4;}
        if(reupload)++hud::reuploads;else ++hud::uploads;hud::upload_bytes+=staged;hud::upload_ns+=timing_clock()-up_t0;upl_full_ns+=timing_clock()-up_t0;upl_full_bytes+=staged;++upl_full_n;
    }
    provenance_image(upload?"GET_UPLOAD":"GET",t,im);im.slot_use=slot_serial;return im;
}
// read_preflight: main's order (cc91eb1). Copy the descriptor, resolve CPU reads of its storage, then look the image up.
Image &get_image_read(const tex_t *t,bool upload){
    need(t && t->serial && t->magic==MAGIC('T','E','X',0),"Invalid NVN texture");
    need(!t->mem || xbg_wb_range_valid(uint64_t(uintptr_t(t->mem)),t->L.size),"Texture CPU read range overflow or empty");
    bool read=upload || images.find(t->serial)==images.end();
    return xbg_image_after_cpu_access(*t,read,
        [](uint64_t address,uint64_t bytes){cpu_access(address,bytes,9);},
        [upload](const tex_t &stable)->Image &{return get_image_slow(&stable,upload);});
}
// storage: [ETERNAL] a zero storage image for a storage binding whose handle (read from a game uniform buffer) names nothing.
const RegisteredTexture &null_texture(const xbg_shader_binding &b,bool storage=false){
    // Original host evidence: main+0x1746820 explicitly binds descriptor 0xFFFFF
    // for unused slots; descriptor 0 is the game's null handle. Only those
    // defined null cases receive zero resources. Missing in-pool IDs still fail.
    need(storage || (b.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER),"Null writable image descriptor needs robustness2 nullDescriptor support");
    need(!storage || b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,"Null storage resource must be a storage image");
    uint32_t key=(b.flags&0xffffff00u)|uint32_t(storage);auto it=null_textures.find(key);if(it!=null_textures.end())return it->second;
    unsigned dim=(b.flags&(1u<<31))?(b.flags>>8)&7:1;bool array=b.flags&(1u<<12);unsigned scalar=(b.flags>>16)&3;
    need(!(b.flags&(1u<<13)),"Null multisample texture descriptor unsupported");
    RegisteredTexture r;tex_t &t=r.texture;t.magic=MAGIC('T','E','X',0);t.serial=nvn_new_serial();t.d.width=t.d.height=t.d.depth=t.d.levels=1;
    t.d.format=b.flags&(1u<<14)?0x34:scalar==1?0x2f:scalar==2?0x30:dim==5?0x2e:0x25;
    t.d.target=dim==0?(array?3:0):dim==1?(array?4:1):dim==2?2:dim==3?(array?9:8):dim==5?10:-1;need(t.d.target>=0,"Unknown null texture dimension");
    if(storage)t.d.flags|=0x4;   // NVN TEXTURE_FLAGS_IMAGE: storage usage (get_image_slow)
    nvn_tex_layout(&t.d,&t.L);
    if(dim==5){static uint8_t zero[65536]{};t.mem=zero;t.L.size=sizeof(zero);}
    else{Image &im=get_image(&t,false);Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageSubresourceRange range{im.aspects,0,1,0,im.layers};if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT){VkClearColorValue zero{};{static const float fill=[]{const char *e=getenv("DM_GFX_NULL_FILL");return e?float(atof(e)):0.f;}();if(fill!=0.f && !storage && scalar==0){for(float &v:zero.float32)v=fill;}}   /* [ETERNAL] DM_GFX_NULL_FILL=<f>: null sampled textures read f (diagnosis) */vkCmdClearColorImage(c.command,im.image,im.layout,&zero,1,&range);}else{VkClearDepthStencilValue zero{};vkCmdClearDepthStencilImage(c.command,im.image,im.layout,&zero,1,&range);}im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();im.gpu_written=true,provenance_write(im,__LINE__);}
    xbg_logf("NVN defined null %s resource: dim=%u array=%d scalar=%u",storage?"storage":"sampled",dim,array,scalar);return null_textures.emplace(key,r).first->second;
}
// [ETERNAL] A view's type must match the SPIR-V image Dim (VUID-vkCmdDrawIndexed-viewType-07752: VVL saw 2D views on Dim3D
// samplers of an executed draw). Binding flags carry the reflected shape (bit31, dim bits 8..10, 2 = 3D). For 3D vs not-3D:
// a 3D image whose registered view names another target gets a 3D view (force_target 2); any other mismatch binds the defined
// null of the shader's shape instead of a view of the wrong type, logged per shader / binding / serial (DM_GFX_DIM_FIX=0: off,
// the old views; other shape mismatches, e.g. 2D vs 2D array, are only counted).
uint64_t dim_mismatches=0,dim_other=0;
const RegisteredTexture *dim_check(const xbg_shader_binding &b,const RegisteredTexture *record,const char *shader,int id,int &force_target){
    static const int on=[]{const char *e=getenv("DM_GFX_DIM_FIX");const int v=e?atoi(e):1;if(!v)xbg_logf("NVN DM_GFX_DIM_FIX=0 (views keep the registered target)");return v;}();
    if(!on || !(b.flags&(1u<<31)))return record;
    const unsigned dim=(b.flags>>8)&7;if(dim==5)return record;
    const tex_t &t=record->texture;const int target=record->has_view && record->view.set_target?record->view.target:t.d.target;
    const bool want3=dim==2,is3=target==2;
    if(want3==is3){if(dim!=2){const bool cube=target==8||target==9;if((dim==3)!=cube){++dim_other;static unsigned n=0;if(n++<16)xbg_logf("NVN dim mismatch (kept) shader=%s binding=%u dim=%u array=%d id=%d serial=%llu target=%d",shader,b.binding,dim,int((b.flags>>12)&1),id,(unsigned long long)t.serial,target);}}return record;}
    ++dim_mismatches;const bool fix3=want3 && t.d.target==2;
    {static std::set<std::tuple<std::string,uint32_t,uint64_t>> seen;if(seen.size()<256 && seen.insert({shader,b.binding,t.serial}).second)
        xbg_logf("NVN dim mismatch shader=%s binding=%u dim=%u id=%d serial=%llu target=%d view_target=%d depth=%d fmt=%#x -> %s (total %llu)",shader,b.binding,dim,id,(unsigned long long)t.serial,t.d.target,record->has_view && record->view.set_target?record->view.target:-1,t.d.depth,t.d.format,fix3?"3D view":"null",(unsigned long long)dim_mismatches);}
    if(fix3){force_target=2;return record;}
    return &null_texture(b,b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);
}

/* SHA-256 over the original NVN 0x880-byte control segment. */
std::string control_key(const void *data){char key[17];need(xbg_shader_control_key(data,key)==0,"Missing shader control segment");return key;}
struct Shader {std::string key;uint32_t stage;VkShaderModule module{},module_np{};   // [ETERNAL gpu-ports] module_np: vertex stage without the gl_PointSize store (DM_GFX_NO_PSIZE)
    std::vector<xbg_shader_binding> bindings;std::vector<uint32_t> inputs,input_classes;std::vector<uint8_t> c1;
    std::set<uint32_t> storage_writes; // Vulkan bindings of storage buffers the SPIR-V may write
    std::vector<std::pair<uint32_t,uint32_t>> image_formats; // [ETERNAL] set-0 storage images: binding -> SPIR-V ImageFormat of the final module (spirv_storage_formats)
    bool discards=true; // fragment shader may kill/demote (conservative default)
    XbgRasterFacts raster; // position input (vertex), declared outputs and SampleMask (fragment): first_draw_covers
    Buffer c1_buffer{};bool c1_ready=false;
    int gs_gate_slot=-1;uint32_t gs_gate_offset=0,gs_gate_value=0; // [perf3] pass-through GS: uniform slot / byte / value of its switch (xbg_spirv_gs_passthru_gate)
    uint32_t pool_mask=0; // [ETERNAL] set-1 bindless pool arrays it reads (bindless::TEX2D/TEX3D/SAMP bits); stripped from bindings
    std::shared_ptr<const XbgPoolIdxProgram> pool_index; // [ETERNAL] how its pool indices are computed (bindless::analyze; null: none / not analysable)
    uint32_t image_format(uint32_t binding) const {for(auto &f:image_formats)if(f.first==binding)return f.second;return 0;}
    ~Shader(){if(module)vkDestroyShaderModule(cfg.device,module,nullptr);if(module_np)vkDestroyShaderModule(cfg.device,module_np,nullptr);}};
// Storage buffers written by a shader. Pointers rooted at a storage-buffer
// variable that reach OpStore/OpCopyMemory/atomics, function calls, phis or
// selects mark that binding written; anything unprovable marks all written.
// Bytes of each uniform block a shader can actually read (iOS c1/cbuf packing idea): Ryujinx declares
// constant buffers as struct{vec4 data[4096];}. When every access uses a constant element index, only
// (max index + 1) * 16 bytes need copying per draw; any other use keeps the full block.
// [ETERNAL] DM_GFX_SNAP_FAST: operand words that are literals, not ids (capability, ExtInst number, constant value, ...). A literal that
// happens to equal a uniform variable's id (25, 32, 13, 12, 17 ... are small ids) made the block count as fully used.
static bool spirv_literal_operand(uint32_t op,uint32_t k){
    switch(op){
    case 17:case 14:case 10:case 11:case 4:case 7:return true;   // Capability, MemoryModel, Extension, ExtInstImport, SourceExtension, String
    case 3:return k!=3;                    // Source: language, version, [file id], text
    case 16:case 43:case 50:return k>=(op==16?2u:3u);   // ExecutionMode modes; Constant / SpecConstant value words
    case 12:return k==4;                   // ExtInst instruction number
    case 21:case 22:return k>=2;           // TypeInt / TypeFloat width, signedness
    case 23:case 24:return k==3;           // TypeVector / TypeMatrix count
    case 25:return k>=3;                   // TypeImage dim, depth, arrayed, ms, sampled, format, access
    case 32:return k==2;                   // TypePointer storage class
    case 54:return k==3;                   // Function control
    case 247:return k==2;                  // SelectionMerge control
    case 246:return k>=3;                  // LoopMerge control, loop parameters
    case 81:return k>=4;                   // CompositeExtract indexes
    case 79:case 82:return k>=5;           // VectorShuffle components, CompositeInsert indexes
    case 8:return k>=2;                    // Line
    default:return false;}
}
std::map<uint32_t,uint32_t> spirv_uniform_extent(const std::vector<uint32_t> &w){
    const bool lit_fix=snap_fast_on();
    std::map<uint32_t,uint32_t> binding,constant,stride,member_type,var_type,result;std::set<uint32_t> uniform_vars,full;std::map<uint32_t,uint32_t> max_index;
    std::map<uint32_t,uint32_t> pointer_pointee,struct_member0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;if(!n||i+n>w.size())return {};
        switch(op){
        case 71:if(n>=4 && w[i+2]==33)binding[w[i+1]]=w[i+3];if(n>=4 && w[i+2]==6)stride[w[i+1]]=w[i+3];break; // Binding / ArrayStride
        case 43:if(n>=4)constant[w[i+2]]=w[i+3];break; // OpConstant (32-bit)
        case 30:if(n>=3)struct_member0[w[i+1]]=w[i+2];break; // OpTypeStruct member 0
        case 32:if(n>=4)pointer_pointee[w[i+1]]=w[i+3];break;
        case 59:if(n>=4 && w[i+3]==2){uniform_vars.insert(w[i+2]);var_type[w[i+2]]=w[i+1];}break; // OpVariable Uniform
        default:break;
        }
        i+=n;
    }
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;
        if(op==59){i+=n;continue;}
        if(op==5||op==6||op==15||op==71||op==72||op==332||op==5632){i+=n;continue;} // names/entry-point interface/decorations reference without reading
        for(uint32_t k=1;k<n;k++){if(lit_fix && spirv_literal_operand(op,k))continue;uint32_t id=w[i+k];if(!uniform_vars.count(id))continue;
            bool ok=(op==65||op==66) && k==3 && n>=6;
            if(ok){auto c=constant.find(w[i+5]);auto m=constant.find(w[i+4]);if(c==constant.end()||m==constant.end()||m->second!=0)ok=false;else max_index[id]=std::max(max_index[id],c->second);}
            if(!ok)full.insert(id);}
        i+=n;
    }
    for(uint32_t v:uniform_vars){auto b=binding.find(v);if(b==binding.end()||full.count(v))continue;
        auto pt=pointer_pointee.find(var_type[v]);if(pt==pointer_pointee.end())continue;auto m0=struct_member0.find(pt->second);if(m0==struct_member0.end())continue;
        auto st=stride.find(m0->second);if(st==stride.end()||st->second!=16)continue;
        auto mi=max_index.find(v);result[b->second]=mi==max_index.end()?16:(mi->second+1)*16;}
    return result;
}
// [ETERNAL] Set-0 storage image bindings -> declared SPIR-V ImageFormat (OpTypeImage word 8; 0 = Unknown), read from the final
// module: the XGS binding flags carry shape and scalar kind only, and the host chose R32 by scalar + 4-byte texel for every typed
// integer image (VVL Undefined-Value-StorageImage-FormatMismatch-ImageView: PS 760d24bb binding 88 R8ui got an R32_UINT view).
std::vector<std::pair<uint32_t,uint32_t>> spirv_storage_formats(const std::vector<uint32_t> &w){
    std::unordered_map<uint32_t,uint32_t> binding,set,ptr,elem,image,vars;std::vector<std::pair<uint32_t,uint32_t>> out;
    for(size_t i=5;i<w.size();){const uint32_t n=w[i]>>16,op=w[i]&0xffff;if(!n || i+n>w.size())break;
        if(op==71 && n>=4){if(w[i+2]==33)binding[w[i+1]]=w[i+3];else if(w[i+2]==34)set[w[i+1]]=w[i+3];}
        else if(op==32 && n>=4)ptr[w[i+1]]=w[i+3];
        else if((op==28 || op==29) && n>=3)elem[w[i+1]]=w[i+2];
        else if(op==25 && n>=9 && w[i+7]==2)image[w[i+1]]=w[i+8];   // Sampled 2: storage image
        else if(op==59 && n>=4 && w[i+3]==0)vars[w[i+2]]=w[i+1];      // UniformConstant variable -> pointer type
        i+=n;}
    for(auto &v:vars){auto p=ptr.find(v.second);if(p==ptr.end())continue;uint32_t t=p->second;for(int k=0;k<4;k++){auto e=elem.find(t);if(e==elem.end())break;t=e->second;}
        auto im=image.find(t);auto b=binding.find(v.first);auto st=set.find(v.first);if(im==image.end() || b==binding.end() || (st!=set.end() && st->second!=0))continue;
        out.push_back({b->second,im->second});}
    return out;
}
// SPIR-V ImageFormat -> Vulkan format (VK_FORMAT_UNDEFINED: Unknown / not mapped) and its bytes per texel
VkFormat spirv_image_format(uint32_t f){
    static const VkFormat t[42]={VK_FORMAT_UNDEFINED,VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R16G16B16A16_SFLOAT,VK_FORMAT_R32_SFLOAT,VK_FORMAT_R8G8B8A8_UNORM,VK_FORMAT_R8G8B8A8_SNORM,
        VK_FORMAT_R32G32_SFLOAT,VK_FORMAT_R16G16_SFLOAT,VK_FORMAT_B10G11R11_UFLOAT_PACK32,VK_FORMAT_R16_SFLOAT,VK_FORMAT_R16G16B16A16_UNORM,VK_FORMAT_A2B10G10R10_UNORM_PACK32,
        VK_FORMAT_R16G16_UNORM,VK_FORMAT_R8G8_UNORM,VK_FORMAT_R16_UNORM,VK_FORMAT_R8_UNORM,VK_FORMAT_R16G16B16A16_SNORM,VK_FORMAT_R16G16_SNORM,VK_FORMAT_R8G8_SNORM,
        VK_FORMAT_R16_SNORM,VK_FORMAT_R8_SNORM,VK_FORMAT_R32G32B32A32_SINT,VK_FORMAT_R16G16B16A16_SINT,VK_FORMAT_R8G8B8A8_SINT,VK_FORMAT_R32_SINT,VK_FORMAT_R32G32_SINT,
        VK_FORMAT_R16G16_SINT,VK_FORMAT_R8G8_SINT,VK_FORMAT_R16_SINT,VK_FORMAT_R8_SINT,VK_FORMAT_R32G32B32A32_UINT,VK_FORMAT_R16G16B16A16_UINT,VK_FORMAT_R8G8B8A8_UINT,
        VK_FORMAT_R32_UINT,VK_FORMAT_A2B10G10R10_UINT_PACK32,VK_FORMAT_R32G32_UINT,VK_FORMAT_R16G16_UINT,VK_FORMAT_R8G8_UINT,VK_FORMAT_R16_UINT,VK_FORMAT_R8_UINT,VK_FORMAT_R64_UINT,VK_FORMAT_R64_SINT};
    return f<42?t[f]:VK_FORMAT_UNDEFINED;
}
unsigned spirv_image_format_bytes(uint32_t f){
    static const uint8_t t[42]={0,16,8,4,4,4,8,4,4,2,8,4,4,2,2,1,8,4,2,2,1,16,8,4,4,8,4,2,2,1,16,8,4,4,4,8,4,2,2,1,8,8};
    return f<42?t[f]:0;
}
std::set<uint32_t> spirv_storage_writes(const std::vector<uint32_t> &w,bool &unknown){
    std::map<uint32_t,uint32_t> binding,storage_class,root;std::set<uint32_t> written_vars;unknown=false;
    std::set<uint32_t> buffer_block_types;std::map<uint32_t,uint32_t> pointer_pointee;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;if(!n||i+n>w.size()){unknown=true;break;}
        auto mark=[&](uint32_t ptr){auto r=root.find(ptr);if(r!=root.end())written_vars.insert(r->second);};
        switch(op){
        case 71:if(n>=4 && w[i+2]==33)binding[w[i+1]]=w[i+3];if(n>=3 && w[i+2]==3)buffer_block_types.insert(w[i+1]);break; // OpDecorate Binding/BufferBlock
        case 32:if(n>=4)pointer_pointee[w[i+1]]=w[i+3];break; // OpTypePointer
        case 59:if(n>=4){storage_class[w[i+2]]=w[i+3];root[w[i+2]]=w[i+2];}break; // OpVariable
        // Function parameters: call sites passing storage pointers are marked
        // at OpFunctionCall, so stores through parameters need no extra mark.
        case 55:if(n>=3)root[w[i+2]]=0xffffffffu;break;
        case 65:case 66:case 67:case 83:case 124:if(n>=4){auto r=root.find(w[i+3]);if(r!=root.end())root[w[i+2]]=r->second;}break;
        case 62:case 63:case 228:if(n>=2){if(root.count(w[i+1]))mark(w[i+1]);else unknown=true;}break; // OpStore/OpCopyMemory/OpAtomicStore
        case 57:for(uint32_t k=4;k<n;k++)mark(w[i+k]);break; // pointer arguments to calls
        case 169:case 245:for(uint32_t k=3;k<n;k++)mark(w[i+k]);break; // select/phi over pointers
        default:if(((op>=229 && op<=242) || op==6035 || op==5250) && n>=4){if(root.count(w[i+3]))mark(w[i+3]);else unknown=true;}break;
        }
        i+=n;
    }
    std::set<uint32_t> out;
    for(uint32_t v:written_vars){auto c=storage_class.find(v);if(c==storage_class.end())continue;if(c->second==12 || c->second==2){auto b=binding.find(v);if(b!=binding.end())out.insert(b->second);else unknown=true;}}
    return out;
}
std::map<std::string,std::unique_ptr<Shader>> shaders;
const uint32_t nvn_stage[6]={0,3,4,2,1,5};
struct State {
    p_set_rt rt{};Shader *shader[6]{};NVNbufferRange ub[6][16]{},sb[6][16]{},vb[16]{};
    uint64_t tex[6][128]{},samp[6][128]{},img[6][16]{};dpool_t texture_pool{},sampler_pool{};
    uint32_t attrib[16]{};vs_st stream[16]{};blend_st blend[8]{};color_st color{};chmask_st mask{0xffffffff};ms_st ms{};poly_st poly{0,1,2,0};ds_st ds{0,1,2,0,8,8,1,1,1,1,1,1};
    VkViewport viewport{0,0,1,1,0,1};VkRect2D scissor{{0,0},{UINT32_MAX,UINT32_MAX}};float blend_color[4]{},bias[3]{};uint32_t stencil_compare[2]{~0u,~0u},stencil_write[2]{~0u,~0u},stencil_ref[2]{};int64_t copy_stride=0,copy_image_stride=0;uint32_t patch_size=3;
    xbg_depth_bounds bounds{0,0,1};
    // SetPrimitiveRestart / SetDepthClamp / SetRasterizerDiscard (DOOM recorder); restart_eff = what this draw's pipeline uses.
    // Between bounds and count_samples, so the pipeline memo's tail covers them.
    p_prim_restart restart{0,0};uint32_t depth_clamp=0,rast_discard=0,restart_eff=0;
    bool count_samples=false;uint64_t samples_passed=0;
} state;
void read_break_log(unsigned why,Image &im,bool in_open){static unsigned n=0;int ai=-1;for(size_t q=0;q<open_pass.images.size();q++)if(open_pass.images[q]==&im)ai=int(q);if(n++%50==0)xbg_logf("NVN read break cleared=%d dwritten=%d colors=%d dirty_begin=%d prior=%lld storage=%lld why=%u ps=%s mask=%#x att_index=%d rt_n=%d serial=%llu fmt=%#x %ux%u layers=%u layout=%d attach_of_open=%d last_write=%llu barrier_seq=%llu",int(open_pass.depth_cleared),int(open_pass.depth_written),int(open_pass.color_targets),int(open_pass.dirty_begin),(long long)im.prior_write-(long long)barrier_seq,(long long)im.storage_write-(long long)barrier_seq,why,state.shader[4]?state.shader[4]->key.substr(0,8).c_str():"-",state.mask.mask,ai,state.rt.n,(unsigned long long)im.source.serial,im.source.d.format,im.width,im.height,im.layers,int(im.layout),int(in_open),(unsigned long long)im.last_write,(unsigned long long)barrier_seq);}

// Pipeline memo (gfx-pipe-memo): every input the draw's VkGraphicsPipelineCreateInfo is built from. When a draw's inputs
// equal the previous draw's, it gets the previous draw's pipeline without serializing the create info into a key and
// looking it up (xbg_graphics_pipeline_key with its module-id lookups was ~6% of the game thread on Adreno 730). Raw
// copies of the state fields, so differing padding can only cost a miss. Off unless the host asks (DM_GFX_PIPE_MEMO, which
// the Android app sets to 1); marker gfx-pipe-memo = 1 / 0; A/B target pipememo.
struct PipeMemoKey{const void *shader[5];const void *layout,*pass_def;VkRenderPass pass;VkPipelineLayout pipeline_layout;int32_t prim;uint32_t samples,rt_n,colors,depth,depth_format;
    uint8_t fixed[offsetof(State,viewport)-offsetof(State,attrib)];               // attrib, stream, blend, color, mask, ms, poly, ds
    uint8_t stencil[offsetof(State,copy_stride)-offsetof(State,blend_color)];      // blend_color, bias, stencil compare / write / reference
    uint8_t tail[offsetof(State,count_samples)-offsetof(State,patch_size)];};      // patch_size, bounds, restart, depth_clamp, rast_discard, restart_eff
PipeMemoKey pipe_memo_key,pipe_memo_next;VkPipeline pipe_memo_pipeline=VK_NULL_HANDLE;bool pipe_memo=false;uint64_t pipe_memo_hits=0,pipe_memo_misses=0;
// [ETERNAL] DM_GFX_DRAW_FAST (default 1, behaviour-preserving): draw() checks the pipeline memo before building the CreateInfo structs (draw(), 'fast block'); pipe_draw_fast_hits = draws that skipped them.
uint64_t pipe_draw_fast_hits=0;
bool draw_fast_enabled(){static const bool v=[]{const char *e=getenv("DM_GFX_DRAW_FAST");const bool on=!e || atoi(e)!=0;xbg_logf("NVN DM_GFX_DRAW_FAST=%d (pipeline memo checked before the CreateInfo build; provenance_draw once per draw)",int(on));return on;}();return v;}
void pipe_memo_fill(PipeMemoKey &k,const void *layout,const void *pass_def,VkRenderPass pass,VkPipelineLayout pipeline_layout,int prim,VkSampleCountFlagBits samples,uint32_t colors){
    memset(&k,0,sizeof k);for(unsigned i=0;i<5;i++)k.shader[i]=state.shader[i];k.layout=layout;k.pass_def=pass_def;k.pass=pass;k.pipeline_layout=pipeline_layout;k.prim=prim;k.samples=uint32_t(samples);
    k.rt_n=uint32_t(state.rt.n);k.colors=colors;k.depth=state.rt.depth!=nullptr;k.depth_format=state.rt.depth?uint32_t(state.rt.depth->d.format):0;
    const uint8_t *b=reinterpret_cast<const uint8_t*>(&state);memcpy(k.fixed,b+offsetof(State,attrib),sizeof k.fixed);memcpy(k.stencil,b+offsetof(State,blend_color),sizeof k.stencil);memcpy(k.tail,b+offsetof(State,patch_size),sizeof k.tail);
}
void validate_capabilities(const std::vector<uint32_t> &w,uint32_t stage){
    need(w.size()>=5 && w[0]==0x07230203,"Invalid packaged SPIR-V");bool group_operations=false;VkSubgroupFeatureFlags groups=0;
    for(size_t i=5;i<w.size();){uint32_t count=w[i]>>16,op=w[i]&65535;need(count && i+count<=w.size(),"Invalid SPIR-V instruction bounds");if(op>=333 && op<=366)group_operations=true;
        if(op==17){uint32_t cap=w[i+1];bool ok=true;switch(cap){case 1:case 46:case 47:case 50:break;case 2:ok=cfg.enabled_core.geometryShader;break;case 3:ok=cfg.enabled_core.tessellationShader;break;case 10:ok=cfg.enabled_core.shaderFloat64;break;case 11:ok=cfg.enabled_core.shaderInt64;break;case 22:ok=cfg.enabled_core.shaderInt16;break;case 25:ok=cfg.enabled_core.shaderImageGatherExtended;break;case 32:ok=cfg.enabled_core.shaderClipDistance;break;case 33:ok=cfg.enabled_core.shaderCullDistance;break;case 35:ok=cfg.enabled_core.sampleRateShading;break;case 49:ok=cfg.enabled_core.shaderStorageImageExtendedFormats;break;case 55:ok=cfg.enabled_core.shaderStorageImageReadWithoutFormat;break;case 56:ok=cfg.enabled_core.shaderStorageImageWriteWithoutFormat;break;case 61:groups|=VK_SUBGROUP_FEATURE_BASIC_BIT;break;case 62:groups|=VK_SUBGROUP_FEATURE_VOTE_BIT;break;case 63:groups|=VK_SUBGROUP_FEATURE_ARITHMETIC_BIT;break;case 64:groups|=VK_SUBGROUP_FEATURE_BALLOT_BIT;break;case 65:groups|=VK_SUBGROUP_FEATURE_SHUFFLE_BIT;break;case 66:groups|=VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT;break;case 4427:ok=cfg.enabled_shader_draw_parameters;break;default:xbg_fatalf("Shader stage %u has unhandled capability %u",stage,cap);}if(!ok)xbg_fatalf("Shader stage %u requires disabled capability %u",stage,cap);}
        if(op==10)xbg_fatalf("Shader stage %u declares extension requiring explicit backend support",stage);i+=count;
    }
    need((subgroup.supportedOperations&groups)==groups,"Required subgroup operations unavailable");if(group_operations)need(subgroup.supportedStages&(1u<<stage),"Actual subgroup operation unsupported in shader stage");
}
// Fragment-shader quad-neighbour shuffles rewritten to fine derivatives (xbg_spirv_quad.cpp): on Adreno the shuffles read
// garbage in helper invocations. The conservative correction skips bit patterns and unproved control/index flows; the
// translator's SHFL helper calls are rewritten at the call site when they are proven quad swaps of float values in uniform
// control flow (D2R's form: 271 of its 278 calls). Both module
// loaders apply it, so the warm-up builds the same modules the game binds. Off unless the host asks
// (DM_GFX_QUAD_DERIVATIVES, which the Android app sets to 1; marker gfx-quad-derivatives = 1 / 0).
bool quad_derivatives=false;std::atomic<uint64_t> quad_rewrites{0};
void quad_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(!quad_derivatives || stage!=4)return;
    std::vector<uint32_t> out;xbg_spirv_quad_stats counts;
    size_t k=xbg_spirv_quad_derivatives(words.data(),words.size(),out,&counts);
    if(k){words.swap(out);quad_rewrites.fetch_add(k,std::memory_order_relaxed);}
    if(counts.candidates || counts.calls){
        char line[768];int at=snprintf(line,sizeof(line),"NVN quad shader=%s loader=%s candidates=%zu rewritten=%zu guarded_nonfinite=%zu calls=%zu calls_rewritten=%zu",key,loader,counts.candidates,counts.rewritten,counts.guarded_nonfinite,counts.calls,counts.calls_rewritten);
        for(size_t r=0;r<size_t(xbg_quad_skip::count) && at<int(sizeof(line))-64;++r)if(counts.skipped[r])at+=snprintf(line+at,sizeof(line)-at," skip_%s=%zu",xbg_spirv_quad_skip_name(xbg_quad_skip(r)),counts.skipped[r]);
        for(size_t r=0;r<size_t(xbg_quad_call_skip::count) && at<int(sizeof(line))-64;++r)if(counts.call_skipped[r])at+=snprintf(line+at,sizeof(line)-at," call_skip_%s=%zu",xbg_spirv_quad_call_skip_name(xbg_quad_call_skip(r)),counts.call_skipped[r]);
        xbg_logf("%s",line);
    }
}
// [DOOM] Subgroup operations where the device does not run them (xbg_spirv_lone.cpp): VkPhysicalDeviceSubgroupProperties
// lists the stages and operation classes the driver supports (Adreno 750's Qualcomm driver: no geometry; Mali / older Adreno /
// PowerVR: fewer). A module that needs more is rewritten so every invocation is a warp of one lane, instead of the fatal
// validate_capabilities would raise. Applied in both module loaders before validation; deterministic, so warm-up reuse matches.
// Shaders whose pipeline crashed the driver's compiler (pipeguard below) are retried in the lone-lane form before they are
// skipped: gfx-lone-lane (next to gfx-pipe-skip) lists them, one key per line.
std::atomic<uint64_t> lone_rewrites{0};
namespace pipeguard{void load();bool lone_listed(const std::string &key);bool skipped_mt(const std::string &key);void note_sha(const std::string &key,const std::vector<uint32_t> &words);
#ifdef DM_GAME_ETERNAL
std::string gkey(const std::string *const *keys,unsigned n);bool gskipped(const std::string &k);void gbegin(const std::string &k);void gend();void gload();
#endif
}
std::mutex lone_mutex;std::unordered_map<std::string,std::string> lone_keys;   // key -> SPIR-V sha it was listed for (pipeguard)
bool lone_forced(const char *key){pipeguard::load();return pipeguard::lone_listed(key);}
// [DOOM] Position invariance between the depth pre-pass and the shading passes. The main pass tests depth for equality with
// the pre-pass result, so both vertex shaders must compute bit-identical positions; NVN's compiler gave that, the Adreno
// compiler may fuse multiply-adds differently in two programs (holes and missing triangles where the test fails). Vertex
// (and tessellation / geometry) shaders get NoContraction on every float arithmetic result and Invariant on Position. The
// translated shaders compute positions with GLSL.std.450 Fma (from Maxwell FFMA); an Fma without NoContraction may also be split
// into a multiply and an add, so it gets the decoration too.
// DM_GFX_INVARIANT=0 turns it off.
int invariant_pos=-1;uint64_t invariant_shaders=0;
void invariant_rewrite(std::vector<uint32_t> &w,uint32_t stage,const char *key){
    if(invariant_pos<0){const char *e=getenv("DM_GFX_INVARIANT");invariant_pos=e?atoi(e)!=0:0;}   // off: did not remove the holes (2026-10-28)
    if(!invariant_pos || stage>3 || w.size()<5)return;
    std::vector<uint32_t> add;size_t insert=0,fmas=0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;if(!n||i+n>w.size())return;
        if(op==71 || op==72){insert=i+n;   // OpDecorate / OpMemberDecorate: new decorations go after the last one
            if(op==71 && n>=4 && w[i+2]==11 && w[i+3]==0){add.push_back((3u<<16)|71u);add.push_back(w[i+1]);add.push_back(18u);}
            if(op==72 && n>=5 && w[i+3]==11 && w[i+4]==0){add.push_back((4u<<16)|72u);add.push_back(w[i+1]);add.push_back(w[i+2]);add.push_back(18u);}}
        else if(op==127||op==129||op==131||op==133||op==136||op==141||op==142||op==143||op==144||op==145||op==146||op==148){
            if(n>=3){add.push_back((3u<<16)|71u);add.push_back(w[i+2]);add.push_back(42u);}}   // NoContraction on the result
        else if(op==12 && n>=5 && w[i+4]==50){   // GLSL.std.450 Fma: without NoContraction ("precise") the driver may split it
            add.push_back((3u<<16)|71u);add.push_back(w[i+2]);add.push_back(42u);++fmas;}
        i+=n;}
    if(!insert || add.empty())return;
    w.insert(w.begin()+ptrdiff_t(insert),add.begin(),add.end());++invariant_shaders;
    static unsigned told=0;if(told++<6)xbg_logf("NVN position invariance: %s stage=%u (%zu decorations, %zu fma)",key,stage,add.size()/3,fmas);
}
// [DOOM] Early fragment tests for fragment shaders with side effects. id Tech 6's forward shading writes virtual-texture feedback
// from every opaque fragment (an image store); without EarlyFragmentTests a fragment shader with stores runs before the depth
// test, so every covered fragment ran the full ~50k-word shading (~36 ms of the ~50 ms GPU frame on Adreno 750) instead of
// the one that passes the pre-pass depth. Only shaders without discard / demote / terminate and without a FragDepth write get
// it (their visible result cannot change; feedback then comes from visible fragments only). DM_GFX_EARLY_Z=0 turns it off.
int early_z=-1;uint64_t early_z_shaders=0;
void early_tests_rewrite(std::vector<uint32_t> &w,uint32_t stage,const char *key){
    if(early_z<0){const char *e=getenv("DM_GFX_EARLY_Z");early_z=e?atoi(e)!=0:1;}
    if(!early_z || stage!=4 || w.size()<5)return;
    bool effects=false,blocked=false,has_mode=false;uint32_t entry=0;size_t insert=0;
    for(size_t i=5;i<w.size();){uint32_t n=w[i]>>16,op=w[i]&65535;if(!n||i+n>w.size())return;
        if(op==15 && n>=3 && !entry){entry=w[i+2];insert=i+n;}                       // OpEntryPoint
        else if(op==16 && n>=3){insert=i+n;if(w[i+2]==9)has_mode=true;if(w[i+2]==12||w[i+2]==14||w[i+2]==15)blocked=true;}   // depth-replacing modes
        else if(op==71 && n>=4 && w[i+2]==11 && w[i+3]==22)blocked=true;              // BuiltIn FragDepth
        else if(op==252 || op==4416 || op==5380)blocked=true;                         // Kill / TerminateInvocation / DemoteToHelper
        else if(op==99 || (op>=227 && op<=242))effects=true;                          // ImageWrite / atomics
        i+=n;}
    if(!entry || !insert || has_mode || blocked || !effects)return;
    const uint32_t ins[3]={(3u<<16)|16u,entry,9u};w.insert(w.begin()+ptrdiff_t(insert),ins,ins+3);++early_z_shaders;
    static unsigned told=0;if(told++<12)xbg_logf("NVN early fragment tests added to %s (fragment shader with stores, no discard/FragDepth)",key);
}
// [DOOM] DOOM's triangle-culling geometry shaders (703f1fcc3cda7204 + 5 siblings; xbg_spirv_lone.cpp has the test layout).
// They compact visible triangles per Maxwell warp: lane 0 reserves popcount(ballot.x)*3 index slots with one atomic add and
// a 5-step SHFL.UP prefix sum (deltas 1..16) gives every lane its offset. Both assume a warp of exactly 32 lanes, one
// primitive per lane. Where the device runs subgroup operations in geometry shaders (Turnip: stages 0x3f, subgroups of 64 /
// 128) lanes 32 and up are neither counted (ballot word 0 only) nor fully summed, so their indices land in slots another
// wave also writes or past the count: about half of the visible triangles disappear from the passes that draw the compacted
// list (Turnip 45-55% holes). The Qualcomm driver runs no subgroup operations in geometry, so lone_rewrite already makes
// each invocation its own one-lane warp there (own atomic add, offset = base: correct). DM_GFX_GSCULL_FIX is a bit mask:
// 1 (default) gives every geometry shader with subgroup operations the lone-lane form on every device; 2 / 4 / 8 / 16 turn
// off the Hi-Z occlusion / small-triangle / back-face / frustum test of the culling shaders (30: compaction keeps every
// triangle; for bisecting the remaining Qualcomm holes). 32 pads written storage ranges to whole words (descriptors_build:
// the last 16-bit index of an odd-triangle-count object was dropped by robustBufferAccess), 64 resolves pending GPU results
// under a CPU-executed buffer copy / uniform update destination before writing it. Default 1|32|64 (0x61); 0 = as before.
int gscull_fix=-1;std::atomic<uint64_t> gscull_rewrites{0};
// Bit 0x100 (diagnostic, with DM_GFX_GPU_INDIRECT=0 so indirect arguments are read on the CPU after the GPU finished): every
// storage range a geometry-shader draw wrote is remembered, and an indexed indirect draw whose indices start inside one is
// checked: firstIndex + count beyond the range, or a count that is not a multiple of 3, is logged (NVN GS-cull args).
std::map<uint64_t,uint64_t> gscull_ranges;uint64_t gscull_checked=0,gscull_bad=0;
// Keys of the culling geometry shaders (shape match), for the argument checks below.
std::mutex gscull_keys_mutex;std::unordered_set<std::string> gscull_keys;
bool gscull_key(const std::string &k){std::lock_guard<std::mutex> g(gscull_keys_mutex);return gscull_keys.count(k)!=0;}
inline int gscull_mask(){if(gscull_fix<0){const char *e=getenv("DM_GFX_GSCULL_FIX");gscull_fix=e?int(strtol(e,nullptr,0)):1|32|64;}return gscull_fix;}
void gscull_rewrite(std::vector<uint32_t> &w,uint32_t stage,const char *key,const char *loader){
    const int mask=gscull_mask();
    // 0x800: the vertex index travels VS -> GS as a float value instead of float bits (xbg_spirv_index_carrier: denormal
    // flushing of the bit pattern zeroes compacted indices). Vertex side: any vertex shader with the VertexIndex & 0xffff -> output idiom.
    if((mask&0x800) && stage==0){size_t k=xbg_spirv_index_carrier(w,0);if(k)xbg_logf("NVN index carrier shader=%s loader=%s stage=0 conversions=%zu",key,loader,k);}
    if(stage!=3 || !xbg_spirv_gscull_shape(w.data(),w.size()))return;
    if(mask&0x800){size_t k=xbg_spirv_index_carrier(w,3);xbg_logf("NVN index carrier shader=%s loader=%s stage=3 conversions=%zu",key,loader,k);}
    // 0x1000: the CAS 16-bit index store keeps the OLD word (two indices) in a float temporary; keep it integer instead
    // (xbg_spirv_cas_int_temps). Round 7: with 0x800 applied (log has the carrier lines) holes stayed, this is the last
    // place the index bits ride in a float.
    if(mask&0x1000){size_t k=xbg_spirv_cas_int_temps(w);xbg_logf("NVN GS-cull CAS int temps shader=%s loader=%s retyped=%zu",key,loader,k);}
    {std::lock_guard<std::mutex> g(gscull_keys_mutex);gscull_keys.insert(key);}
    if(!(mask&(30|0x200))){xbg_logf("NVN GS culling shader=%s loader=%s mask=%#x (no test / identity bits)",key,loader,unsigned(mask));return;}
    uint32_t applied=0;size_t k=(mask&30)?xbg_spirv_gscull_relax(w,uint32_t(mask),&applied):0;if(k)gscull_rewrites.fetch_add(k,std::memory_order_relaxed);
    // 0x200 (diagnostic): identity compaction, slot = 3 * PrimitiveId (xbg_spirv_gscull_identity); meaningful with every test
    // off (0x21e): the compacted list then equals the input list. Holes left -> the reader side; gone -> slot assignment.
    size_t ident=(mask&0x200)?xbg_spirv_gscull_identity(w):0;if(ident)applied|=0x200;
    xbg_logf("NVN GS culling shader=%s loader=%s tests off mask=%#x applied=%#x (2 occlusion, 4 small, 8 back face, 16 frustum, 0x200 identity slots; 0x800 index carrier)",key,loader,unsigned(mask&0x21e),applied);
}
extern bool warp32;   // below (warp32 rewrite); lone_rewrite leaves the compute modules it handles to it
extern std::atomic<uint64_t> warp_rewrites;
void lone_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(words.size()<5)return;bool ops=false;VkSubgroupFeatureFlags groups=0;
    for(size_t i=5;i<words.size();){uint32_t count=words[i]>>16,op=words[i]&65535;if(!count||i+count>words.size())return;
        if(op>=333&&op<=366)ops=true;
        if(op==17&&count>=2&&words[i+1]>=61&&words[i+1]<=66)groups|=VkSubgroupFeatureFlags(1u<<(words[i+1]-61));
        if(op==54)break;i+=count;}
    // functions follow the declarations; scan them for operations too
    if(!ops)for(size_t i=5;i<words.size();){uint32_t count=words[i]>>16,op=words[i]&65535;if(!count)break;if(op>=333&&op<=366){ops=true;break;}i+=count;}
    if(!ops && !groups)return;
    const bool gs_warp=stage==3 && (gscull_mask()&1);   // warp-of-32 idioms in a geometry shader: never run on the native subgroup
    const bool forced=lone_forced(key);
#ifdef DM_GAME_ETERNAL
    // Opt-in only: this resolve32 kernel compacts a common 32-lane list, whose
    // header is written only by LocalInvocationID.x==0. Lone-lane is not exact
    // for that algorithm. Preserve the compiler-crash blacklist and unsupported
    // stage/operation fallbacks. A helper rejection retains the old behavior.
    static const bool lighting_warp32=[]{const char *e=getenv("DM_GFX_LIGHTING_WARP32");return e && *e=='1';}();
    if(lighting_warp32 && !warp32 && !forced && !gs_warp && stage==5 && subgroup.subgroupSize>32 &&
       !strcmp(key,"035b70bc3c9a5591") && (subgroup.supportedStages&(1u<<stage)) &&
       (subgroup.supportedOperations&groups)==groups){
        std::vector<uint32_t> out;size_t k=xbg_spirv_warp32(words.data(),words.size(),subgroup.subgroupSize,out);
        if(k){flk::cs_mode|=1;validate_capabilities(out,stage);words.swap(out);warp_rewrites.fetch_add(k,std::memory_order_relaxed);
            xbg_logf("NVN lighting-warp32 shader=%s loader=%s subgroupSize=%u rewrites=%zu (selective opt-in)",key,loader,subgroup.subgroupSize,k);return;}
    }
    // [ETERNAL, from the XC2 port's Adreno notes (docs/ADRENO750.md 2.4)] The shaders are translated for Maxwell's 32-lane warps
    // (ballot word 0, SubgroupLocalInvocationId as the warp lane): on a wider subgroup (Adreno 64 on Qualcomm's driver, 128 on
    // Turnip) lanes 32+ never see their ballot bits. Eternal has such idioms in 213 fragment, 62 compute and 83 geometry shaders
    // (warp-aggregated appends; ballot / findLSB / shuffle loops over the clustered lights), so lanes 32+ lost their lights and
    // list entries (dark scenes on the phone, correct on LDPlayer's 32-lane GPU). Lone-lane is a fallback, not an exact
    // substitute for algorithms with a shared list and a lane-0-only header (see the selective resolver above).
    // Compute modules the warp32 rewrite handles keep it. DM_GFX_LONE_WIDE=0: off.
    static const bool lone_wide=[]{const char *e=getenv("DM_GFX_LONE_WIDE");return !(e && *e=='0');}();
    const bool wide=lone_wide && subgroup.subgroupSize>32 && !(warp32 && stage==5);
#else
    const bool wide=false;
#endif
    if(!forced && !gs_warp && !wide && (subgroup.supportedStages&(1u<<stage)) && (subgroup.supportedOperations&groups)==groups){if(!strcmp(key,"035b70bc3c9a5591"))flk::cs_mode|=4;return;}
    if(!strcmp(key,"035b70bc3c9a5591"))flk::cs_mode|=2;   // [ETERNAL light-flicker] NVN FLK light_cs
    std::vector<uint32_t> out;size_t k=xbg_spirv_lone_lane(words.data(),words.size(),out);
    if(!k){xbg_logf("NVN lone-lane shader=%s loader=%s stage=%u: subgroup use not rewritable (stages %#x ops %#x)",key,loader,stage,subgroup.supportedStages,subgroup.supportedOperations);return;}
    words.swap(out);lone_rewrites.fetch_add(k,std::memory_order_relaxed);
    xbg_logf("NVN lone-lane shader=%s loader=%s stage=%u rewrites=%zu%s (device subgroup stages %#x ops %#x)",key,loader,stage,k,forced?" forced (compiler crash)":gs_warp?" forced (geometry warp idiom, DM_GFX_GSCULL_FIX)":wide?" (32-lane warp idiom on a wider subgroup, DM_GFX_LONE_WIDE)":"",subgroup.supportedStages,subgroup.supportedOperations);
}
// Compute modules translated for 32-lane warps, on wider subgroups (xbg_spirv_warp.cpp): every 32 lanes act as their own
// warp, as the Ryujinx translator emits for wider hosts. On Adreno (64-lane subgroups) the clutter, grass, fluid and PPR
// shaders' warp-aggregated appends otherwise lose lanes 32-63 and overwrite entries. Both module loaders apply it. Off unless
// the host asks (DM_GFX_WARP32, which the Android app sets to 1; marker gfx-warp32 = 1 / 0), and only where subgroups are
// wider than 32 lanes.
bool warp32=false;std::atomic<uint64_t> warp_rewrites{0};
void warp_rewrite(std::vector<uint32_t> &words,uint32_t stage,const char *key,const char *loader){
    if(!warp32 || stage!=5 || subgroup.subgroupSize<=32)return;
    std::vector<uint32_t> out;size_t k=xbg_spirv_warp32(words.data(),words.size(),subgroup.subgroupSize,out);
    if(k){
        // A vote-only module can acquire Ballot capability during rewriting; check the transformed requirements too.
        validate_capabilities(out,stage);words.swap(out);warp_rewrites.fetch_add(k,std::memory_order_relaxed);
        xbg_logf("NVN warp32 shader=%s loader=%s subgroupSize=%u rewrites=%zu",key,loader,subgroup.subgroupSize,k);
    }
}
// Two exact clean-ups of the translator's output, after the rewrites above (they match its form), in both module loaders. Each
// is off unless the host asks; the Android app sets both to 1, and a marker file (1 / 0) still wins.
// - Constant-buffer component fold (xbg_spirv_ldc.cpp; DM_GFX_LDC_FOLD, marker gfx-ldc-fold): an LDC with a computed address
//   is addressed by 32-bit word, so a skinning shader selects each bone-matrix component dynamically, although bone * 48 makes
//   every component a constant.
// - Single-store temporaries forwarded (xbg_spirv_temps.cpp; DM_GFX_FORWARD_TEMPS, marker gfx-forward-temps): every value
//   sits in its own Function variable, stored once and loaded in the same block. Forwarded after the fold, the folded
//   constants reach the access chains directly.
// Redmi K50 Ultra camp at scale 0.75 with both: GPU 15.70 -> 14.34 ms a frame; the shadow map 1,498 -> 711 us, the main pass
// 6,019 -> 5,435 us, the depth pre-pass 1,356 -> 1,059 us. Either one alone changed nothing measurable.
bool ldc_fold=false,forward_temps=false;std::atomic<uint64_t> ldc_folds{0},temps_forwarded{0};
// [ETERNAL gpu-ports, from DOOM 2016 r3] exact shader rewrites after the forwarding, default 1 (markers gfx-ldc-canon / gfx-f2i-notrunc / gfx-no-psize, env DM_GFX_...):
// ldc_canon: DM_GFX_LDC_CANON, one vec4 index value per constant-buffer row so NIR merges the LDCs of a row (xbg_spirv_ldc.cpp); f2i_notrunc: DM_GFX_F2I_NOTRUNC,
// Trunc dropped before ConvertFToU/S (xbg_spirv_peep.cpp); no_psize: DM_GFX_NO_PSIZE, a second vertex module without the gl_PointSize = 1.0 store that draw() takes
// when no point is rasterized (Shader::module_np, warm-up key <key>!np). gp_nan_sat_kept: FClamp(x, 0, 1) left as it is by DM_GFX_NAN_SAT.
bool ldc_canon=false,f2i_notrunc=false,no_psize=false;   // counters gp_canon ... gp_nan_sat_kept: next to lazy_clear_on (NVN PERF gpu-ports)
// Maxwell 的浮点 min / max 与饱和（FMNMX、.SAT）遇 NaN 取另一个操作数（饱和得 0）；翻译器出的是 GLSL.std.450 的 FMin / FMax /
// FClamp，有 NaN 操作数时结果 Vulkan 不作规定，驱动可以把 NaN 传下去，写进 UNORM 目标就成了黑块。DM_GFX_NAN_MINMAX（标记
// gfx-nan-minmax）把它们原位换成 NMin / NMax / NClamp：操作数不变，非 NaN 时结果相同，遇 NaN 时与 Maxwell 一致。
// Maxwell's float min / max and saturation (FMNMX, .SAT) take the other operand when one is NaN (saturation gives 0); the
// translator emits GLSL.std.450 FMin / FMax / FClamp, whose result with a NaN operand Vulkan leaves undefined, so a driver may
// pass the NaN on, and written to a UNORM target it comes out black. DM_GFX_NAN_MINMAX (marker gfx-nan-minmax) swaps them in
// place for NMin / NMax / NClamp: the same operands, the same result for values that are not NaN, and Maxwell's result for NaN.
bool nan_minmax=false;std::atomic<uint64_t> nan_minmax_swaps{0};
// [ETERNAL gpu-ports, from DOOM 2016 perf6] DM_GFX_NAN_SAT (default 1): keep FClamp(x, 0.0, 1.0) (Maxwell .SAT) instead of NClamp. NIR turns that FClamp into fsat,
// which is defined as NaN -> 0 (Maxwell's saturate) and is a free (sat) modifier on ir3, while spirv_to_nir expands NClamp into fneu/bcsel NaN checks + max + min
// (3-4 extra ALU each). Other min / max keep the NaN-safe forms. Only has an effect with DM_GFX_NAN_MINMAX on (the APK sets it). =0 swaps every FClamp as before.
size_t nan_minmax_swap(std::vector<uint32_t> &w){
    uint32_t glsl=0;size_t k=0;
    static const bool sat=[]{const char *e=getenv("DM_GFX_NAN_SAT");const bool on=e?atoi(e)!=0:true;xbg_logf("NVN DM_GFX_NAN_SAT=%d (FClamp(x,0,1) kept as fsat instead of NClamp)",int(on));return on;}();
    std::unordered_map<uint32_t,uint32_t> fconst;   // OpConstant id -> bits (32-bit only)
    for(size_t i=5;i<w.size();){
        uint32_t op=w[i]&0xFFFFu,n=w[i]>>16;if(!n || i+n>w.size())break;
        if(sat && op==43 && n==4)fconst[w[i+2]]=w[i+3];
        if(op==11 && n>=5 && !memcmp(&w[i+2],"GLSL.std.450",13))glsl=w[i+1];
        else if(op==12 && n>=5 && glsl && w[i+3]==glsl){uint32_t &e=w[i+4];
            if(e==43 && sat && n>=8){auto lo=fconst.find(w[i+6]),hi=fconst.find(w[i+7]);if(lo!=fconst.end() && hi!=fconst.end() && lo->second==0u && hi->second==0x3f800000u){gp_nan_sat_kept.fetch_add(1,std::memory_order_relaxed);i+=n;continue;}}
            if(e==37){e=79;++k;}else if(e==40){e=80;++k;}else if(e==43){e=81;++k;}}
        i+=n;
    }
    return k;
}
void tidy_rewrite(std::vector<uint32_t> &words){
    std::vector<uint32_t> out;
    if(nan_minmax){size_t k=nan_minmax_swap(words);if(k)nan_minmax_swaps.fetch_add(k,std::memory_order_relaxed);}
    if(ldc_fold){size_t k=xbg_spirv_ldc_fold(words.data(),words.size(),out);if(k){words.swap(out);ldc_folds.fetch_add(k,std::memory_order_relaxed);}}
    if(forward_temps){size_t k=xbg_spirv_forward_temps(words.data(),words.size(),out);if(k){words.swap(out);temps_forwarded.fetch_add(k,std::memory_order_relaxed);}}
    // [ETERNAL gpu-ports, from DOOM 2016 r3] after the forwarding, which leaves the translator's chains as SSA values (xbg_spirv_ldc.cpp, xbg_spirv_peep.cpp)
    if(ldc_canon){size_t m=0,k=xbg_spirv_ldc_canon(words.data(),words.size(),out,&m);if(k){words.swap(out);gp_canon.fetch_add(k,std::memory_order_relaxed);gp_canon_merges.fetch_add(m,std::memory_order_relaxed);}}
    if(f2i_notrunc){size_t k=xbg_spirv_f2i_notrunc(words.data(),words.size(),out);if(k){words.swap(out);gp_f2i.fetch_add(k,std::memory_order_relaxed);}}
}
// Diagnostic (files/dm/spv-override/<key>.spv): this SPIR-V replaces the bundle's, for offline-optimized test modules.
bool spv_override(const std::string &key,std::vector<uint32_t> &words){
    std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string path=(cut==std::string::npos?dir:dir.substr(0,cut))+"/spv-override/"+key+".spv";
    FILE *f=fopen(path.c_str(),"rb");if(!f)return false;fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);if(n<20 || n%4){fclose(f);return false;}
    std::vector<uint32_t> w(size_t(n)/4);bool ok=fread(w.data(),1,size_t(n),f)==size_t(n);fclose(f);if(!ok || w[0]!=0x07230203u)return false;
    words.swap(w);xbg_logf("NVN spv override %s words=%zu",key.c_str(),words.size());return true;
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL] Bindless descriptor arrays (research/shaders_xlate.md, "What the host needs"). id Tech 7 indexes the whole NVN texture
// and sampler pools from its shaders; the translator gives those accesses arrays of POOL elements (sources 12 / 13, element i =
// pool entry i, the length baked into the SPIR-V clamp). They are not per-draw descriptors here: load time moves them to set 1 at
// fixed bindings (TEX2D 0, TEX3D 1, SAMP 2 below) and strips them from the shader's binding list, and every frame slot keeps
// one update-after-bind set that mirrors the registered textures and samplers (bindless::sync, before descriptors()). Needs
// VK_EXT_descriptor_indexing (partially bound + sampled-image update-after-bind, enabled by vulkan_present.cpp) and the
// update-after-bind limits checked in init(); without them a shader that reads a pool array counts as a missing bundle.
// Live set (3758 stages): 1211 read the 2D pool and the sampler pool, 9 also a 3D pool; no other pool shapes occur.
namespace bindless {
constexpr uint32_t POOL=65536;   // POOL_TEX / POOL_SAMP of dmsh_vk_eternal.py (Eternal sets a 65536-entry texture pool)
enum {TEX2D=0,TEX3D=1,SAMP=2,BINDINGS=3};
bool available=false;std::string why_unavailable="not initialized";
VkDescriptorSetLayout layout_handle=VK_NULL_HANDLE;std::mutex layout_mu;
// Global set-1 binding of a pool array, or -1 when its shape is not mirrored.
int classify(const xbg_shader_binding &b){
    if(!b.count || b.count>POOL)return -1;
    if(b.source==XBG_SOURCE_TEXTURE_POOL && b.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE){
        if(!(b.flags&(1u<<31)))return -1;unsigned dim=(b.flags>>8)&7,scalar=(b.flags>>16)&3;
        if((b.flags&(1u<<12)) || (b.flags&(1u<<13)) || scalar)return -1;   // arrayed / multisampled / integer: none in the live set
        return dim==1?TEX2D:dim==2?TEX3D:-1;}
    if(b.source==XBG_SOURCE_SAMPLER_POOL && b.type==VK_DESCRIPTOR_TYPE_SAMPLER)return SAMP;
    return -1;   // image pool (14): not used by the current set
}
// Moves the pool arrays of a module to set 1 in place (OpDecorate DescriptorSet 34 / Binding 33); mask gets one bit per global
// binding. False: an array that cannot be mirrored, or decorations not found. Deterministic, so the warm-up loader matches.
bool rewrite(const xbg_shader_binding *bs,uint32_t n,std::vector<uint32_t> &w,uint32_t &mask,const char *key){
    mask=0;std::map<uint32_t,int> want;
    for(uint32_t i=0;i<n;i++){const xbg_shader_binding &b=bs[i];if(b.source<XBG_SOURCE_TEXTURE_POOL || b.source>XBG_SOURCE_IMAGE_POOL)continue;
        int g=classify(b);
        if(g<0){static unsigned told=0;if(told++<16)xbg_logf("NVN bindless: shader %s pool array binding=%u source=%u type=%u count=%u flags=%#x has no mirror: shader skipped",key,b.binding,b.source,b.type,b.count,b.flags);return false;}
        want[b.binding]=g;mask|=1u<<g;}
    if(want.empty())return true;
    if(!available){static unsigned told=0;if(told++<8)xbg_logf("NVN bindless: shader %s reads the texture/sampler pools but bindless arrays are unavailable (%s): shader skipped",key,why_unavailable.c_str());return false;}
    if(w.size()<5)return false;
    std::map<uint32_t,int> target;   // variable id -> global binding
    for(size_t i=5;i<w.size();){uint32_t c=w[i]>>16,op=w[i]&0xffffu;if(!c || i+c>w.size())return false;if(op==54)break;   // OpFunction: annotations are over
        if(op==71 && c>=4 && w[i+2]==33){auto f=want.find(w[i+3]);if(f!=want.end())target[w[i+1]]=f->second;}i+=c;}
    size_t sets=0,binds=0;
    for(size_t i=5;i<w.size();){uint32_t c=w[i]>>16,op=w[i]&0xffffu;if(op==54)break;
        if(op==71 && c>=4){auto f=target.find(w[i+1]);if(f!=target.end()){if(w[i+2]==34){w[i+3]=1;++sets;}else if(w[i+2]==33){w[i+3]=uint32_t(f->second);++binds;}}}i+=c;}
    if(target.size()!=want.size() || sets!=target.size() || binds!=target.size()){xbg_logf("NVN bindless: shader %s pool decorations not found (arrays=%zu variables=%zu sets=%zu bindings=%zu): shader skipped",key,want.size(),target.size(),sets,binds);return false;}
    return true;
}
// The set-1 layout: one per device (warm-up threads build pipeline layouts with it too); destroyed at shutdown.
VkDescriptorSetLayout layout(){
    std::lock_guard<std::mutex> g(layout_mu);
    if(!layout_handle && available){
        const VkShaderStageFlags all=VK_SHADER_STAGE_ALL_GRAPHICS|VK_SHADER_STAGE_COMPUTE_BIT;
        VkDescriptorSetLayoutBinding b[BINDINGS]={{TEX2D,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,POOL,all,nullptr},{TEX3D,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,POOL,all,nullptr},{SAMP,VK_DESCRIPTOR_TYPE_SAMPLER,POOL,all,nullptr}};
        VkDescriptorBindingFlagsEXT f[BINDINGS];for(auto &x:f)x=VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT_EXT|VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT_EXT;
        VkDescriptorSetLayoutBindingFlagsCreateInfoEXT fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO_EXT};fi.bindingCount=BINDINGS;fi.pBindingFlags=f;
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};li.pNext=&fi;li.flags=VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT_EXT;li.bindingCount=BINDINGS;li.pBindings=b;
        VkResult r=vkCreateDescriptorSetLayout(cfg.device,&li,nullptr,&layout_handle);
        if(r!=VK_SUCCESS){layout_handle=VK_NULL_HANDLE;available=false;why_unavailable="set-1 layout creation failed";xbg_logf("NVN bindless: set-1 layout creation failed (%d)",int(r));}}
    return layout_handle;
}
// The program (xbg_spirv_poolidx) that gives the texture-pool indices a draw of this shader can sample, from the bundle's
// uniform blocks (source 2) and 2D / 3D pool arrays (source 12). Null: no pool array, or none analysable. Run before rewrite.
uint64_t analyzed=0,analyzed_accesses=0,analyzed_nodes=0;
std::shared_ptr<const XbgPoolIdxProgram> analyze(const std::vector<xbg_shader_binding> &bs,const std::vector<uint32_t> &w,const char *key){
    std::vector<XbgPoolIdxArray> arrays;std::vector<XbgPoolIdxUbo> ubos;
    for(const xbg_shader_binding &b:bs){if(b.source==XBG_SOURCE_TEXTURE_POOL){int g=classify(b);if(g==TEX2D || g==TEX3D)arrays.push_back({b.binding,uint8_t(g)});}
        else if(b.source==XBG_SOURCE_UNIFORM && b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b.count==1 && b.slot<16)ubos.push_back({b.binding,b.slot});}
    if(arrays.empty())return nullptr;
    auto p=std::make_shared<XbgPoolIdxProgram>();
    if(!xbg_spirv_poolidx_build(w.data(),w.size(),arrays.data(),arrays.size(),ubos.data(),ubos.size(),*p)){static unsigned told=0;if(told++<8)xbg_logf("NVN bindless: shader %s pool index not analysable: its pool reads stay lazy",key);return nullptr;}
    ++analyzed;analyzed_accesses+=p->access.size();analyzed_nodes+=p->nodes.size();
    if(analyzed<=4 || (analyzed&255)==0)xbg_logf("NVN bindless index: shader %s accesses=%zu nodes=%zu ubo-reads=%u unknown-leaves=%u cycles=%u key-words=%zu tables=%#x%s (analysed %llu shaders, %llu accesses)",
        key,p->access.size(),p->nodes.size(),p->ubo_nodes,p->top_leaves,p->cycles,p->key_words.size(),p->table_slots,p->truncated?" TRUNCATED":"",(unsigned long long)analyzed,(unsigned long long)analyzed_accesses);
    return p;
}
} // namespace bindless
#endif
bool capture_shader_prefix(const char *text,size_t bytes,std::string &prefix){
    prefix.clear();auto space=[](char c){return c==' ' || c=='\t' || c=='\r' || c=='\n';};size_t at=0;
    while(at<bytes && space(text[at]))++at;
    while(at<bytes && !space(text[at])){char c=text[at++];if(c>='A' && c<='F')c=char(c-'A'+'a');if(!((c>='0' && c<='9') || (c>='a' && c<='f')) || prefix.size()==16){prefix.clear();return false;}prefix+=c;}
    while(at<bytes && space(text[at]))++at;if(prefix.empty() || at!=bytes){prefix.clear();return false;}return true;
}
void capture_final_spirv(const std::string &key,unsigned stage,const VkShaderModuleCreateInfo &ci){
    struct OptIn {std::string directory,prefix;unsigned files=0;};
    static OptIn opt=[](){OptIn o;std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');if(cut!=std::string::npos)dir.resize(cut);o.directory=dir+"/spv-final";
        if(FILE *f=fopen((dir+"/gfx-spv-dump").c_str(),"rb")){char value[65];size_t n=fread(value,1,sizeof(value),f);bool ok=!ferror(f) && n<sizeof(value) && capture_shader_prefix(value,n,o.prefix);fclose(f);if(!ok)xbg_logf("NVN final SPIRV marker rejected: expected one hex prefix (1..16 chars)");}return o;}();
    if(opt.prefix.empty() || key.compare(0,opt.prefix.size(),opt.prefix))return;
    if(opt.files>=16 || !ci.codeSize || ci.codeSize>16u*1024*1024 || ci.codeSize%4 || !ci.pCode){xbg_logf("NVN final SPIRV key=%s stage=%u bytes=%zu skipped=limit",key.c_str(),stage,ci.codeSize);return;}
    // Runtime shader keys are hex; also validate the filename independently of the opt-in prefix.
    std::string checked;if(!capture_shader_prefix(key.data(),key.size(),checked) || checked!=key)return;
    ++opt.files;mkdir(opt.directory.c_str(),0775);std::string path=opt.directory+"/"+key+".spv";size_t written=0;int closed=-1;
    if(FILE *f=fopen(path.c_str(),"wb")){written=fwrite(ci.pCode,1,ci.codeSize,f);closed=fclose(f);}
    const bool ok=written==ci.codeSize && closed==0;
    if(FILE *meta=fopen((opt.directory+"/index.txt").c_str(),"ab")){fprintf(meta,"FINAL_SPIRV key=%s stage=%u words=%zu bytes=%zu written=%zu closed=%d success=%u file=%s.spv\n",key.c_str(),stage,ci.codeSize/4,ci.codeSize,written,closed,ok,key.c_str());fclose(meta);}
    xbg_logf("NVN final SPIRV key=%s stage=%u words=%zu bytes=%zu written=%zu success=%u",key.c_str(),stage,ci.codeSize/4,ci.codeSize,written,ok);
}
Shader *load_shader(const void *control){
    std::string key=control_key(control);auto found=shaders.find(key);if(found!=shaders.end())return found->second.get();
    const uint64_t load_t0=timing_clock();
    std::string path=std::string(cfg.shader_directory)+"/"+key+".xgs";FILE *f=fopen(path.c_str(),"rb");
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] bring-up while the shader translation is incomplete: a missing bundle is logged once and its program marked
    // incomplete; draws / dispatches with it are skipped (missing_program_skips) instead of aborting.
    if(!f){static std::set<std::string> told;if(told.insert(key).second)xbg_logf("missing shader bundle %s: its draws are skipped (%zu missing so far)",key.c_str(),told.size());return nullptr;}
#endif
    if(!f)xbg_fatalf("Missing genuine shader bundle %s",path.c_str());
    fseek(f,0,SEEK_END);long length=ftell(f);rewind(f);need(length>=32 && length<=16*1024*1024,"Invalid shader bundle length");std::vector<uint8_t> bytes(length);need(fread(bytes.data(),1,bytes.size(),f)==bytes.size(),"Shader bundle read failed");fclose(f);
    xbg_shader_header h;memcpy(&h,bytes.data(),sizeof(h));need(h.magic==0x31534758 && h.version==1 && h.stage<6 && h.binding_count<=256 && h.input_count<=16 && h.c1_bytes<=65536 && h.spirv_bytes%4==0,"Invalid shader bundle header");
    size_t offset=sizeof(h),expected=offset+size_t(h.binding_count)*sizeof(xbg_shader_binding)+size_t(h.input_count)*4+h.c1_bytes+h.spirv_bytes;need(expected==bytes.size(),"Shader bundle extent mismatch");
    // 载入各段耗时（读文件、SPIR-V 改写、分析、建模块），写进下面的 loaded 行。
    // Time of each part of the load (file read, SPIR-V rewrites, analysis, module creation), for the loaded line below.
    const uint64_t load_t1=timing_clock();uint64_t load_t2=0,load_t3=0;
    auto p=std::make_unique<Shader>();p->key=key;p->stage=h.stage;p->bindings.resize(h.binding_count);memcpy(p->bindings.data(),bytes.data()+offset,h.binding_count*sizeof(xbg_shader_binding));offset+=h.binding_count*sizeof(xbg_shader_binding);p->inputs.resize(h.input_count);memcpy(p->inputs.data(),bytes.data()+offset,h.input_count*4);offset+=h.input_count*4;p->c1.assign(bytes.begin()+offset,bytes.begin()+offset+h.c1_bytes);offset+=h.c1_bytes;
    std::vector<uint32_t> words(h.spirv_bytes/4);memcpy(words.data(),bytes.data()+offset,h.spirv_bytes);spv_override(key,words);pipeguard::note_sha(key,words);
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] pool arrays -> set 1 (bindless::rewrite); they are bound from the slot's mirror, not built per draw.
    p->pool_index=bindless::analyze(p->bindings,words,key.c_str());   // before the rewrite: by the bundle's own binding numbers
    if(!bindless::rewrite(p->bindings.data(),uint32_t(p->bindings.size()),words,p->pool_mask,key.c_str()))return nullptr;
    p->bindings.erase(std::remove_if(p->bindings.begin(),p->bindings.end(),[](const xbg_shader_binding &b){return b.source>=XBG_SOURCE_TEXTURE_POOL && b.source<=XBG_SOURCE_IMAGE_POOL;}),p->bindings.end());
    if(p->pool_mask){static unsigned told=0;if(told++<4)xbg_logf("NVN bindless: shader %s stage=%u reads pool arrays mask=%#x (set 1)",key.c_str(),h.stage,p->pool_mask);}
#endif
    gscull_rewrite(words,h.stage,key.c_str(),"runtime");lone_rewrite(words,h.stage,key.c_str(),"runtime");early_tests_rewrite(words,h.stage,key.c_str());invariant_rewrite(words,h.stage,key.c_str());validate_capabilities(words,h.stage);
    // [perf3] DOOM's culling GS is a pure position pass-through while its switch word is off: remember where the switch lives
    // (on the bundle's own SPIR-V, before any rewrite) so draw() can drop the stage (DM_GFX_GS_PASSTHRU, perf_round3.md).
    // [perf4, from DOOM 2016 port] DM_GFX_GS_PASSTHRU_VARY (default 1): the shipped bundles of 5 of the 6 culling GS also forward 1-6 varyings
    // (velocity / pre-pass attributes) as exact per-vertex copies of the same Location; the original gl_Position-only rule
    // matched just 703f1fcc on the device, so ef97a273/ee0022fd/919c10a8/351c0bfc/78c87a04 kept running as real GS: ~4 ms
    // GPU in heavy frames, and their Hi-Z texture (binding 9, never sampled on the pass-through branch) made prepare_read
    // split the depth pre-pass / velocity passes once per draw (~25 one-draw passes a frame, read_break why=6).
    if(h.stage==3){std::vector<uint32_t> orig(h.spirv_bytes/4);memcpy(orig.data(),bytes.data()+offset,h.spirv_bytes);XbgGsPassGate g;
        static const bool vary=[]{const char *e=getenv("DM_GFX_GS_PASSTHRU_VARY");bool on=e?atoi(e)!=0:true;xbg_logf("NVN GS pass-through DM_GFX_GS_PASSTHRU_VARY=%d",int(on));return on;}();
        if(xbg_spirv_gs_passthru_gate(orig.data(),orig.size(),&g,vary))for(auto &b:p->bindings)if(b.binding==g.binding && g.set==0 && b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b.source==XBG_SOURCE_UNIFORM && b.count==1 && b.slot<16){
            p->gs_gate_slot=int(b.slot);p->gs_gate_offset=g.offset;p->gs_gate_value=g.value;xbg_logf("NVN GS pass-through gate shader=%s ub slot=%u byte=%u off-unless=%u outputs=%u",key.c_str(),b.slot,g.offset,g.value,g.outputs);break;}
        if(p->gs_gate_slot<0)xbg_logf("NVN GS pass-through gate shader=%s: no match (stays a geometry shader)",key.c_str());}
    // gfx-shader-reuse：预热线程已改写过这个着色器时直接取用；2 时照样改写，与取来的逐字比对。
    // gfx-shader-reuse: take the warm-up threads' rewrite of this shader when there is one; with 2, rewrite as well and compare word by word.
    std::vector<uint32_t> reused;const bool have_reused=(shader_reuse || (h.stage==5 && warm::compute_reuse)) && !ab_off("shreuse") && warm::take_rewritten(key,reused);   // [ETERNAL] compute: DM_GFX_WARM_COMPUTE_REUSE
    if(!have_reused || shader_reuse==2){quad_rewrite(words,h.stage,key.c_str(),"runtime");warp_rewrite(words,h.stage,key.c_str(),"runtime");tidy_rewrite(words);
        if(have_reused && reused!=words){++shader_reuse_mismatches;xbg_logf("NVN shader reuse MISMATCH %s stage=%u words=%zu/%zu",key.c_str(),h.stage,reused.size(),words.size());}}
    else words.swap(reused);
    if(have_reused)++shaders_reused;
    load_t2=timing_clock();
    {auto extent=spirv_uniform_extent(words);uint32_t trimmed=0;for(auto &b:p->bindings)if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && b.source==XBG_SOURCE_UNIFORM){auto e=extent.find(b.binding);uint32_t declared=b.bytes?b.bytes:65536;if(e!=extent.end() && e->second<declared){b.bytes=e->second;++trimmed;}}uniform_trimmed+=trimmed;}
    {bool kill=false;for(size_t i=5;i<words.size();){uint32_t n=words[i]>>16,op=words[i]&0xffff;if(op==252||op==4416||op==5380){kill=true;break;}if(!n)break;i+=n;}p->discards=kill;}
    p->raster=xbg_spirv_raster_facts(words.data(),words.size(),h.stage);
    p->image_formats=spirv_storage_formats(words);
    {bool unknown=false;p->storage_writes=spirv_storage_writes(words,unknown);if(unknown){for(auto &b:p->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)p->storage_writes.insert(b.binding);}}
    if(h.stage==0){p->input_classes.resize(p->inputs.size());need(xbg_vertex_input_classes(words.data(),words.size(),p->inputs.data(),p->inputs.size(),p->input_classes.data())==0,"Unsupported vertex input scalar interface");}
    load_t3=timing_clock();
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};ci.codeSize=words.size()*4;ci.pCode=words.data();capture_final_spirv(key,h.stage,ci);VK(vkCreateShaderModule(cfg.device,&ci,nullptr,&p->module));warm::register_module(p->module,key);
    // [ETERNAL gpu-ports, from DOOM 2016 r3] DM_GFX_NO_PSIZE: the vertex module without the gl_PointSize = 1.0 store, taken by draw() when no point is rasterized; its warm-up key is <key>!np
    if(no_psize && h.stage==0){std::vector<uint32_t> o;if(xbg_spirv_strip_pointsize(words.data(),words.size(),o)){VkShaderModuleCreateInfo cn{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};cn.codeSize=o.size()*4;cn.pCode=o.data();VkShaderModule m{};if(vkCreateShaderModule(cfg.device,&cn,nullptr,&m)==VK_SUCCESS){p->module_np=m;warm::register_module(m,key+"!np");gp_psize.fetch_add(1,std::memory_order_relaxed);}}}
    Shader *out=p.get();shaders.emplace(key,std::move(p));++stats.shader_loads;++hud::shaders;const uint64_t load_t4=timing_clock();hud::shader_ns+=load_t4-load_t0;
    xbg_logf("NVN shader %s stage=%u loaded words=%zu ms read=%.2f rewrite=%.2f analyse=%.2f module=%.2f reused=%d",key.c_str(),h.stage,words.size(),(load_t1-load_t0)/1e6,(load_t2-load_t1)/1e6,(load_t3-load_t2)/1e6,(load_t4-load_t3)/1e6,int(have_reused));return out;
}
// nvnProgramSetShaders assigns a new serial, and NVN shader control/code memory
// must stay unchanged while a program uses it: cache resolved shaders by serial
// instead of re-hashing every control segment on each bind.
std::map<uint64_t,std::array<Shader*,6>> program_cache;
bool missing_program=false;uint64_t missing_program_skips=0;   // [ETERNAL] the bound program lacks a shader bundle
const std::array<Shader*,6> &program_shaders(const prog_t *prog){
    if(prog->serial){auto it=program_cache.find(prog->serial);if(it!=program_cache.end())return it->second;}
    std::array<Shader*,6> out{};for(unsigned i=0;i<prog->nstage && i<6;i++)out[i]=load_shader(prog->sd[i].control);
    if(!prog->serial){static std::array<Shader*,6> scratch;scratch=out;return scratch;}
    return program_cache.emplace(prog->serial,out).first->second;
}
} // namespace

extern "C" void xbg_logf(const char *fmt,...){CPU_SCOPE(Log);char text[1024];va_list a;va_start(a,fmt);vsnprintf(text,sizeof(text),fmt,a);va_end(a);if(cfg.log)cfg.log(cfg.userdata,text);else fprintf(stderr,"[xbg] %s\n",text);}
extern "C" __attribute__((noreturn)) void xbg_fatalf(const char *fmt,...){va_list a;va_start(a,fmt);vsnprintf(error_text,sizeof(error_text),fmt,a);va_end(a);failed=true;xbg_logf("FATAL: %s",error_text);if(cfg.fatal)cfg.fatal(cfg.userdata,error_text);abort();}
extern "C" int xbg_backend_failed(){return failed;}
extern "C" const char *xbg_game_last_error(){return error_text;}
extern "C" int xbg_device_integer(int p,int *out){
    need(initialized && out,"NVN device query before Vulkan initialization");const auto &l=properties.limits;
    switch(p){
    case NVN_DEVICE_INFO_MAX_UNIFORM_BUFFER_SIZE:*out=std::min(65536u,l.maxUniformBufferRange);break;
    case NVN_DEVICE_INFO_COLOR_BUFFER_BINDINGS:*out=std::min(8u,l.maxColorAttachments);break;
    case NVN_DEVICE_INFO_VERTEX_BUFFER_BINDINGS:*out=std::min(16u,l.maxVertexInputBindings);break;
    case NVN_DEVICE_INFO_VERTEX_ATTRIBUTES:*out=std::min(16u,l.maxVertexInputAttributes);break;
    case NVN_DEVICE_INFO_MAX_TEXTURE_ANISOTROPY:*out=cfg.enabled_core.samplerAnisotropy?int(l.maxSamplerAnisotropy):1;break;
    case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X:case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_Y:case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_Z:*out=l.maxComputeWorkGroupSize[p-NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_X];break;
    case NVN_DEVICE_INFO_MAX_COMPUTE_WORK_GROUP_SIZE_THREADS:*out=l.maxComputeWorkGroupInvocations;break;
    case NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X:case NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_Y:case NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_Z:*out=l.maxComputeWorkGroupCount[p-NVN_DEVICE_INFO_MAX_COMPUTE_DISPATCH_WORK_GROUPS_X];break;
    case NVN_DEVICE_INFO_MAX_VIEWPORTS:*out=1;break;
    case NVN_DEVICE_INFO_MAX_TEXTURE_LAYERS:*out=l.maxImageArrayLayers;break;
    case NVN_DEVICE_INFO_MAX_TEXTURE_SIZE:case NVN_DEVICE_INFO_MAX_RECTANGLE_TEXTURE_SIZE:*out=l.maxImageDimension2D;break;
    case NVN_DEVICE_INFO_MAX_3D_TEXTURE_SIZE:*out=l.maxImageDimension3D;break;
    case NVN_DEVICE_INFO_MAX_CUBE_MAP_TEXTURE_SIZE:*out=l.maxImageDimensionCube;break;
    case NVN_DEVICE_INFO_MAX_BUFFER_TEXTURE_SIZE:*out=l.maxTexelBufferElements;break;
    case NVN_DEVICE_INFO_MAX_PATCH_SIZE:*out=cfg.enabled_core.tessellationShader?l.maxTessellationPatchSize:0;break;
    case NVN_DEVICE_INFO_SUBPIXEL_BITS:*out=l.subPixelPrecisionBits;break;
    case NVN_DEVICE_INFO_SUPPORTS_MIN_MAX_FILTERING:case NVN_DEVICE_INFO_SUPPORTS_ASTC_FORMATS:
    case NVN_DEVICE_INFO_SUPPORTS_CONSERVATIVE_RASTER:case NVN_DEVICE_INFO_SUPPORTS_ZERO_FROM_UNMAPPED_VIRTUAL_POOL_PAGES:
    case NVN_DEVICE_INFO_SUPPORTS_PASSTHROUGH_GEOMETRY_SHADERS:case NVN_DEVICE_INFO_SUPPORTS_VIEWPORT_SWIZZLE:
    case NVN_DEVICE_INFO_SUPPORTS_SPARSE_TILED_PACKAGED_TEXTURES:case NVN_DEVICE_INFO_SUPPORTS_ADVANCED_BLEND_MODES:
    case NVN_DEVICE_INFO_SUPPORTS_DRAW_TEXTURE:case NVN_DEVICE_INFO_SUPPORTS_TARGET_INDEPENDENT_RASTERIZATION:
    case NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_COVERAGE_TO_COLOR:case NVN_DEVICE_INFO_SUPPORTS_POST_DEPTH_COVERAGE:
    case NVN_DEVICE_INFO_SUPPORTS_SAMPLE_LOCATIONS:case NVN_DEVICE_INFO_SUPPORTS_FRAGMENT_SHADER_INTERLOCK:*out=0;break;
    case NVN_DEVICE_INFO_SUPPORTS_STENCIL8_FORMAT:{VkFormatProperties f;vkGetPhysicalDeviceFormatProperties(cfg.physical,VK_FORMAT_S8_UINT,&f);*out=(f.optimalTilingFeatures&VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)!=0;break;}
    default:return 0; // NVN ABI sizes/alignments are host-emulated, not Vulkan addresses.
    }return 1;
}

namespace {
struct PipelineEntry {VkPipeline pipeline;uint64_t last_used;};
std::map<std::string,PipelineEntry> pipeline_objects;
// First-level lookup (D2R camp: 2198 per frame, ~7% of the render thread with the launch-stable key): a process-local key
// that names the layout and render-pass definitions by their cached, immutable entries instead of copying their words in.
// Only a miss builds the full key (warm-up list, pipeline_objects). Cleared with the pipeline, layout and render-pass
// caches; an evicted pipeline is dropped from it.
struct FastKeyHash{size_t operator()(const std::vector<uint32_t> &v)const{uint64_t h=1469598103934665603ull;for(uint32_t x:v){h^=x;h*=1099511628211ull;}return size_t(h^(h>>29));}};
std::unordered_map<std::vector<uint32_t>,VkPipeline,FastKeyHash> pipeline_fast;bool pipeline_fast_enabled=true;uint64_t pipeline_fast_hits=0;
bool pipe_memo_valid=false;   // the previous draw's pipeline (pipe_memo_key below); cleared wherever pipeline_fast drops entries
uint64_t pipeline_tick=0;
constexpr size_t pipeline_object_limit=4096; // field scenes exceed 256 live pipelines; eviction+rebuild caused 100ms+ hitches
struct PipelineLease {
    VkPipeline pipeline{};bool transient=false;
    ~PipelineLease(){if(transient && pipeline){VkPipeline p=pipeline;retire_handle([p]{vkDestroyPipeline(cfg.device,p,nullptr);});}}
    PipelineLease()=default;
    PipelineLease(const PipelineLease&)=delete;
    PipelineLease& operator=(const PipelineLease&)=delete;
};
void report_pipeline_cache(){
    xbg_logf("NVN CPU_TIMING pipeline_cache hits=%llu misses=%llu evictions=%llu bypass=%llu entries=%zu limit=%zu",(unsigned long long)(pipeline_counts.hits-pipeline_before.hits),(unsigned long long)(pipeline_counts.misses-pipeline_before.misses),(unsigned long long)(pipeline_counts.evictions-pipeline_before.evictions),(unsigned long long)(pipeline_counts.bypass-pipeline_before.bypass),pipeline_objects.size(),pipeline_object_limit);
}
// Pipeline warm-up (the "precompiled shader cache" of console emulators). The Maleoon driver does not grow the
// VkPipelineCache, so every launch recompiled each graphics pipeline on first use, inside the frame (~100+ ms each).
// Every newly created graphics pipeline is appended to files/vk-pipeline-list.bin (shader bundle keys + the exact
// serialized create-info key, with shader modules identified by a stable hash of their bundle key). At start-up,
// background threads rebuild those pipelines from the list; a draw that needs one takes it ready-made.
// files/gfx-no-warm disables building (recording continues).
namespace warm {
std::mutex mu;std::unordered_map<VkShaderModule,uint64_t> ids;
uint64_t fnv(const std::string &s){uint64_t h=1469598103934665603ull;for(unsigned char c:s){h^=c;h*=1099511628211ull;}return h|(1ull<<63);}
uint64_t module_id(VkShaderModule m){std::lock_guard<std::mutex> l(mu);auto it=ids.find(m);return it==ids.end()?uint64_t(m):it->second;}
std::unordered_map<uint64_t,std::string> id_keys;
void register_module(VkShaderModule m,const std::string &key){std::lock_guard<std::mutex> l(mu);uint64_t id=fnv(key);ids[m]=id;id_keys[id]=key;}
// [ETERNAL] A set-0 layout against the device's descriptor limits (per stage and per set, dynamic buffers included). The warm-up
// replays layouts recorded in vk-pipeline-list.bin by earlier runs, possibly under another driver with higher limits (VVL
// PipelineLayoutCreateInfo-descriptorType-03030 / pSetLayouts-03038 on two warm threads: 18 dynamic uniform buffers, limit 16):
// such a layout is never made live (dyn_mode_for keeps to the limit), so the warm-up drops it. The live path only logs.
std::atomic<uint64_t> layout_limit_rejects{0};
bool layout_within_limits(const VkDescriptorSetLayoutBinding *bs,uint32_t n,const char *site){
    const VkPhysicalDeviceLimits &l=properties.limits;uint64_t dyn_ub=0,dyn_sb=0,set_ub=0,set_sb=0,set_smp=0,set_img=0,set_simg=0;uint64_t st_smp[6]{},st_img[6]{},st_simg[6]{},st_ub[6]{},st_sb[6]{};
    for(uint32_t i=0;i<n;i++){const VkDescriptorSetLayoutBinding &b=bs[i];const uint64_t c=b.descriptorCount;uint64_t *per=nullptr;uint64_t *set=nullptr;
        switch(b.descriptorType){
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:dyn_ub+=c;[[fallthrough]];case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:per=st_ub;set=&set_ub;break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:dyn_sb+=c;[[fallthrough]];case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:per=st_sb;set=&set_sb;break;
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:for(unsigned s=0;s<6;s++)if(b.stageFlags&(1u<<s))st_smp[s]+=c;set_smp+=c;per=st_img;set=&set_img;break;
        case VK_DESCRIPTOR_TYPE_SAMPLER:per=st_smp;set=&set_smp;break;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER:per=st_img;set=&set_img;break;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER:per=st_simg;set=&set_simg;break;
        default:break;}
        if(per)for(unsigned s=0;s<6;s++)if(b.stageFlags&(1u<<s))per[s]+=c;if(set)*set+=c;}
    const char *bad=nullptr;uint64_t have=0,lim=0;
    auto chk=[&](const char *what,uint64_t v,uint64_t m){if(!bad && v>m){bad=what;have=v;lim=m;}};
    chk("dynamic uniform buffers",dyn_ub,l.maxDescriptorSetUniformBuffersDynamic);chk("dynamic storage buffers",dyn_sb,l.maxDescriptorSetStorageBuffersDynamic);
    chk("set uniform buffers",set_ub,l.maxDescriptorSetUniformBuffers);chk("set storage buffers",set_sb,l.maxDescriptorSetStorageBuffers);chk("set samplers",set_smp,l.maxDescriptorSetSamplers);
    chk("set sampled images",set_img,l.maxDescriptorSetSampledImages);chk("set storage images",set_simg,l.maxDescriptorSetStorageImages);
    for(unsigned s=0;s<6;s++){chk("stage uniform buffers",st_ub[s],l.maxPerStageDescriptorUniformBuffers);chk("stage storage buffers",st_sb[s],l.maxPerStageDescriptorStorageBuffers);
        chk("stage samplers",st_smp[s],l.maxPerStageDescriptorSamplers);chk("stage sampled images",st_img[s],l.maxPerStageDescriptorSampledImages);chk("stage storage images",st_simg[s],l.maxPerStageDescriptorStorageImages);}
    if(!bad)return true;
    const uint64_t k=++layout_limit_rejects;if(k<=16)xbg_logf("NVN layout over device limit (%s): %s %llu > %llu, %u bindings (count %llu)",site,bad,(unsigned long long)have,(unsigned long long)lim,n,(unsigned long long)k);
    return false;
}
struct Rec{std::vector<std::string> keys;std::vector<uint32_t> words;};
std::vector<Rec> recs;std::unordered_set<std::string> known;std::vector<uint8_t> pending;
std::unordered_map<std::string,VkPipeline> ready;std::vector<std::thread> threads;std::atomic<bool> stop{false};std::atomic<size_t> next{0};
std::atomic<uint64_t> built{0},failed{0},build_ns{0},compiled{0};uint64_t hits=0,creates=0,create_ns=0,create_max_ns=0;bool enabled=true;
std::unordered_map<std::string,VkShaderModule> modules;std::unordered_map<std::string,VkPipelineLayout> layouts;std::unordered_map<std::string,VkRenderPass> passes;
std::vector<VkDescriptorSetLayout> set_layouts;
// [ETERNAL] Compute pipelines in the warm list too. They were never recorded: each first dispatch of a level / lobby built its compute pipeline
// (and loaded + rewrote its shader) inside the frame, 26 of them in one 415 ms frame at lobby entry. A compute record is a list record with ONE
// stage key whose serialized key starts with 2 (graphics: 1); the warm threads build it like a graphics one. DM_GFX_WARM_COMPUTE (default 1)
// switches recording, building and taking of compute records; DM_GFX_WARM_COMPUTE_REUSE (default 1) lets load_shader take the warm threads'
// rewritten SPIR-V of compute shaders (the rewrite chain of both loaders is the same, see shader_reuse).
bool compute_on=true,compute_reuse=true;uint64_t cs_hits=0,cs_creates=0,cs_create_ns=0,cs_create_max_ns=0;std::atomic<uint64_t> cs_built{0};uint64_t cs_recorded=0,flush_frame=0;
std::string list_path(){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');return (cut==std::string::npos?dir:dir.substr(0,cut))+"/vk-pipeline-list.bin";}
void record(const VkGraphicsPipelineCreateInfo &ci,const XbgPipelineKey &key){
    std::string bytes(reinterpret_cast<const char*>(key.words),size_t(key.count)*4);
    std::vector<std::string> keys;{std::lock_guard<std::mutex> l(mu);if(!known.insert(bytes).second)return;
        for(uint32_t i=0;i<ci.stageCount;i++){auto it=ids.find(ci.pStages[i].module);if(it==ids.end())return;keys.push_back(id_keys[it->second]);}}
    auto put=[](uint32_t v){for(int i=0;i<4;i++)pending.push_back(uint8_t(v>>(8*i)));};
    put(0x57504c58);put(uint32_t(keys.size()));for(auto &k:keys){put(uint32_t(k.size()));pending.insert(pending.end(),k.begin(),k.end());}
    put(key.count);pending.insert(pending.end(),bytes.begin(),bytes.end());
}
void record_cs(const VkComputePipelineCreateInfo &ci,const XbgPipelineKey &key){
    if(!compute_on)return;
    std::string bytes(reinterpret_cast<const char*>(key.words),size_t(key.count)*4),k;
    {std::lock_guard<std::mutex> l(mu);if(known.count(bytes))return;auto it=ids.find(ci.stage.module);if(it==ids.end())return;k=id_keys[it->second];known.insert(bytes);}
    auto put=[](uint32_t v){for(int i=0;i<4;i++)pending.push_back(uint8_t(v>>(8*i)));};
    put(0x57504c58);put(1);put(uint32_t(k.size()));pending.insert(pending.end(),k.begin(),k.end());
    put(key.count);pending.insert(pending.end(),bytes.begin(),bytes.end());
    if(++cs_recorded<=96)xbg_logf("NVN warm list +compute %s (%llu new compute records this run)",k.c_str(),(unsigned long long)cs_recorded);
}
void flush(){if(pending.empty())return;FILE *f=fopen(list_path().c_str(),"ab");if(!f)return;bool ok=fwrite(pending.data(),1,pending.size(),f)==pending.size();ok=fclose(f)==0&&ok;if(ok){static unsigned told=0;if(told++<32)xbg_logf("NVN warm list appended bytes=%zu",pending.size());pending.clear();}}
// [ETERNAL] The list was written only from save_pipeline_cache (needs a pipeline that compiled >= 2 ms): records of pipelines the driver
// cache answered quickly, and every compute record, stayed in memory and were lost when the app was force-stopped. Every 60 presents now.
void tick(uint64_t presents){if(pending.empty() || presents<flush_frame+60)return;flush_frame=presents;flush();}
// gfx-shader-reuse：预热改写好的 SPIR-V，按着色器键留到 load_shader 取走（取走即删）；没用到的随 shutdown 释放。
// gfx-shader-reuse: SPIR-V the warm-up rewrote, kept by shader key until load_shader takes it (taking removes it); unused entries
// are freed at shutdown.
bool keep_rewritten=false;std::unordered_map<std::string,std::vector<uint32_t>> rewritten;
bool take_rewritten(const std::string &key,std::vector<uint32_t> &out){std::lock_guard<std::mutex> l(mu);auto it=rewritten.find(key);if(it==rewritten.end())return false;out.swap(it->second);rewritten.erase(it);return true;}
VkShaderModule load_module(const std::string &key){
    {std::lock_guard<std::mutex> l(mu);auto it=modules.find(key);if(it!=modules.end())return it->second;}
    // [ETERNAL gpu-ports] <bundle>!np: the vertex module without the gl_PointSize store (load_shader, DM_GFX_NO_PSIZE); everything below works on the bundle name
    std::string file=key;bool vnp=false;if(file.size()>3 && !file.compare(file.size()-3,3,"!np")){vnp=true;file.resize(file.size()-3);}
    if(vnp && !no_psize)return VK_NULL_HANDLE;
    FILE *f=fopen((std::string(cfg.shader_directory)+"/"+file+".xgs").c_str(),"rb");if(!f)return VK_NULL_HANDLE;
    fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);if(n<32 || n>16*1024*1024){fclose(f);return VK_NULL_HANDLE;}std::vector<uint8_t> b(static_cast<size_t>(n));bool ok=fread(b.data(),1,b.size(),f)==b.size();fclose(f);if(!ok)return VK_NULL_HANDLE;
    xbg_shader_header h;memcpy(&h,b.data(),sizeof(h));if(h.magic!=0x31534758 || h.version!=1 || h.spirv_bytes%4)return VK_NULL_HANDLE;
    size_t off=sizeof(h)+size_t(h.binding_count)*sizeof(xbg_shader_binding)+size_t(h.input_count)*4+h.c1_bytes;if(off+h.spirv_bytes!=b.size())return VK_NULL_HANDLE;
    std::vector<uint32_t> w(h.spirv_bytes/4);memcpy(w.data(),b.data()+off,h.spirv_bytes);spv_override(file,w);pipeguard::note_sha(file,w);
#ifdef DM_GAME_ETERNAL
    {std::vector<xbg_shader_binding> bs(h.binding_count);if(h.binding_count)memcpy(bs.data(),b.data()+sizeof(h),bs.size()*sizeof(xbg_shader_binding));uint32_t mask=0;if(!bindless::rewrite(bs.data(),uint32_t(bs.size()),w,mask,file.c_str()))return VK_NULL_HANDLE;}
#endif
    gscull_rewrite(w,h.stage,file.c_str(),"warm");lone_rewrite(w,h.stage,file.c_str(),"warm");early_tests_rewrite(w,h.stage,file.c_str());invariant_rewrite(w,h.stage,file.c_str());quad_rewrite(w,h.stage,file.c_str(),"warm");warp_rewrite(w,h.stage,file.c_str(),"warm");tidy_rewrite(w);
    if(vnp){std::vector<uint32_t> o;if(h.stage!=0 || !xbg_spirv_strip_pointsize(w.data(),w.size(),o))return VK_NULL_HANDLE;w.swap(o);}
    if(!vnp && (keep_rewritten || (compute_reuse && h.stage==5))){std::lock_guard<std::mutex> l(mu);rewritten.emplace(key,w);}
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};ci.codeSize=w.size()*4;ci.pCode=w.data();VkShaderModule m;if(vkCreateShaderModule(cfg.device,&ci,nullptr,&m)!=VK_SUCCESS)return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> l(mu);auto ins=modules.emplace(key,m);if(!ins.second){vkDestroyShaderModule(cfg.device,m,nullptr);return ins.first->second;}return m;
}
struct Reader{const uint32_t *w;size_t n,i=0;bool bad=false;uint32_t u(){if(i>=n){bad=true;return 0;}return w[i++];}uint64_t q(){uint64_t lo=u();return lo|(uint64_t(u())<<32);}float f(){uint32_t b=u();float x;memcpy(&x,&b,4);return x;}};
VkPipelineLayout make_layout(const uint32_t *w,uint32_t n){
    std::string k(reinterpret_cast<const char*>(w),size_t(n)*4);{std::lock_guard<std::mutex> l(mu);auto it=layouts.find(k);if(it!=layouts.end())return it->second;}
    Reader r{w,n};VkDescriptorSetLayoutCreateInfo s{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};s.flags=r.u();uint32_t nb=r.u();if(nb>4096)return VK_NULL_HANDLE;std::vector<VkDescriptorSetLayoutBinding> bs(nb);
    for(auto &b:bs){b.binding=r.u();b.descriptorType=VkDescriptorType(r.u());b.descriptorCount=r.u();b.stageFlags=r.u();}s.bindingCount=nb;s.pBindings=bs.data();
    VkPipelineLayoutCreateInfo p{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};p.flags=r.u();uint32_t sets=r.u(),np=r.u();
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] 2 sets: set 1 is the bindless pool mirror (descriptors_build patches the count into the definition)
    VkDescriptorSetLayout pool_layout=sets==2?bindless::layout():VK_NULL_HANDLE;if(sets==2 && !pool_layout)return VK_NULL_HANDLE;
    if((sets!=1 && sets!=2) || np>16 || r.bad)return VK_NULL_HANDLE;
#else
    if(sets!=1 || np>16 || r.bad)return VK_NULL_HANDLE;
#endif
    std::vector<VkPushConstantRange> pr(np);for(auto &x:pr){x.stageFlags=r.u();x.offset=r.u();x.size=r.u();}
    if(r.bad || r.i!=n)return VK_NULL_HANDLE;
    if(!layout_within_limits(bs.data(),nb,"warm list"))return VK_NULL_HANDLE;   // [ETERNAL] recorded under other limits: never live here
    VkDescriptorSetLayout sl;if(vkCreateDescriptorSetLayout(cfg.device,&s,nullptr,&sl)!=VK_SUCCESS)return VK_NULL_HANDLE;
    p.setLayoutCount=1;p.pSetLayouts=&sl;
#ifdef DM_GAME_ETERNAL
    VkDescriptorSetLayout two[2]={sl,pool_layout};if(sets==2){p.setLayoutCount=2;p.pSetLayouts=two;}
#endif
    p.pushConstantRangeCount=np;p.pPushConstantRanges=pr.data();VkPipelineLayout pl;if(vkCreatePipelineLayout(cfg.device,&p,nullptr,&pl)!=VK_SUCCESS){vkDestroyDescriptorSetLayout(cfg.device,sl,nullptr);return VK_NULL_HANDLE;}
    std::lock_guard<std::mutex> l(mu);set_layouts.push_back(sl);layouts.emplace(k,pl);return pl;
}
VkRenderPass make_pass(const uint32_t *w,uint32_t n){
    std::string k(reinterpret_cast<const char*>(w),size_t(n)*4);{std::lock_guard<std::mutex> l(mu);auto it=passes.find(k);if(it!=passes.end())return it->second;}
    Reader r{w,n};VkRenderPassCreateInfo p{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};p.flags=r.u();uint32_t na=r.u();if(na>9)return VK_NULL_HANDLE;std::vector<VkAttachmentDescription> a(na);
    for(auto &x:a){x.flags=r.u();x.format=VkFormat(r.u());x.samples=VkSampleCountFlagBits(r.u());x.loadOp=VkAttachmentLoadOp(r.u());x.storeOp=VkAttachmentStoreOp(r.u());x.stencilLoadOp=VkAttachmentLoadOp(r.u());x.stencilStoreOp=VkAttachmentStoreOp(r.u());x.initialLayout=VkImageLayout(r.u());x.finalLayout=VkImageLayout(r.u());}
    VkSubpassDescription s{};s.flags=r.u();s.pipelineBindPoint=VkPipelineBindPoint(r.u());uint32_t nc=r.u();if(nc>8)return VK_NULL_HANDLE;std::vector<VkAttachmentReference> c(nc);for(auto &x:c){x.attachment=r.u();x.layout=VkImageLayout(r.u());}
    VkAttachmentReference d{};bool hd=r.u()!=0;if(hd){d.attachment=r.u();d.layout=VkImageLayout(r.u());}
    uint32_t nd=r.u();if(nd>8)return VK_NULL_HANDLE;std::vector<VkSubpassDependency> dep(nd);for(auto &x:dep){x.srcSubpass=r.u();x.dstSubpass=r.u();x.srcStageMask=r.u();x.dstStageMask=r.u();x.srcAccessMask=r.u();x.dstAccessMask=r.u();x.dependencyFlags=r.u();}
    if(r.bad || r.i!=n)return VK_NULL_HANDLE;
    s.colorAttachmentCount=nc;s.pColorAttachments=c.data();s.pDepthStencilAttachment=hd?&d:nullptr;p.attachmentCount=na;p.pAttachments=a.data();p.subpassCount=1;p.pSubpasses=&s;p.dependencyCount=nd;p.pDependencies=dep.data();
    VkRenderPass rp;if(vkCreateRenderPass(cfg.device,&p,nullptr,&rp)!=VK_SUCCESS)return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> l(mu);auto ins=passes.emplace(k,rp);if(!ins.second){vkDestroyRenderPass(cfg.device,rp,nullptr);return ins.first->second;}return rp;
}
// [ETERNAL] Why a record did not build, and which one: warm_failed was a bare count (2 today = the two layouts over the device's
// dynamic-uniform limit). Each failure logs its shader keys and reason, the first 64.
thread_local char why[128]="record does not parse";
bool fail(const char *what,const char *arg=nullptr){snprintf(why,sizeof why,"%s%s%s",what,arg?" ":"",arg?arg:"");return false;}
std::atomic<uint64_t> fail_logged{0};
void note_failed(const Rec &rec,const char *where){
    if(++fail_logged>64)return;std::string ks;for(auto &k:rec.keys){if(!ks.empty())ks+='+';ks+=k;}
    xbg_logf("NVN warm build failed (%s) kind=%s keys=%s words=%zu: %s",where,rec.words.empty()?"?":rec.words[0]==2?"compute":"graphics",ks.c_str(),rec.words.size(),why);
}
bool build_cs(const Rec &rec){
    Reader r{rec.words.data(),rec.words.size()};r.u();
    if(!compute_on)return fail("DM_GFX_WARM_COMPUTE=0");
    uint32_t ln=r.u();if(r.i+ln>r.n)return false;VkPipelineLayout layout=make_layout(r.w+r.i,ln);r.i+=ln;if(!layout)return fail("layout");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.flags=r.u();ci.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;ci.stage.flags=r.u();ci.stage.stage=VkShaderStageFlagBits(r.u());const uint64_t id=r.q();
    if(r.bad || r.i!=r.n || rec.keys.size()!=1 || ci.stage.stage!=VK_SHADER_STAGE_COMPUTE_BIT || id!=fnv(rec.keys[0]))return false;
    const std::string &key=rec.keys[0];
    if(pipeguard::skipped_mt(key))return fail("listed in gfx-pipe-skip");   // a compute shader that killed or failed the driver's compiler: not built here either
    ci.stage.module=load_module(key);if(!ci.stage.module)return fail("shader module");ci.stage.pName="main";ci.layout=layout;
#ifdef DM_GAME_ETERNAL
    std::string gk;{const std::string *ks[1]={&key};gk=pipeguard::gkey(ks,1);}
    if(pipeguard::gskipped(gk))return fail("listed in gfx-gpipe-skip");
    pipeguard::gbegin(gk);   // per-thread in-flight marker: a compiler crash on a warm thread is found by the next boot like a graphics one
#endif
    if(pipe_stats)ci.flags|=VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    uint64_t c0=timing_clock();VkPipeline pl;VkResult made_=vkCreateComputePipelines(cfg.device,pipeline_cache,1,&ci,nullptr,&pl);
#ifdef DM_GAME_ETERNAL
    pipeguard::gend();
#endif
    if(made_!=VK_SUCCESS){char n[24];snprintf(n,sizeof n,"%d",int(made_));return fail("vkCreateComputePipelines result",n);}
    if(timing_clock()-c0>=compile_ns)++compiled;
    ++cs_built;std::string bytes(reinterpret_cast<const char*>(rec.words.data()),rec.words.size()*4);
    std::lock_guard<std::mutex> l(mu);if(!ready.emplace(bytes,pl).second)vkDestroyPipeline(cfg.device,pl,nullptr);return true;
}
bool build(const Rec &rec){
    Reader r{rec.words.data(),rec.words.size()};const uint32_t kind=r.u();snprintf(why,sizeof why,"record does not parse");if(kind==2)return build_cs(rec);if(kind!=1)return false;
    uint32_t ln=r.u();if(r.i+ln>r.n)return false;VkPipelineLayout layout=make_layout(r.w+r.i,ln);r.i+=ln;
    uint32_t pn=r.u();if(r.i+pn>r.n)return false;VkRenderPass pass=make_pass(r.w+r.i,pn);r.i+=pn;if(!layout || !pass)return fail(!layout?"layout":"render pass");
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};ci.flags=r.u();ci.subpass=r.u();uint32_t ns=r.u();if(ns>5 || ns!=rec.keys.size())return false;
    VkPipelineShaderStageCreateInfo st[5]{};for(uint32_t i=0;i<ns;i++){st[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;st[i].flags=r.u();st[i].stage=VkShaderStageFlagBits(r.u());uint64_t id=r.q();if(id!=fnv(rec.keys[i]))return false;st[i].module=load_module(rec.keys[i]);if(!st[i].module)return fail("shader module",rec.keys[i].c_str());st[i].pName="main";}
    VkPipelineVertexInputStateCreateInfo v{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};v.flags=r.u();uint32_t nvb=r.u();if(nvb>32)return false;std::vector<VkVertexInputBindingDescription> vb(nvb);for(auto &x:vb){x.binding=r.u();x.stride=r.u();x.inputRate=VkVertexInputRate(r.u());}
    uint32_t nva=r.u();if(nva>32)return false;std::vector<VkVertexInputAttributeDescription> va(nva);for(auto &x:va){x.location=r.u();x.binding=r.u();x.format=VkFormat(r.u());x.offset=r.u();}
    v.vertexBindingDescriptionCount=nvb;v.pVertexBindingDescriptions=vb.data();v.vertexAttributeDescriptionCount=nva;v.pVertexAttributeDescriptions=va.data();
    VkPipelineInputAssemblyStateCreateInfo a{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};a.flags=r.u();a.topology=VkPrimitiveTopology(r.u());a.primitiveRestartEnable=r.u();
    VkPipelineTessellationStateCreateInfo t{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};bool ht=r.u()!=0;if(ht){t.flags=r.u();t.patchControlPoints=r.u();}
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.flags=r.u();vp.viewportCount=r.u();vp.scissorCount=r.u();bool hv=r.u()!=0,hs=r.u()!=0;if(vp.viewportCount>16 || vp.scissorCount>16)return false;
    std::vector<VkViewport> vps(hv?vp.viewportCount:0);for(auto &x:vps){x.x=r.f();x.y=r.f();x.width=r.f();x.height=r.f();x.minDepth=r.f();x.maxDepth=r.f();}
    std::vector<VkRect2D> scs(hs?vp.scissorCount:0);for(auto &x:scs){x.offset.x=int32_t(r.u());x.offset.y=int32_t(r.u());x.extent.width=r.u();x.extent.height=r.u();}
    vp.pViewports=hv?vps.data():nullptr;vp.pScissors=hs?scs.data():nullptr;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.flags=r.u();rs.depthClampEnable=r.u();rs.rasterizerDiscardEnable=r.u();rs.polygonMode=VkPolygonMode(r.u());rs.cullMode=r.u();rs.frontFace=VkFrontFace(r.u());rs.depthBiasEnable=r.u();rs.depthBiasConstantFactor=r.f();rs.depthBiasClamp=r.f();rs.depthBiasSlopeFactor=r.f();rs.lineWidth=r.f();
    VkPipelineMultisampleStateCreateInfo m{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};m.flags=r.u();m.rasterizationSamples=VkSampleCountFlagBits(r.u());m.sampleShadingEnable=r.u();m.minSampleShading=r.f();m.alphaToCoverageEnable=r.u();m.alphaToOneEnable=r.u();bool hm=r.u()!=0;
    uint32_t mask[2]{};if(hm){if(m.rasterizationSamples>VK_SAMPLE_COUNT_64_BIT)return false;for(uint32_t i=0;i<(uint32_t(m.rasterizationSamples)+31)/32;i++)mask[i]=r.u();m.pSampleMask=mask;}
    auto stencil=[&](VkStencilOpState &s){s.failOp=VkStencilOp(r.u());s.passOp=VkStencilOp(r.u());s.depthFailOp=VkStencilOp(r.u());s.compareOp=VkCompareOp(r.u());s.compareMask=r.u();s.writeMask=r.u();s.reference=r.u();};
    VkPipelineDepthStencilStateCreateInfo d{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};d.flags=r.u();d.depthTestEnable=r.u();d.depthWriteEnable=r.u();d.depthCompareOp=VkCompareOp(r.u());{const char *e=getenv("DM_GFX_EQUAL_RELAX");const int rl=e?atoi(e):0;if(rl && d.depthTestEnable && d.depthCompareOp==VK_COMPARE_OP_EQUAL)d.depthCompareOp=rl==1?VK_COMPARE_OP_GREATER_OR_EQUAL:VK_COMPARE_OP_LESS_OR_EQUAL;}   /* [ETERNAL] DM_GFX_EQUAL_RELAX for warm pipelines too */d.depthBoundsTestEnable=r.u();d.stencilTestEnable=r.u();stencil(d.front);stencil(d.back);d.minDepthBounds=r.f();d.maxDepthBounds=r.f();
    VkPipelineColorBlendStateCreateInfo b{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};b.flags=r.u();b.logicOpEnable=r.u();b.logicOp=VkLogicOp(r.u());uint32_t nb=r.u();if(nb>8)return false;std::vector<VkPipelineColorBlendAttachmentState> ba(nb);
    for(auto &x:ba){x.blendEnable=r.u();x.srcColorBlendFactor=VkBlendFactor(r.u());x.dstColorBlendFactor=VkBlendFactor(r.u());x.colorBlendOp=VkBlendOp(r.u());x.srcAlphaBlendFactor=VkBlendFactor(r.u());x.dstAlphaBlendFactor=VkBlendFactor(r.u());x.alphaBlendOp=VkBlendOp(r.u());x.colorWriteMask=r.u();}
    b.attachmentCount=nb;b.pAttachments=ba.data();for(float &x:b.blendConstants)x=r.f();
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dy.flags=r.u();uint32_t nd=r.u();if(nd>64)return false;std::vector<VkDynamicState> ds(nd);for(auto &x:ds)x=VkDynamicState(r.u());dy.dynamicStateCount=nd;dy.pDynamicStates=ds.data();
    if(r.bad || r.i!=r.n)return false;
    ci.stageCount=ns;ci.pStages=st;ci.pVertexInputState=&v;ci.pInputAssemblyState=&a;ci.pTessellationState=ht?&t:nullptr;ci.pViewportState=&vp;ci.pRasterizationState=&rs;ci.pMultisampleState=&m;ci.pDepthStencilState=&d;ci.pColorBlendState=&b;ci.pDynamicState=&dy;ci.layout=layout;ci.renderPass=pass;
#ifdef DM_GAME_ETERNAL
    std::string gk;{const std::string *ks[5]={};for(uint32_t i=0;i<ns && i<5;i++)ks[i]=&rec.keys[i];gk=pipeguard::gkey(ks,ns<5?ns:5);}
    if(pipeguard::gskipped(gk))return fail("listed in gfx-gpipe-skip");
    pipeguard::gbegin(gk);
#endif
    if(pipe_stats)ci.flags|=VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;   // [perf4, from DOOM 2016 port] warm builds capture statistics too (DM_GFX_PIPE_STATS)
    uint64_t c0=timing_clock();VkPipeline pl;VkResult made_=vkCreateGraphicsPipelines(cfg.device,pipeline_cache,1,&ci,nullptr,&pl);
#ifdef DM_GAME_ETERNAL
    pipeguard::gend();
#endif
    if(made_!=VK_SUCCESS){char n[24];snprintf(n,sizeof n,"%d",int(made_));return fail("vkCreateGraphicsPipelines result",n);}
    if(timing_clock()-c0>=compile_ns)++compiled;
    std::string bytes(reinterpret_cast<const char*>(rec.words.data()),rec.words.size()*4);
    std::lock_guard<std::mutex> l(mu);if(!ready.emplace(bytes,pl).second)vkDestroyPipeline(cfg.device,pl,nullptr);return true;
}
void worker(){
    setpriority(PRIO_PROCESS,0,5); // below the game and graphics threads
    for(;;){if(stop.load())return;size_t i=next.fetch_add(1);if(i>=recs.size())return;uint64_t t0=timing_clock();if(build(recs[i]))++built;else{++failed;note_failed(recs[i],"list");}build_ns+=timing_clock()-t0;}
}
// Runtime builds for draws that may be skipped (gfx-async-pipelines): a blended draw that writes no depth, stencil or
// storage and counts no samples the game reads is skipped while one background thread builds its pipeline from the
// record the warm-up list keeps; a later frame takes it ready-made (take). The effect then appears a few frames late
// the first time, instead of the frame waiting 22-50 ms for the driver (OnePlus 13, new spell effects). Off unless the
// host asks (DM_GFX_ASYNC_PIPELINES; marker gfx-async-pipelines 1 / 0).
bool async_on=false;std::deque<Rec> async_q;std::unordered_set<std::string> async_pending,async_failed;std::condition_variable async_cv;std::thread async_thread;
std::atomic<uint64_t> async_built{0},async_skips{0};
void async_worker(){
    setpriority(PRIO_PROCESS,0,5);
    for(;;){Rec r;{std::unique_lock<std::mutex> l(mu);async_cv.wait(l,[]{return stop.load() || !async_q.empty();});if(stop.load())return;r=std::move(async_q.front());async_q.pop_front();}
        bool ok=build(r);if(ok)++async_built;else{++failed;note_failed(r,"async");}
        std::string bytes(reinterpret_cast<const char*>(r.words.data()),r.words.size()*4);std::lock_guard<std::mutex> l(mu);async_pending.erase(bytes);if(!ok)async_failed.insert(bytes);}
}
// Queue the build of this draw's pipeline (once); false when the caller should build it now: a module without a bundle key,
// a record that failed to build in the background before, or the warm-up threads stopped.
bool async_request(const VkGraphicsPipelineCreateInfo &ci,const XbgPipelineKey &key,const std::string &bytes){
    {std::lock_guard<std::mutex> l(mu);if(async_pending.count(bytes))return true;if(stop.load() || async_failed.count(bytes))return false;Rec r;
        for(uint32_t i=0;i<ci.stageCount;i++){auto it=ids.find(ci.pStages[i].module);if(it==ids.end())return false;r.keys.push_back(id_keys[it->second]);}
        r.words.assign(key.words,key.words+key.count);async_pending.insert(bytes);async_q.push_back(std::move(r));}
    if(!async_thread.joinable())async_thread=std::thread(async_worker);
    async_cv.notify_one();record(ci,key);return true;
}
// 首次启动还没有列表。这时随着色器发的种子（shaders/vk-pipeline-list.seed，用 dm/android/tools/merge_warm_lists.py 合并各设备的
// 列表而成）就成为列表，预热便在第一场战斗之前、而不是在战斗中建好那些设备见过的管线；设备建不了的记录在预热时失败（warm_failed）。
// A first launch has no list yet. A seed shipped with the shaders (shaders/vk-pipeline-list.seed, made from devices' lists
// with dm/android/tools/merge_warm_lists.py) then becomes the list, so the warm-up builds the pipelines those devices saw
// before the first fight instead of in it; records a device cannot build fail in the warm-up (warm_failed).
void seed(){
    const std::string list=list_path();if(FILE *f=fopen(list.c_str(),"rb")){fclose(f);return;}
    const std::string from=std::string(cfg.shader_directory)+"/vk-pipeline-list.seed";FILE *in=fopen(from.c_str(),"rb");if(!in)return;
    const std::string tmp=list+".tmp";FILE *out=fopen(tmp.c_str(),"wb");bool ok=out!=nullptr;size_t total=0;
    for(char buf[65536];ok;){size_t n=fread(buf,1,sizeof buf,in);if(!n)break;ok=fwrite(buf,1,n,out)==n;total+=n;}
    fclose(in);if(out)ok=fclose(out)==0 && ok;if(ok)ok=rename(tmp.c_str(),list.c_str())==0;if(!ok)remove(tmp.c_str());
    xbg_logf("NVN warm list seeded from %s bytes=%zu ok=%d",from.c_str(),total,int(ok));
}
void start(){
    {const char *e=getenv("DM_GFX_WARM_COMPUTE");compute_on=e?atoi(e)!=0:true;e=getenv("DM_GFX_WARM_COMPUTE_REUSE");compute_reuse=compute_on && (e?atoi(e)!=0:true);
     xbg_logf("NVN warm-up compute pipelines DM_GFX_WARM_COMPUTE=%d DM_GFX_WARM_COMPUTE_REUSE=%d",int(compute_on),int(compute_reuse));}
    seed();
    FILE *f=fopen(list_path().c_str(),"rb");if(f){fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);std::vector<uint8_t> b(n>0 && n<(64l<<20)?size_t(n):0);bool ok=b.empty() || fread(b.data(),1,b.size(),f)==b.size();fclose(f);
        size_t i=0;auto get=[&](uint32_t &v){if(i+4>b.size())return false;memcpy(&v,b.data()+i,4);i+=4;return true;};
        while(ok && i<b.size()){uint32_t magic,ns,count;if(!get(magic)||magic!=0x57504c58||!get(ns)||ns>5)break;Rec r;bool good=true;
            for(uint32_t s=0;s<ns && good;s++){uint32_t len;if(!get(len)||len>256||i+len>b.size()){good=false;break;}r.keys.emplace_back(reinterpret_cast<const char*>(b.data()+i),len);i+=len;}
            if(!good||!get(count)||count>XbgPipelineKey::Capacity||i+size_t(count)*4>b.size())break;r.words.resize(count);memcpy(r.words.data(),b.data()+i,size_t(count)*4);i+=size_t(count)*4;
            if((compute_on || r.words.empty() || r.words[0]!=2) && known.insert(std::string(reinterpret_cast<const char*>(r.words.data()),r.words.size()*4)).second)recs.push_back(std::move(r));}}
    {size_t cs=0;for(auto &x:recs)if(!x.words.empty() && x.words[0]==2)++cs;xbg_logf("NVN warm list=%zu enabled=%d compute=%zu",recs.size(),int(enabled),cs);}
    if(!enabled || recs.empty())return;stop=false;next=0;unsigned n=std::min<unsigned>(3,std::max(1u,std::thread::hardware_concurrency()/3));
    for(unsigned i=0;i<n;i++)threads.emplace_back(worker);
}
void shutdown(){{std::lock_guard<std::mutex> l(mu);stop=true;}async_cv.notify_all();for(auto &t:threads)if(t.joinable())t.join();threads.clear();if(async_thread.joinable())async_thread.join();std::lock_guard<std::mutex> l(mu);async_q.clear();async_pending.clear();async_failed.clear();
    for(auto &p:ready)vkDestroyPipeline(cfg.device,p.second,nullptr);ready.clear();for(auto &p:layouts)vkDestroyPipelineLayout(cfg.device,p.second,nullptr);layouts.clear();for(auto s:set_layouts)vkDestroyDescriptorSetLayout(cfg.device,s,nullptr);set_layouts.clear();
    for(auto &p:passes)vkDestroyRenderPass(cfg.device,p.second,nullptr);passes.clear();for(auto &m:modules)vkDestroyShaderModule(cfg.device,m.second,nullptr);modules.clear();ids.clear();id_keys.clear();recs.clear();known.clear();rewritten.clear();}
bool take(const std::string &bytes,VkPipeline &out){std::lock_guard<std::mutex> l(mu);auto it=ready.find(bytes);if(it==ready.end())return false;out=it->second;ready.erase(it);return true;}
}
// Diagnostic (marker gfx-pipe-stats, with the warm-up off): the driver's statistics of each pipeline as it is created, and
// the draws per frame of each pipeline over frames 3000-3059.
// [perf4, from DOOM 2016 port] DM_GFX_PIPE_STATS="from period" (env; "1" = "3000 1800"): the same statistics without the marker, with the warm-up on
// (warm builds get the capture flag too), logged not at creation but for the pipelines used in each 60-frame window starting
// at present `from` and every `period` presents after it: "NVN PSTAT use" (draws per frame, shaders, target size) for the
// top 60 by draws, and each such pipeline's "NVN PSTAT" statistics once. Summarise with tools/pstat_report.py.
PFN_vkGetPipelineExecutablePropertiesKHR pstat_props=nullptr;PFN_vkGetPipelineExecutableStatisticsKHR pstat_stats=nullptr;bool pipe_stats=false,pstat_logged=false,pstat_env=false;uint64_t pstat_from=3000,pstat_period=0;
std::unordered_set<VkPipeline> pstat_done;
struct PstatUse{uint64_t draws=0;std::string what;};std::unordered_map<VkPipeline,PstatUse> pstat_use;
std::string pstat_what(){std::string s;for(unsigned st=0;st<5;st++)if(state.shader[st]){if(!s.empty())s+=';';s+=std::to_string(st)+":"+state.shader[st]->key;}return s;}
void pstat_log(VkPipeline pl,const char *what_override=nullptr){
    VkPipelineInfoKHR pi{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};pi.pipeline=pl;uint32_t n=0;if(pstat_props(cfg.device,&pi,&n,nullptr)!=VK_SUCCESS)return;
    std::vector<VkPipelineExecutablePropertiesKHR> ex(n,VkPipelineExecutablePropertiesKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});pstat_props(cfg.device,&pi,&n,ex.data());
    for(uint32_t i=0;i<n;i++){VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};ei.pipeline=pl;ei.executableIndex=i;uint32_t m=0;pstat_stats(cfg.device,&ei,&m,nullptr);
        std::vector<VkPipelineExecutableStatisticKHR> st(m,VkPipelineExecutableStatisticKHR{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});pstat_stats(cfg.device,&ei,&m,st.data());
        std::string line;std::vector<std::string> parts;for(auto &x:st){if(line.size()>700){parts.push_back(line);line.clear();}char v[48];switch(x.format){case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR:snprintf(v,sizeof v,"%u",x.value.b32);break;case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR:snprintf(v,sizeof v,"%lld",(long long)x.value.i64);break;
                case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR:snprintf(v,sizeof v,"%llu",(unsigned long long)x.value.u64);break;default:snprintf(v,sizeof v,"%g",x.value.f64);}
            std::string name=x.name;for(auto &c:name)if(c==' ' || c=='=')c='_';line+=" "+name+"="+v;}
        std::string en=ex[i].name;for(auto &c:en)if(c==' ')c='_';
        // [perf4, from DOOM 2016 port] logcat cuts lines at ~1 KB: the statistics go out in chunks, each with the same header (pstat_report.py merges them)
        parts.push_back(line);for(auto &part:parts)xbg_logf("NVN PSTAT pipeline=%p what=%s exec=%u stages=%#x name=%s subgroup=%u%s",(void*)pl,what_override?what_override:pstat_what().c_str(),i,unsigned(ex[i].stages),en.c_str(),ex[i].subgroupSize,part.c_str());}
}
// 有的驱动在自己的着色器编译器里崩掉建管线的调用（Adreno 750：vkCreateComputePipelines 里 libllvm-qgl.so 段错误，
// 只碰流体模拟的一个计算着色器），有的直接报错（Adreno 650：-13）。建计算管线前把着色器键写进 gfx-pipe-inflight，建完删掉；
// 下次启动看到它还在，说明上次死在编译器里，就把这个键记进 gfx-pipe-skip，之后这条计算着色器的派发一律跳过（少一个特效，
// 不再每次启动都崩）。驱动报错的同样记下跳过。删掉 gfx-pipe-skip 即恢复。
// Some drivers crash inside their own shader compiler while building a pipeline (Adreno 750: a segfault in libllvm-qgl.so
// inside vkCreateComputePipelines, on one fluid-simulation compute shader only); others return an error (Adreno 650: -13).
// Before a compute pipeline is built its shader key is written to gfx-pipe-inflight and removed afterwards; if the next boot
// still finds it, the last one died in the compiler, so the key goes into gfx-pipe-skip and that compute shader's dispatches
// are skipped from then on (one effect fewer instead of a crash on every boot). A driver error is recorded the same way.
// Deleting gfx-pipe-skip restores them.
namespace pipeguard{
// [ETERNAL] Versioned lists (30.10). Each file starts with a header naming what its entries were found under:
//   # pipeguard v2 driver=<DM_VK_DRIVER | system> driverVersion=<hex> cache=<pipelineCacheUUID> translator=<sha of shaders/_chain.json | ->
// and holds `key \t reason \t unix time \t spv` lines, spv = SHA-256 (first 16 hex) of the bundle's SPIR-V as translated (after a
// gfx-spv override, before the runtime rewrites); a graphics entry's spv hashes its stages' ones in key order. A file whose
// header differs is renamed to <name>.stale, logged and not applied; an entry applies only while its shader's SPIR-V is the one
// it was recorded for, so a fixed translator pack retries it. gfx-lone-lane is per driver too (+drv(), as the skip lists).
// The inflight markers carry the spv as well; a death counts only for the SPIR-V that was being compiled, and only two dead
// boots in a row on the same key and spv record it (one may be the process killed mid-compile: MIUI cch-rec, force-stop).
std::unordered_map<std::string,std::string> skip;std::mutex skip_mu;std::once_flag load_once;std::unordered_set<std::string> told;   // [ETERNAL] skip_mu: the warm threads' skipped_mt vs record() writes
std::string base(){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');return cut==std::string::npos?dir:dir.substr(0,cut);}
// [ETERNAL] pipeguard lists are per Vulkan driver (DM_VK_DRIVER, the picker's adrenotools package; none = the system driver):
// a pipeline that kills Qualcomm's compiler may build fine on Turnip, and the other way round
std::string drv(){static std::string s;static bool done=false;if(!done){done=true;const char *e=getenv("DM_VK_DRIVER");if(e && *e){s="-";for(const char *c=e;*c;c++)s+=(isalnum((unsigned char)*c)||*c=='_'||*c=='.')?*c:'_';}}return s;}
std::string hex16(const void *data,size_t n){char out[17];xbg_sha256_hex16(data,n,out);return out;}
std::mutex sha_mu;std::unordered_map<std::string,std::string> shas;   // shader key -> spv
void note_sha(const std::string &key,const std::vector<uint32_t> &words){const std::string h=hex16(words.data(),words.size()*4);std::lock_guard<std::mutex> l(sha_mu);shas[key]=h;}
// The spv of a shader key: from a loader's note, else read from its bundle ("" when it has none)
std::string spv_of(const std::string &key){
    {std::lock_guard<std::mutex> l(sha_mu);auto f=shas.find(key);if(f!=shas.end())return f->second;}
    std::string h;
    if(FILE *f=fopen((std::string(cfg.shader_directory)+"/"+key+".xgs").c_str(),"rb")){fseek(f,0,SEEK_END);long n=ftell(f);rewind(f);
        if(n>=32 && n<=16*1024*1024){std::vector<uint8_t> b(static_cast<size_t>(n));if(fread(b.data(),1,b.size(),f)==b.size()){xbg_shader_header hd;memcpy(&hd,b.data(),sizeof(hd));
            const size_t off=sizeof(hd)+size_t(hd.binding_count)*sizeof(xbg_shader_binding)+size_t(hd.input_count)*4+hd.c1_bytes;
            if(hd.magic==0x31534758 && hd.spirv_bytes%4==0 && off+hd.spirv_bytes==b.size()){std::vector<uint32_t> w(hd.spirv_bytes/4);memcpy(w.data(),b.data()+off,hd.spirv_bytes);spv_override(key,w);h=hex16(w.data(),w.size()*4);}}}
        fclose(f);}
    std::lock_guard<std::mutex> l(sha_mu);shas[key]=h;return h;
}
std::string combo_spv(const std::string &gk){std::string all;size_t at=0;while(at<=gk.size()){size_t plus=gk.find('+',at);if(plus==std::string::npos)plus=gk.size();all+=spv_of(gk.substr(at,plus-at));all+='+';at=plus+1;}return hex16(all.data(),all.size());}
std::string header(){
    static const std::string h=[]{const char *e=getenv("DM_VK_DRIVER");char uuid[2*VK_UUID_SIZE+1];for(unsigned i=0;i<VK_UUID_SIZE;i++)snprintf(uuid+2*i,3,"%02x",properties.pipelineCacheUUID[i]);
        std::string tr="-";if(FILE *f=fopen((std::string(cfg.shader_directory)+"/_chain.json").c_str(),"rb")){std::string c;char buf[4096];size_t n;while((n=fread(buf,1,sizeof buf,f))>0)c.append(buf,n);fclose(f);if(!c.empty())tr=hex16(c.data(),c.size());}
        char line[256];snprintf(line,sizeof line,"# pipeguard v2 driver=%s driverVersion=%#x cache=%s translator=%s",e && *e?e:"system",properties.driverVersion,uuid,tr.c_str());return std::string(line);}();
    return h;
}
// Entries of a list file into `out` (key -> spv); a file under another header goes to .stale
void read_list(const std::string &path,std::unordered_map<std::string,std::string> &out){
    FILE *f=fopen(path.c_str(),"rb");if(!f)return;char line[1024];
    if(!fgets(line,sizeof line,f)){fclose(f);return;}line[strcspn(line,"\r\n")]=0;
    if(header()!=line){fclose(f);const std::string stale=path+".stale";remove(stale.c_str());const int r=rename(path.c_str(),stale.c_str());
        xbg_logf("NVN pipeguard %s was written under '%.160s', now '%s': moved to .stale (rc %d), not applied",path.c_str(),line,header().c_str(),r);return;}
    while(fgets(line,sizeof line,f)){line[strcspn(line,"\r\n")]=0;if(!*line || *line=='#')continue;char *tab=strchr(line,'\t');std::string spv;
        if(tab){*tab=0;const char *last=strrchr(tab+1,'\t');spv=last?last+1:"";}out[line]=spv;}
    fclose(f);
}
void append_list(const std::string &path,const std::string &key,const char *why,const std::string &spv){
    struct stat st{};const bool fresh=stat(path.c_str(),&st)!=0 || st.st_size==0;
    if(FILE *f=fopen(path.c_str(),"ab")){if(fresh)fprintf(f,"%s\n",header().c_str());std::string r=why;for(auto &c:r)if(c=='\t' || c=='\n' || c=='\r')c=' ';
        fprintf(f,"%s\t%s\t%lld\t%s\n",key.c_str(),r.c_str(),(long long)time(nullptr),spv.c_str());fclose(f);}
}
// marker line "key \t spv" -> (key, spv)
std::pair<std::string,std::string> marker(const char *line){std::string l=line;size_t t=l.find('\t');return t==std::string::npos?std::make_pair(l,std::string()):std::make_pair(l.substr(0,t),l.substr(t+1));}
bool lone_loaded=false;
void lone_load(){if(lone_loaded)return;lone_loaded=true;read_list(base()+"/gfx-lone-lane"+drv(),lone_keys);}
bool lone_listed(const std::string &key){
    std::string spv;{std::lock_guard<std::mutex> g(lone_mutex);lone_load();auto f=lone_keys.find(key);if(f==lone_keys.end())return false;spv=f->second;}
    return spv==spv_of(key);
}
// [DOOM] A compiler crash first moves the shader to gfx-lone-lane (rebuilt without subgroup operations, see lone_rewrite);
// only a shader that crashes again in that form (or has no subgroup operations, so the retry changes nothing) is skipped.
bool lone_first(const std::string &key,const char *why,const std::string &spv){
    std::lock_guard<std::mutex> g(lone_mutex);lone_load();
    auto f=lone_keys.find(key);if(f!=lone_keys.end() && f->second==spv)return false;
    append_list(base()+"/gfx-lone-lane"+drv(),key,why,spv);
    lone_keys[key]=spv;xbg_logf("NVN compute shader %s %s; retried without subgroup operations (gfx-lone-lane%s, spv %s)",key.c_str(),why,drv().c_str(),spv.c_str());return true;
}
void record(const std::string &key,const char *why,std::string spv=std::string(1,'\1')){
    if(spv.size()==1 && spv[0]=='\1')spv=spv_of(key);
    {auto f=skip.find(key);if(f!=skip.end() && f->second==spv)return;}
    if(lone_first(key,why,spv))return;
    {std::lock_guard<std::mutex> g(skip_mu);skip[key]=spv;}append_list(base()+"/gfx-pipe-skip"+drv(),key,why,spv);
    xbg_logf("NVN compute shader %s %s; its dispatches are skipped from now on (gfx-pipe-skip%s, spv %s)",key.c_str(),why,drv().c_str(),spv.c_str());
}
void load_now(){
    char line[512];read_list(base()+"/gfx-pipe-skip"+drv(),skip);
    const std::string inflight=base()+"/gfx-pipe-inflight"+drv();
    if(FILE *f=fopen(inflight.c_str(),"rb")){const bool got=fgets(line,sizeof line,f)!=nullptr;fclose(f);remove(inflight.c_str());
        // 要连着两次启动死在同一个着色器上才记下：一次可能只是建管线那几毫秒里进程正好被系统杀掉。
        // It takes two boots in a row dying on the same shader: once may just be the process being killed during those milliseconds.
        if(got){line[strcspn(line,"\r\n")]=0;const auto m=marker(line);const std::string suspect=base()+"/gfx-pipe-suspect"+drv();char prev[512]={0};
            if(FILE *g=fopen(suspect.c_str(),"rb")){if(!fgets(prev,sizeof prev,g))*prev=0;fclose(g);prev[strcspn(prev,"\r\n")]=0;}
            if(m.first.empty()){}
            else if(m.second!=spv_of(m.first)){remove(suspect.c_str());xbg_logf("NVN compute shader %s was being built when the last boot ended, with SPIR-V %s; it is %s now: not counted",m.first.c_str(),m.second.c_str(),spv_of(m.first).c_str());}
            else if(!strcmp(line,prev)){remove(suspect.c_str());record(m.first,"crashed the driver's shader compiler on two boots",m.second);}
            else{if(FILE *g=fopen(suspect.c_str(),"wb")){fprintf(g,"%s\n",line);fclose(g);}xbg_logf("NVN compute shader %s (spv %s) was being built when the last boot ended (suspect: recorded if the next boot dies on it too)",m.first.c_str(),m.second.c_str());}}}
    // Adreno 750 这一族上流体模拟的累加着色器每次都让编译器崩（#123、#153 两台机器），不必先崩两次。
    // On the Adreno 750 family the fluid-simulation accumulate shader crashes the compiler every time (#123, #153, two phones);
    // there is no need to crash twice first.
#ifndef DM_GAME_ETERNAL   // [ETERNAL] D2R's fluid shader and DOOM 2016's particle shader keys: no Eternal shader has them (they only cluttered its lists)
    if(properties.vendorID==0x5143){const int model=xbg_adreno_model(properties.deviceName);if(model>=750 && model<800)record("098a126f92bf533a","crashes the Adreno 750 shader compiler");
        // [DOOM] the GPU-particle compute shader (ballot + shuffle) segfaults the Adreno 750 compiler: lone-lane from the start
        lone_first("cec755c4e27678b5","crashes the Adreno 750 shader compiler",spv_of("cec755c4e27678b5"));}
#endif
    if(!skip.empty())xbg_logf("NVN compute shaders listed=%zu (gfx-pipe-skip%s; applied while their SPIR-V is unchanged)",skip.size(),drv().c_str());
}
void load(){std::call_once(load_once,load_now);}
bool skipped_mt(const std::string &key){load();std::string spv;{std::lock_guard<std::mutex> g(skip_mu);auto f=skip.find(key);if(f==skip.end())return false;spv=f->second;}return spv==spv_of(key);}   // [ETERNAL] warm threads (no `told` log, no unlocked map read)
bool skipped(const std::string &key){load();
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] A compute shader the warm threads died on (gfx-gpipe-skip, single-key entry) is not dispatched either: else the runtime build would crash the same compiler again
    if(gskipped(key)){if(told.insert(key).second)xbg_logf("NVN dispatch of compute shader %s skipped (gfx-gpipe-skip)",key.c_str());return true;}
#endif
    if(skip.empty())return false;auto f=skip.find(key);if(f==skip.end() || f->second!=spv_of(key))return false;if(told.insert(key).second)xbg_logf("NVN dispatch of compute shader %s skipped (gfx-pipe-skip)",key.c_str());return true;}
// 一个着色器第一次建成之后就不再写记号：同一着色器换布局再建不会走到编译器的另一条路，也省掉每次派发的文件操作。
// Once a shader has built once it is no longer marked: rebuilding it for another layout does not take the compiler down a
// different path, and dispatches do not pay for the file operations.
std::unordered_set<std::string> proven;bool marking=false;
void begin(const std::string &key){marking=!proven.count(key);if(marking)if(FILE *f=fopen((base()+"/gfx-pipe-inflight"+drv()).c_str(),"wb")){fprintf(f,"%s\t%s\n",key.c_str(),spv_of(key).c_str());fclose(f);}}
void end(const std::string &key,bool ok){if(!marking)return;marking=false;remove((base()+"/gfx-pipe-inflight"+drv()).c_str());if(ok)proven.insert(key);}
#ifdef DM_GAME_ETERNAL
// [ETERNAL] Graphics pipelines too: the Adreno compiler segfaulted while building one (libllvm-qgl.so, menu shell load). Every
// graphics build writes its sorted stage keys ("k1+k2") and their spv to gfx-gpipe-inflight-<tid> (builds run on several threads:
// draw path and warm-up workers) and removes it afterwards; a combination left by two dead boots in a row (gfx-gpipe-suspect holds
// the last boot's) goes into gfx-gpipe-skip, and draws with it are skipped from then on (the warm-up does not build it) while
// its SPIR-V stays the same. Deleting gfx-gpipe-skip restores them.
std::mutex gmu;std::unordered_map<std::string,std::string> gskip;std::unordered_map<std::string,bool> gdecided;bool gloaded=false;std::atomic<size_t> gskip_n{0};
std::string gkey(const std::string *const *keys,unsigned n){std::vector<std::string> v;for(unsigned i=0;i<n;i++)if(keys[i])v.push_back(*keys[i]);std::sort(v.begin(),v.end());std::string k;for(auto &x:v){if(!k.empty())k+='+';k+=x;}return k;}
std::atomic<bool> gloaded_a{false};   // [ETERNAL] set (release) once the lists are read: the per-draw check is one acquire load instead of a mutex lock
void gload(){
    if(gloaded_a.load(std::memory_order_acquire))return;
    std::lock_guard<std::mutex> l(gmu);if(gloaded)return;gloaded=true;const std::string dir=base();char line[1024];
    read_list(dir+"/gfx-gpipe-skip"+drv(),gskip);
    std::unordered_set<std::string> prev,next;const std::string suspect=dir+"/gfx-gpipe-suspect"+drv();
    if(FILE *f=fopen(suspect.c_str(),"rb")){while(fgets(line,sizeof line,f)){line[strcspn(line,"\r\n")]=0;if(*line)prev.insert(line);}fclose(f);}
    if(DIR *d=opendir(dir.c_str())){while(dirent *e=readdir(d)){{const std::string pre="gfx-gpipe-inflight"+drv()+"-";if(strncmp(e->d_name,pre.c_str(),pre.size()) || !isdigit((unsigned char)e->d_name[pre.size()]))continue;}const std::string path=dir+"/"+e->d_name;
        if(FILE *f=fopen(path.c_str(),"rb")){if(fgets(line,sizeof line,f)){line[strcspn(line,"\r\n")]=0;const auto m=marker(line);
            if(m.first.empty()){}
            else if(m.second!=combo_spv(m.first))xbg_logf("NVN graphics pipeline %s was being built when the last boot ended, with SPIR-V %s; it differs now: not counted",m.first.c_str(),m.second.c_str());
            else if(prev.count(line)){if(!gskip.count(m.first) || gskip[m.first]!=m.second){gskip[m.first]=m.second;append_list(dir+"/gfx-gpipe-skip"+drv(),m.first,"was being built when two boots in a row ended",m.second);
                xbg_logf("NVN graphics pipeline %s was being built when two boots in a row ended: its draws are skipped from now on (gfx-gpipe-skip%s)",m.first.c_str(),drv().c_str());}}
            else{next.insert(line);xbg_logf("NVN graphics pipeline %s (spv %s) was being built when the last boot ended (suspect: recorded if the next boot dies on it too)",m.first.c_str(),m.second.c_str());}}
            fclose(f);}remove(path.c_str());}closedir(d);}
    remove(suspect.c_str());if(!next.empty())if(FILE *f=fopen(suspect.c_str(),"wb")){for(auto &x:next)fprintf(f,"%s\n",x.c_str());fclose(f);}
    gskip_n=gskip.size();if(!gskip.empty())xbg_logf("NVN graphics pipelines listed=%zu (gfx-gpipe-skip%s; applied while their SPIR-V is unchanged)",gskip.size(),drv().c_str());
    gloaded_a.store(true,std::memory_order_release);
}
bool gskipped(const std::string &k){gload();if(!gskip_n)return false;std::lock_guard<std::mutex> l(gmu);auto f=gskip.find(k);if(f==gskip.end())return false;
    auto d=gdecided.find(k);if(d==gdecided.end())d=gdecided.emplace(k,f->second==combo_spv(k)).first;return d->second;}
std::string gpath(){return base()+"/gfx-gpipe-inflight"+drv()+"-"+std::to_string(gettid());}
void gbegin(const std::string &k){gload();if(FILE *f=fopen(gpath().c_str(),"wb")){fprintf(f,"%s\t%s\n",k.c_str(),combo_spv(k).c_str());fclose(f);}}
void gend(){remove(gpath().c_str());}
#endif
}
void pipeline_lookup(PipelineLease &out,const XbgPipelineKey &key,bool cacheable,const VkGraphicsPipelineCreateInfo *graphics,const VkComputePipelineCreateInfo *compute,bool may_skip=false){
    static std::string bytes;bytes.clear();   // reused key buffer (graphics thread only)
    if(cacheable){
        bytes.assign(reinterpret_cast<const char*>(key.words),size_t(key.count)*4);
        auto found=pipeline_objects.find(bytes);
        if(found!=pipeline_objects.end()){++pipeline_counts.hits;found->second.last_used=++pipeline_tick;out.pipeline=found->second.pipeline;return;}
        ++pipeline_counts.misses;
    }else ++pipeline_counts.bypass;
    if(graphics && cacheable && warm::take(bytes,out.pipeline)){++warm::hits;}
    // A draw that may be skipped gets no pipeline while its build is queued (warm::async_request); it is not cached.
    else if(graphics && cacheable && may_skip && warm::async_request(*graphics,key,bytes)){out.pipeline=VK_NULL_HANDLE;out.transient=true;++warm::async_skips;return;}
    else if(compute && cacheable && warm::compute_on && warm::take(bytes,out.pipeline)){++warm::cs_hits;}   // [ETERNAL] built ahead by the warm threads from the list
    else if(graphics){uint64_t t0=timing_clock();VkGraphicsPipelineCreateInfo g=*graphics;if(pipe_stats)g.flags|=VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
#ifdef DM_GAME_ETERNAL
        {const std::string *ks[5];for(unsigned i=0;i<5;i++)ks[i]=state.shader[i]?&state.shader[i]->key:nullptr;pipeguard::gbegin(pipeguard::gkey(ks,5));}
#endif
        VK(vkCreateGraphicsPipelines(cfg.device,pipeline_cache,1,&g,nullptr,&out.pipeline));
#ifdef DM_GAME_ETERNAL
        pipeguard::gend();
#endif
if(pipe_stats && !pstat_env)pstat_log(out.pipeline);uint64_t dt=timing_clock()-t0;if(dt>=compile_ns)++pipelines_unsaved;++warm::creates;warm::create_ns+=dt;++hud::pipelines;hud::pipeline_ns+=dt;warm::create_max_ns=std::max(warm::create_max_ns,dt);if(cacheable)warm::record(*graphics,key);}
    else{uint64_t t0=timing_clock();VkComputePipelineCreateInfo cc=*compute;if(pipe_stats)cc.flags|=VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;const std::string &shader_key=state.shader[5]->key;pipeguard::begin(shader_key);const VkResult made=vkCreateComputePipelines(cfg.device,pipeline_cache,1,&cc,nullptr,&out.pipeline);pipeguard::end(shader_key,made==VK_SUCCESS);if(made!=VK_SUCCESS){char why[64];snprintf(why,sizeof why,"failed to build (result=%d)",int(made));pipeguard::record(shader_key,why);out.pipeline=VK_NULL_HANDLE;out.transient=true;return;}++pipelines_unsaved;++hud::pipelines;{const uint64_t dt=timing_clock()-t0;hud::pipeline_ns+=dt;++warm::cs_creates;warm::cs_create_ns+=dt;warm::cs_create_max_ns=std::max(warm::cs_create_max_ns,dt);}if(cacheable)warm::record_cs(*compute,key);if(pipe_stats)pstat_log(out.pipeline,("5:"+shader_key).c_str());}   // [ETERNAL] its own key: pstat_what lists the graphics stages (stale VS/FS)
    if(!cacheable){out.transient=true;return;}
    if(pipeline_objects.size()==pipeline_object_limit){
        // All prior draws/dispatches waited their fence. This lookup occurs
        // before binding the current pipeline; no retained entry is in flight.
        auto oldest=std::min_element(pipeline_objects.begin(),pipeline_objects.end(),[](const auto &a,const auto &b){return a.second.last_used<b.second.last_used;});
        {VkPipeline old=oldest->second.pipeline;retire_handle([old]{vkDestroyPipeline(cfg.device,old,nullptr);});for(auto f=pipeline_fast.begin();f!=pipeline_fast.end();)if(f->second==old)f=pipeline_fast.erase(f);else ++f;pipe_memo_valid=false;}pipeline_objects.erase(oldest);++pipeline_counts.evictions;
    }
    pipeline_objects.emplace(std::string(bytes),PipelineEntry{out.pipeline,++pipeline_tick});
}
void clear_pipeline_objects(){for(auto &p:pipeline_objects)vkDestroyPipeline(cfg.device,p.second.pipeline,nullptr);pipeline_objects.clear();pipeline_fast.clear();pipe_memo_valid=false;}
struct PipelineDefinition {
    std::vector<uint32_t> words;bool valid=false;
    void assign(const XbgPipelineKey &k,bool ok){valid=ok && k.valid;if(valid)words.assign(k.words,k.words+k.count);}
    XbgPipelineKeyView view()const{return {words.data(),uint32_t(words.size()),valid};}
};
// Descriptor set layouts, pipeline layouts and samplers are immutable for a
// given binding list / sampler state, so they are created once and cached.
// Descriptor sets come from per-slot pools that are reset after the slot fence.
struct LayoutEntry {VkDescriptorSetLayout layout{};VkPipelineLayout pipeline_layout{};PipelineDefinition definition;VkDescriptorUpdateTemplate tmpl{};std::vector<uint64_t> tmpl_sig;bool pool=false;};   // pool: [ETERNAL] set 1 = the slot's bindless pool mirror
// One descriptor payload slot for update templates (image/buffer info or texel view).
union DescEntry{VkDescriptorImageInfo image;VkDescriptorBufferInfo buffer;VkBufferView view;};

std::map<std::vector<uint32_t>,LayoutEntry> layout_cache;
std::map<std::array<const void*,7>,LayoutEntry*> shader_layouts; // shader set -> layout (bindings are immutable per shader)
std::map<std::array<uint32_t,17>,VkSampler> sampler_cache;
Arena static_arena; // never reset: immutable per-shader c1 constants
std::map<std::pair<float,float>,Buffer> support_static; // support block per viewport size (contents depend on it only)
Buffer zero_ssbo_static{};   // [ETERNAL] A3: the zero buffer of a UBO-addressed SSBO without a range (read-only shaders): one immutable buffer, so a memoized set may hold it across frames
struct SamplerFastKey{std::array<uint32_t,11> w;bool operator==(const SamplerFastKey &o)const{return w==o.w;}};
struct SamplerFastHash{size_t operator()(const SamplerFastKey &k)const{uint64_t h=1469598103934665603ull;for(uint32_t v:k.w){h^=v;h*=1099511628211ull;}return size_t(h);}};
std::unordered_map<SamplerFastKey,VkSampler,SamplerFastHash> sampler_fast;
#ifdef DM_GAME_ETERNAL
namespace bindless{void invalidate();}
#endif
void clear_descriptor_caches(){
#ifdef DM_GAME_ETERNAL
    bindless::invalidate();   // its samplers die with sampler_cache below
#endif
    sampler_fast.clear();pipeline_fast.clear();pipe_memo_valid=false;
    for(auto &l:layout_cache){if(l.second.tmpl)vkDestroyDescriptorUpdateTemplate(cfg.device,l.second.tmpl,nullptr);vkDestroyPipelineLayout(cfg.device,l.second.pipeline_layout,nullptr);vkDestroyDescriptorSetLayout(cfg.device,l.second.layout,nullptr);}layout_cache.clear();shader_layouts.clear();
    for(auto &x:sampler_cache)vkDestroySampler(cfg.device,x.second,nullptr);sampler_cache.clear();
    static_arena.release();support_static.clear();zero_ssbo_static=Buffer{};
}
VkDescriptorSet allocate_set(VkDescriptorSetLayout layout){
    Slot &s=recording_slot();
    for(;;){
        if(s.pool_next==s.pools.size()){
            std::vector<VkDescriptorPoolSize> sizes;for(uint32_t t=0;t<=VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;t++)sizes.push_back({VkDescriptorType(t),t==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER||t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER||t==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC||t==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER?16384u:2048u});
            VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};ci.maxSets=2048;ci.poolSizeCount=sizes.size();ci.pPoolSizes=sizes.data();
            VkDescriptorPool pool;VK(vkCreateDescriptorPool(cfg.device,&ci,nullptr,&pool));s.pools.push_back(pool);
        }
        // Sets are allocated 16 at a time per layout and handed out from a per-slot spare list.
        auto &spare=s.spare_sets[layout];auto &used=s.used_sets[layout];if(!spare.empty()){VkDescriptorSet set=spare.back();spare.pop_back();used.push_back(set);return set;}
        VkDescriptorSetLayout layouts[16];for(auto &l:layouts)l=layout;VkDescriptorSet sets[16]{};
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=s.pools[s.pool_next];ai.descriptorSetCount=16;ai.pSetLayouts=layouts;
        VkResult r=vkAllocateDescriptorSets(cfg.device,&ai,sets);
        if(r!=VK_SUCCESS){ai.descriptorSetCount=1;r=vkAllocateDescriptorSets(cfg.device,&ai,sets);if(r==VK_SUCCESS){used.push_back(sets[0]);return sets[0];}}
        else{spare.insert(spare.end(),sets+1,sets+16);used.push_back(sets[0]);return sets[0];}
        if(r==VK_ERROR_OUT_OF_POOL_MEMORY || r==VK_ERROR_FRAGMENTED_POOL){++s.pool_next;continue;}
        check(r,"vkAllocateDescriptorSets");
    }
}
struct Descriptors {
    const LayoutEntry *entry=nullptr;VkDescriptorSet set{};VkPipelineLayout pipeline_layout{};std::vector<uint32_t> dynamic_offsets;
    std::vector<Buffer> buffers;std::vector<VkBufferView> buffer_views; // buffers: reserved up front, pointers stay valid
    std::vector<std::pair<std::pair<uint64_t,uint64_t>,Buffer*>> storage; // alias lookup for storage bindings
    std::vector<std::pair<std::pair<uint64_t,uint64_t>,Buffer*>> written; // ranges the GPU may write
    struct InputImage {Image *image;view_t view;bool has_view;std::string label;std::shared_ptr<Image> owner;Image *original;uint32_t binding;}; // owner survives capture readback slot retirement; feedback scratch is persistent
    std::vector<InputImage> capture_inputs;
    struct InputBuffer {VkBuffer buffer;VkDeviceSize offset;size_t descriptor_bytes,available;std::string label;};
    std::vector<InputBuffer> capture_buffers; // actual bound source, copied before any descriptor retirement
    ~Descriptors(){for(auto x:buffer_views)vkDestroyBufferView(cfg.device,x,nullptr);}
    Buffer *keep(const Buffer &b){need(buffers.size()<buffers.capacity(),"Descriptor buffer reservation exceeded");buffers.push_back(b);return &buffers.back();}
    bool needs_writeback()const{return !written.empty();}
    void defer_writeback(){const void *slot=&slots[slot_index];
        if((gscull_mask()&0x100) && state.shader[3]){if(gscull_ranges.size()>8192)gscull_ranges.clear();for(auto &v:written)gscull_ranges[v.first.first]=v.first.second;}
        for(auto &v:written){alias_check(v.first.first,v.first.second,"storage-writeback");if(draw_detail)draw_timing.storage(v.first.second);snapshot_invalidate(v.first.first,v.first.second);pending_writebacks.push_back({v.first.first,v.first.second,*v.second,slot});wb_box.add(v.first.first,v.first.second);}}
    void writeback(){for(auto &v:written){if(draw_detail)draw_timing.storage(v.first.second);v.second->invalidate();invalidate_cpu_range(v.first.first,v.first.second);memcpy(reinterpret_cast<void*>(v.first.first),v.second->mapped,v.first.second);}}
    void capture_read_images(){for(auto &i:capture_inputs)capture_image(*i.image,i.has_view?&i.view:nullptr,i.label.c_str(),"post-draw",i.binding);}
};
void capture_read_buffers(const std::vector<Descriptors::InputBuffer> &inputs){
    struct Staged {Descriptors::InputBuffer input;Buffer staging;size_t bytes;};std::vector<Staged> staged;
    uint64_t reserved=0;const uint64_t available=capture_limit-capture.bytes;
    for(const auto &input:inputs){
        const uint64_t bytes=std::min<uint64_t>({input.descriptor_bytes,input.available,16ull*1024*1024,available-reserved});
        if(!bytes || staged.size()>=256){capture_log("SKIP label=%s reason=descriptor-buffer-budget",input.label.c_str());continue;}
        Buffer staging=readback_buffer(size_t(bytes));Commands command;VkBufferCopy copy{input.offset,staging.offset,bytes};
        vkCmdCopyBuffer(command.command,input.buffer,staging.buffer,1,&copy);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=staging.buffer;host.offset=staging.offset;host.size=bytes;
        vkCmdPipelineBarrier(command.command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);command.finish();
        staged.push_back({input,staging,size_t(bytes)});reserved+=bytes;
    }
    // The caller has already deferred every descriptor writeback. resolve_pending copies them before publishing events;
    // its CPU copies do not allocate or reuse these staging arenas. Export immediately, before any image readback.
    if(!pending_writebacks.empty() || !pending_reports.empty())resolve_pending();else gpu_sync(perf.sync_readback);
    for(auto &s:staged){s.staging.invalidate();capture_log("BUFFER label=%s phase=post-draw gpuCopy=1 buffer=%p bufferOffset=%llu descriptorBytes=%zu copiedBytes=%zu truncated=%u",s.input.label.c_str(),(void*)s.input.buffer,(unsigned long long)s.input.offset,s.input.descriptor_bytes,s.bytes,s.bytes!=s.input.descriptor_bytes);capture_data(s.input.label.c_str(),s.staging.mapped,s.bytes);}
}
// A selected compute dispatch needs its input BEFORE the kernel clears it. Queue
// both copies around the dispatch without a fence in between: synchronizing the
// PRE copy would retire d/c.command and could change the indirect execution path.
struct ComputeCapture {
    struct Staged {Descriptors::InputBuffer input;Buffer staging;size_t bytes;std::string phase,label;};
    std::vector<Staged> staged;uint64_t reserved=0;
};
bool capture_compute_collect_buffers=false; // metadata only; preserve normal storage-chain/pro-copy selection
void capture_compute_stage(ComputeCapture &batch,VkCommandBuffer command,const std::vector<Descriptors::InputBuffer> &inputs,const char *phase){
    const uint64_t available=capture.bytes<capture_limit?capture_limit-capture.bytes:0;
    full_barrier(command);
    for(const auto &input:inputs){
        const uint64_t left=batch.reserved<available?available-batch.reserved:0;
        const uint64_t bytes=std::min<uint64_t>({input.descriptor_bytes,input.available,16ull*1024*1024,left});
        if(!bytes || batch.staged.size()>=512){capture_log("SKIP label=%s phase=%s reason=descriptor-buffer-budget",input.label.c_str(),phase);continue;}
        Buffer staging=readback_buffer(size_t(bytes));VkBufferCopy copy{input.offset,staging.offset,bytes};
        vkCmdCopyBuffer(command,input.buffer,staging.buffer,1,&copy);
        VkBufferMemoryBarrier host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};host.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;host.dstAccessMask=VK_ACCESS_HOST_READ_BIT;host.srcQueueFamilyIndex=host.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;host.buffer=staging.buffer;host.offset=staging.offset;host.size=bytes;
        vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,0,nullptr,1,&host,0,nullptr);
        batch.staged.push_back({input,staging,size_t(bytes),phase,std::string(phase)+"-"+input.label});batch.reserved+=bytes;
    }
    full_barrier(command);
}
void capture_compute_export(ComputeCapture &batch){
    // d.defer_writeback() must precede this fence. As in the draw reader above,
    // export before any new arena allocations can reuse the retired staging.
    if(!pending_writebacks.empty() || !pending_reports.empty())resolve_pending();else gpu_sync(perf.sync_readback);
    for(auto &s:batch.staged){s.staging.invalidate();capture_log("BUFFER label=%s phase=%s gpuCopy=1 buffer=%p bufferOffset=%llu descriptorBytes=%zu copiedBytes=%zu truncated=%u",s.label.c_str(),s.phase.c_str(),(void*)s.input.buffer,(unsigned long long)s.input.offset,s.input.descriptor_bytes,s.bytes,s.bytes!=s.input.descriptor_bytes);capture_data(s.label.c_str(),s.staging.mapped,s.bytes);}
}
// Per-draw descriptor records were one make_shared + vector reservations each (≈1800/frame, slow musl malloc). They live
// until the slot's fence like before, then return to a free list with their capacity.
std::vector<std::unique_ptr<Descriptors>> desc_all;std::vector<Descriptors*> desc_free;
Descriptors &acquire_descriptors(){
    Descriptors *d;if(desc_free.empty()){desc_all.push_back(std::make_unique<Descriptors>());d=desc_all.back().get();}else{d=desc_free.back();desc_free.pop_back();}
    recording_slot().desc_used.push_back(d);return *d;
}
void release_descriptors(Slot &s){
    for(Descriptors *d:s.desc_used){for(auto x:d->buffer_views)vkDestroyBufferView(cfg.device,x,nullptr);
        d->entry=nullptr;d->set=VK_NULL_HANDLE;d->pipeline_layout=VK_NULL_HANDLE;d->dynamic_offsets.clear();d->buffers.clear();d->buffer_views.clear();d->storage.clear();d->written.clear();d->capture_inputs.clear();d->capture_buffers.clear();
        desc_free.push_back(d);}
    s.desc_used.clear();
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL] A GPU submission inside descriptors() (cpu_access -> resolve_pending -> gpu_sync of a storage binding whose range
// has pending GPU writes of this very submission; snapshot / uniform_snapshot / get_image_read the same way) ends and, waiting,
// retires the slot the build records into: release_descriptors resets the Descriptors being filled (to desc_free), the stream /
// readback arenas the build allocated from are reset, slot_index flips (desc_memo now names the other slot's map, whose frame-local
// entries desc_memo_reset just erased), img_cache is cleared and the Commands' command buffer is submitted. Nothing of the build
// is worth keeping then: after every call that can submit, the build checks desc_abandon() and, when the slot serial moved since
// the outermost descriptors() entry, drops what it made and returns with out.entry = null. descriptors_stable then rebuilds in the
// new slot (fresh Descriptors, fresh command buffer); that pass finds the pending results resolved and normally does not submit.
// Release: the abandoned Descriptors object stays owned by the slot it was acquired on (desc_used), which already released it
// (wait) or releases it at its retire; desc_abandon only empties it so no stale buffer / written range survives in it.
uint64_t desc_serial0=0,desc_abandons=0;bool desc_abandoned=false;
// Writebacks the storage chain (descriptors_build) took out of pending_writebacks: the abandoned draw never runs, so the
// result of the earlier draw they hold must still reach guest memory.
std::vector<PendingWriteback> desc_chained;
bool desc_abandon(Descriptors &out){
    if(!in_descriptors || slot_serial==desc_serial0)return false;
    for(auto x:out.buffer_views)vkDestroyBufferView(cfg.device,x,nullptr);
    out.entry=nullptr;out.set=VK_NULL_HANDLE;out.pipeline_layout=VK_NULL_HANDLE;out.dynamic_offsets.clear();out.buffers.clear();out.buffer_views.clear();out.storage.clear();out.written.clear();out.capture_inputs.clear();out.capture_buffers.clear();
    if(desc_abandoned)return true;
    desc_abandoned=true;++desc_abandons;size_t applied=0,requeued=0;
    for(auto &w:desc_chained){const Slot *s=static_cast<const Slot*>(w.slot);
        if(s->pending || s->recording){pending_writebacks.push_back(w);wb_box.add(w.addr,w.bytes);++requeued;continue;}   // still in flight: its retire applies it (newest for the range: at the end)
        // Retired (the waiting submission): its readback arena was reset but not reused (the slot does not record yet), apply as resolve_pending does.
        const bool was=resolving_pending;resolving_pending=true;w.buffer.invalidate();invalidate_cpu_range(w.addr,w.bytes);memcpy(reinterpret_cast<void*>(w.addr),w.buffer.mapped,w.bytes);resolving_pending=was;++applied;}
    desc_chained.clear();
    if(desc_abandons<=16 || (desc_abandons&255)==0)xbg_logf("NVN descriptors abandoned: submission inside the build (site=%d serial %llu -> %llu), chained writebacks applied=%zu requeued=%zu (total %llu)",
        desc_submit_site,(unsigned long long)desc_serial0,(unsigned long long)slot_serial,applied,requeued,(unsigned long long)desc_abandons);
    return true;
}
#define DESC_ABANDON(out) desc_abandon(out)
#else
#define DESC_ABANDON(out) false
#endif
// Fast path (iOS: samplers fetched directly instead of re-deriving per draw): raw NVN parameters +
// view format -> VkSampler, before the full conversion/validation below.
VkSampler sampler_slow(const samp_par &p,Image &im,VkFormat viewed,bool integer_border);
// Depth compare follows the instruction, not the NVN sampler. Maxwell applies the TSC's depth compare only in TEX.DC; id Tech 7
// pairs compare samplers with colour textures in plain samples (bindless pool samplers, view RGBA8 in the log). Vulkan allows a
// compare sampler only with Dref instructions: Adreno takes the compare from the sampler state and compares a plain sample against
// whatever sits in the next coordinate register (0/1 texels: posterized lighting, flat white / black patches). So: pool sampler
// arrays (no shader samples Dref through them, checked over all 3758 retail bundles) and non-depth bindings get compare off, depth
// (Dref) bindings get it on. DM_GFX_COMPARE_BY_USE=0 restores the sampler's own mode.
inline void compare_for_use(samp_par &p,bool dref){
    static const int on=[]{const char *e=getenv("DM_GFX_COMPARE_BY_USE");int v=e?atoi(e):1;xbg_logf("NVN DM_GFX_COMPARE_BY_USE=%d",v);return v;}();
    if(!on)return;
    static std::atomic<unsigned> dropped{0},forced{0};
    if(dref && !p.cmp_mode){p.cmp_mode=1;if(p.cmp_func<2 || p.cmp_func>8)p.cmp_func=4;   // NVN NEVER / unset -> LEQUAL
        if(forced++<8)xbg_logf("NVN sampler: Dref binding with a non-compare sampler: compare on (func %u)",unsigned(p.cmp_func));}
    else if(!dref && p.cmp_mode){p.cmp_mode=0;if(dropped++<4)xbg_logf("NVN sampler: compare sampler in a plain sample: compare off (func %u)",unsigned(p.cmp_func));}
}
VkSampler sampler(const samp_par &input,Image &im,VkFormat viewed,bool integer_border){
#ifdef DM_GAME_DOOM
    // [DOOM] Integer views (stencil texturing, integer formats) cannot be filtered linearly in Vulkan: NVN ignores the filter there, do the same
    samp_par p=input;if(integer_border){p.magf=0;p.minf=p.minf<2?0:2;}
#else
    const samp_par &p=input;
#endif
    auto bits=[](float f){uint32_t u;memcpy(&u,&f,4);return u;};
    SamplerFastKey k{{uint32_t(p.minf)|uint32_t(p.magf)<<8|uint32_t(p.ws)<<16|uint32_t(p.wt)<<24,uint32_t(p.wr)|uint32_t(p.cmp_mode)<<8|uint32_t(p.cmp_func)<<16|uint32_t(integer_border)<<24|uint32_t(p.reduction&3)<<30,
        bits(p.lod_min),bits(p.lod_max),bits(p.lod_bias),bits(p.aniso),bits(p.border[0]),bits(p.border[1]),bits(p.border[2]),bits(p.border[3]),uint32_t(viewed)}};
    auto it=sampler_fast.find(k);if(it!=sampler_fast.end())return it->second;
    VkSampler out=sampler_slow(p,im,viewed,integer_border);sampler_fast.emplace(k,out);return out;
}
VkSampler sampler_slow(const samp_par &p,Image &im,VkFormat viewed,bool integer_border){
    xbg_nvn_sampler_desc input{p.minf,p.magf,p.ws,p.wt,p.wr,p.cmp_mode,p.cmp_func,p.lod_min,p.lod_max,p.lod_bias,p.aniso,{p.border[0],p.border[1],p.border[2],p.border[3]}};
    xbg_sampler_limits limits{cfg.enabled_core.samplerAnisotropy,sampler_mirror_clamp_enabled,VkBool32(integer_border),properties.limits.maxSamplerAnisotropy,properties.limits.maxSamplerLodBias};
    VkSamplerCreateInfo s{};int result=xbg_sampler_from_nvn(&input,&limits,&s);
    if(result)xbg_fatalf("NVN sampler %s result=%d min=%u mag=%u wrap=%u/%u/%u lod=%g/%g bias=%g aniso=%g compare=%u/%u border=%g,%g,%g,%g texture=%llu format=%#x vk=%u mirrorEnabled=%u",xbg_sampler_error(result),result,p.minf,p.magf,p.ws,p.wt,p.wr,p.lod_min,p.lod_max,p.lod_bias,p.aniso,p.cmp_mode,p.cmp_func,p.border[0],p.border[1],p.border[2],p.border[3],(unsigned long long)im.source.serial,im.source.d.format,unsigned(viewed),sampler_mirror_clamp_enabled);
    const VkFormatProperties &fp=format_properties(viewed);
    if((s.minFilter==VK_FILTER_LINEAR || s.magFilter==VK_FILTER_LINEAR) && !(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT))xbg_fatalf("NVN sampler linear filtering unsupported min=%u mag=%u compare=%u/%u format=%#x vk=%u optimalFeatures=%#x texture=%llu decoded=%d imfmt=%u",p.minf,p.magf,p.cmp_mode,p.cmp_func,im.source.d.format,unsigned(viewed),fp.optimalTilingFeatures,(unsigned long long)im.source.serial,int(im.decoded),unsigned(im.fmt));
    need(s.pNext==nullptr,"Unexpected sampler extension chain");
    // [perf5, from DOOM 2016 port] DM_GFX_ANISO_MAX=<n> (default 0 = the game's value): cap the anisotropy of every sampler (1 = off); the game's
    // own values are logged once per distinct sampler (NVN sampler created ... aniso=).
    {static int cap=-1;if(cap<0){const char *e=getenv("DM_GFX_ANISO_MAX");cap=e?atoi(e):0;xbg_logf("NVN DM_GFX_ANISO_MAX=%d",cap);}
     if(cap>0 && s.anisotropyEnable && s.maxAnisotropy>float(cap)){s.maxAnisotropy=float(cap);if(cap<=1)s.anisotropyEnable=VK_FALSE;}
     static unsigned logged=0;if(logged++<64)xbg_logf("NVN sampler created min=%u mag=%u mip=%u aniso=%g->%s%g lodbias=%g lod=%g/%g compare=%u view_vk=%u",p.minf,p.magf,unsigned(s.mipmapMode),p.aniso,s.anisotropyEnable?"":"off/",s.maxAnisotropy,p.lod_bias,p.lod_min,p.lod_max,p.cmp_mode,unsigned(viewed));}
    // Min / max reduction (NVN SamplerBuilderSetReductionFilter): needs samplerFilterMinmax and the view format's MINMAX feature, else average (logged once)
    VkSamplerReductionModeCreateInfo reduction{VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO};uint32_t reduction_key=0;
    if(p.reduction==1 || p.reduction==2){
        if(sampler_minmax_enabled && (fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_MINMAX_BIT)){reduction.reductionMode=p.reduction==1?VK_SAMPLER_REDUCTION_MODE_MIN:VK_SAMPLER_REDUCTION_MODE_MAX;s.pNext=&reduction;reduction_key=p.reduction;}
        else{static unsigned notes=0;if(notes++<4)xbg_logf("NVN sampler reduction %u unavailable (minmaxEnabled=%u vk=%u features=%#x): sampled as average",p.reduction,sampler_minmax_enabled,unsigned(viewed),fp.optimalTilingFeatures);}
    }
    auto bits=[](float f){uint32_t u;memcpy(&u,&f,4);return u;};
    std::array<uint32_t,17> key{s.flags,uint32_t(s.magFilter),uint32_t(s.minFilter),uint32_t(s.mipmapMode),uint32_t(s.addressModeU),uint32_t(s.addressModeV),uint32_t(s.addressModeW),bits(s.mipLodBias),s.anisotropyEnable,bits(s.maxAnisotropy),s.compareEnable,uint32_t(s.compareOp),bits(s.minLod),bits(s.maxLod),uint32_t(s.borderColor),s.unnormalizedCoordinates,reduction_key};
    auto it=sampler_cache.find(key);if(it!=sampler_cache.end())return it->second;
    VkSampler out;VK(vkCreateSampler(cfg.device,&s,nullptr,&out));sampler_cache.emplace(key,out);return out;
}
void capture_sampler_info(VkSampler sampler,unsigned stage,unsigned binding,int sid){
    if(!capture_details_enabled()){capture_log("SAMPLER_VIEW st=%u binding=%u sid=%d sampler=%p available=0 reason=startup-details-disabled",stage,binding,sid,(void*)sampler);return;}
    auto value=[](uint32_t bits){float f;memcpy(&f,&bits,sizeof(f));return f;};
    for(const auto &entry:sampler_cache)if(entry.second==sampler){const auto &k=entry.first;
        capture_log("SAMPLER_VIEW st=%u binding=%u sid=%d sampler=%p available=1 flags=%u mag=%u min=%u mipmapMode=%u addressU=%u addressV=%u addressW=%u mipLodBias=%g anisotropyEnable=%u maxAnisotropy=%g compareEnable=%u compareOp=%u minLod=%g maxLod=%g borderColor=%u unnormalizedCoordinates=%u reduction=%u",stage,binding,sid,(void*)sampler,k[0],k[1],k[2],k[3],k[4],k[5],k[6],value(k[7]),k[8],value(k[9]),k[10],k[11],value(k[12]),value(k[13]),k[14],k[15],k[16]);return;}
    capture_log("SAMPLER_VIEW st=%u binding=%u sid=%d sampler=%p available=0 reason=actual-cache-missing",stage,binding,sid,(void*)sampler);
}
void fill_driver(uint8_t *data,unsigned ns,unsigned bank){
    if(bank==0){unsigned base=ns==0?0x110:ns==5?0x310:ns==1?0x510:0;need(base,"Unverified storage-table base for tessellation/geometry stage");for(unsigned r=0;r<16;r++){memcpy(data+base+16*r,&state.sb[ns][r].address,8);uint32_t n=uint32_t(state.sb[ns][r].size);memcpy(data+base+16*r+8,&n,4);}if(ns==5)for(unsigned r=0;r<16;r++){memcpy(data+0x210+16*r,&state.ub[ns][r].address,8);uint32_t n=uint32_t(state.ub[ns][r].size);memcpy(data+0x218+16*r,&n,4);}}
    else{for(unsigned r=0;r<128;r++){memcpy(data+0x168+8*r,&state.tex[ns][r],8);memcpy(data+0x568+8*r,&state.samp[ns][r],8);}for(unsigned r=0;r<9;r++)memcpy(data+0x120+8*r,&state.img[ns][r],8);
#ifdef DM_GAME_DOOM
        for(unsigned r=0;r<32;r++)memcpy(data+0x20+8*r,&state.tex[ns][r],8);   // [DOOM] the 2017 glslc reads combined texture handles at c2 0x20 + 8N (dmsh_vk_doom.py)
#endif
    }
}
// Uniform data is bound with the guest-bound size (rounded to 16 bytes); reads
// past it rely on robustBufferAccess like the reference Ryujinx Vulkan backend.
size_t uniform_range(size_t copy){return std::max<size_t>(16,(copy+15)&~size_t(15));}
Buffer uniform_snapshot_slow(uint64_t address,size_t copy);
Buffer uniform_snapshot_cached(uint64_t address,size_t copy);
// [DOOM] Zero-copy uniform blocks vs. the game's CPU (work/research/shadow_flicker.md). With zero-copy the GPU reads a uniform
// block from guest memory when it executes, which is up to a whole frame after the guest submit (one Vulkan submission per
// frame at present, plus the slot in flight). The light / shadow tables of the lit shaders (lightparms1..3[1024],
// shadowsparmsubo[819], decalparms*[2048]: 16-64 KB blocks) are rebuilt by the CPU every frame; if the game writes the next
// frame's table into memory our GPU has not read yet, a frame lights with another frame's sun cascade matrices / atlas
// rectangles: whole-screen shadow flips and foreign shadows for one frame. A snapshot freezes the block at the guest submit.
//   DM_GFX_ZC_UBO_MIN=N (default 0 = off): uniform blocks of >= N bytes skip zero-copy (snapshot path, as DM_GFX_ZEROCOPY=0
//     but only for them). 4096 catches the table blocks only, 1 every uniform block.
//   DM_GFX_ZC_RACE=1: detector. Zero-copy blocks of >= max(N,4096) bytes are hashed at bind and re-hashed at every later guest
//     submit while their Vulkan submission can still be unread (recording, or pending with an unsignalled fence); a changed
//     hash = the CPU rewrote a block the GPU may still read. "NVN zc-ubo" line every 300 presents.
namespace zcubo {
int min_bytes=-1,race=-1,flk=0;uint64_t bypassed=0,tracked=0,checks=0,changed=0,changed_bytes=0,last_logged=0;
// [ETERNAL light-flicker] DM_FLK_DIAG=1 (implies DM_GFX_ZC_RACE=1): the changed blocks are also classified (state / size / age in presents since the bind) so one log tells
// whether the CPU rewrites light tables while the GPU still reads them (age >= 1 and in flight = the game runs ahead of the GPU) or while the submission is still being recorded.
uint64_t ch_state[2]={0,0},ch_size[3]={0,0,0},ch_age[4]={0,0,0,0};
struct Entry{uint64_t addr,bytes,hash,serial;unsigned slot;uint64_t frame;};std::vector<Entry> entries;
uint64_t hash(const void *p,size_t n){const uint8_t *b=static_cast<const uint8_t*>(p);uint64_t h=1469598103934665603ull,w;size_t i=0;   // FNV-1a over 8-byte words: cheap, only equality matters
    for(;i+8<=n;i+=8){memcpy(&w,b+i,8);h=(h^w)*1099511628211ull;}for(;i<n;i++)h=(h^b[i])*1099511628211ull;return h;}
void init(){if(min_bytes>=0)return;const char *e=getenv("DM_GFX_ZC_UBO_MIN");min_bytes=e?std::max(0,atoi(e)):0;e=getenv("DM_GFX_ZC_RACE");race=e?atoi(e)!=0:0;e=getenv("DM_FLK_DIAG");flk=e?atoi(e)!=0:0;if(flk)race=1;
    if(min_bytes || race)xbg_logf("NVN zc-ubo min=%d race=%d flk_diag=%d (DM_GFX_ZC_UBO_MIN / DM_GFX_ZC_RACE / DM_FLK_DIAG)",min_bytes,race,flk);}
bool bypass(size_t copy){init();if(min_bytes>0 && copy>=size_t(min_bytes)){++bypassed;return true;}return false;}
// A zero-copy block was bound for the slot being recorded (it will be submitted as slot_serial).
void bound(uint64_t addr,size_t bytes){if(race<=0 || bytes<size_t(std::max(4096,min_bytes)))return;
    for(auto &e:entries)if(e.addr==addr && e.bytes==bytes && e.serial==slot_serial)return;   // one entry per block per submission
    entries.push_back({addr,bytes,hash(reinterpret_cast<const void*>(uintptr_t(addr)),bytes),slot_serial,slot_index,stats.presents.load()});++tracked;}
// Guest submit boundary: the game may have written memory since the last one.
void check(){if(race<=0 || entries.empty())return;size_t keep=0;
    for(auto &e:entries){const Slot &s=slots[e.slot];
        const bool live=(e.serial==slot_serial && s.recording) || (e.serial<slot_serial && slot_serial-e.serial<slot_count && s.pending && vkGetFenceStatus(cfg.device,s.fence)==VK_NOT_READY);
        if(!live)continue;++checks;
        if(hash(reinterpret_cast<const void*>(uintptr_t(e.addr)),e.bytes)!=e.hash){++changed;changed_bytes+=e.bytes;++ch_state[e.serial==slot_serial?0:1];++ch_size[e.bytes<16384?0:e.bytes<65536?1:2];{const uint64_t age=stats.presents.load()-e.frame;++ch_age[age>3?3:age];}
            static unsigned told=0;if(told++<24)xbg_logf("NVN zc-ubo race: block %#llx+%llu bound for submission %llu changed on the CPU while %s (frame %llu)",(unsigned long long)e.addr,(unsigned long long)e.bytes,(unsigned long long)e.serial,e.serial==slot_serial?"still recording":"in flight",(unsigned long long)stats.presents.load());
            continue;}   // report a block once
        entries[keep++]=e;}
    entries.resize(keep);}
void frame(){if((min_bytes<=0 && race<=0) || stats.presents.load()-last_logged<300)return;last_logged=stats.presents.load();
    xbg_logf("NVN zc-ubo frames=300 bypassed=%llu tracked=%llu checks=%llu changed=%llu changed_KB=%llu",(unsigned long long)bypassed,(unsigned long long)tracked,(unsigned long long)checks,(unsigned long long)changed,(unsigned long long)(changed_bytes>>10));
    if(flk)xbg_logf("NVN FLK zc-ubo changed by state recording/in-flight=%llu/%llu size <16K/<64K/>=64K=%llu/%llu/%llu age(presents since bind) 0/1/2/3+=%llu/%llu/%llu/%llu",(unsigned long long)ch_state[0],(unsigned long long)ch_state[1],(unsigned long long)ch_size[0],(unsigned long long)ch_size[1],(unsigned long long)ch_size[2],(unsigned long long)ch_age[0],(unsigned long long)ch_age[1],(unsigned long long)ch_age[2],(unsigned long long)ch_age[3]);
    memset(ch_state,0,sizeof ch_state);memset(ch_size,0,sizeof ch_size);memset(ch_age,0,sizeof ch_age);
    bypassed=tracked=checks=changed=changed_bytes=0;}
}
// [ETERNAL light-flicker] DM_FLK_DIAG: once per present. Compares the frame's render-pass sizes with the previous frame's, one "NVN FLK" line per 300 presents.
void flk_frame(){flk::init();if(!flk::diag)return;++flk::frames;
    if(flk::max_w){if(flk::prev_w && (flk::max_w!=flk::prev_w || flk::max_h!=flk::prev_h))++flk::size_changes;flk::prev_w=flk::max_w;flk::prev_h=flk::max_h;++flk::top[uint64_t(flk::max_w)<<32|flk::max_h];}
    if(!flk::fset.empty()){if(!flk::prev_fset.empty() && flk::fset!=flk::prev_fset)++flk::set_changes;flk::prev_fset.swap(flk::fset);flk::fset.clear();}flk::max_w=flk::max_h=0;
    const uint64_t pr=stats.presents.load();if(pr-flk::last_log<300)return;flk::last_log=pr;
    std::vector<std::pair<uint64_t,uint64_t>> v;for(auto &t:flk::top)v.push_back({t.second,t.first});std::sort(v.rbegin(),v.rend());char sz[160];int at=0;sz[0]=0;
    for(size_t i=0;i<v.size() && i<3;i++)at+=snprintf(sz+at,sizeof sz-at,"%s%ux%u:%llu",i?",":"",unsigned(v[i].second>>32),unsigned(v[i].second&0xffffffffu),(unsigned long long)v[i].first);
    const double f=double(std::max<uint64_t>(flk::frames,1));
    xbg_logf("NVN FLK frames=%llu rt_size_changes=%llu pass_set_changes=%llu largest_pass=%s passes=%.1f passes_unbar=%.1f disp=%.1f disp_unbar=%.1f barrier_flushes=%.1f light_cs=%d(1 warp32,2 lone,4 native) depth_feedback=%d xview_races=%llu",
        (unsigned long long)flk::frames,(unsigned long long)flk::size_changes,(unsigned long long)flk::set_changes,at?sz:"-",flk::passes/f,flk::passes_unbar/f,flk::disp/f,flk::disp_unbar/f,flk::flushes/f,flk::cs_mode,depth_feedback_mode(),(unsigned long long)xview_races);
    flk::frames=flk::size_changes=flk::set_changes=flk::passes=flk::passes_unbar=flk::disp=flk::disp_unbar=flk::flushes=0;flk::top.clear();}
// CPU cache invalidation only; already-recorded descriptors and backing pins remain alive until their slot fence.
void zc_mapping_changed(uint64_t address,uint64_t bytes){++buffer_memo_epoch;snapshot_reset();for(auto &s:slots)s.set_cache.clear();
    auto &e=zcubo::entries;e.erase(std::remove_if(e.begin(),e.end(),[&](const zcubo::Entry &x){return x.addr<address+bytes && address<x.addr+x.bytes;}),e.end());}
Buffer uniform_snapshot(uint64_t address,size_t copy){
    if(snap_front_mode()>=1 && !(g_ui_moff!=0 && address==g_ui_moff_addr)){SnapFront &f=snap_front_for(1,address,copy);if(f.epoch==snapshot_epoch && f.address==address && f.bytes==copy){++perf.snapshot_hits;++snap_front_hits;++snap_front_early;return f.buffer;}}   // [ETERNAL snap-reasons] DM_GFX_SNAP_FRONT
    if(zc::enabled>0 && !(g_ui_moff!=0 && address==g_ui_moff_addr) && !zcubo::bypass(copy)){Buffer z;size_t n=uniform_range(copy);if(!overlaps_pending(address,n)){if(zc::view(address,n,properties.limits.minUniformBufferOffsetAlignment,z)){zc::note_hit(5);zcubo::bound(address,n);return z;}zc::miss_note(zc::why,address,n,5);}else zc::miss_note(zc::ZW_PEND,address,n,5);}
    if(g_ui_moff!=0 && address==g_ui_moff_addr && copy>=64){   // 界面下移：投影矩阵另拷一份加纵向偏移，不进快照缓存 | UI shift: a separate copy of the projection matrix with a vertical offset, kept out of the snapshot caches
        Buffer src=uniform_snapshot_cached(address,copy);Buffer b=stream_buffer(uniform_range(copy),src.mapped,copy);
        float m[16],o=float(g_ui_moff);memcpy(m,b.mapped,64);m[1]+=o*m[3];m[5]+=o*m[7];m[9]+=o*m[11];m[13]+=o*m[15];memcpy(b.mapped,m,64);b.flush();return b;}
    return uniform_snapshot_cached(address,copy);
}
Buffer uniform_snapshot_cached(uint64_t address,size_t copy){CPU_SCOPE(Snapshot);
    SnapFront &f=snap_front_for(1,address,copy);if(f.epoch==snapshot_epoch && f.address==address && f.bytes==copy){++perf.snapshot_hits;++snap_front_hits;return f.buffer;}
    Buffer b=uniform_snapshot_slow(address,copy);f.address=address;f.bytes=copy;f.epoch=snapshot_epoch;f.buffer=b;return b;
}
uint64_t uniform_gpu_merges=0;   // [ETERNAL] uniform blocks completed from pending GPU results on the GPU
Buffer uniform_snapshot_slow(uint64_t address,size_t copy){
    size_t n=uniform_range(copy);auto key=std::make_pair(address,uint64_t(copy));
    auto it=uniform_snapshots.find(key);if(it!=uniform_snapshots.end()){++perf.snapshot_hits;++snap_map_hits;return it->second;}
    {Buffer view;if(pending_view(address,n,properties.limits.minUniformBufferOffsetAlignment,view)){uniform_snapshots.emplace(key,view);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,n);return view;}}
    ++perf.snapshot_misses;perf.snapshot_bytes+=copy;snap_site_bytes[5]+=copy;snap_site_req[5]+=copy;
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] a (re)submitted command buffer can bind a uniform block in guest memory the game has unmapped since (VAMM):
    // the Switch GPU would read zeros there; reading it on the CPU faults. Bind zeros instead.
    {void *pb=nullptr;uint64_t po=0;
     if(!mtl_addr(address,copy,&pb,&po)){
        // the readable prefix (a block bound with more than its pool holds past it), zeros after it
        const uint64_t avail=std::min<uint64_t>(mtl_addr_avail(address),copy);
        static uint64_t nz=0;if(!(nz++&(nz-1)))xbg_logf("NVN uniform block %#llx+%zu: %llu bytes in a live memory pool, zeros after (%llu times)",(unsigned long long)address,copy,(unsigned long long)avail,(unsigned long long)nz);
        std::vector<uint8_t> tmp(copy,0);if(avail){cpu_access(address,avail,2);memcpy(tmp.data(),reinterpret_cast<const void*>(address),size_t(avail));}
        Buffer z=stream_buffer(n,tmp.data(),copy,true);uniform_snapshots.emplace(key,z);return z;}}
#endif
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] a block partly written by pending GPU work (a compute pass's results read as uniforms by the next draws, as on the
    // Switch where the GPU just reads its own writes): copy the GPU results over the guest bytes on the GPU instead of stopping the CPU
    // for them (cpu_access why 2: about half of the ~4 full GPU syncs a menu frame took on an Adreno 750)
    if(!snap_no_sync){Buffer m;if(gpu_merge_pending(address,copy,[&]{return stream_buffer(n,reinterpret_cast<const void*>(address),copy,true);},m)){++uniform_gpu_merges;uniform_snapshots.emplace(key,m);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,copy);return m;}}
#endif
    cpu_access(address,copy,2);
    Buffer b=stream_buffer(n,reinterpret_cast<const void*>(address),copy,true);uniform_snapshots.emplace(key,b);snapshot_maxlen=std::max<uint64_t>(snapshot_maxlen,copy);return b;
}
// Descriptor memo (iOS "same inputs -> reuse the parameter block"): within one guest submit, a draw whose shaders and
// bound inputs (buffer ranges, texture/sampler handles, pools, driver generations, viewport) equal an earlier draw's
// reuses that draw's set and dynamic offsets. Snapshots are per-submit too, so the bound data is the same. On a hit
// every input image still gets its pending CPU upload and read barrier. Not used for compute, written storage,
// texel buffers or storage images. files/gfx-no-descmemo disables it.
// Per-submit resolved sampled-image descriptors: (texture handle, sampler handle, pools, binding kind) -> image, view,
// sampler. A hit still performs the pending CPU upload and the read barrier for the image.
struct ImgKey{uint64_t h,sh,tp,to,sp,so,kind;bool operator==(const ImgKey &o)const{return h==o.h&&sh==o.sh&&tp==o.tp&&to==o.to&&sp==o.sp&&so==o.so&&kind==o.kind;}};
struct ImgKeyHash{size_t operator()(const ImgKey &k)const{uint64_t x=k.h*0x9E3779B97F4A7C15ull^k.sh*0xC2B2AE3D27D4EB4Full^k.tp^(k.to<<17)^(k.sp<<7)^k.so^(k.kind<<40);x^=x>>29;return size_t(x*0xBF58476D1CE4E5B9ull);}};
struct ImgEntry{const tex_t *tex;Image *im;VkImageView view;VkSampler sampler;const RegisteredTexture *record;uint64_t revision;};
std::unordered_map<ImgKey,ImgEntry,ImgKeyHash> img_cache;bool img_cache_enabled=true;uint64_t img_cache_hits=0,img_cache_misses=0;
// Recreate an image created without MUTABLE_FORMAT with it, copy every level and layer, and retire the old image and its
// views (queue order keeps earlier recorded uses on the old one). Cached descriptor sets and the image cache hold the old
// views: memo_epoch and img_cache drop them. Field counts on Metal: 0 of 17473 textures needed this (nvn_mtl.m).
// [DOOM] With VK_KHR_image_format_list the mutable image lists its view formats: a bare MUTABLE_FORMAT image loses Adreno's UBWC
// compression (d2r measured GPU 42 -> 36 ms from keeping it). DOOM's HDR scene target (B10G11R11) is read as R32_UINT by a post
// compute shader. A later view format outside the list upgrades the image again with the longer list.
VkFormat format_twin(VkFormat f){switch(f){case VK_FORMAT_R32_UINT:return VK_FORMAT_R32_SINT;case VK_FORMAT_R32_SINT:return VK_FORMAT_R32_UINT;case VK_FORMAT_R8G8B8A8_UNORM:return VK_FORMAT_R8G8B8A8_SRGB;case VK_FORMAT_R8G8B8A8_SRGB:return VK_FORMAT_R8G8B8A8_UNORM;case VK_FORMAT_B8G8R8A8_UNORM:return VK_FORMAT_B8G8R8A8_SRGB;case VK_FORMAT_B8G8R8A8_SRGB:return VK_FORMAT_B8G8R8A8_UNORM;default:return VK_FORMAT_UNDEFINED;}}
void upgrade_mutable(Image &im,VkFormat want){
    VkImageCreateInfo ci=im.create;ci.flags|=VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;ci.pNext=nullptr;
    const bool listed=&dm_vk_format_list && dm_vk_format_list && want!=VK_FORMAT_UNDEFINED && !getenv("DM_GFX_NO_FORMAT_LIST");
    if(listed){auto add=[&](VkFormat f){if(f!=VK_FORMAT_UNDEFINED && std::find(im.view_formats.begin(),im.view_formats.end(),f)==im.view_formats.end())im.view_formats.push_back(f);};
        add(im.fmt);add(format_twin(im.fmt));add(want);add(format_twin(want));}
    VkImageFormatListCreateInfo fl{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};fl.viewFormatCount=uint32_t(im.view_formats.size());fl.pViewFormats=im.view_formats.data();
    if(listed)ci.pNext=&fl;else im.view_formats.clear();
    VkImage image{};VK(vkCreateImage(cfg.device,&ci,nullptr,&image));ci.pNext=nullptr;VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,image,&r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory memory{};VK(vkAllocateMemory(cfg.device,&ai,nullptr,&memory));VK(vkBindImageMemory(cfg.device,image,memory,0));
    Commands c;   // non-draw: ends an open pass, full barriers before and after
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b.newLayout=VK_IMAGE_LAYOUT_GENERAL;b.image=image;b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange={im.aspects,0,im.levels,0,im.layers};b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&b);
    bool copied=im.layout!=VK_IMAGE_LAYOUT_UNDEFINED;   // nothing defined to copy yet
    if(copied){im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);std::vector<VkImageCopy> regions;
        for(uint32_t l=0;l<im.levels;l++){VkImageCopy rc{};rc.srcSubresource={im.aspects,l,0,im.layers};rc.dstSubresource=rc.srcSubresource;rc.extent={std::max(1u,im.width>>l),std::max(1u,im.height>>l),std::max(1u,im.depth>>l)};regions.push_back(rc);}
        vkCmdCopyImage(c.command,im.image,VK_IMAGE_LAYOUT_GENERAL,image,VK_IMAGE_LAYOUT_GENERAL,uint32_t(regions.size()),regions.data());}
    c.finish();
    VkImage old_image=im.image;VkDeviceMemory old_memory=im.memory;std::vector<VkImageView> old_views;for(auto &v:im.views)old_views.push_back(v.second);im.views.clear();im.capture_components.clear();
    std::vector<VkFramebuffer> old_fbs;forget_framebuffers(im,&old_fbs);
    retire_handle([old_image,old_memory,old_views,old_fbs]{for(auto f:old_fbs)vkDestroyFramebuffer(cfg.device,f,nullptr);for(auto v:old_views)vkDestroyImageView(cfg.device,v,nullptr);vkDestroyImage(cfg.device,old_image,nullptr);vkFreeMemory(cfg.device,old_memory,nullptr);});
    im.image=image;im.memory=memory;im.create=ci;im.mutable_format=true;im.layout=VK_IMAGE_LAYOUT_GENERAL;
    ++memo_epoch;img_cache.clear();++mutable_upgrades;last_pass_reset();
    xbg_logf("NVN mutable upgrade serial=%llu fmt=%d listed_formats=%zu %ux%ux%u levels=%u layers=%u copied=%d total=%llu",(unsigned long long)im.source.serial,int(im.fmt),im.view_formats.size(),im.width,im.height,im.depth,im.levels,im.layers,int(copied),(unsigned long long)mutable_upgrades);
}
struct DescMemo{const LayoutEntry *entry;VkDescriptorSet set;VkPipelineLayout pipeline_layout;std::vector<uint32_t> dynamic_offsets;std::vector<MemoImage> images;struct Dyn{uint64_t order;VkBuffer buffer;uint32_t offset;bool uniform;uint8_t src=0,ns=0,bank=0;};std::vector<Dyn> dyn;bool persistent=false;std::vector<std::pair<uint64_t,const void*>> tex_ids;struct Stor{uint64_t base,bytes;VkBuffer buffer;VkDeviceSize offset;};std::vector<Stor> stor;
    struct Texel{const RegisteredTexture *record;uint64_t revision,base,bytes,gen;uint32_t format;};std::vector<Texel> texel;uint64_t checked_gen=0;size_t reserve=0;uint64_t vgen=0;};   // vgen: DM_GFX_DESC_REUSE variant, desc_stream_gen+1 when stored; checked_gen: memo_check_gen at its last passed image checks   // texel: resident uniform texel buffers (texel_acquire)
struct DynUbo{uint64_t order,address;size_t copy;};
// Cross-frame memo (Claude C147): the memo lives per frame slot and survives submits. An entry is persistent when its set
// holds no per-frame snapshot except dynamic uniform buffers (re-snapshotted on every hit, only the offset moves) and the
// support / driver parameter blocks (recomputed on every hit, buffer must be the same arena buffer). Entries with storage
// snapshots stay frame-local (cleared at submit, as before). Persistent sets are pinned out of the slot's set recycling;
// Texture registrations use per-record revisions (checked on every hit); sampler changes bump memo_epoch, which drops
// every slot's memo lazily and returns pinned sets to that slot (recycled only after its next fence).
// files/gfx-no-xmemo keeps the old per-submit behaviour.
std::unordered_map<std::vector<uint64_t>,DescMemo,SetKeyHash> desc_memo_slot[slot_max];std::unordered_map<VkDescriptorSet,PinRef> memo_pinned[slot_max];
size_t desc_memo_local[slot_max]={};   // entries that are not persistent, which desc_memo_reset drops
// Buffer remaps invalidate descriptor memos without replacing image views or samplers.
std::atomic<uint64_t> memo_epoch{1},buffer_memo_epoch{1};bool dyn_partial_enabled=true;uint64_t key_diff[14]={};uint64_t memo_bump[5]={};uint64_t memo_slot_epoch[slot_max]={1,1,1},buffer_memo_slot_epoch[slot_max]={1,1,1};bool xmemo_enabled=true,memo_dyn_ok=false;uint64_t xmemo_hits=0,xmemo_drops=0;
#define desc_memo desc_memo_slot[slot_index]
// Front of the memo lookup: a draw whose key equals the key last found reuses that entry without hashing the key and
// walking its bucket. Any change that can erase an entry or rehash the map (clear, sweep, erase, insert) moves
// memo_mod_gen, which drops the front. A/B target memofront looks every key up.
std::vector<uint64_t> memo_front_key;std::unordered_map<std::vector<uint64_t>,DescMemo,SetKeyHash>::iterator memo_front_it;
uint64_t memo_mod_gen=1,memo_front_gen=0,memo_front_hits=0;unsigned memo_front_slot=~0u;
uint64_t desc_ns[6]={};bool desc_memo_enabled=true;uint64_t desc_memo_hits=0,desc_memo_misses=0,desc_memo_why[12]={},memo_bl[6]={};   // [ETERNAL] why[5] default branch, [6] buffer slot>=16, [7] texture/sampler slot out of range, [9] a build not memoizable (unregistered id from a UBO handle), [10] a source-11 set that would be frame-local; memo_bl (A3): draws with a 9/10/11 key / hits / stores / handle peeks / ssbo peeks / zero-ssbo sets
std::vector<MemoImage> desc_memo_images;std::vector<DescMemo::Dyn> desc_memo_dyn;bool desc_memo_recording=false;
// [ETERNAL] DM_GFX_DESC_REUSE (default 1, behaviour-preserving): a memo entry found by key whose dynamic uniform / support / driver buffers
// are other VkBuffers than the entry's (the uniform blocks of one shader+texture key land in different zero-copy backings or arena chunks)
// used to be erased and rebuilt. Now the entry stays and a variant is stored under key + the buffers' handles; a later draw with the same
// buffers finds that variant. The set is the one a rebuild would write (same buffers, offsets from the fresh snapshots), so rendering is unchanged.
uint64_t desc_stale[9]={},desc_variant_hits=0,desc_variant_new=0,desc_memo_cold=0,desc_stream_gen[3]={};int desc_reuse_on=-1;
bool desc_reuse(){if(desc_reuse_on<0){const char *e=getenv("DM_GFX_DESC_REUSE");desc_reuse_on=e?atoi(e)!=0:1;xbg_logf("NVN descriptor memo variants DM_GFX_DESC_REUSE=%d",desc_reuse_on);}return desc_reuse_on>0;}
// [ETERNAL] DM_GFX_MEMO_BINDLESS (default 1, A3): sets of shaders whose texture / image handles (sources 9 / 10) and SSBO addresses (source 11) are
// read from the game's uniform buffers are memoized too. The key holds the values those sources read at draw time (bindless::ubo_handle_peek /
// ubo_storage, the functions the build calls), so an entry is only found for the set a rebuild would write; the entry's image / storage checks
// run as for the TEXTURE / STORAGE sources. Unregistered ids (a later registration would change the set) are never stored; a zero-buffer SSBO set is frame-local.
// 0 = the old behaviour (sources 9/10/11 are not memoized). Also doubles the memo size caps (many more distinct keys reach the memo).
int memo_bindless_on=-1;bool memo_bindless(){
#ifdef DM_GAME_ETERNAL
    if(memo_bindless_on<0){const char *e=getenv("DM_GFX_MEMO_BINDLESS");memo_bindless_on=e?atoi(e)!=0:1;xbg_logf("NVN descriptor memo of UBO-addressed bindless sets DM_GFX_MEMO_BINDLESS=%d",memo_bindless_on);}return memo_bindless_on>0;
#else
    return false;
#endif
}
int memo_simg_on=-1;uint64_t memo_simg_hits=0;   // [perf3] DM_GFX_MEMO_SIMG (default 0): memoize sets with storage images
inline bool memo_simg(){if(memo_simg_on<0){const char *e=getenv("DM_GFX_MEMO_SIMG");memo_simg_on=e?atoi(e)!=0:1;   /* default on since 28.10: heavy scenes 27.5 -> 34.8 fps with GS_PASSTHRU */xbg_logf("NVN descriptor memo of storage-image sets DM_GFX_MEMO_SIMG=%d",memo_simg_on);}return memo_simg_on>0;}
std::vector<DescMemo::Texel> desc_memo_texel;bool desc_memo_texel_fail=false,desc_memo_unstable=false,desc_memo_nopersist=false;   // [ETERNAL] unstable: the build used a result a later registration can change; nopersist: the set holds a per-frame zero buffer
void descriptors_build(Descriptors &out,Commands &commands,bool compute);
// [ETERNAL] Same-draw feedback: a draw sampling a subresource that it also writes as an attachment (capture: 10 D16 atlas copies,
// rendertexcopy-like PS 5e82cd7b texelFetch -> gl_FragDepth with depthWrite 1; 4 RG16F draws, PS 9f136549, sampling the bound
// rt0 with mask 0xf). Vulkan forbids the simultaneous attachment write and non-attachment read without the feedback-loop
// extension (not enabled), and a barrier before the draw does not cover accesses inside it. The read now goes to a snapshot:
// the pass is ended, the read view's mips / layers are copied into a scratch image of the same shape (one per shape and
// binding, reused, ordered by full barriers), and the descriptor gets the scratch view; the attachment stays the original.
// The draw thus samples the contents as of its start, which is what Maxwell gives for texels the draw itself does not write
// before reading. Not covered: reads through the bindless pool arrays (set 1). DM_GFX_FEEDBACK_COPY=0: off (old shared binding).
int fb_copy_on=-1;uint64_t fb_snapshots=0,fb_scratch_bytes=0;
bool fb_on(){if(fb_copy_on<0){const char *e=getenv("DM_GFX_FEEDBACK_COPY");fb_copy_on=e?atoi(e)!=0:1;if(!fb_copy_on)xbg_logf("NVN DM_GFX_FEEDBACK_COPY=0 (same-draw attachment reads share the attachment)");}return fb_copy_on>0;}
// The written attachments of the draw whose descriptors are being built (fb_begin, once per descriptors() call; an image not
// made yet is looked up again when asked), and whether it writes `im` in mips [base, base+n) x layers [layer, layer+ls)
struct FbTarget{const tex_t *t;uint32_t level,layer;Image *im;};FbTarget fb_targets[9];unsigned fb_count=0;
void fb_begin(bool compute){fb_count=0;if(compute || !fb_on())return;
    auto add=[](const tex_t *t,const view_t *v){if(t && t->serial)fb_targets[fb_count++]={t,uint32_t(v&&v->set_levels?v->base_level:0),uint32_t(v&&v->set_layers?v->min_layer:0),find_image(t->serial)};};
    for(int i=0;i<state.rt.n && i<8;i++)if(state.rt.color[i] && ((state.mask.mask>>(4*i))&15))add(state.rt.color[i],state.rt.has_cview[i]?&state.rt.cview[i]:nullptr);
    if(state.rt.depth && ((state.ds.dt && state.ds.dw) || state.ds.st))add(state.rt.depth,state.rt.has_dview?&state.rt.dview:nullptr);}
bool fb_written(const Image &im,uint32_t base,uint32_t n,uint32_t layer,uint32_t ls){
    for(unsigned i=0;i<fb_count;i++){FbTarget &x=fb_targets[i];if(!x.im)x.im=find_image(x.t->serial);   // pointers compared only, never followed
        if(x.im==&im && x.level>=base && x.level-base<n && x.layer>=layer && x.layer-layer<ls)return true;}
    return false;
}
std::map<std::array<uint64_t,6>,Image*> fb_scratch;   // never freed: bounded by the shapes and bindings that read their own target
Image &fb_snapshot(Image &im,const view_t *v,VkCommandBuffer cmd,const char *shader,uint32_t slot){
    uint32_t base,n,layer,ls;im.view_range(v,base,n,layer,ls);need(base<im.levels && n && n<=im.levels-base && layer<im.layers && ls && ls<=im.layers-layer,"Invalid feedback view range");
    const std::array<uint64_t,6> key{uint64_t(im.fmt)|uint64_t(uint32_t(im.source.d.format))<<32,uint64_t(im.width)|uint64_t(im.height)<<32,uint64_t(im.depth)|uint64_t(im.levels)<<32,
        uint64_t(im.layers)|uint64_t(im.samples)<<32,uint64_t(im.create.flags)|uint64_t(uint32_t(im.source.d.target))<<32,uint64_t(im.usage)|uint64_t(slot)<<32};
    Image *&sp=fb_scratch[key];
    if(!sp){sp=new Image();Image &s=*sp;s.source=im.source;s.fmt=im.fmt;s.aspects=im.aspects;s.usage=im.usage;s.width=im.width;s.height=im.height;s.depth=im.depth;s.levels=im.levels;s.layers=im.layers;s.bpp=im.bpp;s.samples=im.samples;s.decoded=im.decoded;
        s.create=im.create;s.create.pNext=nullptr;s.mutable_format=(s.create.flags&VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT)!=0;   // no format list: any compatible view
        VK(vkCreateImage(cfg.device,&s.create,nullptr,&s.image));VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,s.image,&r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);VK(vkAllocateMemory(cfg.device,&ai,nullptr,&s.memory));VK(vkBindImageMemory(cfg.device,s.image,s.memory,0));
        s.mem_bytes=int64_t(r.size);image_bytes_live+=s.mem_bytes;fb_scratch_bytes+=r.size;
        xbg_logf("NVN feedback scratch fmt=%d %ux%ux%u levels=%u layers=%u bytes=%llu (shapes %zu, total %llu MiB) for serial=%llu",int(s.fmt),s.width,s.height,s.depth,s.levels,s.layers,(unsigned long long)r.size,fb_scratch.size(),(unsigned long long)(fb_scratch_bytes>>20),(unsigned long long)im.source.serial);}
    Image &s=*sp;s.source=im.source;
    end_open_pass();if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)im.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);if(s.layout!=VK_IMAGE_LAYOUT_GENERAL)s.transition(cmd,VK_IMAGE_LAYOUT_GENERAL);
    full_barrier(cmd);   // the attachment's writes so far, and earlier reads of the scratch, before the copy
    std::vector<VkImageCopy> regions;for(uint32_t l=base;l<base+n;l++){VkImageCopy rc{};rc.srcSubresource={im.aspects,l,layer,ls};rc.dstSubresource=rc.srcSubresource;rc.extent={std::max(1u,im.width>>l),std::max(1u,im.height>>l),std::max(1u,im.depth>>l)};regions.push_back(rc);}
    vkCmdCopyImage(cmd,im.image,VK_IMAGE_LAYOUT_GENERAL,s.image,VK_IMAGE_LAYOUT_GENERAL,uint32_t(regions.size()),regions.data());
    full_barrier(cmd);s.gpu_written=true;
    const uint64_t k=++fb_snapshots;{static std::set<std::pair<std::string,uint32_t>> seen;if((seen.size()<64 && seen.insert({shader,slot}).second) || !(k&(k-1)))
        xbg_logf("NVN feedback copy shader=%s binding=%u stage=%u serial=%llu fmt=%d %ux%u mips=%u+%u layers=%u+%u (copies %llu)",shader,slot&0xffffu,slot>>16,(unsigned long long)im.source.serial,int(im.fmt),im.width,im.height,base,n,layer,ls,(unsigned long long)k);}
    return s;
}
// Dynamic uniform buffers (Claude C151): Maleoon allows 8 per pipeline layout. Mode 1 = every uniform buffer dynamic (fits);
// mode 2 = only the per-draw ones (guest uniform buffers, driver blocks) dynamic, the support block (depends on the viewport
// only, kept in the static arena) and c1 constants (static) bound at fixed offsets; mode 0 = none dynamic.
#define UBO_DYN(mode,b) ((b).type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER && ((mode)==1 || ((mode)==2 && ((b).source==XBG_SOURCE_UNIFORM||(b).source==XBG_SOURCE_DRIVER0||(b).source==XBG_SOURCE_DRIVER2))))
unsigned dyn_mode_for(bool compute,bool *no_ubo=nullptr){unsigned all=0,vary=0;
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER){all+=b.count;if(b.source==XBG_SOURCE_UNIFORM||b.source==XBG_SOURCE_DRIVER0||b.source==XBG_SOURCE_DRIVER2)vary+=b.count;}
    if(no_ubo)*no_ubo=all==0;unsigned lim=properties.limits.maxDescriptorSetUniformBuffersDynamic;
    return all && all<=lim?1:(vary && vary<=lim && dyn_partial_enabled?2:0);}
void memo_unpin_all(unsigned si){Slot &s=slots[si];for(auto &pn:memo_pinned[si])s.used_sets[pn.second.layout].push_back(pn.first);memo_pinned[si].clear();desc_memo_slot[si].clear();desc_memo_local[si]=0;++memo_mod_gen;}
void memo_check_epoch(){unsigned si=slot_index;const uint64_t epoch=memo_epoch.load(),buffer_epoch=buffer_memo_epoch.load();
    if(memo_slot_epoch[si]!=epoch || buffer_memo_slot_epoch[si]!=buffer_epoch || memo_pinned[si].size()>(memo_bindless()?16384u:8192u)){
        if(!desc_memo_slot[si].empty())++xmemo_drops;memo_unpin_all(si);memo_slot_epoch[si]=epoch;buffer_memo_slot_epoch[si]=buffer_epoch;}}
// End of a submit for the recording slot: frame-local entries go (their snapshots are per submit); persistent ones stay.
void desc_memo_reset(){img_cache.clear();
    if(!xmemo_enabled){memo_unpin_all(slot_index);return;}
    // Sweep only when the slot holds frame-local entries: walking its ~600-800 persistent entries every submission to find
    // none was ~1% of the D2R camp's render thread on the Redmi K50 Ultra.
    if(!desc_memo_local[slot_index])return;
    auto &m=desc_memo_slot[slot_index];for(auto it=m.begin();it!=m.end();){if(it->second.persistent)++it;else it=m.erase(it);}desc_memo_local[slot_index]=0;++memo_mod_gen;}
Buffer &support_block(){size_t n=1392;auto k=std::make_pair(state.viewport.width,state.viewport.height);
    auto it=support_static.find(k);if(it!=support_static.end())return it->second;
    Buffer s=static_arena.alloc(uniform_range(n));xbg_support_defaults(s.mapped,state.viewport.width,state.viewport.height);s.flush();return support_static.emplace(k,s).first->second;}
Buffer &driver_block(unsigned ns,unsigned bank){uint64_t gen=bank?tex_gen[ns]:buf_gen[ns];
    DriverCache &dc=driver_cache[ns][bank];if(dc.slot!=slot_serial || dc.gen!=gen || !dc.slot){Buffer s=stream_buffer(0x1000);fill_driver(static_cast<uint8_t*>(s.mapped),ns,bank?2:0);s.flush();dc.gen=gen;dc.slot=slot_serial;dc.buffer=s;}
    return dc.buffer;}
// Uniform texel buffers held in resident per-slot copies, so descriptor sets that bind them can be memoized across frames
// (D2R camp: 558 of 2188 draws per frame bind one and were rebuilt every time, ~21 us each against ~2.5 us for a memo hit).
// A copy belongs to one slot (refreshed only while that slot records, after its previous submission retired) and is
// refreshed from guest memory when its content hash changes, before its first read in a frame; content that changes again
// within the frame falls back to the per-frame snapshot. A memo entry checks the copy's generation, so an evicted and
// recreated copy is never mistaken for the one its set holds. gfx-no-texel-memo keeps the former per-frame path.
TexelResident *texel_acquire(uint64_t base,uint64_t bytes,VkFormat fmt){
    if(!bytes || base>UINT64_MAX-bytes || bytes>64ull*1024*1024){++texel_fallbacks;return nullptr;}
    // 待写回的数据走原快照路径，不允许驻留命中绕过 GPU 写入或跨槽排空。
    // Pending results use the original snapshot path; resident hits must not bypass GPU writes or drain across slots.
    // 任何重叠都算：没有 read_preflight 时，这里可能还有只覆盖一部分范围的待写回。
    // Any overlap counts: without read_preflight a pending writeback can cover only part of the range here.
    if(wb_box.may(base,bytes))for(auto &w:pending_writebacks)if(xbg_wb_overlaps(base,bytes,w.addr,w.bytes)){++texel_fallbacks;return nullptr;}
    if(rep_box.may(base,bytes))for(auto &r:pending_reports)if(base<r.addr+16 && base+bytes>r.addr){++texel_fallbacks;return nullptr;}
    for(auto *list:{&pending_events,&recording_events})for(auto &e:*list)if(base<e.addr+4 && base+bytes>e.addr){++texel_fallbacks;return nullptr;}
    unsigned si=slot_index;need(slots[si].recording && !slots[si].pending,"Texel resident requires a retired recording slot");auto &map=texel_resident[si];TexelKey key{base,bytes,uint32_t(fmt)};
    auto it=map.find(key);
    if(it!=map.end() && it->second.checked==slot_serial && it->second.check_epoch==texel_write_epoch){it->second.used=slot_serial;return &it->second;}
    hash_site=2;uint64_t h=hash_memory(reinterpret_cast<const void*>(uintptr_t(base)),size_t(bytes));hash_site=0;
    if(it==map.end()){
        if(map.size()>=8192 || texel_live_bytes[si]+texel_hole_bytes[si]+bytes>64ull*1024*1024){++texel_fallbacks;return nullptr;}
        TexelResident r;r.buffer=texel_arena[si].alloc(size_t(bytes));
        VkBufferViewCreateInfo v{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};v.buffer=r.buffer.buffer;v.offset=r.buffer.offset;v.format=fmt;v.range=bytes;VK(vkCreateBufferView(cfg.device,&v,nullptr,&r.view));
        memcpy(r.buffer.mapped,reinterpret_cast<const void*>(uintptr_t(base)),size_t(bytes));r.buffer.flush();r.hash=h;r.used=slot_serial;r.gen=++texel_gen;++texel_refreshes;
        r.checked=slot_serial;r.check_epoch=texel_write_epoch;texel_lo=std::min(texel_lo,base);texel_hi=std::max(texel_hi,base+bytes);
        texel_live_bytes[si]+=bytes;return &map.emplace(key,r).first->second;}
    TexelResident &r=it->second;
    if(r.hash!=h){if(r.used==slot_serial){++texel_fallbacks;return nullptr;}   // 本帧已读取旧内容 | This frame already reads earlier contents
        memcpy(r.buffer.mapped,reinterpret_cast<const void*>(uintptr_t(base)),size_t(bytes));r.buffer.flush();r.hash=h;++texel_refreshes;}
    r.used=slot_serial;r.checked=slot_serial;r.check_epoch=texel_write_epoch;return &r;
}
void texel_touch(uint64_t address,uint64_t bytes){
    auto &map=texel_resident[slot_index];if(map.size()>64){++texel_write_epoch;return;}   // many copies: invalidate coarsely
    for(auto &e:map)if(address<e.first.base+e.first.bytes && address+bytes>e.first.base){++texel_write_epoch;return;}
}
// While a slot starts recording (its previous submission retired): drop copies unused for ~128 submissions; when the holes they
// leave in the slot's arena pass 8 MB, start the slot's store over (memo entries then fail their generation check).
void texel_evict(unsigned si,bool all){
    need(!slots[si].pending && (!slots[si].recording || !slots[si].ops),"Evict texel residents only after slot retirement");
    auto &map=texel_resident[si];
    for(auto it=map.begin();it!=map.end();){if(all || it->second.used+chunk::scaled(128)<slot_serial){vkDestroyBufferView(cfg.device,it->second.view,nullptr);texel_hole_bytes[si]+=it->first.bytes;texel_live_bytes[si]-=it->first.bytes;it=map.erase(it);++texel_evictions;}else ++it;}
    if(all || texel_hole_bytes[si]>8ull*1024*1024){for(auto &e:map)vkDestroyBufferView(cfg.device,e.second.view,nullptr);map.clear();texel_arena[si].release();texel_hole_bytes[si]=texel_live_bytes[si]=0;}
}
// [DOOM] A written storage range that pending GPU results only partly cover: start from guest memory and copy the pending parts
// over it on the GPU (newest result last). The former cpu_access() drained the GPU in the middle of descriptor building, which
// retired the very slot whose descriptors were being filled (lost storage ranges, then vkCmdBeginRenderPass on a recycled
// command buffer). Returns false when there is no overlap (the caller's plain path) or a part cannot be viewed.
int pro_copy=-1;uint64_t pro_copies=0;
// The newest pending result overlapping [base, base+bytes) covers it whole and belongs to an already submitted slot.
bool prior_slot_result(uint64_t base,uint64_t bytes){
    if(pro_copy<0){const char *e=getenv("DM_GFX_PRO_COPY");pro_copy=e?atoi(e)!=0:1;}
    if(!pro_copy || capture.active)return false;
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
        if(!xbg_wb_overlaps(base,bytes,w->addr,w->bytes))continue;
        return base>=w->addr && base+bytes<=w->addr+w->bytes && w->slot!=&slots[slot_index];}
    return false;
}
// Copies the pending GPU results overlapping [base, base+bytes) over `dst` (already holding guest memory); false: none or unviewable.
bool gpu_merge_pending(uint64_t base,uint64_t bytes,const std::function<Buffer()> &alloc,Buffer &dst){
    struct Part{uint64_t lo,hi;};
    // Each overlapping writeback's part straight from its own buffer, in recording order: a later result over the same bytes is
    // copied after (over) an earlier one, as the GPU wrote them. (Through pending_view the newest writeback answered for every part,
    // so a part of an older one that a newer one covered only partly failed the merge and stopped the CPU.)
    std::vector<std::pair<Buffer,Part>> views;
    for(auto &w:pending_writebacks)if(xbg_wb_overlaps(base,bytes,w.addr,w.bytes)){
        const Part q{std::max(base,w.addr),std::min(base+bytes,w.addr+w.bytes)};Buffer v;
        if(!view_writeback(&w,q.lo,q.hi-q.lo,1,v))return false;views.push_back({v,q});}
    if(views.empty())return false;
    dst=alloc();
    VkCommandBuffer cmd=recording_slot().cmd;end_open_pass();full_barrier(cmd);
    // [ETERNAL] The copies overlapped in dst with no dependency between them (VVL WAW CopyBuffer->CopyBuffer): recording order is
    // no ordering for transfer writes. Newest first, each writeback now copies only the bytes no newer one covers, so every dst byte
    // is written once, by its newest writer (DM_GFX_MERGE_DISJOINT=0: the old overlapping copies, for A/B).
    static const bool disjoint=[]{const char *e=getenv("DM_GFX_MERGE_DISJOINT");const bool on=!(e && *e=='0');if(!on)xbg_logf("NVN DM_GFX_MERGE_DISJOINT=0 (overlapping merge copies)");return on;}();
    if(!disjoint){for(auto &v:views){VkBufferCopy region{v.first.offset,dst.offset+(v.second.lo-base),v.second.hi-v.second.lo};vkCmdCopyBuffer(cmd,v.first.buffer,dst.buffer,1,&region);}}
    else{std::vector<Part> done;   // sorted, disjoint: bytes already taken by a newer writeback
        for(auto v=views.rbegin();v!=views.rend();++v){const Part q=v->second;uint64_t at=q.lo;
            auto copy=[&](uint64_t lo,uint64_t hi){if(hi<=lo)return;VkBufferCopy region{v->first.offset+(lo-q.lo),dst.offset+(lo-base),hi-lo};vkCmdCopyBuffer(cmd,v->first.buffer,dst.buffer,1,&region);};
            for(auto &d:done){if(d.hi<=at)continue;if(d.lo>=q.hi)break;copy(at,std::min(d.lo,q.hi));at=std::max(at,d.hi);if(at>=q.hi)break;}
            copy(at,q.hi);
            done.push_back(q);std::sort(done.begin(),done.end(),[](const Part &a,const Part &b){return a.lo<b.lo;});
            std::vector<Part> m;for(auto &d:done){if(!m.empty() && d.lo<=m.back().hi)m.back().hi=std::max(m.back().hi,d.hi);else m.push_back(d);}done.swap(m);}}
    full_barrier(cmd);++storage_merges;return true;
}
bool storage_gpu_merge(uint64_t base,uint64_t bytes,Descriptors &out,Buffer *&b,uint64_t alloc=0){
    if(alloc<bytes)alloc=bytes;
    Buffer dst;if(!gpu_merge_pending(base,bytes,[&]{return readback_buffer(size_t(alloc),reinterpret_cast<void*>(base),bytes);},dst))return false;
    b=out.keep(dst);return true;
}
#ifdef DM_GAME_ETERNAL
// [ETERNAL] Bindless resources at draw time (research/shaders_xlate.md, "What the host needs").
extern "C" int mtl_addr(uint64_t addr,uint64_t len,void **buf,uint64_t *off);   // nvn_vk.c: the live GPU pools (game-thread view)
namespace bindless {
// The game thread unmaps guest memory (VAMM UnmapPhysicalMemory, pool finalize) while this thread still replays commands that
// bound it (a SIGSEGV in ubo_word at MAIN_MENU -> LOADING). Every guest read of this namespace first checks its range against
// the live pools of nvn_vk.c (mtl_addr: updated at once, unlike `pools`, which follows the command stream). Validated ranges are
// cached for the current draw / dispatch only. False: no live pool holds the range (the caller resolves it to a null resource).
uint64_t guest_dead=0,visit_fast=0,recheck_quiet=0;
// [ETERNAL] DM_GFX_FAST_LOOKUPS: the live pools (~360 on the phone) as a snapshot sorted by start with the running maximum of the ends, rebuilt when
// mtl_pool_gen moves. "Some pool holds [a, a+len)" = among the pools starting at or below a, the largest end reaches a+len (exact even for overlapping pools).
// The 64-entry cache this replaces missed into a mutex + scan of all pools; mtl_addr_avail answers the same way. Negative answers still take the old
// authoritative path (and its log), so only positives are served from the copy.
struct PoolSnap{uint64_t lo,maxhi;};PoolSnap psnap[4096];int psnap_n=0;unsigned long long psnap_gen=0;bool psnap_ok=false;uint64_t psnap_mru_lo=0,psnap_mru_hi=0;
static bool pool_snap_fresh(){const unsigned long long g=mtl_pool_gen();if(g==psnap_gen)return psnap_ok;
    static uint64_t lo[4096],sz[4096];static std::pair<uint64_t,uint64_t> v[4096];unsigned long long sg=0;const int n=mtl_pool_snapshot(lo,sz,4096,&sg);
    psnap_gen=sg;psnap_mru_lo=psnap_mru_hi=0;psnap_n=0;psnap_ok=n>=0;if(n<0)return false;
    for(int i=0;i<n;i++)v[i]={lo[i],lo[i]+sz[i]};std::sort(v,v+n);
    uint64_t m=0;for(int i=0;i<n;i++){m=std::max<uint64_t>(m,v[i].second);psnap[i]={v[i].first,m};}psnap_n=n;return true;}
// how many pools start at or below `a`
static int pool_snap_upto(uint64_t a){int lo=0,hi=psnap_n;while(lo<hi){const int mid=(lo+hi)>>1;if(psnap[mid].lo>a)hi=mid;else lo=mid+1;}return lo;}
static bool pool_snap_has(uint64_t a,uint64_t len){if(!pool_snap_fresh())return false;
    if(a>=psnap_mru_lo && a+len<=psnap_mru_hi)return true;
    const int k=pool_snap_upto(a);if(!k || psnap[k-1].maxhi<a+len)return false;
    psnap_mru_lo=psnap[k-1].lo;psnap_mru_hi=psnap[k-1].maxhi;return true;}   // [lo of the pool nearest below, largest end] lies inside the pool that has that end: the next range probably does too
uint64_t pool_avail(uint64_t addr){if(fast_lookups() && pool_snap_fresh()){const int k=pool_snap_upto(addr);const uint64_t r=k?psnap[k-1].maxhi:0;return r>addr?r-addr:0;}return mtl_addr_avail(addr);}
bool guest_ok(uint64_t a,uint64_t len){
    if(!a || !len || a+len<a)return false;
    // Whole live pools, valid until the pool set changes (mtl_pool_gen): a 4-entry cache cleared every draw made this a mutex +
    // linear scan of all pools for every mirror id every submission (9% of the translation thread on the phone).
    if(fast_lookups() && pool_snap_has(a,len))return true;
    if(!fast_lookups()){struct Pool{uint64_t lo,hi;};static Pool pc[64];static unsigned pn=0,pnext=0;static unsigned long long pgen=0;
     const unsigned long long g=mtl_pool_gen();if(g!=pgen){pgen=g;pn=0;pnext=0;}
     for(unsigned i=0;i<pn;i++)if(a>=pc[i].lo && a+len<=pc[i].hi)return true;
     uint64_t lo=0,hi=0;if(mtl_addr_range(a,len,&lo,&hi)){pc[pnext]={lo,hi};pnext=(pnext+1)&63;if(pn<64)++pn;return true;}}
    struct Ok{uint64_t lo,hi,epoch;};static Ok cache[4]={};static unsigned next=0;
    const uint64_t epoch=(stats.draws.load(std::memory_order_relaxed)+stats.dispatches.load(std::memory_order_relaxed))^(slot_serial<<40);
    for(const Ok &e:cache)if(e.epoch==epoch && a>=e.lo && a+len<=e.hi)return true;
    void *buf=nullptr;uint64_t off=0;
    if(!mtl_addr(a,len,&buf,&off)){++guest_dead;static unsigned told=0;
        if(told<16 || !(told&(told-1))){uint64_t nl=0,ns=0;mtl_addr_near(a,&nl,&ns);xbg_logf("NVN bindless: guest range %#llx+%llu lies in no live memory pool (unmapped): not read, null resource (%llu so far); nearest pool below %#llx+%#llx",(unsigned long long)a,(unsigned long long)len,(unsigned long long)guest_dead,(unsigned long long)nl,(unsigned long long)ns);}
        ++told;return false;}
    const uint64_t base=uint64_t(uintptr_t(buf));   // the pool is one live range from its base up to at least a + len
    for(Ok &e:cache)if(e.epoch==epoch && e.lo==base){if(a+len>e.hi)e.hi=a+len;return true;}
    cache[next++&3]={base<=a?base:a,a+len,epoch};return true;
}
// One 32-bit word of a game uniform buffer: bank_word = Maxwell bank << 16 | word (NVN uniform slot = bank - 3), as the
// translator records them for sources 9..11. False when the buffer is unbound or the word lies outside its range.
bool ubo_word(unsigned ns,uint32_t bank_word,uint32_t &out){
    unsigned bank=bank_word>>16,word=bank_word&0xffffu;if(bank<3 || bank-3>=16)return false;
    const NVNbufferRange &r=state.ub[ns][bank-3];if(!r.address || uint64_t(word)*4+4>r.size)return false;
    if(!guest_ok(r.address+uint64_t(word)*4,4))return false;   // the word only: a block may be bound with more than its pool holds
    memcpy(&out,reinterpret_cast<const void*>(uintptr_t(r.address+uint64_t(word)*4)),4);return true;
}
uint64_t handle_reads=0,handle_misses=0,ssbo_reads=0,ssbo_from_ubo=0,ssbo_from_pool=0,ssbo_null=0,unregistered=0;
// Sources 9 / 10: the NVN handle the game stored in its uniform buffers (Ryujinx TextureHandle.ReadPackedId), decoded like
// a BindTexture handle afterwards: texture id = h & 0xfffff, sampler id = h >> 20. Type (flags bits 20..22):
// 0 h = word, 1 h = word | sampler word, 2 h = word | sampler word << 20, 3 h = word | constant << 20 (sampler_slot = constant).
// 0 (the null handle) when a word cannot be read.
bool ubo_handle_peek(unsigned ns,const xbg_shader_binding &b,uint32_t &t){   // [ETERNAL] A3: the handle without counters or logs (the descriptor memo key); false = unreadable word, handle 0
    unsigned type=(b.flags>>20)&7;uint32_t s=0;t=0;bool ok=ubo_word(ns,b.slot,t);
    switch(type){case 0:break;case 1:ok=ok && ubo_word(ns,b.sampler_slot,s);t|=s;break;case 2:ok=ok && ubo_word(ns,b.sampler_slot,s);t|=s<<20;break;case 3:t|=b.sampler_slot<<20;break;default:ok=false;}
    return ok;
}
uint64_t ubo_handle(unsigned ns,const xbg_shader_binding &b,const char *key){
    ++handle_reads;unsigned type=(b.flags>>20)&7;uint32_t t=0;bool ok=ubo_handle_peek(ns,b,t);
    if(!ok){++handle_misses;static unsigned told=0;
        if(told++<16){unsigned bank=b.slot>>16;const bool in=bank>=3 && bank-3<16;
            xbg_logf("NVN bindless: shader %s binding=%u source=%u handle type=%u slot=%#x sampler=%#x: uniform buffer word unreadable (bank %u address=%#llx size=%llu) -> null handle",
                key,b.binding,b.source,type,b.slot,b.sampler_slot,bank,in?(unsigned long long)state.ub[ns][bank-3].address:0ull,in?(unsigned long long)state.ub[ns][bank-3].size:0ull);}
        return 0;}
    return t;
}
// Eternal CB5 holds paired read/write addresses for lighting buffers, not address/size descriptors.
// All five reset/resolve producers and their consumers use 64 uints per bin, with the screen and depth-bin counts
// in CB5[230].z / CB5[231].z. Derive their shared range from that ABI rather than truncating it to the fallback cap.
// All upstream coarse queues have seven size classes per CB5[231].w cell: 1024 uint entries for lights,
// 2048 for decals and visibility boxes.
// Verify the paired address and the pool/device bounds before accepting the layout; other source-11 buffers stay unchanged.
uint64_t lighting_list_bytes(unsigned ns,const xbg_shader_binding &b,uint64_t address,uint64_t pool_end,uint64_t limit){
    uint32_t peer=b.slot^2u,coarse_entries=0;
    switch(b.slot){case 0x502a8:case 0x502aa:case 0x502e4:case 0x502e6:break;
        case 0x5029e:peer=0x502a0;coarse_entries=1024;break;case 0x502a0:peer=0x5029e;coarse_entries=1024;break;
        case 0x50244:peer=0x50246;coarse_entries=2048;break;case 0x50246:peer=0x50244;coarse_entries=2048;break;
        case 0x50316:peer=0x50318;coarse_entries=2048;break;case 0x50318:peer=0x50316;coarse_entries=2048;break;default:return 0;}
    uint32_t peer_lo=0,peer_hi=0;
    if(!ubo_word(ns,peer,peer_lo) || !ubo_word(ns,peer+1,peer_hi) || (uint64_t(peer_hi)<<32|peer_lo)!=address)return 0;
    uint64_t bytes=0;
    if(coarse_entries){uint32_t cells=0;if(!ubo_word(ns,0x5039f,cells))return 0;bytes=uint64_t(cells)*7u*coarse_entries*sizeof(uint32_t);}
    else{uint32_t screen=0,depth=0;if(!ubo_word(ns,0x5039a,screen) || !ubo_word(ns,0x5039e,depth))return 0;
        bytes=(uint64_t(screen)+uint64_t(depth))*64u*sizeof(uint32_t);}
    return bytes && bytes<=limit && address<pool_end && bytes<=pool_end-address?bytes:0;
}
// Source 11: SSBO whose u64 GPU address (= host pointer here) is at words word / word+1. Size: the known lighting-list ABI,
// or the u32 at word+2 when it is a
// plausible size inside the address's memory pool (Ryujinx's multi-target code assumes that layout), else the rest of the pool
// capped at DM_GFX_UBO_SSBO_CAP bytes (default 256 KiB). Basic robust access does not promise zero for out-of-range reads.
// {0,0}: no address, or one in no NVN
// memory pool (the caller binds a zero buffer).
NVNbufferRange ubo_storage(unsigned ns,const xbg_shader_binding &b,const char *key){
    ++ssbo_reads;uint32_t lo=0,hi=0,sz=0;
    if(!ubo_word(ns,b.slot,lo) || !ubo_word(ns,b.slot+1,hi)){++ssbo_null;return {};}
    const uint64_t a=lo|uint64_t(hi)<<32;if(!a){++ssbo_null;return {};}
    const bool has_size=ubo_word(ns,b.slot+2,sz);
    uint64_t pool_base=0,pool_end=0;{auto it=pools.upper_bound(uintptr_t(a));if(it!=pools.begin()){--it;if(a>=it->first && a<it->first+it->second){pool_base=it->first;pool_end=it->first+it->second;}}}
    static uint64_t cap=0;if(!cap){const char *e=getenv("DM_GFX_UBO_SSBO_CAP");cap=e?strtoull(e,nullptr,0):0;if(!cap)cap=256*1024;}
    const uint64_t limit=properties.limits.maxStorageBufferRange;
    const uint64_t lighting_bytes=lighting_list_bytes(ns,b,a,pool_end,limit);NVNbufferRange r{};const char *how;
    if(!pool_end){how="no-pool";++ssbo_null;}
    else if(lighting_bytes){r.address=a;r.size=lighting_bytes;how="lighting-bins";++ssbo_from_ubo;}
    else if(has_size && sz && sz<=limit && a+sz<=pool_end){r.address=a;r.size=sz;how="ubo-size";++ssbo_from_ubo;}
    else{r.address=a;r.size=std::min<uint64_t>(std::min<uint64_t>(pool_end-a,limit),cap);how="pool-rest";++ssbo_from_pool;}
    if(r.size && !guest_ok(r.address,r.size)){const uint64_t av=mtl_addr_avail(r.address);if(av)r.size=std::min<uint64_t>(r.size,av);else{r={};how="unmapped";++ssbo_null;}}   // keep the live prefix   // `pools` lags the game thread's unmaps
    static uint64_t lighting_logged=0;
    const unsigned lighting_index=b.slot==0x502a8?0:b.slot==0x502aa?1:b.slot==0x502e4?2:b.slot==0x502e6?3:b.slot==0x5029e?4:b.slot==0x502a0?5:
        b.slot==0x50244?6:b.slot==0x50246?7:b.slot==0x50316?8:b.slot==0x50318?9:10;
    if(lighting_index<10 && ns<6){const uint64_t bit=uint64_t(1)<<(ns*10+lighting_index);if(!(lighting_logged&bit)){lighting_logged|=bit;
        xbg_logf("NVN lighting-list range shader=%s stage=%u slot=%#x addr=%#llx abiBytes=%llu actualBytes=%llu source=%s",key,ns,b.slot,(unsigned long long)a,(unsigned long long)lighting_bytes,(unsigned long long)r.size,how);}}
    // [ETERNAL] The first 64 (shader,binding) pairs were all it logged, so later shaders never showed their size. Cap raised (DM_GFX_SSBO_LOG_CAP, default 512);
    // a size that hit DM_GFX_UBO_SSBO_CAP (pool-rest, truncated) logs once more per (shader,binding,size) from its own 512-entry set.
    static std::set<std::pair<std::string,uint32_t>> seen;static std::set<std::tuple<std::string,uint32_t,uint64_t>> seen_capped;
    static const size_t log_cap=[]{const char *e=getenv("DM_GFX_SSBO_LOG_CAP");const long v=e?atol(e):512;return size_t(v>0?v:0);}();
    const bool first_seen=seen.size()<log_cap && seen.insert({key,b.binding}).second,capped_new=!first_seen && r.size && r.size==cap && !strcmp(how,"pool-rest") && seen_capped.size()<512 && seen_capped.insert({key,b.binding,r.size}).second;
    if(first_seen || capped_new){uint32_t w3=0;ubo_word(ns,b.slot+3,w3);
        xbg_logf("NVN bindless ssbo shader=%s binding=%u bank=%u word=%#x addr=%#llx w2=%#x w3=%#x pool=%#llx+%llu -> %s size=%llu",key,b.binding,b.slot>>16,b.slot&0xffffu,(unsigned long long)a,has_size?sz:0u,w3,
            (unsigned long long)pool_base,(unsigned long long)(pool_end-pool_base),how,(unsigned long long)r.size);}
    return r;
}
// Per frame slot: one update-after-bind set mirroring the registered textures (as 2D and 3D views) and samplers, ids 0..POOL-1.
// The slot's previous submission has retired whenever it records (recording_slot), so updates never race the GPU; updates after
// the set was bound in the same recording are what UPDATE_AFTER_BIND allows (the mirror holds one state per submission: draws
// earlier in a submission see a re-registered id's new texture). Unregistered ids hold zero textures / a default sampler.
struct TexEntry{const RegisteredTexture *record=nullptr;uint64_t revision=0,serial=0;Image *im=nullptr;VkImageView view=VK_NULL_HANDLE;uint64_t gen=0,pgen=0;};   // gen/pgen: live_gen / mtl_pool_gen when stored
struct Mirror{VkDescriptorPool pool{};VkDescriptorSet set{};std::vector<TexEntry> tex[2];std::vector<samp_par> par;std::vector<VkSampler> samp;
    const void *ttable=nullptr,*stable=nullptr;uint64_t lg_seen=0,submission=0,check_gen=0,images_epoch=0,samp_epoch=UINT64_MAX,tex_epoch=UINT64_MAX,cache_gen=0;int32_t tex_n=-1;
    std::vector<uint8_t> nn;std::vector<uint32_t> nn_list;std::unordered_map<uint64_t,std::vector<uint32_t>> by_serial;std::unordered_set<const void*> ims;   // ims: images any entry has held (superset; the layout log's membership test, aliases included)
    uint64_t reg_gen=UINT64_MAX,created_seen=0,erased_seen=0,reg_seen=0,nn_frame=UINT64_MAX;   // [ETERNAL] ids holding an image, ids per serial (incremental syncs)
    // [ETERNAL] bindless-events: which image covers an id (cov_im / cov: its content can only change through a write event of bev::log or
    // an explicit note) and the ids that must still be looked at every frame (vol: untracked, not yet stable, not uploaded; vcls: in vol).
    bool ev_valid=false;uint64_t ev_cur=0,ev_epoch=0,ev_live=0,ev_pgen=0,ev_lost=0,ev_rb=0,ev_streak=0,ev_hold=0;   // ev_rb/streak/hold: back-off when rebuilds follow each other
    std::vector<const Image*> cov_im;std::unordered_map<const Image*,std::vector<uint32_t>> cov;std::vector<uint32_t> vol,vol_scr;std::vector<uint8_t> vcls;
    // [ETERNAL] bindless-gen: lvx::log cursor and the live_gen / pool generation this mirror's entries are current for; lv_pend: ids whose liveness changed (looked at in full by the next fresh sync, lv_flag marks them)
    uint64_t lv_cur=0,lv_live=0,lv_pg=0;std::vector<uint32_t> lv_pend;std::vector<uint8_t> lv_flag;};
    // tex_epoch: memo_epoch of the last texture walk (a mutable upgrade replaces views)
Mirror mirror[slot_max];uint64_t cache_gen=1;   // cache_gen: bumped when the sampler cache is destroyed (clear_descriptor_caches)
uint64_t syncs=0,walks=0,tex_writes=0,samp_writes=0,shape_null=0,dead=0,walk_ns=0,full_walks=0,inc_syncs=0,why_walk[7]={};
// Registrations are sparse ordered maps, but shaders address the fixed POOL range directly. Keep that same ID lookup on the
// CPU: the warmed lobby asks for ~19k scan ids per frame, and map::find alone took ~13% of all sampled process cycles.
// Map nodes remain alive until shutdown; updates change their revision in place. Keep four table indices (at most 8 MiB),
// update changed IDs from reg_ids, and reuse them on table switches. Further tables keep the original map lookup rather than
// evict/rebuild on each draw. Liveness depends only on the record's revision and live_gen (all pool/released-serial changes
// bump it); cache that metadata too. Contents, dirty pages and image/layout state stay live.
bool live(const tex_t &t);
struct TextureRegistrationIndex {
    struct Entry{const RegisteredTexture *record=nullptr;uint64_t revision=0,live_generation=0;bool alive=false;};
    struct Table{const std::map<int,RegisteredTexture> *table=nullptr;uint64_t generation=UINT64_MAX,seen=0;std::vector<Entry> records;};
    Table tables[4],*active=nullptr;const std::map<int,RegisteredTexture> *fallback=nullptr;
    uint64_t builds=0,updates=0,fallbacks=0;
    void rebuild(Table &index,const std::map<int,RegisteredTexture> *next,uint64_t gen){
        index.records.assign(POOL,Entry{});
        for(const auto &entry:*next)if(entry.first>0 && uint32_t(entry.first)<POOL)index.records[uint32_t(entry.first)].record=&entry.second;
        index.table=next;index.generation=gen;index.seen=reg_base+reg_ids.size();++builds;
    }
    void select(const std::map<int,RegisteredTexture> *next,uint64_t gen){
        if(active && active->table==next && active->generation==gen)return;
        for(auto &index:tables)if(index.table==next){
            active=&index;fallback=nullptr;
            if(index.generation!=gen){
                if(index.seen<reg_base)rebuild(index,next,gen);   // registration log compacted past this table
                else{
                    for(uint64_t n=index.seen-reg_base;n<reg_ids.size();n++){const uint32_t id=reg_ids[n];if(!id || id>=POOL)continue;
                        auto found=next->find(int(id));const RegisteredTexture *record=found==next->end()?nullptr:&found->second;
                        Entry &entry=index.records[id];if(entry.record!=record){entry=Entry{};entry.record=record;}++updates;
                    }
                    index.generation=gen;index.seen=reg_base+reg_ids.size();
                }
            }
            return;
        }
        for(auto &index:tables)if(!index.table){rebuild(index,next,gen);active=&index;fallback=nullptr;return;}
        active=nullptr;fallback=next;++fallbacks;
    }
    const RegisteredTexture *lookup(uint32_t id,int32_t count)const{
        if(!id || id>=POOL || (count>0 && id>=uint32_t(count)))return nullptr;
        if(active)return active->records[id].record;
        auto found=fallback->find(int(id));return found==fallback->end()?nullptr:&found->second;
    }
    bool alive(uint32_t id,const RegisteredTexture &rec){
        if(!active)return live(rec.texture);
        Entry &entry=active->records[id];
        if(entry.record!=&rec)return live(rec.texture);
        if(entry.revision!=rec.revision || entry.live_generation!=live_gen){
            entry.alive=live(rec.texture);entry.revision=rec.revision;entry.live_generation=live_gen;
        }
        return entry.alive;
    }
    size_t bytes()const{size_t n=0;for(const auto &index:tables)n+=index.records.size()*sizeof(Entry);return n;}
    void reset(){for(auto &index:tables)index=Table{};active=nullptr;fallback=nullptr;builds=updates=fallbacks=0;}
};
TextureRegistrationIndex registration_index;
// Registrations outlive their textures (nvnTextureFinalize does not unregister): a released serial, or storage outside every live
// memory pool, is not touched (its image would be rebuilt from freed memory); its id reads a zero texture.
std::unordered_set<uint64_t> released;
bool live(const tex_t &t){
    if(!t.mem || released.count(t.serial))return false;
    auto it=pools.upper_bound(uintptr_t(t.mem));if(it==pools.begin())return false;--it;
    const uint64_t a=uint64_t(uintptr_t(t.mem));return a>=it->first && a+t.L.size<=uint64_t(it->first)+it->second;
}
// [ETERNAL] bindless-gen: live() for an (address, size, serial) triple, as the registration named it.
bool live_at(uint64_t a,uint64_t size,uint64_t serial){
    if(released.count(serial))return false;
    auto it=pools.upper_bound(uintptr_t(a));if(it==pools.begin())return false;--it;
    return a>=it->first && a+size<=uint64_t(it->first)+it->second;
}
// A pool add (n bytes at p) or delete: `pools` changes, and live_gen only when a registered texture's liveness does. Only textures starting in
// [p, hi) can change: a texture is governed by the pool with the greatest base <= its address; beyond `end` (the next base) nothing changes, and
// beyond every extent involved (the new / old pool, the previous pool) it is dead before and after. Both states are evaluated for those.
void pool_change(uintptr_t p,bool add,size_t n){
    if(add)++lvx::n_add;else ++lvx::n_del;
    if(!lvx::on()){if(add){pools[p]=n;++lvx::n_add_hit;}else{pools.erase(p);++lvx::n_del_hit;}++live_gen;return;}
    size_t old=0;{auto f=pools.find(p);if(f!=pools.end())old=f->second;}
    auto nx=pools.upper_bound(p);uint64_t hi=std::max<uint64_t>(uint64_t(p)+n,uint64_t(p)+old);
    {auto g=pools.lower_bound(p);if(g!=pools.begin()){--g;hi=std::max<uint64_t>(hi,uint64_t(g->first)+g->second);}}
    if(nx!=pools.end())hi=std::min<uint64_t>(hi,uint64_t(nx->first));
    struct C{uint64_t a,size,serial;bool before;};static std::vector<C> cs;cs.clear();
    for(auto it=lvx::addrs.lower_bound(uint64_t(p));it!=lvx::addrs.end() && it->first<hi;++it)cs.push_back({it->first,it->second.size,it->second.serial,live_at(it->first,it->second.size,it->second.serial)});
    if(add)pools[p]=n;else pools.erase(p);
    static std::vector<uint64_t> ch;ch.clear();for(const C &c:cs)if(live_at(c.a,c.size,c.serial)!=c.before)ch.push_back(c.serial);
    if(ch.empty())return;
    std::sort(ch.begin(),ch.end());ch.erase(std::unique(ch.begin(),ch.end()),ch.end());
    ++live_gen;lvx::push(ch.data(),ch.size());if(add)++lvx::n_add_hit;else ++lvx::n_del_hit;
}
// A texture release: the serial joins `released`; live_gen moves only when a registration names that serial.
void tex_released(uint64_t serial){
    ++lvx::n_rel;const bool first=released.insert(serial).second;
    if(!lvx::on()){++live_gen;++lvx::n_rel_hit;return;}
    if(first && lvx::serials.count(serial)){++live_gen;++lvx::n_rel_hit;lvx::push(&serial,1);}
}
// The game-thread pool generation entries are stamped with. mtl_pool_gen moves for every pool the game thread adds or deletes; this one moves
// when such a pool lies under a registered texture (nvn_vk.c keeps the ranges of the last 1024 events), and names the serials in lvx::log.
uint64_t pool_gen_eff(){
    const unsigned long long g=mtl_pool_gen();
    if(!lvx::on())return g;
    if(g==lvx::pg_seen)return lvx::pg_eff;
    if(!lvx::pg_seen){lvx::pg_seen=g;return lvx::pg_eff;}   // nothing is stamped before the first call
    uint64_t lo[64],hi[64];unsigned long long now=g;const int n=mtl_pool_events(lvx::pg_seen,lo,hi,64,&now);
    static std::vector<uint64_t> ch;ch.clear();bool lost=n<0;
    if(!lost){lvx::n_game+=uint64_t(n);
        auto span=[&](uint64_t a,uint64_t b){for(auto it=lvx::addrs.lower_bound(a);it!=lvx::addrs.end() && it->first<b;++it)ch.push_back(it->second.serial);};
        for(int i=0;i<n;i++){span(lo[i],hi[i]);
            if(nvn_sparse_phys_users){uint64_t out[64][2];const int r=nvn_sparse_phys_users(reinterpret_cast<const void*>(lo[i]),hi[i]-lo[i],out,64);   // a physical pool: the textures of virtual pools that map it too
                if(r<0)lost=true;else for(int k=0;k<r;k++)span(out[k][0],out[k][0]+out[k][1]);}}}
    if(lost){++lvx::n_over;++lvx::pg_eff;lvx::push(nullptr,0);}
    else{
        if(!ch.empty()){std::sort(ch.begin(),ch.end());ch.erase(std::unique(ch.begin(),ch.end()),ch.end());++lvx::pg_eff;lvx::push(ch.data(),ch.size());++lvx::n_game_hit;}}
    lvx::pg_seen=now;return lvx::pg_eff;
}
// Bring a mirror's entries up to date with the liveness events since its cursor: entries of the serials concerned are forced stale (gen 0) and their ids
// queued (lv_pend; ids of a registration without an image too: a pool that came back can revive them), every other entry that was current is
// re-stamped with the new generations. Not possible (cursor trimmed, a marker in the log): the stamps stay as they are, the entries read stale
// and the rebuild / full scan visits them, as it always did.
void lv_replay(Mirror &m,uint64_t pg){
    if(m.lv_live==live_gen && m.lv_pg==pg)return;
    const uint64_t end=lvx::base+lvx::log.size();bool full=m.lv_cur<lvx::base;
    if(m.nn.size()!=POOL){m.lv_cur=end;m.lv_live=live_gen;m.lv_pg=pg;return;}   // never walked: no entries yet
    if(!full)for(uint64_t c=m.lv_cur;c<end;c++)if(!lvx::log[size_t(c-lvx::base)]){full=true;break;}
    if(full||!lvx::on()){++lvx::n_full;m.lv_cur=end;m.lv_live=live_gen;m.lv_pg=pg;for(uint32_t id:m.lv_pend)m.lv_flag[id]=0;m.lv_pend.clear();return;}
    const uint64_t t0=timing_clock();++lvx::n_replay;
    static std::unordered_set<uint64_t> ser;ser.clear();for(uint64_t c=m.lv_cur;c<end;c++)ser.insert(lvx::log[size_t(c-lvx::base)]);
    lvx::n_serials+=ser.size();
    if(m.lv_flag.size()!=POOL)m.lv_flag.assign(POOL,0);
    auto pend=[&](uint32_t id){if(!m.lv_flag[id]){m.lv_flag[id]=1;m.lv_pend.push_back(id);}};
    for(uint64_t s:ser){auto f=m.by_serial.find(s);if(f!=m.by_serial.end())for(uint32_t id:f->second)pend(id);}
    for(uint32_t id:m.nn_list){if(!m.nn[id])continue;
        for(int k=0;k<2;k++){TexEntry &e=m.tex[k][id];if(!e.im)continue;
            if(ser.count(e.serial)){e.gen=0;pend(id);}
            else if(e.gen==m.lv_live && e.pgen==m.lv_pg){e.gen=live_gen;e.pgen=pg;++lvx::n_restamp;}}}
    if(m.ev_live==m.lv_live)m.ev_live=live_gen;   // the coverage index stays current for the ids not concerned
    if(m.ev_pgen==m.lv_pg)m.ev_pgen=pg;
    m.lv_cur=end;m.lv_live=live_gen;m.lv_pg=pg;lvx::replay_ns+=timing_clock()-t0;
}
void invalidate(){++cache_gen;for(auto &m:mirror){for(auto &t:m.tex)for(auto &e:t)e=TexEntry{};m.ttable=m.stable=nullptr;}}
void reset_residency();
void destroy(){released.clear();++live_gen;++lvx::n_other;reset_residency();registration_index.reset();for(auto &m:mirror){if(m.pool)vkDestroyDescriptorPool(cfg.device,m.pool,nullptr);m=Mirror{};}
    std::lock_guard<std::mutex> g(layout_mu);if(layout_handle)vkDestroyDescriptorSetLayout(cfg.device,layout_handle,nullptr);layout_handle=VK_NULL_HANDLE;}
bool uses(bool compute){for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute && state.shader[st]->pool_mask)return true;return false;}
VkDescriptorSet slot_set(){VkDescriptorSet s=mirror[slot_index].set;need(s!=VK_NULL_HANDLE,"Bindless pool set used before its sync");return s;}
// The shape the mirror offers a texture in: 2D textures and rectangles as they are; 2D arrays and cube (arrays) as a 2D view of
// their first layer (a 2D sampler on Maxwell reads layer 0 of an arrayed header too); 3D textures in the 3D array.
// 1D, multisample and buffer textures appear in neither (zero texture there).
int shape_of(const RegisteredTexture &r,view_t &v,bool &override_view){
    const int target=r.has_view && r.view.set_target?r.view.target:r.texture.d.target;override_view=false;
    if(target==1 || target==7)return TEX2D;
    if(target==2)return TEX3D;
    if(target==4 || target==8 || target==9){v=r.has_view?r.view:view_t{};const int first=r.has_view && r.view.set_layers?r.view.min_layer:0;
        v.set_target=1;v.target=1;v.set_layers=1;v.min_layer=first;v.nlayers=1;override_view=true;return TEX2D;}
    return -1;
}
uint64_t lazy_null=0;   // [ETERNAL] mirror entries left null because their texture has no image yet
// ---- Residency on demand (DM_GFX_BINDLESS_LAZY=1, the default) ----
// The mirror points only at textures that have an image (creating one for every registered texture took +2.4 GB and the OOM
// killer in the main menu). A draw that reads the pools asks for the ids its shaders can index: Shader::pool_index (the
// shader's index computation, xbg_spirv_poolidx) evaluated over the draw's bound uniform buffers. Such an id ("exact") gets an
// image here at once, so the draw already samples it. When the index set of an access is too wide to enumerate (an index from
// a stage input, a texture fetch or a loop), the uniform tables its slice reads are scanned instead: every u16 half and low 20
// bits of their words that names a registered texture is a "scan" request, served from a smaller budget.
// Images made here are "owned": counted against DM_GFX_BINDLESS_MB and evicted (least recently asked for, scan-only ones first)
// at the first sync of a submission -- before any draw of it has bound the set, so no draw of the submission sees an entry
// change under it; the previous submission's reads are safe because the image is retired with the recording slot. Owned
// images that something rendered into (gpu_written) are given up, not evicted. Per submission at most DM_GFX_BINDLESS_PER_SUB
// images / DM_GFX_BINDLESS_PER_SUB_MB are made (the rest are asked for again by later draws). DM_GFX_BINDLESS_RESIDENT=0: the
// plain lazy mirror; DM_GFX_BINDLESS_LAZY=0: an image for every registered texture (the old behaviour).
struct Conf{bool lazy=true,resident=true;int64_t budget=0,scan_budget=0,sub_bytes=0;uint32_t sub_images=0,keep=0,scan_words=0,log_every=0;};
const Conf &conf(){
    static const Conf c=[]{Conf c;auto num=[](const char *n,long long d){const char *e=getenv(n);return e && *e?strtoll(e,nullptr,0):d;};
        c.lazy=num("DM_GFX_BINDLESS_LAZY",1)!=0;c.resident=num("DM_GFX_BINDLESS_RESIDENT",1)!=0;
        // [ETERNAL] defaults by device memory: the 768 / 192 MB set for 8 GB D2R phones refused ~97k of 263k scanned material
        // textures in Eternal's menu on a 16 GB phone (scan-only 185 MB): those ids sampled null (white / black blotches).
        // Per submission it made at most 24 images / 48 MB, so a texture first sampled in a busy frame stayed blank for several
        // submissions; with the memory for it every requested texture is made in the submission that asks (a first-use hitch
        // instead of a blank surface, as the Switch never shows a referenced texture missing).
        long long def_mb=768,def_scan=192,def_sub=24,def_sub_mb=48;
        {long long kb=0;if(FILE *m=fopen("/proc/meminfo","r")){char ln[128];while(fgets(ln,sizeof ln,m))if(sscanf(ln,"MemTotal: %lld kB",&kb)==1)break;fclose(m);}
         if(kb>=11ll<<20){def_mb=2048;def_scan=1280;def_sub=1024;def_sub_mb=1024;}else if(kb>=7ll<<20){def_mb=1024;def_scan=512;def_sub=96;def_sub_mb=192;}}
        c.budget=std::max<long long>(num("DM_GFX_BINDLESS_MB",def_mb),16)<<20;c.scan_budget=std::max<long long>(num("DM_GFX_BINDLESS_SCAN_MB",def_scan),0)<<20;
        if(c.scan_budget>c.budget)c.scan_budget=c.budget;
        c.sub_images=uint32_t(std::max<long long>(num("DM_GFX_BINDLESS_PER_SUB",def_sub),1));c.sub_bytes=std::max<long long>(num("DM_GFX_BINDLESS_PER_SUB_MB",def_sub_mb),1)<<20;
        c.keep=uint32_t(std::max<long long>(num("DM_GFX_BINDLESS_KEEP",8),1));c.scan_words=uint32_t(std::min<long long>(std::max<long long>(num("DM_GFX_BINDLESS_SCAN_WORDS",16384),0),16384));
        c.log_every=uint32_t(std::max<long long>(num("DM_GFX_BINDLESS_LOG",256),1));
        xbg_logf("NVN bindless: lazy mirror %d (DM_GFX_BINDLESS_LAZY), on-demand residency %d (DM_GFX_BINDLESS_RESIDENT) budget %lld MB, scan %lld MB, per submission %u images / %lld MB, keep %u submissions, scan %u words",
            int(c.lazy),int(c.resident),(long long)(c.budget>>20),(long long)(c.scan_budget>>20),c.sub_images,(long long)(c.sub_bytes>>20),c.keep,c.scan_words);
        return c;}();
    return c;
}
struct Owned{Image *im=nullptr;int64_t bytes=0;uint64_t last_exact=0,last_use=0;std::unordered_set<uint32_t> ids;};   // ids: mirror entries that point at it (a set: one placeholder texture can sit under tens of thousands of ids; a vector + std::find was 68% of the phone CPU)
std::unordered_map<uint64_t,Owned> owned;int64_t owned_bytes=0;
// [ETERNAL] scan-only share of owned_bytes (entries never asked for exactly). A scan request was admitted against the scan budget
// with owned_bytes, exact images included: 1 GB exact + 0.3 GB scan refused scan textures at a 1.25 GB scan budget although the
// scan share was 0.3 GB (null textures for wide-indexed materials). Now scan requests check the scan share against the scan
// budget and the total against the total budget (DM_GFX_BINDLESS_SCAN_ACCOUNT=0: the old total-vs-scan-budget test).
int64_t owned_scan_bytes=0;
bool scan_account(){static const bool on=[]{const char *e=getenv("DM_GFX_BINDLESS_SCAN_ACCOUNT");const bool v=!(e && *e=='0');if(!v)xbg_logf("NVN DM_GFX_BINDLESS_SCAN_ACCOUNT=0 (scan admission by total owned bytes)");return v;}();return on;}
std::vector<uint64_t> exact_stamp,scan_stamp;std::vector<uint8_t> valid;   // per id: submission it was last asked for; registered + live + mirrorable (full walk)
std::vector<uint32_t> want_exact,want_scan;size_t done_exact=0,done_scan=0;uint64_t want_sub=0;   // this submission's requests, and how far they are served
uint32_t sub_made=0;int64_t sub_made_bytes=0,want_room=0;std::unordered_map<uint64_t,std::pair<uint64_t,uint64_t>> scanned;   // per submission: key -> scanned range
// [ETERNAL] eval_cache was keyed by the program, its constant-address words and the bound table ranges, and reused for 64
// submissions: a table rewritten in place (CPU, OP_UPDATE_UB) kept the ids of its old contents, so a new material's texture was
// never made resident (null in the mirror). A hit now re-reads every word the evaluation read (`reads`: slot << 24 | word,
// value, ok << 32) and evaluates again on any difference; an evaluation reading more than 4096 words is kept for its own
// submission only. Table scans are forgotten when OP_UPDATE_UB writes into a scanned range (ub_written).
// DM_GFX_BINDLESS_EVAL_CHECK=0: the old range-only key with its 64-submission lifetime and per-submission scans.
struct Hit{uint64_t stamp=0;std::vector<uint32_t> ids;uint16_t scan=0;bool overflow=false;std::vector<std::pair<uint32_t,uint64_t>> reads;};std::unordered_map<uint64_t,Hit> eval_cache;
bool eval_check(){static const bool on=[]{const char *e=getenv("DM_GFX_BINDLESS_EVAL_CHECK");const bool v=!(e && *e=='0');if(!v)xbg_logf("NVN DM_GFX_BINDLESS_EVAL_CHECK=0 (bindless id cache by range only)");return v;}();return on;}
uint64_t eval_stale=0,scan_forgot=0;
// [ETERNAL] DM_GFX_RESIDENCY_FAST (default 1; 2 = verify: the shortcuts are computed but the old work still runs and any difference is
// logged): begin_submission walked all ~13k owned images every submission (find_image + gpu_written, ~0.6 ms), the scan requests of
// bound uniform tables (~4k ids a submission, the same ids every time) were pushed and served again each submission, and sync ran
// twice per draw (draw() and descriptors()). Now: the owned walk runs on an image erasure, every 64 submissions or when the counters
// say the budget is over; an id whose scan request was settled (resident / nothing to make) is not asked again until the
// registrations, live set, images or pool change (res_gen); the second sync of a draw returns when the state stamp equals the one
// the first sync finished with. DM_GFX_SCAN_EVICT (default 1): when scan requests are refused for the scan budget, scan-only images
// not asked for DM_GFX_SCAN_EVICT_AGE (600) submissions are evicted (DM_GFX_SCAN_EVICT_MB per round, one round per
// DM_GFX_SCAN_EVICT_EVERY submissions); before, scan-only images filled the scan budget in the first minute and were never evicted.
int res_fast(){static const int v=[]{const char *e=getenv("DM_GFX_RESIDENCY_FAST");int v=e && *e?atoi(e):1;xbg_logf("NVN DM_GFX_RESIDENCY_FAST=%d (owned walk / scan re-asks / second sync per draw; 2 = verify)",v);return v;}();return v;}
bool scan_evict_on(){static const bool v=[]{const char *e=getenv("DM_GFX_SCAN_EVICT");const bool v=!(e && *e=='0');xbg_logf("NVN DM_GFX_SCAN_EVICT=%d (LRU eviction of stale scan-only images when scan requests are refused)",int(v));return v;}();return v;}
struct EvictConf{uint64_t age,every;int64_t bytes;};
const EvictConf &evict_conf(){static const EvictConf c=[]{auto num=[](const char *n,long long d){const char *e=getenv(n);return e && *e?strtoll(e,nullptr,0):d;};
    EvictConf c{uint64_t(std::max<long long>(num("DM_GFX_SCAN_EVICT_AGE",600),2)),uint64_t(std::max<long long>(num("DM_GFX_SCAN_EVICT_EVERY",32),1)),std::max<long long>(num("DM_GFX_SCAN_EVICT_MB",64),1)<<20};
    xbg_logf("NVN scan evict: age %llu submissions, one round per %llu, %lld MB per round",(unsigned long long)c.age,(unsigned long long)c.every,(long long)(c.bytes>>20));return c;}();return c;}
struct RFast{uint64_t walk_skipped=0,walks=0,scan_skipped=0,sync_skipped=0,sync_runs=0,verify_bad=0,evict_rounds=0,evict_none=0,refused=0;}rf;
std::vector<uint64_t> scan_ok,scan_would;   // per id: res_gen() at which its scan request was settled (0: ask)
const void *res_tt=nullptr;int32_t res_n=0;   // the registration table / size the current sync looks ids up in
uint64_t res_gen(){uint64_t h=(tex_reg_gen+1)*0x9E3779B97F4A7C15ull;h=(h^live_gen)*0x100000001B3ull;h=(h^images_epoch)*0x100000001B3ull;h=(h^uint64_t(uintptr_t(res_tt)))*0x100000001B3ull;h=(h^uint64_t(uint32_t(res_n)))*0x100000001B3ull;return h|1;}
bool scan_pressure=false;uint64_t scan_evict_next=0,owned_walk_sub=0,last_sync_stamp=0;std::unordered_set<uint32_t> refused_logged;
XbgPoolIdxScratch scratch;XbgPoolIdxResult result;
struct Counters{uint64_t asked_exact=0,asked_scan=0,made=0,made_bytes=0,evicted=0,evicted_bytes=0,over_budget=0,over_scan=0,limited=0,unmapped=0,evals=0,cache_hits=0,narrow=0,wide=0,scans=0,scan_words=0,eval_ns=0,given_up=0;}cnt,cnt_total;
// Reads for the evaluator: a slot's whole bound range is checked against the live pools once per evaluation.
struct Reader{unsigned ns;uint16_t checked=0,ok=0;std::vector<std::pair<uint32_t,uint64_t>> *log=nullptr;};
bool read_word_raw(Reader &r,uint32_t slot,uint32_t word,uint32_t *out);
bool read_word(void *ctx,uint32_t slot,uint32_t word,uint32_t *out){
    Reader &r=*static_cast<Reader*>(ctx);const bool ok=read_word_raw(r,slot,word,out);
    if(r.log){if(r.log->size()<4096)r.log->push_back({(slot<<24)|(word&0xffffffu),(ok?uint64_t(*out):0)|uint64_t(ok)<<32});else r.log=nullptr;}
    return ok;
}
bool read_word_raw(Reader &r,uint32_t slot,uint32_t word,uint32_t *out){
    if(slot>=16)return false;const NVNbufferRange &u=state.ub[r.ns][slot];
    if(!u.address || uint64_t(word)*4+4>u.size)return false;
    if(!(r.checked>>slot&1)){r.checked|=uint16_t(1u<<slot);if(guest_ok(u.address,4))r.ok|=uint16_t(1u<<slot);else ++cnt.unmapped;}
    if(!(r.ok>>slot&1) || !guest_ok(u.address+uint64_t(word)*4,4))return false;   // per word: a block may outrun its pool
    memcpy(out,reinterpret_cast<const void*>(uintptr_t(u.address+uint64_t(word)*4)),4);return true;
}
// [ETERNAL] OP_UPDATE_UB wrote [a, a+n): scans of tables over it are done again by the next draw that indexes them
void ub_written(uint64_t a,uint64_t n){if(scanned.empty() || !eval_check())return;
    for(auto it=scanned.begin();it!=scanned.end();){if(a<it->second.first+it->second.second && it->second.first<a+n){it=scanned.erase(it);++scan_forgot;}else ++it;}}
void reset_submission(){want_exact.clear();want_scan.clear();done_exact=done_scan=0;want_sub=slot_serial;sub_made=0;sub_made_bytes=0;scanned.clear();}
// Words of a uniform table as texture ids (u16 halves and the low 20 bits), once per bound range and submission.
void scan_table(unsigned ns,unsigned slot){
    const NVNbufferRange &u=state.ub[ns][slot];if(!u.address || u.size<4 || valid.size()!=POOL)return;
    if(!scanned.emplace((u.address*31)^u.size^(uint64_t(slot)<<58),std::make_pair(u.address,u.size)).second)return;
    const int mode=res_fast();const bool fast=mode>=1 && scan_ok.size()==POOL;const uint64_t gen=fast?res_gen():0;
    const uint64_t words=std::min<uint64_t>(std::min<uint64_t>(u.size,pool_avail(u.address))/4,conf().scan_words);if(!words || !guest_ok(u.address,words*4)){++cnt.unmapped;return;}
    ++cnt.scans;cnt.scan_words+=words;const uint32_t *p=reinterpret_cast<const uint32_t*>(uintptr_t(u.address));
    for(uint64_t i=0;i<words;i++){const uint32_t v=p[i];const uint32_t c[3]={v&0xfffffu,v&0xffffu,v>>16};
        for(uint32_t id:c)if(id && id<POOL && valid[id] && scan_stamp[id]!=slot_serial && exact_stamp[id]!=slot_serial){scan_stamp[id]=slot_serial;   // scan_stamp doubles as the LRU stamp of scan_lru_evict
            if(fast && scan_ok[id]==gen){if(mode==1){++rf.scan_skipped;continue;}scan_would[id]=slot_serial;}   // settled at this registration / image generation: nothing for serve to do (mode 2: asked anyway, serve checks)
            want_scan.push_back(id);++cnt.asked_scan;}}
}
// [ETERNAL] a scan request the budget refused (the id samples the null texture): remember the pressure for scan_lru_evict and log
// the first ids (a refused id is asked again each submission).
void note_refused(uint32_t id,int64_t est,const char *why){scan_pressure=true;++rf.refused;
    if(refused_logged.size()<64 && refused_logged.insert(id).second)xbg_logf("NVN bindless: id %u refused (%s): %.1f MB wanted, owned %.1f MB (scan-only %.1f MB) of %lld MB / scan %lld MB (sub %llu)",id,why,est/1048576.0,owned_bytes/1048576.0,owned_scan_bytes/1048576.0,(long long)(conf().budget>>20),(long long)(conf().scan_budget>>20),(unsigned long long)slot_serial);}
// The ids the current draw / dispatch can index, appended to this submission's requests.
void request(bool compute){
    if(!conf().lazy || !conf().resident)return;
    if(exact_stamp.size()!=POOL){exact_stamp.assign(POOL,0);scan_stamp.assign(POOL,0);scan_ok.assign(POOL,0);scan_would.assign(POOL,0);}
    if(want_sub!=slot_serial)reset_submission();
    // draw() and descriptors() both sync for the same draw: evaluate once per draw / dispatch (not per binding state: uniform
    // updates in place, OP_UPDATE_UB, change the words without a rebind).
    // The shaders and binding generations are in the key too, for draws that return before they are counted.
    static uint64_t last_key=0;uint64_t key=((stats.draws.load(std::memory_order_relaxed)+stats.dispatches.load(std::memory_order_relaxed))*2+uint64_t(compute))^(slot_serial<<44);
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute){key=(key^uint64_t(uintptr_t(state.shader[st])))*0x100000001B3ull;key=(key^buf_gen[nvn_stage[st]])*0x100000001B3ull;}
    if(key==last_key)return;last_key=key;
    const uint64_t t0=timing_clock();
    if(eval_cache.size()>16384)eval_cache.clear();
    for(unsigned st=0;st<6;st++){if(!state.shader[st] || (st==5)!=compute || !state.shader[st]->pool_index)continue;
        const XbgPoolIdxProgram &p=*state.shader[st]->pool_index;const unsigned ns=nvn_stage[st];Reader rd{ns};
        // Key: the program, the words it reads at constant addresses, and the bound ranges of the tables it indexes.
        uint64_t h=uint64_t(uintptr_t(&p))*0x9E3779B97F4A7C15ull^ns;
        for(uint32_t kw:p.key_words){uint32_t v=0;if(!read_word(&rd,kw>>24,kw&0xffffffu,&v))v=0xdeadbeefu;h=(h^v^(uint64_t(kw)<<32))*0x100000001B3ull;}
        for(unsigned s=0;s<16;s++)if(p.table_slots>>s&1){const NVNbufferRange &u=state.ub[ns][s];h=(h^u.address)*0x100000001B3ull;h=(h^u.size^(uint64_t(s)<<56))*0x100000001B3ull;}
        Hit &hit=eval_cache[h];bool stale=!hit.stamp || slot_serial-hit.stamp>64;   // the range key alone: re-read now and then
        if(!stale && eval_check()){   // the words the evaluation read, as they are now
            if(hit.overflow)stale=hit.stamp!=slot_serial;
            else{Reader cr{ns};for(auto &w:hit.reads){uint32_t v=0;const bool ok=read_word_raw(cr,w.first>>24,w.first&0xffffffu,&v);if(((ok?uint64_t(v):0)|uint64_t(ok)<<32)!=w.second){stale=true;break;}}}
            if(stale)++eval_stale;}
        if(stale){
            result.ids[0].clear();result.ids[1].clear();result.scan[0]=result.scan[1]=0;result.narrow=result.wide=0;
            hit.reads.clear();if(eval_check())rd.log=&hit.reads;
            xbg_spirv_poolidx_eval(p,read_word,&rd,scratch,result);++cnt.evals;cnt.narrow+=result.narrow;cnt.wide+=result.wide;
            hit.overflow=eval_check() && !rd.log;rd.log=nullptr;if(hit.overflow)hit.reads.clear();
            hit.ids.clear();for(auto &v:result.ids)for(uint32_t id:v)if(id && id<POOL)hit.ids.push_back(id);std::sort(hit.ids.begin(),hit.ids.end());hit.ids.erase(std::unique(hit.ids.begin(),hit.ids.end()),hit.ids.end());
            hit.scan=uint16_t(result.scan[0]|result.scan[1]);hit.stamp=slot_serial;}
        else ++cnt.cache_hits;
        for(uint32_t id:hit.ids)if(exact_stamp[id]!=slot_serial){exact_stamp[id]=slot_serial;want_exact.push_back(id);++cnt.asked_exact;}
        if(hit.scan && conf().scan_budget)for(unsigned s=0;s<16;s++)if(hit.scan>>s&1)scan_table(ns,s);}
    cnt.eval_ns+=timing_clock()-t0;
}
void forget(Owned &o){owned_bytes-=o.bytes;if(!o.last_exact)owned_scan_bytes-=o.bytes;o.bytes=0;}
// Drops the image of an owned texture (as nvnTextureFinalize does: retired with the recording slot) and clears every mirror
// entry that points at it, so no later walk can keep a descriptor of the dead view.
void evict(uint64_t serial,Owned &o){
    auto it=images.find(serial);
    if(it!=images.end() && it->second.get()==o.im){note_erased(it->first);retire_object(it->second);images.erase(it);image_index_dirty=true;++images_epoch;++memo_check_gen;++memo_bump[2];}
    for(uint32_t id:o.ids)for(auto &m:mirror)for(auto &t:m.tex)if(id<t.size() && t[id].serial==serial)t[id]=TexEntry{};
    ++cnt.evicted;cnt.evicted_bytes+=uint64_t(o.bytes);forget(o);
}
// First sync of a submission: forget images that died or became render targets, then evict down to the budget.
uint64_t owned_checked_epoch=0;   // images_epoch at the last owned check: no image erased since = every owned image still current
// [ETERNAL] Evicts scan-only images that no scan request named for evict_conf().age submissions, when scan requests were refused
// for the scan budget (note_refused): the guesses of an earlier area give way to the current one. Only images the last two
// submissions did not touch (slot_use); the image is retired with the recording slot (evict) so a submission in flight keeps it.
void scan_lru_evict(){
    if(!scan_pressure || slot_serial<scan_evict_next || !scan_evict_on() || scan_stamp.size()!=POOL)return;
    const EvictConf &ec=evict_conf();scan_pressure=false;scan_evict_next=slot_serial+ec.every;++rf.evict_rounds;
    std::vector<std::pair<uint64_t,uint64_t>> victims;
    for(auto &e:owned){const Owned &o=e.second;if(o.last_exact || o.im->gpu_written || o.im->slot_use+2>slot_serial)continue;
        uint64_t last=o.last_use;for(uint32_t id:o.ids)if(id<POOL)last=std::max(last,std::max(scan_stamp[id],exact_stamp[id]));   // asked for since (scan_table stamps without serving)
        if(last+ec.age<=slot_serial)victims.push_back({last,e.first});}
    std::sort(victims.begin(),victims.end());
    int64_t freed=0;size_t n=0;const int64_t scan_before=owned_scan_bytes;
    for(auto &v:victims){if(freed>=ec.bytes)break;auto it=owned.find(v.second);if(it==owned.end())continue;
        freed+=it->second.bytes;++n;evict(v.second,it->second);owned.erase(it);}
    if(!n){++rf.evict_none;if(rf.evict_none<=4)xbg_logf("NVN scan evict sub=%llu: scan requests refused but no scan-only image is stale (%zu candidates younger than %llu submissions; scan-only %.1f MB)",(unsigned long long)slot_serial,owned.size(),(unsigned long long)ec.age,owned_scan_bytes/1048576.0);return;}
    if(rf.evict_rounds<=16 || (rf.evict_rounds&63)==0)xbg_logf("NVN scan evict sub=%llu: evicted %zu scan-only images %.1f MB (%zu stale; oldest asked %llu submissions ago); scan-only %.1f -> %.1f MB",
        (unsigned long long)slot_serial,n,freed/1048576.0,victims.size(),(unsigned long long)(slot_serial-victims.front().first),scan_before/1048576.0,owned_scan_bytes/1048576.0);
}
void begin_submission(){
    int64_t scan_only=0;const bool recheck=owned_checked_epoch!=images_epoch;const uint64_t epoch0=images_epoch;owned_checked_epoch=images_epoch;
    const int64_t limit=std::max<int64_t>(conf().budget-std::min<int64_t>(want_room,conf().sub_bytes),conf().budget/2);want_room=0;
    // [ETERNAL] The owned walk (find_image + gpu_written of every owned image) only when an image was erased, every 64 submissions, or
    // when the incremental counters say a budget is over (they are exact in the walk). An owned image rendered into meanwhile only
    // counts against the budget until then; the eviction paths give such an image up instead of dropping it (scan_lru_evict skips it).
    const bool fast=res_fast()!=0;
    struct EpochOwn{uint64_t e0;bool on;~EpochOwn(){if(on && owned_checked_epoch==e0)owned_checked_epoch=images_epoch;}}epoch_own{epoch0,fast};   // the epoch bumps since the check are our own evictions (each removes its entry from owned): the next submission needs no recheck for them
    const bool skip_walk=fast && !recheck && slot_serial-owned_walk_sub<64 && owned_bytes<=limit && owned_scan_bytes<=conf().scan_budget;
    if(skip_walk && res_fast()==1){++rf.walk_skipped;scan_only=owned_scan_bytes;}
    else{
        const size_t before=owned.size();const int64_t scan_before=owned_scan_bytes;uint64_t gave_up=cnt.given_up;
        for(auto it=owned.begin();it!=owned.end();){Owned &o=it->second;
            if(recheck && find_image(it->first)!=o.im){forget(o);it=owned.erase(it);continue;}   // released by the game (or replaced)
            if(o.im->gpu_written){forget(o);++cnt.given_up;it=owned.erase(it);continue;}   // rendered into: its content is not in guest memory
            if(!o.last_exact)scan_only+=o.bytes;++it;}
        owned_scan_bytes=scan_only;   // exact again after the clean-up (forget keeps it from here)
        ++rf.walks;owned_walk_sub=slot_serial;
        if(skip_walk && (owned.size()!=before || scan_before!=scan_only || gave_up!=cnt.given_up)){if(++rf.verify_bad<=8)xbg_logf("NVN residency verify: owned walk would have been skipped but changed %zu -> %zu images, scan-only %.1f -> %.1f MB, given up +%llu (sub %llu)",before,owned.size(),scan_before/1048576.0,scan_only/1048576.0,(unsigned long long)(cnt.given_up-gave_up),(unsigned long long)slot_serial);}}
    scan_lru_evict();scan_only=owned_scan_bytes;
    if(owned_bytes<=limit && scan_only<=conf().scan_budget)return;
    std::vector<std::pair<std::pair<uint64_t,uint64_t>,uint64_t>> order;order.reserve(owned.size());
    const bool scan_lu=res_fast() && scan_stamp.size()==POOL;   // [ETERNAL] scan_table no longer serves (and so no longer stamps last_use of) settled ids: their stamp is scan_stamp
    for(auto &e:owned){const Owned &o=e.second;if(o.last_exact && o.last_exact+chunk::scaled(conf().keep)>=slot_serial)continue;uint64_t lu=o.last_use;if(scan_lu && !o.last_exact)for(uint32_t id:o.ids)if(id<POOL)lu=std::max(lu,scan_stamp[id]);order.push_back({{o.last_exact,lu},e.first});}
    std::sort(order.begin(),order.end());
    for(auto &e:order){if(owned_bytes<=limit && scan_only<=conf().scan_budget)break;auto it=owned.find(e.second);if(it==owned.end())continue;
        const bool scan=!it->second.last_exact;if(owned_bytes<=limit && !scan)continue;   // only the scan budget is over: evict scan-only ones
        if(scan)scan_only-=it->second.bytes;evict(e.second,it->second);owned.erase(it);}
}
// [ETERNAL] State the mirror sync depends on (see sync): equal before the second sync of a draw to the value the first one finished with
// means nothing it looks at moved, and it would only repeat request()'s early-out and the dirty tests (~0.5 us, twice a draw).
uint64_t sync_stamp(bool compute){
    uint64_t h=(stats.draws.load(std::memory_order_relaxed)+stats.dispatches.load(std::memory_order_relaxed))*2+uint64_t(compute);
    auto mix=[&](uint64_t v){h=(h^v)*0x100000001B3ull;h^=h>>29;};
    mix(slot_serial);mix(slot_index);mix(tex_reg_gen);mix(memo_check_gen);mix(images_epoch);mix(live_gen);mix(memo_epoch.load());mix(cache_gen);mix(uint64_t(mtl_pool_gen()));
    mix(created_base+created_serials.size());mix(erased_base+erased_serials.size());mix(reg_base+reg_ids.size());mix(left_general_base+left_general.size());
    mix(state.texture_pool.pool?uint64_t(uintptr_t(state.texture_pool.pool->mem)):0);mix(uint64_t(state.texture_pool.off));mix(uint64_t(uint32_t(state.texture_pool.n)));
    mix(state.sampler_pool.pool?uint64_t(uintptr_t(state.sampler_pool.pool->mem)):0);mix(uint64_t(state.sampler_pool.off));mix(uint64_t(uint32_t(state.sampler_pool.n)));
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute){mix(uint64_t(uintptr_t(state.shader[st])));mix(buf_gen[nvn_stage[st]]);mix(tex_gen[nvn_stage[st]]);}
    return h|1;
}
void sync_impl(VkCommandBuffer cmd,bool compute,bool stamp_hit);
// [ETERNAL] bindless-events: counters (logged with the sync line) and the drain of the tracker's write events into bev::log.
uint64_t ev_passes=0,ev_rebuilds=0,ev_why[7]={},ev_events=0,ev_images=0,ev_replay=0,ev_vol=0,ev_volq=0,ev_drain_ns=0,ev_unknown=0,rc_ns=0,rc_passes=0,rc_examined=0,rc_visited=0,ev_cov_fail[3]={},ev_backoffs=0;
void ev_drain(){
    if(bev::epoch!=images_epoch){bev::base+=bev::log.size();bev::log.clear();bev::carry.clear();bev::epoch=images_epoch;}   // an erased Image would dangle: every mirror rebuilds (its epoch differs)
    if(!bev::ring_init){bev::ring_init=true;if(nvn_dirty_event_head)bev::ring=nvn_dirty_event_head();}   // the first pass of a mirror is a full scan anyway
    nvn_dirty_ev buf[256];const size_t n0=bev::log.size();auto add=[](Image &im){bev::note(im);};
    for(Image *im:bev::carry)bev::note(*im);bev::carry.clear();   // get_image skipped these in the submission their event was replayed in (checked already): look again now
    for(;;){const int n=nvn_dirty_event_read(&bev::ring,buf,256);
        if(n<0){++bev::lost;continue;}   // events overwritten before they were read: nothing is known
        if(!n)break;
        for(int i=0;i<n;i++){++ev_events;
            for_images_overlapping(uint64_t(buf[i].lo),uint64_t(buf[i].len),add);   // direct users of the written pages
            if(nvn_sparse_phys_users){uint64_t out[64][2];const int r=nvn_sparse_phys_users(reinterpret_cast<const void*>(buf[i].lo),uint64_t(buf[i].len),out,64);   // textures of virtual pools that map them
                if(r<0){++bev::lost;++ev_unknown;}else for(int k=0;k<r;k++)for_images_overlapping(out[k][0],out[k][1],add);}}}
    ev_images+=bev::log.size()-n0;
    uint64_t lo=bev::base+bev::log.size();for(auto &mm:mirror)if(mm.ev_valid && mm.ev_cur<lo)lo=mm.ev_cur;   // entries every valid mirror has replayed are dropped
    if(lo>bev::base){bev::log.erase(bev::log.begin(),bev::log.begin()+ptrdiff_t(lo-bev::base));bev::base=lo;}
    ++bev::mark;   // a note after this drain starts a new entry: merging it into one a mirror has replayed already would hide it from that mirror
}
void sync(VkCommandBuffer cmd,bool compute){
    const int mode=res_fast();if(!mode){sync_impl(cmd,compute,false);return;}
    const bool hit=sync_stamp(compute)==last_sync_stamp;
    if(hit && mode==1){++rf.sync_skipped;return;}   // the first sync of this draw / dispatch finished with this very state
    ++rf.sync_runs;const uint64_t ss=slot_serial;
    sync_impl(cmd,compute,hit);
    last_sync_stamp=slot_serial==ss?sync_stamp(compute):0;   // a submission that ended inside: the new slot's mirror is walked by the next sync
}
void sync_impl(VkCommandBuffer cmd,bool compute,bool stamp_hit){
    need(available,"Bindless pool arrays without descriptor indexing");Mirror &m=mirror[slot_index];
    if(!m.set){
        VkDescriptorPoolSize sizes[2]={{VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,2*POOL},{VK_DESCRIPTOR_TYPE_SAMPLER,POOL}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};pi.flags=VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT_EXT;pi.maxSets=1;pi.poolSizeCount=2;pi.pPoolSizes=sizes;
        VK(vkCreateDescriptorPool(cfg.device,&pi,nullptr,&m.pool));VkDescriptorSetLayout l=layout();need(l!=VK_NULL_HANDLE,"Bindless set-1 layout unavailable");
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=m.pool;ai.descriptorSetCount=1;ai.pSetLayouts=&l;VK(vkAllocateDescriptorSets(cfg.device,&ai,&m.set));
        for(auto &t:m.tex)t.assign(POOL,TexEntry{});m.par.assign(POOL,samp_par{});m.samp.assign(POOL,VK_NULL_HANDLE);
        xbg_logf("NVN bindless: slot %u pool mirror set created (%u 2D + %u 3D textures, %u samplers, update-after-bind)",slot_index,POOL,POOL,POOL);}
    const uint64_t pgn=pool_gen_eff();lv_replay(m,pgn);   // [ETERNAL] bindless-gen: liveness events first (entries are compared with live_gen / pgn below)
    const std::map<int,RegisteredTexture> *tt=&legacy_textures;if(state.texture_pool.pool){auto f=textures.find(pool_key(&state.texture_pool));if(f!=textures.end())tt=&f->second;}
    const std::map<int,samp_par> *stab=&legacy_samplers;if(state.sampler_pool.pool){auto f=samplers.find(pool_key(&state.sampler_pool));if(f!=samplers.end())stab=&f->second;}
    const bool fresh=m.submission!=slot_serial;
    const bool resident=conf().lazy && conf().resident;
    if(resident && fresh){begin_submission();
        if(cnt_total.made+cnt.made && (slot_serial%conf().log_every)==0){
            int64_t scan_only=0;for(auto &e:owned)if(!e.second.last_exact)scan_only+=e.second.bytes;
            xbg_logf("NVN bindless resident sub=%llu: owned %zu images %.1f MB (scan-only %.1f MB) of %lld MB | last %u subs: asked %llu exact + %llu scan, made %llu (%.1f MB), evicted %llu (%.1f MB), given up %llu, over budget %llu (scan share %llu), per-sub limited %llu, unmapped %llu; evals %llu (cached %llu, stale %llu, accesses narrow %llu wide %llu), table scans %llu (%llu words, forgotten %llu), %.2f ms",
                (unsigned long long)slot_serial,owned.size(),owned_bytes/1048576.0,scan_only/1048576.0,(long long)(conf().budget>>20),conf().log_every,(unsigned long long)cnt.asked_exact,(unsigned long long)cnt.asked_scan,
                (unsigned long long)cnt.made,cnt.made_bytes/1048576.0,(unsigned long long)cnt.evicted,cnt.evicted_bytes/1048576.0,(unsigned long long)cnt.given_up,(unsigned long long)cnt.over_budget,(unsigned long long)cnt.over_scan,(unsigned long long)cnt.limited,(unsigned long long)cnt.unmapped,
                (unsigned long long)cnt.evals,(unsigned long long)cnt.cache_hits,(unsigned long long)eval_stale,(unsigned long long)cnt.narrow,(unsigned long long)cnt.wide,(unsigned long long)cnt.scans,(unsigned long long)cnt.scan_words,(unsigned long long)scan_forgot,cnt.eval_ns/1e6);
            if(res_fast() || scan_evict_on())xbg_logf("NVN residency fast (since start): owned walks %llu skipped %llu, scan re-asks skipped %llu, syncs run %llu second-syncs skipped %llu, scan requests refused %llu, scan evict rounds %llu (nothing stale %llu), verify mismatches %llu",
                (unsigned long long)rf.walks,(unsigned long long)rf.walk_skipped,(unsigned long long)rf.scan_skipped,(unsigned long long)rf.sync_runs,(unsigned long long)rf.sync_skipped,(unsigned long long)rf.refused,(unsigned long long)rf.evict_rounds,(unsigned long long)rf.evict_none,(unsigned long long)rf.verify_bad);
            cnt_total.made+=cnt.made;cnt_total.evicted+=cnt.evicted;cnt=Counters{};}}
    // Mirror state before this sync makes anything: when only our own creations moved it, the new ids are written one by one.
    const uint64_t epoch=memo_epoch.load();const bool views_moved=m.tex_epoch!=epoch;
    const bool tex_dirty=fresh || views_moved || m.ttable!=tt || m.check_gen!=memo_check_gen || m.images_epoch!=images_epoch || m.tex_n!=state.texture_pool.n;
    const bool samp_dirty=m.stable!=stab || m.samp_epoch!=memo_epoch.load() || m.cache_gen!=cache_gen;
    // A get_image below can end the submission (read preflight: cpu_access -> gpu_sync): later transitions then go to the new
    // slot's command buffer, never into the submitted one. `m` stays the old slot's mirror (retired, so its writes are safe);
    // the new slot's mirror is walked by the next sync (descriptors() syncs again; its build is abandoned and redone).
    const uint64_t s0=slot_serial;auto live_cmd=[&]{if(slot_serial!=s0)cmd=recording_slot().cmd;return cmd;};
    registration_index.select(tt,tex_reg_gen);
    auto lookup=[&](uint32_t id)->const RegisteredTexture*{return registration_index.lookup(id,state.texture_pool.n);};
    std::vector<uint32_t> made;
    res_tt=tt;res_n=state.texture_pool.n;
    if(resident){request(compute);
        // Images for this submission's requests: exact ones first, then scan ones within the scan budget.
        auto serve=[&](std::vector<uint32_t> &want,size_t &done,bool exact){
            const uint64_t gen=res_gen();const int mode=res_fast();   // [ETERNAL] settled(): this id needs nothing from serve until res_gen moves (scan_table skips it then)
            auto settled=[&](uint32_t id){if(mode>=1)scan_ok[id]=gen;};
            for(;done<want.size() && slot_serial==s0;done++){const uint32_t id=want[done];const RegisteredTexture *rec=lookup(id);
                if(!rec || !registration_index.alive(id,*rec)){settled(id);continue;}
                view_t v{};bool over=false;if(shape_of(*rec,v,over)<0){settled(id);continue;}
                const uint64_t serial=rec->texture.serial;
                if(Image *im=find_image(serial)){auto o=owned.find(serial);if(o!=owned.end() && o->second.im==im){o->second.last_use=slot_serial;if(exact){if(!o->second.last_exact)owned_scan_bytes-=o->second.bytes;o->second.last_exact=slot_serial;}}settled(id);continue;}
                if(sub_made>=conf().sub_images || sub_made_bytes>=conf().sub_bytes){++cnt.limited;continue;}
                const int64_t est=int64_t(rec->texture.L.size);
                if(exact || !scan_account()){if(owned_bytes+est>(exact?conf().budget:conf().scan_budget)){++cnt.over_budget;if(exact)want_room+=est;else note_refused(id,est,"scan, total over scan budget");continue;}}
                else if(owned_bytes+est>conf().budget || owned_scan_bytes+est>conf().scan_budget){++cnt.over_scan;note_refused(id,est,owned_bytes+est>conf().budget?"scan, total budget":"scan, scan budget");continue;}
                if(!guest_ok(uint64_t(uintptr_t(rec->texture.mem)),rec->texture.L.size)){++cnt.unmapped;continue;}
                Image &im=get_image(&rec->texture,true);if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)prepare_read(im,live_cmd(),0);
                made.push_back(id);settled(id);if(mode==2 && !exact && scan_would.size()==POOL && scan_would[id]==slot_serial){if(++rf.verify_bad<=8)xbg_logf("NVN residency verify: scan id %u would have been skipped but needed an image (sub %llu)",id,(unsigned long long)slot_serial);}
                {auto it=images.find(serial);if(it==images.end() || it->second.get()!=&im || it->second.use_count()>1)continue;}   // an alias of another texture's image: not ours to count or drop
                Owned &o=owned[serial];forget(o);o.im=&im;o.bytes=im.mem_bytes;o.last_use=slot_serial;o.last_exact=exact?slot_serial:0;o.ids.clear();o.ids.insert(id);owned_bytes+=o.bytes;if(!exact)owned_scan_bytes+=o.bytes;
                ++sub_made;sub_made_bytes+=o.bytes;++cnt.made;cnt.made_bytes+=uint64_t(o.bytes);}};
        serve(want_exact,done_exact,true);serve(want_scan,done_scan,false);}
    if(!tex_dirty && !samp_dirty && made.empty())return;
    if(stamp_hit && slot_serial==s0 && ++rf.verify_bad<=8)xbg_logf("NVN residency verify: second sync of a draw had work (tex_dirty %d samp_dirty %d made %zu) although its state stamp matched (sub %llu)",int(tex_dirty),int(samp_dirty),made.size(),(unsigned long long)slot_serial);
    const uint64_t t0=timing_clock();++syncs;
    static std::vector<VkWriteDescriptorSet> writes;static std::vector<VkDescriptorImageInfo> infos;writes.clear();infos.clear();infos.reserve(3*POOL);   // reserved: writes point into it
    auto put=[&](uint32_t binding,uint32_t element,VkDescriptorType type,VkImageView view,VkSampler s){
        infos.push_back({s,view,view?VK_IMAGE_LAYOUT_GENERAL:VK_IMAGE_LAYOUT_UNDEFINED});VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet=m.set;w.dstBinding=binding;w.dstArrayElement=element;w.descriptorCount=1;w.descriptorType=type;w.pImageInfo=&infos.back();writes.push_back(w);};
    if(tex_dirty || !made.empty()){
        // Zero textures for ids without a (fitting) registration.
        VkImageView null_view[2];
        for(int k=0;k<2;k++){xbg_shader_binding nb{};nb.type=VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;nb.flags=(1u<<31)|(unsigned(k==TEX2D?1:2)<<8);
            const RegisteredTexture &nr=null_texture(nb);Image &ni=get_image(&nr.texture,true);if(ni.layout!=VK_IMAGE_LAYOUT_GENERAL)prepare_read(ni,live_cmd(),0);null_view[k]=ni.view(nullptr);}
        // [ETERNAL] a full walk of all POOL ids (~110 ms on an Adreno 750 CPU, and it ran on every submission) only when the table,
        // a registration, the views or the image set changed; otherwise only the ids that hold an image (per-submission content
        // check) and the ids of images created since are visited.
        const bool walk=views_moved || m.ttable!=tt || m.tex_n!=state.texture_pool.n || m.created_seen<created_base || m.erased_seen<erased_base || m.reg_seen<reg_base || m.nn.size()!=POOL;
        if(walk){if(views_moved)++why_walk[0];if(m.ttable!=tt)++why_walk[1];if(m.erased_seen<erased_base)++why_walk[2];if(m.tex_n!=state.texture_pool.n)++why_walk[3];if(m.reg_seen<reg_base)++why_walk[4];if(m.created_seen<created_base)++why_walk[5];if(m.nn.size()!=POOL)++why_walk[6];}
        // One mirror id: its registration (null: none), its shape, and an image for it when it has one (lazy) or always.
        const unsigned long long pool_gen_now=pgn;
        auto visit=[&](uint32_t id,const RegisteredTexture *rec){
            // [ETERNAL] Fast path of the per-frame content check: an entry whose registration, image, pools (ours and the game
            // thread's) and views are all unchanged since it was stored only needs get_image's content check and the layout. The full
            // path below (live, shape, guest_ok, view lookup, owned ids) was ~13% of the translation thread in game.
            if(rec && !walk && !views_moved){
                const int k=m.tex[0][id].record==rec?0:m.tex[1][id].record==rec?1:-1;
                if(k>=0){TexEntry &e=m.tex[k][id];const TexEntry &o=m.tex[k^1][id];
                    if(!o.record && o.view==null_view[k^1] && e.revision==rec->revision && e.serial==rec->texture.serial && e.im && e.gen==live_gen
                       && e.pgen==pool_gen_now && find_image(e.serial)==e.im){
                        if(!fresh)return;
                        Image &im=get_image(&rec->texture,true);
                        if(&im==e.im){if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)prepare_read(im,live_cmd(),0);++visit_fast;return;}}}}
            if(rec && !live(rec->texture)){rec=nullptr;if(fresh)++dead;}
            view_t v{};bool over=false;const int shape=rec?shape_of(*rec,v,over):-1;if(rec && shape<0 && fresh)++shape_null;
            if(walk && valid.size()==POOL)valid[id]=shape>=0;
            for(int k=0;k<2;k++){TexEntry &e=m.tex[k][id];
                auto set_null=[&]{if(e.view!=null_view[k] || e.record){e=TexEntry{};e.view=null_view[k];put(uint32_t(k),id,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,null_view[k],VK_NULL_HANDLE);++tex_writes;}};
                if(shape!=k){set_null();continue;}
                // A changed registration, a recreated image, or a new submission (get_image's per-submission content check).
                const bool same=e.record==rec && e.revision==rec->revision && e.serial==rec->texture.serial && e.im && find_image(e.serial)==e.im;
                if(same && !fresh && !views_moved)continue;
                // Lazy: only textures that already have an image (direct bindings, render targets, copies, residency above).
                if(conf().lazy && !find_image(rec->texture.serial)){set_null();++lazy_null;continue;}
                if(!guest_ok(uint64_t(uintptr_t(rec->texture.mem)),rec->texture.L.size)){set_null();continue;}   // unmapped since: do not read it
                Image &im=get_image(&rec->texture,true);if(im.layout!=VK_IMAGE_LAYOUT_GENERAL)prepare_read(im,live_cmd(),0);
                const VkImageView view=im.view(over?&v:(rec->has_view?&rec->view:nullptr));
                if(e.serial!=rec->texture.serial || !e.im){auto &ids=m.by_serial[rec->texture.serial];if(std::find(ids.begin(),ids.end(),id)==ids.end())ids.push_back(id);}   // keeps by_serial a superset between walks
                if(e.im!=&im)m.ims.insert(&im);
                e.record=rec;e.revision=rec->revision;e.serial=rec->texture.serial;e.im=&im;e.gen=live_gen;e.pgen=pool_gen_now;
                if(!owned.empty()){auto o=owned.find(e.serial);if(o!=owned.end() && o->second.im==&im)o->second.ids.insert(id);}
                if(view!=e.view){e.view=view;put(uint32_t(k),id,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,view,VK_NULL_HANDLE);++tex_writes;}}};
        if(walk){++walks;m.ev_valid=false;if(valid.size()!=POOL)valid.assign(POOL,0);m.nn.assign(POOL,0);m.nn_list.clear();m.by_serial.clear();
            if(state.texture_pool.n>int32_t(POOL) && m.tex_n!=state.texture_pool.n)xbg_logf("NVN bindless: texture pool holds %d entries, the mirror (and the shaders' clamp) %u: ids >= %u read the last element",state.texture_pool.n,POOL,POOL);
            auto it=tt->begin();
            for(uint32_t id=0;id<POOL;id++){
                while(it!=tt->end() && it->first<int(id))++it;
                const RegisteredTexture *rec=it!=tt->end() && it->first==int(id) && id!=0 && (state.texture_pool.n<=0 || int(id)<state.texture_pool.n)?&it->second:nullptr;
                visit(id,rec);if(rec){auto &v=m.by_serial[rec->texture.serial];if(v.empty() || v.back()!=id)v.push_back(id);}
                const bool has=m.tex[0][id].im || m.tex[1][id].im;m.nn[id]=has;if(has)m.nn_list.push_back(id);}
            m.ttable=tt;m.tex_n=state.texture_pool.n;m.submission=slot_serial;m.tex_epoch=epoch;m.reg_gen=tex_reg_gen;m.created_seen=created_base+created_serials.size();m.erased_seen=erased_base+erased_serials.size();m.reg_seen=reg_base+reg_ids.size();++full_walks;
            for(uint32_t id:m.lv_pend)m.lv_flag[id]=0;m.lv_pend.clear();m.lv_cur=lvx::base+lvx::log.size();m.lv_live=live_gen;m.lv_pg=pgn;}   // [ETERNAL] bindless-gen: the walk looked at every id
        else if(slot_serial==s0){
            // [ETERNAL] bindless-events: after every look at an id, decide who has to ask again. Covered: the image of the id is rendered into
            // (its content is not guest memory), or it is uploaded and a guest write to its pages is announced in the event ring (tracked and
            // not broken, or every mapped physical page behind it is, per nvn_sparse_cov). Everything else stays volatile and is looked at every
            // frame, as before. An id is covered only while its entries are current (live_gen, pool generation, registration revision).
            bool evt=m.ev_valid && m.cov_im.size()==POOL;   // the coverage index is current: every look at an id below keeps it so
            auto reclass=[&](uint32_t id){const Image *want=nullptr;bool has=false,ok=true;
                for(int k=0;k<2 && ok;k++){const TexEntry &e=m.tex[k][id];const Image *im=e.im;if(!im)continue;has=true;
                    if((want && want!=im) || e.gen!=live_gen || e.pgen!=pool_gen_now || !e.record || e.revision!=e.record->revision || find_image(e.serial)!=im){ok=false;break;}
                    want=im;if(im->gpu_written)continue;
                    const tex_t &t=e.record->texture;
                    if(!im->uploaded || !t.mem || t.mem!=im->source.mem || t.L.size>im->source.L.size){ok=false;break;}   // events find an image by its source range (image_index)
                    if(im->sparse){ok=nvn_sparse_cov && nvn_sparse_cov(t.mem,t.L.size);if(!ok)++ev_cov_fail[0];}
                    else{ok=im->dirty_stamp && nvn_dirty_event_safe && nvn_dirty_event_safe(t.mem,t.L.size);if(!ok)++ev_cov_fail[im->dirty_stamp?1:2];}}
                if(!ok || !has)want=nullptr;
                const Image *old=m.cov_im[id];
                if(old!=want){if(old){auto f=m.cov.find(old);if(f!=m.cov.end()){auto &v=f->second;auto q=std::find(v.begin(),v.end(),id);if(q!=v.end()){*q=v.back();v.pop_back();}if(v.empty())m.cov.erase(f);}}
                    if(want)m.cov[want].push_back(id);m.cov_im[id]=want;}
                if(!want && has && !m.vcls[id]){m.vcls[id]=1;m.vol.push_back(id);}};
            auto track=[&](uint32_t id){const bool has=m.tex[0][id].im || m.tex[1][id].im;if(has && !m.nn[id])m.nn_list.push_back(id);m.nn[id]=has;if(evt)reclass(id);};
            if(fresh && !m.lv_pend.empty()){std::vector<uint32_t> pv;pv.swap(m.lv_pend);for(uint32_t id:pv)m.lv_flag[id]=0;   // [ETERNAL] bindless-gen: ids whose texture's liveness changed (lv_replay), looked at in full before any pass
                for(uint32_t id:pv){visit(id,lookup(id));track(id);++lvx::n_visit;}}
            // Content checks of the ids holding images (dropped ones leave the list): once per presented frame. Creations, erasures
            // and re-registrations are visited above / below from their logs, so neither a new submission (~10 a frame) nor a
            // memo_check_gen bump needs the whole list again (that was ~35% of the translation thread on the phone).
            // DM_GFX_BINDLESS_RECHECK=submit: every submission, as before.
            static const bool per_submit=[]{const char *e=getenv("DM_GFX_BINDLESS_RECHECK");return e && !strcmp(e,"submit");}();
            const uint64_t frame=stats.presents.load(std::memory_order_relaxed);
            if(per_submit?(fresh || m.check_gen!=memo_check_gen):m.nn_frame!=frame){const uint64_t nn_prev=m.nn_frame;const uint64_t rc_t0=timing_clock();m.nn_frame=frame;
                // the entry's registration node (std::map nodes stay put; a new table or pool size walks instead) saves a map lookup per id
                // [ETERNAL] Round robin: each frame checks one slice of the list (DM_GFX_BINDLESS_RECHECK_SLICES, default 4), so a texture
                // the CPU rewrites in place is seen within that many frames; the whole list per frame was ~20% of the translation thread
                // (~20k ids in game, also in the menus). The list is compacted when the last slice was visited.
                // [ETERNAL] Default 1 since 30.10: with 4 slices a texture / page table rewritten in place without re-registration was
                // seen up to 4 frames late (stale virtual-texture pages). The whole list stays affordable because an id is skipped
                // when its images cannot have changed (`quiet`: exactly the cases where visit's get_image check would do nothing):
                // rendered into (content not from guest memory), already checked this submission, or write-tracked with no tracked
                // page written since its last check (nvn_dirty generation unchanged). Untracked, sparse, unuploaded entries and
                // entries whose pools moved are visited as before. DM_GFX_BINDLESS_RECHECK_QUIET=0: visit all. Tradeoff: the tracker's
                // generation is global, so in frames where the game writes any tracked page the tracked ids are visited too and the
                // check costs what the unsliced list did (~20% of the translation thread before slicing); DM_GFX_BINDLESS_RECHECK_SLICES=4
                // buys that back for up to 4 frames of latency.
                static const unsigned slices=[]{const char *e=getenv("DM_GFX_BINDLESS_RECHECK_SLICES");int v=e?atoi(e):1;v=v<1?1:v>16?16:v;xbg_logf("NVN bindless recheck slices=%d",v);return unsigned(v);}();
                static const bool quiet_on=[]{const char *e=getenv("DM_GFX_BINDLESS_RECHECK_QUIET");return !(e && *e=='0');}();
                const unsigned phase=unsigned(frame%slices);
                const bool can_quiet=quiet_on && m.images_epoch==images_epoch && !views_moved && !ab_off("texdirty");   // e.im still live: no image erased since they were stored
                const uint64_t dnow=nvn_dirty_now?nvn_dirty_now():0;
                auto quiet=[&](uint32_t id){if(!can_quiet)return false;
                    for(int k=0;k<2;k++){const TexEntry &e=m.tex[k][id];const Image *im=e.im;if(!im)continue;
                        if(e.gen!=live_gen || e.pgen!=pool_gen_now || !e.record || e.revision!=e.record->revision)return false;
                        if(im->gpu_written)continue;
                        if(!im->uploaded || im->sparse)return false;
                        if(im->checked_submission==stats.submissions)continue;
                        if(im->dirty_stamp && dnow && im->dirty_seen==dnow)continue;
                        return false;}
                    return true;};
                // [ETERNAL] bindless-events (DM_GFX_BINDLESS_EVENTS, default 1): the write events the tracker published since the last pass name the
                // images that may have changed; only the ids holding those (m.cov, replayed from bev::log for each mirror) and the volatile ids
                // (m.vol) are looked at, not the ~20k ids of nn_list. The full scan below is the fallback and also rebuilds the index: first pass,
                // events lost, images erased, live/pool generation moved, views moved, a table walk. Needs the unsliced check (SLICES=1).
                const bool evm=bev::on() && !per_submit && slices==1 && can_quiet && frame>=m.ev_hold && nvn_dirty_event_read && nvn_dirty_event_safe && nvn_sparse_cov && nvn_sparse_phys_users;
                bool replayed=false,skip=false;
                if(!evm)m.ev_valid=false;
                else if(!fresh){m.nn_frame=nn_prev;skip=true;}   // a stale submission visits nothing: the next fresh one replays (the events stay in the log)
                else{const uint64_t d0=timing_clock();ev_drain();ev_drain_ns+=timing_clock()-d0;
                    const bool ok=m.ev_valid && m.cov_im.size()==POOL && m.ev_epoch==images_epoch && m.ev_live==live_gen && m.ev_pgen==pool_gen_now && m.ev_lost==bev::lost && m.ev_cur>=bev::base;
                    if(ok){evt=true;replayed=true;++ev_passes;
                        // get_image does nothing for an image already checked in this submission (checked_submission): its event would be consumed
                        // unseen (the old scan looked again a frame later, the log does not) - hand those to the next drain
                        for(uint64_t c=m.ev_cur;c<bev::base+bev::log.size();c++){Image *const im=bev::log[size_t(c-bev::base)];if(im->checked_submission==stats.submissions)bev::carry.push_back(im);}
                        for(uint64_t c=m.ev_cur;c<bev::base+bev::log.size();c++){if(c<bev::base)break;const Image *im=bev::log[size_t(c-bev::base)];auto f=m.cov.find(im);if(f==m.cov.end())continue;
                            const std::vector<uint32_t> ids=f->second;   // a copy: the look at an id can move it to another image
                            for(uint32_t id:ids){if(m.cov_im[id]!=im)continue;const RegisteredTexture *rec=m.tex[0][id].record?m.tex[0][id].record:m.tex[1][id].record;visit(id,rec?rec:lookup(id));track(id);++ev_replay;}}
                        m.ev_cur=bev::base+bev::log.size();
                        // volatile ids: untracked images are hashed only every 16th submission by get_image (staggered by serial): skip the other looks too
                        auto quiet_v=[&](uint32_t id){if(quiet(id))return true;
                            for(int k=0;k<2;k++){const TexEntry &e=m.tex[k][id];const Image *im=e.im;if(!im)continue;
                                if(e.gen!=live_gen || e.pgen!=pool_gen_now || !e.record || e.revision!=e.record->revision)return false;
                                if(im->gpu_written)continue;
                                if(!im->uploaded || im->sparse || im->dirty_stamp || im->stable_checks<4 || ((stats.submissions+e.serial)&15)==0)return false;}
                            return true;};
                        std::vector<uint32_t> &cur=m.vol_scr;cur.clear();cur.swap(m.vol);   // track() puts back the ones that stay volatile
                        for(uint32_t id:cur){m.vcls[id]=0;if(m.cov_im[id] || !m.nn[id])continue;
                            if(quiet_v(id)){m.vcls[id]=1;m.vol.push_back(id);++ev_volq;continue;}
                            const RegisteredTexture *rec=m.tex[0][id].record?m.tex[0][id].record:m.tex[1][id].record;visit(id,rec?rec:lookup(id));track(id);++ev_vol;}}
                    else if(frame-m.ev_rb<=2 && m.ev_streak>=2){m.ev_hold=frame+120;m.ev_streak=0;m.ev_rb=frame;m.ev_valid=false;++ev_backoffs;   // rebuilds every frame (events lost over and over): the plain scan, without the classification, for a while
                        evt=false;}
                    else{if(frame-m.ev_rb<=2)++m.ev_streak;else m.ev_streak=0;m.ev_rb=frame;++ev_rebuilds;++ev_why[!m.ev_valid?0:m.ev_epoch!=images_epoch?1:m.ev_live!=live_gen?2:m.ev_pgen!=pool_gen_now?3:m.ev_lost!=bev::lost?4:m.cov_im.size()!=POOL?5:6];
                        m.cov.clear();m.cov_im.assign(POOL,nullptr);m.vcls.assign(POOL,0);m.vol.clear();   // the scan below classifies every id
                        m.ev_cur=bev::base+bev::log.size();m.ev_epoch=images_epoch;m.ev_live=live_gen;m.ev_pgen=pool_gen_now;m.ev_lost=bev::lost;m.ev_valid=true;evt=true;}}
                if(!replayed && !skip){
                for(size_t i=phase;i<m.nn_list.size();i+=slices){const uint32_t id=m.nn_list[i];if(!m.nn[id])continue;++rc_examined;if(quiet(id)){++recheck_quiet;if(evt)reclass(id);continue;}
                    const RegisteredTexture *rec=m.tex[0][id].record?m.tex[0][id].record:m.tex[1][id].record;visit(id,rec?rec:lookup(id));track(id);++rc_visited;}
                if(phase==slices-1){size_t w=0;for(size_t i=0;i<m.nn_list.size();i++){const uint32_t id=m.nn_list[i];if(m.nn[id])m.nn_list[w++]=id;}m.nn_list.resize(w);}}
                if(!skip){rc_ns+=timing_clock()-rc_t0;++rc_passes;}
                evt=m.ev_valid && m.cov_im.size()==POOL;}
            // (also after a sliced per-frame check: it visits only part of the list, the rest still needs its layouts)
            if(fresh){  // every submission: images a pass left in another layout (render targets sampled through the pools) go back
                             // to GENERAL in this command buffer, as visit's get_image did (without it: black lighting buffers, 29.10)
                static const bool full_pass=[]{const char *e=getenv("DM_GFX_BINDLESS_LAYOUT_LOG");return e && *e=='0';}();
                if(full_pass || m.lg_seen<left_general_base)
                    for(uint32_t id:m.nn_list)for(int k=0;k<2;k++){Image *im=m.tex[k][id].im;if(im && im==find_image(m.tex[k][id].serial) && im->layout!=VK_IMAGE_LAYOUT_GENERAL)prepare_read(*im,live_cmd(),0);}
                else for(size_t c=m.lg_seen-left_general_base;c<left_general.size();c++){   // only images moved out of GENERAL since
                    // membership by image: an image registered under another texture's serial (an alias of a render target) counts too
                    Image *im=find_image(left_general[c]);if(!im || im->layout==VK_IMAGE_LAYOUT_GENERAL || !m.ims.count(im))continue;
                    prepare_read(*im,live_cmd(),0);}
                m.lg_seen=left_general_base+left_general.size();}
            for(uint64_t c=m.created_seen-created_base;c<created_serials.size();c++){auto f=m.by_serial.find(created_serials[c]);if(f!=m.by_serial.end())for(uint32_t id:f->second){visit(id,lookup(id));track(id);}}
            m.created_seen=created_base+created_serials.size();
            for(uint64_t c=m.erased_seen-erased_base;c<erased_serials.size();c++){auto f=m.by_serial.find(erased_serials[c]);if(f!=m.by_serial.end())for(uint32_t id:f->second){visit(id,lookup(id));track(id);}}
            m.erased_seen=erased_base+erased_serials.size();
            for(uint64_t c=m.reg_seen-reg_base;c<reg_ids.size();c++){const uint32_t id=reg_ids[c];if(id>=POOL)continue;const RegisteredTexture *rec=lookup(id);visit(id,rec);track(id);
                if(rec)m.by_serial[rec->texture.serial].push_back(id);   // a duplicate only costs a second visit
                if(valid.size()==POOL){view_t vv{};bool ov=false;valid[id]=rec && live(rec->texture) && shape_of(*rec,vv,ov)>=0;}}
            m.reg_seen=reg_base+reg_ids.size();
            for(uint32_t id:made){visit(id,lookup(id));track(id);}
            if(fresh)m.submission=slot_serial;++inc_syncs;}
    }
    if(samp_dirty){
        static Image *dummy=new Image();   // sampler(): the image only feeds its error messages
        samp_par def{};def.ws=def.wt=def.wr=7;def.aniso=1;def.cmp_func=1;   // as an unregistered sampler id 0 in descriptors_build
        auto it=stab->begin();const bool rebuild=m.cache_gen!=cache_gen;
        for(uint32_t id=0;id<POOL;id++){
            while(it!=stab->end() && it->first<int(id))++it;
            samp_par p=it!=stab->end() && it->first==int(id) && id!=0?it->second:def;compare_for_use(p,false);
            if(!rebuild && m.samp[id] && !memcmp(&m.par[id],&p,sizeof p))continue;
            VkSampler s=sampler(p,*dummy,VK_FORMAT_R8G8B8A8_UNORM,false);m.par[id]=p;
            if(s!=m.samp[id] || rebuild){m.samp[id]=s;put(SAMP,id,VK_DESCRIPTOR_TYPE_SAMPLER,VK_NULL_HANDLE,s);++samp_writes;}}
        m.stable=stab;m.samp_epoch=memo_epoch.load();m.cache_gen=cache_gen;}
    if(!writes.empty())vkUpdateDescriptorSets(cfg.device,uint32_t(writes.size()),writes.data(),0,nullptr);
    // After the walk: its own get_image calls may have moved them. An incremental update of our own creations counts as current
    // only when the mirror was current before them and the submission did not end meanwhile.
    if(tex_dirty || slot_serial==s0){m.check_gen=memo_check_gen;m.images_epoch=images_epoch;}
    const uint64_t dt=timing_clock()-t0;walk_ns+=dt;
    if(syncs<=4 || (syncs&255)==0)xbg_logf("NVN bindless sync #%llu (full walks %llu: views %llu table %llu erased-log %llu n %llu reg-log %llu created-log %llu first %llu; incremental %llu) slot=%u writes=%zu (tex total %llu, samplers total %llu, shape-less %llu, dead %llu, lazy-null %llu, fast %llu, quiet %llu) tex_pool=%d samp_pool=%d registered=%zu/%zu %.2f ms (all syncs %.1f ms); ubo handles %llu (unreadable %llu, unregistered %llu) ssbo %llu (size from ubo %llu, pool rest %llu, null %llu); unmapped guest reads %llu",
        (unsigned long long)syncs,(unsigned long long)full_walks,(unsigned long long)why_walk[0],(unsigned long long)why_walk[1],(unsigned long long)why_walk[2],(unsigned long long)why_walk[3],(unsigned long long)why_walk[4],(unsigned long long)why_walk[5],(unsigned long long)why_walk[6],(unsigned long long)inc_syncs,slot_index,writes.size(),(unsigned long long)tex_writes,(unsigned long long)samp_writes,(unsigned long long)shape_null,(unsigned long long)dead,(unsigned long long)lazy_null,(unsigned long long)visit_fast,(unsigned long long)recheck_quiet,state.texture_pool.n,state.sampler_pool.n,tt->size(),stab->size(),dt/1e6,walk_ns/1e6,
        (unsigned long long)handle_reads,(unsigned long long)handle_misses,(unsigned long long)unregistered,(unsigned long long)ssbo_reads,(unsigned long long)ssbo_from_ubo,(unsigned long long)ssbo_from_pool,(unsigned long long)ssbo_null,(unsigned long long)guest_dead);
    if(syncs<=4 || (syncs&255)==0){const Mirror &em=mirror[slot_index];const double ps=rc_passes?double(rc_passes):1.0;
        xbg_logf("NVN bindless recheck events=%d: %llu passes, %.3f ms/pass (%.1f ms total, drain %.2f ms), ids looked at %.0f/pass (event replay %llu + volatile %llu + full scan %llu; volatile skipped %llu; full scan examined %llu ids); event passes %llu, rebuilds %llu, back-offs %llu (why: invalid %llu epoch %llu live %llu pool %llu lost %llu size %llu other %llu); ring events %llu -> %llu images (unknown %llu, lost %llu); not coverable at a look: sparse %llu, tracked-but-unsafe %llu, untracked %llu; this mirror: valid %d, %zu covered images, %zu volatile ids; bindless-gen precise=%d, bumps (events / moved a registered texture): pool add %llu/%llu del %llu/%llu release %llu/%llu game pools %llu/%llu, other %llu, ring overflow %llu; live_gen %llu; mirror replays %llu (%llu serials, %llu entries re-stamped, %llu ids visited, fallbacks %llu) %.2f ms",
            int(bev::on()),(unsigned long long)rc_passes,rc_ns/1e6/ps,rc_ns/1e6,ev_drain_ns/1e6,double(ev_replay+ev_vol+rc_visited)/ps,(unsigned long long)ev_replay,(unsigned long long)ev_vol,(unsigned long long)rc_visited,(unsigned long long)ev_volq,(unsigned long long)rc_examined,
            (unsigned long long)ev_passes,(unsigned long long)ev_rebuilds,(unsigned long long)ev_backoffs,(unsigned long long)ev_why[0],(unsigned long long)ev_why[1],(unsigned long long)ev_why[2],(unsigned long long)ev_why[3],(unsigned long long)ev_why[4],(unsigned long long)ev_why[5],(unsigned long long)ev_why[6],
            (unsigned long long)ev_events,(unsigned long long)ev_images,(unsigned long long)ev_unknown,(unsigned long long)bev::lost,(unsigned long long)ev_cov_fail[0],(unsigned long long)ev_cov_fail[1],(unsigned long long)ev_cov_fail[2],int(em.ev_valid),em.cov.size(),em.vol.size(),
            int(lvx::on()),(unsigned long long)lvx::n_add,(unsigned long long)lvx::n_add_hit,(unsigned long long)lvx::n_del,(unsigned long long)lvx::n_del_hit,(unsigned long long)lvx::n_rel,(unsigned long long)lvx::n_rel_hit,(unsigned long long)lvx::n_game,(unsigned long long)lvx::n_game_hit,(unsigned long long)lvx::n_other,(unsigned long long)lvx::n_over,(unsigned long long)live_gen,
            (unsigned long long)lvx::n_replay,(unsigned long long)lvx::n_serials,(unsigned long long)lvx::n_restamp,(unsigned long long)lvx::n_visit,(unsigned long long)lvx::n_full,lvx::replay_ns/1e6);}
    if(syncs<=4 || (syncs&255)==0)xbg_logf("NVN bindless native index builds=%llu changed_ids=%llu fallback_selects=%llu bytes=%zu",
        (unsigned long long)registration_index.builds,(unsigned long long)registration_index.updates,(unsigned long long)registration_index.fallbacks,registration_index.bytes());
}
// Device shutdown: the images themselves go with the image cache.
void reset_residency(){last_sync_stamp=0;scan_ok.clear();scan_would.clear();scan_pressure=false;refused_logged.clear();owned.clear();owned_bytes=0;owned_scan_bytes=0;exact_stamp.clear();scan_stamp.clear();valid.clear();want_exact.clear();want_scan.clear();done_exact=done_scan=0;want_sub=0;
    sub_made=0;sub_made_bytes=0;want_room=0;scanned.clear();eval_cache.clear();}
// Before a draw that reads the pools begins a new render pass: the shader may sample anything written so far, so order every
// write since the last full barrier before it (the per-texture read breaks of descriptors_build cannot know which it reads).
void before_pass(VkCommandBuffer cmd){if(write_seq>barrier_seq)full_barrier(cmd);}
} // namespace bindless
#endif
int in_descriptors=0;   // [ETERNAL] a submission inside descriptors() invalidates its Descriptors / memo iterators: logged in submit_slots, handled by desc_abandon
void descriptors(Descriptors &out,Commands &commands,bool compute){struct InDesc{InDesc(){
#ifdef DM_GAME_ETERNAL
        if(!in_descriptors){desc_serial0=slot_serial;desc_abandoned=false;desc_chained.clear();}   // [ETERNAL] desc_abandon's reference point
#endif
        ++in_descriptors;}~InDesc(){--in_descriptors;}}in_desc_scope;storage_images_bound.clear();fb_begin(compute);   // [ETERNAL] same-draw feedback targets
#ifdef DM_GAME_ETERNAL
    if(bindless::uses(compute))bindless::sync(commands.command,compute);   // before the memo: a memo hit binds set 1 too
    if(DESC_ABANDON(out))return;   // [ETERNAL] the sync's get_image ended the submission
#endif
    need(!read_preflight || (pending_writebacks.empty() && pending_reports.empty()),"Unresolved CPU reads at descriptor entry");
    uint64_t tm0=perf_clock();struct MemoClock{uint64_t t0;~MemoClock(){}} mc{tm0};
    static std::vector<uint64_t> key;key.clear();static std::vector<uint8_t> ktag;ktag.clear();
    // ktag (which part of the key each word is) only feeds the keydiff census, so it is filled on timed frames only (one in
    // perf_sample); a miss without tags skips the census. A/B target ktag tags every frame again.
    const bool tags=timing_now()!=nullptr || ab_off("ktag");
    bool ok=desc_memo_enabled && !compute && !capture.active && !provenance_file && g_ui_moff==0;
    bool bl_key=false,bl_ssbo=false;   // [ETERNAL] A3: the key holds values read from game uniform buffers (sources 9/10/11)
    const std::vector<uint64_t> *store_key=&key;bool keep_hit=false;   // [ETERNAL] DM_GFX_DESC_REUSE: where the rebuilt entry goes / whether the stale one stays
    if(ok){CPU_SCOPE(Descriptor);
        static std::vector<DynUbo> dyn_ubos;dyn_ubos.clear();
        bool no_ubo=false;const unsigned dmode=dyn_mode_for(false,&no_ubo);memo_dyn_ok=dmode!=0 || no_ubo;
        for(unsigned st=0;st<5;st++){key.push_back(uint64_t(uintptr_t(state.shader[st])));if(tags)ktag.push_back(0);}
        key.push_back(state.texture_pool.pool?uint64_t(uintptr_t(state.texture_pool.pool->mem)):0);key.push_back(uint64_t(state.texture_pool.off));key.push_back(uint64_t(state.texture_pool.n));if(tags)ktag.insert(ktag.end(),3,1);
        key.push_back(state.sampler_pool.pool?uint64_t(uintptr_t(state.sampler_pool.pool->mem)):0);key.push_back(uint64_t(state.sampler_pool.off));if(tags)ktag.insert(ktag.end(),2,1);
        for(unsigned st=0;st<5 && ok;st++)if(state.shader[st]){Shader &shader=*state.shader[st];unsigned ns=nvn_stage[st];
            for(auto &b:shader.bindings){
                // Texel view 属于 slot，退休时销毁；memo 不追踪其快照或生命周期，不能保留旧 set。
                // Slot retirement destroys texel views; memo tracks neither their snapshots nor lifetime, so exclude both kinds.
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER || (b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && !texel_memo_enabled)){ok=false;++desc_memo_why[0];break;}
                // [perf3] DM_GFX_MEMO_SIMG=1: storage images (DOOM's VT feedback, ~410 material draws a frame in open scenes, each
                // a full set rebuild of ~18 us) are memoized too: the view is the image's own and the entry already checks image
                // identity; a hit replays the bind's side effects (barrier check as storage, write marks, CPU-visible flush).
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && !memo_simg()){ok=false;++desc_memo_why[1];break;}
                if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && shader.storage_writes.count(b.binding)){ok=false;++desc_memo_why[2];break;}
                for(unsigned element=0;element<b.count;element++){unsigned slot=b.slot+element;
                    switch(b.source){
                    case XBG_SOURCE_UNIFORM:case XBG_SOURCE_STORAGE:{if(slot>=16){ok=false;++desc_memo_why[6];break;}auto r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][slot]:state.sb[ns][slot];
                        if(UBO_DYN(dmode,b) && b.source==XBG_SOURCE_UNIFORM && r.address && r.size){size_t copy=std::min<size_t>(r.size,b.bytes?b.bytes:65536);key.push_back(copy);if(tags)ktag.push_back(2);dyn_ubos.push_back({(uint64_t(b.binding)<<32)|element,r.address,copy});} // address only moves the dynamic offset
                        else{key.push_back(r.address);key.push_back(r.size);if(tags){ktag.push_back(b.source==XBG_SOURCE_UNIFORM?3:10);ktag.push_back(4);}}break;}
                    case XBG_SOURCE_SUPPORT:key.push_back((uint64_t(uint32_t(state.viewport.width))<<32)|uint32_t(state.viewport.height));key.push_back(state.color.alpha_func);if(tags){ktag.push_back(5);ktag.push_back(6);}break;
                    case XBG_SOURCE_C1:break;
                    case XBG_SOURCE_DRIVER0:case XBG_SOURCE_DRIVER2:key.push_back(UBO_DYN(dmode,b)?uint64_t(0xD0D0+b.source):(b.source==XBG_SOURCE_DRIVER0?tex_gen[ns]:buf_gen[ns]));if(tags)ktag.push_back(7);break; // dynamic: block rebuilt from the current state on every hit (driver_block); otherwise its offset is baked into the set
                    case XBG_SOURCE_TEXTURE:case XBG_SOURCE_IMAGE:{if(slot>=(b.source==XBG_SOURCE_IMAGE?16u:128u)){ok=false;++desc_memo_why[7];break;}key.push_back(b.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot]);if(tags)ktag.push_back(8);
                        if(b.sampler_slot!=UINT32_MAX){if(b.sampler_slot>=128){ok=false;++desc_memo_why[7];break;}key.push_back(state.samp[ns][b.sampler_slot]);if(tags)ktag.push_back(9);}break;}
#ifdef DM_GAME_ETERNAL
                    // [ETERNAL] A3 sources 9 / 10: the handle (texture | sampler << 20) the build reads from the game's uniform buffer. An unreadable word is the
                    // build's null handle 0 whatever the cause, so one sentinel stands for all of them. The texture pool / sampler pool are in the key above.
                    case XBG_SOURCE_TEXTURE_UBO:case XBG_SOURCE_IMAGE_UBO:{if(!memo_bindless()){ok=false;++desc_memo_why[5];break;}
                        uint32_t h=0;const bool rd=bindless::ubo_handle_peek(ns,b,h);++memo_bl[3];key.push_back(rd?uint64_t(h):(1ull<<63));if(tags)ktag.push_back(8);bl_key=true;break;}
                    // [ETERNAL] A3 source 11: the SSBO range the build resolves (ubo_storage: address / size words, the lighting-list ABI, pool bounds). {0,0} = the
                    // build's zero buffer. The range then joins the build's alias merge and out.storage like a bound one, so the entry's stor re-snapshot covers it.
                    case XBG_SOURCE_STORAGE_UBO:{if(!memo_bindless()){ok=false;++desc_memo_why[5];break;}
                        const NVNbufferRange r=bindless::ubo_storage(ns,b,state.shader[st]->key.c_str());++memo_bl[4];key.push_back(r.address);key.push_back(r.size);if(tags){ktag.push_back(10);ktag.push_back(4);}bl_key=true;if(r.address && r.size)bl_ssbo=true;break;}
#endif
                    default:ok=false;++desc_memo_why[5];}
                    if(!ok)break;
                }
                if(!ok)break;
            }}
        if(ok){memo_check_epoch();auto hit=desc_memo.end();if(bl_key)++memo_bl[0];
            if(memo_front_gen==memo_mod_gen && memo_front_slot==slot_index && !ab_off("memofront") && memo_front_key==key){hit=memo_front_it;++memo_front_hits;}
            else{hit=desc_memo.find(key);if(hit!=desc_memo.end()){memo_front_key=key;memo_front_it=hit;memo_front_gen=memo_mod_gen;memo_front_slot=slot_index;}}
            if(hit==desc_memo.end())++desc_memo_cold;
            if(hit==desc_memo.end() && ktag.size()==key.size()){   // diagnostic: which key part differs from the last key of the same shaders
                static std::unordered_map<std::vector<uint64_t>,std::vector<uint64_t>,SetKeyHash> last;std::vector<uint64_t> pre(key.begin(),key.begin()+5);
                auto &prev=last[pre];if(prev.size()==key.size()){bool any=false;for(size_t i=0;i<key.size();i++)if(prev[i]!=key[i]){++key_diff[ktag[i]<12?ktag[i]:11];any=true;}if(!any)++key_diff[11];}else ++key_diff[prev.empty()?12:13];
                prev=key;}
            if(hit!=desc_memo.end()){
                static std::vector<std::pair<uint64_t,Buffer>> fresh;fresh.clear();
                for(auto &u:dyn_ubos)fresh.push_back({u.order,uniform_snapshot(u.address,u.copy)});
                if(DESC_ABANDON(out))return;   // [ETERNAL] uniform_snapshot's cpu_access submitted: `hit` / `m` belong to the old slot's memo
                std::sort(fresh.begin(),fresh.end(),[](const std::pair<uint64_t,Buffer> &a,const std::pair<uint64_t,Buffer> &b){return a.first<b.first;});
                static std::vector<uint32_t> offsets;offsets.clear();
                // Room for keep() below (support / driver blocks) and draw()'s vertex/index buffers. The count of the shaders' bindings
                // is stored in the entry when it is made: the shaders are part of the key. A/B target descreserve counts them again.
                if(ab_off("descreserve")){size_t elements=0;for(unsigned st=0;st<5;st++)if(state.shader[st])for(auto &b:state.shader[st]->bindings)elements+=b.count;out.buffers.reserve(elements*2+40);}
                else out.buffers.reserve(hit->second.reserve);
                // [ETERNAL] the dynamic-buffer test as a function of the entry: 0 ok, 1 a uniform block sits in another VkBuffer (or order), 2 a support/driver block does
                auto dyn_check=[&](DescMemo &mm)->int{offsets.clear();size_t fi=0;
                    for(auto &d:mm.dyn){if(!d.uniform){
                            if(d.src==XBG_SOURCE_SUPPORT || d.src==XBG_SOURCE_DRIVER0 || d.src==XBG_SOURCE_DRIVER2){
                                Buffer &blk=d.src==XBG_SOURCE_SUPPORT?support_block():driver_block(d.ns,d.bank);if(blk.buffer!=d.buffer)return 2;out.keep(blk);offsets.push_back(uint32_t(blk.offset));}
                            else offsets.push_back(d.offset);continue;}
                        if(fi>=fresh.size() || fresh[fi].first!=d.order || fresh[fi].second.buffer!=d.buffer)return 1;offsets.push_back(uint32_t(fresh[fi].second.offset));++fi;}
                    return fi==fresh.size()?0:1;};
                int dc=dyn_check(hit->second);bool via_variant=false;
                if(dc && desc_reuse()){   // look the variant for these buffers up (or make room to store one) instead of erasing the entry
                    static std::vector<uint64_t> key2;key2.assign(key.begin(),key.end());key2.push_back(0xDE5C0B0FF5E7ull);{size_t fi=0;
                        for(auto &d:hit->second.dyn){if(!d.uniform){if(d.src==XBG_SOURCE_SUPPORT || d.src==XBG_SOURCE_DRIVER0 || d.src==XBG_SOURCE_DRIVER2){Buffer &blk=d.src==XBG_SOURCE_SUPPORT?support_block():driver_block(d.ns,d.bank);key2.push_back(uint64_t(uintptr_t(blk.buffer)));}continue;}
                            key2.push_back(fi<fresh.size()?uint64_t(uintptr_t(fresh[fi].second.buffer)):0);++fi;}}
                    auto h2=desc_memo.find(key2);
                    if(h2!=desc_memo.end()){++desc_stale[dc==2?1:0];hit=h2;dc=dyn_check(h2->second);if(dc==0 && h2->second.vgen!=desc_stream_gen[slot_index]+1)dc=3;store_key=&key2;via_variant=dc==0;}   // a variant that is stale itself is replaced below
                    else if(memo_pinned[slot_index].size()<(memo_bindless()?8192u:4096u) && desc_memo.size()<(memo_bindless()?16384u:8192u)){++desc_stale[dc==2?1:0];keep_hit=true;store_key=&key2;dc=-1;}}
                DescMemo &m=hit->second;bool same=dc==0;int cause=dc==1?0:dc==2?1:-1;
                // 每个缓存项均核注册版本（包括 view）和存活图像；仅重建失效项。
                // Every cached entry checks registration revision (including view) and live image identity.
                // Repeated only when memo_check_gen moved since this entry's last pass: re-reading every record was ~12% of
                // descriptors() in the D2R camp (a scattered load per image per draw), and in play no registration changes.
                // A/B target hitgen repeats them on every hit, as before.
                if(same && (m.checked_gen!=memo_check_gen || ab_off("hitgen"))){
                    for(size_t k=0;k<m.images.size();k++){const auto &cached=m.images[k];const tex_t *t=cached.first;
                        if(cached.record->revision!=cached.revision){same=false;cause=2;break;}
                        if(t->serial!=m.tex_ids[k].first || t->mem!=m.tex_ids[k].second){same=false;cause=3;break;}
                        if(find_image(t->serial)!=m.images[k].second){same=false;cause=4;break;}}
                    if(same)m.checked_gen=memo_check_gen;}
                // Resident texel copies: same registration and range, the same copy the set holds (generation), content
                // refreshed if the guest changed it since this slot last recorded.
                if(same)for(auto &tr:m.texel){const tex_t &tt=tr.record->texture;
                    if(tr.record->revision!=tr.revision || uint64_t(uintptr_t(tt.mem))!=tr.base || uint64_t(tt.L.size)!=tr.bytes){same=false;cause=5;break;}
                    TexelResident *r=texel_acquire(tr.base,tr.bytes,VkFormat(tr.format));if(!r || r->gen!=tr.gen){same=false;cause=5;break;}++texel_hits;}
                // Read-only storage ranges: refresh the snapshot (write-tracked resident copies only copy dirty pages); the set
                // stays valid only if the range lands in the same buffer at the same offset as when the set was written.
                if(same && m.persistent)for(auto &st:m.stor){snap_site=3;Buffer b=snapshot(st.base,st.bytes,properties.limits.minStorageBufferOffsetAlignment);snap_site=0;
                    if(DESC_ABANDON(out))return;   // [ETERNAL] the snapshot's cpu_access submitted
                    if(b.buffer!=st.buffer || b.offset!=st.offset){same=false;cause=b.buffer!=st.buffer?6:7;break;}}
                if(same && fb_on())for(auto &ti:m.images)if(!ti.storage && fb_written(*ti.second,0,~0u,0,~0u)){same=false;cause=8;break;}   // [ETERNAL] feedback: rebuild (fb_snapshot)
                if(same){
                // 命中也走既有按 submit 节流的 CPU 内容复核，不强制重传。
                // Hits retain get_image's bounded per-submit CPU checks, without forcing uploads.
                for(auto &ti:m.images){Image &im=get_image(ti.first,true);
                    if(DESC_ABANDON(out))return;   // [ETERNAL] get_image (read preflight) submitted: commands.command is stale
                    prepare_read(im,commands.command,ti.storage?1:-1);
                    // Same as descriptors_build's storage-image bind: written now and again after the draw (mark_storage_images).
                    if(ti.storage){storage_images_bound.push_back(&im);im.gpu_written=true;im.storage_write=++write_seq;cpu_visible_mark(im,*ti.first);++memo_simg_hits;}}
                out.entry=m.entry;out.set=m.set;out.pipeline_layout=m.pipeline_layout;out.dynamic_offsets=offsets;++desc_memo_hits;if(bl_key)++memo_bl[1];if(via_variant)++desc_variant_hits;if(m.persistent)++xmemo_hits;desc_ns[5]+=perf_clock()-tm0;return;}
                ++desc_memo_why[3];if(cause>=0)++desc_stale[cause];
                if(!keep_hit){
                if(m.persistent){auto pin=memo_pinned[slot_index].find(m.set);if(pin!=memo_pinned[slot_index].end() && --pin->second.refs==0){slots[slot_index].used_sets[pin->second.layout].push_back(m.set);memo_pinned[slot_index].erase(pin);}}
                if(!m.persistent && desc_memo_local[slot_index])--desc_memo_local[slot_index];desc_memo.erase(hit);++memo_mod_gen;}}}
    }
    desc_ns[0]+=perf_clock()-tm0;
    desc_memo_images.clear();desc_memo_dyn.clear();desc_memo_texel.clear();desc_memo_texel_fail=false;desc_memo_unstable=desc_memo_nopersist=false;desc_memo_recording=ok;
    {uint64_t tb=perf_clock();descriptors_build(out,commands,compute);desc_ns[4]+=perf_clock()-tb;}
    desc_memo_recording=false;
    if(DESC_ABANDON(out))return;   // [ETERNAL] the build was abandoned (or submitted after its last check): no memo entry from it
    if(ok && desc_memo_texel_fail){ok=false;++desc_memo_why[0];}
    if(ok && desc_memo_unstable){ok=false;++desc_memo_why[9];}   // [ETERNAL] A3: an unregistered texture / sampler id from a UBO handle became a null resource: a later registration would change the set
    if(ok && !(out.written.empty() && out.buffer_views.empty() && out.set && out.dynamic_offsets.size()==desc_memo_dyn.size()))++desc_memo_why[4];
    if(ok && out.written.empty() && out.buffer_views.empty() && out.set && out.dynamic_offsets.size()==desc_memo_dyn.size()){++desc_memo_misses;
        std::sort(desc_memo_dyn.begin(),desc_memo_dyn.end(),[](const DescMemo::Dyn &a,const DescMemo::Dyn &b){return a.order<b.order;});
        DescMemo dm{out.entry,out.set,out.pipeline_layout,out.dynamic_offsets,desc_memo_images,desc_memo_dyn};dm.texel=desc_memo_texel;
        {size_t elements=0;for(unsigned st=0;st<5;st++)if(state.shader[st])for(auto &b:state.shader[st]->bindings)elements+=b.count;dm.reserve=elements*2+40;}
        dm.persistent=xmemo_enabled && memo_dyn_ok && out.written.empty() && !desc_memo_nopersist;   // [ETERNAL] nopersist: a per-frame zero buffer (source 11 without a range) would be reused by a later frame
        for(auto &st:out.storage)dm.stor.push_back({st.first.first,st.first.second,st.second->buffer,st.second->offset});
        for(auto &ti:dm.images)dm.tex_ids.push_back({ti.first->serial,ti.first->mem});
        for(auto &d:dm.dyn)if(!d.uniform && d.src!=XBG_SOURCE_SUPPORT && d.src!=XBG_SOURCE_DRIVER0 && d.src!=XBG_SOURCE_DRIVER2 && d.src!=XBG_SOURCE_C1)dm.persistent=false;
        if(bl_ssbo && !dm.persistent){++desc_memo_why[10];return;}   // [ETERNAL] A3: a UBO-addressed SSBO set is only reused where hits re-snapshot it (persistent entries): a frame-local hit would skip the GPU-write sync of its range
        if(dm.persistent){unsigned si=slot_index;VkDescriptorSetLayout lay=out.entry->layout;
            auto pin=memo_pinned[si].find(out.set);if(pin!=memo_pinned[si].end())++pin->second.refs;
            else{auto &u=slots[si].used_sets[lay];for(size_t i=0;i<u.size();i++)if(u[i]==out.set){u[i]=u.back();u.pop_back();break;}memo_pinned[si].emplace(out.set,PinRef{lay,1});}}
        if(bl_key)++memo_bl[2];bool local=!dm.persistent;if(store_key!=&key){++desc_variant_new;dm.vgen=desc_stream_gen[slot_index]+1;}if(desc_memo.emplace(*store_key,std::move(dm)).second && local)++desc_memo_local[slot_index];++memo_mod_gen;}
}
void descriptors_build(Descriptors &out,Commands &commands,bool compute){CPU_SCOPE(Descriptor);DescriptorRoot descriptor_measurement(&cpu_scope);
    // Uniform buffers use dynamic offsets (when the set fits the device limit) so per-draw constants do not change set contents.
    const unsigned dmode=dyn_mode_for(compute);
    // Aliased NVN storage ranges must refer to the same VkBuffer allocation.
    // Snapshotting each binding separately loses writes observed through aliases.
    {DESC_SCOPE(Setup);
    struct Range{uint64_t begin,end;bool written;};static std::vector<Range> ranges,merged;static std::vector<uint32_t> key;ranges.clear();merged.clear();key.clear();
    {size_t elements=0;for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings)elements+=b.count;out.buffers.reserve(elements*2+40);}
    std::array<const void*,7> shader_key{};for(unsigned st=0;st<6;st++)if((st==5)==compute)shader_key[st]=state.shader[st];shader_key[6]=reinterpret_cast<const void*>(uintptr_t(compute));
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings){
        need(b.count && b.count<=128 && b.type<=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,"Unsupported descriptor array/type");
        key.push_back(b.binding);key.push_back(UBO_DYN(dmode,b)?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:b.type);key.push_back(b.count);key.push_back(1u<<st);
        if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && (b.source==XBG_SOURCE_STORAGE || b.source==XBG_SOURCE_UNIFORM)){bool written=state.shader[st]->storage_writes.count(b.binding)!=0;for(unsigned i=0;i<b.count;i++){
            need(b.slot+i<16,"Storage descriptor slot out of bounds");auto r=b.source==XBG_SOURCE_STORAGE?state.sb[nvn_stage[st]][b.slot+i]:state.ub[nvn_stage[st]][b.slot+i];
            need(r.address && r.size && r.size<=properties.limits.maxStorageBufferRange && r.address+r.size>=r.address,"Invalid storage descriptor address/range");ranges.push_back({r.address,r.address+r.size,written});
        }}
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] SSBO addressed from a game uniform buffer: its range joins the alias merge like a bound one (no address: a zero buffer)
        if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER && b.source==XBG_SOURCE_STORAGE_UBO){need(b.count==1,"UBO-addressed storage buffer array");
            auto r=bindless::ubo_storage(nvn_stage[st],b,state.shader[st]->key.c_str());
            if(r.address && r.size)ranges.push_back({r.address,r.address+r.size,state.shader[st]->storage_writes.count(b.binding)!=0});}
#endif
    }
#ifdef DM_GAME_ETERNAL
    const bool pool_set=bindless::uses(compute);if(pool_set)key.push_back(0xB1D1E550u);   // [ETERNAL] layout with set 1 (bindless pools)
#endif
    std::sort(ranges.begin(),ranges.end(),[](const Range &a,const Range &b){return a.begin<b.begin;});
    for(auto &r:ranges){if(!merged.empty() && r.begin<merged.back().end){merged.back().end=std::max(merged.back().end,r.end);merged.back().written=merged.back().written||r.written;}else merged.push_back(r);}
    // [DOOM] DM_GFX_GSCULL_FIX bit 32 (default on): written ranges get their buffer padded to whole words. DOOM's culling GS
    // appends 16-bit indices with 32-bit compare-exchanges into an index range of 6 bytes per triangle; for an odd triangle
    // count the range ends in the middle of a word, so the last index's word is partly outside the descriptor range, and with
    // robustBufferAccess (enabled on Adreno) that atomic is dropped: a fully visible object loses its last triangle (wrong
    // index -> fails the EQUAL depth test of the shading passes -> hole). The descriptor range is rounded up to 4 bytes inside
    // the padded buffer; the writeback still covers the guest range only, so the neighbouring range is never touched.
    const bool pad=(gscull_mask()&32)!=0;
    for(auto &r:merged){uint64_t base=r.begin,bytes=r.end-base,alloc=pad?((bytes+7)&~uint64_t(3)):bytes;
        if(r.written){Buffer view,*b=nullptr;
            // [DOOM] Storage chaining: the depth pre-pass culling draws (~200 a frame) all bind the same SSBO and append to it with
            // atomics. The range was copied out of the previous draw's pending result each time (end pass + copy + full barrier,
            // the bulk of ~460 render passes a frame on a tiler). On Switch it is one piece of memory: when the newest pending result
            // of this slot covers exactly this range, the draw writes into that same buffer and its writeback supersedes the older one.
            // Ordering between the draws is the guest's (NVN barriers); DM_GFX_STORAGE_CHAIN=0 restores the copy.
            if(storage_chain<0){const char *e=getenv("DM_GFX_STORAGE_CHAIN");storage_chain=e?atoi(e)!=0:1;}
            if(storage_chain && !capture.active)for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w){
                if(!xbg_wb_overlaps(base,bytes,w->addr,w->bytes))continue;
                if(w->addr==base && w->bytes==bytes && (!pad || !(bytes&3)) && !w->viewed && w->slot==&slots[slot_index] && w->buffer.offset%properties.limits.minStorageBufferOffsetAlignment==0){
                    b=out.keep(w->buffer);
                    if(cs_unbarriered){cs_unbarriered=false;if(storage_unbarriered){end_open_pass();full_barrier(recording_slot().cmd);}}   // [ETERNAL gpu-sync] chaining onto a lazy dispatch's result in place: the barrier that dispatch skipped
#ifdef DM_GAME_ETERNAL
                    desc_chained.push_back(*w);   // [ETERNAL] restored by desc_abandon if this build is abandoned
#endif
                    pending_writebacks.erase(std::next(w).base());++storage_chained;}
                else{static unsigned n=0;if(n++<30)xbg_logf("NVN storage-chain miss bind=%#llx+%llu newest=%#llx+%llu viewed=%d same_slot=%d align=%llu pending=%zu",(unsigned long long)base,(unsigned long long)bytes,(unsigned long long)w->addr,(unsigned long long)w->bytes,int(w->viewed),int(w->slot==&slots[slot_index]),(unsigned long long)(w->buffer.offset%properties.limits.minStorageBufferOffsetAlignment),pending_writebacks.size());}
                break;}
            if(b){}
            // [DOOM] The newest result for exactly this range comes from an earlier submission (last frame's culling output for
            // the same object): copy it in this submission's prologue instead of ending the open pass mid-frame (~230 splits a
            // frame on the depth pre-pass). Barriers in the prologue order it after the earlier submission; DM_GFX_PRO_COPY=0 disables.
            else if(prior_slot_result(base,bytes) && pending_view(base,bytes,1,view)){b=out.keep(readback_buffer(size_t(alloc)));slots[slot_index].pro_ops.push_back({view.buffer,b->buffer,view.offset,b->offset,VkDeviceSize(bytes)});++pro_copies;}
            else if(pending_view(base,bytes,1,view)){b=out.keep(readback_buffer(size_t(alloc)));VkCommandBuffer cmd=recording_slot().cmd;end_open_pass();VkBufferCopy region{view.offset,b->offset,bytes};vkCmdCopyBuffer(cmd,view.buffer,b->buffer,1,&region);full_barrier(cmd);}
            else if(storage_gpu_merge(base,bytes,out,b,alloc)){}
            else{cpu_access(base,bytes,3);
                // [DOOM] DM_GFX_GSCULL_FIX 0x100 / 0x400: the culling GS's per-object DrawElementsIndirect arguments (20 bytes, word 0 =
                // the index count it appends to with atomics) must start at 0 every frame. 0x100 logs a non-zero start (a stale
                // count: the game's reset lost, e.g. under an older writeback; the GS then appends past the range -> dropped
                // triangles, and the draw reads indices beyond it -> garbage triangles); 0x400 forces the start to 0.
                uint32_t args[5];const bool gs_args=bytes==20 && (gscull_mask()&0x500) && state.shader[3] && gscull_key(state.shader[3]->key);
                if(gs_args){memcpy(args,reinterpret_cast<const void*>(base),20);static uint64_t seen=0,stale=0;++seen;
                    if(args[0]){++stale;static unsigned n=0;if(n++<60)xbg_logf("NVN GS-cull args start count=%u inst=%u first=%u base=%d addr=%#llx (stale %llu of %llu)%s",args[0],args[1],args[2],int32_t(args[3]),(unsigned long long)base,(unsigned long long)stale,(unsigned long long)seen,(gscull_mask()&0x400)?" -> 0":"");}
                    else if((seen&4095)==1)xbg_logf("NVN GS-cull args start ok (stale %llu of %llu)",(unsigned long long)stale,(unsigned long long)seen);
                    if(gscull_mask()&0x400)args[0]=0;}
                b=out.keep(readback_buffer(size_t(alloc),gs_args?static_cast<const void*>(args):reinterpret_cast<void*>(base),bytes));}out.storage.push_back({{base,bytes},b});out.written.push_back({{base,bytes},b});}
        else{snap_site=3;out.storage.push_back({{base,bytes},out.keep(snapshot(base,bytes,properties.limits.minStorageBufferOffsetAlignment))});snap_site=0;}
        if(DESC_ABANDON(out))return;   // [ETERNAL] cpu_access / snapshot above submitted (the reported crash: cpu_access(base,bytes,3))
    }
    LayoutEntry *entry=nullptr;{auto quick=shader_layouts.find(shader_key);if(quick!=shader_layouts.end())entry=quick->second;}
    if(!entry){auto found=layout_cache.find(key);
    if(found==layout_cache.end()){
        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for(size_t i=0;i+4<=key.size();i+=4){VkDescriptorSetLayoutBinding l{};l.binding=key[i];l.descriptorType=VkDescriptorType(key[i+1]);l.descriptorCount=key[i+2];l.stageFlags=key[i+3];bindings.push_back(l);}
        warm::layout_within_limits(bindings.data(),uint32_t(bindings.size()),"live");   // [ETERNAL] logged only: no smaller layout for these shaders
        LayoutEntry e;VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};li.bindingCount=bindings.size();li.pBindings=bindings.data();VK(vkCreateDescriptorSetLayout(cfg.device,&li,nullptr,&e.layout));
        VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pi.setLayoutCount=1;pi.pSetLayouts=&e.layout;
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] set 1 = bindless pool mirror. The definition (pipeline keys, warm-up list) is the one-set key with its set count
        // patched to 2; make_layout reads that back with bindless::layout() as set 1.
        VkDescriptorSetLayout two[2]={e.layout,pool_set?bindless::layout():VK_NULL_HANDLE};if(pool_set){need(two[1]!=VK_NULL_HANDLE,"Bindless set-1 layout unavailable");pi.setLayoutCount=2;pi.pSetLayouts=two;e.pool=true;}
#endif
        VK(vkCreatePipelineLayout(cfg.device,&pi,nullptr,&e.pipeline_layout));
#ifdef DM_GAME_ETERNAL
        {XbgPipelineKey k;VkPipelineLayoutCreateInfo one=pi;one.setLayoutCount=1;one.pSetLayouts=&e.layout;bool ok=xbg_pipeline_layout_key(k,li,one);
         if(ok && e.pool){const uint32_t at=3+4*li.bindingCount;ok=at<k.count && k.words[at]==1;if(ok)k.words[at]=2;}e.definition.assign(k,ok);}
#else
        {XbgPipelineKey k;e.definition.assign(k,xbg_pipeline_layout_key(k,li,pi));}
#endif
        found=layout_cache.emplace(key,e).first;
    }
    entry=&found->second;shader_layouts.emplace(shader_key,entry);}
    out.entry=entry;out.pipeline_layout=entry->pipeline_layout;
    }
    static std::vector<VkDescriptorBufferInfo> buffer_infos;static std::vector<VkDescriptorImageInfo> image_infos;static std::vector<VkBufferView> texel_views;static std::vector<VkWriteDescriptorSet> writes;static std::vector<std::pair<uint64_t,uint32_t>> dynamic_list;static std::vector<uint64_t> set_key;
    {size_t elements=0;for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute)for(auto &b:state.shader[st]->bindings)elements+=b.count;
     buffer_infos.clear();image_infos.clear();texel_views.clear();writes.clear();dynamic_list.clear();buffer_infos.reserve(elements);image_infos.reserve(elements);texel_views.reserve(elements);writes.reserve(elements);}
    for(unsigned st=0;st<6;st++)if(state.shader[st] && (st==5)==compute){Shader &shader=*state.shader[st];unsigned ns=nvn_stage[st];
        for(auto &b:shader.bindings)for(unsigned element=0;element<b.count;element++){DESC_SCOPE(ElementRest);
            VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};write.dstSet=VK_NULL_HANDLE;write.dstBinding=b.binding;write.dstArrayElement=element;write.descriptorCount=1;write.descriptorType=UBO_DYN(dmode,b)?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:VkDescriptorType(b.type);
            if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER){DESC_SCOPE(BufferBind);
                Buffer *buffer=nullptr;bool is_storage=b.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;uint32_t slot=b.slot+element;size_t n=0,buffer_offset=0;const void *data=nullptr;size_t copy=0;
#ifdef DM_GAME_ETERNAL
                // [ETERNAL] SSBO addressed from a game uniform buffer (same range as in the alias merge above); none: a zero buffer
                NVNbufferRange ubo_ssbo{};const bool from_ubo=b.source==XBG_SOURCE_STORAGE_UBO;
                if(from_ubo){need(is_storage,"UBO-addressed buffer must be a storage buffer");ubo_ssbo=bindless::ubo_storage(ns,b,shader.key.c_str());}
                if(from_ubo && !(ubo_ssbo.address && ubo_ssbo.size)){++memo_bl[5];static const uint8_t zero[256]{};n=sizeof zero;data=zero;copy=0;
                    if(shader.storage_writes.count(b.binding)){desc_memo_nopersist=true;buffer=out.keep(readback_buffer(sizeof zero,zero,sizeof zero));}   // a writer must not scribble on the shared buffer
                    else{if(!zero_ssbo_static.buffer){zero_ssbo_static=static_arena.alloc(sizeof zero);memset(zero_ssbo_static.mapped,0,sizeof zero);zero_ssbo_static.flush();}buffer=out.keep(zero_ssbo_static);}}
                else
#endif
                if(b.source==XBG_SOURCE_UNIFORM || b.source==XBG_SOURCE_STORAGE
#ifdef DM_GAME_ETERNAL
                   || from_ubo
#endif
                   ){NVNbufferRange r{};
#ifdef DM_GAME_ETERNAL
                    if(from_ubo)r=ubo_ssbo;else
#endif
                    {need(slot<16,"Buffer slot out of bounds");r=b.source==XBG_SOURCE_UNIFORM?state.ub[ns][slot]:state.sb[ns][slot];}
                    need(r.address && r.size,"Required NVN buffer slot is unbound");data=reinterpret_cast<void*>(r.address);copy=r.size;
                    if(is_storage){n=copy;for(auto &v:out.storage)if(r.address>=v.first.first && r.address+r.size<=v.first.first+v.first.second){buffer=v.second;buffer_offset=r.address-v.first.first;if((gscull_mask()&32) && shader.storage_writes.count(b.binding))n=(n+3)&~size_t(3);break;}if(!buffer){{static unsigned dumped=0;if(dumped++<3){for(auto &v:out.storage)xbg_logf("NVN alias dump: out.storage %#llx+%llu",(unsigned long long)v.first.first,(unsigned long long)v.first.second);for(unsigned q=0;q<6;q++)if(state.shader[q] && (q==5)==compute)for(auto &bb:state.shader[q]->bindings)if(bb.type==VK_DESCRIPTOR_TYPE_STORAGE_BUFFER)for(unsigned i=0;i<bb.count;i++){if(bb.source!=XBG_SOURCE_UNIFORM && bb.source!=XBG_SOURCE_STORAGE)continue;auto rr=bb.source==XBG_SOURCE_UNIFORM?state.ub[nvn_stage[q]][bb.slot+i]:state.sb[nvn_stage[q]][bb.slot+i];xbg_logf("NVN alias dump: st=%u key=%s binding=%u slot=%u src=%d written=%d range=%#llx+%llu",q,state.shader[q]->key.c_str(),bb.binding,bb.slot+i,int(bb.source),int(state.shader[q]->storage_writes.count(bb.binding)),(unsigned long long)rr.address,(unsigned long long)rr.size);}xbg_logf("NVN alias dump: now st=%u key=%s binding=%u slot=%u ns=%u",st,shader.key.c_str(),b.binding,slot,ns);}}static unsigned told=0;if(told++<10)xbg_logf("NVN storage alias not found addr=%#llx+%llu storage_ranges=%zu (own buffer, written=%d)",(unsigned long long)r.address,(unsigned long long)r.size,out.storage.size(),int(shader.storage_writes.count(b.binding)));if(shader.storage_writes.count(b.binding)){cpu_access(r.address,r.size,3);buffer=out.keep(readback_buffer(size_t(r.size),reinterpret_cast<void*>(r.address),size_t(r.size)));out.storage.push_back({{r.address,r.size},buffer});out.written.push_back({{r.address,r.size},buffer});}else{snap_no_sync=true;buffer=out.keep(snapshot(r.address,size_t(r.size),properties.limits.minStorageBufferOffsetAlignment));snap_no_sync=false;}buffer_offset=0;}
#ifdef DM_GAME_ETERNAL
                        // [ETERNAL] a UBO-addressed range inside a merged one at an offset Vulkan cannot bind: its own copy (writes to it then
                        // reach the guest without the aliasing ranges seeing them in this draw)
                        if(from_ubo && buffer_offset%properties.limits.minStorageBufferOffsetAlignment){static unsigned told=0;const bool w=shader.storage_writes.count(b.binding)!=0;
                            if(told++<16)xbg_logf("NVN bindless ssbo %#llx+%llu at unaligned offset %zu of a merged range: own %s copy (shader %s binding %u)",(unsigned long long)r.address,(unsigned long long)r.size,buffer_offset,w?"written":"read-only",shader.key.c_str(),b.binding);
                            if(w){cpu_access(r.address,r.size,3);buffer=out.keep(readback_buffer(size_t(r.size),reinterpret_cast<void*>(r.address),size_t(r.size)));out.written.push_back({{r.address,r.size},buffer});}
                            else{desc_memo_nopersist=true;snap_no_sync=true;buffer=out.keep(snapshot(r.address,size_t(r.size),properties.limits.minStorageBufferOffsetAlignment));snap_no_sync=false;}buffer_offset=0;}   // [ETERNAL] A3 review: this own copy is not in out.storage (no re-snapshot on a hit) and may be a per-frame stream copy: such a set is never persistent
#endif
                        need(buffer_offset%properties.limits.minStorageBufferOffsetAlignment==0,"NVN storage offset violates Vulkan alignment");}
                    else{copy=std::min<size_t>(copy,b.bytes?b.bytes:65536);n=uniform_range(copy);buffer=out.keep(uniform_snapshot(r.address,copy));}
                }else if(b.source==XBG_SOURCE_SUPPORT){n=1392;need(state.color.alpha_func==8,"Nontrivial NVN alpha test not translated");
                    Buffer &sb=support_block();data=sb.mapped;copy=n;buffer=out.keep(sb);}
                else if(b.source==XBG_SOURCE_C1){
                    if(!shader.c1_ready){size_t bytes=uniform_range(shader.c1.size());shader.c1_buffer=static_arena.alloc(bytes);memset(shader.c1_buffer.mapped,0,bytes);if(!shader.c1.empty())memcpy(shader.c1_buffer.mapped,shader.c1.data(),shader.c1.size());shader.c1_buffer.flush();shader.c1_ready=true;}
                    data=shader.c1.data();copy=shader.c1.size();n=shader.c1_buffer.size;buffer=&shader.c1_buffer;}
                else if(b.source==XBG_SOURCE_DRIVER0 || b.source==XBG_SOURCE_DRIVER2){n=0x1000;unsigned bank=b.source==XBG_SOURCE_DRIVER0?0:1;uint64_t gen=bank?tex_gen[ns]:buf_gen[ns]+(ns==5?0:0);
                    DriverCache &dc=driver_cache[ns][bank];if(dc.slot!=slot_serial || dc.gen!=gen || !dc.slot){Buffer s=stream_buffer(n);fill_driver(static_cast<uint8_t*>(s.mapped),ns,bank?2:0);s.flush();dc.gen=gen;dc.slot=slot_serial;dc.buffer=s;}
                    data=dc.buffer.mapped;copy=n;buffer=out.keep(dc.buffer);}
                else xbg_fatalf("Unsupported shader buffer source %u",b.source);
                if(DESC_ABANDON(out))return;   // [ETERNAL] a cpu_access / snapshot / uniform_snapshot of this binding submitted
                need(n && n<=size_t(is_storage?properties.limits.maxStorageBufferRange:properties.limits.maxUniformBufferRange),"Descriptor range exceeds device limit");
                if(write.descriptorType==VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC){buffer_infos.push_back({buffer->buffer,0,n});if(desc_memo_recording)desc_memo_dyn.push_back({(uint64_t(b.binding)<<32)|element,buffer->buffer,uint32_t(buffer->offset+buffer_offset),b.source==XBG_SOURCE_UNIFORM,uint8_t(b.source),uint8_t(ns),uint8_t(b.source==XBG_SOURCE_DRIVER0?0:1)});dynamic_list.push_back({(uint64_t(b.binding)<<32)|element,uint32_t(buffer->offset+buffer_offset)});}
                else buffer_infos.push_back({buffer->buffer,buffer->offset+buffer_offset,n});write.pBufferInfo=&buffer_infos.back();
                if(capture.active || capture_compute_collect_buffers){char label[100];snprintf(label,sizeof(label),"st%u-bind%u-el%u-buffer",st,b.binding,element);capture_log("BUFFER_BIND label=%s shader=%s nvnStage=%u sourceKind=%u slot=%u guest=%p copied=%zu descriptorBytes=%zu buffer=%p bufferOffset=%llu",label,shader.key.c_str(),ns,b.source,slot,data,copy,n,(void*)buffer->buffer,(unsigned long long)(buffer->offset+buffer_offset));if(out.capture_buffers.size()<256)out.capture_buffers.push_back({buffer->buffer,buffer->offset+buffer_offset,n,buffer_offset<buffer->size?buffer->size-buffer_offset:0,label});else capture_log("SKIP label=%s reason=descriptor-buffer-count",label);}
            }else{
                DESC_SCOPE(ImageLookup);
                bool img_fast=false,img_cacheable=false;ImgKey ikey{};
                if(img_cache_enabled && !capture.active && !provenance_file && b.source==XBG_SOURCE_TEXTURE && (b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) && b.slot+element<128 && state.texture_pool.pool
                   && (b.sampler_slot==UINT32_MAX || b.sampler_slot<128)){
                    uint64_t handle=state.tex[ns][b.slot+element];int id=int(handle&0xfffff);
                    if(id!=0 && !(state.texture_pool.n>0 && id>=state.texture_pool.n)){
                        uint64_t sh=b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER?(b.sampler_slot!=UINT32_MAX?state.samp[ns][b.sampler_slot]:handle):0;
                        ikey={handle,sh,uint64_t(uintptr_t(state.texture_pool.pool->mem)),uint64_t(state.texture_pool.off),state.sampler_pool.pool?uint64_t(uintptr_t(state.sampler_pool.pool->mem)):0,uint64_t(state.sampler_pool.off),uint64_t(b.type)|(uint64_t((b.flags>>16)&3)<<8)|(uint64_t(b.flags>>8&0x7f)<<16)|(uint64_t(b.flags>>31)<<24)};img_cacheable=true;   // [ETERNAL] + shape (dim / array / MS / depth): one handle bound as 2D and as 3D needs two views
                        auto it=img_cache.find(ikey);
                        auto live=it==img_cache.end()?images.end():images.find(it->second.tex->serial);
                        if(it!=img_cache.end() && it->second.record->revision==it->second.revision &&
                            live!=images.end() && live->second.get()==it->second.im && !(fb_on() && !compute && fb_written(*it->second.im,0,~0u,0,~0u))){Image *im=&get_image(it->second.tex,true);
                            if(DESC_ABANDON(out))return;   // [ETERNAL] get_image submitted: img_cache was cleared (`it` dangles), commands.command is stale
                            {Image &sm=*im;if(b.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && !sm.sampled_ever){sm.sampled_ever=true;}}prepare_read(*im,commands.command,b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);if(desc_memo_recording)desc_memo_images.push_back({it->second.tex,im,it->second.record,it->second.revision});
                            VkDescriptorImageInfo ii{};ii.imageView=it->second.view;ii.sampler=b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER?it->second.sampler:VK_NULL_HANDLE;ii.imageLayout=VK_IMAGE_LAYOUT_GENERAL;
                            image_infos.push_back(ii);write.pImageInfo=&image_infos.back();img_fast=true;++img_cache_hits;}
                        else if(it!=img_cache.end())img_cache.erase(it);
                    }
                }
                if(!img_fast){
                unsigned slot=b.slot+element;uint64_t handle=0;bool from_ubo=false;
#ifdef DM_GAME_ETERNAL
                // [ETERNAL] sources 9 / 10: the handle (texture | sampler << 20) comes from a game uniform buffer at draw time
                if(b.source==XBG_SOURCE_TEXTURE_UBO || b.source==XBG_SOURCE_IMAGE_UBO){need(b.count==1,"UBO-addressed texture array");from_ubo=true;handle=bindless::ubo_handle(ns,b,shader.key.c_str());}
                else
#endif
                {need(b.source==XBG_SOURCE_TEXTURE || b.source==XBG_SOURCE_IMAGE,"Unsupported image source");need(slot<(b.source==XBG_SOURCE_IMAGE?16u:128u),"Image binding slot out of range");handle=b.source==XBG_SOURCE_IMAGE?state.img[ns][slot]:state.tex[ns][slot];}
                int id=int(handle&0xfffff);
                const RegisteredTexture *record=nullptr;
                const bool null_storage=from_ubo && b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;   // [ETERNAL] a zero storage image instead of the fatal null
                if(id==0 || (state.texture_pool.n>0 && id>=state.texture_pool.n))record=&null_texture(b,null_storage);
                else{PoolKey pk=pool_key(&state.texture_pool);if(!texture_pool_cache || !(pk==texture_pool_cache_key)){auto pool=textures.find(pk);texture_pool_cache=pool==textures.end()?&legacy_textures:&pool->second;texture_pool_cache_key=pk;}auto tex=texture_pool_cache->find(id);
                    if(tex==texture_pool_cache->end()){
#ifdef DM_GAME_ETERNAL
                        if(from_ubo){desc_memo_unstable=true;++bindless::unregistered;static unsigned told=0;if(told++<16)xbg_logf("NVN bindless: shader %s binding=%u handle=%#llx (from uniform bank %u word %#x) names unregistered texture id=%d: zero texture",shader.key.c_str(),b.binding,(unsigned long long)handle,b.slot>>16,b.slot&0xffffu,id);record=&null_texture(b,null_storage);}
                        else
#endif
                        xbg_fatalf("Unregistered texture descriptor id=%d stage=%u slot=%u",id,ns,slot);}
                    else record=&tex->second;}
                int dim_target=-1;   // [ETERNAL] view target forced to the shader's dimension (dim_check)
                if(b.type!=VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && b.type!=VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER)record=dim_check(b,record,shader.key.c_str(),id,dim_target);
                const auto &registered=*record;const tex_t &texture=registered.texture;
                if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER || b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){need(texture.d.target==10 && texture.mem && texture.L.size,"Invalid buffer texture");
                    TexelResident *res=nullptr;
                    if(b.type==VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER && texel_memo_enabled && !compute){Buffer pv;
                        if(!pending_view(uint64_t(texture.mem),texture.L.size,1,pv))res=texel_acquire(uint64_t(texture.mem),texture.L.size,format(texture.d.format));
                        if(res){if(desc_memo_recording)desc_memo_texel.push_back({record,record->revision,uint64_t(texture.mem),uint64_t(texture.L.size),res->gen,uint32_t(format(texture.d.format))});
                            texel_views.push_back(res->view);write.pTexelBufferView=&texel_views.back();}
                        else desc_memo_texel_fail=true;}   // the set then holds a per-frame view: not memoized
                    if(!res){
                    Buffer *buf=nullptr;uint64_t base=uint64_t(texture.mem),bytes=texture.L.size;
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER){Buffer view;if(pending_view(base,bytes,1,view)){buf=out.keep(readback_buffer(bytes));VkCommandBuffer cmd=recording_slot().cmd;end_open_pass();VkBufferCopy region{view.offset,buf->offset,bytes};vkCmdCopyBuffer(cmd,view.buffer,buf->buffer,1,&region);full_barrier(cmd);}else{cpu_access(base,bytes,8);buf=out.keep(readback_buffer(bytes,texture.mem,bytes));}out.storage.push_back({{base,bytes},buf});out.written.push_back({{base,bytes},buf});}
                    else{snap_site=4;buf=out.keep(snapshot(base,bytes,properties.limits.minTexelBufferOffsetAlignment));snap_site=0;texel_frame_keys.insert((base<<12)^bytes);++texel_binds;}
                    if(DESC_ABANDON(out))return;   // [ETERNAL] cpu_access / snapshot submitted (the view would go to the new slot's cache for nothing)
                    VkBufferViewCreateInfo v{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};v.buffer=buf->buffer;v.offset=buf->offset;v.format=format(texture.d.format);v.range=bytes;VkBufferView bv;{auto &cache=recording_slot().texel_views;std::array<uint64_t,4> key{uint64_t(v.buffer),v.offset,v.range,uint64_t(v.format)};auto f=cache.find(key);if(f!=cache.end())bv=f->second;else{VK(vkCreateBufferView(cfg.device,&v,nullptr,&bv));cache.emplace(key,bv);}}texel_views.push_back(bv);write.pTexelBufferView=&texel_views.back();}}
                else{if(aspect(texture.d.format)!=VK_IMAGE_ASPECT_COLOR_BIT){auto prior=images.find(texture.serial);if(prior==images.end() || (!prior->second->uploaded && !prior->second->gpu_written))xbg_logf("NVN initial depth descriptor shader=%s stage=%u slot=%u id=%d serial=%llu format=%#x",shader.key.c_str(),ns,slot,id,(unsigned long long)texture.serial,texture.d.format);}
                    VkDescriptorImageInfo ii{};
                    Image &im=get_image(&texture,true);if(DESC_ABANDON(out))return;   /* [ETERNAL] get_image submitted: commands.command is stale */
                    Image *fbs=nullptr;   // [ETERNAL] same-draw feedback: sample a snapshot (fb_snapshot), not the attachment being written
                    if(!compute && (b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b.type==VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE) && fb_on()){uint32_t fb0,fbn,fl0,fln;im.view_range(registered.has_view?&registered.view:nullptr,fb0,fbn,fl0,fln);
                        if(fb_written(im,fb0,fbn,fl0,fln)){fbs=&fb_snapshot(im,registered.has_view?&registered.view:nullptr,commands.command,shader.key.c_str(),b.binding|ns<<16);img_cacheable=false;desc_memo_texel_fail=true;}}provenance_log("BIND shader=%s stage=%u slot=%u id=%d handle=%llu descriptorMem=%p descriptorOff=%lld type=%u",shader.key.c_str(),ns,slot,id,(unsigned long long)handle,state.texture_pool.pool?state.texture_pool.pool->mem:nullptr,(long long)state.texture_pool.off,unsigned(b.type));provenance_image("BIND",&texture,im,registered.has_view?&registered.view:nullptr);{Image &sm=im;if(b.type!=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && !sm.sampled_ever){sm.sampled_ever=true;}}DESC_CALL(ImageTransition, prepare_read(im,commands.command,b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE));if(desc_memo_recording)desc_memo_images.push_back({&texture,&im,record,record->revision,uint8_t(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)});const VkFormat forced_fmt=storage_int_view(b,im,registered.has_view?&registered.view:nullptr,shader.image_format(b.binding),shader.key.c_str());ii.imageView=DESC_CALL(ImageView, (fbs?*fbs:im).view(registered.has_view?&registered.view:nullptr,false,b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,forced_fmt,dim_target));ii.imageLayout=VK_IMAGE_LAYOUT_GENERAL;
                    if(capture.active){char label[100];snprintf(label,sizeof(label),"st%u-bind%u-el%u-input",st,b.binding,element);Image *sampled=fbs?fbs:&im;auto capture_owner=image_owner(&im);std::shared_ptr<Image> owner=capture_owner!=images.end()?capture_owner->second:std::shared_ptr<Image>{};
                        if(fbs || owner)out.capture_inputs.push_back({sampled,registered.view,registered.has_view,label,std::move(owner),&im,b.binding});else capture_log("SKIP role=%s reason=unowned-capture-image",label);
                        capture_log("TEXTURE label=%s shader=%s nvnStage=%u slot=%u handle=%#llx id=%d serial=%llu cachedSerial=%llu image=%p view=%p viewFormat=%u backingFormat=%u declaredFormat=%u viewTarget=%d feedbackCopy=%p sourceKind=%u sampledImage=%p sampledSerial=%llu captureLifetime=%s",label,shader.key.c_str(),ns,slot,(unsigned long long)handle,id,(unsigned long long)texture.serial,(unsigned long long)im.source.serial,(void*)im.image,(void*)ii.imageView,unsigned(forced_fmt!=VK_FORMAT_UNDEFINED?forced_fmt:im.view_format(registered.has_view?&registered.view:nullptr)),unsigned(im.fmt),shader.image_format(b.binding),dim_target,fbs?(void*)fbs->image:nullptr,b.source,(void*)sampled->image,(unsigned long long)sampled->source.serial,fbs?"persistent-feedback-scratch":"shared-image-owner");
                        capture_view_info(*sampled,ii.imageView,registered.has_view?&registered.view:nullptr,label);}   /* view metadata is copied before any capture sync can retire descriptors */
                    if(b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || b.type==VK_DESCRIPTOR_TYPE_SAMPLER){DESC_SCOPE(SamplerBind);uint64_t sh=handle;if(b.sampler_slot!=UINT32_MAX && !from_ubo){need(b.sampler_slot<128,"Sampler slot out of range");sh=state.samp[ns][b.sampler_slot];}int sid=int(sh>>20);samp_par parameters{};if(sid==0){parameters.ws=parameters.wt=parameters.wr=7;parameters.aniso=1;parameters.cmp_func=1;}
                        else{auto sp=samplers.find(pool_key(&state.sampler_pool));auto &table=sp==samplers.end()?legacy_samplers:sp->second;auto sa=table.find(sid);
                            if(sa!=table.end())parameters=sa->second;
                            else if(from_ubo){desc_memo_unstable=true;static unsigned told=0;if(told++<16)xbg_logf("NVN bindless: shader %s binding=%u handle=%#llx names unregistered sampler id=%d: default sampler",shader.key.c_str(),b.binding,(unsigned long long)handle,sid);parameters.ws=parameters.wt=parameters.wr=7;parameters.aniso=1;parameters.cmp_func=1;}
                            else xbg_fatalf("Unregistered sampler id=%d",sid);}
                        compare_for_use(parameters,b.type==VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER && ((b.flags>>14)&1));ii.sampler=sampler(parameters,im,im.view_format(registered.has_view?&registered.view:nullptr),((b.flags>>16)&3)!=0);
                        if(capture.active){capture_log("SAMPLER st=%u binding=%u sid=%d samplerSlot=%u min=%u mag=%u wrap=%u/%u/%u lod=%g/%g bias=%g border=%g/%g/%g/%g compare=%u/%u",st,b.binding,sid,b.sampler_slot,parameters.minf,parameters.magf,parameters.ws,parameters.wt,parameters.wr,parameters.lod_min,parameters.lod_max,parameters.lod_bias,parameters.border[0],parameters.border[1],parameters.border[2],parameters.border[3],parameters.cmp_mode,parameters.cmp_func);capture_sampler_info(ii.sampler,st,b.binding,sid);}}
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && alias_log>0){static std::set<std::pair<uint64_t,std::string>> seen;if(seen.insert({texture.serial,shader.key}).second)xbg_logf("NVN storage-image bind shader=%s serial=%llu fmt=%#x %ux%u flags=%#x",shader.key.c_str(),(unsigned long long)texture.serial,texture.d.format,im.width,im.height,texture.d.flags);}
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)storage_images_bound.push_back(&im);   // marked written after the draw / dispatch
                    if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){VkFormat viewed=im.view_format(registered.has_view?&registered.view:nullptr);if(!(im.usage&VK_IMAGE_USAGE_STORAGE_BIT))xbg_fatalf("NVN storage image without IMAGE flag serial=%llu format=%#x flags=%#x",(unsigned long long)texture.serial,texture.d.format,texture.d.flags);const VkFormatProperties &fp=format_properties(viewed);need(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT,"Format not usable as storage image");
                        if((b.flags&3) && format_feature_flags2){VkFormatProperties3 extra{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};VkFormatProperties2 all{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};all.pNext=&extra;vkGetPhysicalDeviceFormatProperties2(cfg.physical,viewed,&all);if(b.flags&1)need(extra.optimalTilingFeatures&VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT,"Image format lacks formatless-write support");if(b.flags&2)need(extra.optimalTilingFeatures&VK_FORMAT_FEATURE_2_STORAGE_READ_WITHOUT_FORMAT_BIT,"Image format lacks formatless-read support");}
                        else if(b.flags&3){VkFormatProperties fp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,viewed,&fp);bool listed=storage_without_format_listed(viewed) && (fp.optimalTilingFeatures&VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
                            if((b.flags&1) && !(listed && cfg.enabled_core.shaderStorageImageWriteWithoutFormat))xbg_fatalf("Image format %d lacks formatless-write support without VK_KHR_format_feature_flags2 (shader=%s listedWithStorageImage=%d shaderStorageImageWriteWithoutFormat=%u)",int(viewed),shader.key.c_str(),int(listed),unsigned(cfg.enabled_core.shaderStorageImageWriteWithoutFormat));
                            if((b.flags&2) && !(listed && cfg.enabled_core.shaderStorageImageReadWithoutFormat))xbg_fatalf("Image format %d lacks formatless-read support without VK_KHR_format_feature_flags2 (shader=%s listedWithStorageImage=%d shaderStorageImageReadWithoutFormat=%u)",int(viewed),shader.key.c_str(),int(listed),unsigned(cfg.enabled_core.shaderStorageImageReadWithoutFormat));}im.gpu_written=true,provenance_write(im,__LINE__);im.storage_write=++write_seq;cpu_visible_mark(im,texture);}
                    image_infos.push_back(ii);write.pImageInfo=&image_infos.back();
                    if(img_cacheable){img_cache.emplace(ikey,ImgEntry{&texture,&im,ii.imageView,ii.sampler,record,record->revision});++img_cache_misses;}
                }
                }
            }
            if(DESC_ABANDON(out))return;   // [ETERNAL] catch-all for a submission in this element not checked above
            writes.push_back(write);
        }
    }
    // Dynamic offsets are consumed in binding/array-element order.
    std::sort(dynamic_list.begin(),dynamic_list.end());out.dynamic_offsets.clear();for(auto &d:dynamic_list)out.dynamic_offsets.push_back(d.second);
     if(!out.entry)return;   // [ETERNAL-safe] reset by a submission inside the build (descriptors_stable retries)
     if(!set_cache_enabled){out.set=allocate_set(out.entry->layout);if(writes.empty())return;
        // Update templates: one driver call with packed payloads instead of parsing VkWriteDescriptorSet per element.
        LayoutEntry &e=*const_cast<LayoutEntry*>(out.entry);static std::vector<uint64_t> sig;sig.clear();
        for(auto &w:writes)sig.push_back((uint64_t(w.dstBinding)<<40)|(uint64_t(w.dstArrayElement)<<8)|uint64_t(w.descriptorType));
        if(template_enabled && !e.tmpl){std::vector<VkDescriptorUpdateTemplateEntry> entries;for(size_t i=0;i<writes.size();i++)entries.push_back({writes[i].dstBinding,writes[i].dstArrayElement,1,writes[i].descriptorType,i*sizeof(DescEntry),sizeof(DescEntry)});
            VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};ti.descriptorUpdateEntryCount=uint32_t(entries.size());ti.pDescriptorUpdateEntries=entries.data();ti.templateType=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;ti.descriptorSetLayout=e.layout;
            if(vkCreateDescriptorUpdateTemplate(cfg.device,&ti,nullptr,&e.tmpl)==VK_SUCCESS)e.tmpl_sig=sig;else e.tmpl=VK_NULL_HANDLE;}
        if(template_enabled && e.tmpl && sig==e.tmpl_sig){static std::vector<DescEntry> data;data.resize(writes.size());
            for(size_t i=0;i<writes.size();i++){auto &w=writes[i];if(w.pBufferInfo)data[i].buffer=*w.pBufferInfo;else if(w.pImageInfo)data[i].image=*w.pImageInfo;else data[i].view=*w.pTexelBufferView;}
            vkUpdateDescriptorSetWithTemplate(cfg.device,out.set,e.tmpl,data.data());++template_updates;return;}
        for(auto &w:writes)w.dstSet=out.set;vkUpdateDescriptorSets(cfg.device,uint32_t(writes.size()),writes.data(),0,nullptr);++plain_updates;return;}
    if(!out.entry)return;
    uint64_t tk0=perf_clock();
    set_key.clear();set_key.push_back(uint64_t(out.entry->layout));
    for(auto &w:writes){set_key.push_back((uint64_t(w.dstBinding)<<32)|w.dstArrayElement);set_key.push_back(w.descriptorType);
        if(w.pBufferInfo){set_key.push_back(uint64_t(w.pBufferInfo->buffer));set_key.push_back(w.pBufferInfo->offset);set_key.push_back(w.pBufferInfo->range);}
        else if(w.pImageInfo){set_key.push_back(uint64_t(w.pImageInfo->sampler));set_key.push_back(uint64_t(w.pImageInfo->imageView));set_key.push_back(w.pImageInfo->imageLayout);}
        else if(w.pTexelBufferView)set_key.push_back(uint64_t(*w.pTexelBufferView));}
    Slot &slot=recording_slot();bool use_cache=true;auto hit=use_cache?slot.set_cache.find(set_key):slot.set_cache.end();desc_ns[3]+=perf_clock()-tk0;
    if(hit!=slot.set_cache.end()){out.set=hit->second;++set_cache_hits;return;}
    {uint64_t t0=perf_clock();out.set=allocate_set(out.entry->layout);desc_ns[2]+=perf_clock()-t0;}++set_cache_misses;
    if(!writes.empty()){LayoutEntry &e=*const_cast<LayoutEntry*>(out.entry);static std::vector<uint64_t> sig2;sig2.clear();
        for(auto &w:writes)sig2.push_back((uint64_t(w.dstBinding)<<40)|(uint64_t(w.dstArrayElement)<<8)|uint64_t(w.descriptorType));
        if(!e.tmpl){std::vector<VkDescriptorUpdateTemplateEntry> entries;for(size_t i=0;i<writes.size();i++)entries.push_back({writes[i].dstBinding,writes[i].dstArrayElement,1,writes[i].descriptorType,i*sizeof(DescEntry),sizeof(DescEntry)});
            VkDescriptorUpdateTemplateCreateInfo ti{VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};ti.descriptorUpdateEntryCount=uint32_t(entries.size());ti.pDescriptorUpdateEntries=entries.data();ti.templateType=VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;ti.descriptorSetLayout=e.layout;
            if(vkCreateDescriptorUpdateTemplate(cfg.device,&ti,nullptr,&e.tmpl)==VK_SUCCESS)e.tmpl_sig=sig2;else e.tmpl=VK_NULL_HANDLE;}
        if(e.tmpl && sig2==e.tmpl_sig){static std::vector<DescEntry> data;data.resize(writes.size());
            for(size_t i=0;i<writes.size();i++){auto &w=writes[i];if(w.pBufferInfo)data[i].buffer=*w.pBufferInfo;else if(w.pImageInfo)data[i].image=*w.pImageInfo;else data[i].view=*w.pTexelBufferView;}
            {uint64_t t0=perf_clock();vkUpdateDescriptorSetWithTemplate(cfg.device,out.set,e.tmpl,data.data());desc_ns[1]+=perf_clock()-t0;}++template_updates;}
        else{for(auto &w:writes)w.dstSet=out.set;vkUpdateDescriptorSets(cfg.device,uint32_t(writes.size()),writes.data(),0,nullptr);++plain_updates;}}
    if(use_cache)slot.set_cache.emplace(set_key,out.set);
}
// Render passes are cached by their full definition; framebuffers are cached
// per frame slot (they reference image views of possibly released images).
struct Pass {
    const PipelineDefinition *definition=nullptr;
    VkRenderPass pass{},pass_noload{};VkFramebuffer framebuffer{};uint32_t width{},height{},color_slots{};VkSampleCountFlagBits samples=VK_SAMPLE_COUNT_1_BIT;ImageList images;
};
// Draws inside the open pass with unchanged render-target state get the same Pass: non-draw ops end the pass, so nothing
// else touched its attachments since. Only the attachments' write marks are refreshed (as prepare_attachment does).
// Reset with every submission and image upgrade. create_pass ran in full for each of ~2200 draws per D2R camp frame.
struct LastPass{decltype(state.rt) rt;Pass pass;bool valid=false;} last_pass;uint64_t pass_fast_hits=0;
void last_pass_reset(){last_pass.valid=false;}
// 保留零值计数用于与旧版本日志比较；任意 guest draw 不再丢弃附件内容。
// Keep zero counters for baseline logs; arbitrary guest draws retain attachment contents.
uint64_t noload_passes=0;bool noload_enabled=false;
// noload: the same pass with every color loadOp DONT_CARE (noload_enabled; first_draw_covers). Only load ops differ, so it is
// compatible with pass and its pipelines and framebuffers.
// [ETERNAL gpu-ports, from DOOM 2016 r3] DM_GFX_LAZY_CLEAR state (functions after begin_pass): the pending pass, its clears, the attachment index of each color
// slot; create info of cached render passes and their load-op twins.
struct LazyClear{Pass pass;std::vector<VkClearAttachment> clears;uint8_t slot_att[8]{};uint32_t colors=0;bool depth=false;} lzc;
struct LazyInfo{std::vector<VkAttachmentDescription> desc;std::vector<VkAttachmentReference> colors;VkAttachmentReference depth{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_GENERAL};VkSubpassDependency dep[2]{};};
std::unordered_map<VkRenderPass,LazyInfo> lazy_info;std::map<std::pair<VkRenderPass,uint32_t>,VkRenderPass> lazy_twins;
struct RenderPassEntry {VkRenderPass pass{},noload{};PipelineDefinition definition;};
std::map<std::vector<uint32_t>,RenderPassEntry> render_pass_cache;
void clear_render_pass_cache(){for(auto &tw:lazy_twins)if(tw.second)vkDestroyRenderPass(cfg.device,tw.second,nullptr);lazy_twins.clear();lazy_info.clear();lazy_pending=false;for(auto &r:render_pass_cache){vkDestroyRenderPass(cfg.device,r.second.pass,nullptr);if(r.second.noload)vkDestroyRenderPass(cfg.device,r.second.noload,nullptr);}render_pass_cache.clear();pipeline_fast.clear();pipe_memo_valid=false;}
bool create_pass(Pass &p,Commands &c,int clear_color=-1,bool clear_depth=false,bool soft=false){CPU_SCOPE(Pass);
    const bool plain_draw=c.draw && clear_color<0 && !clear_depth && !soft && !provenance_file && !capture.active && !ab_off("passfast");
    if(plain_draw && last_pass.valid && open_pass.cmd==c.command && open_pass.pass==last_pass.pass.pass && open_pass.framebuffer==last_pass.pass.framebuffer && !memcmp(&state.rt,&last_pass.rt,sizeof state.rt)){
        p=last_pass.pass;for(auto *im:p.images){im->prior_write=im->last_write;im->last_write=++write_seq;im->gpu_written=true;}++pass_fast_hits;return true;}
    // 仅显式设置DM_VK_TRACE_ATTACHMENTS=1时输出成功诊断；首次调用读取，错误始终记录。
    // Read once: opt in with DM_VK_TRACE_ATTACHMENTS=1; errors are always logged.
    static const bool trace_attachments=[](){const char *v=std::getenv("DM_VK_TRACE_ATTACHMENTS");return v && std::strcmp(v,"1")==0;}();
    need(state.rt.n>=0 && state.rt.n<=8,"Invalid color target count");
    bool clear_only=clear_color>=0 || clear_depth;
    std::array<const tex_t*,9> targets{};std::array<const view_t*,9> selected{};std::array<xbg_framebuffer_attachment,9> extents{};
    for(int i=0;i<state.rt.n;i++)if(state.rt.color[i] && (!clear_only || clear_color==i)){targets[i]=state.rt.color[i];selected[i]=state.rt.has_cview[i]?&state.rt.cview[i]:nullptr;}
    if(state.rt.depth && (!clear_only || clear_depth)){targets[8]=state.rt.depth;selected[8]=state.rt.has_dview?&state.rt.dview:nullptr;}
    uint64_t trace=clear_only?1:0;
    for(unsigned i=0;i<9;i++)if(targets[i]){
        const tex_t &t=*targets[i];const view_t *v=selected[i];
        need(t.magic==MAGIC('T','E','X',0) && t.serial,"Invalid NVN render attachment");
        extents[i]={1,t.d.width,t.d.height,t.d.levels,t.L.layers,v&&v->set_levels?uint32_t(v->base_level):0,v&&v->set_levels?uint32_t(v->nlevels):t.d.levels,
            v&&v->set_layers?uint32_t(v->min_layer):0,v&&v->set_layers?uint32_t(v->nlayers):t.L.layers,uint32_t(std::max(1,t.d.samples))};
        trace=(trace^t.serial^uint64_t(i)) * 1099511628211ull;trace^=hash_memory(&extents[i],sizeof(extents[i]));
        trace^=uint64_t(v&&v->set_format?v->format:t.d.format)<<32;
    }
    xbg_framebuffer_extent plan{};uint32_t bad=UINT32_MAX;int result=xbg_framebuffer_plan(extents.data(),extents.size(),properties.limits.maxFramebufferWidth,properties.limits.maxFramebufferHeight,&plan,&bad);
    if(result || (trace_attachments && trace!=last_attachment_trace)){
        xbg_logf("NVN framebuffer mode=%s result=%d viewport=%g,%g:%gx%g depthRange=%g/%g scissor=%d,%d:%ux%u selected=%ux%u samples=%u",clear_color>=0?"clear-color":clear_depth?"clear-depth-stencil":"draw",result,state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.viewport.minDepth,state.viewport.maxDepth,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,plan.width,plan.height,plan.samples);
        for(unsigned i=0;i<9;i++)if(targets[i]){const auto &e=extents[i];uint32_t w=e.base_level<32?std::max(1u,e.width>>e.base_level):0,h=e.base_level<32?std::max(1u,e.height>>e.base_level):0;
            xbg_logf("NVN attachment index=%d serial=%llu format=%#x viewFormat=%#x target=%d mip=%u/%u baseLayer=%u layerCount=%u totalLayers=%u base=%ux%u selected=%ux%u samples=%u",i==8?-1:int(i),(unsigned long long)targets[i]->serial,targets[i]->d.format,selected[i]&&selected[i]->set_format?selected[i]->format:targets[i]->d.format,targets[i]->d.target,e.base_level,e.level_count,e.base_layer,e.layer_count,e.layers,e.width,e.height,w,h,e.samples);
        }
        last_attachment_trace=trace;
    }
    if(result && soft)return false;
    if(result)xbg_fatalf("NVN framebuffer %s result=%d attachment=%d",xbg_framebuffer_error(result),result,bad==UINT32_MAX?-1:int(bad));
    p.width=plan.width;p.height=plan.height;p.samples=VkSampleCountFlagBits(plan.samples);
    static std::vector<VkAttachmentDescription> descriptions;descriptions.clear();static std::vector<VkImageView> views;views.clear();   // not re-entrant: graphics thread
    static std::vector<VkAttachmentReference> colors;colors.assign(size_t(state.rt.n),{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_GENERAL});VkAttachmentReference depth{VK_ATTACHMENT_UNUSED,VK_IMAGE_LAYOUT_GENERAL};
    for(unsigned slot=0;slot<9;slot++)if(targets[slot]){
        Image &im=get_image(targets[slot],false);const view_t *view=selected[slot];
        need((slot==8)==(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT),"Color/depth attachment role mismatches texture aspects");
        if(c.draw)prepare_attachment(im,c.command);else im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);VkAttachmentDescription a{};a.format=im.view_format(view);a.samples=im.samples;a.loadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.storeOp=VK_ATTACHMENT_STORE_OP_STORE;a.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;a.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;a.initialLayout=a.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        uint32_t index=descriptions.size();descriptions.push_back(a);views.push_back(im.view(view,true));p.images.push_back(&im);im.gpu_written=true,provenance_write(im,__LINE__);
        if(slot==8)depth.attachment=index;else colors[slot].attachment=index;
    }
    p.color_slots=colors.size();VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=colors.size();sub.pColorAttachments=colors.data();sub.pDepthStencilAttachment=depth.attachment!=VK_ATTACHMENT_UNUSED?&depth:nullptr;
    VkSubpassDependency dep[2]{};dep[0]={VK_SUBPASS_EXTERNAL,0,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,VK_ACCESS_MEMORY_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,0};dep[1]={0,VK_SUBPASS_EXTERNAL,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT,0};
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=descriptions.size();rp.pAttachments=descriptions.data();rp.subpassCount=1;rp.pSubpasses=&sub;rp.dependencyCount=2;rp.pDependencies=dep;
    {XbgPipelineKey key;bool valid=xbg_renderpass_key(key,rp);
        if(valid && key.valid){static std::vector<uint32_t> words;words.assign(key.words,key.words+key.count);auto it=render_pass_cache.find(words);
            if(it==render_pass_cache.end()){RenderPassEntry e;VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&e.pass));e.definition.assign(key,true);
                if(lazy_clear_on){LazyInfo &li=lazy_info[e.pass];li.desc.assign(descriptions.begin(),descriptions.end());li.colors.assign(colors.begin(),colors.end());li.depth=depth;li.dep[0]=dep[0];li.dep[1]=dep[1];}   // [ETERNAL gpu-ports] lazy_twin
                if(noload_enabled && p.samples==VK_SAMPLE_COUNT_1_BIT){std::vector<VkAttachmentDescription> nl(descriptions.begin(),descriptions.end());bool any=false;
                    for(size_t k=0;k<nl.size() && k<p.images.size();k++)if(p.images[k]->aspects==VK_IMAGE_ASPECT_COLOR_BIT){nl[k].loadOp=VK_ATTACHMENT_LOAD_OP_DONT_CARE;any=true;}
                    if(any){VkRenderPassCreateInfo r2=rp;r2.pAttachments=nl.data();VK(vkCreateRenderPass(cfg.device,&r2,nullptr,&e.noload));}}
                it=render_pass_cache.emplace(words,std::move(e)).first;}
            p.pass=it->second.pass;p.pass_noload=it->second.noload;p.definition=&it->second.definition;
        }
        else{VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&p.pass));VkRenderPass rpass=p.pass;retire_handle([rpass]{vkDestroyRenderPass(cfg.device,rpass,nullptr);});static PipelineDefinition invalid;p.definition=&invalid;}
    }
    Slot &slot=recording_slot();static std::vector<uint64_t> fb_key;fb_key.assign({uint64_t(p.pass),p.width,p.height});for(auto v:views)fb_key.push_back(uint64_t(v));
    // Cached render passes live until shutdown, so their framebuffers can outlive the frame; they go with the first of their
    // images (forget_framebuffers). A pass outside the cache is retired with this slot, and so are its framebuffers.
    bool persistent=persistent_fb_enabled && p.definition && p.definition->valid;
    auto &cache=persistent?persistent_framebuffers:slot.framebuffers;
    auto cached=cache.find(fb_key);
    if(cached!=cache.end()){p.framebuffer=cached->second;++fb_hits;}
    else{VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=p.pass;fb.attachmentCount=views.size();fb.pAttachments=views.data();fb.width=p.width;fb.height=p.height;fb.layers=1;VK(vkCreateFramebuffer(cfg.device,&fb,nullptr,&p.framebuffer));cache.emplace(fb_key,p.framebuffer);++fb_creates;
        if(persistent)for(auto *im:p.images)im->fb_keys.push_back(fb_key);}
    if(plain_draw && persistent){last_pass.rt=state.rt;last_pass.pass=p;last_pass.valid=true;}else last_pass.valid=false;
    return true;
}
VkRect2D scissor(const Pass &p){VkRect2D r{};need(xbg_clear_rectangle(p.width,p.height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,&r)==0,"Invalid scissor extent");return r;}
int pass_prof_reserve(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd)return -1;
    // 开始时预留首尾查询，预算耗尽时整段跳过，不能留下只有开头的假计时。
    // Reserve both queries up front; skip the whole interval when the frame budget is exhausted.
    if(s.prof_used+2>pass_prof_query_limit || pass_prof_queries+2>pass_prof_query_limit){++s.prof_skipped;return -1;}
    Slot::PassRec r;r.q0=s.prof_used++;r.q1=s.prof_used++;r.draws0=r.draws1=uint32_t(pass_prof_draws);r.verts0=r.verts1=pass_prof_verts;pass_prof_queries+=2;
    s.prof_recs.push_back(std::move(r));int index=int(s.prof_recs.size())-1;
    vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,s.prof_pool,s.prof_recs[index].q0);return index;
}
void pass_prof_complete(VkCommandBuffer cmd,int index){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd || index<0 || size_t(index)>=s.prof_recs.size())return;
    auto &r=s.prof_recs[index];r.draws1=uint32_t(pass_prof_draws);r.verts1=pass_prof_verts;vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,s.prof_pool,r.q1);r.complete=true;
}
void pass_prof_end(VkCommandBuffer cmd,int line){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd)return;if(s.prof_open>=0 && size_t(s.prof_open)<s.prof_recs.size())s.prof_recs[size_t(s.prof_open)].end_line=line;pass_prof_complete(cmd,s.prof_open);s.prof_open=-1;}
void pass_prof_depth_idle(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd || s.prof_open<0 || size_t(s.prof_open)>=s.prof_recs.size())return;s.prof_recs[size_t(s.prof_open)].dz=true;}
void pass_prof_begin(const Pass &p,VkCommandBuffer cmd){Slot &s=slots[slot_index];s.prof_open=pass_prof_reserve(cmd);if(s.prof_open<0)return;
    auto &r=s.prof_recs[s.prof_open];r.w=p.width;r.h=p.height;r.att=uint32_t(p.images.size());r.fmt=p.images.empty()?0u:uint32_t(p.images[0]->fmt);
}
void pass_prof_draw(VkCommandBuffer cmd){Slot &s=slots[slot_index];if(!s.prof || cmd!=s.cmd || s.prof_open<0)return;
    std::string keys;for(unsigned st=0;st<5;++st)if(state.shader[st]){if(!keys.empty())keys+=';';keys+=std::to_string(st)+":"+state.shader[st]->key;}
    auto &r=s.prof_recs[s.prof_open];if(r.first.empty())r.first=keys;else if(r.last!=keys)r.mixed=true;r.last=std::move(keys);
}
int pass_prof_compute_begin(VkCommandBuffer cmd,const p_dispatch &p){int index=pass_prof_reserve(cmd);if(index<0)return index;
    auto &r=slots[slot_index].prof_recs[index];r.compute=true;r.first=state.shader[5]->key;r.last=r.first;r.x=uint32_t(p.x);r.y=uint32_t(p.y);r.z=uint32_t(p.z);return index;
}
// [DOOM] LRZ touch (nx2android lrz_touch, MIT; DM_GFX_LRZ_TOUCH=1): when a pass switches to another depth image, write one texel of
// the previous depth image back (copied out and in, value unchanged). Adreno otherwise kept applying the previous depth buffer's
// low-resolution Z in later passes on other depth buffers and rejected whole triangles (XC3 clouds; +0.6-0.8 ms GPU there).
int lrz_touch_on=-1;uint64_t lrz_prev_serial=0,lrz_touches=0;
void lrz_touch_before(const Pass &p,VkCommandBuffer cmd){
    if(lrz_touch_on<0){const char *e=getenv("DM_GFX_LRZ_TOUCH");lrz_touch_on=e?atoi(e)!=0:0;}
    if(!lrz_touch_on)return;
    Image *dim=nullptr;for(auto *im:p.images)if(im->aspects&VK_IMAGE_ASPECT_DEPTH_BIT)dim=im;
    if(!dim)return;
    if(lrz_prev_serial && lrz_prev_serial!=dim->source.serial){auto it=images.find(lrz_prev_serial);
        if(it!=images.end()){Image &pi=*it->second;
            if(pi.layout==VK_IMAGE_LAYOUT_GENERAL && pi.samples==VK_SAMPLE_COUNT_1_BIT){Buffer b=readback_buffer(64);
                VkBufferImageCopy c{};c.bufferOffset=b.offset;c.imageSubresource={VK_IMAGE_ASPECT_DEPTH_BIT,0,0,1};c.imageExtent={1,1,1};
                full_barrier(cmd);vkCmdCopyImageToBuffer(cmd,pi.image,VK_IMAGE_LAYOUT_GENERAL,b.buffer,1,&c);full_barrier(cmd);
                vkCmdCopyBufferToImage(cmd,b.buffer,pi.image,VK_IMAGE_LAYOUT_GENERAL,1,&c);full_barrier(cmd);++lrz_touches;}}}
    lrz_prev_serial=dim->source.serial;
}
void begin_pass(Pass &p,Commands &c){flk::on_pass(p.width,p.height);if(flk::barrier>0 && storage_unbarriered){full_barrier(c.command);++flk::flushes;}lrz_touch_before(p,c.command);pass_prof_begin(p,c.command);VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=p.pass;b.framebuffer=p.framebuffer;b.renderArea.extent={p.width,p.height};vkCmdBeginRenderPass(c.command,&b,VK_SUBPASS_CONTENTS_INLINE);}
// [ETERNAL gpu-ports, from DOOM 2016 r3] DM_GFX_LAZY_CLEAR. lazy_clear_open records the pass instead of beginning it; the clears of the whole framebuffer that
// follow collect in lzc (later ones of the same aspect replace earlier ones, as they would overwrite them). The next draw in that pass (draw() matched open_pass, so
// nothing read or wrote the attachments in between: every other use ends the open pass) begins it through a twin render pass with loadOp / stencilLoadOp CLEAR on
// exactly those aspects and the same clear values; the twin differs only in load ops, so it is compatible with the framebuffer and the pipelines. Turnip then keeps
// LRZ valid and the clear-only pass is gone. Anything that ends the open pass first (prepare_read of an attachment, copies, dispatches, submits, present, another
// target) gets lazy_clear_flush: begin + vkCmdClearAttachments, exactly the former recording.
bool lazy_clear_known(const Pass &p){return p.definition && p.definition->valid && lazy_info.count(p.pass) && p.images.size()<=9;}
void lazy_clear_open(const Pass &p){lzc.pass=p;lzc.clears.clear();lzc.colors=0;for(int i=0;i<8;i++)lzc.slot_att[i]=255;for(int i=0;i<state.rt.n && i<8;i++)if(state.rt.color[i])lzc.slot_att[i]=uint8_t(lzc.colors++);lzc.depth=state.rt.depth!=nullptr;lazy_pending=true;}
void lazy_clear_add(const VkClearAttachment &a){
    for(auto &x:lzc.clears){const bool same=(x.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT)?(a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT) && x.colorAttachment==a.colorAttachment:!(a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT);
        if(!same)continue;
        if(a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT){x.clearValue=a.clearValue;++gp_lazy_appended;return;}
        if(a.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT)x.clearValue.depthStencil.depth=a.clearValue.depthStencil.depth;
        if(a.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT)x.clearValue.depthStencil.stencil=a.clearValue.depthStencil.stencil;
        x.aspectMask|=a.aspectMask;++gp_lazy_appended;return;}
    lzc.clears.push_back(a);if(lzc.clears.size()>1)++gp_lazy_appended;}
void lazy_clear_flush(){   // the former recording: begin the pass with its load ops, then the clears
    lazy_pending=false;VkCommandBuffer cmd=open_pass.cmd;
    flk::on_pass(lzc.pass.width,lzc.pass.height);if(flk::barrier>0 && storage_unbarriered){full_barrier(cmd);++flk::flushes;}lrz_touch_before(lzc.pass,cmd);pass_prof_begin(lzc.pass,cmd);VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=lzc.pass.pass;b.framebuffer=lzc.pass.framebuffer;b.renderArea.extent={lzc.pass.width,lzc.pass.height};vkCmdBeginRenderPass(cmd,&b,VK_SUBPASS_CONTENTS_INLINE);
    VkClearRect r{{{0,0},{lzc.pass.width,lzc.pass.height}},0,1};if(r.rect.extent.width && r.rect.extent.height)for(auto &a:lzc.clears){vkCmdClearAttachments(cmd,1,&a,1,&r);++gp_clear_att;}
    ++gp_lazy_flushed;}
VkRenderPass lazy_twin(VkRenderPass base,uint32_t mask){
    auto tw=lazy_twins.find({base,mask});if(tw!=lazy_twins.end())return tw->second;
    auto in=lazy_info.find(base);if(in==lazy_info.end())return VK_NULL_HANDLE;LazyInfo &li=in->second;
    std::vector<VkAttachmentDescription> desc=li.desc;for(size_t k=0;k<desc.size();k++){if(mask&(1u<<(2*k)))desc[k].loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;if(mask&(2u<<(2*k)))desc[k].stencilLoadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;}
    VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=uint32_t(li.colors.size());sub.pColorAttachments=li.colors.data();sub.pDepthStencilAttachment=li.depth.attachment!=VK_ATTACHMENT_UNUSED?&li.depth:nullptr;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=uint32_t(desc.size());rp.pAttachments=desc.data();rp.subpassCount=1;rp.pSubpasses=&sub;rp.dependencyCount=2;rp.pDependencies=li.dep;
    VkRenderPass twin{};if(vkCreateRenderPass(cfg.device,&rp,nullptr,&twin)!=VK_SUCCESS)twin=VK_NULL_HANDLE;
    lazy_twins.emplace(std::make_pair(base,mask),twin);return twin;}
// Draw in the pending pass: begin it with the clears as load ops (fallback: the former recording, the pass stays open).
void lazy_clear_begin(Pass &p,VkCommandBuffer cmd){
    uint32_t mask=0;VkClearValue values[9]{};const uint32_t n=uint32_t(lzc.pass.images.size());bool ok=n<=9;
    for(auto &a:lzc.clears){uint32_t k=lzc.colors;   // attachment index: color slots in order, then depth (create_pass)
        if(a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT)k=a.colorAttachment<8?lzc.slot_att[a.colorAttachment]:255u;
        else if(!lzc.depth)ok=false;
        if(k>=n){ok=false;break;}
        if(a.aspectMask&(VK_IMAGE_ASPECT_COLOR_BIT|VK_IMAGE_ASPECT_DEPTH_BIT))mask|=1u<<(2*k);if(a.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT)mask|=2u<<(2*k);
        if(a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT)values[k].color=a.clearValue.color;
        else{if(a.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT)values[k].depthStencil.depth=a.clearValue.depthStencil.depth;if(a.aspectMask&VK_IMAGE_ASPECT_STENCIL_BIT)values[k].depthStencil.stencil=a.clearValue.depthStencil.stencil;}}
    VkRenderPass twin=ok?lazy_twin(lzc.pass.pass,mask):VK_NULL_HANDLE;
    if(!twin){lazy_clear_flush();return;}
    lazy_pending=false;flk::on_pass(p.width,p.height);if(flk::barrier>0 && storage_unbarriered){full_barrier(cmd);++flk::flushes;}lrz_touch_before(p,cmd);pass_prof_begin(p,cmd);VkRenderPassBeginInfo b{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};b.renderPass=twin;b.framebuffer=p.framebuffer;b.renderArea.extent={p.width,p.height};b.clearValueCount=n;b.pClearValues=values;
    vkCmdBeginRenderPass(cmd,&b,VK_SUBPASS_CONTENTS_INLINE);++gp_lazy_folded;}
// [ETERNAL] DM_GFX_HOLES_FIX (bit mask, default 0 = off; level holes, walls / floor missing from the shading passes): bit 1 = the
// polygon-offset enable of NVN is a per-primitive-class mask (POINT 1 / LINE 2 / FILL 4); the translation turned depth bias on for
// any non-zero mask, also when only the point / line bit was set and the draw fills triangles. With the bit set the bias is enabled
// only when the bit of the draw's own polygon mode is set (the way the hardware / GL do), so a pre-pass pipeline and the EQUAL
// shading pipelines of the same geometry cannot differ by a stray bias that the GS-less pre-pass then shows as holes.
inline int holes_fix(){static const int v=[]{const char *e=getenv("DM_GFX_HOLES_FIX");const int x=e?int(strtol(e,nullptr,0)):0;xbg_logf("NVN DM_GFX_HOLES_FIX=%#x (bit 1 0x1: depth bias enable follows the polygon mode's own offset bit; 0x2: A2C off on 1-sample passes; 0x4: GS-bypass replay keeps instances / base instance; 0x8: GS-bypass keeps every list of a slot per depth image; 0x10: EQUAL -> GEQUAL + DM_GFX_EQUAL_BIAS units)",x);return x;}();return v;}
inline bool bias_effective(){const uint32_t e=state.poly.offset_en;if(!(holes_fix()&1))return e!=0;return (e&(state.poly.mode==2?4u:state.poly.mode==1?2u:1u))!=0;}
// [ETERNAL fix2/holes] Bits 2..5 of DM_GFX_HOLES_FIX (default 0). 0x2: alpha-to-coverage is ignored on single-sample passes (Maxwell does nothing with A2C without multisampling; Vulkan applies it with 1 sample, so a shading draw whose PS alpha is 0 / arbitrary data loses coverage while the pre-pass wrote the depth). 0x4: the GS-bypass replay draws with the pre-pass draw's instance count and base instance (it forced 1 / 0). 0x8: the GS-bypass keeps every distinct list written to one record slot in the frame and replays those recorded on the consumer's depth image (only the last draw's list survived). 0x10: EQUAL -> GREATER_OR_EQUAL plus DM_GFX_EQUAL_BIAS (default 4) depth-bias units toward the camera: a shading position a few ulps farther than the pre-pass still passes (DM_GFX_EQUAL_RELAX=1 alone passes only the nearer / equal ones).
inline int equal_bias_units(){static const int v=[]{const char *e=getenv("DM_GFX_EQUAL_BIAS");const int x=e?atoi(e):4;if(holes_fix()&0x10)xbg_logf("NVN DM_GFX_EQUAL_BIAS=%d depth-bias units (DM_GFX_HOLES_FIX 0x10)",x);return x;}();return v;}
// [ETERNAL fix2/holes] DM_GFX_HOLES_DIAG (default 0; 1 = count, 2 = also log): every EQUAL-test draw is compared with the depth-only draws of the same frame on the same depth image (polygon mode, cull, front face, bias, clamp, discard, depth bounds, viewport, scissor). A shading draw whose state equals no depth-only draw is counted per differing field (NVN PERF holes eq_nomatch[..]) and logged with the closest pre-pass state. Observation only.
struct HolesSig{uint32_t mode,cull,front,bias_en,clamp,discard,bounds;float bias[3],vp[6];int32_t sc[4];uint32_t dlo,dhi;};
inline void holes_diag_note(uint32_t active_colors){
    static const int on=[]{const char *e=getenv("DM_GFX_HOLES_DIAG");const int x=e?atoi(e):0;xbg_logf("NVN DM_GFX_HOLES_DIAG=%d (1: count EQUAL draws whose raster / viewport / scissor state matches no depth-only draw of the frame on the same depth image, NVN PERF holes; 2: also log them)",x);return x;}();
    if(!on || !state.rt.depth || !state.ds.dt)return;
    const bool pre=state.ds.dw && !active_colors,eq=state.ds.df==3;   // NVN depth function 3 = EQUAL
    if(!pre && !eq)return;
    HolesSig g{};g.mode=state.poly.mode;g.cull=state.poly.cull;g.front=state.poly.front;g.bias_en=bias_effective();g.clamp=state.depth_clamp;g.discard=state.rast_discard;g.bounds=state.bounds.enable;memcpy(g.bias,state.bias,sizeof g.bias);
    g.vp[0]=state.viewport.x;g.vp[1]=state.viewport.y;g.vp[2]=state.viewport.width;g.vp[3]=state.viewport.height;g.vp[4]=state.viewport.minDepth;g.vp[5]=state.viewport.maxDepth;g.sc[0]=state.scissor.offset.x;g.sc[1]=state.scissor.offset.y;g.sc[2]=int32_t(state.scissor.extent.width);g.sc[3]=int32_t(state.scissor.extent.height);
    const uint64_t ds=state.rt.depth->serial;g.dlo=uint32_t(ds);g.dhi=uint32_t(ds>>32);
    static std::vector<HolesSig> sigs;static uint64_t frame=UINT64_MAX;static unsigned logged=0;const uint64_t fr=stats.presents.load();if(fr!=frame){frame=fr;sigs.clear();}
    if(pre){++holes_dx::pre;for(const auto &s:sigs)if(!memcmp(&s,&g,sizeof g))return;if(sigs.size()<96)sigs.push_back(g);return;}
    ++holes_dx::eq;const HolesSig *best=nullptr;unsigned bestmask=0,bestn=99;
    for(const auto &s:sigs){if(s.dlo!=g.dlo || s.dhi!=g.dhi)continue;
        unsigned m=0;if(s.mode!=g.mode)m|=1;if(s.cull!=g.cull)m|=2;if(s.front!=g.front)m|=4;if(s.bias_en!=g.bias_en || memcmp(s.bias,g.bias,sizeof g.bias))m|=8;if(s.clamp!=g.clamp)m|=16;if(s.discard!=g.discard)m|=32;if(s.bounds!=g.bounds)m|=64;if(memcmp(s.vp,g.vp,sizeof g.vp))m|=128;if(memcmp(s.sc,g.sc,sizeof g.sc))m|=256;
        if(!m)return;const unsigned n=unsigned(__builtin_popcount(m));if(n<bestn){bestn=n;bestmask=m;best=&s;}}
    if(!best){++holes_dx::eq_nomatch;++holes_dx::nomatch_field[9];return;}   // no depth-only draw on this depth image in this frame
    ++holes_dx::eq_nomatch;for(unsigned i=0;i<9;i++)if(bestmask&(1u<<i))++holes_dx::nomatch_field[i];
    if(on>=2 && logged<24){++logged;xbg_logf("NVN holes diag: EQUAL draw vs=%.8s ps=%.8s matches no depth-only draw of the frame (fields %#x: 1 mode 2 cull 4 front 8 bias 16 clamp 32 discard 64 bounds 128 viewport 256 scissor); this: mode=%u cull=%u front=%u bias=%u/%g,%g,%g clamp=%u discard=%u bounds=%u vp=%g,%g,%g,%g,%g..%g sc=%d,%d,%d,%d; closest pre-pass: mode=%u cull=%u front=%u bias=%u/%g,%g,%g clamp=%u discard=%u bounds=%u vp=%g,%g,%g,%g,%g..%g sc=%d,%d,%d,%d",
        state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-",bestmask,
        g.mode,g.cull,g.front,g.bias_en,g.bias[0],g.bias[1],g.bias[2],g.clamp,g.discard,g.bounds,g.vp[0],g.vp[1],g.vp[2],g.vp[3],g.vp[4],g.vp[5],g.sc[0],g.sc[1],g.sc[2],g.sc[3],
        best->mode,best->cull,best->front,best->bias_en,best->bias[0],best->bias[1],best->bias[2],best->clamp,best->discard,best->bounds,best->vp[0],best->vp[1],best->vp[2],best->vp[3],best->vp[4],best->vp[5],best->sc[0],best->sc[1],best->sc[2],best->sc[3]);}
}
// [ETERNAL] The raster / depth / stencil state of a draw on one line, for the capture (DRAW / PASS lines) and the pstat "what": one
// capture then shows what differs between the depth pre-pass draws and the forward (EQUAL) draws. Keys are short, no spaces inside values.
std::string raster_diag(){char b[960];const ds_st &d=state.ds;const tex_t *dp=state.rt.depth;
    snprintf(b,sizeof b,"polyMode=%u offsetEn=%#x biasEn=%u bias=%g/%g/%g depthClamp=%u clampEff=%u depthBounds=%u[%g,%g] zRange=%g,%g discard=%u depthFmt=%#x depth=%llu dtest=%u dwrite=%u dfunc=%u cull=%u front=%u a2c=%u cmask=%#x blend=%#x nrt=%d "
        "sten=%u sref=%u/%u scmask=%#x/%#x swmask=%#x/%#x sfunc=%u/%u sfail=%u/%u szfail=%u/%u szpass=%u/%u",
        unsigned(state.poly.mode),unsigned(state.poly.offset_en),unsigned(bias_effective()),state.bias[0],state.bias[1],state.bias[2],unsigned(state.depth_clamp),unsigned(state.depth_clamp && cfg.enabled_core.depthClamp),
        unsigned(state.bounds.enable),double(state.bounds.minimum),double(state.bounds.maximum),double(state.viewport.minDepth),double(state.viewport.maxDepth),unsigned(state.rast_discard),dp?unsigned(dp->d.format):0u,dp?(unsigned long long)dp->serial:0ull,
        unsigned(d.dt),unsigned(d.dw),unsigned(d.df),unsigned(state.poly.cull),unsigned(state.poly.front),unsigned(state.ms.a2c),state.mask.mask,unsigned(state.color.blend_en),state.rt.n,
        unsigned(d.st),state.stencil_ref[0],state.stencil_ref[1],state.stencil_compare[0],state.stencil_compare[1],state.stencil_write[0],state.stencil_write[1],unsigned(d.sf_f),unsigned(d.sf_b),unsigned(d.fail_f),unsigned(d.fail_b),unsigned(d.zfail_f),unsigned(d.zfail_b),unsigned(d.zpass_f),unsigned(d.zpass_b));
    return b;}
// Short form of raster_diag() without spaces, appended to the pstat "what" (one token: the report scripts split on spaces).
std::string raster_brief(){char b[256];const ds_st &d=state.ds;const tex_t *dp=state.rt.depth;
    snprintf(b,sizeof b,"rs{po=%u/%u/%g,%g,%g;dc=%u;db=%u;zr=%g-%g;dis=%u;df=%#x;dt=%u%u%u;st=%u;cu=%u%u;a2c=%u}",unsigned(state.poly.offset_en),unsigned(bias_effective()),state.bias[0],state.bias[1],state.bias[2],unsigned(state.depth_clamp),unsigned(state.bounds.enable),
        double(state.viewport.minDepth),double(state.viewport.maxDepth),unsigned(state.rast_discard),dp?unsigned(dp->d.format):0u,unsigned(d.dt),unsigned(d.dw),unsigned(d.df),unsigned(d.st),unsigned(state.poly.cull),unsigned(state.poly.front),unsigned(state.ms.a2c));
    return b;}
// [ETERNAL] vertex input numeric class (shader: 0 float, 1 sint, 2 uint, from the SPIR-V input types) against the bound attribute
// format (float / unorm / snorm / scaled -> 0, SINT -> 1, UINT -> 2). A mismatch is undefined in Vulkan (Adreno reads the raw bits
// as the other class: garbage positions, i.e. stray / missing triangles). Logged once per (vs key, location); nothing is changed.
inline int vk_attr_class(VkFormat f){switch(f){
    case VK_FORMAT_R8_UINT:case VK_FORMAT_R8G8_UINT:case VK_FORMAT_R8G8B8_UINT:case VK_FORMAT_R8G8B8A8_UINT:case VK_FORMAT_R16_UINT:case VK_FORMAT_R16G16_UINT:case VK_FORMAT_R16G16B16_UINT:case VK_FORMAT_R16G16B16A16_UINT:
    case VK_FORMAT_R32_UINT:case VK_FORMAT_R32G32_UINT:case VK_FORMAT_R32G32B32_UINT:case VK_FORMAT_R32G32B32A32_UINT:case VK_FORMAT_A2B10G10R10_UINT_PACK32:case VK_FORMAT_A2R10G10B10_UINT_PACK32:return 2;
    case VK_FORMAT_R8_SINT:case VK_FORMAT_R8G8_SINT:case VK_FORMAT_R8G8B8_SINT:case VK_FORMAT_R8G8B8A8_SINT:case VK_FORMAT_R16_SINT:case VK_FORMAT_R16G16_SINT:case VK_FORMAT_R16G16B16_SINT:case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R32_SINT:case VK_FORMAT_R32G32_SINT:case VK_FORMAT_R32G32B32_SINT:case VK_FORMAT_R32G32B32A32_SINT:case VK_FORMAT_A2B10G10R10_SINT_PACK32:case VK_FORMAT_A2R10G10B10_SINT_PACK32:return 1;
    default:return 0;}}
void attr_class_mismatch(const Shader &vs,uint32_t loc,uint32_t shader_class,unsigned nvn_fmt,VkFormat f,int format_class){
    static std::unordered_set<std::string> seen;static const char *const names[3]={"float","sint","uint"};
    if(!seen.insert(vs.key+":"+std::to_string(loc)).second)return;
    xbg_logf("NVN vertex input class mismatch: vs=%s location=%u shader=%s attribute=%s (nvn format %u, vk %u): undefined in Vulkan, the bits are read as the other class (%zu pairs so far)",vs.key.c_str(),loc,names[shader_class%3],names[format_class%3],nvn_fmt,unsigned(f),seen.size());}
void capture_pass(Pass &pass,const char *phase="post-draw"){
    if(!capture.active)return;
    capture_log("PASS width=%u height=%u samples=%u viewport=%g,%g,%g,%g scissor=%d,%d,%u,%u mask=%#x blendEnable=%#x cull=%u front=%u depthTest=%u depthWrite=%u depthFunc=%u stencil=%u %s",pass.width,pass.height,unsigned(pass.samples),state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,state.mask.mask,state.color.blend_en,state.poly.cull,state.poly.front,unsigned(state.ds.dt),unsigned(state.ds.dw),unsigned(state.ds.df),unsigned(state.ds.st),raster_diag().c_str());
    if(state.ds.st)capture_log("STENCIL front func=%u fail=%u zfail=%u zpass=%u ref=%u cmask=%#x wmask=%#x back func=%u fail=%u zfail=%u zpass=%u ref=%u cmask=%#x wmask=%#x cull=%u frontFace=%u",unsigned(state.ds.sf_f),unsigned(state.ds.fail_f),unsigned(state.ds.zfail_f),unsigned(state.ds.zpass_f),state.stencil_ref[0],state.stencil_compare[0],state.stencil_write[0],unsigned(state.ds.sf_b),unsigned(state.ds.fail_b),unsigned(state.ds.zfail_b),unsigned(state.ds.zpass_b),state.stencil_ref[1],state.stencil_compare[1],state.stencil_write[1],unsigned(state.poly.cull),unsigned(state.poly.front));
    {const blend_st &b0=state.blend[0];capture_log("BLEND rt0 en=%u src_rgb=%u dst_rgb=%u src_a=%u dst_a=%u eq_rgb=%u eq_a=%u mask0=%#x color=%g,%g,%g,%g alpha_func=%u",unsigned(state.color.blend_en&1),unsigned(b0.src_rgb),unsigned(b0.dst_rgb),unsigned(b0.src_a),unsigned(b0.dst_a),unsigned(b0.eq_rgb),unsigned(b0.eq_a),unsigned(state.mask.mask&15),state.blend_color[0],state.blend_color[1],state.blend_color[2],state.blend_color[3],unsigned(state.color.alpha_func));}
    for(int index=0;index<9;index++){
        const tex_t *t=index==8?state.rt.depth:index<state.rt.n?state.rt.color[index]:nullptr;if(!t)continue;
        auto found=images.find(t->serial);if(found==images.end())continue;auto owner=found->second;Image &im=*owner; // keep through readback retirement
        if(std::find(pass.images.begin(),pass.images.end(),&im)==pass.images.end())continue;
        bool has_view=index==8?state.rt.has_dview:state.rt.has_cview[index];view_t v=has_view?(index==8?state.rt.dview:state.rt.cview[index]):view_t{};
        if(!v.set_levels)v.base_level=0;if(!v.set_layers)v.min_layer=0;v.set_levels=v.set_layers=1;v.nlevels=v.nlayers=1;
        char label[40];snprintf(label,sizeof(label),"rt%d-output",index==8?-1:index);capture_image(im,&v,label,phase);
    }
}
VkPrimitiveTopology topology(int prim){switch(prim){case 0:return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;case 1:return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;case 3:return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;case 4:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;case 5:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;case 6:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;case 10:return VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY;case 11:return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY;case 12:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY;case 13:return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;case 14:return VK_PRIMITIVE_TOPOLOGY_PATCH_LIST;default:xbg_fatalf("Unsupported draw primitive %d",prim);}}
VkStencilOpState stencil(bool back){VkStencilOpState s{};s.failOp=VkStencilOp((back?state.ds.fail_b:state.ds.fail_f)-1);s.passOp=VkStencilOp((back?state.ds.zpass_b:state.ds.zpass_f)-1);s.depthFailOp=VkStencilOp((back?state.ds.zfail_b:state.ds.zfail_f)-1);s.compareOp=VkCompareOp((back?state.ds.sf_b:state.ds.sf_f)-1);s.compareMask=state.stencil_compare[back];s.writeMask=state.stencil_write[back];s.reference=state.stencil_ref[back];return s;}
// Redundant-bind filter for the draw path (~1800 draws/frame re-bound identical pipeline / set / viewport / scissor /
// vertex buffers). Valid only within one command buffer recording; any other bind site (clear pipeline) and every
// command-buffer begin reset it. files/gfx-no-bindcache disables.
struct BindCache{VkCommandBuffer cmd=VK_NULL_HANDLE;VkPipeline pipe=VK_NULL_HANDLE;VkPipelineLayout layout=VK_NULL_HANDLE;VkDescriptorSet set=VK_NULL_HANDLE;
    uint32_t noff=UINT32_MAX,off[32]{};bool has_vp=false,has_sc=false;VkViewport vp{};VkRect2D sc{};VkBuffer vb[16]{};VkDeviceSize vbo[16]{};
    VkBuffer ib=VK_NULL_HANDLE;VkDeviceSize ibo=0;VkIndexType it=VK_INDEX_TYPE_MAX_ENUM;};
BindCache bind_cache;bool bind_cache_enabled=true;uint64_t binds_skipped=0;
// Descriptor-set binds per frame (NVN PERF binds): how many, their dynamic offsets, and how many rebind the same set with new
// offsets only.
uint64_t set_binds=0,set_bind_offsets=0,set_binds_offsets_only=0;
// Offset-only rebinds (NVN PERF binds ... changed): how many dynamic offsets differ from the bound ones, and how often each
// offset position does. A push-constant path for a uniform block that changes on every draw would need them few and fixed.
uint64_t offset_changes[10]={},offset_changed_at[32]={};
void bind_cache_reset(){bind_cache=BindCache{};}
// 顶点数量与全 viewport/scissor 不能证明几何覆盖所有像素（局部三角形也满足）。所以只在几何上证明了的时候才不读旧内容：
// 与 Metal 侧（nvn_mtl.m 的 first_draw_covers）同一套条件与同一个纯函数 nvn_cover.h（单测 t_cover.c），位置从这次绘制
// 实际交给 GPU 的顶点 / 索引快照里读。不成立就照旧 LOAD。
// Vertex count and full viewport/scissor do not prove full pixel coverage: a partial triangle qualifies. So the old contents
// are skipped only when the geometry proves it: the conditions of the Metal side (nvn_mtl.m's first_draw_covers) and the same
// pure function nvn_cover.h (unit test t_cover.c), with the positions read from the vertex and index snapshots this draw
// hands to the GPU. Otherwise LOAD as before. Explicit clears keep their separate clear semantics.
// The first draw of a pass covers every pixel of each color attachment, writing it without blending: the vertex position
// is one input as it is (XbgRasterFacts), the fragment shader declares every attachment's output, never discards and does
// not write SampleMask, no depth (except ALWAYS), stencil or depth-bounds test, fill mode, single sample, 2D targets, and
// nvn_cover holds for the viewport, scissor, culling (the NVN cull and front face, as the Metal side passes them) and
// vertices. Should its winding reading ever differ from the GPU's, the visible triangle reads as culled and the pass simply
// loads. noload_why counts the first failing check:
// 0 shaders, 1 attachment state, 2 depth/stencil, 3 raster state (also: covered but culled), 4 primitive/count,
// 5 position format/stream, 6 vertex/index read, 7 geometry.
// [DOOM] DM_GFX_TAA_FIX (bit mask, default 2 since the owner's play test of 28.10: no indoor fog haze, decals no longer
// flicker with the view, no dropped triangles, better reflections; read once, fixed for the run; work/research/taa_fix.md):
//  1 = TAA probe. At the fragment TAA resolve (taa_vsps, ps 615e5352a9db7427, once a frame) log its five inputs (slot 0
//      depth, 1 object velocity, 2 current colour, 3 pre-transparency colour for transparency_k, 4 history), their images
//      and samplers, the targets, and the uniforms that define the reprojection; count frames whose history input is not
//      the previous frame's TAA output (a broken history chain never converges).
//  2 = NVN lower-left window origin. DOOM sets the depth mode but never calls nvnDeviceSetWindowOriginMode, so it runs
//      with NVN's default LOWER_LEFT (GL) origin: texel row 0 holds NDC y = -1, and its Switch-only shaders depend on that
//      (GS occlusion culling: Hi-Z texel = (ndc * 0.5 + 0.5) * 720; motion vectors and TAA reprojection:
//      tc = ndc * 0.5 + 0.5 against texel rows; the cluster grid and shadow atlas the CPU fills in GL terms). The viewport
//      xbg_nvn_viewport builds is D2R's UPPER_LEFT mapping (NDC +1 -> row 0), so all of those read vertically mirrored
//      texels. Mode 2 uses a positive-height viewport (NDC -1 -> row y, rows then match the Switch's), swaps the front face
//      (Vulkan's polygon area has the opposite sign of GL's for the same window coordinates; the mirrored viewport
//      cancelled that) and presents the window texture blitted upside down, as the Switch displays a lower-left window.
//      Off while the HarmonyOS UI shift is registered (its scissor / viewport offsets assume the mirrored rows).
extern "C" int dm_nvn_window_origin __attribute__((weak));   // hle_nvn.c: the origin the game chose (1 = UPPER_LEFT)
namespace taafix {
int mode_v=-1;
int mode(){if(mode_v<0){const char *e=getenv("DM_GFX_TAA_FIX");mode_v=e?int(strtol(e,nullptr,0)):2;
    // [DOOM] DM_GFX_FOG_FIX=1 is an alias for bit 2: the global fog (globalfog ps 59d472473469f858: windowpostoglobal * (tc,
    // ndcZ)), the light/decal/probe cluster lookup (tc.y * 8 rows) and every fragcoord/row -> NDC reconstruction share this
    // one cause, so they are A/B'd by the same switch (work/research/fog_fix.md).
    if(const char *f=getenv("DM_GFX_FOG_FIX");f && strtol(f,nullptr,0)!=0)mode_v|=2;
    xbg_logf("NVN TAA fix mask=%#x (DM_GFX_TAA_FIX: 1 probe, 2 NVN lower-left origin)%s; game window origin %s",mode_v,(mode_v&2) && g_ui_rect_fn?"; lower-left off: host UI shift registered":"",(&dm_nvn_window_origin && dm_nvn_window_origin==1)?"UPPER_LEFT (lower-left emulation off)":"LOWER_LEFT");}return mode_v;}
inline bool probe_on(){return (mode()&1)!=0;}
// [ETERNAL] Only for a game on NVN's LOWER_LEFT origin: Eternal sets UPPER_LEFT (nvnDeviceSetWindowOriginMode 1, same rows as
// Vulkan), where the emulation mirrored every render target's rows against what its shaders expect (TAA reprojection, fog,
// light clusters, Hi-Z, screen-space effects) while the flipped present hid it in the final image.
inline bool lower_left(){return (mode()&2)!=0 && !g_ui_rect_fn && !(&dm_nvn_window_origin && dm_nvn_window_origin==1);}
uint64_t last_out=0,last_frame=UINT64_MAX,frames=0,continuous=0,breaks=0,repeats=0;unsigned logged=0;
// Guest uniform block of the fragment stage (ub[1][0] = c3 = GLSL binding 0, ub[1][1] = c4 = binding 1), when it holds `bytes`.
const float *ubo(unsigned slot,size_t bytes){const NVNbufferRange &u=state.ub[1][slot];return u.address && u.size>=bytes?reinterpret_cast<const float*>(uintptr_t(u.address)):nullptr;}
void probe(){
    const Shader *ps=state.shader[4];if(!ps || ps->key!="615e5352a9db7427")return;
    const uint64_t frame=stats.presents.load();if(frame==last_frame)++repeats;last_frame=frame;++frames;
    const uint64_t out0=state.rt.n>0 && state.rt.color[0]?state.rt.color[0]->serial:0;
    const bool log=logged<6 || frame%600==0;
    static const char *const role[5]={"depth","objvel","current","opaque","history"};
    char line[2048];line[0]=0;int n=0;auto put=[&](const char *f,auto... a){if(n<int(sizeof line))n+=snprintf(line+n,sizeof line-n,f,a...);};
    uint64_t hist=0;
    for(const auto &b:ps->bindings){
        if(b.source!=XBG_SOURCE_TEXTURE || b.slot>=128)continue;
        const uint64_t handle=state.tex[1][b.slot];const int id=int(handle&0xfffff);const char *r=b.slot<5?role[b.slot]:"tex";
        const RegisteredTexture *rec=nullptr;
        if(id && state.texture_pool.pool){auto pool=textures.find(pool_key(&state.texture_pool));const auto &tab=pool==textures.end()?legacy_textures:pool->second;auto t=tab.find(id);if(t!=tab.end())rec=&t->second;}
        if(!rec){if(log)put(" %s=unresolved(id=%d)",r,id);continue;}
        const tex_t &t=rec->texture;if(b.slot==4)hist=t.serial;
        if(!log)continue;
        auto it=images.find(t.serial);const Image *im=it==images.end()?nullptr:it->second.get();
        samp_par sp{};const uint64_t sh=b.sampler_slot!=UINT32_MAX && b.sampler_slot<128?state.samp[1][b.sampler_slot]:handle;const int sid=int(sh>>20);
        if(sid && state.sampler_pool.pool){auto s=samplers.find(pool_key(&state.sampler_pool));const auto &tab=s==samplers.end()?legacy_samplers:s->second;auto f=tab.find(sid);if(f!=tab.end())sp=f->second;}
        put(" %s=s%llu:fmt%#x:%ux%u:L%u:mip%u:vk%u:w%llu:gpu%d:up%d:samp%d=min%u/mag%u/wrap%u,%u",r,(unsigned long long)t.serial,t.d.format,t.d.width,t.d.height,t.d.levels,
            rec->has_view && rec->view.set_levels?rec->view.base_level:0u,im?unsigned(im->fmt):0u,im?(unsigned long long)im->last_write:0ull,im?int(im->gpu_written):-1,im?int(im->uploaded):-1,sid,sp.minf,sp.magf,sp.ws,sp.wt);
    }
    if(last_out && hist){if(hist==last_out)++continuous;else ++breaks;}
    if(log){++logged;
        xbg_logf("NVN TAA probe frame=%llu out=%llu/%llu prev_out=%llu history_is_prev_out=%d depth_rt=%llu inputs:%s",(unsigned long long)frame,(unsigned long long)out0,
            (unsigned long long)(state.rt.n>1 && state.rt.color[1]?state.rt.color[1]->serial:0),(unsigned long long)last_out,int(hist && hist==last_out),(unsigned long long)(state.rt.depth?state.rt.depth->serial:0),line);
        if(const float *h=ubo(0,224))xbg_logf("NVN TAA probe ubo texsize=%g,%g,%g,%g renderpos2tex=%g,%g,%g,%g transparentsK=%g prevtexsize=%g,%g,%g,%g motionblur=%g,%g,%g,%g filter_center=%g",
            h[0],h[1],h[2],h[3],h[16],h[17],h[18],h[19],h[22],h[48],h[49],h[50],h[51],h[52],h[53],h[54],h[55],h[28]);
        if(const float *l=ubo(1,112)){
            // Row 0 of the targets is the top of the scene with the mirrored (UPPER_LEFT) viewport and the bottom with
            // mode 2. The shader takes tc.y = row * renderpos2tex.w + .y and the frustum ray mix(bl, tl, tc.y); DOOM is
            // +Z up, so the real top ray has the larger z. Rows and reconstruction agree when row 0's ray is that one.
            const float *h=ubo(0,224);const bool tl_top=l[6]>l[18];const float bias=h?h[17]:0;const bool row0_tl=bias>0.5f;
            const bool row0_top=!lower_left();
            xbg_logf("NVN TAA probe frustum tl=%g,%g,%g bl=%g,%g,%g tr=%g,%g,%g br=%g,%g,%g resscale=%g,%g,%g,%g projz=%g,%g,%g,%g -> rows_vs_reconstruction=%s",
                l[4],l[5],l[6],l[16],l[17],l[18],l[8],l[9],l[10],l[20],l[21],l[22],l[12],l[13],l[14],l[15],l[0],l[1],l[2],l[3],((row0_tl==tl_top)==row0_top)?"agree":"MIRRORED");}}
    if(frame%600==0 && frames>1)xbg_logf("NVN TAA probe summary frames=%llu history_continuous=%llu history_breaks=%llu repeated_in_frame=%llu",(unsigned long long)frames,(unsigned long long)continuous,(unsigned long long)breaks,(unsigned long long)repeats);
    last_out=out0;
}
// Present source for mode 2: the window texture blitted upside down into one of three images (the platform present may
// still read the previous one; the Commands barriers order the rest on the queue). Falls back to the texture itself.
struct Flip{VkImage image{};VkDeviceMemory memory{};uint32_t w=0,h=0;VkFormat fmt=VK_FORMAT_UNDEFINED;};Flip flips[3];unsigned flip_next=0;bool flip_failed=false;
VkImage flip(VkCommandBuffer cmd,Image &im){
    if(flip_failed || im.samples!=VK_SAMPLE_COUNT_1_BIT || im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT)return im.image;
    Flip &f=flips[flip_next++%3];
    struct Old{VkImage i;VkDeviceMemory m;~Old(){vkDestroyImage(cfg.device,i,nullptr);vkFreeMemory(cfg.device,m,nullptr);}};   // freed after this slot's fence
    if(f.image && (f.w!=im.width || f.h!=im.height || f.fmt!=im.fmt)){retire_object(std::make_shared<Old>(Old{f.image,f.memory}));f=Flip{};}
    if(!f.image){
        VkFormatProperties fp;vkGetPhysicalDeviceFormatProperties(cfg.physical,im.fmt,&fp);const VkFormatFeatureFlags need_f=VK_FORMAT_FEATURE_BLIT_SRC_BIT|VK_FORMAT_FEATURE_BLIT_DST_BIT;
        if((fp.optimalTilingFeatures&need_f)!=need_f){flip_failed=true;xbg_logf("NVN TAA fix: present flip off (format %u lacks blit features %#x)",unsigned(im.fmt),fp.optimalTilingFeatures);return im.image;}
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ci.imageType=VK_IMAGE_TYPE_2D;ci.format=im.fmt;ci.extent={im.width,im.height,1};ci.mipLevels=1;ci.arrayLayers=1;ci.samples=VK_SAMPLE_COUNT_1_BIT;
        ci.tiling=VK_IMAGE_TILING_OPTIMAL;ci.usage=VK_IMAGE_USAGE_TRANSFER_SRC_BIT|VK_IMAGE_USAGE_TRANSFER_DST_BIT|((fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)?VK_IMAGE_USAGE_SAMPLED_BIT:0);   // sampled: the RCAS present pass reads it
        ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;ci.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
        if(vkCreateImage(cfg.device,&ci,nullptr,&f.image)!=VK_SUCCESS){f=Flip{};flip_failed=true;return im.image;}
        VkMemoryRequirements r;vkGetImageMemoryRequirements(cfg.device,f.image,&r);VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=memory_type(r.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if(vkAllocateMemory(cfg.device,&ai,nullptr,&f.memory)!=VK_SUCCESS || vkBindImageMemory(cfg.device,f.image,f.memory,0)!=VK_SUCCESS){vkDestroyImage(cfg.device,f.image,nullptr);if(f.memory)vkFreeMemory(cfg.device,f.memory,nullptr);f=Flip{};flip_failed=true;return im.image;}
        f.w=im.width;f.h=im.height;f.fmt=im.fmt;xbg_logf("NVN TAA fix: present flip image %ux%u vk=%u",f.w,f.h,unsigned(f.fmt));}
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};b.srcQueueFamilyIndex=b.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;b.image=f.image;b.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    b.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.srcAccessMask=0;b.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&b);
    VkImageBlit blit{};blit.srcSubresource=blit.dstSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    blit.srcOffsets[0]={0,0,0};blit.srcOffsets[1]={int32_t(im.width),int32_t(im.height),1};blit.dstOffsets[0]={0,int32_t(im.height),0};blit.dstOffsets[1]={int32_t(im.width),0,1};
    vkCmdBlitImage(cmd,im.image,im.layout,f.image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,VK_FILTER_NEAREST);   // 1:1 rows, mirrored: nearest is exact
    b.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;b.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;b.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&b);
    return f.image;
}
}
uint64_t noload_why[8]={};
bool first_draw_covers(const Pass &p,int prim,int first,int count,const p_draw_idx *indexed,const std::vector<std::pair<uint32_t,Buffer*>> &vbufs,const Buffer *ib,VkIndexType itype){
    const Shader *vs=state.shader[0],*fs=state.shader[4];
    if(taafix::lower_left()){++noload_why[3];return false;}   // nvn_cover reads winding / rows in the mirrored (UPPER_LEFT) convention
    if(!vs || !fs || state.shader[1] || state.shader[2] || state.shader[3] || vs->raster.pos_input<0 || vs->raster.pos_input>=16 || fs->discards || fs->raster.sample_mask){++noload_why[0];return false;}
    for(int i=0;i<state.rt.n;i++)if(state.rt.color[i]){
        if(!(fs->raster.outputs>>i&1) || (state.color.blend_en>>i&1) || ((state.mask.mask>>(4*i))&15)!=15 || state.rt.color[i]->d.target==2){++noload_why[1];return false;}}
    if(state.rt.depth && ((state.ds.dt && state.ds.df!=8) || state.ds.st)){++noload_why[2];return false;}
    if(state.bounds.enable){++noload_why[2];return false;}
    if(state.ms.a2c || state.poly.mode!=2 || p.samples!=VK_SAMPLE_COUNT_1_BIT){++noload_why[3];return false;}
    if((prim!=NVN_COVER_TRIANGLES && prim!=NVN_COVER_TRIANGLE_STRIP) || count<3 || count>64){++noload_why[4];return false;}
    va_st a;memcpy(&a,&state.attrib[vs->raster.pos_input],4);
    const VkFormat f=a.fmt?format(a.fmt):VK_FORMAT_UNDEFINED;const int nc=f==VK_FORMAT_R32G32_SFLOAT?2:f==VK_FORMAT_R32G32B32_SFLOAT?3:f==VK_FORMAT_R32G32B32A32_SFLOAT?4:0;
    if(!nc || a.stream>=16 || !state.stream[a.stream].stride || state.stream[a.stream].divisor){++noload_why[5];return false;}
    const Buffer *vb=nullptr;for(auto &b:vbufs)if(b.first==a.stream)vb=b.second;
    if(!vb || !vb->mapped || (indexed && (!ib || !ib->mapped))){++noload_why[6];return false;}
    const uint64_t stride=state.stream[a.stream].stride;const size_t isz=itype==VK_INDEX_TYPE_UINT16?2:4;
    float P[64][4];
    for(int k=0;k<count;k++){
        int64_t vid;
        if(indexed){if(uint64_t(k+1)*isz>ib->size){++noload_why[6];return false;}const uint8_t *q=static_cast<const uint8_t*>(ib->mapped)+size_t(k)*isz;
            uint32_t x=0;if(isz==2){uint16_t h;memcpy(&h,q,2);x=h;}else memcpy(&x,q,4);vid=int64_t(x)+indexed->base_vertex;}
        else vid=int64_t(first)+k;
        if(vid<0){++noload_why[6];return false;}
        const uint64_t off=uint64_t(vid)*stride+a.offset;
        if(off+4u*unsigned(nc)>vb->size){++noload_why[6];return false;}
        float v[4]={0,0,0,1};memcpy(v,static_cast<const uint8_t*>(vb->mapped)+off,4*size_t(nc));
        if(vs->raster.pos_w1)v[3]=1;
        memcpy(P[k],v,sizeof v);
    }
    const VkRect2D sr=scissor(p);const int sc[4]={sr.offset.x,sr.offset.y,int(sr.extent.width),int(sr.extent.height)};
    const float vp[4]={state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height};
    // A failure that culling alone causes counts under raster state (3), the rest under geometry (7).
    if(!nvn_cover(P,count,prim,int(state.poly.cull),state.poly.front==1,1,vp,1,sc,long(p.width),long(p.height))){
        ++noload_why[state.poly.cull && nvn_cover(P,count,prim,NVN_COVER_CULL_NONE,1,1,vp,1,sc,long(p.width),long(p.height))?3:7];return false;}
    return true;
}
// gfx-async-pipelines: may this draw be skipped while its pipeline builds? Only when losing it for a few frames loses a
// translucent effect: every written color target blends with the destination (a destination factor other than ZERO, so
// a ONE / ZERO "blend" that overwrites is not one), no depth or stencil write, no storage buffer or image writes in any
// stage, no capture running, and no samples counted once the game has recorded a samples-passed report. D2R counts samples
// for every draw after its first counter reset but never reports them, so counting alone excluded every draw (fc46144).
bool async_skippable(const std::vector<VkPipelineColorBlendAttachmentState> &att,const VkPipelineDepthStencilStateCreateInfo &ds){
    if(!warm::async_on || (state.count_samples && samples_report_seen) || capture.active || ds.depthWriteEnable)return false;
    if(ds.stencilTestEnable && (ds.front.writeMask || ds.back.writeMask))return false;
    bool writes=false;for(auto &a:att)if(a.colorWriteMask){if(!a.blendEnable || a.dstColorBlendFactor==VK_BLEND_FACTOR_ZERO)return false;writes=true;}
    if(!writes)return false;
    for(unsigned i=0;i<5;i++)if(state.shader[i]){if(!state.shader[i]->storage_writes.empty())return false;for(auto &b:state.shader[i]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)return false;}
    return true;
}
// 盖满整个界面矩形的无贴图块（同 nvn_mtl.m ui_cover_all）：顶点 4 个 × 20 字节，投影后正好铺满界面矩形
// An untextured quad covering the whole UI rectangle (as nvn_mtl.m ui_cover_all): 4 vertices × 20 bytes that, after projection, exactly fill the UI rectangle
bool ui_cover_all(double hf){
    auto v=state.vb[0];auto u=state.ub[0][0];if(!v.address || v.size!=80 || !u.address || u.size<64)return false;
    float m[16],x0=9,y0=9,x1=-9,y1=-9;memcpy(m,reinterpret_cast<const void*>(u.address),64);
    for(int i=0;i<4;i++){float f[2];memcpy(f,reinterpret_cast<const uint8_t*>(v.address)+20*i,8);float nx=(m[0]*f[0]+m[4]*f[1]+m[12]+1)/2,ny=(m[1]*f[0]+m[5]*f[1]+m[13]+1)/2;
        x0=std::min(x0,nx);x1=std::max(x1,nx);y0=std::min(y0,ny);y1=std::max(y1,ny);}
    return x0<0.002f && x1>0.998f && y0<0.002f && std::fabs(y1-float(hf))<0.002f;
}
// [DOOM] GPU indirect: arguments (and the draw count) stay in GPU buffers, as NVN executes DrawElementsIndirect on Switch.
struct GpuIndirect{Buffer *args=nullptr,*count=nullptr,*index=nullptr;uint32_t max_count=1,stride=0;};
void draw_indexed_indirect_count(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkBuffer cb,VkDeviceSize co,uint32_t n,uint32_t stride);void draw_indirect_count(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkBuffer cb,VkDeviceSize co,uint32_t n,uint32_t stride);
// [perf3] DM_GFX_GS_PASSTHRU (default 0 until the on-device A/B, perf_round3.md): a draw whose geometry shader is the proven
// pass-through (Shader::gs_gate_slot) and whose switch word is off at replay time runs without the geometry stage. In the open
// Mars scenes that is ~400 depth pre-pass draws a frame (r_geometryCulling 0): no GS pass on the GPU, and without the GS's two
// written storage buffers the draw's descriptor set is memoized (setcache why=dm ~410/frame -> 0; ~18 us CPU each). The word
// is read from guest memory as uniform_snapshot would (UpdateUniformBuffer already applied in replay order); a pending GPU
// result over it keeps the GS. With culling on (word == 1) nothing changes. Counters: NVN PERF gs_passthru.
int gs_passthru_on=-1;uint64_t gs_passthru_skipped=0,gs_passthru_kept=0;
// [ETERNAL gpu-sync] NVN conditional rendering (SetRenderEnable / SetRenderEnableConditional, recorded as OP_X_RENDER_COND). Until now every draw the
// game fenced off with a render-enable condition was made. DM_GFX_COND_RENDER (read once): 0 (default) only counts the draws that fall inside a
// condition (NVN PERF condrender); 1 = VK_EXT_conditional_rendering around those draws, predicate in a small host-visible buffer (needs the
// extension: vulkan_present.cpp enables it only for this value, else logged and ignored); 2 = the host skips the draws (also saves their CPU cost).
// SetRenderEnable(false) is applied by both 1 and 2. Predicate of RENDER_IF_EQUAL / RENDER_IF_NOT_EQUAL: NVN compares the two counter reports 16 bytes
// apart at the address (a ReportCounter before and one after the occlusion test: equal = no sample passed) -- assumed from the Maxwell render-enable modes,
// not yet checked on a device: the first evaluations are logged with their values. It is evaluated once, when the condition is set, from the
// guest memory the engine has already written; a report still pending on the GPU (or a writeback) means "render" (counted as stale). A condition
// left open at the end of a submission is dropped.
namespace condr {
int mode=-1,kind=0,nmode=0;uint64_t addr=0;bool render=true,gpu_ok=false;
VkBuffer buf=VK_NULL_HANDLE;uint32_t *map=nullptr;uint32_t next=0,off=0;PFN_vkCmdBeginConditionalRenderingEXT pbegin=nullptr;PFN_vkCmdEndConditionalRenderingEXT pend=nullptr;
void config(){
    if(mode>=0)return;const char *e=getenv("DM_GFX_COND_RENDER");mode=e && *e?std::max(0,std::min(2,atoi(e))):0;
    if(mode==1){
        const bool ext=&dm_vk_cond_render && dm_vk_cond_render;
        if(ext){pbegin=(PFN_vkCmdBeginConditionalRenderingEXT)vkGetDeviceProcAddr(cfg.device,"vkCmdBeginConditionalRenderingEXT");pend=(PFN_vkCmdEndConditionalRenderingEXT)vkGetDeviceProcAddr(cfg.device,"vkCmdEndConditionalRenderingEXT");}
        if(pbegin && pend){
            VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};ci.size=65536;ci.usage=VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;ci.sharingMode=VK_SHARING_MODE_EXCLUSIVE;
            if(!vkCreateBuffer(cfg.device,&ci,nullptr,&buf)){
                VkMemoryRequirements r;vkGetBufferMemoryRequirements(cfg.device,buf,&r);VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=find_memory(r.memoryTypeBits,VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                VkDeviceMemory mem=VK_NULL_HANDLE;void *p=nullptr;
                if(!vkAllocateMemory(cfg.device,&ai,nullptr,&mem) && !vkBindBufferMemory(cfg.device,buf,mem,0) && !vkMapMemory(cfg.device,mem,0,65536,0,&p) && p){map=static_cast<uint32_t*>(p);memset(map,0,65536);gpu_ok=true;}}}
        xbg_logf("NVN DM_GFX_COND_RENDER=1: VK_EXT_conditional_rendering %s",gpu_ok?"on":"not available on this device, conditions are only counted");
    }else xbg_logf("NVN DM_GFX_COND_RENDER=%d (%s)",mode,mode==2?"host skips conditional draws":"count only");
}
bool evaluate(){
    if(!addr || (addr&7))return true;
    if(rep_box.may(addr,32))for(auto &r:pending_reports)if(addr<r.addr+16 && addr+32>r.addr){++cond_stale;return true;}
    if(overlaps_pending(addr,32)){++cond_stale;return true;}
    uint64_t v[4];memcpy(v,reinterpret_cast<const void*>(addr),32);const bool equal=v[0]==v[2];
    const bool r=nmode==NVN_CONDITIONAL_RENDER_MODE_RENDER_IF_EQUAL?equal:!equal;
    static unsigned n=0;if(n++<24)xbg_logf("NVN cond-render: mode=%d addr=%#llx counters=%llu,%llu (timestamps %llu,%llu) -> %s",nmode,(unsigned long long)addr,(unsigned long long)v[0],(unsigned long long)v[2],(unsigned long long)v[1],(unsigned long long)v[3],r?"render":"skip");
    return r;
}
void set(const p_render_cond &c){
    config();++cond_ops;kind=c.kind;nmode=c.mode;addr=c.addr;render=true;
    if(kind==2 && mode>=1){render=evaluate();if(mode==1 && gpu_ok){off=(next++&0x3fffu)*4;map[off/4]=render?1u:0u;}}
}
// true: the host skips this draw
inline bool skip_draw(){
    if(!kind)return false;++cond_draws;++cond_draws_total;
    if(mode<=0)return false;
    if(kind==1 || (kind==2 && !render && mode==2)){++cond_skipped;return true;}
    return false;
}
inline bool gpu_begin(VkCommandBuffer cmd){
    if(kind!=2 || mode!=1 || !gpu_ok)return false;
    VkConditionalRenderingBeginInfoEXT bi{VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};bi.buffer=buf;bi.offset=off;pbegin(cmd,&bi);++cond_gpu;return true;
}
inline void gpu_end(VkCommandBuffer cmd){pend(cmd);}
}
struct GsPassthru{Shader *saved=nullptr;
    GsPassthru(){if(gs_passthru_on<0){const char *e=getenv("DM_GFX_GS_PASSTHRU");gs_passthru_on=e?atoi(e)!=0:1;   /* default on since 28.10 (with MEMO_SIMG: heavy scenes 27.5 -> 34.8 fps, no holes seen) */xbg_logf("NVN GS pass-through DM_GFX_GS_PASSTHRU=%d",gs_passthru_on);}
        Shader *gs=state.shader[3];if(!gs_passthru_on || !gs || gs->gs_gate_slot<0 || capture.active)return;
        const NVNbufferRange r=state.ub[nvn_stage[3]][gs->gs_gate_slot];const uint64_t a=r.address+gs->gs_gate_offset;
        if(!r.address || r.size<gs->gs_gate_offset+4){++gs_passthru_kept;return;}
        for(auto &w:pending_writebacks)if(xbg_wb_overlaps(a,4,w.addr,w.bytes)){++gs_passthru_kept;return;}
        uint32_t v;memcpy(&v,reinterpret_cast<const void*>(uintptr_t(a)),4);if(v==gs->gs_gate_value){++gs_passthru_kept;return;}
        saved=gs;state.shader[3]=nullptr;++gs_passthru_skipped;}
    ~GsPassthru(){if(saved)state.shader[3]=saved;}};
// A get_image inside descriptors() can end the submission (readback gpu_sync, arena flush); the slot's Descriptors are then
// released (entry = null) and the command buffer is stale. Rebuild in the new slot until the build is stable (the second pass
// finds the images ready). [ETERNAL: menu loads hit this constantly]
Descriptors &descriptors_stable(Commands &c,bool compute){
    for(int tries=0;;tries++){const uint64_t s0=slot_serial;Descriptors &d=acquire_descriptors();descriptors(d,c,compute);
        if(slot_serial==s0 && d.entry)return d;
        c.command=recording_slot().cmd;if(compute)full_barrier(c.command);
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] Commands counted its op on the slot that was submitted; the new slot holds this draw / dispatch now, and a
        // slot with ops == 0 counts as empty (legacy waits / guest submits skip submitting it).
        {Slot &s=recording_slot();++s.ops;}
#endif
        {static unsigned n=0;if(n++<8)xbg_logf("NVN %s: descriptors rebuilt after a submission inside the build (try %d)",compute?"dispatch":"draw",tries+1);}
        if(tries==3){need(d.entry!=nullptr,"Descriptor build keeps ending the submission");return d;}}
}
// [ETERNAL] DM_GFX_GSCULL_BYPASS=1 (diagnostic A/B, default off): the depth pre-pass draws each object through a triangle-culling
// geometry shader that appends the visible triangles' indices to a compacted list (storage s1) and their count to the object's
// DrawElementsIndirect record (storage s0, slot = GS uniform c4[0].y & 16383); the shading passes then draw indirectly from those
// records. With the bypass the pre-pass draw's own index range is remembered per record address, and an indexed indirect draw
// whose record is one of them is drawn directly from the full original list instead (culling only drops invisible triangles; the
// shading passes' EQUAL depth test discards the rest), so a defect in the compaction (holes, flicker, garbage triangles) shows
// as a difference between the two runs.
struct GsBypassRec{uint64_t ibuf=0;int32_t itype=0,count=0,base_vertex=0;uint64_t serial=0,frame=0;int32_t instances=1,base_instance=0;uint32_t dlo=0,dhi=0;};   // [ETERNAL fix2/holes] + the pre-pass draw's instances / base instance / depth image (serial lo, hi)
uint64_t gs_bypass_stale=0,gs_bypass_miss=0;
std::unordered_map<uint64_t,GsBypassRec> gs_bypass;uint64_t gs_bypass_hits=0,gs_bypass_records=0;
std::unordered_map<uint64_t,std::vector<GsBypassRec>> gs_bypass_more;   // [ETERNAL fix2/holes] DM_GFX_HOLES_FIX 0x8: the older distinct lists written to one slot in the same frame (up to 7)
// DM_GFX_GSCULL_BYPASS=2 also draws the depth-only culling pre-pass draws (no fragment shader) without their geometry shader: the
// GS only passes gl_in[].gl_Position through for the triangles its tests keep, so every triangle reaches the depth buffer (level
// holes 30.10: floors / walls missing from the pre-pass depth, so the shading passes' EQUAL test dropped them too).
// [ETERNAL] Compiled-in default 3 for Eternal (the audit 02.11: every culling GS in the pack is a pure filter and mode 3 pairs 97-98% of the
// draws, without it 45-55% of the level holes stay); DM_GFX_GSCULL_BYPASS=0 still turns it off. Other games keep 0.
inline int gs_bypass_mode(){static const int m=[]{const char *e=getenv("DM_GFX_GSCULL_BYPASS");
#ifdef DM_GAME_ETERNAL
    const int def=3;
#else
    const int def=0;
#endif
    const int v=e?atoi(e):def;xbg_logf("NVN DM_GFX_GSCULL_BYPASS=%d (%s): %s",v,e?"env":"default",v?(v>=2?"shading passes draw the pre-pass index lists; depth-only pre-pass draws run without the culling GS":"shading passes draw the pre-pass index lists"):"off");return v;}();return m;}
// [ETERNAL] DM_GFX_BYPASS_STRICT (default 1; 0 = the former behaviour): a bypass record from an earlier present is a miss, not a hit. The
// record address is a slot in the game's storage buffer, which belongs to another object once the frame has moved on (the audit saw no
// stale hit: this only guards it). Records are also dropped when a memory pool is deleted (level unload), applied at the next frame.
inline bool gs_bypass_strict(){static const bool v=[]{const char *e=getenv("DM_GFX_BYPASS_STRICT");const bool x=e?atoi(e)!=0:true;xbg_logf("NVN DM_GFX_BYPASS_STRICT=%d",int(x));return x;}();return v;}
uint64_t gs_bypass_frame=UINT64_MAX;std::atomic<bool> gs_bypass_clear_req{false};   // frame of the newest record; pool deletion asks for a clear (any thread, under the engine mutex)
// Misses (no record, or a stale one): one line per vs/ps pair for the frame that just ended, the first 8 per pair then one per 300 frames.
struct BypassMissLog{uint64_t frame=UINT64_MAX,n=0,stale=0,total=0,rec=0,last=0;unsigned logged=0;};
std::unordered_map<std::string,BypassMissLog> gs_bypass_miss_log;
void gs_bypass_note_miss(bool stale,uint64_t record,const Shader *vs,const Shader *ps){
    const uint64_t fr=stats.presents.load();std::string k=(vs?vs->key.substr(0,8):std::string("-"))+"/"+(ps?ps->key.substr(0,8):std::string("-"));BypassMissLog &m=gs_bypass_miss_log[k];
    if(m.frame!=fr){if(m.n && (m.logged<8 || fr>=m.last+300)){++m.logged;m.last=fr;xbg_logf("NVN GS-cull bypass miss: vs/ps %s: %llu indexed indirect draws in frame %llu without a usable pre-pass record (%llu stale), %llu so far, e.g. record %#llx (%llu hits, %llu records)",k.c_str(),(unsigned long long)m.n,(unsigned long long)m.frame,(unsigned long long)m.stale,(unsigned long long)m.total,(unsigned long long)m.rec,(unsigned long long)gs_bypass_hits,(unsigned long long)gs_bypass_records);}
        m.frame=fr;m.n=m.stale=0;m.rec=record;}
    ++m.n;++m.total;if(stale)++m.stale;}
inline bool gs_bypass_on(){return gs_bypass_mode()>0;}
void draw(int prim,int first,int count,const p_draw_idx *indexed,uint32_t instances=1,uint32_t first_instance=0,const GpuIndirect *gi=nullptr){
    if(missing_program){if(!(missing_program_skips++&(missing_program_skips-1)))xbg_logf("draws/dispatches skipped for missing shader bundles: %llu",(unsigned long long)missing_program_skips);return;}
#ifdef DM_GAME_ETERNAL
    pipeguard::gload();
    if(pipeguard::gskip_n){const std::string *ks[5];for(unsigned i=0;i<5;i++)ks[i]=state.shader[i]?&state.shader[i]->key:nullptr;
        if(pipeguard::gskipped(pipeguard::gkey(ks,5))){static uint64_t n=0;if(!(n++&(n-1)))xbg_logf("draws skipped for gfx-gpipe-skip pipelines: %llu",(unsigned long long)n);return;}}
#endif
    if(condr::skip_draw())return;   // [ETERNAL gpu-sync] NVN render-enable condition (DM_GFX_COND_RENDER)
    DRAW_MARK(0);GsPassthru gs_passthru;preflight_cpu_reads();
    if(taafix::probe_on())taafix::probe();
    if(indlog_left && (indlog_mask&1) && (state.shader[3] || state.rt.n>=4)){const NVNbufferRange &u=state.ub[2][1],&s0=state.sb[2][0],&s1=state.sb[2][1];
        const std::string uw=state.shader[3]?indlog_words(u.address,4):std::string("-");uint32_t obj=0;if(state.shader[3] && uw!="unreg")obj=reinterpret_cast<const uint32_t*>(uintptr_t(u.address))[1]&16383u;
        const uint64_t at=s0.address+uint64_t(obj)*20;
        INDLOG("NVN IND draw n=%llu gi=%d vs=%.8s gs=%.8s ps=%.8s count=%d inst=%u first=%d idx=%#llx rt0=%llu nrt=%d ub1=%#llx+%llu w=%s s0=%#llx+%llu s1=%#llx+%llu obj=%u args@obj=%s pend=%d",
            (unsigned long long)stats.draws.load(),gi?(gi->count?2:1):0,state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[3]?state.shader[3]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-",
            count,indexed?unsigned(indexed->instances):instances,indexed?indexed->base_vertex:first,indexed?(unsigned long long)indexed->ibuf:0ull,
            state.rt.n && state.rt.color[0]?(unsigned long long)state.rt.color[0]->serial:0ull,state.rt.n,(unsigned long long)u.address,(unsigned long long)u.size,uw.c_str(),
            (unsigned long long)s0.address,(unsigned long long)s0.size,(unsigned long long)s1.address,(unsigned long long)s1.size,obj,state.shader[3] && s0.address?indlog_words(at,5).c_str():"-",
            state.shader[3] && s0.address?int(overlaps_pending(at,20)):-1);}
    if(gs_bypass_on() && !gi && indexed && state.shader[3] && gscull_key(state.shader[3]->key)){const NVNbufferRange &u=state.ub[2][1],&s0=state.sb[2][0];
        if(u.address && s0.address && u.size>=8){const uint32_t obj=reinterpret_cast<const uint32_t*>(uintptr_t(u.address))[1]&16383u;
            {const uint64_t fr=stats.presents.load();if(fr!=gs_bypass_frame){if(gs_bypass_clear_req.exchange(false) || gs_bypass.size()>65536){gs_bypass.clear();gs_bypass_more.clear();}gs_bypass_frame=fr;}}   // frame boundary: apply a pending unload clear
            const uint64_t slot=s0.address+uint64_t(obj)*20,rec_now=stats.presents.load(),dser=state.rt.depth?state.rt.depth->serial:0;GsBypassRec &r=gs_bypass[slot];
            /* [ETERNAL fix2/holes] a slot written twice in one frame: the second list replaces the first (NVN PERF holes bypass_overwrite / diff); DM_GFX_HOLES_FIX 0x8 keeps the older distinct ones */
            if(r.frame==rec_now && r.count>0){++holes_dx::byp_over;const bool list_diff=r.ibuf!=indexed->ibuf || r.count!=count || r.base_vertex!=indexed->base_vertex || r.itype!=indexed->itype;if(list_diff)++holes_dx::byp_over_diff;
                if((holes_fix()&8) && (list_diff || r.dlo!=uint32_t(dser) || r.dhi!=uint32_t(dser>>32))){auto &mv=gs_bypass_more[slot];for(size_t q=mv.size();q-->0;)if(mv[q].frame!=rec_now)mv.erase(mv.begin()+ptrdiff_t(q));
                    bool dup=false;for(auto &x:mv)if(x.ibuf==r.ibuf && x.count==r.count && x.base_vertex==r.base_vertex && x.itype==r.itype && x.dlo==r.dlo && x.dhi==r.dhi)dup=true;if(!dup && mv.size()<7)mv.push_back(r);}}
            if(indexed->instances!=1 || indexed->base_instance!=0)++holes_dx::byp_nontriv;
            r.ibuf=indexed->ibuf;r.itype=indexed->itype;r.count=count;r.base_vertex=indexed->base_vertex;r.serial=stats.draws.load();r.frame=rec_now;r.instances=indexed->instances;r.base_instance=indexed->base_instance;r.dlo=uint32_t(dser);r.dhi=uint32_t(dser>>32);++gs_bypass_records;}
        // mode 3 also drops it from pre-pass draws with a fragment shader (alpha-tested: grates, stairs): the culling GSs copy their
        // varyings through unchanged (1899be72: in locations 2 / 3 -> out 2 / 3, position from gl_in), so the VS outputs feed the PS directly
        if(gs_bypass_mode()>=2 && (!state.shader[4] || gs_bypass_mode()>=3) && !gs_passthru.saved){gs_passthru.saved=state.shader[3];state.shader[3]=nullptr;static uint64_t dropped=0;if(!(dropped&(dropped+1)))xbg_logf("NVN GS-cull bypass: depth-only pre-pass draws without the culling GS: %llu",(unsigned long long)dropped+1);++dropped;}}
    if(draw_log_fp){fprintf(draw_log_fp,"DRAW %u ind=%d vs=%s ps=%s gs=%s count=%d inst=%u rt=",draw_log_n++,gi?(gi->count?2:1):0,state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-",state.shader[3]?state.shader[3]->key.c_str():"-",count,instances);
        for(int i=0;i<state.rt.n;i++)fprintf(draw_log_fp,"%llu:%#x ",state.rt.color[i]?(unsigned long long)state.rt.color[i]->serial:0ull,state.rt.color[i]?state.rt.color[i]->d.format:0);
        {const NVNbufferRange &u=state.ub[1][1];fprintf(draw_log_fp,"fs_c4=%#llx+%llu ",(unsigned long long)u.address,(unsigned long long)u.size);
         if(u.address && u.size>=13*16){const float *f=reinterpret_cast<const float*>(uintptr_t(u.address)+12*16);fprintf(draw_log_fp,"c4[12]=%g,%g,%g,%g ",f[0],f[1],f[2],f[3]);}}
        fprintf(draw_log_fp,"depth=%llu cmask=%#x blend0=%u/%u/%u\n",state.rt.depth?(unsigned long long)state.rt.depth->serial:0ull,state.mask.mask,unsigned(state.blend[0].src_rgb),unsigned(state.blend[0].dst_rgb),unsigned(state.blend[0].eq_rgb));}CPU_SCOPE(Draw);DrawRoot draw_timing_root(&cpu_scope);provenance_draw();
    need(state.rt.n>=0 && state.rt.n<=8,"Invalid draw color target count");
    VkShaderModule modules[5]{};for(unsigned i=0;i<5;i++)if(state.shader[i])modules[i]=state.shader[i]->module;
    // [ETERNAL gpu-ports, from DOOM 2016 r3] DM_GFX_NO_PSIZE: no point is rasterized (not a point list, polygonMode FILL / LINE) and the vertex stage is the last geometry stage
    // (no tessellation, no GS; a GS the pass-through bypass dropped above counts as gone): the vertex module without the gl_PointSize store. All that selects it is in the pipeline memo key.
    if(no_psize && state.shader[0] && state.shader[0]->module_np && prim!=0 && (state.poly.mode==1 || state.poly.mode==2) && !state.shader[1] && !state.shader[2] && !state.shader[3] && !ab_off("psize"))modules[0]=state.shader[0]->module_np;
    uint32_t active_colors=0;for(int i=0;i<state.rt.n;i++)if(state.rt.color[i])active_colors|=1u<<i;
#ifdef DM_GAME_DOOM
    // [DOOM] the load screen without a boot movie draws before any render target is set: nothing to draw into, skip it
    if(!active_colors && !state.rt.depth){static unsigned told=0;if(told++<4)xbg_logf("NVN draw with no render target skipped (vs=%s)",state.shader[0]?state.shader[0]->key.c_str():"-");return;}
#endif
    static std::vector<VkPipelineShaderStageCreateInfo> stages;   // draw(): graphics thread only, not re-entrant
    // [ETERNAL] DM_GFX_DRAW_FAST (default 1): stages / vertex input / CreateInfo are only needed to look a pipeline up, so a draw whose pipeline-memo key matches
    // the previous draw's builds none of them (see the fast block below); stages is built by this lambda at the top of the miss path (off: right here, as before)
    auto build_stages=[&]{stages.assign(5,VkPipelineShaderStageCreateInfo{});uint32_t stage_count=0;
        const int stage_result=xbg_graphics_stages(modules,state.rt.depth!=nullptr,active_colors,state.mask.mask,state.ms.a2c,stages.data(),&stage_count);
        if(stage_result)xbg_fatalf("Invalid graphics stage/depth-only state: %d",stage_result);stages.resize(stage_count);};
    const bool draw_fast=draw_fast_enabled();if(!draw_fast)build_stages();
    need(count>=0 && first>=0,"Negative draw range");if(!count || (indexed && indexed->instances==0))return;if(!draw_fast)provenance_draw();   // [ETERNAL] draw_fast: the provenance_draw() at the top of draw() already counted this draw
    const int orig_count=count;std::vector<uint32_t> quad_indices;p_draw_idx quad_indexed{};
    if(prim==7 && !indexed){
        need(instances<=INT32_MAX && first_instance<=INT32_MAX,"Quad instance range exceeds backend limits");
        if(!instances)return;
        uint32_t expanded=0;need(xbg_quad_index_count(count,&expanded)==0,"Quad index expansion exceeds 64MiB bound");
        if(!expanded)return;
        quad_indices.resize(expanded);xbg_draw_call source{7,-1,first,count,int32_t(instances),int32_t(first_instance),0,0},triangles{};
        need(xbg_quad_plan(&source,&triangles,quad_indices.data(),quad_indices.size())==0,"Quad expansion failed");
        quad_indexed={triangles.primitive,triangles.index_type,triangles.count,triangles.base_vertex,triangles.base_instance,triangles.instances,triangles.index_address};
        prim=4;first=0;count=triangles.count;indexed=&quad_indexed;
    }
    if(capture_begin("draw",stats.presents,state.shader[0]->key.c_str(),state.shader[4]?state.shader[4]->key.c_str():nullptr))capture_log("DRAW number=%llu vs=%s ps=%s prim=%d first=%d count=%d indexed=%u instances=%u baseInstance=%u baseVertex=%d gs=%s %s",(unsigned long long)stats.draws.load(),state.shader[0]->key.c_str(),state.shader[4]?state.shader[4]->key.c_str():"none",prim,first,count,indexed!=nullptr,indexed?indexed->instances:instances,indexed?indexed->base_instance:first_instance,indexed?indexed->base_vertex:0,(state.shader[3]?state.shader[3]->key:gs_passthru.saved?"dropped:"+gs_passthru.saved->key:std::string("none")).c_str(),raster_diag().c_str());
    double ui_uy=0,ui_vs=1;g_ui_moff=0;g_ui_moff_addr=0;
    if(g_ui_rect_fn && orig_count==4 && state.shader[0]->inputs.size()==2 && state.stream[0].stride==20){double uh=1;g_ui_rect_fn(&ui_uy,&uh);
        if(uh>0 && uh<1){if(ui_cover_all(uh))ui_vs=1/uh;else if(ui_uy>0){auto u=state.ub[0][0];if(u.address && u.size>=64 && u.size<=4096){g_ui_moff=2*ui_uy;g_ui_moff_addr=u.address;}}}
        if(ui_vs==1 && g_ui_moff==0)ui_uy=0;}
    DRAW_MARK(1);   // [perf4, from DOOM 2016 port] section boundary (DM_GFX_DRAW_PROFILE): time since the previous mark goes to section 1-1
#ifdef DM_GAME_ETERNAL
    if(bindless::uses(false))bindless::sync(recording_slot().cmd,false);   // [ETERNAL] mirror sync may end the submission (uploads): do it before taking the command buffer
#endif
    Commands c(true);Descriptors &d=descriptors_stable(c,false);
#ifdef DM_GAME_ETERNAL
    {VkCommandBuffer now=recording_slot().cmd;if(now!=c.command){static unsigned n=0;if(n++<8)xbg_logf("NVN draw: descriptors() ended the submission (cb %p -> %p); recording into the new one",(void*)c.command,(void*)now);c.command=now;}}
#endif
Pass p;create_pass(p,c);DRAW_MARK(2);
    VkVertexInputBindingDescription binding_slots[16];uint32_t binding_used=0;int zero_binding=-1;static std::vector<VkVertexInputBindingDescription> bindings;   // [ETERNAL] hoisted above the fast block: the draw's vertex buffers need them on both paths
    PipelineLease pipeline;bool fast_hit=false;
    // [ETERNAL] DM_GFX_DRAW_FAST fast block: the pipeline memo's key is raw state (pipe_memo_fill) + the layout / pass handles, all known here. Equal to the previous draw's key =
    // the pipeline of the previous draw, so the ~12 CreateInfo structs (attribute loop with format_properties, blend conversion, depth-stencil, ...) are never built: only restart_eff
    // (a key field) and the vertex binding list (the vertex-buffer snapshots below) are computed. Same inputs, same pipeline as the slow path's own memo check; capture runs keep the slow path (it logs).
    if(draw_fast && pipe_memo && pipe_memo_valid && pipeline_fast_enabled && !capture.active && !ab_off("pipefast") && !ab_off("pipememo") && d.entry->definition.valid && p.definition->valid){
        {const VkPrimitiveTopology t=topology(prim);uint32_t re=0;
         if(state.restart.on && indexed && (t==VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || t==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || t==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || t==VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY || t==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY))
             re=state.restart.index==(indexed->itype==0?0xffu:indexed->itype==1?0xffffu:0xffffffffu)?1u:0u;
         state.restart_eff=re;}
        pipe_memo_fill(pipe_memo_next,&d.entry->definition,p.definition,p.pass,d.pipeline_layout,prim,p.samples,active_colors);
        if(!memcmp(&pipe_memo_next,&pipe_memo_key,sizeof pipe_memo_next)){
            bool ok=true;for(size_t input=0;input<state.shader[0]->inputs.size() && ok;input++){
                const uint32_t loc=state.shader[0]->inputs[input];va_st a;if(loc>=16){ok=false;break;}memcpy(&a,&state.attrib[loc],4);
                if(!a.fmt){if(zero_binding<0)zero_binding=xbg_vertex_zero_binding(state.attrib,state.shader[0]->inputs.data(),state.shader[0]->inputs.size());if(zero_binding<0 || zero_binding>=16){ok=false;break;}binding_slots[zero_binding]={uint32_t(zero_binding),0,VK_VERTEX_INPUT_RATE_VERTEX};binding_used|=1u<<zero_binding;}
                else{if(a.stream>=16){ok=false;break;}binding_slots[a.stream]={a.stream,state.stream[a.stream].stride,state.stream[a.stream].divisor?VK_VERTEX_INPUT_RATE_INSTANCE:VK_VERTEX_INPUT_RATE_VERTEX};binding_used|=1u<<a.stream;}}
            if(ok){bindings.clear();for(uint32_t i=0;i<16;i++)if(binding_used&(1u<<i))bindings.push_back(binding_slots[i]);pipeline.pipeline=pipe_memo_pipeline;++pipe_memo_hits;++pipe_draw_fast_hits;fast_hit=true;}
            else{zero_binding=-1;binding_used=0;}}}
    if(fast_hit)DRAW_MARK(3);   // [perf4] fast path: sections 2-3 end here (the slow path marks after ci)
    static std::vector<VkVertexInputAttributeDescription> attributes;if(!fast_hit){build_stages();attributes.clear();
    for(size_t input=0;input<state.shader[0]->inputs.size();input++){
        uint32_t loc=state.shader[0]->inputs[input];need(loc<16,"Vertex input location out of bounds");va_st a;memcpy(&a,&state.attrib[loc],4);
        if(!a.fmt){
            if(zero_binding<0)zero_binding=xbg_vertex_zero_binding(state.attrib,state.shader[0]->inputs.data(),state.shader[0]->inputs.size());
            need(zero_binding>=0,"No free binding for constant vertex input");
            uint32_t cls=state.shader[0]->input_classes[input];need(cls<=2,"Unknown vertex scalar type");
            VkFormat f=cls==0?VK_FORMAT_R32G32B32A32_SFLOAT:cls==1?VK_FORMAT_R32G32B32A32_SINT:VK_FORMAT_R32G32B32A32_UINT;
            const VkFormatProperties &fp=format_properties(f);need(fp.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT,"Constant vertex format unsupported");
            attributes.push_back({loc,uint32_t(zero_binding),f,0});need(zero_binding<16,"Zero binding out of range");binding_slots[zero_binding]={uint32_t(zero_binding),0,VK_VERTEX_INPUT_RATE_VERTEX};binding_used|=1u<<zero_binding;
            if(capture.active)capture_log("ATTRIBUTE location=%u constant=zero class=%u binding=%d",loc,cls,zero_binding);
            continue;
        }
        need(a.stream<16,"Vertex stream out of bounds");VkFormat fmt=format(a.fmt);{const int fc=vk_attr_class(fmt);const uint32_t sc=state.shader[0]->input_classes[input];if(uint32_t(fc)!=sc)attr_class_mismatch(*state.shader[0],loc,sc,unsigned(a.fmt),fmt,fc);}const VkFormatProperties &fp=format_properties(fmt);need(fp.bufferFeatures&VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT,"Vertex format unsupported");need(state.stream[a.stream].divisor<=1,"Instance divisor >1 unsupported");attributes.push_back({loc,a.stream,fmt,a.offset});binding_slots[a.stream]={a.stream,state.stream[a.stream].stride,state.stream[a.stream].divisor?VK_VERTEX_INPUT_RATE_INSTANCE:VK_VERTEX_INPUT_RATE_VERTEX};binding_used|=1u<<a.stream;if(capture.active)capture_log("ATTRIBUTE location=%u stream=%u format=%u vk=%u offset=%u stride=%u divisor=%u",loc,a.stream,a.fmt,unsigned(fmt),a.offset,state.stream[a.stream].stride,state.stream[a.stream].divisor);
    }
    bindings.clear();for(uint32_t i=0;i<16;i++)if(binding_used&(1u<<i))bindings.push_back(binding_slots[i]);   // ascending binding order, as the former std::map
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};vi.vertexBindingDescriptionCount=bindings.size();vi.pVertexBindingDescriptions=bindings.data();vi.vertexAttributeDescriptionCount=attributes.size();vi.pVertexAttributeDescriptions=attributes.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=topology(prim);
    // Primitive restart: only on indexed strips / fans, and only when the restart index is the type's all-ones value (Vulkan's only one)
    state.restart_eff=0;
    if(state.restart.on && indexed){bool strip=ia.topology==VK_PRIMITIVE_TOPOLOGY_LINE_STRIP || ia.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || ia.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || ia.topology==VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY || ia.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY;
        uint32_t ones=indexed->itype==0?0xffu:indexed->itype==1?0xffffu:0xffffffffu;
        if(strip && state.restart.index==ones)state.restart_eff=1;
        else if(!strip){++holes_dx::restart_list;static unsigned lnote=0;if(lnote++<4)xbg_logf("NVN primitive restart on a list topology (%d), index %#x type %d: Vulkan does not restart lists, indices equal to it are drawn as vertices (holes_dx restart_list)",int(ia.topology),state.restart.index,indexed->itype);}   /* [ETERNAL fix2/holes] observation only */
        else if(strip){static unsigned notes=0;if(notes++<4)xbg_logf("NVN primitive restart index=%#x type=%d topology=%d not representable: drawn without restart",state.restart.index,indexed->itype,int(ia.topology));}}
    ia.primitiveRestartEnable=state.restart_eff;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.viewportCount=vp.scissorCount=1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=state.poly.mode==2?VK_POLYGON_MODE_FILL:state.poly.mode==1?VK_POLYGON_MODE_LINE:VK_POLYGON_MODE_POINT;need(rs.polygonMode==VK_POLYGON_MODE_FILL || cfg.enabled_core.fillModeNonSolid,"Non-solid polygon mode disabled");rs.cullMode=state.poly.cull;static const bool front_flip=[]{const char *e=getenv("DM_GFX_FRONT_FLIP");bool v=e && atoi(e);xbg_logf("NVN DM_GFX_FRONT_FLIP=%d",int(v));return v;}();   /* [ETERNAL] A/B: front face inverted (GL clip-control UPPER_LEFT semantics) */
    rs.frontFace=((state.poly.front!=0)!=taafix::lower_left())!=front_flip?VK_FRONT_FACE_COUNTER_CLOCKWISE:VK_FRONT_FACE_CLOCKWISE;rs.lineWidth=1;rs.depthBiasEnable=bias_effective();   /* [ETERNAL] DM_GFX_HOLES_FIX bit 1: the enable bit of the polygon mode in use (default: any bit) */rs.depthBiasConstantFactor=state.bias[1]*(state.rt.depth && state.rt.depth->d.format==0x32 && depth16_as_d24?256.0f:1.0f);
    if(state.depth_clamp){if(cfg.enabled_core.depthClamp)rs.depthClampEnable=VK_TRUE;else{static bool noted=false;if(!noted){noted=true;xbg_logf("NVN depth clamp requested but depthClamp feature disabled: clipped instead");}}}
    rs.rasterizerDiscardEnable=state.rast_discard;
    rs.depthBiasSlopeFactor=state.bias[0];rs.depthBiasClamp=state.bias[2];need(!rs.depthBiasClamp || cfg.enabled_core.depthBiasClamp,"Depth bias clamp disabled");   // constant bias units: 2^-16 for D16, 2^-24 for the X8_D24 stand-in; slope and clamp do not depend on the format
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=p.samples;ms.alphaToCoverageEnable=state.ms.a2c;if(state.ms.a2c){++holes_dx::a2c;if((holes_fix()&2) && p.samples==VK_SAMPLE_COUNT_1_BIT){ms.alphaToCoverageEnable=VK_FALSE;++holes_dx::a2c_off;}}   /* [ETERNAL fix2/holes] DM_GFX_HOLES_FIX 0x2: Maxwell ignores A2C on a 1-sample target */need(!state.ms.sl_en,"Custom sample locations unsupported");need(!state.ms.samples || state.ms.samples==uint32_t(p.samples),"NVN sample count differs from attachments");need(p.samples==VK_SAMPLE_COUNT_1_BIT || state.ms.enable,"Disabled multisampling on multisample target needs coverage emulation");
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};ds.depthTestEnable=state.ds.dt;ds.depthWriteEnable=state.ds.dw;ds.depthCompareOp=VkCompareOp(state.ds.df-1);
    // [ETERNAL] DM_GFX_EQUAL_RELAX (A/B, default 0): the shading passes test EQUAL against the depth pre-pass; with the culling GS
    // dropped (DM_GFX_GSCULL_BYPASS >= 2) the pre-pass depth comes from a different vertex path and may not match bit for bit
    // (holes showing the sky). 1 = EQUAL -> GREATER_OR_EQUAL (reverse Z), 2 = EQUAL -> LESS_OR_EQUAL.
    {static const int relax=[]{const char *e=getenv("DM_GFX_EQUAL_RELAX");const int v=e?atoi(e):0;if(v)xbg_logf("NVN DM_GFX_EQUAL_RELAX=%d: depth EQUAL -> %s",v,v==1?"GREATER_OR_EQUAL":"LESS_OR_EQUAL");return v;}();
     if((holes_fix()&0x10) && relax!=2 && ds.depthTestEnable && ds.depthCompareOp==VK_COMPARE_OP_EQUAL){ds.depthCompareOp=VK_COMPARE_OP_GREATER_OR_EQUAL;rs.depthBiasEnable=VK_TRUE;rs.depthBiasConstantFactor+=float(equal_bias_units())*(state.rt.depth && state.rt.depth->d.format==0x32 && depth16_as_d24?256.0f:1.0f);++holes_dx::eq_bias;}   /* [ETERNAL fix2/holes] DM_GFX_HOLES_FIX 0x10: EQUAL -> GEQUAL with a few units of bias toward the camera (reverse Z) */
     if(relax && ds.depthTestEnable && ds.depthCompareOp==VK_COMPARE_OP_EQUAL)ds.depthCompareOp=relax==1?VK_COMPARE_OP_GREATER_OR_EQUAL:VK_COMPARE_OP_LESS_OR_EQUAL;}ds.stencilTestEnable=state.ds.st;ds.front=stencil(false);ds.back=stencil(true);ds.depthBoundsTestEnable=state.bounds.enable;ds.minDepthBounds=state.bounds.minimum;ds.maxDepthBounds=state.bounds.maximum;need(!ds.depthBoundsTestEnable || cfg.enabled_core.depthBounds,"Depth bounds feature disabled");
#ifdef DM_GAME_DOOM
    // Without a depth/stencil attachment the hardware has nothing to test against: NVN ignores the enabled tests (DOOM's
    // post passes keep depth state on), so disable them instead of rejecting the pipeline.
    if(!state.rt.depth && (ds.depthTestEnable || ds.stencilTestEnable || ds.depthWriteEnable)){ds.depthTestEnable=ds.depthWriteEnable=ds.stencilTestEnable=VK_FALSE;ds.depthBoundsTestEnable=VK_FALSE;}
#endif
    need(!(ds.depthTestEnable || ds.stencilTestEnable) || state.rt.depth,"Depth/stencil state requires attachment");
    static std::vector<VkPipelineColorBlendAttachmentState> attachments;attachments.assign(size_t(state.rt.n),VkPipelineColorBlendAttachmentState{});for(int i=0;i<state.rt.n;i++){const blend_st &b=state.blend[i];xbg_draw2d convert{};need(xbg_2d_blend_from_nvn(&convert,(state.color.blend_en>>i)&1,b.src_rgb,b.dst_rgb,b.src_a,b.dst_a,b.eq_rgb,b.eq_a,(state.mask.mask>>(4*i))&15)==0,"Unsupported blend state");attachments[i]=convert.blend;}
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};blend.attachmentCount=attachments.size();blend.pAttachments=attachments.data();memcpy(blend.blendConstants,state.blend_color,16);need(state.color.logic_op==3,"Non-copy logic operation unsupported");
    VkDynamicState dynamic[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dy.dynamicStateCount=2;dy.pDynamicStates=dynamic;
    VkPipelineTessellationStateCreateInfo tess{VK_STRUCTURE_TYPE_PIPELINE_TESSELLATION_STATE_CREATE_INFO};tess.patchControlPoints=state.patch_size;need((state.shader[1]!=nullptr)==(state.shader[2]!=nullptr),"Incomplete tessellation shader pair");
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};ci.stageCount=stages.size();ci.pStages=stages.data();ci.pVertexInputState=&vi;ci.pInputAssemblyState=&ia;ci.pViewportState=&vp;ci.pRasterizationState=&rs;ci.pMultisampleState=&ms;ci.pDepthStencilState=&ds;ci.pColorBlendState=&blend;ci.pDynamicState=&dy;ci.pTessellationState=state.shader[1]?&tess:nullptr;ci.layout=d.pipeline_layout;ci.renderPass=p.pass;
    DRAW_MARK(3);   // [perf4] section boundary (DM_GFX_DRAW_PROFILE): time since the previous mark goes to section 3-1
    {CPU_SCOPE(Pipeline);
        static std::vector<uint32_t> fast;fast.clear();bool use_fast=pipeline_fast_enabled && !ab_off("pipefast") && d.entry->definition.valid && p.definition->valid;
        bool memo=use_fast && pipe_memo && !ab_off("pipememo");
        if(memo){pipe_memo_fill(pipe_memo_next,&d.entry->definition,p.definition,p.pass,d.pipeline_layout,prim,p.samples,active_colors);
            if(pipe_memo_valid && !memcmp(&pipe_memo_next,&pipe_memo_key,sizeof pipe_memo_next)){pipeline.pipeline=pipe_memo_pipeline;++pipe_memo_hits;}else ++pipe_memo_misses;}
        if(use_fast && !pipeline.pipeline){uint64_t a=uint64_t(uintptr_t(&d.entry->definition)),b=uint64_t(uintptr_t(p.definition));uint32_t ids[4]={uint32_t(a),uint32_t(a>>32),uint32_t(b),uint32_t(b>>32)};
            static XbgPipelineKey fkey;fkey.count=0;fkey.valid=true;   // 16 KB: one static, graphics thread only
            if(xbg_graphics_pipeline_key(fkey,ci,{ids,2,true},{ids+2,2,true})){fast.assign(fkey.words,fkey.words+fkey.count);auto f=pipeline_fast.find(fast);if(f!=pipeline_fast.end()){pipeline.pipeline=f->second;++pipeline_fast_hits;}}else use_fast=false;}
        if(!pipeline.pipeline){XbgPipelineKey key;bool cacheable=xbg_graphics_pipeline_key(key,ci,d.entry->definition.view(),p.definition->view());pipeline_lookup(pipeline,key,cacheable,&ci,nullptr,async_skippable(attachments,ds));
            if(use_fast && cacheable && !pipeline.transient)pipeline_fast.emplace(fast,pipeline.pipeline);}
        if(memo && use_fast && pipeline.pipeline && !pipeline.transient){pipe_memo_key=pipe_memo_next;pipe_memo_pipeline=pipeline.pipeline;pipe_memo_valid=true;}}
    }   // [ETERNAL] !fast_hit
    // gfx-async-pipelines: this draw is skipped while its pipeline builds in the background
    if(!pipeline.pipeline)return;holes_diag_note(active_colors);   /* [ETERNAL fix2/holes] DM_GFX_HOLES_DIAG */
    // [ETERNAL] The window is [w0, w0+len) with len 60, or half the period when the period is 60 or less: a period <= 60 kept every
    // frame inside some window, so `fr >= w0+60` never came and nothing was printed. A window still unprinted when the next one
    // starts is printed then (pstat_win: the window being collected).
    if(pipe_stats){uint64_t fr=stats.presents.load();uint64_t w0=pstat_from;if(pstat_period && fr>=pstat_from)w0=pstat_from+(fr-pstat_from)/pstat_period*pstat_period;
        const uint64_t len=pstat_period && pstat_period<=60?std::max<uint64_t>(1,pstat_period/2):60;static uint64_t pstat_win=UINT64_MAX;
        auto flush=[&](uint64_t win){pstat_logged=true;std::vector<std::pair<VkPipeline,PstatUse>> v(pstat_use.begin(),pstat_use.end());std::sort(v.begin(),v.end(),[](const auto &a,const auto &b){return a.second.draws>b.second.draws;});
            for(size_t i=0;i<v.size() && i<(pstat_env?60:80);i++){xbg_logf("NVN PSTAT use pipeline=%p draws_per_frame=%.1f window=%llu+%llu what=%s",(void*)v[i].first,v[i].second.draws/double(len),(unsigned long long)win,(unsigned long long)len,v[i].second.what.c_str());
                if(pstat_env && pstat_done.insert(v[i].first).second)pstat_log(v[i].first,v[i].second.what.c_str());}
            pstat_use.clear();};
        if(fr>=w0 && fr<w0+len){if(pstat_win!=w0){if(pstat_win!=UINT64_MAX && !pstat_logged && !pstat_use.empty())flush(pstat_win);pstat_win=w0;pstat_logged=false;pstat_use.clear();}
            auto &u=pstat_use[pipeline.pipeline];++u.draws;if(u.what.empty())u.what=pstat_what()+" "+std::to_string(p.width)+"x"+std::to_string(p.height)+" "+raster_brief();}
        else if(fr>=w0+len && !pstat_logged && pstat_win==w0)flush(w0);}
    DRAW_MARK(4);   // [perf4] section boundary (DM_GFX_DRAW_PROFILE): time since the previous mark goes to section 4-1
    // Buffer copies precede the draw; original guest layout remains unchanged.
    static std::vector<std::pair<uint32_t,Buffer*>> vertex_buffers;vertex_buffers.clear();
    Buffer *ib=nullptr;VkIndexType index_type=VK_INDEX_TYPE_UINT16;
    {DRAW_SCOPE(VertexPrepare);
    // [ETERNAL snap-reasons] DM_GFX_SNAP_TRIM: how many vertices / instances this draw reads (0 = unknown: the whole bound range is copied, as before). Indexed draws need the max index (mode 2): the index snapshot is taken first then.
    uint64_t trim_vn=0,trim_in=0;if(!gi && quad_indices.empty() && snap_trim_mode()){
        if(!indexed){trim_vn=uint64_t(first)+uint64_t(count);trim_in=uint64_t(first_instance)+instances;}
        else if(indexed->instances>0 && indexed->base_instance>=0){trim_in=uint64_t(indexed->base_instance)+uint64_t(indexed->instances);
            if(snap_trim_mode()>=2 && (indexed->itype==1 || indexed->itype==2) && indexed->ibuf && count>0){index_type=indexed->itype==1?VK_INDEX_TYPE_UINT16:VK_INDEX_TYPE_UINT32;const size_t ibytes=size_t(count)*(1u<<indexed->itype);const bool pend=overlaps_pending(uint64_t(indexed->ibuf),ibytes);snap_site=2;ib=d.keep(snapshot(uint64_t(indexed->ibuf),ibytes));snap_site=0;
                if(ib->mapped && !pend){/* a pending GPU result's view maps bytes the GPU has not written yet: never scan those */++snap_trim_scans;snap_trim_scan_idx+=uint64_t(count);uint32_t mx=0;
                    if(indexed->itype==1){const uint16_t *q=static_cast<const uint16_t*>(ib->mapped);uint16_t m=0;for(int i=0;i<count;i++)m=std::max(m,q[i]);mx=m;}
                    else{const uint32_t *q=static_cast<const uint32_t*>(ib->mapped);uint32_t m=0;for(int i=0;i<count;i++)m=std::max(m,q[i]);mx=m;}
                    const int64_t top=int64_t(indexed->base_vertex)+int64_t(mx)+1;   // a restart-value maximum (all ones) or a non-positive top: keep the whole range
                    if(mx!=(indexed->itype==1?0xFFFFu:0xFFFFFFFFu) && top>0)trim_vn=uint64_t(top);}}}}
    for(auto &b:bindings){if(int(b.binding)==zero_binding){const uint32_t zero[4]={0};vertex_buffers.push_back({b.binding,d.keep(stream_buffer(sizeof(zero),zero,sizeof(zero)))});continue;}auto r=state.vb[b.binding];need(r.address && r.size,"Unbound vertex buffer");
        size_t vsz=r.size;if(trim_vn|trim_in){const uint64_t n=b.inputRate==VK_VERTEX_INPUT_RATE_INSTANCE?trim_in:trim_vn;uint32_t end=0;for(auto &a:attributes)if(a.binding==b.binding)end=std::max(end,a.offset+16);   // 16 = widest vertex attribute
            if(n && end){uint64_t want=(n-1)*b.stride+end;want=want<=4096?(want+255)&~uint64_t(255):(want+4095)&~uint64_t(4095);if(want<vsz){snap_trim_saved+=vsz-size_t(want);++snap_trim_binds;vsz=size_t(want);}else ++snap_trim_full;}else ++snap_trim_full;}
        snap_site=1;vertex_buffers.push_back({b.binding,d.keep(snapshot(r.address,vsz))});snap_site=0;}
    if(indexed && gi){need(indexed->itype==1 || indexed->itype==2,"GPU indirect index type");index_type=indexed->itype==1?VK_INDEX_TYPE_UINT16:VK_INDEX_TYPE_UINT32;ib=gi->index;}
    else if(indexed && !ib){need(indexed->itype>=0 && indexed->itype<=2 && indexed->instances>0 && indexed->base_instance>=0,"Invalid indexed draw");size_t bytes=size_t(count)*(1u<<indexed->itype);need(indexed->ibuf,"Unbound index buffer");if(indexed->itype==0){if(draw_detail)draw_timing.index(uint64_t(count));std::vector<uint16_t> expanded(count);const uint8_t *src=reinterpret_cast<const uint8_t*>(indexed->ibuf);for(int i=0;i<count;i++)expanded[i]=src[i];ib=d.keep(stream_buffer(expanded.size()*2,expanded.data(),expanded.size()*2));}else{index_type=indexed->itype==1?VK_INDEX_TYPE_UINT16:VK_INDEX_TYPE_UINT32;snap_site=2;ib=indexed==&quad_indexed?d.keep(stream_buffer(bytes,reinterpret_cast<void*>(indexed->ibuf),bytes)):d.keep(snapshot(uint64_t(indexed->ibuf),bytes));snap_site=0;}}
    } // VertexPrepare excludes capture, recording and storage writeback.
    if(capture.active){for(auto &v:vertex_buffers){char label[40];snprintf(label,sizeof(label),"vertex-stream%u",v.first);capture_log("VERTEX label=%s guest=%#llx bytes=%zu",label,(unsigned long long)state.vb[v.first].address,v.second->size);capture_data(label,v.second->mapped,v.second->size);}if(ib){capture_log("INDEX guest=%#llx vkType=%u bytes=%zu",(unsigned long long)indexed->ibuf,unsigned(index_type),ib->size);capture_data("index",ib->mapped,ib->size);}for(auto &input:d.capture_inputs)for(auto *output:p.images)if(input.original==output)capture_log("FEEDBACK input=%s serial=%llu",input.label.c_str(),(unsigned long long)output->source.serial);}
    DRAW_MARK(5);   // [perf4] section boundary (DM_GFX_DRAW_PROFILE): time since the previous mark goes to section 5-1
    VkQueryPool occlusion{};uint32_t occlusion_index=0;const bool counting=state.count_samples && !no_occlusion_queries && !ab_off("occ");
    const bool new_run=counting && (!occlusion_batch_enabled || ab_off("query") || !open_occlusion.cmd || open_pass.cmd!=c.command || open_pass.pass!=p.pass || open_pass.framebuffer!=p.framebuffer);
    if(new_run){need(cfg.enabled_core.occlusionQueryPrecise,"Precise samples-passed query disabled");occlusion_query(occlusion,occlusion_index);}   // a new pool ends the pass first
    if(open_pass.cmd!=c.command || open_pass.pass!=p.pass || open_pass.framebuffer!=p.framebuffer){end_open_pass();
#ifdef DM_GAME_ETERNAL
        if(d.entry && d.entry->pool)bindless::before_pass(c.command);   // [ETERNAL] a bindless draw may sample anything written before
#endif
        // Proven full overwrite: begin with the color-DONT_CARE twin; open_pass keeps p.pass, so later draws continue this pass.
        if(!gi && p.pass_noload && quad_indices.empty() && !ab_off("noload") && ui_uy==0 && ui_vs==1 && first_draw_covers(p,prim,first,count,indexed,vertex_buffers,ib,index_type)){VkRenderPass keep=p.pass;p.pass=p.pass_noload;begin_pass(p,c);p.pass=keep;++noload_passes;}
        else begin_pass(p,c);
        open_pass.cmd=c.command;open_pass.pass=p.pass;open_pass.framebuffer=p.framebuffer;open_pass.images=p.images;open_pass.depth_attached=state.rt.depth!=nullptr;for(auto *pi:p.images)if(pi->prior_write>barrier_seq)open_pass.dirty_begin=true;++perf.passes;}
    if(lazy_pending)lazy_clear_begin(p,c.command);   // [ETERNAL gpu-ports] the pending pass of a lazy clear (same pass and framebuffer): begin it, clears as load ops
    if(state.ds.dt || state.ds.st || state.bounds.enable)open_pass.depth_used=true;
    if(state.rt.depth && (state.ds.dw || state.ds.st))open_pass.depth_written=true;if(active_colors)open_pass.color_targets=true;
    if(new_run){end_occlusion_query();begin_occlusion_query(c.command,occlusion,occlusion_index);}
    BindCache &bc=bind_cache;if(!bind_cache_enabled || bc.cmd!=c.command || pipeline.transient){bc=BindCache{};bc.cmd=c.command;}
    if(bc.pipe!=pipeline.pipeline){vkCmdBindPipeline(c.command,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline.pipeline);bc.pipe=pipeline.pipeline;}else ++binds_skipped;
    {const uint32_t no=uint32_t(d.dynamic_offsets.size());
     if(bc.layout!=d.pipeline_layout || bc.set!=d.set || bc.noff!=no || no>32 || (no && memcmp(bc.off,d.dynamic_offsets.data(),no*4))){
        ++set_binds;set_bind_offsets+=no;
        if(bc.layout==d.pipeline_layout && bc.set==d.set){++set_binds_offsets_only;
            if(bc.noff==no && no<=32){unsigned changed=0;for(uint32_t k=0;k<no;k++)if(bc.off[k]!=d.dynamic_offsets[k]){++changed;++offset_changed_at[k];}++offset_changes[changed<9?changed:9];}}
        {VkDescriptorSet sets[2]={d.set,VK_NULL_HANDLE};uint32_t nsets=1;
#ifdef DM_GAME_ETERNAL
         if(d.entry && d.entry->pool){sets[1]=bindless::slot_set();nsets=2;}   // [ETERNAL] set 1: the slot's bindless pool mirror
#endif
         vkCmdBindDescriptorSets(c.command,VK_PIPELINE_BIND_POINT_GRAPHICS,d.pipeline_layout,0,nsets,sets,no,d.dynamic_offsets.data());}
        if(no<=32){bc.layout=d.pipeline_layout;bc.set=d.set;bc.noff=no;if(no)memcpy(bc.off,d.dynamic_offsets.data(),no*4);}else bc.noff=UINT32_MAX;}
     else ++binds_skipped;}
    // [DOOM] A viewport Vulkan cannot take (zero / negative size, depth range outside [0,1], non-finite) used to be fatal; DOOM
    // sets one now and then (a crash on 28.10 right after two gamepad buttons, menu / pause transition). Such a draw covers no pixels
    // on the Switch either: it is skipped (and logged a few times) instead of ending the game.
    VkViewport viewport{};
    if(xbg_nvn_viewport(&viewport,state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height*float(ui_vs),state.viewport.minDepth,state.viewport.maxDepth)!=0){
        static unsigned told=0;if(told++<8)xbg_logf("NVN draw skipped: invalid viewport x=%g y=%g w=%g h=%g depth %g..%g",state.viewport.x,state.viewport.y,state.viewport.width,state.viewport.height,state.viewport.minDepth,state.viewport.maxDepth);
        return;}
    if(taafix::lower_left()){viewport.y+=viewport.height;viewport.height=-viewport.height;}   // DM_GFX_TAA_FIX 2: NVN lower-left, NDC -1 -> row y
    need(viewport.width<=properties.limits.maxViewportDimensions[0] && std::fabs(viewport.height)<=properties.limits.maxViewportDimensions[1] && viewport.x>=properties.limits.viewportBoundsRange[0] && viewport.x+viewport.width<=properties.limits.viewportBoundsRange[1] && viewport.y>=properties.limits.viewportBoundsRange[0] && viewport.y<=properties.limits.viewportBoundsRange[1] && viewport.y+viewport.height>=properties.limits.viewportBoundsRange[0],"NVN viewport exceeds device bounds");
    if(!bc.has_vp || memcmp(&bc.vp,&viewport,sizeof viewport)){vkCmdSetViewport(c.command,0,1,&viewport);bc.vp=viewport;bc.has_vp=true;}else ++binds_skipped;
    VkRect2D sc=scissor(p);
    if(ui_uy>0 || ui_vs!=1){long so=g_ui_moff!=0?lround(ui_uy*p.height):0;int64_t y0=sc.offset.y<=0?0:sc.offset.y+so,y1=ui_vs!=1?int64_t(p.height):int64_t(sc.offset.y)+sc.extent.height+so;   // 剪裁跟着下移；从顶边起的不动（宿主上提的贴顶控件） | the scissor moves down with it; ones starting at the top edge stay (controls the host lifted to the top)
        if(y1>int64_t(p.height))y1=p.height;if(y1<y0)y1=y0;sc.offset.y=int32_t(y0);sc.extent.height=uint32_t(y1-y0);}
    if(!bc.has_sc || memcmp(&bc.sc,&sc,sizeof sc)){vkCmdSetScissor(c.command,0,1,&sc);bc.sc=sc;bc.has_sc=true;}else ++binds_skipped;
    for(auto &b:vertex_buffers){VkDeviceSize off=b.second->offset;if(b.first<16 && bc.vb[b.first]==b.second->buffer && bc.vbo[b.first]==off){++binds_skipped;continue;}
        vkCmdBindVertexBuffers(c.command,b.first,1,&b.second->buffer,&off);if(b.first<16){bc.vb[b.first]=b.second->buffer;bc.vbo[b.first]=off;}}
    if(gi){zc::pin_buffer(gi->args->buffer,c.command);if(gi->count)zc::pin_buffer(gi->count->buffer,c.command);if(gi->index)zc::pin_buffer(gi->index->buffer,c.command);}
    pass_prof_draw(c.command);
    const bool cond_gpu_draw=condr::gpu_begin(c.command);
    if(indexed){if(bc.ib!=ib->buffer || bc.ibo!=ib->offset || bc.it!=index_type){vkCmdBindIndexBuffer(c.command,ib->buffer,ib->offset,index_type);bc.ib=ib->buffer;bc.ibo=ib->offset;bc.it=index_type;}else ++binds_skipped;if(gi){if(gi->count)draw_indexed_indirect_count(c.command,gi->args->buffer,gi->args->offset,gi->count->buffer,gi->count->offset,gi->max_count,gi->stride);else vkCmdDrawIndexedIndirect(c.command,gi->args->buffer,gi->args->offset,1,gi->stride);}
        else vkCmdDrawIndexed(c.command,count,indexed->instances,0,indexed->base_vertex,indexed->base_instance);}
    else if(gi){if(gi->count)draw_indirect_count(c.command,gi->args->buffer,gi->args->offset,gi->count->buffer,gi->count->offset,gi->max_count,gi->stride);else vkCmdDrawIndirect(c.command,gi->args->buffer,gi->args->offset,1,gi->stride);}
    else vkCmdDraw(c.command,count,instances,first,first_instance);
    if(cond_gpu_draw)condr::gpu_end(c.command);
    DRAW_MARK(6);   // [perf4] section boundary (DM_GFX_DRAW_PROFILE): time since the previous mark goes to section 6-1
    mark_storage_images();
    for(unsigned st=0;st<5 && !storage_image_draw;st++)if(state.shader[st])for(auto &b:state.shader[st]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE){storage_image_draw=true;break;}
    // A capture writeback can retire the slot and clear d before the image readbacks; retain metadata and owners first.
    std::vector<Descriptors::InputImage> capture_inputs;std::vector<Descriptors::InputBuffer> capture_buffers;if(capture.active){capture_inputs=d.capture_inputs;capture_buffers=d.capture_buffers;}
    if(!occlusion_batch_enabled)end_occlusion_query();c.finish();++perf.draws;++pass_prof_draws;pass_prof_verts+=uint64_t(uint32_t(count))*instances;
    if(lazy_storage<0){const char *e=getenv("DM_GFX_LAZY_STORAGE");lazy_storage=e?atoi(e)!=0:1;}
    if(d.needs_writeback() && !capture.active && lazy_storage){storage_unbarriered=true;++lazy_storage_saved;for(auto &v:d.written)storage_dirty.push_back({v.first.first,v.first.first+v.first.second});if(storage_dirty.size()>4096)storage_dirty.clear(),storage_dirty.push_back({0,UINT64_MAX});last_writer=(state.shader[0]?state.shader[0]->key.substr(0,6):std::string("-"))+"/"+(state.shader[3]?state.shader[3]->key.substr(0,6):std::string("-"))+"/"+(state.shader[4]?state.shader[4]->key.substr(0,6):std::string("-"));}
    else if(d.needs_writeback() || capture.active){unsigned saved=cur_op;cur_op=62;end_open_pass();full_barrier(c.command);cur_op=saved;VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&barrier,0,nullptr,0,nullptr);}
    DRAW_MARK(7);
    {DRAW_SCOPE(Writeback);if(capture.active){if(d.needs_writeback())d.defer_writeback();capture_read_buffers(capture_buffers);}else d.defer_writeback();}stats.draws.fetch_add(1,std::memory_order_relaxed);DRAW_MARK(8);   // diagnostics only: a seq_cst add (LDADDAL) waits for every earlier store, ~2.7% of the render thread
    if(capture.active){capture_pass(p);for(auto &i:capture_inputs)capture_image(*i.image,i.has_view?&i.view:nullptr,i.label.c_str(),"post-draw",i.binding);capture.active=false;}
}
// 3D 画面加亮（iOS dm/gfx/nvn/nvn_mtl.m bright_lut 的 Vulkan 版；#112 vickwv fe7b655 在 Android 上做过同样的移植）：游戏每帧用
// 计算着色器 552f45c348a61b86 算色调映射的 32^3 调色表；那次派发之后把表拷一份，用 xbg_bright_lut.comp 按宿主 dm_bright_k() 给的
// 曝光 k 原地重写。k ≈ 1（局外、正午）不动。只碰 3D 世界：UI、文字、血球在色调映射之后才合成。
// 开关 gfx-bright / DM_GFX_BRIGHT（缺省开），A/B 目标 bright；DM_BRIGHT_K=<k>（宿主）固定曝光。
// 3D picture brightening (the Vulkan version of bright_lut in iOS dm/gfx/nvn/nvn_mtl.m; #112, vickwv fe7b655, ported the same idea
// to Android): every frame the game computes tone mapping's 32^3 color table with compute shader 552f45c348a61b86; after that
// dispatch the table is copied and rewritten in place by xbg_bright_lut.comp with the exposure k from the host's dm_bright_k().
// Nothing changes at k ~= 1 (out of game, noon). Only the 3D world changes: UI, text and the orbs are composited after tone mapping.
// Switch gfx-bright / DM_GFX_BRIGHT (on by default), A/B target bright; DM_BRIGHT_K=<k> (host) fixes the exposure.
namespace bright {
bool enabled=true,failed=false;uint64_t applied=0;float last_k=1;
VkDescriptorSetLayout set_layout{};VkPipelineLayout layout{};VkPipeline pipeline{};VkSampler sampler{};VkDescriptorPool pool{};
// 每个帧槽 8 套描述符：一帧里可能派发不止一次，录进命令缓冲的套在提交完成前不能再改
// 8 descriptor sets per frame slot: a frame may dispatch more than once, and a set recorded into a command buffer must not change before that submission completes
constexpr unsigned SETS=8;VkDescriptorSet sets[slot_max][SETS]{};unsigned used[slot_max]{};uint64_t used_serial[slot_max]{};
VkImage tmp{};VkDeviceMemory tmp_memory{};VkImageView tmp_view{};VkFormat tmp_format{};uint32_t tmp_w=0,tmp_h=0,tmp_d=0;bool tmp_general=false;
void shutdown(){
    if(tmp_view)vkDestroyImageView(cfg.device,tmp_view,nullptr);if(tmp)vkDestroyImage(cfg.device,tmp,nullptr);if(tmp_memory)vkFreeMemory(cfg.device,tmp_memory,nullptr);
    if(pipeline)vkDestroyPipeline(cfg.device,pipeline,nullptr);if(layout)vkDestroyPipelineLayout(cfg.device,layout,nullptr);if(pool)vkDestroyDescriptorPool(cfg.device,pool,nullptr);
    if(set_layout)vkDestroyDescriptorSetLayout(cfg.device,set_layout,nullptr);if(sampler)vkDestroySampler(cfg.device,sampler,nullptr);
    tmp_view={};tmp={};tmp_memory={};tmp_w=tmp_h=tmp_d=0;tmp_general=false;pipeline={};layout={};pool={};set_layout={};sampler={};for(auto &s:sets)for(auto &x:s)x={};for(unsigned i=0;i<slot_max;i++)used[i]=0,used_serial[i]=0;failed=false;
}
bool prepare(){
    if(pipeline)return true;
    if(!cfg.enabled_core.shaderStorageImageWriteWithoutFormat){xbg_logf("NVN bright: off (shaderStorageImageWriteWithoutFormat not enabled)");return false;}
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};si.magFilter=si.minFilter=VK_FILTER_LINEAR;si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_NEAREST;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK(vkCreateSampler(cfg.device,&si,nullptr,&sampler));
    VkDescriptorSetLayoutBinding b[2]{};b[0]={0,VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};b[1]={1,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=2;dl.pBindings=b;VK(vkCreateDescriptorSetLayout(cfg.device,&dl,nullptr,&set_layout));
    VkPushConstantRange push{VK_SHADER_STAGE_COMPUTE_BIT,0,4};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.setLayoutCount=1;li.pSetLayouts=&set_layout;li.pushConstantRangeCount=1;li.pPushConstantRanges=&push;
    VK(vkCreatePipelineLayout(cfg.device,&li,nullptr,&layout));
    VkDescriptorPoolSize sizes[2]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,slot_max*SETS},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,slot_max*SETS}};VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};pi.maxSets=slot_max*SETS;pi.poolSizeCount=2;pi.pPoolSizes=sizes;
    VK(vkCreateDescriptorPool(cfg.device,&pi,nullptr,&pool));
    VkDescriptorSetLayout layouts[slot_max*SETS];for(auto &l:layouts)l=set_layout;VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=pool;ai.descriptorSetCount=slot_max*SETS;ai.pSetLayouts=layouts;
    VK(vkAllocateDescriptorSets(cfg.device,&ai,&sets[0][0]));
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.codeSize=sizeof(xbg_bright_lut_cs);mi.pCode=xbg_bright_lut_cs;VkShaderModule module{};VK(vkCreateShaderModule(cfg.device,&mi,nullptr,&module));
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=module;ci.stage.pName="main";ci.layout=layout;
    VkResult r=vkCreateComputePipelines(cfg.device,pipeline_cache,1,&ci,nullptr,&pipeline);vkDestroyShaderModule(cfg.device,module,nullptr);
    if(r!=VK_SUCCESS){pipeline={};xbg_logf("NVN bright: off (compute pipeline result=%d)",int(r));return false;}
    xbg_logf("NVN bright: ready (color table rewrite, exposure from dm_bright_k)");return true;
}
bool prepare_tmp(const Image &lut){
    if(tmp && tmp_format==lut.fmt && tmp_w==lut.width && tmp_h==lut.height && tmp_d==lut.depth)return true;
    if(tmp){VkImage i=tmp;VkImageView v=tmp_view;VkDeviceMemory m=tmp_memory;retire_handle([i,v,m]{vkDestroyImageView(cfg.device,v,nullptr);vkDestroyImage(cfg.device,i,nullptr);vkFreeMemory(cfg.device,m,nullptr);});tmp={};tmp_view={};tmp_memory={};}
    VkFormatProperties fp{};vkGetPhysicalDeviceFormatProperties(cfg.physical,lut.fmt,&fp);
    if(!(fp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)){xbg_logf("NVN bright: off (color table format %d cannot be sampled linearly)",int(lut.fmt));return false;}
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ic.imageType=VK_IMAGE_TYPE_3D;ic.format=lut.fmt;ic.extent={lut.width,lut.height,lut.depth};ic.mipLevels=1;ic.arrayLayers=1;ic.samples=VK_SAMPLE_COUNT_1_BIT;
    ic.tiling=VK_IMAGE_TILING_OPTIMAL;ic.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;ic.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    if(vkCreateImage(cfg.device,&ic,nullptr,&tmp)!=VK_SUCCESS){tmp={};return false;}
    VkMemoryRequirements mr;vkGetImageMemoryRequirements(cfg.device,tmp,&mr);VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ma.allocationSize=mr.size;ma.memoryTypeIndex=memory_type(mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=tmp;vi.viewType=VK_IMAGE_VIEW_TYPE_3D;vi.format=lut.fmt;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    if(vkAllocateMemory(cfg.device,&ma,nullptr,&tmp_memory)!=VK_SUCCESS || vkBindImageMemory(cfg.device,tmp,tmp_memory,0)!=VK_SUCCESS || vkCreateImageView(cfg.device,&vi,nullptr,&tmp_view)!=VK_SUCCESS){
        if(tmp_view)vkDestroyImageView(cfg.device,tmp_view,nullptr);vkDestroyImage(cfg.device,tmp,nullptr);if(tmp_memory)vkFreeMemory(cfg.device,tmp_memory,nullptr);tmp={};tmp_view={};tmp_memory={};return false;}
    tmp_format=lut.fmt;tmp_w=lut.width;tmp_h=lut.height;tmp_d=lut.depth;tmp_general=false;
    xbg_logf("NVN bright: color table %ux%ux%u format=%d",tmp_w,tmp_h,tmp_d,int(tmp_format));return true;
}
// 计算着色器在储存图像槽上绑的那张图（调色表）；认不出返回 nullptr
// The image bound at the compute shader's storage image slot (the color table); nullptr when it cannot be identified
Image *bound_storage_image(){
    for(const auto &b:state.shader[5]->bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE && b.source==XBG_SOURCE_IMAGE && b.slot<16){
        int id=int(state.img[5][b.slot]&0xfffff);if(!id || (state.texture_pool.n>0 && id>=state.texture_pool.n))return nullptr;
        auto pool=textures.find(pool_key(&state.texture_pool));auto &table=pool==textures.end()?legacy_textures:pool->second;auto tex=table.find(id);if(tex==table.end())return nullptr;
        return &get_image(&tex->second.texture,true);}
    return nullptr;
}
// 在调色表那次派发之后、同一个非绘制命令段里调用（前后都有全屏障）
// Called after the color table's dispatch, inside the same non-draw command span (full barriers before and after)
void after_dispatch(Commands &c){
    if(!enabled || failed || !dm_bright_k || state.shader[5]->key.compare(0,16,"552f45c348a61b86") || ab_off("bright"))return;
    float k=dm_bright_k();last_k=k;if(!(k>1.005f))return;if(k>4.0f)k=4.0f;
    Image *lut=bound_storage_image();
    if(!lut || lut->depth<2 || lut->levels!=1 || lut->aspects!=VK_IMAGE_ASPECT_COLOR_BIT || !(lut->usage&VK_IMAGE_USAGE_STORAGE_BIT) || !(lut->usage&VK_IMAGE_USAGE_TRANSFER_SRC_BIT)){
        static bool told=false;if(!told){told=true;xbg_logf("NVN bright: color table not recognised (image=%p), not brightening",(void*)lut);}return;}
    if(!prepare() || !prepare_tmp(*lut)){failed=true;return;}
    unsigned si=unsigned(&recording_slot()-slots);if(used_serial[si]!=slot_serial){used_serial[si]=slot_serial;used[si]=0;}
    if(used[si]>=SETS)return;VkDescriptorSet set=sets[si][used[si]++];
    VkCommandBuffer cmd=c.command;
    if(lut->layout!=VK_IMAGE_LAYOUT_GENERAL)lut->transition(cmd,VK_IMAGE_LAYOUT_GENERAL);
    if(!tmp_general){VkImageMemoryBarrier t{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};t.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;t.newLayout=VK_IMAGE_LAYOUT_GENERAL;t.image=tmp;t.srcQueueFamilyIndex=t.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
        t.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};t.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&t);tmp_general=true;}
    full_barrier(cmd);
    VkImageCopy region{};region.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};region.dstSubresource=region.srcSubresource;region.extent={lut->width,lut->height,lut->depth};
    vkCmdCopyImage(cmd,lut->image,VK_IMAGE_LAYOUT_GENERAL,tmp,VK_IMAGE_LAYOUT_GENERAL,1,&region);
    full_barrier(cmd);
    VkDescriptorImageInfo ii[2]{};ii[0]={sampler,tmp_view,VK_IMAGE_LAYOUT_GENERAL};ii[1]={VK_NULL_HANDLE,lut->view(nullptr,false,true),VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2]{};for(int i=0;i<2;i++){w[i].sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;w[i].dstSet=set;w[i].dstBinding=uint32_t(i);w[i].descriptorCount=1;w[i].descriptorType=i?VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;w[i].pImageInfo=&ii[i];}
    vkUpdateDescriptorSets(cfg.device,2,w,0,nullptr);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&set,0,nullptr);vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,4,&k);
    vkCmdDispatch(cmd,(lut->width+3)/4,(lut->height+3)/4,(lut->depth+3)/4);
    full_barrier(cmd);
    ++applied;
}
}
const Buffer *dispatch_indirect=nullptr;   // [DOOM] DispatchComputeIndirect whose arguments are pending GPU results (see gpu_indirect_try)
// [ETERNAL gpu-sync] DM_GFX_DISPATCH_LAZY (read once, default 0 = every dispatch is fenced by two full barriers and a COMPUTE->HOST barrier, as before):
//  1: the COMPUTE->HOST barrier is recorded only for a dispatch that writes back (or binds a storage image / is captured); a fence wait
//     already makes device writes visible to the host, and a dispatch without a writeback has nothing the host reads.
//  2: also no full barriers around a buffer-only dispatch (no storage image, no GPU-computed arguments, no capture, no storage-chained
//     buffer): its outputs are fresh readback buffers, so the only hazards are reads of earlier GPU results, which the draw path already
//     orders lazily (view_writeback / storage_unbarriered) and images (prepare_read). A dispatch that chains onto a previous result in place
//     gets the full barrier after all.
int dispatch_lazy_mode(){static int m=-1;if(m<0){const char *e=getenv("DM_GFX_DISPATCH_LAZY");m=e && *e?atoi(e):0;xbg_logf("NVN DM_GFX_DISPATCH_LAZY=%d (0 off, 1 COMPUTE->HOST barrier only for writeback dispatches, 2 also no full barriers around buffer-only dispatches)",m);}return m;}
bool dispatch_buffers_only(const Shader &sh){for(const auto &b:sh.bindings)if(b.type==VK_DESCRIPTOR_TYPE_STORAGE_IMAGE)return false;return true;}
void dispatch(const p_dispatch &p){
    if(missing_program){if(!(missing_program_skips++&(missing_program_skips-1)))xbg_logf("draws/dispatches skipped for missing shader bundles: %llu",(unsigned long long)missing_program_skips);return;}
    flk::init();if(flk::diag)++flk::disp;if(storage_unbarriered){if(flk::diag)++flk::disp_unbar;if(flk::barrier>0){end_open_pass();full_barrier(slots[slot_index].cmd);++flk::flushes;}}   // [ETERNAL light-flicker]
    preflight_cpu_reads();
    INDLOGK(4,"NVN IND dispatch cs=%.16s %dx%dx%d indirect=%d",state.shader[5]?state.shader[5]->key.c_str():"-",p.x,p.y,p.z,dispatch_indirect!=nullptr);
    if(draw_log_fp)fprintf(draw_log_fp,"DISPATCH %u cs=%s %dx%dx%d\n",draw_log_n++,state.shader[5]?state.shader[5]->key.c_str():"-",p.x,p.y,p.z);CPU_SCOPE(Dispatch);provenance_log("DISPATCH shader=%s",state.shader[5]?state.shader[5]->key.c_str():"null");need(state.shader[5],"Dispatch has no genuine compute shader");need(p.x>=0 && p.y>=0 && p.z>=0,"Negative compute dispatch");if(!p.x||!p.y||!p.z)return;if(pipeguard::skipped(state.shader[5]->key))return;need(uint32_t(p.x)<=properties.limits.maxComputeWorkGroupCount[0] && uint32_t(p.y)<=properties.limits.maxComputeWorkGroupCount[1] && uint32_t(p.z)<=properties.limits.maxComputeWorkGroupCount[2],"Compute dispatch exceeds device limit");
    // Only an explicit unmatched CS prefix can begin a compute capture. This is
    // inside dispatch(), AFTER OP_COUNT_+2 selected GPU indirect execution; setting
    // capture.active in its caller would force the diagnostic onto the CPU path.
    const bool capture_compute=capture.trace && !capture.match.empty() && !capture.matched &&
        !std::strncmp(state.shader[5]->key.c_str(),capture.match.c_str(),capture.match.size()) &&
        capture_begin("dispatch",stats.presents,state.shader[5]->key.c_str());
    if(capture_compute)capture_log("DISPATCH cs=%s indirect=%u suppliedXYZ=%d,%d,%d dimensions=%s",state.shader[5]->key.c_str(),dispatch_indirect!=nullptr,p.x,p.y,p.z,dispatch_indirect?"see-pre-dispatch-indirect-args":"direct");
    // active would disable storage-chain and prior-slot pro-copy fast paths in
    // descriptors_build. Collect actual bindings without changing that choice.
    if(capture_compute){capture.active=false;capture_compute_collect_buffers=true;}
#ifdef DM_GAME_ETERNAL
    if(bindless::uses(true))bindless::sync(recording_slot().cmd,true);   // [ETERNAL] as in draw(): sync before taking the command buffer
#endif
    const int lazy_mode=dispatch_lazy_mode();const bool storage_image_cs=!dispatch_buffers_only(*state.shader[5]);
    const bool lazy=lazy_mode>=2 && !capture_compute && !capture.active && !dispatch_indirect && !storage_image_cs;const uint64_t chained0=storage_chained;
    Commands c(false,__builtin_LINE(),lazy);Descriptors &d=descriptors_stable(c,true);
#ifdef DM_GAME_ETERNAL
    {VkCommandBuffer now=recording_slot().cmd;if(now!=c.command){static unsigned n=0;if(n++<8)xbg_logf("NVN dispatch: descriptors() ended the submission (cb %p -> %p); recording into the new one",(void*)c.command,(void*)now);c.command=now;full_barrier(c.command);}}
#endif
    if(lazy){if(storage_chained!=chained0 && storage_unbarriered){full_barrier(c.command);++disp_lazy_chain;}else ++disp_lazy;}   // an in-place chain reads the previous dispatch's output: that barrier stays
    if(capture_compute){capture_compute_collect_buffers=false;capture.active=true;}
VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=state.shader[5]->module;ci.stage.pName="main";ci.layout=d.pipeline_layout;PipelineLease pipeline;{CPU_SCOPE(Pipeline);XbgPipelineKey key;bool cacheable=xbg_compute_pipeline_key(key,ci,d.entry->definition.view());pipeline_lookup(pipeline,key,cacheable,nullptr,&ci);}if(!pipeline.pipeline){c.finish();if(capture_compute){capture_log("SKIP phase=dispatch reason=pipeline-unavailable");capture.active=false;}return;}
    ComputeCapture capture_batch;
    if(capture_compute){
        if(dispatch_indirect){std::vector<Descriptors::InputBuffer> args{{dispatch_indirect->buffer,dispatch_indirect->offset,12,dispatch_indirect->size,"indirect-args"}};capture_compute_stage(capture_batch,c.command,args,"pre-dispatch");}
        capture_compute_stage(capture_batch,c.command,d.capture_buffers,"pre-dispatch");
    }
    vkCmdBindPipeline(c.command,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline.pipeline);
    {VkDescriptorSet sets[2]={d.set,VK_NULL_HANDLE};uint32_t nsets=1;
#ifdef DM_GAME_ETERNAL
     if(d.entry && d.entry->pool){sets[1]=bindless::slot_set();nsets=2;}   // [ETERNAL] set 1: bindless pool mirror (Commands already fenced the dispatch)
#endif
     vkCmdBindDescriptorSets(c.command,VK_PIPELINE_BIND_POINT_COMPUTE,d.pipeline_layout,0,nsets,sets,uint32_t(d.dynamic_offsets.size()),d.dynamic_offsets.data());}int prof_dispatch=pass_prof_compute_begin(c.command,p);if(dispatch_indirect)vkCmdDispatchIndirect(c.command,dispatch_indirect->buffer,dispatch_indirect->offset);else vkCmdDispatch(c.command,p.x,p.y,p.z);
    if(capture_compute)capture_compute_stage(capture_batch,c.command,d.capture_buffers,"post-dispatch");
    mark_storage_images();pass_prof_complete(c.command,prof_dispatch);bright::after_dispatch(c);
    if(lazy){   // like the draw path: the writes are ordered when something reads them (view_writeback), the host sees them after the fence
        if(d.needs_writeback()){storage_unbarriered=true;for(auto &v:d.written)storage_dirty.push_back({v.first.first,v.first.first+v.first.second});if(storage_dirty.size()>4096)storage_dirty.clear(),storage_dirty.push_back({0,UINT64_MAX});last_writer="cs";cs_unbarriered=true;}}
    else if(lazy_mode<1 || d.needs_writeback() || capture_compute || capture.active || storage_image_cs){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;b.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&b,0,nullptr,0,nullptr);}
    else ++disp_host_gated;
    c.finish();++perf.dispatches;d.defer_writeback();++stats.dispatches;
    if(capture_compute){capture_compute_export(capture_batch);capture.active=false;}
}

struct MaskedClear {
    VkShaderModule vs{},fs{};VkPipelineLayout layout{};VkPipeline pipeline{};
    ~MaskedClear(){if(pipeline)vkDestroyPipeline(cfg.device,pipeline,nullptr);if(layout)vkDestroyPipelineLayout(cfg.device,layout,nullptr);if(fs)vkDestroyShaderModule(cfg.device,fs,nullptr);if(vs)vkDestroyShaderModule(cfg.device,vs,nullptr);}
    void prepare(const Pass &p,int attachment,int scalar,uint32_t cm,uint32_t sm,uint32_t reference){
        VkShaderModuleCreateInfo si{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};si.codeSize=sizeof(xbg_clear_vs);si.pCode=xbg_clear_vs;VK(vkCreateShaderModule(cfg.device,&si,nullptr,&vs));
        if(cm){const uint32_t *words=scalar==1?xbg_clear_fs_sint:scalar==2?xbg_clear_fs_uint:xbg_clear_fs_float;size_t bytes=scalar==1?sizeof(xbg_clear_fs_sint):scalar==2?sizeof(xbg_clear_fs_uint):sizeof(xbg_clear_fs_float);std::vector<uint32_t> patched(words,words+bytes/4);patched[xbg_clear_fs_location_word]=uint32_t(attachment);si.codeSize=bytes;si.pCode=patched.data();VK(vkCreateShaderModule(cfg.device,&si,nullptr,&fs));}
        VkPushConstantRange push{VK_SHADER_STAGE_FRAGMENT_BIT,0,16};VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};li.pushConstantRangeCount=cm?1:0;li.pPushConstantRanges=cm?&push:nullptr;VK(vkCreatePipelineLayout(cfg.device,&li,nullptr,&layout));
        VkPipelineShaderStageCreateInfo stages[2]{};for(int i=0;i<(cm?2:1);i++){stages[i].sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;stages[i].stage=i?VK_SHADER_STAGE_FRAGMENT_BIT:VK_SHADER_STAGE_VERTEX_BIT;stages[i].module=i?fs:vs;stages[i].pName="main";}
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};vp.viewportCount=vp.scissorCount=1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};rs.polygonMode=VK_POLYGON_MODE_FILL;rs.cullMode=VK_CULL_MODE_NONE;rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE;rs.lineWidth=1;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};ms.rasterizationSamples=p.samples;
        VkPipelineColorBlendAttachmentState color{};VkPipelineDepthStencilStateCreateInfo ds{};need(xbg_masked_clear_state(cm,sm,reference,&color,&ds)==0,"Invalid masked clear state");
        // Every other subpass color slot is UNUSED. Identical states across all
        // slots avoid any dependency on the optional independentBlend feature.
        std::vector<VkPipelineColorBlendAttachmentState> colors(p.color_slots,color);VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};blend.attachmentCount=colors.size();blend.pAttachments=colors.data();
        VkDynamicState dyn[2]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};dynamic.dynamicStateCount=2;dynamic.pDynamicStates=dyn;
        VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};ci.stageCount=cm?2:1;ci.pStages=stages;ci.pVertexInputState=&vi;ci.pInputAssemblyState=&ia;ci.pViewportState=&vp;ci.pRasterizationState=&rs;ci.pMultisampleState=&ms;ci.pDepthStencilState=&ds;ci.pColorBlendState=&blend;ci.pDynamicState=&dynamic;ci.layout=layout;ci.renderPass=p.pass;
        VK(vkCreateGraphicsPipelines(cfg.device,pipeline_cache,1,&ci,nullptr,&pipeline));
    }
    void encode(Commands &c,const Pass &p,const VkRect2D &rect,const void *color){
        bind_cache_reset();VkViewport viewport{0,0,float(p.width),float(p.height),0,1};vkCmdBindPipeline(c.command,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline);vkCmdSetViewport(c.command,0,1,&viewport);vkCmdSetScissor(c.command,0,1,&rect);
        if(color)vkCmdPushConstants(c.command,layout,VK_SHADER_STAGE_FRAGMENT_BIT,0,16,color);vkCmdDraw(c.command,3,1,0,0);
    }
};
void clear_attachment(const p_clear_color *color,const p_clear_ds *depth,int scalar=0){preflight_cpu_reads();
    VkClearAttachment a{};uint32_t cm=0,sm=0;bool partial=false;p_clear_color converted{};
    if(color){
        need(color->index>=0 && color->index<state.rt.n && state.rt.color[color->index],"Clear color attachment missing");need((uint32_t(color->mask)&~15u)==0,"Invalid color clear mask");cm=uint32_t(color->mask);
        Image &target=get_image(state.rt.color[color->index],false);const view_t *view=state.rt.has_cview[color->index]?&state.rt.cview[color->index]:nullptr;
        VkFormat viewed=target.view_format(view);static unsigned notes=0;if(notes++<8){uint32_t bits[4];memcpy(bits,color->rgba,16);xbg_logf("NVN clear-value attachment input=%d nvn=%#x view=%#x vk=%u mask=%#x bits=%08x/%08x/%08x/%08x",scalar,target.source.d.format,view&&view->set_format?view->format:target.source.d.format,unsigned(viewed),cm,bits[0],bits[1],bits[2],bits[3]);}VkClearColorValue value{};int converted_scalar=xbg_clear_value(viewed,scalar,color->rgba,&value);
        if(converted_scalar<0)xbg_fatalf("Color clear conversion failed nvn=%#x vk=%u input=%d rc=%d",target.source.d.format,unsigned(viewed),scalar,converted_scalar);
        converted=*color;memcpy(converted.rgba,&value,16);color=&converted;scalar=converted_scalar;
        if(cm)a.aspectMask=VK_IMAGE_ASPECT_COLOR_BIT;a.colorAttachment=color->index;memcpy(&a.clearValue.color,color->rgba,16);partial=cm && cm!=15;
    }else{
        need(state.rt.depth,"Clear depth attachment missing");sm=uint32_t(depth->stencil_mask)&255;
        VkImageAspectFlags requested=(depth->depth_mask?VK_IMAGE_ASPECT_DEPTH_BIT:0)|(sm?VK_IMAGE_ASPECT_STENCIL_BIT:0);need((aspect(state.rt.depth->d.format)&requested)==requested,"Clear requests absent depth/stencil aspect");
        if(depth->depth_mask){need(depth->depth>=0 && depth->depth<=1,"Depth clear value outside normalized range");a.aspectMask|=VK_IMAGE_ASPECT_DEPTH_BIT;}
        partial=sm && sm!=255;if(sm && !partial)a.aspectMask|=VK_IMAGE_ASPECT_STENCIL_BIT;a.clearValue.depthStencil={depth->depth,uint32_t(depth->stencil)&255};
    }
    if(!a.aspectMask && !partial)return;
    // Full (unmasked) clears are recorded inside the draw render pass of the
    // current targets, so a clear and the draws after it share one pass.
    if(!partial && a.aspectMask && !capture.trace && !provenance_file){
        const tex_t *t0=color?state.rt.color[color->index]:state.rt.depth;Image &ti=get_image(t0,false);
        const view_t *tv=color?(state.rt.has_cview[color->index]?&state.rt.cview[color->index]:nullptr):(state.rt.has_dview?&state.rt.dview:nullptr);
        uint32_t lvl=tv && tv->set_levels?tv->base_level:0;uint32_t cw=std::max(1u,ti.width>>lvl),ch=std::max(1u,ti.height>>lvl);VkRect2D keep{};
        bool needs_preserve=lvl<ti.levels && xbg_clear_rectangle(cw,ch,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,&keep)==0 && xbg_clear_requires_preserve(ti.levels,ti.layers,cw,ch,&keep,false,ti.aspects,a.aspectMask)!=0;
        if(!needs_preserve || ti.gpu_written || ti.uploaded){
            Commands c(true);Pass p;
            if(create_pass(p,c,-1,false,true)){
                // [ETERNAL gpu-ports, from DOOM 2016 r3] DM_GFX_LAZY_CLEAR: a clear of the whole framebuffer that would begin its own pass keeps it pending (see lazy_pending)
                VkClearRect r{scissor(p),0,1};const bool whole=r.rect.offset.x==0 && r.rect.offset.y==0 && r.rect.extent.width==p.width && r.rect.extent.height==p.height;
                const bool lazy=lazy_clear_on && whole && !ab_off("lazyclear") && lazy_clear_known(p);
                if(open_pass.cmd!=c.command || open_pass.pass!=p.pass || open_pass.framebuffer!=p.framebuffer){end_open_pass();if(lazy)lazy_clear_open(p);else begin_pass(p,c);open_pass.cmd=c.command;open_pass.pass=p.pass;open_pass.framebuffer=p.framebuffer;open_pass.images=p.images;open_pass.depth_attached=state.rt.depth!=nullptr;++perf.passes;}
                // with DM_GFX_LAZY_CLEAR a stencil-only clear no longer counts as a depth clear for the depth-feedback shortcut (prepare_read): the depth aspect keeps
                // its contents; a packed D24S8 counts it as a depth/stencil write instead.
                if(depth){open_pass.depth_used=true;if(!lazy_clear_on || (a.aspectMask&VK_IMAGE_ASPECT_DEPTH_BIT))open_pass.depth_cleared=true;else if(ti.fmt==VK_FORMAT_D24_UNORM_S8_UINT)open_pass.depth_written=true;}
                if(lazy_pending){if(whole){lazy_clear_add(a);++perf.folded_clears;return;}lazy_clear_flush();}   // a partial clear: the pending pass begins the old way first
                if(r.rect.extent.width && r.rect.extent.height){vkCmdClearAttachments(c.command,1,&a,1,&r);++gp_clear_att;}
                ++perf.folded_clears;return;
            }
        }
    }
    if(capture_begin(color?"clear-color":"clear-depth-stencil",stats.presents))capture_log("CLEAR target=%d scalar=%d colorMask=%u stencilMask=%u partial=%u rgba=%g,%g,%g,%g",color?color->index:-1,scalar,cm,sm,unsigned(partial),color?color->rgba[0]:0.f,color?color->rgba[1]:0.f,color?color->rgba[2]:0.f,color?color->rgba[3]:0.f);
    const tex_t *target=color?state.rt.color[color->index]:state.rt.depth;Image &target_image=get_image(target,false);
    const view_t *target_view=color?(state.rt.has_cview[color->index]?&state.rt.cview[color->index]:nullptr):(state.rt.has_dview?&state.rt.dview:nullptr);
    uint32_t clear_level=target_view && target_view->set_levels?target_view->base_level:0;need(clear_level<target_image.levels,"Clear mip outside image");
    uint32_t clear_width=std::max(1u,target_image.width>>clear_level),clear_height=std::max(1u,target_image.height>>clear_level);VkRect2D preserve_rect{};
    need(xbg_clear_rectangle(clear_width,clear_height,state.scissor.offset.x,state.scissor.offset.y,state.scissor.extent.width,state.scissor.extent.height,&preserve_rect)==0,"Invalid clear scissor");
    bool preserve=xbg_clear_requires_preserve(target_image.levels,target_image.layers,clear_width,clear_height,&preserve_rect,partial,target_image.aspects,a.aspectMask)!=0;
    // LOAD preserves actual previous contents only after importing CPU-backed
    // storage on first use; never mark gpu_written before this preservation.
    if(preserve){need(target_image.samples==VK_SAMPLE_COUNT_1_BIT || target_image.gpu_written,"Partial clear of uninitialized CPU multisample storage unsupported");get_image(target,true);}
    // 后端合成的 masked-clear draw 不属于游戏遮挡计数；非 draw 的 Commands 随后也结束 pass。
    // Backend-generated masked-clear draws do not contribute to the game's occlusion count; the non-draw Commands then ends the pass.
    end_occlusion_query();
    Commands c;Pass p;create_pass(p,c,color?color->index:-1,depth!=nullptr);VkClearRect r{scissor(p),0,1};auto masked_object=std::make_shared<MaskedClear>();MaskedClear &masked=*masked_object;retire_object(masked_object);
    bool area=r.rect.extent.width && r.rect.extent.height;
    if(partial && area)masked.prepare(p,color?color->index:-1,scalar,cm,color?0:sm,color?0:uint32_t(depth->stencil));
    begin_pass(p,c);
    if(area){
        if(!color && a.aspectMask)vkCmdClearAttachments(c.command,1,&a,1,&r);
        if(partial)masked.encode(c,p,r.rect,color?color->rgba:nullptr);
        else if(color)vkCmdClearAttachments(c.command,1,&a,1,&r);
    }
    vkCmdEndRenderPass(c.command);pass_prof_end(c.command);c.finish(); // transient pipeline/modules stay alive through this fence
    if(capture.active){capture_pass(p,"post-clear");capture.active=false;}
}
void region_check(const Image &im,uint32_t level,uint32_t layer,const NVNcopyRegion &r){
    need(level<im.levels && layer<im.layers && r.xoffset>=0 && r.yoffset>=0 && r.zoffset>=0 && r.width>0 && r.height>0 && r.depth>0,"Invalid texture copy region");
    bool volume=im.source.d.target==2;uint64_t zlimit=volume?std::max(1u,im.depth>>level):im.layers;
    need(uint64_t(r.xoffset)+r.width<=std::max(1u,im.width>>level) && uint64_t(r.yoffset)+r.height<=std::max(1u,im.height>>level) && uint64_t(volume?0:layer)+r.zoffset+r.depth<=zlimit,"Texture copy region exceeds image");
}
VkImageSubresourceLayers copy_layers(const Image &im,uint32_t level,uint32_t layer,const NVNcopyRegion &r){return {im.aspects,level,im.source.d.target==2?0:layer+uint32_t(r.zoffset),im.source.d.target==2?1:uint32_t(r.depth)};}
VkOffset3D copy_offset(const Image &im,const NVNcopyRegion &r){return {r.xoffset,r.yoffset,im.source.d.target==2?r.zoffset:0};}
VkExtent3D copy_extent(const Image &im,const NVNcopyRegion &r){return {uint32_t(r.width),uint32_t(r.height),im.source.d.target==2?uint32_t(r.depth):1};}
// Buffer->texture copies write the texture's pool storage on Switch. Mirror that
// into guest memory (block-linear) so the texture stays CPU-authoritative: later
// CPU streaming writes into the same storage keep being detected and uploaded.
bool guest_texture_write(const tex_t *t,unsigned level,unsigned layer,const NVNcopyRegion &r,const uint8_t *src,size_t row,size_t image_stride){
    uint32_t row_bytes,rows,slices,bpb;uint64_t base;unsigned th,td;
    if(!t->mem || r.width<=0 || r.height<=0 || r.depth<=0 || r.xoffset<0 || r.yoffset<0 || r.zoffset<0)return false;
    if(nvn_deswizzle_geom(&t->d,level,layer,&row_bytes,&rows,&slices,&base,&th,&td,&bpb))return false;
    int bw=1,bh=1;if(!nvn_fmt_bpb(t->d.format,&bw,&bh) || r.xoffset%bw || r.yoffset%bh)return false;
    uint32_t bx0=r.xoffset/bw,by0=r.yoffset/bh,nbx=(r.width+bw-1)/bw,nby=(r.height+bh-1)/bh;
    if(uint64_t(bx0+nbx)*bpb>row_bytes || by0+nby>rows || row<size_t(nbx)*bpb)return false;
    bool volume=t->d.target==2;if(volume?uint32_t(r.zoffset+r.depth)>slices:layer+uint32_t(r.zoffset+r.depth)>t->L.layers)return false;
    for(int k=0;k<r.depth;k++){
        uint64_t b=base;uint32_t z=0;
        if(volume)z=uint32_t(r.zoffset+k);
        else{uint32_t a,b2,c,d2;uint64_t lb;unsigned h1,h2;if(nvn_deswizzle_geom(&t->d,level,layer+uint32_t(r.zoffset+k),&a,&b2,&c,&lb,&h1,&h2,&d2))return false;b=lb;}
        for(uint32_t y=0;y<nby;y++)for(uint32_t x=0;x<nbx;x++){
            uint64_t at=b+nvn_bl_offset((bx0+x)*bpb,by0+y,z,row_bytes,rows,th,td);if(at+bpb>t->L.size)return false;
            memcpy(t->mem+at,src+size_t(k)*image_stride+size_t(y)*row+size_t(x)*bpb,bpb);
        }
    }
    return true;
}
void copy_texture_buffer(const p_copy_b2t &request,bool to_buffer){preflight_cpu_reads();
    need(request.tex,"Null buffer image texture");
    tex_t stable=*request.tex;p_copy_b2t p=request;p.tex=&stable;
    // 同步必须先于Image映射/引用；深度拆平面、BC解码和颜色复制随后才可读源字节。
    // Synchronize before acquiring any Image mapping/reference; depth-plane splitting, BC decoding and color copying may read source bytes only afterwards.
    if(p.tex->mem && p.tex->L.size)cpu_access(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size,9);
    if(!to_buffer){
        int bw=1,bh=1;int bpb=nvn_fmt_bpb(p.tex->d.format,&bw,&bh);xbg_depth_format depth;
        if(xbg_depth_format_info(p.tex->d.format,&depth)==0){bw=bh=1;bpb=int(depth.packed_bytes);}
        size_t row,image,bytes;
        need(bpb>0 && nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,bw,bh,bpb,state.copy_stride,state.copy_image_stride,&row,&image,&bytes) && bytes<=256ull*1024*1024,"Invalid buffer image CPU read range");
        cpu_access(p.src,bytes,9);
    }
    Image &im=get_image(p.tex,to_buffer);
    if(p.has_view && p.view.set_format)(void)im.view_format(&p.view);
    if(im.samples!=VK_SAMPLE_COUNT_1_BIT || (im.decoded&&to_buffer))   // 原生BC在下方独立读回 | Native BC reads back in its own branch below
        xbg_fatalf("NVN %s format=%#x samples=%u region=%d,%d,%d:%dx%dx%d needs %s",to_buffer?"CopyTextureToBuffer":"CopyBufferToTexture",p.tex->d.format,uint32_t(im.samples),p.r.xoffset,p.r.yoffset,p.r.zoffset,p.r.width,p.r.height,p.r.depth,im.decoded?"compressed readback encoding":"depth/stencil or multisample packing");
    need((p.flags&~NVN_COPY_FLAGS_ENGINE_2D_BIT)==0,"Buffer/texture copy flags not implemented");
    uint32_t level=p.has_view&&p.view.set_levels?p.view.base_level:0,layer=p.has_view&&p.view.set_layers?p.view.min_layer:0;region_check(im,level,layer,p.r);need(p.src,"Null buffer image copy address");
    bool full_destination=xbg_copy_is_full({im.width,im.height,im.source.d.target==2?im.depth:im.layers,im.levels,level,layer,p.r.xoffset,p.r.yoffset,p.r.zoffset,p.r.width,p.r.height,p.r.depth})!=0;
    if(!to_buffer && !full_destination)get_image(p.tex,true);

    if(im.aspects!=VK_IMAGE_ASPECT_COLOR_BIT){
        xbg_depth_format f;need(xbg_depth_format_info(p.tex->d.format,&f)==0,"Unknown NVN depth copy format");
        size_t row,image,bytes;
        need(nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,1,1,f.packed_bytes,state.copy_stride,state.copy_image_stride,&row,&image,&bytes) && row%f.packed_bytes==0 && bytes<=256ull*1024*1024,"Invalid packed depth copy stride/extent");
        need(p.src<=UINT64_MAX-bytes,"Depth copy address overflow");
        std::vector<uint8_t> planes;std::vector<VkBufferImageCopy> copies;VkBufferImageCopy region{};
        region.imageSubresource=copy_layers(im,level,layer,p.r);region.imageOffset=copy_offset(im,p.r);region.imageExtent=copy_extent(im,p.r);
        append_depth_planes(planes,copies,p.tex->d.format,p.r.width,p.r.height,p.r.depth,
            to_buffer?nullptr:reinterpret_cast<const void*>(p.src),bytes,row,image,region);
        Buffer staging=to_buffer?readback_buffer(planes.size()):stream_buffer(planes.size(),planes.data(),planes.size(),false);for(auto &copy:copies)copy.bufferOffset+=staging.offset;
        Commands command;im.transition(command.command,to_buffer?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        if(to_buffer)vkCmdCopyImageToBuffer(command.command,im.image,im.layout,staging.buffer,copies.size(),copies.data());
        else vkCmdCopyBufferToImage(command.command,staging.buffer,im.image,im.layout,copies.size(),copies.data());
        im.transition(command.command,VK_IMAGE_LAYOUT_GENERAL);command.finish();
        if(to_buffer){
            gpu_sync(perf.sync_readback);staging.invalidate();invalidate_cpu_range(p.src,bytes);const uint8_t *dp=nullptr,*sp=nullptr;
            for(auto &r:copies){if(r.imageSubresource.aspectMask==VK_IMAGE_ASPECT_DEPTH_BIT)dp=static_cast<const uint8_t*>(staging.mapped)+(r.bufferOffset-staging.offset);else sp=static_cast<const uint8_t*>(staging.mapped)+(r.bufferOffset-staging.offset);}
            size_t pixels=size_t(p.r.width)*p.r.height*p.r.depth;
            std::vector<uint8_t> d16;if(dp && p.tex->d.format==0x32 && depth16_as_d24){d16.resize(pixels*2);for(size_t i=0;i<pixels;i++){uint32_t v;memcpy(&v,dp+i*4,4);uint16_t k=uint16_t(d24_to_d16(v));memcpy(&d16[i*2],&k,2);}dp=d16.data();}
            need(xbg_depth_merge(p.tex->d.format,p.r.width,p.r.height,p.r.depth,reinterpret_cast<void*>(p.src),bytes,row,image,dp,pixels*f.depth_bytes,sp,pixels*f.stencil_bytes)==0,"Packed NVN depth readback merge failed");
        }else im.gpu_written=true,provenance_write(im,__LINE__);
        xbg_logf("NVN depth %s serial=%llu format=%#x level=%u layer=%u region=%dx%dx%d planes=%zu",to_buffer?"readback":"upload",(unsigned long long)p.tex->serial,p.tex->d.format,level,layer,p.r.width,p.r.height,p.r.depth,copies.size());return;
    }
    if(!im.decoded && p.tex->d.format>=0x41 && p.tex->d.format<=0x50){ // 原生BC保持块编码 | Native BC retains block encoding
        int bw,bh,bpb=nvn_fmt_bpb(p.tex->d.format,&bw,&bh);need(bw==4 && bh==4 && !(p.r.xoffset%4) && !(p.r.yoffset%4),"BC copy origin must be block aligned");
        need(p.r.width%4==0 || uint32_t(p.r.xoffset+p.r.width)==std::max(1u,im.width>>level),"BC copy width must reach a block or mip edge");
        need(p.r.height%4==0 || uint32_t(p.r.yoffset+p.r.height)==std::max(1u,im.height>>level),"BC copy height must reach a block or mip edge");
        XbgBcCopyRows plan{};need(xbg_bc_copy_rows(p.r.width,p.r.height,p.r.depth,bpb,state.copy_stride,state.copy_image_stride,&plan)==0,"Invalid BC copy row/image stride/extent");
        need(p.src<=UINT64_MAX-plan.guest_bytes,"BC copy address overflow");
        if(!to_buffer && !im.gpu_written && !(p.tex->d.flags&0x10)){cpu_access(p.src,plan.guest_bytes,9);invalidate_cpu_range(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size);
            if(guest_texture_write(p.tex,level,layer,p.r,reinterpret_cast<const uint8_t*>(p.src),plan.row,plan.image)){im.uploaded=false;im.checked_submission=UINT64_MAX;BEV_NOTE(im);return;}}
        std::vector<uint8_t> packed;
        if(!to_buffer){
            cpu_access(p.src,plan.guest_bytes,9);
            // 部分覆盖前上传初始全部mip/层；已有GPU内容沿用，不重建或转码。
            // Upload initial mips/layers before partial writes; retain existing GPU contents without recreation or transcoding.
            if(!xbg_copy_is_full({im.width,im.height,im.layers,im.levels,level,layer,p.r.xoffset,p.r.yoffset,p.r.zoffset,p.r.width,p.r.height,p.r.depth}))get_image(p.tex,true);
            packed.resize(plan.packed_bytes);need(xbg_bc_copy_transfer(packed.data(),packed.size(),reinterpret_cast<const void*>(p.src),plan.guest_bytes,plan,false)==0,"BC upload packing failed");
        }
        Buffer b=to_buffer?readback_buffer(plan.packed_bytes):stream_buffer(plan.packed_bytes,packed.data(),plan.packed_bytes,false);
        Commands c;im.transition(c.command,to_buffer?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy r{};r.bufferOffset=b.offset;r.imageSubresource=copy_layers(im,level,layer,p.r);r.imageOffset=copy_offset(im,p.r);r.imageExtent=copy_extent(im,p.r);
        if(to_buffer)vkCmdCopyImageToBuffer(c.command,im.image,im.layout,b.buffer,1,&r);else vkCmdCopyBufferToImage(c.command,b.buffer,im.image,im.layout,1,&r);
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
        if(to_buffer){gpu_sync(perf.sync_readback);b.invalidate();invalidate_cpu_range(p.src,plan.guest_bytes);
            need(xbg_bc_copy_transfer(reinterpret_cast<void*>(p.src),plan.guest_bytes,b.mapped,plan.packed_bytes,plan,true)==0,"BC readback unpacking failed");}
        else im.gpu_written=true,provenance_write(im,__LINE__);
        {static unsigned n=0;if(n++<20)xbg_logf("NVN BC native %s format=%#x level=%u layer=%u region=%dx%dx%d bytes=%zu",to_buffer?"readback":"upload",p.tex->d.format,level,layer,p.r.width,p.r.height,p.r.depth,plan.packed_bytes);}
        return;
    }
    if(im.decoded){
        int bw,bh,bpb=nvn_fmt_bpb(p.tex->d.format,&bw,&bh);need(bw==4 && bh==4 && !(p.r.xoffset%4) && !(p.r.yoffset%4),"BC upload origin must be block aligned");
        need(p.r.width%4==0 || uint32_t(p.r.xoffset+p.r.width)==std::max(1u,im.width>>level),"BC upload width must reach a block or mip edge");
        need(p.r.height%4==0 || uint32_t(p.r.yoffset+p.r.height)==std::max(1u,im.height>>level),"BC upload height must reach a block or mip edge");
        size_t row,image,source_bytes;
        need(nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,bw,bh,bpb,state.copy_stride,state.copy_image_stride,&row,&image,&source_bytes) && row%bpb==0 && source_bytes<=256ull*1024*1024,"Invalid BC copy row stride/extent");
        need(p.src<=UINT64_MAX-source_bytes,"BC copy address overflow");
        size_t bytes=size_t(p.r.width)*p.r.height*p.r.depth*im.bpp;
        if(!im.gpu_written && !(p.tex->d.flags&0x10)){invalidate_cpu_range(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size);
            if(guest_texture_write(p.tex,level,layer,p.r,reinterpret_cast<const uint8_t*>(p.src),row,image)){im.uploaded=false;im.checked_submission=UINT64_MAX;BEV_NOTE(im);return;}}
        need(bytes<=256ull*1024*1024,"Decoded BC staging exceeds memory bound");std::vector<uint8_t> decoded(bytes);
        int result=xbg_decode_bc_linear(p.tex->d.format,p.r.width,p.r.height,p.r.depth,reinterpret_cast<const void*>(p.src),source_bytes,row,image,decoded.data(),decoded.size());
        if(result)xbg_fatalf("NVN BC staging decode failed format=%#x level=%u result=%d",p.tex->d.format,level,result);
        Buffer buffer=stream_buffer(bytes,decoded.data(),bytes,false);Commands command;im.transition(command.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkBufferImageCopy region{};region.bufferOffset=buffer.offset;region.imageSubresource=copy_layers(im,level,layer,p.r);region.imageOffset=copy_offset(im,p.r);region.imageExtent=copy_extent(im,p.r);
        vkCmdCopyBufferToImage(command.command,buffer.buffer,im.image,im.layout,1,&region);im.transition(command.command,VK_IMAGE_LAYOUT_GENERAL);command.finish();im.gpu_written=true,provenance_write(im,__LINE__);
        xbg_logf("NVN BC upload format=%#x level=%u layer=%u region=%dx%dx%d src=%zu decoded=%zu",p.tex->d.format,level,layer,p.r.width,p.r.height,p.r.depth,source_bytes,bytes);return;
    }
    size_t row,image,n;
    need(nvn_copy_pitch(p.r.width,p.r.height,p.r.depth,1,1,im.bpp,state.copy_stride,state.copy_image_stride,&row,&image,&n) && n<=256ull*1024*1024,"Invalid or oversized color copy stride/extent");
    need(p.src<=UINT64_MAX-n,"Color copy address overflow");
    if(!to_buffer && !im.gpu_written && !(p.tex->d.flags&0x10)){invalidate_cpu_range(uint64_t(uintptr_t(p.tex->mem)),p.tex->L.size);
        if(guest_texture_write(p.tex,level,layer,p.r,reinterpret_cast<const uint8_t*>(p.src),row,image)){im.uploaded=false;im.checked_submission=UINT64_MAX;BEV_NOTE(im);return;}}
    size_t slice_alignment=4;while(slice_alignment%im.bpp)slice_alignment+=4;
    size_t staging_row=size_t(p.r.width)*im.bpp;
    size_t staging_image=((staging_row*size_t(p.r.height)+slice_alignment-1)/slice_alignment)*slice_alignment,staging_bytes=staging_image*size_t(p.r.depth);
    need(staging_bytes<=256ull*1024*1024,"Color staging exceeds memory bound");
    std::vector<uint8_t> upload;
    if(!to_buffer){upload.resize(staging_bytes);
        for(int k=0;k<p.r.depth;k++)for(int y=0;y<p.r.height;y++)
            memcpy(upload.data()+size_t(k)*staging_image+size_t(y)*staging_row,reinterpret_cast<const uint8_t*>(p.src)+size_t(k)*image+size_t(y)*row,size_t(p.r.width)*im.bpp);
    }
    Buffer b=to_buffer?readback_buffer(staging_bytes):stream_buffer(staging_bytes,upload.data(),staging_bytes,false);
    Commands c;im.transition(c.command,to_buffer?VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    // 每层单独记录，允许字节图距不整除行距。
    // Record each slice separately to allow byte image strides indivisible by row strides.
    std::vector<VkBufferImageCopy> copies;
    for(int k=0;k<p.r.depth;k++){
        VkBufferImageCopy r{};r.bufferOffset=b.offset+size_t(k)*staging_image;r.bufferRowLength=0;
        r.imageSubresource=copy_layers(im,level,layer,p.r);r.imageSubresource.layerCount=1;
        r.imageOffset=copy_offset(im,p.r);r.imageExtent={uint32_t(p.r.width),uint32_t(p.r.height),1};
        if(im.source.d.target==2)r.imageOffset.z+=k;else r.imageSubresource.baseArrayLayer+=k;
        copies.push_back(r);
    }
    if(to_buffer)vkCmdCopyImageToBuffer(c.command,im.image,im.layout,b.buffer,uint32_t(copies.size()),copies.data());else vkCmdCopyBufferToImage(c.command,b.buffer,im.image,im.layout,uint32_t(copies.size()),copies.data());im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
    if(to_buffer){gpu_sync(perf.sync_readback);b.invalidate();invalidate_cpu_range(p.src,n);
        for(int k=0;k<p.r.depth;k++)for(int y=0;y<p.r.height;y++){
            size_t off=size_t(k)*image+size_t(y)*row;
            memcpy(reinterpret_cast<uint8_t*>(p.src)+off,static_cast<const uint8_t*>(b.mapped)+size_t(k)*staging_image+size_t(y)*staging_row,size_t(p.r.width)*im.bpp);
        }
    }else im.gpu_written=true,provenance_write(im,__LINE__);
}
void copy_texture(const p_copy_t2t &p){preflight_cpu_reads();Image &s=get_image(p.src,true),&d=get_image(p.dst,false);{static unsigned n=0;if(n++<60)xbg_logf("NVN COPYT2T src=%llu fmt=%#x %ux%ux%u L%u lv%u -> dst=%llu fmt=%#x %ux%u L%u lv%u decoded=%d/%d region=%d,%d,%d %dx%dx%d -> %d,%d,%d sv=%d/%u/%u dv=%d/%u/%u",(unsigned long long)p.src->serial,p.src->d.format,s.width,s.height,s.depth,s.layers,s.levels,(unsigned long long)p.dst->serial,p.dst->d.format,d.width,d.height,d.layers,d.levels,int(s.decoded),int(d.decoded),p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,int(p.has_sv),p.has_sv?p.sv.base_level:0,p.has_sv?p.sv.min_layer:0,int(p.has_dv),p.has_dv?p.dv.base_level:0,p.has_dv?p.dv.min_layer:0);}
    if(p.has_sv && p.sv.set_format)(void)s.view_format(&p.sv);
    if(p.has_dv && p.dv.set_format)(void)d.view_format(&p.dv);
    // 已知ASTC-pack源是ASTC4x4，目的BC3及既有RGBA BC目标从建图起解码，不迁移已有内容。
    // Known ASTC-pack sources use ASTC4x4; BC3 and existing RGBA BC destinations are decoded at creation without migrating contents.
    if(!s.decoded && d.decoded && s.fmt>=VK_FORMAT_ASTC_4x4_UNORM_BLOCK && s.fmt<=VK_FORMAT_ASTC_4x4_SRGB_BLOCK && (d.fmt==VK_FORMAT_R8G8B8A8_UNORM || d.fmt==VK_FORMAT_R8G8B8A8_SRGB)
       && p.sr.width==p.dr.width && p.sr.height==p.dr.height && p.sr.depth==p.dr.depth && s.source.d.target!=2 && d.source.d.target!=2){
        VkFormatProperties sf{},df{};vkGetPhysicalDeviceFormatProperties(cfg.physical,s.fmt,&sf);vkGetPhysicalDeviceFormatProperties(cfg.physical,d.fmt,&df);
        uint32_t sl=p.has_sv&&p.sv.set_levels?p.sv.base_level:0,dl=p.has_dv&&p.dv.set_levels?p.dv.base_level:0,sa=p.has_sv&&p.sv.set_layers?p.sv.min_layer:0,da=p.has_dv&&p.dv.set_layers?p.dv.min_layer:0;
        region_check(s,sl,sa,p.sr);region_check(d,dl,da,p.dr);need(&s!=&d,"Same-image copy needs overlap validation");
        bool full_destination=xbg_copy_is_full({d.width,d.height,d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth})!=0;
        if(!full_destination)get_image(p.dst,true);
        XbgBlitRegion source{s.width,s.height,s.layers,s.levels,sl,sa,p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth};
        XbgBlitRegion destination{d.width,d.height,d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth};
        VkImageBlit blit{};VkFilter filter{};
        need(xbg_astc_bc_plan(s.fmt,d.fmt,source,destination,uint32_t(p.flags),sf.optimalTilingFeatures,df.optimalTilingFeatures,&blit,&filter)==0,"ASTC to decoded-BC copy requires matching sRGB, supported regions/flags and blit features");
        Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdBlitImage(c.command,s.image,s.layout,d.image,d.layout,1,&blit,filter);
        s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);
        {static unsigned n=0;if(n++<8)xbg_logf("NVN ASTC2BC blit src=%llu fmt=%#x -> dst=%llu fmt=%#x %dx%d lv%u/%u layer%u/%u",(unsigned long long)p.src->serial,p.src->d.format,(unsigned long long)p.dst->serial,p.dst->d.format,p.sr.width,p.sr.height,sl,dl,sa,da);}
        return;
    }
    need(!(s.fmt>=VK_FORMAT_ASTC_4x4_UNORM_BLOCK && s.fmt<=VK_FORMAT_ASTC_12x12_SRGB_BLOCK && d.source.d.format>=0x41 && d.source.d.format<=0x50 && !d.decoded),"ASTC blocks into a native BC texture: the ASTC pack needs decoded BC (marker gfx-native-bc = 0)");
    if(s.decoded || d.decoded)need(s.decoded && d.decoded && xbg_bc_view_compatible(s.source.d.format,d.source.d.format),"BC texture copy must retain compression and signedness");
#ifdef DM_GAME_DOOM
    // NVN CopyTextureToTexture between different colour formats runs on the 2D engine, which converts texels (DOOM: the
    // RGBA8 Bink frame -> the R11G11B10F scene target). A bit copy there reads RGBA8 bits as small floats (a green screen),
    // so a format-changing copy goes through vkCmdBlitImage (the 'scaled' path below, at 1:1).
    bool bitcopy=false;
    if(s.fmt!=d.fmt && !s.decoded && !d.decoded && s.aspects==VK_IMAGE_ASPECT_COLOR_BIT && d.aspects==VK_IMAGE_ASPECT_COLOR_BIT
       && p.sr.width==p.dr.width && p.sr.height==p.dr.height && p.sr.depth==p.dr.depth){
        int sbw=0,sbh=0,dbw=0,dbh=0,sb=nvn_fmt_bpb(s.source.d.format,&sbw,&sbh),db=nvn_fmt_bpb(d.source.d.format,&dbw,&dbh);
        bitcopy=sb>0 && db>0 && sbw==1 && sbh==1 && dbw==1 && dbh==1 && s.samples==VK_SAMPLE_COUNT_1_BIT;
        {static unsigned n=0;if(bitcopy && n++<8)xbg_logf("NVN COPYT2T converting blit across formats %#x -> %#x",s.source.d.format,d.source.d.format);}
    }
    need((uint32_t(p.flags)&~3u)==0 && (s.fmt==d.fmt || bitcopy) && s.aspects==d.aspects && s.samples==d.samples,"Texture copy requires matching formats/aspects and supported flags");
#else
    need((uint32_t(p.flags)&~3u)==0 && s.fmt==d.fmt && s.aspects==d.aspects && s.samples==d.samples,"Texture copy requires matching formats/aspects and supported flags");
#endif
    uint32_t sl=p.has_sv&&p.sv.set_levels?p.sv.base_level:0,dl=p.has_dv&&p.dv.set_levels?p.dv.base_level:0,sa=p.has_sv&&p.sv.set_layers?p.sv.min_layer:0,da=p.has_dv&&p.dv.set_layers?p.dv.min_layer:0;
    region_check(s,sl,sa,p.sr);region_check(d,dl,da,p.dr);need(&s!=&d,"Same-image copy needs overlap validation");need((s.source.d.target==2)==(d.source.d.target==2),"Mixed volume/array copy requires slice mapping");
    bool scaled=p.sr.width!=p.dr.width || p.sr.height!=p.dr.height || p.sr.depth!=p.dr.depth;
#ifdef DM_GAME_DOOM
    if(bitcopy)scaled=true;   // format conversion: blit at 1:1
#endif
    VkImageBlit blit{};VkFilter filter{};
    if(scaled){
        need(!s.decoded && !d.decoded && s.source.d.target!=0 && s.source.d.target!=2 && s.source.d.target!=3 && d.source.d.target!=0 && d.source.d.target!=2 && d.source.d.target!=3 && s.aspects==VK_IMAGE_ASPECT_COLOR_BIT && s.samples==VK_SAMPLE_COUNT_1_BIT,"Scaled blit requires native single-sample color 2D/array images");
        need(s.view_format(p.has_sv?&p.sv:nullptr)==s.fmt && d.view_format(p.has_dv?&p.dv:nullptr)==d.fmt,"Scaled blit cannot reinterpret image views");
        VkFormatProperties sf{},df{};vkGetPhysicalDeviceFormatProperties(cfg.physical,s.fmt,&sf);vkGetPhysicalDeviceFormatProperties(cfg.physical,d.fmt,&df);
        XbgBlitRegion src{s.width,s.height,s.layers,s.levels,sl,sa,p.sr.xoffset,p.sr.yoffset,p.sr.zoffset,p.sr.width,p.sr.height,p.sr.depth};
        XbgBlitRegion dst{d.width,d.height,d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth};
        need(xbg_blit_plan(src,dst,uint32_t(p.flags),xbg_clear_color_class(s.source.d.format),sf.optimalTilingFeatures,df.optimalTilingFeatures,&blit,&filter)==0,"Scaled blit region/type/filter/device capability unsupported");
    }
    // Import initial CPU contents before a partial destination overwrite; this
    // also preserves untouched mip levels and array layers for ordinary copies.
    bool full_destination=xbg_copy_is_full({d.width,d.height,d.source.d.target==2?d.depth:d.layers,d.levels,dl,da,p.dr.xoffset,p.dr.yoffset,p.dr.zoffset,p.dr.width,p.dr.height,p.dr.depth})!=0;
    if(!full_destination){need(d.samples==VK_SAMPLE_COUNT_1_BIT || d.gpu_written,"Partial copy into initial CPU multisample storage unsupported");get_image(p.dst,true);}
    if(scaled){Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);vkCmdBlitImage(c.command,s.image,s.layout,d.image,d.layout,1,&blit,filter);s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);return;}
    Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageCopy r{};r.srcSubresource=copy_layers(s,sl,sa,p.sr);r.dstSubresource=copy_layers(d,dl,da,p.dr);r.srcOffset=copy_offset(s,p.sr);r.dstOffset=copy_offset(d,p.dr);r.extent=copy_extent(s,p.sr);std::vector<VkImageCopy> regions;
    for(VkImageAspectFlags flag: {VkImageAspectFlags(VK_IMAGE_ASPECT_COLOR_BIT),VkImageAspectFlags(VK_IMAGE_ASPECT_DEPTH_BIT),VkImageAspectFlags(VK_IMAGE_ASPECT_STENCIL_BIT)})if(s.aspects&flag){auto one=r;one.srcSubresource.aspectMask=one.dstSubresource.aspectMask=flag;regions.push_back(one);}
    vkCmdCopyImage(c.command,s.image,s.layout,d.image,d.layout,regions.size(),regions.data());s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);}
void partial_clear_texture(Image &im,const p_clear_tex &request,uint32_t level,uint32_t base_layer,int scalar){
    need(im.source.d.target!=2,"Partial 3D texture clear requires 2D slice-view support");
    bool color=im.aspects==VK_IMAGE_ASPECT_COLOR_BIT;need(color || request.mask==15,"Depth/stencil texture channel-mask semantics not implemented");
    for(uint32_t slice=0;slice<uint32_t(request.r.depth);slice++){
        Commands c;Pass p;p.width=std::max(1u,im.width>>level);p.height=std::max(1u,im.height>>level);p.samples=im.samples;p.color_slots=color?1:0;
        uint32_t selected_layer=0;VkRect2D rect{};
        need(xbg_texture_clear_slice(p.width,p.height,im.layers,base_layer,request.r.xoffset,request.r.yoffset,request.r.zoffset,request.r.width,request.r.height,request.r.depth,slice,&rect,&selected_layer)==0,"Invalid texture clear slice");
        view_t view=request.view;view.set_levels=view.set_layers=1;view.base_level=level;view.nlevels=1;view.min_layer=selected_layer;view.nlayers=1;
        VkImageView image_view=im.view(&view,true);im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);
        VkAttachmentDescription attachment{};attachment.format=im.view_format(&view);attachment.samples=p.samples;attachment.loadOp=attachment.stencilLoadOp=VK_ATTACHMENT_LOAD_OP_LOAD;attachment.storeOp=attachment.stencilStoreOp=VK_ATTACHMENT_STORE_OP_STORE;attachment.initialLayout=attachment.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_GENERAL};VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=color?1:0;sub.pColorAttachments=color?&ref:nullptr;sub.pDepthStencilAttachment=color?nullptr:&ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=1;rp.pAttachments=&attachment;rp.subpassCount=1;rp.pSubpasses=&sub;VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&p.pass));
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fb.renderPass=p.pass;fb.attachmentCount=1;fb.pAttachments=&image_view;fb.width=p.width;fb.height=p.height;fb.layers=1;VK(vkCreateFramebuffer(cfg.device,&fb,nullptr,&p.framebuffer));
        {VkFramebuffer f=p.framebuffer;VkRenderPass rp_=p.pass;retire_handle([f,rp_]{vkDestroyFramebuffer(cfg.device,f,nullptr);vkDestroyRenderPass(cfg.device,rp_,nullptr);});}
        auto masked_object=std::make_shared<MaskedClear>();MaskedClear &masked=*masked_object;retire_object(masked_object);bool partial=color && request.mask!=15;if(partial)masked.prepare(p,0,scalar,uint32_t(request.mask),0,0);
        begin_pass(p,c);
        if(partial)masked.encode(c,p,rect,&request.c);
        else{VkClearAttachment clear{};clear.aspectMask=im.aspects;if(color)memcpy(&clear.clearValue.color,&request.c,16);else clear.clearValue.depthStencil={im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?request.c.f[0]:0.0f,request.c.u[im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?1:0]};VkClearRect region{rect,0,1};vkCmdClearAttachments(c.command,1,&clear,1,&region);}
        vkCmdEndRenderPass(c.command);pass_prof_end(c.command);c.finish();
    }
    im.gpu_written=true,provenance_write(im,__LINE__);
}
void clear_texture(const p_clear_tex &input){preflight_cpu_reads();
    p_clear_tex p=input;
    Image &im=get_image(p.tex,false);need((uint32_t(p.mask)&~15u)==0,"Invalid texture clear mask");if(!p.mask)return;
    uint32_t level=p.has_view&&p.view.set_levels?p.view.base_level:0,layer=p.has_view&&p.view.set_layers?p.view.min_layer:0;
    region_check(im,level,layer,p.r);uint32_t w=std::max(1u,im.width>>level),h=std::max(1u,im.height>>level);
    need(p.is_uint>=0 && p.is_uint<=2,"Invalid texture clear scalar type");int scalar=p.is_uint==2?1:p.is_uint==1?2:0;
    if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT){VkFormat viewed=im.view_format(p.has_view?&p.view:nullptr);static unsigned notes=0;if(notes++<8)xbg_logf("NVN clear-value texture input=%d nvn=%#x view=%#x vk=%u mip=%u mask=%#x bits=%08x/%08x/%08x/%08x",scalar,im.source.d.format,p.has_view&&p.view.set_format?p.view.format:im.source.d.format,unsigned(viewed),level,unsigned(p.mask),p.c.u[0],p.c.u[1],p.c.u[2],p.c.u[3]);VkClearColorValue value{};int converted=xbg_clear_value(viewed,scalar,&p.c,&value);
        if(converted<0)xbg_fatalf("Texture clear conversion failed nvn=%#x view=%#x vk=%u input=%d rc=%d",im.source.d.format,p.has_view&&p.view.set_format?p.view.format:im.source.d.format,unsigned(viewed),scalar,converted);
        memcpy(&p.c,&value,16);scalar=converted;}

    bool partial=p.mask!=15 || p.r.xoffset || p.r.yoffset || uint32_t(p.r.width)!=w || uint32_t(p.r.height)!=h;
    if(partial)need(im.source.d.target!=2,"Partial 3D texture clear requires 2D slice-view support");
    if(im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT)need(p.c.f[0]>=0 && p.c.f[0]<=1,"Texture depth clear outside normalized range");
    if(partial || im.levels>1 || im.layers>1){need(im.samples==VK_SAMPLE_COUNT_1_BIT || im.gpu_written,"Partial clear of uninitialized CPU multisample storage unsupported");get_image(p.tex,true);}
    if(partial){partial_clear_texture(im,p,level,layer,scalar);return;}
    bool volume=im.source.d.target==2;need(!volume || (p.r.zoffset==0 && uint32_t(p.r.depth)==std::max(1u,im.depth>>level)),"Partial volume clear requires shader clear");
    VkFormat viewed=im.view_format(p.has_view?&p.view:nullptr);Commands c;VkClearValue value{};memcpy(&value.color,&p.c,16);
    if(viewed!=im.fmt){
        // VkClearColorImage uses the image's creation format. The original game
        // clears through integer views, so use an actual view/render-pass clear
        // to preserve raw bit patterns instead of numerically converting them.
        need(!volume && im.aspects==VK_IMAGE_ASPECT_COLOR_BIT,"Reinterpreted volume/depth clear unsupported");
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);
        std::vector<VkFramebuffer> framebuffers;VkRenderPass pass{};
        VkAttachmentDescription attachment{};attachment.format=viewed;attachment.samples=im.samples;attachment.loadOp=VK_ATTACHMENT_LOAD_OP_CLEAR;attachment.storeOp=VK_ATTACHMENT_STORE_OP_STORE;attachment.initialLayout=attachment.finalLayout=VK_IMAGE_LAYOUT_GENERAL;
        VkAttachmentReference ref{0,VK_IMAGE_LAYOUT_GENERAL};VkSubpassDescription sub{};sub.pipelineBindPoint=VK_PIPELINE_BIND_POINT_GRAPHICS;sub.colorAttachmentCount=1;sub.pColorAttachments=&ref;
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};rp.attachmentCount=1;rp.pAttachments=&attachment;rp.subpassCount=1;rp.pSubpasses=&sub;VK(vkCreateRenderPass(cfg.device,&rp,nullptr,&pass));
        for(uint32_t z=0;z<uint32_t(p.r.depth);z++){
            view_t view=p.view;view.set_levels=view.set_layers=1;view.base_level=level;view.nlevels=1;view.min_layer=layer+p.r.zoffset+z;view.nlayers=1;
            VkImageView image_view=im.view(&view,true);VkFramebuffer fb;VkFramebufferCreateInfo fi{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};fi.renderPass=pass;fi.attachmentCount=1;fi.pAttachments=&image_view;fi.width=w;fi.height=h;fi.layers=1;VK(vkCreateFramebuffer(cfg.device,&fi,nullptr,&fb));framebuffers.push_back(fb);
            VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};begin.renderPass=pass;begin.framebuffer=fb;begin.renderArea.extent={w,h};begin.clearValueCount=1;begin.pClearValues=&value;
            if(slots[slot_index].prof){Pass profile;profile.width=w;profile.height=h;profile.images.push_back(&im);pass_prof_begin(profile,c.command);}
            vkCmdBeginRenderPass(c.command,&begin,VK_SUBPASS_CONTENTS_INLINE);vkCmdEndRenderPass(c.command);pass_prof_end(c.command);
        }
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();retire_handle([framebuffers,pass]{for(auto f:framebuffers)vkDestroyFramebuffer(cfg.device,f,nullptr);vkDestroyRenderPass(cfg.device,pass,nullptr);});
    }else{
        im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageSubresourceRange range{im.aspects,level,1,volume?0:layer+uint32_t(p.r.zoffset),volume?1:uint32_t(p.r.depth)};
        if(im.aspects==VK_IMAGE_ASPECT_COLOR_BIT)vkCmdClearColorImage(c.command,im.image,im.layout,&value.color,1,&range);
        else{VkClearDepthStencilValue ds{im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?p.c.f[0]:0.0f,p.c.u[im.aspects&VK_IMAGE_ASPECT_DEPTH_BIT?1:0]};vkCmdClearDepthStencilImage(c.command,im.image,im.layout,&ds,1,&range);}
        im.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();
    }
    im.gpu_written=true,provenance_write(im,__LINE__);
}
// Buffer copy whose source is a pending GPU result: copy on the GPU and keep
// the destination pending too, instead of stalling for the CPU memmove.
// 保守门暂时使 pending-view 链接回退CPU；恢复前须证明源readback跨退役仍存活。
// The conservative gate temporarily falls back to CPU for pending-view chains; restore only after proving source readback lifetime across retirement.
bool gpu_buffer_copy(uint64_t src,uint64_t dst,uint64_t n){preflight_cpu_reads();
    if(!n || (src<dst+n && dst<src+n))return false;
    for(auto &w:pending_writebacks)if(dst<w.addr+w.bytes && dst+n>w.addr)return false;
    Buffer view;if(!pending_view(src,n,1,view))return false;
    invalidate_cpu_range(dst,n);
    Slot &s=recording_slot();end_open_pass();Buffer b=readback_buffer(n);
    VkBufferCopy region{view.offset,b.offset,n};vkCmdCopyBuffer(s.cmd,view.buffer,b.buffer,1,&region);full_barrier(s.cmd);
    pending_writebacks.push_back({dst,n,b,&s});wb_box.add(dst,n);return true;
}
void resolve_texture(const p_copy_t2t &p){preflight_cpu_reads();
    Image &s=get_image(p.src,true),&d=get_image(p.dst,false);
    need(s.samples!=VK_SAMPLE_COUNT_1_BIT && d.samples==VK_SAMPLE_COUNT_1_BIT && s.fmt==d.fmt,"Resolve requires matching MS source / single-sample destination");
    need(s.aspects==VK_IMAGE_ASPECT_COLOR_BIT && d.aspects==VK_IMAGE_ASPECT_COLOR_BIT,"Depth/stencil resolve mode is not yet verified against original NVN");
    uint32_t sl=p.has_sv&&p.sv.set_levels?p.sv.base_level:0,dl=p.has_dv&&p.dv.set_levels?p.dv.base_level:0,sa=p.has_sv&&p.sv.set_layers?p.sv.min_layer:0,da=p.has_dv&&p.dv.set_layers?p.dv.min_layer:0;
    uint32_t sn=p.has_sv&&p.sv.set_layers?p.sv.nlayers:s.layers,dn=p.has_dv&&p.dv.set_layers?p.dv.nlayers:d.layers;
    need(sl<s.levels && dl<d.levels && sa+sn<=s.layers && da+dn<=d.layers && sn==dn,"Resolve view out of range");
    uint32_t w=std::max(1u,s.width>>sl),h=std::max(1u,s.height>>sl);need(w==std::max(1u,d.width>>dl)&&h==std::max(1u,d.height>>dl),"Resolve extents differ");
    Commands c;s.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);d.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);VkImageResolve r{};r.srcSubresource={s.aspects,sl,sa,sn};r.dstSubresource={d.aspects,dl,da,dn};r.extent={w,h,1};vkCmdResolveImage(c.command,s.image,s.layout,d.image,d.layout,1,&r);s.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);d.transition(c.command,VK_IMAGE_LAYOUT_GENERAL);c.finish();d.gpu_written=true,provenance_write(d,__LINE__);
}

// CPU-visible writes occur only after all preceding synchronous GPU work finished.
// Every byte count and opcode is checked; unknown commands terminate with context.
// Consecutive commands nearly always sit in one range: remember the last one (pools change only under the mutex,
// and clear it; host segments are freed only at shutdown).
uintptr_t cmd_range_lo=0;size_t cmd_range_bytes=0;
size_t command_available(const uint8_t *p){uintptr_t address=uintptr_t(p);if(address-cmd_range_lo<cmd_range_bytes)return cmd_range_bytes-(address-cmd_range_lo);auto it=pools.upper_bound(address);if(it!=pools.begin()){--it;if(address>=it->first && address-it->first<it->second){cmd_range_lo=it->first;cmd_range_bytes=it->second;return it->second-(address-it->first);}}{auto h=host_ranges.upper_bound(address);if(h!=host_ranges.begin()){--h;if(address>=h->first && address-h->first<h->second){cmd_range_lo=h->first;cmd_range_bytes=h->second;return h->second-(address-h->first);}}}xbg_fatalf("NVN command address %#llx is outside registered command pools",(unsigned long long)address);}
void execute_draw_call(const xbg_draw_call &p){
    need(p.index_type>=-1 && p.index_type<=2 && p.first>=0 && p.count>=0 && p.instances>=0 && p.base_instance>=0,"Invalid recorded draw plan");
    if(!p.count || !p.instances)return;
    if(p.index_type<0)draw(p.primitive,p.first,p.count,nullptr,uint32_t(p.instances),uint32_t(p.base_instance));
    else{
        uint64_t bytes=uint64_t(p.count)<<p.index_type;
        need(bytes<=command_available(reinterpret_cast<const uint8_t*>(p.index_address)),"Indirect index read exceeds registered storage");
        p_draw_idx indexed{p.primitive,p.index_type,p.count,p.base_vertex,p.base_instance,p.instances,p.index_address};
        draw(p.primitive,0,p.count,&indexed);
    }
}
// [DOOM] id Tech 6 culls on the GPU: a geometry-shader pass compacts index lists and writes DrawElementsIndirect arguments
// into storage, then draws indirectly from them. Reading those arguments on the CPU forced a full GPU drain per indirect
// draw (sync_wb, ~2 per frame, CPU and GPU serialized). When the arguments, count or indices are still pending GPU results,
// the draw is replayed with vkCmdDraw*Indirect[Count] straight from the GPU copies. DM_GFX_GPU_INDIRECT=0 restores the CPU read.
PFN_vkCmdDrawIndexedIndirectCountKHR pfn_draw_indexed_indirect_count=nullptr;PFN_vkCmdDrawIndirectCountKHR pfn_draw_indirect_count=nullptr;
int gpu_indirect=-1;uint64_t gpu_indirect_draws=0,gpu_indirect_fallbacks=0,gpu_indirect_cpu=0;
void draw_indexed_indirect_count(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkBuffer cb,VkDeviceSize co,uint32_t n,uint32_t stride){pfn_draw_indexed_indirect_count(c,b,o,cb,co,n,stride);}
void draw_indirect_count(VkCommandBuffer c,VkBuffer b,VkDeviceSize o,VkBuffer cb,VkDeviceSize co,uint32_t n,uint32_t stride){pfn_draw_indirect_count(c,b,o,cb,co,n,stride);}
bool overlaps_pending(uint64_t address,uint64_t bytes){
    if(wb_box.may(address,bytes))for(auto &w:pending_writebacks)if(xbg_wb_overlaps(address,bytes,w.addr,w.bytes))return true;
    return false;
}
// GPU view of [address, end of the pending writeback holding it) or a snapshot of at most `cap` bytes
bool pending_tail(uint64_t address,Buffer &out){
    for(auto w=pending_writebacks.rbegin();w!=pending_writebacks.rend();++w)if(address>=w->addr && address<w->addr+w->bytes)return pending_view(address,w->addr+w->bytes-address,4,out);
    return false;
}
bool gpu_indirect_try(const xbg_indirect &p,bool single){
    if(gpu_indirect<0){const char *e=getenv("DM_GFX_GPU_INDIRECT");gpu_indirect=e?atoi(e)!=0:1;
        pfn_draw_indexed_indirect_count=(PFN_vkCmdDrawIndexedIndirectCountKHR)vkGetDeviceProcAddr(cfg.device,"vkCmdDrawIndexedIndirectCountKHR");
        pfn_draw_indirect_count=(PFN_vkCmdDrawIndirectCountKHR)vkGetDeviceProcAddr(cfg.device,"vkCmdDrawIndirectCountKHR");
        xbg_logf("NVN GPU indirect draws=%d indirect_count=%d (DM_GFX_GPU_INDIRECT)",gpu_indirect,int(pfn_draw_indexed_indirect_count && pfn_draw_indirect_count));}
    if(!gpu_indirect || capture.active || p.primitive==7 || p.index_type==0)return false;
    const uint32_t n=single?1u:uint32_t(p.max_count);if(!n)return false;
    const uint32_t bytes=p.index_type<0?16:20;uint64_t a0=0,a1=0;
    if(xbg_draw_indirect_address(p.arguments,0,p.stride,p.index_type,&a0))return false;
    uint32_t stride=bytes;if(n>1){if(xbg_draw_indirect_address(p.arguments,1,p.stride,p.index_type,&a1) || a1<=a0 || a1-a0>4096 || (a1-a0)%4)return false;stride=uint32_t(a1-a0);}
    const uint64_t range=uint64_t(n-1)*stride+bytes;
    const bool args_gpu=overlaps_pending(a0,range),count_gpu=!single && overlaps_pending(p.count_address,4),index_gpu=p.index_type>0 && overlaps_pending(p.index_address,4);
    if(!args_gpu && !count_gpu && !index_gpu){++gpu_indirect_cpu;return false;}   // everything final in guest memory: the CPU path reads it without a sync
    if(!single && !pfn_draw_indexed_indirect_count){++gpu_indirect_fallbacks;return false;}
    GpuIndirect gi;gi.max_count=n;gi.stride=stride;Buffer view,args_b,count_b,index_b;
    if(args_gpu){if(!pending_view(a0,range,4,view)){++gpu_indirect_fallbacks;return false;}args_b=view;}
    else args_b=snapshot(a0,size_t(range));gi.args=&args_b;
    if(!single){if(count_gpu){if(!pending_view(p.count_address,4,4,view)){++gpu_indirect_fallbacks;return false;}count_b=view;}else count_b=snapshot(p.count_address,4);gi.count=&count_b;}
    if(p.index_type>0){
        if(index_gpu){if(!pending_tail(p.index_address,view)){++gpu_indirect_fallbacks;return false;}index_b=view;}
        else{size_t avail=command_available(reinterpret_cast<const uint8_t*>(p.index_address));
            if(uint64_t t=zc::tail(p.index_address))avail=std::min<size_t>(avail,size_t(t));
            // [ETERNAL] The GPU picks firstIndex / count, so only the whole registered storage after the index address bounds what
            // the draw can read. That used to be cut to 8 MiB silently (the level's index arena is 18 MiB): indices past the cut
            // came from unrelated stream memory. Over the cap the draw now takes the CPU path (it syncs for the GPU arguments and
            // reads the exact range). DM_GFX_GPU_INDEX_CAP_MB (default 8) sets the cap, DM_GFX_GPU_INDEX_STRICT=0 the old cut.
            static const size_t cap=[]{const char *e=getenv("DM_GFX_GPU_INDEX_CAP_MB");long long v=e?atoll(e):8;return size_t(std::max(1ll,std::min(v,1024ll)))<<20;}();
            static const bool strict=[]{const char *e=getenv("DM_GFX_GPU_INDEX_STRICT");return !(e && *e=='0');}();
            if(avail>cap){if(strict){static uint64_t n=0;const uint64_t k=++n;if(!(k&(k-1)))xbg_logf("NVN GPU indirect: guest indices at %#llx have %zu bytes of storage after them, over the %zu MiB snapshot cap: CPU path (%llu)",(unsigned long long)p.index_address,avail,cap>>20,(unsigned long long)k);++gpu_indirect_fallbacks;return false;}avail=cap;}
            // zero-copy: bind the guest indices themselves (a pending result elsewhere in the range is not an index the draw reads)
            static int zc_index=-1;if(zc_index<0){const char *e=getenv("DM_GFX_ZC_INDEX");zc_index=e?atoi(e)!=0:0;}   // binding AHB memory as an indirect draw's index buffer crashed the Adreno driver later (vkCmdBeginRenderPass)
            if(!(zc_index && zc::view(p.index_address,avail&~size_t(3),4,index_b))){snap_no_sync=true;index_b=snapshot(p.index_address,avail);snap_no_sync=false;}}
        gi.index=&index_b;
    }
    p_draw_idx indexed{p.primitive,p.index_type,1,0,0,1,p.index_address};
    draw(p.primitive,0,1,p.index_type>=0?&indexed:nullptr,1,0,&gi);++gpu_indirect_draws;
    // [ETERNAL] indlog: the argument words this draw consumed, copied from the GPU buffer after it and logged when the slot retires
    if(indlog_left && (indlog_mask&32) && gi.args){const uint32_t nn=single?1u:std::min<uint32_t>(gi.max_count,4u),rb=bytes;Buffer host=readback_buffer(size_t(nn)*20+4);VkCommandBuffer cmd=recording_slot().cmd;end_open_pass();
        for(uint32_t i=0;i<nn;i++){VkBufferCopy r{gi.args->offset+VkDeviceSize(i)*gi.stride,host.offset+VkDeviceSize(i)*20,rb};vkCmdCopyBuffer(cmd,gi.args->buffer,host.buffer,1,&r);}   // 16-byte records (non-indexed) never read past the command
        if(gi.count){VkBufferCopy r{gi.count->offset,host.offset+VkDeviceSize(nn)*20,4};vkCmdCopyBuffer(cmd,gi.count->buffer,host.buffer,1,&r);}
        VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};hb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;hb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&hb,0,nullptr,0,nullptr);
        const uint64_t a0=p.arguments;const bool has_count=gi.count!=nullptr;const std::string vs=state.shader[0]?state.shader[0]->key.substr(0,8):"-";
        uint64_t aa=0;xbg_draw_indirect_address(p.arguments,0,p.stride,p.index_type,&aa);
        recording_slot().retire.handles.push_back([host,aa,nn,has_count,vs]()mutable{host.invalidate();const uint32_t *m=static_cast<const uint32_t*>(host.mapped);
            std::string w;char b[16];for(uint32_t i=0;i<nn*5;i++){snprintf(b,sizeof b,"%s%x",i?",":"",m[i]);w+=b;}
            INDLOG("NVN IND gpuargs args=%#llx vs=%s words=%s count=%s",(unsigned long long)aa,vs.c_str(),w.c_str(),has_count?std::to_string(m[nn*5]).c_str():"-");});(void)a0;}
    // [DOOM] DM_GFX_GSCULL_FIX 0x100 on the GPU path (never blocks): for one in 8 indexed draws whose indices come from a
    // culling GS range, the arguments the draw consumed are copied to a host buffer after it and checked when the slot retires
    // (count + firstIndex past the range, count not a multiple of 3, start not at the range). Costs a pass split per sample.
    if((gscull_mask()&0x100) && p.index_type>0 && gi.args && !gscull_ranges.empty()){static uint64_t tick=0;auto it=gscull_ranges.upper_bound(p.index_address);
        if(it!=gscull_ranges.begin() && p.index_address<(--it)->first+it->second && (tick++&7)==0){
            const uint64_t lo=it->first,cap=it->second,idx=p.index_address;const int isz=p.index_type;const uint32_t n=single?1u:std::min<uint32_t>(gi.max_count,4u);
            Buffer host=readback_buffer(size_t(n)*20+4);VkCommandBuffer cmd=recording_slot().cmd;end_open_pass();
            for(uint32_t i=0;i<n;i++){VkBufferCopy r{gi.args->offset+VkDeviceSize(i)*gi.stride,host.offset+VkDeviceSize(i)*20,20};vkCmdCopyBuffer(cmd,gi.args->buffer,host.buffer,1,&r);}
            if(gi.count){VkBufferCopy r{gi.count->offset,host.offset+VkDeviceSize(n)*20,4};vkCmdCopyBuffer(cmd,gi.count->buffer,host.buffer,1,&r);}
            VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};hb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;hb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&hb,0,nullptr,0,nullptr);
            const bool has_count=gi.count!=nullptr;
            recording_slot().retire.handles.push_back([host,lo,cap,idx,isz,n,has_count]()mutable{host.invalidate();const uint8_t *m=static_cast<const uint8_t*>(host.mapped);
                uint32_t draws=n;if(has_count){uint32_t c;memcpy(&c,m+size_t(n)*20,4);draws=std::min(draws,c);}
                for(uint32_t i=0;i<draws;i++){uint32_t v[5];memcpy(v,m+size_t(i)*20,20);++gscull_checked;
                    const uint64_t end=idx+((uint64_t(v[2])+v[0])<<isz);
                    if(end>lo+cap || v[0]%3 || idx!=lo){++gscull_bad;static unsigned k=0;if(k++<60)xbg_logf("NVN GS-cull args idx=%#llx range=%#llx+%llu count=%u inst=%u first=%u base=%d over=%lld (checked %llu bad %llu, gpu)",(unsigned long long)idx,(unsigned long long)lo,(unsigned long long)cap,v[0],v[1],v[2],int32_t(v[3]),(long long)(end-(lo+cap)),(unsigned long long)gscull_checked,(unsigned long long)gscull_bad);}
                    else{static unsigned ok=0;if(ok++%2000==0)xbg_logf("NVN GS-cull args ok checked=%llu bad=%llu (last count=%u of %llu, gpu)",(unsigned long long)gscull_checked,(unsigned long long)gscull_bad,v[0],(unsigned long long)(cap>>isz));}}});}}
    return true;
}
void execute_indirect(const xbg_indirect &p,bool single){preflight_cpu_reads();
    need(p.arguments && p.max_count>=0 && p.max_count<=1000000,"Invalid indirect draw request");
    if(indlog_left && (indlog_mask&2)){uint64_t a0=0;xbg_draw_indirect_address(p.arguments,0,p.stride,p.index_type,&a0);
        INDLOG("NVN IND indirect single=%d args=%#llx cnt=%#llx max=%d stride=%d idx=%#llx it=%d vs=%.8s ps=%.8s rt0=%llu nrt=%d pend=%d/%d/%d guest=%s count_guest=%s",int(single),(unsigned long long)a0,(unsigned long long)p.count_address,p.max_count,p.stride,
            (unsigned long long)p.index_address,p.index_type,state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-",state.rt.n && state.rt.color[0]?(unsigned long long)state.rt.color[0]->serial:0ull,state.rt.n,
            int(overlaps_pending(a0,p.index_type<0?16:20)),single?-1:int(overlaps_pending(p.count_address,4)),p.index_type>0?int(overlaps_pending(p.index_address,4)):-1,indlog_words(a0,p.index_type<0?4u:5u).c_str(),single?"-":indlog_words(p.count_address,1).c_str());}
    if(gs_bypass_on() && single && p.index_type>0){uint64_t a0=0;xbg_draw_indirect_address(p.arguments,0,p.stride,p.index_type,&a0);auto it=gs_bypass.find(a0);
        // [ETERNAL] how the shading passes' records resolve: from this frame's pre-pass, from an older frame's (the slot may belong to
        // another object now), or not at all (drawn from the record on the GPU, which the dropped culling GS no longer writes)
        const uint64_t now=stats.presents.load();const bool have=it!=gs_bypass.end() && it->second.count>0,stale=have && it->second.frame!=now,use=have && !(stale && gs_bypass_strict());
        if(stale){++gs_bypass_stale;if(!(gs_bypass_stale&(gs_bypass_stale-1)))xbg_logf("NVN GS-cull bypass: %llu indirect draws met an older frame's pre-pass record (record %#llx from frame %llu, now %llu; %s; %llu hits, %llu misses)",(unsigned long long)gs_bypass_stale,(unsigned long long)a0,(unsigned long long)it->second.frame,(unsigned long long)now,gs_bypass_strict()?"treated as a miss":"used anyway",(unsigned long long)gs_bypass_hits,(unsigned long long)gs_bypass_miss);}
        if(!use){++gs_bypass_miss;gs_bypass_note_miss(stale,a0,state.shader[0],state.shader[4]);}
        if(use){GsBypassRec recs[8];int nr=0;const GsBypassRec &r=it->second;
            /* [ETERNAL fix2/holes] DM_GFX_HOLES_FIX 0x8: replay every list recorded for this slot on the consumer's depth image (copies: draw() may insert into the map) */
            if(holes_fix()&8){const uint64_t dser=state.rt.depth?state.rt.depth->serial:0;const uint32_t lo=uint32_t(dser),hi=uint32_t(dser>>32);auto mo=gs_bypass_more.find(a0);
                if(r.dlo==lo && r.dhi==hi)recs[nr++]=r;
                if(mo!=gs_bypass_more.end())for(auto &x:mo->second)if(nr<8 && x.frame==now && x.dlo==lo && x.dhi==hi)recs[nr++]=x;
                if(!nr)recs[nr++]=r;else if(nr>1)holes_dx::byp_extra+=uint64_t(nr-1);}
            else recs[nr++]=r;
            ++gs_bypass_hits;if(!(gs_bypass_hits&(gs_bypass_hits-1)))xbg_logf("NVN GS-cull bypass: %llu indirect draws drawn from the pre-pass lists (%llu records; last count %d)",(unsigned long long)gs_bypass_hits,(unsigned long long)gs_bypass_records,recs[0].count);
            for(int q=0;q<nr;q++){const GsBypassRec &x=recs[q];const bool inst=(holes_fix()&4)!=0 && x.instances>0;   /* 0x4: the pre-pass draw's instance count / base instance (forced 1 / 0 before) */
                p_draw_idx full{p.primitive,x.itype,x.count,x.base_vertex,inst?x.base_instance:0,inst?x.instances:1,x.ibuf};if(inst && (x.instances!=1 || x.base_instance!=0))++holes_dx::byp_inst;
                draw(p.primitive,0,x.count,&full);}
            return;}}
    if(gs_bypass_on() && !single && p.index_type>0){   // [ETERNAL] multi-draw over records the dropped culling GS used to fill?
        static uint64_t mdi=0,mdi_gs=0;uint64_t a0=0;xbg_draw_indirect_address(p.arguments,0,p.stride,p.index_type,&a0);++mdi;
        bool gs=false;for(uint32_t k=0;k<4 && !gs;k++)gs=gs_bypass.count(a0+uint64_t(k)*p.stride)>0;
        if(gs)++mdi_gs;
        if(!((mdi-1)&mdi) || (gs && !((mdi_gs-1)&mdi_gs)))xbg_logf("NVN GS-cull bypass: multi-draw indirect #%llu (%llu over culling records): args %#llx stride %d max %d count %#llx vs %.8s ps %.8s%s",
            (unsigned long long)mdi,(unsigned long long)mdi_gs,(unsigned long long)a0,p.stride,p.max_count,(unsigned long long)p.count_address,state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-",gs?" (culling records)":"");}
    if(gpu_indirect_try(p,single)){INDLOGK(2,"NVN IND  -> gpu");return;}
    uint32_t count=1;
    if(!single){
        need(p.count_address && !(p.count_address&3),"Invalid indirect count address");
        need(command_available(reinterpret_cast<const uint8_t*>(p.count_address))>=4,"Truncated indirect count storage");
        cpu_access(p.count_address,4,5);memcpy(&count,reinterpret_cast<const void*>(p.count_address),4);count=std::min(count,uint32_t(p.max_count));
        if(!count)INDLOGK(2,"NVN IND  -> cpu count=0");
    }
    for(uint32_t i=0;i<count;i++){
        uint64_t address=0;need(xbg_draw_indirect_address(p.arguments,i,p.stride,p.index_type,&address)==0,"Invalid indirect argument address/stride");
        size_t bytes=p.index_type<0?16:20;
        need(bytes<=command_available(reinterpret_cast<const uint8_t*>(address)),"Indirect arguments exceed registered storage");cpu_access(address,bytes,5);
        // Read at execution, after preceding synchronous GPU storage writeback,
        // never at command recording. Both single and multi use this path.
        INDLOGK(2,"NVN IND  -> cpu i=%u/%u args=%#llx words=%s",i,count,(unsigned long long)address,indlog_words(address,unsigned(bytes/4)).c_str());
        xbg_draw_call plan{};int result=xbg_draw_indirect_plan(&plan,p.primitive,p.index_type,p.index_address,reinterpret_cast<const void*>(address),bytes);
        if(result)xbg_fatalf("Invalid indirect draw parameters: %d",result);
        if((gscull_mask()&0x100) && p.index_type>0 && !gscull_ranges.empty()){auto it=gscull_ranges.upper_bound(p.index_address);
            if(it!=gscull_ranges.begin() && p.index_address<(--it)->first+it->second){uint32_t v[5];memcpy(v,reinterpret_cast<const void*>(address),20);++gscull_checked;
                const uint64_t end=p.index_address+((uint64_t(v[2])+v[0])<<p.index_type),cap=it->first+it->second;
                if(end>cap || v[0]%3 || p.index_address!=it->first){++gscull_bad;static unsigned n=0;if(n++<60)xbg_logf("NVN GS-cull args idx=%#llx range=%#llx+%llu count=%u inst=%u first=%u base=%d over=%lld (checked %llu bad %llu)",(unsigned long long)p.index_address,(unsigned long long)it->first,(unsigned long long)it->second,v[0],v[1],v[2],int32_t(v[3]),(long long)(end-cap),(unsigned long long)gscull_checked,(unsigned long long)gscull_bad);}
                else{static unsigned ok=0;if(ok++%5000==0)xbg_logf("NVN GS-cull args ok checked=%llu bad=%llu (last count=%u of %llu)",(unsigned long long)gscull_checked,(unsigned long long)gscull_bad,v[0],(unsigned long long)(it->second>>p.index_type));}}}
        execute_draw_call(plan);
    }
}
template<class T>T payload(const uint8_t *p,size_t n){need(n>=sizeof(T),"Truncated NVN command payload");T out;memcpy(&out,p,sizeof(out));return out;}
template<class T>T variable_payload(const uint8_t *p,size_t n){T out{};memcpy(&out,p,std::min(n,sizeof(T)));return out;}
// Graphics thread: retire submitted slots whose fence already signalled (non-blocking) so a game
// thread blocked on an older fence is released while the next frame is still being translated.
void poll_retire(){
    bool any=false;
    if(slot_count==2){for(auto &s:slots)if(s.pending && !s.recording && vkGetFenceStatus(cfg.device,s.fence)==VK_SUCCESS){retire_slot(s);any=true;}}
    else for(unsigned k=0;k<slot_count;k++){Slot &s=ring_slot(k);if(!s.pending || s.recording)continue;   // [DOOM r1] 3 slots: oldest first, stop at the
        if(vkGetFenceStatus(cfg.device,s.fence)!=VK_SUCCESS)break;retire_slot(s);any=true;}                // first busy one (fences signal in order; a newer slot writebacks must not land first)
    if(any){{std::lock_guard<std::mutex> l(gfx_job_mutex);}gfx_idle_cv.notify_all();}
}
// [DOOM r1, ported] DM_GFX_CHUNK_MID: cut the chunk inside a guest submit. Checked only at command boundaries of execute(), where the
// arena flush already submits in mid-submit, so a cut never lands inside an operation that holds the slot command buffer (a
// Commands, descriptor building, a copy): when a render pass has just ended (none open now) or every `mid` draws/dispatches
// (that one ends the open pass), once the budget is spent and the next slot (the oldest submission) has signalled.
// Why such a cut is exact (the same holds for the arena, event and legacy-wait submits that already happen here):
//  - Guest fences: `submitted` grows only after a whole guest submit has executed, so the cut slot gets covers = submitted =
//    the last complete guest submit and its retirement never publishes the submit in progress; only the slot that ends it (a
//    later cut, the end-of-submit cut, present or a wait) covers it, and legacy_wait / wait_fence pick the oldest pending slot
//    whose covers reaches the fence, i.e. that one.
//  - Snapshots, memo, caches: submit_slots() runs snapshot_reset() and bumps slot_serial, and the next recording_slot() resets the
//    bind cache and starts the next slot like any slot change (the bindless mirror, the descriptor memo and the texel residents
//    are per slot and follow slot_index / slot_serial). Draws after the cut snapshot again into the new slot arena.
//  - Storage results: writebacks recorded before the cut belong to the cut slot and land when it retires; later reads of them take
//    the pending copy across slots (prior_slot_result + prologue copy), and the xview guard protects the reader ranges.
//  - Ordering: submit_slots ends the open pass and flushes storage_unbarriered (full + host barrier); every slot begins with a full
//    barrier against earlier submissions, and image layouts are tracked in recording order, which a cut keeps.
//  - [ETERNAL] Never inside descriptors() (in_descriptors): execute() runs between draws, and desc_abandon only concerns submissions
//    made from within a build. Deferred mode-2 events recorded so far move with the cut slot (submit_slots).
void chunk_mid_check(){
    const bool open=open_pass.cmd!=VK_NULL_HANDLE,ended=chunk::was_open && !open;chunk::was_open=open;
    const uint64_t d=perf.draws+perf.dispatches;   // perf resets per window: the wrap then only checks once early
    if(!ended && d-chunk::seen_draws<chunk::mid)return;
    chunk::seen_draws=d;Slot &cur=slots[slot_index];++chunk::checks;if(!cur.recording || !cur.ops || failed)return;
    const uint64_t now=timing_clock();
    if(perf.submits!=chunk::seen_submits){chunk::seen_submits=perf.submits;chunk::acc_ns=0;chunk::t0=now;}   // another submission (arena, event, wait) restarted the budget
    const uint64_t spent=chunk::acc_ns+(now-chunk::t0);
    if(spent<uint64_t(chunk::us)*1000u){++chunk::budget_short;return;}
    if(open && chunk::open_extra_us>0 && spent<uint64_t(chunk::us+chunk::open_extra_us)*1000u){++chunk::open_short;return;}   // [ETERNAL] an open pass is not worth ending yet
    if(now<chunk::next_try)return;   // [ETERNAL] the oldest slot was busy a moment ago: a fence query per 32 draws is a syscall each
    const Slot &next=ring_slot(1);if(next.pending && vkGetFenceStatus(cfg.device,next.fence)!=VK_SUCCESS){++chunk::not_ready;chunk::next_try=now+200000;return;}
    if(open)++chunk::mid_open;
    {SiteScope site(SITE_CHUNK);submit_slots(false);}chunk::seen_submits=perf.submits;chunk::acc_ns=0;chunk::t0=timing_clock();chunk::was_open=false;++chunk::mid_cuts;
}
void execute(const uint8_t *pc,unsigned depth,uint64_t &budget){
    need(depth<64,"NVN command CALL nesting limit exceeded");
    if(depth==0 && condr::kind){condr::kind=0;++cond_left_open;}   // [ETERNAL gpu-sync] a render-enable condition does not outlive a submission
    for(;;){need(budget++<10000000,"NVN command count/cycle limit exceeded");
        if(gfx_async && (budget&63)==0)poll_retire();
        // Bound host arena use per frame slot; only at command boundaries.
        {Slot &cur=slots[slot_index];if(cur.recording && cur.stream.used_total+cur.readback.used_total>arena_flush_bytes){SiteScope site(SITE_ARENA);submit_slots(false);}}
        if(chunk::mid)chunk_mid_check();   // [DOOM r1] DM_GFX_CHUNK_MID: same boundary, after the previous command is fully recorded
        size_t available=command_available(pc);need(available>=8,"Truncated command header");op_hdr h;memcpy(&h,pc,8);need(h.size>=8 && !(h.size&7) && h.size<=available,"NVN command size outside pool");const uint8_t *p=pc+8;size_t n=h.size-8;cur_op=h.op;
        switch(h.op){
        case OP_END:return;
        case OP_BEGIN:break;
        case OP_JUMP:pc=reinterpret_cast<const uint8_t*>(payload<uint64_t>(p,n));continue;
        case OP_CALL:execute(reinterpret_cast<const uint8_t*>(payload<uint64_t>(p,n)),depth+1,budget);break;
        case OP_SIGNAL_EVENT:{need(n>=16,"Truncated event");uint64_t addr;uint32_t mode,v;memcpy(&addr,p,8);memcpy(&mode,p+8,4);memcpy(&v,p+12,4);need(addr,"Null event address");SiteScope site(SITE_EVENT);
            if(defer_events){   // hand the work so far to the GPU without waiting; publish when that submission retires
                Slot &cur=slots[slot_index];
                if(defer_events==2 && cur.recording && cur.ops){recording_events.push_back({addr,mode,v,&cur});++events_deferred;evguard::guard(addr);break;}
                if(cur.recording && cur.ops)submit_slots(false);
                Slot &last=ring_slot(slot_count-1);   // most recent submission (just made, or the previous one)
                if(last.pending){pending_events.push_back({addr,mode,v,&last});++events_deferred;evguard::guard(addr);}else apply_event(addr,mode,v);
                break;}
            complete_all();cpu_access(addr,4,10);snapshot_invalidate(addr,4);auto ptr=reinterpret_cast<uint32_t*>(addr);if(mode==NVN_EVENT_SIGNAL_MODE_ADD)__atomic_fetch_add(ptr,v,__ATOMIC_SEQ_CST);else{need(mode==NVN_EVENT_SIGNAL_MODE_WRITE,"Unknown event mode");__atomic_store_n(ptr,v,__ATOMIC_SEQ_CST);}break;}
        case OP_COPY_B2B:{need(n>=24,"Truncated buffer copy");uint64_t a[3];memcpy(a,p,24);alias_check(a[1],a[2],"copy-b2b");
#ifdef DM_GAME_ETERNAL
            // safety net: virtual (sparse) pools have host addresses now (hle_nvn.c vpool_init), so a pool-relative address (far below
            // any host / guest pointer, as before MapVirtual was backed) means an unbacked pool: skipped, logged
            if(!(a[0]>=(1ull<<32)&&a[1]>=(1ull<<32)&&a[2]<=256ull*1024*1024)){static unsigned bad=0;if(bad++<16)xbg_logf("NVN invalid buffer copy src=%#llx dst=%#llx size=%#llx: skipped",(unsigned long long)a[0],(unsigned long long)a[1],(unsigned long long)a[2]);break;}
#endif
            need(a[0]&&a[1]&&a[2]<=256ull*1024*1024,"Invalid buffer copy");
            INDLOGK(8,"NVN IND copy src=%#llx dst=%#llx bytes=%llu pend=%d/%d src_words=%s",(unsigned long long)a[0],(unsigned long long)a[1],(unsigned long long)a[2],int(overlaps_pending(a[0],a[2])),int(overlaps_pending(a[1],a[2])),indlog_words(a[0],unsigned(std::min<uint64_t>(a[2]/4,5))).c_str());
            if(gpu_buffer_copy(a[0],a[1],a[2]))break;cpu_access(a[0],a[2],11);if(gscull_mask()&64)cpu_access(a[1],a[2],11);zc::mark(a[1],a[2]);invalidate_cpu_range(a[1],a[2]);memmove(reinterpret_cast<void*>(a[1]),reinterpret_cast<void*>(a[0]),a[2]);break;}
        case OP_UPDATE_UB:{need(n>=16,"Truncated uniform update");uint64_t a[2];memcpy(a,p,16);need(a[0] && a[1]<=n-16,"Invalid uniform update");
            if(indlog_left && (indlog_mask&16) && a[1]<=64){std::string w;char b[16];for(unsigned i=0;i<a[1]/4 && i<8;i++){uint32_t v;memcpy(&v,p+16+i*4,4);snprintf(b,sizeof b,"%s%x",i?",":"",v);w+=b;}INDLOG("NVN IND ubupdate dst=%#llx bytes=%llu data=%s",(unsigned long long)a[0],(unsigned long long)a[1],w.c_str());}if(gscull_mask()&64)cpu_access(a[0],a[1],11);zc::mark(a[0],a[1]);invalidate_cpu_range(a[0],a[1]);memcpy(reinterpret_cast<void*>(a[0]),p+16,a[1]);
#ifdef DM_GAME_ETERNAL
            bindless::ub_written(a[0],a[1]);
#endif
            break;}
        case OP_SET_RT:state.rt=payload<p_set_rt>(p,n);break;
        case OP_CLEAR_COLOR:{auto a=payload<p_clear_color>(p,n);clear_attachment(&a,nullptr);break;}
        case OP_COUNT_+9:{auto a=payload<xbg_typed_clear>(p,n);clear_attachment(&a.color,nullptr,a.scalar);break;}
        case OP_CLEAR_DS:{auto a=payload<p_clear_ds>(p,n);clear_attachment(nullptr,&a);break;}
        case OP_VIEWPORTS:{auto a=payload<p_viewports>(p,n);need(a.first==0 && a.n==1,"Multiple viewports unsupported");state.viewport.x=a.v[0][0];state.viewport.y=a.v[0][1];state.viewport.width=a.v[0][2];state.viewport.height=a.v[0][3];break;}
        case OP_SCISSOR:{auto a=payload<p_scissor>(p,n);need(a.w>=0 && a.h>=0,"Invalid scissor dimensions");state.scissor={{a.x,a.y},{uint32_t(a.w),uint32_t(a.h)}};break;}
        case OP_DEPTH_RANGE:{auto a=payload<p_depth_range>(p,n);state.viewport.minDepth=a.n;state.viewport.maxDepth=a.f;break;}
        case OP_BIND_PROGRAM:{CPU_SCOPE(Program);auto a=payload<p_bind_program>(p,n);need(!a.prog || a.prog->nstage<=6,"Invalid bound program");for(unsigned st=0;st<6;st++)if(a.stages&(1u<<nvn_stage[st]))state.shader[st]=nullptr;if(!a.prog)break;const std::array<Shader*,6> &loaded=program_shaders(a.prog);missing_program=false;for(unsigned i=0;i<a.prog->nstage;i++){Shader *s=loaded[i];if(!s){missing_program=true;continue;}if(a.stages&(1u<<nvn_stage[s->stage]))state.shader[s->stage]=s;}break;}
        case OP_BIND_STATE:{auto a=payload<p_bind_state>(p,n);switch(a.kind){case 0:{blend_st b;memcpy(&b,a.bytes,sizeof(b));state.blend[b.target]=b;break;}case 1:memcpy(&state.color,a.bytes,sizeof(state.color));break;case 2:memcpy(&state.mask,a.bytes,sizeof(state.mask));break;case 3:memcpy(&state.ms,a.bytes,sizeof(state.ms));break;case 4:memcpy(&state.poly,a.bytes,sizeof(state.poly));break;case 5:memcpy(&state.ds,a.bytes,sizeof(state.ds));break;default:xbg_fatalf("Unknown NVN state object %d",a.kind);}break;}
        case OP_BIND_VATTR:{auto a=variable_payload<p_bind_vattr>(p,n);need(a.first==0 && a.n>=0 && a.n<=16 && n>=offsetof(p_bind_vattr,st)+size_t(a.n)*4,"Invalid vertex attribute record");need(xbg_vertex_attributes_replace(state.attrib,reinterpret_cast<const uint32_t*>(a.st),a.n)==0,"Invalid vertex attribute replacement");break;}
        case OP_BIND_VSTREAM:{auto a=variable_payload<p_bind_vstream>(p,n);need(a.first>=0 && a.n>=0 && a.first+a.n<=16 && n>=offsetof(p_bind_vstream,st)+size_t(a.n)*sizeof(vs_st),"Invalid vertex stream record");memcpy(state.stream+a.first,a.st,a.n*sizeof(vs_st));break;}
        case OP_BIND_VBUF:{auto a=variable_payload<p_bind_vbuf>(p,n);need(a.first>=0 && a.n>=0 && a.first+a.n<=16 && n>=offsetof(p_bind_vbuf,r)+size_t(a.n)*sizeof(NVNbufferRange),"Invalid vertex buffer record");memcpy(state.vb+a.first,a.r,a.n*sizeof(NVNbufferRange));break;}
        case OP_BIND_UBO:case OP_BIND_SSBO:{auto a=payload<p_bind_buf>(p,n);need(a.stage>=0 && a.stage<6 && a.index>=0 && a.index<16,"Invalid shader buffer slot");(h.op==OP_BIND_UBO?state.ub:state.sb)[a.stage][a.index]={a.addr,a.size};++buf_gen[a.stage];break;}
        case OP_BIND_TEX:case OP_BIND_SAMP:case OP_BIND_IMG:{auto a=variable_payload<p_bind_handles>(p,n);need(a.stage>=0 && a.stage<6 && a.first>=0 && a.n>=0 && a.n<=32 && a.first+a.n<=(h.op==OP_BIND_IMG?16:128) && n>=offsetof(p_bind_handles,h)+size_t(a.n)*8,"Invalid descriptor binding record");uint64_t *dst=h.op==OP_BIND_IMG?state.img[a.stage]:h.op==OP_BIND_SAMP?state.samp[a.stage]:state.tex[a.stage];memcpy(dst+a.first,a.h,a.n*8);++tex_gen[a.stage];break;}
        case OP_STENCIL:{auto a=payload<p_stencil>(p,n);need(a.face>=0 && a.face<=3 && a.which>=0 && a.which<=2,"Invalid stencil state");for(unsigned i=0;i<2;i++)if(a.face&(1<<i)){if(a.which==0)state.stencil_compare[i]=a.value_mask;else if(a.which==1)state.stencil_write[i]=a.mask;else state.stencil_ref[i]=a.ref;}break;}
        case OP_POLY_OFFSET:{auto a=payload<p_poly_offset>(p,n);state.bias[0]=a.factor;state.bias[1]=a.units;state.bias[2]=a.clamp;break;}
        case OP_DRAW:{auto a=payload<p_draw>(p,n);draw(a.prim,a.first,a.count,nullptr);break;}
        case OP_DRAW_IDX:{auto a=payload<p_draw_idx>(p,n);draw(a.prim,0,a.count,&a);break;}
        case OP_DISPATCH:dispatch(payload<p_dispatch>(p,n));break;
        // Commands ends the open pass and records a full barrier. The explicit barrier and finish() recorded the same barrier
        // twice more with no command between them (3 per game barrier, ~130 per D2R fight frame), which Vulkan treats as one.
        // A/B target barrier3 records all three again.
        // [DOOM] NVN barriers (~118 a frame) ended the open pass and placed two full barriers each: on a tiler every split stores and
        // reloads the whole render target. The engine orders hazards itself (images: last_write/barrier_seq in prepare_read;
        // buffers: pending GPU results through pending_view and the lazy storage barrier), so the guest barrier is redundant
        // there. DM_GFX_GUEST_BARRIER=1 honours it again.
        case OP_BARRIER:{if(guest_barrier<0){const char *e=getenv("DM_GFX_GUEST_BARRIER");guest_barrier=e?atoi(e)!=0:0;}if(!guest_barrier && !capture.active && !storage_image_draw){++guest_barriers_skipped;break;}storage_image_draw=false;Commands c;if(ab_off("barrier3")){VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};b.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;vkCmdPipelineBarrier(c.command,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&b,0,nullptr,0,nullptr);c.finish();}break;}
        case OP_SET_TEX_POOL:{auto a=payload<p_set_pool>(p,n);need(a.pool,"Null texture pool");state.texture_pool=*a.pool;
#ifdef DM_GAME_ETERNAL
            {static std::set<std::pair<uintptr_t,int32_t>> seen;if(seen.size()<16 && seen.insert({uintptr_t(a.pool->pool?a.pool->pool->mem:nullptr)+uintptr_t(a.pool->off),a.pool->n}).second)
                xbg_logf("NVN bindless: texture pool set mem=%p off=%lld n=%d (mirror %u%s)",a.pool->pool?(void*)a.pool->pool->mem:nullptr,(long long)a.pool->off,a.pool->n,bindless::POOL,a.pool->n>int32_t(bindless::POOL)?": LARGER, rebuild the shaders with POOL_TEX":"");}
#endif
            break;}
        case OP_SET_SAMP_POOL:{auto a=payload<p_set_pool>(p,n);need(a.pool,"Null sampler pool");state.sampler_pool=*a.pool;
#ifdef DM_GAME_ETERNAL
            {static std::set<std::pair<uintptr_t,int32_t>> seen;if(seen.size()<16 && seen.insert({uintptr_t(a.pool->pool?a.pool->pool->mem:nullptr)+uintptr_t(a.pool->off),a.pool->n}).second)
                xbg_logf("NVN bindless: sampler pool set mem=%p off=%lld n=%d (mirror %u%s)",a.pool->pool?(void*)a.pool->pool->mem:nullptr,(long long)a.pool->off,a.pool->n,bindless::POOL,a.pool->n>int32_t(bindless::POOL)?": LARGER, rebuild the shaders with POOL_SAMP":"");}
#endif
            break;}
        case OP_COPY_B2T:{auto q=payload<p_copy_b2t>(p,n);alias_check(0,0,"");if(alias_log>0){static std::map<uint64_t,unsigned> seen;unsigned &c=seen[q.tex?q.tex->serial:0];if(c++<3)xbg_logf("NVN copy-b2t src=%#llx -> texture serial=%llu fmt=%#x region=%d,%d %dx%d",(unsigned long long)q.src,(unsigned long long)(q.tex?q.tex->serial:0),q.tex?q.tex->d.format:0,q.r.xoffset,q.r.yoffset,q.r.width,q.r.height);}copy_texture_buffer(q,false);break;}
        case OP_COPY_T2B:{auto q=payload<p_copy_b2t>(p,n);alias_check(0,0,"");if(alias_log>0){static std::map<uint64_t,unsigned> seen;if(seen[q.tex?q.tex->serial:0]++<3)xbg_logf("NVN copy-t2b texture serial=%llu fmt=%#x -> %#llx",(unsigned long long)(q.tex?q.tex->serial:0),q.tex?q.tex->d.format:0,(unsigned long long)q.src);}copy_texture_buffer(q,true);break;}
        case OP_COPY_T2T:copy_texture(payload<p_copy_t2t>(p,n));break;
        case OP_CLEAR_TEX:clear_texture(payload<p_clear_tex>(p,n));break;
        case OP_COPY_STRIDE:state.copy_stride=payload<p_copy_stride>(p,n).stride;need(state.copy_stride>=0,"Negative copy stride");break;
        case OP_COPY_IMAGE_STRIDE:state.copy_image_stride=payload<p_copy_stride>(p,n).stride;need(state.copy_image_stride>=0,"Negative copy image stride");break;
        case OP_BLEND_COLOR:{auto a=payload<p_blend_color>(p,n);memcpy(state.blend_color,a.rgba,16);break;}
        case OP_COUNT_:{uint32_t size=payload<uint32_t>(p,n);need(size && size<=properties.limits.maxTessellationPatchSize,"Invalid tessellation patch size");state.patch_size=size;break;}
        case OP_COUNT_+1:{auto s=payload<sync_t>(p,n);need(s.fenced && s.fence<=submitted+1,"Command wait on unresolved external sync");
            // GPU-side wait on an earlier fence of this same in-order queue: already
            // satisfied by submission order (every operation starts with a barrier).
            break;}
        case OP_COUNT_+2:{uint64_t addr=payload<uint64_t>(p,n);need(addr,"Null indirect dispatch address");
            {Buffer view;if(gpu_indirect>0 && !capture.active && overlaps_pending(addr,12) && pending_view(addr,12,4,view)){p_dispatch a{1,1,1,0};dispatch_indirect=&view;dispatch(a);dispatch_indirect=nullptr;++gpu_indirect_draws;break;}}
            cpu_access(addr,12,5);uint32_t xyz[3];memcpy(xyz,reinterpret_cast<void*>(addr),12);p_dispatch a{int32_t(xyz[0]),int32_t(xyz[1]),int32_t(xyz[2]),0};dispatch(a);break;}
        case OP_COUNT_+3:execute_indirect(payload<xbg_indirect>(p,n),false);break;
        case OP_COUNT_+7:execute_draw_call(payload<xbg_draw_call>(p,n));break;
        case OP_COUNT_+8:execute_indirect(payload<xbg_indirect>(p,n),true);break;
        case OP_COUNT_+4:{auto a=payload<xbg_wait_event>(p,n);need(a.address && a.mode<=1,"Invalid event wait");
            for(auto *list:{&pending_events,&recording_events})if(std::any_of(list->begin(),list->end(),[&](const PendingEvent &e){return e.addr==a.address;})){complete_all();break;}
            auto deadline=std::chrono::steady_clock::now()+std::chrono::nanoseconds(cfg.fence_timeout_ns);for(;;){uint32_t value=__atomic_load_n(reinterpret_cast<uint32_t*>(a.address),__ATOMIC_ACQUIRE);if(a.mode==0?value==a.value:int32_t(value-a.value)>=0)break;need(std::chrono::steady_clock::now()<deadline,"NVN event wait timeout");std::this_thread::yield();}break;}
        case OP_COUNT_+5:state.bounds=payload<xbg_depth_bounds>(p,n);break;
        case OP_COUNT_+6:resolve_texture(payload<p_copy_t2t>(p,n));break;
        case OP_X_PRIM_RESTART:state.restart=payload<p_prim_restart>(p,n);break;
        case OP_X_DEPTH_CLAMP:state.depth_clamp=payload<p_flag>(p,n).on!=0;break;
        case OP_X_RAST_DISCARD:state.rast_discard=payload<p_flag>(p,n).on!=0;break;
        case OP_X_RENDER_COND:condr::set(payload<p_render_cond>(p,n));break;
        case OP_X_FENCE_SYNC:break;   // fenced by the submit (hle_nvn.c nvnQueueSubmitCommands); nothing to replay
        case OP_X_CLEAR_BUF:{auto a=payload<p_clear_buf>(p,n);need(a.addr && !(a.addr&3) && a.size<=256ull*1024*1024,"Invalid buffer clear");uint64_t bytes=a.size&~uint64_t(3);if(!bytes)break;
            // Ordered like the CPU path of COPY_B2B: earlier GPU results in the range are resolved first, then the CPU fill is the new content
            cpu_access(a.addr,bytes,11);zc::mark(a.addr,bytes);invalidate_cpu_range(a.addr,bytes);uint32_t *d=reinterpret_cast<uint32_t*>(a.addr);for(uint64_t i=0;i<bytes/4;i++)d[i]=a.value;break;}
        case OP_RESET_COUNTER:{uint64_t type=payload<uint64_t>(p,n);need(type==NVN_COUNTER_TYPE_SAMPLES_PASSED,"Unsupported pipeline counter reset");state.samples_passed=0;end_occlusion_query();++counter_epoch;state.count_samples=true;++counter_ops[0];break;}   // the open run belongs to the old epoch
        case OP_REPORT_COUNTER:{need(n>=16,"Truncated counter report");uint64_t type,addr;memcpy(&type,p,8);memcpy(&addr,p+8,8);need(addr,"Null counter output");need(type==NVN_COUNTER_TYPE_TIMESTAMP || type==NVN_COUNTER_TYPE_SAMPLES_PASSED,"Unsupported pipeline statistics query");need(timestamp_bits,"Queue family does not support GPU timestamps");++counter_ops[type==NVN_COUNTER_TYPE_TIMESTAMP?1:2];if(type==NVN_COUNTER_TYPE_SAMPLES_PASSED)samples_report_seen=true;
            PendingReport r{addr,type,counter_epoch,epochs[counter_epoch].size(),nullptr,VK_NULL_HANDLE,0,0,false};
            if(type==NVN_COUNTER_TYPE_TIMESTAMP && !heavy_timestamps && !ab_off("timestamps")){
                // A bottom-of-pipe timestamp already waits for all earlier work and may be written inside a render pass: no pass
                // end and no full barriers, so a timestamp report no longer splits a pass on a tiling GPU (4 per D2R frame).
                // Samples reports keep the pass end below: it closes the occlusion run they sum.
                timestamp_query(r.ts,r.ts_index,r.slot);   // a new pool is reset outside the pass first
                Slot &ts=recording_slot();++ts.ops;++perf.ops;vkCmdWriteTimestamp(ts.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,r.ts,r.ts_index);}
            else if(type==NVN_COUNTER_TYPE_SAMPLES_PASSED && samples_inpass() && open_pass.cmd && open_pass.cmd==recording_slot().cmd && !ab_off("samples")){
                // [ETERNAL] A samples report inside an open pass (~250 a gameplay frame in Eternal, each one ending the pass with two
                // full barriers: 335 passes a frame): close the current occlusion run in the pass (a run never spans passes, so its
                // query began in this pass instance, where vkCmdEndQuery is allowed) and mark completion with a bottom-of-pipe
                // timestamp, as timestamp reports do. The report already counts that run (epoch entries are added when a run begins)
                // and is resolved on the CPU after its slot's fence, so no barrier is needed; the next counted draw opens a new run.
                end_occlusion_query();timestamp_query(r.ts,r.ts_index,r.slot);   // a new timestamp pool ends the pass first (rare)
                Slot &ts=recording_slot();++ts.ops;++perf.ops;vkCmdWriteTimestamp(ts.cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,r.ts,r.ts_index);++samples_inpass_n;}
            else{Commands c;timestamp_query(r.ts,r.ts_index,r.slot);vkCmdWriteTimestamp(c.command,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,r.ts,r.ts_index);c.finish();}
            pending_reports.push_back(r);rep_box.add(r.addr,16);break;}
        default:xbg_fatalf("NVN opcode %u at %#llx not implemented",h.op,(unsigned long long)uintptr_t(pc));
        }
        pc+=h.size;
    }
}
PerfCounts perf_counts(){return {pipeline_objects.size(),layout_cache.size(),sampler_cache.size(),render_pass_cache.size(),images.size(),host_segments.size(),host_bytes};}
void destroy_slots(){
    poolreset::drain();for(auto &s:slots)s.reset_queued=false;
    for(unsigned i=0;i<slot_max;i++)texel_evict(i,true);
    for(auto &s:slots){release_descriptors(s);for(auto &v:s.texel_views)vkDestroyBufferView(cfg.device,v.second,nullptr);s.texel_views.clear();s.retire.run();for(auto &f:s.framebuffers)vkDestroyFramebuffer(cfg.device,f.second,nullptr);s.framebuffers.clear();for(auto p:s.pools)vkDestroyDescriptorPool(cfg.device,p,nullptr);s.pools.clear();s.pool_next=0;s.stream.release();s.readback.release();s.viewed.clear();s.guard.clear();s.pro_ops.clear();s.pro=VK_NULL_HANDLE;if(s.fence)vkDestroyFence(cfg.device,s.fence,nullptr);if(s.timestamps)vkDestroyQueryPool(cfg.device,s.timestamps,nullptr);if(s.prof_pool)vkDestroyQueryPool(cfg.device,s.prof_pool,nullptr);for(auto q:s.occlusion_pools)vkDestroyQueryPool(cfg.device,q,nullptr);for(auto q:s.timestamp_pools)vkDestroyQueryPool(cfg.device,q,nullptr);if(s.pool)vkDestroyCommandPool(cfg.device,s.pool,nullptr);s=Slot{};}
    slot_index=0;snapshot_reset();
}
} // namespace

// Zero-copy probe (C097): can exportable host-visible Vulkan memory be mmap-ed at an address we choose?
// If yes, guest NVN memory pools can be re-backed by GPU-visible memory in place (iOS: Metal buffers on pool memory).
void zero_copy_probe(){
    for(uint32_t i=0;i<memories.memoryTypeCount;i++)xbg_logf("NVN caps memtype %u flags=%#x heap=%u heapsize=%lluMB",i,memories.memoryTypes[i].propertyFlags,memories.memoryTypes[i].heapIndex,(unsigned long long)(memories.memoryHeaps[memories.memoryTypes[i].heapIndex].size>>20));
    auto getfd=reinterpret_cast<PFN_vkGetMemoryFdKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetMemoryFdKHR"));
    if(!getfd){xbg_logf("NVN caps zerocopy getfd=missing");return;}
    const VkDeviceSize n=4<<20;
    for(uint32_t want:{uint32_t(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT|VK_MEMORY_PROPERTY_HOST_CACHED_BIT),uint32_t(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)}){
        uint32_t type=UINT32_MAX;for(uint32_t i=0;i<memories.memoryTypeCount;i++)if((memories.memoryTypes[i].propertyFlags&want)==want){type=i;break;}
        if(type==UINT32_MAX){xbg_logf("NVN caps zerocopy flags=%#x type=none",want);continue;}
        for(VkExternalMemoryHandleTypeFlagBits ht:{VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT,VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT}){
            VkExportMemoryAllocateInfo ex{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};ex.handleTypes=ht;
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.pNext=&ex;ai.allocationSize=n;ai.memoryTypeIndex=type;VkDeviceMemory mem{};
            VkResult r=vkAllocateMemory(cfg.device,&ai,nullptr,&mem);if(r!=VK_SUCCESS){xbg_logf("NVN caps zerocopy flags=%#x handle=%#x alloc=%d",want,unsigned(ht),r);continue;}
            VkMemoryGetFdInfoKHR gi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};gi.memory=mem;gi.handleType=ht;int fd=-1;r=getfd(cfg.device,&gi,&fd);
            int ok=0;void *vk=nullptr;
            if(r==VK_SUCCESS && fd>=0){
                void *at=mmap(nullptr,n,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0);
                void *m=at==MAP_FAILED?MAP_FAILED:mmap(at,n,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_FIXED,fd,0);
                if(m!=MAP_FAILED && vkMapMemory(cfg.device,mem,0,n,0,&vk)==VK_SUCCESS){
                    memset(m,0x5a,n);static_cast<uint8_t*>(m)[12345]=0x77;
                    if(!(want&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)){VkMappedMemoryRange rr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};rr.memory=mem;rr.size=VK_WHOLE_SIZE;vkInvalidateMappedMemoryRanges(cfg.device,1,&rr);}
                    ok=static_cast<uint8_t*>(vk)[12345]==0x77 && static_cast<uint8_t*>(vk)[0]==0x5a ? 1 : 2;
                    vkUnmapMemory(cfg.device,mem);
                }
                if(at!=MAP_FAILED)munmap(at,n);close(fd);
            }
            xbg_logf("NVN caps zerocopy flags=%#x type=%u handle=%#x getfd=%d mmap_fixed_shared=%s",want,type,unsigned(ht),r,ok==1?"OK":ok==2?"MISMATCH":"FAIL");
            vkFreeMemory(cfg.device,mem,nullptr);
        }
    }
}
extern "C" int xbg_game_initialize(const xbg_game_config *c,char *error,size_t bytes){
    if(!c || c->size!=sizeof(*c) || !c->physical || !c->device || !c->queue || !c->shader_directory || !c->fence_timeout_ns){if(error&&bytes)snprintf(error,bytes,"Invalid xbg_game_config");return -1;}
    std::lock_guard<std::recursive_mutex> lock(mutex);if(initialized){if(error&&bytes)snprintf(error,bytes,"Game graphics already initialized");return -1;}
#ifdef DM_COMPLETION_WAIT_SELFTEST
    if(const char *test=getenv("DM_GFX_COMPLETION_WAIT_TEST"))if(!strcmp(test,"1")){
        // 隔离测试在资源/线程初始化前只跑一次；失败不准进入游戏，不污染真实 completed。
        // Run isolated tests once before resource/thread initialization; failure blocks the game and never changes the real completed counter.
        static bool tested=false;static int result;static char report[256];
        if(!tested){result=xbg_completion_wait_selftest(report,sizeof report);tested=true;}
        if(c->log)c->log(c->userdata,report);else fprintf(stderr,"[xbg] %s\n",report);
        if(result){if(error&&bytes)snprintf(error,bytes,"%s",report);return -1;}
    }
#endif
    // 沿用宿主保证初始化/关闭时没有活跃等待者的前提；不引入重置通知或新会话世代。
    // Retain the host's quiescent initialize/shutdown requirement; do not add reset notifications or session generations.
    fold_completion_wait_stats();completion_wait_enabled=completion_wait_default;
    if(const char *mode=getenv("DM_GFX_COMPLETION_WAIT")){if(!strcmp(mode,"0"))completion_wait_enabled=false;else if(!strcmp(mode,"1"))completion_wait_enabled=true;}
    {std::string dir=c->shader_directory?c->shader_directory:"";size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-legacy-waitall").c_str(),"rb");if(m){legacy_waitall=fgetc(m)=='1';fclose(m);}}
    cfg=*c;xbg_logf("NVN completion_wait enabled=%d legacy_waitall=%d",int(completion_wait_enabled),int(legacy_waitall));vkGetPhysicalDeviceProperties(cfg.physical,&properties);vkGetPhysicalDeviceMemoryProperties(cfg.physical,&memories);{char line[512];int at=snprintf(line,sizeof line,"NVN caps memory types");for(uint32_t i=0;i<memories.memoryTypeCount && at<int(sizeof line)-24;i++)at+=snprintf(line+at,sizeof line-at," %u:%#x/h%u",i,unsigned(memories.memoryTypes[i].propertyFlags),memories.memoryTypes[i].heapIndex);xbg_logf("%s",line);}
    VkPhysicalDeviceProperties2 pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};pp.pNext=&subgroup;vkGetPhysicalDeviceProperties2(cfg.physical,&pp);
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] bindless pool arrays (namespace bindless): descriptor indexing must be enabled on the device (vulkan_present.cpp) and
    // the update-after-bind limits must hold set 1 (2 x POOL sampled images + POOL samplers, every stage) plus set 0.
    // Marker gfx-bindless-force (or DM_GFX_BINDLESS_FORCE=1) ignores short limits (logged).
    {bindless::available=false;const uint32_t P=bindless::POOL;
     VkPhysicalDeviceDescriptorIndexingPropertiesEXT di{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES_EXT};VkPhysicalDeviceProperties2 dp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};dp.pNext=&di;vkGetPhysicalDeviceProperties2(cfg.physical,&dp);
     const int enabled=&dm_vk_descriptor_indexing?dm_vk_descriptor_indexing:0;bool forced=false;
     {const char *e=getenv("DM_GFX_BINDLESS_FORCE");if(e)forced=atoi(e)!=0;std::string dir=cfg.shader_directory?cfg.shader_directory:"";size_t cut=dir.find_last_of('/');
      if(FILE *q=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-bindless-force").c_str(),"rb")){forced=fgetc(q)!='0';fclose(q);}}
     const bool limits=di.maxPerStageDescriptorUpdateAfterBindSampledImages>=2*P+64 && di.maxPerStageDescriptorUpdateAfterBindSamplers>=P+64 && di.maxDescriptorSetUpdateAfterBindSampledImages>=2*P+256
        && di.maxDescriptorSetUpdateAfterBindSamplers>=P+256 && di.maxPerStageUpdateAfterBindResources>=3*P+128;
     if(!enabled)bindless::why_unavailable="VK_EXT_descriptor_indexing (partially bound + sampled-image update-after-bind) not enabled on the device";
     else if(!cfg.enabled_core.shaderSampledImageArrayDynamicIndexing)bindless::why_unavailable="shaderSampledImageArrayDynamicIndexing disabled";
     else if(!limits && !forced)bindless::why_unavailable="update-after-bind limits below the pool mirror (marker gfx-bindless-force / DM_GFX_BINDLESS_FORCE=1 to try anyway)";
     else{bindless::available=true;bindless::why_unavailable.clear();}
     xbg_logf("NVN bindless pools available=%d%s%s (device flags %#x, dynamicIndexing=%u nonUniform=%u, uab per-stage sampled=%u samplers=%u resources=%u, uab set sampled=%u samplers=%u, pool arrays %u)",
        int(bindless::available),bindless::available?"":": ",bindless::why_unavailable.c_str(),unsigned(enabled),unsigned(cfg.enabled_core.shaderSampledImageArrayDynamicIndexing),unsigned(di.shaderSampledImageArrayNonUniformIndexingNative),
        di.maxPerStageDescriptorUpdateAfterBindSampledImages,di.maxPerStageDescriptorUpdateAfterBindSamplers,di.maxPerStageUpdateAfterBindResources,di.maxDescriptorSetUpdateAfterBindSampledImages,di.maxDescriptorSetUpdateAfterBindSamplers,P);}
#endif
    VkPhysicalDeviceFeatures available;vkGetPhysicalDeviceFeatures(cfg.physical,&available);const VkBool32 *want=reinterpret_cast<const VkBool32*>(&cfg.enabled_core),*have=reinterpret_cast<const VkBool32*>(&available);for(size_t i=0;i<sizeof(available)/sizeof(VkBool32);i++)if(want[i]&&!have[i]){if(error&&bytes)snprintf(error,bytes,"Requested enabled feature %zu is unsupported",i);return -1;}
    uint32_t count;vkGetPhysicalDeviceQueueFamilyProperties(cfg.physical,&count,nullptr);std::vector<VkQueueFamilyProperties> queues(count);vkGetPhysicalDeviceQueueFamilyProperties(cfg.physical,&count,queues.data());if(cfg.queue_family>=count || (queues[cfg.queue_family].queueFlags&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT))!=(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)){if(error&&bytes)snprintf(error,bytes,"Graphics+compute queue family required");return -1;}
    timestamp_bits=queues[cfg.queue_family].timestampValidBits;
    {const auto &l=properties.limits;VkDeviceSize a=256;for(VkDeviceSize x:{l.minUniformBufferOffsetAlignment,l.minStorageBufferOffsetAlignment,l.minTexelBufferOffsetAlignment,l.optimalBufferCopyOffsetAlignment,l.nonCoherentAtomSize,VkDeviceSize(16)})while(a<x)a<<=1;arena_alignment=a;}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string marker=(cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sync-mode";FILE *m=fopen(marker.c_str(),"rb");sync_mode=false;if(m){sync_mode=fgetc(m)=='1';fclose(m);}}
     {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-defer-events").c_str(),"rb");defer_events=0;if(m){int c=fgetc(m);defer_events=c=='1'?1:c=='2'?2:0;fclose(m);}else if(const char *e=getenv("DM_GFX_DEFER_EVENTS")){int v=atoi(e);defer_events=v==1?1:v==2?2:0;}xbg_logf("NVN defer events=%d (marker gfx-defer-events)",int(defer_events));{FILE *eg=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-event-guard").c_str(),"rb");evguard::enabled=eg!=nullptr;if(eg)fclose(eg);if(evguard::enabled)xbg_logf("NVN event guard on (marker gfx-event-guard)");}{FILE *v=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-vcache").c_str(),"rb");vcache::enabled=false;if(v){vcache::enabled=fgetc(v)!='0';fclose(v);}else if(const char *e=getenv("DM_GFX_VCACHE"))vcache::enabled=atoi(e)!=0;xbg_logf("NVN vertex/index cross-frame cache=%d tracker=%d (marker gfx-vcache)",int(vcache::enabled),int(nvn_dirty_since!=nullptr));}
     {FILE *v=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-tex-dirty").c_str(),"rb");tex_dirty=false;if(v){tex_dirty=fgetc(v)!='0';fclose(v);}else if(const char *e=getenv("DM_GFX_TEX_DIRTY"))tex_dirty=atoi(e)!=0;
      xbg_logf("NVN texture checks through the dirty tracker=%d (marker gfx-tex-dirty)",int(tex_dirty));}{FILE *b=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-native-bc").c_str(),"rb");native_bc=false;if(b){native_bc=fgetc(b)!='0';fclose(b);}else if(const char *e=getenv("DM_GFX_NATIVE_BC"))native_bc=atoi(e)!=0;xbg_logf("NVN native BC textures=%d (marker gfx-native-bc)",int(native_bc));}
     {FILE *b=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-noload").c_str(),"rb");noload_enabled=false;if(b){noload_enabled=fgetc(b)!='0';fclose(b);}else if(const char *e=getenv("DM_GFX_NOLOAD"))noload_enabled=atoi(e)!=0;xbg_logf("NVN proven full-overwrite first draws skip the color load=%d (marker gfx-noload; A/B target noload)",int(noload_enabled));}{FILE *q=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-bright").c_str(),"rb");bright::enabled=true;if(q){bright::enabled=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv("DM_GFX_BRIGHT"))bright::enabled=atoi(e)!=0;xbg_logf("NVN 3D brightening=%d (marker gfx-bright; A/B target bright)",int(bright::enabled));}{FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-perf-sample").c_str(),"rb");perf_sample=32;if(m){if(fscanf(m,"%u",&perf_sample)!=1)perf_sample=32;fclose(m);}else if(const char *e=getenv("DM_GFX_PERF_SAMPLE"))perf_sample=unsigned(atoi(e));perf_frame_timed=perf_sample!=0;perf_timed_frames=0;xbg_logf("NVN perf timing every %u frames (marker gfx-perf-sample; 0 = off)",perf_sample);}}
    // [DOOM r1, ported] Chunked submit and ring depth (submit_chunk, chunk_mid_check, ring_slot). DM_GFX_SLOTS: 3 = 3-slot ring, else 2;
    // DM_GFX_CHUNK_MID: 1 = mid-submit cuts with forced checks every 32 draws, N > 1 = every N, unset / 0 = off (also off without chunks);
    // DM_GFX_SUBMIT_CHUNK_US: translation budget of a chunk, 0 = one submission per present; DM_GFX_CHUNK_OPEN_US [ETERNAL]: extra budget
    // before a cut may end an open render pass. Read here, before any slot is used, and fixed for the session. DOOM defaults since 31.10
    // (round 1 A/B, heavy windows 38.3 -> 40.9 fps, frame 26.1 -> 24.4 ms): DOOM: 1000 us + mid-submit cuts + 3 slots (Eternal: 4000 us, see the top of the ring block); the former Eternal
    // behaviour is DM_GFX_SUBMIT_CHUNK_US=2000 DM_GFX_CHUNK_MID=0 DM_GFX_SLOTS=2.
    {const char *e=getenv("DM_GFX_SUBMIT_CHUNK_US"),*oe=getenv("DM_GFX_CHUNK_OPEN_US");chunk::us=e?atoll(e):4000;chunk::open_extra_us=oe?std::max(0ll,atoll(oe)):0;
     const char *sv=getenv("DM_GFX_SLOTS"),*mv=getenv("DM_GFX_CHUNK_MID");const int sn=sv?atoi(sv):3,mn=mv?atoi(mv):1;
     slot_count=sn>=3?3:2;chunk::mid=chunk::us>0 && mn>0?(mn==1?32u:unsigned(mn)):0;
     {const char *dv=getenv("DM_GFX_CHUNK_DIAG");chunk::diag=dv&&*dv?atoi(dv)!=0:chunk::us>0;}
     chunk::max_ticks=properties.limits.timestampPeriod>0?uint64_t(1e9/properties.limits.timestampPeriod):0;
     chunk::acc_ns=chunk::seen_submits=chunk::seen_draws=chunk::t0=chunk::next_try=0;chunk::subs_ema=4;chunk::frame_serial=0;chunk::was_open=false;
     chunk::next_serial=chunk::last_end=chunk::busy_ticks=0;for(auto &sp:chunk::spans)sp=chunk::Span{};
     chunk::mid_cuts=chunk::end_cuts=chunk::not_ready=chunk::checks=chunk::budget_short=chunk::open_short=chunk::mid_open=chunk::guest_submits=chunk::guest_ns=chunk::guest_max_ns=chunk::rebases=chunk::bad_spans=0;
     char cuts[128];if(chunk::us<=0)snprintf(cuts,sizeof cuts,"chunks off (one submit per present)");else if(chunk::mid)snprintf(cuts,sizeof cuts,"chunk %lld us, mid-submit cuts at pass ends or every %u draws, open pass +%lld us",chunk::us,chunk::mid,chunk::open_extra_us);else snprintf(cuts,sizeof cuts,"chunk %lld us, cuts at guest-submit ends",chunk::us);
     xbg_logf("NVN submit: %s, %u slots%s (DM_GFX_SUBMIT_CHUNK_US / DM_GFX_CHUNK_MID / DM_GFX_SLOTS / DM_GFX_CHUNK_OPEN_US%s)",cuts,slot_count,sn>3?" (DM_GFX_SLOTS above 3 clamped)":"",chunk::diag?"; NVN PERF chunk on":"");}
    for(auto &sl:slots)sl=Slot{};slot_index=0;pass_prof_enabled=false;pass_prof_next=300;pass_prof_period=600;pass_prof_until=UINT64_MAX;pass_prof_frame=UINT64_MAX;pass_prof_draws=0;pass_prof_queries=pass_prof_slots=pass_prof_skipped_slots=0;perf=Perf{};for(auto &c:perf_timing_before)c=XbgCpuTiming::Counter{};static_arena.cached=false;support_static.clear();format_property_cache.clear();for(auto &k:format_flat_known)k=false;
    VkPhysicalDeviceShaderDrawParametersFeatures draw_parameters{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};features.pNext=&draw_parameters;vkGetPhysicalDeviceFeatures2(cfg.physical,&features);if(cfg.enabled_shader_draw_parameters && !draw_parameters.shaderDrawParameters){if(error&&bytes)snprintf(error,bytes,"shaderDrawParameters unsupported");return -1;}
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cp.queueFamilyIndex=cfg.queue_family;cp.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;VkResult r=vkCreateCommandPool(cfg.device,&cp,nullptr,&command_pool);if(r!=VK_SUCCESS){if(error&&bytes)snprintf(error,bytes,"vkCreateCommandPool=%d",r);return r;}
    VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};std::vector<uint8_t> cache_data=load_pipeline_cache();cache.initialDataSize=cache_data.size();cache.pInitialData=cache_data.empty()?nullptr:cache_data.data();r=vkCreatePipelineCache(cfg.device,&cache,nullptr,&pipeline_cache);if(r!=VK_SUCCESS){vkDestroyCommandPool(cfg.device,command_pool,nullptr);command_pool=VK_NULL_HANDLE;if(error&&bytes)snprintf(error,bytes,"vkCreatePipelineCache=%d",r);return r;}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string base=cut==std::string::npos?dir:dir.substr(0,cut);
     const bool rewrites_fault=xbg_adreno_rewrites_fault(properties.vendorID,properties.deviceName);
     if(rewrites_fault)xbg_logf("NVN Adreno 740/750 (device \"%s\"): the quad-derivative and warp32 rewrites default off; a marker file still turns either on",properties.deviceName);
     auto sw=[&](const char *marker,const char *env){FILE *q=fopen((base+marker).c_str(),"rb");const bool present=q!=nullptr;int c=-1;if(q){c=fgetc(q);fclose(q);}return xbg_adreno_rewrite_option(present,c,getenv(env),rewrites_fault);};
     quad_derivatives=sw("/gfx-quad-derivatives","DM_GFX_QUAD_DERIVATIVES");
     warp32=sw("/gfx-warp32","DM_GFX_WARP32");
     xbg_logf("NVN quad shuffles to fine derivatives=%d (marker gfx-quad-derivatives)",int(quad_derivatives));
     xbg_logf("NVN 32-lane warps in wider subgroups=%d subgroup=%u (marker gfx-warp32)",int(warp32),subgroup.subgroupSize);}
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');std::string base=cut==std::string::npos?dir:dir.substr(0,cut);
     auto dm=[&](const char *marker,const char *env){FILE *q=fopen((base+marker).c_str(),"rb");bool on=false;if(q){on=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv(env))on=atoi(e)!=0;return on;};
     ldc_fold=dm("/gfx-ldc-fold","DM_GFX_LDC_FOLD");forward_temps=dm("/gfx-forward-temps","DM_GFX_FORWARD_TEMPS");nan_minmax=dm("/gfx-nan-minmax","DM_GFX_NAN_MINMAX");
     xbg_logf("NVN NaN-ignoring min / max / clamp like Maxwell=%d (marker gfx-nan-minmax)",int(nan_minmax));
     xbg_logf("NVN translator output clean-up: component fold=%d (marker gfx-ldc-fold) forwarded temporaries=%d (marker gfx-forward-temps)",int(ldc_fold),int(forward_temps));
     // [ETERNAL gpu-ports, from DOOM 2016 r3] default ON (all four are exact / behaviour-preserving; =0 or a marker file holding 0 turns one off). Read here, before warm::start and the first shader load / pass.
     auto dm_on=[&](const char *marker,const char *env){FILE *q=fopen((base+marker).c_str(),"rb");bool on=true;if(q){on=fgetc(q)!='0';fclose(q);}else if(const char *e=getenv(env))on=atoi(e)!=0;return on;};
     ldc_canon=dm_on("/gfx-ldc-canon","DM_GFX_LDC_CANON");f2i_notrunc=dm_on("/gfx-f2i-notrunc","DM_GFX_F2I_NOTRUNC");no_psize=dm_on("/gfx-no-psize","DM_GFX_NO_PSIZE");lazy_clear_on=dm_on("/gfx-lazy-clear","DM_GFX_LAZY_CLEAR");lazy_pending=false;
     xbg_logf("NVN gpu-ports (DOOM 2016): ldc_canon=%d f2i_notrunc=%d no_psize=%d lazy_clear=%d (markers gfx-ldc-canon / gfx-f2i-notrunc / gfx-no-psize / gfx-lazy-clear; DM_GFX_NAN_SAT is logged by the first shader rewrite)",int(ldc_canon),int(f2i_notrunc),int(no_psize),int(lazy_clear_on));
     {FILE *q=fopen((base+"/gfx-shader-reuse").c_str(),"rb");shader_reuse=0;if(q){int c=fgetc(q);shader_reuse=c=='0'?0:c=='2'?2:1;fclose(q);}else if(const char *e=getenv("DM_GFX_SHADER_REUSE"))shader_reuse=atoi(e);
      warm::keep_rewritten=shader_reuse!=0;xbg_logf("NVN shader loads take the warm-up's rewritten SPIR-V=%d (marker gfx-shader-reuse; 2 also rewrites and compares)",shader_reuse);}}
    xbg_module_id_hook=warm::module_id;{std::string lp=warm::list_path();FILE *nw=fopen((lp.substr(0,lp.find_last_of('/'))+"/gfx-no-warm").c_str(),"rb");warm::enabled=!nw;if(nw)fclose(nw);}warm::start();
    wtrack::enabled=false;state=State{};state.color.logic_op=3;state.color.alpha_func=8;for(unsigned i=0;i<8;i++)state.blend[i]={i,2,1,2,1,1,1};stats.reset();timing=XbgCpuTiming(timing_clock);++timing_gen;pipeline_counts={};pipeline_before={};pipeline_tick=0;timing_active=false;timing_first=timing_last=0;live_profile_used=false;descriptor_detail=false;descriptor_timing=XbgDescriptorTiming{};descriptor_root=nullptr;draw_detail=false;draw_timing=XbgDrawTiming{};draw_root=nullptr;completed=0;last_attachment_trace=UINT64_MAX;sampler_mirror_clamp_enabled=VK_FALSE;sampler_minmax_enabled=VK_FALSE;failed=false;error_text[0]=0;initialized=true;
    (void)holes_fix();(void)gs_bypass_mode();(void)gs_bypass_strict();(void)equal_bias_units();gs_bypass.clear();gs_bypass_more.clear();gs_bypass_frame=UINT64_MAX;gs_bypass_clear_req=false;gs_bypass_miss_log.clear();   // [ETERNAL] startup log of the hole-hunt switches, fresh bypass records
    {std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sync-submit").c_str(),"rb");bool sync_submit=false;if(m){sync_submit=fgetc(m)=='1';fclose(m);}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-async-pool-reset").c_str(),"rb");poolreset::enabled=false;if(w){poolreset::enabled=fgetc(w)!='0';fclose(w);}else if(const char *e=getenv("DM_GFX_ASYNC_POOL_RESET"))poolreset::enabled=atoi(e)!=0;poolreset::start();xbg_logf("NVN async command pool reset=%d (marker gfx-async-pool-reset)",int(poolreset::enabled));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-bindcache").c_str(),"rb");if(w){bind_cache_enabled=false;fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-imgcache").c_str(),"rb");if(w){img_cache_enabled=false;fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pass-profile").c_str(),"rb");if(w){pass_prof_enabled=true;unsigned long long from=0,period=0,count=0;if(fscanf(w,"%llu %llu %llu",&from,&period,&count)>=2){pass_prof_next=from;pass_prof_period=period?period:1;if(count)pass_prof_until=from+count;}fclose(w);}}
    // [perf3] DM_GFX_PASS_PROF="from period count" (dm/env; "1" = 300 600 0): the per-pass GPU timestamp profile of the
    // gfx-pass-profile marker without a file push -- one frame every `period` presents logs NVN GPASS lines (tools/gpass_report.py).
    if(!pass_prof_enabled)if(const char *e=getenv("DM_GFX_PASS_PROF"))if(*e && strcmp(e,"0")){unsigned long long from=300,period=600,count=0;std::string v(e);for(char &ch:v)if(ch<'0'||ch>'9')ch=' ';   // dm/env keeps quotes / commas literally
        int k=sscanf(v.c_str(),"%llu %llu %llu",&from,&period,&count);if(k<2){from=300;period=600;count=0;}
        pass_prof_enabled=true;pass_prof_next=from;pass_prof_period=period?period:1;if(count)pass_prof_until=from+count;xbg_logf("NVN pass profile DM_GFX_PASS_PROF from=%llu period=%llu count=%llu",from,period,count);}
    {FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-descmemo").c_str(),"rb");if(w){desc_memo_enabled=false;fclose(w);}xbg_logf("NVN descmemo enabled=%d",int(desc_memo_enabled));desc_reuse();}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-dynpartial").c_str(),"rb");if(w){dyn_partial_enabled=false;fclose(w);}}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-xmemo").c_str(),"rb");if(w){xmemo_enabled=false;fclose(w);}xbg_logf("NVN cross-frame memo enabled=%d",int(xmemo_enabled));}{auto marker=[&](const char *name){FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+name).c_str(),"rb");int c=-1;if(w){c=fgetc(w);fclose(w);}return c;};persistent_fb_enabled=marker("/gfx-no-persistent-fb")<0;slot_pools_enabled=marker("/gfx-no-slot-pools")<0;readback_cached=marker("/gfx-readback-cached")=='1' || (marker("/gfx-readback-cached")<0 && getenv("DM_GFX_READBACK_CACHED") && *getenv("DM_GFX_READBACK_CACHED")=='1');
#ifdef DM_GAME_ETERNAL
        // [ETERNAL] cached readback by default: Turnip's first coherent type is 0x7 (uncached), so the CPU read every writeback (26 MB a
        // frame in game, 27.7 ms) from uncached memory; Qualcomm's driver picks the same cached type either way. DM_GFX_READBACK_CACHED=0
        // or a gfx-readback-cached marker holding 0 turns it off.
        readback_cached=marker("/gfx-readback-cached")=='1' || (marker("/gfx-readback-cached")<0 && !(getenv("DM_GFX_READBACK_CACHED") && *getenv("DM_GFX_READBACK_CACHED")=='0'));
#endif
        texel_memo_enabled=marker("/gfx-no-texel-memo")<0;no_occlusion_queries=marker("/gfx-no-occlusion")=='1';samples_report_seen=false;open_occlusion=OpenOcclusion{};occlusion_queries_started=0;occlusion_batch_enabled=marker("/gfx-query-per-draw")!='1' && marker("/gfx-no-query-batch")<0;heavy_timestamps=marker("/gfx-heavy-timestamps")=='1';xbg_logf("NVN persistent framebuffers=%d slot command pools=%d cached readback=%d texel memo=%d (markers gfx-no-persistent-fb, gfx-no-slot-pools, gfx-readback-cached, gfx-no-texel-memo)",int(persistent_fb_enabled),int(slot_pools_enabled),int(readback_cached),int(texel_memo_enabled));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-wtrack").c_str(),"rb");wtrack::marker=-1;if(w){wtrack::marker=fgetc(w)=='1'?1:0;fclose(w);}wtrack::enabled=wtrack::marker==1;}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-no-wtrack").c_str(),"rb");if(w){wtrack::enabled=false;wtrack::marker=0;fclose(w);}xbg_logf("NVN wtrack enabled=%d (markers gfx-no-wtrack, gfx-wtrack=0)",int(wtrack::enabled));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-mutable-images").c_str(),"rb");no_mutable_images=true;if(w){no_mutable_images=fgetc(w)!='1';fclose(w);}xbg_logf("NVN mutable-format images=%d (marker gfx-mutable-images)",int(!no_mutable_images));}{FILE *w=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-mutable-test").c_str(),"rb");mutable_test=0;if(w){if(fscanf(w,"%u",&mutable_test)!=1)mutable_test=0;fclose(w);}if(mutable_test)xbg_logf("NVN mutable upgrade test every %u images (marker gfx-mutable-test)",mutable_test);}
     /* Android: no guest memory remapping probe. */
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pipe-stats").c_str(),"rb");if(m){fclose(m);pstat_props=reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetPipelineExecutablePropertiesKHR"));
       pstat_stats=reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetPipelineExecutableStatisticsKHR"));pipe_stats=pstat_props && pstat_stats;}
      else if(const char *e=getenv("DM_GFX_PIPE_STATS"); e && *e && *e!='0'){unsigned long long a=0,b=0;int n=sscanf(e,"%llu %llu",&a,&b);if(n>=1 && a>1)pstat_from=a;pstat_period=n>=2?b:(a<=1?1800:0);
        pstat_props=reinterpret_cast<PFN_vkGetPipelineExecutablePropertiesKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetPipelineExecutablePropertiesKHR"));pstat_stats=reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(vkGetDeviceProcAddr(cfg.device,"vkGetPipelineExecutableStatisticsKHR"));
        pipe_stats=pstat_env=pstat_props && pstat_stats;}
      xbg_logf("NVN pipeline statistics=%d env=%d from=%llu period=%llu (marker gfx-pipe-stats / DM_GFX_PIPE_STATS)",int(pipe_stats),int(pstat_env),(unsigned long long)pstat_from,(unsigned long long)pstat_period);}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-wb-skip").c_str(),"rb");wb_skip=false;if(m){wb_skip=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_WB_SKIP"))wb_skip=atoi(e)!=0;
      xbg_logf("NVN superseded storage writebacks skipped=%d pool_flags=%d (marker gfx-wb-skip)",int(wb_skip),int(nvn_pool_flags!=nullptr));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pipe-memo").c_str(),"rb");pipe_memo=false;pipe_memo_valid=false;if(m){pipe_memo=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_PIPE_MEMO"))pipe_memo=atoi(e)!=0;
      xbg_logf("NVN pipeline memo for repeated draw state=%d (marker gfx-pipe-memo)",int(pipe_memo));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-read-preflight").c_str(),"rb");read_preflight=true;if(m){read_preflight=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_READ_PREFLIGHT"))read_preflight=atoi(e)!=0;
      xbg_logf("NVN CPU reads resolved before each operation=%d (marker gfx-read-preflight)",int(read_preflight));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-sync-cache-save").c_str(),"rb");sync_cache_save=false;if(m){sync_cache_save=fgetc(m)=='1';fclose(m);}}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-xview-guard").c_str(),"rb");xview_guard=false;if(m){xview_guard=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_XVIEW_GUARD"))xview_guard=atoi(e)!=0;
      xbg_logf("NVN readback buffers the other slot reads are written by the GPU=%d (marker gfx-xview-guard)",int(xview_guard));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-upload-prologue").c_str(),"rb");upload_prologue=false;if(m){upload_prologue=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_UPLOAD_PROLOGUE"))upload_prologue=atoi(e)!=0;
      xbg_logf("NVN whole uploads of images not yet used in a submission go ahead of it=%d (marker gfx-upload-prologue)",int(upload_prologue));}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-async-pipelines").c_str(),"rb");warm::async_on=false;if(m){warm::async_on=fgetc(m)!='0';fclose(m);}else if(const char *e=getenv("DM_GFX_ASYNC_PIPELINES"))warm::async_on=atoi(e)!=0;
      xbg_logf("NVN background builds for skippable draws=%d (marker gfx-async-pipelines)",int(warm::async_on));}
     {uint32_t n=0;vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&n,nullptr);std::vector<VkExtensionProperties> ext(n);vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&n,ext.data());
      std::string list;for(auto &e:ext){list+=e.extensionName;list+=' ';}
      format_feature_flags2=properties.apiVersion>=VK_API_VERSION_1_3;for(auto &e:ext)if(!strcmp(e.extensionName,VK_KHR_FORMAT_FEATURE_FLAGS_2_EXTENSION_NAME))format_feature_flags2=true;
      xbg_logf("NVN format-feature-flags2=%d (formatless storage checks %s)",int(format_feature_flags2),format_feature_flags2?"per format":"by the pre-1.3 format list");
      capability_report();
      {const VkFormatProperties &d16=format_properties(VK_FORMAT_D16_UNORM),&d24=format_properties(VK_FORMAT_X8_D24_UNORM_PACK32);
       const VkFormatFeatureFlags d24_needs=VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT|VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT|VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT|VK_FORMAT_FEATURE_TRANSFER_SRC_BIT|VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
       bool d16_linear=(d16.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)!=0;depth16_as_d24=!d16_linear && (d24.optimalTilingFeatures&d24_needs)==d24_needs;
       xbg_logf("NVN depth16 stored as %s (D16 linear filtering=%u, X8_D24 features=%#x)",depth16_as_d24?"X8_D24":"D16",unsigned(d16_linear),d24.optimalTilingFeatures);
       xbg_logf("NVN compatibility format_feature_flags2=%d depth16_as_d24=%d",int(format_feature_flags2),int(depth16_as_d24));}
      for(size_t at=0;at<list.size();at+=900)xbg_logf("NVN caps extensions[%zu] %s",at/900,list.substr(at,900).c_str());
      xbg_logf("NVN caps api=%u.%u.%u driver=%u maxUBdyn=%u maxPerStageUB=%u minUBAlign=%llu maxBoundSets=%u",VK_API_VERSION_MAJOR(properties.apiVersion),VK_API_VERSION_MINOR(properties.apiVersion),VK_API_VERSION_PATCH(properties.apiVersion),properties.driverVersion,properties.limits.maxDescriptorSetUniformBuffersDynamic,properties.limits.maxPerStageDescriptorUniformBuffers,(unsigned long long)properties.limits.minUniformBufferOffsetAlignment,properties.limits.maxBoundDescriptorSets);}
     {FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-ab-toggle").c_str(),"rb");ab_period=0;if(m){if(fscanf(m,"%d",&ab_period)!=1)ab_period=0;fclose(m);}{FILE *t=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-ab-target").c_str(),"rb");memset(ab_target,0,sizeof ab_target);if(t){if(fscanf(t,"%15s",ab_target)!=1)ab_target[0]=0;fclose(t);}}xbg_logf("NVN PERF ab_period=%d",ab_period);}
     ++slot_serial;gfx_enqueued=0;gfx_executed=0;gfx_presents_queued=0;gfx_async=false; /* Android game command memory remains guest-owned. */if(gfx_async)gfx_worker=std::thread(gfx_worker_loop);xbg_logf("NVN async translation=%d",int(gfx_async));}
    return 0;
}
// nvnEventGetValue on a deferred event: finish the GPU work the signal covers, then the value is published (apply_ready_events).
extern "C" int xbg_evguard_fault(void *addr,int is_write,void *uc){return evguard::enabled?evguard::fault(addr,is_write,uc):0;}
extern "C" void xbg_game_event_read(const void *addr){
    gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed)return;
    for(auto *list:{&pending_events,&recording_events})for(auto &e:*list)if(e.addr==uint64_t(reinterpret_cast<uintptr_t>(addr))){++event_reads;complete_all();return;}
}
extern "C" int xbg_game_set_sampler_mirror_clamp_to_edge(VkBool32 enabled){
    if(enabled!=VK_FALSE && enabled!=VK_TRUE)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches)return -1;
    if(enabled){
        uint32_t count=0;VkResult result=vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&count,nullptr);if(result!=VK_SUCCESS)return result;
        std::vector<VkExtensionProperties> extensions(count);result=vkEnumerateDeviceExtensionProperties(cfg.physical,nullptr,&count,extensions.data());if(result!=VK_SUCCESS)return result;
        bool supported=false;for(const auto &e:extensions)if(!strcmp(e.extensionName,VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME))supported=true;
        if(!supported && properties.apiVersion>=VK_API_VERSION_1_2){VkPhysicalDeviceVulkan12Features core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f.pNext=&core;vkGetPhysicalDeviceFeatures2(cfg.physical,&f);supported=core.samplerMirrorClampToEdge;}
        if(!supported)return -2;
    }
    sampler_mirror_clamp_enabled=enabled;xbg_logf("NVN sampler mirror-clamp-to-edge actualEnabled=%u",enabled);return 0;
}
// True only when the logical device was created with VK_EXT_sampler_filter_minmax enabled (Vulkan 1.1) or
// VkPhysicalDeviceVulkan12Features.samplerFilterMinmax enabled (1.2+). Default false: reduction samplers then sample as average.
extern "C" int xbg_game_set_sampler_filter_minmax(VkBool32 enabled){
    if(enabled!=VK_FALSE && enabled!=VK_TRUE)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches)return -1;
    sampler_minmax_enabled=enabled;xbg_logf("NVN sampler filter-minmax actualEnabled=%u",enabled);return 0;
}

extern "C" int xbg_game_provenance(const char *path){
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!path){provenance_close("CLOSE");return 0;}
    if(!initialized || provenance_file || capture.trace || timing_active || timing_first || failed || stats.presents.load()>UINT64_MAX-2)return -1;
    FILE *f=fopen(path,"wx");if(!f)return -2;
    provenance.arm(stats.presents.load());provenance_file=f;
    char begin[128];int n=snprintf(begin,sizeof(begin),"BEGIN target=%llu maxDraws=64 maxEvents=2048 maxText=262144\n",(unsigned long long)provenance.target);
    if(n<0 || size_t(n)>=sizeof(begin) || fwrite(begin,1,size_t(n),f)!=size_t(n) || fflush(f)){provenance_close("OPEN_IO_FAIL");return -2;}
    provenance.bytes=uint64_t(n);return 0;
}

extern "C" int xbg_game_capture_frame(const char *directory,uint64_t frame){
    if(!directory || !directory[0] || !frame || strlen(directory)>800)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches || capture.trace || timing_first)return -1;
    std::string path=std::string(directory)+"/capture.txt";FILE *trace=fopen(path.c_str(),"wb");if(!trace)return -2;
    capture.directory=directory;capture.trace=trace;capture.frame=frame;capture.bytes=0;capture.events=0;capture.active=false;capture.range=CaptureRange{};
    capture_log("CAPTURE version=1 frame=%llu maxEvents=16 maxBytes=%llu semantics=post-fence-raw-no-state-replacement",(unsigned long long)frame,(unsigned long long)capture_limit);
    xbg_logf("NVN one-frame capture frame=%llu directory=%s maxEvents=16 maxBytes=%llu",(unsigned long long)frame,directory,(unsigned long long)capture_limit);return 0;
}
extern "C" int xbg_game_profile_cpu_live(uint32_t frame_count){gfx_drain();
    if(!frame_count || frame_count>60)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);
    const uint64_t current=stats.presents.load();
    if(!initialized || failed || live_profile_used || timing_active || timing_first || capture.trace || provenance_file || current>UINT64_MAX-uint64_t(frame_count)-1)return -1;
    // Requested from inside the present callback (a timing scope is open): arm at the next submit instead.
    if(timing.top){deferred_live_profile=frame_count;live_profile_used=true;return 0;}
    timing=XbgCpuTiming(timing_clock);++timing_gen;timing_first=current+2;timing_last=timing_first+frame_count-1;live_profile_used=true;
    xbg_logf("NVN CPU_TIMING armed-live first=%llu count=%u maxSeconds=60 clock=steady elapsed-not-thread-cpu once=1",(unsigned long long)timing_first,frame_count);
    return 0;
}
extern "C" int xbg_game_profile_descriptor_live(uint32_t frame_count){gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    // Reuse exact once/pending/active/nonempty-scope/provenance/capture checks.
    int result=xbg_game_profile_cpu_live(frame_count);if(result)return result;
    descriptor_timing=XbgDescriptorTiming{};descriptor_detail=true;
    xbg_logf("NVN DESC_TIMING armed v=2 first=%llu count=%u once=1 maxSeconds=60",(unsigned long long)timing_first,frame_count);
    return 0;
}
extern "C" int xbg_game_profile_draw_live(uint32_t frame_count){gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    // Reuse the original live once/pending/active/provenance/capture gates.
    int result=xbg_game_profile_cpu_live(frame_count);if(result)return result;
    draw_timing=XbgDrawTiming{};draw_detail=true;
    xbg_logf("NVN DRAW_TIMING armed v=1 first=%llu count=%u once=1 maxSeconds=60",(unsigned long long)timing_first,frame_count);
    return 0;
}
extern "C" int xbg_game_profile_cpu(uint64_t first_frame,uint32_t frame_count){
    if(!first_frame || !frame_count || frame_count>120 || first_frame>UINT64_MAX-frame_count)return -1;
    std::lock_guard<std::recursive_mutex> lock(mutex);
    if(!initialized || failed || stats.submissions || stats.draws || stats.dispatches || stats.presents || timing_first || capture.trace)return -1;
    timing=XbgCpuTiming(timing_clock);++timing_gen;timing_first=first_frame;timing_last=first_frame+frame_count-1;
    xbg_logf("NVN CPU_TIMING armed first=%llu count=%u maxSeconds=60 clock=steady elapsed-not-thread-cpu",(unsigned long long)first_frame,frame_count);
    if(first_frame==1)timing_start();return 0;
}
extern "C" int xbg_game_shutdown(){gfx_drain();gfx_async_stop();std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized)return 0;timing_report("shutdown-partial");provenance_close("SHUTDOWN");resolve_pending();submit_slots(true);save_pipeline_cache();warm::flush();pending_writebacks.clear();pending_reports.clear();pending_events.clear();recording_events.clear();epochs.clear();VkResult r=vkQueueWaitIdle(cfg.queue);if(r!=VK_SUCCESS)return r;wtrack::release();destroy_slots();zc::shutdown();clear_pipeline_objects();cache_save_join();warm::shutdown();bright::shutdown();gpudesw::shutdown();
#ifdef DM_GAME_ETERNAL
    bindless::destroy();
#endif
    clear_descriptor_caches();clear_render_pass_cache();images.clear();++images_epoch;img_hash_clear();for(auto &f:persistent_framebuffers)vkDestroyFramebuffer(cfg.device,f.second,nullptr);persistent_framebuffers.clear();image_index.clear();image_index_dirty=true;program_cache.clear();shaders.clear();textures.clear();texture_pool_cache=nullptr;samplers.clear();null_textures.clear();texture_pool_cache=nullptr;pools.clear();host_segments.clear();host_ranges.clear();host_bytes=0;cmd_range_lo=0;cmd_range_bytes=0;vkDestroyPipelineCache(cfg.device,pipeline_cache,nullptr);pipeline_cache=VK_NULL_HANDLE;vkDestroyCommandPool(cfg.device,command_pool,nullptr);command_pool=VK_NULL_HANDLE;initialized=false;return 0;}
extern "C" void xbg_game_get_stats(xbg_game_stats *out){if(out)*out={stats.submissions.load(),stats.draws.load(),stats.dispatches.load(),stats.presents.load(),stats.shader_loads.load()};}
extern "C" void xbg_game_frame_counters(xbg_frame_counters *out){if(out)*out={hud::pipelines.load(),hud::pipeline_ns.load(),hud::shaders.load(),hud::shader_ns.load(),hud::uploads.load(),hud::reuploads.load(),hud::upload_bytes.load(),hud::upload_ns.load()};}
extern "C" void xbg_game_set_frame(uint64_t frame){hud::frame.store(frame,std::memory_order_relaxed);}
extern "C" double xbg_game_gpu_ms(uint64_t frame){const hud::Gpu &g=hud::gpu[frame%64];if(g.frame.load(std::memory_order_acquire)!=frame)return -1;return double(g.ns.load(std::memory_order_acquire))/1e6;}
#ifdef DM_GAME_ETERNAL
#define POOLS_SET(p,n) bindless::pool_change(p,true,n)   /* bindless-gen: live_gen moves only when a registered texture's liveness does */
#define POOLS_DEL(p) bindless::pool_change(p,false,0)
#else
#define POOLS_SET(p,n) (pools[p]=(n),++live_gen)
#define POOLS_DEL(p) (pools.erase(p),++live_gen)
#endif
static void xbg_legacy_pool_add_now(void *p,size_t n){std::lock_guard<std::recursive_mutex> lock(mutex);need(p&&n,"Invalid NVN pool");POOLS_SET(uintptr_t(p),n);cmd_range_lo=0;cmd_range_bytes=0;auto epoch=provenance.pool(uint64_t(p),true);provenance_log("POOL_ADD mem=%p bytes=%zu epoch=%llu",p,n,epoch);}
static void xbg_legacy_pool_del_now(void *p){std::lock_guard<std::recursive_mutex> lock(mutex);gs_bypass_clear_req=true;   /* [ETERNAL] level unload: the bypass records name storage inside pools */provenance_log("POOL_DEL mem=%p epoch=%llu",p,provenance.epoch(uint64_t(p)));provenance.pool(uint64_t(p),false);{auto pit=pools.find(uintptr_t(p));if(pit!=pools.end())vcache::drop_pool(uintptr_t(p),pit->second);}POOLS_DEL(uintptr_t(p));cmd_range_lo=0;cmd_range_bytes=0;}
static void xbg_register_texture_now(const dpool_t *p,int id,const tex_t *t,const view_t *v){std::lock_guard<std::recursive_mutex> lock(mutex);need(p&&id>=0&&id<p->n&&t,"Invalid texture registration");auto &slot=textures[pool_key(p)][id];if(register_texture_record(slot,*t,v)){++memo_bump[0];note_reg(id);}}
static void xbg_register_sampler_now(const dpool_t *p,int id,const samp_par *s){std::lock_guard<std::recursive_mutex> lock(mutex);need(p&&id>=0&&id<p->n&&s,"Invalid sampler registration");auto &slot=samplers[pool_key(p)][id];if(memcmp(&slot,s,sizeof(*s))){++memo_epoch;++memo_bump[1];}slot=*s;}
static void xbg_legacy_tex_release_now(tex_t *t){std::lock_guard<std::recursive_mutex> lock(mutex);if(t){
#ifdef DM_GAME_ETERNAL
    bindless::tex_released(t->serial);   // its registration stays: keep the pool mirror off its freed memory
#endif
    auto i=images.find(t->serial);if(i!=images.end()){provenance_image("RELEASE",t,*i->second);retire_object(i->second);++memo_bump[2];note_erased(t->serial);}images.erase(t->serial);image_index_dirty=true;++images_epoch;++memo_check_gen;}}
static void xbg_legacy_prog_release_now(prog_t *p){/* Immutable shader modules are keyed by original control digest, shared safely. */std::lock_guard<std::recursive_mutex> lock(mutex);if(p && p->serial)program_cache.erase(p->serial);}
static void xbg_texture_invalidate_now(const tex_t *t){std::lock_guard<std::recursive_mutex> lock(mutex);if(t){auto i=images.find(t->serial);if(i!=images.end()){need(!i->second->gpu_written,"CPU invalidation of GPU-written texture needs explicit range merge");i->second->uploaded=false;}}}
extern "C" void *xbg_host_command_memory(cmd_t *owner,size_t n){gfx_drain();std::lock_guard<std::recursive_mutex> lock(mutex);need(n<=64*1024*1024 && host_bytes+n<=256ull*1024*1024,"Host command memory cap reached; finalize handles before reusing");auto p=std::make_unique<uint8_t[]>(n);void *out=p.get();host_ranges[uintptr_t(out)]=n;host_segments.push_back({owner,std::move(p),n});host_bytes+=n;return out;}
extern "C" void xbg_release_command_handle(uint64_t handle){
    // A handle can CALL another handle and game-supplied segments can point to
    // host segments. Retain until shutdown until reference ownership is proven.
    (void)handle;
}
extern "C" void xbg_copy_commands(cmd_t *command,int count,const uint64_t *handles){gfx_drain();
    std::lock_guard<std::recursive_mutex> lock(mutex);
    auto available=[](void *,const void *p)->size_t{return command_available(static_cast<const uint8_t*>(p));};
    size_t bytes=0;int result=xbg_command_clone(count,handles,nullptr,256ull*1024*1024,available,nullptr,&bytes);
    if(result)xbg_fatalf("CopyCommands invalid source chain: %d",result);
    std::vector<uint8_t> snapshot(bytes);size_t actual=0;
    result=xbg_command_clone(count,handles,snapshot.data(),snapshot.size(),available,nullptr,&actual);
    need(result==0 && actual==bytes,"CopyCommands source changed while recording");
    for(size_t offset=0;offset<bytes;){op_hdr h;memcpy(&h,snapshot.data()+offset,8);xbg_record_command(command,snapshot.data()+offset,h.size);offset+=h.size;}
}
extern "C" void xbg_invoke_command_callback(cmd_t *c,size_t n){uint64_t args[]={uint64_t(c),NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY,n,uint64_t(c->cb_data)};if(cfg.invoke_guest)cfg.invoke_guest(cfg.userdata,reinterpret_cast<void*>(c->cb),args,4);else c->cb(reinterpret_cast<NVNcommandBuffer*>(c),NVN_COMMAND_BUFFER_MEMORY_EVENT_OUT_OF_COMMAND_MEMORY,n,c->cb_data);}
// [DOOM] Chunked submit (DM_GFX_SUBMIT_CHUNK_US=N, default 2000 in DOOM before round 1, now 1000 (see the init block); A/B of 28.10 on the Mi 14 Ultra: ~47 fps median vs ~20
// with one vkQueueSubmit per frame at present, fewer long frames than DM_NVN_SYNC_LAG; 0 = off). DOOM spin-waits
// on its newest fence every frame, so frame time = translation (~11-13 ms) + GPU (~31 ms) with the GPU idle during translation
// (NVN PERF submits=1.00, block_ms empty; [nvn] 计时: frame work = NVN submit+present + GPU). Once N us of translation has gone
// into the recording slot, the slot is handed to the GPU at the next guest-submit boundary (snapshots are reset per guest
// submit and Slot::covers is a guest fence, so the cut is exact; legacy_wait already submits mid-frame the same way). Only
// when the next slot of the ring (the oldest submission) is idle or signalled: the next recording_slot() must not block translation on the GPU.
// [DOOM r1, ported] With DM_GFX_SLOTS=3 "the other slot" is the next one in the ring, the oldest submission (a newer one may
// still run); with DM_GFX_CHUNK_MID the cut may also come inside the guest submit (chunk_mid_check), and then only the time
// after it counts here. The chunk state lives in namespace chunk (read at initialization, which logs the mode).
void submit_chunk(uint64_t spent_ns){
    if(chunk::us<=0)return;
    if(perf.submits!=chunk::seen_submits){chunk::seen_submits=perf.submits;chunk::acc_ns=0;}   // any submit (present, legacy wait, cut) restarts the budget
    chunk::acc_ns+=chunk::mid?timing_clock()-chunk::t0:spent_ns;Slot &cur=slots[slot_index];const Slot &other=ring_slot(1);
    if(chunk::acc_ns<uint64_t(chunk::us)*1000u || !cur.recording || !cur.ops || failed)return;
    if(other.pending && vkGetFenceStatus(cfg.device,other.fence)!=VK_SUCCESS){if(chunk::diag)++chunk::not_ready;return;}
    submit_slots(false);chunk::seen_submits=perf.submits;chunk::acc_ns=0;if(chunk::diag)++chunk::end_cuts;
}
// [ETERNAL] Texture / sampler registrations made while the translation thread holds the engine mutex (it holds it for a whole guest
// submit, ~100 ms in game) are queued instead of blocking the game thread (NVN PERF regwait: 79 ms a frame); the translation thread
// applies them at the start of its next submit / present. NVN writes the descriptor into the pool at once and the GPU reads it when
// the work runs, so applying after the submit in flight is what the blocking lock did too. DM_GFX_REG_DEFER=0 restores the lock.
struct DeferredReg{int id=0;bool sampler=false,has_view=false;tex_t t{};view_t v{};samp_par s{};};
std::mutex reg_q_mu;std::vector<DeferredReg> reg_q;std::atomic<bool> reg_q_any{false};
static void apply_reg(const DeferredReg &r){
    if(r.sampler){legacy_samplers[r.id]=r.s;++memo_epoch;++memo_bump[1];}
    else if(register_texture_record(legacy_textures[r.id],r.t,r.has_view?&r.v:nullptr)){++memo_bump[0];note_reg(r.id);}
}
static void drain_regs(){   // engine mutex held
    if(!reg_q_any.load(std::memory_order_acquire))return;
    std::vector<DeferredReg> q;{std::lock_guard<std::mutex> l(reg_q_mu);q.swap(reg_q);reg_q_any.store(false,std::memory_order_relaxed);}
    for(const auto &r:q)apply_reg(r);
}
static void reg_submit(const DeferredReg &r){
    static const bool defer=[]{const char *e=getenv("DM_GFX_REG_DEFER");bool on=e?atoi(e)!=0:true;xbg_logf("NVN DM_GFX_REG_DEFER=%d",int(on));return on;}();
    ++regwait_calls;std::unique_lock<std::recursive_mutex> l(mutex,std::try_to_lock);
    if(!l.owns_lock()){
        if(defer){std::lock_guard<std::mutex> g(reg_q_mu);reg_q.push_back(r);reg_q_any.store(true,std::memory_order_release);++regwait_deferred;return;}
        const uint64_t t0=timing_clock();l.lock();regwait_ns+=timing_clock()-t0;++regwait_blocked;}
    drain_regs();apply_reg(r);
}
static void xbg_submit_now(int n,const uint64_t *handles){std::lock_guard<std::recursive_mutex> lock(mutex);drain_regs();
    if(deferred_live_profile && !timing.top){uint64_t current=stats.presents.load();timing=XbgCpuTiming(timing_clock);++timing_gen;timing_first=current+2;timing_last=timing_first+deferred_live_profile-1;deferred_live_profile=0;}
   TimingRoot timing_root;CPU_SCOPE(Other);need(initialized && !failed,"Game Vulkan backend not initialized/healthy");uint64_t begin=timing_clock();chunk::t0=begin;zcubo::check();snapshot_reset();uint64_t budget=0;for(int i=0;i<n;i++)execute(reinterpret_cast<const uint8_t*>(handles[i]),0,budget);if(vt_fix_mask()&1)cpu_visible_flush();++stats.submissions;++submitted;if(sync_mode)complete_all();const uint64_t spent=timing_clock()-begin;perf.submit_cpu_ns+=spent;++chunk::guest_submits;chunk::guest_ns+=spent;chunk::guest_max_ns=std::max(chunk::guest_max_ns,spent);submit_chunk(spent);}
extern "C" uint64_t xbg_legacy_last_fence(){return gfx_async?gfx_enqueued.load():[]{std::lock_guard<std::recursive_mutex> lock(mutex);return submitted;}();}
extern "C" int xbg_legacy_wait(uint64_t fence,uint64_t timeout){
    // 不取锁的提前返回只用于新写法；旧写法（非鸿蒙缺省）先判 failed，与原来逐条相同
    // the lock-free early return is new-path only; the old path (default off HarmonyOS) checks failed first, exactly as before
    if(!legacy_waitall && fence<=completed.load())return 1;
    const bool completion_path=completion_wait_enabled && timeout && !legacy_waitall;
    // 新路径的唯一总预算含初锁、重锁与四轮后的回退；旧路径保留原时限语义。
    // One new-path budget includes initial lock, relock and the post-four-round fallback; preserve the old path's timeout semantics.
    const xbg_completion::Deadline deadline(completion_path?timeout:UINT64_MAX);
    // 只等覆盖 fence 的那一批（同 wait_fence / d2r-harmonyos），且等 GPU 时不持引擎锁：游戏每帧都等刚交的那一帧，旧写法先强交、再等全部在途命令，
    // 全程攥着引擎锁，翻译线程的出图每帧被堵约 16 ms。轮询（timeout 0）只 try_lock，翻译线程正持锁就当没完成，不排队。按提交顺序退槽（写回不越序）。
    // 标记 gfx-legacy-waitall=1 / 0 选旧 / 新写法；非鸿蒙缺省旧写法（与原来逐条相同）。
    // Wait only for the batch covering `fence` (as wait_fence / d2r-harmonyos), without holding the engine lock while the GPU works: the game waits every frame for the frame it just
    // submitted; the old code force-submitted, waited for all in-flight work and held the engine lock throughout, blocking translation's present ~16 ms per frame. A poll (timeout 0)
    // only try_locks: if translation holds the lock it reports not done instead of queueing. Slots retire in submission order (writebacks stay ordered). Marker gfx-legacy-waitall=1 / 0 picks the old / new code; off HarmonyOS the old code (unchanged) is the default.
    std::unique_lock<std::recursive_mutex> lock(mutex,std::defer_lock);
    // 仅对可能阻塞的调用记 trace；保持单次 try_lock 轮询与原退休顺序。
    // Trace potentially blocking calls only; retain single-try-lock polls and the original retirement order.
    if(timeout || legacy_waitall){XTRACE_COUNT("dm-legacy-target", fence);XTRACE_COUNT("dm-legacy-completed-before-lock", completed.load());}
    if(!timeout && !legacy_waitall){if(!lock.try_lock())return 0;}else{
        XTRACE_BEGIN("dm-legacy-lock");
        const auto acquired=completion_path?completion_wait.acquire(lock,fence,deadline):(lock.lock(),xbg_completion::Acquire::EngineLocked);
        XTRACE_END();XTRACE_COUNT("dm-legacy-lock-result", int(acquired));
        if(acquired==xbg_completion::Acquire::Completed){XTRACE_COUNT("dm-legacy-completed", completed.load());return 1;}
        if(acquired==xbg_completion::Acquire::TimedOut)return 0;
    }
    if(timeout || legacy_waitall){XTRACE_COUNT("dm-legacy-submitted", submitted);XTRACE_COUNT("dm-legacy-completed", completed.load());}
    if(failed || fence>submitted)return 0;if(fence<=completed)return 1;
    if(completion_path && deadline.expired())return 0;
    if(!legacy_waitall){
        auto begin=std::chrono::steady_clock::now();
        auto retire_done=[&]{for(unsigned i=0;i<slot_count;i++){if(completion_path && deadline.expired())break;Slot *o=oldest_pending();if(!o || vkGetFenceStatus(cfg.device,o->fence)!=VK_SUCCESS)break;SiteScope site(SITE_LEGACY_WAIT);retire_slot(*o);}};
        for(int round=0;round<4;round++){
            if(completion_path && deadline.expired())return fence<=completed;
            retire_done();if(failed)return 0;if(fence<=completed)return 1;
            if(completion_path && deadline.expired())return 0;
            // [DOOM r1] in ring order (DM_GFX_SLOTS): oldest pending .. newest pending; with 2 slots exactly the former older / newer.
            Slot *older=oldest_pending(),*newer=newest_pending();Slot &cur=slots[slot_index];
            // 没有在途槽、录制槽也是空的：已翻译的提交全都做完了（游戏常等一次不含 GPU 命令的提交）| Nothing in flight and an empty recording slot: every translated submit is done (the game often waits on a submit with no GPU commands)
            if(!older && !(cur.recording && cur.ops)){resolve_known_reports();if(pending_writebacks.empty()&&pending_reports.empty()){publish_completed(std::max(completed.load(),submitted));}if(fence<=completed)return 1;break;}
            if(!timeout)return 0;
            Slot *t=nullptr;for(unsigned k=0;k<slot_count && !t;k++){Slot &o=ring_slot(k);if(o.pending && o.covers>=fence)t=&o;}   // the oldest batch covering the fence
            if(!t){if(cur.recording && cur.ops){SiteScope site(SITE_LEGACY_WAIT);submit_slots(false);continue;}   // 目标还在录制中的槽：交掉再等 | target still in the recording slot: submit it, then wait
                t=newer;}   // 目标提交没有 GPU 命令：等最新的在途批次 | the target submit has no GPU commands: wait for the newest in-flight batch
            uint64_t remaining=completion_path?deadline.remaining_ns():timeout;if(!completion_path && timeout!=UINT64_MAX){auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();remaining=uint64_t(elapsed)>=timeout?0:timeout-uint64_t(elapsed);}
            XTRACE_COUNT("dm-legacy-slot", t-slots);XTRACE_COUNT("dm-legacy-covers", t->covers);
            XTRACE_COUNT("dm-legacy-completed", completed.load());
            VkFence f=t->fence;t->waiters.n.fetch_add(1);lock.unlock();
            XTRACE_BEGIN("dm-legacy-wait");uint64_t b0=timing_clock();VkResult r=vkWaitForFences(cfg.device,1,&f,VK_TRUE,remaining);uint64_t b1=timing_clock();XTRACE_END();
            // 先释放 waiter 再等待完成/重锁；此后槽可被另一线程复用，不再读取 t。
            // Release the waiter before completion/relock waits; another thread may now reuse the slot, so never read t again.
            t->waiters.n.fetch_sub(1);
            if(completion_path){
                completion_wait.record_gpu_wait(b1-b0);
                if(r==VK_TIMEOUT)return 0;
                // 设备错误不能被 completed 快路吞掉；原 fatal 状态仍在 engine 下处理。
                // Completion must not hide device errors; handle the original fatal state while holding engine.
                if(r!=VK_SUCCESS){lock.lock();fold_completion_wait_stats();VK(r);}
                XTRACE_BEGIN("dm-legacy-relock");const auto acquired=completion_wait.acquire(lock,fence,deadline);XTRACE_END();
                XTRACE_COUNT("dm-legacy-relock-result", int(acquired));XTRACE_COUNT("dm-legacy-completed", completed.load());
                if(acquired==xbg_completion::Acquire::Completed)return 1;
                if(acquired==xbg_completion::Acquire::TimedOut)return 0;
                fold_completion_wait_stats();
            }else{
                XTRACE_BEGIN("dm-legacy-relock");lock.lock();XTRACE_END();XTRACE_COUNT("dm-legacy-relock-result", 0);
                XTRACE_COUNT("dm-legacy-completed", completed.load());
                block_ns[SITE_LEGACY_WAIT]+=b1-b0;++block_calls[SITE_LEGACY_WAIT];legacy_wait_ns+=b1-b0;
                if(r==VK_TIMEOUT)return 0;VK(r);
            }}
        retire_done();if(fence<=completed)return 1;}
    if(completion_path && deadline.expired())return fence<=completed;
    SiteScope site(SITE_LEGACY_WAIT);uint64_t w0=timing_clock();struct Spent{uint64_t w0;~Spent(){legacy_wait_ns+=timing_clock()-w0;}}spent{w0};
    submit_slots(false);auto begin=std::chrono::steady_clock::now();
    for(unsigned oi=0;oi<slot_count;oi++)if(Slot &slot=ring_slot(oi);slot.pending){uint64_t remaining=completion_path?deadline.remaining_ns():timeout;   // [DOOM r1] oldest first
        if(completion_path && !remaining)return fence<=completed;
        if(!completion_path && timeout!=UINT64_MAX){auto elapsed=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now()-begin).count();remaining=uint64_t(elapsed)>=timeout?0:timeout-uint64_t(elapsed);}
        bool busy=vkGetFenceStatus(cfg.device,slot.fence)==VK_NOT_READY;uint64_t b0=busy?timing_clock():0;
        VkResult r=vkWaitForFences(cfg.device,1,&slot.fence,VK_TRUE,remaining);if(busy){block_ns[SITE_LEGACY_WAIT]+=timing_clock()-b0;++block_calls[SITE_LEGACY_WAIT];}
        if(r==VK_TIMEOUT)return 0;VK(r);retire_slot(slot);
    }
    resolve_known_reports();if(pending_writebacks.empty()&&pending_reports.empty()){publish_completed(submitted);}
    return fence<=completed;
}
extern "C" void xbg_legacy_finish(){gfx_drain();std::lock_guard<std::recursive_mutex> lock(mutex);if(!initialized)return;   // [from DOOM 2016 port] suspended (screen off / app backgrounded) before the device came up: nothing to drain
   ++perf.why_finish;complete_all();VK(vkQueueWaitIdle(cfg.queue));}
static void xbg_present_texture_now(const win_t *window,const tex_t *texture){std::lock_guard<std::recursive_mutex> lock(mutex);drain_regs();preflight_cpu_reads();cpu_visible_flush();debug_dump_frame(texture);{SiteScope site(SITE_PRESENT);cur_op=61;TimingRoot timing_root;CPU_SCOPE(Other);need(initialized&&cfg.present,"Game presentation callback not installed");uint64_t present_begin=timing_clock();Image &im=get_image(texture,false);need(im.gpu_written,"Game tried to present a texture never rendered");Commands c;im.transition(c.command,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const VkImage shown=taafix::lower_left()?taafix::flip(c.command,im):im.image;   // DM_GFX_TAA_FIX 2: the lower-left window is stored bottom-up
    c.finish();submit_slots(false);int r;{CPU_SCOPE(Present);r=cfg.present(cfg.userdata,window->native,shown,im.fmt,im.width,im.height,window->crop,window->interval);}if(r)xbg_fatalf("Game presentation failed: %d",r);++stats.presents;zcubo::frame();flk_frame();if(pass_prof_enabled && stats.presents.load()==pass_prof_frame)xbg_logf("NVN GPASS boundary frame=%llu slots=%u skipped_slots=%u reserved_queries=%u max_queries=%u max_slots=%u",(unsigned long long)pass_prof_frame,pass_prof_slots,pass_prof_skipped_slots,pass_prof_queries,pass_prof_query_limit,pass_prof_slot_limit);perf.present_cpu_ns+=timing_clock()-present_begin;perf_frame();if(provenance_file && stats.presents.load()>=provenance.target)provenance_close("END");capture_complete(stats.presents.load(),texture->serial,im.image);}timing_boundary();}
extern "C" void xbg_legacy_read_texels(const tex_t *t,unsigned level,unsigned layer,const NVNcopyRegion *r,uint8_t *dst,size_t row,size_t image){{static std::map<uint64_t,unsigned> rs;if(alias_log>0 && t && rs[t->serial]++<3)xbg_logf("NVN ReadTexels serial=%llu fmt=%#x",(unsigned long long)t->serial,t->d.format);}gfx_drain();std::lock_guard<std::recursive_mutex> lock(mutex);preflight_cpu_reads();need(t&&r&&dst,"Invalid ReadTexels arguments");auto found=images.find(t->serial);if(found==images.end() || !found->second->gpu_written){int bw,bh,bpp=nvn_fmt_bpb(t->d.format,&bw,&bh);need(bpp && r->xoffset==0 && r->yoffset==0 && r->zoffset==0 && r->depth==1 && uint32_t(r->width)==std::max(1u,t->d.width>>level) && uint32_t(r->height)==std::max(1u,t->d.height>>level),"CPU ReadTexels partial region unsupported");need(!(t->d.flags&0x10),"Linear CPU ReadTexels not implemented");need(nvn_deswizzle(&t->d,level,layer,t->mem,dst,row)==0,"ReadTexels deswizzle failed");}
    else{p_copy_b2t p{};p.src=uint64_t(dst);p.tex=t;p.has_view=1;p.view.set_levels=p.view.set_layers=1;p.view.base_level=level;p.view.nlevels=1;p.view.min_layer=layer;p.view.nlayers=1;p.r=*r;int64_t old=state.copy_stride,old_image=state.copy_image_stride;state.copy_stride=row;state.copy_image_stride=image;copy_texture_buffer(p,true);state.copy_stride=old;state.copy_image_stride=old_image;}}

// ---- public entry points (queued in order on the graphics thread) ----
extern "C" void xbg_zc_pool_map(const void *owner,void *p,size_t n){std::lock_guard<std::recursive_mutex> lock(mutex);if(initialized)zc::map_pool(owner,p,n);else{static int told=0;if(!told++)xbg_logf("NVN zero-copy: pool %p+%#zx before the engine is initialized, not mapped",p,n);}}
extern "C" void xbg_zc_pool_unmap(const void *owner,void *p,size_t n){std::lock_guard<std::recursive_mutex> lock(mutex);if(initialized)zc::unmap_pool(owner,p,n);}
extern "C" void xbg_legacy_pool_add(void *p,size_t n){gfx_enqueue([p,n]{xbg_legacy_pool_add_now(p,n);});}
extern "C" void xbg_legacy_pool_del(void *p){gfx_enqueue([p]{xbg_legacy_pool_del_now(p);});}
extern "C" void xbg_register_texture(const dpool_t *p,int id,const tex_t *t,const view_t *v){
    if(!gfx_async){xbg_register_texture_now(p,id,t,v);return;}
    need(p&&t,"Invalid texture registration");dpool_t pool=*p;tex_t tex=*t;view_t view{};bool has=v!=nullptr;if(v)view=*v;
    gfx_enqueue([pool,id,tex,view,has]{xbg_register_texture_now(&pool,id,&tex,has?&view:nullptr);});}
extern "C" void xbg_register_sampler(const dpool_t *p,int id,const samp_par *s){
    if(!gfx_async){xbg_register_sampler_now(p,id,s);return;}
    need(p&&s,"Invalid sampler registration");dpool_t pool=*p;samp_par sp=*s;gfx_enqueue([pool,id,sp]{xbg_register_sampler_now(&pool,id,&sp);});}
extern "C" void xbg_legacy_tex_release(tex_t *t){if(!t)return;if(!gfx_async){xbg_legacy_tex_release_now(t);return;}tex_t copy=*t;gfx_enqueue([copy]()mutable{xbg_legacy_tex_release_now(&copy);});}
extern "C" void xbg_legacy_prog_release(prog_t *p){if(!p)return;if(!gfx_async){xbg_legacy_prog_release_now(p);return;}prog_t copy=*p;gfx_enqueue([copy]()mutable{xbg_legacy_prog_release_now(&copy);});}
extern "C" void xbg_texture_invalidate(const tex_t *t){if(!t)return;if(!gfx_async){xbg_texture_invalidate_now(t);return;}tex_t copy=*t;gfx_enqueue([copy]{xbg_texture_invalidate_now(&copy);});}
extern "C" void xbg_submit(int n,const uint64_t *handles){
    if(!gfx_async){xbg_submit_now(n,handles);return;}
    std::vector<uint64_t> list(handles,handles+n);++gfx_enqueued;
    gfx_enqueue([list]{xbg_submit_now(int(list.size()),list.data());gfx_executed.store(submitted);});}
// [perf4, from DOOM 2016 port] DM_GFX_DRAW_PROFILE="<from_present> <frames> [min_draws] [desc]" (env, default off): arms the existing once-per-session
// live CPU profile with per-draw detail (NVN DRAW_TIMING / CPU_TIMING lines; "desc" = descriptor detail, NVN DESC_TIMING
// instead) at the first present >= from_present whose frame had >= min_draws draws (default 0), from outside the present
// callback. E.g. "3000 30 1100" catches the heavy scene.
static void draw_profile_poll(){
    static int state=-1;static unsigned long long from=0,mind=0;static unsigned frames=0;static bool desc=false;static uint64_t last_draws=0;
    if(state<0){state=0;const char *e=getenv("DM_GFX_DRAW_PROFILE");if(e && *e && *e!='0'){char mode[16]={0};int n=sscanf(e,"%llu %u %llu %15s",&from,&frames,&mind,mode);
        if(n>=2 && frames>=1 && frames<=60){state=1;desc=!strcmp(mode,"desc");xbg_logf("NVN DM_GFX_DRAW_PROFILE from=%llu frames=%u min_draws=%llu mode=%s",from,frames,mind,desc?"desc":"draw");}}}
    // [ETERNAL][measure] A0: runtime marker gfx-draw-profile (next to the other gfx-* markers, polled every 30 presents until armed, removed when read), content = the
    // DM_GFX_DRAW_PROFILE value "<from_present> <frames> [min_draws] [desc]" or empty / "1" for "0 20 500" (the first 20 frames with >= 500 draws): a device run arms the live profile
    // by `echo "0 20 2000" > <markers>/gfx-draw-profile` while the game runs, no restart. The env still wins when it was set at start.
    if(state==0){static uint64_t tk=0;if(((++tk)%30)==0){std::string dir=cfg.shader_directory;size_t cut=dir.find_last_of('/');if(cut!=std::string::npos)dir.resize(cut);
        const std::string mk=dir+"/gfx-draw-profile";if(FILE *t=fopen(mk.c_str(),"rb")){char buf[128]={};size_t n=fread(buf,1,sizeof(buf)-1,t);fclose(t);remove(mk.c_str());(void)n;char mode[16]={0};
            int k=sscanf(buf,"%llu %u %llu %15s",&from,&frames,&mind,mode);if(k<2){from=0;frames=20;mind=500;mode[0]=0;}
            if(frames>=1 && frames<=60){state=1;desc=!strcmp(mode,"desc");xbg_logf("NVN DM_GFX_DRAW_PROFILE (marker gfx-draw-profile) from=%llu frames=%u min_draws=%llu mode=%s",from,frames,mind,desc?"desc":"draw");}
            else xbg_logf("NVN gfx-draw-profile marker rejected: frames must be 1..60 (got '%s')",buf);}}}
    if(state!=1)return;const uint64_t d=stats.draws.load(),fd=d-last_draws;last_draws=d;
    if(stats.presents.load()<from || fd<mind)return;
    state=2;int r=desc?xbg_game_profile_descriptor_live(frames):xbg_game_profile_draw_live(frames);xbg_logf("NVN DM_GFX_DRAW_PROFILE armed at present=%llu frame_draws=%llu result=%d",(unsigned long long)stats.presents.load(),(unsigned long long)fd,r);
}
extern "C" void xbg_present_texture(const win_t *window,const tex_t *texture){
    draw_profile_poll();
    if(!gfx_async){xbg_present_texture_now(window,texture);return;}
    // At most two frames queued ahead of the graphics thread.
    {uint64_t t0=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count());std::unique_lock<std::mutex> l(gfx_job_mutex);gfx_idle_cv.wait(l,[]{return gfx_presents_queued.load()<2;});gfx_pace_ns+=uint64_t(std::chrono::steady_clock::now().time_since_epoch().count())-t0;}
    win_t w=*window;tex_t t=*texture;++gfx_presents_queued;
    gfx_enqueue([w,t]{xbg_present_texture_now(&w,&t);{std::lock_guard<std::mutex> l(gfx_job_mutex);--gfx_presents_queued;}gfx_idle_cv.notify_all();});}

// [perf4, from DOOM 2016 port] With DM_NVN_SYNC=0 the game thread's texture/sampler registrations take the engine mutex the translation
// thread holds for a whole guest submit: count the calls that had to wait and the wait time (NVN PERF regwait, per frame).
struct RegLock{std::unique_lock<std::recursive_mutex> l;RegLock():l(mutex,std::defer_lock){++regwait_calls;if(!l.try_lock()){const uint64_t t0=timing_clock();l.lock();regwait_ns+=timing_clock()-t0;++regwait_blocked;}}};
extern "C" void xbg_legacy_register_texture(int id,const tex_t *t,const view_t *v){need(id>=0&&t,"Invalid legacy texture registration");DeferredReg r;r.id=id;r.t=*t;r.has_view=v!=nullptr;if(v)r.v=*v;reg_submit(r);}
extern "C" void xbg_legacy_register_sampler(int id,const samp_par *s){need(id>=0&&s,"Invalid legacy sampler registration");DeferredReg r;r.id=id;r.sampler=true;r.s=*s;reg_submit(r);}
