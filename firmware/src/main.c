#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2s.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "adpcm.h"
#include "ble_voice_service.h"
#include "imu_gestures.h"

LOG_MODULE_REGISTER(tb_main, LOG_LEVEL_INF);

/*
 * mic_control byte of the LED characteristic (see protocol/thunderboard-ble-protocol.json):
 *   0 = keep current mic state (LED-only update)
 *   1 = start streaming (also unmutes)
 *   2 = mute (stops streaming; gestures cannot re-open the mic until unmuted)
 *   3 = stop streaming (and unmute)
 * Local gestures/buttons are ALWAYS handled; the phone simply observes them.
 */
#define MIC_CTRL_NO_CHANGE  0U
#define MIC_CTRL_STREAM_ON  1U
#define MIC_CTRL_MUTE       2U
#define MIC_CTRL_STREAM_OFF 3U

/* Battery measurement is not implemented yet (needs an ADC/IADC channel on the
 * VDD divider). 0 means "unknown" on the wire. */
#define TB_BATTERY_MV_UNKNOWN 0U

static atomic_t g_streaming_audio;
static atomic_t g_muted;

#define ZEPHYR_USER DT_PATH(zephyr_user)

#if DT_NODE_HAS_PROP(ZEPHYR_USER, mic_en_gpios)
static const struct gpio_dt_spec mic_en = GPIO_DT_SPEC_GET(ZEPHYR_USER, mic_en_gpios);
#endif
#if DT_NODE_HAS_PROP(ZEPHYR_USER, imu_en_gpios)
static const struct gpio_dt_spec imu_en = GPIO_DT_SPEC_GET(ZEPHYR_USER, imu_en_gpios);
#endif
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

static void set_mic_state(bool streaming, bool muted)
{
    atomic_set(&g_muted, muted ? 1 : 0);
    atomic_set(&g_streaming_audio, (streaming && !muted) ? 1 : 0);
}

static bool is_streaming(void) { return atomic_get(&g_streaming_audio) != 0; }
static bool is_muted(void) { return atomic_get(&g_muted) != 0; }

/* Runs in the BT RX thread (not an ISR). */
static void on_phone_led_command(
    uint8_t mode, uint8_t r, uint8_t g, uint8_t b, uint8_t brightness, uint8_t mic_control)
{
    ARG_UNUSED(r);
    ARG_UNUSED(g);
    ARG_UNUSED(b);
    ARG_UNUSED(brightness);

    switch (mic_control) {
    case MIC_CTRL_STREAM_ON:  set_mic_state(true, false); break;
    case MIC_CTRL_MUTE:       set_mic_state(false, true); break;
    case MIC_CTRL_STREAM_OFF: set_mic_state(false, false); break;
    default: break; /* MIC_CTRL_NO_CHANGE / unknown: LED only */
    }
    update_status_leds(mode);
}

static void send_imu_packet(uint8_t gesture, uint8_t posture, int16_t ax, int16_t ay, int16_t az)
{
    uint8_t pkt[10];
    tb_imu_encode_packet(gesture, posture, ax, ay, az, TB_BATTERY_MV_UNKNOWN, pkt);
    (void)tb_ble_notify_imu(pkt);
}

/* ---- Buttons: ISR only schedules debounced work; GATT calls happen in thread context. ---- */
#define BUTTON_DEBOUNCE_MS 30

#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
static void btn0_work_fn(struct k_work *work)
{
    ARG_UNUSED(work);
    if (gpio_pin_get_dt(&btn0) != 1) {
        return; /* bounce / released */
    }
    bool start = !is_streaming();
    set_mic_state(start, false); /* BTN0 = push-to-toggle talk, always unmutes */
    update_status_leds(start ? 1U : 0U);
    send_imu_packet(TB_GESTURE_BUTTON0_PRESS, TB_POSTURE_IN_HAND, 0, 0, 0);
}
static K_WORK_DELAYABLE_DEFINE(btn0_work, btn0_work_fn);

static void on_btn0_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);
    k_work_reschedule(&btn0_work, K_MSEC(BUTTON_DEBOUNCE_MS));
}
#endif

#if DT_NODE_HAS_STATUS(DT_ALIAS(sw1), okay)
static void btn1_work_fn(struct k_work *work)
{
    ARG_UNUSED(work);
    if (gpio_pin_get_dt(&btn1) != 1) {
        return;
    }
    send_imu_packet(TB_GESTURE_BUTTON1_PRESS, TB_POSTURE_IN_HAND, 0, 0, 0);
}
static K_WORK_DELAYABLE_DEFINE(btn1_work, btn1_work_fn);

static void on_btn1_isr(const struct device *dev, struct gpio_callback *cb, uint32_t pins)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(cb);
    ARG_UNUSED(pins);
    k_work_reschedule(&btn1_work, K_MSEC(BUTTON_DEBOUNCE_MS));
}
#endif

static void init_gpio_ui(void)
{
#if DT_NODE_HAS_PROP(ZEPHYR_USER, mic_en_gpios)
    if (gpio_is_ready_dt(&mic_en)) gpio_pin_configure_dt(&mic_en, GPIO_OUTPUT_ACTIVE);
#endif
#if DT_NODE_HAS_PROP(ZEPHYR_USER, imu_en_gpios)
    if (gpio_is_ready_dt(&imu_en)) gpio_pin_configure_dt(&imu_en, GPIO_OUTPUT_ACTIVE);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led0), okay)
    if (gpio_is_ready_dt(&led0)) gpio_pin_configure_dt(&led0, GPIO_OUTPUT_INACTIVE);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(led1), okay)
    if (gpio_is_ready_dt(&led1)) gpio_pin_configure_dt(&led1, GPIO_OUTPUT_INACTIVE);
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw0), okay)
    if (gpio_is_ready_dt(&btn0)) {
        gpio_pin_configure_dt(&btn0, GPIO_INPUT);
        gpio_pin_interrupt_configure_dt(&btn0, GPIO_INT_EDGE_TO_ACTIVE);
        gpio_init_callback(&btn0_cb_data, on_btn0_isr, BIT(btn0.pin));
        gpio_add_callback(btn0.port, &btn0_cb_data);
    }
#endif
#if DT_NODE_HAS_STATUS(DT_ALIAS(sw1), okay)
    if (gpio_is_ready_dt(&btn1)) {
        gpio_pin_configure_dt(&btn1, GPIO_INPUT);
        gpio_pin_interrupt_configure_dt(&btn1, GPIO_INT_EDGE_TO_ACTIVE);
        gpio_init_callback(&btn1_cb_data, on_btn1_isr, BIT(btn1.pin));
        gpio_add_callback(btn1.port, &btn1_cb_data);
    }
#endif
}

/* ---- IMU ---- */
static void handle_local_gesture(uint8_t gesture)
{
    switch (gesture) {
    case TB_GESTURE_RAISE_TO_TALK:
        if (!is_muted()) {
            set_mic_state(true, false);
            update_status_leds(1U);
        }
        break;
    case TB_GESTURE_LOWER_IDLE:
        set_mic_state(false, is_muted());
        update_status_leds(is_muted() ? 4U : 0U);
        break;
    case TB_GESTURE_FLIP_FACE_DOWN:
        set_mic_state(false, true);
        update_status_leds(4U);
        break;
    case TB_GESTURE_FLIP_FACE_UP:
        set_mic_state(false, false);
        update_status_leds(0U);
        break;
    default:
        break;
    }
}

static void imu_thread_fn(void *p1, void *p2, void *p3)
{
    ARG_UNUSED(p1);
    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    struct tb_imu_detector detector;
    tb_imu_detector_init(&detector);

    /*
     * NOTE: upstream Zephyr has no ICM-20648 driver (no "invensense,icm20648"
     * binding). Until one is added (out-of-tree driver or the Gecko SDK port,
     * see firmware/README section in the repo README), imu_dev is NULL and
     * only buttons generate events.
     */
#if DT_HAS_COMPAT_STATUS_OKAY(invensense_icm20648)
    const struct device *imu_dev = DEVICE_DT_GET_ANY(invensense_icm20648);
#else
    const struct device *imu_dev = NULL;
#endif

    if (!imu_dev || !device_is_ready(imu_dev)) {
        LOG_WRN("ICM-20648 driver not available; IMU gestures disabled, buttons still active");
        return;
    }

    while (1) {
        struct sensor_value accel[3];
        if (sensor_sample_fetch(imu_dev) == 0 &&
            sensor_channel_get(imu_dev, SENSOR_CHAN_ACCEL_XYZ, accel) == 0) {
            /* m/s^2 (micro units) -> milli-g, integer math */
            int16_t mg[3];
            for (int i = 0; i < 3; i++) {
                int64_t micro = (int64_t)accel[i].val1 * 1000000 + accel[i].val2;
                mg[i] = (int16_t)CLAMP(micro / 9807, INT16_MIN, INT16_MAX);
            }

            struct tb_imu_event evt;
            if (tb_imu_detector_update(&detector, mg[0], mg[1], mg[2], k_uptime_get(), &evt)) {
                handle_local_gesture(evt.gesture);
                send_imu_packet(evt.gesture, evt.posture, evt.ax_mg, evt.ay_mg, evt.az_mg);
            }
        }
        k_msleep(TB_IMU_SAMPLE_PERIOD_MS);
    }
}

K_THREAD_DEFINE(imu_tid, 2048, imu_thread_fn, NULL, NULL, NULL, 7, 0, 0);

/* ---- Audio ---- */
#define I2S_BLOCK_BYTES (TB_AUDIO_FRAME_SAMPLES * sizeof(int32_t))
K_MEM_SLAB_DEFINE_STATIC(i2s_rx_slab, I2S_BLOCK_BYTES, 4, 4);

static uint16_t g_audio_seq;
static struct tb_adpcm_state g_adpcm;
static uint8_t g_adpcm_pkt[TB_AUDIO_PACKET_BYTES];

static void send_audio_frame(const int16_t *pcm, size_t count, uint8_t flags)
{
    size_t chunk = tb_ble_audio_max_samples();
    if (chunk == 0) {
        return;
    }
    chunk &= ~(size_t)1U; /* keep whole bytes */
    size_t off = 0;
    do {
        size_t n = MIN(chunk, count - off);
        uint8_t f = flags;
        if (off + n < count) {
            f &= (uint8_t)~TB_AUDIO_FLAG_END_OF_UTTERANCE; /* EOU only on the last chunk */
        }
        size_t len = tb_adpcm_encode_packet(&g_adpcm, g_audio_seq++, f, pcm + off, n,
                                            g_adpcm_pkt, sizeof(g_adpcm_pkt));
        if (len > 0) {
            (void)tb_ble_notify_audio(g_adpcm_pkt, len);
        }
        off += n;
    } while (off < count);
}

int main(void)
{
    init_gpio_ui();
    int err = tb_ble_voice_init(on_phone_led_command);
    if (err) {
        LOG_ERR("BLE init failed: %d", err);
        return err;
    }

    /*
     * NOTE: upstream Zephyr has no I2S driver for the EFR32 Series-1 USART, so
     * the "i2s-rx" alias does not exist on sltb004a and this block compiles
     * out. See the repo README for the driver plan / Gecko SDK alternative.
     */
#if DT_NODE_HAS_STATUS(DT_ALIAS(i2s_rx), okay)
    const struct device *i2s_dev = DEVICE_DT_GET(DT_ALIAS(i2s_rx));
    bool i2s_ok = false;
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
        i2s_ok = (i2s_configure(i2s_dev, I2S_DIR_RX, &cfg) == 0) &&
                 (i2s_trigger(i2s_dev, I2S_DIR_RX, I2S_TRIGGER_START) == 0);
    }
#else
    LOG_WRN("No i2s-rx devicetree alias: microphone capture disabled");
#endif

    static int16_t pcm16_frame[TB_AUDIO_FRAME_SAMPLES];
    bool was_streaming = false;

    while (1) {
        if (!tb_ble_is_connected() && is_streaming()) {
            set_mic_state(false, is_muted());
        }
        bool want = is_streaming() && tb_ble_audio_notify_enabled();

        if (want && !was_streaming) {
            tb_adpcm_reset(&g_adpcm); /* fresh utterance */
        } else if (!want && was_streaming) {
            /* Header-only packet tells the phone the utterance ended. */
            send_audio_frame(pcm16_frame, 0, TB_AUDIO_FLAG_END_OF_UTTERANCE);
        }
        was_streaming = want;

#if DT_NODE_HAS_STATUS(DT_ALIAS(i2s_rx), okay)
        if (i2s_ok) {
            /* Always drain the RX queue (even when idle) so the driver never
             * overruns into its error state; reads also pace this loop. */
            void *mem_block = NULL;
            size_t size = 0;
            int rc = i2s_read(i2s_dev, &mem_block, &size);
            if (rc == 0 && mem_block) {
                size_t count = MIN(size / sizeof(int32_t), (size_t)TB_AUDIO_FRAME_SAMPLES);
                const int32_t *raw32 = (const int32_t *)mem_block;
                for (size_t i = 0; i < count; i++) {
                    pcm16_frame[i] = tb_i2s_word_to_pcm16(raw32[i]);
                }
                k_mem_slab_free(&i2s_rx_slab, mem_block);
                if (want) {
                    send_audio_frame(pcm16_frame, count, TB_AUDIO_FLAG_VOICE_ACTIVE);
                }
            } else if (rc == -EIO) {
                /* Overrun/error state: restart the stream. */
                (void)i2s_trigger(i2s_dev, I2S_DIR_RX, I2S_TRIGGER_PREPARE);
                (void)i2s_trigger(i2s_dev, I2S_DIR_RX, I2S_TRIGGER_START);
            }
            continue;
        }
#endif
        k_msleep(20);
    }
    return 0;
}
