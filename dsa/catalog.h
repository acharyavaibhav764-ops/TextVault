#ifndef TEXTVAULT_CATALOG_H
#define TEXTVAULT_CATALOG_H

#include "dsa/chunk_table.h"
#include "dsa/hash_table.h"
#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    Document *docs;
    size_t doc_count;    /* Slots 0..doc_count-1; slot 0 unused */
    size_t doc_capacity;
    HashTable name_table;
    DocumentId next_doc_id;
    size_t active_doc_count;
    size_t active_version_count;
    uint64_t logical_bytes;
    uint64_t total_active_refs;
} Catalog;

TvStatus catalog_init(Catalog *cat);
void catalog_destroy(Catalog *cat);
TvStatus catalog_reserve_doc(Catalog *cat, DocumentId doc_id);

DocumentId catalog_find_by_name(const Catalog *cat, const char *name);
const Document *catalog_get_doc(const Catalog *cat, DocumentId id);
const Version *catalog_get_version(const Catalog *cat, DocumentId id, uint32_t version_no);

TvStatus catalog_apply_create(Catalog *cat, DocumentId doc_id, const char *name,
                              uint64_t timestamp, uint64_t byte_length,
                              const uint8_t digest[TV_SHA256_BYTES],
                              const ChunkId *chunks, uint32_t count);

TvStatus catalog_apply_add_version(Catalog *cat, DocumentId doc_id, uint32_t version_no,
                                   uint64_t timestamp, uint64_t byte_length,
                                   const uint8_t digest[TV_SHA256_BYTES],
                                   const ChunkId *chunks, uint32_t count);

TvStatus catalog_apply_delete(Catalog *cat, DocumentId doc_id);

/* Validate all active manifests against ct and recompute ct refs from scratch. */
TvStatus catalog_validate_and_recompute_refs(const Catalog *cat, ChunkTable *ct);

#endif /* TEXTVAULT_CATALOG_H */

