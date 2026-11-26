#version 450
// [ETERNAL route B 3.5] vkn_vis.c, scheme "в" writer kind 1 (DM_VK_NATIVE_VIS_W=1): as vkn_vis_flag.frag, but a fragment stores only
// when the flag does not hold the stamp yet - after the first wave of a bracket that wrote it, the others only read (a stale read just
// stores again: never fewer stores than needed). The same set layout (binding 0 flag, binding 1 the stamp entry, dynamic offset).
layout(early_fragment_tests) in;
layout(constant_id = 0) const uint ring_mask = 32767u;
layout(set = 0, binding = 0, std430) buffer F { uint f[]; };
layout(set = 0, binding = 1) uniform S { uint stamp; };
void main() { const uint i = stamp & ring_mask; if (f[i] != stamp) f[i] = stamp; }
