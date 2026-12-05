#ifndef TEXTVAULT_ENGINE_H
#define TEXTVAULT_ENGINE_H

#include "os/metrics.h"
#include "types.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Engine Engine;

typedef struct {
    DocumentId document_id;
    uint32_t version;
    bool unchanged;
    uint64_t input_bytes;
    uint64_t ac_reused_bytes;
    uint64_t hash_reused_bytes;
    uint64_t new_unique_payload_bytes;
    uint32_t new_unique_chunks;
    uint32_t manifest_refs;
    uint64_t physical_bytes_added;
    StageTimings timings;
    uint32_t workers_used;
    size_t candidate_count;
} ImportResult;

typedef struct {
    DocumentId document_id;
    uint32_t versions_deleted;
    uint64_t occurrences_released;
    uint64_t newly_zero_ref_chunks;
    uint64_t newly_reclaimable_bytes;
} DeleteResult;

typedef struct {
    uint64_t chunks_removed;
    uint64_t bytes_reclaimed;
    uint64_t before_bytes;
    uint64_t after_bytes;
    bool noop;
} ReclaimResult;

typedef struct {
    uint32_t docs_checked;
    uint32_t versions_checked;
    uint64_t chunks_checked;
    bool ok;
} VerifyResult;

typedef struct {
    uint32_t active_documents;
    uint32_t active_versions;
    uint64_t logical_bytes;
    uint64_t live_unique_bytes;
    uint64_t physical_payload_bytes;
    uint64_t chunks_file_bytes;
    uint64_t catalog_file_bytes;
    uint64_t disk_bytes;
    uint64_t reclaimable_chunks;
    uint64_t reclaimable_bytes;
    uint64_t physical_chunks;
    uint64_t live_chunks;
    uint64_t total_refs;
    uint64_t eligible_ac_bytes;
    size_t ac_nodes;
    size_t ac_edges;
    size_t ac_patterns;
    uint32_t workers;
    uint32_t min_pattern;
    uint32_t max_chunk;
    size_t max_input;
    size_t max_index_bytes;
    bool recovery_required;
} RepoStats;

typedef struct {
    DocumentId id;
    char *name;
    uint32_t latest_version;
    uint32_t version_count;
    uint64_t logical_bytes;
} DocSummary;

typedef struct {
    DocSummary *items;
    size_t count;
    size_t total;
} DocListResult;

typedef struct {
    uint32_t number;
    uint64_t timestamp;
    uint64_t byte_length;
    uint32_t chunk_count;
    uint8_t digest[TV_SHA256_BYTES];
} VersionSummary;

typedef struct {
    DocumentId document_id;
    char *name;
    VersionSummary *items;
    size_t count;
    size_t total;
} HistoryResult;

typedef struct {
    ChunkId id;
    uint32_t position;
    uint32_t start;
    uint32_t length;
    uint64_t storage_offset;
    uint64_t refs;
} VersionChunkEntry;

typedef struct {
    DocumentId document_id;
    uint32_t version;
    uint64_t byte_length;
    uint32_t chunk_count;
    size_t offset;
    size_t total;
    VersionChunkEntry *chunks;
    size_t count;
} VersionMapResult;

typedef struct {
    DocumentId document_id;
    uint32_t from_version;
    uint32_t to_version;
    ChunkId *shared_ids;
    size_t shared_count;
    ChunkId *added_ids;
    size_t added_count;
    ChunkId *removed_ids;
    size_t removed_count;
} CompareResult;

typedef enum {
    CHUNK_FILTER_ALL = 0,
    CHUNK_FILTER_LIVE = 1,
    CHUNK_FILTER_DEAD = 2
} ChunkFilter;

typedef struct {
    ChunkId id;
    uint32_t length;
    uint8_t digest[TV_SHA256_BYTES];
    uint64_t offset;
    uint64_t refs;
    bool live;
} ChunkInfo;

typedef struct {
    ChunkInfo *items;
    size_t count;
    size_t total;
} ChunkListResult;

typedef struct {
    DocumentId document_id;
    char *doc_name;
    uint32_t version_number;
    uint32_t chunk_position;
    uint64_t byte_start;
} ChunkRefEntry;

typedef struct {
    ChunkId chunk_id;
    ChunkRefEntry *items;
    size_t count;
    size_t total;
} ChunkRefsResult;

TvStatus engine_open(Engine **out, const char *repo_path, const TvConfig *cfg);
void engine_close(Engine *e);

TvStatus engine_create(Engine *e, const char *name,
                       const uint8_t *data, size_t len, ImportResult *out);
TvStatus engine_add_version(Engine *e, DocumentId id,
                            const uint8_t *data, size_t len, ImportResult *out);
TvStatus engine_restore(Engine *e, DocumentId id, uint32_t version, ByteBuf *out);
TvStatus engine_delete(Engine *e, DocumentId id, DeleteResult *out);
TvStatus engine_reclaim(Engine *e, ReclaimResult *out);
TvStatus engine_verify(Engine *e, VerifyResult *out);

TvStatus engine_get_stats(Engine *e, RepoStats *out);
TvStatus engine_get_status(Engine *e, OperationStatus *out);
TvStatus engine_list_docs(Engine *e, size_t offset, size_t limit,
                          const char *exact_name, DocListResult *out);
void engine_free_doc_list(DocListResult *res);

TvStatus engine_get_history(Engine *e, DocumentId id, size_t offset, size_t limit,
                            HistoryResult *out);
void engine_free_history(HistoryResult *res);

TvStatus engine_get_doc(Engine *e, DocumentId id, DocSummary *out);
void engine_free_doc_summary(DocSummary *ds);

TvStatus engine_get_version_map(Engine *e, DocumentId id, uint32_t version,
                                size_t offset, size_t limit, VersionMapResult *out);
void engine_free_version_map(VersionMapResult *res);

TvStatus engine_compare_versions(Engine *e, DocumentId id, uint32_t from_v,
                                 uint32_t to_v, CompareResult *out);
void engine_free_compare(CompareResult *res);

TvStatus engine_list_chunks(Engine *e, size_t offset, size_t limit,
                            ChunkFilter filter, ChunkListResult *out);
void engine_free_chunk_list(ChunkListResult *res);

TvStatus engine_get_chunk(Engine *e, ChunkId id, ChunkInfo *out);
TvStatus engine_read_chunk_bytes(Engine *e, ChunkId id, ByteBuf *out);

TvStatus engine_get_chunk_refs(Engine *e, ChunkId id, size_t offset, size_t limit,
                               ChunkRefsResult *out);
void engine_free_chunk_refs(ChunkRefsResult *res);

#endif /* TEXTVAULT_ENGINE_H */
