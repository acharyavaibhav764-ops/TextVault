#ifndef TEXTVAULT_INPUT_H
#define TEXTVAULT_INPUT_H

#include "types.h"
#include <stdbool.h>
#include <stddef.h>

/* Bounded read of an input file into an owned ByteBuf. */
TvStatus input_read_file(const char *path, size_t max_bytes, ByteBuf *out);

/* Write restored bytes to path; refuses existing files unless overwrite is true. */
TvStatus input_write_file(const char *path, const uint8_t *data, size_t len, bool overwrite);

#endif /* TEXTVAULT_INPUT_H */

