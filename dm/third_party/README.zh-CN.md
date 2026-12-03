# dm/third_party：第三方代码

English: [README.md](README.md)

这里是别人写的代码，随仓库一起提供，不用另外下载。它们各自沿用原来的许可证，许可证文件就在各自目录里。

| 目录 | 是什么 | 版本与改动 | 用在哪 | 许可证文件 |
|---|---|---|---|---|
| `bcdec/` | BC 压缩贴图的解压，单个头文件 `bcdec.h` | 0.985（上游提交 `80859ed`），未改动 | 图形层：显卡不支持 BC 格式时在 CPU 上解压贴图（`dm/gfx/tex/nvn_bcdec.c`） | `bcdec/LICENSE`（MIT 或 Unlicense，任选其一） |
| `flip/` | NVIDIA FLIP：模拟人眼观看的图像差异度量。`FLIP.h` 加命令行工具的源码 `tool/` | 目录里没有记录 | 验证：`dm/verify/gfxq/` 的画质度量，先 `make -C dm/third_party/flip` 编出 `flip` | `flip/LICENSE`（BSD 3-Clause） |
| `libdeflate/` | 解压库 | 上游提交 `92e6a0d`，未改动 | 宿主：游戏资源块的 zlib 解码（`dm/host/hle_tact.c`）。只编解压相关的五个源文件，名单在 `dm/host/Makefile` | `libdeflate/COPYING`（MIT） |
| `xxhash/` | xxHash，快速的非加密哈希，单个头文件 `xxhash.h` | 0.8.2，取自 Zstandard v1.5.7 的 `lib/common/xxhash.h`；只删掉了 zstd 的本地改动段（关掉 XXH3、`ZSTD_` 名字） | 图形层：懒 ASTC 贴图缓存的内容键（XXH3-128）与条目校验和（XXH3-64）（`dm/gfx/vkn/vkn_acache.c`） | `xxhash/LICENSE`（BSD） |
| `zlib-ng/` | 兼容 zlib 的压缩库，inflate 带 SIMD（NEON） | 2.3.3（上游提交 `1273109`），未改动的子集（见 `zlib-ng/VERSION.md`） | DOOM / DOOM Eternal 宿主：`DM_ZLIB_FAST=1` 时替换游戏自带的 zlib 1.2.3 inflate（`dm/host/hle_zlib.c`）；由 `dm/android/CMakeLists.txt` 编 | `zlib-ng/LICENSE.md`（zlib） |
| `ryujinx/` | Ryujinx 的着色器翻译库，三个项目：`Ryujinx.Graphics.Shader`、`Ryujinx.Common`、`Spv.Generator` | Ryujinx 1.3.2，未改动 | 着色器翻译工具 `dm/gfx/tools/dmsh_xlate` 引用它，把 Switch 原版着色器翻译成 SPIR-V | `ryujinx/LICENSE.txt`（MIT）；`ryujinx/src/Spv.Generator/LICENSE` 是该子项目自带的许可证文本 |

几点补充：

- `flip/tool/` 里还带着 FLIP 命令行工具用到的三个单头文件库：`stb_image.h`（2.23）、`stb_image_write.h`（1.13）、`tinyexr.h`。它们的许可声明写在各自文件里。
- `bcdec/README.md`、`libdeflate/VERSION.md`、`ryujinx/README.md`、`xxhash/README.md`、`zlib-ng/VERSION.md` 记着各自的来源与用途。
- 来源地址与许可证的汇总在 [docs/DEPENDENCIES.zh-CN.md](../../docs/DEPENDENCIES.zh-CN.md) 的「随仓库的第三方代码」一节。那一节还列了两处不在本目录的第三方代码：`dm/gfx/nvn/include/nvn.h`（MIT，作者见文件头）和 `dm/gfx/nvn/nvn_tex.c` 里移植自 deko3d 的排布尺寸算法（zlib 许可证）。
