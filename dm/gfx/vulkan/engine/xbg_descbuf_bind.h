// [ETERNAL descbuf] DM_GFX_DESC_BUF, the draw-side bind (needs BindCache; included next to xbg_dynall.h) and the PERF line. See xbg_descbuf.h.
// A draw of a descriptor-buffer tuple (Descriptors::push with entry->db): the payload goes into a new ring block unless it equals the last block of this
// command buffer (same layout, same payload, same heap region: nothing recorded). The command buffer binds its ring chunk + the heap once (again when the
// ring opens another chunk, and when a pool draw finds the heap missing at index 1: it did not exist yet when a non-pool draw bound the buffers); set 0
// (and set 1 when the layout or region changed) gets its offsets. Through vkrec::CmdCall, so DM_GFX_RECORD_THREAD keeps
// the order. Other set binds of this command buffer (classic draws, helpers, a new command buffer) clear push_l / reset the bind cache: then both again.
namespace descbuf{
struct Pk{uint32_t bufs,first,nsets,pad;VkPipelineLayout l;VkDeviceAddress a[2];uint32_t idx[2];VkDeviceSize off[2];};
void exec(VkCommandBuffer c,const void *p){const Pk &k=*static_cast<const Pk*>(p);
    if(k.bufs){VkDescriptorBufferBindingInfoEXT b[2]{};for(int i=0;i<2;i++){b[i].sType=VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT;b[i].address=k.a[i];b[i].usage=VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT|VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;}p_bind(c,2,b);}
    if(k.nsets)p_offs(c,VK_PIPELINE_BIND_POINT_GRAPHICS,k.l,k.first,k.nsets,k.idx,k.off);}
// [ETERNAL descfix] DB2: which buffers / offsets a draw records is dbc::plan (host-tested); the block is built in bc.db_blk and stored once.
void bind(BindCache &bc,VkCommandBuffer cmd,const Descriptors &d){
    const Lay *L=lay_of(d.entry);need(L!=nullptr,"Descriptor-buffer draw without its set-0 layout");need(L->sl.off.size()==d.payload.size(),"Descriptor-buffer payload does not match its layout");
    SlotRing &R=ring(slot_index);const int kind=R.kind;
    const bool pool=d.entry->pool;if(pool)heap_ensure(kind);const unsigned mi=bindless::heap_mode()?0u:slot_index;const VkDeviceSize hoff=pool?region_off(mi):0;
    const size_t n=d.payload.size(),bytes=n*sizeof(DescEntry);++blocks;
    {const Slot &S=slots[slot_index];if(!S.recording || S.cmd!=cmd){++ring_foreign;static unsigned told=0;if(told++<4)xbg_logf("【红】NVN descbuf: a block for command buffer %p, which is not the recording slot %u's (%p, recording %d): this slot's ring is reset at its own retire",(void*)cmd,slot_index,(void*)S.cmd,int(S.recording));}}
    const bool sets_kept=bc.push_l!=VK_NULL_HANDLE,layout_same=bc.push_l==d.pipeline_layout;
    if(!sets_kept)bc.dv_ok[0]=bc.dv_ok[1]=false;   // a classic set bind since (or a new command buffer): the offsets are gone
    // mode 2: the addresses the driver holds for this draw against where its descriptors are (set0: the block's address; 0 = the last block again, validity only)
    auto check=[&](VkDeviceAddress set0){if(mode!=2)return;++bchecks;const Mem &Hk=heaps[kind];
        const bool ok0=bc.dv_ok[0] && (!set0 || bc.dv_set[0]==set0),ok1=!pool || (bc.dv_ok[1] && Hk.buf && bc.dv_set[1]==Hk.dev+hoff);if(ok0 && ok1)return;
        ++bbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify bind: layout %p pool=%d: set 0 at %#llx (valid %d, block at %#llx), set 1 at %#llx (valid %d, heap region at %#llx), buffers %#llx / %#llx%s",(void*)d.pipeline_layout,int(pool),
            (unsigned long long)bc.dv_set[0],int(bc.dv_ok[0]),(unsigned long long)set0,(unsigned long long)bc.dv_set[1],int(bc.dv_ok[1]),(unsigned long long)(Hk.buf?Hk.dev+hoff:0),(unsigned long long)bc.dv_buf[0],(unsigned long long)bc.dv_buf[1],heapbind?"":" (expected: DM_GFX_DESC_BUF_HEAPBIND=0)");};
    if(layout_same && bc.db.bound && bc.db_hoff==hoff && bc.push_p.size()==n && (!bytes || !memcmp(bc.push_p.data(),d.payload.data(),bytes))){   // the same layout: the same pool flag, so set 1 is as the last draw left it
        if(pool && !bc.db.old_heap)++old_wrong;++skipped;++binds_skipped;check(0);return;}
    const dbc::Ring::At a=R.r.alloc(L->size);need(a.chunk!=UINT32_MAX,"Descriptor-buffer block bigger than a ring chunk (DM_GFX_DESC_BUF_RING_KB)");
    std::vector<Mem> &CH=R.chunks[kind];while(CH.size()<=a.chunk){CH.push_back(make_mem(R.r.chunk_bytes,kind?"set-0 ring chunk (uncached)":"set-0 ring chunk",kind));++chunk_made;}
    uint8_t *dst=CH[a.chunk].map+a.off;
    const bool same_l=layout_same && bc.db_have && bc.push_p.size()==n;
    write_block(dst,*L,d.payload.data(),n,bc.db_blk,same_l,same_l?bc.push_p.data():nullptr);
    const Mem &H=heaps[kind];
    const dbc::BindPlan pl=dbc::plan(bc.db,pool,H.buf!=VK_NULL_HANDLE,a.chunk,sets_kept,layout_same,bc.db_hoff==hoff,heapbind);
    if(pl.old_wrong)++old_wrong;if(pool && !pl.heap)++heap_miss;   // heap_miss: set 1 on the ring chunk in THIS run (only with DM_GFX_DESC_BUF_HEAPBIND=0)
    Pk k{};if(pl.rebind){k.bufs=1;k.a[0]=CH[a.chunk].dev;k.a[1]=pl.heap?H.dev:CH[a.chunk].dev;++buf_binds;}   // a new command buffer, another ring chunk, a classic set bind since (push_l null), or the heap missing at index 1
    k.l=d.pipeline_layout;k.first=0;k.nsets=pl.both?2:1;k.idx[0]=0;k.off[0]=a.off;k.idx[1]=1;k.off[1]=hoff;++setoffs;
    if(vkrec::on)vkrec::CmdCall(&exec,cmd,&k,sizeof k);else exec(cmd,&k);
    if(mode==2){if(k.bufs){bc.dv_buf[0]=k.a[0];bc.dv_buf[1]=k.a[1];bc.dv_ok[0]=bc.dv_ok[1]=false;}   // binding buffers drops the offsets set before
        bc.dv_set[0]=bc.dv_buf[0]+k.off[0];bc.dv_ok[0]=true;
        if(k.nsets==2){bc.dv_set[1]=bc.dv_buf[1]+k.off[1];bc.dv_ok[1]=true;bc.dv_l1=k.l;}else if(bc.dv_l1!=k.l)bc.dv_ok[1]=false;   // another layout's set 0 alone: its set 1 is not this layout's
        check(CH[a.chunk].dev+a.off);}
    bc.push_l=d.pipeline_layout;bc.push_p.assign(d.payload.begin(),d.payload.end());bc.db_have=true;bc.db_hoff=hoff;
    bc.layout=d.pipeline_layout;bc.set=VK_NULL_HANDLE;bc.noff=UINT32_MAX;bc.bl=VK_NULL_HANDLE;bc.set1=VK_NULL_HANDLE;}
// DM_GFX_DESC_BUF=2: 256 random ids of mirror mi against its entries (the view / sampler it last wrote there), right after its sync (every entry current:
// no view of an erased image left in it), once per PERF window (report sets audit_due).
void audit(unsigned mi){audit_due=false;if(mode!=2 || !heap.buf || !heap_l || mi>=slot_max)return;using namespace bindless;const Mirror &m=mirror[mi];if(!m.set || m.samp.size()!=POOL)return;
    static uint64_t x=88172645463325252ull;uint8_t chk[256];for(const Mem &hk:heaps)if(hk.buf){const uint8_t *base=hk.map+region_off(mi);
    for(int i=0;i<256;i++){x^=x<<13;x^=x>>7;x^=x<<17;const uint32_t id=uint32_t(x%POOL);
        for(int k=0;k<2;k++){const TexEntry &e=m.tex[k][id];if(!e.view)continue;DescEntry de{};de.image={VK_NULL_HANDLE,e.view,VK_IMAGE_LAYOUT_GENERAL};const uint32_t s=dsize(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);get(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,de,chk,s,true);++hchecks;
            if(memcmp(chk,base+heap_off[k]+uint64_t(id)*s,s)){++hbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify heap audit: mirror %u %s id %u holds another descriptor than its entry's view",mi,k?"3D":"2D",id);}}
        if(m.samp[id]){DescEntry de{};de.image.sampler=m.samp[id];const uint32_t s=dsize(VK_DESCRIPTOR_TYPE_SAMPLER);get(VK_DESCRIPTOR_TYPE_SAMPLER,de,chk,s,true);++hchecks;
            if(memcmp(chk,base+heap_off[SAMP]+uint64_t(id)*s,s)){++hbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify heap audit: mirror %u sampler id %u holds another descriptor than its entry's sampler",mi,id);}}}}}
void report(double f){if(mode<=0)return;audit_due=mode==2;uint64_t chunks=0,peak=0,used=ring_used;for(auto &r:rings){chunks+=r.chunks[0].size()+r.chunks[1].size();peak=std::max(peak,r.r.peak);used+=r.r.used;}
    xbg_logf("NVN PERF descbuf mode=%d memo=%d cache=%d per_frame draws=%.1f full=%.1f patched=%.1f skipped=%.1f builds=%.1f memo_hits=%.1f | getdesc=%.1f getdesc_ns=%.0f cache_hits=%.1f ns/block=%.0f | buf_binds=%.1f setoffs=%.1f heap_writes=%.1f ring_kb=%.1f | chunks=%llu peak_kb=%llu layouts=%llu (uncovered %llu, classic %llu) whole=%llu noview=%llu mem_kb=%llu | verify checks=%llu bad=%llu heap_checks=%llu heap_bad=%llu",
        int(mode),int(memo),int(cache_on),blocks/f,full/f,patched/f,skipped/f,builds/f,memo_hits/f,getdesc/f,gd_n?double(gd_ns)/double(gd_n):0.0,cache_hits/f,write_n?double(write_ns)/double(write_n):0.0,buf_binds/f,setoffs/f,heap_writes/f,used/1024.0/f,
        (unsigned long long)chunks,(unsigned long long)(peak>>10),(unsigned long long)lay_made,(unsigned long long)lay_uncovered,(unsigned long long)lay_refused,(unsigned long long)whole,(unsigned long long)noview,(unsigned long long)(mem_bytes>>10),
        (unsigned long long)vchecks,(unsigned long long)vbad,(unsigned long long)hchecks,(unsigned long long)hbad);
    // [ETERNAL descfix] DB2. old_wrong: pool draws whose set 1 the rule of fast14 leaves on the ring chunk (heap_miss: of them, really so in this run:
    // HEAPBIND=0); heap_rw / _live / same: see xbg_descbuf.h; ring: resets, the least submissions made after a slot's own before its reset, foreign blocks
    xbg_logf("NVN PERF descfix heapbind=%d mem=%d (slot kinds %d%d%d, heaps cached=%d uncached=%d) per_frame old_wrong=%.1f heap_miss=%.1f | heap_rw=%.1f heap_rw_live=%.1f heap_same=%.1f | ring_resets=%.1f age_min=%lld foreign=%llu | verify bind_checks=%llu bind_bad=%llu",
        int(heapbind),mem_want,rings[0].kind,rings[1].kind,slot_max>2?rings[2].kind:0,int(heaps[0].buf!=VK_NULL_HANDLE),int(heaps[1].buf!=VK_NULL_HANDLE),old_wrong/f,heap_miss/f,heap_rw/f,heap_rw_live/f,heap_same/f,ring_resets/f,
        ring_age_min==UINT64_MAX?-1ll:(long long)ring_age_min,(unsigned long long)ring_foreign,(unsigned long long)bchecks,(unsigned long long)bbad);
    blocks=full=patched=skipped=builds=memo_hits=getdesc=cache_hits=write_ns=write_n=gd_ns=gd_n=buf_binds=setoffs=heap_writes=ring_used=0;for(auto &r:rings)r.r.peak=0;
    old_wrong=heap_miss=heap_rw=heap_rw_live=heap_same=ring_resets=0;ring_age_min=UINT64_MAX;}
}
