// Linux / macOS (x86-64) build of the Kraken decoder for tools/eternal_resources.py: the same wrapper as ooz_dll.cpp without
// __declspec. Built by tools/setup_eternal.py: c++ -O2 -shared -fPIC -msse4.1 -I tools/ooz_dll/posix ooz_posix.cpp ... -o libooz.so
#include <sys/types.h>
#include <sys/stat.h>
#define main ooz_cli_main
#include "../ooz/kraken.cpp"
#undef main
extern "C" __attribute__((visibility("default"))) int ooz_decompress(const byte *src, size_t src_len, byte *dst, size_t dst_len) {
  return Kraken_Decompress(src, src_len, dst, dst_len);
}
