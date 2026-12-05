#include "dsa/queue.h"
#include <stdlib.h>
#include <string.h>

TvStatus ptr_ring_init(PtrRing *r, size_t capacity)
{
    if (!r || capacity == 0) return TV_ERR_INVALID;
    if (capacity > SIZE_MAX / sizeof(void *)) return TV_ERR_OOM;

    r->items = malloc(capacity * sizeof(void *));
    if (!r->items) return TV_ERR_OOM;

    r->front = 0;
    r->rear = 0;
    r->count = 0;
    r->capacity = capacity;
    return TV_OK;
}

void ptr_ring_destroy(PtrRing *r)
{
    if (!r) return;
    free(r->items);
    r->items = NULL;
    r->front = 0;
    r->rear = 0;
    r->count = 0;
    r->capacity = 0;
}

bool ptr_ring_empty(const PtrRing *r)
{
    return !r || r->count == 0;
}

bool ptr_ring_full(const PtrRing *r)
{
    return r && r->count == r->capacity;
}

TvStatus ptr_ring_push(PtrRing *r, void *item)
{
    if (!r || !r->items) return TV_ERR_INVALID;
    if (r->count == r->capacity) return TV_ERR_LIMIT;

    r->items[r->rear] = item;
    r->rear = (r->rear + 1u) % r->capacity;
    r->count++;
    return TV_OK;
}

TvStatus ptr_ring_pop(PtrRing *r, void **out)
{
    if (!r || !r->items || !out) return TV_ERR_INVALID;
    if (r->count == 0) return TV_ERR_NOT_FOUND;

    *out = r->items[r->front];
    r->front = (r->front + 1u) % r->capacity;
    r->count--;
    return TV_OK;
}

TvStatus idx_deque_init(IdxDeque *d, size_t capacity)
{
    if (!d || capacity == 0) return TV_ERR_INVALID;
    if (capacity > SIZE_MAX / sizeof(size_t)) return TV_ERR_OOM;

    d->items = malloc(capacity * sizeof(size_t));
    if (!d->items) return TV_ERR_OOM;

    d->front = 0;
    d->count = 0;
    d->capacity = capacity;
    return TV_OK;
}

void idx_deque_destroy(IdxDeque *d)
{
    if (!d) return;
    free(d->items);
    d->items = NULL;
    d->front = 0;
    d->count = 0;
    d->capacity = 0;
}

bool idx_deque_empty(const IdxDeque *d)
{
    return !d || d->count == 0;
}

bool idx_deque_full(const IdxDeque *d)
{
    return d && d->count == d->capacity;
}

TvStatus idx_deque_push_back(IdxDeque *d, size_t val)
{
    if (!d || !d->items) return TV_ERR_INVALID;
    if (d->count == d->capacity) return TV_ERR_LIMIT;

    size_t rear = (d->front + d->count) % d->capacity;
    d->items[rear] = val;
    d->count++;
    return TV_OK;
}

TvStatus idx_deque_push_back_grow(IdxDeque *d, size_t val)
{
    if (!d || !d->items) return TV_ERR_INVALID;
    if (d->count == d->capacity) {
        if (d->capacity > SIZE_MAX / 2u) return TV_ERR_OOM;
        size_t new_cap = d->capacity * 2u;
        if (new_cap > SIZE_MAX / sizeof(size_t)) return TV_ERR_OOM;

        size_t *next = malloc(new_cap * sizeof(size_t));
        if (!next) return TV_ERR_OOM;

        /* Linearize wraparound elements into new buffer starting at 0. */
        size_t first_part = d->capacity - d->front;
        if (first_part > d->count) first_part = d->count;
        memcpy(next, d->items + d->front, first_part * sizeof(size_t));
        if (d->count > first_part) {
            memcpy(next + first_part, d->items, (d->count - first_part) * sizeof(size_t));
        }
        free(d->items);
        d->items = next;
        d->front = 0;
        d->capacity = new_cap;
    }
    return idx_deque_push_back(d, val);
}

TvStatus idx_deque_pop_front(IdxDeque *d, size_t *out)
{
    if (!d || !d->items) return TV_ERR_INVALID;
    if (d->count == 0) return TV_ERR_NOT_FOUND;

    if (out) *out = d->items[d->front];
    d->front = (d->front + 1u) % d->capacity;
    d->count--;
    return TV_OK;
}

TvStatus idx_deque_pop_back(IdxDeque *d, size_t *out)
{
    if (!d || !d->items) return TV_ERR_INVALID;
    if (d->count == 0) return TV_ERR_NOT_FOUND;

    size_t back_idx = (d->front + d->count - 1u) % d->capacity;
    if (out) *out = d->items[back_idx];
    d->count--;
    return TV_OK;
}

size_t idx_deque_front(const IdxDeque *d)
{
    return d->items[d->front];
}

size_t idx_deque_back(const IdxDeque *d)
{
    size_t back_idx = (d->front + d->count - 1u) % d->capacity;
    return d->items[back_idx];
}

