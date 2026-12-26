#ifndef THUNDERBOARD_BLE_VOICE_SERVICE_H_
#define THUNDERBOARD_BLE_VOICE_SERVICE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef void (*tb_led_cmd_cb_t)(
    uint8_t mode,
    uint8_t r,
    uint8_t g,
    uint8_t b,
    uint8_t brightness,
    uint8_t mic_control
);

int tb_ble_voice_init(tb_led_cmd_cb_t led_cb);
bool tb_ble_is_connected(void);
bool tb_ble_audio_notify_enabled(void);
bool tb_ble_imu_notify_enabled(void);
/* Max PCM samples that fit in one audio notification for the current ATT MTU (<=320). */
size_t tb_ble_audio_max_samples(void);
int tb_ble_notify_audio(const uint8_t *data, size_t len);
int tb_ble_notify_imu(const uint8_t data[10]);

#endif /* THUNDERBOARD_BLE_VOICE_SERVICE_H_ */
