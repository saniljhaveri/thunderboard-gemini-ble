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

size_t tb_adpcm_encode_packet(
    uint16_t seq,
    uint8_t flags,
    const int16_t *samples,
    size_t num_samples,
    uint8_t *out_buf,
    size_t out_buf_len
);

#endif /* THUNDERBOARD_ADPCM_H_ */
