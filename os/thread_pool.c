#include "os/thread_pool.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static PoolTask g_stop_sentinel = { .fn = NULL, .arg = NULL };

static int sem_wait_retry(sem_t *sem)
{
    while (sem_wait(sem) < 0) {
        if (errno == EINTR) continue;
        return -1;
    }
    return 0;
}

static void *worker_main(void *arg)
{
    ThreadPool *pool = (ThreadPool *)arg;
    for (;;) {
        if (sem_wait_retry(&pool->full) != 0) break;

        pthread_mutex_lock(&pool->queue_lock);
        void *raw = NULL;
        TvStatus st = ptr_ring_pop(&pool->queue, &raw);
        pthread_mutex_unlock(&pool->queue_lock);
        sem_post(&pool->empty);

        if (st != TV_OK) continue;
        PoolTask *task = (PoolTask *)raw;
        if (task == &g_stop_sentinel) {
            break;
        }

        if (task->fn) {
            task->fn(task->arg);
        }

        pthread_mutex_lock(&pool->done_lock);
        if (pool->pending > 0) {
            pool->pending--;
            if (pool->pending == 0) {
                pthread_cond_signal(&pool->done_cv);
            }
        }
        pthread_mutex_unlock(&pool->done_lock);
    }
    return NULL;
}

TvStatus pool_init(ThreadPool *pool, size_t worker_count, size_t queue_capacity)
{
    if (!pool || worker_count == 0 || queue_capacity == 0) return TV_ERR_INVALID;
    memset(pool, 0, sizeof(*pool));

    if (ptr_ring_init(&pool->queue, queue_capacity) != TV_OK) return TV_ERR_OOM;

    bool ql_init = false, dl_init = false, cv_init = false, emp_init = false, full_init = false;
    if (pthread_mutex_init(&pool->queue_lock, NULL) != 0) goto fail;
    ql_init = true;
    if (pthread_mutex_init(&pool->done_lock, NULL) != 0) goto fail;
    dl_init = true;
    if (pthread_cond_init(&pool->done_cv, NULL) != 0) goto fail;
    cv_init = true;
    if (sem_init(&pool->empty, 0, (unsigned int)queue_capacity) != 0) goto fail;
    emp_init = true;
    if (sem_init(&pool->full, 0, 0) != 0) goto fail;
    full_init = true;

    pool->threads = calloc(worker_count, sizeof(pthread_t));
    if (!pool->threads) goto fail;

    for (size_t i = 0; i < worker_count; ++i) {
        if (pthread_create(&pool->threads[i], NULL, worker_main, pool) != 0) {
            pool->worker_count = i;
            pool->initialized = true;
            pool_destroy(pool);
            return TV_ERR_IO;
        }
    }

    pool->worker_count = worker_count;
    pool->initialized = true;
    return TV_OK;

fail:
    free(pool->threads);
    if (full_init) sem_destroy(&pool->full);
    if (emp_init) sem_destroy(&pool->empty);
    if (cv_init) pthread_cond_destroy(&pool->done_cv);
    if (dl_init) pthread_mutex_destroy(&pool->done_lock);
    if (ql_init) pthread_mutex_destroy(&pool->queue_lock);
    ptr_ring_destroy(&pool->queue);
    memset(pool, 0, sizeof(*pool));
    return TV_ERR_IO;
}

TvStatus pool_run(ThreadPool *pool, PoolTask *tasks, size_t count)
{
    if (!pool || !pool->initialized) return TV_ERR_INVALID;
    if (count == 0) return TV_OK;
    if (!tasks) return TV_ERR_INVALID;

    pthread_mutex_lock(&pool->done_lock);
    pool->pending = count;
    pthread_mutex_unlock(&pool->done_lock);

    size_t submitted = 0;
    TvStatus err = TV_OK;
    for (size_t i = 0; i < count; ++i) {
        if (sem_wait_retry(&pool->empty) != 0) {
            err = TV_ERR_IO;
            break;
        }
        pthread_mutex_lock(&pool->queue_lock);
        TvStatus pst = ptr_ring_push(&pool->queue, &tasks[i]);
        if (pool->queue.count > pool->max_occupancy) {
            pool->max_occupancy = pool->queue.count;
        }
        pthread_mutex_unlock(&pool->queue_lock);
        if (pst != TV_OK) {
            sem_post(&pool->empty);
            err = pst;
            break;
        }
        sem_post(&pool->full);
        submitted++;
    }

    pthread_mutex_lock(&pool->done_lock);
    if (submitted < count) {
        size_t unsubmitted = count - submitted;
        pool->pending = (pool->pending >= unsubmitted) ? (pool->pending - unsubmitted) : 0;
    }
    while (pool->pending != 0) {
        pthread_cond_wait(&pool->done_cv, &pool->done_lock);
    }
    pthread_mutex_unlock(&pool->done_lock);
    return err;
}

void pool_destroy(ThreadPool *pool)
{
    if (!pool || !pool->initialized) return;

    for (size_t i = 0; i < pool->worker_count; ++i) {
        if (sem_wait_retry(&pool->empty) != 0) break;
        pthread_mutex_lock(&pool->queue_lock);
        ptr_ring_push(&pool->queue, &g_stop_sentinel);
        pthread_mutex_unlock(&pool->queue_lock);
        sem_post(&pool->full);
    }

    for (size_t i = 0; i < pool->worker_count; ++i) {
        pthread_join(pool->threads[i], NULL);
    }

    free(pool->threads);
    sem_destroy(&pool->full);
    sem_destroy(&pool->empty);
    pthread_cond_destroy(&pool->done_cv);
    pthread_mutex_destroy(&pool->done_lock);
    pthread_mutex_destroy(&pool->queue_lock);
    ptr_ring_destroy(&pool->queue);
    memset(pool, 0, sizeof(*pool));
}

