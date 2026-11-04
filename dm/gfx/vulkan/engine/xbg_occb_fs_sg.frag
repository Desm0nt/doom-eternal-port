#version 450
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_vote : require
layout(early_fragment_tests) in;
layout(location=0) flat in uint dm_slot;
layout(set=0,binding=1,std430) buffer DmOccCounts{uint n[];} dm_occ;
void main(){
    if(gl_HelperInvocation)return;
    if(subgroupAllEqual(dm_slot)){uvec4 b=subgroupBallot(true);if(subgroupElect())atomicAdd(dm_occ.n[dm_slot],subgroupBallotBitCount(b));}
    else atomicAdd(dm_occ.n[dm_slot],1u);
}
