#ifndef TEXTVAULT_STORAGE_H
#define TEXTVAULT_STORAGE_H

#include "dsa/chunk_table.h"
#include "dsa/hash_table.h"
#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char *repo_dir;
    int lock_fd;
    int fd;
    uint64_t file_size;
    uint32_t next_chunk_id_floor;
    ChunkId next_chunk_id;
    bool recovered_tail;
} ChunkStore;

TvStatus store_open(ChunkStore *s, const char *repo_dir, const TvConfig *cfg,
                    ChunkTable *ct, HashTable *ht);
void store_close(ChunkStore *s);
void store_cleanup_tmp(const ChunkStore *s);

TvStatus store_append(ChunkStore *s, ChunkId id, const uint8_t *bytes,
                      uint32_t len, const uint8_t digest[TV_SHA256_BYTES],
                      uint64_t *payload_offset);
TvStatus store_sync(ChunkStore *s);
TvStatus store_read(const ChunkStore *s, const ChunkMeta *meta,
                    uint8_t *out, size_t out_capacity);

/* Compact chunks.dat to remove zero-reference records while keeping live IDs stable.
 * Returns TV_ERR_RECOVERY_REQUIRED if rename succeeded but post-rename sync/publish failed. */
TvStatus store_compact(ChunkStore *s, ChunkTable *ct, HashTable *ht,
                       uint64_t *out_before_bytes, uint64_t *out_after_bytes,
                       uint64_t *out_removed_chunks);

#endif /* TEXTVAULT_STORAGE_H */

