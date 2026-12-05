#include "os/input.h"
#include "dsa/vector.h"
#include "os/binary_io.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

TvStatus input_read_file(const char *path, size_t max_bytes, ByteBuf *out)
{
    if (!path || !out) return TV_ERR_INVALID;
    byte_buf_init(out);

    int fd = open(path, O_RDONLY);
    if (fd < 0) return TV_ERR_IO;

    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return TV_ERR_IO;
    }
    if (!S_ISREG(st.st_mode)) {
        close(fd);
        return TV_ERR_INVALID;
    }
    if (st.st_size > 0 && (uint64_t)st.st_size > (uint64_t)max_bytes) {
        close(fd);
        return TV_ERR_TOO_LARGE;
    }

    if (st.st_size > 0) {
        TvStatus vst = byte_buf_reserve(out, (size_t)st.st_size);
        if (vst != TV_OK) {
            close(fd);
            return vst;
        }
    }

    uint8_t buf[16384];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) continue;
            byte_buf_free(out);
            close(fd);
            return TV_ERR_IO;
        }
        if (n == 0) break;
        if ((size_t)n > max_bytes - out->len) {
            byte_buf_free(out);
            close(fd);
            return TV_ERR_TOO_LARGE;
        }
        TvStatus ast = byte_buf_append(out, buf, (size_t)n);
        if (ast != TV_OK) {
            byte_buf_free(out);
            close(fd);
            return ast;
        }
    }

    close(fd);
    return TV_OK;
}

TvStatus input_write_file(const char *path, const uint8_t *data, size_t len, bool overwrite)
{
    if (!path) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;

    int flags = O_WRONLY | O_CREAT | (overwrite ? O_TRUNC : O_EXCL);
    int fd = open(path, flags, 0644);
    if (fd < 0) {
        return (errno == EEXIST) ? TV_ERR_CONFLICT : TV_ERR_IO;
    }

    TvStatus st = write_all(fd, data, len);
    if (st == TV_OK) st = fsync_retry(fd);
    close(fd);
    return st;
}

