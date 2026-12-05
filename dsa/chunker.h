#ifndef TEXTVAULT_CHUNKER_H
#define TEXTVAULT_CHUNKER_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

/* Deterministic whitespace-aware chunker (bootstrap / no-match fallback). */
TvStatus chunk_initial(const uint8_t *data, size_t len, const TvConfig *cfg, SpanVec *out);

/* Fixed-size chunker baseline (for benchmark comparisons). */
TvStatus chunk_fixed(const uint8_t *data, size_t len, uint32_t block_size, SpanVec *out);

#endif /* TEXTVAULT_CHUNKER_H */

