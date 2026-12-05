#ifndef TEXTVAULT_QUEUE_H
#define TEXTVAULT_QUEUE_H

#include "types.h"
#include <stdbool.h>
#include <stddef.h>

/* Plain circular ring of pointer tasks (no locks; wrapped by os/thread_pool.c). */
typedef struct {
    void **items;
    size_t front;
    size_t rear;
    size_t count;
    size_t capacity;
} PtrRing;

TvStatus ptr_ring_init(PtrRing *r, size_t capacity);
void ptr_ring_destroy(PtrRing *r);
bool ptr_ring_empty(const PtrRing *r);
bool ptr_ring_full(const PtrRing *r);
TvStatus ptr_ring_push(PtrRing *r, void *item);
TvStatus ptr_ring_pop(PtrRing *r, void **out);

/* Index deque for BFS (growable) and monotonic DP window (fixed capacity). */
typedef struct {
    size_t *items;
    size_t front;
    size_t count;
    size_t capacity;
} IdxDeque;

TvStatus idx_deque_init(IdxDeque *d, size_t capacity);
void idx_deque_destroy(IdxDeque *d);
bool idx_deque_empty(const IdxDeque *d);
bool idx_deque_full(const IdxDeque *d);
TvStatus idx_deque_push_back(IdxDeque *d, size_t val);
TvStatus idx_deque_push_back_grow(IdxDeque *d, size_t val);
TvStatus idx_deque_pop_front(IdxDeque *d, size_t *out);
TvStatus idx_deque_pop_back(IdxDeque *d, size_t *out);
size_t idx_deque_front(const IdxDeque *d);
size_t idx_deque_back(const IdxDeque *d);

#endif /* TEXTVAULT_QUEUE_H */

