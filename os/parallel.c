#include "os/parallel.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const Automaton *ac;
    const uint8_t *data;
    size_t len;
    size_t owned_begin;
    size_t owned_end;
    size_t max_matches;
    _Atomic size_t *shared_count;
    _Atomic bool *cancel_flag;
    MatchVec local_matches;
    TvStatus status;
} MatchTask;

static TvStatus parallel_match_sink(Match m, void *ctx)
{
    MatchTask *t = (MatchTask *)ctx;
    if (atomic_load_explicit(t->cancel_flag, memory_order_relaxed)) {
        return TV_ERR_LIMIT;
    }
    size_t prev = atomic_fetch_add_explicit(t->shared_count, 1u, memory_order_relaxed);
    if (prev >= t->max_matches) {
        atomic_store_explicit(t->cancel_flag, true, memory_order_relaxed);
        return TV_ERR_LIMIT;
    }
    return match_vec_push(&t->local_matches, m);
}

static void match_worker(void *arg)
{
    MatchTask *t = (MatchTask *)arg;
    t->status = ac_scan_region(t->ac, t->data, t->len, t->owned_begin,
                               t->owned_end, parallel_match_sink, t);
}

TvStatus parallel_match(ThreadPool *pool, const Automaton *ac,
                        const uint8_t *data, size_t len,
                        size_t region_size, size_t max_matches,
                        bool force_serial, MatchVec *out,
                        size_t *out_task_count)
{
    if (!ac || !out) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;
    if (out_task_count) *out_task_count = 0;
    if (len == 0 || ac->pattern_count == 0) return TV_OK;
    if (region_size == 0) region_size = TV_MATCH_REGION;

    if (force_serial || !pool || pool->worker_count <= 1 || len <= region_size) {
        _Atomic size_t cnt = 0;
        _Atomic bool cancel = false;
        MatchTask single = {
            .ac = ac,
            .data = data,
            .len = len,
            .owned_begin = 0,
            .owned_end = len,
            .max_matches = max_matches,
            .shared_count = &cnt,
            .cancel_flag = &cancel,
            .status = TV_OK
        };
        match_vec_init(&single.local_matches);
        match_worker(&single);
        if (out_task_count) *out_task_count = 1u;
        if (single.status == TV_OK) {
            *out = single.local_matches;
            return TV_OK;
        }
        match_vec_free(&single.local_matches);
        return single.status;
    }

    size_t num_regions = (len + region_size - 1u) / region_size;
    MatchTask *tasks = calloc(num_regions, sizeof(MatchTask));
    PoolTask *ptasks = calloc(num_regions, sizeof(PoolTask));
    if (!tasks || !ptasks) {
        free(tasks);
        free(ptasks);
        return TV_ERR_OOM;
    }

    _Atomic size_t shared_cnt = 0;
    _Atomic bool cancel = false;
    for (size_t i = 0; i < num_regions; ++i) {
        size_t begin = i * region_size;
        size_t end = begin + region_size;
        if (end > len) end = len;
        tasks[i] = (MatchTask){
            .ac = ac,
            .data = data,
            .len = len,
            .owned_begin = begin,
            .owned_end = end,
            .max_matches = max_matches,
            .shared_count = &shared_cnt,
            .cancel_flag = &cancel,
            .status = TV_OK
        };
        match_vec_init(&tasks[i].local_matches);
        ptasks[i] = (PoolTask){ .fn = match_worker, .arg = &tasks[i] };
    }

    TvStatus st = pool_run(pool, ptasks, num_regions);
    if (out_task_count) *out_task_count = num_regions;

    size_t total_matches = 0;
    for (size_t i = 0; i < num_regions; ++i) {
        if (st == TV_OK && tasks[i].status != TV_OK) st = tasks[i].status;
        total_matches += tasks[i].local_matches.count;
    }

    if (st == TV_OK) {
        st = match_vec_reserve(out, out->count + total_matches);
    }
    if (st == TV_OK) {
        for (size_t i = 0; i < num_regions; ++i) {
            for (size_t k = 0; k < tasks[i].local_matches.count; ++k) {
                st = match_vec_push(out, tasks[i].local_matches.items[k]);
                if (st != TV_OK) break;
            }
            if (st != TV_OK) break;
        }
    }

    for (size_t i = 0; i < num_regions; ++i) {
        match_vec_free(&tasks[i].local_matches);
    }
    free(ptasks);
    free(tasks);
    return st;
}

typedef struct {
    const ChunkStore *store;
    const ChunkTable *ct;
    const HashTable *ht;
    const uint8_t *data;
    const SpanVec *plan;
    const size_t *indices;
    size_t count;
    HashVerifyResult *results;
} HashBatchTask;

static void hash_batch_worker(void *arg)
{
    HashBatchTask *t = (HashBatchTask *)arg;
    Sha256Ctx *ctx = sha256_ctx_new();
    if (!ctx) {
        for (size_t i = 0; i < t->count; ++i) {
            t->results[t->indices[i]].status = TV_ERR_OOM;
        }
        return;
    }

    uint8_t cand_buf[TV_MAX_CHUNK];
    for (size_t i = 0; i < t->count; ++i) {
        size_t plan_idx = t->indices[i];
        const Span *s = &t->plan->items[plan_idx];
        HashVerifyResult *res = &t->results[plan_idx];
        res->committed_id = 0;

        if (sha256_ctx_hash(ctx, t->data + s->start, s->length, res->digest) != 0) {
            res->status = TV_ERR_IO;
            continue;
        }

        TvStatus st = TV_OK;
        for (const HashEntry *he = ht_find_head(t->ht, res->digest, s->length);
             he != NULL; he = ht_find_next(he, res->digest, s->length)) {
            const ChunkMeta *m = chunk_table_get(t->ct, he->value_id);
            if (!m || m->length != s->length) continue;
            st = store_read(t->store, m, cand_buf, s->length);
            if (st != TV_OK) break;
            if (memcmp(cand_buf, t->data + s->start, s->length) == 0) {
                res->committed_id = he->value_id;
                break;
            }
        }
        res->status = st;
    }

    sha256_ctx_free(ctx);
}

TvStatus parallel_hash_verify(ThreadPool *pool, const ChunkStore *store,
                              const ChunkTable *ct, const HashTable *ht,
                              const uint8_t *data, const SpanVec *plan,
                              uint32_t batch_size, bool force_serial,
                              HashVerifyResult *results, size_t *out_task_count)
{
    if (!store || !ct || !ht || !plan) return TV_ERR_INVALID;
    if (out_task_count) *out_task_count = 0;
    if (plan->count == 0) return TV_OK;
    if (!results) return TV_ERR_INVALID;
    if (batch_size == 0) batch_size = TV_HASH_BATCH;

    size_t *todo = malloc(plan->count * sizeof(size_t));
    if (!todo) return TV_ERR_OOM;

    size_t todo_count = 0;
    for (size_t i = 0; i < plan->count; ++i) {
        results[i].status = TV_OK;
        results[i].committed_id = 0;
        if (plan->items[i].chunk_id == 0) {
            todo[todo_count++] = i;
        }
    }

    if (todo_count == 0) {
        free(todo);
        return TV_OK;
    }

    if (force_serial || !pool || pool->worker_count <= 1 || todo_count <= batch_size) {
        HashBatchTask single = {
            .store = store,
            .ct = ct,
            .ht = ht,
            .data = data,
            .plan = plan,
            .indices = todo,
            .count = todo_count,
            .results = results
        };
        hash_batch_worker(&single);
        if (out_task_count) *out_task_count = 1u;
        TvStatus st = TV_OK;
        for (size_t i = 0; i < todo_count; ++i) {
            if (results[todo[i]].status != TV_OK) {
                st = results[todo[i]].status;
                break;
            }
        }
        free(todo);
        return st;
    }

    size_t num_batches = (todo_count + batch_size - 1u) / batch_size;
    HashBatchTask *tasks = calloc(num_batches, sizeof(HashBatchTask));
    PoolTask *ptasks = calloc(num_batches, sizeof(PoolTask));
    if (!tasks || !ptasks) {
        free(tasks);
        free(ptasks);
        free(todo);
        return TV_ERR_OOM;
    }

    for (size_t b = 0; b < num_batches; ++b) {
        size_t start = b * batch_size;
        size_t cnt = todo_count - start;
        if (cnt > batch_size) cnt = batch_size;
        tasks[b] = (HashBatchTask){
            .store = store,
            .ct = ct,
            .ht = ht,
            .data = data,
            .plan = plan,
            .indices = todo + start,
            .count = cnt,
            .results = results
        };
        ptasks[b] = (PoolTask){ .fn = hash_batch_worker, .arg = &tasks[b] };
    }

    TvStatus st = pool_run(pool, ptasks, num_batches);
    if (out_task_count) *out_task_count = num_batches;
    if (st == TV_OK) {
        for (size_t i = 0; i < todo_count; ++i) {
            if (results[todo[i]].status != TV_OK) {
                st = results[todo[i]].status;
                break;
            }
        }
    }

    free(ptasks);
    free(tasks);
    free(todo);
    return st;
}
