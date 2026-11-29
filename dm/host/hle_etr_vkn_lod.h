// [ETERNAL route B, lod 29.11] Census of the engine's level-of-detail choice (work/lod-study/NOTES.md). Read-only: no draw changes.
#pragma once
#include <stdint.h>
int etr_vkn_lod_install(uint8_t *base, uint64_t size);   // hle_etr_vkn.c: DM_VK_NATIVE_LODCENSUS (1 default, 0 off, 2 + first entities)
void etr_vkn_lod_census(void);                           // "[vkn] lod [29.11]" every 10 s
// host tests: the census of one job parameter block (the layout of the image's LOD jobs), into a text line; returns the visible count
int etr_vkn_lod_scan(uint64_t param, int detail, char *out, unsigned cap);
