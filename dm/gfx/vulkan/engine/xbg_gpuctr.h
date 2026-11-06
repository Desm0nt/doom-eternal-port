// [ETERNAL gpucost] DM_GFX_GPUCTR: Adreno hardware performance counters through the KGSL uAPI, one line per PERF window (NVN PERF gpuctr).
// Textually included by xbg_game.cpp (namespace-level, after xbg_logf / ctl_num); not a standalone header.
//
// Why: gpu_ms (our TOP..BOTTOM_OF_PIPE slot spans, always-on clock) is elastic. The GPU is ~65% busy and the DCVS governor (msm-adreno-tz,
// HyperOS caps) picks the clock that keeps it there, so removing GPU work lowers the clock instead of gpu_ms (docs/PERDRAW_HUNT_2026-11-05.md H1;
// every probe of 04-05.11 moved gpu_ms by 0-3 ms). GPU *cycles* are not elastic: CP_BUSY_CYCLES / frame is the cost of the frame's command
// stream at any clock, and the other counters say where the cycles go (WFI stalls, context rolls, ZPASS_DONE events, SP / RB / LRZ / UCHE).
//
// How: open /dev/kgsl-3d0 (the same node Turnip uses; no root), IOCTL_KGSL_PERFCOUNTER_GET reserves a hardware counter per (group, countable)
// (the kernel programs the select register: Turnip on KGSL cannot, is_perf_cntr_selectable = false), IOCTL_KGSL_PERFCOUNTER_READ reads all
// of them on the CPU at every window end. Counters are global (SurfaceFlinger / HWUI GPU work counts too, a few %), 64-bit, kept by KGSL
// across power collapse. Counters that the kernel refuses (group full, reserved, unknown countable) are logged once and left out.
//
// DM_GFX_GPUCTR (live through DM_CTL; read at every window end; default 0 = off, nothing opened):
//   1 = set A, cycles: CP always / busy / busy-while-core-idle / PM4 WFI stall / SYS WFI stall / sync stall / ZPASS_DONE / context done /
//       cache flush / mode switch / draw exec / load-state exec, RBBM TSE / RAS / UCHE / HLSQ busy, PC / VFD / VPC / HLSQ busy, HLSQ SP-state
//       stall, SP busy / ALU working / TP stall / UCHE stall, TP busy, UCHE busy, RAS busy, CCU busy.
//   2 = set B, pixels: RB busy / total pass / Z pass / Z fail / Z read / Z write / C read / C write, LRZ busy / total pixel / visible after LRZ /
//       tile killed, TSE output visible prim / zero-pixel prim, VPC RB-visible prims, SP pixels killed. Plus CP always / busy (for the clock).
//   3 = A + B (if the kernel has counters left; refused ones are logged).
//   DM_GFX_GPUCTR_EXTRA="g:c[:name],..." adds raw (KGSL group id, countable) pairs, e.g. "0:16:pm4_starve,11:22:ps_inv" (decimal or 0x).
// Fields (per frame of the window): cycles in Mcyc, counts in K; derived: mhz = CP always cycles / window wall time (the GPU core clock while it
// is powered: the avg clock x awake share), busy_pct = CP busy / always, cyc_per_draw = CP busy cycles / draws, busy_ms_at_903 = what the busy
// cycles take at the A750's top clock (903 MHz). A/B rule with this line: compare cp_busy (Mcyc/frame), never gpu_ms alone.
namespace gpuctr {
#if defined(__ANDROID__)
struct GetReq{unsigned int groupid,countable,offset,offset_hi,pad;};
struct ReadGroup{unsigned int groupid,countable;unsigned long long value;};
struct ReadReq{ReadGroup *reads;unsigned int count;unsigned int pad[2];};
struct PutReq{unsigned int groupid,countable;unsigned int pad[2];};
// _IOWR(0x09, 0x38, kgsl_perfcounter_get) / _IOW(0x09, 0x39, put) / _IOWR(0x09, 0x3B, read): msm_kgsl.h (Turnip's copy, src/freedreno/vulkan/msm_kgsl.h)
static constexpr unsigned long IOC_GET=_IOWR(0x09,0x38,GetReq),IOC_PUT=_IOW(0x09,0x39,PutReq),IOC_READ=_IOWR(0x09,0x3B,ReadReq);
#endif
enum : unsigned {CP=0x0,RBBM=0x1,PC=0x2,VFD=0x3,HLSQ=0x4,VPC=0x5,TSE=0x6,RAS=0x7,UCHE=0x8,TP=0x9,SP=0xA,RB=0xB,CCU=0x18,LRZ=0x19};   // KGSL_PERFCOUNTER_GROUP_*
// kind: 0 cycles (Mcyc / frame), 1 events (K / frame)
struct Def{unsigned group,countable;const char *name;int kind;};
// a7xx countables: src/freedreno/registers/adreno/a7xx_perfcntrs.xml (Mesa 1c3a936)
static const Def set_a[]={
    {CP,0,"cp_always",0},{CP,2,"cp_busy",0},{CP,1,"cp_busy_core_idle",0},{CP,24,"cp_pm4_wfi_stall",0},{CP,25,"cp_sys_wfi_stall",0},{CP,23,"cp_sync_stall",0},
    {CP,10,"cp_zpass_done",1},{CP,11,"cp_context_done",1},{CP,12,"cp_cache_flush",1},{CP,9,"cp_mode_switch",1},{CP,29,"cp_draw_exec",0},{CP,27,"cp_load_state_exec",0},
    {RBBM,2,"rbbm_tse_busy",0},{RBBM,3,"rbbm_ras_busy",0},{RBBM,12,"rbbm_uche_busy",0},{RBBM,13,"rbbm_hlsq_busy",0},
    {PC,0,"pc_busy",0},{VFD,0,"vfd_busy",0},{VPC,0,"vpc_busy",0},{HLSQ,0,"hlsq_busy",0},{HLSQ,2,"hlsq_stall_sp_state",0},
    {SP,0,"sp_busy",0},{SP,1,"sp_alu_working",0},{SP,4,"sp_stall_tp",0},{SP,5,"sp_stall_uche",0},{TP,0,"tp_busy",0},{UCHE,0,"uche_busy",0},
    {RAS,0,"ras_busy",0},{CCU,0,"ccu_busy",0}};
static const Def set_b[]={
    {CP,0,"cp_always",0},{CP,2,"cp_busy",0},
    {RB,0,"rb_busy",0},{RB,16,"rb_total_pass",1},{RB,17,"rb_z_pass",1},{RB,18,"rb_z_fail",1},{RB,12,"rb_z_read",1},{RB,13,"rb_z_write",1},{RB,14,"rb_c_read",1},{RB,15,"rb_c_write",1},
    {LRZ,0,"lrz_busy",0},{LRZ,17,"lrz_total_pixel",1},{LRZ,18,"lrz_visible_pixel",1},{LRZ,16,"lrz_tile_killed",1},
    {TSE,14,"tse_visible_prim",1},{TSE,12,"tse_zero_pixel_prim",1},{VPC,13,"vpc_rb_visible_prim",1},{SP,50,"sp_pixels_killed",1}};
struct Ctr{Def d;std::string name_s;uint64_t last=0;bool have=false;};
int fd=-1,mode=0;std::vector<Ctr> ctrs;std::string extra_seen;bool told_open=false;uint64_t windows=0;
#if defined(__ANDROID__)
inline void release(){for(auto &c:ctrs){PutReq p{c.d.group,c.d.countable,{0,0}};ioctl(fd,IOC_PUT,&p);}ctrs.clear();}
inline void add(const Def &d,const char *name){
    for(const auto &c:ctrs)if(c.d.group==d.group && c.d.countable==d.countable)return;   // the sets share CP always / busy
    GetReq g{d.group,d.countable,0,0,0};
    if(ioctl(fd,IOC_GET,&g)!=0){xbg_logf("NVN gpuctr: counter %s (group %#x countable %u) refused: %s",name,d.group,d.countable,strerror(errno));return;}
    Ctr c;c.d=d;c.name_s=name;ctrs.push_back(std::move(c));
}
// (Re)build the counter list for mode m. False: KGSL not usable (logged once).
inline bool setup(int m,const std::string &extra){
    if(fd<0){fd=open("/dev/kgsl-3d0",O_RDWR|O_CLOEXEC);if(fd<0){if(!told_open){told_open=true;xbg_logf("【红】NVN gpuctr: open /dev/kgsl-3d0 failed: %s (DM_GFX_GPUCTR off)",strerror(errno));}return false;}}
    release();
    if(m&1)for(const auto &d:set_a)add(d,d.name);
    if(m&2)for(const auto &d:set_b)add(d,d.name);
    if(!(m&3))for(const auto &d:set_a)if(d.group==CP && d.countable<=2)add(d,d.name);   // extras only: still the clock
    {std::string s=extra;for(char &ch:s)if(ch==',' || ch==';' || ch==' ')ch=' ';char *save=nullptr;std::vector<char> buf(s.begin(),s.end());buf.push_back(0);
     for(char *t=strtok_r(buf.data()," ",&save);t;t=strtok_r(nullptr," ",&save)){char *e=nullptr;unsigned long g=strtoul(t,&e,0);if(!e || *e!=':')continue;unsigned long c=strtoul(e+1,&e,0);
        std::string name=e && *e==':'?std::string(e+1):("g"+std::to_string(g)+"_c"+std::to_string(c));static std::vector<std::unique_ptr<Def>> keep;keep.emplace_back(new Def{unsigned(g),unsigned(c),nullptr,1});
        add(*keep.back(),name.c_str());}}
    std::vector<ReadGroup> r(ctrs.size());for(size_t i=0;i<ctrs.size();i++)r[i]={ctrs[i].d.group,ctrs[i].d.countable,0};
    ReadReq q{r.data(),unsigned(r.size()),{0,0}};
    if(!r.empty() && ioctl(fd,IOC_READ,&q)==0)for(size_t i=0;i<ctrs.size();i++){ctrs[i].last=r[i].value;ctrs[i].have=true;}
    xbg_logf("NVN gpuctr: DM_GFX_GPUCTR=%d extra='%s': %zu counters reserved (KGSL perfcounters, global; first line after the next window)",m,extra.c_str(),ctrs.size());
    return true;
}
#endif
// perf_frame at the window end (translation thread): f frames, wall ms, draws per frame
inline void report(double f,double wall_ms,double draws){
#if defined(__ANDROID__)
    const int m=int(ctl_num("DM_GFX_GPUCTR",0));std::string extra;ctl_env("DM_GFX_GPUCTR_EXTRA",extra);
    if(m<=0 && extra.empty()){if(mode>0 || !ctrs.empty()){if(fd>=0)release();mode=0;extra_seen.clear();xbg_logf("NVN gpuctr: off (counters released)");}return;}
    if(m!=mode || extra!=extra_seen){mode=m;extra_seen=extra;if(!setup(m,extra)){mode=m;return;}windows=0;return;}   // the first window after a change only takes the baseline
    if(ctrs.empty())return;
    std::vector<ReadGroup> r(ctrs.size());for(size_t i=0;i<ctrs.size();i++)r[i]={ctrs[i].d.group,ctrs[i].d.countable,0};
    ReadReq q{r.data(),unsigned(r.size()),{0,0}};
    if(ioctl(fd,IOC_READ,&q)!=0){static int told=0;if(told++<4)xbg_logf("NVN gpuctr: PERFCOUNTER_READ failed: %s",strerror(errno));return;}
    ++windows;std::vector<std::string> fields;
    double always=-1,busy=-1;
    for(size_t i=0;i<ctrs.size();i++){Ctr &c=ctrs[i];const uint64_t v=r[i].value;const uint64_t d=c.have && v>=c.last?v-c.last:0;c.last=v;c.have=true;
        const double pf=double(d)/f;char b[96];
        if(c.d.group==CP && c.d.countable==0)always=pf;
        if(c.d.group==CP && c.d.countable==2)busy=pf;
        snprintf(b,sizeof b,c.d.kind==0?" %s=%.3f":" %s=%.2f",c.name_s.c_str(),c.d.kind==0?pf/1e6:pf/1e3);fields.push_back(b);}
    char head[256];int hn=snprintf(head,sizeof head,"NVN PERF gpuctr mode=%d n=%zu per_frame",mode,ctrs.size());
    if(always>0){const double frame_us=wall_ms*1000.0/f;
        hn+=snprintf(head+hn,sizeof head-hn," mhz=%.0f busy_pct=%.1f",always/std::max(frame_us,1.0),busy>=0?100.0*busy/always:-1.0);
        if(busy>=0)hn+=snprintf(head+hn,sizeof head-hn," cyc_per_draw=%.0f busy_ms_at_903=%.2f",draws>0?busy/draws:0.0,busy/903e3);}
    // xbg_logf keeps 1023 characters: continuation lines "NVN PERF gpuctr+" carry the rest
    std::string line=std::string(head)+" |";int part=0;
    for(const auto &fl:fields){if(line.size()+fl.size()>900){xbg_logf("%s",line.c_str());line="NVN PERF gpuctr+ "+std::to_string(++part)+" |";}line+=fl;}
    xbg_logf("%s (cycles Mcyc, events K, per frame; A/B on cp_busy, not gpu_ms)",line.c_str());
#else
    (void)f;(void)wall_ms;(void)draws;
#endif
}
}
// [ETERNAL gpucost] NVN PERF drains: the full pipeline drains (CP_WAIT_FOR_IDLE) our command stream makes Turnip emit, by source, per frame
// (Mesa 1c3a936 a7xx, sysmem): vkCmdWriteTimestamp at any stage but TOP_OF_PIPE = WFI (tu_CmdWriteTimestamp2 emit_counter_barrier); vkCmdEndQuery of an
// occlusion query in a pass = WFI on stock Turnip (emit_end_occlusion_query), on a "-occ" package (TU_DM_OPT occ) one WFI per pass epilogue that had
// queries instead; a full barrier with work since the last one = WFI (+ cache clean / invalidate); render pass dependencies with DM_GFX_RP_DEPS=0 = WFI at
// the start and at the end of every pass, bit 0x2 drops the end one. Always counted (cheap); the line is the model, cp_pm4_wfi_stall of
// DM_GFX_GPUCTR=1 is the measurement. The heavy spot before this branch (stock turnip27, DM_GFX_SAMPLES_TS=1): ~3100 query-end WFIs + ~3070
// bottom-of-pipe samples timestamps, i.e. one or two drains around every counted pre-pass draw; every A/B of 04-05.11 removed only one of the two.
namespace drains{
uint64_t ts_bottom=0,ts_top=0,q_end=0,q_passes=0;bool pass_had_q=false;
inline void timestamp(bool top){if(top)++ts_top;else ++ts_bottom;}
inline void query_end(){++q_end;pass_had_q=true;}
inline void pass_end(){if(pass_had_q){++q_passes;pass_had_q=false;}}
}

