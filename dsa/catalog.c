#include "dsa/catalog.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include <stdlib.h>
#include <string.h>

static char *dup_str(const char *s, size_t len)
{
    char *p = malloc(len + 1u);
    if (!p) return NULL;
    memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static TvStatus make_version(Version *v, uint32_t number, uint64_t timestamp,
                             uint64_t byte_length, const uint8_t digest[TV_SHA256_BYTES],
                             const ChunkId *chunks, uint32_t count)
{
    memset(v, 0, sizeof(*v));
    if (count > 0) {
        v->chunks = malloc((size_t)count * sizeof(ChunkId));
        if (!v->chunks) return TV_ERR_OOM;
        memcpy(v->chunks, chunks, (size_t)count * sizeof(ChunkId));
    }
    v->number = number;
    v->timestamp = timestamp;
    v->byte_length = byte_length;
    memcpy(v->digest, digest, TV_SHA256_BYTES);
    v->count = count;
    return TV_OK;
}

TvStatus catalog_init(Catalog *cat)
{
    if (!cat) return TV_ERR_INVALID;
    memset(cat, 0, sizeof(*cat));

    TvStatus st = ht_init(&cat->name_table, 64u);
    if (st != TV_OK) return st;

    st = reserve_array((void **)&cat->docs, &cat->doc_capacity, 16u, sizeof(Document));
    if (st != TV_OK) {
        ht_destroy(&cat->name_table);
        return st;
    }
    memset(cat->docs, 0, cat->doc_capacity * sizeof(Document));
    cat->doc_count = 1u;
    cat->next_doc_id = 1u;
    return TV_OK;
}

void catalog_destroy(Catalog *cat)
{
    if (!cat) return;
    if (cat->docs) {
        for (size_t i = 1; i < cat->doc_count; ++i) {
            Document *d = &cat->docs[i];
            free(d->name);
            for (size_t v = 0; v < d->version_count; ++v) {
                free(d->versions[v].chunks);
            }
            free(d->versions);
        }
        free(cat->docs);
    }
    ht_destroy(&cat->name_table);
    memset(cat, 0, sizeof(*cat));
}

TvStatus catalog_reserve_doc(Catalog *cat, DocumentId doc_id)
{
    if (!cat || doc_id == 0) return TV_ERR_INVALID;
    size_t need = (size_t)doc_id + 1u;
    if (need <= cat->doc_capacity) return TV_OK;

    size_t old_cap = cat->doc_capacity;
    TvStatus st = reserve_array((void **)&cat->docs, &cat->doc_capacity, need, sizeof(Document));
    if (st != TV_OK) return st;
    memset(cat->docs + old_cap, 0, (cat->doc_capacity - old_cap) * sizeof(Document));
    return TV_OK;
}

DocumentId catalog_find_by_name(const Catalog *cat, const char *name)
{
    if (!cat || !name || !*name) return 0;
    size_t len = strlen(name);
    if (len > TV_MAX_NAME) return 0;

    uint8_t digest[TV_SHA256_BYTES];
    if (sha256_bytes((const uint8_t *)name, len, digest) != 0) return 0;

    for (const HashEntry *e = ht_find_head(&cat->name_table, digest, (uint32_t)len);
         e != NULL; e = ht_find_next(e, digest, (uint32_t)len)) {
        const Document *d = catalog_get_doc(cat, e->value_id);
        if (d && d->active && strlen(d->name) == len && memcmp(d->name, name, len) == 0) {
            return d->id;
        }
    }
    return 0;
}

const Document *catalog_get_doc(const Catalog *cat, DocumentId id)
{
    if (!cat || id == 0 || (size_t)id >= cat->doc_count) return NULL;
    if (!cat->docs[id].active) return NULL;
    return &cat->docs[id];
}

const Version *catalog_get_version(const Catalog *cat, DocumentId id, uint32_t version_no)
{
    const Document *d = catalog_get_doc(cat, id);
    if (!d || version_no == 0 || version_no > d->version_count) return NULL;
    return &d->versions[version_no - 1u];
}

TvStatus catalog_apply_create(Catalog *cat, DocumentId doc_id, const char *name,
                              uint64_t timestamp, uint64_t byte_length,
                              const uint8_t digest[TV_SHA256_BYTES],
                              const ChunkId *chunks, uint32_t count)
{
    if (!cat || doc_id == 0 || !name || !*name || !digest) return TV_ERR_INVALID;
    size_t nlen = strlen(name);
    if (nlen > TV_MAX_NAME) return TV_ERR_INVALID;
    if (catalog_find_by_name(cat, name) != 0) return TV_ERR_CONFLICT;

    TvStatus st = catalog_reserve_doc(cat, doc_id);
    if (st != TV_OK) return st;

    if ((size_t)doc_id < cat->doc_count && cat->docs[doc_id].id != 0) {
        return TV_ERR_CORRUPT; /* ID already used (active or deleted) */
    }

    char *name_copy = dup_str(name, nlen);
    if (!name_copy) return TV_ERR_OOM;

    uint8_t name_digest[TV_SHA256_BYTES];
    if (sha256_bytes((const uint8_t *)name, nlen, name_digest) != 0) {
        free(name_copy);
        return TV_ERR_IO;
    }

    Version v1;
    st = make_version(&v1, 1u, timestamp, byte_length, digest, chunks, count);
    if (st != TV_OK) {
        free(name_copy);
        return st;
    }

    Document *d = &cat->docs[doc_id];
    memset(d, 0, sizeof(*d));
    st = reserve_array((void **)&d->versions, &d->version_capacity, 4u, sizeof(Version));
    if (st != TV_OK) {
        free(v1.chunks);
        free(name_copy);
        return st;
    }

    st = ht_insert(&cat->name_table, name_digest, (uint32_t)nlen, doc_id);
    if (st != TV_OK) {
        free(d->versions);
        d->versions = NULL;
        d->version_capacity = 0;
        free(v1.chunks);
        free(name_copy);
        return st;
    }

    d->id = doc_id;
    d->name = name_copy;
    d->active = true;
    d->versions[0] = v1;
    d->version_count = 1u;

    if ((size_t)doc_id >= cat->doc_count) {
        cat->doc_count = (size_t)doc_id + 1u;
    }
    if (doc_id >= cat->next_doc_id) {
        cat->next_doc_id = doc_id + 1u;
    }
    cat->active_doc_count++;
    cat->active_version_count++;
    cat->logical_bytes += byte_length;
    cat->total_active_refs += count;
    return TV_OK;
}

TvStatus catalog_apply_add_version(Catalog *cat, DocumentId doc_id, uint32_t version_no,
                                   uint64_t timestamp, uint64_t byte_length,
                                   const uint8_t digest[TV_SHA256_BYTES],
                                   const ChunkId *chunks, uint32_t count)
{
    if (!cat || doc_id == 0 || !digest) return TV_ERR_INVALID;
    if ((size_t)doc_id >= cat->doc_count || !cat->docs[doc_id].active) {
        return TV_ERR_NOT_FOUND;
    }

    Document *d = &cat->docs[doc_id];
    if (version_no != d->version_count + 1u) return TV_ERR_INVALID;

    TvStatus st = reserve_array((void **)&d->versions, &d->version_capacity,
                                d->version_count + 1u, sizeof(Version));
    if (st != TV_OK) return st;

    Version v;
    st = make_version(&v, version_no, timestamp, byte_length, digest, chunks, count);
    if (st != TV_OK) return st;

    d->versions[d->version_count++] = v;
    cat->active_version_count++;
    cat->logical_bytes += byte_length;
    cat->total_active_refs += count;
    return TV_OK;
}

TvStatus catalog_apply_delete(Catalog *cat, DocumentId doc_id)
{
    if (!cat || doc_id == 0) return TV_ERR_INVALID;
    if ((size_t)doc_id >= cat->doc_count || !cat->docs[doc_id].active) {
        return TV_ERR_NOT_FOUND;
    }

    Document *d = &cat->docs[doc_id];
    size_t nlen = strlen(d->name);
    uint8_t name_digest[TV_SHA256_BYTES];
    if (sha256_bytes((const uint8_t *)d->name, nlen, name_digest) == 0) {
        ht_remove(&cat->name_table, name_digest, (uint32_t)nlen, doc_id);
    }

    uint64_t removed_bytes = 0;
    uint64_t removed_refs = 0;
    for (size_t i = 0; i < d->version_count; ++i) {
        removed_bytes += d->versions[i].byte_length;
        removed_refs += d->versions[i].count;
        free(d->versions[i].chunks);
    }
    free(d->versions);
    free(d->name);

    d->versions = NULL;
    d->name = NULL;
    d->active = false;
    cat->active_doc_count--;
    cat->active_version_count -= d->version_count;
    d->version_count = 0;
    d->version_capacity = 0;
    cat->logical_bytes -= removed_bytes;
    cat->total_active_refs -= removed_refs;
    return TV_OK;
}

TvStatus catalog_validate_and_recompute_refs(const Catalog *cat, ChunkTable *ct)
{
    if (!cat || !ct) return TV_ERR_INVALID;

    for (size_t id = 1; id < ct->count; ++id) {
        ct->items[id].refs = 0;
    }

    for (size_t d_idx = 1; d_idx < cat->doc_count; ++d_idx) {
        const Document *d = &cat->docs[d_idx];
        if (!d->active) continue;

        for (size_t v_idx = 0; v_idx < d->version_count; ++v_idx) {
            const Version *v = &d->versions[v_idx];
            uint64_t sum_len = 0;
            for (uint32_t c_idx = 0; c_idx < v->count; ++c_idx) {
                ChunkId cid = v->chunks[c_idx];
                const ChunkMeta *m = chunk_table_get(ct, cid);
                if (!m) return TV_ERR_CORRUPT;
                sum_len += m->length;
                if (ct->items[cid].refs == UINT64_MAX) return TV_ERR_LIMIT;
                ct->items[cid].refs++;
            }
            if (sum_len != v->byte_length) {
                return TV_ERR_CORRUPT;
            }
        }
    }

    chunk_table_recompute_stats(ct);
    return TV_OK;
}
