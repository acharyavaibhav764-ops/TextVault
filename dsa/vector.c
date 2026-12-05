#include "dsa/vector.h"
#include <stdlib.h>
#include <string.h>

TvStatus reserve_array(void **p, size_t *capacity, size_t need, size_t element_size)
{
    if (!p || !capacity || element_size == 0) {
        return TV_ERR_INVALID;
    }
    if (need <= *capacity) {
        return TV_OK;
    }
    if (need > SIZE_MAX / element_size) {
        return TV_ERR_OOM;
    }

    size_t new_cap = (*capacity == 0) ? 16u : *capacity;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u) {
            new_cap = need;
            break;
        }
        new_cap *= 2u;
    }
    if (new_cap > SIZE_MAX / element_size) {
        return TV_ERR_OOM;
    }

    void *next = realloc(*p, new_cap * element_size);
    if (!next) {
        return TV_ERR_OOM;
    }
    *p = next;
    *capacity = new_cap;
    return TV_OK;
}

void byte_buf_init(ByteBuf *buf)
{
    if (!buf) return;
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

TvStatus byte_buf_reserve(ByteBuf *buf, size_t need)
{
    if (!buf) return TV_ERR_INVALID;
    return reserve_array((void **)&buf->data, &buf->cap, need, 1u);
}

TvStatus byte_buf_append(ByteBuf *buf, const uint8_t *data, size_t len)
{
    if (!buf) return TV_ERR_INVALID;
    if (len == 0) return TV_OK;
    if (!data) return TV_ERR_INVALID;
    if (len > SIZE_MAX - buf->len) return TV_ERR_OOM;

    TvStatus st = byte_buf_reserve(buf, buf->len + len);
    if (st != TV_OK) return st;

    memcpy(buf->data + buf->len, data, len);
    buf->len += len;
    return TV_OK;
}

void byte_buf_free(ByteBuf *buf)
{
    if (!buf) return;
    free(buf->data);
    buf->data = NULL;
    buf->len = 0;
    buf->cap = 0;
}

void span_vec_init(SpanVec *vec)
{
    if (!vec) return;
    vec->items = NULL;
    vec->count = 0;
    vec->capacity = 0;
}

TvStatus span_vec_reserve(SpanVec *vec, size_t need)
{
    if (!vec) return TV_ERR_INVALID;
    return reserve_array((void **)&vec->items, &vec->capacity, need, sizeof(Span));
}

TvStatus span_vec_push(SpanVec *vec, Span span)
{
    if (!vec) return TV_ERR_INVALID;
    if (vec->count == SIZE_MAX) return TV_ERR_OOM;
    TvStatus st = span_vec_reserve(vec, vec->count + 1u);
    if (st != TV_OK) return st;
    vec->items[vec->count++] = span;
    return TV_OK;
}

void span_vec_free(SpanVec *vec)
{
    if (!vec) return;
    free(vec->items);
    vec->items = NULL;
    vec->count = 0;
    vec->capacity = 0;
}

void match_vec_init(MatchVec *vec)
{
    if (!vec) return;
    vec->items = NULL;
    vec->count = 0;
    vec->capacity = 0;
}

TvStatus match_vec_reserve(MatchVec *vec, size_t need)
{
    if (!vec) return TV_ERR_INVALID;
    return reserve_array((void **)&vec->items, &vec->capacity, need, sizeof(Match));
}

TvStatus match_vec_push(MatchVec *vec, Match m)
{
    if (!vec) return TV_ERR_INVALID;
    if (vec->count == SIZE_MAX) return TV_ERR_OOM;
    TvStatus st = match_vec_reserve(vec, vec->count + 1u);
    if (st != TV_OK) return st;
    vec->items[vec->count++] = m;
    return TV_OK;
}

void match_vec_free(MatchVec *vec)
{
    if (!vec) return;
    free(vec->items);
    vec->items = NULL;
    vec->count = 0;
    vec->capacity = 0;
}

