#ifndef TEXTVAULT_VECTOR_H
#define TEXTVAULT_VECTOR_H

#include "types.h"
#include <stddef.h>

/* Checked array growth: ensures *capacity >= need elements of element_size. */
TvStatus reserve_array(void **p, size_t *capacity, size_t need, size_t element_size);

void byte_buf_init(ByteBuf *buf);
TvStatus byte_buf_reserve(ByteBuf *buf, size_t need);
TvStatus byte_buf_append(ByteBuf *buf, const uint8_t *data, size_t len);
void byte_buf_free(ByteBuf *buf);

void span_vec_init(SpanVec *vec);
TvStatus span_vec_reserve(SpanVec *vec, size_t need);
TvStatus span_vec_push(SpanVec *vec, Span span);
void span_vec_free(SpanVec *vec);

void match_vec_init(MatchVec *vec);
TvStatus match_vec_reserve(MatchVec *vec, size_t need);
TvStatus match_vec_push(MatchVec *vec, Match m);
void match_vec_free(MatchVec *vec);

#endif /* TEXTVAULT_VECTOR_H */

