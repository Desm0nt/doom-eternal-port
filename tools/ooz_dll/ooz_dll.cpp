// Thin DLL wrapper around powzix/ooz (open-source Kraken/Mermaid/Selkie/Leviathan decoder, GPL-3).
// Build: tools/ooz_dll/build.sh  -> ooz.dll exporting ooz_decompress(src, srclen, dst, dstlen).
#include <sys/types.h>
#include <sys/stat.h>
#define main ooz_cli_main
#include "../ooz/kraken.cpp"
#undef main
extern "C" __declspec(dllexport) int ooz_decompress(const byte *src, size_t src_len, byte *dst, size_t dst_len) {
  return Kraken_Decompress(src, src_len, dst, dst_len);
}
