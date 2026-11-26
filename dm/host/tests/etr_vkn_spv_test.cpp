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
    printf("etr_vkn_spv_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
