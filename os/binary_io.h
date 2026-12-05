#ifndef TEXTVAULT_BINARY_IO_H
#define TEXTVAULT_BINARY_IO_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

void put_u32_le(uint8_t out[4], uint32_t v);
uint32_t get_u32_le(const uint8_t in[4]);
void put_u64_le(uint8_t out[8], uint64_t v);
uint64_t get_u64_le(const uint8_t in[8]);

TvStatus write_all(int fd, const void *buf, size_t len);
TvStatus read_all_exact(int fd, void *buf, size_t len, size_t *out_read);
TvStatus pread_all(int fd, void *buf, size_t len, uint64_t offset);
TvStatus fsync_retry(int fd);
TvStatus fsync_dir(const char *dir_path);
TvStatus file_size_fd(int fd, uint64_t *out_size);
TvStatus ensure_dir_exists(const char *path);

#endif /* TEXTVAULT_BINARY_IO_H */

