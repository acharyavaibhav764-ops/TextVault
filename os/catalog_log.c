#include "os/catalog_log.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include "os/binary_io.h"
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *join_cat_path(const char *dir)
{
    size_t dlen = strlen(dir);
    bool slash = (dlen > 0 && dir[dlen - 1u] != '/');
    const char *fname = "catalog.dat";
    size_t flen = strlen(fname);
    char *p = malloc(dlen + (slash ? 1u : 0u) + flen + 1u);
    if (!p) return NULL;
    memcpy(p, dir, dlen);
    size_t pos = dlen;
    if (slash) p[pos++] = '/';
    memcpy(p + pos, fname, flen + 1u);
    return p;
}

static TvStatus encode_version_event(CatalogEventType type, DocumentId doc_id,
                                     uint32_t version_no, uint64_t timestamp,
                                     const char *name, uint64_t byte_length,
                                     const uint8_t doc_digest[TV_SHA256_BYTES],
                                     const ChunkId *chunks, uint32_t count,
                                     ByteBuf *out_record)
{
    if (!out_record || !doc_digest || doc_id == 0) return TV_ERR_INVALID;
    if (count > 0 && !chunks) return TV_ERR_INVALID;

    size_t name_len = 0;
    if (type == CAT_EVT_CREATE) {
        if (!name || !*name) return TV_ERR_INVALID;
        name_len = strlen(name);
        if (name_len > TV_MAX_NAME) return TV_ERR_INVALID;
    }

    size_t payload_bytes = 0;
    if (type == CAT_EVT_CREATE) {
        payload_bytes = 4u + name_len + 8u + TV_SHA256_BYTES + 4u + (size_t)count * 4u;
    } else if (type == CAT_EVT_ADD_VERSION) {
        payload_bytes = 8u + TV_SHA256_BYTES + 4u + (size_t)count * 4u;
    } else {
        payload_bytes = 0;
    }

    size_t total = TV_CATALOG_EVENT_HDR_BYTES + payload_bytes + TV_CATALOG_CHECKSUM_BYTES;
    if (total > UINT32_MAX) return TV_ERR_LIMIT;

    byte_buf_init(out_record);
    TvStatus st = byte_buf_reserve(out_record, total);
    if (st != TV_OK) return st;

    uint8_t *buf = out_record->data;
    memcpy(buf, "CAT1", 4);
    put_u32_le(buf + 4, (uint32_t)total);
    put_u32_le(buf + 8, (uint32_t)type);
    put_u32_le(buf + 12, doc_id);
    put_u32_le(buf + 16, version_no);
    put_u64_le(buf + 20, timestamp);

    size_t off = TV_CATALOG_EVENT_HDR_BYTES;
    if (type == CAT_EVT_CREATE) {
        put_u32_le(buf + off, (uint32_t)name_len);
        off += 4u;
        memcpy(buf + off, name, name_len);
        off += name_len;
    }
    if (type == CAT_EVT_CREATE || type == CAT_EVT_ADD_VERSION) {
        put_u64_le(buf + off, byte_length);
        off += 8u;
        memcpy(buf + off, doc_digest, TV_SHA256_BYTES);
        off += TV_SHA256_BYTES;
        put_u32_le(buf + off, count);
        off += 4u;
        for (uint32_t i = 0; i < count; ++i) {
            put_u32_le(buf + off, chunks[i]);
            off += 4u;
        }
    }

    if (sha256_bytes(buf, off, buf + off) != 0) {
        byte_buf_free(out_record);
        return TV_ERR_IO;
    }
    out_record->len = total;
    return TV_OK;
}

TvStatus catalog_log_encode_create(DocumentId doc_id, uint64_t timestamp,
                                   const char *name, uint64_t byte_length,
                                   const uint8_t doc_digest[TV_SHA256_BYTES],
                                   const ChunkId *chunks, uint32_t count,
                                   ByteBuf *out_record)
{
    return encode_version_event(CAT_EVT_CREATE, doc_id, 1u, timestamp, name,
                                byte_length, doc_digest, chunks, count, out_record);
}

TvStatus catalog_log_encode_add(DocumentId doc_id, uint32_t version_no,
                                uint64_t timestamp, uint64_t byte_length,
                                const uint8_t doc_digest[TV_SHA256_BYTES],
                                const ChunkId *chunks, uint32_t count,
                                ByteBuf *out_record)
{
    return encode_version_event(CAT_EVT_ADD_VERSION, doc_id, version_no, timestamp,
                                NULL, byte_length, doc_digest, chunks, count, out_record);
}

TvStatus catalog_log_encode_delete(DocumentId doc_id, uint64_t timestamp,
                                   ByteBuf *out_record)
{
    uint8_t dummy_digest[TV_SHA256_BYTES] = {0};
    return encode_version_event(CAT_EVT_DELETE, doc_id, 0u, timestamp,
                                NULL, 0, dummy_digest, NULL, 0, out_record);
}

TvStatus catalog_log_open_replay(CatalogLog *log, const char *repo_dir,
                                 const TvConfig *cfg, Catalog *cat)
{
    if (!log || !repo_dir || !cfg || !cat) return TV_ERR_INVALID;
    memset(log, 0, sizeof(*log));
    log->fd = -1;

    char *path = join_cat_path(repo_dir);
    if (!path) return TV_ERR_OOM;
    log->fd = open(path, O_CREAT | O_RDWR, 0644);
    free(path);
    if (log->fd < 0) return TV_ERR_IO;

    uint64_t fsize = 0;
    TvStatus st = file_size_fd(log->fd, &fsize);
    if (st != TV_OK) {
        catalog_log_close(log);
        return st;
    }

    if (fsize == 0) {
        uint8_t hdr[TV_CATALOG_FILE_HEADER_BYTES];
        memcpy(hdr, "TVCAT001", 8);
        put_u32_le(hdr + 8, 1u);
        put_u32_le(hdr + 12, 0u);
        st = write_all(log->fd, hdr, sizeof(hdr));
        if (st == TV_OK) st = fsync_retry(log->fd);
        if (st == TV_OK) st = fsync_dir(repo_dir);
        if (st != TV_OK) {
            catalog_log_close(log);
            return st;
        }
        log->file_size = TV_CATALOG_FILE_HEADER_BYTES;
        return TV_OK;
    }

    if (fsize < TV_CATALOG_FILE_HEADER_BYTES || fsize > cfg->max_catalog_bytes) {
        catalog_log_close(log);
        return TV_ERR_CORRUPT;
    }

    uint8_t fhdr[TV_CATALOG_FILE_HEADER_BYTES];
    st = pread_all(log->fd, fhdr, sizeof(fhdr), 0);
    if (st != TV_OK) {
        catalog_log_close(log);
        return st;
    }
    if (memcmp(fhdr, "TVCAT001", 8) != 0 || get_u32_le(fhdr + 12) != 0u) {
        catalog_log_close(log);
        return TV_ERR_CORRUPT;
    }
    if (get_u32_le(fhdr + 8) != 1u) {
        catalog_log_close(log);
        return TV_ERR_UNSUPPORTED;
    }

    uint64_t pos = TV_CATALOG_FILE_HEADER_BYTES;
    while (pos < fsize) {
        uint64_t rem = fsize - pos;
        if (rem < TV_CATALOG_EVENT_HDR_BYTES) {
            if (ftruncate(log->fd, (off_t)pos) < 0 || fsync_retry(log->fd) != TV_OK) {
                catalog_log_close(log);
                return TV_ERR_IO;
            }
            fsize = pos;
            log->recovered_tail = true;
            break;
        }

        uint8_t ehdr[TV_CATALOG_EVENT_HDR_BYTES];
        st = pread_all(log->fd, ehdr, sizeof(ehdr), pos);
        if (st != TV_OK) {
            catalog_log_close(log);
            return st;
        }
        if (memcmp(ehdr, "CAT1", 4) != 0) {
            catalog_log_close(log);
            return TV_ERR_CORRUPT;
        }

        uint32_t rec_bytes = get_u32_le(ehdr + 4);
        uint32_t evt_type = get_u32_le(ehdr + 8);
        DocumentId doc_id = get_u32_le(ehdr + 12);
        uint32_t ver_no = get_u32_le(ehdr + 16);
        uint64_t ts = get_u64_le(ehdr + 20);

        uint32_t min_rec = TV_CATALOG_EVENT_HDR_BYTES + TV_CATALOG_CHECKSUM_BYTES;
        if (rec_bytes < min_rec || rec_bytes > cfg->max_input * 4u + 1024u ||
            doc_id == 0 || doc_id > cfg->max_doc_id) {
            catalog_log_close(log);
            return TV_ERR_CORRUPT;
        }

        if (rem < rec_bytes) {
            if (ftruncate(log->fd, (off_t)pos) < 0 || fsync_retry(log->fd) != TV_OK) {
                catalog_log_close(log);
                return TV_ERR_IO;
            }
            fsize = pos;
            log->recovered_tail = true;
            break;
        }

        uint8_t *rec = malloc(rec_bytes);
        if (!rec) {
            catalog_log_close(log);
            return TV_ERR_OOM;
        }
        st = pread_all(log->fd, rec, rec_bytes, pos);
        if (st != TV_OK) {
            free(rec);
            catalog_log_close(log);
            return st;
        }

        size_t body_len = rec_bytes - TV_CATALOG_CHECKSUM_BYTES;
        uint8_t cksum[TV_SHA256_BYTES];
        if (sha256_bytes(rec, body_len, cksum) != 0 ||
            memcmp(cksum, rec + body_len, TV_SHA256_BYTES) != 0) {
            free(rec);
            catalog_log_close(log);
            return TV_ERR_CORRUPT;
        }

        size_t off = TV_CATALOG_EVENT_HDR_BYTES;
        if (evt_type == CAT_EVT_DELETE) {
            if (rec_bytes != TV_CATALOG_DELETE_BYTES || ver_no != 0) {
                free(rec);
                catalog_log_close(log);
                return TV_ERR_CORRUPT;
            }
            st = catalog_apply_delete(cat, doc_id);
        } else if (evt_type == CAT_EVT_CREATE || evt_type == CAT_EVT_ADD_VERSION) {
            char name_buf[TV_MAX_NAME + 1u];
            if (evt_type == CAT_EVT_CREATE) {
                if (ver_no != 1u || off + 4u > body_len) {
                    free(rec);
                    catalog_log_close(log);
                    return TV_ERR_CORRUPT;
                }
                uint32_t name_len = get_u32_le(rec + off);
                off += 4u;
                if (name_len == 0 || name_len > TV_MAX_NAME || off + name_len > body_len) {
                    free(rec);
                    catalog_log_close(log);
                    return TV_ERR_CORRUPT;
                }
                memcpy(name_buf, rec + off, name_len);
                name_buf[name_len] = '\0';
                off += name_len;
            }

            if (off + 8u + TV_SHA256_BYTES + 4u > body_len) {
                free(rec);
                catalog_log_close(log);
                return TV_ERR_CORRUPT;
            }
            uint64_t orig_len = get_u64_le(rec + off);
            off += 8u;
            const uint8_t *doc_digest = rec + off;
            off += TV_SHA256_BYTES;
            uint32_t k = get_u32_le(rec + off);
            off += 4u;

            if (orig_len > cfg->max_input ||
                (orig_len == 0 && k != 0) ||
                (orig_len > 0 && (k == 0 || k > orig_len)) ||
                off + (size_t)k * 4u != body_len) {
                free(rec);
                catalog_log_close(log);
                return TV_ERR_CORRUPT;
            }

            ChunkId *cids = NULL;
            if (k > 0) {
                cids = malloc((size_t)k * sizeof(ChunkId));
                if (!cids) {
                    free(rec);
                    catalog_log_close(log);
                    return TV_ERR_OOM;
                }
                for (uint32_t i = 0; i < k; ++i) {
                    cids[i] = get_u32_le(rec + off + (size_t)i * 4u);
                    if (cids[i] == 0 || cids[i] > cfg->max_chunk_id) {
                        free(cids);
                        free(rec);
                        catalog_log_close(log);
                        return TV_ERR_CORRUPT;
                    }
                }
            }

            if (evt_type == CAT_EVT_CREATE) {
                st = catalog_apply_create(cat, doc_id, name_buf, ts, orig_len,
                                          doc_digest, cids, k);
            } else {
                st = catalog_apply_add_version(cat, doc_id, ver_no, ts, orig_len,
                                               doc_digest, cids, k);
            }
            free(cids);
        } else {
            st = TV_ERR_CORRUPT;
        }

        free(rec);
        if (st != TV_OK) {
            catalog_log_close(log);
            return (st == TV_ERR_OOM) ? TV_ERR_OOM : TV_ERR_CORRUPT;
        }
        pos += rec_bytes;
    }

    log->file_size = fsize;
    return TV_OK;
}

void catalog_log_close(CatalogLog *log)
{
    if (!log) return;
    if (log->fd >= 0) close(log->fd);
    log->fd = -1;
    log->file_size = 0;
}

TvStatus catalog_log_append_sync(CatalogLog *log, const uint8_t *record, size_t len)
{
    if (!log || log->fd < 0 || !record || len == 0) return TV_ERR_INVALID;
    if (lseek(log->fd, (off_t)log->file_size, SEEK_SET) < 0) return TV_ERR_IO;

    TvStatus st = write_all(log->fd, record, len);
    if (st != TV_OK) return st;
    st = fsync_retry(log->fd);
    if (st != TV_OK) return st;
    log->file_size += len;
    return TV_OK;
}

