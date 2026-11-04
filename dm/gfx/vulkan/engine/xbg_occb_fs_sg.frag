#version 450
// [ETERNAL occbatch] counting fragment shader, one atomic per subgroup (helper lanes leave first; the slot is the draw's, uniform)
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_vote : require
layout(early_fragment_tests) in;
layout(push_constant) uniform DmOccPc{uint slot;} dm_pc;
layout(set=0,binding=0,std430) buffer DmOccCounts{uint n[];} dm_occ;
void main(){
    if(gl_HelperInvocation)return;
    uvec4 b=subgroupBallot(true);
    if(subgroupElect())atomicAdd(dm_occ.n[dm_pc.slot],subgroupBallotBitCount(b));
}
