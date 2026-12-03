// [ETERNAL route B acache 3.12] The lazy ASTC cache of the GPU BC route (vkn_acache.c). On a GPU without BC the route re-encodes every
// BC subresource into ASTC 4x4 on the GPU at every upload (vkn_bcgpu.h route 2, KB TEX-18 / TEX-26). This module keeps those results on
// the device's own flash: the first upload of a content encodes on the GPU and the result goes to disk (asynchronously); later uploads of
// the same content read the ASTC blocks from disk and copy them into the image - no GPU decode, no GPU encode (KB TEX-27).
//
// Key (vkn_acache_key, 32 bytes): XXH3-128 of the subresource's BC blocks as the route uploads them (de-swizzled tight rows: exactly the
// encoder's input), its width / height, the NVN format, the cache format version, and the encoder's code version (vkn_bcgpu_code: the
// decoder / encoder SPIR-V and tables, DM_GFX_BC_ASTC_CANDS, the kind and the push flags of the format) - another encoder never hits old
// blocks. The level and layer are not in the key: equal content in another place is the same entry.
//
// Where (vkn_acache_mode): $DM_GFX_BC_ASTC_CACHE_DIR, else $DM_CACHE_DIR/astc (dm/android/jni_android.c sets DM_CACHE_DIR to the app's
// cache directory, Context.getCacheDir(): /data/user/0/<package>/cache - internal flash, no permission, removed with the app, cleared by
// "Clear cache" in the system's app settings, trimmed by the system when the phone runs out of space; the save is NOT there).
// Files (little-endian):
//   seg-NNNNNNNN.bin  segments: the ASTC payloads appended at 16-byte aligned offsets, a new segment at DM_GFX_BC_ASTC_CACHE_SEG_KB
//                     (65536) - eviction drops whole segments, oldest first, when the total passes DM_GFX_BC_ASTC_CACHE_MB (4096);
//   index.bin         64-byte header ("DMAC", version 1, record bytes 64) + 64-byte records appended after their payload is written:
//                     key, segment id, payload bytes, offset, XXH3-64 of the payload, op (1 = add), XXH3-64 (low 32 bits) of the
//                     record's first 60 bytes. A later record of a key wins. Loaded once at the first use; records with a bad check,
//                     a missing segment or a payload past the segment's end are dropped; the index is rewritten (index.part -> fsync
//                     -> rename) when such records or superseded ones outnumber the live ones. No fsync per entry: a torn or lost
//                     payload fails its checksum at the read, the entry is dropped and the subresource re-encoded.
// Reads: pread into the caller's (cacheable) buffer, XXH3-64 against the record, then the all-zero block sanitizer (KB TEX-04; the
// writer never stores an entry with an all-zero block - a read-back of zeros is a stale read, FN-61). Hits of entries in the oldest
// quarter of the segments are re-appended (copied forward) so a used entry outlives the eviction of its segment.
// Writes: one writer thread (nice 10), a queue bounded by DM_GFX_BC_ASTC_CACHE_QUEUE_MB (64; full = the entry is skipped), new
// segments only while the file system keeps DM_GFX_BC_ASTC_CACHE_FREE_MB (2048) free; a write error pauses writing for the process.
// Switch DM_GFX_BC_ASTC_CACHE: 1 (default; it only ever runs where route 2 runs, i.e. never on Adreno with native BC), 0 off (as before),
// 2 verify (look up, but encode on the GPU anyway and compare the result with the entry; the census counts equal / different).
// Thread safety: one mutex over the index table, the segment list and the queue; reads run outside it (a segment being evicted waits
// for its readers); counters atomic.
#ifndef DM_VKN_ACACHE_H
#define DM_VKN_ACACHE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

enum { VKN_ACACHE_FORMAT = 1 };
typedef struct vkn_acache_key { uint64_t h0, h1; uint32_t w, h; uint16_t nvn, fmtv; uint32_t code; } vkn_acache_key;
_Static_assert(sizeof(vkn_acache_key) == 32, "acache key layout");

// 0 off, 1 on, 2 verify. The first call decides (switches, directory, index load, writer thread) and logs one line.
int vkn_acache_mode(void);
// The key of `n` bytes of BC blocks (tight rows) of a w x h subresource of NVN format nvn under encoder code version `code`.
void vkn_acache_key_of(vkn_acache_key *k, const void *bc, uint64_t n, uint32_t nvn, uint32_t w, uint32_t h, uint32_t code);
uint64_t vkn_acache_hash64(const void *p, uint64_t n, uint64_t seed);   // XXH3-64 (vkn_bcgpu_code)
int vkn_acache_has(const vkn_acache_key *k);                             // 1 = the index has the key (no read)
// 1 = hit: dst holds `bytes` ASTC bytes, checksum verified, all-zero blocks sanitized; 0 = miss (or a bad entry: dropped, counted).
int vkn_acache_get(const vkn_acache_key *k, void *dst, uint64_t bytes);
// Queues an entry for the writer; data must stay valid until done(ctx) runs (on the writer thread after the write, or at once when the
// queue refuses it). 1 = queued, 0 = refused (done already called).
int vkn_acache_put(const vkn_acache_key *k, const void *data, uint64_t bytes, void (*done)(void *ctx), void *ctx);
void vkn_acache_verified(int equal);                                     // mode 2: one GPU result compared with its entry
void vkn_acache_census(void);                                            // one line when something moved (the 10 s census)

typedef struct vkn_acache_stats {
    int mode; uint64_t entries, bytes, segments, limit;                  // the cache now
    uint64_t lookups, hits, misses, bad, hit_bytes, read_ns, zero_fixed;   // reads
    uint64_t keys, key_bytes, key_ns;                                    // hashing
    uint64_t queued, dropped, dups, rejected, written, written_bytes, write_ns, errors, paused;   // writes
    uint64_t evicted_segs, evicted_bytes, promoted, compactions, load_ns, load_dropped;
    uint64_t verify_equal, verify_differ;
} vkn_acache_stats;
void vkn_acache_get_stats(vkn_acache_stats *s);
// Tests: wait until the queue is written; forget everything (thread stopped, files closed, switches read again at the next use).
void vkn_acache_flush(void);
void vkn_acache_reset(void);

#ifdef __cplusplus
}
#endif
#endif
