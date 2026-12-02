// [ETERNAL route B 5.15д 1.12] Host test of hle_etr_vkn_vtx.c (vertex pulling in the merged VS: hle_etr_vkn_vtx.h), x86 Linux (WSL gcc), no
// Vulkan device. With vkn_pso.c (the NVN format table, the vertex layouts, the create info).
//   formats  every NVN vertex format the table takes: the shader's decode (etr_vkn_vtx_decode) against the reference conversion of its
//            VkFormat on 4000 byte patterns each (UNORM / SNORM within 1 ulp, the rest bit for bit, NaN = NaN); B10G11R11 refused;
//   layout   a hand layout (5 locations, 3 streams; aligned / unaligned; absent / past nattr / a bad stream = zeros), its specialization words;
//            refusals: more streams than slots, an instance-rate stream, a format outside the table; check_fmt (equal, a broken word caught);
//   words    the slots' record words and their decode (negative offsets, a carry past 32 bits, farther than 2 GB / past 2^48 refused);
//   pso      vkn_pso_fill_ci of a pulled source: the record attributes / binding only, no null binding, the specialization map;
//   census   note_draw / note_check / prog counters and the line (two recording threads + a census thread under TSan).
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../hle_etr_vkn_vtx.h"

static int g_checks, g_fails;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { g_checks++; long long _a = (long long)(a), _b = (long long)(b); if (_a != _b) { g_fails++; printf("FAIL %s:%d: %s = %lld, want %lld\n", __FILE__, __LINE__, #a, _a, _b); } } while (0)
static uint32_t g_seed = 99;
static uint32_t rnd(void) { g_seed = g_seed * 1664525u + 1013904223u; return g_seed >> 8; }
static int isnan_b(uint32_t u) { return (u & 0x7f800000u) == 0x7f800000u && (u & 0x7fffffu); }

static void run_formats(void) {
    int nf = 0, ulp1 = 0;
    for (uint32_t code = 1; code < 0x100; code++) {
        const VkFormat f = vkn_pso_vk_vertex_format(code);
        if (f == VK_FORMAT_UNDEFINED) continue;
        etr_vtx_fmt fm;
        if (!etr_vkn_vtx_fmt(f, &fm)) { CHECK(f == VK_FORMAT_B10G11R11_UFLOAT_PACK32); continue; }
        nf++;
        uint32_t spec[ETR_VTX_SPEC_PER] = {0};
        spec[ETR_VTX_J_KIND] = fm.kind; spec[ETR_VTX_J_SIZE] = fm.size;
        for (int c = 0; c < 4; c++) spec[ETR_VTX_J_C0 + c] = fm.bits[c] ? (uint32_t)fm.bits[c] | (uint32_t)fm.boff[c] << 8 : 0;
        CHECK(fm.size >= 1 && fm.size <= 16);
        for (int t = 0; t < 4000; t++) {
            uint8_t b[20]; for (int i = 0; i < 20; i++) b[i] = (uint8_t)rnd();
            if (t == 0) memset(b, 0, sizeof b);
            if (t == 1) memset(b, 0xff, sizeof b);
            if (t == 2) for (int i = 0; i < 20; i++) b[i] = i & 1 ? 0x80 : 0;
            uint32_t g[4], r[4];
            etr_vkn_vtx_decode(spec, b, g);
            CHECK_EQ(etr_vkn_vtx_ref(f, b, r), 0);
            const int norm = fm.kind == ETR_VTX_K_UNORM || fm.kind == ETR_VTX_K_SNORM;
            for (int c = 0; c < 4; c++) {
                if (g[c] == r[c] || (isnan_b(g[c]) && isnan_b(r[c]))) continue;
                const uint32_t d = g[c] > r[c] ? g[c] - r[c] : r[c] - g[c];
                if (norm && d <= 1) { ulp1++; continue; }
                g_fails++; if (g_fails < 10) printf("FAIL format %#x (vk %d) comp %d: decode %08x, reference %08x\n", code, (int)f, c, g[c], r[c]);
            }
        }
    }
    CHECK(nf >= 60);
    uint32_t o[4]; uint8_t b[4] = {1, 2, 3, 4};
    CHECK_EQ(etr_vkn_vtx_ref(VK_FORMAT_B10G11R11_UFLOAT_PACK32, b, o), -1);
    // spot values: RGBA8 UNORM 255 -> 1.0, SNORM 0x80 -> -1.0, R16 half 0x3c00 -> 1.0, UINT missing alpha integer 1, RGB16 UNORM packed
    { etr_vtx_fmt fm; CHECK(etr_vkn_vtx_fmt(VK_FORMAT_R8G8_UINT, &fm)); CHECK_EQ(fm.size, 2); CHECK_EQ(fm.bits[2], 0); }
    { const uint8_t s8[4] = {0x80, 0x7f, 0x81, 0}; uint32_t r[4]; etr_vkn_vtx_ref(VK_FORMAT_R8G8B8A8_SNORM, s8, r); CHECK_EQ(r[0], 0xbf800000u); CHECK_EQ(r[1], 0x3f800000u); CHECK_EQ(r[2], 0xbf800000u); }
    { const uint8_t u2[2] = {7, 0}; uint32_t r[4]; etr_vkn_vtx_ref(VK_FORMAT_R16_UINT, u2, r); CHECK_EQ(r[0], 7); CHECK_EQ(r[1], 0); CHECK_EQ(r[3], 1); }
    { const uint8_t h[2] = {0x00, 0x3c}; uint32_t r[4]; etr_vkn_vtx_ref(VK_FORMAT_R16_SFLOAT, h, r); CHECK_EQ(r[0], 0x3f800000u); CHECK_EQ(r[3], 0x3f800000u); }
    printf("formats: %d NVN formats decoded as their VkFormat on 4000 patterns each (%d components 1 ulp apart on UNORM / SNORM)\n", nf, ulp1);
}

static void run_layout(void) {
    vkn_pso_vtx v; memset(&v, 0, sizeof v);
    v.nattr = 7; v.nstream = 3;
    v.a[0] = (typeof(v.a[0])){0x1e, 0, 0, 0};    // RGB16 UNORM, stream 0 (stride 6: unaligned)
    v.a[1] = (typeof(v.a[1])){0x25, 1, 0, 0};    // RGBA8 UNORM, stream 1 at 0
    v.a[2] = (typeof(v.a[2])){0x11, 1, 0, 4};    // RG16F, stream 1 at 4
    v.a[3] = (typeof(v.a[3])){0x2e, 2, 0, 0};    // RGBA32F, stream 2
    v.a[4] = (typeof(v.a[4])){0, 0, 0, 0};       // absent
    v.a[5] = (typeof(v.a[5])){0x27, 7, 0, 0};    // a stream past nstream: left out (zeros)
    v.a[6] = (typeof(v.a[6])){0x27, 1, 0, 8};    // RGBA8 UINT, stream 1 at 8
    v.s[0].stride = 6; v.s[1].stride = 12; v.s[2].stride = 16;
    etr_vtx_lay L; uint32_t spec[ETR_VTX_SPEC_N];
    const uint16_t locs = 0x1ff;   // (locations 7, 8: past nattr - zeros)
    CHECK_EQ(etr_vkn_vtx_layout(&v, locs, 4, &L, spec), ETR_VTX_L_OK); CHECK(L.ok);
    CHECK_EQ(L.nslot, 3); CHECK_EQ(L.sstream[0], 0); CHECK_EQ(L.sstream[1], 1); CHECK_EQ(L.sstream[2], 2);
    CHECK_EQ(L.locs, 0x4f); CHECK_EQ(L.alst, 0x6);   // (stream 0: stride 6, not aligned; 1 and 2 aligned)
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 0 + ETR_VTX_J_KIND], ETR_VTX_K_UNORM); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 0 + ETR_VTX_J_AL], 0);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 0 + ETR_VTX_J_SIZE], 6); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 0 + ETR_VTX_J_STRIDE], 6);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 0 + ETR_VTX_J_C0 + 2], 16 | 32 << 8); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 0 + ETR_VTX_J_C0 + 3], 0);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 2 + ETR_VTX_J_SLOT], 1); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 2 + ETR_VTX_J_OFF], 4); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 2 + ETR_VTX_J_KIND], ETR_VTX_K_FLOAT);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 3 + ETR_VTX_J_SLOT], 2); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 3 + ETR_VTX_J_AL], 1); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 3 + ETR_VTX_J_SIZE], 16);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 4 + ETR_VTX_J_KIND], ETR_VTX_K_ZERO); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 5 + ETR_VTX_J_KIND], ETR_VTX_K_ZERO);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 7 + ETR_VTX_J_KIND], ETR_VTX_K_ZERO);
    CHECK_EQ(spec[ETR_VTX_SPEC_PER * 6 + ETR_VTX_J_KIND], ETR_VTX_K_UINT); CHECK_EQ(spec[ETR_VTX_SPEC_PER * 6 + ETR_VTX_J_OFF], 8);
    CHECK_EQ(L.words[0], 3); CHECK_EQ(L.words[1], 1); CHECK_EQ(L.words[3], 4);   // (loads a vertex: unaligned 6 bytes 2 + 1, aligned 4 bytes 1, 16 bytes 4)
    CHECK_EQ(etr_vkn_vtx_check_fmt(&v, L.locs, spec, 64, 1), 0);
    spec[ETR_VTX_SPEC_PER * 1 + ETR_VTX_J_KIND] = ETR_VTX_K_SNORM;   // (a broken word: caught at its location)
    CHECK_EQ(etr_vkn_vtx_check_fmt(&v, L.locs, spec, 64, 1), 2);
    // refusals
    CHECK_EQ(etr_vkn_vtx_layout(&v, locs, 2, &L, NULL), ETR_VTX_L_STREAMS); CHECK(!L.ok);
    vkn_pso_vtx w = v; w.s[1].divisor = 1;
    CHECK_EQ(etr_vkn_vtx_layout(&w, locs, 4, &L, NULL), ETR_VTX_L_INST);
    w = v; w.a[2].fmt = 0x3f;   // B10G11R11 UFLOAT
    CHECK_EQ(etr_vkn_vtx_layout(&w, locs, 4, &L, NULL), ETR_VTX_L_FMT); CHECK_EQ(L.badfmt, 0x3f); CHECK_EQ(L.badvk, VK_FORMAT_B10G11R11_UFLOAT_PACK32);
    CHECK_EQ(etr_vkn_vtx_layout(&w, 0x01, 4, &L, NULL), ETR_VTX_L_OK);   // (location 2 not read: fine)
    CHECK_EQ(etr_vkn_vtx_layout(NULL, locs, 4, &L, spec), ETR_VTX_L_OK); CHECK_EQ(L.nslot, 0); CHECK_EQ(L.locs, 0);   // (no vertex input: every location zeros)
    printf("layout: 3 slots of 3 streams, aligned 0x6, zeros for absent / past nattr / a bad stream; refusals ok\n");
}

static void run_words(void) {
    uint32_t w[ETR_VTX_SLOTS + 1];
    const uint64_t a[4] = {0x0000123480000010ull, 0x0000123480000010ull + 0x7fff0000ull, 0x0000123480000010ull - 0x10000000ull, 0x00001234ffffff00ull};
    CHECK_EQ(etr_vkn_vtx_nwords(4), 5); CHECK_EQ(etr_vkn_vtx_nwords(0), 0);
    CHECK_EQ(etr_vkn_vtx_words(a, 4, w), 0);
    for (uint32_t k = 0; k < 4; k++) CHECK_EQ(etr_vkn_vtx_slot_addr(w, 4, k), a[k]);
    CHECK_EQ(w[0], 0x80000010u); CHECK_EQ(w[1], 0x1234u);
    // the shader's arithmetic: lo + d with the carry, hi + carry + sign(d)
    for (uint32_t k = 1; k < 4; k++) {
        const uint32_t lo = w[0] + w[1 + k], c = lo < w[0], hi = (w[1] & 0xffff) + c + (uint32_t)((int32_t)w[1 + k] >> 31);
        CHECK_EQ(((uint64_t)hi << 32 | lo), a[k]);
    }
    const uint64_t far[2] = {0x100000000ull, 0x100000000ull + 0x80000000ull};
    CHECK_EQ(etr_vkn_vtx_words(far, 2, w), -1);
    const uint64_t big[1] = {1ull << 48};
    CHECK_EQ(etr_vkn_vtx_words(big, 1, w), -1);
    CHECK_EQ(etr_vkn_vtx_slot_addr(w, 0, 0), 0);
    printf("words: 4 slots round trip (negative offsets, a carry), far / past 2^48 refused\n");
}

static void run_pso(void) {
    vkn_pso_vtx v; memset(&v, 0, sizeof v); v.nattr = 2; v.nstream = 1; v.a[0] = (typeof(v.a[0])){0x25, 0, 0, 0}; v.a[1] = (typeof(v.a[1])){0x11, 0, 0, 4}; v.s[0].stride = 8;
    vkn_pso_key k; memset(&k, 0, sizeof k); k.vtx = vkn_pso_vtx_id(&v); CHECK(k.vtx > 0);
    static vkn_pso_src s; memset(&s, 0, sizeof s); s.mod[0] = (VkShaderModule)(uintptr_t)0x10; s.vs_inputs = 0x7;
    s.rec_n = 3; s.rec_loc[0] = 0; s.rec_loc[1] = 1; s.rec_loc[2] = 2; s.rec_stride = 48;
    static vkn_pso_ci ci;
    // unpulled: the layout's attributes at the record locations are left out, location ... (as 3.6б)
    CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &ci), 0); CHECK(ci.st[0].pSpecializationInfo == NULL);
    s.pull = 1; s.vs_inputs = 0; s.spec_n = ETR_VTX_SPEC_N; s.spec_id = ETR_VTX_SPEC_BASE; etr_vtx_lay L;
    CHECK_EQ(etr_vkn_vtx_layout(&v, 0x3, 4, &L, s.spec), 0);
    s.rec_n = 12; for (int r = 0; r < 12; r++) s.rec_loc[r] = (uint8_t)r; s.rec_stride = 192;   // (12 record vectors: a pulled VS's)
    CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &ci), 0);
    CHECK_EQ(ci.vi.vertexBindingDescriptionCount, 1); CHECK_EQ(ci.vb[0].binding, VKN_PSO_REC_BINDING); CHECK_EQ(ci.vb[0].inputRate, VK_VERTEX_INPUT_RATE_INSTANCE);
    CHECK_EQ(ci.vi.vertexAttributeDescriptionCount, 12);
    for (uint32_t i = 0; i < ci.vi.vertexAttributeDescriptionCount; i++) CHECK_EQ(ci.va[i].binding, VKN_PSO_REC_BINDING);
    CHECK(ci.st[0].pSpecializationInfo == &ci.si); CHECK_EQ(ci.si.mapEntryCount, ETR_VTX_SPEC_N); CHECK_EQ(ci.me[11].constantID, ETR_VTX_SPEC_BASE + 11);
    CHECK_EQ(((const uint32_t *)ci.si.pData)[ETR_VTX_SPEC_PER * 1 + ETR_VTX_J_OFF], 4);
    s.spec_n = VKN_PSO_SPEC_MAX + 1; CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &ci), -1);
    s.spec_n = 0; s.rec_n = 13; CHECK_EQ(vkn_pso_fill_ci(&k, &s, 1, &ci), -1);
    printf("pso: a pulled source - the record binding only, 12 record vectors, the specialization map\n");
}

static _Atomic int g_stop;
static void *t_rec(void *p) {
    const int ctx = (int)(intptr_t)p; vkn_pso_vtx v; memset(&v, 0, sizeof v); v.nattr = 1; v.nstream = 1; v.a[0] = (typeof(v.a[0])){0x25, 0, 0, 0}; v.s[0].stride = 4;
    etr_vtx_lay L; etr_vkn_vtx_layout(&v, 1, 4, &L, NULL);
    for (int k = 0; k < 20000; k++) { etr_vkn_vtx_note_draw(ctx, k % 5 == 0 ? ETR_VTX_D_NOADDR : 0, &L, 6); if (k % 100 == 0) etr_vkn_vtx_note_check(ctx, 0, 0); }
    return NULL;
}
static void *t_census(void *p) { (void)p; while (!g_stop) etr_vkn_vtx_census(); return NULL; }
static void run_census(void) {
    etr_vkn_vtx_test_set(1, 3);
    etr_vkn_vtx_note_prog(ETR_VTX_P_OK); etr_vkn_vtx_note_prog(ETR_VTX_P_WORDS);
    pthread_t a, b, c;
    pthread_create(&c, NULL, t_census, NULL); pthread_create(&a, NULL, t_rec, (void *)(intptr_t)5); pthread_create(&b, NULL, t_rec, (void *)(intptr_t)7);
    pthread_join(a, NULL); pthread_join(b, NULL); g_stop = 1; pthread_join(c, NULL);
    CHECK_EQ(etr_vkn_vtx_stat("pulled"), 2 * 16000); CHECK_EQ(etr_vkn_vtx_stat("old"), 2 * 4000); CHECK_EQ(etr_vkn_vtx_stat("old:5"), 2 * 4000);
    CHECK_EQ(etr_vkn_vtx_stat("idx"), 2 * 16000 * 6); CHECK_EQ(etr_vkn_vtx_stat("checks"), 400); CHECK_EQ(etr_vkn_vtx_stat("prog:0"), 1); CHECK_EQ(etr_vkn_vtx_stat("prog:3"), 1);
    CHECK_EQ(etr_vkn_vtx_stat("fmt:0x25"), 2 * 16000 / 8);
    etr_vkn_vtx_census();
    printf("census: 2 recording threads + the census thread\n");
}

int main(void) {
    run_formats();
    run_layout();
    run_words();
    run_pso();
    run_census();
    printf("%d checks, %d failed\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
