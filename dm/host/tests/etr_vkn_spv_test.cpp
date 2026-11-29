// [ETERNAL route B, pic29 26.11] Host test of the compute chain of dm/host/hle_etr_vkn_spv.cpp (etr_vkn_spv_compute_key): the old path's
// lone_rewrite / warp_rewrite / tidy_rewrite order for stage 5 (xbg_game.cpp), on a synthetic compute module with Maxwell 32-lane warp
// idioms (ballot word 0, lane id, shuffle - the fixture of gfx/vulkan/engine/tests/warp32_test.cpp). fast29 ran only DM_GFX_WARP32 here
// (off on Adreno 740-799), so such modules ran raw on 128-lane subgroups. No device: the switches and device facts come through
// etr_vkn_spv_test_cfg. Built by dm/host/tests/etr_vkn_test.sh with g++ (plain, ASan + UBSan, TSan: two threads decide at once).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <thread>
#include <vector>
#include <vulkan/vulkan.h>
#include "../../gfx/vkn/vkn.h"

extern "C" size_t etr_vkn_spv_compute_key(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t *applied, uint32_t **out);
extern "C" size_t etr_vkn_spv_compute(const uint32_t *w, size_t n, uint32_t subgroup_size, uint32_t **out);
extern "C" void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
extern "C" int etr_vkn_spv_cs_mode(void);
// [wide ballot 26.11]
extern "C" void etr_vkn_spv_test_wide(int wide, int wgwarp, uint32_t sg_min, uint32_t vendor);
extern "C" size_t etr_vkn_spv_compute_twin(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t **out);
extern "C" int etr_vkn_spv_wide_mode(void);
#include "wide/fixtures.inc"
#include "sh/fixtures.inc"   // [3.13]
extern "C" void etr_vkn_spv_test_sh(int sh, uint32_t mask, const char *skip, int w32list);
extern "C" int etr_vkn_spv_twin_kind(uint32_t applied);
extern "C" size_t etr_vkn_spv_compute_twin_kind(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, int kind, uint32_t **out);
extern "C" int etr_vkn_spv_sh_report(char *b, size_t n);
static uint32_t count_op(const uint32_t *w, size_t n, uint32_t opc) { uint32_t k = 0; for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16; if (!c) break; if ((w[i] & 0xffff) == opc) k++; i += c; } return k; }
// the doors of hle_etr_vkn_spv.cpp's init (not reached: the test decides the switches itself)
extern "C" const vkn_dev *vkn_device(void) { return nullptr; }
extern "C" VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2 *) {}

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

using Module = std::vector<uint32_t>;
static void op(Module &m, uint32_t opcode, std::initializer_list<uint32_t> args) { m.push_back((uint32_t(args.size() + 1) << 16) | opcode); m.insert(m.end(), args); }
// warp32_test.cpp's "Full" fixture: a compute entry that reads the lane id, ballots, votes and shuffles (Maxwell 32-lane idioms)
static Module warp_module(uint32_t model = 5) {
    Module m{0x07230203, 0x00010300, 0, 64, 0};
    for (uint32_t cap : {1u, 61u, 62u, 63u, 64u, 65u}) op(m, 17, {cap});
    op(m, 14, {0, 1});
    op(m, 15, {model, 20, 0x6e69616d, 0, 18, 19, 22});
    op(m, 16, {20, 17, 128, 1, 1});
    op(m, 71, {18, 11, 41}); op(m, 71, {19, 11, 4420}); op(m, 71, {22, 11, 28});
    op(m, 19, {1}); op(m, 33, {2, 1}); op(m, 20, {3}); op(m, 21, {4, 32, 0}); op(m, 23, {5, 4, 4}); op(m, 23, {6, 4, 3});
    op(m, 32, {7, 1, 4}); op(m, 32, {8, 1, 5}); op(m, 32, {9, 1, 6}); op(m, 21, {10, 32, 1}); op(m, 32, {11, 1, 10});
    op(m, 43, {4, 12, 0}); op(m, 43, {4, 13, 3}); op(m, 43, {4, 14, 7}); op(m, 43, {4, 15, 32}); op(m, 43, {4, 16, 1032});
    op(m, 59, {7, 18, 1}); op(m, 59, {8, 19, 1}); op(m, 59, {9, 22, 1});
    op(m, 54, {1, 20, 0, 2}); op(m, 248, {21});
    op(m, 61, {4, 30, 18});
    op(m, 61, {6, 31, 22}); op(m, 81, {4, 32, 31, 0}); op(m, 176, {3, 33, 32, 16});
    op(m, 339, {5, 34, 13, 33}); op(m, 81, {4, 35, 34, 0});
    op(m, 61, {5, 36, 19}); op(m, 81, {4, 37, 36, 0});
    op(m, 334, {3, 38, 13, 33}); op(m, 335, {3, 39, 13, 33}); op(m, 345, {4, 40, 13, 32, 14});
    op(m, 65, {7, 41, 19, 12}); op(m, 61, {4, 42, 41});
    op(m, 253, {}); op(m, 56, {});
    return m;
}
// the same module without any subgroup use: a lone OpLoad of the invocation id
static Module plain_module() {
    Module m{0x07230203, 0x00010300, 0, 64, 0};
    op(m, 17, {1}); op(m, 14, {0, 1}); op(m, 15, {5, 20, 0x6e69616d, 0, 22}); op(m, 16, {20, 17, 64, 1, 1}); op(m, 71, {22, 11, 28});
    op(m, 19, {1}); op(m, 33, {2, 1}); op(m, 21, {4, 32, 0}); op(m, 23, {6, 4, 3}); op(m, 32, {9, 1, 6});
    op(m, 59, {9, 22, 1}); op(m, 54, {1, 20, 0, 2}); op(m, 248, {21}); op(m, 61, {6, 31, 22}); op(m, 253, {}); op(m, 56, {});
    return m;
}
static void scan(const uint32_t *w, size_t n, bool *ops, bool *caps) {
    *ops = *caps = false;
    for (size_t i = 5; i < n;) { const uint32_t c = w[i] >> 16, o = w[i] & 65535; if (!c) break; if (o >= 333 && o <= 366) *ops = true; if (o == 17 && w[i + 1] >= 61 && w[i + 1] <= 66) *caps = true; i += c; }
}
enum { ALL_OPS = 0xff, CS = VK_SHADER_STAGE_COMPUTE_BIT, ALL_ST = 0x3f };
static const uint64_t LIGHT = 0x035b70bc3c9a5591ull, OTHER = 0x1122334455667788ull;
// one call: the applied bits; *subgroup = the rewritten (or original) module still has subgroup operations
static uint32_t run(const Module &m, uint32_t sg, uint64_t key, bool *subgroup = nullptr, size_t *words = nullptr) {
    uint32_t *o = nullptr, a = 0xdead; const size_t k = etr_vkn_spv_compute_key(m.data(), m.size(), sg, key, &a, &o);
    CHECK((k == 0) == (o == nullptr)); CHECK((k == 0) == (a == 0));
    bool ops, caps; if (o) scan(o, k, &ops, &caps); else scan(m.data(), m.size(), &ops, &caps);
    if (o) CHECK(o[0] == 0x07230203u);
    if (subgroup) *subgroup = ops || caps;
    if (words) *words = k;
    free(o);
    return a;
}

int main() {
    const Module wm = warp_module(), pm = plain_module();
    bool sgu = false;
    // 1. Turnip (128 lanes, compute runs every subgroup op), DM_GFX_WARP32 off (the Adreno 740-799 policy), lone-wide on: lone-lane, no
    //    subgroup operation left (fast29 left the module raw)
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 0);
    CHECK(etr_vkn_spv_cs_mode() == 1);
    CHECK(run(wm, 128, OTHER, &sgu) == 1); CHECK(!sgu);
    CHECK(run(wm, 64, OTHER, &sgu) == 1); CHECK(!sgu);   // the Qualcomm driver's 64 lanes
    CHECK(run(pm, 128, OTHER) == 0);                      // no subgroup use: untouched
    // the light resolve without the opt-in: lone-lane as well (the old path's default)
    CHECK(run(wm, 128, LIGHT, &sgu) == 1); CHECK(!sgu);
    // 2. DM_GFX_LIGHTING_WARP32=1 (the owner's env): the light resolve gets the exact 32-lane form (subgroup operations stay), others lone-lane
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 1, "", 1, 0);
    CHECK(run(wm, 128, LIGHT, &sgu) == 4); CHECK(sgu);
    CHECK(run(wm, 128, OTHER, &sgu) == 1); CHECK(!sgu);
    // ... but not where compute lacks the operations (the old path's gate): lone-lane
    etr_vkn_spv_test_cfg(128, ALL_ST, 0x1, 0, 1, 1, "", 1, 0);
    CHECK(run(wm, 128, LIGHT, &sgu) == 1); CHECK(!sgu);
    // 3. DM_GFX_WARP32_KEYS: a listed key / "all"
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "aaaa,1122334455667788", 1, 0);
    CHECK(run(wm, 128, OTHER, &sgu) == 4); CHECK(sgu);
    CHECK(run(wm, 128, LIGHT) == 1);
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "all", 1, 0);
    CHECK(run(wm, 128, LIGHT) == 4); CHECK(run(wm, 128, OTHER) == 4);
    // 4. DM_GFX_WARP32=1 (a marker on Adreno 740-799, or other GPUs): the warp32 rewrite, no lone-lane (lone_rewrite leaves compute to it)
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 1, 1, 1, "", 1, 0);
    CHECK(run(wm, 128, LIGHT, &sgu) == 2); CHECK(sgu);
    CHECK(run(wm, 128, OTHER, &sgu) == 2); CHECK(sgu);
    //    ... where compute does not run subgroup operations: lone-lane first, nothing left for warp32
    etr_vkn_spv_test_cfg(128, ALL_ST & ~CS, ALL_OPS, 1, 1, 0, "", 1, 0);
    CHECK(run(wm, 128, OTHER, &sgu) == 1); CHECK(!sgu);
    // 5. a 32-lane subgroup (LDPlayer's GPU): nothing to do where compute runs the operations
    etr_vkn_spv_test_cfg(32, ALL_ST, ALL_OPS, 0, 1, 1, "", 1, 0);
    CHECK(run(wm, 32, OTHER) == 0); CHECK(run(wm, 32, LIGHT) == 0);
    etr_vkn_spv_test_cfg(32, ALL_ST & ~CS, ALL_OPS, 0, 1, 0, "", 1, 0);
    CHECK(run(wm, 32, OTHER) == 1);   // compute without subgroup operations at all: lone-lane (the old path's fallback)
    // DM_GFX_LONE_WIDE=0: no lone-lane for width alone
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 0, 0, "", 1, 0);
    CHECK(run(wm, 128, OTHER, &sgu) == 0); CHECK(sgu);
    // 6. DM_VK_NATIVE_CSREWRITE=0: fast29 (warp32 alone; off here -> raw)
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 1, "", 0, 1);
    CHECK(etr_vkn_spv_cs_mode() == 0);
    CHECK(run(wm, 128, LIGHT, &sgu) == 0); CHECK(sgu);
    CHECK(run(wm, 128, OTHER, &sgu) == 0); CHECK(sgu);
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 1, 1, 0, "", 0, 0);
    CHECK(run(wm, 128, OTHER) == 2);
    {   // the old door gives the same as before
        uint32_t *o = nullptr; const size_t k = etr_vkn_spv_compute(wm.data(), wm.size(), 128, &o); CHECK(k > 0 && o); free(o);
    }
    // 7. the tidy-ups ride along (bits >= 16 only; the module is valid either way), the chain stays deterministic
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 1);
    { size_t n1 = 0, n2 = 0; const uint32_t a1 = run(wm, 128, OTHER, &sgu, &n1), a2 = run(wm, 128, OTHER, nullptr, &n2); CHECK(a1 & 1); CHECK((a1 & ~0x1f0u) == 1); CHECK(a1 == a2 && n1 == n2); CHECK(!sgu); }
    CHECK((run(pm, 128, OTHER) & 0xf) == 0);
    // 8. bad input: no change
    { uint32_t *o = nullptr, a = 7; const uint32_t junk[3] = {1, 2, 3}; CHECK(etr_vkn_spv_compute_key(junk, 3, 128, OTHER, &a, &o) == 0 && !o && a == 0); CHECK(etr_vkn_spv_compute_key(nullptr, 0, 128, 0, nullptr, &o) == 0); }
    // 9. two worker threads at once (the build queue's workers): same answers
    etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 1, "", 1, 0);
    {
        int bad[2] = {0, 0};
        auto job = [&](int t) { for (int i = 0; i < 200; i++) { uint32_t *o = nullptr, a = 0; etr_vkn_spv_compute_key(wm.data(), wm.size(), 128, (i & 1) ? LIGHT : OTHER, &a, &o); if (a != ((i & 1) ? 4u : 1u)) bad[t]++; free(o); } };
        std::thread t0(job, 0), t1(job, 1); t0.join(); t1.join();
        CHECK(bad[0] == 0 && bad[1] == 0);
    }
    // 10. [wide ballot 26.11] DM_VK_NATIVE_WIDEBALLOT / DM_VK_NATIVE_WGWARP on the fixtures of dm/host/tests/wide (the translator's shape)
    {
        const Module ap(k_fix_append, k_fix_append + sizeof k_fix_append / 4), vt(k_fix_vote, k_fix_vote + sizeof k_fix_vote / 4),
                     v32(k_fix_vote32, k_fix_vote32 + sizeof k_fix_vote32 / 4), sl(k_fix_slots, k_fix_slots + sizeof k_fix_slots / 4);
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 0);
        CHECK(run(ap, 128, OTHER) == 1);                       // as pic29 (the test default): lone-lane
        CHECK(etr_vkn_spv_wide_mode() == 0);
        etr_vkn_spv_test_wide(1, 1, 64, 0x5143);               // Turnip on Adreno 750: 128 reported, 64 the smallest
        CHECK(etr_vkn_spv_wide_mode() == 1);
        CHECK(run(ap, 128, OTHER, &sgu) == 8); CHECK(sgu);      // wide: the subgroup operations stay
        CHECK(run(ap, 64, OTHER) == 8);                        // the stock driver's 64
        CHECK(run(ap, 16, OTHER) == 8);                        // Mali's 16: exact there too
        CHECK(run(ap, 32, OTHER) == 0);                        // 32: the raw module is already exact
        CHECK(run(sl, 128, OTHER) == 1);                       // per-warp slots: not wide, lone-lane as today
        CHECK(run(vt, 128, OTHER) == 1);                       // a vote: lone-lane
        CHECK(run(vt, 16, OTHER) == 1);                        // [wide ballot] a 16-lane subgroup: lone-lane, not raw (a Maxwell warp spans two)
        CHECK(run(v32, 128, OTHER, &sgu) == 512); CHECK(sgu);   // a workgroup of 32: one subgroup holds it whole, kept raw
        CHECK(run(v32, 128, LIGHT) == 512);
        etr_vkn_spv_test_wide(1, 1, 16, 0x5143);               // ... not where a subgroup may be narrower than the workgroup
        CHECK(run(v32, 128, OTHER) == 1);
        etr_vkn_spv_test_wide(1, 1, 64, 0x13b5);               // ... nor on another vendor (the "one workgroup per wave" fact is Adreno's)
        CHECK(run(v32, 128, OTHER) == 1);
        etr_vkn_spv_test_wide(1, 0, 64, 0x5143);               // DM_VK_NATIVE_WGWARP=0
        CHECK(run(v32, 128, OTHER) == 1);
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 1, "", 1, 0); etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        CHECK(run(v32, 128, LIGHT) == 4);                      // DM_GFX_LIGHTING_WARP32=1 on its key: the exact warp32 form first (as pic29)
        CHECK(run(v32, 128, OTHER) == 512);                    // other keys of 32 threads: kept raw
        CHECK(run(ap, 128, LIGHT) == 8);                       // a wide-able module goes wide even under the opt-in (exact, cheaper)
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "all", 1, 0); etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        CHECK(run(ap, 128, OTHER) == 8); CHECK(run(sl, 128, OTHER) == 4); CHECK(run(v32, 128, OTHER) == 4);   // DM_GFX_WARP32_KEYS=all: warp32 for the rest
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 1, 1, 0, "", 1, 0); etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        CHECK(run(ap, 128, OTHER) == 2);                       // DM_GFX_WARP32=1 wins (the module goes to warp32, as the old path)
        etr_vkn_spv_test_cfg(128, ALL_ST & ~CS, ALL_OPS, 0, 1, 0, "", 1, 0); etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        CHECK(run(ap, 128, OTHER) == 1);                       // compute without subgroup operations: lone-lane
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 0, 0); etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        CHECK(run(ap, 128, OTHER) == 0); CHECK(etr_vkn_spv_wide_mode() == 0);   // DM_VK_NATIVE_CSREWRITE=0: fast29, nothing of this
        // =2: the twin is today's lone-lane form of the same module
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 0); etr_vkn_spv_test_wide(2, 1, 64, 0x5143);
        CHECK(etr_vkn_spv_wide_mode() == 2); CHECK(run(ap, 128, OTHER) == 8);
        { uint32_t *t = nullptr; const size_t k = etr_vkn_spv_compute_twin(ap.data(), ap.size(), 128, OTHER, &t); CHECK(k > 0 && t);
          bool ops = true, caps = true; if (t) scan(t, k, &ops, &caps); CHECK(!ops); free(t); }
        { uint32_t *t = nullptr; CHECK(etr_vkn_spv_compute_twin(pm.data(), pm.size(), 128, OTHER, &t) == 0 && !t); }
        // [4.2 28.11] =3 (default) and =2: the made-wide module's leader shuffles proven by the control flow (no AllEqual test in main);
        // =1: as on 26.11 (the run-time test)
        { auto shape = [&](int wide, uint32_t *alleq, uint32_t *shfl) {
              etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 0); etr_vkn_spv_test_wide(wide, 1, 64, 0x5143); etr_vkn_spv_test_sh(1, 3, "", 0);
              uint32_t *o = nullptr, a = 0; const size_t k = etr_vkn_spv_compute_key(ap.data(), ap.size(), 128, OTHER, &a, &o);
              *alleq = o ? count_op(o, k, 336) : 99; *shfl = o ? count_op(o, k, 345) : 99; free(o); return a; };
          uint32_t e1, s1, e3, s3, e2, s2;
          CHECK((shape(1, &e1, &s1) & (8 | 1024)) == (8 | 1024)); CHECK((shape(2, &e2, &s2) & (8 | 1024)) == (8 | 1024)); CHECK(etr_vkn_spv_twin_kind(8 | 1024) == 1);
          CHECK((shape(3, &e3, &s3) & (8 | 1024)) == (8 | 1024));
          CHECK(e1 >= 2 && s1 == e1); CHECK(e3 <= 1 && s3 == e3); CHECK(e2 == e3 && s2 == s3);
          CHECK(etr_vkn_spv_twin_kind(8 | 1024) == 0);
          etr_vkn_spv_test_sh(0, 3, "", 0); etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 0); }
        // two threads, wide
        etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        int bad[2] = {0, 0};
        auto job = [&](int t) { for (int i = 0; i < 100; i++) { uint32_t *o = nullptr, a = 0; etr_vkn_spv_compute_key(ap.data(), ap.size(), 128, OTHER, &a, &o); if (a != 8u) bad[t]++; free(o); } };
        std::thread t0(job, 0), t1(job, 1); t0.join(); t1.join();
        CHECK(bad[0] == 0 && bad[1] == 0);
    }
    {   // [3.13 26.11] DM_VK_NATIVE_WARP32_LIST and DM_VK_NATIVE_SH in the chain (the SHFL.BFLY fixture of tests/sh: a warp-aggregated OR)
        const Module bf(k_sh_bfly, k_sh_bfly + sizeof k_sh_bfly / 4);
        const uint64_t LA = 0x20c47bd0b277d3e7ull;   // in list A
        auto key_run = [&](uint64_t key, uint32_t *a, uint32_t *sx, uint32_t *sh, uint32_t *el) {
            uint32_t *o = nullptr; *a = 0; const size_t k = etr_vkn_spv_compute_key(bf.data(), bf.size(), 128, key, a, &o);
            const uint32_t *w = o ? o : bf.data(); const size_t n = o ? k : bf.size();
            *sx = count_op(w, n, 346); *sh = count_op(w, n, 345); *el = count_op(w, n, 333); free(o);
        };
        uint32_t a, sx, sh, el;
        etr_vkn_spv_test_cfg(128, ALL_ST, ALL_OPS, 0, 1, 0, "", 1, 0); etr_vkn_spv_test_wide(1, 1, 64, 0x5143);
        etr_vkn_spv_test_sh(1, 3, "", 1);
        key_run(LA, &a, &sx, &sh, &el);   // list A: warp32 (bit 4 + 2048), the BFLY helper as one ShuffleXor (bit 1024)
        CHECK((a & 4) && (a & 2048) && (a & 1024)); CHECK(!(a & 1)); CHECK(sx == 1); CHECK(sh == 0); CHECK(el == 0);
        key_run(OTHER, &a, &sx, &sh, &el);   // not in the list: lone-lane, nothing for XOR / UNI; ATOM off in mask 3
        CHECK(a & 1); CHECK(!(a & 2048)); CHECK(!(a & 1024)); CHECK(sx == 0 && sh == 0);
        etr_vkn_spv_test_sh(1, 7, "", 1);
        key_run(OTHER, &a, &sx, &sh, &el); CHECK((a & 1) && (a & 1024)); CHECK(el == 2);   // mask 7: the two per-lane ORs aggregated
        etr_vkn_spv_test_sh(1, 3, "", 0);
        key_run(LA, &a, &sx, &sh, &el); CHECK((a & 1) && !(a & 4) && !(a & 2048));        // list off: lone-lane as today
        etr_vkn_spv_test_sh(0, 3, "", 1);
        key_run(LA, &a, &sx, &sh, &el); CHECK((a & 4) && !(a & 1024)); CHECK(sh == 1 && sx == 0);   // SH=0: warp32's shuffle (a loop on Turnip)
        etr_vkn_spv_test_sh(1, 3, "20c47bd0b277d3e7", 1);
        key_run(LA, &a, &sx, &sh, &el); CHECK(!(a & 1024)); CHECK(sh == 1);              // the per-module choice: skipped
        // the twins: list A at =2 -> the lone-lane twin (kind 2); SH=2 -> the unpatched twin (kind 3); none otherwise
        etr_vkn_spv_test_sh(1, 3, "", 2);
        key_run(LA, &a, &sx, &sh, &el); CHECK(etr_vkn_spv_twin_kind(a) == 2);
        { uint32_t *t = nullptr; const size_t k = etr_vkn_spv_compute_twin_kind(bf.data(), bf.size(), 128, LA, 2, &t); CHECK(k && t);
          if (t) { CHECK(count_op(t, k, 345) == 0 && count_op(t, k, 346) == 0); free(t); } }
        etr_vkn_spv_test_sh(2, 3, "", 1);
        key_run(LA, &a, &sx, &sh, &el); CHECK(etr_vkn_spv_twin_kind(a) == 3);
        { uint32_t *t = nullptr; const size_t k = etr_vkn_spv_compute_twin_kind(bf.data(), bf.size(), 128, LA, 3, &t); CHECK(k && t);
          if (t) { CHECK(count_op(t, k, 345) == 1 && count_op(t, k, 346) == 0); free(t); } }   // the warp32 module as it was
        etr_vkn_spv_test_sh(1, 3, "", 1);
        key_run(LA, &a, &sx, &sh, &el); CHECK(etr_vkn_spv_twin_kind(a) == 0);
        char rep[600]; CHECK(etr_vkn_spv_sh_report(rep, sizeof rep) > 0); CHECK(strstr(rep, "DM_VK_NATIVE_WARP32_LIST=1") != nullptr);
        etr_vkn_spv_test_sh(0, 3, "", 0);
    }
    printf("etr_vkn_spv_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
