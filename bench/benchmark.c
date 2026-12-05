#include "bench/dataset.h"
#include "dsa/vector.h"
#include "engine.h"
#include "os/binary_io.h"
#include "os/metrics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void rm_bench_dir(const char *dir)
{
    char p[128];
    snprintf(p, sizeof(p), "%s/chunks.dat", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/catalog.dat", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/repo.lock", dir); unlink(p);
    snprintf(p, sizeof(p), "%s/chunks.compact.tmp", dir); unlink(p);
    rmdir(dir);
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da < db) ? -1 : (da > db ? 1 : 0);
}

typedef struct {
    const char *label;
    TvOptMode mode;
    uint64_t logical_bytes;
    uint64_t live_unique_bytes;
    uint64_t disk_bytes;
    double total_ms;
} StorageBenchRow;

static TvStatus run_storage_mode(const BenchDataset *ds, const char *label,
                                 TvOptMode mode, StorageBenchRow *out)
{
    char dir[64];
    strcpy(dir, "/tmp/tv_b_stor_XXXXXX");
    if (!mkdtemp(dir)) return TV_ERR_IO;

    TvConfig cfg = tv_default_config();
    cfg.opt_mode = mode;

    Engine *e = NULL;
    TvStatus st = engine_open(&e, dir, &cfg);
    if (st != TV_OK) {
        rm_bench_dir(dir);
        return st;
    }

    double t0 = tv_now_ms();
    ImportResult ir;
    st = engine_create(e, "bench_doc.txt", ds->versions[0].data, ds->versions[0].len, &ir);
    for (size_t i = 1; i < ds->count && st == TV_OK; ++i) {
        st = engine_add_version(e, 1, ds->versions[i].data, ds->versions[i].len, &ir);
    }
    double elapsed = tv_now_ms() - t0;

    RepoStats rs = {0};
    if (st == TV_OK) st = engine_get_stats(e, &rs);

    engine_close(e);
    rm_bench_dir(dir);

    if (st != TV_OK) return st;
    out->label = label;
    out->mode = mode;
    out->logical_bytes = rs.logical_bytes;
    out->live_unique_bytes = rs.live_unique_bytes;
    out->disk_bytes = rs.disk_bytes;
    out->total_ms = elapsed;
    return TV_OK;
}

typedef struct {
    const char *label;
    bool force_serial;
    uint32_t workers;
    double median_ms;
    double min_ms;
    double max_ms;
    double throughput_mibs;
} WorkerBenchRow;

static TvStatus run_worker_mode(const ByteBuf *base, const ByteBuf *target,
                                const char *label, bool force_serial,
                                uint32_t workers, WorkerBenchRow *out)
{
    double samples[5];
    for (int trial = 0; trial < 5; ++trial) {
        char dir[64];
        strcpy(dir, "/tmp/tv_b_wrk_XXXXXX");
        if (!mkdtemp(dir)) return TV_ERR_IO;

        TvConfig cfg = tv_default_config();
        cfg.force_serial = force_serial;
        cfg.workers = workers;

        Engine *e = NULL;
        TvStatus st = engine_open(&e, dir, &cfg);
        if (st == TV_OK) {
            ImportResult ir;
            st = engine_create(e, "base.txt", base->data, base->len, &ir);
            if (st == TV_OK) {
                double t0 = tv_now_ms();
                st = engine_add_version(e, 1, target->data, target->len, &ir);
                samples[trial] = tv_now_ms() - t0;
            }
            engine_close(e);
        }
        rm_bench_dir(dir);
        if (st != TV_OK) return st;
    }

    qsort(samples, 5, sizeof(double), cmp_double);
    out->label = label;
    out->force_serial = force_serial;
    out->workers = workers;
    out->median_ms = samples[2];
    out->min_ms = samples[0];
    out->max_ms = samples[4];
    double mib = (double)target->len / (1024.0 * 1024.0);
    out->throughput_mibs = (out->median_ms > 0.0) ? (mib / (out->median_ms / 1000.0)) : 0.0;
    return TV_OK;
}

int main(void)
{
    if (ensure_dir_exists("results") != TV_OK) {
        fprintf(stderr, "Failed to create results/ directory\n");
        return 1;
    }

    BenchDataset ds;
    if (dataset_generate_revisions(0x5456454Cu, 32768u, 15u, &ds) != TV_OK) {
        fprintf(stderr, "Failed to generate revision dataset\n");
        return 1;
    }

    StorageBenchRow srows[4];
    const struct { const char *label; TvOptMode mode; } smodes[4] = {
        {"fixed_256",  TV_OPT_FIXED_256},
        {"whitespace", TV_OPT_WHITESPACE_ONLY},
        {"ac_greedy",  TV_OPT_GREEDY},
        {"ac_cost_dp", TV_OPT_COST_DP}
    };

    for (size_t i = 0; i < 4; ++i) {
        if (run_storage_mode(&ds, smodes[i].label, smodes[i].mode, &srows[i]) != TV_OK) {
            fprintf(stderr, "Storage benchmark failed on %s\n", smodes[i].label);
            dataset_free(&ds);
            return 1;
        }
    }

    uint64_t full_copy_bytes = srows[3].logical_bytes;

    /* Worker scaling on 1 MiB input with existing 512 KiB AC dictionary */
    ByteBuf base_buf, target_buf;
    if (dataset_generate_large_text(0x11223344u, 512u * 1024u, &base_buf) != TV_OK) {
        dataset_free(&ds);
        return 1;
    }
    byte_buf_init(&target_buf);
    byte_buf_append(&target_buf, (const uint8_t *)"[SHIFT] ", 8u);
    byte_buf_append(&target_buf, base_buf.data, base_buf.len);
    byte_buf_append(&target_buf, base_buf.data, base_buf.len);

    WorkerBenchRow wrows[5];
    const struct { const char *label; bool serial; uint32_t w; } wmodes[5] = {
        {"serial", true,  1u},
        {"1w",     false, 1u},
        {"2w",     false, 2u},
        {"4w",     false, 4u},
        {"8w",     false, 8u}
    };
    for (size_t i = 0; i < 5; ++i) {
        if (run_worker_mode(&base_buf, &target_buf, wmodes[i].label,
                            wmodes[i].serial, wmodes[i].w, &wrows[i]) != TV_OK) {
            fprintf(stderr, "Worker benchmark failed on %s\n", wmodes[i].label);
            byte_buf_free(&base_buf);
            byte_buf_free(&target_buf);
            dataset_free(&ds);
            return 1;
        }
    }

    FILE *fjson = fopen("results/benchmarks.json", "w");
    FILE *fcsv = fopen("results/benchmarks.csv", "w");
    if (!fjson || !fcsv) {
        if (fjson) fclose(fjson);
        if (fcsv) fclose(fcsv);
        byte_buf_free(&base_buf);
        byte_buf_free(&target_buf);
        dataset_free(&ds);
        return 1;
    }

    fprintf(fcsv, "category,label,logical_bytes,unique_bytes,disk_bytes,median_ms,throughput_mibs\n");
    fprintf(fcsv, "storage,full_copies,%llu,%llu,%llu,0.00,0.00\n",
            (unsigned long long)full_copy_bytes,
            (unsigned long long)full_copy_bytes,
            (unsigned long long)full_copy_bytes);
    for (size_t i = 0; i < 4; ++i) {
        fprintf(fcsv, "storage,%s,%llu,%llu,%llu,%.2f,0.00\n",
                srows[i].label,
                (unsigned long long)srows[i].logical_bytes,
                (unsigned long long)srows[i].live_unique_bytes,
                (unsigned long long)srows[i].disk_bytes,
                srows[i].total_ms);
    }
    for (size_t i = 0; i < 5; ++i) {
        fprintf(fcsv, "workers,%s,%zu,0,0,%.2f,%.2f\n",
                wrows[i].label, target_buf.len,
                wrows[i].median_ms, wrows[i].throughput_mibs);
    }
    fclose(fcsv);

    fprintf(fjson, "{\n  \"storage_methods\": [\n");
    fprintf(fjson, "    {\"method\":\"full_copies\",\"logical_bytes\":%llu,\"unique_bytes\":%llu,\"disk_bytes\":%llu,\"ms\":0.0},\n",
            (unsigned long long)full_copy_bytes, (unsigned long long)full_copy_bytes, (unsigned long long)full_copy_bytes);
    for (size_t i = 0; i < 4; ++i) {
        fprintf(fjson, "    {\"method\":\"%s\",\"logical_bytes\":%llu,\"unique_bytes\":%llu,\"disk_bytes\":%llu,\"ms\":%.2f}%s\n",
                srows[i].label,
                (unsigned long long)srows[i].logical_bytes,
                (unsigned long long)srows[i].live_unique_bytes,
                (unsigned long long)srows[i].disk_bytes,
                srows[i].total_ms,
                (i + 1u < 4u) ? "," : "");
    }
    fprintf(fjson, "  ],\n  \"worker_scaling\": [\n");
    for (size_t i = 0; i < 5; ++i) {
        double speedup = (wrows[i].median_ms > 0.0) ? (wrows[0].median_ms / wrows[i].median_ms) : 0.0;
        fprintf(fjson, "    {\"label\":\"%s\",\"workers\":%u,\"median_ms\":%.2f,\"min_ms\":%.2f,\"max_ms\":%.2f,\"speedup\":%.2f,\"throughput_mibs\":%.2f}%s\n",
                wrows[i].label, wrows[i].workers, wrows[i].median_ms,
                wrows[i].min_ms, wrows[i].max_ms, speedup, wrows[i].throughput_mibs,
                (i + 1u < 5u) ? "," : "");
    }
    fprintf(fjson, "  ]\n}\n");
    fclose(fjson);

    printf("Benchmarks written to results/benchmarks.json and results/benchmarks.csv\n");
    printf("\nStorage comparison (15 revisions, L=%llu B):\n", (unsigned long long)full_copy_bytes);
    for (size_t i = 0; i < 4; ++i) {
        double save = 100.0 * (double)(full_copy_bytes - srows[i].disk_bytes) / (double)full_copy_bytes;
        printf("  %-12s disk=%8llu B  unique=%8llu B  net_saving=%.1f%%  time=%.2f ms\n",
               srows[i].label,
               (unsigned long long)srows[i].disk_bytes,
               (unsigned long long)srows[i].live_unique_bytes,
               save, srows[i].total_ms);
    }
    printf("\nWorker scaling (1 MiB shifted+doubled input, 5-trial median):\n");
    for (size_t i = 0; i < 5; ++i) {
        double speedup = (wrows[i].median_ms > 0.0) ? (wrows[0].median_ms / wrows[i].median_ms) : 0.0;
        printf("  %-8s median=%.2f ms  speedup=%.2fx  throughput=%.2f MiB/s\n",
               wrows[i].label, wrows[i].median_ms, speedup, wrows[i].throughput_mibs);
    }

    byte_buf_free(&base_buf);
    byte_buf_free(&target_buf);
    dataset_free(&ds);
    return 0;
}

