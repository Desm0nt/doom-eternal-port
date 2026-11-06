// [ETERNAL nrec] Host test: for every XGS bundle in a directory, the source-11 storage bindings xbg_spirv_bda_rewrite converts must be exactly the
// ones xbg_spirv_bda_scan then finds in the rewritten module (the engine binds a pointer block only at the scanned ones: a converted binding the
// scan misses gets a plain SSBO whose first 16 bytes the shader takes for a pointer -> GPU fault / DEVICE_LOST).
//   clang++ -std=c++17 -O1 -o bda_scan_test bda_scan_test.cpp ../xbg_spirv_bda.cpp && ./bda_scan_test <shader dir>
#include "../xbg_spirv_bda.h"
// the two XGS structs and the source number of xbg_game.h (that header pulls in Vulkan)
struct xbg_shader_header { uint32_t magic, version, stage, binding_count, input_count, c1_bytes, spirv_bytes, reserved; };
struct xbg_shader_binding { uint32_t binding, type, count, bytes, source, slot, sampler_slot, flags; };
enum { XBG_SOURCE_STORAGE_UBO = 11 };
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>
int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: bda_scan_test <dir with .xgs> [dump dir: guarded rewrites of modules with atomics, for spirv-val]\n"); return 2; }
    size_t dumped = 0;
    size_t files = 0, with = 0, conv = 0, miss = 0, extra = 0, mism_files = 0, written = 0;
    for (auto &e : std::filesystem::directory_iterator(argv[1])) {
        if (e.path().extension() != ".xgs") continue; std::ifstream f(e.path(), std::ios::binary); std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
        if (b.size() < sizeof(xbg_shader_header)) continue; xbg_shader_header h; memcpy(&h, b.data(), sizeof h); if (h.magic != 0x31534758) continue; ++files;
        size_t off = sizeof h; std::vector<xbg_shader_binding> bs(h.binding_count); memcpy(bs.data(), b.data() + off, bs.size() * sizeof(xbg_shader_binding)); off += bs.size() * sizeof(xbg_shader_binding) + h.input_count * 4 + h.c1_bytes;
        if (off + h.spirv_bytes != b.size()) continue; std::vector<uint32_t> w(h.spirv_bytes / 4); memcpy(w.data(), b.data() + off, h.spirv_bytes);
        std::vector<uint32_t> want; for (auto &x : bs) if (x.source == XBG_SOURCE_STORAGE_UBO && x.type == 7 /*STORAGE_BUFFER*/ && x.count == 1) want.push_back(x.binding);
        if (want.empty()) continue; ++with;
        for (int mode = 0; mode <= 2; mode++) {
            std::vector<uint32_t> out, cv; const size_t k = xbg_spirv_bda_rewrite(w.data(), w.size(), want.data(), want.size(), mode, out, &cv);
            if (!k) continue; std::vector<uint32_t> sc, wr; xbg_spirv_bda_scan(out.data(), out.size(), sc, wr);
            std::sort(cv.begin(), cv.end()); std::sort(sc.begin(), sc.end());
            if (mode == 1) { conv += cv.size(); written += wr.size(); }
            if (argc >= 3 && mode >= 1) { bool atom = false; for (size_t i = 5; i < w.size();) { const uint32_t op = w[i] & 0xffff, c = w[i] >> 16; if (op >= 227 && op <= 242) { atom = true; break; } if (!c) break; i += c; }   // [nrec6] the guarded-atomic fix
                if (atom) { std::string p = std::string(argv[2]) + "/" + e.path().stem().string() + ".m" + char('0' + mode) + ".spv"; std::ofstream o(p, std::ios::binary); o.write(reinterpret_cast<const char*>(out.data()), std::streamsize(out.size() * 4)); ++dumped; } }
            if (cv != sc) { ++mism_files; for (uint32_t x : cv) if (!std::count(sc.begin(), sc.end(), x)) ++miss; for (uint32_t x : sc) if (!std::count(cv.begin(), cv.end(), x)) ++extra;
                static int told = 0; if (told++ < 10) { printf("MISMATCH %s mode=%d converted:", e.path().filename().string().c_str(), mode); for (uint32_t x : cv) printf(" %u", x); printf(" scanned:"); for (uint32_t x : sc) printf(" %u", x); printf("\n"); } }
        }
    }
    printf("bda_scan_test: %zu bundles, %zu with source-11 SSBOs, %zu bindings converted (mode 1), %zu written; mismatching rewrites %zu (missed %zu, extra %zu); dumped %zu\n", files, with, conv, written, mism_files, miss, extra, dumped);
    return mism_files ? 1 : 0;
}
