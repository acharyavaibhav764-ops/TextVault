#ifndef TEXTVAULT_OPTIMIZER_H
#define TEXTVAULT_OPTIMIZER_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

/* Greedy baseline: at each position pick longest match (tie by smaller ID);
 * split uncovered gaps using chunk_initial(). */
TvStatus optimize_greedy(const uint8_t *data, size_t len, const MatchVec *matches,
                         const TvConfig *cfg, SpanVec *out);

/* Teaching baseline: maximize reused bytes regardless of metadata overhead. */
TvStatus optimize_max_reuse_dp(size_t len, const MatchVec *matches,
                               const TvConfig *cfg, SpanVec *out);

/* Final O(n + z) monotonic-deque storage-cost DP optimizer (H=48, R=4). */
TvStatus optimize_cost(size_t len, const MatchVec *matches,
                       const TvConfig *cfg, SpanVec *out, uint64_t *out_cost);

/* Brute-force O(n * MAX + z) cost DP oracle for testing optimize_cost(). */
TvStatus optimize_cost_brute(size_t len, const MatchVec *matches,
                             const TvConfig *cfg, SpanVec *out, uint64_t *out_cost);

#endif /* TEXTVAULT_OPTIMIZER_H */
