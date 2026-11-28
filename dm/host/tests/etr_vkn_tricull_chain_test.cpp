// [ETERNAL route B, 3.15 26.11] The pass-through proof of hle_etr_vkn_tricull.c on the words the draw path really gives it: every geometry
// bundle of the game's pack (ETR_TC_PACK, work/shaders-live65k) through the graphics chain of hle_etr_vkn_spv.cpp (lone-lane on a 64-lane
// device with every subgroup stage and op - the Turnip of the phone: "subgroup stages 0x3f ops 0x6ff" - and the tidy-ups) and then the
// proof; also the alpha-tested pre-pass pair through the fragment interface check after its chain. Skipped without the pack.
// Built by dm/host/tests/etr_vkn_test.sh with g++ (plain, ASan + UBSan).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>
#include <vulkan/vulkan.h>
#include "../../gfx/vkn/vkn.h"

extern "C" size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out);
extern "C" void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
extern "C" int etr_vkn_tricull_gs_passthrough(const uint32_t *w, size_t n, uint32_t *locs, const char **why);
extern "C" int etr_vkn_gsdead_sink(const uint32_t *w, size_t n, uint32_t binding, uint32_t **out, size_t *on, const char **why);   // [2.5 28.11]
extern "C" int etr_vkn_tricull_fs_iface(const uint32_t *vs, size_t nvs, const uint32_t *fs, size_t nfs, const char **why);
extern "C" const vkn_dev *vkn_device(void) { return nullptr; }
extern "C" VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice, VkPhysicalDeviceProperties2 *) {}
extern "C" { int vkn_mprof_on; void vkn_mprof_tag_names(const char *const *) {} void vkn_mprof_rec_tag_(uint32_t, uint32_t) {} }

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static bool bundle(const std::string &p, uint32_t *stage, std::vector<uint32_t> &w) {
    FILE *f = fopen(p.c_str(), "rb"); if (!f) return false;
    std::vector<uint8_t> b; uint8_t buf[65536]; size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + r);
    fclose(f);
    if (b.size() < 32) return false;
    uint32_t h[8]; memcpy(h, b.data(), 32);
    const uint64_t off = 32 + (uint64_t)h[3] * 32 + (uint64_t)h[4] * 4 + h[5];
    if (h[0] != 0x31534758 || off + h[6] > b.size() || h[6] % 4 || !h[6]) return false;
    *stage = h[2]; w.resize(h[6] / 4); memcpy(w.data(), b.data() + off, h[6]);
    return true;
}
static std::vector<uint32_t> chain(const std::vector<uint32_t> &w, uint32_t stage, uint32_t *applied) {
    uint32_t *o = nullptr; const size_t k = etr_vkn_spv_graphics(w.data(), w.size(), stage, applied, &o);
    std::vector<uint32_t> r = k && o ? std::vector<uint32_t>(o, o + k) : w;
    free(o); return r;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *dir = getenv("ETR_TC_PACK");
    DIR *d = dir ? opendir(dir) : nullptr;
    if (!d) { printf("etr_vkn_tricull_chain_test: skipped (ETR_TC_PACK not set / absent): 0 checks, 0 failed\n"); return 0; }
    std::vector<std::string> gs;
    for (dirent *e; (e = readdir(d));) { const std::string n = e->d_name; if (n.size() > 4 && n.compare(n.size() - 4, 4, ".xgs") == 0) gs.push_back(n); }
    closedir(d);
    for (int tidy = 0; tidy < 2; tidy++) {
        etr_vkn_spv_test_cfg(64, 0x3f, 0x6ff, 0, 1, 0, "", 1, tidy);
        int n = 0, ok = 0, rewritten = 0, sunk = 0;
        for (const std::string &f : gs) {
            uint32_t st = 0; std::vector<uint32_t> w;
            if (!bundle(std::string(dir) + "/" + f, &st, w) || st != 3) continue;
            uint32_t a = 0; const std::vector<uint32_t> c = chain(w, 3, &a);
            const char *why = nullptr; const int v = etr_vkn_tricull_gs_passthrough(c.data(), c.size(), nullptr, &why);
            n++; ok += v == 1; rewritten += a != 0;
            if (v != 1) printf("  %s (chain %#x): %d (%s)\n", f.c_str(), a, v, why);
            int got = 0;   // [2.5 28.11] the sink of s1 on the FINAL words (the pack's s1 sits at binding 15 or 21): changes, the verdict kept
            for (uint32_t b : {15u, 21u}) {
                uint32_t *o = nullptr; size_t on = 0; const char *y = nullptr; const int r = etr_vkn_gsdead_sink(c.data(), c.size(), b, &o, &on, &y);
                if (r > 0) { got++; const char *y2 = nullptr; const int v2 = etr_vkn_tricull_gs_passthrough(o, on, nullptr, &y2); if (v2 != v) printf("  %s: verdict %d after the sink of %u\n", f.c_str(), v2, b); CHECK(v2 == v); }
                else CHECK(r == -1 && y && !strcmp(y, "no storage block at that binding"));
                free(o);
            }
            sunk += got >= 1;   // (some families have s0 / s1 at 15 and 21: both sink; the real slot is in etr_vkn_gsdead_test)
        }
        printf("chain tidy %d: geometry bundles %d, rewritten by the chain %d, pass-through proven after it %d, s1 sunk after it %d\n", tidy, n, rewritten, ok, sunk);
        CHECK(sunk == n);
        CHECK(n > 0); CHECK(ok == n);
        uint32_t s1 = 0, s2 = 0; std::vector<uint32_t> vs, fs;
        if (bundle(std::string(dir) + "/d9c7250c888586b0.xgs", &s1, vs) && bundle(std::string(dir) + "/cd11386aed458a00.xgs", &s2, fs)) {
            uint32_t a1 = 0, a2 = 0; const std::vector<uint32_t> cv = chain(vs, 0, &a1), cf = chain(fs, 4, &a2);
            const char *why = nullptr; const int v = etr_vkn_tricull_fs_iface(cv.data(), cv.size(), cf.data(), cf.size(), &why);
            printf("chain tidy %d: prezdrawalpha fragment interface after the chain (%#x / %#x) -> %d %s\n", tidy, a1, a2, v, why ? why : "");
            CHECK(v == 1);
        }
    }
    printf("etr_vkn_tricull_chain_test: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
