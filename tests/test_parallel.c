#include "dsa/aho_corasick.h"
#include "dsa/vector.h"
#include "engine.h"
#include "os/parallel.h"
#include "os/thread_pool.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ASSERT_TRUE(cond) do {                                              \
    if (!(cond)) {                                                          \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        return 1;                                                           \
    }                                                                       \
} while (0)

typedef struct {
    _Atomic int *hits;
    size_t idx;
} SatArg;

static void sat_worker(void *arg)
{
    SatArg *sa = (SatArg *)arg;
    atomic_fetch_add_explicit(&sa->hits[sa->idx], 1, memory_order_relaxed);
}

static int test_thread_pool_saturation(void)
{
    ThreadPool pool;
    ASSERT_TRUE(pool_init(&pool, 4, 8) == TV_OK);

    enum { N = 120 };
    _Atomic int hits[N];
    SatArg args[N];
    PoolTask tasks[N];
    for (size_t i = 0; i < N; ++i) {
        atomic_init(&hits[i], 0);
        args[i] = (SatArg){ .hits = hits, .idx = i };
        tasks[i] = (PoolTask){ .fn = sat_worker, .arg = &args[i] };
    }

    ASSERT_TRUE(pool_run(&pool, tasks, N) == TV_OK);
    for (size_t i = 0; i < N; ++i) {
        ASSERT_TRUE(atomic_load(&hits[i]) == 1);
    }
    ASSERT_TRUE(pool.max_occupancy > 0 && pool.max_occupancy <= 8);

    pool_destroy(&pool);
    return 0;
}

static int cmp_match(const void *a, const void *b)
{
    const Match *ma = (const Match *)a;
    const Match *mb = (const Match *)b;
    if (ma->start != mb->start) return (ma->start < mb->start) ? -1 : 1;
    if (ma->length != mb->length) return (ma->length < mb->length) ? -1 : 1;
    if (ma->id != mb->id) return (ma->id < mb->id) ? -1 : 1;
    return 0;
}

static int test_parallel_match_boundary_equivalence(void)
{
    Automaton ac;
    ASSERT_TRUE(ac_init(&ac) == TV_OK);

    /* Pattern of length 40 > region_size 17 to stress cross-boundary overlap. */
    uint8_t p1[40], p2[25], p3[10];
    for (size_t i = 0; i < 40; ++i) p1[i] = (uint8_t)('a' + (i % 5u));
    for (size_t i = 0; i < 25; ++i) p2[i] = (uint8_t)('a' + (i % 5u));
    for (size_t i = 0; i < 10; ++i) p3[i] = (uint8_t)('b' + (i % 3u));

    ASSERT_TRUE(ac_insert(&ac, p1, 40, 1) == TV_OK);
    ASSERT_TRUE(ac_insert(&ac, p2, 25, 2) == TV_OK);
    ASSERT_TRUE(ac_insert(&ac, p3, 10, 3) == TV_OK);
    ASSERT_TRUE(ac_build(&ac) == TV_OK);

    uint8_t text[2048];
    uint32_t rng = 0x98765432u;
    for (size_t i = 0; i < sizeof(text); ++i) {
        rng = rng * 1664525u + 1013904223u;
        text[i] = (uint8_t)('a' + ((rng >> 24) % 5u));
    }
    memcpy(text + 10, p1, 40);
    memcpy(text + 300, p2, 25);
    memcpy(text + 1020, p1, 40);

    MatchVec serial_mv;
    match_vec_init(&serial_mv);
    ASSERT_TRUE(parallel_match(NULL, &ac, text, sizeof(text), 17, 100000, true, &serial_mv, NULL) == TV_OK);
    qsort(serial_mv.items, serial_mv.count, sizeof(Match), cmp_match);

    size_t workers_list[3] = {2, 4, 8};
    size_t regions[3] = {17, 64, 512};
    for (size_t wi = 0; wi < 3; ++wi) {
        ThreadPool pool;
        ASSERT_TRUE(pool_init(&pool, workers_list[wi], 16) == TV_OK);
        for (size_t ri = 0; ri < 3; ++ri) {
            MatchVec par_mv;
            match_vec_init(&par_mv);
            ASSERT_TRUE(parallel_match(&pool, &ac, text, sizeof(text), regions[ri], 100000, false, &par_mv, NULL) == TV_OK);
            ASSERT_TRUE(par_mv.count == serial_mv.count);
            qsort(par_mv.items, par_mv.count, sizeof(Match), cmp_match);
            ASSERT_TRUE(memcmp(par_mv.items, serial_mv.items, par_mv.count * sizeof(Match)) == 0);
            match_vec_free(&par_mv);
        }
        pool_destroy(&pool);
    }

    match_vec_free(&serial_mv);
    ac_destroy(&ac);
    return 0;
}

static int test_parallel_engine_duplicate_misses(void)
{
    char dir[64];
    strcpy(dir, "/tmp/tv_par_XXXXXX");
    char *r = mkdtemp(dir);
    (void)r;

    TvConfig cfg = tv_default_config();
    cfg.workers = 4;
    cfg.hash_batch = 4;
    cfg.match_region = 4096;

    Engine *e = NULL;
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);

    /* 16 KiB input = 32 identical 512-byte blocks of 'X' (no spaces -> 512B chunks). */
    size_t len = 16384;
    uint8_t *buf = malloc(len);
    ASSERT_TRUE(buf != NULL);
    memset(buf, 'X', len);

    ImportResult ir;
    ASSERT_TRUE(engine_create(e, "big_rep.txt", buf, len, &ir) == TV_OK);
    ASSERT_TRUE(ir.new_unique_chunks == 1);
    ASSERT_TRUE(ir.manifest_refs == 32);

    ByteBuf out;
    ASSERT_TRUE(engine_restore(e, 1, 1, &out) == TV_OK);
    ASSERT_TRUE(out.len == len && memcmp(out.data, buf, len) == 0);
    byte_buf_free(&out);

    OperationStatus st;
    ASSERT_TRUE(engine_get_status(e, &st) == TV_OK);
    ASSERT_TRUE(!st.busy && st.workers == 4);

    free(buf);
    engine_close(e);

    char p[128];
    snprintf(p, sizeof(p), "%s/chunks.dat", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/catalog.dat", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/repo.lock", dir); unlink(p);
    rmdir(dir);
    return 0;
}

int run_parallel_tests(void)
{
    int rc = 0;
    rc |= test_thread_pool_saturation();
    rc |= test_parallel_match_boundary_equivalence();
    rc |= test_parallel_engine_duplicate_misses();
    return rc;
}

