#include "dsa/sha256.h"
#include "dsa/vector.h"
#include "engine.h"
#include "os/binary_io.h"
#include "os/storage.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define ASSERT_TRUE(cond) do {                                              \
    if (!(cond)) {                                                          \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
        return 1;                                                           \
    }                                                                       \
} while (0)

static void make_temp_dir(char out[64])
{
    strcpy(out, "/tmp/tv_rec_XXXXXX");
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

static int test_delete_and_reclaim_lifecycle(void)
{
    char dir[64];
    make_temp_dir(dir);

    TvConfig cfg = tv_default_config();
    Engine *e = NULL;
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);

    /* Shared 200-byte block + unique tails (no spaces -> 200+200 = 400 <= 512, so use 300+300 = 600) */
    uint8_t shared[300], uniqA1[300], uniqA2[300], uniqB[300];
    memset(shared, 'S', sizeof(shared));
    memset(uniqA1, 'A', sizeof(uniqA1));
    memset(uniqA2, 'X', sizeof(uniqA2));
    memset(uniqB,  'B', sizeof(uniqB));

    /* Make docA v1 = shared + ' ' + uniqA1 (whitespace split at 301) */
    uint8_t docA_v1[601];
    memcpy(docA_v1, shared, 300);
    docA_v1[300] = ' ';
    memcpy(docA_v1 + 301, uniqA1, 300);

    uint8_t docA_v2[601];
    memcpy(docA_v2, shared, 300);
    docA_v2[300] = ' ';
    memcpy(docA_v2 + 301, uniqA2, 300);

    uint8_t docB_v1[601];
    memcpy(docB_v1, shared, 300);
    docB_v1[300] = ' ';
    memcpy(docB_v1 + 301, uniqB, 300);

    ImportResult ir;
    ASSERT_TRUE(engine_create(e, "docA.txt", docA_v1, sizeof(docA_v1), &ir) == TV_OK);
    ASSERT_TRUE(engine_add_version(e, 1, docA_v2, sizeof(docA_v2), &ir) == TV_OK);
    ASSERT_TRUE(engine_create(e, "docB.txt", docB_v1, sizeof(docB_v1), &ir) == TV_OK);

    /* Delete docA (2 versions) */
    DeleteResult dr;
    ASSERT_TRUE(engine_delete(e, 1, &dr) == TV_OK);
    ASSERT_TRUE(dr.document_id == 1 && dr.versions_deleted == 2);
    ASSERT_TRUE(dr.newly_zero_ref_chunks == 2);
    ASSERT_TRUE(dr.newly_reclaimable_bytes == 2u * (48u + 300u));

    /* Repeated delete returns not found */
    ASSERT_TRUE(engine_delete(e, 1, &dr) == TV_ERR_NOT_FOUND);

    /* Deleted docA cannot be restored; docB restores intact */
    ByteBuf out;
    ASSERT_TRUE(engine_restore(e, 1, 1, &out) == TV_ERR_NOT_FOUND);
    ASSERT_TRUE(engine_restore(e, 2, 1, &out) == TV_OK);
    ASSERT_TRUE(out.len == sizeof(docB_v1) && memcmp(out.data, docB_v1, sizeof(docB_v1)) == 0);
    byte_buf_free(&out);

    /* Reusing deleted name gets new doc ID 3 (never 1) */
    ASSERT_TRUE(engine_create(e, "docA.txt", docB_v1, sizeof(docB_v1), &ir) == TV_OK);
    ASSERT_TRUE(ir.document_id == 3);

    /* Reclaim dead space */
    ReclaimResult rr;
    ASSERT_TRUE(engine_reclaim(e, &rr) == TV_OK);
    ASSERT_TRUE(!rr.noop && rr.chunks_removed == 2);
    ASSERT_TRUE(rr.bytes_reclaimed == 2u * (48u + 300u));

    /* Second reclaim is a no-op */
    ASSERT_TRUE(engine_reclaim(e, &rr) == TV_OK);
    ASSERT_TRUE(rr.noop && rr.bytes_reclaimed == 0);

    engine_close(e);

    /* Reopen and verify all surviving versions */
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);
    VerifyResult vr;
    ASSERT_TRUE(engine_verify(e, &vr) == TV_OK);
    ASSERT_TRUE(vr.ok && vr.docs_checked == 2 && vr.versions_checked == 2);
    engine_close(e);

    rm_repo_dir(dir);
    return 0;
}

static int test_fork_orphan_and_compaction_tmp_recovery(void)
{
    char dir[64];
    make_temp_dir(dir);

    TvConfig cfg = tv_default_config();
    Engine *e = NULL;
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);
    ImportResult ir;
    ASSERT_TRUE(engine_create(e, "base.txt", (const uint8_t *)"hello base", 10, &ir) == TV_OK);
    engine_close(e);

    /* Fork child: append an orphan chunk to chunks.dat without updating catalog.dat */
    const uint8_t *orphan_data = (const uint8_t *)"ORPHAN_PAYLOAD_12345";
    size_t orphan_len = strlen((const char *)orphan_data);

    pid_t pid = fork();
    ASSERT_TRUE(pid >= 0);
    if (pid == 0) {
        ChunkTable ct;
        HashTable ht;
        ChunkStore s;
        if (chunk_table_init(&ct, cfg.min_pattern) != TV_OK) _exit(2);
        if (ht_init(&ht, 64) != TV_OK) _exit(3);
        if (store_open(&s, dir, &cfg, &ct, &ht) != TV_OK) _exit(4);

        uint8_t dig[TV_SHA256_BYTES];
        sha256_bytes(orphan_data, orphan_len, dig);
        uint64_t off = 0;
        if (store_append(&s, s.next_chunk_id, orphan_data, (uint32_t)orphan_len, dig, &off) != TV_OK) _exit(5);
        if (store_sync(&s) != TV_OK) _exit(6);
        /* Create abandoned chunks.compact.tmp as if killed pre-rename */
        char tmp_path[128];
        snprintf(tmp_path, sizeof(tmp_path), "%s/chunks.compact.tmp", dir);
        int tfd = open(tmp_path, O_CREAT | O_WRONLY, 0644);
        if (tfd >= 0) close(tfd);
        _exit(0);
    }

    int status = 0;
    ASSERT_TRUE(waitpid(pid, &status, 0) == pid);
    ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* Parent reopens: tmp file cleaned, orphan present with refs=0, uploading orphan revives it */
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);
    char tmp_path[128];
    snprintf(tmp_path, sizeof(tmp_path), "%s/chunks.compact.tmp", dir);
    struct stat st_tmp;
    ASSERT_TRUE(stat(tmp_path, &st_tmp) != 0);

    RepoStats rs;
    ASSERT_TRUE(engine_get_stats(e, &rs) == TV_OK);
    ASSERT_TRUE(rs.reclaimable_chunks == 1);

    ASSERT_TRUE(engine_create(e, "revive.txt", orphan_data, orphan_len, &ir) == TV_OK);
    ASSERT_TRUE(ir.new_unique_chunks == 0);
    ASSERT_TRUE(ir.hash_reused_bytes == orphan_len);

    VerifyResult vr;
    ASSERT_TRUE(engine_verify(e, &vr) == TV_OK);
    ASSERT_TRUE(vr.ok && vr.docs_checked == 2);
    engine_close(e);

    /* Truncate chunks.dat to break live reference -> reopen must fail closed */
    char cpath[128];
    snprintf(cpath, sizeof(cpath), "%s/chunks.dat", dir);
    ASSERT_TRUE(truncate(cpath, TV_CHUNK_FILE_HEADER_BYTES) == 0);
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_ERR_CORRUPT);

    rm_repo_dir(dir);
    return 0;
}

int run_recovery_tests(void)
{
    int rc = 0;
    rc |= test_delete_and_reclaim_lifecycle();
    rc |= test_fork_orphan_and_compaction_tmp_recovery();
    return rc;
}

