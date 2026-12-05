#include "os/metrics.h"
#include <time.h>

double tv_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1000000.0;
}

const char *op_stage_str(OpStage s)
{
    switch (s) {
    case OP_STAGE_IDLE:        return "idle";
    case OP_STAGE_READ:        return "read";
    case OP_STAGE_AC_MATCH:    return "ac_match";
    case OP_STAGE_DP:          return "dp";
    case OP_STAGE_HASH_VERIFY: return "hash_verify";
    case OP_STAGE_FINAL_DEDUP: return "final_dedup";
    case OP_STAGE_AC_REBUILD:  return "ac_rebuild";
    case OP_STAGE_COMMIT:      return "commit";
    case OP_STAGE_RECLAIM:     return "reclaim";
    default:                   return "unknown";
    }
}

