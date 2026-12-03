# xxhash: xxHash 0.8.2, one header

`xxhash.h` is `lib/common/xxhash.h` of [Zstandard](https://github.com/facebook/zstd) **v1.5.7** (tag `v1.5.7`), which is xxHash 0.8.2 by Yann Collet.
One change: zstd's "Local adaptations for Zstandard" block at the top (it defines `XXH_NO_XXH3` and `XXH_NAMESPACE ZSTD_`) is removed, so the
header is upstream xxHash again, with XXH3. Licence: BSD (`LICENSE`, the zstd tree's file the header's notice refers to; xxHash is dual-licensed
BSD or GPLv2, the BSD terms are taken here).

Used by `dm/gfx/vkn/vkn_acache.c` (the lazy ASTC texture cache of the native Vulkan backend): XXH3-128 is the content key of a BC subresource,
XXH3-64 the checksum of a cache entry. Included there with `XXH_INLINE_ALL` (no separate object, no exported symbols).
