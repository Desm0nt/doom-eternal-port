#include <unordered_map>
#include <cmath>
// 安卓Vulkan呈现与窗口生命周期；依据原WSI桥及PR9/10的可回退呈现/钉核实验。
// Android Vulkan presentation and window lifetimes, based on the original WSI bridge and reversible PR9/10 overlap/affinity experiments.
#define VK_USE_PLATFORM_ANDROID_KHR
#include "vulkan_present.h"
#ifdef DM_GAME_DOOM
extern "C" void dm_aperf_present(ANativeWindow*,float);
extern "C" void dm_aperf_present_as(ANativeWindow*,float,int) __attribute__((weak));   // [apres 3.12] the same, reported as thread tid (perf_android.c)
#endif
#include "../gfx/vulkan/nvn_vk.h"
#include "../gfx/xtrace.h"
#include "../gfx/vkn/vkn_present_plan.h"   // [ETERNAL route B 1.5 27.11] DM_VK_NATIVE_PRESENT_DIRECT: bars once, copy at 1:1
#include "../gfx/vkn/vkn_qwait.h"   // [ETERNAL route B 5.5f.2 2.12] the GPU waits of present() without the queue lock
// [ETERNAL route B 5.5f.2] dm/gfx/vkn/vkn_mtf.c (weak: none without route B's core): GPU-waited gates opened / forced between those waits' slices
extern "C" void vkn_mtf_gate_tick(void) __attribute__((weak));
#include "gpu_floor.h"   // [gpu-floor] PNH-C01: GPU clock floor while frames run late (port-common gpu-floor)
#include "../gfx/vulkan/engine/xbg_device_fault.h"   // [device-fault] FN-64 (port-common device-fault)
#ifdef DM_GAME_ETERNAL
#include "../host/hle_etr_defaults.h"   // [defaults 3.12] etr_def_frame_pacing, etr_def_unused_pending (the player has no dm/env)
#endif
#include <android/log.h>
#include <android/native_window.h>
#include <dlfcn.h>
#include <algorithm>
#include <vector>
#include <string>
#include <mutex>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <sched.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <time.h>
extern "C" double dm_present_period(void);
extern "C" void dm_pin_translator_start(void);   // [ETERNAL][cpu-pin] below: registers the calling thread as the translator (once)
// 错过上屏节拍的帧数（晚于「上次期望时刻 + 周期」2 ms 以上）；自适应出图档按它降档 / 试升
// Frames that missed their display slot (more than 2 ms later than "previous desired time + period"); the adaptive present tier steps down / probes up by it
static std::atomic<uint64_t> dm_present_late{0};
extern "C" uint64_t dm_present_late_count(void){return dm_present_late.load(std::memory_order_relaxed);}
extern "C" double xbg_recent_gpu_ms(void) __attribute__((weak));   // [ETERNAL nx2a] xbg_game.cpp: GPU ms a frame (the pacer's earliest-vsync estimate)
extern "C" double dm_vk_native_gpu_ms(void) __attribute__((weak));   // [ETERNAL fps-limit 3.12] route B's last frame on the GPU (host/hle_etr_vkn_prof.c; < 0 = none)
namespace {
std::mutex window_mutex;std::condition_variable window_cv;
// Vulkan状态仅宿主线程使用；UI锁只保护窗口快照，不跨GPU等待。
// Serialize Vulkan callers separately; never hold the UI window lock across GPU waits.
std::mutex render_mutex;
ANativeWindow *desired=nullptr,*active=nullptr;uint64_t generation=0,active_generation=0;
VkInstance instance;VkPhysicalDevice physical;VkDevice device;VkQueue queue;uint32_t family;
// [ETERNAL route B 5.5f.2 2.12] render_mutex is the queue lock (dm_present_queue_lock: route B's submits in dm/gfx/vkn/vkn_mtf.c take it while
// they hold the frame list's mutex, the Qualcomm queue hint). present() held it from its start to its end, also across vkQueueWaitIdle, its
// present fence (overlap: up to 10 s), the acquire and the wait for a window in the background: with END_FRAME's tail waiting on the GPU for
// a host event that is set under vkn_mtf's mutex, that closed presenter -> GPU -> gate -> mutex -> submitter -> queue lock (review 03, R13:
// for ever after a minimise / Surface change during loading). Now present_mutex keeps present() single (the swapchain, its semaphores and
// fences, the window state) and render_mutex is released for every wait (vkn_qwait.h: the GPU waits in slices, vkn_mtf_gate_tick between).
std::mutex present_mutex;
thread_local std::unique_lock<std::mutex> *present_qlock=nullptr;   // present()'s hold of render_mutex on this thread (nullptr elsewhere: init)
VkFence drain_fence=VK_NULL_HANDLE;   // vkn_qw_idle's
void ql_lock(void *p){static_cast<std::unique_lock<std::mutex>*>(p)->lock();}
void ql_unlock(void *p){static_cast<std::unique_lock<std::mutex>*>(p)->unlock();}
template<class F> auto qunlocked(F f)->decltype(f()){   // f() without the queue lock inside present(); elsewhere (init) as it is
    std::unique_lock<std::mutex> *l=present_qlock;if(!l||!l->owns_lock())return f();
    struct relock{std::unique_lock<std::mutex> *l;~relock(){l->lock();}} back{l};l->unlock();return f();}
VkResult queue_idle(){   // vkQueueWaitIdle; inside present() the wait goes without the queue lock (an empty submit with a fence)
    if(!present_qlock||!present_qlock->owns_lock())return vkQueueWaitIdle(queue);
    const vkn_qw_lock lk{ql_lock,ql_unlock,present_qlock};return vkn_qw_idle(device,queue,&drain_fence,&lk,vkn_mtf_gate_tick);}
VkResult fence_wait(VkFence f,uint64_t timeout){   // present()'s own fence, the same way
    if(!present_qlock||!present_qlock->owns_lock())return vkWaitForFences(device,1,&f,VK_TRUE,timeout);
    const vkn_qw_lock lk{ql_lock,ql_unlock,present_qlock};return vkn_qw_fence(device,f,timeout,&lk,vkn_mtf_gate_tick);}
// [ETERNAL nx2a] DM_FRAME_PACING (default 0; nx2android gfx_vk_present.c pace_desired, MIT): with VK_GOOGLE_display_timing every present carries a desired
// present time. Without one a frame goes out at the first vsync after it is latched, so frames finished a little early or late alternate one- and two-vsync
// holds (judder at a steady game rate). The time is the previous one plus the pacing period (dm_present_period: the tier hle_nvn.c picked), on the display's
// vsync grid (anchored at a past frame's actual present time), half a vsync early so it cannot go out a vsync too soon. A frame that cannot make its slot
// (now + GPU estimate + one vsync) moves the cadence to the first vsync it can make (a resync). Frames shown a vsync or more after their time count into
// dm_present_late, the misses hle_nvn.c's adaptive tier (DM_PACE_ADAPT, which DM_FRAME_PACING=1 turns on when it is unset) steps 60 / 40 / 30 by.
// [ETERNAL route B pace 26.11] Presented times of DM_VK_NATIVE=1's presents (dm_vk_present_image / _rest: route B presents on the game thread,
// under render_mutex): the CPU time when vkQueuePresentKHR returned and, with DM_FRAME_PACING=1 (VK_GOOGLE_display_timing), the display's
// actualPresentTime of the same present once the past timings report it (a few presents later). dm_vk_presented_pair reads a pair from one
// source (host/hle_etr_vkn_pace.c -> hle_nvn.c dm_nvn_present_feed: dm_perf_present, perf.txt). Nothing fills it at DM_VK_NATIVE=0.
// [apres 3.12] its own lock rbp::mu (was render_mutex): with DM_VK_NATIVE_APRESENT the present thread holds render_mutex through vkQueuePresentKHR
// (~0.9 ms on the phone) right when the game thread, back from the present, reads the pair (hle_etr_vkn_pace.c etr_vkn_pace_feed) - it would wait there.
namespace rbp{constexpr unsigned R=1024;struct ent{uint64_t n,id;double cpu,disp;};ent ring[R];struct idm{uint64_t id,n;};idm ids[R];uint64_t count=0,disp_n=0;bool on=false;std::mutex mu;
void record(uint64_t id){std::lock_guard<std::mutex> l(mu);timespec t;clock_gettime(CLOCK_MONOTONIC,&t);const uint64_t n=++count;ent &e=ring[n%R];e.n=n;e.id=id;e.cpu=double(t.tv_sec)+t.tv_nsec*1e-9;e.disp=0;if(id)ids[id%R]={id,n};}
void note_disp(uint64_t id,uint64_t t){if(!id||!t)return;std::lock_guard<std::mutex> l(mu);const idm m=ids[id%R];if(m.id!=id||!m.n)return;ent &e=ring[m.n%R];if(e.n==m.n&&e.id==id&&e.disp==0){e.disp=double(t)/1e9;++disp_n;}}}
// [ETERNAL fps-limit 3.12] DM_FRAME_PACING unset = auto: the extension is enabled when listed, but a present carries a desired time only when it is
// route B's (rbp::on) under the gear's frame rate limit (host/hle_etr_vkn_pace.c sets the period while the limit holds the frames, 0 otherwise),
// so the default (no limit) and route A present exactly as before. =1: every present with a period (as before), =0: never. A period that is a
// whole number of refreshes keeps the snapped cadence (no drift of an unsnapped one against the real vsync); only a fractional one advances
// unsnapped (pace-fractional). Route B's own GPU time joins the earliest-vsync estimate (a frame whose GPU work outlasts the lead is shown late).
// The refresh is re-read every 30 presents (a display mode switch for the limit: 120 -> 90 Hz) and handed to the pacer (dm_present_refresh_ns).
namespace pace{bool on=false,forced=false;std::atomic<uint64_t> refresh_pub{0};PFN_vkGetRefreshCycleDurationGOOGLE refresh_fn=nullptr;PFN_vkGetPastPresentationTimingGOOGLE past_fn=nullptr;
uint64_t refresh=0,target=0,ideal=0,anchor=0,n=0,resyncs=0,slips=0,timed=0;uint32_t id=0;
uint64_t mono(){timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return uint64_t(t.tv_sec)*1000000000ull+uint64_t(t.tv_nsec);}
void reset(){refresh=target=ideal=anchor=0;}
uint64_t snap(uint64_t t){const uint64_t r=refresh,a=anchor;if(t<=a)return a-(a-t)/r*r;return a+(t-a+r-1)/r*r;}   // the first vsync at or after t on the grid through the anchor
uint64_t desired(VkSwapchainKHR sc,double period){   // 0: no time for this present
    if(!on || !sc)return 0;
    if(!refresh || n%30==0){VkRefreshCycleDurationGOOGLE rc{};const uint64_t was=refresh;if(refresh_fn(device,sc,&rc)==VK_SUCCESS && rc.refreshDuration>1000000)refresh=rc.refreshDuration;refresh_pub.store(refresh,std::memory_order_relaxed);
        if(refresh && refresh!=was){__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Frame pacing: display refresh %.3f ms",refresh/1e6);target=0;}}
    VkPastPresentationTimingGOOGLE pt[16];uint32_t np=16;
    if(past_fn(device,sc,&np,pt)>=0)for(uint32_t i=0;i<np;i++){if(pt[i].actualPresentTime>anchor)anchor=pt[i].actualPresentTime;rbp::note_disp(pt[i].presentID,pt[i].actualPresentTime);
        if(pt[i].desiredPresentTime && refresh && pt[i].actualPresentTime>pt[i].desiredPresentTime+refresh){++slips;dm_present_late.fetch_add(1,std::memory_order_relaxed);}}   // a vsync or more after its own time
    if(++n%600==0)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Frame pacing: %llu presents, %llu timed, %llu resyncs, %llu shown a vsync or more late (cumulative), refresh %.3f ms period %.2f ms",
        (unsigned long long)n,(unsigned long long)timed,(unsigned long long)resyncs,(unsigned long long)slips,refresh/1e6,period*1e3);
    if(!refresh || !anchor || period<=0){target=0;return 0;}
    double g=xbg_recent_gpu_ms?xbg_recent_gpu_ms():-1;if(dm_vk_native_gpu_ms){const double gb=dm_vk_native_gpu_ms();if(gb>g && gb<1000)g=gb;}   // [fps-limit 3.12] route B's GPU time
    const uint64_t gpu=uint64_t((g>4?g:4)*1e6)+3000000ull,now=mono();
    // [port-common pace-fractional] nx2android c5d5218 (#130, MIT): the cadence advances unsnapped (ideal) and only this frame's vsync is snapped; snapping each target and adding the period to it lost the fraction, so 25 ms on 60 Hz went out as 2 vsyncs every frame (30 fps on screen)
    const double kv=period*1e9/double(refresh);const bool whole=kv>0.5 && std::fabs(kv-std::floor(kv+0.5))<0.01;   // [fps-limit 3.12] a whole number of refreshes: the snapped cadence
    uint64_t t=0;if(target){if(whole){t=snap(target+uint64_t(period*1e9)-refresh/2);ideal=t;}else{ideal+=uint64_t(period*1e9);t=snap(ideal-refresh/2);}}
    if(t<now+gpu+refresh){if(target)++resyncs;t=snap(now+gpu+refresh*3/2);ideal=t;}   // restart half a vsync further out than the earliest: room for the jitter
    target=t;++timed;return t-refresh/2;
}}
VkSurfaceKHR surface;VkSwapchainKHR swapchain;VkFormat swap_format;VkExtent2D extent;
VkSurfaceTransformFlagBitsKHR created_transform;VkExtent2D created_surface_extent;
// 无旋转 blit 由系统合成器旋转；记录属性以免 SUBOPTIMAL 触发逐帧重建。
// The compositor rotates our unrotated blit; cache properties to avoid rebuilding every SUBOPTIMAL frame.
bool surface_properties_changed(){
    VkSurfaceCapabilitiesKHR c{};
    if(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical,surface,&c)!=VK_SUCCESS)return true;
    return c.currentTransform!=created_transform || c.currentExtent.width!=created_surface_extent.width || c.currentExtent.height!=created_surface_extent.height;
}
std::vector<VkImage> images;VkCommandPool command_pool;VkCommandBuffer command;
VkSemaphore acquired;std::vector<VkSemaphore> finished;VkFence fence;bool ready=false,swap_dirty=false;std::string shader_path;
// 缺省开启（标记文件 gfx-present-overlap 为 '0' 时关）：最多两次呈现 blit 在途，不在每帧后清空队列，游戏可在 GPU 收尾本帧时翻译下一帧。
// On by default (marker file gfx-present-overlap = '0' turns it off): keep up to two present blits in flight instead of draining the queue
// after every frame, so the game translates the next frame while the GPU finishes this one. Each in-flight frame has
// its own pool, acquire semaphore and fence; slot 0 is the original set. Later engine barriers on the source image are
// ALL_COMMANDS and its release retires with a later submission, which covers this blit in queue order.
bool overlap=false;VkCommandPool overlap_pool;VkCommandBuffer overlap_command;VkSemaphore overlap_acquired;VkFence overlap_fence;
bool in_flight[2];unsigned flight=0;
// Diagnostic (marker gfx-present-timing; overlap mode): GPU time of each present's clear and blit, from two timestamps per
// in-flight frame, read once that frame's fence has signalled; averaged over 300 presents.
bool present_timing=false;VkQueryPool present_queries=VK_NULL_HANDLE;bool present_stamped[2];double present_tick_ns=1,present_gpu_ns=0;unsigned present_timed=0;
// [ETERNAL route B gidle 3.12] DM_VK_NATIVE_GPUIDLE=1 (a diagnostic, default 0; host/hle_etr_vkn_tline.c switches it on through dm_vk_present_gidle):
// three GPU stamps of every present's command buffer, on the queue clock of route B's own submit stamps (dm/gfx/vkn/vkn_mtf.c, same queue):
// [0] TOP_OF_PIPE first - the command processor reached the present (after the kernel let it run: the acquire semaphore's fence, the queue
// before it), [1] BOTTOM_OF_PIPE - everything before it finished, [2] BOTTOM_OF_PIPE at its end (RCAS + blit / copy done) - and the CPU time
// of its vkQueueSubmit. Read when the flight's fence was waited (as present_timing's), handed over by dm_vk_present_gidle_take: where the GPU
// sits between two frames of the game (the timeline's "gpu idle [gidle]" line). Off: one relaxed load a present.
namespace gis{
std::atomic<int> on{0};VkQueryPool qp=VK_NULL_HANDLE;VkDevice qdev=VK_NULL_HANDLE;double tick_ns=1;bool armed[2];uint64_t cpu[2];
std::mutex mu;constexpr unsigned R=32;uint64_t ring[R][5];uint64_t pushed=0,taken=0,count=0;int calib=0;PFN_vkGetCalibratedTimestampsKHR calib_fn=nullptr;
uint64_t now(){timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return uint64_t(t.tv_sec)*1000000000ull+uint64_t(t.tv_nsec);}   // = vkn_now_ns
void top(VkCommandBuffer cmd,unsigned f){
    armed[f]=false;if(!on.load(std::memory_order_relaxed)||f>1)return;
    if(qp && qdev!=device){qp=VK_NULL_HANDLE;}   // (a new device: the old pool went with it)
    if(!qp){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=6;if(vkCreateQueryPool(device,&q,nullptr,&qp)){qp=VK_NULL_HANDLE;return;}
        qdev=device;VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);tick_ns=pp.limits.timestampPeriod>0?pp.limits.timestampPeriod:1;}
    vkCmdResetQueryPool(cmd,qp,f*3,3);vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,qp,f*3);vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,f*3+1);armed[f]=true;}
void bottom(VkCommandBuffer cmd,unsigned f){if(f<2&&armed[f])vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,qp,f*3+2);}
void sent(unsigned f,uint64_t t){if(f<2)cpu[f]=t;}
// the CPU phases of a present that got through (ns): [0] floor + locks, [1] window / swapchain checks + the flight's fence, [2] acquire, [3] RCAS + record +
// vkQueueSubmit, [4] ADPF / pacing before the present, [5] vkQueuePresentKHR, [6] after it; sums since the last take
uint64_t ph[7],phn;
void phases(uint64_t in,const uint64_t t[6],uint64_t out){if(!t[0]||!t[1]||!t[2]||!t[3]||!t[4]||!t[5])return;std::lock_guard<std::mutex> l(mu);
    const uint64_t e[8]={in,t[0],t[1],t[2],t[3],t[4],t[5],out};for(int i=0;i<7;i++)ph[i]+=e[i+1]>e[i]?e[i+1]-e[i]:0;phn++;}
void failed(unsigned f){if(f<2)armed[f]=false;}
void harvest(unsigned f){   // the flight's fence was waited: its stamps are final
    if(f>1||!armed[f])return;armed[f]=false;uint64_t t[3]{};
    if(vkGetQueryPoolResults(device,qp,f*3,3,sizeof t,t,8,VK_QUERY_RESULT_64_BIT)!=VK_SUCCESS||t[2]<t[1]||t[1]<t[0])return;
    std::lock_guard<std::mutex> l(mu);uint64_t *e=ring[pushed%R];e[0]=++count;e[1]=cpu[f];e[2]=uint64_t(double(t[0])*tick_ns);e[3]=uint64_t(double(t[1])*tick_ns);e[4]=uint64_t(double(t[2])*tick_ns);
    if(++pushed-taken>R)taken=pushed-R;}
}
// [ETERNAL route B 1.5 27.11] DM_VK_NATIVE_PRESENT_DIRECT (1 default; route B's presents only, dm_vk_present_image / _rest): the plan of
// dm/gfx/vkn/vkn_present_plan.h - the buffer's bars cleared only when that swapchain image does not hold them yet (the image is taken from
// PRESENT_SRC_KHR, its contents kept), vkCmdCopyImage at 1:1 with the same format instead of the NEAREST blit. Same picture; 0 = as before.
// The translator's presents (DM_VK_NATIVE=0) never take it. pp_direct: this call (thread-local, set by the route B entries).
int pp_cfg=-1;vkn_pp_state pp;static thread_local bool pp_direct=false;uint64_t pp_logged=0;
bool pp_on(){if(pp_cfg<0){const char *e=getenv("DM_VK_NATIVE_PRESENT_DIRECT");pp_cfg=!(e && *e && atoi(e)==0);}return pp_cfg>0;}
// 游戏线程（调用呈现的线程；同步翻译时也是翻译线程）钉在最高频的核上。Redmi K50 Ultra 上调度器一直把它放在 A710
// （cpu4–6，MIUI 封顶 2.57 GHz），从不用空着的 X2（cpu7，封顶 2.25 GHz）；钉到 X2 后营地在 3D 比例 0.6 下从 40.2 升到
// 44.3 fps（同进程 A/B，CPU 17.1 → 14.3 ms）。MIUI 会改线程的可用核掩码，所以按墙钟间隔核对（见下）。
// 标记 gfx-no-pin 关闭，gfx-pin-cpu = 十六进制掩码 指定核；gfx-ab-toggle = N 加 gfx-ab-target = pin 时每 N 秒钉 / 放开交替。
// The game thread (the caller of present, which also translates in sync mode) runs on the cores with the highest maximum
// frequency. On the Redmi K50 Ultra the scheduler kept it on the A710 cores (cpu4-6, capped at 2.57 GHz by MIUI) and never
// used the idle X2 (cpu7, capped at 2.25 GHz); pinned to the X2 the camp went from 40.2 to 44.3 fps at 3D scale 0.6
// (in-process A/B, CPU 17.1 -> 14.3 ms). MIUI rewrites thread affinity masks, so the pin is re-checked on a wall-clock interval (below).
// Marker gfx-no-pin turns it off and gfx-pin-cpu = hex mask picks the cores; gfx-ab-toggle = N with gfx-ab-target = pin
// alternates pinned and released every N seconds, in phase with the engine's A/B (its PERF lines carry ab=).
unsigned pin_mask=0;int pin_ab=0;int pin_state=-1;unsigned pin_presents=0,pin_drifts=0,pin_failures=0;cpu_set_t pin_original;bool pin_have_original=false;
// [ETERNAL] The check runs on a wall-clock interval instead of every 120 presents: at the level's 2 fps that was once a minute
// (185 s with the debug tools) while MIUI had reset the mask within seconds. DM_PIN_CHECK_MS=<ms> (default 2000; 0 = every
// present). Each present also samples the CPU it runs on; once a minute a "placement" line gives the share of presents on the
// pinned cores, the CPUs seen, and the drifts / repair failures so far, so a pin that keeps being undone is visible.
uint64_t mono_ns(){timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return uint64_t(ts.tv_sec)*1000000000ull+uint64_t(ts.tv_nsec);}
uint64_t pin_check_ns=2000000000ull,pin_next_check=0,place_since=0;unsigned place_cpu[32],place_on=0,place_n=0;
// [ETERNAL][cpu-pin] HyperOS undoes the pin within about a frame (drifts on every check, 0-2% of presents on cpu7), and the once-a-frame check in
// present() leaves the whole frame's 75-117 ms of translation on the mid cores. DM_PIN_KICK (default 1) re-pins at the start of every x_submit
// (hle_nvn.c, translation thread) when sched_getcpu() is outside the mask (2 = also when getaffinity differs from the mask: the thread may sit on an
// allowed core under a reset mask); 0 = only the once-per-present check. DM_PIN_TRACE=1: a helper thread samples the translator's mask and cpu
// every 5 ms and polls getaffinity every 1 ms for 3 s after each of our setaffinity calls, logging the changes only (dm_pin_trace_*), so the
// reset latency and the leftover mask are visible. DM_PIN_UCLAMP=<1..1024>: one sched_setattr util_min try, logs errno only. The submit histogram
// (kick_cpu) and the kick counters are written by the translator thread only (the same thread as present() / pin_update()).
std::atomic<int> pin_xtid{0};int pin_kick_mode=1,pin_trace_cfg=0,pin_uclamp_cfg=0;std::once_flag pin_cfg_once;
// [ETERNAL][adpf] DM_PIN_KICK_MS=<ms> (default 0 = no limit, as before): at most one kick re-pin per that many ms; the skipped ones count as kick-limited=.
uint64_t pin_kick_min_ns=0,kick_last_ns=0;unsigned kick_limited=0;
unsigned helper_mask_impl();size_t pin_caps_str(char *out,size_t n);extern int pin_auto;extern unsigned pin_auto_switches;
unsigned kick_cpu[32],kick_n=0,kick_on=0,kick_sets=0,kick_fail=0,kick_mask_drift=0;
std::atomic<uint64_t> pin_set_seq{0},pin_set_ns{0},pin_set_bits{0};
void memory_line();
void placement_sample(uint64_t now){
    int c=sched_getcpu();if(c>=0 && c<32){++place_cpu[c];if(pin_state>0 && pin_mask>>c&1)++place_on;}++place_n;
    if(!place_since){place_since=now;return;}
    if(now-place_since<60000000000ull)return;
    char cpus[160]="";size_t o=0;for(int k=0;k<32 && o<sizeof cpus-12;k++)if(place_cpu[k])o+=size_t(snprintf(cpus+o,sizeof cpus-o," %d:%u",k,place_cpu[k]));
    char scpus[160]="";{size_t so=0;for(int k=0;k<32 && so<sizeof scpus-12;k++)if(kick_cpu[k])so+=size_t(snprintf(scpus+so,sizeof scpus-so," %d:%u",k,kick_cpu[k]));}
    char caps[256];pin_caps_str(caps,sizeof caps);   // [ETERNAL][adpf] the clusters' current caps, to read the auto pick against
    if(pin_mask)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin placement tid=%d %.0f s presents=%u on pinned mask %x: %u%% cpus%s drifts=%u failures=%u (check every %llu ms) | submits=%u at entry on mask %u%% cpus%s kick=%d re-pins=%u failed=%u mask-drifts=%u kick-limited=%u | auto=%d switches=%u helpers=%x | clusters%s",int(gettid()),double(now-place_since)/1e9,place_n,pin_mask,
        place_n?place_on*100/place_n:0u,cpus,pin_drifts,pin_failures,(unsigned long long)(pin_check_ns/1000000),kick_n,kick_n?kick_on*100/kick_n:0u,scpus,pin_kick_mode,kick_sets,kick_fail,kick_mask_drift,kick_limited,pin_auto,pin_auto_switches,helper_mask_impl(),caps);
    else __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN placement tid=%d %.0f s presents=%u cpus%s (no pin) helpers=%x | clusters%s",int(gettid()),double(now-place_since)/1e9,place_n,cpus,helper_mask_impl(),caps);
    memset(place_cpu,0,sizeof place_cpu);place_on=place_n=0;memset(kick_cpu,0,sizeof kick_cpu);kick_n=kick_on=0;place_since=now;
    memory_line();
}
unsigned fastest_cores(){
    unsigned best=0,mask=0,present=0;
    for(int c=0;c<32;c++){char path[96];snprintf(path,sizeof path,"/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",c);FILE *f=fopen(path,"rb");if(!f)continue;
        unsigned v=0;if(fscanf(f,"%u",&v)==1 && v){present|=1u<<c;if(v>best){best=v;mask=0;}if(v==best)mask|=1u<<c;}fclose(f);}
    return mask==present?0:mask;   // one core class: nothing to pick
}
void pin_capture_original(){if(!pin_have_original){CPU_ZERO(&pin_original);if(sched_getaffinity(0,sizeof pin_original,&pin_original))for(int c=0;c<32;c++)CPU_SET(c,&pin_original);pin_have_original=true;}}
void pin_trace_note(const cpu_set_t &s){   // tells the DM_PIN_TRACE poller that we just called sched_setaffinity with this mask
    if(!pin_trace_cfg)return;uint64_t b=0;for(int c=0;c<64;c++)if(CPU_ISSET(c,&s))b|=1ull<<c;
    pin_set_bits.store(b,std::memory_order_relaxed);pin_set_ns.store(mono_ns(),std::memory_order_relaxed);pin_set_seq.fetch_add(1,std::memory_order_release);
}
// [ETERNAL] DM_PIN_AUTO (default 1 when the mask came from fastest_cores): every pin check the translator goes to the cluster that is fastest NOW.
// HyperOS's thermal caps hit the X4 prime core first (3.3 GHz -> 1.59 GHz on a warm phone while the A720s kept 1.92 GHz), so the fixed X4 pin
// became the slowest choice. Score = scaling_max_freq x 1.0 for the top core class, x 0.8 for the others (X4 vs A720 IPC); switch only on a
// 10 % gain. DM_PIN_AUTO=0: the mask stays as chosen at start.
int pin_auto=-1;unsigned pin_auto_switches=0;
// [ETERNAL][adpf] 2026-11-05: the old score weighted every non-top class 0.8, the A520s included, so a warm phone whose A520 cap stayed at 2.27 GHz
// while the big cores were capped got `pin auto: mask 80 -> 3` (+1.4 ms a frame, docs/PERDRAW_HUNT_2026-11-05.md). Now the little class (lowest
// cpuinfo_max_freq, below 80% of the top class: A520 2265 vs X4 3302 MHz) is never chosen (DM_PIN_AUTO_LITTLE=1: allowed again at weight 0.35),
// and a better cluster must win DM_PIN_AUTO_HOLD (default 2) checks in a row (~4 s at DM_PIN_CHECK_MS=2000) before the translator moves: every move
// costs its caches and the new cluster's DVFS ramp, so a cap that flickers no longer bounces it between the X4 and the A720s.
struct PinCl{unsigned mask,maxf,cap;int pol;};
int pin_clusters(PinCl *cl,int max){
    int n=0;
    for(int pol=0;pol<16 && n<max;pol++){char path[96],buf[128];snprintf(path,sizeof path,"/sys/devices/system/cpu/cpufreq/policy%d/related_cpus",pol);FILE *f=fopen(path,"rb");if(!f)continue;
        unsigned m=0;if(fgets(buf,sizeof buf,f)){char *q=buf;while(*q){char *e;long c=strtol(q,&e,10);if(e==q){++q;continue;}if(c>=0 && c<32)m|=1u<<c;q=e;}}fclose(f);
        unsigned mx=0,cap=0;snprintf(path,sizeof path,"/sys/devices/system/cpu/cpufreq/policy%d/cpuinfo_max_freq",pol);if((f=fopen(path,"rb"))){if(fscanf(f,"%u",&mx)!=1)mx=0;fclose(f);}
        snprintf(path,sizeof path,"/sys/devices/system/cpu/cpufreq/policy%d/scaling_max_freq",pol);if((f=fopen(path,"rb"))){if(fscanf(f,"%u",&cap)!=1)cap=0;fclose(f);}
        if(m && mx)cl[n++]={m,mx,cap?cap:mx,pol};}
    return n;
}
unsigned pin_top_mask=0,pin_mid_mask=0,pin_little_mask=0;std::once_flag pin_classes_once;
void pin_classes(){std::call_once(pin_classes_once,[]{
    PinCl cl[8];const int n=pin_clusters(cl,8);unsigned top=0,low=~0u;for(int i=0;i<n;i++){top=std::max(top,cl[i].maxf);low=std::min(low,cl[i].maxf);}
    for(int i=0;i<n;i++){if(cl[i].maxf==top)pin_top_mask|=cl[i].mask;else if(n>=2 && cl[i].maxf==low && low<top-top/5)pin_little_mask|=cl[i].mask;else pin_mid_mask|=cl[i].mask;}});}
// " p0=3 2265/2265 little" per cluster: policy, cpu mask, current cap / class max (MHz), class
size_t pin_caps_str(char *out,size_t n){
    PinCl cl[8];const int k=pin_clusters(cl,8);pin_classes();size_t o=0;out[0]=0;
    for(int i=0;i<k && o+40<n;i++)o+=size_t(snprintf(out+o,n-o," p%d=%x %u/%u%s",cl[i].pol,cl[i].mask,cl[i].cap/1000,cl[i].maxf/1000,(cl[i].mask&pin_little_mask)?" little":(cl[i].mask&pin_top_mask)?" top":""));
    return o;
}
int pin_auto_little=0,pin_auto_hold=2,pin_auto_pending_n=0;unsigned pin_auto_pending=0;
unsigned pin_auto_pick(unsigned cur){
    PinCl cl[8];const int n=pin_clusters(cl,8);if(n<2)return cur;pin_classes();
    auto score=[&](const PinCl &c)->double{if(c.mask&pin_little_mask)return pin_auto_little?double(c.cap)*0.35:-1.0;return double(c.cap)*((c.mask&pin_top_mask)?1.0:0.8);};
    int best=-1,curi=-1;for(int i=0;i<n;i++){const double sc=score(cl[i]);if(sc>0 && (best<0 || sc>score(cl[best])))best=i;if(cur && (cl[i].mask&cur)==cur)curi=i;}
    if(best<0 || (curi>=0 && score(cl[curi])>0 && score(cl[best])<score(cl[curi])*1.1)){pin_auto_pending=0;pin_auto_pending_n=0;return cur;}
    if(curi>=0 && score(cl[curi])>0 && pin_auto_hold>1){   // the current cluster is allowed: move only after pin_auto_hold checks in a row
        if(pin_auto_pending!=cl[best].mask){pin_auto_pending=cl[best].mask;pin_auto_pending_n=1;return cur;}
        if(++pin_auto_pending_n<pin_auto_hold)return cur;}
    pin_auto_pending=0;pin_auto_pending_n=0;
    if(cl[best].mask!=cur){++pin_auto_switches;if(pin_auto_switches<=16){char caps[256];pin_caps_str(caps,sizeof caps);
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin auto: mask %x -> %x (cap %u kHz, class max %u kHz; switches %u; clusters%s)",cur,cl[best].mask,cl[best].cap,cl[best].maxf,pin_auto_switches,caps);}}
    return cl[best].mask;
}
// [ETERNAL][adpf] Helper threads' cores (xbg_game.cpp helper_place: dm-complete, poolreset, texstream, warm builders, dm-apipe): the mid class (A720s)
// minus the translator's current pin; when that is empty, every non-little core minus the pin. DM_HELPER_CPUS=<hex> fixes the mask (0 = no placement).
unsigned helper_mask_impl(){
    static int forced=-1;static unsigned forced_mask=0;
    if(forced<0){const char *e=getenv("DM_HELPER_CPUS");unsigned v=0;if(e && *e && sscanf(e,"%x",&v)==1){forced_mask=v;forced=1;}else forced=0;}
    if(forced)return forced_mask;
    pin_classes();const unsigned pin=pin_mask;unsigned m=pin_mid_mask&~pin;if(!m)m=(pin_mid_mask|pin_top_mask)&~pin;return m;
}
void pin_update(){
    const uint64_t now=mono_ns();if(!pin_xtid.load(std::memory_order_relaxed))dm_pin_translator_start();placement_sample(now);
    if(!pin_mask)return;bool want=true;
    if(pin_ab>0){timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);want=((ts.tv_sec/pin_ab)&1)==0;}
    bool changed=int(want)!=pin_state;++pin_presents;if(!changed && now<pin_next_check)return;
    pin_next_check=now+pin_check_ns;
    if(pin_auto>0 && want){const unsigned m=pin_auto_pick(pin_mask);if(m!=pin_mask){pin_mask=m;changed=true;}}
    pin_capture_original();
    cpu_set_t set;CPU_ZERO(&set);if(want){for(int c=0;c<32;c++)if(pin_mask>>c&1)CPU_SET(c,&set);}else set=pin_original;
    if(!changed){cpu_set_t cur;CPU_ZERO(&cur);if(!sched_getaffinity(0,sizeof cur,&cur) && CPU_EQUAL(&cur,&set))return;++pin_drifts;}
    int r=sched_setaffinity(0,sizeof set,&set),err=r?errno:0;pin_state=want;if(r)++pin_failures;else pin_trace_note(set);
    // Refused while the app's cpuset lacks the cores (Android moves the app between cpusets, at start for one): the kernel
    // keeps the request and applies it again when the cpuset allows, and the next check retries.
    if(changed || pin_drifts<=4 || (r && pin_failures<=4))__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin tid=%d %s mask=%x result=%d errno=%d drifts=%u failures=%u",int(gettid()),want?"pinned":"released",want?pin_mask:0u,r,err,pin_drifts,pin_failures);
}
// [ETERNAL][cpu-pin] --- DM_PIN_TRACE: what happens to the translator's mask / cpu after we pin it (see the block comment above pin_check_ns) ---
uint64_t cpuset_bits(const cpu_set_t &s){uint64_t b=0;for(int c=0;c<64;c++)if(CPU_ISSET(c,&s))b|=1ull<<c;return b;}
bool tid_affinity(int tid,uint64_t *bits){cpu_set_t s;CPU_ZERO(&s);if(sched_getaffinity(tid,sizeof s,&s))return false;*bits=cpuset_bits(s);return true;}
bool tid_stat(int fd,int *cpu,int *nice){   // /proc/self/task/<tid>/stat: field 19 nice, field 39 processor (the cpu it last ran on)
    char b[1024];ssize_t n=pread(fd,b,sizeof b-1,0);if(n<=0)return false;b[n]=0;char *c=strrchr(b,')');if(!c || !c[1])return false;
    char *t=c+2;for(int f=3;f<=39;f++){if(f==19)*nice=atoi(t);if(f==39){*cpu=atoi(t);return true;}t=strchr(t,' ');if(!t)return false;++t;}return false;
}
void slurp_line(const char *path,char *out,size_t n){   // a small /proc or /sys file as one line ('|' for newlines); "-" when unreadable
    out[0]='-';out[1]=0;int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0)return;ssize_t r=read(fd,out,n-1);close(fd);if(r<=0){out[0]='-';out[1]=0;return;}
    out[r]=0;while(r>0 && (out[r-1]=='\n' || out[r-1]==' '))out[--r]=0;for(ssize_t i=0;i<r;i++)if(out[i]=='\n')out[i]='|';
}
void pin_trace_oneshot(int tid,const char *tag){
    char p[96],cg[384],ss[96],al[96],ta[64];
    snprintf(p,sizeof p,"/proc/self/task/%d/cgroup",tid);slurp_line(p,cg,sizeof cg);snprintf(p,sizeof p,"/proc/self/task/%d/schedstat",tid);slurp_line(p,ss,sizeof ss);
    snprintf(p,sizeof p,"/proc/self/task/%d/status",tid);al[0]='-';al[1]=0;
    if(FILE *f=fopen(p,"r")){char l[256];while(fgets(l,sizeof l,f))if(!strncmp(l,"Cpus_allowed_list:",18)){char *v=l+18;while(*v==' '||*v=='\t')++v;size_t k=strlen(v);while(k && v[k-1]=='\n')v[--k]=0;snprintf(al,sizeof al,"%s",v);break;}fclose(f);}
    slurp_line("/dev/cpuset/top-app/cpus",ta,sizeof ta);
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace [%s] tid=%d policy=%d nice=%d Cpus_allowed_list=%s schedstat(run_ns wait_ns slices)=%s top-app cpus=%s cgroup=%s",tag,tid,sched_getscheduler(tid),getpriority(PRIO_PROCESS,tid),al,ss,ta,cg);
}
void pin_trace_thread(int tid){
    pthread_setname_np(pthread_self(),"pin-trace");
    char sp[64];snprintf(sp,sizeof sp,"/proc/self/task/%d/stat",tid);int fd=open(sp,O_RDONLY|O_CLOEXEC);
    const uint64_t t0=mono_ns();uint64_t last_stat=0,seq_seen=pin_set_seq.load(std::memory_order_acquire),win_end=0,win_set=0,win_bits=0,hist_since=t0;bool win_on=false,shot2=false;
    int last_cpu=-2,nice=0,fails=0;uint64_t last_bits=~0ull;unsigned cpu_budget=3000,mask_budget=500,win_budget=60,hist[64]={0},hist_n=0;
    pin_trace_oneshot(tid,"start");
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace: sampling tid=%d every 5 ms (changes only), getaffinity every 1 ms for 3 s after each of our setaffinity calls; requested pin mask=%x",tid,pin_mask);
    for(;;){
        const uint64_t now=mono_ns();
        uint64_t seq=pin_set_seq.load(std::memory_order_acquire);
        if(!win_on && seq!=seq_seen){seq_seen=seq;win_set=pin_set_ns.load(std::memory_order_relaxed);win_bits=pin_set_bits.load(std::memory_order_relaxed);win_end=now+3000000000ull;win_on=win_budget>0;if(win_on)--win_budget;}
        if(win_on){   // right after our setaffinity: does the kernel / someone hand the old mask back, and how fast
            uint64_t b=0;
            if(tid_affinity(tid,&b) && b!=win_bits){int cpu=-1,nz=0;if(fd>=0)tid_stat(fd,&cpu,&nz);
                __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace: mask CHANGED %.3f ms after our setaffinity(%llx): now %llx cpu=%d",double(now-win_set)/1e6,(unsigned long long)win_bits,(unsigned long long)b,cpu);win_on=false;}
            else if(now>=win_end){__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace: mask %llx HELD for 3 s after our setaffinity",(unsigned long long)win_bits);win_on=false;}
        }
        if(now-last_stat>=5000000ull){
            last_stat=now;int cpu=-1;
            if(fd<0 || !tid_stat(fd,&cpu,&nice)){if(fd>=0){close(fd);fd=-1;}fd=open(sp,O_RDONLY|O_CLOEXEC);if(fd<0 && ++fails>40)break;}
            else{
                fails=0;uint64_t b=0;tid_affinity(tid,&b);if(cpu>=0 && cpu<64){++hist[cpu];++hist_n;}
                if(cpu!=last_cpu || b!=last_bits){
                    bool mc=b!=last_bits;unsigned &bud=mc?mask_budget:cpu_budget;
                    if(bud){--bud;__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace: t=%.3f s tid=%d cpu=%d mask=%llx nice=%d%s",double(now-t0)/1e9,tid,cpu,(unsigned long long)b,nice,mc?" (mask changed)":"");}
                    last_cpu=cpu;last_bits=b;
                }
            }
            if(now-hist_since>=30000000000ull){
                char l[256];size_t o=0;l[0]=0;for(int k=0;k<64 && o<sizeof l-14;k++)if(hist[k])o+=size_t(snprintf(l+o,sizeof l-o," %d:%u%%",k,hist[k]*100/(hist_n?hist_n:1)));
                __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace: %u samples in %.0f s, share of 5 ms samples per cpu:%s",hist_n,double(now-hist_since)/1e9,l);memset(hist,0,sizeof hist);hist_n=0;hist_since=now;
            }
            if(!shot2 && now-t0>=10000000000ull){shot2=true;pin_trace_oneshot(tid,"+10s");}   // cgroup / cpuset change when the app gets to the foreground
        }
        timespec ts{0,win_on?1000000L:2000000L};nanosleep(&ts,nullptr);
    }
    if(fd>=0)close(fd);
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin trace: tid=%d is gone, tracer stops",tid);
}
// [ETERNAL][cpu-pin] DM_PIN_UCLAMP=<1..1024>: one sched_setattr(util_min) try on the calling thread. An app without CAP_SYS_NICE is expected to get EPERM
// (the kernel refuses raising a clamp unprivileged); only the errno is logged. Not a path to rely on.
void pin_uclamp_once(){
    if(pin_uclamp_cfg<=0)return;
    struct{uint32_t size,policy;uint64_t flags;int32_t nice;uint32_t prio;uint64_t runtime,deadline,period;uint32_t umin,umax;}a;memset(&a,0,sizeof a);
    a.size=sizeof a;a.flags=0x08|0x10|0x20;   // KEEP_POLICY | KEEP_PARAMS | UTIL_CLAMP_MIN
    a.umin=uint32_t(std::min(pin_uclamp_cfg,1024));a.umax=1024;
    long r=syscall(__NR_sched_setattr,0,&a,0u);int err=r?errno:0;
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin uclamp: sched_setattr(util_min=%u) on tid=%d -> %ld errno=%d (%s)",a.umin,int(gettid()),r,err,err?strerror(err):"ok");
}
void pin_kick(){
    if(!pin_mask || pin_kick_mode<=0)return;
    if(pin_ab>0){timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);if(((ts.tv_sec/pin_ab)&1)!=0)return;}   // the A/B toggle's "released" half
    const int c=sched_getcpu();const bool in=c>=0 && c<32 && (pin_mask>>c&1);
    if(c>=0 && c<32)++kick_cpu[c];++kick_n;if(in)++kick_on;
    bool bad=!in;
    cpu_set_t set;CPU_ZERO(&set);for(int k=0;k<32;k++)if(pin_mask>>k&1)CPU_SET(k,&set);
    if(in && pin_kick_mode>=2){cpu_set_t cur;CPU_ZERO(&cur);if(!sched_getaffinity(0,sizeof cur,&cur) && !CPU_EQUAL(&cur,&set)){bad=true;++kick_mask_drift;}}
    if(!bad)return;
    if(pin_kick_min_ns){const uint64_t now=mono_ns();if(now-kick_last_ns<pin_kick_min_ns){++kick_limited;return;}kick_last_ns=now;}   // [ETERNAL][adpf] DM_PIN_KICK_MS
    pin_capture_original();
    int r=sched_setaffinity(0,sizeof set,&set),err=r?errno:0;++kick_sets;if(r)++kick_fail;else pin_trace_note(set);
    if(kick_sets<=4 || (r && kick_fail<=4))__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin kick tid=%d at submit entry: cpu=%d mask %x -> setaffinity result=%d errno=%d (re-pins=%u)",int(gettid()),c,pin_mask,r,err,kick_sets);
}
// [ETERNAL] Once a minute (with the placement line), off the present thread: the process's VMA count (and how many are a single
// 4 KiB page), vm.max_map_count, and the dirty-page tracker's mprotect calls / pages / time / faults since the last line, its
// mprotect failures and ranges fallen back to always-dirty (when the tracker exports them), and the crash handler's fault loops.
// On the phone 23.6k VMAs were seen (13.5k single-page AHB mappings): mprotect fails with ENOMEM at vm.max_map_count.
extern "C" void nvn_dirty_mp_stats(uint64_t *calls,uint64_t *pages,uint64_t *ns) __attribute__((weak));
extern "C" void nvn_dirty_stats(uint64_t *faults,uint64_t *preps) __attribute__((weak));
extern "C" void nvn_dirty_mp_errors(uint64_t *errors,int *broken_ranges) __attribute__((weak));
extern "C" uint64_t crash_fault_loops(void) __attribute__((weak));
extern "C" uint64_t dm_jobslot_skips(void) __attribute__((weak));   // [ETERNAL] LoadScreen job-slot trampoline: empty slots skipped
std::atomic<bool> memory_busy{false};
void memory_line(){
    if(memory_busy.exchange(true))return;
    std::thread([]{
        unsigned vmas=0,single=0;
        if(FILE *f=fopen("/proc/self/maps","rb")){char line[512];bool head=true;
            while(fgets(line,sizeof line,f)){
                if(head){unsigned long long lo=0,hi=0;if(sscanf(line,"%llx-%llx",&lo,&hi)==2){++vmas;if(hi-lo==4096)++single;}}
                head=strchr(line,'\n')!=nullptr;}   // a line longer than the buffer: its rest is not a new VMA
            fclose(f);}
        long max_map=-1;if(FILE *f=fopen("/proc/sys/vm/max_map_count","rb")){if(fscanf(f,"%ld",&max_map)!=1)max_map=-1;fclose(f);}
        static uint64_t pc,pp,pn,pf;uint64_t c=0,p=0,n=0,fa=0,pr=0,errs=0;int broken=0;
        if(nvn_dirty_mp_stats)nvn_dirty_mp_stats(&c,&p,&n);if(nvn_dirty_stats)nvn_dirty_stats(&fa,&pr);if(nvn_dirty_mp_errors)nvn_dirty_mp_errors(&errs,&broken);
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","[mem] VMAs=%u (4 KiB: %u) max_map_count=%ld; dirty tracker mprotect calls=%llu (+%llu) pages +%llu time +%.1f ms faults +%llu errors=%llu%s broken ranges=%d; fault loops=%llu; job-slot skips=%llu",
            vmas,single,max_map,(unsigned long long)c,(unsigned long long)(c-pc),(unsigned long long)(p-pp),double(n-pn)/1e6,(unsigned long long)(fa-pf),(unsigned long long)errs,nvn_dirty_mp_errors?"":" (n/a)",broken,
            (unsigned long long)(crash_fault_loops?crash_fault_loops():0),(unsigned long long)(dm_jobslot_skips?dm_jobslot_skips():0));
        pc=c;pp=p;pn=n;pf=fa;memory_busy=false;
    }).detach();
}
void log_message(void*,const char *text){__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","%s",text);}
[[noreturn]] void fatal(void*,const char *text){__android_log_print(ANDROID_LOG_FATAL,"dm-vulkan","%s",text);abort();}
void destroy_present_semaphores(){for(auto s:finished)if(s)vkDestroySemaphore(device,s,nullptr);finished.clear();}
// 调用者先等队列空闲；基础WSI销毁仍沿用WaitIdle惯例，不声称提供呈现栅栏保证。
// Call only after queue idle. Base WSI teardown follows the WaitIdle convention,
// which is not the explicit presentation-fence guarantee of swapchain_maintenance1.
void destroy_swap(){vkn_pp_reset(&pp,0);destroy_present_semaphores();if(swapchain)vkDestroySwapchainKHR(device,swapchain,nullptr);swapchain=VK_NULL_HANDLE;images.clear();if(surface)vkDestroySurfaceKHR(instance,surface,nullptr);surface=VK_NULL_HANDLE;if(active)ANativeWindow_release(active);active=nullptr;}
void cleanup_initialization(){
    if(queue)vkQueueWaitIdle(queue);
    if(device&&drain_fence)vkDestroyFence(device,drain_fence,nullptr);drain_fence=VK_NULL_HANDLE;   // [5.5f.2]
    if(device){if(fence)vkDestroyFence(device,fence,nullptr);if(acquired)vkDestroySemaphore(device,acquired,nullptr);if(command_pool)vkDestroyCommandPool(device,command_pool,nullptr);}
    fence=VK_NULL_HANDLE;acquired=VK_NULL_HANDLE;command_pool=VK_NULL_HANDLE;command=VK_NULL_HANDLE;
    if(device){if(overlap_fence)vkDestroyFence(device,overlap_fence,nullptr);if(overlap_acquired)vkDestroySemaphore(device,overlap_acquired,nullptr);if(overlap_pool)vkDestroyCommandPool(device,overlap_pool,nullptr);}
    overlap_fence=VK_NULL_HANDLE;overlap_acquired=VK_NULL_HANDLE;overlap_pool=VK_NULL_HANDLE;overlap_command=VK_NULL_HANDLE;overlap=false;in_flight[0]=in_flight[1]=false;flight=0;
    destroy_swap();if(device)vkDestroyDevice(device,nullptr);device=VK_NULL_HANDLE;queue=VK_NULL_HANDLE;
    if(instance)vkDestroyInstance(instance,nullptr);instance=VK_NULL_HANDLE;physical=VK_NULL_HANDLE;
}
// 刷新率投票：App 不投票时，安卓（MIUI）让这个表面跑 60 Hz，尽管屏和系统设置都允许 120。投 120 Hz 不改 60 帧的出图节奏（nvn_pace_hz），
// 但赶不上 16.7 ms 的那一帧在屏上停 25 ms 而不是 33.3 ms。标记 gfx-frame-rate = N（Hz；0 = 不投票）。
// Frame-rate vote: without a vote from the app, Android (MIUI) runs this surface at 60 Hz although the panel and the system
// setting allow 120. A 120 Hz vote keeps the 60 fps present pacing (nvn_pace_hz), but a frame that misses 16.7 ms stays on
// screen for 25 ms instead of 33.3. Marker gfx-frame-rate = N (Hz; 0 = no vote).
float frame_rate_vote=120;
// 按游戏输出尺寸出图：窗口缓冲设成游戏输出的尺寸（2000×900），由显示硬件放大到屏幕，呈现端只做 1:1 拷贝，不再每帧清屏、
// 用 GPU 按最近邻放大到 2712×1220。分辨率不变，最后一步放大从 GPU 移到显示控制器（滤波也更平滑）。标记 gfx-present-native = 0 关。
// Present at the game's output size: the window's buffers take the game's output size (2000x900) and the display hardware
// scales them to the screen, so the presenter copies 1:1 instead of clearing and nearest-scaling to 2712x1220 on the GPU
// every frame. Same resolution; the final upscale moves from the GPU to the display controller (with smoother filtering).
// Marker gfx-present-native = 0 turns it off.
#ifdef __OHOS__
bool present_native=false;   // 鸿蒙：缓冲尺寸与合成缩放未在真机核过，先关；标记 gfx-present-native = 1 打开 | HarmonyOS: buffer geometry vs compositor scaling not yet checked on device; off, marker gfx-present-native = 1 enables
#else
bool present_native=true;
#endif
int native_w=0,native_h=0;
int create_surface(){
    destroy_swap();native_w=native_h=0;
    {std::lock_guard<std::mutex> lock(window_mutex);if(!desired)return VK_NOT_READY;active=desired;ANativeWindow_acquire(active);active_generation=generation;}
    if(frame_rate_vote>0){
        // 运行时查询API，系统拒绝投票不会中止Vulkan初始化。 | Resolve the API at runtime; a refused vote does not abort Vulkan initialization.
        static auto set_rate=[]{void *lib=dlopen("libnativewindow.so",RTLD_NOW);return reinterpret_cast<int32_t(*)(ANativeWindow*,float,int8_t)>(lib?dlsym(lib,"ANativeWindow_setFrameRate"):nullptr);}();
        int fr=set_rate?set_rate(active,frame_rate_vote,ANATIVEWINDOW_FRAME_RATE_COMPATIBILITY_DEFAULT):-1;
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Frame rate vote %.0f Hz result=%d (marker gfx-frame-rate; display request, not FPS)",double(frame_rate_vote),fr);
    }
    VkAndroidSurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR};ci.window=active;
    VkResult r=vkCreateAndroidSurfaceKHR(instance,&ci,nullptr,&surface);if(r)return r;
    if(!device)return 0;VkBool32 supported=VK_FALSE;r=vkGetPhysicalDeviceSurfaceSupportKHR(physical,family,surface,&supported);if(r||!supported)return r?r:VK_ERROR_FEATURE_NOT_PRESENT;return 0;
}
int create_swap(){pace::reset();   // [ETERNAL nx2a] DM_FRAME_PACING: a new swapchain has no timing history
    
    VkSurfaceCapabilitiesKHR cap;VkResult r=vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical,surface,&cap);if(r)return r;
    if(!(cap.supportedUsageFlags&VK_IMAGE_USAGE_TRANSFER_DST_BIT))return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if(!(cap.supportedTransforms&VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR))return VK_ERROR_FEATURE_NOT_PRESENT;
    uint32_t n=0;r=vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&n,nullptr);if(r||!n)return r?r:VK_ERROR_FORMAT_NOT_SUPPORTED;
    std::vector<VkSurfaceFormatKHR> formats(n);r=vkGetPhysicalDeviceSurfaceFormatsKHR(physical,surface,&n,formats.data());if(r)return r;
    VkSurfaceFormatKHR sf=formats[0];if(sf.format==VK_FORMAT_UNDEFINED)sf.format=VK_FORMAT_R8G8B8A8_UNORM;
    for(auto f:formats)if(f.format==VK_FORMAT_R8G8B8A8_UNORM||f.format==VK_FORMAT_B8G8R8A8_UNORM){sf=f;break;}
    extent=cap.currentExtent;if(extent.width==UINT32_MAX){extent.width=std::clamp(uint32_t(std::max(1,ANativeWindow_getWidth(active))),cap.minImageExtent.width,cap.maxImageExtent.width);extent.height=std::clamp(uint32_t(std::max(1,ANativeWindow_getHeight(active))),cap.minImageExtent.height,cap.maxImageExtent.height);}if(!extent.width||!extent.height)return VK_NOT_READY;
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};ci.surface=surface;
#ifdef __OHOS__
    {unsigned want=4;if(const char *e=getenv("DM_SWAP_IMAGES"))want=unsigned(std::max(2,atoi(e)));ci.minImageCount=std::max(want,cap.minImageCount);}   // 马良最佳实践：重负载 3–4 张；按期望上屏时刻排帧时合成器手里多压一张，取 4 张免得翻译线程等交换链、反压到游戏帧节奏 | Maleoon best practice: 3–4 under heavy load; with desired display times the compositor holds one more buffer, so take 4 to keep the translation thread from waiting on the swapchain and back-pressuring the game cadence
#else
    // [ETERNAL gpu-sync] DM_SWAP_IMAGES (default 3 for Eternal, 2 for the other games; at least 2): requested swapchain image count; the surface minimum still wins. The actual count is logged below.
    {unsigned want=2;
#ifdef DM_GAME_ETERNAL
     want=3;
#endif
     if(const char *e=getenv("DM_SWAP_IMAGES");e && *e)want=unsigned(std::max(2,atoi(e)));ci.minImageCount=std::max(want,cap.minImageCount);}
#endif
    if(cap.maxImageCount)ci.minImageCount=std::min(ci.minImageCount,cap.maxImageCount);ci.imageFormat=sf.format;ci.imageColorSpace=sf.colorSpace;ci.imageExtent=extent;ci.imageArrayLayers=1;ci.imageUsage=VK_IMAGE_USAGE_TRANSFER_DST_BIT;ci.imageSharingMode=VK_SHARING_MODE_EXCLUSIVE;ci.preTransform=VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;ci.compositeAlpha=VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if(!(cap.supportedCompositeAlpha&ci.compositeAlpha))for(uint32_t b=1;b<=8;b<<=1)if(cap.supportedCompositeAlpha&b){ci.compositeAlpha=VkCompositeAlphaFlagBitsKHR(b);break;}
    ci.presentMode=VK_PRESENT_MODE_FIFO_KHR;ci.clipped=VK_TRUE;ci.oldSwapchain=swapchain;VkSwapchainKHR replacement=VK_NULL_HANDLE;r=vkCreateSwapchainKHR(device,&ci,nullptr,&replacement);
    // 创建失败也会退休oldSwapchain；重试不得继续传入退休句柄。
    // Even failed creation retires oldSwapchain; never pass that retired handle on retry.
    destroy_present_semaphores();if(swapchain)vkDestroySwapchainKHR(device,swapchain,nullptr);swapchain=r?VK_NULL_HANDLE:replacement;images.clear();if(r)return r;swap_format=sf.format;
    created_transform=cap.currentTransform;created_surface_extent=cap.currentExtent;
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Swapchain: window=%dx%d extent=%ux%u currentTransform=%u supported=%u selected=%u",ANativeWindow_getWidth(active),ANativeWindow_getHeight(active),extent.width,extent.height,unsigned(cap.currentTransform),unsigned(cap.supportedTransforms),unsigned(ci.preTransform));
    r=vkGetSwapchainImagesKHR(device,swapchain,&n,nullptr);if(r)return r;images.resize(n);r=vkGetSwapchainImagesKHR(device,swapchain,&n,images.data());if(r)return r;images.resize(n);
    vkn_pp_reset(&pp,n);   // [1.5] new images: nothing known about their bars
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Swapchain images: actual=%u requested=%u (surface min=%u max=%u, DM_SWAP_IMAGES=%s)",n,ci.minImageCount,cap.minImageCount,cap.maxImageCount,getenv("DM_SWAP_IMAGES")?getenv("DM_SWAP_IMAGES"):"unset");
    // 呈现完成信号量按交换链图像分配；重新获取该图像后才能再次发信号。
    // Index present-wait semaphores by acquired image, not by CPU frame/fence.
    finished.resize(n,VK_NULL_HANDLE);VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for(auto &s:finished){r=vkCreateSemaphore(device,&sc,nullptr,&s);if(r)return r;}return VK_SUCCESS;
}
// 诊断（标记 gfx-membench）：每种主机可见内存类型的 CPU 写、CPU 读，以及 GPU 填充后的 CPU 读速度，启动时测一次。
// Diagnostic (marker gfx-membench): CPU write, CPU read, and CPU read after a GPU fill, for each host-visible memory type; run once at start.
void membench(){
    VkPhysicalDeviceMemoryProperties mp;vkGetPhysicalDeviceMemoryProperties(physical,&mp);
    const VkDeviceSize n=4u<<20;std::vector<uint8_t> host(n,1),back(n);
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cp.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;cp.queueFamilyIndex=family;VkCommandPool pool;if(vkCreateCommandPool(device,&cp,nullptr,&pool))return;
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=1;VkCommandBuffer cmd;if(vkAllocateCommandBuffers(device,&ca,&cmd)){vkDestroyCommandPool(device,pool,nullptr);return;}
    auto now=[]{timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);return double(ts.tv_sec)*1e9+double(ts.tv_nsec);};
    for(uint32_t t=0;t<mp.memoryTypeCount;t++){
        VkMemoryPropertyFlags f=mp.memoryTypes[t].propertyFlags;if(!(f&VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))continue;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};bi.size=n;bi.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;bi.sharingMode=VK_SHARING_MODE_EXCLUSIVE;VkBuffer b;if(vkCreateBuffer(device,&bi,nullptr,&b))continue;
        VkMemoryRequirements r;vkGetBufferMemoryRequirements(device,b,&r);if(!(r.memoryTypeBits&(1u<<t))){vkDestroyBuffer(device,b,nullptr);continue;}
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ai.allocationSize=r.size;ai.memoryTypeIndex=t;VkDeviceMemory m;if(vkAllocateMemory(device,&ai,nullptr,&m)){vkDestroyBuffer(device,b,nullptr);continue;}
        void *p=nullptr;if(vkBindBufferMemory(device,b,m,0)||vkMapMemory(device,m,0,VK_WHOLE_SIZE,0,&p)){vkFreeMemory(device,m,nullptr);vkDestroyBuffer(device,b,nullptr);continue;}
        bool coherent=(f&VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)!=0;VkMappedMemoryRange mr{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};mr.memory=m;mr.size=VK_WHOLE_SIZE;
        double w=1e30,rc=1e30,rd=1e30,flush=0,inv=0;bool ok=true;
        for(int k=0;k<4;k++){double t0=now();memcpy(p,host.data(),n);double t1=now();if(!coherent)vkFlushMappedMemoryRanges(device,1,&mr);double t2=now();w=std::min(w,t1-t0);flush=std::max(flush,t2-t1);}
        for(int k=0;k<4;k++){double t0=now();memcpy(back.data(),p,n);rc=std::min(rc,now()-t0);}
        for(int k=0;k<4;k++){
            vkResetCommandBuffer(cmd,0);VkCommandBufferBeginInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};vkBeginCommandBuffer(cmd,&cb);
            uint32_t value=0x01020304u+uint32_t(k);vkCmdFillBuffer(cmd,b,0,n,value);
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};mb.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;mb.dstAccessMask=VK_ACCESS_HOST_READ_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&mb,0,nullptr,0,nullptr);
            vkEndCommandBuffer(cmd);VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};si.commandBufferCount=1;si.pCommandBuffers=&cmd;if(vkQueueSubmit(queue,1,&si,VK_NULL_HANDLE)||vkQueueWaitIdle(queue)){ok=false;break;}
            double t0=now();if(!coherent)vkInvalidateMappedMemoryRanges(device,1,&mr);double t1=now();memcpy(back.data(),p,n);double t2=now();
            rd=std::min(rd,t2-t1);inv=std::max(inv,t1-t0);uint32_t got;memcpy(&got,back.data()+n-4,4);ok=ok&&got==value;
        }
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN membench type=%u flags=%#x write=%.2f GB/s (flush %.0f us) read=%.2f GB/s read_after_gpu=%.2f GB/s (invalidate %.0f us) ok=%d",
            t,unsigned(f),double(n)/w,flush/1e3,double(n)/rc,double(n)/rd,inv/1e3,int(ok));
        vkUnmapMemory(device,m);vkFreeMemory(device,m,nullptr);vkDestroyBuffer(device,b,nullptr);
    }
    vkDestroyCommandPool(device,pool,nullptr);
}
int has_window(void*){std::lock_guard<std::mutex> l(window_mutex);return desired!=nullptr;}
void wait_window(){{std::lock_guard<std::mutex> l(window_mutex);if(desired)return;}   // [5.5f.2] in the background without the queue lock
    qunlocked([]{std::unique_lock<std::mutex> lock(window_mutex);window_cv.wait(lock,[]{return desired!=nullptr;});});}
bool window_changed(){std::lock_guard<std::mutex> lock(window_mutex);return !desired||generation!=active_generation;}
// [ETERNAL] Surface lifecycle by generation. surfaceDestroyed only bumps the generation (the UI never waits on the driver), and
// the translation thread used to notice it at its next present: it still read the old window's size (the "query: BufferQueue
// has been abandoned" lines ~170 ms after surfaceDestroyed on the phone) and kept the old swapchain and window until a new
// surface arrived, however long the app stayed in the background. Now present() touches `active` only while its generation is
// current, re-checks before acquiring and before queueing the present, and once the window is gone it drains the queue and
// retires the swapchain, the VkSurface and its window reference before it waits for a new one.
bool window_live(){std::lock_guard<std::mutex> lock(window_mutex);return desired && active && generation==active_generation;}
unsigned lifecycle_skips=0;
VkResult retire_destroyed(){
    if(!surface && !swapchain && !active)return VK_SUCCESS;
    {std::lock_guard<std::mutex> lock(window_mutex);if(desired)return VK_SUCCESS;}
    VkResult r=queue_idle();if(r)return r;   // [5.5f.2]
    const uint64_t g=active_generation;destroy_swap();swap_dirty=true;
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Surface generation %llu retired after surfaceDestroyed (queue drained; swapchain, surface and window released); presents wait for a new surface (skipped presents so far %u)",(unsigned long long)g,lifecycle_skips);
    return VK_SUCCESS;
}
void wait_window_change(uint64_t bad){qunlocked([bad]{std::unique_lock<std::mutex> lock(window_mutex);window_cv.wait(lock,[bad]{return generation!=bad;});});}   // [5.5f.2] (both)
void wait_resize(){qunlocked([]{std::unique_lock<std::mutex> lock(window_mutex);window_cv.wait_for(lock,std::chrono::milliseconds(16),[]{return generation!=active_generation;});});}
// [DOOM] Optional sharpening of the game's frame at present: RCAS, the sharpening pass of AMD FSR 1 (shaders/rcas.comp, offline
// compiled). DM_GFX_SHARPEN=<stops> turns it on (0 = strongest, 0.2 typical, 1 mild); used with DM_DOOM_RES (the game renders
// 3D at a fraction and upscales it itself). Only for 8-bit UNORM RGBA/BGRA frames; anything else is presented unsharpened.
extern "C" { int dm_vk_mirror_clamp=0; }   // [ETERNAL route B 1.5] VK_KHR_sampler_mirror_clamp_to_edge enabled on the device (read by host/hle_etr_vkn_create.c)
extern "C" { int dm_vk_sampler_minmax=0; } // [ETERNAL route B ghostfix] VK_EXT_sampler_filter_minmax enabled on the device (read by host/hle_etr_vkn_create.c)
extern "C" { int dm_vk_format_list=0; }   // VK_KHR_image_format_list enabled on the device (read by the Vulkan engine)
extern "C" { int dm_vk_descriptor_indexing=0; }   // [ETERNAL] VK_EXT_descriptor_indexing enabled: partially bound + sampled-image update-after-bind (bindless pools)
extern "C" { int dm_vk_cond_render=0; }
extern "C" { int dm_vk_astc_hdr=0; }   // [bcx 3.12] VK_EXT_texture_compression_astc_hdr enabled (route B only: dm/gfx/vkn/vkn_bcgpu.c BC6H -> ASTC HDR)
extern "C" { int dm_vk_push_desc=0,dm_vk_push_max=0; }   // [P5] VK_KHR_push_descriptor enabled (only with DM_GFX_PUSH_DESC>0) and its maxPushDescriptors (read by the Vulkan engine's namespace pushd)
extern "C" { int dm_vk_unused_pending=0; }   // [ETERNAL nx2a] descriptorBindingUpdateUnusedWhilePending enabled (only with DM_GFX_PARTS: the bindless mirror is written while earlier parts of its slot run)   // [ETERNAL gpu-sync] VK_EXT_conditional_rendering enabled (only when DM_GFX_COND_RENDER=1; read by the Vulkan engine)
extern "C" { int dm_vk_indirect_count=0; }   // [ETERNAL route B 5.4б 30.11] VK_KHR_draw_indirect_count enabled (host/hle_etr_vkn_vis.c: DM_VK_NATIVE_RUNS_CNT)
extern "C" { int dm_vk_bda_vkn=0; }   // [ETERNAL route B 3.15б] bufferDeviceAddress enabled for route B's compute cull (DM_VK_NATIVE=1, DM_VK_NATIVE_CULL != 0; host/hle_etr_vkn_ncull.c, the pools' SHADER_DEVICE_ADDRESS usage)
extern "C" { int dm_vk_bda=0; }   // [ETERNAL] bufferDeviceAddress enabled (VK_KHR_buffer_device_address / core 1.2; only when DM_GFX_BDA=1; read by the Vulkan engine's namespace bda)
extern "C" { int dm_vk_desc_buf=0; }   // [ETERNAL descbuf] S4: VK_EXT_descriptor_buffer enabled (only with DM_GFX_DESC_BUF>0; 2 = bufferDeviceAddress enabled for it, not by DM_GFX_BDA; the engine's namespace descbuf)
extern "C" { int dm_vk_map_placed=0; }   // [ETERNAL route B pool fix 2] VK_EXT_map_memory_placed + memoryUnmapReserve enabled (DM_VK_NATIVE != 0 and DM_VK_NATIVE_POOL != 0, DM_VK_NATIVE_POOL_PLACE != 0): route B maps its pool memory at the address the engine's own allocator gave the pool (dm/gfx/vkn/vkn_pool.c vkn_pool_create_placed)
extern "C" { int dm_vk_dynall=0; }
extern "C" { int dm_vk_host_qreset=0; }   // [ETERNAL nrec6] S6d: hostQueryReset enabled (with DM_GFX_NREC>0 at boot): nrec's recording threads reset their own occlusion query pools
extern "C" { int dm_vk_nested=0; }   // [ETERNAL nrec6] S6: VK_EXT_nested_command_buffer enabled (only with DM_GFX_NREC>0 at boot): render passes take inline commands and nrec's secondaries together   // [ETERNAL nrec] S1: VK_EXT_extended_dynamic_state 1/2/3 + VK_EXT_vertex_input_dynamic_state enabled (only with DM_GFX_PIPE_SHADERS>0; the engine's namespace dynall)
extern "C" { int dm_vk_pool_export=0; }   // [ETERNAL route B, pool fix 2] DM_VK_NATIVE_POOL_EXPORT (default 1 with route B pools; 0 = the old memory): VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf for route B's exportable pool memory
extern "C" { int dm_vk_dmabuf=0; }   // [ETERNAL zcfix] VK_KHR_external_memory_fd + VK_EXT_external_memory_dma_buf enabled (only when DM_GFX_ZC_EXPORT=1; the engine's zc::xport)
extern "C" { int dm_vk_store_none=0; }   // [ETERNAL route B 5.3а 30.11] a STORE_OP_NONE extension enabled (only at DM_VK_NATIVE=1, DM_VK_NATIVE_ONCHIP != 0): 1 KHR / 2 EXT load_store_op_none, 3 QCOM render_pass_store_ops (read by host/hle_etr_vkn_pass.c)
extern "C" { int dm_vk_sync2=0; }   // [ETERNAL route B 2.5] VK_KHR_synchronization2 enabled (only at DM_VK_NATIVE=1; read by host/hle_etr_vkn_rec_ops.c: barriers through vkCmdPipelineBarrier2)
namespace rcas {
const uint32_t code[]={
#include "shaders/rcas.spv.inc"
};
int on=-1;float sharpness=1;VkImage image{};VkDeviceMemory memory{};VkImageView view{};uint32_t w=0,h=0;
VkDescriptorSetLayout set_layout{};VkPipelineLayout layout{};VkPipeline pipeline{};VkDescriptorPool pool{};VkDescriptorSet sets[2]{};VkSampler sampler{};VkImageView source_views[2]{};
bool enabled(){if(on<0){const char *e=getenv("DM_GFX_SHARPEN");on=e && *e && atof(e)>=0;if(on){sharpness=std::exp2(-float(atof(e)));__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","RCAS sharpening at present: stops=%s (DM_GFX_SHARPEN)",e);}}return on>0;}
uint32_t memory_type(uint32_t bits,VkMemoryPropertyFlags want){VkPhysicalDeviceMemoryProperties mp;vkGetPhysicalDeviceMemoryProperties(physical,&mp);for(uint32_t i=0;i<mp.memoryTypeCount;i++)if((bits&(1u<<i)) && (mp.memoryTypes[i].propertyFlags&want)==want)return i;return 0;}
bool setup(){
    if(pipeline)return true;
    VkDescriptorSetLayoutBinding b[2]{};b[0].binding=0;b[0].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;b[0].descriptorCount=1;b[0].stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;
    b[1].binding=1;b[1].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;b[1].descriptorCount=1;b[1].stageFlags=VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};dl.bindingCount=2;dl.pBindings=b;if(vkCreateDescriptorSetLayout(device,&dl,nullptr,&set_layout))return false;
    VkPushConstantRange pc{VK_SHADER_STAGE_COMPUTE_BIT,0,12};VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};pl.setLayoutCount=1;pl.pSetLayouts=&set_layout;pl.pushConstantRangeCount=1;pl.pPushConstantRanges=&pc;
    if(vkCreatePipelineLayout(device,&pl,nullptr,&layout))return false;
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};mi.codeSize=sizeof code;mi.pCode=code;VkShaderModule module{};if(vkCreateShaderModule(device,&mi,nullptr,&module))return false;
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};ci.stage.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;ci.stage.stage=VK_SHADER_STAGE_COMPUTE_BIT;ci.stage.module=module;ci.stage.pName="main";ci.layout=layout;
    VkResult r=vkCreateComputePipelines(device,VK_NULL_HANDLE,1,&ci,nullptr,&pipeline);vkDestroyShaderModule(device,module,nullptr);if(r)return false;
    VkDescriptorPoolSize ps[2]{{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,2},{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,2}};VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};dp.maxSets=2;dp.poolSizeCount=2;dp.pPoolSizes=ps;
    if(vkCreateDescriptorPool(device,&dp,nullptr,&pool))return false;
    VkDescriptorSetLayout ls[2]={set_layout,set_layout};VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};ai.descriptorPool=pool;ai.descriptorSetCount=2;ai.pSetLayouts=ls;if(vkAllocateDescriptorSets(device,&ai,sets))return false;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};si.magFilter=si.minFilter=VK_FILTER_NEAREST;si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;if(vkCreateSampler(device,&si,nullptr,&sampler))return false;
    return true;
}
bool target(uint32_t width,uint32_t height){
    if(image && w==width && h==height)return true;
    if(view)vkDestroyImageView(device,view,nullptr);if(image)vkDestroyImage(device,image,nullptr);if(memory)vkFreeMemory(device,memory,nullptr);view={};image={};memory={};
    VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};ic.imageType=VK_IMAGE_TYPE_2D;ic.format=VK_FORMAT_R8G8B8A8_UNORM;ic.extent={width,height,1};ic.mipLevels=ic.arrayLayers=1;ic.samples=VK_SAMPLE_COUNT_1_BIT;
    ic.tiling=VK_IMAGE_TILING_OPTIMAL;ic.usage=VK_IMAGE_USAGE_STORAGE_BIT|VK_IMAGE_USAGE_TRANSFER_SRC_BIT;if(vkCreateImage(device,&ic,nullptr,&image))return false;
    VkMemoryRequirements mr;vkGetImageMemoryRequirements(device,image,&mr);VkMemoryAllocateInfo ma{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};ma.allocationSize=mr.size;ma.memoryTypeIndex=memory_type(mr.memoryTypeBits,VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if(vkAllocateMemory(device,&ma,nullptr,&memory) || vkBindImageMemory(device,image,memory,0))return false;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=image;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=ic.format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};if(vkCreateImageView(device,&vi,nullptr,&view))return false;
    w=width;h=height;return true;
}
// Records the pass; on success the caller blits from rcas::image (TRANSFER_SRC_OPTIMAL) instead of the source.
bool record(VkCommandBuffer cmd,unsigned f,VkImage source,VkFormat format,uint32_t width,uint32_t height){
    if(!enabled() || (format!=VK_FORMAT_R8G8B8A8_UNORM && format!=VK_FORMAT_B8G8R8A8_UNORM))return false;
    if(!setup() || !target(width,height)){on=0;__android_log_print(ANDROID_LOG_WARN,"dm-vulkan","RCAS setup failed: sharpening off");return false;}
    if(source_views[f])vkDestroyImageView(device,source_views[f],nullptr);   // this flight's previous frame has retired (its fence was waited)
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};vi.image=source;vi.viewType=VK_IMAGE_VIEW_TYPE_2D;vi.format=format;vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    if(vkCreateImageView(device,&vi,nullptr,&source_views[f])){source_views[f]={};return false;}
    VkDescriptorImageInfo si{sampler,source_views[f],VK_IMAGE_LAYOUT_GENERAL},di{VK_NULL_HANDLE,view,VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr[2]{};for(auto &x:wr){x.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;x.dstSet=sets[f];x.descriptorCount=1;}
    wr[0].dstBinding=0;wr[0].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;wr[0].pImageInfo=&si;
    wr[1].dstBinding=1;wr[1].descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;wr[1].pImageInfo=&di;vkUpdateDescriptorSets(device,2,wr,0,nullptr);
    VkImageMemoryBarrier b[2]{};
    for(auto &x:b){x.sType=VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;x.srcQueueFamilyIndex=x.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;x.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};}
    b[0].image=source;b[0].oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;b[0].newLayout=VK_IMAGE_LAYOUT_GENERAL;b[0].srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;b[0].dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    b[1].image=image;b[1].oldLayout=VK_IMAGE_LAYOUT_UNDEFINED;b[1].newLayout=VK_IMAGE_LAYOUT_GENERAL;b[1].srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;b[1].dstAccessMask=VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,2,b);
    vkCmdBindPipeline(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);vkCmdBindDescriptorSets(cmd,VK_PIPELINE_BIND_POINT_COMPUTE,layout,0,1,&sets[f],0,nullptr);
    struct{int32_t w,h;float s;}push{int32_t(width),int32_t(height),sharpness};vkCmdPushConstants(cmd,layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof push,&push);
    vkCmdDispatch(cmd,(width+7)/8,(height+7)/8,1);
    b[0].oldLayout=VK_IMAGE_LAYOUT_GENERAL;b[0].newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;b[0].srcAccessMask=VK_ACCESS_SHADER_READ_BIT;b[0].dstAccessMask=0;   // back to the layout the engine tracks
    b[1].oldLayout=VK_IMAGE_LAYOUT_GENERAL;b[1].newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;b[1].srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;b[1].dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,2,b);
    return true;
}
}
// [ETERNAL route B 2.13] the layout the source rests in when it is not TRANSFER_SRC_OPTIMAL (dm_vk_present_image_rest, this thread only): the
// command buffer below moves it to TRANSFER_SRC and back, so the caller needs no submit of its own for the present (С4/1: 3 submits a frame)
static thread_local VkImageLayout present_src_rest=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
// [ETERNAL route B apres 3.12] DM_VK_NATIVE_APRESENT (dm/gfx/vkn/vkn_mtf.c owns the switch and the present thread; =0 / the translator: present()
// in one call, as before). A present in two phases. Phase A (dm_vk_present_submit_rest, the game thread) = present() up to and including the
// present's vkQueueSubmit (window checks, the flight's fence, acquire, RCAS + copy / blit): the present's GPU work is on the queue before the call
// returns, so it is ahead of every submit of the next frame (queue order, as NVN's present on the Switch). Its image, flight and CPU stamps wait in
// `apr` for phase B (dm_vk_present_finish, vkn_mtf's present thread): ADPF report (as the game thread), the pacing time, vkQueuePresentKHR, the
// presented time, the flight's turn - present_queue below, the very code the one-call present runs. vkn_mtf runs phase B before the next present
// starts and before the next frame's first submit (so the release of this image - QueueSignalReleaseImageANDROID, a queue operation of the loader's
// vkQueuePresentKHR - is ahead of the next frame's work too). OUT_OF_DATE / SURFACE_LOST of a phase B are handled at the start of the next present
// (the old handler: wait for the resize / a new window, a new swapchain; the frame of that phase B is not shown again - it was the last one already
// sent); other errors return from phase B (vkn_mtf: the present's failure path, the device-lost latch). A phase B not run yet when present()
// starts runs there first (counted), so an acquire never overtakes the previous present whoever calls.
namespace apr{
bool pending=false;uint32_t index=0;unsigned f=0;bool rebuild=false;int tid=0;uint64_t gis_in=0,gis_t[6]{};   // under present_mutex: the present phase A left
VkResult deferred=VK_SUCCESS;uint64_t deferred_gen=0;   // OUT_OF_DATE / SURFACE_LOST of a phase B: handled at the next present's start (under present_mutex)
std::atomic<uint64_t> split_n{0},finished_n{0},inline_n{0},deferred_n{0},failed_n{0};   // census (written under present_mutex, read by the census without it): phases A that left a present, phases B run, of them run by present() itself, deferred, failed
thread_local bool split=false,left=false;   // this call is a phase A (dm_vk_present_submit_rest) / it left a present for phase B
}
// vkQueuePresentKHR of swapchain image `index` (its copy / blit submitted on flight f) and what goes with it (moved unchanged from present()):
// the HarmonyOS desired time, ADPF report (tid != 0: as that thread - the game thread's when phase B runs on the present thread), the pacing
// time, the gpu-floor report, the presented time, the flight's turn (overlap) or the drain (no overlap). Returns vkQueuePresentKHR's result;
// *fail: a failed drain / fence wait after it (present() returned it at once, as before). Under present_mutex and render_mutex (present_qlock set).
VkResult present_queue(uint32_t index,unsigned f,uint64_t gis_in,uint64_t gis_t[6],int tid,VkResult *fail){
    *fail=VK_SUCCESS;VkResult r;const VkFence done=f?overlap_fence:fence;
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};pi.waitSemaphoreCount=1;pi.pWaitSemaphores=&finished[index];pi.swapchainCount=1;pi.pSwapchains=&swapchain;pi.pImageIndices=&index;
#ifdef __OHOS__
    // 期望上屏时刻（鸿蒙 SET_DESIRED_PRESENT_TIMESTAMP）：上屏节奏 = 上次期望时刻 + 一个出图档周期；早到的帧由合成器按时放出，翻译线程不等；
    // 落后时从当前时刻重新起拍。翻译完成时刻的抖动（±5 ms）不再让一帧在屏上停 3 或 5 个刷新。DM_PRESENT_TS=0 关。
    // Desired display time (HarmonyOS SET_DESIRED_PRESENT_TIMESTAMP): cadence = previous desired time + one present-tier period; an early frame is released on time by the compositor
    // without the translation thread waiting; when late, restart the cadence from now. Jitter in translation completion (±5 ms) no longer leaves a frame on screen for 3 or 5 refreshes.
    {static int on=-1;if(on<0){const char *e=getenv("DM_PRESENT_TS");on=!(e&&*e=='0');}static int64_t tgt;double per=dm_present_period();
     if(on&&per>0&&active){timespec ts;clock_gettime(CLOCK_MONOTONIC,&ts);int64_t now=int64_t(ts.tv_sec)*1000000000+ts.tv_nsec,p=int64_t(per*1e9),next=tgt?tgt+p:now;
      if(tgt&&now>tgt+p+2000000)dm_present_late.fetch_add(1,std::memory_order_relaxed);if(next<now)next=now;if(next>now+2*p)next=now+p;tgt=next;OH_NativeWindow_NativeWindowHandleOpt(active,SET_DESIRED_PRESENT_TIMESTAMP,next);}}
#endif
#ifdef DM_GAME_DOOM
    if(tid && dm_aperf_present_as)dm_aperf_present_as(active,frame_rate_vote,tid);else dm_aperf_present(active,frame_rate_vote);   // ADPF work report + display rate vote (perf_android.c); [apres 3.12] as the game thread when phase B runs on the present thread
#endif
    VkPresentTimeGOOGLE ptm{};VkPresentTimesInfoGOOGLE pti{VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};   // [ETERNAL nx2a] DM_FRAME_PACING: the desired time of this present (0: none)
    const bool timed=pace::on && (pace::forced || (rbp::on && dm_present_period()>0));   // [fps-limit 3.12] auto: route B under the gear's limit only
    if(timed){ptm.presentID=++pace::id;ptm.desiredPresentTime=pace::desired(swapchain,dm_present_period());pti.swapchainCount=1;pti.pTimes=&ptm;pti.pNext=pi.pNext;pi.pNext=&pti;}
    {int a=0;const char *w=dm_gpu_floor_report(&a);if(w)pc_note("gpu-floor",a,"%s; PNH-C01",w);}   // [pc]
    if(gis_in)gis_t[4]=gis::now();
    XTRACE_BEGIN("dm-queue-present");VkResult pr=vkQueuePresentKHR(queue,&pi);XTRACE_END();
    if(gis_in)gis_t[5]=gis::now();
    if(rbp::on&&(pr==VK_SUCCESS||pr==VK_SUBOPTIMAL_KHR))rbp::record(timed?ptm.presentID:0);   // [ETERNAL route B pace 26.11] (DM_VK_NATIVE=1 only)
    // 呈现失败时先排空，拆除路径要求队列空闲。
    // Drain a failed present before teardown, which requires an idle queue.
    if(overlap){flight^=1;if(pr!=VK_SUCCESS && pr!=VK_SUBOPTIMAL_KHR && (r=queue_idle())){*fail=r;return pr;}}
    else{if((r=fence_wait(done,10000000000ull))){*fail=r;return pr;}if((r=vkResetFences(device,1,&done))){*fail=r;return pr;}in_flight[0]=false;gis::harvest(0);if((r=queue_idle())){*fail=r;return pr;}}
    return pr;
}
// [apres 3.12] the present thread (vkn_mtf's "dm-present") inherits the game thread's pin at pthread_create (D16's lesson, KB PERF-D07: its
// present thread then sat on the translator's core): before its phases B it goes to the helpers' cores (helper_mask_impl: the mid class minus
// the pin, DM_HELPER_CPUS), else to every core but the pin; checked again every 2 s (HyperOS rewrites masks). DM_VK_NATIVE_APRESENT_CPUS=<hex>
// fixes the mask (0 = keep what it inherited). Under present_mutex (pin_mask is the game thread's, written under it too).
void apr_place(){
    static thread_local uint64_t next=0;static thread_local unsigned logged=0;const uint64_t now=mono_ns();if(now<next)return;next=now+2000000000ull;
    static const long cfg=[]{const char *e=getenv("DM_VK_NATIVE_APRESENT_CPUS");return e && *e?strtol(e,nullptr,16):-1L;}();if(cfg==0)return;
    unsigned m=cfg>0?unsigned(cfg):helper_mask_impl();
    if(!m){unsigned all=0;for(int c=0;c<32;c++){char path[96];snprintf(path,sizeof path,"/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq",c);if(access(path,F_OK)==0)all|=1u<<c;}m=all&~pin_mask;}
    if(!m)return;
    cpu_set_t want;CPU_ZERO(&want);for(int c=0;c<32;c++)if(m>>c&1)CPU_SET(c,&want);
    cpu_set_t cur;CPU_ZERO(&cur);if(!sched_getaffinity(0,sizeof cur,&cur) && CPU_EQUAL(&cur,&want))return;
    const int r=sched_setaffinity(0,sizeof want,&want);
    if(logged++<4)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","[apres] present thread tid=%d -> cpus %x (%s; the game thread's pin %x) result=%d",int(gettid()),m,cfg>0?"DM_VK_NATIVE_APRESENT_CPUS":"helpers' cores",pin_mask,r);
}
// Phase B of the present phase A left (nothing left: 0). The old handler's errors: OUT_OF_DATE / SURFACE_LOST deferred to the next present's start,
// SUBOPTIMAL as before (the swapchain made again at the next present when the surface changed), others returned. Under present_mutex and
// render_mutex (present_qlock set).
int present_finish_locked(){
    if(!apr::pending)return 0;
    apr::pending=false;++apr::finished_n;
    if(window_changed()){++lifecycle_skips;return queue_idle();}   // the window went away after phase A: not queued to the abandoned surface (as present(); the next present makes the new one; this frame is not shown)
    VkResult qfail;const VkResult pr=present_queue(apr::index,apr::f,apr::gis_in,apr::gis_t,apr::tid,&qfail);
    if(qfail){++apr::failed_n;return qfail;}
    if(pr==VK_ERROR_SURFACE_LOST_KHR||pr==VK_ERROR_OUT_OF_DATE_KHR){apr::deferred=pr;apr::deferred_gen=active_generation;++apr::deferred_n;return 0;}
    if(pr!=VK_SUCCESS&&pr!=VK_SUBOPTIMAL_KHR){++apr::failed_n;return pr;}
    if((apr::rebuild||pr==VK_SUBOPTIMAL_KHR)&&!window_changed()&&surface_properties_changed())swap_dirty=true;   // (as present())
    if(apr::gis_in)gis::phases(apr::gis_in,apr::gis_t,gis::now());   // [gidle 3.12] (phase [4] then holds the hand-off to the present thread too)
    return 0;
}
int present(void*,void*,VkImage source,VkFormat source_format,uint32_t width,uint32_t height,const int32_t crop[4],int32_t){
    // [gpu-floor] PNH-C01: the floor while frames run late (DM_GPU_FLOOR=auto|1|0), once a present, both paths (DM_VK_NATIVE=0: the translator's
    // present; =1: route B's dm_vk_present_image). [ETERNAL] before render_mutex, not at vkQueuePresentKHR as in the other ports: the queue hint
    // (Qualcomm's driver) takes the queue lock itself through dm_present_queue_lock = render_mutex, which this function holds from here on
    // (5.5f.2: but for its waits - queue_idle, fence_wait, the acquire, the window).
    const uint64_t gis_in=gis::on.load(std::memory_order_relaxed)?gis::now():0;uint64_t gis_t[6]{};   // [gidle 3.12] the present's CPU phases (DM_VK_NATIVE_GPUIDLE=1)
    if(device)dm_gpu_floor_present(physical,device,queue);
    std::lock_guard<std::mutex> present_lock(present_mutex);
    std::unique_lock<std::mutex> render_lock(render_mutex);
    if(gis_in)gis_t[0]=gis::now();
    struct qscope{explicit qscope(std::unique_lock<std::mutex> *l){present_qlock=l;}~qscope(){present_qlock=nullptr;}} qs(&render_lock);
    pin_update();
    if(apr::pending){++apr::inline_n;if(const int pr=present_finish_locked())return pr;}   // [apres 3.12] the previous present's phase B first (never an acquire before it)
    if(apr::deferred){const VkResult d=apr::deferred;apr::deferred=VK_SUCCESS;   // [apres 3.12] the previous phase B's OUT_OF_DATE / SURFACE_LOST: the old handler, now
        if(d==VK_ERROR_SURFACE_LOST_KHR){destroy_swap();wait_window_change(apr::deferred_gen);}else{swap_dirty=true;wait_resize();}}
    VkFormatProperties sp;vkGetPhysicalDeviceFormatProperties(physical,source_format,&sp);if(!(sp.optimalTilingFeatures&VK_FORMAT_FEATURE_BLIT_SRC_BIT))return VK_ERROR_FORMAT_NOT_SUPPORTED;
    int x=0,y=0,w=int(width),h=int(height);if(crop&&crop[2]>0&&crop[3]>0){x=std::clamp(crop[0],0,w);y=std::clamp(crop[1],0,h);w=std::min(crop[2],int(width)-x);h=std::min(crop[3],int(height)-y);}if(w<=0||h<=0)return VK_ERROR_INITIALIZATION_FAILED;
    for(;;){
    // [from DOOM 2016 port] The buffer keeps the window's aspect ratio: a 16:9 buffer on a 20:9 screen was stretched sideways by the
    // compositor (round HUD prompts looked squashed). It keeps the game's height, so the blit below adds side bars.
    // DM_PRESENT_STRETCH=1 restores the old fill-the-screen stretch.
    int bw=w,bh=h;{static int stretch=-1;if(stretch<0){const char*e=getenv("DM_PRESENT_STRETCH");stretch=e&&*e=='1';}
        const bool live=window_live();   // [ETERNAL] never query a window whose surface was destroyed
        int ww=live?ANativeWindow_getWidth(active):0,wh=live?ANativeWindow_getHeight(active):0;
        if(!stretch&&ww>0&&wh>0){if(int64_t(ww)*h>int64_t(wh)*w)bw=int((int64_t(h)*ww/wh+1)&~1);else bh=int((int64_t(w)*wh/ww+1)&~1);}}
    if(present_native && surface && (native_w!=bw || native_h!=bh) && window_live()){   // the next swapchain takes this size (currentExtent follows the buffer geometry); [ETERNAL] never on a destroyed window
        int g=ANativeWindow_setBuffersGeometry(active,bw,bh,0);native_w=bw;native_h=bh;swap_dirty=true;
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Present at the game's output size %dx%d in a %dx%d buffer result=%d (marker gfx-present-native)",w,h,bw,bh,g);}
    // 后台等待释放UI锁；保留同一源帧，恢复并真正呈现后才返回成功。
    // Suspend without the UI lock; keep this source frame until it is presented.
    VkResult r;
    if((r=retire_destroyed()))return r;   // [ETERNAL] the window is gone: release the old swapchain now, not when a new one comes
    wait_window();
    if(!surface||window_changed()){
        if((r=queue_idle()))return r;
        r=VkResult(create_surface());
        if(r==VK_NOT_READY)continue;
        if(r==VK_ERROR_SURFACE_LOST_KHR){uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}
        if(r)return r;swap_dirty=true;
    }
    if(swap_dirty){
        if((r=queue_idle()))return r;
        r=VkResult(create_swap());
        if(r==VK_NOT_READY||r==VK_ERROR_OUT_OF_DATE_KHR){wait_resize();continue;}
        if(r==VK_ERROR_SURFACE_LOST_KHR){uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}
        if(r)return r;swap_dirty=false;
    }
    VkFormatProperties dp;vkGetPhysicalDeviceFormatProperties(physical,swap_format,&dp);if(!(dp.optimalTilingFeatures&VK_FORMAT_FEATURE_BLIT_DST_BIT))return VK_ERROR_FORMAT_NOT_SUPPORTED;
    // 有限获取超时让渲染线程重新检查Surface代数，UI从不等待驱动。
    // A bounded acquire lets rendering observe lifecycle changes; UI never waits on the driver.
    unsigned f=overlap?flight:0;VkCommandPool pool=f?overlap_pool:command_pool;VkCommandBuffer cmd=f?overlap_command:command;VkSemaphore acq=f?overlap_acquired:acquired;VkFence done=f?overlap_fence:fence;
    if(in_flight[f]){XTRACE_BEGIN("dm-present-fence");r=fence_wait(done,10000000000ull);XTRACE_END();if(r)return r;if((r=vkResetFences(device,1,&done)))return r;in_flight[f]=false;gis::harvest(f);   // [gidle 3.12]
        if(present_stamped[f]){uint64_t t[2]{};if(vkGetQueryPoolResults(device,present_queries,f*2,2,sizeof t,t,8,VK_QUERY_RESULT_64_BIT)==VK_SUCCESS && t[1]>=t[0]){present_gpu_ns+=double(t[1]-t[0])*present_tick_ns;
            if(++present_timed==300){__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN PERF present_gpu_us=%.0f extent=%ux%u (marker gfx-present-timing)",present_gpu_ns/present_timed/1e3,extent.width,extent.height);present_gpu_ns=0;present_timed=0;}}present_stamped[f]=false;}}
    if(window_changed()){++lifecycle_skips;continue;}   // [ETERNAL] destroyed / replaced since the checks above: no acquire on the old swapchain
    if(gis_in)gis_t[1]=gis::now();
    uint32_t index=0;XTRACE_BEGIN("dm-acquire");r=qunlocked([&]{return vkAcquireNextImageKHR(device,swapchain,50000000ull,acq,VK_NULL_HANDLE,&index);});XTRACE_END();   // [5.5f.2] (no queue call)
    if(r==VK_TIMEOUT||r==VK_NOT_READY)continue;
    if(r==VK_ERROR_OUT_OF_DATE_KHR){swap_dirty=true;wait_resize();continue;}
    if(r==VK_ERROR_SURFACE_LOST_KHR){if((r=queue_idle()))return r;uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}
    if(gis_in)gis_t[2]=gis::now();
    bool rebuild=r==VK_SUBOPTIMAL_KHR;if(r!=VK_SUCCESS&&!rebuild)return r;
    r=vkResetCommandPool(device,pool,0);if(r)return r;VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};bi.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;if((r=vkBeginCommandBuffer(cmd,&bi)))return r;
    gis::top(cmd,f);   // [gidle 3.12] (first: the command processor's arrival)
    bool stamp=present_timing && overlap;if(stamp && !present_queries){VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};q.queryType=VK_QUERY_TYPE_TIMESTAMP;q.queryCount=4;if(vkCreateQueryPool(device,&q,nullptr,&present_queries))stamp=false;
        VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);present_tick_ns=pp.limits.timestampPeriod;}
    if(stamp){vkCmdResetQueryPool(cmd,present_queries,f*2,2);vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,present_queries,f*2);}
    const VkImageLayout src_rest=present_src_rest;   // [2.13] the source from its resting layout (everything before on the queue wrote it)
    if(src_rest!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL){VkImageMemoryBarrier sb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};sb.srcQueueFamilyIndex=sb.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;sb.image=source;
        sb.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};sb.oldLayout=src_rest;sb.newLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;sb.srcAccessMask=VK_ACCESS_MEMORY_WRITE_BIT;sb.dstAccessMask=VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,0,0,nullptr,0,nullptr,1,&sb);}
    // [1.5] the plan: the content rectangle (as before), clear or not, copy or blit, the old layout (UNDEFINED, or PRESENT_SRC_KHR to keep the bars)
    const bool direct=pp_direct && pp_on();   // (a copy only without the RCAS stage: its output is what would be copied)
    vkn_pp_out pl;{const vkn_pp_in pin{w,h,extent.width,extent.height,uint32_t(direct && !rcas::enabled()?source_format:VK_FORMAT_UNDEFINED),uint32_t(swap_format),direct?1:0};vkn_pp_plan(&pin,&pp,index,&pl);}
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};barrier.srcQueueFamilyIndex=barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;barrier.image=images[index];barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};barrier.oldLayout=pl.from==VKN_PP_FROM_PRESENT?VK_IMAGE_LAYOUT_PRESENT_SRC_KHR:VK_IMAGE_LAYOUT_UNDEFINED;barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    // 换布局须在获取信号量的等待阶段（下面提交的 TRANSFER）之后：源阶段写 TOP_OF_PIPE 时，换布局不等信号量，可能在呈现引擎
    // 读完这张图之前就发生（验证层同步检查：SYNC-HAZARD-WRITE-AFTER-READ）。
    // The layout transition must come after the acquire semaphore's wait stage (TRANSFER, in the submit below). With
    // TOP_OF_PIPE as the source stage it does not wait for the semaphore and can happen before the presentation engine has
    // finished reading the image (synchronization validation: SYNC-HAZARD-WRITE-AFTER-READ).
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    const int dw=pl.dw,dh=pl.dh,dx=pl.dx,dy=pl.dy;   // (vkn_pp_plan: the same arithmetic as before)
    if(pl.clear){   // letterbox bars only where the blit leaves part of the image; [1.5] direct: only when this image does not hold them yet
        VkClearColorValue black{};vkCmdClearColorImage(cmd,images[index],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&black,1,&barrier.subresourceRange);
        barrier.oldLayout=barrier.newLayout;barrier.srcAccessMask=barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);}
    VkImageBlit blit{};blit.srcSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};blit.dstSubresource=blit.srcSubresource;blit.srcOffsets[0]={x,y,0};blit.srcOffsets[1]={x+w,y+h,1};blit.dstOffsets[0]={dx,dy,0};blit.dstOffsets[1]={dx+dw,dy+dh,1};
    // 最近邻不要求额外线性过滤能力。鸿蒙：游戏出图比屏幕小、要放大，格式支持时用线性，不然像素发硬、斜边锯齿。
    // Nearest needs no extra linear-filter support. HarmonyOS: the game image is smaller than the screen and gets upscaled; use linear when the format supports it, otherwise pixels look blocky and diagonals jagged.
    VkFilter filter=VK_FILTER_NEAREST;
#ifdef __OHOS__
    if(sp.optimalTilingFeatures&VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT)filter=VK_FILTER_LINEAR;
#endif
    const bool sharpened=rcas::record(cmd,f,source,source_format,width,height);
    if(pl.copy && !sharpened){VkImageCopy cp{};cp.srcSubresource=blit.srcSubresource;cp.dstSubresource=blit.dstSubresource;cp.srcOffset={x,y,0};cp.dstOffset={dx,dy,0};cp.extent={uint32_t(w),uint32_t(h),1};   // [1.5] 1:1, same format: the same texels
        vkCmdCopyImage(cmd,sharpened?rcas::image:source,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,images[index],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&cp);}
    else vkCmdBlitImage(cmd,sharpened?rcas::image:source,VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,images[index],VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&blit,filter);
    // 同队列后续写入必须等源图读取完成；即使下一次图像布局未改变也建立 WAR 执行依赖。
    // Order subsequent same-queue writes after the source read, including reuse without a layout change.
    VkMemoryBarrier source_read{VK_STRUCTURE_TYPE_MEMORY_BARRIER};source_read.srcAccessMask=VK_ACCESS_TRANSFER_READ_BIT;source_read.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,1,&source_read,0,nullptr,0,nullptr);
    barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;barrier.newLayout=VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;barrier.dstAccessMask=0;vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    if(src_rest!=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL){VkImageMemoryBarrier sb{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};sb.srcQueueFamilyIndex=sb.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;sb.image=source;   // [2.13] back to rest
        sb.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};sb.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;sb.newLayout=src_rest;sb.srcAccessMask=0;sb.dstAccessMask=VK_ACCESS_MEMORY_READ_BIT|VK_ACCESS_MEMORY_WRITE_BIT;
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT|VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,0,0,nullptr,0,nullptr,1,&sb);}
    if(stamp){vkCmdWriteTimestamp(cmd,VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,present_queries,f*2+1);present_stamped[f]=true;}
    gis::bottom(cmd,f);   // [gidle 3.12]
    if((r=vkEndCommandBuffer(cmd)))return r;VkPipelineStageFlags stage=VK_PIPELINE_STAGE_TRANSFER_BIT;VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};submit.waitSemaphoreCount=1;submit.pWaitSemaphores=&acq;submit.pWaitDstStageMask=&stage;submit.commandBufferCount=1;submit.pCommandBuffers=&cmd;submit.signalSemaphoreCount=1;submit.pSignalSemaphores=&finished[index];
    const uint64_t gis_ts=gis::now();   // [gidle 3.12] (the CPU time of the submit)
    if((r=vkQueueSubmit(queue,1,&submit,done))){gis::failed(f);vkn_pp_forget(&pp);return r;}in_flight[f]=true;gis::sent(f,gis_ts);if(gis_in)gis_t[3]=gis::now();
    vkn_pp_done(&pp,index,&pl,direct?1:0);   // [1.5] the image goes to PRESENT_SRC_KHR with its bars (whatever the present below returns)
    if(direct && pp.presents>=pp_logged+600){pp_logged=pp.presents;   // [1.5] census, every 600 route B presents
        __android_log_print(ANDROID_LOG_INFO,"dm","[dm] [vkn] present [1.5]: game image %dx%d (format %d) -> buffer %ux%u (format %d) at %d,%d %dx%d, scale %.3f%s; window %dx%d (the display scales the buffer); "
            "since start: presents %llu, copies %llu, blits %llu, bar clears %llu, skipped %llu, refreshes %llu (DM_VK_NATIVE_PRESENT_DIRECT=1)",
            w,h,int(source_format),extent.width,extent.height,int(swap_format),dx,dy,dw,dh,double(dw)/w,dw==w&&dh==h?" (1:1, no stretch on the GPU)":"",
            active?ANativeWindow_getWidth(active):0,active?ANativeWindow_getHeight(active):0,(unsigned long long)pp.presents,(unsigned long long)pp.copies,(unsigned long long)pp.blits,
            (unsigned long long)pp.clears,(unsigned long long)pp.clears_skipped,(unsigned long long)pp.refreshes);}
    // [ETERNAL] the window went away while this frame was recorded: do not queue it to the abandoned surface. Draining the queue
    // completes the blit and its semaphore signal, so the swapchain (with this image still acquired) and its semaphores can be
    // destroyed at the top of the loop, which then waits for a new surface and presents this same source frame there.
    if(window_changed()){++lifecycle_skips;if((r=queue_idle()))return r;continue;}
    if(apr::split){   // [apres 3.12] phase A ends here: the present's work is on the queue; vkQueuePresentKHR and the rest wait for phase B
        apr::pending=true;apr::index=index;apr::f=f;apr::rebuild=rebuild;apr::tid=int(gettid());apr::gis_in=gis_in;memcpy(apr::gis_t,gis_t,sizeof gis_t);apr::left=true;++apr::split_n;return 0;}
    VkResult qfail;const VkResult pr=present_queue(index,f,gis_in,gis_t,0,&qfail);if(qfail)return qfail;   // [apres 3.12] (the code that stood here, moved unchanged)
    if(pr==VK_ERROR_SURFACE_LOST_KHR){uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}
    if(pr==VK_ERROR_OUT_OF_DATE_KHR){swap_dirty=true;wait_resize();continue;}
    if(pr!=VK_SUCCESS&&pr!=VK_SUBOPTIMAL_KHR)return pr;
    // 已成功呈现的帧不因尺寸瞬变报错；下帧再重建或等待可用尺寸。
    // Defer suboptimal recreation to the next frame, which can wait for a usable extent.
    if((rebuild||pr==VK_SUBOPTIMAL_KHR)&&!window_changed()&&surface_properties_changed())swap_dirty=true;   // [ETERNAL] no capability query on a destroyed surface
    if(gis_in)gis::phases(gis_in,gis_t,gis::now());   // [gidle 3.12]
    return 0;
    }
}
}
// [ETERNAL zcfix] instance-level entry points for the engine (it links only the loader stub's device-level names): vkGetPhysicalDevice*2 queries
extern "C" PFN_vkVoidFunction dm_vk_instance_proc(const char *name){return instance?vkGetInstanceProcAddr(instance,name):nullptr;}
// [ETERNAL route B] the doors of the shared native core (dm/gfx/vkn/vkn_core.c, weak there; as DOS2's front end has them): the device of this
// front end (1 = it exists; made before dm_main) and the queue lock around the core's own submits (its one-shot command buffers: the pool
// self-test of package 1.3 at boot). The lock is render_mutex, the present's; the translator's submits (xbg_game.cpp) do not take it, so
// at DM_VK_NATIVE=2 route B submits only before the game runs. Nothing calls these at DM_VK_NATIVE=0.
extern "C" const char *dm_vk_shader_directory(void){return shader_path.empty()?nullptr:shader_path.c_str();}   // [ETERNAL route B 1.5] the packs' directory (host/hle_etr_vkn_create.c)
// [ETERNAL route B 2.1] the presenter for DM_VK_NATIVE=1 (dm/gfx/vkn/vkn_mtf.c): the translator's callback, same contract (source in TRANSFER_SRC_OPTIMAL,
// its work on the queue; synchronous; takes the queue lock itself)
extern "C" int dm_vk_present_image(VkImage image,VkFormat format,uint32_t width,uint32_t height,const int32_t crop[4],int32_t interval){rbp::on=true;pp_direct=true;const int r=present(nullptr,nullptr,image,format,width,height,crop,interval);pp_direct=false;return r;}
// [ETERNAL route B 2.13] the same with the source resting in `rest` (DM_VK_NATIVE_PRESENT_REST, dm/gfx/vkn/vkn_mtf.c): the present's command buffer moves it
// to TRANSFER_SRC and back, its first barrier waits for everything submitted before (ALL_COMMANDS)
extern "C" int dm_vk_present_image_rest(VkImage image,VkFormat format,uint32_t width,uint32_t height,VkImageLayout rest,const int32_t crop[4],int32_t interval){
    rbp::on=true;present_src_rest=rest;pp_direct=true;const int r=present(nullptr,nullptr,image,format,width,height,crop,interval);pp_direct=false;present_src_rest=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;return r;}
// [ETERNAL route B apres 3.12] DM_VK_NATIVE_APRESENT (dm/gfx/vkn/vkn_mtf.c): phase A of the present above (see namespace apr): up to and including the
// present's vkQueueSubmit on this thread. *pending = 1: a present is left for dm_vk_present_finish (vkQueuePresentKHR ...); 0: nothing left (an error,
// a frame not shown). The result as dm_vk_present_image_rest's.
extern "C" int dm_vk_present_submit_rest(VkImage image,VkFormat format,uint32_t width,uint32_t height,VkImageLayout rest,const int32_t crop[4],int32_t interval,int *pending){
    rbp::on=true;present_src_rest=rest;pp_direct=true;apr::split=true;apr::left=false;const int r=present(nullptr,nullptr,image,format,width,height,crop,interval);
    apr::split=false;pp_direct=false;present_src_rest=VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;if(pending)*pending=apr::left?1:0;apr::left=false;return r;}
// [apres 3.12] phase B of the present phase A left (any thread; vkn_mtf's present thread): 0 = done or nothing left, else the VkResult the one-call
// present would have returned (OUT_OF_DATE / SURFACE_LOST: handled at the next present's start, 0 here)
extern "C" int dm_vk_present_finish(void){
    std::lock_guard<std::mutex> present_lock(present_mutex);std::unique_lock<std::mutex> render_lock(render_mutex);
    struct qscope{explicit qscope(std::unique_lock<std::mutex> *l){present_qlock=l;}~qscope(){present_qlock=nullptr;}} qs(&render_lock);
    if(apr::pending && apr::tid!=int(gettid()))apr_place();   // [apres 3.12] off the game thread's pinned core
    return present_finish_locked();}
// [apres 3.12] the presenter's side of the census since start: phases A that left a present, phases B run (of them by present() itself, before an
// acquire: the present thread had not come to it), OUT_OF_DATE / SURFACE_LOST deferred to the next present, failed
extern "C" void dm_vk_present_split_counts(uint64_t c[5]){c[0]=apr::split_n.load();c[1]=apr::finished_n.load();c[2]=apr::inline_n.load();c[3]=apr::deferred_n.load();c[4]=apr::failed_n.load();}   // (no lock: present() may hold present_mutex for a whole stay in the background)
// [ETERNAL route B gidle 3.12] DM_VK_NATIVE_GPUIDLE (host/hle_etr_vkn_tline.c): the presents' GPU stamps on / off, and the finished ones not
// taken yet, oldest first, 5 words each: the present's number (1-based), its vkQueueSubmit (CPU ns, CLOCK_MONOTONIC), the command processor
// reached it, everything before it finished, it finished (GPU ns: ticks x timestampPeriod, the queue clock of vkn_mtf's stamps). Any thread.
extern "C" void dm_vk_present_gidle(int on){gis::on.store(on?1:0,std::memory_order_relaxed);}
// [ETERNAL route B gidle 3.12] the presents' CPU phases since the last call (ms a present, see gis::phases), then a new window; returns the presents counted
extern "C" int dm_vk_present_gidle_cpu(double ms[7]){std::lock_guard<std::mutex> l(gis::mu);const uint64_t n=gis::phn;
    for(int i=0;i<7;i++){ms[i]=n?double(gis::ph[i])/double(n)/1e6:0.0;gis::ph[i]=0;}gis::phn=0;return int(n);}
// [ETERNAL route B gidle 3.12] CLOCK_MONOTONIC ns minus GPU ns (the stamps' clock: ticks x timestampPeriod) from one vkGetCalibratedTimestampsKHR
// (DEVICE + CLOCK_MONOTONIC), *dev_ns its max deviation; 1 = measured, 0 = no calibrated timestamps (DM_VK_NATIVE_GPUIDLE=0 / not listed / failed).
extern "C" int dm_vk_gpu_clock_offset(int64_t *cpu_minus_gpu_ns,uint64_t *dev_ns){
    if(!gis::calib||!device)return 0;
    if(!gis::calib_fn){gis::calib_fn=(PFN_vkGetCalibratedTimestampsKHR)vkGetDeviceProcAddr(device,"vkGetCalibratedTimestampsKHR");if(!gis::calib_fn){gis::calib=0;return 0;}}
    VkCalibratedTimestampInfoKHR ti[2]{};ti[0].sType=ti[1].sType=VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;ti[0].timeDomain=VK_TIME_DOMAIN_DEVICE_KHR;ti[1].timeDomain=VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    uint64_t t[2]{},dev=0;if(gis::calib_fn(device,2,ti,t,&dev)!=VK_SUCCESS){return 0;}
    if(!gis::tick_ns||gis::tick_ns==1){VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);if(pp.limits.timestampPeriod>0)gis::tick_ns=pp.limits.timestampPeriod;}
    *cpu_minus_gpu_ns=int64_t(t[1])-int64_t(double(t[0])*gis::tick_ns);if(dev_ns)*dev_ns=dev;return 1;}
extern "C" int dm_vk_present_gidle_take(uint64_t *out,int cap){std::lock_guard<std::mutex> l(gis::mu);int n=0;
    while(gis::taken<gis::pushed && n<cap){memcpy(out+5*n,gis::ring[gis::taken%gis::R],5*sizeof(uint64_t));gis::taken++;n++;}return n;}
// [ETERNAL route B pace 26.11] the presented times (s) of route B's presents n and n-1 (1-based): 2 = both from the display (actualPresentTime),
// 1 = both CPU times at vkQueuePresentKHR's return, 0 = not (yet) known. count: presents recorded so far; disp: of them with a display time.
extern "C" int dm_vk_presented_pair(uint64_t n,double *a,double *b){std::lock_guard<std::mutex> l(rbp::mu);*a=*b=0;if(n<2||n>rbp::count||rbp::count-n>=rbp::R-1)return 0;
    const rbp::ent &x=rbp::ring[n%rbp::R],&y=rbp::ring[(n-1)%rbp::R];if(x.n!=n||y.n!=n-1)return 0;if(x.disp>0&&y.disp>0){*a=x.disp;*b=y.disp;return 2;}*a=x.cpu;*b=y.cpu;return 1;}
// [ETERNAL fps-limit 3.12] the display's refresh period as the presenter last read it (VK_GOOGLE_display_timing, ns; 0 = not known): the limit's pacer
// (host/hle_etr_vkn_pace.c) takes its rate from it when it agrees with the window's display
extern "C" uint64_t dm_present_refresh_ns(void){return pace::refresh_pub.load(std::memory_order_relaxed);}
extern "C" void dm_vk_presented_counts(uint64_t *count,uint64_t *disp){std::lock_guard<std::mutex> l(rbp::mu);*count=rbp::count;*disp=rbp::disp_n;}
extern "C" int dm_vk_handles(VkInstance *i,VkPhysicalDevice *p,VkDevice *d,VkQueue *q,uint32_t *f){if(!device)return 0;*i=instance;*p=physical;*d=device;*q=queue;*f=family;return 1;}
extern "C" void dm_present_queue_lock(void){render_mutex.lock();}
extern "C" void dm_present_queue_unlock(void){render_mutex.unlock();}
// [ETERNAL][cpu-pin] Called by hle_nvn.c (weak-linked there): x_thread once at its start (registers the translator), x_submit at every submit (the re-pin).
extern "C" void dm_pin_translator_start(void){
    std::call_once(pin_cfg_once,[]{
        if(const char *e=getenv("DM_PIN_KICK");e && *e)pin_kick_mode=std::clamp(atoi(e),0,2);
        if(const char *e=getenv("DM_PIN_TRACE");e && *e)pin_trace_cfg=atoi(e)!=0;
        if(const char *e=getenv("DM_PIN_UCLAMP");e && *e)pin_uclamp_cfg=std::clamp(atoi(e),0,1024);
        if(const char *e=getenv("DM_PIN_KICK_MS");e && *e)pin_kick_min_ns=uint64_t(std::clamp(atoi(e),0,60000))*1000000ull;
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin cpu-pin switches: DM_PIN_KICK=%d (1 = re-pin at submit entry when off the mask, 2 = also when the mask differs, 0 = off) DM_PIN_KICK_MS=%llu DM_PIN_TRACE=%d DM_PIN_UCLAMP=%d",pin_kick_mode,(unsigned long long)(pin_kick_min_ns/1000000),pin_trace_cfg,pin_uclamp_cfg);});
    const int tid=int(gettid());int zero=0;if(!pin_xtid.compare_exchange_strong(zero,tid))return;
    pin_uclamp_once();
    if(pin_trace_cfg)std::thread(pin_trace_thread,tid).detach();
}
// Only the registered translator thread is ever pinned here: with DM_NVN_SYNC=1 x_submit runs on whichever game thread submits, and pin_kick()'s
// sched_setaffinity(0) / the unsynchronised kick_* counters must not touch any other thread.
extern "C" void dm_pin_kick(void){int x=pin_xtid.load(std::memory_order_acquire);if(!x){dm_pin_translator_start();x=pin_xtid.load(std::memory_order_acquire);}if(x==int(gettid()))pin_kick();}
extern "C" int dm_pin_translator_tid(void){return pin_xtid.load(std::memory_order_relaxed);}   // 0 until the first submit / present; perf_android.c's ADPF session reads it
// [ETERNAL record-thread] dm-record (xbg_game.cpp vkrec, DM_GFX_RECORD_THREAD=1) is a big-core thread next to the translator: it reads the translator's pin mask to stay off that core,
// and registers its tid so the ADPF session (perf_android.c hint_threads_scan) always holds it besides the busiest threads.
extern "C" unsigned dm_pin_mask(void){return pin_mask;}
extern "C" unsigned dm_helper_mask(void){return helper_mask_impl();}   // [ETERNAL][adpf] xbg_game.cpp helper_place
static std::atomic<int> record_tid{0};
extern "C" void dm_record_thread_register(int tid){record_tid.store(tid,std::memory_order_relaxed);}
extern "C" int dm_record_tid(void){return record_tid.load(std::memory_order_relaxed);}
// [ETERNAL nrec6] S7.2: a game thread that records nrec secondaries (xbg_game.cpp nrec::tl, once per thread). DM_PIN_REC=1: it is placed on the non-little cores
// minus the translator's pin (X4 / A720s: these threads now do the draw encoding nvn-translate did); DM_PIN_REC_MASK=<hex>: that mask. Default: nothing changes
// (the ADPF session already takes the busiest threads, which these become). Logged once per thread.
extern "C" void dm_nrec_thread_place(void){
    static const int on=[]{const char *e=getenv("DM_PIN_REC");return e && atoi(e)>0?1:0;}();static const unsigned forced=[]{const char *e=getenv("DM_PIN_REC_MASK");unsigned v=0;if(e && *e && sscanf(e,"%x",&v)==1)return v;return 0u;}();
    if(!on && !forced)return;pin_classes();unsigned m=forced?forced:((pin_top_mask|pin_mid_mask)&~pin_mask);if(!m)m=pin_top_mask|pin_mid_mask;if(!m)return;
    cpu_set_t set;CPU_ZERO(&set);for(int c=0;c<32;c++)if(m>>c&1)CPU_SET(c,&set);const int r=sched_setaffinity(0,sizeof set,&set);
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin nrec recording thread %d -> mask %x (%s)%s",int(gettid()),m,forced?"DM_PIN_REC_MASK":"non-little minus the translator",r?" FAILED":"");}
extern "C" void dm_android_vk_set_window(ANativeWindow *window){if(window)ANativeWindow_acquire(window);{std::lock_guard<std::mutex> l(window_mutex);if(desired)ANativeWindow_release(desired);desired=window;++generation;}window_cv.notify_all();}
extern "C" int dm_android_vk_has_window(){return has_window(nullptr);}
extern "C" int dm_android_vk_initialize(const char *path,char *error,size_t bytes){
    if(path){std::string dir=path;size_t cut=dir.find_last_of('/');if(FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-present-native").c_str(),"rb")){present_native=fgetc(m)!='0';fclose(m);}
        if(FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-present-timing").c_str(),"rb")){present_timing=true;fclose(m);}}
    if(const char *e=getenv("DM_PRESENT_TIMING");e && *e && atoi(e)>0)present_timing=true;   // [1.5 27.11] the same as the marker (a diagnostic, off by default)
    std::lock_guard<std::mutex> render_lock(render_mutex);
    auto fail=[&](const char *what,VkResult r)->int{if(error&&bytes)snprintf(error,bytes,"%s: VkResult %d",what,int(r));if(!ready)cleanup_initialization();return int(r?r:VK_ERROR_INITIALIZATION_FAILED);};
    if(ready||!path||!*path)return fail("Initialization requires an external shader directory and an uninitialized renderer",VK_ERROR_INITIALIZATION_FAILED);
    // 每次初始化从缺省的 120 Hz 重新读标记。 | Each initialization starts again from the 120 Hz default before the marker.
    frame_rate_vote=120;
    {std::string dir=path;size_t cut=dir.find_last_of('/');if(FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-frame-rate").c_str(),"rb")){float v=0;frame_rate_vote=fscanf(m,"%f",&v)==1 && v>=0 && v<=240?v:0;fclose(m);}}

    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};ai.pApplicationName="dm-android";ai.apiVersion=VK_API_VERSION_1_1;
#ifdef DM_GAME_ETERNAL
    ai.apiVersion=VK_API_VERSION_1_2;   // [ETERNAL] descriptor indexing as core 1.2 where the device lacks the EXT name (LDPlayer)
#endif

    const char *ext[]={VK_KHR_SURFACE_EXTENSION_NAME,VK_KHR_ANDROID_SURFACE_EXTENSION_NAME,VK_EXT_DEBUG_UTILS_EXTENSION_NAME};VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};ic.pApplicationInfo=&ai;ic.enabledExtensionCount=2;ic.ppEnabledExtensionNames=ext;
    // DM_VK_VALIDATION=1 (diagnostics): the Khronos validation layer packaged in the APK (tools/build_apk.ps1 -Validation; a
    // debuggable app's own layers), with synchronization validation and best practices; messages go to logcat "dm-vvl", each
    // message id at most 20 times. =2: core validation only (faster).
    const char *vvl_env=getenv("DM_VK_VALIDATION");int vvl=vvl_env?atoi(vvl_env):0;const char *layer="VK_LAYER_KHRONOS_validation";
    VkValidationFeatureEnableEXT vf_on[]={VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT,VK_VALIDATION_FEATURE_ENABLE_BEST_PRACTICES_EXT};
    VkValidationFeaturesEXT vf{VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT};vf.enabledValidationFeatureCount=2;vf.pEnabledValidationFeatures=vf_on;
    if(vvl){auto enum_layers=(PFN_vkEnumerateInstanceLayerProperties)vkGetInstanceProcAddr(nullptr,"vkEnumerateInstanceLayerProperties");
        uint32_t ln=0;bool have=false;if(enum_layers){enum_layers(&ln,nullptr);std::vector<VkLayerProperties> lp(ln);enum_layers(&ln,lp.data());for(auto &l:lp)if(!strcmp(l.layerName,layer))have=true;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vvl","validation layer %s (%u layers)",have?"found":"NOT FOUND",ln);
        if(have){ic.enabledLayerCount=1;ic.ppEnabledLayerNames=&layer;ic.enabledExtensionCount=3;if(vvl==1)ic.pNext=&vf;}else vvl=0;}
    VkResult r=vkCreateInstance(&ic,nullptr,&instance);if(r)return fail("vkCreateInstance",r);
    if(vvl){static std::mutex vm;static std::unordered_map<int32_t,unsigned> seen;
        VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
        mi.messageSeverity=VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT;
        mi.messageType=VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT|VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        mi.pfnUserCallback=[](VkDebugUtilsMessageSeverityFlagBitsEXT sev,VkDebugUtilsMessageTypeFlagsEXT,const VkDebugUtilsMessengerCallbackDataEXT *d,void*)->VkBool32{
            unsigned c;{std::lock_guard<std::mutex> g(vm);c=++seen[d->messageIdNumber];}
            if(c<=20 || (c&(c-1))==0)__android_log_print(sev>=VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT?ANDROID_LOG_ERROR:ANDROID_LOG_WARN,"dm-vvl","#%u %s %s",c,d->pMessageIdName?d->pMessageIdName:"?",d->pMessage?d->pMessage:"");
            return VK_FALSE;};
        auto mk=(PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance,"vkCreateDebugUtilsMessengerEXT");VkDebugUtilsMessengerEXT m;
        if(mk)mk(instance,&mi,nullptr,&m);}
    uint32_t n=0;vkEnumeratePhysicalDevices(instance,&n,nullptr);std::vector<VkPhysicalDevice> devices(n);vkEnumeratePhysicalDevices(instance,&n,devices.data());if(!n)return fail("No Vulkan device",VK_ERROR_INITIALIZATION_FAILED);
    physical=devices[0];
    // 启动期间也可能旋转/切后台；等待新窗口，不把瞬时撤回误报为启动失败。
    // Rotation/backgrounding can race startup too; wait for a live window instead of failing boot.
    for(;;){wait_window();r=VkResult(create_surface());if(r==VK_NOT_READY)continue;if(r==VK_ERROR_SURFACE_LOST_KHR){uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}if(r)return fail("Android surface",r);break;}
    vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,nullptr);std::vector<VkQueueFamilyProperties> q(n);vkGetPhysicalDeviceQueueFamilyProperties(physical,&n,q.data());bool found=false;
    for(uint32_t i=0;i<n;i++){VkBool32 p=0;vkGetPhysicalDeviceSurfaceSupportKHR(physical,i,surface,&p);if(p&&(q[i].queueFlags&(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT))==(VK_QUEUE_GRAPHICS_BIT|VK_QUEUE_COMPUTE_BIT)){family=i;found=true;break;}}if(!found)return fail("No graphics/compute/present family",VK_ERROR_FEATURE_NOT_PRESENT);
    VkPhysicalDeviceShaderDrawParametersFeatures draw{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};features.pNext=&draw;vkGetPhysicalDeviceFeatures2(physical,&features);
    vkEnumerateDeviceExtensionProperties(physical,nullptr,&n,nullptr);std::vector<VkExtensionProperties> available(n);vkEnumerateDeviceExtensionProperties(physical,nullptr,&n,available.data());bool mirror=false,minmax=false,indirect_count=false,ahb=false,foreign=false,format_list=false;for(auto e:available){if(std::string(e.extensionName)==VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME)format_list=true;if(std::string(e.extensionName)==VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME)ahb=true;if(std::string(e.extensionName)==VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME)foreign=true;if(std::string(e.extensionName)==VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME)indirect_count=true;if(std::string(e.extensionName)==VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME)mirror=true;if(std::string(e.extensionName)==VK_EXT_SAMPLER_FILTER_MINMAX_EXTENSION_NAME)minmax=true;}
    {std::string all;for(auto &e:available){all+=e.extensionName;all+=' ';}   // 诊断：设备扩展全表（每次启动一行）| Diagnostics: the full device extension list (one line per launch)
     for(size_t at=0;at<all.size();at+=900)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Device extensions [%zu]: %s",at/900,all.substr(at,900).c_str());
     VkPhysicalDeviceExternalMemoryHostPropertiesEXT host{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};VkPhysicalDeviceProperties2 pr{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};pr.pNext=&host;vkGetPhysicalDeviceProperties2(physical,&pr);
     __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Device %s api=%u.%u.%u driver=%#x minImportedHostPointerAlignment=%llu",pr.properties.deviceName,VK_VERSION_MAJOR(pr.properties.apiVersion),VK_VERSION_MINOR(pr.properties.apiVersion),VK_VERSION_PATCH(pr.properties.apiVersion),pr.properties.driverVersion,(unsigned long long)host.minImportedHostPointerAlignment);}
    std::vector<const char*> dext={VK_KHR_SWAPCHAIN_EXTENSION_NAME};if(mirror){dext.push_back(VK_KHR_SAMPLER_MIRROR_CLAMP_TO_EDGE_EXTENSION_NAME);dm_vk_mirror_clamp=1;}
    if(dm_gpu_floor_want_hint(physical,available.data(),uint32_t(available.size()))){dext.push_back("VK_QCOM_queue_perf_hint");draw.pNext=dm_gpu_floor_chain(draw.pNext);}dm_gpu_floor_before_device();   // [gpu-floor] PNH-C01: Qualcomm's queue perf hint where the driver has it, else the KGSL contexts this process owns before the device (DM_GPU_FLOOR=0: off)
    // [ETERNAL route B gidle 3.12] DM_VK_NATIVE_GPUIDLE=1 only: VK_KHR_calibrated_timestamps (the GPU clock of the stamps against CLOCK_MONOTONIC,
    // dm_vk_gpu_clock_offset) when listed; otherwise the census bounds the offset by its submits. Off: the device as before.
    {const char *e=getenv("DM_VK_NATIVE_GPUIDLE");if(e && atoi(e)>0){for(auto &x:available)if(!strcmp(x.extensionName,VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)){dext.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);gis::calib=1;break;}
     __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","DM_VK_NATIVE_GPUIDLE=1: %s calibrated timestamps (GPU clock against CLOCK_MONOTONIC)",gis::calib?"VK_KHR_calibrated_timestamps enabled:":"no VK_KHR_calibrated_timestamps: no");}}
    // NVN min/max reduction samplers (depth pyramids): extension only (the instance is Vulkan 1.1); without it reductions sample as average.
    if(minmax){dext.push_back(VK_EXT_SAMPLER_FILTER_MINMAX_EXTENSION_NAME);dm_vk_sampler_minmax=1;}
    // [DOOM] GPU-driven culling writes DrawElementsIndirect arguments and counts on the GPU; replayed as vkCmdDraw*IndirectCount.
    if(indirect_count){dext.push_back(VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME);dm_vk_indirect_count=1;}   // ([5.4б] route B reads it)
    // [DOOM] format lists keep UBWC compression on images that need a second view format (xbg_game.cpp upgrade_mutable)
    if(format_list){dext.push_back(VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);dm_vk_format_list=1;}
    // [ETERNAL nx2a] DM_FRAME_PACING=1: VK_GOOGLE_display_timing (namespace pace). Off unless asked for: the device as before.
    // [ETERNAL fps-limit 3.12] unset = auto (see namespace pace): enabled when listed, used only by route B's presents under the gear's limit.
    // [defaults 3.12] Eternal: unset = forced (=1 in every run and game of the owner; hle_etr_defaults.h etr_def_frame_pacing), "auto" / "" = the 3.12 auto, "0" = off
#ifdef DM_GAME_ETERNAL
    {const char *e=getenv("DM_FRAME_PACING");const int pm=etr_def_frame_pacing(e);const bool want=pm==ETR_PACING_FORCED,autom=pm==ETR_PACING_AUTO;bool has=false;
#else
    {const char *e=getenv("DM_FRAME_PACING");const bool want=e && atoi(e)>0,autom=!(e && *e);bool has=false;
#endif
     for(auto &x:available)if(!strcmp(x.extensionName,VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME))has=true;
     if((want || autom) && has){dext.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);pace::on=true;pace::forced=want;}
     if(want)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","DM_FRAME_PACING=%s: VK_GOOGLE_display_timing listed=%d -> %s",e?e:"unset (forced, the default)",int(has),pace::on?"desired present times":"not available, presents as before");
     else if(autom)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","DM_FRAME_PACING unset (auto): VK_GOOGLE_display_timing listed=%d -> %s",int(has),pace::on?"desired present times only for route B's presents under the gear's frame rate limit (DM_PRESENT_MAX_HZ / live)":"not available: the limit paces without desired present times");}
    // [DOOM] zero-copy guest memory imports AHardwareBuffer pages as buffer memory (xbg_game.cpp zc)
    if(ahb && foreign){dext.push_back(VK_ANDROID_EXTERNAL_MEMORY_ANDROID_HARDWARE_BUFFER_EXTENSION_NAME);dext.push_back(VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME);}
    // [ETERNAL zcfix] DM_GFX_ZC_EXPORT=1: zero-copy pool chunks from exported dma-buf memory (xbg_game.cpp zc::xport: memory an image may be bound to,
    // unlike a BLOB AHardwareBuffer import; DM_GFX_ZC_LINEAR_TEX). Off unless asked for: the device as before.
    {const char *e=getenv("DM_GFX_ZC_EXPORT");const bool want=e && atoi(e)>0;bool fd_ext=false,dmabuf=false;
     for(auto &x:available){if(!strcmp(x.extensionName,VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME))fd_ext=true;if(!strcmp(x.extensionName,VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME))dmabuf=true;}
     if(want && fd_ext && dmabuf){dext.push_back(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);dext.push_back(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);dm_vk_dmabuf=1;}
     {const char *n=getenv("DM_VK_NATIVE"),*pe=getenv("DM_VK_NATIVE_POOL_EXPORT"),*np=getenv("DM_VK_NATIVE_POOL");   // [ETERNAL route B, bisect]
      if(n && *n && strcmp(n,"0") && !(np && !strcmp(np,"0")) && !(pe && *pe && atoi(pe)<=0)){   // [pool fix 2] default on (fast23: KGSL's own memory drew the squares)
          if(fd_ext && dmabuf){if(!dm_vk_dmabuf){dext.push_back(VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);dext.push_back(VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);}dm_vk_pool_export=1;}
          __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","DM_VK_NATIVE_POOL_EXPORT=%s: VK_KHR_external_memory_fd listed=%d VK_EXT_external_memory_dma_buf listed=%d -> %s",pe && *pe?pe:"(1)",int(fd_ext),int(dmabuf),dm_vk_pool_export?"enabled for route B pools":"not available");}}
     if(want)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","DM_GFX_ZC_EXPORT=1: VK_KHR_external_memory_fd listed=%d VK_EXT_external_memory_dma_buf listed=%d -> %s",int(fd_ext),int(dmabuf),dm_vk_dmabuf?"enabled":"not available, AHB imports as before");}
#ifdef DM_GAME_ETERNAL
    // [ETERNAL] DM_GFX_BDA=1: bufferDeviceAddress (VK_KHR_buffer_device_address, core in 1.2) for the engine's UBO-addressed storage buffers
    // as physical pointers into the zero-copy guest memory (xbg_game.cpp namespace bda, xbg_spirv_bda.cpp). Off unless asked for.
    VkPhysicalDeviceBufferDeviceAddressFeaturesKHR bda_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR};
    {const char *e=getenv("DM_GFX_BDA");const bool want_old=e && atoi(e)!=0;
     const char *nv=getenv("DM_VK_NATIVE"),*nc=getenv("DM_VK_NATIVE_CULL");const bool want_vkn=nv && !strcmp(nv,"1") && !(nc && *nc && atoi(nc)==0);   // [3.15б] route B's compute cull
     const bool want=want_old || want_vkn;
     bool has=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))has=true;
     uint32_t dev_api=0;{VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);dev_api=pp.apiVersion;}
     const bool core=dev_api>=VK_API_VERSION_1_2;VkPhysicalDeviceBufferDeviceAddressFeaturesKHR have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR};
     if(want && (has || core)){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&have;vkGetPhysicalDeviceFeatures2(physical,&f2);}
     if(want && (has || core) && have.bufferDeviceAddress){if(has)dext.push_back(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);bda_on.bufferDeviceAddress=VK_TRUE;bda_on.pNext=draw.pNext;draw.pNext=&bda_on;dm_vk_bda=want_old?1:0;dm_vk_bda_vkn=want_vkn?1:0;}
     __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_KHR_buffer_device_address: wanted=%d listed=%d core=%d feature=%u captureReplay=%u shaderInt64=%u -> %s",int(want),int(has),int(core),unsigned(have.bufferDeviceAddress),unsigned(have.bufferDeviceAddressCaptureReplay),unsigned(features.features.shaderInt64),dm_vk_bda?"enabled":"off");}
    // [ETERNAL descbuf] DM_GFX_DESC_BUF>0 (NVN_NATIVE_DRIVER_PLAN S4, xbg_descbuf.h): VK_EXT_descriptor_buffer (+ its dependencies: bufferDeviceAddress, VK_KHR_synchronization2 listed) for the
    // graphics set 0 ring and the bindless heap (set 1) as descriptor buffers. Off unless asked for: the device as before. dm_vk_desc_buf=2: bufferDeviceAddress was enabled here (not by DM_GFX_BDA).
    VkPhysicalDeviceDescriptorBufferFeaturesEXT dbuf_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};
    if(const char *db=getenv("DM_GFX_DESC_BUF");db && atoi(db)>0){
        bool has=false,sync2=false,bda_ext=false;for(auto &x:available){if(!strcmp(x.extensionName,VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME))has=true;if(!strcmp(x.extensionName,VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))sync2=true;if(!strcmp(x.extensionName,VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))bda_ext=true;}
        uint32_t dev_api=0;{VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);dev_api=pp.apiVersion;}
        VkPhysicalDeviceDescriptorBufferFeaturesEXT fdb{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT};VkPhysicalDeviceBufferDeviceAddressFeaturesKHR fba{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES_KHR};fdb.pNext=&fba;
        if(has){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&fdb;vkGetPhysicalDeviceFeatures2(physical,&f2);}
        const bool core12=dev_api>=VK_API_VERSION_1_2,ok=has && fdb.descriptorBuffer && fba.bufferDeviceAddress && (bda_ext || core12) && (sync2 || dev_api>=VK_API_VERSION_1_3);
        if(ok){dext.push_back(VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME);
            bool listed_sync2=false;for(auto *n:dext)if(!strcmp(n,VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))listed_sync2=true;if(sync2 && !listed_sync2)dext.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);   // a dependency of the extension (its feature stays off)
            if(!dm_vk_bda && !dm_vk_bda_vkn){bool listed_bda=false;   // ([3.15б] already chained when route B's cull enabled it)for(auto *n:dext)if(!strcmp(n,VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME))listed_bda=true;if(bda_ext && !listed_bda)dext.push_back(VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME);
                bda_on.bufferDeviceAddress=VK_TRUE;bda_on.pNext=draw.pNext;draw.pNext=&bda_on;}
            dbuf_on.descriptorBuffer=VK_TRUE;dbuf_on.pNext=draw.pNext;draw.pNext=&dbuf_on;dm_vk_desc_buf=(dm_vk_bda || dm_vk_bda_vkn)?1:2;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_EXT_descriptor_buffer (DM_GFX_DESC_BUF=%s): listed=%d feature=%u imageLayoutIgnored=%u push=%u bufferDeviceAddress=%u (ext %d, by DM_GFX_BDA %d) sync2 listed=%d api=%u.%u -> %s",
            db,int(has),unsigned(fdb.descriptorBuffer),unsigned(fdb.descriptorBufferImageLayoutIgnored),unsigned(fdb.descriptorBufferPushDescriptors),unsigned(fba.bufferDeviceAddress),int(bda_ext),dm_vk_bda,int(sync2),VK_VERSION_MAJOR(dev_api),VK_VERSION_MINOR(dev_api),dm_vk_desc_buf?"enabled":"off (descriptor sets as before)");
    }
    // [ETERNAL route B pool fix 2] VK_EXT_map_memory_placed (+ VK_KHR_map_memory2): route B maps the Vulkan memory of a pool it takes at the address the
    // engine's own allocator gave that pool (as the old path's zero-copy maps its AHardwareBuffer over the guest storage), so the game, the HLE and the
    // translator see the very addresses of a run without route B. Only when route B pools can run (DM_VK_NATIVE != 0, DM_VK_NATIVE_POOL != 0) and
    // DM_VK_NATIVE_POOL_PLACE != 0 (default 1); else the device as before. The NDK headers (275) predate the extension: its structures are declared here.
    struct DmMapPlacedFeatures{VkStructureType sType;void *pNext;VkBool32 memoryMapPlaced,memoryMapRangePlaced,memoryUnmapReserve;};
    DmMapPlacedFeatures placed_on{VkStructureType(1000272000),nullptr,VK_FALSE,VK_FALSE,VK_FALSE};
    {const char *n=getenv("DM_VK_NATIVE"),*np=getenv("DM_VK_NATIVE_POOL"),*pp=getenv("DM_VK_NATIVE_POOL_PLACE");
     const bool route_b=n && *n && strcmp(n,"0"),pools=!(np && !strcmp(np,"0")),want=route_b && pools && !(pp && atoi(pp)==0);
     bool has=false,mm2=false;for(auto &x:available){if(!strcmp(x.extensionName,"VK_EXT_map_memory_placed"))has=true;if(!strcmp(x.extensionName,VK_KHR_MAP_MEMORY_2_EXTENSION_NAME))mm2=true;}
     DmMapPlacedFeatures have{VkStructureType(1000272000),nullptr,VK_FALSE,VK_FALSE,VK_FALSE};
     if(want && has && mm2){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&have;vkGetPhysicalDeviceFeatures2(physical,&f2);}
     if(want && has && mm2 && have.memoryMapPlaced && have.memoryUnmapReserve){dext.push_back(VK_KHR_MAP_MEMORY_2_EXTENSION_NAME);dext.push_back("VK_EXT_map_memory_placed");
         placed_on.memoryMapPlaced=VK_TRUE;placed_on.memoryUnmapReserve=VK_TRUE;placed_on.pNext=draw.pNext;draw.pNext=&placed_on;dm_vk_map_placed=1;}
     if(route_b)__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_EXT_map_memory_placed (route B pools at the engine's addresses, DM_VK_NATIVE_POOL_PLACE=%s): wanted=%d listed=%d map_memory2=%d placed=%u unmapReserve=%u -> %s",
         pp?pp:"(1)",int(want),int(has),int(mm2),unsigned(have.memoryMapPlaced),unsigned(have.memoryUnmapReserve),dm_vk_map_placed?"enabled":"off (route B pools mapped anywhere, as before)");}
#endif
    // Diagnostic (marker gfx-pipe-stats): the driver's per-pipeline statistics (VK_KHR_pipeline_executable_properties).
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pef{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    // [perf4, from DOOM 2016 port] also DM_GFX_PIPE_STATS (env) — the engine logs the statistics of the hottest pipelines per window.
    auto pipe_stats_env=[]{const char *e=getenv("DM_GFX_PIPE_STATS");return e && *e && *e!='0';};
    bool pe=false;for(const auto &x:available)if(!strcmp(x.extensionName,VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME))pe=true;
    if(FILE *ps=[&]{std::string dir=path;size_t cut=dir.find_last_of('/');FILE *f=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-pipe-stats").c_str(),"rb");if(!f && pe && pipe_stats_env())f=fopen("/proc/self/stat","rb");return f;}()){fclose(ps);dext.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);pef.pipelineExecutableInfo=VK_TRUE;pef.pNext=draw.pNext;draw.pNext=&pef;}
    // [ETERNAL gpu-sync] DM_GFX_COND_RENDER=1: VK_EXT_conditional_rendering for NVN SetRenderEnableConditional (xbg_game.cpp condr). Off unless asked for.
    VkPhysicalDeviceConditionalRenderingFeaturesEXT crf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    const bool nrec_cond=[]{const char *ne=getenv("DM_GFX_NREC");return ne && atoi(ne)>0;}();   // [ETERNAL nrec6] S6d (DM_GFX_NREC_OPS 8): the predicate of a native run's draws (the engine's own use still needs DM_GFX_COND_RENDER=1)
    if(const char *ce=getenv("DM_GFX_COND_RENDER");(ce && atoi(ce)==1) || nrec_cond){
        bool has=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME))has=true;
        VkPhysicalDeviceConditionalRenderingFeaturesEXT have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
        if(has){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&have;vkGetPhysicalDeviceFeatures2(physical,&f2);}
        if(has && have.conditionalRendering){dext.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);crf.conditionalRendering=VK_TRUE;crf.pNext=draw.pNext;draw.pNext=&crf;dm_vk_cond_render=1;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_EXT_conditional_rendering: listed=%d feature=%u -> %s",int(has),unsigned(have.conditionalRendering),dm_vk_cond_render?"enabled":"off");
    }
    // [P5] DM_GFX_PUSH_DESC>0: VK_KHR_push_descriptor for the engine's per-draw set 0 (xbg_game.cpp namespace pushd). Off unless asked for.
    if(const char *pd=getenv("DM_GFX_PUSH_DESC");pd && atoi(pd)>0){
        bool has=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME))has=true;
        VkPhysicalDevicePushDescriptorPropertiesKHR pp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
        if(has){VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};p2.pNext=&pp;vkGetPhysicalDeviceProperties2(physical,&p2);}
        if(has && pp.maxPushDescriptors){dext.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);dm_vk_push_desc=1;dm_vk_push_max=int(pp.maxPushDescriptors);}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_KHR_push_descriptor: listed=%d maxPushDescriptors=%u -> %s",int(has),unsigned(pp.maxPushDescriptors),dm_vk_push_desc?"enabled":"off");
    }
#ifdef DM_GAME_ETERNAL
    // [ETERNAL nrec] DM_GFX_PIPE_SHADERS>0 (NVN_NATIVE_DRIVER_PLAN S1): the fixed-function state a pipeline holds today becomes dynamic (xbg_game.cpp namespace dynall):
    // VK_EXT_extended_dynamic_state (cull / front / topology / depth / stencil), _2 (discard / bias enable / restart), _3 (polygon mode, depth clamp, alpha to coverage,
    // colour blend enable / equation / write mask) and VK_EXT_vertex_input_dynamic_state. All of them or none: the engine keeps today's pipelines without them.
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds1_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT eds3_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT vid_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    if(const char *ps=getenv("DM_GFX_PIPE_SHADERS");ps && atoi(ps)>0){
        bool h1=false,h2=false,h3=false,hv=false;for(auto &x:available){if(!strcmp(x.extensionName,VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME))h1=true;if(!strcmp(x.extensionName,VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME))h2=true;
            if(!strcmp(x.extensionName,VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME))h3=true;if(!strcmp(x.extensionName,VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME))hv=true;}
        VkPhysicalDeviceExtendedDynamicStateFeaturesEXT f1{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};VkPhysicalDeviceExtendedDynamicState2FeaturesEXT f2s{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT};
        VkPhysicalDeviceExtendedDynamicState3FeaturesEXT f3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT fv{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
        f1.pNext=&f2s;f2s.pNext=&f3;f3.pNext=&fv;
        if(h1 && h2 && h3 && hv){VkPhysicalDeviceFeatures2 q2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};q2.pNext=&f1;vkGetPhysicalDeviceFeatures2(physical,&q2);}
        const bool ok=h1 && h2 && h3 && hv && f1.extendedDynamicState && f2s.extendedDynamicState2 && fv.vertexInputDynamicState && f3.extendedDynamicState3PolygonMode && f3.extendedDynamicState3DepthClampEnable
            && f3.extendedDynamicState3AlphaToCoverageEnable && f3.extendedDynamicState3ColorBlendEnable && f3.extendedDynamicState3ColorBlendEquation && f3.extendedDynamicState3ColorWriteMask;
        if(ok){dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);dext.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME);dext.push_back(VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME);
            eds1_on.extendedDynamicState=VK_TRUE;eds2_on.extendedDynamicState2=VK_TRUE;vid_on.vertexInputDynamicState=VK_TRUE;
            eds3_on.extendedDynamicState3PolygonMode=eds3_on.extendedDynamicState3DepthClampEnable=eds3_on.extendedDynamicState3AlphaToCoverageEnable=VK_TRUE;
            eds3_on.extendedDynamicState3ColorBlendEnable=eds3_on.extendedDynamicState3ColorBlendEquation=eds3_on.extendedDynamicState3ColorWriteMask=VK_TRUE;
            eds1_on.pNext=&eds2_on;eds2_on.pNext=&eds3_on;eds3_on.pNext=&vid_on;vid_on.pNext=draw.pNext;draw.pNext=&eds1_on;dm_vk_dynall=1;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","dynall (DM_GFX_PIPE_SHADERS=%s): eds1 listed=%d feature=%u eds2 listed=%d feature=%u eds3 listed=%d polygon=%u clamp=%u a2c=%u blend_en=%u blend_eq=%u wmask=%u vertex_input listed=%d feature=%u -> %s",
            ps,int(h1),unsigned(f1.extendedDynamicState),int(h2),unsigned(f2s.extendedDynamicState2),int(h3),unsigned(f3.extendedDynamicState3PolygonMode),unsigned(f3.extendedDynamicState3DepthClampEnable),unsigned(f3.extendedDynamicState3AlphaToCoverageEnable),
            unsigned(f3.extendedDynamicState3ColorBlendEnable),unsigned(f3.extendedDynamicState3ColorBlendEquation),unsigned(f3.extendedDynamicState3ColorWriteMask),int(hv),unsigned(fv.vertexInputDynamicState),dm_vk_dynall?"enabled":"off (pipelines as before)");
    }
    // [ETERNAL nrec6] S6 (DM_GFX_NREC>0 at boot): VK_EXT_nested_command_buffer, for VK_SUBPASS_CONTENTS_INLINE_AND_SECONDARY_COMMAND_BUFFERS_EXT (the engine's
    // inline draws and nrec's secondary command buffers in one render pass instance, xbg_game.cpp namespace nrec). Off unless asked for: the device as before.
    VkPhysicalDeviceNestedCommandBufferFeaturesEXT nest_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NESTED_COMMAND_BUFFER_FEATURES_EXT};
    VkPhysicalDeviceHostQueryResetFeaturesEXT hqr_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES_EXT};
    if(const char *ne=getenv("DM_GFX_NREC");ne && atoi(ne)>0){
        bool has=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_EXT_NESTED_COMMAND_BUFFER_EXTENSION_NAME))has=true;
        VkPhysicalDeviceNestedCommandBufferFeaturesEXT fn{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_NESTED_COMMAND_BUFFER_FEATURES_EXT};
        if(has){VkPhysicalDeviceFeatures2 q2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};q2.pNext=&fn;vkGetPhysicalDeviceFeatures2(physical,&q2);}
        if(has && fn.nestedCommandBuffer && fn.nestedCommandBufferRendering){dext.push_back(VK_EXT_NESTED_COMMAND_BUFFER_EXTENSION_NAME);nest_on.nestedCommandBuffer=VK_TRUE;nest_on.nestedCommandBufferRendering=VK_TRUE;
            nest_on.pNext=draw.pNext;draw.pNext=&nest_on;dm_vk_nested=1;}
        // S6d (DM_GFX_NREC_OPS 4): occlusion queries inside nrec's secondaries come from per-thread pools, reset from the host (vkResetQueryPool needs no command buffer)
        {bool hq=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME))hq=true;
         VkPhysicalDeviceHostQueryResetFeaturesEXT hf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES_EXT};
         if(hq){VkPhysicalDeviceFeatures2 q3{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};q3.pNext=&hf;vkGetPhysicalDeviceFeatures2(physical,&q3);}
         if(dm_vk_nested && hq && hf.hostQueryReset){dext.push_back(VK_EXT_HOST_QUERY_RESET_EXTENSION_NAME);hqr_on.hostQueryReset=VK_TRUE;hqr_on.pNext=draw.pNext;draw.pNext=&hqr_on;dm_vk_host_qreset=1;}
         __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","nrec: VK_EXT_host_query_reset listed=%d feature=%u -> %s",int(hq),unsigned(hf.hostQueryReset),dm_vk_host_qreset?"enabled":"off (DM_GFX_NREC_OPS 4 refuses)");}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","nrec (DM_GFX_NREC=%s): VK_EXT_nested_command_buffer listed=%d nested=%u rendering=%u simultaneous=%u inheritedQueries=%u -> %s",ne,int(has),unsigned(fn.nestedCommandBuffer),
            unsigned(fn.nestedCommandBufferRendering),unsigned(fn.nestedCommandBufferSimultaneousUse),unsigned(features.features.inheritedQueries),dm_vk_nested?"enabled":"off (nrec refuses)");
    }
    // [ETERNAL] id Tech 7 shaders index the whole texture / sampler pools: the engine mirrors them in update-after-bind descriptor
    // arrays (xbg_game.cpp namespace bindless). Only the features it uses are enabled; it logs and skips such shaders without them.
    VkPhysicalDeviceDescriptorIndexingFeaturesEXT di_on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT};
    {bool di_ext=false;for(auto &e:available)if(std::string(e.extensionName)==VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME)di_ext=true;
     // core in Vulkan 1.2: a device can report 1.2+ without listing the EXT (LDPlayer); the same feature struct then needs no extension
     uint32_t dev_api=0;{VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);dev_api=pp.apiVersion;}
     const bool di_core=dev_api>=VK_API_VERSION_1_2;
     VkPhysicalDeviceDescriptorIndexingFeaturesEXT di{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES_EXT};
     if(di_ext || di_core){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&di;vkGetPhysicalDeviceFeatures2(physical,&f2);}
     const bool ok=(di_ext || di_core) && di.descriptorBindingPartiallyBound && di.descriptorBindingSampledImageUpdateAfterBind;
     if(ok){if(di_ext)dext.push_back(VK_EXT_DESCRIPTOR_INDEXING_EXTENSION_NAME);di_on.descriptorBindingPartiallyBound=VK_TRUE;di_on.descriptorBindingSampledImageUpdateAfterBind=VK_TRUE;di_on.pNext=draw.pNext;draw.pNext=&di_on;dm_vk_descriptor_indexing=1;
         // [ETERNAL nx2a] DM_GFX_PARTS: a slot is submitted in parts, so its bindless mirror can be written while earlier parts still run on the GPU; that is legal only
         // for ids those parts do not use, with UPDATE_UNUSED_WHILE_PENDING on the bindings. Asked for only with parts on (default off = the device as before).
         // [ETERNAL p3] DM_GFX_BINDLESS_HEAP: one pool heap for every frame slot (xbg_game.cpp bindless::heap_mode) is written while earlier submissions run: the same flag.
         auto env_on=[](const char *n){const char *e=getenv(n);return e && atoi(e)>0;};
         // [defaults 3.12] route B's heaps (dm/gfx/vkn/vkn_heap.c) are made with UPDATE_UNUSED_WHILE_PENDING whenever descriptor indexing is on: the
         // feature is asked at DM_VK_NATIVE=1 too (before, only these translator switches asked, and every run of ours had them; the player has none)
         const bool unused_want=etr_def_unused_pending(getenv("DM_GFX_PARTS"),getenv("DM_GFX_BINDLESS_HEAP"),getenv("DM_VK_NATIVE"))!=0;(void)env_on;
         if(unused_want && di.descriptorBindingUpdateUnusedWhilePending){di_on.descriptorBindingUpdateUnusedWhilePending=VK_TRUE;dm_vk_unused_pending=1;}}
     __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Descriptor indexing ext=%d core=%d partiallyBound=%u sampledImageUpdateAfterBind=%u runtimeArray=%u nonUniformSampled=%u dynamicIndexing=%u unusedWhilePending=%u(on %d) -> %s",
        int(di_ext),int(di_core),unsigned(di.descriptorBindingPartiallyBound),unsigned(di.descriptorBindingSampledImageUpdateAfterBind),unsigned(di.runtimeDescriptorArray),unsigned(di.shaderSampledImageArrayNonUniformIndexing),
        unsigned(features.features.shaderSampledImageArrayDynamicIndexing),unsigned(di.descriptorBindingUpdateUnusedWhilePending),dm_vk_unused_pending,ok?"enabled":"off (bindless shaders are skipped)");}
#endif
#ifdef DM_GAME_ETERNAL
    // [ETERNAL route B 2.5] synchronization2 for our own driver's barriers, only at DM_VK_NATIVE=1 (DM_VK_NATIVE=0 / 2 create the device as before);
    // absent on a driver (stock Adreno / Mali of older Android): the barriers take the Vulkan 1.0 form (dm/gfx/vkn/vkn_sync.c)
    {const char *nv=getenv("DM_VK_NATIVE");if(nv && nv[0]=='1' && !nv[1]){
        uint32_t api=0;{VkPhysicalDeviceProperties pp;vkGetPhysicalDeviceProperties(physical,&pp);api=pp.apiVersion;}
        bool ext=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))ext=true;
        static VkPhysicalDeviceSynchronization2Features have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES},on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
        const bool core13=api>=VK_API_VERSION_1_3;
        if(ext || core13){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&have;vkGetPhysicalDeviceFeatures2(physical,&f2);}
        if((ext || core13) && have.synchronization2){
            bool listed=false;for(auto *n:dext)if(!strcmp(n,VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME))listed=true;
            if(ext && !listed)dext.push_back(VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
            on.synchronization2=VK_TRUE;on.pNext=draw.pNext;draw.pNext=&on;dm_vk_sync2=1;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_KHR_synchronization2 (route B barriers): listed=%d core1.3=%d feature=%u -> %s",int(ext),int(core13),unsigned(have.synchronization2),dm_vk_sync2?"enabled":"off (Vulkan 1.0 barriers)");}}
    // [ETERNAL route B 5.3а 30.11] VK_ATTACHMENT_STORE_OP_NONE for the attachments a pass never writes (dm/gfx/vkn/vkn_rpass.h DM_VK_NATIVE_ONCHIP): any of
    // VK_KHR / VK_EXT_load_store_op_none, VK_QCOM_render_pass_store_ops (no feature struct; the instance is 1.2, so the 1.3 core op does not count), only at
    // DM_VK_NATIVE=1; DM_VK_NATIVE_ONCHIP=0 leaves the device as before; none listed: every attachment is stored
    {const char *nv=getenv("DM_VK_NATIVE"),*oc=getenv("DM_VK_NATIVE_ONCHIP");if(nv && nv[0]=='1' && !nv[1] && !(oc && oc[0]=='0' && !oc[1])){
        static const char *const names[3]={"VK_KHR_load_store_op_none","VK_EXT_load_store_op_none","VK_QCOM_render_pass_store_ops"};int kind=0;
        for(int i=0;i<3 && !kind;i++)for(auto &x:available)if(!strcmp(x.extensionName,names[i])){kind=i+1;break;}
        if(kind){bool listed=false;for(auto *n:dext)if(!strcmp(n,names[kind-1]))listed=true;if(!listed)dext.push_back(names[kind-1]);dm_vk_store_none=kind;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","STORE_OP_NONE (route B 5.3а, DM_VK_NATIVE_ONCHIP): %s",kind?names[kind-1]:"none listed (every attachment stored)");}}
    // [ETERNAL route B 2.6] VK_EXT_conditional_rendering for our own driver's visibility (host/hle_etr_vkn_vis.c schemes "а" / "в": the engine's
    // SetRenderEnableConditional), only at DM_VK_NATIVE=1 and when the driver has it (stock Adreno 6xx / older Mali / PowerVR may not: then
    // scheme "б"); DM_VK_NATIVE_VIS=0 leaves the device as before
    {const char *nv=getenv("DM_VK_NATIVE"),*vv=getenv("DM_VK_NATIVE_VIS");if(nv && nv[0]=='1' && !nv[1] && !(vv && vv[0]=='0' && !vv[1]) && !dm_vk_cond_render){
        bool has=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME))has=true;
        static VkPhysicalDeviceConditionalRenderingFeaturesEXT have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT},on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
        if(has){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&have;vkGetPhysicalDeviceFeatures2(physical,&f2);}
        if(has && have.conditionalRendering){dext.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);on.conditionalRendering=VK_TRUE;on.pNext=draw.pNext;draw.pNext=&on;dm_vk_cond_render=1;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_EXT_conditional_rendering (route B visibility): listed=%d feature=%u -> %s",int(has),unsigned(have.conditionalRendering),dm_vk_cond_render?"enabled":"off (scheme \"б\")");}}
    // [bcx 3.12] VK_EXT_texture_compression_astc_hdr: route B's GPU BC route stores unsigned BC6H as ASTC 4x4 HDR (dm/gfx/vkn/vkn_bcgpu.c, kind 3)
    // where the driver has the feature (Mali / PowerVR / Xclipse usually; read as dm_vk_astc_hdr); only at DM_VK_NATIVE=1, nothing else uses it
    {const char *nv=getenv("DM_VK_NATIVE");if(nv && nv[0]=='1' && !nv[1] && !dm_vk_astc_hdr){
        bool has=false;for(auto &x:available)if(!strcmp(x.extensionName,VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME))has=true;
        static VkPhysicalDeviceTextureCompressionASTCHDRFeaturesEXT have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES_EXT},on{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXTURE_COMPRESSION_ASTC_HDR_FEATURES_EXT};
        if(has){VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};f2.pNext=&have;vkGetPhysicalDeviceFeatures2(physical,&f2);}
        if(has && have.textureCompressionASTC_HDR){dext.push_back(VK_EXT_TEXTURE_COMPRESSION_ASTC_HDR_EXTENSION_NAME);on.textureCompressionASTC_HDR=VK_TRUE;on.pNext=draw.pNext;draw.pNext=&on;dm_vk_astc_hdr=1;}
        __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","VK_EXT_texture_compression_astc_hdr (route B BC6H -> ASTC HDR): listed=%d feature=%u -> %s",int(has),unsigned(have.textureCompressionASTC_HDR),dm_vk_astc_hdr?"enabled":"off (BC6H stays RGBA16F)");}}
#endif
    xbg_device_fault_enable(physical,available,dext,&draw.pNext);__android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN device fault: %s",dm_vk_device_fault_why);   // [device-fault] FN-64: VK_EXT_device_fault when the driver has it (DM_GFX_DEVICE_FAULT=0: off)
    pc_note("device-fault",dm_vk_device_fault,"%s; FN-64",dm_vk_device_fault_why);   // [pc]
    float priority=1;VkDeviceQueueCreateInfo qc{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};qc.queueFamilyIndex=family;qc.queueCount=1;qc.pQueuePriorities=&priority;VkDeviceCreateInfo dc{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};dc.pNext=&draw;dc.pEnabledFeatures=&features.features;dc.queueCreateInfoCount=1;dc.pQueueCreateInfos=&qc;dc.enabledExtensionCount=uint32_t(dext.size());dc.ppEnabledExtensionNames=dext.data();if((r=vkCreateDevice(physical,&dc,nullptr,&device)))return fail("vkCreateDevice",r);vkGetDeviceQueue(device,family,0,&queue);
    if(pace::on){pace::refresh_fn=(PFN_vkGetRefreshCycleDurationGOOGLE)vkGetDeviceProcAddr(device,"vkGetRefreshCycleDurationGOOGLE");pace::past_fn=(PFN_vkGetPastPresentationTimingGOOGLE)vkGetDeviceProcAddr(device,"vkGetPastPresentationTimingGOOGLE");if(!pace::refresh_fn || !pace::past_fn)pace::on=false;}   // [ETERNAL nx2a] DM_FRAME_PACING
    for(;;){
        wait_window();
        if(!surface||window_changed()){
            r=VkResult(create_surface());if(r==VK_NOT_READY)continue;
            if(r==VK_ERROR_SURFACE_LOST_KHR){uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}
            if(r)return fail("Android surface",r);
        }
        r=VkResult(create_swap());
        if(r==VK_NOT_READY||r==VK_ERROR_OUT_OF_DATE_KHR){wait_resize();continue;}
        if(r==VK_ERROR_SURFACE_LOST_KHR){uint64_t bad=active_generation;destroy_swap();wait_window_change(bad);continue;}
        if(r)return fail("Swapchain",r);break;
    }
    VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};cp.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;cp.queueFamilyIndex=family;if((r=vkCreateCommandPool(device,&cp,nullptr,&command_pool)))return fail("Present command pool",r);
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};ca.commandPool=command_pool;ca.level=VK_COMMAND_BUFFER_LEVEL_PRIMARY;ca.commandBufferCount=1;if((r=vkAllocateCommandBuffers(device,&ca,&command)))return fail("Present command",r);
    VkSemaphoreCreateInfo sc{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};if((r=vkCreateSemaphore(device,&sc,nullptr,&acquired)))return fail("Acquire semaphore",r);VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};if((r=vkCreateFence(device,&fc,nullptr,&fence)))return fail("Present fence",r);
    {std::string dir=path;size_t cut=dir.find_last_of('/');FILE *m=fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+"/gfx-present-overlap").c_str(),"rb");overlap=true;if(m){overlap=fgetc(m)!='0';fclose(m);}
     auto open_marker=[&](const char *name){return fopen(((cut==std::string::npos?dir:dir.substr(0,cut))+name).c_str(),"rb");};
     pin_mask=fastest_cores();{const char *e=getenv("DM_PIN_AUTO");pin_auto=pin_mask?(e?atoi(e)!=0:1):0;}pin_ab=0;pin_state=-1;pin_have_original=false;pin_presents=pin_drifts=0;pin_next_check=0;
     if(const char *e=getenv("DM_PIN_CHECK_MS");e && *e)pin_check_ns=uint64_t(std::max(0,atoi(e)))*1000000ull;
     if(FILE *p=open_marker("/gfx-pin-cpu")){if(fscanf(p,"%x",&pin_mask)!=1)pin_mask=0;fclose(p);pin_auto=0;}
     if(FILE *n=open_marker("/gfx-no-pin")){pin_mask=0;fclose(n);}
     // [perf4, from DOOM 2016 port] DM_GFX_PIN_CPU=<hex mask> (env; 0 = no pin): same as the gfx-pin-cpu marker, e.g. f0 = X4 + all A720 instead of
     // the X4 alone (the present thread is also the translation thread with DM_NVN_SYNC=1).
     if(const char *e=getenv("DM_GFX_PIN_CPU");e && *e){unsigned v=0;if(sscanf(e,"%x",&v)==1){pin_mask=v;pin_auto=0;}else __android_log_print(ANDROID_LOG_WARN,"dm-vulkan","NVN pin: DM_GFX_PIN_CPU='%s' is not a hex mask (e0, c0, f0, 0xe0), ignored",e);}   // %x takes e0 / E0 / 0xe0; cpu0..31 only
     if(FILE *t=open_marker("/gfx-ab-target")){char target[16]={0};if(fscanf(t,"%15s",target)==1 && !strcmp(target,"pin"))if(FILE *a=open_marker("/gfx-ab-toggle")){if(fscanf(a,"%d",&pin_ab)!=1)pin_ab=0;fclose(a);}fclose(t);}
     __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN pin mask=%x ab=%d check every %llu ms (markers gfx-no-pin, gfx-pin-cpu, gfx-ab-target=pin; DM_PIN_CHECK_MS)",pin_mask,pin_ab,(unsigned long long)(pin_check_ns/1000000));
     // [ETERNAL][adpf] the placement plan: translator pin, the classes the auto pick sees, the helper threads' mask
     if(const char *e=getenv("DM_PIN_AUTO_LITTLE");e && *e)pin_auto_little=atoi(e)!=0;
     if(const char *e=getenv("DM_PIN_AUTO_HOLD");e && *e)pin_auto_hold=std::clamp(atoi(e),1,30);
     {pin_classes();char caps[256];pin_caps_str(caps,sizeof caps);
      __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","NVN placement plan: translator mask %x (DM_PIN_AUTO=%d: top class %x 1.0, mid %x 0.8, little %x %s, hold %d checks), helper threads %x (DM_HELPER_CPUS), clusters%s",
          pin_mask,pin_auto,pin_top_mask,pin_mid_mask,pin_little_mask,pin_auto_little?"0.35 (DM_PIN_AUTO_LITTLE=1)":"never",pin_auto_hold,helper_mask_impl(),caps);}
     if(FILE *b=open_marker("/gfx-membench")){fclose(b);membench();}}
    if(overlap){if((r=vkCreateCommandPool(device,&cp,nullptr,&overlap_pool)))return fail("Present command pool",r);ca.commandPool=overlap_pool;if((r=vkAllocateCommandBuffers(device,&ca,&overlap_command)))return fail("Present command",r);
        if((r=vkCreateSemaphore(device,&sc,nullptr,&overlap_acquired)))return fail("Acquire semaphore",r);if((r=vkCreateFence(device,&fc,nullptr,&overlap_fence)))return fail("Present fence",r);}
    __android_log_print(ANDROID_LOG_INFO,"dm-vulkan","Present overlap=%d (marker gfx-present-overlap)",int(overlap));
    shader_path=path;dm_vk_config config{};config.size=sizeof(config);config.game.size=sizeof(config.game);config.game.physical=physical;config.game.device=device;config.game.queue=queue;config.game.queue_family=family;config.game.enabled_core=features.features;config.game.enabled_shader_draw_parameters=draw.shaderDrawParameters;config.game.fence_timeout_ns=10000000000ull;config.game.shader_directory=shader_path.c_str();config.game.present=present;config.game.log=log_message;config.game.fatal=fatal;config.sampler_mirror_clamp_to_edge=mirror;config.sampler_filter_minmax=minmax;config.has_window=has_window;config.display_hz=0; // Query actual display refresh in frontend; do not guess 60 Hz.
    int status=dm_vk_initialize(&config,error,bytes);if(!status)ready=true;else cleanup_initialization();return status;
}
