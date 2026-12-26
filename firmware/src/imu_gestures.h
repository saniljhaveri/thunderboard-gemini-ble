#ifndef THUNDERBOARD_IMU_GESTURES_H_
#define THUNDERBOARD_IMU_GESTURES_H_

#include <stdbool.h>
#include <stdint.h>

#define TB_GESTURE_NONE               0U
#define TB_GESTURE_RAISE_TO_TALK      1U
#define TB_GESTURE_LOWER_IDLE         2U
#define TB_GESTURE_FLIP_FACE_DOWN     3U
#define TB_GESTURE_FLIP_FACE_UP       4U
#define TB_GESTURE_DOUBLE_TAP         5U
#define TB_GESTURE_SHAKE              6U
#define TB_GESTURE_BUTTON0_PRESS      7U
#define TB_GESTURE_BUTTON1_PRESS      8U
#define TB_GESTURE_ORIENTATION_SAMPLE 9U

#define TB_POSTURE_UNKNOWN   0U
#define TB_POSTURE_ON_DESK   1U
#define TB_POSTURE_IN_HAND   2U
#define TB_POSTURE_FACE_DOWN 3U
#define TB_POSTURE_MOVING    4U

/* Recommended accelerometer sample rate for the detector (taps are ~10-30 ms spikes). */
#define TB_IMU_SAMPLE_PERIOD_MS 10

struct tb_imu_detector {
    bool is_face_down;
    bool is_raised;
    uint8_t last_posture;
    int64_t last_gesture_ms;

    /* jerk-based tap detection */
    bool has_prev;
    int16_t prev_ax;
    int16_t prev_ay;
    int16_t prev_az;
    int64_t last_tap_ms;     /* first tap of a candidate double-tap, 0 = none */
    int64_t tap_refractory_until_ms;

    /* shake detection: count rising edges into a high-g region */
    bool shake_high;
    uint8_t shake_peaks;
    int64_t shake_window_start_ms;
    int64_t last_shake_ms;
    int64_t last_posture_ms;
};

struct tb_imu_event {
    uint8_t gesture;
    uint8_t posture;
    int16_t ax_mg;
    int16_t ay_mg;
    int16_t az_mg;
};

void tb_imu_detector_init(struct tb_imu_detector *det);

bool tb_imu_detector_update(
    struct tb_imu_detector *det,
    int16_t ax_mg,
    int16_t ay_mg,
    int16_t az_mg,
    int64_t now_ms,
    struct tb_imu_event *out_evt
);

void tb_imu_encode_packet(
    uint8_t gesture,
    uint8_t posture,
    int16_t ax_mg,
    int16_t ay_mg,
    int16_t az_mg,
    uint16_t battery_mv,
    uint8_t out_packet[10]
);

#endif /* THUNDERBOARD_IMU_GESTURES_H_ */
