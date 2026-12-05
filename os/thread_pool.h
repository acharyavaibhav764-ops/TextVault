#ifndef TEXTVAULT_THREAD_POOL_H
#define TEXTVAULT_THREAD_POOL_H

#include "dsa/queue.h"
#include "types.h"
#include <pthread.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stddef.h>

typedef void (*PoolTaskFn)(void *arg);

typedef struct {
    PoolTaskFn fn;
    void *arg;
} PoolTask;

typedef struct {
    PtrRing queue;
    pthread_mutex_t queue_lock;
    sem_t empty;
    sem_t full;
    pthread_mutex_t done_lock;
    pthread_cond_t done_cv;
    size_t pending;
    size_t max_occupancy;
    pthread_t *threads;
    size_t worker_count;
    bool initialized;
} ThreadPool;

TvStatus pool_init(ThreadPool *pool, size_t worker_count, size_t queue_capacity);
TvStatus pool_run(ThreadPool *pool, PoolTask *tasks, size_t count);
void pool_destroy(ThreadPool *pool);

#endif /* TEXTVAULT_THREAD_POOL_H */

