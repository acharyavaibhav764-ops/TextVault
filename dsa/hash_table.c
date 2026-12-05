#include "dsa/hash_table.h"
#include <stdlib.h>
#include <string.h>

static uint64_t digest_bucket_key(const uint8_t digest[TV_SHA256_BYTES])
{
    uint64_t v = 0;
    for (unsigned i = 0; i < 8u; ++i) {
        v |= (uint64_t)digest[i] << (8u * i);
    }
    return v;
}

static size_t next_pow2(size_t n)
{
    size_t p = 64u;
    while (p < n) {
        if (p > SIZE_MAX / 2u) return p;
        p *= 2u;
    }
    return p;
}

static TvStatus ht_rehash(HashTable *ht, size_t new_buckets)
{
    if (new_buckets > SIZE_MAX / sizeof(HashEntry *)) return TV_ERR_OOM;

    HashEntry **nb = calloc(new_buckets, sizeof(HashEntry *));
    if (!nb) return TV_ERR_OOM;

    size_t mask = new_buckets - 1u;
    for (size_t i = 0; i < ht->bucket_count; ++i) {
        HashEntry *cur = ht->buckets[i];
        while (cur) {
            HashEntry *next = cur->next;
            size_t idx = (size_t)(digest_bucket_key(cur->digest) & mask);
            cur->next = nb[idx];
            nb[idx] = cur;
            cur = next;
        }
    }

    free(ht->buckets);
    ht->buckets = nb;
    ht->bucket_count = new_buckets;
    return TV_OK;
}

TvStatus ht_init(HashTable *ht, size_t initial_buckets)
{
    if (!ht) return TV_ERR_INVALID;
    size_t b = next_pow2(initial_buckets < 64u ? 64u : initial_buckets);
    if (b > SIZE_MAX / sizeof(HashEntry *)) return TV_ERR_OOM;

    ht->buckets = calloc(b, sizeof(HashEntry *));
    if (!ht->buckets) return TV_ERR_OOM;
    ht->bucket_count = b;
    ht->count = 0;
    return TV_OK;
}

void ht_destroy(HashTable *ht)
{
    if (!ht) return;
    if (ht->buckets) {
        for (size_t i = 0; i < ht->bucket_count; ++i) {
            HashEntry *cur = ht->buckets[i];
            while (cur) {
                HashEntry *next = cur->next;
                free(cur);
                cur = next;
            }
        }
        free(ht->buckets);
    }
    ht->buckets = NULL;
    ht->bucket_count = 0;
    ht->count = 0;
}

TvStatus ht_reserve(HashTable *ht, size_t min_entries)
{
    if (!ht || !ht->buckets) return TV_ERR_INVALID;
    /* Keep load factor <= 0.75: need buckets >= ceil(min_entries * 4 / 3). */
    if (min_entries > SIZE_MAX / 4u) return TV_ERR_OOM;
    size_t needed_buckets = (min_entries * 4u + 2u) / 3u;
    if (needed_buckets <= ht->bucket_count) return TV_OK;

    size_t new_b = next_pow2(needed_buckets);
    return ht_rehash(ht, new_b);
}

TvStatus ht_insert(HashTable *ht, const uint8_t digest[TV_SHA256_BYTES],
                   uint32_t length, uint32_t value_id)
{
    if (!ht || !ht->buckets || !digest) return TV_ERR_INVALID;

    if (ht->count + 1u > (ht->bucket_count * 3u) / 4u) {
        if (ht->bucket_count <= SIZE_MAX / 2u) {
            TvStatus st = ht_rehash(ht, ht->bucket_count * 2u);
            if (st != TV_OK) return st;
        }
    }

    HashEntry *entry = malloc(sizeof(HashEntry));
    if (!entry) return TV_ERR_OOM;

    memcpy(entry->digest, digest, TV_SHA256_BYTES);
    entry->length = length;
    entry->value_id = value_id;

    size_t idx = (size_t)(digest_bucket_key(digest) & (ht->bucket_count - 1u));
    entry->next = ht->buckets[idx];
    ht->buckets[idx] = entry;
    ht->count++;
    return TV_OK;
}

bool ht_remove(HashTable *ht, const uint8_t digest[TV_SHA256_BYTES],
               uint32_t length, uint32_t value_id)
{
    if (!ht || !ht->buckets || !digest) return false;

    size_t idx = (size_t)(digest_bucket_key(digest) & (ht->bucket_count - 1u));
    HashEntry *prev = NULL;
    HashEntry *cur = ht->buckets[idx];
    while (cur) {
        if (cur->length == length && cur->value_id == value_id &&
            memcmp(cur->digest, digest, TV_SHA256_BYTES) == 0) {
            if (prev) prev->next = cur->next;
            else ht->buckets[idx] = cur->next;
            free(cur);
            ht->count--;
            return true;
        }
        prev = cur;
        cur = cur->next;
    }
    return false;
}

const HashEntry *ht_find_head(const HashTable *ht, const uint8_t digest[TV_SHA256_BYTES],
                              uint32_t length)
{
    if (!ht || !ht->buckets || !digest || ht->bucket_count == 0) return NULL;
    size_t idx = (size_t)(digest_bucket_key(digest) & (ht->bucket_count - 1u));
    const HashEntry *cur = ht->buckets[idx];
    while (cur) {
        if (cur->length == length &&
            memcmp(cur->digest, digest, TV_SHA256_BYTES) == 0) {
            return cur;
        }
        cur = cur->next;
    }
    return NULL;
}

const HashEntry *ht_find_next(const HashEntry *cur, const uint8_t digest[TV_SHA256_BYTES],
                              uint32_t length)
{
    if (!cur || !digest) return NULL;
    cur = cur->next;
    while (cur) {
        if (cur->length == length &&
            memcmp(cur->digest, digest, TV_SHA256_BYTES) == 0) {
            return cur;
        }
        cur = cur->next;
    }
    return NULL;
}

