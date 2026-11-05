#version 450
// [ETERNAL occbatch] counting fragment shader: every fragment that passed the early depth / stencil tests adds 1 to the draw's counter
layout(early_fragment_tests) in;
layout(push_constant) uniform DmOccPc{uint slot;} dm_pc;
layout(set=0,binding=0,std430) buffer DmOccCounts{uint n[];} dm_occ;
void main(){atomicAdd(dm_occ.n[dm_pc.slot],1u);}
