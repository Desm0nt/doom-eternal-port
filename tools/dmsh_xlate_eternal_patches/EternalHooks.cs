// [Eternal] DOOM Eternal translator additions, compiled INTO the patched Ryujinx.Graphics.Shader copy by tools/build_dmsh_xlate_eternal.py
// (the vendored src/dm/third_party/ryujinx stays unmodified). Used by the patches listed in that script and by the patched Program.cs.
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.StructuredIr;
using System;
using System.Collections.Generic;
using System.Text;

namespace Ryujinx.Graphics.Shader.Translation
{
    public static class EternalHooks
    {
        // ---- vertex attribute numeric class inference (G5) ----
        // Maxwell delivers a vertex attribute register as the format's converted value: float formats (UNORM / SNORM / SCALED / FLOAT) as an
        // f32, integer formats (UINT / SINT) as the raw zero- / sign-extended 32-bit integer. glslc compiles an `in uint` / `in int` attribute
        // to integer instructions on that register and an `in float` attribute to float instructions; nothing in the binary records the GLSL
        // type. The translator declares inputs by GpuGraphicsState.AttributeTypes (job "attr", default float). A float-declared input bound to
        // an integer vertex format violates VUID-VkGraphicsPipelineCreateInfo-Input-08733 and does not deliver the raw bits.
        // This pass, run on the optimised IR of a vertex shader right before code generation, collects for every user attribute component the
        // operand types its value is consumed as (through copies, phis and selects): float consumers -> float, integer consumers -> integer.
        // Program.cs translates again with "attr" = uint for the locations whose every consumer is an integer operation.
        //   per location: [0] float uses, [1] integer uses, [2] signed-only integer uses, [3] components read
        [ThreadStatic] public static int[,] AttributeUses;

        internal static void InferVertexAttributeUses(IReadOnlyList<Function> funcs, ShaderStage stage)
        {
            if (stage != ShaderStage.Vertex) { AttributeUses = null; return; }
            int[,] uses = new int[32, 4];
            foreach (Function f in funcs)
            {
                if (f == null) continue;
                foreach (BasicBlock block in f.Blocks)
                {
                    for (LinkedListNode<INode> node = block.Operations.First; node != null; node = node.Next)
                    {
                        if (node.Value is not Operation op || op.Inst != Instruction.Load || op.StorageKind != StorageKind.Input || op.Dest == null) continue;
                        if (op.SourcesCount < 3 || op.GetSource(0).Type != OperandType.Constant || (IoVariable)op.GetSource(0).Value != IoVariable.UserDefined) continue;
                        Operand l = op.GetSource(1);
                        if (l.Type != OperandType.Constant || l.Value < 0 || l.Value >= 32) continue;
                        uses[l.Value, 3] |= op.GetSource(2).Type == OperandType.Constant ? 1 << (op.GetSource(2).Value & 3) : 0xf;
                        Classify(op.Dest, uses, l.Value, new HashSet<Operand>());
                    }
                }
            }
            AttributeUses = uses;
        }

        static bool IsSignedOnly(Instruction inst)
        {
            Instruction i = inst & Instruction.Mask;
            if ((inst & (Instruction.FP32 | Instruction.FP64)) != 0) return false;
            return i is Instruction.ConvertS32ToFP32 or Instruction.ConvertS32ToFP64 or Instruction.ShiftRightS32 or Instruction.BitfieldExtractS32 or
                Instruction.MultiplyHighS32 or Instruction.FindMSBS32 or Instruction.CompareLess or Instruction.CompareLessOrEqual or
                Instruction.CompareGreater or Instruction.CompareGreaterOrEqual or Instruction.Maximum or Instruction.Minimum or Instruction.Divide;
        }

        // Type of the values a phi merges besides `value`: bit 0 = a float-producing definition, bit 1 = an integer-producing one
        // (copies, selects, constants and undefined values have no type of their own)
        static int PhiMergeTypes(PhiNode phi, Operand value)
        {
            int m = 0;
            for (int i = 0; i < phi.SourcesCount; i++)
            {
                Operand s = phi.GetSource(i);
                if (s == value || s.AsgOp is not Operation op) continue;
                Instruction inst = op.Inst & Instruction.Mask;
                if ((op.Inst & (Instruction.FP32 | Instruction.FP64)) != 0) { m |= 1; continue; }
                if (inst is Instruction.Copy or Instruction.ConditionalSelect or Instruction.Call) continue;
                try
                {
                    AggregateType t = InstructionInfo.GetDestVarType(op.Inst);
                    if (t == AggregateType.FP32 || t == AggregateType.FP64) m |= 1;
                    else if (t == AggregateType.S32 || t == AggregateType.U32) m |= 2;
                }
                catch (Exception) { }
            }
            return m;
        }

        // ignore: bit 0 = float consumers are ambiguous, bit 1 = integer consumers are ambiguous. A phi that merges the attribute value
        // with another definition is a Maxwell register reused across predicated paths (ALD r12 only if !p; on the other path r12 keeps
        // an earlier value): after it, consumers of the OTHER definition's type may be that other value's, so only consumers of the
        // opposite type are attributed to the attribute (011881b31b0b5f5b: phi(float r12, ALD a14) -> integer uses; 01f0cbc0baeb4c2e:
        // phi(a14 & 15, I2F(..)) -> the float uses after it belong to the I2F).
        static void Classify(Operand value, int[,] uses, int loc, HashSet<Operand> seen, int ignore = 0)
        {
            if (value == null || !seen.Add(value)) return;
            foreach (INode u in value.UseOps)
            {
                if (u is PhiNode phi) { Classify(phi.Dest, uses, loc, seen, ignore | PhiMergeTypes(phi, value)); continue; }
                if (u is not Operation op) continue;
                Instruction i = op.Inst & Instruction.Mask;
                if (i == Instruction.Copy) { Classify(op.Dest, uses, loc, seen, ignore); continue; }
                if (i == Instruction.ConditionalSelect && (op.Inst & (Instruction.FP32 | Instruction.FP64)) == 0)
                {
                    for (int s = 1; s < op.SourcesCount; s++) if (op.GetSource(s) == value) { Classify(op.Dest, uses, loc, seen, ignore); break; }
                    continue;
                }
                for (int s = 0; s < op.SourcesCount; s++)
                {
                    if (op.GetSource(s) != value) continue;
                    // a stored value keeps its bits (outputs, local / shared memory) and texture operands mix float coordinates with
                    // integer handles / offsets in one table entry: neither says anything about the attribute's type
                    if (i == Instruction.Store && s == op.SourcesCount - 1) continue;
                    if (i is Instruction.TextureSample or Instruction.Lod or Instruction.ImageLoad or Instruction.ImageStore or Instruction.ImageAtomic or
                        Instruction.TextureQuerySize or Instruction.TextureQuerySamples or Instruction.Call or Instruction.Return) continue;
                    AggregateType t;
                    try { t = InstructionInfo.GetSrcVarType(op.Inst, s); } catch (Exception) { continue; }
                    if ((t == AggregateType.FP32 || t == AggregateType.FP64) && (ignore & 1) == 0) uses[loc, 0]++;
                    else if ((t == AggregateType.S32 || t == AggregateType.U32) && (ignore & 2) == 0) { uses[loc, 1]++; if (IsSignedOnly(op.Inst)) uses[loc, 2]++; }
                }
            }
        }

        // ---- clip distance usage (G6) ----
        // Ryujinx declares gl_PerVertex { Position; PointSize; ClipDistance[8]; CullDistance[1] } for every vertex / geometry interface.
        // Maxwell has no cull-distance outputs (the IR has no CullDistance variable at all), and ClipDistance is only meaningful where the
        // shader reads / writes it. 8 + 1 exceeds maxCombinedClipAndCullDistances = 8 (VUID-RuntimeSpirv-maxCombinedClipAndCullDistances-00710),
        // and a declared but unwritten ClipDistance array clips with undefined values. The patched CreatePerVertexStructType keeps
        // ClipDistance[8] only on the side (input / output) whose IR accesses it, and never declares CullDistance.
        //   bit 0: an input ClipDistance is read, bit 1: an output ClipDistance is written
        [ThreadStatic] public static int ClipUse;

        internal static void ScanClipUse(IReadOnlyList<Function> funcs)
        {
            int use = 0;
            foreach (Function f in funcs)
            {
                if (f == null) continue;
                foreach (BasicBlock block in f.Blocks)
                    for (LinkedListNode<INode> node = block.Operations.First; node != null; node = node.Next)
                    {
                        if (node.Value is not Operation op || (op.Inst != Instruction.Load && op.Inst != Instruction.Store) || op.SourcesCount == 0) continue;
                        if (op.GetSource(0).Type != OperandType.Constant || (IoVariable)op.GetSource(0).Value != IoVariable.ClipDistance) continue;
                        if (op.StorageKind == StorageKind.Input || op.StorageKind == StorageKind.InputPerPatch) use |= 1;
                        else if (op.StorageKind == StorageKind.Output || op.StorageKind == StorageKind.OutputPerPatch) use |= 2;
                    }
            }
            ClipUse = use;
        }

        // ---- global memory: an address that is provably <one constant-buffer pointer> + <integer offset> (G1) ----
        // id Tech 7 keeps raw 64-bit buffer pointers in its uniform buffers (packed, no size word) and its tile-raster binning shaders walk them
        // with loop-carried phis: ((phi << 2) + phi(base + i * 0xf0, phi(..., base + ...))) + 0x20. Upstream only finds a base that is one
        // Add away from the address (or reached through phis of such terms), so these loads and stores were turned into 0 / nothing.
        // TryAdditiveBase proves that on EVERY path the address is the same pointer c<slot>[offset] plus integer terms: it counts the
        // pointer leaves reachable through integer Add / Subtract (minuend) / Copy / Phi; phi back-edges (loop-carried values) are the
        // inductive case. Any other operation is an opaque offset term. Success = exactly one pointer leaf, once, on all paths; then the
        // access is the single-target storage-buffer access offset = address - pointer (upstream's semantics for a found base; the host
        // binds that SSBO at exactly the pointer, bindless::ubo_storage).
        const int Wild = int.MinValue;   // "the value of the phi being resolved" (a back edge)

        internal static bool TryAdditiveBase(Operand address, out int slot, out int offset)
        {
            slot = -1; offset = 0;
            int budget = 4096;
            Dictionary<int, int> r = Leaves(address, new HashSet<INode>(), ref budget, 0);
            if (r == null || r.ContainsKey(Wild) || r.Count != 1) return false;
            foreach (var kv in r)
            {
                if (kv.Value != 1) return false;
                slot = kv.Key >> 16; offset = kv.Key & 0xffff;
            }
            return true;
        }

        static bool Same(Dictionary<int, int> a, Dictionary<int, int> b)
        {
            if (a.Count != b.Count) return false;
            foreach (var kv in a) if (!b.TryGetValue(kv.Key, out int v) || v != kv.Value) return false;
            return true;
        }

        static readonly Dictionary<int, int> Empty = new();

        // null = not provable; {Wild:1} = a back edge; otherwise pointer leaf (slot << 16 | word offset) -> count
        static Dictionary<int, int> Leaves(Operand o, HashSet<INode> stack, ref int budget, int depth)
        {
            if (--budget < 0 || depth > 64) return null;
            if (o == null) return null;
            if (o.Type == OperandType.ConstantBuffer)
            {
                int s = o.GetCbufSlot(), w = o.GetCbufOffset();
                return s != 1 && s != 2 && (w & 1) == 0 ? new Dictionary<int, int> { [(s << 16) | w] = 1 } : Empty;
            }
            if (o.Type != OperandType.LocalVariable || o.AsgOp == null) return Empty;   // constants, arguments, undefined: offset terms
            if (o.AsgOp is PhiNode phi)
            {
                if (stack.Contains(phi)) return new Dictionary<int, int> { [Wild] = 1 };
                stack.Add(phi);
                Dictionary<int, int> common = null;
                for (int i = 0; i < phi.SourcesCount; i++)
                {
                    Dictionary<int, int> s = Leaves(phi.GetSource(i), stack, ref budget, depth + 1);
                    if (s == null) { common = null; stack.Remove(phi); return null; }
                    if (s.ContainsKey(Wild)) { if (s.Count != 1 || s[Wild] != 1) { stack.Remove(phi); return null; } continue; }
                    if (common == null) common = s;
                    else if (!Same(common, s)) { stack.Remove(phi); return null; }
                }
                stack.Remove(phi);
                return common ?? new Dictionary<int, int> { [Wild] = 1 };
            }
            if (o.AsgOp is not Operation op) return Empty;
            bool fp = (op.Inst & (Instruction.FP32 | Instruction.FP64)) != 0;
            Instruction inst = op.Inst & Instruction.Mask;
            if (inst == Instruction.Copy) return Leaves(op.GetSource(0), stack, ref budget, depth + 1);
            if (!fp && inst == Instruction.Add)
            {
                Dictionary<int, int> a = Leaves(op.GetSource(0), stack, ref budget, depth + 1);
                if (a == null) return null;
                Dictionary<int, int> b = Leaves(op.GetSource(1), stack, ref budget, depth + 1);
                if (b == null) return null;
                if (a.ContainsKey(Wild) || b.ContainsKey(Wild))
                {
                    // (back edge) + offset terms stays the phi's value; a back edge plus a pointer (or two back edges) is not provable
                    if (a.ContainsKey(Wild) && b.Count == 0) return a;
                    if (b.ContainsKey(Wild) && a.Count == 0) return b;
                    return null;
                }
                var sum = new Dictionary<int, int>(a);
                foreach (var kv in b) sum[kv.Key] = (sum.TryGetValue(kv.Key, out int v) ? v : 0) + kv.Value;
                return sum;
            }
            if (!fp && inst == Instruction.Subtract)
            {
                Dictionary<int, int> b = Leaves(op.GetSource(1), stack, ref budget, depth + 1);
                if (b == null || b.Count != 0) return null;   // a subtracted pointer is not an address
                return Leaves(op.GetSource(0), stack, ref budget, depth + 1);
            }
            if (!fp && inst == Instruction.ConditionalSelect)
            {
                // a select between pointers is a different base per path: only a select of plain offsets is an offset term
                for (int i = 1; i < op.SourcesCount; i++)
                {
                    Dictionary<int, int> s = Leaves(op.GetSource(i), stack, ref budget, depth + 1);
                    if (s == null || s.Count != 0) return null;
                }
                return Empty;
            }
            return Empty;   // any other operation (shifts, multiplies, masks, memory loads, ...) is an integer offset term
        }

        // ---- dropped operation reporting (G1) ----
        // A short description of how an address / value is computed (for the "Failed to ... global memory operation" notes)
        internal static string Describe(Operand o, int depth = 6)
        {
            var sb = new StringBuilder();
            Describe(o, depth, sb, new HashSet<INode>());
            return sb.ToString();
        }

        static void Describe(Operand o, int depth, StringBuilder sb, HashSet<INode> seen)
        {
            if (o == null) { sb.Append("null"); return; }
            switch (o.Type)
            {
                case OperandType.Constant: sb.Append("0x").Append(o.Value.ToString("x")); return;
                case OperandType.ConstantBuffer: sb.Append($"c{o.GetCbufSlot()}[{o.GetCbufOffset() * 4:x}]"); return;
                case OperandType.Argument: sb.Append($"arg{o.Value}"); return;
                case OperandType.Undefined: sb.Append("undef"); return;
            }
            if (o.AsgOp == null) { sb.Append(o.Type == OperandType.Register ? $"r{o.GetRegister().Index}" : "v?"); return; }
            if (depth <= 0 || !seen.Add(o.AsgOp)) { sb.Append("…"); return; }
            if (o.AsgOp is PhiNode phi)
            {
                sb.Append("phi(");
                for (int i = 0; i < phi.SourcesCount; i++) { if (i > 0) sb.Append(", "); Describe(phi.GetSource(i), depth - 1, sb, seen); }
                sb.Append(')');
            }
            else if (o.AsgOp is Operation op)
            {
                sb.Append(op.Inst.ToString());
                if (op.StorageKind != StorageKind.None) sb.Append('.').Append(op.StorageKind);
                sb.Append('(');
                for (int i = 0; i < op.SourcesCount; i++) { if (i > 0) sb.Append(", "); Describe(op.GetSource(i), depth - 1, sb, seen); }
                sb.Append(')');
            }
            seen.Remove(o.AsgOp);
        }
    }
}
