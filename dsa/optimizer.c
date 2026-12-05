#include "dsa/optimizer.h"
#include "dsa/chunker.h"
#include "dsa/queue.h"
#include "dsa/vector.h"
#include <stdlib.h>

typedef struct {
    uint32_t length;
    ChunkId id; /* 0 = new span */
} Choice;

static TvStatus group_matches(size_t len, const MatchVec *matches,
                              int32_t **out_head, int32_t **out_next)
{
    *out_head = NULL;
    *out_next = NULL;
    if (len == 0) return TV_OK;

    int32_t *head = malloc(len * sizeof(int32_t));
    if (!head) return TV_ERR_OOM;
    for (size_t i = 0; i < len; ++i) head[i] = -1;

    int32_t *next = NULL;
    if (matches && matches->count > 0) {
        next = malloc(matches->count * sizeof(int32_t));
        if (!next) {
            free(head);
            return TV_ERR_OOM;
        }
        for (size_t m = 0; m < matches->count; ++m) {
            const Match *x = &matches->items[m];
            if (x->start >= len || x->length == 0 ||
                (size_t)x->start + x->length > len || x->id == 0) {
                free(head);
                free(next);
                return TV_ERR_INVALID;
            }
            next[m] = head[x->start];
            head[x->start] = (int32_t)m;
        }
    }

    *out_head = head;
    *out_next = next;
    return TV_OK;
}

static TvStatus emit_gap(const uint8_t *data, size_t gap_start, size_t gap_end,
                         const TvConfig *cfg, SpanVec *out)
{
    if (gap_start >= gap_end) return TV_OK;
    SpanVec gap_spans;
    span_vec_init(&gap_spans);
    TvStatus st = chunk_initial(data + gap_start, gap_end - gap_start, cfg, &gap_spans);
    if (st == TV_OK) {
        for (size_t i = 0; i < gap_spans.count; ++i) {
            Span s = gap_spans.items[i];
            s.start += (uint32_t)gap_start;
            st = span_vec_push(out, s);
            if (st != TV_OK) break;
        }
    }
    span_vec_free(&gap_spans);
    return st;
}

TvStatus optimize_greedy(const uint8_t *data, size_t len, const MatchVec *matches,
                         const TvConfig *cfg, SpanVec *out)
{
    if (!cfg || !out) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;
    if (len == 0) return TV_OK;

    if (!matches || matches->count == 0) {
        return chunk_initial(data, len, cfg, out);
    }

    int32_t *head = NULL;
    int32_t *next = NULL;
    TvStatus st = group_matches(len, matches, &head, &next);
    if (st != TV_OK) return st;

    size_t gap_start = 0;
    size_t i = 0;
    while (i < len) {
        bool found = false;
        Match best = {0};
        for (int32_t m = head[i]; m != -1; m = next[m]) {
            Match x = matches->items[m];
            if (!found || x.length > best.length ||
                (x.length == best.length && x.id < best.id)) {
                best = x;
                found = true;
            }
        }

        if (found) {
            st = emit_gap(data, gap_start, i, cfg, out);
            if (st != TV_OK) break;
            st = span_vec_push(out, (Span){ .start = (uint32_t)i, .length = best.length, .chunk_id = best.id });
            if (st != TV_OK) break;
            i += best.length;
            gap_start = i;
        } else {
            i++;
        }
    }

    if (st == TV_OK && gap_start < len) {
        st = emit_gap(data, gap_start, len, cfg, out);
    }

    free(head);
    free(next);
    return st;
}

TvStatus optimize_max_reuse_dp(size_t len, const MatchVec *matches,
                               const TvConfig *cfg, SpanVec *out)
{
    if (!cfg || !out || cfg->max_chunk == 0) return TV_ERR_INVALID;
    if (len == 0) return TV_OK;

    int32_t *head = NULL;
    int32_t *next = NULL;
    TvStatus st = group_matches(len, matches, &head, &next);
    if (st != TV_OK) return st;

    uint64_t *dp = calloc(len + 1u, sizeof(uint64_t));
    Choice *choice = calloc(len, sizeof(Choice));
    if (!dp || !choice) {
        free(dp);
        free(choice);
        free(head);
        free(next);
        return TV_ERR_OOM;
    }

    for (size_t i = len; i-- > 0;) {
        dp[i] = dp[i + 1u];
        choice[i] = (Choice){ .length = 1u, .id = 0 };

        for (int32_t m = head[i]; m != -1; m = next[m]) {
            Match x = matches->items[m];
            uint64_t val = (uint64_t)x.length + dp[i + x.length];
            if (val > dp[i] ||
                (val == dp[i] &&
                 (choice[i].id == 0 || x.length > choice[i].length ||
                  (x.length == choice[i].length && x.id < choice[i].id)))) {
                dp[i] = val;
                choice[i] = (Choice){ .length = x.length, .id = x.id };
            }
        }
    }

    /* Reconstruct spans, grouping consecutive skipped bytes into <= max_chunk. */
    size_t i = 0;
    while (i < len) {
        if (choice[i].id == 0) {
            size_t gap_start = i;
            while (i < len && choice[i].id == 0 && (i - gap_start) < cfg->max_chunk) {
                i++;
            }
            st = span_vec_push(out, (Span){
                .start = (uint32_t)gap_start,
                .length = (uint32_t)(i - gap_start),
                .chunk_id = 0
            });
            if (st != TV_OK) break;
        } else {
            Choice c = choice[i];
            st = span_vec_push(out, (Span){
                .start = (uint32_t)i,
                .length = c.length,
                .chunk_id = c.id
            });
            if (st != TV_OK) break;
            i += c.length;
        }
    }

    free(dp);
    free(choice);
    free(head);
    free(next);
    return st;
}

static bool prefer_match(Match cand, Choice cur)
{
    if (cur.id == 0) return true;
    if (cand.length != cur.length) return cand.length > cur.length;
    return cand.id < cur.id;
}

static TvStatus reconstruct_choices(size_t len, const Choice *choice, SpanVec *out)
{
    for (size_t i = 0; i < len;) {
        Choice c = choice[i];
        TvStatus st = span_vec_push(out, (Span){
            .start = (uint32_t)i,
            .length = c.length,
            .chunk_id = c.id
        });
        if (st != TV_OK) return st;
        i += c.length;
    }
    return TV_OK;
}

TvStatus optimize_cost(size_t len, const MatchVec *matches,
                       const TvConfig *cfg, SpanVec *out, uint64_t *out_cost)
{
    if (!cfg || !out || cfg->max_chunk == 0) return TV_ERR_INVALID;
    if (out_cost) *out_cost = 0;
    if (len == 0) return TV_OK;

    int32_t *head = NULL;
    int32_t *next = NULL;
    TvStatus st = group_matches(len, matches, &head, &next);
    if (st != TV_OK) return st;

    uint64_t *dp = calloc(len + 1u, sizeof(uint64_t));
    Choice *choice = calloc(len, sizeof(Choice));
    IdxDeque dq;
    bool dq_init = false;
    if (!dp || !choice) {
        st = TV_ERR_OOM;
        goto cleanup;
    }

    st = idx_deque_init(&dq, (size_t)cfg->max_chunk + 1u);
    if (st != TV_OK) goto cleanup;
    dq_init = true;

    const uint64_t H = TV_CHUNK_RECORD_HEADER_BYTES;
    const uint64_t R = TV_REF_BYTES;

    dp[len] = 0;
    for (size_t i = len; i-- > 0;) {
        size_t j = i + 1u;
        size_t last = i + cfg->max_chunk;
        if (last > len) last = len;

        while (!idx_deque_empty(&dq) && idx_deque_front(&dq) > last) {
            idx_deque_pop_front(&dq, NULL);
        }
        uint64_t val_j = dp[j] + (uint64_t)j;
        while (!idx_deque_empty(&dq)) {
            size_t k = idx_deque_back(&dq);
            if (dp[k] + (uint64_t)k <= val_j) break;
            idx_deque_pop_back(&dq, NULL);
        }
        st = idx_deque_push_back(&dq, j);
        if (st != TV_OK) goto cleanup;

        j = idx_deque_front(&dq);
        dp[i] = H + R + (uint64_t)(j - i) + dp[j];
        choice[i] = (Choice){ .length = (uint32_t)(j - i), .id = 0 };

        for (int32_t m = head[i]; m != -1; m = next[m]) {
            Match x = matches->items[m];
            uint64_t cost = R + dp[i + x.length];
            if (cost < dp[i] || (cost == dp[i] && prefer_match(x, choice[i]))) {
                dp[i] = cost;
                choice[i] = (Choice){ .length = x.length, .id = x.id };
            }
        }
    }

    if (out_cost) *out_cost = dp[0];
    st = reconstruct_choices(len, choice, out);

cleanup:
    if (dq_init) idx_deque_destroy(&dq);
    free(dp);
    free(choice);
    free(head);
    free(next);
    return st;
}

TvStatus optimize_cost_brute(size_t len, const MatchVec *matches,
                             const TvConfig *cfg, SpanVec *out, uint64_t *out_cost)
{
    if (!cfg || !out || cfg->max_chunk == 0) return TV_ERR_INVALID;
    if (out_cost) *out_cost = 0;
    if (len == 0) return TV_OK;

    int32_t *head = NULL;
    int32_t *next = NULL;
    TvStatus st = group_matches(len, matches, &head, &next);
    if (st != TV_OK) return st;

    uint64_t *dp = calloc(len + 1u, sizeof(uint64_t));
    Choice *choice = calloc(len, sizeof(Choice));
    if (!dp || !choice) {
        st = TV_ERR_OOM;
        goto cleanup;
    }

    const uint64_t H = TV_CHUNK_RECORD_HEADER_BYTES;
    const uint64_t R = TV_REF_BYTES;

    dp[len] = 0;
    for (size_t i = len; i-- > 0;) {
        size_t last = i + cfg->max_chunk;
        if (last > len) last = len;

        uint64_t best_cost = UINT64_MAX;
        Choice best_choice = {0};

        /* Enumerate all new spans 1..max_chunk; prefer larger j on tie. */
        for (size_t j = last; j > i; --j) {
            uint64_t cost = H + R + (uint64_t)(j - i) + dp[j];
            if (cost < best_cost) {
                best_cost = cost;
                best_choice = (Choice){ .length = (uint32_t)(j - i), .id = 0 };
            }
        }

        for (int32_t m = head[i]; m != -1; m = next[m]) {
            Match x = matches->items[m];
            uint64_t cost = R + dp[i + x.length];
            if (cost < best_cost || (cost == best_cost && prefer_match(x, best_choice))) {
                best_cost = cost;
                best_choice = (Choice){ .length = x.length, .id = x.id };
            }
        }

        dp[i] = best_cost;
        choice[i] = best_choice;
    }

    if (out_cost) *out_cost = dp[0];
    st = reconstruct_choices(len, choice, out);

cleanup:
    free(dp);
    free(choice);
    free(head);
    free(next);
    return st;
}
