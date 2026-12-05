#ifndef TEXTVAULT_CATALOG_LOG_H
#define TEXTVAULT_CATALOG_LOG_H

#include "dsa/catalog.h"
#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    CAT_EVT_CREATE = 1,
    CAT_EVT_ADD_VERSION = 2,
    CAT_EVT_DELETE = 3
} CatalogEventType;

typedef struct {
    int fd;
    uint64_t file_size;
    bool recovered_tail;
} CatalogLog;

TvStatus catalog_log_open_replay(CatalogLog *log, const char *repo_dir,
                                 const TvConfig *cfg, Catalog *cat);
void catalog_log_close(CatalogLog *log);

/* Encode events into a heap buffer (caller frees) before holding write lock. */
TvStatus catalog_log_encode_create(DocumentId doc_id, uint64_t timestamp,
                                   const char *name, uint64_t byte_length,
                                   const uint8_t doc_digest[TV_SHA256_BYTES],
                                   const ChunkId *chunks, uint32_t count,
                                   ByteBuf *out_record);

TvStatus catalog_log_encode_add(DocumentId doc_id, uint32_t version_no,
                                uint64_t timestamp, uint64_t byte_length,
                                const uint8_t doc_digest[TV_SHA256_BYTES],
                                const ChunkId *chunks, uint32_t count,
                                ByteBuf *out_record);

TvStatus catalog_log_encode_delete(DocumentId doc_id, uint64_t timestamp,
                                   ByteBuf *out_record);

TvStatus catalog_log_append_sync(CatalogLog *log, const uint8_t *record, size_t len);

#endif /* TEXTVAULT_CATALOG_LOG_H */

