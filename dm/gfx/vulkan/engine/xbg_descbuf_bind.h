// [ETERNAL descbuf] DM_GFX_DESC_BUF, the draw-side bind (needs BindCache; included next to xbg_dynall.h) and the PERF line. See xbg_descbuf.h.
// A draw of a descriptor-buffer tuple (Descriptors::push with entry->db): the payload goes into a new ring block unless it equals the last block of this
// command buffer (same layout, same payload, same heap region: nothing recorded). The command buffer binds its ring chunk + the heap once (again when the
// ring opens another chunk); set 0 (and set 1 when the layout or region changed) gets its offsets. Through vkrec::CmdCall, so DM_GFX_RECORD_THREAD keeps
// the order. Other set binds of this command buffer (classic draws, helpers, a new command buffer) clear push_l / reset the bind cache: then both again.
namespace descbuf{
struct Pk{uint32_t bufs,first,nsets,pad;VkPipelineLayout l;VkDeviceAddress a[2];uint32_t idx[2];VkDeviceSize off[2];};
void exec(VkCommandBuffer c,const void *p){const Pk &k=*static_cast<const Pk*>(p);
    if(k.bufs){VkDescriptorBufferBindingInfoEXT b[2]{};for(int i=0;i<2;i++){b[i].sType=VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT;b[i].address=k.a[i];b[i].usage=VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT|VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT;}p_bind(c,2,b);}
    if(k.nsets)p_offs(c,VK_PIPELINE_BIND_POINT_GRAPHICS,k.l,k.first,k.nsets,k.idx,k.off);}
void bind(BindCache &bc,VkCommandBuffer cmd,const Descriptors &d){
    const Lay *L=lay_of(d.entry);need(L!=nullptr,"Descriptor-buffer draw without its set-0 layout");need(L->sl.off.size()==d.payload.size(),"Descriptor-buffer payload does not match its layout");
    const bool pool=d.entry->pool;if(pool)heap_ensure();const unsigned mi=bindless::heap_mode()?0u:slot_index;const VkDeviceSize hoff=pool?region_off(mi):0;
    const size_t n=d.payload.size(),bytes=n*sizeof(DescEntry);++blocks;
    if(bc.push_l==d.pipeline_layout && bc.db_bound && bc.db_hoff==hoff && bc.push_p.size()==n && (!bytes || !memcmp(bc.push_p.data(),d.payload.data(),bytes))){++skipped;++binds_skipped;return;}
    SlotRing &R=ring(slot_index);const dbc::Ring::At a=R.r.alloc(L->size);need(a.chunk!=UINT32_MAX,"Descriptor-buffer block bigger than a ring chunk (DM_GFX_DESC_BUF_RING_KB)");
    while(R.chunks.size()<=a.chunk){R.chunks.push_back(make_mem(R.r.chunk_bytes,"set-0 ring chunk"));++chunk_made;}
    uint8_t *dst=R.chunks[a.chunk].map+a.off;
    const bool same_l=bc.push_l==d.pipeline_layout && bc.db_prev && bc.push_p.size()==n;
    write_block(dst,*L,d.payload.data(),n,same_l?bc.db_prev:nullptr,same_l?bc.push_p.data():nullptr);
    Pk k{};const bool rebind=!bc.db_bound || bc.db_chunk!=a.chunk || !bc.push_l;   // push_l null: a new command buffer or a classic set bind since (bind the buffers again, the spec-safe order)
    if(rebind){k.bufs=1;k.a[0]=R.chunks[a.chunk].dev;k.a[1]=pool?heap.dev:R.chunks[a.chunk].dev;bc.db_bound=1;bc.db_chunk=a.chunk;++buf_binds;}
    const bool both=pool && (rebind || bc.push_l!=d.pipeline_layout || bc.db_hoff!=hoff);
    k.l=d.pipeline_layout;k.first=0;k.nsets=both?2:1;k.idx[0]=0;k.off[0]=a.off;k.idx[1]=1;k.off[1]=hoff;++setoffs;
    if(vkrec::on)vkrec::CmdCall(&exec,cmd,&k,sizeof k);else exec(cmd,&k);
    bc.push_l=d.pipeline_layout;bc.push_p.assign(d.payload.begin(),d.payload.end());bc.db_prev=dst;bc.db_hoff=hoff;
    bc.layout=d.pipeline_layout;bc.set=VK_NULL_HANDLE;bc.noff=UINT32_MAX;bc.bl=VK_NULL_HANDLE;bc.set1=VK_NULL_HANDLE;}
// DM_GFX_DESC_BUF=2: 256 random ids of mirror mi against its entries (the view / sampler it last wrote there), right after its sync (every entry current:
// no view of an erased image left in it), once per PERF window (report sets audit_due).
void audit(unsigned mi){audit_due=false;if(mode!=2 || !heap.buf || !heap_l || mi>=slot_max)return;using namespace bindless;const Mirror &m=mirror[mi];if(!m.set || m.samp.size()!=POOL)return;
    static uint64_t x=88172645463325252ull;uint8_t chk[256];const uint8_t *base=heap.map+region_off(mi);
    for(int i=0;i<256;i++){x^=x<<13;x^=x>>7;x^=x<<17;const uint32_t id=uint32_t(x%POOL);
        for(int k=0;k<2;k++){const TexEntry &e=m.tex[k][id];if(!e.view)continue;DescEntry de{};de.image={VK_NULL_HANDLE,e.view,VK_IMAGE_LAYOUT_GENERAL};const uint32_t s=dsize(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);get(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,de,chk,s,true);++hchecks;
            if(memcmp(chk,base+heap_off[k]+uint64_t(id)*s,s)){++hbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify heap audit: mirror %u %s id %u holds another descriptor than its entry's view",mi,k?"3D":"2D",id);}}
        if(m.samp[id]){DescEntry de{};de.image.sampler=m.samp[id];const uint32_t s=dsize(VK_DESCRIPTOR_TYPE_SAMPLER);get(VK_DESCRIPTOR_TYPE_SAMPLER,de,chk,s,true);++hchecks;
            if(memcmp(chk,base+heap_off[SAMP]+uint64_t(id)*s,s)){++hbad;static unsigned told=0;if(told++<16)xbg_logf("【红】NVN descbuf verify heap audit: mirror %u sampler id %u holds another descriptor than its entry's sampler",mi,id);}}}}
void report(double f){if(mode<=0)return;audit_due=mode==2;uint64_t chunks=0,peak=0,used=ring_used;for(auto &r:rings){chunks+=r.chunks.size();peak=std::max(peak,r.r.peak);used+=r.r.used;}
    xbg_logf("NVN PERF descbuf mode=%d memo=%d cache=%d per_frame draws=%.1f full=%.1f patched=%.1f skipped=%.1f builds=%.1f memo_hits=%.1f | getdesc=%.1f getdesc_ns=%.0f cache_hits=%.1f ns/block=%.0f | buf_binds=%.1f setoffs=%.1f heap_writes=%.1f ring_kb=%.1f | chunks=%llu peak_kb=%llu layouts=%llu (uncovered %llu, classic %llu) whole=%llu noview=%llu mem_kb=%llu | verify checks=%llu bad=%llu heap_checks=%llu heap_bad=%llu",
        int(mode),int(memo),int(cache_on),blocks/f,full/f,patched/f,skipped/f,builds/f,memo_hits/f,getdesc/f,gd_n?double(gd_ns)/double(gd_n):0.0,cache_hits/f,write_n?double(write_ns)/double(write_n):0.0,buf_binds/f,setoffs/f,heap_writes/f,used/1024.0/f,
        (unsigned long long)chunks,(unsigned long long)(peak>>10),(unsigned long long)lay_made,(unsigned long long)lay_uncovered,(unsigned long long)lay_refused,(unsigned long long)whole,(unsigned long long)noview,(unsigned long long)(mem_bytes>>10),
        (unsigned long long)vchecks,(unsigned long long)vbad,(unsigned long long)hchecks,(unsigned long long)hbad);
    blocks=full=patched=skipped=builds=memo_hits=getdesc=cache_hits=write_ns=write_n=gd_ns=gd_n=buf_binds=setoffs=heap_writes=ring_used=0;for(auto &r:rings)r.r.peak=0;}
}
