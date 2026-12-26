#ifndef THUNDERBOARD_ADPCM_H_
#define THUNDERBOARD_ADPCM_H_

#include <stddef.h>
#include <stdint.h>

#define TB_AUDIO_SAMPLE_RATE_HZ 16000
#define TB_AUDIO_FRAME_SAMPLES  320 /* 20 ms @ 16 kHz */
#define TB_AUDIO_HEADER_BYTES   6
#define TB_AUDIO_PACKET_BYTES   (TB_AUDIO_HEADER_BYTES + (TB_AUDIO_FRAME_SAMPLES / 2))

#define TB_AUDIO_FLAG_END_OF_UTTERANCE (1U << 0)
#define TB_AUDIO_FLAG_VOICE_ACTIVE     (1U << 1)

/*
 * Encoder state carried across packets. Each packet header snapshots the
 * state *before* its first nibble, so every packet is still independently
 * decodable (a dropped BLE packet does not corrupt the following ones), while
 * the step index no longer restarts at 0 every 20 ms (which caused audible
 * distortion at each packet boundary).
 */
struct tb_adpcm_state {
    int32_t predictor;
    int32_t index;
};

void tb_adpcm_reset(struct tb_adpcm_state *st);

/* Converts one 32-bit left-justified I2S word (ICS-43434: 24-bit data) to int16. */
int16_t tb_i2s_word_to_pcm16(int32_t raw);

size_t tb_adpcm_encode_packet(
    struct tb_adpcm_state *st,
    uint16_t seq,
    uint8_t flags,
    const int16_t *samples,
    size_t num_samples,
    uint8_t *out_buf,
    size_t out_buf_len
);

#endif /* THUNDERBOARD_ADPCM_H_ */
