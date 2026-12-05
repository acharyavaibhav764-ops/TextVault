#include "os/binary_io.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

void put_u32_le(uint8_t out[4], uint32_t v)
{
    for (unsigned i = 0; i < 4u; ++i) {
        out[i] = (uint8_t)(v >> (8u * i));
    }
}

uint32_t get_u32_le(const uint8_t in[4])
{
    uint32_t v = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        v |= (uint32_t)in[i] << (8u * i);
    }
    return v;
}

void put_u64_le(uint8_t out[8], uint64_t v)
{
    for (unsigned i = 0; i < 8u; ++i) {
        out[i] = (uint8_t)(v >> (8u * i));
    }
}

uint64_t get_u64_le(const uint8_t in[8])
{
    uint64_t v = 0;
    for (unsigned i = 0; i < 8u; ++i) {
        v |= (uint64_t)in[i] << (8u * i);
    }
    return v;
}

TvStatus write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return TV_ERR_IO;
        }
        if (n == 0) return TV_ERR_IO;
        done += (size_t)n;
    }
    return TV_OK;
}

TvStatus read_all_exact(int fd, void *buf, size_t len, size_t *out_read)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, p + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (out_read) *out_read = done;
            return TV_ERR_IO;
        }
        if (n == 0) break; /* EOF */
        done += (size_t)n;
    }
    if (out_read) *out_read = done;
    return TV_OK;
}

TvStatus pread_all(int fd, void *buf, size_t len, uint64_t offset)
{
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        if (offset > (uint64_t)INT64_MAX - done) return TV_ERR_INVALID;
        ssize_t n = pread(fd, p + done, len - done, (off_t)(offset + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return TV_ERR_IO;
        }
        if (n == 0) return TV_ERR_CORRUPT; /* Unexpected EOF */
        done += (size_t)n;
    }
    return TV_OK;
}

TvStatus fsync_retry(int fd)
{
    while (fsync(fd) < 0) {
        if (errno == EINTR) continue;
        return TV_ERR_IO;
    }
    return TV_OK;
}

TvStatus fsync_dir(const char *dir_path)
{
    int dfd = open(dir_path, O_RDONLY | O_DIRECTORY);
    if (dfd < 0) return TV_ERR_IO;
    TvStatus st = fsync_retry(dfd);
    close(dfd);
    return st;
}

TvStatus file_size_fd(int fd, uint64_t *out_size)
{
    if (!out_size) return TV_ERR_INVALID;
    struct stat st;
    if (fstat(fd, &st) < 0) return TV_ERR_IO;
    if (st.st_size < 0) return TV_ERR_IO;
    *out_size = (uint64_t)st.st_size;
    return TV_OK;
}

TvStatus ensure_dir_exists(const char *path)
{
    if (!path || !*path) return TV_ERR_INVALID;
    struct stat st;
    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? TV_OK : TV_ERR_IO;
    }
    if (mkdir(path, 0755) < 0) {
        if (errno == EEXIST) {
            if (stat(path, &st) == 0 && S_ISDIR(st.st_mode)) return TV_OK;
        }
        return TV_ERR_IO;
    }
    return TV_OK;
}

