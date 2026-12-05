#include "bench/dataset.h"
#include "dsa/vector.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t next_rng(uint32_t *s)
{
    *s = (*s) * 1664525u + 1013904223u;
    return *s;
}

static const char *WORDS[] = {
    "system", "memory", "chunk", "thread", "mutex", "offset", "buffer", "record",
    "catalog", "version", "pointer", "hash", "digest", "storage", "compact", "index",
    "automaton", "failure", "output", "prefix", "suffix", "window", "deque", "cost",
    "optimal", "parallel", "worker", "queue", "semaphore", "barrier", "journal", "restore"
};

static TvStatus append_sentence(ByteBuf *b, uint32_t *rng)
{
    char line[256];
    int pos = 0;
    uint32_t nw = 8u + (next_rng(rng) % 7u);
    for (uint32_t i = 0; i < nw; ++i) {
        const char *w = WORDS[next_rng(rng) % (sizeof(WORDS) / sizeof(WORDS[0]))];
        int n = snprintf(line + pos, sizeof(line) - (size_t)pos, "%s%s",
                         (i == 0) ? "" : " ", w);
        if (n < 0 || pos + n >= (int)sizeof(line) - 4) break;
        pos += n;
    }
    line[pos++] = '.';
    line[pos++] = '\n';
    return byte_buf_append(b, (const uint8_t *)line, (size_t)pos);
}

TvStatus dataset_generate_large_text(uint32_t seed, size_t bytes, ByteBuf *out)
{
    if (!out) return TV_ERR_INVALID;
    byte_buf_init(out);
    TvStatus st = byte_buf_reserve(out, bytes + 256u);
    if (st != TV_OK) return st;

    uint32_t rng = seed;
    while (out->len < bytes) {
        st = append_sentence(out, &rng);
        if (st != TV_OK) {
            byte_buf_free(out);
            return st;
        }
    }
    out->len = bytes;
    return TV_OK;
}

TvStatus dataset_generate_revisions(uint32_t seed, size_t base_bytes, size_t num_versions,
                                    BenchDataset *out)
{
    if (!out || num_versions == 0) return TV_ERR_INVALID;
    memset(out, 0, sizeof(*out));
    out->versions = calloc(num_versions, sizeof(ByteBuf));
    if (!out->versions) return TV_ERR_OOM;
    out->count = num_versions;

    for (size_t i = 0; i < num_versions; ++i) {
        byte_buf_init(&out->versions[i]);
    }

    uint32_t rng = seed;
    TvStatus st = dataset_generate_large_text(rng, base_bytes, &out->versions[0]);
    if (st != TV_OK) {
        dataset_free(out);
        return st;
    }

    for (size_t v = 1; v < num_versions; ++v) {
        const ByteBuf *prev = &out->versions[v - 1u];
        ByteBuf *cur = &out->versions[v];

        if (v % 5u == 1u) {
            /* Prefix insertion (breaks fixed-size boundaries) */
            const char *hdr = "[REVISION HEADER] Added introductory note at start of file.\n";
            st = byte_buf_append(cur, (const uint8_t *)hdr, strlen(hdr));
            if (st == TV_OK) st = byte_buf_append(cur, prev->data, prev->len);
        } else if (v % 5u == 2u) {
            /* Single middle paragraph edit */
            size_t mid = prev->len / 2u;
            const char *edit = "\n[MIDDLE EDIT] Updated section parameters for evaluation.\n";
            st = byte_buf_append(cur, prev->data, mid);
            if (st == TV_OK) st = byte_buf_append(cur, (const uint8_t *)edit, strlen(edit));
            if (st == TV_OK && mid + 40u < prev->len) {
                st = byte_buf_append(cur, prev->data + mid + 40u, prev->len - (mid + 40u));
            }
        } else if (v % 5u == 3u) {
            /* Reorder halves */
            size_t mid = prev->len / 2u;
            st = byte_buf_append(cur, prev->data + mid, prev->len - mid);
            if (st == TV_OK) st = byte_buf_append(cur, prev->data, mid);
        } else if (v % 5u == 4u) {
            /* Append new section */
            st = byte_buf_append(cur, prev->data, prev->len);
            if (st == TV_OK) {
                ByteBuf tail;
                st = dataset_generate_large_text(seed + (uint32_t)v * 97u, 512u, &tail);
                if (st == TV_OK) {
                    st = byte_buf_append(cur, tail.data, tail.len);
                    byte_buf_free(&tail);
                }
            }
        } else {
            /* Revert to version 0 */
            st = byte_buf_append(cur, out->versions[0].data, out->versions[0].len);
        }

        if (st != TV_OK) {
            dataset_free(out);
            return st;
        }
    }

    return TV_OK;
}

void dataset_free(BenchDataset *ds)
{
    if (!ds) return;
    for (size_t i = 0; i < ds->count; ++i) {
        byte_buf_free(&ds->versions[i]);
    }
    free(ds->versions);
    memset(ds, 0, sizeof(*ds));
}

