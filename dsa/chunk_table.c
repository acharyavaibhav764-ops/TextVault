#include "dsa/chunk_table.h"
#include "dsa/vector.h"
#include <stdlib.h>
#include <string.h>

static void add_meta_stats(ChunkTable *ct, const ChunkMeta *m)
{
    if (!m->present) return;
    ct->physical_chunks++;
    ct->physical_payload_bytes += m->length;
    ct->total_refs += m->refs;
    if (m->refs > 0) {
        ct->live_chunks++;
        ct->live_unique_bytes += m->length;
        if (m->length >= ct->min_pattern) {
            ct->eligible_ac_bytes += m->length;
        }
    } else {
        ct->reclaimable_chunks++;
        ct->reclaimable_bytes += TV_CHUNK_RECORD_HEADER_BYTES + (uint64_t)m->length;
    }
}

static void sub_meta_stats(ChunkTable *ct, const ChunkMeta *m)
{
    if (!m->present) return;
    ct->physical_chunks--;
    ct->physical_payload_bytes -= m->length;
    ct->total_refs -= m->refs;
    if (m->refs > 0) {
        ct->live_chunks--;
        ct->live_unique_bytes -= m->length;
        if (m->length >= ct->min_pattern) {
            ct->eligible_ac_bytes -= m->length;
        }
    } else {
        ct->reclaimable_chunks--;
        ct->reclaimable_bytes -= TV_CHUNK_RECORD_HEADER_BYTES + (uint64_t)m->length;
    }
}

TvStatus chunk_table_init(ChunkTable *ct, uint32_t min_pattern)
{
    if (!ct) return TV_ERR_INVALID;
    memset(ct, 0, sizeof(*ct));
    ct->min_pattern = min_pattern;
    /* Reserve slot 0 as invalid sentinel. */
    TvStatus st = reserve_array((void **)&ct->items, &ct->capacity, 16u, sizeof(ChunkMeta));
    if (st != TV_OK) return st;
    memset(ct->items, 0, ct->capacity * sizeof(ChunkMeta));
    ct->count = 1u;
    return TV_OK;
}

void chunk_table_destroy(ChunkTable *ct)
{
    if (!ct) return;
    free(ct->items);
    memset(ct, 0, sizeof(*ct));
}

TvStatus chunk_table_reserve(ChunkTable *ct, ChunkId max_id)
{
    if (!ct) return TV_ERR_INVALID;
    size_t need = (size_t)max_id + 1u;
    if (need <= ct->capacity) return TV_OK;

    size_t old_cap = ct->capacity;
    TvStatus st = reserve_array((void **)&ct->items, &ct->capacity, need, sizeof(ChunkMeta));
    if (st != TV_OK) return st;

    memset(ct->items + old_cap, 0, (ct->capacity - old_cap) * sizeof(ChunkMeta));
    return TV_OK;
}

TvStatus chunk_table_set(ChunkTable *ct, ChunkId id, const ChunkMeta *meta)
{
    if (!ct || !meta || id == 0) return TV_ERR_INVALID;
    TvStatus st = chunk_table_reserve(ct, id);
    if (st != TV_OK) return st;

    if ((size_t)id < ct->count) {
        sub_meta_stats(ct, &ct->items[id]);
    } else {
        ct->count = (size_t)id + 1u;
    }

    ct->items[id] = *meta;
    add_meta_stats(ct, &ct->items[id]);
    return TV_OK;
}

void chunk_table_clear(ChunkTable *ct, ChunkId id)
{
    if (!ct || id == 0 || (size_t)id >= ct->count) return;
    sub_meta_stats(ct, &ct->items[id]);
    memset(&ct->items[id], 0, sizeof(ChunkMeta));
}

const ChunkMeta *chunk_table_get(const ChunkTable *ct, ChunkId id)
{
    if (!ct || id == 0 || (size_t)id >= ct->count) return NULL;
    if (!ct->items[id].present) return NULL;
    return &ct->items[id];
}

TvStatus chunk_table_inc_ref(ChunkTable *ct, ChunkId id, uint64_t delta)
{
    if (!ct || id == 0 || (size_t)id >= ct->count) return TV_ERR_INVALID;
    ChunkMeta *m = &ct->items[id];
    if (!m->present) return TV_ERR_NOT_FOUND;
    if (delta > UINT64_MAX - m->refs) return TV_ERR_LIMIT;

    sub_meta_stats(ct, m);
    m->refs += delta;
    add_meta_stats(ct, m);
    return TV_OK;
}

TvStatus chunk_table_dec_ref(ChunkTable *ct, ChunkId id, uint64_t delta)
{
    if (!ct || id == 0 || (size_t)id >= ct->count) return TV_ERR_INVALID;
    ChunkMeta *m = &ct->items[id];
    if (!m->present) return TV_ERR_NOT_FOUND;
    if (delta > m->refs) return TV_ERR_INVALID;

    sub_meta_stats(ct, m);
    m->refs -= delta;
    add_meta_stats(ct, m);
    return TV_OK;
}

void chunk_table_recompute_stats(ChunkTable *ct)
{
    if (!ct) return;
    ct->physical_chunks = 0;
    ct->physical_payload_bytes = 0;
    ct->live_chunks = 0;
    ct->live_unique_bytes = 0;
    ct->reclaimable_chunks = 0;
    ct->reclaimable_bytes = 0;
    ct->total_refs = 0;
    ct->eligible_ac_bytes = 0;

    for (size_t id = 1; id < ct->count; ++id) {
        add_meta_stats(ct, &ct->items[id]);
    }
}

