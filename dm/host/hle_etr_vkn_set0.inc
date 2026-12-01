// [ETERNAL route B dl 28.11] DM_VK_NATIVE_SET0FAST: the program set (set 0 / 2) of a draw without re-resolving what did not change.
// Included by hle_etr_vkn_draw.c (it needs the draw path's memo, bindings and resolver); switch read at install, used only with
// DM_VK_NATIVE_DRAWFAST (the memo). What it changes against DRAWFAST=1 alone, each exact (the descriptors are those of resolve_one):
//  1. rebase: a dynamic block (VS / FS uniform or storage slot, the draw record / joints / 16-byte blocks that move every draw) at a new
//     address of the SAME pool as last time - our pool, not wrapped, not virtual, no update of this recording at or inside it, the map
//     generation unchanged - gets buffer + (addr - lo) of that pool without a lookup (= etr_vkn_lk_piece's answer for ETR_RES_OURS); the
//     size cut at the pool end as resolve_one cuts it; not aligned / too far for a dynamic offset / anything else -> resolve_one. The set
//     keeps (only the dynamic offset moved) unless the range changed.
//  2. materials side by side: the memo of a draw is found by (program, the inputs of its non-dynamic bindings) - a program drawn with
//     several materials keeps one memo each (4-way buckets, 1024 a context): a material switch finds its textures and its set again
//     instead of resolving the textures and looking the set up by content. A new material starts from the program's last memo (only
//     what differs resolves).
//  3. a new recording does not throw the memos away: only the bindings that hold the recording's own bytes (the zero sink; ring copies
//     never are reused anyway) resolve again; the rest keep (their inputs and the map / texture generations still decide).
// =2: every rebased binding is resolved the old way too and compared (descriptor, offset, bytes, room; red line, counted; the old one is
// used); the memo ways are checked by DRAWFAST=2 as before (every draw against the full resolve).
static int g_set0 = 1;
static _Atomic uint64_t c_s0_rb, c_s0_rbno, c_s0_way, c_s0_seed, c_s0_cold, c_s0_keep, c_s0_vcmp, c_s0_vmis;
static _Atomic uint32_t g_s0_told;
enum { S0_BUCKETS = 256, S0_WAYS = 4, S0_N = S0_BUCKETS * S0_WAYS, S0_LAST = 256 };   // (1024 memos a context: a heavy frame has some hundreds of (program, material) pairs a context; arrays made on first use)
typedef struct s0rb { uint64_t lo, hi, boff; VkBuffer buf; uint8_t ok; } s0rb;   // a rebasable block: its pool [lo, hi), buffer offset of lo
typedef struct s0ctx { memo m[S0_N]; s0rb *rb[S0_N]; struct { const void *g; memo *m; } last[S0_LAST]; uint64_t tick; } s0ctx;
static s0ctx *g_s0c[CTX_N];

static inline uint64_t s0_mix(uint64_t h, uint64_t v) { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); return h * 0xff51afd7ed558ccdull; }
static int s0_cap(memo *m, s0rb **rbp, uint32_t nb) {
    if (m->cap >= nb && *rbp) return 0;
    const uint32_t cap = nb < 16 ? 16 : nb;
    bin *in = realloc(m->in, sizeof *in * cap); if (!in) return -1; m->in = in;
    rdesc *d = realloc(m->d, sizeof *d * cap); if (!d) return -1; m->d = d;
    rinfo *ri = realloc(m->ri, sizeof *ri * cap); if (!ri) return -1; m->ri = ri;
    s0rb *rb = realloc(*rbp, sizeof *rb * cap); if (!rb) return -1; *rbp = rb;
    m->cap = cap;
    return 0;
}
// the memo of (g, mkey); a new one starts from g's last memo (seed) when there is one
static memo *s0_memo(dctx *c, const gprog *g, uint64_t mkey, s0rb **rbp) {
    s0ctx *s = g_s0c[c - g_dc];
    if (!s && !(s = g_s0c[c - g_dc] = calloc(1, sizeof *s))) return NULL;
    const uint64_t h = s0_mix(s0_mix(0x51ed, (uint64_t)(uintptr_t)g), mkey);
    const uint32_t b = (uint32_t)(h >> 32) % S0_BUCKETS * S0_WAYS;
    const uint32_t li = (uint32_t)(((uint64_t)(uintptr_t)g >> 4) * 0x9e3779b97f4a7c15ull >> 32) % S0_LAST;
    uint32_t w = b, old = b;
    for (uint32_t k = b; k < b + S0_WAYS; k++) {
        memo *x = &s->m[k];
        if (x->g == g && x->dsl == g->dsl && x->used && x->mkey == mkey) { x->used = ++s->tick; s->last[li].g = g; s->last[li].m = x; atomic_fetch_add_explicit(&c_s0_way, 1, RLX); *rbp = s->rb[k]; return x; }
        if (x->used < s->m[old].used) old = k;
    }
    w = old;
    memo *m = &s->m[w];
    if (s0_cap(m, &s->rb[w], g->nb)) { m->g = NULL; m->ok = 0; m->used = 0; return NULL; }
    s0rb *rb = s->rb[w];
    memo *src = s->last[li].g == g ? s->last[li].m : NULL;
    if (src && (src->g != g || src->dsl != g->dsl || !src->used)) src = NULL;
    if (src == m) atomic_fetch_add_explicit(&c_s0_seed, 1, RLX);   // (the way it replaces is the program's last memo: it goes on in place)
    else if (src && src->ok) {   // seed: the program's last memo (what differs from it resolves; the rest is the same descriptor as before)
        const s0rb *srb = s->rb[src - s->m];
        memcpy(m->in, src->in, sizeof *m->in * g->nb); memcpy(m->d, src->d, sizeof *m->d * g->nb); memcpy(m->ri, src->ri, sizeof *m->ri * g->nb); memcpy(rb, srb, sizeof *rb * g->nb);
        m->set = src->set; m->sgen = src->sgen; m->mgen = src->mgen; m->tgen = src->tgen; m->ok = 1; m->sink_rec = src->sink_rec;
        atomic_fetch_add_explicit(&c_s0_seed, 1, RLX);
    } else {
        m->ok = 0; m->set = VK_NULL_HANDLE; memset(rb, 0, sizeof *rb * g->nb);
        atomic_fetch_add_explicit(&c_s0_cold, 1, RLX);
    }
    m->g = g; m->dsl = g->dsl; m->mkey = mkey; m->used = ++s->tick;
    m->wok = 0; m->wset = VK_NULL_HANDLE;   // [5.15б 30.11] (its window set is made at its first record draw)
    s->last[li].g = g; s->last[li].m = m;
    KA(c, c_mm_new, 1);
    *rbp = rb;
    return m;
}
// 1. the rebase of dynamic block k at its new address (0 = not possible: resolve_one decides)
static int s0_rebase(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, int k, const s0rb *rb, rdesc *d) {
    DTLS;   // [5.15е]
    const xbind *b = &g->b[k];
    if (!rb->ok || !st || b->slot >= ETR_OPS_SLOTS || (b->source != S_UNIFORM && b->source != S_STORAGE)) return 0;
    const int ns = k_ns[g->bst[k]];
    const etr_vkn_range r = b->source == S_UNIFORM ? st->ub[ns][b->slot] : st->sb[ns][b->slot];
    if (!r.addr || !r.size) return 0;
    const int storage = b->type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    uint64_t n = r.size;
    if (!storage) { const uint64_t cap = b->bytes ? b->bytes : 65536; if (n > cap) n = cap; n = (n + 15) & ~15ull; if (n > g_ubo_range) return 0; }
    else if (n > g_ssbo_range) n = g_ssbo_range;
    if (!storage) for (uint32_t q = 0; q < c->nov; q++) if (c->ov[q].addr >= r.addr && c->ov[q].addr < r.addr + n) return 0;   // (an update at / inside the block: resolve_one)
    const uint64_t a = r.addr;
    if (a < rb->lo || a >= rb->hi) return 0;
    if (a + n > rb->hi) n = rb->hi - a;   // (resolve_one: the rounding past the pool end)
    const uint64_t off = rb->boff + (a - rb->lo), al = storage ? g_ssbo_align : g_ubo_align;
    if (off % al || off > 0xffffffffull) return 0;
    if (storage && etr_vkn_ghost_mem) etr_vkn_ghost_mem(ETR_GW_SSBO_DRAW, t_draw_ctx, a, n);   // [fast33] (buf_desc's watch)
    memset(d, 0, sizeof *d); d->t = g->vt[k];
    blk_desc(d, rb->buf, off, n, 1); d->src = (const uint8_t *)(uintptr_t)a;
    if (!storage && mrg_want()) { d->room = (uint32_t)(rb->hi - a > (1u << 20) ? 1u << 20 : rb->hi - a); d->back = (uint32_t)(a - rb->lo > (1u << 20) ? 1u << 20 : a - rb->lo); }   // [5.15б 30.11] back   // [3.6б] (buf_desc: our pool, not wrapped); [5.15 30.11] mrg_want (REC1 too)
    return 1;
}
// the facts of a binding resolve_one just resolved -> its rebase record
static void s0_note(dctx *c, const gprog *g, int k, const rdesc *d, const rinfo *ri, const etr_vkn_ops_ctx *st, s0rb *rb) {
    rb->ok = 0;
    const xbind *b = &g->b[k];
    if (!g->dyn[k] || !d->dynamic || ri->vol || ri->sink || !st || b->slot >= ETR_OPS_SLOTS || (b->source != S_UNIFORM && b->source != S_STORAGE)) return;
    if (!t_s0.pool || t_s0.pw || t_s0.rr != ETR_RES_OURS) return;
    const int ns = k_ns[g->bst[k]];
    const etr_vkn_range r = b->source == S_UNIFORM ? st->ub[ns][b->slot] : st->sb[ns][b->slot];
    if (d->src != (const uint8_t *)(uintptr_t)r.addr || r.addr < t_s0.lo || r.addr >= t_s0.hi || d->dyn < r.addr - t_s0.lo) return;
    rb->lo = t_s0.lo; rb->hi = t_s0.hi; rb->boff = d->dyn - (r.addr - t_s0.lo); rb->buf = d->buf; rb->ok = 1;
}
// the memo branch of draw_set_fast at SET0FAST: rs filled, *mp the memo (NULL: none), *setp the set; -1 = the draw cannot be bound
static int s0_run(dctx *c, const gprog *g, const etr_vkn_ops_ctx *st, int i, float vw, float vh, resolved *rs, memo **mp, VkDescriptorSet *setp) {
    DTLS;   // [5.15е]
    bin *const ins = D->s0_ins; uint8_t *const cls = D->s0_cls;   // [5.15е] (t_D)
    uint64_t mkey = 0x7a3c;
    // [5.15г] REC1_S0: a likely record draw keys its memo without its bindless textures (they come from the texture cache below)
    const int tf = t_r1_defer ? r1s0_mode() : 0; const uint64_t tbl = tf ? r1_blmask(g) : 0;
    for (int k = 0; k < g->nb; k++) {
        cls[k] = (uint8_t)bin_of(c, g, st, vw, vh, k, &ins[k]);
        if (!g->dyn[k] && !(k < 64 && (tbl >> k & 1))) { mkey = s0_mix(mkey, ins[k].a ^ (uint64_t)k << 56); mkey = s0_mix(mkey, ins[k].b); mkey = s0_mix(mkey, ins[k].c ^ cls[k]); }
    }
    if (tbl) mkey = s0_mix(mkey, 0x51150);   // (not the memo of a material)
    s0rb *rb = NULL;
    memo *m = s0_memo(c, g, mkey, &rb);
    *mp = m;
    if (!m) { if (resolve(c, g, st, vw, vh, rs) || !(*setp = set_for(c, g, rs))) return -1; return 0; }
    const uint64_t mg = vkn_pool_map_gen(), tg = g_memo_texid ? etr_vkn_tex_rec_gen() : etr_vkn_tex_epoch ? etr_vkn_tex_epoch() : 0;
    c->mg_now = mg;
    const int ok = m->ok, same_rec = ok && m->sink_rec == c->mm_rec;
    const int okb = ok && m->mgen == mg, okt = ok && m->tgen == tg;
    int changed = !ok || !m->set || m->sgen != c->sgen || !(g_cost & ETR_COST_SETCACHE), nres = 0, keep = 0;
    // [5.15б 30.11] wch: a binding changed what REC1's window set holds (the memo's window set is made again); defer: the full set is not made
    // when only the record path will bind (draw_body makes it if the draw goes the old path after all: r1_full_set)
    int wch = !ok; const int defer = t_r1_defer; const uint64_t bl = r1_blmask(g); int qk = 0;
    if (!same_rec) KA(c, c_mm_fresh, 1);
    VkSampler defs = VK_NULL_HANDLE;
    for (int k = 0; k < g->nb; k++) {
        const bin in = ins[k]; const int cl = cls[k];
        const int qd = g->dyn[k] ? qk++ : -1;   // [5.15б]
        const int can = (cl == 0 ? ok : cl == 1 ? okb : cl == 2 ? okt : 0) && (!m->ri[k].sink || same_rec);
        if (can && !m->ri[k].vol && m->in[k].a == in.a && m->in[k].b == in.b && m->in[k].c == in.c) {
            rs->d[k] = m->d[k]; replay(c, &m->ri[k]); if (!same_rec) keep++;
            if (k < 64 && (tbl >> k & 1)) KA(c, c_r1t_keep, 1);
            continue;
        }
        rdesc nd; rinfo ri;
        r1tc *te = NULL;   // [5.15г] REC1_S0: the texture cache's slot of this binding
        if (cl == 2 && k < 64 && (tbl >> k & 1) && (te = r1tc_slot(c, g, k, &in)) && te->g == g && te->dsl == g->dsl && te->k == (uint32_t)k && te->tg == tg &&
            te->in.a == in.a && te->in.b == in.b && te->in.c == in.c) {
            nd = te->d; ri = te->ri; replay(c, &ri);   // (as a memo by material would give it)
            KA(c, c_r1t_hit, 1);
            if (tf == 2) {   // verify: the full resolve too, compared (and used)
                rdesc vd; rinfo vr; t_uw_quiet = 1;
                const int bad = resolve_one(c, g, st, vw, vh, k, &vd, &vr, &defs);
                t_uw_quiet = 0;
                KA(c, c_r1t_vcmp, 1);
                if (bad || !desc_same(&nd, &vd) || nd.th != vd.th || ri.im != vr.im || ri.tex != vr.tex) {
                    KA(c, c_r1t_vmis, 1);
                    if (atomic_fetch_add(&g_s0_told, 1) < 4)
                        LOG(RED "[vkn] rec1 set0 [5.15г] verify (DM_VK_NATIVE_REC1_S0=2): program %p (bundle %016llx) binding %u handle %#llx: the texture cache gives view %#llx samp %#llx th %#x, resolve_one view %#llx samp %#llx th %#x (bad %d)",
                            (const void *)g, (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]), g->b[k].binding, (unsigned long long)in.a, (unsigned long long)(uintptr_t)nd.view,
                            (unsigned long long)(uintptr_t)nd.samp, nd.th, (unsigned long long)(uintptr_t)vd.view, (unsigned long long)(uintptr_t)vd.samp, vd.th, bad);
                    if (bad) { m->ok = 0; return -1; }
                    nd = vd; ri = vr; te->g = NULL;
                }
            }
        } else if (cl == 1 && okb && g->dyn[k] && s0_rebase(c, g, st, k, &rb[k], &nd)) {
            memset(&ri, 0, sizeof ri);
            atomic_fetch_add_explicit(&c_s0_rb, 1, RLX);
            if (g_set0 == 2) {   // the old way too, compared
                rdesc vd; rinfo vr; t_uw_quiet = 1;
                const int bad = resolve_one(c, g, st, vw, vh, k, &vd, &vr, &defs);
                t_uw_quiet = 0;
                atomic_fetch_add_explicit(&c_s0_vcmp, 1, RLX);
                if (bad || vr.vol || !desc_same(&nd, &vd) || nd.dyn != vd.dyn || nd.src != vd.src || nd.room != vd.room || nd.back != vd.back) {
                    atomic_fetch_add_explicit(&c_s0_vmis, 1, RLX);
                    if (atomic_fetch_add(&g_s0_told, 1) < 4)
                        LOG(RED "[vkn] set0 [dl] verify: program %p (bundle %016llx) binding %u: the rebase gives buf %#llx dyn %#llx range %#llx room %u, resolve_one buf %#llx dyn %#llx range %#llx room %u (bad %d vol %d)",
                            (const void *)g, (unsigned long long)(g->skey[4] ? g->skey[4] : g->skey[0]), g->b[k].binding, (unsigned long long)(uintptr_t)nd.buf, (unsigned long long)nd.dyn,
                            (unsigned long long)nd.range, nd.room, (unsigned long long)(uintptr_t)vd.buf, (unsigned long long)vd.dyn, (unsigned long long)vd.range, vd.room, bad, vr.vol);
                    if (bad) { m->ok = 0; return -1; }
                    nd = vd; ri = vr;
                }
            }
        } else {
            t_uw_quiet = 1; t_s0.armed = 1; t_s0.pool = 0; t_s0.rr = -100;
            const int bad = resolve_one(c, g, st, vw, vh, k, &nd, &ri, &defs);
            t_uw_quiet = 0; t_s0.armed = 0;
            if (bad) { m->ok = 0; return -1; }
            if (cl == 1 && g->dyn[k]) { s0_note(c, g, k, &nd, &ri, st, &rb[k]); if (!rb[k].ok) atomic_fetch_add_explicit(&c_s0_rbno, 1, RLX); }
            if (te) {   // [5.15г] into the texture cache (a resolve that must not be reused stays out)
                KA(c, c_r1t_miss, 1);
                if (!ri.vol && !ri.sink) { te->g = g; te->dsl = g->dsl; te->k = (uint32_t)k; te->in = in; te->tg = tg; te->d = nd; te->ri = ri; } else te->g = NULL;
            }
            nres++;
            if (ri.vol) KA(c, c_mm_vol, 1);
        }
        if (!changed && !desc_same(&nd, &m->d[k])) changed = 1;
        if (!wch && !r1_wsame(g, qd, (uint32_t)k, bl, &nd, &m->d[k])) wch = 1;   // [5.15б]
        rs->d[k] = nd; m->d[k] = nd; m->in[k] = in; m->ri[k] = ri;
    }
    rs->nd = g->nb;
    if (wch) m->wok = 0;   // [5.15б]
    if (keep) atomic_fetch_add_explicit(&c_s0_keep, (uint64_t)keep, RLX);
    m->ok = 1; m->sink_rec = c->mm_rec; m->mgen = mg; m->tgen = tg;
    KA(c, c_mm_hit, (uint64_t)(g->nb - nres)); KA(c, c_mm_res, (uint64_t)nres);
    if (!changed) { *setp = m->set; KA(c, c_mm_set, 1); if (!nres) KA(c, c_set_fast, 1); }
    else if (defer) { *setp = VK_NULL_HANDLE; m->set = VK_NULL_HANDLE; if (etr_vkn_rec1_note) etr_vkn_rec1_note(i, ETR_R1_S_DEFER, 1); }   // [5.15б] (made by r1_full_set if needed)
    else {
        KA(c, c_mm_look, 1);
        if (!(*setp = set_for(c, g, rs))) { m->ok = 0; return -1; }
        m->set = *setp; m->sgen = c->sgen;
    }
    return 0;
}
static void s0_census(char *b, size_t n) {
    snprintf(b, n, "[vkn] set0 [dl] DM_VK_NATIVE_SET0FAST=%d: dynamic blocks rebased %llu (not rebasable when resolved %llu); memos by material: found %llu, new from the program's last %llu, new cold %llu; bindings kept over a new recording %llu; [=2] rebases compared %llu, mismatches %llu; "
             "[5.15г] DM_VK_NATIVE_REC1_S0=%d: record-draw textures kept by the program's memo %llu, from the texture cache %llu, resolved %llu; heap answers kept %llu, checked %llu; [=2] textures compared %llu, MISMATCHES %llu, kept heap answers wrong %llu",
             g_set0, (unsigned long long)c_s0_rb, (unsigned long long)c_s0_rbno, (unsigned long long)c_s0_way, (unsigned long long)c_s0_seed, (unsigned long long)c_s0_cold,
             (unsigned long long)c_s0_keep, (unsigned long long)c_s0_vcmp, (unsigned long long)c_s0_vmis, r1s0_mode(),
             (unsigned long long)c_r1t_keep, (unsigned long long)c_r1t_hit, (unsigned long long)c_r1t_miss, (unsigned long long)c_r1h_hit, (unsigned long long)c_r1h_chk,
             (unsigned long long)c_r1t_vcmp, (unsigned long long)c_r1t_vmis, (unsigned long long)c_r1h_vmis);
}
