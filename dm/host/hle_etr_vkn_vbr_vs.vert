#version 450
// [ETERNAL route B 5.20 V1 2.12] the resolve's vertex stage: one triangle over the whole target
void main() { const vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }
