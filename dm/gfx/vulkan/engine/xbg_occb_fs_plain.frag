#version 450
layout(early_fragment_tests) in;
layout(location=0) flat in uint dm_slot;
layout(set=0,binding=1,std430) buffer DmOccCounts{uint n[];} dm_occ;
void main(){atomicAdd(dm_occ.n[dm_slot],1u);}
