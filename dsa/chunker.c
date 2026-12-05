#include "dsa/chunker.h"
#include "dsa/vector.h"

static bool ascii_space(uint8_t c)
{
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' ||
           c == '\f' || c == '\v';
}

TvStatus chunk_initial(const uint8_t *data, size_t len, const TvConfig *cfg, SpanVec *out)
{
    if (!cfg || !out) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;
    if (cfg->min_preferred == 0 || cfg->target_chunk < cfg->min_preferred ||
        cfg->max_chunk < cfg->target_chunk) {
        return TV_ERR_INVALID;
    }

    size_t start = 0;
    while (start < len) {
        size_t remaining = len - start;
        size_t end;

        if (remaining <= cfg->max_chunk) {
            end = len;
        } else {
            size_t min_cut = start + cfg->min_preferred;
            size_t target = start + cfg->target_chunk;
            size_t max_cut = start + cfg->max_chunk;
            size_t chosen = 0;

            /* Prefer closest boundary at or before target, down to min_preferred. */
            for (size_t pos = target; pos >= min_cut; --pos) {
                if (ascii_space(data[pos - 1u])) {
                    chosen = pos;
                    break;
                }
            }

            /* Otherwise look forward through max_cut for first whitespace boundary. */
            if (chosen == 0) {
                for (size_t pos = target + 1u; pos <= max_cut; ++pos) {
                    if (ascii_space(data[pos - 1u])) {
                        chosen = pos;
                        break;
                    }
                }
            }

            end = (chosen != 0) ? chosen : max_cut;
        }

        Span s = {
            .start = (uint32_t)start,
            .length = (uint32_t)(end - start),
            .chunk_id = 0
        };
        TvStatus st = span_vec_push(out, s);
        if (st != TV_OK) return st;
        start = end;
    }

    return TV_OK;
}

TvStatus chunk_fixed(const uint8_t *data, size_t len, uint32_t block_size, SpanVec *out)
{
    if (!out || block_size == 0) return TV_ERR_INVALID;
    if (len > 0 && !data) return TV_ERR_INVALID;

    size_t start = 0;
    while (start < len) {
        size_t remaining = len - start;
        size_t take = (remaining < block_size) ? remaining : block_size;
        Span s = {
            .start = (uint32_t)start,
            .length = (uint32_t)take,
            .chunk_id = 0
        };
        TvStatus st = span_vec_push(out, s);
        if (st != TV_OK) return st;
        start += take;
    }

    return TV_OK;
}

