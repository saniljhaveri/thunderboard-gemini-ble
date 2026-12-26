#include "imu_gestures.h"

#include <string.h>

/* Thresholds (milli-g). Tuned for a ~100 Hz accelerometer stream. */
#define TAP_JERK_MG          650  /* L1 change between consecutive samples */
#define TAP_MAX_MAG_MG       2600 /* anything stronger is treated as shake/impact */
#define TAP_REFRACTORY_MS    90   /* ignore ringing right after a tap */
#define DOUBLE_TAP_MIN_MS    120
#define DOUBLE_TAP_MAX_MS    500
#define SHAKE_HIGH_MG        1800 /* enter high-g region */
#define SHAKE_LOW_MG         1300 /* leave high-g region (hysteresis) */
#define SHAKE_WINDOW_MS      1000
#define SHAKE_MIN_PEAKS      4

static int32_t abs_i32(int32_t v)
{
    return (v < 0) ? -v : v;
}

static uint8_t classify_posture(int16_t ax, int16_t ay, int16_t az)
{
    int32_t mag_sq = (int32_t)ax * ax + (int32_t)ay * ay + (int32_t)az * az;
    if (mag_sq > 1450 * 1450 || mag_sq < 650 * 650) {
        return TB_POSTURE_MOVING;
    }
    if (az < -750) {
        return TB_POSTURE_FACE_DOWN;
    }
    if (az > 850 && abs_i32(ax) < 250 && abs_i32(ay) < 250) {
        return TB_POSTURE_ON_DESK;
    }
    return TB_POSTURE_IN_HAND;
}

void tb_imu_detector_init(struct tb_imu_detector *det)
{
    memset(det, 0, sizeof(*det));
    det->last_posture = TB_POSTURE_UNKNOWN;
}

static bool detect_shake(struct tb_imu_detector *det, int32_t mag_sq, int64_t now_ms)
{
    if (!det->shake_high && mag_sq > (int32_t)SHAKE_HIGH_MG * SHAKE_HIGH_MG) {
        det->shake_high = true;
        if (det->shake_peaks == 0 || now_ms - det->shake_window_start_ms > SHAKE_WINDOW_MS) {
            det->shake_window_start_ms = now_ms;
            det->shake_peaks = 1;
        } else {
            det->shake_peaks++;
        }
        if (det->shake_peaks >= SHAKE_MIN_PEAKS) {
            det->shake_peaks = 0;
            return true;
        }
    } else if (det->shake_high && mag_sq < (int32_t)SHAKE_LOW_MG * SHAKE_LOW_MG) {
        det->shake_high = false;
    }
    return false;
}

static bool shake_in_progress(const struct tb_imu_detector *det, int64_t now_ms)
{
    return det->shake_peaks >= 3 && (now_ms - det->shake_window_start_ms) <= SHAKE_WINDOW_MS;
}

static bool detect_double_tap(
    struct tb_imu_detector *det, int16_t ax, int16_t ay, int16_t az, int32_t mag_sq, int64_t now_ms)
{
    if (!det->has_prev) {
        return false;
    }
    int32_t jerk = abs_i32(ax - det->prev_ax) + abs_i32(ay - det->prev_ay) + abs_i32(az - det->prev_az);
    if (jerk < TAP_JERK_MG || mag_sq > (int32_t)TAP_MAX_MAG_MG * TAP_MAX_MAG_MG ||
        now_ms < det->tap_refractory_until_ms || shake_in_progress(det, now_ms)) {
        return false;
    }
    det->tap_refractory_until_ms = now_ms + TAP_REFRACTORY_MS;

    int64_t dt = now_ms - det->last_tap_ms;
    if (det->last_tap_ms != 0 && dt >= DOUBLE_TAP_MIN_MS && dt <= DOUBLE_TAP_MAX_MS) {
        det->last_tap_ms = 0;
        return true;
    }
    det->last_tap_ms = now_ms;
    return false;
}

bool tb_imu_detector_update(
    struct tb_imu_detector *det,
    int16_t ax_mg,
    int16_t ay_mg,
    int16_t az_mg,
    int64_t now_ms,
    struct tb_imu_event *out_evt)
{
    uint8_t posture = classify_posture(ax_mg, ay_mg, az_mg);
    int32_t mag_sq = (int32_t)ax_mg * ax_mg + (int32_t)ay_mg * ay_mg + (int32_t)az_mg * az_mg;
    uint8_t gesture = TB_GESTURE_NONE;

    /* Always run the edge/jerk trackers so their state stays consistent. */
    bool shake = detect_shake(det, mag_sq, now_ms);
    bool double_tap = detect_double_tap(det, ax_mg, ay_mg, az_mg, mag_sq, now_ms);
    det->prev_ax = ax_mg;
    det->prev_ay = ay_mg;
    det->prev_az = az_mg;
    det->has_prev = true;

    /* Orientation-based gestures only use slowly-varying (non-moving) samples. */
    bool steady = (posture != TB_POSTURE_MOVING);

    if (steady && !det->is_face_down && az_mg < -750) {
        det->is_face_down = true;
        det->is_raised = false;
        gesture = TB_GESTURE_FLIP_FACE_DOWN;
    } else if (steady && det->is_face_down && az_mg > 700) {
        det->is_face_down = false;
        gesture = TB_GESTURE_FLIP_FACE_UP;
    } else if (shake && (det->last_shake_ms == 0 || (now_ms - det->last_shake_ms) > 600)) {
        det->last_shake_ms = now_ms;
        gesture = TB_GESTURE_SHAKE;
    } else if (double_tap && !det->is_face_down) {
        gesture = TB_GESTURE_DOUBLE_TAP;
    }

    if (gesture == TB_GESTURE_NONE && steady && !det->is_face_down &&
        (now_ms - det->last_gesture_ms) > 400) {
        if (!det->is_raised && abs_i32(ay_mg) > 550 && az_mg > 150) {
            det->is_raised = true;
            gesture = TB_GESTURE_RAISE_TO_TALK;
        } else if (det->is_raised && posture == TB_POSTURE_ON_DESK) {
            det->is_raised = false;
            gesture = TB_GESTURE_LOWER_IDLE;
        }
    }

    if (gesture == TB_GESTURE_NONE && posture != det->last_posture &&
        (now_ms - det->last_posture_ms) > 800) {
        det->last_posture_ms = now_ms;
        gesture = TB_GESTURE_ORIENTATION_SAMPLE;
    }

    if (gesture != TB_GESTURE_NONE) {
        if (gesture != TB_GESTURE_ORIENTATION_SAMPLE) {
            det->last_gesture_ms = now_ms;
        }
        det->last_posture = posture;
        out_evt->gesture = gesture;
        out_evt->posture = posture;
        out_evt->ax_mg = ax_mg;
        out_evt->ay_mg = ay_mg;
        out_evt->az_mg = az_mg;
        return true;
    }

    return false;
}

void tb_imu_encode_packet(
    uint8_t gesture,
    uint8_t posture,
    int16_t ax_mg,
    int16_t ay_mg,
    int16_t az_mg,
    uint16_t battery_mv,
    uint8_t out_packet[10])
{
    out_packet[0] = gesture;
    out_packet[1] = posture;
    out_packet[2] = (uint8_t)((uint16_t)ax_mg & 0xFFU);
    out_packet[3] = (uint8_t)(((uint16_t)ax_mg >> 8) & 0xFFU);
    out_packet[4] = (uint8_t)((uint16_t)ay_mg & 0xFFU);
    out_packet[5] = (uint8_t)(((uint16_t)ay_mg >> 8) & 0xFFU);
    out_packet[6] = (uint8_t)((uint16_t)az_mg & 0xFFU);
    out_packet[7] = (uint8_t)(((uint16_t)az_mg >> 8) & 0xFFU);
    out_packet[8] = (uint8_t)(battery_mv & 0xFFU);
    out_packet[9] = (uint8_t)((battery_mv >> 8) & 0xFFU);
}
