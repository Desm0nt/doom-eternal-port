# Third-party code in DOOM Eternal Mobile

The tree in `dm/` is a fork of d2r-mobile (MIT, Copyright (c) 2026 jhaizhou, kept in the root `LICENSE-MIT`; its Java package is
`com.xiaoboluo.d2r`), extended first for DOOM Mobile (DOOM 2016) and then for DOOM Eternal and the sibling ports that share this host
(Diablo III, Torchlight II, Divinity: Original Sin 2, Xenoblade 2); their code is behind their own `DM_GAME_*` switches and is not built
into the DOOM Eternal APK (`DM_GAME=eternal`). The third-party code d2r-mobile brought is listed in [DEPENDENCIES.md](DEPENDENCIES.md)
and in `dm/third_party/README.md`, its contributors in [upstream/README-d2r-mobile.md](upstream/README-d2r-mobile.md). Every ported or
adapted file says so in a comment, names its source (and commit) and keeps the original copyright line.

Since the GPL-3.0-or-later code below (peanuts-native, ooz) the whole port is GPL-3.0-or-later (root `LICENSE`); the MIT parts may
still be used under MIT.

| Project | License / copyright | Where, what |
|---|---|---|
| d2r-mobile | MIT, Copyright (c) 2026 jhaizhou | https://github.com/jhaizhou-ops/d2r-mobile — the base of `dm/`: NSO loader and rewriter, HLE host, Vulkan engine, shader translation chain, Android app |
| nxnative | MIT, Copyright (c) 2026 seedds | https://github.com/seedds/nxnative — host pieces (threads and SVCs, audio renderer, file system, HID, services of newer SDKs), patcher recognizers (`dm/tools/patch_nso.py`, `dm/tools/nso_code.py`), translator pieces (`dm/gfx/tools/dmsh_xlate_eternal/Program.cs`); each file names the original |
| nx2android | MIT, Copyright (c) 2026 seedds (its embedded `nxnative/LICENSE`) | https://github.com/shirai91/nx2android — Android haptics, ADPF / thermal / display-rate vote (`dm/android/perf_android.c`), gamepad mapping (`front_android.c`), the window acquire-sync fix, the drawing model of the on-screen pad (re-implemented in Java) |
| nx2android gamepad themes | MIT, Copyright (c) 2026 seedds (`dm/android/front-assets/LICENSE-nx2android-themes.txt`) | the on-screen gamepad skins (`dm/android/front-assets/themes/`) and the default layout (`overlay_default.tsv`), unmodified |
| peanuts-native (85eeb7a) | GPL-3.0-or-later, igawa6 | adapted, not copied: the GPU clock floor (`dm/android/gpu_floor.c`, `gpu_floor_auto.h`), the display-rate vote for a frame cap and the ADPF target (`dm/android/pace_vote.h`, `PaceVote.java`), the heat dot of the frame counter (`FpsOverlay.java`), the long-frame report (`dm/gfx/nvn/longframe_diag.h`), the KGSL parts of the device fault report (`dm/gfx/vulkan/engine/xbg_device_fault.h`) |
| GameNative Mesa wrapper | MIT, the GameNative authors | https://github.com/GameNative/mesa branch `wrapper-25` at 6bcfbaa701a8 — the BC1/2/3/7 → ASTC 4x4 GPU encoder (`dm/gfx/vulkan/engine/xbg_bc_astc.glsl`, `xbg_bc_astc_encode.comp`, `xbg_bc_astc_tables.h`; extended here for BC4 / BC5 / BC6H) for GPUs without BC textures; the idea of the device fault report |
| Granite (texture decode shaders) | MIT, Copyright (c) 2017-2026 Hans-Kristian Arntzen | https://github.com/Themaister/Granite at 69f450c62dc3, `assets/shaders/decode/{bc6.comp,bc7.comp,bitextract.h}` — ported (modified) into `dm/gfx/vulkan/engine/xbg_bc_gpu.glsl`; licence and hashes in `dm/gfx/vulkan/engine/third_party/granite_decode/` |
| BOTWRecompAndroid | MIT, Copyright (c) 2026 Peiikai + notice mamcjr | https://github.com/mamcjr/BOTWRecompAndroid — ideas only: the Vulkan driver chosen at run time through adrenotools (`dm/android/vk_driver.c`, our trampolines instead of volk), NVN 55 object size limits, the "sync lag" option |
| xxHash 0.8.2 | BSD (Yann Collet; the copy shipped in Zstandard v1.5.7 under its BSD license, Copyright (c) Meta Platforms, `dm/third_party/xxhash/LICENSE`) | https://github.com/Cyan4973/xxHash (taken from Zstandard v1.5.7) — `dm/third_party/xxhash/xxhash.h`: keys and checksums of the lazy on-phone ASTC texture cache (`dm/gfx/vkn/vkn_acache.c`) |
| libadrenotools | BSD-2-Clause, bylaws | https://github.com/bylaws/libadrenotools — `third_party/libadrenotools` (git submodule at 8fae8ce, with its own `lib/linkernsbypass`); its hook libraries ship in the APK |
| Ryujinx shader translator 1.3.2 | MIT, Ryujinx Team and Contributors | vendored by d2r-mobile in `dm/third_party/ryujinx` (unmodified); built into the shader translator on the player's PC by setup, never shipped in the APK |
| AMD FidelityFX Super Resolution 1.0 (RCAS) | MIT, Copyright (c) 2021 Advanced Micro Devices, Inc. | https://github.com/GPUOpen-Effects/FidelityFX-FSR — `dm/android/shaders/rcas.comp` (sharpening) |
| deko3d (layout size algorithm) | zlib, Copyright (C) 2018-2020 fincs | https://github.com/devkitPro/deko3d — `dm/gfx/nvn/nvn_tex.c` (inherited from d2r-mobile) |
| bcdec | MIT or Unlicense, Sergii Kudlai | `dm/third_party/bcdec`, `dm/gfx/vulkan/engine/third_party/bcdec` — CPU BC decode |
| libdeflate, zlib-ng | MIT; zlib | `dm/third_party/libdeflate`, `dm/third_party/zlib-ng` — the game's zlib streams (see `dm/third_party/README.md`) |
| NVIDIA FLIP, stb_image, tinyexr | BSD-3-Clause; public domain / MIT; BSD-3-Clause | `dm/third_party/flip` — image comparison in the verification tools only, not in the APK |
| Pillow reference tables | HPND (Pillow licence) | `dm/gfx/vulkan/engine/third_party/pillow_reference` — BC6H reference tables (data), inherited from d2r-mobile, not in the APK |
| ooz (Kraken decoder) | GPL-3.0-or-later, Copyright (C) 2016 Powzix | https://github.com/powzix/ooz at 0503806 — `tools/ooz` (the sources, unmodified, without its test data) and `tools/ooz_dll` (our small wrapper; `ooz.dll` is its Windows build, `build.sh` makes it); setup uses it on the player's PC to unpack the game's Kraken-compressed shader resources, it is not in the APK |
| Mesa Turnip | MIT, Copyright the Mesa authors (`drivers/turnip27-occ3/LICENSE-mesa.rst`) | Mesa main 1c3a936490f9 with the build recipe of [Banners-Turnip](https://github.com/The412Banner/Banners-Turnip) v27.0.0-20261029 (The412Banner) and this port's patch `drivers/turnip27-occ3/0001-tu-DM-per-draw-savings.patch` — the driver binary is **not stored here**; the release APK bundles it as `assets/drivers/turnip27-occ3/` (see [drivers/README.md](../drivers/README.md)) |
| DOOM Mobile (DOOM 2016 port) | GPL-3.0-or-later / MIT (same author) | https://github.com/Desm0nt/doom-port — the DOOM front end, logs, driver choice and verification, non-Adreno fallbacks, GPU BC decode, ARMv8.0 thunks; setup's package / NCA / BKTR / IVFC readers (`tools/content_reader.py`, `tools/ncz2nsp.py`, `tools/extract_exefs_nsz.py`) and `tools/bootstrap.ps1` |

## Not redistributed

- Khronos Vulkan validation layers (Apache-2.0): optional for debugging (`build.bat -Validation`), you download them yourself.
- The .NET SDK, Python and its packages (cryptography, zstandard, lz4, capstone): installed by setup into `tools/.runtime` on the
  player's PC from their official sources; NuGet packages for the shader translator build are fetched by `dotnet` into `tools/.runtime`.
- SPIRV-Tools `spirv-val` (Apache-2.0): optional, only checks the translated shaders when it is found on the PC.
- Driver packages the player installs in the app's driver manager come from those projects' own GitHub releases.
