#include "dsa/sha256.h"
#include <openssl/evp.h>
#include <stdlib.h>

struct Sha256Ctx {
    EVP_MD_CTX *evp;
};

Sha256Ctx *sha256_ctx_new(void)
{
    Sha256Ctx *ctx = malloc(sizeof(Sha256Ctx));
    if (!ctx) return NULL;
    ctx->evp = EVP_MD_CTX_new();
    if (!ctx->evp) {
        free(ctx);
        return NULL;
    }
    return ctx;
}

void sha256_ctx_free(Sha256Ctx *ctx)
{
    if (!ctx) return;
    if (ctx->evp) EVP_MD_CTX_free(ctx->evp);
    free(ctx);
}

int sha256_stream_init(Sha256Ctx *ctx)
{
    if (!ctx || !ctx->evp) return -1;
    return EVP_DigestInit_ex(ctx->evp, EVP_sha256(), NULL) == 1 ? 0 : -1;
}

int sha256_stream_update(Sha256Ctx *ctx, const uint8_t *data, size_t len)
{
    if (!ctx || !ctx->evp) return -1;
    if (len == 0) return 0;
    if (!data) return -1;
    return EVP_DigestUpdate(ctx->evp, data, len) == 1 ? 0 : -1;
}

int sha256_stream_final(Sha256Ctx *ctx, uint8_t out[TV_SHA256_BYTES])
{
    if (!ctx || !ctx->evp || !out) return -1;
    unsigned int out_len = 0;
    int ok = EVP_DigestFinal_ex(ctx->evp, out, &out_len) == 1;
    return (ok && out_len == TV_SHA256_BYTES) ? 0 : -1;
}

int sha256_ctx_hash(Sha256Ctx *ctx, const uint8_t *data, size_t len, uint8_t out[TV_SHA256_BYTES])
{
    if (sha256_stream_init(ctx) != 0) return -1;
    if (sha256_stream_update(ctx, data, len) != 0) return -1;
    return sha256_stream_final(ctx, out);
}

int sha256_bytes(const uint8_t *data, size_t len, uint8_t out[TV_SHA256_BYTES])
{
    if (!out) return -1;
    if (len > 0 && !data) return -1;

    EVP_MD_CTX *evp = EVP_MD_CTX_new();
    if (!evp) return -1;

    unsigned int out_len = 0;
    int ok = EVP_DigestInit_ex(evp, EVP_sha256(), NULL) == 1;
    if (ok && len > 0) ok = EVP_DigestUpdate(evp, data, len) == 1;
    if (ok) ok = EVP_DigestFinal_ex(evp, out, &out_len) == 1;
    EVP_MD_CTX_free(evp);

    return (ok && out_len == TV_SHA256_BYTES) ? 0 : -1;
}

void sha256_to_hex(const uint8_t digest[TV_SHA256_BYTES], char out_hex[65])
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < TV_SHA256_BYTES; ++i) {
        out_hex[i * 2u] = hex[(digest[i] >> 4) & 0x0Fu];
        out_hex[i * 2u + 1u] = hex[digest[i] & 0x0Fu];
    }
    out_hex[64] = '\0';
}

