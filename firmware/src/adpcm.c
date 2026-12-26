#include "adpcm.h"

static const int8_t ima_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int32_t ima_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static inline int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint8_t encode_nibble(int16_t sample, int32_t *predictor, int32_t *index)
{
    int32_t step = ima_step_table[*index];
    int32_t diff = (int32_t)sample - *predictor;
    uint8_t nibble = 0;

    if (diff < 0) {
        nibble = 8;
        diff = -diff;
    }

    int32_t vpdiff = step >> 3;
    if (diff >= step) {
        nibble |= 4;
        diff -= step;
        vpdiff += step;
    }
    if (diff >= (step >> 1)) {
        nibble |= 2;
        diff -= (step >> 1);
        vpdiff += (step >> 1);
    }
    if (diff >= (step >> 2)) {
        nibble |= 1;
        vpdiff += (step >> 2);
    }

    if (nibble & 8) {
        *predictor -= vpdiff;
    } else {
        *predictor += vpdiff;
    }
    *predictor = clamp_i32(*predictor, -32768, 32767);
    *index = clamp_i32(*index + ima_index_table[nibble], 0, 88);
    return nibble;
}

void tb_adpcm_reset(struct tb_adpcm_state *st)
{
    st->predictor = 0;
    st->index = 0;
}

int16_t tb_i2s_word_to_pcm16(int32_t raw)
{
    /* Arithmetic shift keeps the top 16 bits of the 24-bit sample; saturate for safety. */
    int32_t v = raw / 65536;
    return (int16_t)clamp_i32(v, -32768, 32767);
}

size_t tb_adpcm_encode_packet(
    struct tb_adpcm_state *st,
    uint16_t seq,
    uint8_t flags,
    const int16_t *samples,
    size_t num_samples,
    uint8_t *out_buf,
    size_t out_buf_len)
{
    size_t needed = TB_AUDIO_HEADER_BYTES + ((num_samples + 1U) / 2U);
    if (!st || !out_buf || out_buf_len < needed || (num_samples > 0 && !samples)) {
        return 0;
    }

    int32_t predictor = clamp_i32(st->predictor, -32768, 32767);
    int32_t index = clamp_i32(st->index, 0, 88);

    out_buf[0] = (uint8_t)(seq & 0xFFU);
    out_buf[1] = (uint8_t)((seq >> 8) & 0xFFU);
    out_buf[2] = (uint8_t)((uint16_t)predictor & 0xFFU);
    out_buf[3] = (uint8_t)(((uint16_t)predictor >> 8) & 0xFFU);
    out_buf[4] = (uint8_t)index;
    out_buf[5] = flags;

    size_t pos = TB_AUDIO_HEADER_BYTES;
    for (size_t i = 0; i < num_samples; i += 2) {
        uint8_t lo = encode_nibble(samples[i], &predictor, &index);
        uint8_t hi = (i + 1U < num_samples) ? encode_nibble(samples[i + 1U], &predictor, &index) : 0;
        out_buf[pos++] = (uint8_t)(lo | (hi << 4));
    }

    st->predictor = predictor;
    st->index = index;
    return pos;
}
