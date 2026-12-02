// [ETERNAL route B] package 3.7 test modules for tests/etr_vkn_pc16_test.c and etr_vkn_draw_test.c: spirv-as --target-env vulkan1.1 of the
// listings below (the translator's constant-buffer shape: one struct { vec4[4096] } shared by vp_c11 = uniform slot 8 at binding 18 and
// vp_c1 at binding 6). k_synth: row 0 twice (constant), a dynamic row (stored / loaded through a Function variable), row 2 (constant);
// k_synth0: row 0 only.
//
// k_synth:
//                 OpCapability Shader
//                 OpMemoryModel Logical GLSL450
//                 OpEntryPoint Vertex %main "main" %pos
//                 OpName %vp_c11 "vp_c11"
//                 OpDecorate %pos BuiltIn Position
//                 OpDecorate %arr ArrayStride 16
//                 OpMemberDecorate %cb 0 Offset 0
//                 OpDecorate %cb Block
//                 OpDecorate %vp_c11 DescriptorSet 0
//                 OpDecorate %vp_c11 Binding 18
//                 OpDecorate %vp_c1 DescriptorSet 0
//                 OpDecorate %vp_c1 Binding 6
//         %void = OpTypeVoid
//           %fn = OpTypeFunction %void
//        %float = OpTypeFloat 32
//      %v4float = OpTypeVector %float 4
//         %uint = OpTypeInt 32 0
//          %int = OpTypeInt 32 1
//    %uint_4096 = OpConstant %uint 4096
//          %arr = OpTypeArray %v4float %uint_4096
//           %cb = OpTypeStruct %arr
//       %ptr_cb = OpTypePointer Uniform %cb
//       %vp_c11 = OpVariable %ptr_cb Uniform
//        %vp_c1 = OpVariable %ptr_cb Uniform
//        %ptr_f = OpTypePointer Uniform %float
//        %int_0 = OpConstant %int 0
//        %int_1 = OpConstant %int 1
//        %int_2 = OpConstant %int 2
//       %int_16 = OpConstant %int 16
//      %ptr_out = OpTypePointer Output %v4float
//          %pos = OpVariable %ptr_out Output
//   %ptr_fn_int = OpTypePointer Function %int
//         %main = OpFunction %void None %fn
//            %l = OpLabel
//          %tmp = OpVariable %ptr_fn_int Function
//           %a0 = OpAccessChain %ptr_f %vp_c11 %int_0 %int_0 %int_0
//           %x0 = OpLoad %float %a0
//           %a1 = OpAccessChain %ptr_f %vp_c11 %int_0 %int_0 %int_1
//           %x1 = OpLoad %float %a1
//           %b0 = OpAccessChain %ptr_f %vp_c1 %int_0 %int_0 %int_0
//           %y0 = OpLoad %float %b0
//         %bits = OpBitcast %int %x0
//            %r = OpShiftRightLogical %int %bits %int_16
//                 OpStore %tmp %r
//           %r2 = OpLoad %int %tmp
//           %a2 = OpAccessChain %ptr_f %vp_c11 %int_0 %r2 %int_2
//           %x2 = OpLoad %float %a2
//           %a3 = OpAccessChain %ptr_f %vp_c11 %int_0 %int_2 %int_0
//           %x3 = OpLoad %float %a3
//            %v = OpCompositeConstruct %v4float %x1 %x2 %x3 %y0
//                 OpStore %pos %v
//                 OpReturn
//                 OpFunctionEnd
//
// k_synth0:
//                 OpCapability Shader
//                 OpMemoryModel Logical GLSL450
//                 OpEntryPoint Vertex %main "main" %pos
//                 OpName %vp_c11 "vp_c11"
//                 OpDecorate %pos BuiltIn Position
//                 OpDecorate %arr ArrayStride 16
//                 OpMemberDecorate %cb 0 Offset 0
//                 OpDecorate %cb Block
//                 OpDecorate %vp_c11 DescriptorSet 0
//                 OpDecorate %vp_c11 Binding 18
//                 OpDecorate %vp_c1 DescriptorSet 0
//                 OpDecorate %vp_c1 Binding 6
//         %void = OpTypeVoid
//           %fn = OpTypeFunction %void
//        %float = OpTypeFloat 32
//      %v4float = OpTypeVector %float 4
//         %uint = OpTypeInt 32 0
//          %int = OpTypeInt 32 1
//    %uint_4096 = OpConstant %uint 4096
//          %arr = OpTypeArray %v4float %uint_4096
//           %cb = OpTypeStruct %arr
//       %ptr_cb = OpTypePointer Uniform %cb
//       %vp_c11 = OpVariable %ptr_cb Uniform
//        %vp_c1 = OpVariable %ptr_cb Uniform
//        %ptr_f = OpTypePointer Uniform %float
//        %int_0 = OpConstant %int 0
//        %int_1 = OpConstant %int 1
//        %int_2 = OpConstant %int 2
//       %int_16 = OpConstant %int 16
//      %ptr_out = OpTypePointer Output %v4float
//          %pos = OpVariable %ptr_out Output
//   %ptr_fn_int = OpTypePointer Function %int
//         %main = OpFunction %void None %fn
//            %l = OpLabel
//          %tmp = OpVariable %ptr_fn_int Function
//           %a0 = OpAccessChain %ptr_f %vp_c11 %int_0 %int_0 %int_0
//           %x0 = OpLoad %float %a0
//           %a1 = OpAccessChain %ptr_f %vp_c11 %int_0 %int_0 %int_1
//           %x1 = OpLoad %float %a1
//           %b0 = OpAccessChain %ptr_f %vp_c1 %int_0 %int_0 %int_0
//           %y0 = OpLoad %float %b0
//            %v = OpCompositeConstruct %v4float %x0 %x1 %y0 %y0
//                 OpStore %pos %v
//                 OpReturn
//                 OpFunctionEnd
static const uint32_t k_synth[] = {
    0x07230203, 0x00010300, 0x00070000, 0x00000026, 0x00000000, 0x00020011, 0x00000001, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000000,
    0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00040005, 0x00000003, 0x635f7076, 0x00003131, 0x00040047, 0x00000002, 0x0000000b, 0x00000000,
    0x00040047, 0x00000004, 0x00000006, 0x00000010, 0x00050048, 0x00000005, 0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000005, 0x00000002,
    0x00040047, 0x00000003, 0x00000022, 0x00000000, 0x00040047, 0x00000003, 0x00000021, 0x00000012, 0x00040047, 0x00000006, 0x00000022, 0x00000000,
    0x00040047, 0x00000006, 0x00000021, 0x00000006, 0x00020013, 0x00000007, 0x00030021, 0x00000008, 0x00000007, 0x00030016, 0x00000009, 0x00000020,
    0x00040017, 0x0000000a, 0x00000009, 0x00000004, 0x00040015, 0x0000000b, 0x00000020, 0x00000000, 0x00040015, 0x0000000c, 0x00000020, 0x00000001,
    0x0004002b, 0x0000000b, 0x0000000d, 0x00001000, 0x0004001c, 0x00000004, 0x0000000a, 0x0000000d, 0x0003001e, 0x00000005, 0x00000004, 0x00040020,
    0x0000000e, 0x00000002, 0x00000005, 0x0004003b, 0x0000000e, 0x00000003, 0x00000002, 0x0004003b, 0x0000000e, 0x00000006, 0x00000002, 0x00040020,
    0x0000000f, 0x00000002, 0x00000009, 0x0004002b, 0x0000000c, 0x00000010, 0x00000000, 0x0004002b, 0x0000000c, 0x00000011, 0x00000001, 0x0004002b,
    0x0000000c, 0x00000012, 0x00000002, 0x0004002b, 0x0000000c, 0x00000013, 0x00000010, 0x00040020, 0x00000014, 0x00000003, 0x0000000a, 0x0004003b,
    0x00000014, 0x00000002, 0x00000003, 0x00040020, 0x00000015, 0x00000007, 0x0000000c, 0x00050036, 0x00000007, 0x00000001, 0x00000000, 0x00000008,
    0x000200f8, 0x00000016, 0x0004003b, 0x00000015, 0x00000017, 0x00000007, 0x00070041, 0x0000000f, 0x00000018, 0x00000003, 0x00000010, 0x00000010,
    0x00000010, 0x0004003d, 0x00000009, 0x00000019, 0x00000018, 0x00070041, 0x0000000f, 0x0000001a, 0x00000003, 0x00000010, 0x00000010, 0x00000011,
    0x0004003d, 0x00000009, 0x0000001b, 0x0000001a, 0x00070041, 0x0000000f, 0x0000001c, 0x00000006, 0x00000010, 0x00000010, 0x00000010, 0x0004003d,
    0x00000009, 0x0000001d, 0x0000001c, 0x0004007c, 0x0000000c, 0x0000001e, 0x00000019, 0x000500c2, 0x0000000c, 0x0000001f, 0x0000001e, 0x00000013,
    0x0003003e, 0x00000017, 0x0000001f, 0x0004003d, 0x0000000c, 0x00000020, 0x00000017, 0x00070041, 0x0000000f, 0x00000021, 0x00000003, 0x00000010,
    0x00000020, 0x00000012, 0x0004003d, 0x00000009, 0x00000022, 0x00000021, 0x00070041, 0x0000000f, 0x00000023, 0x00000003, 0x00000010, 0x00000012,
    0x00000010, 0x0004003d, 0x00000009, 0x00000024, 0x00000023, 0x00070050, 0x0000000a, 0x00000025, 0x0000001b, 0x00000022, 0x00000024, 0x0000001d,
    0x0003003e, 0x00000002, 0x00000025, 0x000100fd, 0x00010038,
};
static const uint32_t k_synth0[] = {
    0x07230203, 0x00010300, 0x00070000, 0x0000001f, 0x00000000, 0x00020011, 0x00000001, 0x0003000e, 0x00000000, 0x00000001, 0x0006000f, 0x00000000,
    0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00040005, 0x00000003, 0x635f7076, 0x00003131, 0x00040047, 0x00000002, 0x0000000b, 0x00000000,
    0x00040047, 0x00000004, 0x00000006, 0x00000010, 0x00050048, 0x00000005, 0x00000000, 0x00000023, 0x00000000, 0x00030047, 0x00000005, 0x00000002,
    0x00040047, 0x00000003, 0x00000022, 0x00000000, 0x00040047, 0x00000003, 0x00000021, 0x00000012, 0x00040047, 0x00000006, 0x00000022, 0x00000000,
    0x00040047, 0x00000006, 0x00000021, 0x00000006, 0x00020013, 0x00000007, 0x00030021, 0x00000008, 0x00000007, 0x00030016, 0x00000009, 0x00000020,
    0x00040017, 0x0000000a, 0x00000009, 0x00000004, 0x00040015, 0x0000000b, 0x00000020, 0x00000000, 0x00040015, 0x0000000c, 0x00000020, 0x00000001,
    0x0004002b, 0x0000000b, 0x0000000d, 0x00001000, 0x0004001c, 0x00000004, 0x0000000a, 0x0000000d, 0x0003001e, 0x00000005, 0x00000004, 0x00040020,
    0x0000000e, 0x00000002, 0x00000005, 0x0004003b, 0x0000000e, 0x00000003, 0x00000002, 0x0004003b, 0x0000000e, 0x00000006, 0x00000002, 0x00040020,
    0x0000000f, 0x00000002, 0x00000009, 0x0004002b, 0x0000000c, 0x00000010, 0x00000000, 0x0004002b, 0x0000000c, 0x00000011, 0x00000001, 0x0004002b,
    0x0000000c, 0x00000012, 0x00000002, 0x0004002b, 0x0000000c, 0x00000013, 0x00000010, 0x00040020, 0x00000014, 0x00000003, 0x0000000a, 0x0004003b,
    0x00000014, 0x00000002, 0x00000003, 0x00040020, 0x00000015, 0x00000007, 0x0000000c, 0x00050036, 0x00000007, 0x00000001, 0x00000000, 0x00000008,
    0x000200f8, 0x00000016, 0x0004003b, 0x00000015, 0x00000017, 0x00000007, 0x00070041, 0x0000000f, 0x00000018, 0x00000003, 0x00000010, 0x00000010,
    0x00000010, 0x0004003d, 0x00000009, 0x00000019, 0x00000018, 0x00070041, 0x0000000f, 0x0000001a, 0x00000003, 0x00000010, 0x00000010, 0x00000011,
    0x0004003d, 0x00000009, 0x0000001b, 0x0000001a, 0x00070041, 0x0000000f, 0x0000001c, 0x00000006, 0x00000010, 0x00000010, 0x00000010, 0x0004003d,
    0x00000009, 0x0000001d, 0x0000001c, 0x00070050, 0x0000000a, 0x0000001e, 0x00000019, 0x0000001b, 0x0000001d, 0x0000001d, 0x0003003e, 0x00000002,
    0x0000001e, 0x000100fd, 0x00010038,
};
// [5.15д 1.12] k_synth_in (etr_vkn_draw_test.c run_rec1_vtx): k_synth + a vertex input at location 0 (vec4 of floats) read through a chain
// (component 0) and whole (component 3): gl_Position = (x1 + in0.x, x2, x3, y0 + in0.w) - vertex pulling has an input to pull. Source:
// work/s515f-tools/synth/synth_in.spvasm (spirv-as --target-env vulkan1.1).
static const uint32_t k_synth_in[] __attribute__((unused)) = {
    0x07230203, 0x00010300, 0x00070000, 0x0000002f, 0x00000000, 0x00020011, 0x00000001, 0x0003000e, 0x00000000, 0x00000001, 0x0007000f, 0x00000000,
    0x00000001, 0x6e69616d, 0x00000000, 0x00000002, 0x00000003, 0x00040005, 0x00000004, 0x635f7076, 0x00003131, 0x00040047, 0x00000002, 0x0000000b,
    0x00000000, 0x00040047, 0x00000003, 0x0000001e, 0x00000000, 0x00040047, 0x00000005, 0x00000006, 0x00000010, 0x00050048, 0x00000006, 0x00000000,
    0x00000023, 0x00000000, 0x00030047, 0x00000006, 0x00000002, 0x00040047, 0x00000004, 0x00000022, 0x00000000, 0x00040047, 0x00000004, 0x00000021,
    0x00000012, 0x00040047, 0x00000007, 0x00000022, 0x00000000, 0x00040047, 0x00000007, 0x00000021, 0x00000006, 0x00020013, 0x00000008, 0x00030021,
    0x00000009, 0x00000008, 0x00030016, 0x0000000a, 0x00000020, 0x00040017, 0x0000000b, 0x0000000a, 0x00000004, 0x00040015, 0x0000000c, 0x00000020,
    0x00000000, 0x00040015, 0x0000000d, 0x00000020, 0x00000001, 0x0004002b, 0x0000000c, 0x0000000e, 0x00001000, 0x0004001c, 0x00000005, 0x0000000b,
    0x0000000e, 0x0003001e, 0x00000006, 0x00000005, 0x00040020, 0x0000000f, 0x00000002, 0x00000006, 0x0004003b, 0x0000000f, 0x00000004, 0x00000002,
    0x0004003b, 0x0000000f, 0x00000007, 0x00000002, 0x00040020, 0x00000010, 0x00000002, 0x0000000a, 0x0004002b, 0x0000000d, 0x00000011, 0x00000000,
    0x0004002b, 0x0000000d, 0x00000012, 0x00000001, 0x0004002b, 0x0000000d, 0x00000013, 0x00000002, 0x0004002b, 0x0000000d, 0x00000014, 0x00000010,
    0x00040020, 0x00000015, 0x00000003, 0x0000000b, 0x0004003b, 0x00000015, 0x00000002, 0x00000003, 0x00040020, 0x00000016, 0x00000001, 0x0000000b,
    0x0004003b, 0x00000016, 0x00000003, 0x00000001, 0x00040020, 0x00000017, 0x00000001, 0x0000000a, 0x00040020, 0x00000018, 0x00000007, 0x0000000d,
    0x00050036, 0x00000008, 0x00000001, 0x00000000, 0x00000009, 0x000200f8, 0x00000019, 0x0004003b, 0x00000018, 0x0000001a, 0x00000007, 0x00070041,
    0x00000010, 0x0000001b, 0x00000004, 0x00000011, 0x00000011, 0x00000011, 0x0004003d, 0x0000000a, 0x0000001c, 0x0000001b, 0x00070041, 0x00000010,
    0x0000001d, 0x00000004, 0x00000011, 0x00000011, 0x00000012, 0x0004003d, 0x0000000a, 0x0000001e, 0x0000001d, 0x00070041, 0x00000010, 0x0000001f,
    0x00000007, 0x00000011, 0x00000011, 0x00000011, 0x0004003d, 0x0000000a, 0x00000020, 0x0000001f, 0x0004007c, 0x0000000d, 0x00000021, 0x0000001c,
    0x000500c2, 0x0000000d, 0x00000022, 0x00000021, 0x00000014, 0x0003003e, 0x0000001a, 0x00000022, 0x0004003d, 0x0000000d, 0x00000023, 0x0000001a,
    0x00070041, 0x00000010, 0x00000024, 0x00000004, 0x00000011, 0x00000023, 0x00000013, 0x0004003d, 0x0000000a, 0x00000025, 0x00000024, 0x00070041,
    0x00000010, 0x00000026, 0x00000004, 0x00000011, 0x00000013, 0x00000011, 0x0004003d, 0x0000000a, 0x00000027, 0x00000026, 0x00050041, 0x00000017,
    0x00000028, 0x00000003, 0x00000011, 0x0004003d, 0x0000000a, 0x00000029, 0x00000028, 0x0004003d, 0x0000000b, 0x0000002a, 0x00000003, 0x00050051,
    0x0000000a, 0x0000002b, 0x0000002a, 0x00000003, 0x00050081, 0x0000000a, 0x0000002c, 0x0000001e, 0x00000029, 0x00050081, 0x0000000a, 0x0000002d,
    0x00000020, 0x0000002b, 0x00070050, 0x0000000b, 0x0000002e, 0x0000002c, 0x00000025, 0x00000027, 0x0000002d, 0x0003003e, 0x00000002, 0x0000002e,
    0x000100fd, 0x00010038,
};
