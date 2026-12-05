#include "engine.h"
#include "dsa/aho_corasick.h"
#include "dsa/catalog.h"
#include "dsa/chunk_table.h"
#include "dsa/chunker.h"
#include "dsa/hash_table.h"
#include "dsa/optimizer.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include "os/catalog_log.h"
#include "os/metrics.h"
#include "os/parallel.h"
#include "os/storage.h"
#include "os/thread_pool.h"
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

struct Engine {
    TvConfig cfg;
    ChunkStore store;
    CatalogLog log;
    ChunkTable ct;
    HashTable ht;
    Catalog cat;
    Automaton *ac;
    ThreadPool pool;
    pthread_mutex_t mutation_lock;
    pthread_rwlock_t repo_lock;
    pthread_mutex_t status_lock;
    OperationStatus op_status;
    bool recovery_required;
};

static void set_op_stage(Engine *e, bool busy, OpStage stage)
{
    pthread_mutex_lock(&e->status_lock);
    e->op_status.busy = busy;
    e->op_status.stage = stage;
    pthread_mutex_unlock(&e->status_lock);
}

typedef struct {
    ChunkId id;
    uint32_t start;
    uint32_t length;
    uint8_t digest[TV_SHA256_BYTES];
    uint64_t payload_offset;
} StagedChunk;

static TvStatus build_ac_index(const Engine *e, const ChunkTable *ct,
                               const ChunkId *revived_ids, size_t revived_count,
                               const uint64_t *future_decs,
                               const StagedChunk *staged, size_t staged_count,
                               const uint8_t *input_data,
                               Automaton **out_ac)
{
    *out_ac = NULL;
    Automaton *ac = malloc(sizeof(Automaton));
    if (!ac) return TV_ERR_OOM;

    TvStatus st = ac_init(ac);
    if (st != TV_OK) {
        free(ac);
        return st;
    }

    uint8_t buf[TV_MAX_CHUNK];
    size_t rev_idx = 0;

    /* Insert existing live (and any revived) eligible chunks in ascending ID order. */
    for (size_t id = 1; id < ct->count; ++id) {
        const ChunkMeta *m = &ct->items[id];
        if (!m->present || m->length < e->cfg.min_pattern) continue;

        uint64_t dec = future_decs ? future_decs[id] : 0u;
        bool is_live = (m->refs > dec);
        if (!is_live && revived_ids) {
            while (rev_idx < revived_count && revived_ids[rev_idx] < (ChunkId)id) {
                rev_idx++;
            }
            if (rev_idx < revived_count && revived_ids[rev_idx] == (ChunkId)id) {
                is_live = true;
            }
        }
        if (!is_live) continue;

        st = store_read(&e->store, m, buf, sizeof(buf));
        if (st == TV_OK) st = ac_insert(ac, buf, m->length, (ChunkId)id);
        if (st != TV_OK) {
            ac_destroy(ac);
            free(ac);
            return st;
        }
    }

    /* Insert newly staged eligible chunks (their IDs are strictly above existing ct->count). */
    for (size_t i = 0; i < staged_count; ++i) {
        if (staged[i].length < e->cfg.min_pattern) continue;
        st = ac_insert(ac, input_data + staged[i].start, staged[i].length, staged[i].id);
        if (st != TV_OK) {
            ac_destroy(ac);
            free(ac);
            return st;
        }
    }

    st = ac_build(ac);
    if (st != TV_OK) {
        ac_destroy(ac);
        free(ac);
        return st;
    }

    *out_ac = ac;
    return TV_OK;
}

static bool valid_doc_name(const char *name)
{
    if (!name || !*name) return false;
    size_t len = strlen(name);
    if (len > TV_MAX_NAME) return false;
    for (size_t i = 0; i < len; ++i) {
        uint8_t c = (uint8_t)name[i];
        if (c < 0x20u || c == 0x7Fu || c == '/' || c == '\\') return false;
    }
    return true;
}

static TvStatus restore_unlocked(const Engine *e, DocumentId id, uint32_t version, ByteBuf *out)
{
    const Version *v = catalog_get_version(&e->cat, id, version);
    if (!v) return TV_ERR_NOT_FOUND;

    byte_buf_init(out);
    if (v->byte_length > 0) {
        TvStatus st = byte_buf_reserve(out, (size_t)v->byte_length);
        if (st != TV_OK) return st;
    }

    Sha256Ctx *ctx = sha256_ctx_new();
    if (!ctx) {
        byte_buf_free(out);
        return TV_ERR_OOM;
    }
    if (sha256_stream_init(ctx) != 0) {
        sha256_ctx_free(ctx);
        byte_buf_free(out);
        return TV_ERR_IO;
    }

    uint64_t written = 0;
    for (uint32_t i = 0; i < v->count; ++i) {
        const ChunkMeta *m = chunk_table_get(&e->ct, v->chunks[i]);
        if (!m || written + m->length > v->byte_length) {
            sha256_ctx_free(ctx);
            byte_buf_free(out);
            return TV_ERR_CORRUPT;
        }
        TvStatus st = store_read(&e->store, m, out->data + written, m->length);
        if (st != TV_OK) {
            sha256_ctx_free(ctx);
            byte_buf_free(out);
            return st;
        }
        if (sha256_stream_update(ctx, out->data + written, m->length) != 0) {
            sha256_ctx_free(ctx);
            byte_buf_free(out);
            return TV_ERR_IO;
        }
        written += m->length;
    }

    uint8_t actual_digest[TV_SHA256_BYTES];
    if (sha256_stream_final(ctx, actual_digest) != 0) {
        sha256_ctx_free(ctx);
        byte_buf_free(out);
        return TV_ERR_IO;
    }
    sha256_ctx_free(ctx);

    if (written != v->byte_length ||
        memcmp(actual_digest, v->digest, TV_SHA256_BYTES) != 0) {
        byte_buf_free(out);
        return TV_ERR_CORRUPT;
    }

    out->len = (size_t)written;
    return TV_OK;
}

TvStatus engine_open(Engine **out, const char *repo_path, const TvConfig *cfg)
{
    if (!out || !repo_path) return TV_ERR_INVALID;
    *out = NULL;

    Engine *e = calloc(1, sizeof(Engine));
    if (!e) return TV_ERR_OOM;

    e->cfg = cfg ? *cfg : tv_default_config();
    e->store.fd = -1;
    e->store.lock_fd = -1;
    e->log.fd = -1;

    if (pthread_mutex_init(&e->mutation_lock, NULL) != 0) {
        free(e);
        return TV_ERR_IO;
    }
    if (pthread_rwlock_init(&e->repo_lock, NULL) != 0) {
        pthread_mutex_destroy(&e->mutation_lock);
        free(e);
        return TV_ERR_IO;
    }
    if (pthread_mutex_init(&e->status_lock, NULL) != 0) {
        pthread_rwlock_destroy(&e->repo_lock);
        pthread_mutex_destroy(&e->mutation_lock);
        free(e);
        return TV_ERR_IO;
    }

    TvStatus st = chunk_table_init(&e->ct, e->cfg.min_pattern);
    if (st == TV_OK) st = ht_init(&e->ht, 64u);
    if (st == TV_OK) st = catalog_init(&e->cat);
    if (st == TV_OK) st = store_open(&e->store, repo_path, &e->cfg, &e->ct, &e->ht);
    if (st == TV_OK) st = catalog_log_open_replay(&e->log, repo_path, &e->cfg, &e->cat);
    if (st == TV_OK) st = catalog_validate_and_recompute_refs(&e->cat, &e->ct);
    if (st == TV_OK && e->ct.total_refs > e->cfg.max_total_refs) st = TV_ERR_CORRUPT;
    if (st == TV_OK) {
        st = build_ac_index(e, &e->ct, NULL, 0, NULL, NULL, 0, NULL, &e->ac);
    }
    if (st == TV_OK && !e->cfg.force_serial && e->cfg.workers > 1) {
        st = pool_init(&e->pool, e->cfg.workers, e->cfg.queue_capacity);
    }
    e->op_status.workers = e->cfg.force_serial ? 1u : e->cfg.workers;

    if (st != TV_OK) {
        engine_close(e);
        return st;
    }

    store_cleanup_tmp(&e->store);
    *out = e;
    return TV_OK;
}

void engine_close(Engine *e)
{
    if (!e) return;
    pool_destroy(&e->pool);
    if (e->ac) {
        ac_destroy(e->ac);
        free(e->ac);
    }
    catalog_log_close(&e->log);
    store_close(&e->store);
    catalog_destroy(&e->cat);
    ht_destroy(&e->ht);
    chunk_table_destroy(&e->ct);
    pthread_mutex_destroy(&e->status_lock);
    pthread_rwlock_destroy(&e->repo_lock);
    pthread_mutex_destroy(&e->mutation_lock);
    free(e);
}

static TvStatus engine_import_impl(Engine *e, bool is_create, DocumentId target_id,
                                   const char *name, const uint8_t *data, size_t len,
                                   ImportResult *out)
{
    if (!e) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;
    if (len > e->cfg.max_input) return TV_ERR_TOO_LARGE;
    if (is_create && !valid_doc_name(name)) return TV_ERR_INVALID;
    if (!is_create && target_id == 0) return TV_ERR_INVALID;

    if (pthread_mutex_trylock(&e->mutation_lock) != 0) {
        return TV_ERR_BUSY;
    }

    double t_start = tv_now_ms();
    StageTimings tm = {0};
    size_t match_tasks = 0, hash_tasks = 0;

    TvStatus st = TV_OK;
    MatchVec matches;
    match_vec_init(&matches);
    SpanVec plan;
    span_vec_init(&plan);
    HashTable pending_ht;
    bool pending_ht_init = false;
    StagedChunk *staged = NULL;
    size_t staged_count = 0;
    size_t staged_cap = 0;
    ChunkId *manifest = NULL;
    HashVerifyResult *hres = NULL;
    ChunkId *revived_ids = NULL;
    size_t revived_count = 0;
    size_t revived_cap = 0;
    Automaton *cand_ac = NULL;
    Automaton *old_ac = NULL;
    ByteBuf event_buf;
    byte_buf_init(&event_buf);

    set_op_stage(e, true, OP_STAGE_READ);

    if (e->recovery_required) {
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    double t0 = tv_now_ms();
    uint8_t whole_digest[TV_SHA256_BYTES];
    if (sha256_bytes(data, len, whole_digest) != 0) {
        st = TV_ERR_IO;
        goto cleanup;
    }
    tm.whole_sha_ms = tv_now_ms() - t0;

    DocumentId doc_id = target_id;
    uint32_t next_ver = 1u;

    if (is_create) {
        if (catalog_find_by_name(&e->cat, name) != 0) {
            st = TV_ERR_CONFLICT;
            goto cleanup;
        }
        if (e->cat.next_doc_id > e->cfg.max_doc_id) {
            st = TV_ERR_LIMIT;
            goto cleanup;
        }
        doc_id = e->cat.next_doc_id;
        next_ver = 1u;
    } else {
        const Document *d = catalog_get_doc(&e->cat, target_id);
        if (!d) {
            st = TV_ERR_NOT_FOUND;
            goto cleanup;
        }
        if (d->version_count >= e->cfg.max_versions) {
            st = TV_ERR_LIMIT;
            goto cleanup;
        }
        const Version *latest = &d->versions[d->version_count - 1u];
        if (latest->byte_length == len &&
            memcmp(latest->digest, whole_digest, TV_SHA256_BYTES) == 0) {
            ByteBuf restored;
            st = restore_unlocked(e, target_id, latest->number, &restored);
            if (st != TV_OK) goto cleanup;
            bool eq = (restored.len == len) && (len == 0 || memcmp(restored.data, data, len) == 0);
            byte_buf_free(&restored);
            if (eq) {
                if (out) {
                    memset(out, 0, sizeof(*out));
                    out->document_id = target_id;
                    out->version = latest->number;
                    out->unchanged = true;
                    out->input_bytes = len;
                }
                st = TV_OK;
                goto cleanup;
            }
        }
        next_ver = (uint32_t)d->version_count + 1u;
    }

    set_op_stage(e, true, OP_STAGE_AC_MATCH);
    t0 = tv_now_ms();
    if (e->cfg.opt_mode == TV_OPT_FIXED_256) {
        st = chunk_fixed(data, len, e->cfg.target_chunk, &plan);
    } else if (e->cfg.opt_mode == TV_OPT_WHITESPACE_ONLY ||
               !e->ac || e->ac->pattern_count == 0 || len == 0) {
        st = chunk_initial(data, len, &e->cfg, &plan);
    } else {
        st = parallel_match(&e->pool, e->ac, data, len, e->cfg.match_region,
                            e->cfg.max_matches, e->cfg.force_serial,
                            &matches, &match_tasks);
        tm.ac_match_ms = tv_now_ms() - t0;
        if (st == TV_OK) {
            set_op_stage(e, true, OP_STAGE_DP);
            double t_dp = tv_now_ms();
            if (matches.count == 0) {
                st = chunk_initial(data, len, &e->cfg, &plan);
            } else if (e->cfg.opt_mode == TV_OPT_GREEDY) {
                st = optimize_greedy(data, len, &matches, &e->cfg, &plan);
            } else if (e->cfg.opt_mode == TV_OPT_MAX_REUSE_DP) {
                st = optimize_max_reuse_dp(len, &matches, &e->cfg, &plan);
            } else {
                st = optimize_cost(len, &matches, &e->cfg, &plan, NULL);
            }
            tm.dp_ms = tv_now_ms() - t_dp;
        }
    }
    if (st != TV_OK) goto cleanup;

    /* Validate span coverage */
    size_t cov = 0;
    for (size_t i = 0; i < plan.count; ++i) {
        if (plan.items[i].start != cov || plan.items[i].length == 0) {
            st = TV_ERR_CORRUPT;
            goto cleanup;
        }
        cov += plan.items[i].length;
    }
    if (cov != len) {
        st = TV_ERR_CORRUPT;
        goto cleanup;
    }

    if (e->ct.total_refs + plan.count > e->cfg.max_total_refs) {
        st = TV_ERR_LIMIT;
        goto cleanup;
    }

    if (plan.count > 0) {
        manifest = malloc(plan.count * sizeof(ChunkId));
        hres = calloc(plan.count, sizeof(HashVerifyResult));
        if (!manifest || !hres) {
            st = TV_ERR_OOM;
            goto cleanup;
        }
    }

    set_op_stage(e, true, OP_STAGE_HASH_VERIFY);
    t0 = tv_now_ms();
    st = parallel_hash_verify(&e->pool, &e->store, &e->ct, &e->ht, data, &plan,
                              e->cfg.hash_batch, e->cfg.force_serial, hres, &hash_tasks);
    tm.hash_verify_ms = tv_now_ms() - t0;
    if (st != TV_OK) goto cleanup;

    set_op_stage(e, true, OP_STAGE_FINAL_DEDUP);
    t0 = tv_now_ms();

    st = ht_init(&pending_ht, 64u);
    if (st != TV_OK) goto cleanup;
    pending_ht_init = true;

    ChunkId next_cid = e->store.next_chunk_id;
    uint64_t ac_reused_bytes = 0;
    uint64_t hash_reused_bytes = 0;
    uint64_t new_payload_bytes = 0;
    uint64_t added_ac_bytes = 0;

    for (size_t i = 0; i < plan.count; ++i) {
        Span *s = &plan.items[i];
        if (s->chunk_id != 0) {
            manifest[i] = s->chunk_id;
            ac_reused_bytes += s->length;
            continue;
        }

        const uint8_t *span_digest = hres[i].digest;
        ChunkId found = hres[i].committed_id;

        if (found == 0) {
            for (const HashEntry *pe = ht_find_head(&pending_ht, span_digest, s->length);
                 pe != NULL; pe = ht_find_next(pe, span_digest, s->length)) {
                const StagedChunk *sc = &staged[pe->value_id];
                if (sc->length == s->length &&
                    memcmp(data + sc->start, data + s->start, s->length) == 0) {
                    found = sc->id;
                    break;
                }
            }
        }

        if (found != 0) {
            manifest[i] = found;
            hash_reused_bytes += s->length;

            /* Track if a zero-ref eligible physical chunk is being revived. */
            const ChunkMeta *cm = chunk_table_get(&e->ct, found);
            if (cm && cm->refs == 0 && cm->length >= e->cfg.min_pattern) {
                bool seen_rev = false;
                for (size_t r = 0; r < revived_count; ++r) {
                    if (revived_ids[r] == found) {
                        seen_rev = true;
                        break;
                    }
                }
                if (!seen_rev) {
                    st = reserve_array((void **)&revived_ids, &revived_cap,
                                       revived_count + 1u, sizeof(ChunkId));
                    if (st != TV_OK) goto cleanup;
                    revived_ids[revived_count++] = found;
                    added_ac_bytes += cm->length;
                }
            }
        } else {
            if (next_cid > e->cfg.max_chunk_id) {
                st = TV_ERR_LIMIT;
                goto cleanup;
            }
            st = reserve_array((void **)&staged, &staged_cap, staged_count + 1u, sizeof(StagedChunk));
            if (st != TV_OK) goto cleanup;

            uint32_t staged_idx = (uint32_t)staged_count;
            StagedChunk sc = {
                .id = next_cid,
                .start = s->start,
                .length = s->length,
                .payload_offset = 0
            };
            memcpy(sc.digest, span_digest, TV_SHA256_BYTES);
            staged[staged_count++] = sc;

            st = ht_insert(&pending_ht, span_digest, s->length, staged_idx);
            if (st != TV_OK) goto cleanup;

            manifest[i] = next_cid;
            next_cid++;
            new_payload_bytes += s->length;
            if (s->length >= e->cfg.min_pattern) {
                added_ac_bytes += s->length;
            }
        }
    }

    tm.final_dedup_ms = tv_now_ms() - t0;

    /* Sort revived_ids ascending if more than 1 for linear merge in build_ac_index. */
    for (size_t i = 1; i < revived_count; ++i) {
        ChunkId key = revived_ids[i];
        size_t j = i;
        while (j > 0 && revived_ids[j - 1u] > key) {
            revived_ids[j] = revived_ids[j - 1u];
            j--;
        }
        revived_ids[j] = key;
    }

    if (added_ac_bytes > 0) {
        if (e->ct.eligible_ac_bytes + added_ac_bytes > e->cfg.max_index_bytes) {
            st = TV_ERR_LIMIT;
            goto cleanup;
        }
        set_op_stage(e, true, OP_STAGE_AC_REBUILD);
        double t_ac = tv_now_ms();
        st = build_ac_index(e, &e->ct, revived_ids, revived_count, NULL,
                            staged, staged_count, data, &cand_ac);
        tm.ac_rebuild_ms = tv_now_ms() - t_ac;
        if (st != TV_OK) goto cleanup;
    }

    set_op_stage(e, true, OP_STAGE_COMMIT);

    uint64_t now_ts = (uint64_t)time(NULL);
    if (is_create) {
        st = catalog_log_encode_create(doc_id, now_ts, name, len, whole_digest,
                                       manifest, (uint32_t)plan.count, &event_buf);
    } else {
        st = catalog_log_encode_add(doc_id, next_ver, now_ts, len, whole_digest,
                                    manifest, (uint32_t)plan.count, &event_buf);
    }
    if (st != TV_OK) goto cleanup;

    /* Reserve 60 bytes per active document (including a newly created one) for future deletes. */
    uint64_t reserved_del = ((uint64_t)e->cat.active_doc_count + (is_create ? 1u : 0u)) * TV_CATALOG_DELETE_BYTES;
    if (e->log.file_size + event_buf.len + reserved_del > e->cfg.max_catalog_bytes) {
        st = TV_ERR_LIMIT;
        goto cleanup;
    }

    pthread_rwlock_wrlock(&e->repo_lock);

    /* Pre-reserve live metadata capacity before durable writes. */
    if (staged_count > 0) {
        st = chunk_table_reserve(&e->ct, staged[staged_count - 1u].id);
        if (st == TV_OK) st = ht_reserve(&e->ht, e->ht.count + staged_count);
    }
    if (st == TV_OK) st = catalog_reserve_doc(&e->cat, doc_id);
    if (st != TV_OK) {
        pthread_rwlock_unlock(&e->repo_lock);
        goto cleanup;
    }

    uint64_t phys_before = e->store.file_size + e->log.file_size;

    if (staged_count > 0) {
        for (size_t i = 0; i < staged_count; ++i) {
            st = store_append(&e->store, staged[i].id, data + staged[i].start,
                              staged[i].length, staged[i].digest, &staged[i].payload_offset);
            if (st != TV_OK) {
                e->recovery_required = true;
                pthread_rwlock_unlock(&e->repo_lock);
                st = TV_ERR_RECOVERY_REQUIRED;
                goto cleanup;
            }
        }
        st = store_sync(&e->store);
        if (st != TV_OK) {
            e->recovery_required = true;
            pthread_rwlock_unlock(&e->repo_lock);
            st = TV_ERR_RECOVERY_REQUIRED;
            goto cleanup;
        }
    }

    st = catalog_log_append_sync(&e->log, event_buf.data, event_buf.len);
    if (st != TV_OK) {
        e->recovery_required = true;
        pthread_rwlock_unlock(&e->repo_lock);
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    /* Publish prepared metadata and refcounts. */
    for (size_t i = 0; i < staged_count; ++i) {
        ChunkMeta m = {
            .offset = staged[i].payload_offset,
            .refs = 0,
            .length = staged[i].length,
            .present = true
        };
        memcpy(m.digest, staged[i].digest, TV_SHA256_BYTES);
        st = chunk_table_set(&e->ct, staged[i].id, &m);
        if (st == TV_OK) st = ht_insert(&e->ht, staged[i].digest, staged[i].length, staged[i].id);
        if (st != TV_OK) {
            e->recovery_required = true;
            pthread_rwlock_unlock(&e->repo_lock);
            st = TV_ERR_RECOVERY_REQUIRED;
            goto cleanup;
        }
    }

    if (is_create) {
        st = catalog_apply_create(&e->cat, doc_id, name, now_ts, len, whole_digest,
                                  manifest, (uint32_t)plan.count);
    } else {
        st = catalog_apply_add_version(&e->cat, doc_id, next_ver, now_ts, len, whole_digest,
                                       manifest, (uint32_t)plan.count);
    }
    if (st != TV_OK) {
        e->recovery_required = true;
        pthread_rwlock_unlock(&e->repo_lock);
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    for (size_t i = 0; i < plan.count; ++i) {
        st = chunk_table_inc_ref(&e->ct, manifest[i], 1u);
        if (st != TV_OK) {
            e->recovery_required = true;
            pthread_rwlock_unlock(&e->repo_lock);
            st = TV_ERR_RECOVERY_REQUIRED;
            goto cleanup;
        }
    }

    if (cand_ac) {
        old_ac = e->ac;
        e->ac = cand_ac;
        cand_ac = NULL;
    }

    uint64_t phys_after = e->store.file_size + e->log.file_size;
    pthread_rwlock_unlock(&e->repo_lock);

    tm.total_ms = tv_now_ms() - t_start;
    uint32_t workers_used = (e->cfg.force_serial || e->pool.worker_count <= 1) ? 1u : (uint32_t)e->pool.worker_count;

    pthread_mutex_lock(&e->status_lock);
    e->op_status.match_tasks = match_tasks;
    e->op_status.hash_tasks = hash_tasks;
    e->op_status.candidate_count = matches.count;
    e->op_status.max_queue_occupancy = e->pool.max_occupancy;
    e->op_status.last_timings = tm;
    pthread_mutex_unlock(&e->status_lock);

    if (out) {
        memset(out, 0, sizeof(*out));
        out->document_id = doc_id;
        out->version = next_ver;
        out->unchanged = false;
        out->input_bytes = len;
        out->ac_reused_bytes = ac_reused_bytes;
        out->hash_reused_bytes = hash_reused_bytes;
        out->new_unique_payload_bytes = new_payload_bytes;
        out->new_unique_chunks = (uint32_t)staged_count;
        out->manifest_refs = (uint32_t)plan.count;
        out->physical_bytes_added = phys_after - phys_before;
        out->timings = tm;
        out->workers_used = workers_used;
        out->candidate_count = matches.count;
    }
    st = TV_OK;

cleanup:
    set_op_stage(e, false, OP_STAGE_IDLE);
    if (old_ac) {
        ac_destroy(old_ac);
        free(old_ac);
    }
    if (cand_ac) {
        ac_destroy(cand_ac);
        free(cand_ac);
    }
    free(revived_ids);
    free(hres);
    byte_buf_free(&event_buf);
    free(manifest);
    free(staged);
    if (pending_ht_init) ht_destroy(&pending_ht);
    span_vec_free(&plan);
    match_vec_free(&matches);
    pthread_mutex_unlock(&e->mutation_lock);
    return st;
}

TvStatus engine_create(Engine *e, const char *name,
                       const uint8_t *data, size_t len, ImportResult *out)
{
    return engine_import_impl(e, true, 0, name, data, len, out);
}

TvStatus engine_add_version(Engine *e, DocumentId id,
                            const uint8_t *data, size_t len, ImportResult *out)
{
    return engine_import_impl(e, false, id, NULL, data, len, out);
}

TvStatus engine_restore(Engine *e, DocumentId id, uint32_t version, ByteBuf *out)
{
    if (!e || !out || id == 0 || version == 0) return TV_ERR_INVALID;
    pthread_rwlock_rdlock(&e->repo_lock);
    TvStatus st = e->recovery_required ? TV_ERR_RECOVERY_REQUIRED : restore_unlocked(e, id, version, out);
    pthread_rwlock_unlock(&e->repo_lock);
    return st;
}

TvStatus engine_delete(Engine *e, DocumentId id, DeleteResult *out)
{
    if (!e || id == 0) return TV_ERR_INVALID;
    if (pthread_mutex_trylock(&e->mutation_lock) != 0) return TV_ERR_BUSY;

    TvStatus st = TV_OK;
    uint64_t *decs = NULL;
    ByteBuf event_buf;
    byte_buf_init(&event_buf);
    Automaton *cand_ac = NULL;
    Automaton *old_ac = NULL;

    if (e->recovery_required) {
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    const Document *d = catalog_get_doc(&e->cat, id);
    if (!d) {
        st = TV_ERR_NOT_FOUND;
        goto cleanup;
    }

    decs = calloc(e->ct.count, sizeof(uint64_t));
    if (!decs) {
        st = TV_ERR_OOM;
        goto cleanup;
    }

    uint32_t versions_del = (uint32_t)d->version_count;
    uint64_t occ_released = 0;
    for (size_t vi = 0; vi < d->version_count; ++vi) {
        const Version *v = &d->versions[vi];
        occ_released += v->count;
        for (uint32_t ci = 0; ci < v->count; ++ci) {
            ChunkId cid = v->chunks[ci];
            if (cid == 0 || (size_t)cid >= e->ct.count || !e->ct.items[cid].present) {
                st = TV_ERR_CORRUPT;
                goto cleanup;
            }
            decs[cid]++;
        }
    }

    uint64_t newly_zero = 0;
    uint64_t newly_reclaimable = 0;
    bool ac_rebuild_needed = false;
    for (size_t cid = 1; cid < e->ct.count; ++cid) {
        if (decs[cid] == 0) continue;
        const ChunkMeta *m = &e->ct.items[cid];
        if (decs[cid] > m->refs) {
            st = TV_ERR_CORRUPT;
            goto cleanup;
        }
        if (decs[cid] == m->refs) {
            newly_zero++;
            newly_reclaimable += TV_CHUNK_RECORD_HEADER_BYTES + (uint64_t)m->length;
            if (m->length >= e->cfg.min_pattern) {
                ac_rebuild_needed = true;
            }
        }
    }

    st = catalog_log_encode_delete(id, (uint64_t)time(NULL), &event_buf);
    if (st != TV_OK) goto cleanup;

    if (ac_rebuild_needed) {
        set_op_stage(e, true, OP_STAGE_AC_REBUILD);
        st = build_ac_index(e, &e->ct, NULL, 0, decs, NULL, 0, NULL, &cand_ac);
        if (st != TV_OK) goto cleanup;
    }

    set_op_stage(e, true, OP_STAGE_COMMIT);
    pthread_rwlock_wrlock(&e->repo_lock);

    st = catalog_log_append_sync(&e->log, event_buf.data, event_buf.len);
    if (st != TV_OK) {
        e->recovery_required = true;
        pthread_rwlock_unlock(&e->repo_lock);
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    for (size_t cid = 1; cid < e->ct.count; ++cid) {
        if (decs[cid] > 0) {
            st = chunk_table_dec_ref(&e->ct, (ChunkId)cid, decs[cid]);
            if (st != TV_OK) {
                e->recovery_required = true;
                pthread_rwlock_unlock(&e->repo_lock);
                st = TV_ERR_RECOVERY_REQUIRED;
                goto cleanup;
            }
        }
    }

    st = catalog_apply_delete(&e->cat, id);
    if (st != TV_OK) {
        e->recovery_required = true;
        pthread_rwlock_unlock(&e->repo_lock);
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    if (cand_ac) {
        old_ac = e->ac;
        e->ac = cand_ac;
        cand_ac = NULL;
    }

    pthread_rwlock_unlock(&e->repo_lock);

    if (out) {
        out->document_id = id;
        out->versions_deleted = versions_del;
        out->occurrences_released = occ_released;
        out->newly_zero_ref_chunks = newly_zero;
        out->newly_reclaimable_bytes = newly_reclaimable;
    }
    st = TV_OK;

cleanup:
    set_op_stage(e, false, OP_STAGE_IDLE);
    if (old_ac) {
        ac_destroy(old_ac);
        free(old_ac);
    }
    if (cand_ac) {
        ac_destroy(cand_ac);
        free(cand_ac);
    }
    byte_buf_free(&event_buf);
    free(decs);
    pthread_mutex_unlock(&e->mutation_lock);
    return st;
}

TvStatus engine_reclaim(Engine *e, ReclaimResult *out)
{
    if (!e) return TV_ERR_INVALID;
    if (pthread_mutex_trylock(&e->mutation_lock) != 0) return TV_ERR_BUSY;

    TvStatus st = TV_OK;
    if (e->recovery_required) {
        st = TV_ERR_RECOVERY_REQUIRED;
        goto cleanup;
    }

    set_op_stage(e, true, OP_STAGE_RECLAIM);
    pthread_rwlock_wrlock(&e->repo_lock);

    uint64_t before = 0, after = 0, removed = 0;
    bool noop = (e->ct.reclaimable_chunks == 0);
    if (!noop) {
        st = store_compact(&e->store, &e->ct, &e->ht, &before, &after, &removed);
        if (st == TV_ERR_RECOVERY_REQUIRED) {
            e->recovery_required = true;
        }
    } else {
        before = e->store.file_size;
        after = e->store.file_size;
    }

    pthread_rwlock_unlock(&e->repo_lock);

    if (st == TV_OK && out) {
        out->chunks_removed = removed;
        out->before_bytes = before;
        out->after_bytes = after;
        out->bytes_reclaimed = (before >= after) ? (before - after) : 0u;
        out->noop = noop;
    }

cleanup:
    set_op_stage(e, false, OP_STAGE_IDLE);
    pthread_mutex_unlock(&e->mutation_lock);
    return st;
}

TvStatus engine_verify(Engine *e, VerifyResult *out)
{
    if (!e || !out) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }

    TvStatus st = TV_OK;
    for (size_t d_idx = 1; d_idx < e->cat.doc_count; ++d_idx) {
        const Document *d = &e->cat.docs[d_idx];
        if (!d->active) continue;
        out->docs_checked++;
        for (size_t v_idx = 0; v_idx < d->version_count; ++v_idx) {
            ByteBuf buf;
            st = restore_unlocked(e, d->id, d->versions[v_idx].number, &buf);
            byte_buf_free(&buf);
            if (st != TV_OK) {
                pthread_rwlock_unlock(&e->repo_lock);
                return st;
            }
            out->versions_checked++;
            out->chunks_checked += d->versions[v_idx].count;
        }
    }

    out->ok = true;
    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

TvStatus engine_get_status(Engine *e, OperationStatus *out)
{
    if (!e || !out) return TV_ERR_INVALID;
    pthread_mutex_lock(&e->status_lock);
    *out = e->op_status;
    pthread_mutex_unlock(&e->status_lock);
    return TV_OK;
}

TvStatus engine_get_stats(Engine *e, RepoStats *out)
{
    if (!e || !out) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));

    pthread_rwlock_rdlock(&e->repo_lock);
    out->active_documents = (uint32_t)e->cat.active_doc_count;
    out->active_versions = (uint32_t)e->cat.active_version_count;
    out->logical_bytes = e->cat.logical_bytes;
    out->live_unique_bytes = e->ct.live_unique_bytes;
    out->physical_payload_bytes = e->ct.physical_payload_bytes;
    out->chunks_file_bytes = e->store.file_size;
    out->catalog_file_bytes = e->log.file_size;
    out->disk_bytes = e->store.file_size + e->log.file_size;
    out->reclaimable_chunks = e->ct.reclaimable_chunks;
    out->reclaimable_bytes = e->ct.reclaimable_bytes;
    out->physical_chunks = e->ct.physical_chunks;
    out->live_chunks = e->ct.live_chunks;
    out->total_refs = e->ct.total_refs;
    out->eligible_ac_bytes = e->ct.eligible_ac_bytes;
    out->ac_nodes = e->ac ? e->ac->node_count : 0;
    out->ac_edges = e->ac ? e->ac->edge_count : 0;
    out->ac_patterns = e->ac ? e->ac->pattern_count : 0;
    out->workers = e->cfg.force_serial ? 1u : e->cfg.workers;
    out->min_pattern = e->cfg.min_pattern;
    out->max_chunk = e->cfg.max_chunk;
    out->max_input = e->cfg.max_input;
    out->max_index_bytes = e->cfg.max_index_bytes;
    out->recovery_required = e->recovery_required;
    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

TvStatus engine_list_docs(Engine *e, size_t offset, size_t limit,
                          const char *exact_name, DocListResult *out)
{
    if (!e || !out) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    if (limit == 0) limit = 100u;
    if (limit > 200u) limit = 200u;

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }

    if (exact_name && *exact_name) {
        DocumentId id = catalog_find_by_name(&e->cat, exact_name);
        if (id != 0) {
            const Document *d = catalog_get_doc(&e->cat, id);
            out->total = 1u;
            if (offset == 0) {
                out->items = calloc(1, sizeof(DocSummary));
                if (!out->items) {
                    pthread_rwlock_unlock(&e->repo_lock);
                    return TV_ERR_OOM;
                }
                size_t nlen = strlen(d->name);
                out->items[0].name = malloc(nlen + 1u);
                if (!out->items[0].name) {
                    free(out->items);
                    out->items = NULL;
                    pthread_rwlock_unlock(&e->repo_lock);
                    return TV_ERR_OOM;
                }
                memcpy(out->items[0].name, d->name, nlen + 1u);
                out->items[0].id = d->id;
                out->items[0].version_count = (uint32_t)d->version_count;
                out->items[0].latest_version = d->versions[d->version_count - 1u].number;
                for (size_t vi = 0; vi < d->version_count; ++vi) {
                    out->items[0].logical_bytes += d->versions[vi].byte_length;
                }
                out->count = 1u;
            }
        }
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_OK;
    }

    out->total = e->cat.active_doc_count;
    size_t seen = 0;
    size_t cap = 0;
    for (size_t i = 1; i < e->cat.doc_count; ++i) {
        const Document *d = &e->cat.docs[i];
        if (!d->active) continue;
        if (seen >= offset && out->count < limit) {
            TvStatus st = reserve_array((void **)&out->items, &cap, out->count + 1u, sizeof(DocSummary));
            if (st != TV_OK) {
                pthread_rwlock_unlock(&e->repo_lock);
                engine_free_doc_list(out);
                return st;
            }
            DocSummary *ds = &out->items[out->count];
            memset(ds, 0, sizeof(*ds));
            size_t nlen = strlen(d->name);
            ds->name = malloc(nlen + 1u);
            if (!ds->name) {
                pthread_rwlock_unlock(&e->repo_lock);
                engine_free_doc_list(out);
                return TV_ERR_OOM;
            }
            memcpy(ds->name, d->name, nlen + 1u);
            ds->id = d->id;
            ds->version_count = (uint32_t)d->version_count;
            ds->latest_version = d->versions[d->version_count - 1u].number;
            for (size_t vi = 0; vi < d->version_count; ++vi) {
                ds->logical_bytes += d->versions[vi].byte_length;
            }
            out->count++;
        }
        seen++;
    }

    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

void engine_free_doc_list(DocListResult *res)
{
    if (!res) return;
    for (size_t i = 0; i < res->count; ++i) {
        free(res->items[i].name);
    }
    free(res->items);
    memset(res, 0, sizeof(*res));
}

TvStatus engine_get_history(Engine *e, DocumentId id, size_t offset, size_t limit,
                            HistoryResult *out)
{
    if (!e || !out || id == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    if (limit == 0) limit = 100u;
    if (limit > 200u) limit = 200u;

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }

    const Document *d = catalog_get_doc(&e->cat, id);
    if (!d) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }

    size_t nlen = strlen(d->name);
    out->name = malloc(nlen + 1u);
    if (!out->name) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_OOM;
    }
    memcpy(out->name, d->name, nlen + 1u);
    out->document_id = d->id;
    out->total = d->version_count;

    if (offset < d->version_count) {
        size_t avail = d->version_count - offset;
        size_t take = avail < limit ? avail : limit;
        out->items = calloc(take, sizeof(VersionSummary));
        if (!out->items) {
            pthread_rwlock_unlock(&e->repo_lock);
            engine_free_history(out);
            return TV_ERR_OOM;
        }
        for (size_t i = 0; i < take; ++i) {
            const Version *v = &d->versions[offset + i];
            out->items[i].number = v->number;
            out->items[i].timestamp = v->timestamp;
            out->items[i].byte_length = v->byte_length;
            out->items[i].chunk_count = v->count;
            memcpy(out->items[i].digest, v->digest, TV_SHA256_BYTES);
        }
        out->count = take;
    }

    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

void engine_free_history(HistoryResult *res)
{
    if (!res) return;
    free(res->name);
    free(res->items);
    memset(res, 0, sizeof(*res));
}

TvStatus engine_get_doc(Engine *e, DocumentId id, DocSummary *out)
{
    if (!e || !out || id == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }
    const Document *d = catalog_get_doc(&e->cat, id);
    if (!d) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }
    size_t nlen = strlen(d->name);
    out->name = malloc(nlen + 1u);
    if (!out->name) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_OOM;
    }
    memcpy(out->name, d->name, nlen + 1u);
    out->id = d->id;
    out->version_count = (uint32_t)d->version_count;
    out->latest_version = d->versions[d->version_count - 1u].number;
    for (size_t i = 0; i < d->version_count; ++i) {
        out->logical_bytes += d->versions[i].byte_length;
    }
    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

void engine_free_doc_summary(DocSummary *ds)
{
    if (!ds) return;
    free(ds->name);
    memset(ds, 0, sizeof(*ds));
}

TvStatus engine_get_version_map(Engine *e, DocumentId id, uint32_t version,
                                size_t offset, size_t limit, VersionMapResult *out)
{
    if (!e || !out || id == 0 || version == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    if (limit == 0) limit = 100u;
    if (limit > 200u) limit = 200u;

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }
    const Version *v = catalog_get_version(&e->cat, id, version);
    if (!v) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }

    out->document_id = id;
    out->version = version;
    out->byte_length = v->byte_length;
    out->chunk_count = v->count;
    out->offset = offset;
    out->total = v->count;

    if (offset < v->count) {
        size_t avail = v->count - offset;
        size_t take = avail < limit ? avail : limit;
        out->chunks = calloc(take, sizeof(VersionChunkEntry));
        if (!out->chunks) {
            pthread_rwlock_unlock(&e->repo_lock);
            return TV_ERR_OOM;
        }
        uint32_t byte_pos = 0;
        for (size_t i = 0; i < offset; ++i) {
            const ChunkMeta *m = chunk_table_get(&e->ct, v->chunks[i]);
            if (m) byte_pos += m->length;
        }
        for (size_t i = 0; i < take; ++i) {
            ChunkId cid = v->chunks[offset + i];
            const ChunkMeta *m = chunk_table_get(&e->ct, cid);
            if (!m) {
                pthread_rwlock_unlock(&e->repo_lock);
                engine_free_version_map(out);
                return TV_ERR_CORRUPT;
            }
            out->chunks[i] = (VersionChunkEntry){
                .id = cid,
                .position = (uint32_t)(offset + i),
                .start = byte_pos,
                .length = m->length,
                .storage_offset = m->offset,
                .refs = m->refs
            };
            byte_pos += m->length;
        }
        out->count = take;
    }

    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

void engine_free_version_map(VersionMapResult *res)
{
    if (!res) return;
    free(res->chunks);
    memset(res, 0, sizeof(*res));
}

static bool id_in_list(const ChunkId *arr, size_t cnt, ChunkId id)
{
    for (size_t i = 0; i < cnt; ++i) {
        if (arr[i] == id) return true;
    }
    return false;
}

TvStatus engine_compare_versions(Engine *e, DocumentId id, uint32_t from_v,
                                 uint32_t to_v, CompareResult *out)
{
    if (!e || !out || id == 0 || from_v == 0 || to_v == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }
    const Version *vf = catalog_get_version(&e->cat, id, from_v);
    const Version *vt = catalog_get_version(&e->cat, id, to_v);
    if (!vf || !vt) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }

    out->document_id = id;
    out->from_version = from_v;
    out->to_version = to_v;

    size_t scap = 0, acap = 0, rcap = 0;
    for (uint32_t i = 0; i < vf->count; ++i) {
        ChunkId cid = vf->chunks[i];
        bool in_to = id_in_list(vt->chunks, vt->count, cid);
        if (in_to) {
            if (!id_in_list(out->shared_ids, out->shared_count, cid)) {
                if (reserve_array((void **)&out->shared_ids, &scap, out->shared_count + 1u, sizeof(ChunkId)) != TV_OK) {
                    goto oom;
                }
                out->shared_ids[out->shared_count++] = cid;
            }
        } else {
            if (!id_in_list(out->removed_ids, out->removed_count, cid)) {
                if (reserve_array((void **)&out->removed_ids, &rcap, out->removed_count + 1u, sizeof(ChunkId)) != TV_OK) {
                    goto oom;
                }
                out->removed_ids[out->removed_count++] = cid;
            }
        }
    }
    for (uint32_t i = 0; i < vt->count; ++i) {
        ChunkId cid = vt->chunks[i];
        if (!id_in_list(vf->chunks, vf->count, cid) &&
            !id_in_list(out->added_ids, out->added_count, cid)) {
            if (reserve_array((void **)&out->added_ids, &acap, out->added_count + 1u, sizeof(ChunkId)) != TV_OK) {
                goto oom;
            }
            out->added_ids[out->added_count++] = cid;
        }
    }

    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;

oom:
    pthread_rwlock_unlock(&e->repo_lock);
    engine_free_compare(out);
    return TV_ERR_OOM;
}

void engine_free_compare(CompareResult *res)
{
    if (!res) return;
    free(res->shared_ids);
    free(res->added_ids);
    free(res->removed_ids);
    memset(res, 0, sizeof(*res));
}

TvStatus engine_list_chunks(Engine *e, size_t offset, size_t limit,
                            ChunkFilter filter, ChunkListResult *out)
{
    if (!e || !out) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    if (limit == 0) limit = 100u;
    if (limit > 200u) limit = 200u;

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }

    size_t seen = 0, cap = 0;
    for (size_t id = 1; id < e->ct.count; ++id) {
        const ChunkMeta *m = &e->ct.items[id];
        if (!m->present) continue;
        bool live = (m->refs > 0);
        if (filter == CHUNK_FILTER_LIVE && !live) continue;
        if (filter == CHUNK_FILTER_DEAD && live) continue;

        if (seen >= offset && out->count < limit) {
            if (reserve_array((void **)&out->items, &cap, out->count + 1u, sizeof(ChunkInfo)) != TV_OK) {
                pthread_rwlock_unlock(&e->repo_lock);
                engine_free_chunk_list(out);
                return TV_ERR_OOM;
            }
            ChunkInfo *ci = &out->items[out->count++];
            ci->id = (ChunkId)id;
            ci->length = m->length;
            memcpy(ci->digest, m->digest, TV_SHA256_BYTES);
            ci->offset = m->offset;
            ci->refs = m->refs;
            ci->live = live;
        }
        seen++;
    }
    out->total = seen;
    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

void engine_free_chunk_list(ChunkListResult *res)
{
    if (!res) return;
    free(res->items);
    memset(res, 0, sizeof(*res));
}

TvStatus engine_get_chunk(Engine *e, ChunkId id, ChunkInfo *out)
{
    if (!e || !out || id == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }
    const ChunkMeta *m = chunk_table_get(&e->ct, id);
    if (!m || m->refs == 0) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }
    out->id = id;
    out->length = m->length;
    memcpy(out->digest, m->digest, TV_SHA256_BYTES);
    out->offset = m->offset;
    out->refs = m->refs;
    out->live = true;
    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

TvStatus engine_read_chunk_bytes(Engine *e, ChunkId id, ByteBuf *out)
{
    if (!e || !out || id == 0) return TV_ERR_INVALID;
    byte_buf_init(out);

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }
    const ChunkMeta *m = chunk_table_get(&e->ct, id);
    if (!m || m->refs == 0) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }
    TvStatus st = byte_buf_reserve(out, m->length);
    if (st == TV_OK) {
        st = store_read(&e->store, m, out->data, m->length);
        if (st == TV_OK) out->len = m->length;
    }
    pthread_rwlock_unlock(&e->repo_lock);
    if (st != TV_OK) byte_buf_free(out);
    return st;
}

TvStatus engine_get_chunk_refs(Engine *e, ChunkId id, size_t offset, size_t limit,
                               ChunkRefsResult *out)
{
    if (!e || !out || id == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    if (limit == 0) limit = 100u;
    if (limit > 200u) limit = 200u;

    pthread_rwlock_rdlock(&e->repo_lock);
    if (e->recovery_required) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_RECOVERY_REQUIRED;
    }
    const ChunkMeta *m = chunk_table_get(&e->ct, id);
    if (!m || m->refs == 0) {
        pthread_rwlock_unlock(&e->repo_lock);
        return TV_ERR_NOT_FOUND;
    }

    out->chunk_id = id;
    size_t seen = 0, cap = 0;
    for (size_t di = 1; di < e->cat.doc_count; ++di) {
        const Document *d = &e->cat.docs[di];
        if (!d->active) continue;
        size_t nlen = strlen(d->name);
        for (size_t vi = 0; vi < d->version_count; ++vi) {
            const Version *v = &d->versions[vi];
            uint64_t byte_pos = 0;
            for (uint32_t ci = 0; ci < v->count; ++ci) {
                ChunkId cur_id = v->chunks[ci];
                const ChunkMeta *cm = chunk_table_get(&e->ct, cur_id);
                uint32_t clen = cm ? cm->length : 0u;
                if (cur_id == id) {
                    if (seen >= offset && out->count < limit) {
                        if (reserve_array((void **)&out->items, &cap, out->count + 1u, sizeof(ChunkRefEntry)) != TV_OK) {
                            pthread_rwlock_unlock(&e->repo_lock);
                            engine_free_chunk_refs(out);
                            return TV_ERR_OOM;
                        }
                        ChunkRefEntry *re = &out->items[out->count++];
                        re->doc_name = malloc(nlen + 1u);
                        if (!re->doc_name) {
                            out->count--;
                            pthread_rwlock_unlock(&e->repo_lock);
                            engine_free_chunk_refs(out);
                            return TV_ERR_OOM;
                        }
                        memcpy(re->doc_name, d->name, nlen + 1u);
                        re->document_id = d->id;
                        re->version_number = v->number;
                        re->chunk_position = ci;
                        re->byte_start = byte_pos;
                    }
                    seen++;
                }
                byte_pos += clen;
            }
        }
    }
    out->total = seen;
    pthread_rwlock_unlock(&e->repo_lock);
    return TV_OK;
}

void engine_free_chunk_refs(ChunkRefsResult *res)
{
    if (!res) return;
    for (size_t i = 0; i < res->count; ++i) {
        free(res->items[i].doc_name);
    }
    free(res->items);
    memset(res, 0, sizeof(*res));
}
