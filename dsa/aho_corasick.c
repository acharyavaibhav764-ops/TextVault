#include "dsa/aho_corasick.h"
#include "dsa/queue.h"
#include "dsa/vector.h"
#include <stdlib.h>
#include <string.h>

static int32_t child_of(const Automaton *ac, int32_t state, uint8_t byte)
{
    for (int32_t e = ac->nodes[state].first_edge; e != -1; e = ac->edges[e].next) {
        if (ac->edges[e].byte == byte) {
            return ac->edges[e].child;
        }
    }
    return -1;
}

TvStatus ac_init(Automaton *ac)
{
    if (!ac) return TV_ERR_INVALID;
    memset(ac, 0, sizeof(*ac));

    TvStatus st = reserve_array((void **)&ac->nodes, &ac->node_capacity, 16u, sizeof(AcNode));
    if (st != TV_OK) return st;

    ac->nodes[0] = (AcNode){
        .first_edge = -1,
        .failure = 0,
        .output = -1,
        .terminal_id = 0,
        .terminal_length = 0
    };
    ac->node_count = 1u;
    return TV_OK;
}

void ac_destroy(Automaton *ac)
{
    if (!ac) return;
    free(ac->nodes);
    free(ac->edges);
    memset(ac, 0, sizeof(*ac));
}

TvStatus ac_insert(Automaton *ac, const uint8_t *data, uint32_t len, ChunkId id)
{
    if (!ac || !ac->nodes || !data || len == 0 || id == 0) return TV_ERR_INVALID;

    int32_t state = 0;
    for (uint32_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        int32_t next = child_of(ac, state, b);
        if (next == -1) {
            if (ac->node_count >= (size_t)INT32_MAX || ac->edge_count >= (size_t)INT32_MAX) {
                return TV_ERR_LIMIT;
            }
            TvStatus st = reserve_array((void **)&ac->nodes, &ac->node_capacity,
                                        ac->node_count + 1u, sizeof(AcNode));
            if (st != TV_OK) return st;
            st = reserve_array((void **)&ac->edges, &ac->edge_capacity,
                               ac->edge_count + 1u, sizeof(AcEdge));
            if (st != TV_OK) return st;

            int32_t new_state = (int32_t)ac->node_count++;
            ac->nodes[new_state] = (AcNode){
                .first_edge = -1,
                .failure = 0,
                .output = -1,
                .terminal_id = 0,
                .terminal_length = 0
            };

            int32_t new_edge = (int32_t)ac->edge_count++;
            ac->edges[new_edge] = (AcEdge){
                .child = new_state,
                .next = ac->nodes[state].first_edge,
                .byte = b
            };
            ac->nodes[state].first_edge = new_edge;
            next = new_state;
        }
        state = next;
    }

    if (ac->nodes[state].terminal_id == 0) {
        ac->nodes[state].terminal_id = id;
        ac->nodes[state].terminal_length = len;
        ac->pattern_count++;
        if (len > ac->max_pattern_length) {
            ac->max_pattern_length = len;
        }
    }
    return TV_OK;
}

TvStatus ac_build(Automaton *ac)
{
    if (!ac || !ac->nodes) return TV_ERR_INVALID;

    IdxDeque q;
    TvStatus st = idx_deque_init(&q, 64u);
    if (st != TV_OK) return st;

    /* Root children have failure = 0 and output = -1. */
    for (int32_t e = ac->nodes[0].first_edge; e != -1; e = ac->edges[e].next) {
        int32_t child = ac->edges[e].child;
        ac->nodes[child].failure = 0;
        ac->nodes[child].output = -1;
        st = idx_deque_push_back_grow(&q, (size_t)child);
        if (st != TV_OK) {
            idx_deque_destroy(&q);
            return st;
        }
    }

    while (!idx_deque_empty(&q)) {
        size_t v_sz = 0;
        idx_deque_pop_front(&q, &v_sz);
        int32_t v = (int32_t)v_sz;

        for (int32_t e = ac->nodes[v].first_edge; e != -1; e = ac->edges[e].next) {
            uint8_t b = ac->edges[e].byte;
            int32_t u = ac->edges[e].child;

            int32_t f = ac->nodes[v].failure;
            int32_t t = child_of(ac, f, b);
            while (f != 0 && t == -1) {
                f = ac->nodes[f].failure;
                t = child_of(ac, f, b);
            }
            f = (t == -1) ? 0 : t;
            ac->nodes[u].failure = f;
            ac->nodes[u].output = ac->nodes[f].terminal_id ? f : ac->nodes[f].output;

            st = idx_deque_push_back_grow(&q, (size_t)u);
            if (st != TV_OK) {
                idx_deque_destroy(&q);
                return st;
            }
        }
    }

    idx_deque_destroy(&q);
    return TV_OK;
}

TvStatus ac_scan_region(const Automaton *ac, const uint8_t *data, size_t len,
                        size_t owned_begin, size_t owned_end,
                        MatchSink sink, void *ctx)
{
    if (!ac || !sink) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;
    if (ac->pattern_count == 0 || owned_begin >= owned_end || owned_begin >= len) {
        return TV_OK;
    }

    if (owned_end > len) owned_end = len;
    size_t overlap = (ac->max_pattern_length > 0) ? (size_t)(ac->max_pattern_length - 1u) : 0u;
    size_t scan_end = (overlap > len - owned_end) ? len : (owned_end + overlap);

    int32_t state = 0;
    for (size_t pos = owned_begin; pos < scan_end; ++pos) {
        uint8_t c = data[pos];
        int32_t next = child_of(ac, state, c);
        while (state != 0 && next == -1) {
            state = ac->nodes[state].failure;
            next = child_of(ac, state, c);
        }
        state = (next == -1) ? 0 : next;

        int32_t out = ac->nodes[state].terminal_id ? state : ac->nodes[state].output;
        while (out != -1) {
            uint32_t L = ac->nodes[out].terminal_length;
            size_t start = pos + 1u - L;
            /* Accept only matches whose start falls in this task's owned region. */
            if (start >= owned_begin && start < owned_end) {
                Match m = {
                    .start = (uint32_t)start,
                    .length = L,
                    .id = ac->nodes[out].terminal_id
                };
                TvStatus st = sink(m, ctx);
                if (st != TV_OK) return st;
            }
            out = ac->nodes[out].output;
        }
    }

    return TV_OK;
}

