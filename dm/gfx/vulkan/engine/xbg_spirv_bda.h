// [ETERNAL] Storage buffers from UBO-held 64-bit addresses (source 11) accessed through guarded physical pointers
// (VK_KHR_buffer_device_address), see xbg_spirv_bda.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

// Layout of the 32-byte pointer block the host binds at a converted binding (std430, what the rewritten shader reads):
//   u64 base         device address the shader's offset 0 maps to (guest address translated, or a snapshot copy)
//   u64 oob          device address of a 64-byte scratch slot: every access with word index >= limit lands there instead
//   u32 limit_words  number of 32-bit words the shader may touch from base
//   u32 slot         the scratch slot index (host bookkeeping only)
// Scratch slot layout: words 0 (out-of-range reads and writes land here), 2 = out-of-range access count (mode 2).
struct XbgBdaPointerBlock { uint64_t base, oob; uint32_t limit_words, slot, pad[2]; };
enum { XBG_BDA_OOB_COUNT_OFFSET = 8 };

// Rewrites the set-0 storage-buffer bindings listed in `bindings` (a translator SSBO: Uniform BufferBlock { uint data[]; })
// so that the variable holds an XbgBdaPointerBlock and every data access goes through a PhysicalStorageBuffer pointer:
//   mode 0: p = base + idx * 4 (bare pointer);  mode 1: in = idx < limit_words; p = in ? base + idx * 4 : oob;
//   mode 2: as 1, and !in is counted (atomic add) into the scratch slot's word 2.
// A binding whose accesses are not of the exact translator form (OpAccessChain var 0 idx, used only by OpLoad / OpStore / atomics)
// is left as it is. Deterministic: the warm-up and runtime loaders produce the same words. Adds the Int64 and
// PhysicalStorageBufferAddresses capabilities, the SPV_KHR_physical_storage_buffer extension and the PhysicalStorageBuffer64
// addressing model. Returns the number of bindings converted (0: out is empty and the module is to be used unchanged);
// `converted` (optional) receives their binding numbers.
size_t xbg_spirv_bda_rewrite(const uint32_t *words, size_t count, const uint32_t *bindings, size_t n, int mode,
                             std::vector<uint32_t> &out, std::vector<uint32_t> *converted);

// The bindings a module (already rewritten, e.g. taken from the warm-up loader) accesses through pointer blocks, and those of
// them the shader stores to or applies atomics to (the pointer-block variable of a read-only one carries NonWritable).
void xbg_spirv_bda_scan(const uint32_t *words, size_t count, std::vector<uint32_t> &converted, std::vector<uint32_t> &written);
