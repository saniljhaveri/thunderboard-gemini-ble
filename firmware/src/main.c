#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2s.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "adpcm.h"
#include "ble_voice_service.h"
#include "imu_gestures.h"

LOG_MODULE_REGISTER(tb_main, LOG_LEVEL_INF);

#define MIC_CTRL_AUTO_IMU        0U
#define MIC_CTRL_FORCE_STREAM_ON 1U
#define MIC_CTRL_FORCE_MUTE      2U

static volatile bool g_streaming_audio;
static volatile bool g_muted;
static volatile uint8_t g_mic_ctrl = MIC_CTRL_AUTO_IMU;
static uint16_t g_audio_seq;

#if DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
static const struct gpio_dt_spec led0 = GPIO_DT_SPEC_GET(DT_ALIAS(led0), gpios);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led1), okay)
static const struct gpio_dt_spec led1 = GPIO_DT_SPEC_GET(DT_ALIAS(led1), gpios);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
static const struct gpio_dt_spec btn0 = GPIO_DT_SPEC_GET(DT_ALIAS(sw0), gpios);
static struct gpio_callback btn0_cb_data;
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw1), okay)
static const struct gpio_dt_spec btn1 = GPIO_DT_SPEC_GET(DT_ALIAS(sw1), gpios);
static struct gpio_callback btn1_cb_data;
#endif

static void update_status_leds(uint8_t mode)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
    if (device_is_ready(led0.port)) {
        bool on = (mode == 1U || mode == 2U || mode == 3U || mode == 5U);
        gpio_pin_set_dt(&led0, on ? 1 : 0);
    }
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led1), okay)
    if (device_is_ready(led1.port)) {
        bool warn = (mode == 4U || mode == 6U);
        gpio_pin_set_dt(&led1, warn ? 1 : 0);
    }
#endif
}

static void on_phone_led_command(
    uint8_t mode, uint8_t r, uint8_t g, uint8_t b, uint8_t brightness, uint8_t mic_control)
{
    ARG_UNUSED(r);
    ARG_UNUSED(g);
    ARG_UNUSED(b);
    ARG_UNUSED(brightness);

    g_mic_ctrl = mic_control;
    if (mic_control == MIC_CTRL_FORCE_MUTE) {
        g_muted = true;
        g_streaming_audio = false;
    } else if (mic_control == MIC_CTRL_FORCE_STREAM_ON) {
        g_muted = false;
        g_streaming_audio = true;
    } else {
        g_muted = false;
    }
    update_status_leds(mode);
}

static void send_button_event(uint8_t gesture_code)
{
    uint8_t pkt[10];
    tb_imu_encode_packet(gesture_code, TB_POSTURE_IN_HAND, 0, 0, 1000, 3000, pkt);
    (void)tb_ble_notify_imu(pkt);
}

#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
static void on_btn0_pressed(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);
    g_streaming_audio = !g_streaming_audio;
    g_muted = false;
    update_status_leds(g_streaming_audio ? 1U : 0U);
    send_button_event(TB_GESTURE_BUTTON0_PRESS);
}
#endif

#if DT_NODE_HAS_STATUS(DT_ALIAS(sw1), okay)
static void on_btn1_pressed(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);
    send_button_event(TB_GESTURE_BUTTON1_PRESS);
}
#endif

static void init_gpio_ui(void)
{
#if DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
    if (device_is_ready(led0.port)) gpio_pin_configure_dt(&led0, GPIO_OUTPUT_INACTIVE);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led1), okay)
    if (device_is_ready(led1.port)) gpio_pin_configure_dt(&led1, GPIO_OUTPUT_INACTIVE);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
    if (device_is_ready(btn0.port)) {
        gpio_pin_configure_dt(&btn0, GPIO_INPUT);
        gpio_pin_interrupt_configure_dt(&btn0, GPIO_INT_EDGE_TO_ACTIVE);
        gpio_init_callback(&btn0_cb_data, on_btn0_pressed, BIT(btn0.pin));
        gpio_add_callback(btn0.port, &btn0_cb_data);
    }
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw1), okay)
    if (device_is_ready(btn1.port)) {
        gpio_pin_configure_dt(&btn1, GPIO_INPUT);
        gpio_pin_interrupt_configure_dt(&btn1, GPIO_INT_EDGE_TO_ACTIVE);
        gpio_init_callback(&btn1_cb_data, on_btn1_pressed, BIT(btn1.pin));
        gpio_add_callback(btn1.port, &btn1_cb_data);
    }
#endif
}

static void imu_thread_fn(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    struct tb_imu_detector detector;
    tb_imu_detector_init(&detector);

#if DT_HAS_COMPAT_STATUS_OKAY(invensense_icm20648)
    const struct device *imu_dev = DEVICE_DT_GET_ANY(invensense_icm20648);
#else
    const struct device *imu_dev = NULL;
#endif

    if (!imu_dev || !device_is_ready(imu_dev)) {
        LOG_WRN("ICM-20648 IMU not enabled in devicetree; buttons still active");
        return;
    }

    while (1) {
        struct sensor_value accel[3];
        if (sensor_sample_fetch(imu_dev) == 0 &&
            sensor_channel_get(imu_dev, SENSOR_CHAN_ACCEL_XYZ, accel) == 0) {
            int16_t ax_mg = (int16_t)((sensor_value_to_double(&accel[0]) / 9.80665) * 1000.0);
            int16_t ay_mg = (int16_t)((sensor_value_to_double(&accel[1]) / 9.80665) * 1000.0);
            int16_t az_mg = (int16_t)((sensor_value_to_double(&accel[2]) / 9.80665) * 1000.0);

            struct tb_imu_event evt;
            if (tb_imu_detector_update(&detector, ax_mg, ay_mg, az_mg, k_uptime_get(), &evt)) {
                if (g_mic_ctrl == MIC_CTRL_AUTO_IMU) {
                    if (evt.gesture == TB_GESTURE_RAISE_TO_TALK && !g_muted) {
                        g_streaming_audio = true;
                        update_status_leds(1U);
                    } else if (evt.gesture == TB_GESTURE_LOWER_IDLE) {
                        g_streaming_audio = false;
                        update_status_leds(2U);
                    } else if (evt.gesture == TB_GESTURE_FLIP_FACE_DOWN) {
                        g_muted = true;
                        g_streaming_audio = false;
                        update_status_leds(4U);
                    } else if (evt.gesture == TB_GESTURE_FLIP_FACE_UP) {
                        g_muted = false;
                        update_status_leds(0U);
                    }
                }
                uint8_t pkt[10];
                tb_imu_encode_packet(
                    evt.gesture, evt.posture, evt.ax_mg, evt.ay_mg, evt.az_mg, 3000U, pkt
                );
                (void)tb_ble_notify_imu(pkt);
            }
        }
        k_msleep(20);
    }
}

K_THREAD_DEFINE(imu_tid, 2048, imu_thread_fn, NULL, NULL, NULL, 7, 0, 0);

#define I2S_BLOCK_BYTES (TB_AUDIO_FRAME_SAMPLES * sizeof(int32_t))
K_MEM_SLAB_DEFINE_STATIC(i2s_rx_slab, I2S_BLOCK_BYTES, 4, 4);

int main(void)
{
    init_gpio_ui();
    int err = tb_ble_voice_init(on_phone_led_command);
    if (err) {
        LOG_ERR("BLE init failed: %d", err);
        return err;
    }

#if DT_NODE_HAS_STATUS(DT_ALIAS(i2s_rx), okay)
    const struct device *i2s_dev = DEVICE_DT_GET(DT_ALIAS(i2s_rx));
    if (device_is_ready(i2s_dev)) {
        struct i2s_config cfg = {
            .word_size = 32U,
            .channels = 1U,
            .format = I2S_FMT_DATA_FORMAT_I2S,
            .options = I2S_OPT_BIT_CLK_MASTER | I2S_OPT_FRAME_CLK_MASTER,
            .frame_clk_freq = TB_AUDIO_SAMPLE_RATE_HZ,
            .mem_slab = &i2s_rx_slab,
            .block_size = I2S_BLOCK_BYTES,
            .timeout = 200,
        };
        if (i2s_configure(i2s_dev, I2S_DIR_RX, &cfg) == 0) {
            i2s_trigger(i2s_dev, I2S_DIR_RX, I2S_TRIGGER_START);
        }
    }
#else
    const struct device *i2s_dev = NULL;
#endif

    static int16_t pcm16_frame[TB_AUDIO_FRAME_SAMPLES];
    static uint8_t adpcm_pkt[TB_AUDIO_PACKET_BYTES];

    while (1) {
        if (!tb_ble_audio_notify_enabled() || !g_streaming_audio || g_muted) {
            k_msleep(20);
            continue;
        }

        if (i2s_dev && device_is_ready(i2s_dev)) {
            void *mem_block = NULL;
            size_t size = 0;
            if (i2s_read(i2s_dev, &mem_block, &size) == 0 && mem_block) {
                const int32_t *raw32 = (const int32_t *)mem_block;
                size_t count = size / sizeof(int32_t);
                if (count > TB_AUDIO_FRAME_SAMPLES) count = TB_AUDIO_FRAME_SAMPLES;
                for (size_t i = 0; i < count; i++) {
                    pcm16_frame[i] = (int16_t)(raw32[i] >> 14);
                }
                k_mem_slab_free(&i2s_rx_slab, mem_block);

                size_t encoded = tb_adpcm_encode_packet(
                    g_audio_seq++,
                    TB_AUDIO_FLAG_VOICE_ACTIVE,
                    pcm16_frame,
                    count,
                    adpcm_pkt,
                    sizeof(adpcm_pkt)
                );
                if (encoded > 0) {
                    (void)tb_ble_notify_audio(adpcm_pkt, encoded);
                }
            }
        } else {
            k_msleep(20);
        }
    }
    return 0;
}
