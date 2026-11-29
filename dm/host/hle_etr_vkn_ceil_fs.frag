#version 450
// [ETERNAL route B 5.1 29.11] hle_etr_vkn_ceil.c, DM_VK_NATIVE_CEIL bits 0x80 / 0x100: the fragment stage of an OPAQUE draw or of the
// full-screen light replaced by one writing a constant into each of its N colour outputs (no reads, no discard, no depth write): the
// pass costs its geometry and its target writes only. N = the pipeline's colour targets 1..8 (-DN=<n>). Diagnostics: the picture breaks.
#if N > 0
layout(location = 0) out vec4 o0;
#endif
#if N > 1
layout(location = 1) out vec4 o1;
#endif
#if N > 2
layout(location = 2) out vec4 o2;
#endif
#if N > 3
layout(location = 3) out vec4 o3;
#endif
#if N > 4
layout(location = 4) out vec4 o4;
#endif
#if N > 5
layout(location = 5) out vec4 o5;
#endif
#if N > 6
layout(location = 6) out vec4 o6;
#endif
#if N > 7
layout(location = 7) out vec4 o7;
#endif
void main() {
    const vec4 k = vec4(0.5, 0.25, 0.125, 1.0);
#if N > 0
    o0 = k;
#endif
#if N > 1
    o1 = k;
#endif
#if N > 2
    o2 = k;
#endif
#if N > 3
    o3 = k;
#endif
#if N > 4
    o4 = k;
#endif
#if N > 5
    o5 = k;
#endif
#if N > 6
    o6 = k;
#endif
#if N > 7
    o7 = k;
#endif
}
