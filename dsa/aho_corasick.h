#ifndef TEXTVAULT_AHO_CORASICK_H
#define TEXTVAULT_AHO_CORASICK_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int32_t first_edge;
    int32_t failure;
    int32_t output;
    ChunkId terminal_id;
    uint32_t terminal_length;
} AcNode;

typedef struct {
    int32_t child;
    int32_t next;
    uint8_t byte;
} AcEdge;

typedef struct {
    AcNode *nodes;
    AcEdge *edges;
    size_t node_count;
    size_t node_capacity;
    size_t edge_count;
    size_t edge_capacity;
    uint32_t max_pattern_length;
    size_t pattern_count;
} Automaton;

typedef TvStatus (*MatchSink)(Match m, void *ctx);

TvStatus ac_init(Automaton *ac);
void ac_destroy(Automaton *ac);

/* Insert a non-empty pattern with nonzero ChunkId in ascending ID order. */
TvStatus ac_insert(Automaton *ac, const uint8_t *data, uint32_t len, ChunkId id);

/* Build failure and output links via BFS. */
TvStatus ac_build(Automaton *ac);

/* Scan [owned_begin, min(len, owned_end + max_pattern_length - 1)) and emit
 * matches whose start offset falls in [owned_begin, owned_end). */
TvStatus ac_scan_region(const Automaton *ac, const uint8_t *data, size_t len,
                        size_t owned_begin, size_t owned_end,
                        MatchSink sink, void *ctx);

#endif /* TEXTVAULT_AHO_CORASICK_H */

