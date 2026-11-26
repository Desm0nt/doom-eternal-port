// [ETERNAL route B 3.2] The comparison host test of route B's shader library (dm/host/hle_etr_vkn_shlib.c) against the TRANSLATOR'S LOADER,
// over the WHOLE pack (x86 Linux, WSL g++). The translator is compiled into this program (#include of gfx/vulkan/engine/xbg_game.cpp: its
// anonymous namespace - make_shader, cfg, the rewrite switches - is this file's), xbg_game_initialize is NOT run: the switches its
// initialisation would set are set below from one device model, the same model route B's chain is given (hle_etr_vkn_spv.cpp
// etr_vkn_spv_test_cfg, or its environment-only decision for the "nodev" model). For EVERY <key>.xgs of the directory:
//   old  make_shader(key) = the translator's loader (read, header / extent checks, spv-override, its load-time rewrites; the words it hands
//        to vkCreateShaderModule - mocked here, it keeps the words);
//   new  etr_vkn_shlib_bundle(key) -> etr_vkn_shlib_parse -> route B's chain of that stage (etr_vkn_spv_graphics / etr_vkn_spv_compute_key) =
//        the words route B makes its module from (hle_etr_vkn_draw.c / _comp.c do this before their own set layout);
// and compares them WORD FOR WORD, with one normalisation: the literal of OpDecorate DescriptorSet / Binding (each path lays out its own
// sets: the translator moves the pool arrays to its set 1 (bindless::rewrite), route B to its heap sets (etr_vkn_draw_spv_sets)); plus the
// stage, the vertex input locations and the c1 bytes. A bundle the translator refuses (a capability the model lacks, a pool array it
// cannot mirror) is counted by reason, not compared. spv-override: the first bundle gets its SPIR-V + one OpNop as <parent>/spv-override/
// <key>.spv; both must load the override (one word more than the bundle). One key without a bundle: both "missing".
// argv: model (turnip | stock | mali | nodev | turnip-tidy0 | stock-warp32), the shader directory, [limit]. Exit 0 = no difference.
// Build + run: dm/host/tests/etr_vkn_shlib_test.sh.
#include "../../gfx/vulkan/engine/xbg_game.cpp"
#include <dirent.h>
#include <execinfo.h>
#include <signal.h>
#include <sys/stat.h>
extern "C" {
#include "../hle_etr_vkn_shlib.h"
size_t etr_vkn_spv_graphics(const uint32_t *w, size_t n, uint32_t stage, uint32_t *applied, uint32_t **out);
size_t etr_vkn_spv_compute_key(const uint32_t *w, size_t n, uint32_t subgroup_size, uint64_t key, uint32_t *applied, uint32_t **out);
void etr_vkn_spv_test_cfg(uint32_t sg_size, uint32_t sg_stages, uint32_t sg_ops, int warp32, int lone_wide, int lighting_warp32, const char *keys, int cs, int tidy_on);
int etr_vkn_spv_report(char *b, size_t n);
}

// ---- what the two paths reach outside this program
static std::string g_dir;
extern "C" const char *dm_vk_shader_directory(void) { return g_dir.c_str(); }
extern "C" int etr_vkn_mode(void) { return 1; }
extern "C" void *vkn_device(void) { return nullptr; }   // (route B's chain: no device, the model comes from etr_vkn_spv_test_cfg / the environment)
static std::vector<uint32_t> g_mod_words; static uint64_t g_modules;
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkCreateShaderModule(VkDevice, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *, VkShaderModule *m) {
    g_mod_words.assign(ci->pCode, ci->pCode + ci->codeSize / 4); *m = (VkShaderModule)(uintptr_t)++g_modules; return VK_SUCCESS; }
extern "C" VKAPI_ATTR void VKAPI_CALL vkDestroyShaderModule(VkDevice, VkShaderModule, const VkAllocationCallbacks *) {}
static uint64_t g_logs; static char g_last_log[300]; static void quiet_log(void *, const char *t) { g_logs++; snprintf(g_last_log, sizeof g_last_log, "%s", t); }

static void norm(std::vector<uint32_t> &w) {   // OpDecorate %x DescriptorSet / Binding <n> -> 0
    for (size_t i = 5; i < w.size();) { const uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > w.size()) break;
        if (op == 71 && n >= 4 && (w[i + 2] == 33 || w[i + 2] == 34)) w[i + 3] = 0;
        i += n; }
}
static void on_crash(int sig) { void *f[48]; const int n = backtrace(f, 48); fprintf(stderr, "signal %d\n", sig); backtrace_symbols_fd(f, n, 2); _exit(3); }
static int g_fails, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0); signal(SIGSEGV, on_crash); signal(SIGBUS, on_crash);
    if (argc < 3) { printf("usage: %s model shader-dir [limit]\n", argv[0]); return 2; }
    const std::string model = argv[1]; g_dir = argv[2]; const long limit = argc > 3 ? atol(argv[3]) : 0;
    // ---- the device model: the translator's switches as xbg_game_initialize would set them, route B's chain told the same
    uint32_t sg = 128, stages = 0x3f, ops = 0xff; int warp = 0, tidy = 1;
    if (model == "turnip") {}
    else if (model == "turnip-tidy0") tidy = 0;
    else if (model == "stock") { sg = 64; stages = 0x31; ops = 0x1f; }                 // Qualcomm's driver: no geometry / tessellation subgroups
    else if (model == "stock-warp32") { sg = 64; stages = 0x31; ops = 0x1f; warp = 1; }
    else if (model == "mali") { sg = 16; stages = 0x30; ops = 0x0b; tidy = 0; }        // narrow subgroups, fragment + compute only
    else if (model == "nodev") { sg = 32; stages = 0; ops = 0; }                        // route B decides from the environment alone
    else { printf("unknown model %s\n", model.c_str()); return 2; }
    cfg.shader_directory = g_dir.c_str(); cfg.device = (VkDevice)(uintptr_t)1; cfg.log = quiet_log; cfg.enabled_shader_draw_parameters = VK_TRUE;   // (DrawParameters: 3 vertex bundles)
    { VkBool32 *f = (VkBool32 *)(void *)&cfg.enabled_core; for (size_t i = 0; i < sizeof cfg.enabled_core / sizeof(VkBool32); i++) f[i] = VK_TRUE; }
    subgroup.subgroupSize = sg; subgroup.supportedStages = stages; subgroup.supportedOperations = ops;
    bindless::available = true; warp32 = warp != 0; quad_derivatives = false; invariant_pos = 0; early_z = 1;
    if (model == "nodev") {   // route B: the environment's decision (no device): tidy-ups and quad as the app's environment sets them
        setenv("DM_GFX_LDC_FOLD", "1", 1); setenv("DM_GFX_FORWARD_TEMPS", "1", 1); setenv("DM_GFX_NAN_MINMAX", "1", 1); setenv("DM_GFX_QUAD_DERIVATIVES", "1", 1);
        quad_derivatives = true;
    } else etr_vkn_spv_test_cfg(sg, stages, ops, warp, 1, 0, "", 1, tidy);
    ldc_fold = forward_temps = nan_minmax = tidy != 0; ldc_canon = f2i_notrunc = tidy != 0;
    { char r[600]; etr_vkn_spv_report(r, sizeof r); printf("model %s: subgroup %u stages %#x ops %#x warp32 %d tidy %d; route B's chain: %s\n", model.c_str(), sg, stages, ops, warp, tidy, r); }
    // ---- the keys of the directory
    std::vector<std::string> keys;
    if (DIR *d = opendir(g_dir.c_str())) { for (dirent *e; (e = readdir(d));) { const size_t n = strlen(e->d_name); if (n == 20 && !strcmp(e->d_name + 16, ".xgs")) keys.emplace_back(e->d_name, 16); } closedir(d); }
    std::sort(keys.begin(), keys.end());
    if (limit > 0 && (long)keys.size() > limit) keys.resize(size_t(limit));
    if (keys.empty()) { printf("no bundles in %s\n", g_dir.c_str()); return 2; }
    // ---- spv-override of the first key: its SPIR-V + OpNop (both loaders list / open <parent>/spv-override)
    const std::string parent = g_dir.substr(0, g_dir.find_last_of('/')), ovr_dir = parent + "/spv-override";
    mkdir(ovr_dir.c_str(), 0755);
    std::vector<uint32_t> ovr_words;
    { size_t len = 0; etr_vkn_shlib_test_reset(0, nullptr, 0); uint8_t *b = etr_vkn_shlib_bundle(strtoull(keys[0].c_str(), nullptr, 16), &len); etr_shb s;   // (library off: the file as it is)
      CHECK(b && !etr_vkn_shlib_parse(b, len, &s));
      if (b) { ovr_words.assign((const uint32_t *)(const void *)s.spirv, (const uint32_t *)(const void *)s.spirv + s.nwords); ovr_words.push_back((1u << 16) | 0u); free(b); }
      FILE *f = fopen((ovr_dir + "/" + keys[0] + ".spv").c_str(), "wb"); if (f) { fwrite(ovr_words.data(), 4, ovr_words.size(), f); fclose(f); } }
    etr_vkn_shlib_test_reset(1, nullptr, 256ull << 20);   // the library on (as at DM_VK_NATIVE=1), a fresh listing of the override directory
    // ---- every bundle through both
    uint64_t same = 0, diff = 0, refused_old = 0, refused_new = 0, rewritten_new = 0, by_stage[6] = {0}, diff_meta = 0, pool_shaders = 0; std::map<std::string, uint64_t> why_old;
    const uint64_t t0 = timing_clock();
    for (size_t k = 0; k < keys.size(); k++) {
        const std::string &key = keys[k]; const uint64_t kv = strtoull(key.c_str(), nullptr, 16);
        // new
        size_t len = 0; uint8_t *b = etr_vkn_shlib_bundle(kv, &len); etr_shb s{};
        const bool okn = b && !etr_vkn_shlib_parse(b, len, &s);
        std::vector<uint32_t> nw;
        if (okn) {
            const uint32_t *w = (const uint32_t *)(const void *)s.spirv; uint32_t *o = nullptr, a = 0; size_t n = 0;
            std::vector<uint32_t> base(w, w + s.nwords);
            n = s.stage == 5 ? etr_vkn_spv_compute_key(base.data(), base.size(), sg, kv, &a, &o) : etr_vkn_spv_graphics(base.data(), base.size(), s.stage, &a, &o);
            if (n && o) { nw.assign(o, o + n); free(o); rewritten_new++; } else nw = base;
        } else refused_new++;
        // old
        ShaderTimes tm; std::vector<uint32_t> ow; g_mod_words.clear(); g_last_log[0] = 0;
        std::unique_ptr<Shader> p = make_shader(key, false, tm, &ow);
        if (!p) { refused_old++; why_old[okn ? "refused by the translator (capability / pool array)" : "no usable bundle"]++; if (refused_old <= 6) printf("  refused by the translator: %s (stage %u, %u bindings; its last log line: %s)\n", key.c_str(), okn ? s.stage : 9u, okn ? s.nbind : 0u, g_last_log); free(b); continue; }
        CHECK(g_mod_words == ow);   // what it handed to vkCreateShaderModule
        if (!okn) { diff++; if (diff <= 12) printf("DIFF %s: the translator loaded it, the library did not\n", key.c_str()); continue; }
        if (p->pool_mask) pool_shaders++;
        by_stage[s.stage < 6 ? s.stage : 5]++;
        const bool meta = p->stage == s.stage && p->inputs.size() == s.ninput && !memcmp(p->inputs.data(), s.inputs, 4ull * s.ninput) &&
                          p->c1.size() == s.c1_bytes && (!s.c1_bytes || !memcmp(p->c1.data(), s.c1, s.c1_bytes));
        if (!meta) { diff_meta++; if (diff_meta <= 8) printf("DIFF %s: stage / inputs / c1 differ\n", key.c_str()); }
        std::vector<uint32_t> a = ow, c = nw; norm(a); norm(c);
        if (a == c && meta) same++;
        else if (a != c) {
            diff++;
            if (diff <= 12) { size_t i = 0; while (i < a.size() && i < c.size() && a[i] == c[i]) i++;
                printf("DIFF %s stage %u: translator %zu words, route B %zu; first difference at word %zu (%#x / %#x)\n", key.c_str(), s.stage, a.size(), c.size(), i,
                       i < a.size() ? a[i] : 0u, i < c.size() ? c[i] : 0u); }
        }
        if (k == 0) { CHECK(s.nwords == ovr_words.size()); CHECK(std::vector<uint32_t>((const uint32_t *)(const void *)s.spirv, (const uint32_t *)(const void *)s.spirv + s.nwords) == ovr_words); }
        free(b);
    }
    const double ms = (timing_clock() - t0) / 1e6;
    { size_t len = 7; CHECK(!etr_vkn_shlib_bundle(0x0123456789abcdefull, &len) && len == 0); ShaderTimes tm; CHECK(!make_shader("0123456789abcdef", false, tm)); }   // missing: both
    remove((ovr_dir + "/" + keys[0] + ".spv").c_str()); rmdir(ovr_dir.c_str());
    etr_vkn_shlib_census();
    printf("model %s: %zu bundles (VS %llu, TCS %llu, TES %llu, GS %llu, FS %llu, CS %llu; reading pool arrays %llu) in %.0f ms: word for word equal %llu, DIFFERENT %llu "
           "(stage / inputs / c1 %llu); refused by the translator %llu, by the library %llu; route B's chain rewrote %llu\n",
           model.c_str(), keys.size(), (unsigned long long)by_stage[0], (unsigned long long)by_stage[1], (unsigned long long)by_stage[2], (unsigned long long)by_stage[3],
           (unsigned long long)by_stage[4], (unsigned long long)by_stage[5], (unsigned long long)pool_shaders, ms, (unsigned long long)same, (unsigned long long)diff,
           (unsigned long long)diff_meta, (unsigned long long)refused_old, (unsigned long long)refused_new, (unsigned long long)rewritten_new);
    for (auto &w : why_old) printf("  translator refused: %s %llu\n", w.first.c_str(), (unsigned long long)w.second);
    CHECK(diff == 0 && diff_meta == 0);
    printf("etr_vkn_shlib_test %s: %d checks, %d failed\n", model.c_str(), g_checks, g_fails);
    return g_fails != 0;
}
