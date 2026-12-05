#include "os/storage.h"
#include "dsa/sha256.h"
#include "os/binary_io.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

static char *join_path(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    bool need_slash = (dlen > 0 && dir[dlen - 1u] != '/');
    size_t total = dlen + (need_slash ? 1u : 0u) + nlen + 1u;
    char *p = malloc(total);
    if (!p) return NULL;
    memcpy(p, dir, dlen);
    size_t pos = dlen;
    if (need_slash) p[pos++] = '/';
    memcpy(p + pos, name, nlen);
    p[pos + nlen] = '\0';
    return p;
}

static TvStatus verify_no_duplicate_payload(int fd, const ChunkTable *ct, const HashTable *ht,
                                            const uint8_t digest[TV_SHA256_BYTES],
                                            uint32_t length, const uint8_t *payload)
{
    uint8_t cand_buf[TV_MAX_CHUNK];
    for (const HashEntry *e = ht_find_head(ht, digest, length); e != NULL;
         e = ht_find_next(e, digest, length)) {
        const ChunkMeta *m = chunk_table_get(ct, e->value_id);
        if (!m || m->length != length) continue;
        TvStatus st = pread_all(fd, cand_buf, length, m->offset);
        if (st != TV_OK) return st;
        if (memcmp(cand_buf, payload, length) == 0) {
            return TV_ERR_CORRUPT;
        }
    }
    return TV_OK;
}

TvStatus store_open(ChunkStore *s, const char *repo_dir, const TvConfig *cfg,
                    ChunkTable *ct, HashTable *ht)
{
    if (!s || !repo_dir || !cfg || !ct || !ht) return TV_ERR_INVALID;
    memset(s, 0, sizeof(*s));
    s->lock_fd = -1;
    s->fd = -1;

    TvStatus st = ensure_dir_exists(repo_dir);
    if (st != TV_OK) return st;

    s->repo_dir = join_path(repo_dir, "");
    if (!s->repo_dir) return TV_ERR_OOM;

    /* Remove trailing slash from repo_dir copy if we added none, keep clean */
    char *lock_path = join_path(repo_dir, "repo.lock");
    char *chunks_path = join_path(repo_dir, "chunks.dat");
    if (!lock_path || !chunks_path) {
        free(lock_path);
        free(chunks_path);
        store_close(s);
        return TV_ERR_OOM;
    }

    s->lock_fd = open(lock_path, O_CREAT | O_RDWR, 0644);
    free(lock_path);
    if (s->lock_fd < 0) {
        free(chunks_path);
        store_close(s);
        return TV_ERR_IO;
    }

    if (flock(s->lock_fd, LOCK_EX | LOCK_NB) < 0) {
        int err = errno;
        free(chunks_path);
        store_close(s);
        return (err == EWOULDBLOCK || err == EAGAIN) ? TV_ERR_BUSY : TV_ERR_IO;
    }

    s->fd = open(chunks_path, O_CREAT | O_RDWR, 0644);
    free(chunks_path);
    if (s->fd < 0) {
        store_close(s);
        return TV_ERR_IO;
    }

    uint64_t fsize = 0;
    st = file_size_fd(s->fd, &fsize);
    if (st != TV_OK) {
        store_close(s);
        return st;
    }

    if (fsize == 0) {
        uint8_t hdr[TV_CHUNK_FILE_HEADER_BYTES];
        memcpy(hdr, "TVCHNK01", 8);
        put_u32_le(hdr + 8, 1u);
        put_u32_le(hdr + 12, 1u);
        st = write_all(s->fd, hdr, sizeof(hdr));
        if (st == TV_OK) st = fsync_retry(s->fd);
        if (st == TV_OK) st = fsync_dir(repo_dir);
        if (st != TV_OK) {
            store_close(s);
            return st;
        }
        s->file_size = TV_CHUNK_FILE_HEADER_BYTES;
        s->next_chunk_id_floor = 1u;
        s->next_chunk_id = 1u;
        return TV_OK;
    }

    if (fsize < TV_CHUNK_FILE_HEADER_BYTES) {
        store_close(s);
        return TV_ERR_CORRUPT;
    }

    uint8_t fhdr[TV_CHUNK_FILE_HEADER_BYTES];
    st = pread_all(s->fd, fhdr, sizeof(fhdr), 0);
    if (st != TV_OK) {
        store_close(s);
        return st;
    }

    if (memcmp(fhdr, "TVCHNK01", 8) != 0) {
        store_close(s);
        return TV_ERR_CORRUPT;
    }
    uint32_t ver = get_u32_le(fhdr + 8);
    if (ver != 1u) {
        store_close(s);
        return TV_ERR_UNSUPPORTED;
    }
    uint32_t floor_id = get_u32_le(fhdr + 12);
    if (floor_id == 0 || floor_id > cfg->max_chunk_id + 1u) {
        store_close(s);
        return TV_ERR_CORRUPT;
    }
    s->next_chunk_id_floor = floor_id;

    uint64_t pos = TV_CHUNK_FILE_HEADER_BYTES;
    ChunkId largest_id = 0;
    uint8_t payload[TV_MAX_CHUNK];
    uint8_t computed[TV_SHA256_BYTES];

    while (pos < fsize) {
        uint64_t rem = fsize - pos;
        if (rem < TV_CHUNK_RECORD_HEADER_BYTES) {
            if (ftruncate(s->fd, (off_t)pos) < 0) {
                store_close(s);
                return TV_ERR_IO;
            }
            st = fsync_retry(s->fd);
            if (st != TV_OK) {
                store_close(s);
                return st;
            }
            fsize = pos;
            s->recovered_tail = true;
            break;
        }

        uint8_t rhdr[TV_CHUNK_RECORD_HEADER_BYTES];
        st = pread_all(s->fd, rhdr, sizeof(rhdr), pos);
        if (st != TV_OK) {
            store_close(s);
            return st;
        }
        if (memcmp(rhdr, "CHK1", 4) != 0) {
            store_close(s);
            return TV_ERR_CORRUPT;
        }
        uint32_t rec_bytes = get_u32_le(rhdr + 4);
        uint32_t cid = get_u32_le(rhdr + 8);
        uint32_t clen = get_u32_le(rhdr + 12);

        if (clen == 0 || clen > cfg->max_chunk ||
            rec_bytes != TV_CHUNK_RECORD_HEADER_BYTES + clen ||
            cid == 0 || cid > cfg->max_chunk_id) {
            store_close(s);
            return TV_ERR_CORRUPT;
        }

        if (rem < rec_bytes) {
            if (ftruncate(s->fd, (off_t)pos) < 0) {
                store_close(s);
                return TV_ERR_IO;
            }
            st = fsync_retry(s->fd);
            if (st != TV_OK) {
                store_close(s);
                return st;
            }
            fsize = pos;
            s->recovered_tail = true;
            break;
        }

        uint64_t payload_off = pos + TV_CHUNK_RECORD_HEADER_BYTES;
        st = pread_all(s->fd, payload, clen, payload_off);
        if (st != TV_OK) {
            store_close(s);
            return st;
        }
        if (sha256_bytes(payload, clen, computed) != 0 ||
            memcmp(computed, rhdr + 16, TV_SHA256_BYTES) != 0) {
            store_close(s);
            return TV_ERR_CORRUPT;
        }

        if (chunk_table_get(ct, cid) != NULL) {
            store_close(s);
            return TV_ERR_CORRUPT;
        }
        st = verify_no_duplicate_payload(s->fd, ct, ht, computed, clen, payload);
        if (st != TV_OK) {
            store_close(s);
            return st;
        }

        ChunkMeta meta = {
            .offset = payload_off,
            .refs = 0,
            .length = clen,
            .present = true
        };
        memcpy(meta.digest, computed, TV_SHA256_BYTES);

        st = chunk_table_set(ct, cid, &meta);
        if (st == TV_OK) st = ht_insert(ht, computed, clen, cid);
        if (st != TV_OK) {
            store_close(s);
            return st;
        }

        if (cid > largest_id) largest_id = cid;
        pos += rec_bytes;
    }

    s->file_size = fsize;
    uint32_t next_from_recs = largest_id + 1u;
    s->next_chunk_id = (next_from_recs > s->next_chunk_id_floor)
                       ? next_from_recs : s->next_chunk_id_floor;
    return TV_OK;
}

void store_close(ChunkStore *s)
{
    if (!s) return;
    if (s->fd >= 0) close(s->fd);
    if (s->lock_fd >= 0) {
        flock(s->lock_fd, LOCK_UN);
        close(s->lock_fd);
    }
    free(s->repo_dir);
    memset(s, 0, sizeof(*s));
    s->fd = -1;
    s->lock_fd = -1;
}

void store_cleanup_tmp(const ChunkStore *s)
{
    if (!s || !s->repo_dir) return;
    char *tmp_path = join_path(s->repo_dir, "chunks.compact.tmp");
    if (tmp_path) {
        unlink(tmp_path);
        free(tmp_path);
    }
}

TvStatus store_append(ChunkStore *s, ChunkId id, const uint8_t *bytes,
                      uint32_t len, const uint8_t digest[TV_SHA256_BYTES],
                      uint64_t *payload_offset)
{
    if (!s || s->fd < 0 || id == 0 || len == 0 || !bytes || !digest) {
        return TV_ERR_INVALID;
    }
    if (lseek(s->fd, (off_t)s->file_size, SEEK_SET) < 0) {
        return TV_ERR_IO;
    }

    uint8_t rhdr[TV_CHUNK_RECORD_HEADER_BYTES];
    memcpy(rhdr, "CHK1", 4);
    put_u32_le(rhdr + 4, TV_CHUNK_RECORD_HEADER_BYTES + len);
    put_u32_le(rhdr + 8, id);
    put_u32_le(rhdr + 12, len);
    memcpy(rhdr + 16, digest, TV_SHA256_BYTES);

    TvStatus st = write_all(s->fd, rhdr, sizeof(rhdr));
    if (st != TV_OK) return st;
    st = write_all(s->fd, bytes, len);
    if (st != TV_OK) return st;

    if (payload_offset) {
        *payload_offset = s->file_size + TV_CHUNK_RECORD_HEADER_BYTES;
    }
    s->file_size += TV_CHUNK_RECORD_HEADER_BYTES + (uint64_t)len;
    if (id >= s->next_chunk_id) {
        s->next_chunk_id = id + 1u;
    }
    return TV_OK;
}

TvStatus store_sync(ChunkStore *s)
{
    if (!s || s->fd < 0) return TV_ERR_INVALID;
    return fsync_retry(s->fd);
}

TvStatus store_read(const ChunkStore *s, const ChunkMeta *meta,
                    uint8_t *out, size_t out_capacity)
{
    if (!s || s->fd < 0 || !meta || !meta->present || !out) return TV_ERR_INVALID;
    if (out_capacity < meta->length) return TV_ERR_INVALID;
    return pread_all(s->fd, out, meta->length, meta->offset);
}

TvStatus store_compact(ChunkStore *s, ChunkTable *ct, HashTable *ht,
                       uint64_t *out_before_bytes, uint64_t *out_after_bytes,
                       uint64_t *out_removed_chunks)
{
    if (!s || s->fd < 0 || !s->repo_dir || !ct || !ht) return TV_ERR_INVALID;

    uint64_t before = s->file_size;
    if (out_before_bytes) *out_before_bytes = before;
    if (out_after_bytes) *out_after_bytes = before;
    if (out_removed_chunks) *out_removed_chunks = 0;

    if (ct->reclaimable_chunks == 0) {
        return TV_OK;
    }

    char *tmp_path = join_path(s->repo_dir, "chunks.compact.tmp");
    char *chunks_path = join_path(s->repo_dir, "chunks.dat");
    uint64_t *new_offsets = calloc(ct->count, sizeof(uint64_t));
    HashTable new_ht;
    bool new_ht_init = false;
    int tmp_fd = -1;
    TvStatus st = TV_OK;

    if (!tmp_path || !chunks_path || !new_offsets) {
        st = TV_ERR_OOM;
        goto fail;
    }

    st = ht_init(&new_ht, ct->live_chunks < 64u ? 64u : ct->live_chunks * 2u);
    if (st != TV_OK) goto fail;
    new_ht_init = true;

    unlink(tmp_path);
    tmp_fd = open(tmp_path, O_CREAT | O_EXCL | O_RDWR, 0644);
    if (tmp_fd < 0) {
        st = TV_ERR_IO;
        goto fail;
    }

    uint8_t fhdr[TV_CHUNK_FILE_HEADER_BYTES];
    memcpy(fhdr, "TVCHNK01", 8);
    put_u32_le(fhdr + 8, 1u);
    put_u32_le(fhdr + 12, s->next_chunk_id);
    st = write_all(tmp_fd, fhdr, sizeof(fhdr));
    if (st != TV_OK) goto fail;

    uint64_t tmp_pos = TV_CHUNK_FILE_HEADER_BYTES;
    uint8_t payload[TV_MAX_CHUNK];
    uint8_t computed[TV_SHA256_BYTES];
    uint8_t rhdr[TV_CHUNK_RECORD_HEADER_BYTES];

    for (size_t id = 1; id < ct->count; ++id) {
        const ChunkMeta *m = &ct->items[id];
        if (!m->present || m->refs == 0) continue;

        st = store_read(s, m, payload, sizeof(payload));
        if (st != TV_OK) goto fail;

        if (sha256_bytes(payload, m->length, computed) != 0 ||
            memcmp(computed, m->digest, TV_SHA256_BYTES) != 0) {
            st = TV_ERR_CORRUPT;
            goto fail;
        }

        memcpy(rhdr, "CHK1", 4);
        put_u32_le(rhdr + 4, TV_CHUNK_RECORD_HEADER_BYTES + m->length);
        put_u32_le(rhdr + 8, (uint32_t)id);
        put_u32_le(rhdr + 12, m->length);
        memcpy(rhdr + 16, m->digest, TV_SHA256_BYTES);

        st = write_all(tmp_fd, rhdr, sizeof(rhdr));
        if (st == TV_OK) st = write_all(tmp_fd, payload, m->length);
        if (st != TV_OK) goto fail;

        new_offsets[id] = tmp_pos + TV_CHUNK_RECORD_HEADER_BYTES;
        tmp_pos += TV_CHUNK_RECORD_HEADER_BYTES + (uint64_t)m->length;

        st = ht_insert(&new_ht, m->digest, m->length, (uint32_t)id);
        if (st != TV_OK) goto fail;
    }

    st = fsync_retry(tmp_fd);
    if (st != TV_OK) goto fail;

    uint64_t actual_tmp_size = 0;
    st = file_size_fd(tmp_fd, &actual_tmp_size);
    if (st != TV_OK || actual_tmp_size != tmp_pos) {
        st = TV_ERR_IO;
        goto fail;
    }

    if (rename(tmp_path, chunks_path) < 0) {
        st = TV_ERR_IO;
        goto fail;
    }

    if (fsync_dir(s->repo_dir) != TV_OK) {
        /* Rename already happened; fail closed so caller marks recovery_required. */
        close(tmp_fd);
        ht_destroy(&new_ht);
        free(new_offsets);
        free(tmp_path);
        free(chunks_path);
        return TV_ERR_RECOVERY_REQUIRED;
    }

    close(s->fd);
    s->fd = tmp_fd;
    s->file_size = tmp_pos;
    s->next_chunk_id_floor = s->next_chunk_id;

    uint64_t removed = ct->reclaimable_chunks;
    for (size_t id = 1; id < ct->count; ++id) {
        if (!ct->items[id].present) continue;
        if (ct->items[id].refs == 0) {
            memset(&ct->items[id], 0, sizeof(ChunkMeta));
        } else {
            ct->items[id].offset = new_offsets[id];
        }
    }
    chunk_table_recompute_stats(ct);

    ht_destroy(ht);
    *ht = new_ht;

    if (out_after_bytes) *out_after_bytes = tmp_pos;
    if (out_removed_chunks) *out_removed_chunks = removed;

    free(new_offsets);
    free(tmp_path);
    free(chunks_path);
    return TV_OK;

fail:
    if (tmp_fd >= 0) close(tmp_fd);
    if (tmp_path) unlink(tmp_path);
    if (new_ht_init) ht_destroy(&new_ht);
    free(new_offsets);
    free(tmp_path);
    free(chunks_path);
    return st;
}

