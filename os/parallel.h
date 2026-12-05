#ifndef TEXTVAULT_PARALLEL_H
#define TEXTVAULT_PARALLEL_H

#include "dsa/aho_corasick.h"
#include "dsa/chunk_table.h"
#include "dsa/hash_table.h"
#include "os/storage.h"
#include "os/thread_pool.h"
#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t digest[TV_SHA256_BYTES];
    ChunkId committed_id; /* 0 if miss in committed table */
    TvStatus status;
} HashVerifyResult;

/* Parallel (or true serial) regional Aho-Corasick matching with start-ownership. */
TvStatus parallel_match(ThreadPool *pool, const Automaton *ac,
                        const uint8_t *data, size_t len,
                        size_t region_size, size_t max_matches,
                        bool force_serial, MatchVec *out,
                        size_t *out_task_count);

/* Parallel (or true serial) batched SHA-256 + immutable committed table verification.
 * `results` must have capacity >= plan->count. Only entries with chunk_id == 0 are hashed. */
TvStatus parallel_hash_verify(ThreadPool *pool, const ChunkStore *store,
                              const ChunkTable *ct, const HashTable *ht,
                              const uint8_t *data, const SpanVec *plan,
                              uint32_t batch_size, bool force_serial,
                              HashVerifyResult *results, size_t *out_task_count);

#endif /* TEXTVAULT_PARALLEL_H */

