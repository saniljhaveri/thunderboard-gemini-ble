#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "adpcm.h"
#include "imu_gestures.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const int8_t dec_index_table[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int32_t dec_step_table[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31,
    34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143,
    157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658,
    724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024,
    3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static size_t decode_adpcm_packet(const uint8_t *pkt, size_t len, int16_t *out, size_t max_out)
{
    assert(len >= TB_AUDIO_HEADER_BYTES);
    int32_t predictor = (int16_t)((uint16_t)pkt[2] | ((uint16_t)pkt[3] << 8));
    int32_t index = clamp_i32(pkt[4], 0, 88);
    size_t count = 0;

    for (size_t i = TB_AUDIO_HEADER_BYTES; i < len; i++) {
        uint8_t b = pkt[i];
        for (int shift = 0; shift <= 4; shift += 4) {
            uint8_t nibble = (uint8_t)((b >> shift) & 0x0FU);
            int32_t step = dec_step_table[index];
            int32_t diff = step >> 3;
            if (nibble & 1U) diff += step >> 2;
            if (nibble & 2U) diff += step >> 1;
            if (nibble & 4U) diff += step;
            predictor = (nibble & 8U) ? (predictor - diff) : (predictor + diff);
            predictor = clamp_i32(predictor, -32768, 32767);
            index = clamp_i32(index + dec_index_table[nibble], 0, 88);
            assert(count < max_out);
            out[count++] = (int16_t)predictor;
        }
    }
    return count;
}

static void test_i2s_scaling(void)
{
    assert(tb_i2s_word_to_pcm16(0) == 0);
    assert(tb_i2s_word_to_pcm16(INT32_MAX) == 32767);
    assert(tb_i2s_word_to_pcm16(INT32_MIN) == -32768);
    assert(tb_i2s_word_to_pcm16(1000 * 65536) == 1000);
    assert(tb_i2s_word_to_pcm16(-1000 * 65536) == -1000);
}

static void test_adpcm_persistent_snr(const char *dump_path)
{
    struct tb_adpcm_state st;
    tb_adpcm_reset(&st);

    int16_t in[TB_AUDIO_FRAME_SAMPLES];
    int16_t out[TB_AUDIO_FRAME_SAMPLES];
    uint8_t pkt[TB_AUDIO_PACKET_BYTES];

    for (uint16_t p = 0; p < 5; p++) {
        for (size_t i = 0; i < TB_AUDIO_FRAME_SAMPLES; i++) {
            size_t n = (size_t)p * TB_AUDIO_FRAME_SAMPLES + i;
            in[i] = (int16_t)lround(sin(2.0 * M_PI * 440.0 * (double)n / 16000.0) * 12000.0);
        }
        size_t len = tb_adpcm_encode_packet(
            &st, p, TB_AUDIO_FLAG_VOICE_ACTIVE, in, TB_AUDIO_FRAME_SAMPLES, pkt, sizeof(pkt)
        );
        assert(len == TB_AUDIO_PACKET_BYTES);

        if (dump_path && p == 1) {
            FILE *fp = fopen(dump_path, "wb");
            assert(fp != NULL);
            assert(fwrite(pkt, 1, len, fp) == len);
            fclose(fp);
        }

        size_t decoded_n = decode_adpcm_packet(pkt, len, out, TB_AUDIO_FRAME_SAMPLES);
        assert(decoded_n == TB_AUDIO_FRAME_SAMPLES);

        double sig = 0.0, err = 0.0;
        for (size_t i = 0; i < TB_AUDIO_FRAME_SAMPLES; i++) {
            double s = (double)in[i];
            double d = (double)out[i];
            sig += s * s;
            err += (s - d) * (s - d);
        }
        double snr_db = 10.0 * log10(sig / (err > 1.0 ? err : 1.0));
        double min_snr = (p == 0) ? 15.0 : 25.0;
        assert(snr_db > min_snr);
    }

    /* Header-only EOU packet */
    size_t eou_len = tb_adpcm_encode_packet(
        &st, 99, TB_AUDIO_FLAG_END_OF_UTTERANCE, NULL, 0, pkt, sizeof(pkt)
    );
    assert(eou_len == TB_AUDIO_HEADER_BYTES);
    assert(pkt[5] == TB_AUDIO_FLAG_END_OF_UTTERANCE);
}

static void test_steep_tilt_no_false_double_tap(void)
{
    struct tb_imu_detector det;
    tb_imu_detector_init(&det);
    struct tb_imu_event evt;

    /* Start flat on desk, then smoothly tilt to steep angle (~72 deg: ax=950, az=300). */
    for (int64_t t = 0; t < 1500; t += 10) {
        int16_t ax = (t < 300) ? (int16_t)((t * 950) / 300) : 950;
        int16_t az = (t < 300) ? (int16_t)(1000 - (t * 700) / 300) : 300;
        if (tb_imu_detector_update(&det, ax, 0, az, t, &evt)) {
            assert(evt.gesture != TB_GESTURE_DOUBLE_TAP);
            assert(evt.gesture != TB_GESTURE_SHAKE);
        }
    }
}

static void test_double_tap_detected(void)
{
    struct tb_imu_detector det;
    tb_imu_detector_init(&det);
    struct tb_imu_event evt;
    bool got_double_tap = false;

    for (int64_t t = 0; t <= 1000; t += 10) {
        int16_t az = 1000;
        /* Two sharp 10 ms taps at t=200 ms and t=450 ms (dt = 250 ms) */
        if (t == 200 || t == 450) {
            az = 1900;
        }
        if (tb_imu_detector_update(&det, 0, 0, az, t, &evt)) {
            if (evt.gesture == TB_GESTURE_DOUBLE_TAP) {
                got_double_tap = true;
            }
        }
    }
    assert(got_double_tap);
}

static void test_flip_face_down_and_up(void)
{
    struct tb_imu_detector det;
    tb_imu_detector_init(&det);
    struct tb_imu_event evt;
    bool got_down = false, got_up = false;

    assert(!tb_imu_detector_update(&det, 0, 0, 1000, 0, &evt));
    if (tb_imu_detector_update(&det, 0, 0, -980, 1000, &evt)) {
        got_down = (evt.gesture == TB_GESTURE_FLIP_FACE_DOWN);
    }
    if (tb_imu_detector_update(&det, 0, 0, 980, 2000, &evt)) {
        got_up = (evt.gesture == TB_GESTURE_FLIP_FACE_UP);
    }
    assert(got_down);
    assert(got_up);
}

static void test_shake_edge_counted(void)
{
    struct tb_imu_detector det;
    tb_imu_detector_init(&det);
    struct tb_imu_event evt;

    /* 1. Sustained high-g without returning below SHAKE_LOW_MG must NOT fire shake. */
    for (int64_t t = 0; t < 500; t += 10) {
        if (tb_imu_detector_update(&det, 2100, 0, 0, t, &evt)) {
            assert(evt.gesture != TB_GESTURE_SHAKE);
        }
    }

    /* 2. Four distinct swings (high -> low -> high ...) within 1 second MUST fire shake. */
    tb_imu_detector_init(&det);
    bool got_shake = false;
    for (int64_t t = 1000; t <= 1800; t += 10) {
        /* 40 ms high, 60 ms low => 100 ms per swing */
        int16_t ax = ((t % 100) < 40) ? 2300 : 200;
        if (tb_imu_detector_update(&det, ax, 0, 900, t, &evt)) {
            if (evt.gesture == TB_GESTURE_SHAKE) {
                got_shake = true;
            }
        }
    }
    assert(got_shake);
}

int main(int argc, char **argv)
{
    const char *dump_path = NULL;
    if (argc == 3 && strcmp(argv[1], "--dump") == 0) {
        dump_path = argv[2];
    }

    test_i2s_scaling();
    test_adpcm_persistent_snr(dump_path);
    test_steep_tilt_no_false_double_tap();
    test_double_tap_detected();
    test_flip_face_down_and_up();
    test_shake_edge_counted();

    printf("All host C firmware tests passed!\n");
    return 0;
}
