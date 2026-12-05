#include "dsa/aho_corasick.h"
#include "dsa/chunk_table.h"
#include "dsa/chunker.h"
#include "dsa/hash_table.h"
#include "dsa/optimizer.h"
#include "dsa/queue.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ASSERT_TRUE(cond) do {                                              \
    if (!(cond)) {                                                          \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        return 1;                                                           \
    }                                                                       \
} while (0)

static int test_vector(void)
{
    ByteBuf b;
    byte_buf_init(&b);
    ASSERT_TRUE(byte_buf_append(&b, (const uint8_t *)"hello ", 6) == TV_OK);
    ASSERT_TRUE(byte_buf_append(&b, (const uint8_t *)"world", 5) == TV_OK);
    ASSERT_TRUE(b.len == 11);
    ASSERT_TRUE(memcmp(b.data, "hello world", 11) == 0);
    byte_buf_free(&b);

    SpanVec sv;
    span_vec_init(&sv);
    for (uint32_t i = 0; i < 100; ++i) {
        ASSERT_TRUE(span_vec_push(&sv, (Span){ i * 10u, 10u, i + 1u }) == TV_OK);
    }
    ASSERT_TRUE(sv.count == 100);
    ASSERT_TRUE(sv.items[99].chunk_id == 100u);
    span_vec_free(&sv);
    return 0;
}

static int test_queue(void)
{
    PtrRing r;
    ASSERT_TRUE(ptr_ring_init(&r, 4) == TV_OK);
    ASSERT_TRUE(ptr_ring_empty(&r));

    int vals[6] = {10, 20, 30, 40, 50, 60};
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(ptr_ring_push(&r, &vals[i]) == TV_OK);
    }
    ASSERT_TRUE(ptr_ring_full(&r));
    ASSERT_TRUE(ptr_ring_push(&r, &vals[4]) == TV_ERR_LIMIT);

    void *out = NULL;
    ASSERT_TRUE(ptr_ring_pop(&r, &out) == TV_OK && *(int *)out == 10);
    ASSERT_TRUE(ptr_ring_pop(&r, &out) == TV_OK && *(int *)out == 20);
    /* Wraparound push */
    ASSERT_TRUE(ptr_ring_push(&r, &vals[4]) == TV_OK);
    ASSERT_TRUE(ptr_ring_push(&r, &vals[5]) == TV_OK);
    ASSERT_TRUE(ptr_ring_full(&r));

    int expected[4] = {30, 40, 50, 60};
    for (int i = 0; i < 4; ++i) {
        ASSERT_TRUE(ptr_ring_pop(&r, &out) == TV_OK && *(int *)out == expected[i]);
    }
    ASSERT_TRUE(ptr_ring_empty(&r));
    ptr_ring_destroy(&r);

    IdxDeque dq;
    ASSERT_TRUE(idx_deque_init(&dq, 4) == TV_OK);
    ASSERT_TRUE(idx_deque_empty(&dq));
    for (size_t i = 1; i <= 10; ++i) {
        ASSERT_TRUE(idx_deque_push_back_grow(&dq, i) == TV_OK);
    }
    ASSERT_TRUE(idx_deque_front(&dq) == 1);
    ASSERT_TRUE(idx_deque_back(&dq) == 10);

    size_t v = 0;
    ASSERT_TRUE(idx_deque_pop_front(&dq, &v) == TV_OK && v == 1);
    ASSERT_TRUE(idx_deque_pop_back(&dq, &v) == TV_OK && v == 10);
    ASSERT_TRUE(idx_deque_front(&dq) == 2);
    ASSERT_TRUE(idx_deque_back(&dq) == 9);
    idx_deque_destroy(&dq);
    return 0;
}

static int verify_spans_cover(const SpanVec *sv, size_t len, uint32_t max_len)
{
    size_t pos = 0;
    for (size_t i = 0; i < sv->count; ++i) {
        ASSERT_TRUE(sv->items[i].start == pos);
        ASSERT_TRUE(sv->items[i].length >= 1u && sv->items[i].length <= max_len);
        ASSERT_TRUE(sv->items[i].chunk_id == 0);
        pos += sv->items[i].length;
    }
    ASSERT_TRUE(pos == len);
    return 0;
}

static int test_chunker(void)
{
    TvConfig cfg = tv_default_config();
    SpanVec sv;

    /* Empty input */
    span_vec_init(&sv);
    ASSERT_TRUE(chunk_initial((const uint8_t *)"", 0, &cfg, &sv) == TV_OK);
    ASSERT_TRUE(sv.count == 0);
    span_vec_free(&sv);

    /* Short input <= max_chunk */
    const char *short_txt = "Hello TextVault\r\nLine two.";
    span_vec_init(&sv);
    ASSERT_TRUE(chunk_initial((const uint8_t *)short_txt, strlen(short_txt), &cfg, &sv) == TV_OK);
    ASSERT_TRUE(sv.count == 1);
    ASSERT_TRUE(verify_spans_cover(&sv, strlen(short_txt), cfg.max_chunk) == 0);
    span_vec_free(&sv);

    /* No whitespace: 1200 'A' bytes -> 512, 512, 176 */
    uint8_t *nows = malloc(1200);
    ASSERT_TRUE(nows != NULL);
    memset(nows, 'A', 1200);
    span_vec_init(&sv);
    ASSERT_TRUE(chunk_initial(nows, 1200, &cfg, &sv) == TV_OK);
    ASSERT_TRUE(sv.count == 3);
    ASSERT_TRUE(sv.items[0].length == 512 && sv.items[1].length == 512 && sv.items[2].length == 176);
    ASSERT_TRUE(verify_spans_cover(&sv, 1200, cfg.max_chunk) == 0);
    span_vec_free(&sv);
    free(nows);

    /* Natural text with spaces/newlines, deterministic across repeated calls */
    uint8_t text[2048];
    for (size_t i = 0; i < sizeof(text); ++i) {
        text[i] = (i % 17u == 0) ? (uint8_t)' ' : (uint8_t)('a' + (i % 26u));
    }
    SpanVec sv2;
    span_vec_init(&sv);
    span_vec_init(&sv2);
    ASSERT_TRUE(chunk_initial(text, sizeof(text), &cfg, &sv) == TV_OK);
    ASSERT_TRUE(chunk_initial(text, sizeof(text), &cfg, &sv2) == TV_OK);
    ASSERT_TRUE(verify_spans_cover(&sv, sizeof(text), cfg.max_chunk) == 0);
    ASSERT_TRUE(sv.count == sv2.count);
    ASSERT_TRUE(memcmp(sv.items, sv2.items, sv.count * sizeof(Span)) == 0);
    span_vec_free(&sv);
    span_vec_free(&sv2);

    /* Fixed-size baseline */
    span_vec_init(&sv);
    ASSERT_TRUE(chunk_fixed(text, sizeof(text), 256, &sv) == TV_OK);
    ASSERT_TRUE(sv.count == 8);
    ASSERT_TRUE(verify_spans_cover(&sv, sizeof(text), 256) == 0);
    span_vec_free(&sv);
    return 0;
}

static int test_sha256(void)
{
    uint8_t digest[TV_SHA256_BYTES];
    char hex[65];

    ASSERT_TRUE(sha256_bytes((const uint8_t *)"", 0, digest) == 0);
    sha256_to_hex(digest, hex);
    ASSERT_TRUE(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);

    ASSERT_TRUE(sha256_bytes((const uint8_t *)"abc", 3, digest) == 0);
    sha256_to_hex(digest, hex);
    ASSERT_TRUE(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);

    Sha256Ctx *ctx = sha256_ctx_new();
    ASSERT_TRUE(ctx != NULL);
    ASSERT_TRUE(sha256_stream_init(ctx) == 0);
    ASSERT_TRUE(sha256_stream_update(ctx, (const uint8_t *)"ab", 2) == 0);
    ASSERT_TRUE(sha256_stream_update(ctx, (const uint8_t *)"c", 1) == 0);
    ASSERT_TRUE(sha256_stream_final(ctx, digest) == 0);
    sha256_to_hex(digest, hex);
    ASSERT_TRUE(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    sha256_ctx_free(ctx);
    return 0;
}

static int test_hash_table(void)
{
    HashTable ht;
    ASSERT_TRUE(ht_init(&ht, 64) == TV_OK);

    /* Forced bucket collisions (identical first 8 bytes, differing later) */
    uint8_t d1[32] = {1, 2, 3, 4, 5, 6, 7, 8, 10};
    uint8_t d2[32] = {1, 2, 3, 4, 5, 6, 7, 8, 20};
    ASSERT_TRUE(ht_insert(&ht, d1, 10, 1) == TV_OK);
    ASSERT_TRUE(ht_insert(&ht, d2, 10, 2) == TV_OK);
    /* Forced full-digest collision (same digest & length, different value_id) */
    ASSERT_TRUE(ht_insert(&ht, d1, 10, 3) == TV_OK);

    const HashEntry *e = ht_find_head(&ht, d1, 10);
    ASSERT_TRUE(e != NULL);
    uint32_t seen[2] = {e->value_id, 0};
    e = ht_find_next(e, d1, 10);
    ASSERT_TRUE(e != NULL);
    seen[1] = e->value_id;
    ASSERT_TRUE(ht_find_next(e, d1, 10) == NULL);
    ASSERT_TRUE((seen[0] == 1 && seen[1] == 3) || (seen[0] == 3 && seen[1] == 1));

    /* Remove one entry */
    ASSERT_TRUE(ht_remove(&ht, d1, 10, 3) == true);
    ASSERT_TRUE(ht_remove(&ht, d1, 10, 3) == false);
    e = ht_find_head(&ht, d1, 10);
    ASSERT_TRUE(e != NULL && e->value_id == 1 && ht_find_next(e, d1, 10) == NULL);

    /* Resize beyond 0.75 load factor */
    for (uint32_t i = 10; i < 250; ++i) {
        uint8_t d[32] = {0};
        memcpy(d, &i, sizeof(i));
        ASSERT_TRUE(ht_insert(&ht, d, 32, i) == TV_OK);
    }
    ASSERT_TRUE(ht.bucket_count >= 256);
    for (uint32_t i = 10; i < 250; ++i) {
        uint8_t d[32] = {0};
        memcpy(d, &i, sizeof(i));
        const HashEntry *f = ht_find_head(&ht, d, 32);
        ASSERT_TRUE(f != NULL && f->value_id == i);
    }

    ht_destroy(&ht);
    return 0;
}

static int test_chunk_table(void)
{
    ChunkTable ct;
    ASSERT_TRUE(chunk_table_init(&ct, TV_MIN_PATTERN) == TV_OK);

    ChunkMeta m1 = { .offset = 64, .refs = 2, .length = 100, .present = true };
    ChunkMeta m2 = { .offset = 212, .refs = 0, .length = 20, .present = true };
    ASSERT_TRUE(chunk_table_set(&ct, 1, &m1) == TV_OK);
    ASSERT_TRUE(chunk_table_set(&ct, 2, &m2) == TV_OK);

    ASSERT_TRUE(ct.physical_chunks == 2);
    ASSERT_TRUE(ct.live_chunks == 1);
    ASSERT_TRUE(ct.live_unique_bytes == 100);
    ASSERT_TRUE(ct.reclaimable_chunks == 1);
    ASSERT_TRUE(ct.reclaimable_bytes == 48u + 20u);
    ASSERT_TRUE(ct.eligible_ac_bytes == 100);
    ASSERT_TRUE(ct.total_refs == 2);

    ASSERT_TRUE(chunk_table_inc_ref(&ct, 2, 1) == TV_OK);
    ASSERT_TRUE(ct.live_chunks == 2);
    ASSERT_TRUE(ct.reclaimable_chunks == 0);
    ASSERT_TRUE(ct.eligible_ac_bytes == 100); /* 20 < TV_MIN_PATTERN */

    ASSERT_TRUE(chunk_table_dec_ref(&ct, 1, 2) == TV_OK);
    ASSERT_TRUE(ct.live_chunks == 1);
    ASSERT_TRUE(ct.reclaimable_chunks == 1);
    ASSERT_TRUE(ct.reclaimable_bytes == 48u + 100u);
    ASSERT_TRUE(chunk_table_dec_ref(&ct, 1, 1) == TV_ERR_INVALID); /* underflow */

    chunk_table_destroy(&ct);
    return 0;
}

static TvStatus test_match_sink(Match m, void *ctx)
{
    return match_vec_push((MatchVec *)ctx, m);
}

static int cmp_match_tuple(const void *a, const void *b)
{
    const Match *ma = (const Match *)a;
    const Match *mb = (const Match *)b;
    if (ma->start != mb->start) return (ma->start < mb->start) ? -1 : 1;
    if (ma->length != mb->length) return (ma->length < mb->length) ? -1 : 1;
    if (ma->id != mb->id) return (ma->id < mb->id) ? -1 : 1;
    return 0;
}

static int test_aho_corasick(void)
{
    Automaton ac;
    ASSERT_TRUE(ac_init(&ac) == TV_OK);
    ASSERT_TRUE(ac_insert(&ac, (const uint8_t *)"he", 2, 1) == TV_OK);
    ASSERT_TRUE(ac_insert(&ac, (const uint8_t *)"she", 3, 2) == TV_OK);
    ASSERT_TRUE(ac_insert(&ac, (const uint8_t *)"his", 3, 3) == TV_OK);
    ASSERT_TRUE(ac_insert(&ac, (const uint8_t *)"hers", 4, 4) == TV_OK);
    ASSERT_TRUE(ac_build(&ac) == TV_OK);

    const char *text = "ushers";
    MatchVec mv;
    match_vec_init(&mv);
    ASSERT_TRUE(ac_scan_region(&ac, (const uint8_t *)text, strlen(text), 0, strlen(text),
                               test_match_sink, &mv) == TV_OK);
    ASSERT_TRUE(mv.count == 3);
    qsort(mv.items, mv.count, sizeof(Match), cmp_match_tuple);
    ASSERT_TRUE(mv.items[0].start == 1 && mv.items[0].length == 3 && mv.items[0].id == 2); /* she */
    ASSERT_TRUE(mv.items[1].start == 2 && mv.items[1].length == 2 && mv.items[1].id == 1); /* he */
    ASSERT_TRUE(mv.items[2].start == 2 && mv.items[2].length == 4 && mv.items[2].id == 4); /* hers */
    match_vec_free(&mv);
    ac_destroy(&ac);

    /* Deterministic random dictionary vs naive reference matcher (including binary bytes). */
    uint32_t rng = 0x12345678u;
    const char *pats[12] = {
        "abc", "abcd", "bc", "cdef", "ab", "xyz",
        "\x00\x01\x02", "\x01\x02\x03\x04", "aa", "aaa", "aba", "bab"
    };
    uint32_t plen[12] = {3, 4, 2, 4, 2, 3, 3, 4, 2, 3, 3, 3};

    ASSERT_TRUE(ac_init(&ac) == TV_OK);
    for (uint32_t i = 0; i < 12; ++i) {
        ASSERT_TRUE(ac_insert(&ac, (const uint8_t *)pats[i], plen[i], i + 1u) == TV_OK);
    }
    ASSERT_TRUE(ac_build(&ac) == TV_OK);

    uint8_t hay[256];
    for (size_t i = 0; i < sizeof(hay); ++i) {
        rng = rng * 1664525u + 1013904223u;
        uint32_t r = (rng >> 24) % 8u;
        if (r < 4) hay[i] = (uint8_t)('a' + r);
        else if (r == 4) hay[i] = (uint8_t)(rng & 0x03u);
        else hay[i] = (uint8_t)('x' + (r - 5));
    }

    MatchVec ac_mv, ref_mv;
    match_vec_init(&ac_mv);
    match_vec_init(&ref_mv);
    ASSERT_TRUE(ac_scan_region(&ac, hay, sizeof(hay), 0, sizeof(hay),
                               test_match_sink, &ac_mv) == TV_OK);

    for (size_t pos = 0; pos < sizeof(hay); ++pos) {
        for (uint32_t p = 0; p < 12; ++p) {
            if (pos + plen[p] <= sizeof(hay) && memcmp(hay + pos, pats[p], plen[p]) == 0) {
                ASSERT_TRUE(match_vec_push(&ref_mv, (Match){ (uint32_t)pos, plen[p], p + 1u }) == TV_OK);
            }
        }
    }

    ASSERT_TRUE(ac_mv.count == ref_mv.count);
    qsort(ac_mv.items, ac_mv.count, sizeof(Match), cmp_match_tuple);
    qsort(ref_mv.items, ref_mv.count, sizeof(Match), cmp_match_tuple);
    ASSERT_TRUE(memcmp(ac_mv.items, ref_mv.items, ac_mv.count * sizeof(Match)) == 0);

    match_vec_free(&ac_mv);
    match_vec_free(&ref_mv);
    ac_destroy(&ac);

    /* Greedy optimizer test */
    TvConfig cfg = tv_default_config();
    const char *gtxt = "XXABCDEFGYY";
    MatchVec gmv;
    match_vec_init(&gmv);
    ASSERT_TRUE(match_vec_push(&gmv, (Match){2, 4, 10}) == TV_OK); /* ABCD */
    ASSERT_TRUE(match_vec_push(&gmv, (Match){2, 3, 11}) == TV_OK); /* ABC */
    ASSERT_TRUE(match_vec_push(&gmv, (Match){5, 4, 12}) == TV_OK); /* DEFG */
    SpanVec gsv;
    span_vec_init(&gsv);
    ASSERT_TRUE(optimize_greedy((const uint8_t *)gtxt, strlen(gtxt), &gmv, &cfg, &gsv) == TV_OK);
    ASSERT_TRUE(gsv.count == 3);
    ASSERT_TRUE(gsv.items[0].start == 0 && gsv.items[0].length == 2 && gsv.items[0].chunk_id == 0);
    ASSERT_TRUE(gsv.items[1].start == 2 && gsv.items[1].length == 4 && gsv.items[1].chunk_id == 10);
    ASSERT_TRUE(gsv.items[2].start == 6 && gsv.items[2].length == 5 && gsv.items[2].chunk_id == 0);
    span_vec_free(&gsv);
    match_vec_free(&gmv);
    return 0;
}

static int test_optimizer_dp(void)
{
    TvConfig cfg = tv_default_config();

    /* 1. Greedy counterexample: ABCD, ABC, DEFG on ABCDEFG */
    MatchVec mv;
    match_vec_init(&mv);
    ASSERT_TRUE(match_vec_push(&mv, (Match){0, 4, 1}) == TV_OK); /* ABCD */
    ASSERT_TRUE(match_vec_push(&mv, (Match){0, 3, 2}) == TV_OK); /* ABC */
    ASSERT_TRUE(match_vec_push(&mv, (Match){3, 4, 3}) == TV_OK); /* DEFG */

    SpanVec sv;
    span_vec_init(&sv);
    ASSERT_TRUE(optimize_max_reuse_dp(7, &mv, &cfg, &sv) == TV_OK);
    ASSERT_TRUE(sv.count == 2 && sv.items[0].chunk_id == 2 && sv.items[1].chunk_id == 3);
    span_vec_free(&sv);

    uint64_t cost = 0;
    span_vec_init(&sv);
    ASSERT_TRUE(optimize_cost(7, &mv, &cfg, &sv, &cost) == TV_OK);
    ASSERT_TRUE(sv.count == 2 && sv.items[0].chunk_id == 2 && sv.items[1].chunk_id == 3);
    ASSERT_TRUE(cost == 8u); /* 2 * R = 8 */
    span_vec_free(&sv);
    match_vec_free(&mv);

    /* 2. 40-byte middle match vs 200-byte single new span (252 < 268) */
    match_vec_init(&mv);
    ASSERT_TRUE(match_vec_push(&mv, (Match){80, 40, 10}) == TV_OK);
    span_vec_init(&sv);
    ASSERT_TRUE(optimize_cost(200, &mv, &cfg, &sv, &cost) == TV_OK);
    ASSERT_TRUE(sv.count == 1 && sv.items[0].chunk_id == 0 && sv.items[0].length == 200);
    ASSERT_TRUE(cost == 48u + 4u + 200u);
    span_vec_free(&sv);
    match_vec_free(&mv);

    /* 3. Empty input & no-match input */
    match_vec_init(&mv);
    span_vec_init(&sv);
    ASSERT_TRUE(optimize_cost(0, &mv, &cfg, &sv, &cost) == TV_OK);
    ASSERT_TRUE(sv.count == 0 && cost == 0);
    span_vec_free(&sv);

    span_vec_init(&sv);
    ASSERT_TRUE(optimize_cost(600, &mv, &cfg, &sv, &cost) == TV_OK);
    ASSERT_TRUE(sv.count == 2 && sv.items[0].length == 512 && sv.items[1].length == 88);
    ASSERT_TRUE(cost == 2u * (48u + 4u) + 600u);
    span_vec_free(&sv);
    match_vec_free(&mv);

    /* 4. 200 deterministic random fixtures: deque DP == brute-force DP oracle */
    uint32_t rng = 0xCAFEBABEu;
    TvConfig small_cfg = cfg;
    small_cfg.max_chunk = 64u;

    for (int trial = 0; trial < 200; ++trial) {
        rng = rng * 1664525u + 1013904223u;
        size_t n = 1u + (rng % 180u);
        match_vec_init(&mv);
        size_t nm = (rng >> 8) % 25u;
        for (size_t k = 0; k < nm; ++k) {
            rng = rng * 1664525u + 1013904223u;
            uint32_t st_pos = rng % (uint32_t)n;
            uint32_t max_l = (uint32_t)(n - st_pos);
            if (max_l > 80u) max_l = 80u;
            uint32_t len_m = 1u + ((rng >> 12) % max_l);
            ChunkId cid = 1u + ((rng >> 20) % 50u);
            ASSERT_TRUE(match_vec_push(&mv, (Match){ st_pos, len_m, cid }) == TV_OK);
        }

        SpanVec dq_sv, br_sv;
        span_vec_init(&dq_sv);
        span_vec_init(&br_sv);
        uint64_t dq_cost = 0, br_cost = 0;
        ASSERT_TRUE(optimize_cost(n, &mv, &small_cfg, &dq_sv, &dq_cost) == TV_OK);
        ASSERT_TRUE(optimize_cost_brute(n, &mv, &small_cfg, &br_sv, &br_cost) == TV_OK);

        ASSERT_TRUE(dq_cost == br_cost);
        ASSERT_TRUE(dq_sv.count == br_sv.count);
        ASSERT_TRUE(memcmp(dq_sv.items, br_sv.items, dq_sv.count * sizeof(Span)) == 0);

        /* Verify exact coverage and modeled cost sum */
        size_t pos = 0;
        uint64_t sum_cost = 0;
        for (size_t i = 0; i < dq_sv.count; ++i) {
            ASSERT_TRUE(dq_sv.items[i].start == pos);
            ASSERT_TRUE(dq_sv.items[i].length >= 1u);
            if (dq_sv.items[i].chunk_id == 0) {
                ASSERT_TRUE(dq_sv.items[i].length <= small_cfg.max_chunk);
                sum_cost += 48u + 4u + dq_sv.items[i].length;
            } else {
                sum_cost += 4u;
            }
            pos += dq_sv.items[i].length;
        }
        ASSERT_TRUE(pos == n);
        ASSERT_TRUE(sum_cost == dq_cost);

        span_vec_free(&dq_sv);
        span_vec_free(&br_sv);
        match_vec_free(&mv);
    }

    return 0;
}

int run_dsa_tests(void)
{
    int rc = 0;
    rc |= test_vector();
    rc |= test_queue();
    rc |= test_chunker();
    rc |= test_sha256();
    rc |= test_hash_table();
    rc |= test_chunk_table();
    rc |= test_aho_corasick();
    rc |= test_optimizer_dp();
    return rc;
}
