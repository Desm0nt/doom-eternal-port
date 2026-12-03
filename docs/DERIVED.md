# Game-related material in this repository

The front page says this repository and the APK contain no game content. This page makes that precise: what is absent, and
which records about DOOM Eternal are here, what each one is and why it is needed.

## Not in the repository (and not in the APK)

- The game program (`main`, `sdk` and the other ExeFS modules), patched or not.
- The game data (RomFS: resources, streamed textures and models, sound, video, text and string tables of any language).
- The game's shaders, original or translated (`.xgs` bundles, SPIR-V packs).
- Keys (`prod.keys`, title keys, tickets) and saves.

All of these are read from your own dump on your own PC by setup (`work/`, ignored by Git) and copied to your phone by you.

## In the repository

These are records of facts about the game, the port's own replacements for a few of its passes, and outputs of the game's code
on test inputs. Without them the port could not be built or checked, even from your own game files.

| Where | What it is | Why it is here |
|---|---|---|
| `tools/eternal_expected.json`, `dm/android/etr_romfs_list.h` | The size and SHA-256 of `main` / `sdk` of update v983040, and the path, size and SHA-256 of each of the 642 RomFS files (`etr_romfs_list.h`: path and size only) | setup checks your dump against it; the app's start check names a file that is missing or was cut short when copied |
| `dm/tools/patch_nso.py` tables, `dm/host/hle_etr_*.c`, `dm/host/hle_eternal*.c` and others | Addresses and offsets in the game program (`main+0x…`), the build id `3aaa4d3e5a1a0f88…`, instruction words to check before a patch, structure offsets and the names of console variables | the offline rewriter and the host hook or replace these places; every patch checks the original words first and stays off when they differ |
| Shader keys and names in comments and tables (`hle_etr_vkn_mp_allow.inc`, the loop-guard keys in `tools/setup_eternal.py`, …) | 16-hex-digit identifiers of the game's shader programs, their pass names (e.g. `guiblend`), sizes | which shader gets which treatment in the renderer and in setup |
| `dm/host/hle_etr_vkn_clu_bin.comp`, `hle_etr_vkn_taalite_*.frag`, `hle_etr_vkn_post_cmp.comp`, `hle_etr_vkn_light1_cmp.comp`, `hle_etr_vkn_ceil_fs.frag` and their compiled `.inc` | The port's own shaders that replace a few of the game's passes (cluster binning, TAA resolve, post-processing, lights) with the same inputs and outputs | cheaper versions for phones; written for this port from the analysis of those passes |
| `dm/host/hle_etr_vkn_ncull_vs_full.inc`, `hle_etr_vkn_ncull_vs_probe.inc` (and `hle_etr_vkn_ncull_comp.inc` compiled from them) | **Generated from the game's shaders**: the position computation of 38 of the game's depth pre-pass vertex shaders, rewritten as GLSL / C++ by `dm/host/tools/ncull_vs2glsl.py` | the GPU culling pass needs each object's position exactly as the game's shader computes it, to decide what is visible before it is drawn |
| `dm/host/tests/etr_vkn_*_fix.inc` | Outputs of game functions run on test inputs in an emulator (addresses, lengths, hashes, changed bytes) | host tests check that the port's replacements of these functions give the same results |
| `dm/android/eternal/icon.png` | The game's own icon (`icon_AmericanEnglish.dat` of the base game's control data, scaled to 1024 px) | the app's launcher icon |
| `dm/gfx/nvn/shader_map.tsv`, `shader_facts.tsv`, `pso_manifest.tsv`, `names.txt`, `nvn_slots.tsv`, `include/nvn.h` | Records about Diablo II: Resurrected and the console graphics API, written by the d2r-mobile authors | inherited from d2r-mobile; not used by the DOOM Eternal build except `nvn.h` |

### About the 7 rewrites for offline play in `dm/tools/patch_nso.py`

Seven rewrite rules in `dm/tools/patch_nso.py` that let Diablo II: Resurrected run without a network connection are inherited
from d2r-mobile, which took them from an existing community offline fix (LFS Mod Offline Fix); they are not our original work,
and we have no reliable record of who wrote it — if you know, please open an issue and we will add the credit. They are tied to
the D2R build id and are not applied to DOOM Eternal.
