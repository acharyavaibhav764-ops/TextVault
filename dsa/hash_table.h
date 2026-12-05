#ifndef TEXTVAULT_HASH_TABLE_H
#define TEXTVAULT_HASH_TABLE_H

#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct HashEntry {
    uint8_t digest[TV_SHA256_BYTES];
    uint32_t length;
    uint32_t value_id;
    struct HashEntry *next;
} HashEntry;

typedef struct {
    HashEntry **buckets;
    size_t bucket_count;
    size_t count;
} HashTable;

TvStatus ht_init(HashTable *ht, size_t initial_buckets);
void ht_destroy(HashTable *ht);
TvStatus ht_reserve(HashTable *ht, size_t min_entries);
TvStatus ht_insert(HashTable *ht, const uint8_t digest[TV_SHA256_BYTES],
                   uint32_t length, uint32_t value_id);
bool ht_remove(HashTable *ht, const uint8_t digest[TV_SHA256_BYTES],
               uint32_t length, uint32_t value_id);

/* Immutable candidate lookup for worker threads and owner checks. */
const HashEntry *ht_find_head(const HashTable *ht, const uint8_t digest[TV_SHA256_BYTES],
                              uint32_t length);
const HashEntry *ht_find_next(const HashEntry *cur, const uint8_t digest[TV_SHA256_BYTES],
                              uint32_t length);

#endif /* TEXTVAULT_HASH_TABLE_H */

