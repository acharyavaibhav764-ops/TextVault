#ifndef TEXTVAULT_METRICS_H
#define TEXTVAULT_METRICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    double whole_sha_ms;
    double ac_match_ms;
    double dp_ms;
    double hash_verify_ms;
    double final_dedup_ms;
    double ac_rebuild_ms;
    double store_write_ms;
    double catalog_sync_ms;
    double publish_ms;
    double total_ms;
} StageTimings;

typedef enum {
    OP_STAGE_IDLE = 0,
    OP_STAGE_READ = 1,
    OP_STAGE_AC_MATCH = 2,
    OP_STAGE_DP = 3,
    OP_STAGE_HASH_VERIFY = 4,
    OP_STAGE_FINAL_DEDUP = 5,
    OP_STAGE_AC_REBUILD = 6,
    OP_STAGE_COMMIT = 7,
    OP_STAGE_RECLAIM = 8
} OpStage;

typedef struct {
    bool busy;
    OpStage stage;
    uint32_t workers;
    size_t match_tasks;
    size_t hash_tasks;
    size_t candidate_count;
    size_t max_queue_occupancy;
    StageTimings last_timings;
} OperationStatus;

double tv_now_ms(void);
const char *op_stage_str(OpStage s);

#endif /* TEXTVAULT_METRICS_H */

