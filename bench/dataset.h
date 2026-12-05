#ifndef TEXTVAULT_DATASET_H
#define TEXTVAULT_DATASET_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    ByteBuf *versions;
    size_t count;
} BenchDataset;

/* Deterministic sequence of text revisions (prefix shift, edit, reorder, append, revert). */
TvStatus dataset_generate_revisions(uint32_t seed, size_t base_bytes, size_t num_versions,
                                    BenchDataset *out);
void dataset_free(BenchDataset *ds);

/* Deterministic large text buffer for parallel scaling benchmarks. */
TvStatus dataset_generate_large_text(uint32_t seed, size_t bytes, ByteBuf *out);

#endif /* TEXTVAULT_DATASET_H */

