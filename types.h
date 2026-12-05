#ifndef TEXTVAULT_TYPES_H
#define TEXTVAULT_TYPES_H

#include "config.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* 0 is reserved as an invalid document/chunk ID (and marks new spans). */
typedef uint32_t ChunkId;
typedef uint32_t DocumentId;

typedef enum {
    TV_OK = 0,
    TV_ERR_INVALID = 1,
    TV_ERR_NOT_FOUND = 2,
    TV_ERR_CONFLICT = 3,
    TV_ERR_BUSY = 4,
    TV_ERR_TOO_LARGE = 5,
    TV_ERR_LIMIT = 6,
    TV_ERR_OOM = 7,
    TV_ERR_IO = 8,
    TV_ERR_CORRUPT = 9,
    TV_ERR_RECOVERY_REQUIRED = 10,
    TV_ERR_UNSUPPORTED = 11
} TvStatus;

static inline const char *tv_status_str(TvStatus st)
{
    switch (st) {
    case TV_OK:                    return "ok";
    case TV_ERR_INVALID:           return "invalid argument";
    case TV_ERR_NOT_FOUND:         return "not found";
    case TV_ERR_CONFLICT:          return "conflict";
    case TV_ERR_BUSY:              return "busy";
    case TV_ERR_TOO_LARGE:         return "input too large";
    case TV_ERR_LIMIT:             return "repository limit reached";
    case TV_ERR_OOM:               return "out of memory";
    case TV_ERR_IO:                return "i/o error";
    case TV_ERR_CORRUPT:           return "corrupt repository";
    case TV_ERR_RECOVERY_REQUIRED: return "recovery required";
    case TV_ERR_UNSUPPORTED:       return "unsupported";
    default:                       return "unknown error";
    }
}

/* Owned byte buffer. Caller frees with byte_buf_free(). */
typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} ByteBuf;

/* Physical and reference-count metadata for one chunk ID. */
typedef struct {
    uint64_t offset; /* Payload offset in chunks.dat */
    uint64_t refs;   /* Total occurrences across all active retained versions */
    uint32_t length; /* 1..TV_MAX_CHUNK */
    uint8_t digest[TV_SHA256_BYTES];
    bool present;    /* True if physically present in chunks.dat */
} ChunkMeta;

/* Planned or selected input span; chunk_id == 0 means newly staged bytes. */
typedef struct {
    uint32_t start;
    uint32_t length;
    ChunkId chunk_id;
} Span;

typedef struct {
    Span *items;
    size_t count;
    size_t capacity;
} SpanVec;

/* Candidate Aho-Corasick match in an input buffer. */
typedef struct {
    uint32_t start;
    uint32_t length;
    ChunkId id;
} Match;

typedef struct {
    Match *items;
    size_t count;
    size_t capacity;
} MatchVec;

/* Immutable snapshot of one document version. */
typedef struct {
    uint32_t number;
    uint64_t timestamp;
    uint64_t byte_length;
    uint8_t digest[TV_SHA256_BYTES];
    uint32_t count;
    ChunkId *chunks;
} Version;

/* Logical document slot indexed by DocumentId. */
typedef struct {
    DocumentId id;
    char *name;
    bool active;
    Version *versions;
    size_t version_count;
    size_t version_capacity;
} Document;

#endif /* TEXTVAULT_TYPES_H */

