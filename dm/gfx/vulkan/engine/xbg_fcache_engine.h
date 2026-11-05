// [ETERNAL fcache] DM_GFX_FCACHE: frame-to-frame translation cache of draw() / descriptors() (RAM for CPU). Textually included by
// xbg_game.cpp right before descriptors() (needs State, DescMemo, memogen, the snapshot / image helpers); not a standalone header. The
// pure parts (digest, tokens, table) are xbg_fcache_core.h with a host test.
//
// What it is. The game records nearly the same draws every frame. A draw's translation splits into
//  (a) work that is a pure function of the draw's NVN state: the graphics pipeline (pipeline memo key -> VkPipeline, vertex binding
//      list), the descriptor memo key (memogen record / key walk), the memo lookup, the dynamic-buffer variant search (base entry stale
//      -> vsuf -> vfront / key2 find, ~2700 a frame in a level), the shaders' storage-image test;
//  (b) work that depends on guest memory content or on the GPU hazard state at this moment and must run for every draw: bindless sync /
//      residency requests, uniform / vertex / index / storage snapshots (or their zero-copy views and pins), the UBO-handle peeks of
//      sources 9/10/11, the entry's dynamic-buffer check against those snapshots, the image revision / texel / storage / feedback
//      checks, get_image + prepare_read (layout transitions, read breaks), storage-image write marks, render pass begin / end, occlusion
//      queries, conditional rendering, the bind cache and every vkCmd, writebacks.
// A plan keeps the results of (a) per state key; a draw whose key matches replays them and still runs all of (b).
//
// Key (path independent). fcc::Digest over State [0, restart_eff) as 8-byte words, XOR of per-word hashes in two 64-bit lanes, kept
// incrementally: execute()'s state handlers mark the bytes they wrote (FC_MARK), the draw flushes the dirty 64-byte blocks against a
// shadow copy. Out of the digest: shader[] (written outside execute: async-pipe resolve, GS pass-through / bypass; mixed in at the draw
// instead), vb[] (addresses and sizes of vertex buffers: the plan holds no vertex buffer, the snapshots use the current ranges), the
// texture / sampler pool structs (mixed in at the draw as the memo key reads them: pool->mem, off, n), copy strides (copies only),
// restart_eff / count_samples / samples_passed (derived / occlusion). Mixed in at the draw: shader[0..4] after the prologue, pools, depth
// format, prim / index type / indirect, the mode. Bit 0x8 also leaves the UBO addresses out (sizes stay): a plan whose memo key holds
// UBO addresses (memogen full stages) then compares those slots itself, and dynamic UBOs must still be bound (address != 0).
// An audit every 1024 lookups (every verify check too) compares the whole tracked state with the shadow: a write without FC_MARK is
// logged ("NVN fcache audit") and drops every plan (epoch).
//
// Hit, pipeline part (bit 0x1). Taken where draw()'s DM_GFX_DRAW_FAST block would run (same conditions). Valid when the pipeline
// generation (pipe_gen: bumped wherever pipeline_objects destroys a pipeline) is unchanged and the non-state part of the pipeline memo
// key equals this draw's: layout definition, pass definition, render pass, pipeline layout, samples, active colours. The state part of
// that key is in the digest, so this is exactly the pipeline memo's own condition. Replays: VkPipeline, vertex binding list, zero
// binding, restart_eff. Skips pipe_memo_fill / memcmp / POD map find and the shader-input loop.
// Hit, descriptor part (bit 0x2). In descriptors() after bindless::sync / fb_begin (they run as always). Per slot (the memo is per slot)
// the plan holds the DescMemo the last full hit used (base entry or dynamic-buffer variant) behind a liveness token (FcTok in DescMemo:
// erase / clear / slot memo drop releases it), plus the memogen record's dynamic UBO list and UBO-handle reads with their values.
// Replays the lookup: handles are peeked again and must equal the stored ones; the dynamic UBOs are snapshotted (uniform_snapshot) and
// the entry's dynamic check must pass with them (same VkBuffers; support / driver blocks the same); a variant must be current (vgen);
// then exactly descriptors()'s hit body: image revision checks (when memo_check_gen moved), texel residents, persistent storage
// re-snapshots, feedback reads, get_image + prepare_read per image, storage-image marks, out = entry / set / layout / offsets. Any
// failure falls back to the full descriptors() before anything of the hit body was recorded. Not taken: compute, capture, provenance,
// UI shift (g_ui_moff), STAGE_SETS=3, pushed sets, a record with a non-dynamic driver block in its key (rawm: the key holds generation
// counters, the entry belongs to that one moment).
// Bit 0x4: the shaders' storage-image test at the end of draw().
//
// DM_GFX_FCACHE_VERIFY=N: every Nth draw whose plan has both parts runs the full path instead and compares: the pipeline (handle,
// bindings, zero binding, restart_eff) and the descriptors (entry layout, pipeline layout, dynamic offsets: bad; another set with the
// same template payload: alt_eq; another set otherwise: alt). A bad result is logged ("【红】NVN fcache verify") and drops that part.
// Both switches are live through DM_CTL (applied at the next guest submit); any other live switch drops all plans.
// Memory: one fixed table sized from DM_GFX_FCACHE_MB (default 16 MB, 1..256; ~460 B a plan -> 32768 plans at 16 MB, 2-way sets with an LRU
// victim, never grown), per-plan lists bounded by a draw's dynamic UBOs / handle reads; nothing else is kept (the memo entries and pipelines
// are the engine's own). NVN PERF fcache mem_mb counts table + lists + tokens + digest.
// NVN PERF fcache: per frame lookups / hits / misses by reason, stores, plans; on profiled frames the ns per draw of descriptors_stable
// and of the pipeline block for plan hits, full-path memo hits and full-path builds, the lookup (key) ns, and saved_ms = what plan hits
// saved against full-path memo hits, net of the lookups.
namespace fcache{
fcc::Digest dg;
struct BlRec{const xbg_shader_binding *b;const Shader *sh;uint8_t ns,kind;uint64_t v0,v1;};
struct DynRec{uint64_t order;uint32_t bytes;uint8_t ns,slot;};
struct DescRef{DescMemo *m=nullptr;uint32_t tok=0;uint64_t uid=0;};
struct Plan{uint64_t ka=0,kb=0,ep=0,used=0;
    bool pipe_ok=false;uint64_t pgen=0;const void *ldef=nullptr,*pdef=nullptr;VkRenderPass pass=VK_NULL_HANDLE;VkPipelineLayout pl=VK_NULL_HANDLE;uint32_t samples=0,colors=0,restart_eff=0;
    VkPipeline pipe=VK_NULL_HANDLE;uint8_t nb=0;int8_t zero=-1;VkVertexInputBindingDescription b[16];
    int8_t simg=-1;
    bool desc_ok=false,dyn_ok=false;uint8_t full=0;std::vector<DynRec> dyn;std::vector<BlRec> bl;std::vector<NVNbufferRange> ubfull;DescRef desc[slot_max];
    void reset(){pipe_ok=false;pgen=0;pipe=VK_NULL_HANDLE;nb=0;zero=-1;simg=-1;desc_ok=false;dyn_ok=false;full=0;dyn.clear();bl.clear();ubfull.clear();for(auto &d:desc)d=DescRef{};}};
fcc::Table<Plan> table;Plan *cur=nullptr;bool cur_verify=false,served_desc=false,full_hit=false;uint64_t now=0,vtick=0,since_audit=0;
DescMemo *last_m=nullptr;   // the entry the full path's hit used in this draw (verify)
struct Pred{bool on=false,hit=false;const LayoutEntry *entry=nullptr;VkDescriptorSet set=VK_NULL_HANDLE;VkPipelineLayout pl=VK_NULL_HANDLE;std::vector<uint32_t> offs;std::vector<DescEntry> pay;bool pay_ok=false;} pred;
struct Counters{uint64_t draws=0,inel=0,lookups=0,found=0,created=0,pipe_hit=0,pipe_none=0,pipe_gen=0,pipe_val=0,stores_pipe=0,
    desc_hit=0,desc_none=0,desc_dead=0,desc_push=0,desc_bl=0,desc_ful=0,desc_dyn=0,desc_vgen=0,desc_rec=0,desc_inel=0,desc_abandon=0,desc_rawm=0,stores_desc=0,simg_hits=0,
    vchecks=0,vbad_pipe=0,vbad_desc=0,valt_eq=0,valt=0,vpred_miss=0,audits=0,audit_bad=0;} c;
uint64_t ns_desc[3]={},n_desc[3]={},ns_pipe[3]={},n_pipe[3]={},ns_key=0,n_key=0;   // [0] plan hit, [1] full path memo hit (pipeline: DRAW_FAST hit), [2] full path build (pipeline: slow block)
uint64_t vbad_total=0,audit_bad_total=0;
// Memory: the table is a fixed array (2-way sets, LRU victim), sized once from DM_GFX_FCACHE_MB (default 16, clamped 1..256) and never grown;
// per-plan lists keep their capacity across reuse (bounded by a draw's dynamic UBOs / handle reads). NVN PERF fcache counts the bytes.
size_t budget_mb=16;
void table_alloc(){if(table.ready())return;size_t n=1;const size_t want=budget_mb*1048576/sizeof(Plan);while(n*2<=want)n*=2;if(n<1024)n=1024;table.init(n);
    xbg_logf("NVN fcache table %zu plans x %zu B = %.1f MB (DM_GFX_FCACHE_MB=%zu)",n,sizeof(Plan),double(n*sizeof(Plan))/1048576.0,budget_mb);}
size_t bytes_now(){size_t b=table.v.size()*sizeof(Plan);for(auto &p:table.v)b+=p.dyn.capacity()*sizeof(DynRec)+p.bl.capacity()*sizeof(BlRec)+p.ubfull.capacity()*sizeof(NVNbufferRange);
    return b+tokens.uid.capacity()*8+tokens.free_.capacity()*4+dg.nw*8;}
void setup(){
    static_assert(offsetof(State,shader)%8==0 && offsetof(State,ub)%8==0 && offsetof(State,vb)%8==0 && offsetof(State,texture_pool)%8==0 && offsetof(State,copy_stride)%8==0,"fcache: State word boundaries");
    static_assert(sizeof(NVNbufferRange)==16 && offsetof(NVNbufferRange,address)==0,"fcache: NVNbufferRange layout");
    dg.init(&state,offsetof(State,restart_eff));
    dg.set_kind(offsetof(State,shader),sizeof state.shader,0);dg.set_kind(offsetof(State,vb),sizeof state.vb,0);
    dg.set_kind(offsetof(State,texture_pool),sizeof state.texture_pool,0);dg.set_kind(offsetof(State,sampler_pool),sizeof state.sampler_pool,0);
    dg.set_kind(offsetof(State,copy_stride),sizeof state.copy_stride+sizeof state.copy_image_stride,0);
    for(unsigned st=0;st<6;st++)for(unsigned i=0;i<16;i++)dg.set_kind(offsetof(State,ub)+(st*16+i)*sizeof(NVNbufferRange),8,2);   // UBO address words (class 2)
}
void init(){if(mode>=0)return;setup();budget_mb=size_t(std::clamp(ctl_num("DM_GFX_FCACHE_MB",16),1ll,256ll));mode=int(std::clamp(ctl_num("DM_GFX_FCACHE",0),0ll,15ll));verify=int(std::max(0ll,ctl_num("DM_GFX_FCACHE_VERIFY",0)));
    dg.set_track(mode&8?1:3);dg.mark_all();if(mode>0)table_alloc();
    xbg_logf("NVN fcache DM_GFX_FCACHE=%#x (1 pipeline, 2 descriptors, 4 storage-image test, 8 UBO addresses out of the key) DM_GFX_FCACHE_VERIFY=%d (live via DM_CTL; %zu tracked state words)",mode,verify,dg.nw);}
// DM_CTL (translation thread, at a guest submit)
const char *live(long long n){init();const int was=mode;mode=int(std::clamp(n,0ll,15ll));if(mode>0)table_alloc();dg.set_track(mode&8?1:3);if(mode>0 && was<=0)dg.mark_all();++epoch;
    return mode?"applied, plans dropped":"applied (off)";}
void live_verify(long long n){init();verify=int(std::max(0ll,n));vtick=0;}
// The engine reset the whole State (init): rebuild the digest at the next draw, drop the plans.
void state_reset(){dg.mark_all();++epoch;}
#define FC_MARK(p,n) do{if(fcache::mode>0)fcache::dg.mark((p),(n));}while(0)
void audit(){++c.audits;size_t first=0;const size_t bad=dg.audit(true,&first);if(!bad)return;++c.audit_bad;++audit_bad_total;++epoch;
    if(audit_bad_total<=8)xbg_logf("【红】NVN fcache audit: %zu tracked state words changed without FC_MARK (first at State byte %zu): every plan dropped",bad,first*8);}
inline void make_key(int prim,const p_draw_idx *indexed,bool gi,uint64_t &ka,uint64_t &kb){
    dg.flush();if(++since_audit>=1024 || cur_verify){since_audit=0;audit();}
    ka=dg.a;kb=dg.b;auto mix=[&](uint64_t v){ka=(ka^v)*0x100000001B3ull;ka^=ka>>29;kb=(kb+v)*0x9E3779B97F4A7C15ull;kb^=kb>>31;};
    for(unsigned st=0;st<5;st++)mix(uint64_t(uintptr_t(state.shader[st])));
    mix(state.texture_pool.pool?uint64_t(uintptr_t(state.texture_pool.pool->mem)):0);mix(uint64_t(state.texture_pool.off));mix(uint64_t(uint32_t(state.texture_pool.n)));
    mix(state.sampler_pool.pool?uint64_t(uintptr_t(state.sampler_pool.pool->mem)):0);mix(uint64_t(state.sampler_pool.off));mix(uint64_t(uint32_t(state.sampler_pool.n)));
    mix(state.rt.depth?uint64_t(state.rt.depth->d.format):0);
    mix(uint64_t(uint32_t(prim))|(indexed?uint64_t(uint32_t(1+indexed->itype))<<32:0)|(gi?1ull<<40:0));mix(uint64_t(mode));}
// draw(): the plan of this draw for its duration (after the prologue: GS bypass / pass-through and the async-pipe resolve are done)
struct Draw{bool on=false;
    Draw(int prim,const p_draw_idx *indexed,bool gi){served_desc=full_hit=false;last_m=nullptr;pred.on=false;if(mode<0)init();
        if(mode<=0 || cur)return;++c.draws;
        if(capture.active || draw_log_fp || provenance_file){++c.inel;return;}
        const uint64_t t0=perf_clock();uint64_t ka,kb;cur_verify=false;make_key(prim,indexed,gi,ka,kb);++c.lookups;
        Plan *p=table.find(ka,kb,epoch);if(p)++c.found;else{p=&table.insert(ka,kb,epoch,now);++c.created;}
        p->used=++now;cur=p;on=true;
        if(verify>0 && p->pipe_ok && p->desc_ok && ++vtick%uint64_t(verify)==0){cur_verify=true;++c.vchecks;audit();}
        if(t0){ns_key+=perf_clock()-t0;++n_key;}}
    ~Draw(){if(on){cur=nullptr;cur_verify=false;pred.on=false;}}};
// ---- pipeline part (the DRAW_FAST block's conditions are checked by the caller) ----
inline bool pipe_try(const void *ldef,const void *pdef,VkRenderPass pass,VkPipelineLayout pl,VkSampleCountFlagBits samples,uint32_t colors){
    Plan *p=cur;if(!p || !(mode&1) || cur_verify)return false;
    if(!p->pipe_ok){++c.pipe_none;return false;}
    if(p->pgen!=pipe_gen){++c.pipe_gen;p->pipe_ok=false;return false;}
    if(p->ldef!=ldef || p->pdef!=pdef || p->pass!=pass || p->pl!=pl || p->samples!=uint32_t(samples) || p->colors!=colors){++c.pipe_val;return false;}
    ++c.pipe_hit;return true;}
// After the pipeline section of a draw that did not take the plan: verify (if this draw checks) and store.
void pipe_after(const void *ldef,const void *pdef,VkRenderPass pass,VkPipelineLayout pl,VkSampleCountFlagBits samples,uint32_t colors,VkPipeline pipe,bool transient,
                const std::vector<VkVertexInputBindingDescription> &b,int zero,uint32_t re){
    Plan *p=cur;if(!p || !(mode&1) || !pipe || transient || b.size()>16)return;
    if(cur_verify && p->pipe_ok && p->pgen==pipe_gen && p->ldef==ldef && p->pdef==pdef && p->pass==pass && p->pl==pl && p->samples==uint32_t(samples) && p->colors==colors){
        bool same=p->pipe==pipe && p->nb==b.size() && p->zero==zero && p->restart_eff==re;for(size_t i=0;same && i<b.size();i++)same=!memcmp(&p->b[i],&b[i],sizeof b[i]);
        if(!same){++c.vbad_pipe;++vbad_total;if(vbad_total<=8)xbg_logf("【红】NVN fcache verify: pipeline differs (plan %p nb %u zero %d re %u, full %p nb %zu zero %d re %u) vs=%s ps=%s",(void*)p->pipe,unsigned(p->nb),int(p->zero),p->restart_eff,(void*)pipe,b.size(),zero,re,
            state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-");}}
    p->ldef=ldef;p->pdef=pdef;p->pass=pass;p->pl=pl;p->samples=uint32_t(samples);p->colors=colors;p->pipe=pipe;p->nb=uint8_t(b.size());for(size_t i=0;i<b.size();i++)p->b[i]=b[i];
    p->zero=int8_t(zero);p->restart_eff=re;p->pgen=pipe_gen;p->pipe_ok=true;++c.stores_pipe;}
// ---- storage-image test (bit 0x4): -1 unknown ----
inline int simg(){Plan *p=cur;if(!p || !(mode&4) || cur_verify || p->simg<0)return -1;++c.simg_hits;return p->simg;}
inline void simg_store(bool v){if(cur && (mode&4))cur->simg=int8_t(v);}
// ---- descriptor part ----
// descriptors()'s hit return (full path): remember the entry for this slot with the record's dynamic list and handle reads.
void note_desc(DescMemo &m,const memogen::Rec *rec,bool hpush){
    full_hit=true;Plan *p=cur;if(!p || in_descriptors!=1)return;last_m=&m;if(!(mode&2) || hpush || !rec)return;
    if(rec->rawm){p->desc_ok=false;++c.desc_rawm;return;}
    for(unsigned st=0;st<5;st++)if(rec->sh[st]!=state.shader[st])return;   // not this draw's record (cannot happen: it was just matched or stored)
    p->dyn.clear();for(auto &d:rec->dyn)p->dyn.push_back({d.order,d.bytes,d.ns,d.slot});std::sort(p->dyn.begin(),p->dyn.end(),[](const DynRec &a,const DynRec &b){return a.order<b.order;});
    p->bl.clear();for(auto &b:rec->bl){if(b.at+(b.kind?1u:0u)>=rec->key.size()){p->desc_ok=false;return;}p->bl.push_back({b.b,b.sh,b.ns,b.kind,rec->key[b.at],b.kind?rec->key[b.at+1]:0});}
    p->dyn_ok=rec->dyn_ok;p->full=rec->full;p->ubfull.clear();
    if(mode&8)for(unsigned st=0;st<5;st++)if((p->full>>st)&1){const unsigned ns=nvn_stage[st];p->ubfull.insert(p->ubfull.end(),state.ub[ns],state.ub[ns]+16);}
    if(!m.fct.i){uint64_t u;m.fct.i=tokens.acquire(u);}
    DescRef &r=p->desc[slot_index];r.m=&m;r.tok=m.fct.i;r.uid=tokens.uid[m.fct.i-1];p->desc_ok=true;++c.stores_desc;}
// 0: not taken (descriptors() goes on as before), 1: out filled from the plan, 2: a submission inside (DESC_ABANDON: descriptors() returns)
int desc_try(Descriptors &out,Commands &commands,bool compute){
    Plan *p=cur;if(!p || !(mode&2) || compute || in_descriptors!=1)return 0;
    if(!p->desc_ok){++c.desc_none;return 0;}
    if(!desc_memo_enabled || capture.active || provenance_file || g_ui_moff!=0 || stagesets::ps()){++c.desc_inel;return 0;}
    memo_check_epoch();   // may drop the slot's memo (tokens die with it)
    DescRef &r=p->desc[slot_index];if(!r.m){++c.desc_none;return 0;}
    if(!tokens.alive(r.tok,r.uid)){++c.desc_dead;r=DescRef{};return 0;}
    DescMemo &m=*r.m;if(m.entry && m.entry->push){++c.desc_push;return 0;}
    const bool bl_key=!p->bl.empty();if(bl_key)++memo_bl[0];
#ifdef DM_GAME_ETERNAL
    for(const BlRec &b:p->bl){   // the game's UBO words behind sources 9 / 10 / 11 change without a bind: read again, as memogen's fast path does
        if(b.kind==0){uint32_t h=0;const bool rd=bindless::ubo_handle_peek(b.ns,*b.b,h);++memo_bl[3];if((rd?uint64_t(h):(1ull<<63))!=b.v0){++c.desc_bl;return 0;}}
        else{const NVNbufferRange q=bindless::ubo_storage(b.ns,*b.b,b.sh->key.c_str());++memo_bl[4];if(q.address!=b.v0 || q.size!=b.v1){++c.desc_bl;return 0;}}}
#endif
    if(mode&8){size_t k=0;for(unsigned st=0;st<5;st++)if((p->full>>st)&1){const unsigned ns=nvn_stage[st];if(k+16>p->ubfull.size() || memcmp(state.ub[ns],&p->ubfull[k],16*sizeof(NVNbufferRange))){++c.desc_ful;return 0;}k+=16;}}
    memo_dyn_ok=p->dyn_ok;
    static std::vector<std::pair<uint64_t,Buffer>> fresh;fresh.clear();
    for(const DynRec &d:p->dyn){const NVNbufferRange &u=state.ub[d.ns][d.slot];if(!u.address || !u.size){++c.desc_ful;return 0;}fresh.push_back({d.order,uniform_snapshot(u.address,std::min<size_t>(u.size,d.bytes?d.bytes:65536))});}
    if(DESC_ABANDON(out)){++c.desc_abandon;return 2;}
    if(ab_off("descreserve")){++c.desc_inel;return 0;}
    out.buffers.reserve(m.reserve+(descfast::on(descfast::VFRONT|descfast::VCLONE)?48:0));   // room for keep() below and draw()'s vertex / index buffers (descriptors()'s hit)
    static std::vector<uint32_t> offsets;offsets.clear();size_t fi=0;
    for(auto &d:m.dyn){if(!d.uniform){
            if(d.src==XBG_SOURCE_SUPPORT || d.src==XBG_SOURCE_DRIVER0 || d.src==XBG_SOURCE_DRIVER2){Buffer &blk=d.src==XBG_SOURCE_SUPPORT?support_block():driver_block(d.ns,d.bank);if(blk.buffer!=d.buffer){++c.desc_dyn;return 0;}out.keep(blk);offsets.push_back(uint32_t(blk.offset));}
            else offsets.push_back(d.offset);continue;}
        if(fi>=fresh.size() || fresh[fi].first!=d.order || fresh[fi].second.buffer!=d.buffer){++c.desc_dyn;return 0;}offsets.push_back(uint32_t(fresh[fi].second.offset));++fi;}
    if(fi!=fresh.size()){++c.desc_dyn;return 0;}
    if(m.vgen && m.vgen!=desc_stream_gen[slot_index]+1){++c.desc_vgen;return 0;}   // a variant older than a stream-chunk trim (as the variant lookups judge it)
    // descriptors()'s hit checks, in its order
    if(m.checked_gen!=memo_check_gen || ab_off("hitgen")){
        for(size_t k=0;k<m.images.size();k++){const auto &cached=m.images[k];const tex_t *t=cached.first;
            if(cached.record->revision!=cached.revision || t->serial!=m.tex_ids[k].first || t->mem!=m.tex_ids[k].second || find_image(t->serial)!=m.images[k].second){++c.desc_rec;return 0;}
            if(m.images[k].second->view_gen!=cached.vgen){++ts::vg_memo;++c.desc_rec;return 0;}}
        m.checked_gen=memo_check_gen;}
    for(auto &tr:m.texel){const tex_t &tt=tr.record->texture;
        if(tr.record->revision!=tr.revision || uint64_t(uintptr_t(tt.mem))!=tr.base || uint64_t(tt.L.size)!=tr.bytes){++c.desc_rec;return 0;}
        TexelResident *rs=texel_acquire(tr.base,tr.bytes,VkFormat(tr.format));if(!rs || rs->gen!=tr.gen){++c.desc_rec;return 0;}++texel_hits;}
    if(m.persistent)for(auto &st:m.stor){snap_site=3;Buffer b=snapshot(st.base,st.bytes,properties.limits.minStorageBufferOffsetAlignment);snap_site=0;
        if(DESC_ABANDON(out)){++c.desc_abandon;return 2;}
        if(b.buffer!=st.buffer || b.offset!=st.offset){++c.desc_rec;return 0;}}
    if(fb_on())for(auto &ti:m.images)if(!ti.storage && fb_written(*ti.second,0,~0u,0,~0u)){++c.desc_rec;return 0;}
    if(cur_verify){pred.on=pred.hit=true;pred.entry=m.entry;pred.set=m.set;pred.pl=m.pipeline_layout;pred.offs=offsets;pred.pay_ok=m.pay_ok;pred.pay=m.payload;return 0;}   // verify: the full path runs, draw() compares
    for(auto &ti:m.images){Image &im=[&]()->Image&{ts::SampledCtx sc(!ti.storage);return get_image(ti.first,true);}();
        if(DESC_ABANDON(out)){++c.desc_abandon;return 2;}
        prepare_read(im,commands.command,ti.storage?1:-1);
        if(ti.storage){storage_images_bound.push_back(&im);im.gpu_written=true;im.storage_write=++write_seq;cpu_visible_mark(im,*ti.first);++memo_simg_hits;}}
    out.entry=m.entry;out.set=m.set;out.pipeline_layout=m.pipeline_layout;out.dynamic_offsets=offsets;
    ++desc_memo_hits;if(bl_key)++memo_bl[1];if(m.vgen)++desc_variant_hits;if(m.persistent)++xmemo_hits;++c.desc_hit;served_desc=true;return 1;}
// verify: was the plan's descriptor result the full path's?
void desc_verify(const Descriptors &d){
    if(!cur || !cur_verify)return;
    if(!pred.on){++c.vpred_miss;return;}
    pred.on=false;
    const bool same=pred.entry==d.entry && pred.pl==d.pipeline_layout && pred.offs==d.dynamic_offsets;
    if(same && pred.set==d.set)return;
    if(same){bool eq=last_m && last_m->set==d.set && pred.pay_ok && last_m->pay_ok && pred.pay.size()==last_m->payload.size() && (pred.pay.empty() || !memcmp(pred.pay.data(),last_m->payload.data(),pred.pay.size()*sizeof(DescEntry)));
        if(eq)++c.valt_eq;else ++c.valt;return;}
    ++c.vbad_desc;++vbad_total;cur->desc_ok=false;
    if(vbad_total<=8)xbg_logf("【红】NVN fcache verify: descriptors differ (entry %p/%p layout %p/%p offsets %zu/%zu set %p/%p) vs=%s ps=%s",(const void*)pred.entry,(const void*)d.entry,(void*)pred.pl,(void*)d.pipeline_layout,pred.offs.size(),d.dynamic_offsets.size(),(void*)pred.set,(void*)d.set,
        state.shader[0]?state.shader[0]->key.c_str():"-",state.shader[4]?state.shader[4]->key.c_str():"-");}
inline void time_desc(uint64_t ns){if(!ns)return;const int k=served_desc?0:full_hit?1:2;ns_desc[k]+=ns;++n_desc[k];}
inline void time_pipe(uint64_t ns,bool plan,bool fast){if(!ns)return;const int k=plan?0:fast?1:2;ns_pipe[k]+=ns;++n_pipe[k];}
void report(double f){
    init();if(!f)return;
    auto avg=[](uint64_t ns,uint64_t n){return n?double(ns)/double(n):0.0;};
    const double dh=avg(ns_desc[0],n_desc[0]),df=avg(ns_desc[1],n_desc[1]),db=avg(ns_desc[2],n_desc[2]),ph=avg(ns_pipe[0],n_pipe[0]),pf=avg(ns_pipe[1],n_pipe[1]),pb=avg(ns_pipe[2],n_pipe[2]),kn=avg(ns_key,n_key);
    const double sd=(n_desc[0] && n_desc[1])?(df-dh)*double(c.desc_hit)/f/1e6:0,sp=(n_pipe[0] && n_pipe[1])?(pf-ph)*double(c.pipe_hit)/f/1e6:0,sk=kn*double(c.lookups)/f/1e6;
    size_t plans=0;if(table.ready())for(auto &p:table.v)if(p.ep==epoch)++plans;
    xbg_logf("NVN PERF fcache mode=%#x verify=%d per_frame draws=%.1f inel=%.1f lookups=%.1f found=%.1f new=%.1f | pipe hits=%.1f none=%.1f gen=%.1f val=%.1f stores=%.1f | desc hits=%.1f none=%.1f dead=%.1f push=%.1f bl=%.1f ubo=%.1f dyn=%.1f vgen=%.1f rec=%.1f inel=%.1f abandon=%.1f rawm=%.1f stores=%.1f | simg=%.1f | plans=%zu evict=%llu tokens=%llu mem_mb=%.1f | ns/draw desc plan=%.0f full_hit=%.0f build=%.0f (n %llu/%llu/%llu) pipe plan=%.0f fast=%.0f slow=%.0f key=%.0f | saved_ms desc=%.2f pipe=%.2f key=-%.2f net=%.2f | verify checks=%llu bad pipe=%llu desc=%llu alt_eq=%llu alt=%llu pred_miss=%llu | audits=%llu bad=%llu | digest marks=%.1f words=%.1f changed=%.1f rebuilds=%llu",
        mode,verify,c.draws/f,c.inel/f,c.lookups/f,c.found/f,c.created/f,c.pipe_hit/f,c.pipe_none/f,c.pipe_gen/f,c.pipe_val/f,c.stores_pipe/f,
        c.desc_hit/f,c.desc_none/f,c.desc_dead/f,c.desc_push/f,c.desc_bl/f,c.desc_ful/f,c.desc_dyn/f,c.desc_vgen/f,c.desc_rec/f,c.desc_inel/f,c.desc_abandon/f,c.desc_rawm/f,c.stores_desc/f,c.simg_hits/f,
        plans,(unsigned long long)table.evictions,(unsigned long long)tokens.live,double(bytes_now())/1048576.0,dh,df,db,(unsigned long long)n_desc[0],(unsigned long long)n_desc[1],(unsigned long long)n_desc[2],ph,pf,pb,kn,sd,sp,sk,sd+sp-sk,
        (unsigned long long)c.vchecks,(unsigned long long)c.vbad_pipe,(unsigned long long)c.vbad_desc,(unsigned long long)c.valt_eq,(unsigned long long)c.valt,(unsigned long long)c.vpred_miss,(unsigned long long)c.audits,(unsigned long long)c.audit_bad,
        dg.marks/f,dg.flushed_words/f,dg.changed_words/f,(unsigned long long)dg.full_rebuilds);
    c=Counters{};for(int k=0;k<3;k++){ns_desc[k]=n_desc[k]=ns_pipe[k]=n_pipe[k]=0;}ns_key=n_key=0;dg.marks=dg.flushed_words=dg.changed_words=0;table.evictions=0;}
} // namespace fcache
