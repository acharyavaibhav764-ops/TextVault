#ifndef TEXTVAULT_SHA256_H
#define TEXTVAULT_SHA256_H

#include "types.h"
#include <stddef.h>
#include <stdint.h>

typedef struct Sha256Ctx Sha256Ctx;

/* One-shot SHA-256 over a contiguous byte buffer. Returns 0 on success, -1 on error. */
int sha256_bytes(const uint8_t *data, size_t len, uint8_t out[TV_SHA256_BYTES]);

/* Reusable context for worker batches or streaming verification. */
Sha256Ctx *sha256_ctx_new(void);
void sha256_ctx_free(Sha256Ctx *ctx);
int sha256_ctx_hash(Sha256Ctx *ctx, const uint8_t *data, size_t len, uint8_t out[TV_SHA256_BYTES]);

int sha256_stream_init(Sha256Ctx *ctx);
int sha256_stream_update(Sha256Ctx *ctx, const uint8_t *data, size_t len);
int sha256_stream_final(Sha256Ctx *ctx, uint8_t out[TV_SHA256_BYTES]);

void sha256_to_hex(const uint8_t digest[TV_SHA256_BYTES], char out_hex[65]);

#endif /* TEXTVAULT_SHA256_H */

