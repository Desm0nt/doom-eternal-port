"""Build the DOOM Eternal variant of the shader translator (dmsh_xlate) against a patched COPY of the vendored Ryujinx.

Eternal counterpart of tools/build_dmsh_xlate_doom.py (copied from doom-port). Differences:
  * source: src/dm/gfx/tools/dmsh_xlate_eternal/{Program.cs, dmsh_xlate.csproj} (the DOOM translator + texture / sampler pool lengths from the job);
  * Ryujinx: src/dm/third_party/ryujinx (unmodified Ryujinx 1.3.2) is copied to <out>/ryujinx and PATCHES are applied to the copy, so the vendored
    tree stays unmodified. PATCHES:
      BindlessElimination.IsBindlessAccessAllowed -> always true. id Tech 7 builds most texture handles in the shader:
      (u16 texture index unpacked from a dynamically indexed constant-buffer array) | (sampler id from a constant buffer << 20), or from phis /
      float-to-int conversions. Upstream only accepts handles that come straight from a constant buffer, a shader input or a storage buffer
      ("an artificial limitation ... performance impact", its own comment) and otherwise DELETES the texture instruction (result 0). With the patch
      GenerateBindlessAccess turns them into indexed accesses of descriptor arrays that mirror the NVN texture / sampler pools.
      GlobalToStorage.FindUniqueBaseAddressCb -> for the multi-target path (no offset needed) also accept the single constant-buffer leaf of a
      nested add tree as the storage-buffer base (the tile-raster light / decal binning compute shaders; upstream drops those loads / stores).
      InstEmitFloatArithmetic: Maxwell .FMZ on FFMA / FMUL (0 * x = 0 for inf / NaN).
  2026-10-30 fix set (FIX_PATCHES, NEW_FILES = tools/dmsh_xlate_eternal_patches/*.cs compiled into the Ryujinx copy, PROGRAM_PATCHES = patches of
  the Program.cs COPY; the tree Program.cs stays unmodified, --source-sha reports the patched copy, bin/tree_source.sha the tree):
      G1  32 storage-buffer slots per stage (was 16: 05bbbb9326a5cb67 lost 3 Load + 6 AtomicOr); an address that is provably one UBO pointer
          plus integer offsets on every path (EternalHooks.TryAdditiveBase) becomes a single-target SSBO access when the multi-target search
          finds nothing (8 tile-raster bin shaders lost 14 Loads); every remaining drop is logged with its address expression.
      G4  SULD.D sub-word (U8 / S8 / U16 / S16, no .BA) loads use a formatless integer storage image instead of typed R8 / R16; "[surface]"
          notes inventory every surface instruction.
      G5  vertex attribute numeric class from the IR consumers (EternalHooks.InferVertexAttributeUses): integer-only -> translated again
          with that input declared uint ("[attr]" notes).
      G6  gl_PerVertex without CullDistance and with ClipDistance[8] only on the side that uses it (EternalHooks.ScanClipUse).
      F2I to U64 / S64 with rounding, saturation and NaN -> 0 (EmitF2I64; upstream wrote 32 bits).
  The geometry-interface location compaction (G6) and the pack-level checks are in tools/eternal_shaders_xgs.py.
Usage: build_dmsh_xlate_eternal.py [out dir] (default work/build/dmsh_xlate_eternal); DOTNET=<dotnet executable> (default: dotnet on PATH)
Result: <out>/bin/dmsh_xlate.exe; <out>/bin/source.sha = the embedded source sha (dmsh_xlate --source-sha); <out>/bin/ryujinx.patch.sha.
Inspection: DMSH_GLSL=1 at translation time also writes <key>.glsl next to the .spv (same translation, GLSL target; never packed).
"""
import hashlib, os, shutil, subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
# [setup] the game tree: DM_ETERNAL_DM (a checkout's dm/), else <repository>/dm, else <repository>/src/dm (the port's own layout)
DM = Path(os.environ['DM_ETERNAL_DM']) if os.environ.get('DM_ETERNAL_DM') else next((p for p in (ROOT / 'dm', ROOT / 'src' / 'dm') if p.is_dir()), ROOT / 'dm')
SRC = DM / 'gfx' / 'tools' / 'dmsh_xlate_eternal'
RYU = DM / 'third_party' / 'ryujinx'
FILES = ('Program.cs', 'dmsh_xlate.csproj')
BE = 'src/Ryujinx.Graphics.Shader/Translation/Optimizations/BindlessElimination.cs'
GTS = 'src/Ryujinx.Graphics.Shader/Translation/Optimizations/GlobalToStorage.cs'
FA = 'src/Ryujinx.Graphics.Shader/Instructions/InstEmitFloatArithmetic.cs'
PATCHES = [(BE, '        private static bool IsBindlessAccessAllowed(Operand bindlessHandle)\n        {\n',
            '        // [Eternal] any handle source may become a pool-array access (tools/build_dmsh_xlate_eternal.py)\n'
            '        public static bool AllowAnyHandle = true;\n\n'
            '        private static bool IsBindlessAccessAllowed(Operand bindlessHandle)\n        {\n'
            '            if (AllowAnyHandle) return true;\n\n'),
           (GTS, '        private static SearchResult FindUniqueBaseAddressCb(GtsContext gtsContext, BasicBlock block, Operand globalAddress, bool needsOffset)\n        {\n',
            '        // [Eternal] (tools/build_dmsh_xlate_eternal.py) the tile-raster light / decal binning compute shaders build addresses as nested adds\n'
            '        // ((i << n) + (j * stride + cb[base])) + k. When the upstream search fails and no offset is needed (the multi-target path, which\n'
            '        // selects the buffer at run time by comparing the address with each candidate {base, size}), accept the single constant-buffer\n'
            '        // leaf of the add tree as the base.\n'
            '        private static SearchResult FindUniqueBaseAddressCb(GtsContext gtsContext, BasicBlock block, Operand globalAddress, bool needsOffset)\n        {\n'
            '            SearchResult r = FindUniqueBaseAddressCbUpstream(gtsContext, block, globalAddress, needsOffset);\n'
            '            if (r.Found || needsOffset) return r;\n'
            '            Operand cb = null; int n = 0;\n'
            '            FindCbInAddTree(Utils.FindLastOperation(globalAddress, block), block, ref cb, ref n, 0);\n'
            '            return n == 1 && cb.GetCbufSlot() != 1 && (cb.GetCbufOffset() & 1) == 0 ? new SearchResult(cb.GetCbufSlot(), cb.GetCbufOffset()) : r;\n'
            '        }\n\n'
            '        private static void FindCbInAddTree(Operand o, BasicBlock block, ref Operand cb, ref int n, int depth)\n        {\n'
            '            if (o.Type == OperandType.ConstantBuffer) { cb = o; n++; return; }\n'
            '            if (depth > 8 || o.AsgOp is not Operation op || op.Inst != Instruction.Add) return;\n'
            '            for (int i = 0; i < op.SourcesCount; i++) FindCbInAddTree(Utils.FindLastOperation(op.GetSource(i), block), block, ref cb, ref n, depth + 1);\n'
            '        }\n\n'
            '        private static SearchResult FindUniqueBaseAddressCbUpstream(GtsContext gtsContext, BasicBlock block, Operand globalAddress, bool needsOffset)\n        {\n'),
           # [Eternal] Maxwell .FMZ on FFMA / FMUL (bits 53 / 44, FMUL32I 53): a zero factor makes the product zero, so 0 * inf and
           # 0 * NaN give 0 where IEEE gives NaN. Upstream decodes the flag and ignores it; id Tech 7's shaders rely on it (NaN normals
           # and lighting otherwise, which also poison the temporal auto exposure: black or blown-out frames for the rest of a run).
           # DMSH_NO_FMZ=1 at translation time restores the upstream behaviour.
           (FA, '        private static void EmitFfma(\n',
            '        // [Eternal] .FMZ (tools/build_dmsh_xlate_eternal.py): a zero factor zeroes the other one, so the product is 0 even for inf / NaN\n'
            '        private static void FmzOperands(EmitterContext context, ref Operand srcA, ref Operand srcB)\n        {\n'
            '            Operand zero = ConstF(0f);\n'
            '            Operand aZero = context.FPCompareEqual(srcA, zero);\n'
            '            Operand bZero = context.FPCompareEqual(srcB, zero);\n'
            '            srcA = context.ConditionalSelect(bZero, zero, srcA);\n'
            '            srcB = context.ConditionalSelect(aZero, zero, srcB);\n'
            '        }\n\n'
            '        private static void EmitFfma(\n'),
           (FA, '            srcB = context.FPNegate(srcB, negateB, fpType);\n            srcC = context.FPNegate(srcC, negateC, fpType);\n\n            Operand res = context.FPSaturate(context.FPFusedMultiplyAdd(',
            '            if (!isFP64 && FmzOn && ((context.CurrOp.RawOpCode >> 53) & 3) == 2) FmzOperands(context, ref srcA, ref srcB);   // [Eternal] FFMA.FMZ\n'
            '            srcB = context.FPNegate(srcB, negateB, fpType);\n            srcC = context.FPNegate(srcC, negateC, fpType);\n\n            Operand res = context.FPSaturate(context.FPFusedMultiplyAdd('),
           (FA, '            srcB = context.FPNegate(srcB, negateB, fpType);\n\n            if (scale != MultiplyScale.NoScale)',
            '            if (!isFP64 && FmzOn && ((context.CurrOp.RawOpCode >> (context.CurrOp.Name == InstName.Fmul32i ? 53 : 44)) & 3) == 2) FmzOperands(context, ref srcA, ref srcB);   // [Eternal] FMUL.FMZ\n'
            '            srcB = context.FPNegate(srcB, negateB, fpType);\n\n            if (scale != MultiplyScale.NoScale)'),
           (FA, '        public static void FfmaR(EmitterContext context)\n',
            '        public static bool FmzOn = System.Environment.GetEnvironmentVariable("DMSH_NO_FMZ") == null;   // [Eternal] DMSH_NO_FMZ=1: upstream behaviour\n\n'
            '        public static void FfmaR(EmitterContext context)\n')]


# ---- 2026-10-30 fix set (G1 / G4 / G5 / G6 / F2I64; summary in this script's docstring) ----
GTS_LOG_R = '                            gpuAccessor.Log($"Failed to reserve storage buffer for global memory operation \\"{operation.Inst}\\".");\n'
GTS_LOG_F = '                gpuAccessor.Log($"Failed to find storage buffer for global memory operation \\"{operation.Inst}\\".");\n'
TC = 'src/Ryujinx.Graphics.Shader/Translation/TranslatorContext.cs'
RM = 'src/Ryujinx.Graphics.Shader/Translation/ResourceManager.cs'
DECL = 'src/Ryujinx.Graphics.Shader/CodeGen/Spirv/Declarations.cs'
CONV = 'src/Ryujinx.Graphics.Shader/Instructions/InstEmitConversion.cs'
SURF = 'src/Ryujinx.Graphics.Shader/Instructions/InstEmitSurface.cs'
TFMT = 'src/Ryujinx.Graphics.Shader/TextureFormat.cs'
FIX_PATCHES = [
    # every dropped global-memory operation names its address expression (tools/eternal_shaders_xgs.py lists them in _dropped.txt)
    (GTS, GTS_LOG_R, '                            gpuAccessor.Log($"Failed to reserve storage buffer for global memory operation \\"{operation.Inst}\\". [dropped] address {EternalHooks.Describe(operation.GetSource(0))}");   // [Eternal]\n'),
    (GTS, GTS_LOG_F, '                gpuAccessor.Log($"Failed to find storage buffer for global memory operation \\"{operation.Inst}\\". [dropped] address {EternalHooks.Describe(operation.GetSource(0))}");   // [Eternal]\n'),
    # G5: vertex attribute numeric classes from the IR consumers (EternalHooks.InferVertexAttributeUses; Program.cs re-translates)
    # G6: which side of gl_PerVertex touches ClipDistance (EternalHooks.ScanClipUse; CreatePerVertexStructType below)
    (TC, '            StructuredProgramInfo sInfo = StructuredProgram.MakeStructuredProgram(\n',
     '            EternalHooks.InferVertexAttributeUses(funcs, originalDefinitions.Stage);   // [Eternal] G5\n'
     '            EternalHooks.ScanClipUse(funcs);   // [Eternal] G6\n\n'
     '            StructuredProgramInfo sInfo = StructuredProgram.MakeStructuredProgram(\n'),
    # G1: 32 storage-buffer slots per stage instead of 16 (05bbbb9326a5cb67 tilerastercoarsebincompute addresses 19 distinct buffer pointers;
    # the 17th..19th were "Failed to reserve" and their 3 Load + 6 AtomicOr dropped). _sbSlotWritten is a 32-bit mask, so 32 is the cap.
    # Host: storage_ubo bindings are ordinary STORAGE_BUFFER descriptors (maxPerStageDescriptorStorageBuffers is far above 32 on Adreno 750).
    (RM, '            _sbSlotToBindingMap = new SetBindingPair[16];\n', '            _sbSlotToBindingMap = new SetBindingPair[32];   // [Eternal] G1\n'),
    # G1: an address that is provably one constant-buffer pointer + integer offset on every path becomes a single-target access when the
    # upstream multi-target search finds no candidate (it then made loads return 0 and dropped stores / atomics)
    (GTS, '                // Failed to find the storage buffer directly.\n'
          '                // Try to walk through Phi chains and find all possible constant buffers where\n'
          '                // the base address might be stored.\n'
          '                // Generate a helper function that will check all possible storage buffers and use the right one.\n\n',
     '                // Failed to find the storage buffer directly.\n'
     '                // Try to walk through Phi chains and find all possible constant buffers where\n'
     '                // the base address might be stored.\n'
     '                // Generate a helper function that will check all possible storage buffers and use the right one.\n\n'
     '                // [Eternal] G1 (tools/build_dmsh_xlate_eternal.py, EternalHooks.TryAdditiveBase): no multi-target candidate, but the address is\n'
     '                // provably pointer + offset on every path: access that buffer at address - pointer (the host binds it at the pointer)\n'
     '                if (!EternalMultiTargetsFound(gtsContext, block, operation) && EternalHooks.TryAdditiveBase(globalAddress, out int ebSlot, out int ebOffset))\n'
     '                {\n'
     '                    Operand eOffset = Local();\n'
     '                    node.List.AddBefore(node, new Operation(Instruction.Subtract, eOffset, globalAddress, Cbuf(ebSlot, ebOffset)));\n'
     '                    SearchResult er = new(ebSlot, ebOffset, eOffset);\n'
     '                    gpuAccessor.Log($"[gmem] {operation.Inst} resolved as c{ebSlot}[{ebOffset * 4:x}] + offset (additive base proof)");\n'
     '                    if (CanUseInlineStorageOp(operation, targetLanguage)) return GenerateInlineStorageOp(resourceManager, node, operation, eOffset, er);\n'
     '                    if (!TryGenerateSingleTargetStorageOp(gtsContext, resourceManager, targetLanguage, operation, er, out int eFunctionId)) return null;\n'
     '                    return GenerateCallStorageOp(node, operation, eOffset, eFunctionId);\n'
     '                }\n\n'),
    # the multi-target candidate search of TryGenerateMultiTargetStorageOp, without generating anything
    (GTS, '        private static bool CanUseInlineStorageOp(Operation operation, TargetLanguage targetLanguage)\n',
     '        // [Eternal] G1: true when TryGenerateMultiTargetStorageOp would find at least one candidate (same search, nothing generated)\n'
     '        private static bool EternalMultiTargetsFound(GtsContext gtsContext, BasicBlock block, Operation operation)\n'
     '        {\n'
     '            Queue<PhiNode> phis = new();\n'
     '            HashSet<PhiNode> visited = [];\n'
     '            Operand globalAddress = operation.GetSource(0);\n'
     '            if (globalAddress.AsgOp is Operation addOp && addOp.Inst == Instruction.Add)\n'
     '            {\n'
     '                Operand src1 = addOp.GetSource(0);\n'
     '                Operand src2 = addOp.GetSource(1);\n'
     '                if (src1.Type == OperandType.Constant && src2.Type == OperandType.LocalVariable) globalAddress = src2;\n'
     '                else if (src1.Type == OperandType.LocalVariable && src2.Type == OperandType.Constant) globalAddress = src1;\n'
     '            }\n'
     '            if (globalAddress.AsgOp is PhiNode phi && visited.Add(phi)) phis.Enqueue(phi);\n'
     '            else if (FindUniqueBaseAddressCb(gtsContext, block, operation.GetSource(0), needsOffset: false).Found) return true;\n'
     '            while (phis.TryDequeue(out phi))\n'
     '            {\n'
     '                for (int srcIndex = 0; srcIndex < phi.SourcesCount; srcIndex++)\n'
     '                {\n'
     '                    BasicBlock phiBlock = phi.GetBlock(srcIndex);\n'
     '                    Operand phiSource = phi.GetSource(srcIndex);\n'
     '                    if (FindUniqueBaseAddressCb(gtsContext, phiBlock, phiSource, needsOffset: false).Found) return true;\n'
     '                    if (phiSource.AsgOp is PhiNode phi2 && visited.Add(phi2)) phis.Enqueue(phi2);\n'
     '                }\n'
     '            }\n'
     '            return false;\n'
     '        }\n\n'
     '        private static bool CanUseInlineStorageOp(Operation operation, TargetLanguage targetLanguage)\n'),
    # G6: gl_PerVertex without CullDistance (never written: Maxwell / the IR have none) and with ClipDistance[8] only on the side that uses it
    (DECL, '                    SpvInstruction perVertexInputStructType = CreatePerVertexStructType(context);\n',
     '                    SpvInstruction perVertexInputStructType = CreatePerVertexStructType(context, isOutput: false);   // [Eternal] G6\n'),
    (DECL, '                SpvInstruction perVertexOutputStructType = CreatePerVertexStructType(context);\n',
     '                SpvInstruction perVertexOutputStructType = CreatePerVertexStructType(context, isOutput: true);   // [Eternal] G6\n'),
    (DECL, '                DecorateTfo(IoVariable.ClipDistance, 2);\n',
     '                if ((EternalHooks.ClipUse & 2) != 0) DecorateTfo(IoVariable.ClipDistance, 2);   // [Eternal] G6: member 2 exists only when used\n'),
    (DECL, '        private static SpvInstruction CreatePerVertexStructType(CodeGenContext context)\n'
           '        {\n'
           '            SpvInstruction vec4FloatType = context.TypeVector(context.TypeFP32(), 4);\n'
           '            SpvInstruction floatType = context.TypeFP32();\n'
           '            SpvInstruction array8FloatType = context.TypeArray(context.TypeFP32(), context.Constant(context.TypeU32(), 8));\n'
           '            SpvInstruction array1FloatType = context.TypeArray(context.TypeFP32(), context.Constant(context.TypeU32(), 1));\n\n'
           '            SpvInstruction perVertexStructType = context.TypeStruct(true, vec4FloatType, floatType, array8FloatType, array1FloatType);\n\n'
           '            context.Name(perVertexStructType, "gl_PerVertex");\n\n'
           '            context.MemberName(perVertexStructType, 0, "gl_Position");\n'
           '            context.MemberName(perVertexStructType, 1, "gl_PointSize");\n'
           '            context.MemberName(perVertexStructType, 2, "gl_ClipDistance");\n'
           '            context.MemberName(perVertexStructType, 3, "gl_CullDistance");\n',
     '        // [Eternal] G6 (tools/build_dmsh_xlate_eternal.py): no CullDistance member; ClipDistance[8] only when this side accesses it\n'
     '        private static SpvInstruction CreatePerVertexStructType(CodeGenContext context, bool isOutput)\n'
     '        {\n'
     '            bool clip = (EternalHooks.ClipUse & (isOutput ? 2 : 1)) != 0;\n'
     '            SpvInstruction vec4FloatType = context.TypeVector(context.TypeFP32(), 4);\n'
     '            SpvInstruction floatType = context.TypeFP32();\n\n'
     '            SpvInstruction perVertexStructType = clip\n'
     '                ? context.TypeStruct(true, vec4FloatType, floatType, context.TypeArray(context.TypeFP32(), context.Constant(context.TypeU32(), 8)))\n'
     '                : context.TypeStruct(true, vec4FloatType, floatType);\n\n'
     '            context.Name(perVertexStructType, "gl_PerVertex");\n\n'
     '            context.MemberName(perVertexStructType, 0, "gl_Position");\n'
     '            context.MemberName(perVertexStructType, 1, "gl_PointSize");\n'
     '            if (clip) context.MemberName(perVertexStructType, 2, "gl_ClipDistance");\n'),
    (DECL, '            context.MemberDecorate(perVertexStructType, 2, Decoration.BuiltIn, (LiteralInteger)BuiltIn.ClipDistance);\n'
           '            context.MemberDecorate(perVertexStructType, 3, Decoration.BuiltIn, (LiteralInteger)BuiltIn.CullDistance);\n',
     '            if (clip) context.MemberDecorate(perVertexStructType, 2, Decoration.BuiltIn, (LiteralInteger)BuiltIn.ClipDistance);   // [Eternal] G6\n'),
    # G4 inventory: every surface instruction names its mode / size / addressing in the notes ("[surface] ..."; tools/eternal_shaders_xgs.py lists
    # them in _fixes.json), so typed sub-word storage images (R8 / R16 from SULD.D / SUST.D sizes) can be matched against the images the game binds
    (SURF, '            bool useComponents,\n            bool byteAddress,\n            bool isBindless)\n        {\n            if (srcB == RegisterConsts.RegisterZeroIndex)\n',
     '            bool useComponents,\n            bool byteAddress,\n            bool isBindless)\n        {\n'
     '            context.TranslatorContext.GpuAccessor.Log($"[surface] SULD{(useComponents ? ".P" : ".D")} {dimensions} size={(useComponents ? "rgba" + (int)componentMask : size.ToString())} ba={byteAddress} bindless={isBindless} at 0x{context.CurrOp.Address:X}");   // [Eternal]\n'
     '            if (srcB == RegisterConsts.RegisterZeroIndex)\n'),
    (SURF, '            bool useComponents,\n            bool byteAddress,\n            bool isBindless)\n        {\n            SamplerType type = ConvertSamplerType(dimensions);\n',
     '            bool useComponents,\n            bool byteAddress,\n            bool isBindless)\n        {\n'
     '            context.TranslatorContext.GpuAccessor.Log($"[surface] SUST{(useComponents ? ".P" : ".D")} {dimensions} size={(useComponents ? "rgba" + (int)componentMask : size.ToString())} ba={byteAddress} bindless={isBindless} at 0x{context.CurrOp.Address:X}");   // [Eternal]\n'
     '            SamplerType type = ConvertSamplerType(dimensions);\n'),
    (SURF, '            bool byteAddress,\n            bool isBindless)\n        {\n            SamplerType type = ConvertSamplerType(dimensions);\n\n            if (type == SamplerType.None)\n            {\n                context.TranslatorContext.GpuAccessor.Log("Invalid image reduction sampler type.");\n',
     '            bool byteAddress,\n            bool isBindless)\n        {\n'
     '            context.TranslatorContext.GpuAccessor.Log($"[surface] SURED {dimensions} op={atomicOp} size={size} ba={byteAddress} bindless={isBindless} at 0x{context.CurrOp.Address:X}");   // [Eternal]\n'
     '            SamplerType type = ConvertSamplerType(dimensions);\n\n            if (type == SamplerType.None)\n            {\n                context.TranslatorContext.GpuAccessor.Log("Invalid image reduction sampler type.");\n'),
    (SURF, '            bool compareAndSwap)\n        {\n            SamplerType type = ConvertSamplerType(dimensions);\n',
     '            bool compareAndSwap)\n        {\n'
     '            context.TranslatorContext.GpuAccessor.Log($"[surface] SUATOM {dimensions} op={atomicOp} size={size} ba={byteAddress} bindless={isBindless} cas={compareAndSwap} at 0x{context.CurrOp.Address:X}");   // [Eternal]\n'
     '            SamplerType type = ConvertSamplerType(dimensions);\n'),
    # G4: SULD.D (raw data load, no format conversion) of a sub-word element (U8 / S8 / U16 / S16) WITHOUT .BA reads the low 1 / 2 bytes of
    # texel (x, y): the coordinates are texel coordinates of whatever surface is bound, its texel size comes from the descriptor. Ryujinx
    # declared that as a typed R8ui / R8i / R16ui / R16i storage image, which is only valid for a 1- / 2-byte-texel image (PS 760d24bb78ae4283
    # binding 88 gets a 4-byte RGBA8 image: no R8 view exists, VVL StorageImage-FormatMismatch). Declared formatless (Format Unknown,
    # StorageImageReadWithoutFormat) with the integer sampled type instead, the read returns the texel's first channel bits for an integer
    # view of the image's own texel size (R8_UINT for an R8 image, R32_UINT for an RGBA8 one) and the existing zero / sign extension keeps the
    # low 8 / 16 bits: Maxwell's value for both. All 30 such loads in the live set (27 stages: VRS tile masks of drawpostprocess /
    # computepostprocess / computevrsdownsampletiles2x2 / vrsdebug / computevisorraindrops) are of this kind; there are no sub-word SUST.D
    # stores and no .BA sub-word loads (those would need byte addressing inside the texel and stay typed; the "[surface]" notes list them).
    # Host requirement: a formatless integer storage image read (binding flags bit 1, scalar kind uint / sint) needs an integer view of the
    # image's texel size when the image's own format is not integer (src/dm runtime, storage_int_view).
    (TFMT, '        R11G11B10Float,\n    }\n',
     '        R11G11B10Float,\n'
     '        UnknownUint,   // [Eternal] G4: formatless storage image with an unsigned / signed integer sampled type\n'
     '        UnknownSint,\n    }\n'),
    (TFMT, '                case TextureFormat.R10G10B10A2Uint:\n                    return AggregateType.U32;\n',
     '                case TextureFormat.R10G10B10A2Uint:\n                case TextureFormat.UnknownUint:   // [Eternal] G4\n                    return AggregateType.U32;\n'),
    (TFMT, '                case TextureFormat.R32G32B32A32Sint:\n                    return AggregateType.S32;\n',
     '                case TextureFormat.R32G32B32A32Sint:\n                case TextureFormat.UnknownSint:   // [Eternal] G4\n                    return AggregateType.S32;\n'),
    (DECL, '                TextureFormat.R11G11B10Float => ImageFormat.R11fG11fB10f,\n                _ => throw new ArgumentException($"Invalid texture format \\"{format}\\"."),\n',
     '                TextureFormat.R11G11B10Float => ImageFormat.R11fG11fB10f,\n'
     '                TextureFormat.UnknownUint or TextureFormat.UnknownSint => ImageFormat.Unknown,   // [Eternal] G4\n'
     '                _ => throw new ArgumentException($"Invalid texture format \\"{format}\\"."),\n'),
    (SURF, '                int components = GetComponents(size);\n                int compMask = (1 << components) - 1;\n\n                Operand[] dests = new Operand[components];\n',
     '                int components = GetComponents(size);\n                int compMask = (1 << components) - 1;\n\n'
     '                bool subWordTexel = !byteAddress && size is SuSize.U8 or SuSize.S8 or SuSize.U16 or SuSize.S16;   // [Eternal] G4\n\n'
     '                Operand[] dests = new Operand[components];\n'),
    (SURF, '                TextureFormat format = GetTextureFormat(size);\n\n                SetBindingPair setAndBinding = isBindless ? default : context.ResourceManager.GetTextureOrImageBinding(\n                    Instruction.ImageLoad,\n',
     '                TextureFormat format = subWordTexel ? (size is SuSize.S8 or SuSize.S16 ? TextureFormat.UnknownSint : TextureFormat.UnknownUint) : GetTextureFormat(size);   // [Eternal] G4\n\n'
     '                SetBindingPair setAndBinding = isBindless ? default : context.ResourceManager.GetTextureOrImageBinding(\n                    Instruction.ImageLoad,\n'),
    # 64-bit F2I (3df41ed5377fd3b3 printf3d: F2I.U64.F64.TRUNC): both result words with Maxwell / PTX cvt semantics (EmitF2I64)
    (CONV, '            if (dstType == IDstFmt.U64)\n'
           '            {\n'
           '                context.TranslatorContext.GpuAccessor.Log("Unimplemented 64-bits F2I.");\n'
           '            }\n',
     '            if (dstType is IDstFmt.U64 or IDstFmt.S64)   // [Eternal] upstream logged U64 (and silently truncated S64) to 32 bits\n'
     '            {\n'
     '                EmitF2I64(context, srcType, dstType == IDstFmt.S64, roundingMode, src, rd, absolute, negate);\n'
     '                return;\n'
     '            }\n'),
    (CONV, '        private static void EmitF2I(\n',
     '        // [Eternal] F2I to a 64-bit integer (tools/build_dmsh_xlate_eternal.py). Maxwell (PTX cvt.rni/rmi/rpi/rzi.{u,s}64) semantics: round by the\n'
     '        // instruction\'s mode, saturate to [0, 2^64 - 1] / [-2^63, 2^63 - 1], NaN -> 0; low word to rd, high word to rd + 1. Exact for every\n'
     '        // in-range value (see the magnitude split below).\n'
     '        private static void EmitF2I64(EmitterContext context, DstFmt srcType, bool signed, RoundMode2 roundingMode, Operand src, int rd, bool absolute, bool negate)\n'
     '        {\n'
     '            Instruction fpType = srcType.ToInstFPType();\n'
     '            bool f64 = srcType == DstFmt.F64;\n'
     '            Operand K(double v) => f64 ? context.PackDouble2x32(v) : ConstF((float)v);\n'
     '            Operand t = context.FPAbsNeg(src, absolute, negate, fpType);\n'
     '            t = roundingMode switch\n'
     '            {\n'
     '                RoundMode2.Round => context.FPRound(t, fpType),\n'
     '                RoundMode2.Floor => context.FPFloor(t, fpType),\n'
     '                RoundMode2.Ceil => context.FPCeiling(t, fpType),\n'
     '                _ => context.FPTruncate(t, fpType),\n'
     '            };\n'
     '            double low = signed ? -9223372036854775808.0 : 0.0;                         // smallest value in range\n'
     '            double high = signed ? 9223372036854775808.0 : 18446744073709551616.0;     // first value past the range\n'
     '            double highIn = high - (f64 ? 2048.0 : 1099511627776.0) / (signed ? 2 : 1);  // largest value of the source type below it\n'
     '            Operand isNan = context.IsNan(t, fpType);\n'
     '            Operand inHigh = context.FPCompareLess(t, K(high), fpType);   // false for NaN and for t >= high\n'
     '            Operand belowLow = context.FPCompareLess(t, K(low), fpType);\n'
     '            Operand c = context.FPMinimum(context.FPMaximum(t, K(low), fpType), K(highIn), fpType);   // keeps the conversions below in range\n'
     '            // magnitude split (exact: a is an integer <= 2^64 - ulp, lo = a mod 2^32 has no more significant bits than a), then the\n'
     '            // two\'s complement negation in integer arithmetic for a negative signed value (2^32 - |t| would not be exact in FP32)\n'
     '            Operand mag = signed ? context.FPAbsolute(c, fpType) : c;\n'
     '            Operand hiF = context.FPFloor(context.FPMultiply(mag, K(1.0 / 4294967296.0), fpType), fpType);\n'
     '            Operand loF = context.FPFusedMultiplyAdd(hiF, K(-4294967296.0), mag, fpType);\n'
     '            Operand lo = f64 ? context.FP64ConvertToU32(loF) : context.FP32ConvertToU32(loF);\n'
     '            Operand hi = f64 ? context.FP64ConvertToU32(hiF) : context.FP32ConvertToU32(hiF);\n'
     '            if (signed)\n'
     '            {\n'
     '                Operand neg = context.FPCompareLess(c, K(0.0), fpType);\n'
     '                Operand nlo = context.IAdd(context.BitwiseNot(lo), Const(1));\n'
     '                Operand nhi = context.IAdd(context.BitwiseNot(hi), context.ConditionalSelect(context.ICompareEqual(lo, Const(0)), Const(1), Const(0)));\n'
     '                lo = context.ConditionalSelect(neg, nlo, lo);\n'
     '                hi = context.ConditionalSelect(neg, nhi, hi);\n'
     '            }\n'
     '            lo = context.ConditionalSelect(inHigh, lo, Const(-1));\n'
     '            hi = context.ConditionalSelect(inHigh, hi, Const(signed ? int.MaxValue : -1));\n'
     '            lo = context.ConditionalSelect(belowLow, Const(0), lo);\n'
     '            hi = context.ConditionalSelect(belowLow, Const(signed ? int.MinValue : 0), hi);\n'
     '            lo = context.ConditionalSelect(isNan, Const(0), lo);\n'
     '            hi = context.ConditionalSelect(isNan, Const(0), hi);\n'
     '            context.Copy(GetDest(rd), lo);\n'
     '            context.Copy(GetDest2(rd), hi);\n'
     '        }\n\n'
     '        private static void EmitF2I(\n'),
]
PATCHES = PATCHES + FIX_PATCHES
# [Eternal 2026-11-03] multi-target fix (G7): in game uniform buffers (not c0's NVN {address, size} descriptors) cb[+2] is the next 8-byte
# pointer, not a size, and the first candidate in cb order won even when the address belongs to a later one; the light-binning shaders lost or
# misrouted their storage accesses (missing direct light, lights flashing in at some view angles). Nearest base at or below the address is
# selected (no size), and game-UBO candidates are indexed from their exact base like the single-target path. Changes 58 bundles.
MULTITARGET_PATCHES = [(GTS, '            Operand globalAddressLow = Argument(0);\n            Operand globalAddressHigh = Argument(1);\n\n            foreach (uint targetCb in targetCbs)\n            {\n                (int sbCbSlot, int sbCbOffset) = UnpackCbSlotAndOffset(targetCb);\n\n                Operand baseAddrLow = Cbuf(sbCbSlot, sbCbOffset);\n', "            Operand globalAddressLow = Argument(0);\n            Operand globalAddressHigh = Argument(1);\n\n            // [Eternal] ssbofix: a game uniform buffer (not the driver's c0 {address, size} descriptors) holds bare 8-byte pointers, so\n            // cb[+2] is the next pointer, not a size, and the first candidate in cb order whose base lies below the address won even when the\n            // address belongs to a later candidate. Select the candidate with the nearest base at or below the address instead (no size\n            // needed), and index it from its exact base like the single-target path does (the host binds the buffer at the pointer).\n            bool eternalNearest = targetCbs.Count > 1 && targetCbs.TrueForAll(t => UnpackCbSlotAndOffset(t).Item1 != 0);\n            bool eternalExact = targetCbs.TrueForAll(t => UnpackCbSlotAndOffset(t).Item1 != 0);\n            Operand eternalSel = null;\n            if (eternalNearest)\n            {\n                Operand best = Const(-1);\n                eternalSel = Const(-1);\n                for (int ti = 0; ti < targetCbs.Count; ti++)\n                {\n                    (int es, int eo) = UnpackCbSlotAndOffset(targetCbs[ti]);\n                    Operand eLow = Cbuf(es, eo);\n                    Operand eOff = context.ISubtract(globalAddressLow, eLow);\n                    Operand eBorrow = context.ICompareLessUnsigned(globalAddressLow, eLow);\n                    Operand eHigh = context.ICompareEqual(context.IAdd(globalAddressHigh, eBorrow), Cbuf(es, eo + 1));\n                    Operand eCloser = context.ICompareLessUnsigned(eOff, best);\n                    Operand eBetter = context.BitwiseAnd(eHigh, eCloser);\n                    best = context.ConditionalSelect(eBetter, eOff, best);\n                    eternalSel = context.ConditionalSelect(eBetter, Const(ti), eternalSel);\n                }\n            }\n            int eternalIndex = -1;\n\n            foreach (uint targetCb in targetCbs)\n            {\n                eternalIndex++;\n                (int sbCbSlot, int sbCbOffset) = UnpackCbSlotAndOffset(targetCb);\n\n                Operand baseAddrLow = Cbuf(sbCbSlot, sbCbOffset);\n"),
                      (GTS, '                Operand offset = context.ISubtract(globalAddressLow, baseAddrLow);\n                Operand borrow = context.ICompareLessUnsigned(globalAddressLow, baseAddrLow);\n\n                Operand inRangeLow = context.ICompareLessUnsigned(offset, size);\n\n                Operand addrHighBorrowed = context.IAdd(globalAddressHigh, borrow);\n\n                Operand inRangeHigh = context.ICompareEqual(addrHighBorrowed, baseAddrHigh);\n\n                Operand inRange = context.BitwiseAnd(inRangeLow, inRangeHigh);\n\n                Operand lblSkip = Label();\n                context.BranchIfFalse(lblSkip, inRange);\n', '                Operand offset = context.ISubtract(globalAddressLow, baseAddrLow);\n                Operand borrow = context.ICompareLessUnsigned(globalAddressLow, baseAddrLow);\n\n                Operand addrHighBorrowed = context.IAdd(globalAddressHigh, borrow);\n\n                Operand inRangeHigh = context.ICompareEqual(addrHighBorrowed, baseAddrHigh);\n\n                Operand inRange;\n                if (eternalNearest)\n                {\n                    inRange = context.ICompareEqual(eternalSel, Const(eternalIndex));\n                }\n                else if (eternalExact)\n                {\n                    inRange = inRangeHigh;   // one game-UBO candidate: any address from its base on (no size there)\n                }\n                else\n                {\n                    Operand inRangeLow = context.ICompareLessUnsigned(offset, size);\n                    inRange = context.BitwiseAnd(inRangeLow, inRangeHigh);\n                }\n\n                Operand lblSkip = Label();\n                context.BranchIfFalse(lblSkip, inRange);\n'),
                      (GTS, '\n                SearchResult result = new(sbCbSlot, sbCbOffset);\n\n                int alignment = gpuAccessor.QueryHostStorageBufferOffsetAlignment();\n\n                Operand baseAddressMasked = context.BitwiseAnd(baseAddrLow, Const(-alignment));\n                Operand hostOffset = context.ISubtract(globalAddressLow, baseAddressMasked);\n\n                if (!TryGenerateStorageOp(\n', '\n                SearchResult result = new(sbCbSlot, sbCbOffset);\n\n                int alignment = eternalExact ? 1 : gpuAccessor.QueryHostStorageBufferOffsetAlignment();   // [Eternal] ssbofix: exact base\n\n                Operand baseAddressMasked = alignment == 1 ? baseAddrLow : context.BitwiseAnd(baseAddrLow, Const(-alignment));\n                Operand hostOffset = context.ISubtract(globalAddressLow, baseAddressMasked);\n\n                if (!TryGenerateStorageOp(\n')]
PATCHES = PATCHES + MULTITARGET_PATCHES
# new C# files compiled into the Ryujinx.Graphics.Shader copy: <path in the copy> -> source under tools/dmsh_xlate_eternal_patches
PATCH_DIR = ROOT / 'tools' / 'dmsh_xlate_eternal_patches'
NEW_FILES = {'src/Ryujinx.Graphics.Shader/Translation/EternalHooks.cs': 'EternalHooks.cs'}
# patches of the Program.cs COPY (the tree file src/dm/gfx/tools/dmsh_xlate_eternal/Program.cs stays unmodified; --source-sha reports the patched copy)
PROGRAM_PATCHES = [
    # G5: a vertex shader whose attribute location is consumed only by integer operations is translated again with that input declared
    # uint (Ryujinx then declares a uvec4 input and keeps its bits: Maxwell's raw integer register). The host reflects the class from the
    # SPIR-V (xbg_vertex_input_classes) and must bind an integer vertex format there; a non-empty job "attr" wins.
    ('                (ShaderProgram p, UInt128? linked) = Translate(code, job, acc, flags);\n',
     '                (ShaderProgram p, UInt128? linked) = Translate(code, job, acc, flags);\n'
     '                if ((string)job["stage"] == "vs" && (job["attr"] == null || job["attr"] is JsonObject { Count: 0 }) && EternalHooks.AttributeUses is int[,] au)   // [Eternal] G5\n'
     '                {\n'
     '                    var attr = new JsonObject(); var why = new List<string>();\n'
     '                    for (int l = 0; l < 32; l++)\n'
     '                    {\n'
     '                        if (au[l, 1] > 0 && au[l, 0] == 0) { attr[l.ToString()] = "uint"; why.Add($"[attr] vertex input location {l} declared uint (components 0x{au[l, 3]:x}): {au[l, 1]} integer consumers ({au[l, 2]} signed-only), 0 float"); }\n'
     '                        else if (au[l, 1] > 0) why.Add($"[attr] vertex input location {l} kept float: {au[l, 0]} float and {au[l, 1]} integer consumers");\n'
     '                    }\n'
     '                    if (attr.Count > 0) { job["attr"] = attr; acc = new Accessor(code, job); (p, linked) = Translate(code, job, acc, flags); }\n'
     '                    acc.Notes.AddRange(why);\n'
     '                }\n'),
    # DMSH_GLSL=1: also write <key>.glsl (the same translation with the GLSL target; inspection only, not packed)
    ('                File.WriteAllBytes(Path.Combine(outDir, key + ".spv"), p.BinaryCode);\n',
     '                File.WriteAllBytes(Path.Combine(outDir, key + ".spv"), p.BinaryCode);\n'
     '                if (Environment.GetEnvironmentVariable("DMSH_GLSL") != null)   // [Eternal] inspection\n'
     '                    try\n'
     '                    {\n'
     '                        var gctx = Translator.CreateContext(0, new Accessor(code, job, imageTypes), new TranslationOptions(TargetLanguage.Glsl, TargetApi.Vulkan, flags));\n'
     '                        (TranslatorContext gnext, _) = NextStage(job, flags); if (gnext != null) gctx.SetNextStage(gnext);\n'
     '                        File.WriteAllText(Path.Combine(outDir, key + ".glsl"), gctx.Translate().Code);\n'
     '                    }\n'
     '                    catch (Exception ge) { File.WriteAllText(Path.Combine(outDir, key + ".glsl"), "// GLSL failed: " + ge.Message); }\n'),
]


def source_sha(d=SRC):   # same convention as dmsh_xlate --source-sha: the embedded Program.cs and csproj concatenated in that order
    return hashlib.sha256(b''.join((d / f).read_bytes() for f in FILES)).hexdigest()[:16]


def patch_sha():   # PATCHES + the new files' contents + the Program.cs patches
    return hashlib.sha256(repr((PATCHES, [(k, (PATCH_DIR / v).read_bytes()) for k, v in sorted(NEW_FILES.items())], PROGRAM_PATCHES)).encode()).hexdigest()[:16]


def apply(p, a, b):
    t = p.read_text(encoding='utf-8-sig').replace('\r\n', '\n')
    if t.count(a) != 1: sys.exit(f'[red] patch target not found once in {p}: {a[:80]!r}')
    p.write_text(t.replace(a, b), encoding='utf-8')


def main():
    out = (Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / 'work' / 'build' / 'dmsh_xlate_eternal').resolve()   # absolute: RyuSrc is resolved against the csproj directory
    dotnet = os.environ.get('DOTNET', 'dotnet')
    src, ryu = out / 'src', out / 'ryujinx'
    for d in (src, ryu):
        if d.exists(): shutil.rmtree(d)
    src.mkdir(parents=True)
    for f in FILES: shutil.copyfile(SRC / f, src / f)   # build a copy: obj/ and bin/ stay out of the source tree
    shutil.copytree(RYU, ryu, ignore=shutil.ignore_patterns('bin', 'obj'))
    for rel, a, b in PATCHES: apply(ryu / rel, a, b)
    for rel, f in NEW_FILES.items(): shutil.copyfile(PATCH_DIR / f, ryu / rel)
    for a, b in PROGRAM_PATCHES: apply(src / 'Program.cs', a, b)
    r = subprocess.run([dotnet, 'build', str(src / 'dmsh_xlate.csproj'), '-c', 'Release', f'-p:RyuSrc={ryu.as_posix()}',
                        '-o', str(out / 'bin'), '--artifacts-path', str(out / 'obj')], capture_output=True, text=True, errors='replace')
    print(r.stdout[-1500:], r.stderr[-1500:])
    if r.returncode: sys.exit(r.returncode)
    exe = out / 'bin' / ('dmsh_xlate.exe' if os.name == 'nt' else 'dmsh_xlate')
    got = subprocess.run([str(exe), '--source-sha'], capture_output=True, text=True).stdout.strip()
    if got != source_sha(src): sys.exit(f'[red] built translator embeds source {got}, patched copy has {source_sha(src)}')
    (out / 'bin' / 'source.sha').write_text(got + '\n'); (out / 'bin' / 'ryujinx.patch.sha').write_text(patch_sha() + '\n')
    (out / 'bin' / 'tree_source.sha').write_text(source_sha() + '\n')   # the unpatched src/dm/gfx/tools/dmsh_xlate_eternal tree
    print('built', exe, 'source', got, '(tree ' + source_sha() + ')', 'ryujinx patch', patch_sha())


if __name__ == '__main__':
    main()
