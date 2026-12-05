#include "frontend/server.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include <arpa/inet.h>
#include <cjson/cJSON.h>
#include <ctype.h>
#include <fcntl.h>
#include <microhttpd.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

struct TvServer {
    struct MHD_Daemon *daemon;
    Engine *engine;
    uint16_t port;
};

typedef struct {
    ByteBuf body;
    bool too_large;
    bool initialized;
} ReqCtx;

static void req_completed_cb(void *cls, struct MHD_Connection *conn,
                             void **con_cls, enum MHD_RequestTerminationCode toe)
{
    (void)cls;
    (void)conn;
    (void)toe;
    ReqCtx *rc = (ReqCtx *)*con_cls;
    if (rc) {
        byte_buf_free(&rc->body);
        free(rc);
        *con_cls = NULL;
    }
}

static unsigned int http_status_for_tv(TvStatus st)
{
    switch (st) {
    case TV_OK:                    return MHD_HTTP_OK;
    case TV_ERR_INVALID:           return MHD_HTTP_BAD_REQUEST;
    case TV_ERR_NOT_FOUND:         return MHD_HTTP_NOT_FOUND;
    case TV_ERR_CONFLICT:          return MHD_HTTP_CONFLICT;
    case TV_ERR_BUSY:              return MHD_HTTP_CONFLICT;
    case TV_ERR_TOO_LARGE:         return MHD_HTTP_CONTENT_TOO_LARGE;
    case TV_ERR_LIMIT:             return MHD_HTTP_UNPROCESSABLE_CONTENT;
    case TV_ERR_RECOVERY_REQUIRED: return MHD_HTTP_SERVICE_UNAVAILABLE;
    default:                       return MHD_HTTP_INTERNAL_SERVER_ERROR;
    }
}

static const char *error_code_for_tv(TvStatus st)
{
    switch (st) {
    case TV_ERR_INVALID:           return "INVALID";
    case TV_ERR_NOT_FOUND:         return "NOT_FOUND";
    case TV_ERR_CONFLICT:          return "CONFLICT";
    case TV_ERR_BUSY:              return "BUSY";
    case TV_ERR_TOO_LARGE:         return "TOO_LARGE";
    case TV_ERR_LIMIT:             return "LIMIT_REACHED";
    case TV_ERR_OOM:               return "OOM";
    case TV_ERR_IO:                return "IO_ERROR";
    case TV_ERR_CORRUPT:           return "CORRUPT";
    case TV_ERR_RECOVERY_REQUIRED: return "RECOVERY_REQUIRED";
    default:                       return "INTERNAL_ERROR";
    }
}

static enum MHD_Result send_json_obj(struct MHD_Connection *conn, unsigned int status_code, cJSON *root)
{
    char *printed = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!printed) {
        const char *fallback = "{\"ok\":false,\"error\":{\"code\":\"OOM\",\"message\":\"JSON serialization failed\"}}";
        struct MHD_Response *resp = MHD_create_response_from_buffer(
            strlen(fallback), (void *)fallback, MHD_RESPMEM_PERSISTENT);
        MHD_add_response_header(resp, "Content-Type", "application/json; charset=utf-8");
        enum MHD_Result ret = MHD_queue_response(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, resp);
        MHD_destroy_response(resp);
        return ret;
    }

    struct MHD_Response *resp = MHD_create_response_from_buffer(
        strlen(printed), printed, MHD_RESPMEM_MUST_FREE);
    MHD_add_response_header(resp, "Content-Type", "application/json; charset=utf-8");
    MHD_add_response_header(resp, "Cache-Control", "no-store");
    enum MHD_Result ret = MHD_queue_response(conn, status_code, resp);
    MHD_destroy_response(resp);
    return ret;
}

static enum MHD_Result send_ok(struct MHD_Connection *conn, unsigned int status_code, cJSON *data)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", 1);
    cJSON_AddItemToObject(root, "data", data ? data : cJSON_CreateObject());
    return send_json_obj(conn, status_code, root);
}

static enum MHD_Result send_err(struct MHD_Connection *conn, unsigned int status_code,
                                const char *code, const char *msg)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", 0);
    cJSON *err = cJSON_CreateObject();
    cJSON_AddStringToObject(err, "code", code);
    cJSON_AddStringToObject(err, "message", msg);
    cJSON_AddItemToObject(root, "error", err);
    return send_json_obj(conn, status_code, root);
}

static enum MHD_Result send_tv_err(struct MHD_Connection *conn, TvStatus st)
{
    return send_err(conn, http_status_for_tv(st), error_code_for_tv(st), tv_status_str(st));
}

static enum MHD_Result send_raw_bytes(struct MHD_Connection *conn, const void *data,
                                      size_t len, const char *ctype,
                                      const char *download_name)
{
    void *copy = NULL;
    if (len > 0) {
        copy = malloc(len);
        if (!copy) return send_err(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "OOM", "out of memory");
        memcpy(copy, data, len);
    }
    struct MHD_Response *resp = MHD_create_response_from_buffer(
        len, copy ? copy : (void *)"", copy ? MHD_RESPMEM_MUST_FREE : MHD_RESPMEM_PERSISTENT);
    MHD_add_response_header(resp, "Content-Type", ctype);
    MHD_add_response_header(resp, "Cache-Control", "no-store");
    if (download_name) {
        char disp[256];
        snprintf(disp, sizeof(disp), "attachment; filename=\"%s\"", download_name);
        MHD_add_response_header(resp, "Content-Disposition", disp);
    }
    enum MHD_Result ret = MHD_queue_response(conn, MHD_HTTP_OK, resp);
    MHD_destroy_response(resp);
    return ret;
}

static enum MHD_Result serve_static_file(struct MHD_Connection *conn, const char *path, const char *ctype)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return send_err(conn, MHD_HTTP_NOT_FOUND, "NOT_FOUND", "static asset not found");
    }
    struct stat st;
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 4 * 1024 * 1024) {
        close(fd);
        return send_err(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "IO_ERROR", "failed to stat asset");
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz > 0 ? sz : 1u);
    if (!buf) {
        close(fd);
        return send_err(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "OOM", "out of memory");
    }
    size_t done = 0;
    while (done < sz) {
        ssize_t n = read(fd, buf + done, sz - done);
        if (n <= 0) {
            free(buf);
            close(fd);
            return send_err(conn, MHD_HTTP_INTERNAL_SERVER_ERROR, "IO_ERROR", "failed to read asset");
        }
        done += (size_t)n;
    }
    close(fd);

    struct MHD_Response *resp = MHD_create_response_from_buffer(sz, buf, MHD_RESPMEM_MUST_FREE);
    MHD_add_response_header(resp, "Content-Type", ctype);
    enum MHD_Result ret = MHD_queue_response(conn, MHD_HTTP_OK, resp);
    MHD_destroy_response(resp);
    return ret;
}

static bool parse_pos_u32(const char *s, size_t len, uint32_t *out)
{
    if (!s || len == 0 || len > 10) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < len; ++i) {
        if (!isdigit((unsigned char)s[i])) return false;
        v = v * 10u + (uint64_t)(s[i] - '0');
        if (v > UINT32_MAX) return false;
    }
    if (v == 0) return false;
    *out = (uint32_t)v;
    return true;
}

static size_t query_size_param(struct MHD_Connection *conn, const char *key, size_t def_val)
{
    const char *v = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, key);
    if (!v || !*v) return def_val;
    char *end = NULL;
    unsigned long long parsed = strtoull(v, &end, 10);
    if (!end || *end != '\0') return def_val;
    return (size_t)parsed;
}

static bool check_mutation_headers(struct MHD_Connection *conn, uint16_t port)
{
    const char *xreq = MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "X-TextVault-Request");
    if (!xreq || strcmp(xreq, "1") != 0) return false;

    const char *origin = MHD_lookup_connection_value(conn, MHD_HEADER_KIND, "Origin");
    if (origin && *origin) {
        char exp1[64], exp2[64];
        snprintf(exp1, sizeof(exp1), "http://127.0.0.1:%u", port);
        snprintf(exp2, sizeof(exp2), "http://localhost:%u", port);
        if (strcmp(origin, exp1) != 0 && strcmp(origin, exp2) != 0) {
            return false;
        }
    }
    return true;
}

static cJSON *import_result_to_json(const ImportResult *ir)
{
    cJSON *d = cJSON_CreateObject();
    cJSON_AddNumberToObject(d, "document_id", (double)ir->document_id);
    cJSON_AddNumberToObject(d, "version", (double)ir->version);
    cJSON_AddBoolToObject(d, "unchanged", ir->unchanged);
    cJSON_AddNumberToObject(d, "input_bytes", (double)ir->input_bytes);
    cJSON_AddNumberToObject(d, "ac_reused_bytes", (double)ir->ac_reused_bytes);
    cJSON_AddNumberToObject(d, "hash_reused_bytes", (double)ir->hash_reused_bytes);
    cJSON_AddNumberToObject(d, "new_unique_payload_bytes", (double)ir->new_unique_payload_bytes);
    cJSON_AddNumberToObject(d, "new_unique_chunks", (double)ir->new_unique_chunks);
    cJSON_AddNumberToObject(d, "manifest_refs", (double)ir->manifest_refs);
    cJSON_AddNumberToObject(d, "physical_bytes_added", (double)ir->physical_bytes_added);
    cJSON_AddNumberToObject(d, "workers", (double)ir->workers_used);
    cJSON_AddNumberToObject(d, "candidate_count", (double)ir->candidate_count);
    cJSON_AddNumberToObject(d, "stage_ms", ir->timings.total_ms);
    return d;
}

static enum MHD_Result handle_request(void *cls, struct MHD_Connection *conn,
                                      const char *url, const char *method,
                                      const char *version, const char *upload_data,
                                      size_t *upload_data_size, void **con_cls)
{
    (void)version;
    TvServer *srv = (TvServer *)cls;

    if (*con_cls == NULL) {
        ReqCtx *rc = calloc(1, sizeof(ReqCtx));
        if (!rc) return MHD_NO;
        byte_buf_init(&rc->body);
        rc->initialized = true;
        *con_cls = rc;
        return MHD_YES;
    }

    ReqCtx *rc = (ReqCtx *)*con_cls;
    if (*upload_data_size > 0) {
        if (!rc->too_large) {
            if (rc->body.len + *upload_data_size > TV_MAX_INPUT) {
                rc->too_large = true;
                byte_buf_free(&rc->body);
            } else {
                if (byte_buf_append(&rc->body, (const uint8_t *)upload_data, *upload_data_size) != TV_OK) {
                    return MHD_NO;
                }
            }
        }
        *upload_data_size = 0;
        return MHD_YES;
    }

    if (rc->too_large) {
        return send_tv_err(conn, TV_ERR_TOO_LARGE);
    }

    bool is_get = (strcmp(method, "GET") == 0);
    bool is_post = (strcmp(method, "POST") == 0);
    bool is_del = (strcmp(method, "DELETE") == 0);

    if ((is_post || is_del) && !check_mutation_headers(conn, srv->port)) {
        return send_err(conn, MHD_HTTP_FORBIDDEN, "FORBIDDEN",
                        "Missing or invalid X-TextVault-Request / Origin header");
    }

    /* Static assets */
    if (is_get && strcmp(url, "/") == 0) {
        return serve_static_file(conn, "frontend/index.html", "text/html; charset=utf-8");
    }
    if (is_get && strcmp(url, "/style.css") == 0) {
        return serve_static_file(conn, "frontend/style.css", "text/css; charset=utf-8");
    }
    if (is_get && strcmp(url, "/app.js") == 0) {
        return serve_static_file(conn, "frontend/app.js", "application/javascript; charset=utf-8");
    }

    /* GET /api/stats */
    if (is_get && strcmp(url, "/api/stats") == 0) {
        RepoStats rs;
        TvStatus st = engine_get_stats(srv->engine, &rs);
        if (st != TV_OK) return send_tv_err(conn, st);
        cJSON *d = cJSON_CreateObject();
        cJSON_AddNumberToObject(d, "active_documents", (double)rs.active_documents);
        cJSON_AddNumberToObject(d, "active_versions", (double)rs.active_versions);
        cJSON_AddNumberToObject(d, "logical_bytes", (double)rs.logical_bytes);
        cJSON_AddNumberToObject(d, "live_unique_bytes", (double)rs.live_unique_bytes);
        cJSON_AddNumberToObject(d, "physical_payload_bytes", (double)rs.physical_payload_bytes);
        cJSON_AddNumberToObject(d, "chunks_file_bytes", (double)rs.chunks_file_bytes);
        cJSON_AddNumberToObject(d, "catalog_file_bytes", (double)rs.catalog_file_bytes);
        cJSON_AddNumberToObject(d, "disk_bytes", (double)rs.disk_bytes);
        cJSON_AddNumberToObject(d, "reclaimable_chunks", (double)rs.reclaimable_chunks);
        cJSON_AddNumberToObject(d, "reclaimable_bytes", (double)rs.reclaimable_bytes);
        cJSON_AddNumberToObject(d, "physical_chunks", (double)rs.physical_chunks);
        cJSON_AddNumberToObject(d, "live_chunks", (double)rs.live_chunks);
        cJSON_AddNumberToObject(d, "total_refs", (double)rs.total_refs);
        cJSON_AddNumberToObject(d, "eligible_ac_bytes", (double)rs.eligible_ac_bytes);
        cJSON_AddNumberToObject(d, "ac_nodes", (double)rs.ac_nodes);
        cJSON_AddNumberToObject(d, "ac_edges", (double)rs.ac_edges);
        cJSON_AddNumberToObject(d, "ac_patterns", (double)rs.ac_patterns);
        cJSON_AddNumberToObject(d, "workers", (double)rs.workers);
        cJSON_AddNumberToObject(d, "min_pattern", (double)rs.min_pattern);
        cJSON_AddNumberToObject(d, "max_chunk", (double)rs.max_chunk);
        cJSON_AddNumberToObject(d, "max_input", (double)rs.max_input);
        cJSON_AddNumberToObject(d, "max_index_bytes", (double)rs.max_index_bytes);
        cJSON_AddBoolToObject(d, "recovery_required", rs.recovery_required);
        return send_ok(conn, MHD_HTTP_OK, d);
    }

    /* GET /api/status */
    if (is_get && strcmp(url, "/api/status") == 0) {
        OperationStatus os;
        TvStatus st = engine_get_status(srv->engine, &os);
        if (st != TV_OK) return send_tv_err(conn, st);
        cJSON *d = cJSON_CreateObject();
        cJSON_AddBoolToObject(d, "busy", os.busy);
        cJSON_AddStringToObject(d, "stage", op_stage_str(os.stage));
        cJSON_AddNumberToObject(d, "workers", (double)os.workers);
        cJSON_AddNumberToObject(d, "match_tasks", (double)os.match_tasks);
        cJSON_AddNumberToObject(d, "hash_tasks", (double)os.hash_tasks);
        cJSON_AddNumberToObject(d, "candidate_count", (double)os.candidate_count);
        cJSON_AddNumberToObject(d, "max_queue_occupancy", (double)os.max_queue_occupancy);
        cJSON *t = cJSON_CreateObject();
        cJSON_AddNumberToObject(t, "whole_sha_ms", os.last_timings.whole_sha_ms);
        cJSON_AddNumberToObject(t, "ac_match_ms", os.last_timings.ac_match_ms);
        cJSON_AddNumberToObject(t, "dp_ms", os.last_timings.dp_ms);
        cJSON_AddNumberToObject(t, "hash_verify_ms", os.last_timings.hash_verify_ms);
        cJSON_AddNumberToObject(t, "final_dedup_ms", os.last_timings.final_dedup_ms);
        cJSON_AddNumberToObject(t, "ac_rebuild_ms", os.last_timings.ac_rebuild_ms);
        cJSON_AddNumberToObject(t, "total_ms", os.last_timings.total_ms);
        cJSON_AddItemToObject(d, "timings", t);
        return send_ok(conn, MHD_HTTP_OK, d);
    }

    /* GET /api/benchmarks */
    if (is_get && strcmp(url, "/api/benchmarks") == 0) {
        int bfd = open("results/benchmarks.json", O_RDONLY);
        if (bfd < 0) {
            cJSON *d = cJSON_CreateObject();
            cJSON_AddBoolToObject(d, "available", 0);
            return send_ok(conn, MHD_HTTP_OK, d);
        }
        close(bfd);
        return serve_static_file(conn, "results/benchmarks.json", "application/json; charset=utf-8");
    }

    /* GET /api/documents or POST /api/documents */
    if (strcmp(url, "/api/documents") == 0) {
        if (is_get) {
            size_t offset = query_size_param(conn, "offset", 0);
            size_t limit = query_size_param(conn, "limit", 100);
            const char *name = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "name");
            DocListResult list;
            TvStatus st = engine_list_docs(srv->engine, offset, limit, name, &list);
            if (st != TV_OK) return send_tv_err(conn, st);

            cJSON *d = cJSON_CreateObject();
            cJSON_AddNumberToObject(d, "total", (double)list.total);
            cJSON_AddNumberToObject(d, "offset", (double)offset);
            cJSON *arr = cJSON_CreateArray();
            for (size_t i = 0; i < list.count; ++i) {
                cJSON *item = cJSON_CreateObject();
                cJSON_AddNumberToObject(item, "id", (double)list.items[i].id);
                cJSON_AddStringToObject(item, "name", list.items[i].name);
                cJSON_AddNumberToObject(item, "latest_version", (double)list.items[i].latest_version);
                cJSON_AddNumberToObject(item, "version_count", (double)list.items[i].version_count);
                cJSON_AddNumberToObject(item, "logical_bytes", (double)list.items[i].logical_bytes);
                cJSON_AddItemToArray(arr, item);
            }
            cJSON_AddItemToObject(d, "documents", arr);
            engine_free_doc_list(&list);
            return send_ok(conn, MHD_HTTP_OK, d);
        }
        if (is_post) {
            const char *name = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "name");
            ImportResult ir;
            TvStatus st = engine_create(srv->engine, name, rc->body.data, rc->body.len, &ir);
            if (st != TV_OK) return send_tv_err(conn, st);
            return send_ok(conn, MHD_HTTP_CREATED, import_result_to_json(&ir));
        }
    }

    /* Routes under /api/documents/{id}... */
    if (strncmp(url, "/api/documents/", 15) == 0) {
        const char *p = url + 15;
        const char *slash = strchr(p, '/');
        size_t id_len = slash ? (size_t)(slash - p) : strlen(p);
        uint32_t doc_id = 0;
        if (!parse_pos_u32(p, id_len, &doc_id)) {
            return send_err(conn, MHD_HTTP_BAD_REQUEST, "INVALID", "invalid document id");
        }

        if (!slash) {
            if (is_get) {
                DocSummary ds;
                TvStatus st = engine_get_doc(srv->engine, doc_id, &ds);
                if (st != TV_OK) return send_tv_err(conn, st);
                cJSON *d = cJSON_CreateObject();
                cJSON_AddNumberToObject(d, "id", (double)ds.id);
                cJSON_AddStringToObject(d, "name", ds.name);
                cJSON_AddNumberToObject(d, "latest_version", (double)ds.latest_version);
                cJSON_AddNumberToObject(d, "version_count", (double)ds.version_count);
                cJSON_AddNumberToObject(d, "logical_bytes", (double)ds.logical_bytes);
                engine_free_doc_summary(&ds);
                return send_ok(conn, MHD_HTTP_OK, d);
            }
            if (is_del) {
                DeleteResult dr;
                TvStatus st = engine_delete(srv->engine, doc_id, &dr);
                if (st != TV_OK) return send_tv_err(conn, st);
                cJSON *d = cJSON_CreateObject();
                cJSON_AddNumberToObject(d, "document_id", (double)dr.document_id);
                cJSON_AddNumberToObject(d, "versions_deleted", (double)dr.versions_deleted);
                cJSON_AddNumberToObject(d, "occurrences_released", (double)dr.occurrences_released);
                cJSON_AddNumberToObject(d, "newly_zero_ref_chunks", (double)dr.newly_zero_ref_chunks);
                cJSON_AddNumberToObject(d, "newly_reclaimable_bytes", (double)dr.newly_reclaimable_bytes);
                return send_ok(conn, MHD_HTTP_OK, d);
            }
        } else if (strcmp(slash, "/versions") == 0) {
            if (is_get) {
                size_t offset = query_size_param(conn, "offset", 0);
                size_t limit = query_size_param(conn, "limit", 100);
                HistoryResult hr;
                TvStatus st = engine_get_history(srv->engine, doc_id, offset, limit, &hr);
                if (st != TV_OK) return send_tv_err(conn, st);
                cJSON *d = cJSON_CreateObject();
                cJSON_AddNumberToObject(d, "document_id", (double)hr.document_id);
                cJSON_AddStringToObject(d, "name", hr.name);
                cJSON_AddNumberToObject(d, "total", (double)hr.total);
                cJSON *arr = cJSON_CreateArray();
                for (size_t i = 0; i < hr.count; ++i) {
                    char hex[65];
                    sha256_to_hex(hr.items[i].digest, hex);
                    cJSON *v = cJSON_CreateObject();
                    cJSON_AddNumberToObject(v, "number", (double)hr.items[i].number);
                    cJSON_AddNumberToObject(v, "timestamp", (double)hr.items[i].timestamp);
                    cJSON_AddNumberToObject(v, "byte_length", (double)hr.items[i].byte_length);
                    cJSON_AddNumberToObject(v, "chunk_count", (double)hr.items[i].chunk_count);
                    cJSON_AddStringToObject(v, "sha256", hex);
                    cJSON_AddItemToArray(arr, v);
                }
                cJSON_AddItemToObject(d, "versions", arr);
                engine_free_history(&hr);
                return send_ok(conn, MHD_HTTP_OK, d);
            }
            if (is_post) {
                ImportResult ir;
                TvStatus st = engine_add_version(srv->engine, doc_id, rc->body.data, rc->body.len, &ir);
                if (st != TV_OK) return send_tv_err(conn, st);
                return send_ok(conn, ir.unchanged ? MHD_HTTP_OK : MHD_HTTP_CREATED,
                               import_result_to_json(&ir));
            }
        } else if (strcmp(slash, "/compare") == 0 && is_get) {
            uint32_t from_v = (uint32_t)query_size_param(conn, "from", 0);
            uint32_t to_v = (uint32_t)query_size_param(conn, "to", 0);
            CompareResult cr;
            TvStatus st = engine_compare_versions(srv->engine, doc_id, from_v, to_v, &cr);
            if (st != TV_OK) return send_tv_err(conn, st);
            cJSON *d = cJSON_CreateObject();
            cJSON_AddNumberToObject(d, "document_id", (double)cr.document_id);
            cJSON_AddNumberToObject(d, "from", (double)cr.from_version);
            cJSON_AddNumberToObject(d, "to", (double)cr.to_version);
            cJSON *sh = cJSON_CreateArray(), *ad = cJSON_CreateArray(), *rm = cJSON_CreateArray();
            for (size_t i = 0; i < cr.shared_count; ++i) cJSON_AddItemToArray(sh, cJSON_CreateNumber(cr.shared_ids[i]));
            for (size_t i = 0; i < cr.added_count; ++i) cJSON_AddItemToArray(ad, cJSON_CreateNumber(cr.added_ids[i]));
            for (size_t i = 0; i < cr.removed_count; ++i) cJSON_AddItemToArray(rm, cJSON_CreateNumber(cr.removed_ids[i]));
            cJSON_AddItemToObject(d, "shared_ids", sh);
            cJSON_AddItemToObject(d, "added_ids", ad);
            cJSON_AddItemToObject(d, "removed_ids", rm);
            engine_free_compare(&cr);
            return send_ok(conn, MHD_HTTP_OK, d);
        } else if (strncmp(slash, "/versions/", 10) == 0 && is_get) {
            const char *vp = slash + 10;
            const char *vslash = strchr(vp, '/');
            size_t vlen = vslash ? (size_t)(vslash - vp) : strlen(vp);
            uint32_t ver_no = 0;
            if (!parse_pos_u32(vp, vlen, &ver_no)) {
                return send_err(conn, MHD_HTTP_BAD_REQUEST, "INVALID", "invalid version number");
            }
            if (!vslash) {
                size_t offset = query_size_param(conn, "offset", 0);
                size_t limit = query_size_param(conn, "limit", 100);
                VersionMapResult vm;
                TvStatus st = engine_get_version_map(srv->engine, doc_id, ver_no, offset, limit, &vm);
                if (st != TV_OK) return send_tv_err(conn, st);
                cJSON *d = cJSON_CreateObject();
                cJSON_AddNumberToObject(d, "document_id", (double)vm.document_id);
                cJSON_AddNumberToObject(d, "version", (double)vm.version);
                cJSON_AddNumberToObject(d, "byte_length", (double)vm.byte_length);
                cJSON_AddNumberToObject(d, "chunk_count", (double)vm.chunk_count);
                cJSON_AddNumberToObject(d, "offset", (double)vm.offset);
                cJSON_AddNumberToObject(d, "total", (double)vm.total);
                cJSON *arr = cJSON_CreateArray();
                for (size_t i = 0; i < vm.count; ++i) {
                    cJSON *c = cJSON_CreateObject();
                    cJSON_AddNumberToObject(c, "id", (double)vm.chunks[i].id);
                    cJSON_AddNumberToObject(c, "position", (double)vm.chunks[i].position);
                    cJSON_AddNumberToObject(c, "start", (double)vm.chunks[i].start);
                    cJSON_AddNumberToObject(c, "length", (double)vm.chunks[i].length);
                    cJSON_AddNumberToObject(c, "storage_offset", (double)vm.chunks[i].storage_offset);
                    cJSON_AddNumberToObject(c, "refs", (double)vm.chunks[i].refs);
                    cJSON_AddItemToArray(arr, c);
                }
                cJSON_AddItemToObject(d, "chunks", arr);
                engine_free_version_map(&vm);
                return send_ok(conn, MHD_HTTP_OK, d);
            } else if (strcmp(vslash, "/download") == 0) {
                ByteBuf out;
                TvStatus st = engine_restore(srv->engine, doc_id, ver_no, &out);
                if (st != TV_OK) return send_tv_err(conn, st);
                char fname[64];
                snprintf(fname, sizeof(fname), "doc_%u_v%u.txt", doc_id, ver_no);
                enum MHD_Result r = send_raw_bytes(conn, out.data, out.len,
                                                   "application/octet-stream", fname);
                byte_buf_free(&out);
                return r;
            }
        }
    }

    /* GET /api/chunks */
    if (is_get && strcmp(url, "/api/chunks") == 0) {
        size_t offset = query_size_param(conn, "offset", 0);
        size_t limit = query_size_param(conn, "limit", 100);
        const char *fstr = MHD_lookup_connection_value(conn, MHD_GET_ARGUMENT_KIND, "status");
        ChunkFilter filt = CHUNK_FILTER_ALL;
        if (fstr && strcmp(fstr, "live") == 0) filt = CHUNK_FILTER_LIVE;
        else if (fstr && strcmp(fstr, "dead") == 0) filt = CHUNK_FILTER_DEAD;

        ChunkListResult cl;
        TvStatus st = engine_list_chunks(srv->engine, offset, limit, filt, &cl);
        if (st != TV_OK) return send_tv_err(conn, st);

        cJSON *d = cJSON_CreateObject();
        cJSON_AddNumberToObject(d, "total", (double)cl.total);
        cJSON_AddNumberToObject(d, "offset", (double)offset);
        cJSON *arr = cJSON_CreateArray();
        for (size_t i = 0; i < cl.count; ++i) {
            char hex[65];
            sha256_to_hex(cl.items[i].digest, hex);
            cJSON *c = cJSON_CreateObject();
            cJSON_AddNumberToObject(c, "id", (double)cl.items[i].id);
            cJSON_AddNumberToObject(c, "length", (double)cl.items[i].length);
            cJSON_AddStringToObject(c, "sha256", hex);
            cJSON_AddNumberToObject(c, "offset", (double)cl.items[i].offset);
            cJSON_AddNumberToObject(c, "refs", (double)cl.items[i].refs);
            cJSON_AddBoolToObject(c, "live", cl.items[i].live);
            cJSON_AddItemToArray(arr, c);
        }
        cJSON_AddItemToObject(d, "chunks", arr);
        engine_free_chunk_list(&cl);
        return send_ok(conn, MHD_HTTP_OK, d);
    }

    /* Routes under /api/chunks/{id}... */
    if (strncmp(url, "/api/chunks/", 12) == 0 && is_get) {
        const char *p = url + 12;
        const char *slash = strchr(p, '/');
        size_t id_len = slash ? (size_t)(slash - p) : strlen(p);
        uint32_t cid = 0;
        if (!parse_pos_u32(p, id_len, &cid)) {
            return send_err(conn, MHD_HTTP_BAD_REQUEST, "INVALID", "invalid chunk id");
        }
        if (!slash) {
            ChunkInfo ci;
            TvStatus st = engine_get_chunk(srv->engine, cid, &ci);
            if (st != TV_OK) return send_tv_err(conn, st);
            char hex[65];
            sha256_to_hex(ci.digest, hex);
            cJSON *d = cJSON_CreateObject();
            cJSON_AddNumberToObject(d, "id", (double)ci.id);
            cJSON_AddNumberToObject(d, "length", (double)ci.length);
            cJSON_AddStringToObject(d, "sha256", hex);
            cJSON_AddNumberToObject(d, "offset", (double)ci.offset);
            cJSON_AddNumberToObject(d, "refs", (double)ci.refs);
            return send_ok(conn, MHD_HTTP_OK, d);
        } else if (strcmp(slash, "/bytes") == 0) {
            ByteBuf out;
            TvStatus st = engine_read_chunk_bytes(srv->engine, cid, &out);
            if (st != TV_OK) return send_tv_err(conn, st);
            enum MHD_Result r = send_raw_bytes(conn, out.data, out.len,
                                               "application/octet-stream", NULL);
            byte_buf_free(&out);
            return r;
        } else if (strcmp(slash, "/refs") == 0) {
            size_t offset = query_size_param(conn, "offset", 0);
            size_t limit = query_size_param(conn, "limit", 100);
            ChunkRefsResult cr;
            TvStatus st = engine_get_chunk_refs(srv->engine, cid, offset, limit, &cr);
            if (st != TV_OK) return send_tv_err(conn, st);
            cJSON *d = cJSON_CreateObject();
            cJSON_AddNumberToObject(d, "chunk_id", (double)cr.chunk_id);
            cJSON_AddNumberToObject(d, "total", (double)cr.total);
            cJSON *arr = cJSON_CreateArray();
            for (size_t i = 0; i < cr.count; ++i) {
                cJSON *item = cJSON_CreateObject();
                cJSON_AddNumberToObject(item, "document_id", (double)cr.items[i].document_id);
                cJSON_AddStringToObject(item, "doc_name", cr.items[i].doc_name);
                cJSON_AddNumberToObject(item, "version_number", (double)cr.items[i].version_number);
                cJSON_AddNumberToObject(item, "chunk_position", (double)cr.items[i].chunk_position);
                cJSON_AddNumberToObject(item, "byte_start", (double)cr.items[i].byte_start);
                cJSON_AddItemToArray(arr, item);
            }
            cJSON_AddItemToObject(d, "refs", arr);
            engine_free_chunk_refs(&cr);
            return send_ok(conn, MHD_HTTP_OK, d);
        }
    }

    /* POST /api/reclaim */
    if (is_post && strcmp(url, "/api/reclaim") == 0) {
        ReclaimResult rr;
        TvStatus st = engine_reclaim(srv->engine, &rr);
        if (st != TV_OK) return send_tv_err(conn, st);
        cJSON *d = cJSON_CreateObject();
        cJSON_AddNumberToObject(d, "chunks_removed", (double)rr.chunks_removed);
        cJSON_AddNumberToObject(d, "bytes_reclaimed", (double)rr.bytes_reclaimed);
        cJSON_AddNumberToObject(d, "before_bytes", (double)rr.before_bytes);
        cJSON_AddNumberToObject(d, "after_bytes", (double)rr.after_bytes);
        cJSON_AddBoolToObject(d, "noop", rr.noop);
        return send_ok(conn, MHD_HTTP_OK, d);
    }

    return send_err(conn, MHD_HTTP_NOT_FOUND, "NOT_FOUND", "route not found");
}

TvStatus tv_server_start(TvServer **out, Engine *engine, uint16_t port)
{
    if (!out || !engine || port == 0) return TV_ERR_INVALID;
    *out = NULL;

    TvServer *srv = calloc(1, sizeof(TvServer));
    if (!srv) return TV_ERR_OOM;
    srv->engine = engine;
    srv->port = port;

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    srv->daemon = MHD_start_daemon(
        MHD_USE_INTERNAL_POLLING_THREAD | MHD_USE_THREAD_PER_CONNECTION,
        port,
        NULL, NULL,
        handle_request, srv,
        MHD_OPTION_SOCK_ADDR, (struct sockaddr *)&addr,
        MHD_OPTION_CONNECTION_LIMIT, (unsigned int)16,
        MHD_OPTION_CONNECTION_TIMEOUT, (unsigned int)30,
        MHD_OPTION_NOTIFY_COMPLETED, req_completed_cb, NULL,
        MHD_OPTION_END);

    if (!srv->daemon) {
        free(srv);
        return TV_ERR_IO;
    }

    *out = srv;
    return TV_OK;
}

void tv_server_stop(TvServer *srv)
{
    if (!srv) return;
    if (srv->daemon) {
        MHD_stop_daemon(srv->daemon);
    }
    free(srv);
}

