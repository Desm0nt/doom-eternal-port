#!/usr/bin/env python3
"""[ETERNAL occ] Make the "-occ" Turnip package: occlusion query ends without a GPU drain.

Turnip a7xx (Mesa main 1c3a936, src/freedreno/vulkan/tu_query_pool.cc emit_end_occlusion_query, on GPUs with
has_event_write_sample_count = FD740 / FD750) ends each occlusion query with

    CP_EVENT_WRITE7 ZPASS_DONE (write_sample_count, sample_count_end_offset, write_accum_sample_count_diff), begin_iova
    emit_counter_barrier()  ->  CP_WAIT_FOR_IDLE          (full pipeline drain)

so every vkCmdEndQuery drains the GPU (DOOM Eternal: ~2470 occlusion queries a heavy frame, one per proxy draw). The sample
count accumulation is done by the RB in order with the rest of the pipeline; the WFI only makes the result visible to CP
reads that come right after (vkCmdCopyQueryPoolResults' CP_MEM_TO_MEM, vkGetQueryPoolResults polling the available bit).
The runtime drains once before its query copy instead (xbg_game.cpp occ::copy_drain, DM_GFX_OCC_COPY_WFI, auto-on for a
"-occ" package); host reads happen after the submission's fence.

The patch is one instruction: the CP_WAIT_FOR_IDLE pkt7 header 0x70268000 that tu_CmdEndQueryIndexedEXT<A7XX> stores after
the accumulating ZPASS_DONE becomes the CP_NOP header 0x70108000 (both packets carry no payload, so the stream layout is the
same):   movk w10, #0x7026, lsl #16  (0x72ae04ca)  ->  movk w10, #0x7010, lsl #16  (0x72ae020a).
No compiler or other packet code changes: build-id, pipelineCacheUUID and driverVersion stay those of the input, so the
Vulkan pipeline cache stays valid (pipeguard lists: occ::guard_driver drops the "-occ" suffix).

How the site was found (stripped build, llvm-objdump of the NDK): the 8-byte literal {0x70468003 (pkt7 CP_EVENT_WRITE7,
3 dwords), 0x00007015 (ZPASS_DONE | the three sample-count bits)} at .rodata 0xb1240 is loaded by three functions with the
same shape (query type switch on pool->vk.query_type, cmd->state.pass at +0x4898, cs / draw_cs at +0xcb20 / +0xcbf8): the
A6XX, A7XX and A8XX instances of tu_CmdEndQueryIndexedEXT in instantiation order; the third one stores a CP_BARRIER
after its WFI (CHIP >= A8XX), the first one is A6XX. In the A7XX one (vaddr 0x96ade8) every path of the has_event branch
(0x96bb80: state.pass set -> 0x96c30c) reaches the single WFI store at 0x96c3e0..0x96c3f4, which is followed by the
has_generic_clear test (info +0x2e8) and FD_CCU_INVALIDATE_DEPTH (15) into the epilogue. The device table entry of
FD750 (chip 0x43051401) has has_event_write_sample_count (info +0x2da) = 1 and has_generic_clear = 1.

Usage: turnip_occ_patch.py <stock package dir> <output package dir>
       e.g. work/drivers/turnip27 -> work/drivers/turnip27-occ
"""
import hashlib
import json
import os
import shutil
import struct
import sys

# sha256 of the stock library -> [(file offset, expected word, new word, what)]
PATCHES = {
    # turnip27 "Mesa Turnip v27.0.0-20261029" (The412Banner, Mesa main git 1c3a936, KGSL), libvulkan_freedreno.so
    "053e3e613da2c4f842961c177f11607902d8cd6ac03aa824bff6b59e47eb211d": [
        (0x9683e8, 0x72AE04CA, 0x72AE020A,
         "tu_CmdEndQueryIndexedEXT<A7XX> vaddr 0x96c3e8: occlusion end CP_WAIT_FOR_IDLE -> CP_NOP"),
    ],
}
# Context words around the site (vaddr 0x96c3e4 mov w10, #0x8000 and 0x96c3f0 str w10, [x9], #4): a second guard
CONTEXT = {
    "053e3e613da2c4f842961c177f11607902d8cd6ac03aa824bff6b59e47eb211d": [(0x9683e4, 0x5290000A), (0x9683f0, 0xB800452A)],
}


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__.split("Usage:")[1])
    src, dst = sys.argv[1], sys.argv[2]
    meta = json.load(open(os.path.join(src, "meta.json"), encoding="utf-8"))
    lib = meta["libraryName"]
    data = bytearray(open(os.path.join(src, lib), "rb").read())
    sha = hashlib.sha256(data).hexdigest()
    if sha not in PATCHES:
        sys.exit("unknown library %s (sha256 %s): find the site again (see the docstring) before adding it" % (lib, sha))
    for off, want in CONTEXT.get(sha, []):
        got = struct.unpack_from("<I", data, off)[0]
        if got != want:
            sys.exit("context word at %#x is %#010x, expected %#010x" % (off, got, want))
    for off, old, new, what in PATCHES[sha]:
        got = struct.unpack_from("<I", data, off)[0]
        if got != old:
            sys.exit("word at %#x is %#010x, expected %#010x (%s)" % (off, got, old, what))
        struct.pack_into("<I", data, off, new)
        print("patched %#x: %#010x -> %#010x  %s" % (off, old, new, what))
    os.makedirs(dst, exist_ok=True)
    open(os.path.join(dst, lib), "wb").write(data)
    meta["name"] = meta.get("name", "Turnip") + " occ-nowfi"
    meta["description"] = ("Same Turnip, occlusion query ends without CP_WAIT_FOR_IDLE (A7xx only; dm turnip_occ_patch.py). "
                           "Use with a runtime that drains before its query copies (DM_GFX_OCC_COPY_WFI, auto for -occ). "
                           "Stock: " + meta.get("description", ""))
    json.dump(meta, open(os.path.join(dst, "meta.json"), "w", encoding="utf-8"), indent=2)
    print("wrote %s (%s sha256 %s)" % (dst, lib, hashlib.sha256(data).hexdigest()))


if __name__ == "__main__":
    main()
