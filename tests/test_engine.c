#include "engine.h"
#include "dsa/vector.h"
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
    strcpy(out, "/tmp/tv_eng_XXXXXX");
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

static int test_engine_lifecycle_and_dedup(void)
{
    char dir[64];
    make_temp_dir(dir);

    TvConfig cfg = tv_default_config();
    Engine *e = NULL;
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);

    /* Create empty document */
    ImportResult ir;
    ASSERT_TRUE(engine_create(e, "empty.txt", (const uint8_t *)"", 0, &ir) == TV_OK);
    ASSERT_TRUE(ir.document_id == 1 && ir.version == 1 && ir.manifest_refs == 0);

    /* Duplicate active name rejected */
    ASSERT_TRUE(engine_create(e, "empty.txt", (const uint8_t *)"x", 1, &ir) == TV_ERR_CONFLICT);

    /* Create doc with repeated 256-byte chunks */
    uint8_t buf[512];
    memset(buf, 'A', 256);
    memset(buf + 256, 'A', 256);
    ASSERT_TRUE(engine_create(e, "rep.txt", buf, sizeof(buf), &ir) == TV_OK);
    ASSERT_TRUE(ir.document_id == 2 && ir.version == 1);
    ASSERT_TRUE(ir.new_unique_chunks == 1);
    ASSERT_TRUE(ir.manifest_refs == 1);

    /* Unchanged add-version returns unchanged=true and does not create v2 */
    ASSERT_TRUE(engine_add_version(e, 2, buf, sizeof(buf), &ir) == TV_OK);
    ASSERT_TRUE(ir.unchanged == true && ir.version == 1);

    /* Add v2 with different bytes */
    uint8_t buf2[600];
    memset(buf2, 'B', 512);
    memset(buf2 + 512, 'C', 88);
    ASSERT_TRUE(engine_add_version(e, 2, buf2, sizeof(buf2), &ir) == TV_OK);
    ASSERT_TRUE(ir.unchanged == false && ir.version == 2);

    /* Add v3 reverting to buf (reuses existing chunk via AC or SHA) */
    ASSERT_TRUE(engine_add_version(e, 2, buf, sizeof(buf), &ir) == TV_OK);
    ASSERT_TRUE(ir.unchanged == false && ir.version == 3);
    ASSERT_TRUE(ir.new_unique_chunks == 0);
    ASSERT_TRUE(ir.ac_reused_bytes + ir.hash_reused_bytes == sizeof(buf));

    engine_close(e);

    /* Reopen and verify every version restores byte-for-byte */
    TvStatus ost = engine_open(&e, dir, &cfg);
    if (ost != TV_OK) fprintf(stderr, "reopen1 failed: %s\n", tv_status_str(ost));
    ASSERT_TRUE(ost == TV_OK);
    VerifyResult vr;
    ASSERT_TRUE(engine_verify(e, &vr) == TV_OK);
    ASSERT_TRUE(vr.ok && vr.docs_checked == 2 && vr.versions_checked == 4);

    ByteBuf out;
    ASSERT_TRUE(engine_restore(e, 1, 1, &out) == TV_OK);
    ASSERT_TRUE(out.len == 0);
    byte_buf_free(&out);

    ASSERT_TRUE(engine_restore(e, 2, 1, &out) == TV_OK);
    ASSERT_TRUE(out.len == sizeof(buf) && memcmp(out.data, buf, sizeof(buf)) == 0);
    byte_buf_free(&out);

    ASSERT_TRUE(engine_restore(e, 2, 2, &out) == TV_OK);
    ASSERT_TRUE(out.len == sizeof(buf2) && memcmp(out.data, buf2, sizeof(buf2)) == 0);
    byte_buf_free(&out);

    ASSERT_TRUE(engine_restore(e, 2, 3, &out) == TV_OK);
    ASSERT_TRUE(out.len == sizeof(buf) && memcmp(out.data, buf, sizeof(buf)) == 0);
    byte_buf_free(&out);

    engine_close(e);
    rm_repo_dir(dir);
    return 0;
}

static int test_ac_prefix_shift_and_cross_doc(void)
{
    char dir[64];
    make_temp_dir(dir);

    TvConfig cfg = tv_default_config();
    Engine *e = NULL;
    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);

    /* Build a 900-byte document with distinct chunks (> 32B) */
    uint8_t doc1[900];
    for (size_t i = 0; i < sizeof(doc1); ++i) {
        doc1[i] = (i % 20u == 19u) ? (uint8_t)' ' : (uint8_t)('A' + (i / 20u) % 26u);
    }

    ImportResult ir;
    ASSERT_TRUE(engine_create(e, "notes.txt", doc1, sizeof(doc1), &ir) == TV_OK);
    ASSERT_TRUE(ir.new_unique_chunks >= 3);

    /* Insert a 13-byte prefix at the very start to shift all subsequent offsets */
    uint8_t doc1_v2[913];
    memcpy(doc1_v2, "SHIFT_PREFIX ", 13);
    memcpy(doc1_v2 + 13, doc1, sizeof(doc1));
    ASSERT_TRUE(engine_add_version(e, 1, doc1_v2, sizeof(doc1_v2), &ir) == TV_OK);
    ASSERT_TRUE(ir.ac_reused_bytes > 0);

    /* Cross-document sharing with doc2 (contains chunk [240, 480) of doc1) */
    ASSERT_TRUE(engine_create(e, "copy.txt", doc1 + 100, 500, &ir) == TV_OK);
    ASSERT_TRUE(ir.ac_reused_bytes > 0);

    engine_close(e);

    ASSERT_TRUE(engine_open(&e, dir, &cfg) == TV_OK);
    VerifyResult vr;
    ASSERT_TRUE(engine_verify(e, &vr) == TV_OK);
    ASSERT_TRUE(vr.ok && vr.docs_checked == 2 && vr.versions_checked == 3);

    ByteBuf out;
    ASSERT_TRUE(engine_restore(e, 1, 2, &out) == TV_OK);
    ASSERT_TRUE(out.len == sizeof(doc1_v2) && memcmp(out.data, doc1_v2, sizeof(doc1_v2)) == 0);
    byte_buf_free(&out);

    engine_close(e);
    rm_repo_dir(dir);
    return 0;
}

int run_engine_tests(void)
{
    int rc = 0;
    rc |= test_engine_lifecycle_and_dedup();
    rc |= test_ac_prefix_shift_and_cross_doc();
    return rc;
}
