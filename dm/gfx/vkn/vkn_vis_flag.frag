#version 450
// [ETERNAL route B 2.6] vkn_vis.c, scheme "в" (plan 4.5): the writer fragment shader of a counted pre-pass draw (depth only on the
// Switch: no fragment shader of its own). Early tests: it runs only for fragments that pass depth / stencil - exactly the samples an
// occlusion query counts - and writes the bracket's stamp into its flag (binding 1: the stamp ring entry of the bracket, a dynamic
// offset). The set number is patched to the draw layout's free set at module creation (vkn_vis_v_module); ring_mask is a constant id 0.
layout(early_fragment_tests) in;
layout(constant_id = 0) const uint ring_mask = 32767u;
layout(set = 0, binding = 0, std430) writeonly buffer F { uint f[]; };
layout(set = 0, binding = 1) uniform S { uint stamp; };
void main() { f[stamp & ring_mask] = stamp; }
