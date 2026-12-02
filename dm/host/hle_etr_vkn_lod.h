// [ETERNAL route B, lod 29.11] Census of the engine's level-of-detail choice (work/lod-study/NOTES.md). Read-only: no draw changes.
#pragma once
#include <stdint.h>
int etr_vkn_lod_install(uint8_t *base, uint64_t size);   // hle_etr_vkn.c: DM_VK_NATIVE_LODCENSUS (1 default, 0 off, 2 + first entities)
void etr_vkn_lod_census(void);                           // "[vkn] lod [29.11]" every 10 s
uint64_t etr_vkn_lod_param(int f);                       // [5.4а 30.11] the last parameter block of job f (0 = 0x33223f0, 1 = 0x3322e10; 0 = none)
uint64_t etr_vkn_lod_runs(int f);                        // [5.9 2.12] calls of job f since the start (racy count: only "did it run since")
// host tests: the census of one job parameter block (the layout of the image's LOD jobs), into a text line; returns the visible count
int etr_vkn_lod_scan(uint64_t param, int detail, char *out, unsigned cap);
