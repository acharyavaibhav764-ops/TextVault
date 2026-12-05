#include "dsa/catalog.h"
#include "dsa/chunk_table.h"
#include "dsa/hash_table.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include "os/binary_io.h"
#include "os/catalog_log.h"
#include "os/storage.h"
#include <fcntl.h>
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

static void make_temp_dir(char out[64])
{
    strcpy(out, "/tmp/tv_stor_XXXXXX");
    char *r = mkdtemp(out);
    (void)r;
}

static void rm_repo_dir(const char *dir)
{
    char p[128];
    snprintf(p, sizeof(p), "%s/chunks.dat", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/catalog.dat", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/repo.lock", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/chunks.compact.tmp", dir); unlink(p);
    rmdir(dir);
}

static int test_le_helpers(void)
{
    uint8_t b4[4];
    put_u32_le(b4, 42u);
    ASSERT_TRUE(b4[0] == 0x2Au && b4[1] == 0 && b4[2] == 0 && b4[3] == 0);
    ASSERT_TRUE(get_u32_le(b4) == 42u);

    uint8_t b8[8];
    put_u64_le(b8, 0x0102030405060708ULL);
    ASSERT_TRUE(get_u64_le(b8) == 0x0102030405060708ULL);
    return 0;
}

/* Section 6.4 two-chunk fixture: C1="HI" (offset 64), C2="im vaibhav" (offset 114, next 124). */
static int test_two_chunk_offsets_and_tail_recovery(void)
{
    char dir[64];
    make_temp_dir(dir);

    TvConfig cfg = tv_default_config();
    ChunkTable ct;
    HashTable ht;
    ChunkStore s;
    ASSERT_TRUE(chunk_table_init(&ct, cfg.min_pattern) == TV_OK);
    ASSERT_TRUE(ht_init(&ht, 64) == TV_OK);
    ASSERT_TRUE(store_open(&s, dir, &cfg, &ct, &ht) == TV_OK);

    const uint8_t *c1 = (const uint8_t *)"HI";
    const uint8_t *c2 = (const uint8_t *)"im vaibhav";
    uint8_t d1[32], d2[32];
    ASSERT_TRUE(sha256_bytes(c1, 2, d1) == 0);
    ASSERT_TRUE(sha256_bytes(c2, 10, d2) == 0);

    uint64_t off1 = 0, off2 = 0;
    ASSERT_TRUE(store_append(&s, 1, c1, 2, d1, &off1) == TV_OK);
    ASSERT_TRUE(store_append(&s, 2, c2, 10, d2, &off2) == TV_OK);
    ASSERT_TRUE(store_sync(&s) == TV_OK);

    ASSERT_TRUE(off1 == 64u);
    ASSERT_TRUE(off2 == 114u);
    ASSERT_TRUE(s.file_size == 124u);

    /* Append a torn 10-byte tail to simulate interrupted write */
    uint8_t junk[10] = {'C', 'H', 'K', '1', 99, 0, 0, 0, 1, 0};
    ASSERT_TRUE(write_all(s.fd, junk, sizeof(junk)) == TV_OK);
    store_close(&s);
    ht_destroy(&ht);
    chunk_table_destroy(&ct);

    /* Reopen: should truncate incomplete tail back to 124 bytes and load C1, C2 */
    ASSERT_TRUE(chunk_table_init(&ct, cfg.min_pattern) == TV_OK);
    ASSERT_TRUE(ht_init(&ht, 64) == TV_OK);
    ASSERT_TRUE(store_open(&s, dir, &cfg, &ct, &ht) == TV_OK);
    ASSERT_TRUE(s.recovered_tail == true);
    ASSERT_TRUE(s.file_size == 124u);
    ASSERT_TRUE(s.next_chunk_id == 3u);

    const ChunkMeta *m1 = chunk_table_get(&ct, 1);
    const ChunkMeta *m2 = chunk_table_get(&ct, 2);
    ASSERT_TRUE(m1 != NULL && m1->offset == 64u && m1->length == 2u);
    ASSERT_TRUE(m2 != NULL && m2->offset == 114u && m2->length == 10u);

    uint8_t buf[16];
    ASSERT_TRUE(store_read(&s, m2, buf, sizeof(buf)) == TV_OK);
    ASSERT_TRUE(memcmp(buf, c2, 10) == 0);

    store_close(&s);
    ht_destroy(&ht);
    chunk_table_destroy(&ct);
    rm_repo_dir(dir);
    return 0;
}

static int test_corrupt_checksum_fails_closed(void)
{
    char dir[64];
    make_temp_dir(dir);

    TvConfig cfg = tv_default_config();
    Catalog cat;
    CatalogLog log;
    ASSERT_TRUE(catalog_init(&cat) == TV_OK);
    ASSERT_TRUE(catalog_log_open_replay(&log, dir, &cfg, &cat) == TV_OK);

    ByteBuf rec;
    uint8_t doc_dig[32] = {0};
    ChunkId cids[1] = {1};
    ASSERT_TRUE(catalog_log_encode_create(1, 1000, "doc.txt", 10, doc_dig, cids, 1, &rec) == TV_OK);
    /* Corrupt one byte of checksum */
    rec.data[rec.len - 1u] ^= 0xFFu;
    ASSERT_TRUE(catalog_log_append_sync(&log, rec.data, rec.len) == TV_OK);
    byte_buf_free(&rec);
    catalog_log_close(&log);
    catalog_destroy(&cat);

    ASSERT_TRUE(catalog_init(&cat) == TV_OK);
    ASSERT_TRUE(catalog_log_open_replay(&log, dir, &cfg, &cat) == TV_ERR_CORRUPT);
    catalog_destroy(&cat);

    rm_repo_dir(dir);
    return 0;
}

int run_storage_tests(void)
{
    int rc = 0;
    rc |= test_le_helpers();
    rc |= test_two_chunk_offsets_and_tail_recovery();
    rc |= test_corrupt_checksum_fails_closed();
    return rc;
}
