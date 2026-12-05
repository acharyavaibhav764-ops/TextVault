#include "config.h"
#include "types.h"
#include <stdio.h>
#include <string.h>

int run_dsa_tests(void);
int run_storage_tests(void);
int run_engine_tests(void);
int run_parallel_tests(void);
int run_recovery_tests(void);

static int test_phase0_contracts(void)
{
    TvConfig cfg = tv_default_config();
    if (cfg.min_preferred != 128u || cfg.target_chunk != 256u ||
        cfg.max_chunk != 512u || cfg.min_pattern != 32u ||
        TV_CHUNK_RECORD_HEADER_BYTES != 48u || TV_REF_BYTES != 4u ||
        strcmp(tv_status_str(TV_OK), "ok") != 0) {
        fprintf(stderr, "FAIL: Phase 0 contracts\n");
        return 1;
    }
    return 0;
}

int main(void)
{
    int rc = 0;
    rc |= test_phase0_contracts();
    rc |= run_dsa_tests();
    rc |= run_storage_tests();
    rc |= run_engine_tests();
    rc |= run_parallel_tests();
    rc |= run_recovery_tests();

    if (rc != 0) {
        fprintf(stderr, "Tests FAILED\n");
        return 1;
    }
    printf("All tests passed.\n");
    return 0;
}
