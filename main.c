#include "config.h"
#include "dsa/sha256.h"
#include "dsa/vector.h"
#include "engine.h"
#include "frontend/server.h"
#include "os/input.h"
#include "types.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop_requested = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop_requested = 1;
}

static void print_usage(const char *prog)
{
    printf("Usage: %s [--repo PATH] [--workers N] [--serial] <command> [args]\n", prog);
    printf("Commands:\n");
    printf("  init\n");
    printf("  create <name> <file>\n");
    printf("  add-version <doc_id> <file>\n");
    printf("  list\n");
    printf("  history <doc_id>\n");
    printf("  restore <doc_id> <version> <out_file> [--force]\n");
    printf("  verify\n");
    printf("  delete <doc_id> --yes\n");
    printf("  reclaim --yes\n");
    printf("  serve [--port N]\n");
}

static bool parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 10);
    if (!end || *end != '\0' || v == 0 || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

int main(int argc, char **argv)
{
    TvConfig cfg = tv_default_config();
    const char *repo_path = "./repository";
    int idx = 1;

    while (idx < argc) {
        if (strcmp(argv[idx], "--repo") == 0 && idx + 1 < argc) {
            repo_path = argv[idx + 1];
            idx += 2;
        } else if (strcmp(argv[idx], "--workers") == 0 && idx + 1 < argc) {
            uint32_t w = 0;
            if (!parse_u32(argv[idx + 1], &w) || (w != 1 && w != 2 && w != 4 && w != 8)) {
                fprintf(stderr, "Invalid --workers value (expected 1, 2, 4, or 8)\n");
                return 1;
            }
            cfg.workers = w;
            idx += 2;
        } else if (strcmp(argv[idx], "--serial") == 0) {
            cfg.force_serial = true;
            idx++;
        } else if (strcmp(argv[idx], "--help") == 0 || strcmp(argv[idx], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            break;
        }
    }

    if (idx >= argc) {
        print_usage(argv[0]);
        return 1;
    }

    const char *cmd = argv[idx++];
    Engine *e = NULL;
    TvStatus st = engine_open(&e, repo_path, &cfg);
    if (st != TV_OK) {
        fprintf(stderr, "Failed to open repository '%s': %s\n", repo_path, tv_status_str(st));
        return 1;
    }

    int exit_code = 0;

    if (strcmp(cmd, "init") == 0) {
        printf("Initialized repository at %s\n", repo_path);
    } else if (strcmp(cmd, "create") == 0) {
        if (idx + 2 > argc) {
            fprintf(stderr, "Usage: create <name> <file>\n");
            exit_code = 1;
        } else {
            const char *name = argv[idx];
            const char *fpath = argv[idx + 1];
            ByteBuf input;
            st = input_read_file(fpath, cfg.max_input, &input);
            if (st != TV_OK) {
                fprintf(stderr, "Read error '%s': %s\n", fpath, tv_status_str(st));
                exit_code = 1;
            } else {
                ImportResult res;
                st = engine_create(e, name, input.data, input.len, &res);
                byte_buf_free(&input);
                if (st != TV_OK) {
                    fprintf(stderr, "Create failed: %s\n", tv_status_str(st));
                    exit_code = 1;
                } else {
                    printf("Created doc %u ('%s') v%u: %llu B -> %u refs, %u new chunks, %llu B physical added\n",
                           res.document_id, name, res.version,
                           (unsigned long long)res.input_bytes,
                           res.manifest_refs, res.new_unique_chunks,
                           (unsigned long long)res.physical_bytes_added);
                }
            }
        }
    } else if (strcmp(cmd, "add-version") == 0) {
        if (idx + 2 > argc) {
            fprintf(stderr, "Usage: add-version <doc_id> <file>\n");
            exit_code = 1;
        } else {
            uint32_t doc_id = 0;
            if (!parse_u32(argv[idx], &doc_id)) {
                fprintf(stderr, "Invalid doc_id\n");
                exit_code = 1;
            } else {
                const char *fpath = argv[idx + 1];
                ByteBuf input;
                st = input_read_file(fpath, cfg.max_input, &input);
                if (st != TV_OK) {
                    fprintf(stderr, "Read error '%s': %s\n", fpath, tv_status_str(st));
                    exit_code = 1;
                } else {
                    ImportResult res;
                    st = engine_add_version(e, doc_id, input.data, input.len, &res);
                    byte_buf_free(&input);
                    if (st != TV_OK) {
                        fprintf(stderr, "Add-version failed: %s\n", tv_status_str(st));
                        exit_code = 1;
                    } else if (res.unchanged) {
                        printf("Unchanged: doc %u remains at v%u (no version created)\n",
                               res.document_id, res.version);
                    } else {
                        printf("Added doc %u v%u: %llu B -> %u refs, %u new chunks, %llu B physical added\n",
                               res.document_id, res.version,
                               (unsigned long long)res.input_bytes,
                               res.manifest_refs, res.new_unique_chunks,
                               (unsigned long long)res.physical_bytes_added);
                    }
                }
            }
        }
    } else if (strcmp(cmd, "list") == 0) {
        DocListResult list;
        st = engine_list_docs(e, 0, 200, NULL, &list);
        if (st != TV_OK) {
            fprintf(stderr, "List failed: %s\n", tv_status_str(st));
            exit_code = 1;
        } else {
            printf("Active documents (%zu total):\n", list.total);
            for (size_t i = 0; i < list.count; ++i) {
                printf("  id=%u  name=%s  latest=v%u  versions=%u  logical=%llu B\n",
                       list.items[i].id, list.items[i].name,
                       list.items[i].latest_version, list.items[i].version_count,
                       (unsigned long long)list.items[i].logical_bytes);
            }
            engine_free_doc_list(&list);
        }
    } else if (strcmp(cmd, "history") == 0) {
        uint32_t doc_id = 0;
        if (idx >= argc || !parse_u32(argv[idx], &doc_id)) {
            fprintf(stderr, "Usage: history <doc_id>\n");
            exit_code = 1;
        } else {
            HistoryResult hist;
            st = engine_get_history(e, doc_id, 0, 200, &hist);
            if (st != TV_OK) {
                fprintf(stderr, "History failed: %s\n", tv_status_str(st));
                exit_code = 1;
            } else {
                printf("History for doc %u ('%s', %zu versions):\n",
                       hist.document_id, hist.name, hist.total);
                for (size_t i = 0; i < hist.count; ++i) {
                    char hex[65];
                    sha256_to_hex(hist.items[i].digest, hex);
                    printf("  v%u  bytes=%llu  chunks=%u  sha256=%.16s...\n",
                           hist.items[i].number,
                           (unsigned long long)hist.items[i].byte_length,
                           hist.items[i].chunk_count, hex);
                }
                engine_free_history(&hist);
            }
        }
    } else if (strcmp(cmd, "restore") == 0) {
        uint32_t doc_id = 0, ver = 0;
        if (idx + 3 > argc || !parse_u32(argv[idx], &doc_id) || !parse_u32(argv[idx + 1], &ver)) {
            fprintf(stderr, "Usage: restore <doc_id> <version> <out_file> [--force]\n");
            exit_code = 1;
        } else {
            const char *out_path = argv[idx + 2];
            bool force = (idx + 3 < argc && strcmp(argv[idx + 3], "--force") == 0);
            ByteBuf restored;
            st = engine_restore(e, doc_id, ver, &restored);
            if (st != TV_OK) {
                fprintf(stderr, "Restore failed: %s\n", tv_status_str(st));
                exit_code = 1;
            } else {
                st = input_write_file(out_path, restored.data, restored.len, force);
                byte_buf_free(&restored);
                if (st != TV_OK) {
                    fprintf(stderr, "Write failed '%s': %s\n", out_path, tv_status_str(st));
                    exit_code = 1;
                } else {
                    printf("Restored doc %u v%u to %s (%zu B)\n",
                           doc_id, ver, out_path, restored.len);
                }
            }
        }
    } else if (strcmp(cmd, "verify") == 0) {
        VerifyResult vr;
        st = engine_verify(e, &vr);
        if (st != TV_OK) {
            fprintf(stderr, "Verify FAILED: %s\n", tv_status_str(st));
            exit_code = 1;
        } else {
            printf("Verify OK: %u docs, %u versions, %llu chunk references verified\n",
                   vr.docs_checked, vr.versions_checked,
                   (unsigned long long)vr.chunks_checked);
        }
    } else if (strcmp(cmd, "delete") == 0) {
        uint32_t doc_id = 0;
        bool yes = (idx + 1 < argc && strcmp(argv[idx + 1], "--yes") == 0);
        if (idx >= argc || !parse_u32(argv[idx], &doc_id) || !yes) {
            fprintf(stderr, "Usage: delete <doc_id> --yes\n");
            exit_code = 1;
        } else {
            DeleteResult dr;
            st = engine_delete(e, doc_id, &dr);
            if (st != TV_OK) {
                fprintf(stderr, "Delete failed: %s\n", tv_status_str(st));
                exit_code = 1;
            } else {
                printf("Deleted doc %u (%u versions, %llu refs released, %llu chunks now reclaimable = %llu B)\n",
                       dr.document_id, dr.versions_deleted,
                       (unsigned long long)dr.occurrences_released,
                       (unsigned long long)dr.newly_zero_ref_chunks,
                       (unsigned long long)dr.newly_reclaimable_bytes);
            }
        }
    } else if (strcmp(cmd, "reclaim") == 0) {
        bool yes = (idx < argc && strcmp(argv[idx], "--yes") == 0);
        if (!yes) {
            fprintf(stderr, "Usage: reclaim --yes\n");
            exit_code = 1;
        } else {
            ReclaimResult rr;
            st = engine_reclaim(e, &rr);
            if (st != TV_OK) {
                fprintf(stderr, "Reclaim failed: %s\n", tv_status_str(st));
                exit_code = 1;
            } else if (rr.noop) {
                printf("Reclaim no-op: no dead chunks to remove (%llu B)\n",
                       (unsigned long long)rr.before_bytes);
            } else {
                printf("Reclaimed %llu chunks (%llu B saved: %llu B -> %llu B)\n",
                       (unsigned long long)rr.chunks_removed,
                       (unsigned long long)rr.bytes_reclaimed,
                       (unsigned long long)rr.before_bytes,
                       (unsigned long long)rr.after_bytes);
            }
        }
    } else if (strcmp(cmd, "stats") == 0) {
        RepoStats rs;
        st = engine_get_stats(e, &rs);
        if (st != TV_OK) {
            fprintf(stderr, "Stats failed: %s\n", tv_status_str(st));
            exit_code = 1;
        } else {
            printf("Documents: %u, Versions: %u\n", rs.active_documents, rs.active_versions);
            printf("Logical bytes (L): %llu\n", (unsigned long long)rs.logical_bytes);
            printf("Live unique payload (U): %llu\n", (unsigned long long)rs.live_unique_bytes);
            printf("Physical payload (P): %llu\n", (unsigned long long)rs.physical_payload_bytes);
            printf("Disk bytes (D): %llu (chunks.dat=%llu, catalog.dat=%llu)\n",
                   (unsigned long long)rs.disk_bytes,
                   (unsigned long long)rs.chunks_file_bytes,
                   (unsigned long long)rs.catalog_file_bytes);
            printf("Reclaimable: %llu chunks, %llu B\n",
                   (unsigned long long)rs.reclaimable_chunks,
                   (unsigned long long)rs.reclaimable_bytes);
        }
    } else if (strcmp(cmd, "serve") == 0) {
        uint16_t port = cfg.port;
        if (idx + 1 < argc && strcmp(argv[idx], "--port") == 0) {
            uint32_t p = 0;
            if (!parse_u32(argv[idx + 1], &p) || p > 65535u) {
                fprintf(stderr, "Invalid --port value\n");
                exit_code = 1;
            } else {
                port = (uint16_t)p;
            }
        }
        if (exit_code == 0) {
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_handler = on_signal;
            sigaction(SIGINT, &sa, NULL);
            sigaction(SIGTERM, &sa, NULL);

            TvServer *srv = NULL;
            st = tv_server_start(&srv, e, port);
            if (st != TV_OK) {
                fprintf(stderr, "Failed to start server on port %u: %s\n",
                        port, tv_status_str(st));
                exit_code = 1;
            } else {
                printf("TextVault serving at http://127.0.0.1:%u (Ctrl+C to stop)\n", port);
                fflush(stdout);
                while (!g_stop_requested) {
                    sleep(1);
                }
                printf("\nShutting down...\n");
                tv_server_stop(srv);
            }
        }
    } else {
        fprintf(stderr, "Unknown command '%s'\n", cmd);
        print_usage(argv[0]);
        exit_code = 1;
    }

    engine_close(e);
    return exit_code;
}
