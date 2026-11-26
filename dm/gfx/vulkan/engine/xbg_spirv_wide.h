// "Wide ballot": the Maxwell warp-aggregation idiom of the translated compute shaders on the FULL subgroup (see xbg_spirv_wide.cpp)
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// What the rewrite saw in a module (reset at every call). why: the first reason the module is left alone (nullptr = rewritten or
// no subgroup use at all), at: its word offset, op: its opcode.
struct xbg_spirv_wide_stats {
    size_t ballots = 0, masks = 0, counts = 0, finds = 0, tests = 0, calls = 0, lanes = 0;   // sites by kind (rewritten ones)
    uint32_t workgroup = 0;      // threads per workgroup from LocalSize (0 = not declared)
    const char *why = nullptr; size_t at = 0; uint32_t op = 0;
};

// Rewrites a compute module translated for Maxwell's 32-lane warp whose ONLY subgroup use is the warp-aggregated append / count
// (ballot -> bit count / find lowest or highest lane / "lanes below me" prefix -> the leader's atomic add -> the base broadcast from the
// leader by the translator's SHFL.IDX helper) so that the warp is the device's whole subgroup at its run-time width: every 32-bit
// ballot / mask word becomes the full 128-bit ballot (uvec4) behind it, bit counts / finds / "any lane" tests read all four words,
// the lane id stays the real SubgroupLocalInvocationId, the helper call becomes a direct subgroup shuffle from the leader. One atomic
// per subgroup instead of one per 32 lanes; the list holds the same entries (their order inside the list may differ, as it already does
// between warps). Exact on any subgroup width (8, 16, 32, 64, 128) and on partial / varying subgroups.
// Refused (0, out empty, st->why says why): any other subgroup operation (votes, other shuffles, quad ops, SubgroupSize / Id), a
// warp aggregate (count, leader, find result, "first lane" test) stored to memory or used by an atomic other than add / sub (per-warp
// slots: the program combines warps itself), workgroup-local warp geometry (local id >> 5, & 31), or anything this does not follow.
size_t xbg_spirv_wide_ballot(const uint32_t *words, size_t count, std::vector<uint32_t> &out, xbg_spirv_wide_stats *st = nullptr);

// Threads per workgroup a compute module declares (OpExecutionMode LocalSize; 0 = none / LocalSizeId).
uint32_t xbg_spirv_workgroup_threads(const uint32_t *words, size_t count);
