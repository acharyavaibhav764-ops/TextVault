#ifndef TEXTVAULT_CONFIG_H
#define TEXTVAULT_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Default chunking and pattern thresholds (bytes) */
#define TV_MIN_PREFERRED 128u
#define TV_TARGET_CHUNK  256u
#define TV_MAX_CHUNK     512u
#define TV_MIN_PATTERN   32u

/* Repository and algorithm caps */
#define TV_MAX_INPUT         (4u * 1024u * 1024u)
#define TV_MAX_INDEX_BYTES   (4u * 1024u * 1024u)
#define TV_MAX_MATCHES       1000000u
#define TV_MAX_CHUNK_ID      1000000u
#define TV_MAX_DOC_ID        100000u
#define TV_MAX_VERSIONS      1000u
#define TV_MAX_TOTAL_REFS    2000000u
#define TV_MAX_CATALOG_BYTES (128u * 1024u * 1024u)
#define TV_MAX_NAME          128u

/* Concurrency and I/O defaults */
#define TV_WORKERS        4u
#define TV_QUEUE_CAPACITY 32u
#define TV_MATCH_REGION   (256u * 1024u)
#define TV_HASH_BATCH     128u
#define TV_PORT           8080u

/* On-disk binary format sizes (bytes) */
#define TV_SHA256_BYTES              32u
#define TV_REF_BYTES                 4u
#define TV_CHUNK_FILE_HEADER_BYTES   16u
#define TV_CHUNK_RECORD_HEADER_BYTES 48u
#define TV_CATALOG_FILE_HEADER_BYTES 16u
#define TV_CATALOG_EVENT_HDR_BYTES   28u
#define TV_CATALOG_CHECKSUM_BYTES    32u
#define TV_CATALOG_DELETE_BYTES      60u

typedef enum {
    TV_OPT_COST_DP = 0,
    TV_OPT_GREEDY = 1,
    TV_OPT_MAX_REUSE_DP = 2,
    TV_OPT_WHITESPACE_ONLY = 3,
    TV_OPT_FIXED_256 = 4
} TvOptMode;

typedef struct {
    uint32_t min_preferred;
    uint32_t target_chunk;
    uint32_t max_chunk;
    uint32_t min_pattern;
    size_t max_input;
    size_t max_index_bytes;
    size_t max_matches;
    uint32_t max_chunk_id;
    uint32_t max_doc_id;
    uint32_t max_versions;
    uint64_t max_total_refs;
    uint64_t max_catalog_bytes;
    uint32_t workers;
    uint32_t queue_capacity;
    size_t match_region;
    uint32_t hash_batch;
    uint16_t port;
    TvOptMode opt_mode;
    bool force_serial;
    bool use_mmap;
} TvConfig;

static inline TvConfig tv_default_config(void)
{
    TvConfig cfg = {
        .min_preferred = TV_MIN_PREFERRED,
        .target_chunk = TV_TARGET_CHUNK,
        .max_chunk = TV_MAX_CHUNK,
        .min_pattern = TV_MIN_PATTERN,
        .max_input = TV_MAX_INPUT,
        .max_index_bytes = TV_MAX_INDEX_BYTES,
        .max_matches = TV_MAX_MATCHES,
        .max_chunk_id = TV_MAX_CHUNK_ID,
        .max_doc_id = TV_MAX_DOC_ID,
        .max_versions = TV_MAX_VERSIONS,
        .max_total_refs = TV_MAX_TOTAL_REFS,
        .max_catalog_bytes = TV_MAX_CATALOG_BYTES,
        .workers = TV_WORKERS,
        .queue_capacity = TV_QUEUE_CAPACITY,
        .match_region = TV_MATCH_REGION,
        .hash_batch = TV_HASH_BATCH,
        .port = TV_PORT,
        .opt_mode = TV_OPT_COST_DP,
        .force_serial = false,
        .use_mmap = false
    };
    return cfg;
}

#endif /* TEXTVAULT_CONFIG_H */

