// [ETERNAL route B 3.15б] (copied from the old path's xbg_cscull_vs_shim.h, branch cscull) The few GLSL names the generated xbg_cscull_vs.glsl needs to compile as C++ (the CPU reference of the compute cull:
// xbg_cscull.h verify mode, tools/cscull_host). Everything is float32 / int32 arithmetic statement by statement, as the kernel's
// `precise` temporaries are. Included by xbg_cscull_vs_ref.h inside nothing; it opens namespace cscull::ref itself.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>
namespace cscull { namespace ref {
typedef uint32_t uint;
struct vec4 {
    float x, y, z, w;
    vec4() : x(0), y(0), z(0), w(0) {}
    explicit vec4(double f) : x(float(f)), y(float(f)), z(float(f)), w(float(f)) {}
    vec4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
    float &operator[](int i) { return (&x)[i & 3]; }
};
// the packet's constant block (vec4 rows in the generated table's order); set before vs_run
static thread_local const float *g_consts = nullptr;
inline vec4 K(int k) { vec4 v; if (g_consts) { const float *r = g_consts + size_t(k) * 4; v.x = r[0]; v.y = r[1]; v.z = r[2]; v.w = r[3]; } return v; }
inline float fma(float a, float b, float c) { return std::fma(a, b, c); }
inline float floor(float a) { return std::floor(a); }
inline float trunc(float a) { return std::trunc(a); }
inline float fract(float a) { return a - std::floor(a); }
inline float abs(float a) { return std::fabs(a); }
inline float sqrt(float a) { return std::sqrt(a); }
inline float inversesqrt(float a) { return 1.0f / std::sqrt(a); }
inline float min(float a, float b) { return std::fmin(a, b); }   // the non-NaN operand, as the GPU's FMin
inline float max(float a, float b) { return std::fmax(a, b); }
inline float clamp(float a, float lo, float hi) { return std::fmin(std::fmax(a, lo), hi); }
inline bool isnan(float a) { return a != a; }
inline bool isinf(float a) { return std::isinf(a); }
inline int floatBitsToInt(float f) { int i; memcpy(&i, &f, 4); return i; }
inline uint floatBitsToUint(float f) { uint i; memcpy(&i, &f, 4); return i; }
inline float intBitsToFloat(int i) { float f; memcpy(&f, &i, 4); return f; }
inline float uintBitsToFloat(uint i) { float f; memcpy(&f, &i, 4); return f; }
} }
// the generated text's macros (C++ side): float literals, by-reference outputs, no precise qualifier
#define C(x) float(x)
#define VS_OUT(t, n) t &n
#define P
