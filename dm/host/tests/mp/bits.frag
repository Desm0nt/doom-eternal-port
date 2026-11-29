#version 450
// float bits through int math (packing): precise; a merge register through if / else: both stores reach the load
layout(location = 0) in vec4 v0;
layout(location = 0) out vec4 o0;
void main() {
    float a = clamp(v0.x, 0.0, 1.0) * 0.5;
    uint bits = floatBitsToUint(a * 0.5) >> 16u;        // packing: precise
    float m;
    if (v0.y > 0.0) m = clamp(v0.z, 0.0, 1.0) * 0.25; else m = clamp(v0.w, 0.0, 1.0) * 0.75;
    o0 = vec4(uintBitsToFloat(bits << 16u), m * 0.5 + 0.25, a, 1.0);
}
