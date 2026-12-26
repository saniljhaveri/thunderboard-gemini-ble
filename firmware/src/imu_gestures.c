#include "imu_gestures.h"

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
    det->is_face_down = false;
    det->is_raised = false;
    det->last_posture = TB_POSTURE_UNKNOWN;
    det->last_tap_ms = 0;
    det->last_gesture_ms = 0;
    det->shake_peaks = 0;
    det->shake_window_start_ms = 0;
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

    if (!det->is_face_down && az_mg < -750) {
        det->is_face_down = true;
        det->is_raised = false;
        gesture = TB_GESTURE_FLIP_FACE_DOWN;
    } else if (det->is_face_down && az_mg > 700) {
        det->is_face_down = false;
        gesture = TB_GESTURE_FLIP_FACE_UP;
    }

    if (gesture == TB_GESTURE_NONE && mag_sq > 2200 * 2200) {
        if (now_ms - det->shake_window_start_ms > 500) {
            det->shake_window_start_ms = now_ms;
            det->shake_peaks = 1;
        } else {
            det->shake_peaks++;
            if (det->shake_peaks >= 3 && (now_ms - det->last_gesture_ms) > 600) {
                det->shake_peaks = 0;
                gesture = TB_GESTURE_SHAKE;
            }
        }
    }

    if (gesture == TB_GESTURE_NONE && !det->is_face_down &&
        abs_i32(az_mg - 1000) > 650 && mag_sq < 2200 * 2200) {
        int64_t dt = now_ms - det->last_tap_ms;
        if (dt >= 120 && dt <= 450) {
            det->last_tap_ms = 0;
            gesture = TB_GESTURE_DOUBLE_TAP;
        } else if (dt > 450) {
            det->last_tap_ms = now_ms;
        }
    }

    if (gesture == TB_GESTURE_NONE && !det->is_face_down && (now_ms - det->last_gesture_ms) > 400) {
        if (!det->is_raised && abs_i32(ay_mg) > 550 && az_mg > 150) {
            det->is_raised = true;
            gesture = TB_GESTURE_RAISE_TO_TALK;
        } else if (det->is_raised && posture == TB_POSTURE_ON_DESK) {
            det->is_raised = false;
            gesture = TB_GESTURE_LOWER_IDLE;
        }
    }

    if (gesture == TB_GESTURE_NONE && posture != det->last_posture &&
        (now_ms - det->last_gesture_ms) > 800) {
        det->last_posture = posture;
        gesture = TB_GESTURE_ORIENTATION_SAMPLE;
    }

    if (gesture != TB_GESTURE_NONE) {
        det->last_gesture_ms = now_ms;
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
