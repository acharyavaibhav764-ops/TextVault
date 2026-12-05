#ifndef TEXTVAULT_CHUNK_TABLE_H
#define TEXTVAULT_CHUNK_TABLE_H

#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    ChunkMeta *items;
    size_t count;    /* Number of addressable ID slots (0..count-1); slot 0 unused */
    size_t capacity;
    uint32_t min_pattern;

    uint64_t physical_chunks;
    uint64_t physical_payload_bytes;
    uint64_t live_chunks;
    uint64_t live_unique_bytes;
    uint64_t reclaimable_chunks;
    uint64_t reclaimable_bytes; /* Sum of (48 + length) for present chunks with refs == 0 */
    uint64_t total_refs;
    uint64_t eligible_ac_bytes; /* Sum of length for live chunks >= min_pattern */
} ChunkTable;

TvStatus chunk_table_init(ChunkTable *ct, uint32_t min_pattern);
void chunk_table_destroy(ChunkTable *ct);
TvStatus chunk_table_reserve(ChunkTable *ct, ChunkId max_id);

/* Insert or update a physical chunk record at id. */
TvStatus chunk_table_set(ChunkTable *ct, ChunkId id, const ChunkMeta *meta);

/* Clear a slot (used during compaction when dead chunks are removed). */
void chunk_table_clear(ChunkTable *ct, ChunkId id);

const ChunkMeta *chunk_table_get(const ChunkTable *ct, ChunkId id);

TvStatus chunk_table_inc_ref(ChunkTable *ct, ChunkId id, uint64_t delta);
TvStatus chunk_table_dec_ref(ChunkTable *ct, ChunkId id, uint64_t delta);

/* Update offset/present flags after compaction without altering refs. */
void chunk_table_recompute_stats(ChunkTable *ct);

#endif /* TEXTVAULT_CHUNK_TABLE_H */

