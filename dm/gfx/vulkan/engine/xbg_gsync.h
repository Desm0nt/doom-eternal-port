// [ETERNAL gpu] G3 / G4 of docs/MT_TRANSLATION_PLAN_2026-11-04.md: GPU-side synchronisation and render-pass toggles plus their counters.
// Textually included by xbg_game.cpp twice: once early (XBG_GSYNC_EARLY: switches, counters, declarations; before full_barrier / end_open_pass /
// Commands) and once late (XBG_GSYNC_LATE: the parts that need Pass, lzc, perf, Descriptors; after the lazy-clear state, before begin_pass). Not a standalone header.
// Every switch defaults to 0 = the former recording. One line per perf window: NVN PERF gpu-sync (counters run in every mode, so a mode-0 log
// already shows what each switch could remove).
//
//  DM_GFX_RP_DEPS (live through DM_CTL since drawcost: the render-pass cache key gets the mode as one more word when it is not 0, so each mode has
//    its own cached passes; passes begun after the switch take it, the open one keeps its own): the external subpass dependencies of every render pass.
//    0: start ALL_COMMANDS / MEMORY_WRITE -> attachment access, end attachment writes -> ALL_COMMANDS / MEMORY_READ|WRITE. On Turnip (tu_barrier,
//       tu_flush_for_access / _for_stage) the end one is a CCU clean + invalidate of every cache (UCHE, CCU, CCHE) + WFI + WAIT_FOR_BR and a
//       pending WAIT_FOR_ME at every pass end, the start one a clean of every cache + WFI.
//    bit 0x1: lean start, graphics attachment writes / reads -> attachment access (CCU clean + invalidate + WFI, no UCHE work). Writes of transfers
//       and dispatches are ordered by the full barriers of Commands; storage images written by draws get a full barrier before the pass (lean_pre).
//    bit 0x2: no end dependency. Every later reader is ordered by the engine itself: prepare_read (written / layout / attached), bindless::before_pass,
//       the full barriers of every non-draw Commands, present; vkEndCommandBuffer cleans CCU and the kernel flushes UCHE for the host. A pass with a
//       depth attachment then makes earlier attachment writes visible to shader reads at its start (UCHE invalidate) for the depth-feedback shortcut
//       of prepare_read, which samples the open pass's depth without a barrier.
//    The pipeline / render-pass key keeps the mode-0 dependencies (pipelines and the warm list stay valid; Turnip ignores dependencies there).
//  DM_GFX_DISPATCH_RUNS (live through DM_CTL): 1 = two dispatches with nothing recorded between them and no guest nvnCommandBufferBarrier between
//    them run without our two full barriers (NVN orders compute -> compute only by the guest's barriers; a 3D <-> compute switch keeps the full
//    barrier, as Maxwell's class switch waits for idle). The dispatch's closing barrier becomes pending (post_pending) and lands before the next
//    recorded operation of any other kind (Commands); its buffer results join the lazy storage tracking (storage_unbarriered / storage_dirty /
//    cs_unbarriered: a reader through view_writeback or an in-place chain still gets its barrier); a sampled read of a storage image it wrote
//    still barriers in prepare_read. Indirect dispatches, captures and DM_GFX_DISPATCH_LAZY=2 dispatches keep their own rules.
//  DM_GFX_CLEAR_OUTSIDE (live): a lazily recorded clear-only pass (DM_GFX_LAZY_CLEAR; no draw came before something ended it) is begun and cleared
//    with vkCmdClearAttachments (lazy_clear_flush). Turnip disables LRZ for a pass with a depth vkCmdClearAttachments and for the later LOAD
//    passes on that image until its next real clear (tu_lrz_invalidate -> lrz_disable_for_next_rp). 1 = such depth / stencil clears become
//    vkCmdClearDepthStencilImage outside any pass (Turnip fast-clears LRZ: tu_lrz_clear_depth_image), 2 = colour clears too (vkCmdClearColorImage,
//    only when the attachment view format is the image format). Only when every clear of the pending pass can go outside and each cleared
//    attachment's mip is exactly the framebuffer size; full barrier before and after. No render pass is begun for it.
//  DM_GFX_PASS_GMEM (set at boot = a VERTEX->VERTEX subpass self-dependency in every render pass; the value is live): >0 = a pass that fails the
//    GMEM test gets an in-pass VERTEX->VERTEX pipeline barrier right before vkCmdEndRenderPass, which makes Turnip render it in sysmem
//    (tu_barrier: "Non-framebuffer-space barrier" -> rp.disable_gmem; the decision is made at vkCmdEndRenderPass); a pass that passes it is left
//    to the driver. Only useful with TU_DEBUG not containing sysmem (dm/env: "TU_DEBUG=" empty) and TU_AUTOTUNE_ALGO=prefer_gmem (all left
//    passes GMEM) or profiled (Turnip measures both modes per pass). GMEM test: >= DM_GFX_PASS_GMEM_DRAWS draws (default 24), >=
//    DM_GFX_PASS_GMEM_PIXELS pixels (default 921600 = 1280x720), a depth attachment (mode 1; mode 2 any), no draw in it that writes storage
//    (vertex / geometry side effects would run per bin) and no depth-feedback read in it.
//    [passgmem2, 19.11, from DOS2 NR-GMEM / KB PERF-X19 T8] An exact per-pass choice needs TU_DEBUG=gmem in dm/env, not the autotune: Turnip's
//    use_sysmem_rendering (same order in our occ3 tree, tu_cmd_buffer.cc) tests rp.disable_gmem (our barrier) BEFORE TU_DEBUG(GMEM) and only then
//    asks the autotune, and the autotune sends every pass with < 5 draws to sysmem ("Too few draws to tune") under every TU_AUTOTUNE_ALGO. The
//    11.11 run (TU_DEBUG= empty, profiled, draws >= 24) therefore never put a few-draw full-screen pass into GMEM. For that rule:
//    DM_GFX_PASS_GMEM=2, DM_GFX_PASS_GMEM_DRAWS=1, DM_GFX_PASS_GMEM_MAX_DRAWS=5 (0 = no upper bound, live), DM_GFX_PASS_GMEM_ATTS=3 (0 = any
//    attachment count, live), DM_GFX_PASS_GMEM_PIXELS=600000. The helper passes that do not end through end_open_pass (end_sysmem) get the
//    barrier too while the mode is > 0; they are created without the self-dependency (Turnip does not check it). Line NVN PERF pass-gmem counts
//    the ended passes by draw count in every mode (also with the switch unset), so the rule can be sized before it is applied.
#ifdef XBG_GSYNC_EARLY
namespace gsync {
int rp_deps=0,disp_runs=0,clear_outside=0,pass_gmem=0;bool gmem_dep=false,inited=false;unsigned gmem_draws=24,gmem_max_draws=0,gmem_atts=0;uint64_t gmem_pixels=921600;   // set by init() (boot), the live ones by ctl::apply
bool post_pending=false,guest_seen=false;   // DM_GFX_DISPATCH_RUNS: a dispatch's closing full barrier not recorded yet; a guest OP_BARRIER since the last dispatch / full barrier
uint64_t work=0,work_at_barrier=~0ull,tail_work=~0ull;   // work: recorded GPU operations (draws, non-draw Commands), never reset; tail_work: work right after the last dispatch
// per window (NVN PERF gpu-sync)
uint64_t fb_all=0,fb_merged=0,begins=0,restarts=0,restart_by[4]{},disp_n=0,disp_adjacent=0,disp_guest=0,disp_skipped=0,disp_flushed=0,
    clear_att_depth=0,out_ds=0,out_color=0,out_refused=0,gmem_left=0,gmem_sysmem=0,gmem_veto_n=0,lean_pre_n=0;
// [passgmem2] NVN PERF pass-gmem: ended passes with >= gmem_pixels pixels by draw count (0, 1, 2-5, 6-23, 24+): passes, pixels, vetoed, attachments, with depth
uint64_t gm_n[5]{},gm_px[5]{},gm_veto[5]{},gm_att[5]{},gm_depth[5]{},gm_small=0,gm_helper=0;
VkFramebuffer last_fb{};unsigned last_op=0;uint32_t cur_w=0,cur_h=0;bool cur_veto=false;
inline void init(){
    if(inited)return;inited=true;
    const char *e=getenv("DM_GFX_RP_DEPS");rp_deps=e?int(strtol(e,nullptr,0))&3:0;
    disp_runs=int(ctl_num("DM_GFX_DISPATCH_RUNS",0));clear_outside=int(ctl_num("DM_GFX_CLEAR_OUTSIDE",0));
    gmem_dep=getenv("DM_GFX_PASS_GMEM")!=nullptr;pass_gmem=gmem_dep?int(ctl_num("DM_GFX_PASS_GMEM",0)):0;
    gmem_draws=unsigned(std::max(0ll,ctl_num("DM_GFX_PASS_GMEM_DRAWS",24)));gmem_pixels=uint64_t(std::max(0ll,ctl_num("DM_GFX_PASS_GMEM_PIXELS",921600)));
    gmem_max_draws=unsigned(std::max(0ll,ctl_num("DM_GFX_PASS_GMEM_MAX_DRAWS",0)));gmem_atts=unsigned(std::max(0ll,ctl_num("DM_GFX_PASS_GMEM_ATTS",0)));
    xbg_logf("NVN gpu-sync: DM_GFX_RP_DEPS=%d (0x1 lean pass start, 0x2 no pass-end dependency) DM_GFX_DISPATCH_RUNS=%d DM_GFX_CLEAR_OUTSIDE=%d DM_GFX_PASS_GMEM=%d "
             "(self-dependency %d; draws>=%u max_draws=%u atts<=%u (0 = no bound) pixels>=%llu; TU_DEBUG=%s TU_AUTOTUNE_ALGO=%s)",rp_deps,disp_runs,clear_outside,pass_gmem,int(gmem_dep),gmem_draws,
             gmem_max_draws,gmem_atts,(unsigned long long)gmem_pixels,getenv("TU_DEBUG")?getenv("TU_DEBUG"):"(unset)",getenv("TU_AUTOTUNE_ALGO")?getenv("TU_AUTOTUNE_ALGO"):"(unset)");
}
// full_barrier: one with no recorded GPU work since the previous one costs nothing more on Turnip (flush bits are emitted at the next draw / blit / dispatch)
inline void barrier_note(){++fb_all;if(work==work_at_barrier)++fb_merged;work_at_barrier=work;guest_seen=false;post_pending=false;}   // a full barrier also is the pending one
// vkCmdBeginRenderPass (begin_pass, lazy_clear_flush, lazy_clear_begin): a pass on the framebuffer the last ended pass used = a split of one pass
inline void on_begin(VkFramebuffer fb,uint32_t w,uint32_t h){
    ++begins;cur_w=w;cur_h=h;cur_veto=false;
    if(fb && fb==last_fb){++restarts;const unsigned o=last_op;const bool draw=o==OP_DRAW || o==OP_DRAW_IDX || o==OP_X_MULTI_DRAW_INDIRECT || o==OP_X_DRAW_CALL || o==OP_X_DRAW_INDIRECT || o==62;
        ++restart_by[o==60?0:draw?1:(o==OP_CLEAR_COLOR || o==OP_CLEAR_DS || o==OP_X_TYPED_CLEAR)?2:3];}   // 60 = slot / chunk cut (submit_slots), 62 = a writeback draw
}
// Defined in the XBG_GSYNC_LATE part.
uint32_t rp_deps_make(const VkSubpassDependency in[2],bool has_depth,VkSubpassDependency out[3]);
void on_end(VkCommandBuffer cmd,VkFramebuffer fb,uint32_t draws,bool depth_attached,uint32_t atts);
void end_sysmem(VkCommandBuffer cmd);
bool clear_outside_try();
void report(double f);
}
#endif

#ifdef XBG_GSYNC_LATE
namespace gsync {
uint32_t rp_deps_make(const VkSubpassDependency in[2],bool has_depth,VkSubpassDependency out[3]){
    init();uint32_t n=0;VkSubpassDependency d0=in[0];
    if(rp_deps&1){
        d0.srcStageMask=VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT;d0.srcAccessMask=VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT|VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        d0.dstStageMask=VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT|VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    }
    // without the end dependency nothing invalidates the texture cache between the pass that wrote a depth image and a later pass that samples it
    // through prepare_read's depth-feedback shortcut (no barrier there): such a pass makes them visible to shader reads at its start
    if((rp_deps&2) && has_depth){d0.dstStageMask|=VK_PIPELINE_STAGE_VERTEX_SHADER_BIT|VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT|VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;d0.dstAccessMask|=VK_ACCESS_SHADER_READ_BIT;}
    out[n++]=d0;
    if(!(rp_deps&2))out[n++]=in[1];
    if(gmem_dep)out[n++]={0,0,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,0,0,0};
    return n;
}
// DM_GFX_RP_DEPS bit 0x1: storage-image writes of draws are not in the lean start dependency (it orders attachment writes only)
inline void lean_pre(const Pass &p,VkCommandBuffer cmd){
    if(!(rp_deps&1))return;
    for(Image *im:p.images)if(im->storage_write>barrier_seq){full_barrier(cmd);++lean_pre_n;return;}
}
void on_end(VkCommandBuffer cmd,VkFramebuffer fb,uint32_t draws,bool depth_attached,uint32_t atts){
    last_fb=fb;last_op=cur_op;
    const uint64_t px=uint64_t(cur_w)*cur_h;
    if(px>=gmem_pixels){const unsigned k=draws==0?0:draws==1?1:draws<=5?2:draws<=23?3:4;++gm_n[k];gm_px[k]+=px;gm_att[k]+=atts;if(cur_veto)++gm_veto[k];if(depth_attached)++gm_depth[k];}
    else ++gm_small;
    if(!gmem_dep || pass_gmem<=0)return;
    const bool big=draws>=gmem_draws && (!gmem_max_draws || draws<=gmem_max_draws) && (!gmem_atts || atts<=gmem_atts) && px>=gmem_pixels && (pass_gmem>=2 || depth_attached);
    if(cur_veto)++gmem_veto_n;
    if(big && !cur_veto){++gmem_left;return;}
    vkrec::CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,0,0,nullptr,0,nullptr,0,nullptr);++gmem_sysmem;
}
// [passgmem2] A helper pass that does not end through end_open_pass: always sysmem while the per-pass choice is applied (with TU_DEBUG=gmem it would be GMEM)
void end_sysmem(VkCommandBuffer cmd){
    if(!gmem_dep || pass_gmem<=0)return;
    vkrec::CmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,0,0,nullptr,0,nullptr,0,nullptr);++gm_helper;
}
// end_open_pass with lazy_pending: the clear-only pass outside a render pass (see DM_GFX_CLEAR_OUTSIDE); false = the former lazy_clear_flush
bool clear_outside_try(){
    if(clear_outside<=0 || lzc.clears.empty() || !open_pass.cmd)return false;
    struct Op{Image *im;VkImageSubresourceRange r;const VkClearAttachment *a;};Op ops[9];unsigned n=0;
    for(const auto &a:lzc.clears){
        const bool color=(a.aspectMask&VK_IMAGE_ASPECT_COLOR_BIT)!=0;uint32_t k=lzc.colors;
        if(color){if(clear_outside<2 || a.colorAttachment>=8){++out_refused;return false;}k=lzc.slot_att[a.colorAttachment];}else if(!lzc.depth){++out_refused;return false;}
        if(k>=lzc.pass.images.size() || n>=9){++out_refused;return false;}
        Image *im=lzc.pass.images[k];const uint32_t lvl=lzc.pass.att_level[k];
        if(!im || !(im->usage&VK_IMAGE_USAGE_TRANSFER_DST_BIT) || im->layout!=VK_IMAGE_LAYOUT_GENERAL || im->depth>1 || lvl>=im->levels || std::max(1u,im->width>>lvl)!=lzc.pass.width || std::max(1u,im->height>>lvl)!=lzc.pass.height
           || (color && lzc.pass.att_fmt[k]!=im->fmt) || (!color && !(im->aspects&(VK_IMAGE_ASPECT_DEPTH_BIT|VK_IMAGE_ASPECT_STENCIL_BIT)))){++out_refused;return false;}
        ops[n++]={im,{a.aspectMask&im->aspects,lvl,1,lzc.pass.att_layer[k],1},&a};
    }
    VkCommandBuffer cmd=open_pass.cmd;lazy_pending=false;full_barrier(cmd);
    for(unsigned i=0;i<n;i++){const Op &o=ops[i];
        if(o.a->aspectMask&VK_IMAGE_ASPECT_COLOR_BIT){vkrec::CmdClearColorImage(cmd,o.im->image,VK_IMAGE_LAYOUT_GENERAL,&o.a->clearValue.color,1,&o.r);++out_color;}
        else{vkrec::CmdClearDepthStencilImage(cmd,o.im->image,VK_IMAGE_LAYOUT_GENERAL,&o.a->clearValue.depthStencil,1,&o.r);++out_ds;}}
    ++work;full_barrier(cmd);return true;
}
// dispatch(): before its Commands. True = record it without the opening full barrier (DM_GFX_DISPATCH_RUNS).
bool dispatch_pre(bool excluded){
    ++disp_n;const bool adjacent=work==tail_work;
    if(adjacent){++disp_adjacent;if(guest_seen)++disp_guest;}
    bool skip=false;
    if(post_pending){post_pending=false;
        if(disp_runs>0 && adjacent && !guest_seen && !excluded){skip=true;++disp_skipped;}
        else{end_open_pass();full_barrier(recording_slot().cmd);++disp_flushed;}}
    guest_seen=false;return skip;
}
// dispatch(): in place of c.finish(). The closing barrier becomes pending under DM_GFX_DISPATCH_RUNS. lazy2: a DM_GFX_DISPATCH_LAZY=2 dispatch (no
// closing barrier of its own); skipped: dispatch_pre left out its opening barrier, so the previous dispatch's pending barrier is carried on.
void dispatch_post(Commands &c,Descriptors &d,bool excluded,bool lazy2,bool skipped){
    if(lazy2 && skipped)post_pending=true;
    else if(disp_runs>0 && !excluded && !lazy2){c.lazy=true;post_pending=true;
        if(d.needs_writeback()){storage_unbarriered=true;for(auto &v:d.written)storage_dirty.push_back({v.first.first,v.first.first+v.first.second});
            if(storage_dirty.size()>4096)storage_dirty.clear(),storage_dirty.push_back({0,UINT64_MAX});last_writer="cs-run";cs_unbarriered=true;}}
    c.finish();tail_work=work;
}
void report(double f){
    init();
    xbg_logf("NVN PERF gpu-sync per_frame full_barriers=%.1f merged=%.1f drains=%.1f pass_begins=%.1f same_fb_restarts=%.1f (cut %.1f, draw %.1f, clear %.1f, other %.1f) lean_pre=%.1f "
             "dispatches=%.1f adjacent=%.1f guest_between=%.1f runs skipped=%.1f flushed=%.1f clear_att_depth=%.1f outside ds=%.1f color=%.1f refused=%.1f gmem left=%.1f sysmem=%.1f veto=%.1f "
             "| rp_deps=%d runs=%d clear_outside=%d pass_gmem=%d",
             fb_all/f,fb_merged/f,(fb_all-fb_merged)/f,begins/f,restarts/f,restart_by[0]/f,restart_by[1]/f,restart_by[2]/f,restart_by[3]/f,lean_pre_n/f,
             disp_n/f,disp_adjacent/f,disp_guest/f,disp_skipped/f,disp_flushed/f,clear_att_depth/f,out_ds/f,out_color/f,out_refused/f,gmem_left/f,gmem_sysmem/f,gmem_veto_n/f,
             rp_deps,disp_runs,clear_outside,pass_gmem);
    {char b[640];int n=0;static const char *const nm[5]={"0","1","2-5","6-23","24+"};
        for(int k=0;k<5;k++)n+=snprintf(b+n,sizeof b-size_t(n)," | %s: %.1f passes %.2f Mpx veto %.1f atts %.1f depth %.1f",nm[k],gm_n[k]/f,gm_px[k]/f/1e6,gm_veto[k]/f,gm_n[k]?double(gm_att[k])/gm_n[k]:0.0,gm_depth[k]/f);
        xbg_logf("NVN PERF pass-gmem per_frame passes with >=%llu px by draws%s | smaller %.1f helper_sysmem %.1f | mode=%d self_dep=%d rule draws %u..%u atts<=%u (0 = no bound) left=%.1f sysmem=%.1f",
                 (unsigned long long)gmem_pixels,b,gm_small/f,gm_helper/f,pass_gmem,int(gmem_dep),gmem_draws,gmem_max_draws,gmem_atts,gmem_left/f,gmem_sysmem/f);}
    fb_all=fb_merged=begins=restarts=disp_n=disp_adjacent=disp_guest=disp_skipped=disp_flushed=clear_att_depth=out_ds=out_color=out_refused=gmem_left=gmem_sysmem=gmem_veto_n=lean_pre_n=0;
    for(auto &r:restart_by)r=0;
    for(int k=0;k<5;k++)gm_n[k]=gm_px[k]=gm_veto[k]=gm_att[k]=gm_depth[k]=0;
    gm_small=gm_helper=0;
}
}
#endif
