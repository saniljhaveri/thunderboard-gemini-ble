#include "ble_voice_service.h"

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(tb_ble_voice, LOG_LEVEL_INF);

#define TB_SERVICE_UUID_VAL BT_UUID_128_ENCODE(0x7e570001, 0xb4d4, 0x4166, 0xa000, 0x000000000001)
#define TB_AUDIO_UUID_VAL   BT_UUID_128_ENCODE(0x7e570002, 0xb4d4, 0x4166, 0xa000, 0x000000000001)
#define TB_IMU_UUID_VAL     BT_UUID_128_ENCODE(0x7e570003, 0xb4d4, 0x4166, 0xa000, 0x000000000001)
#define TB_LED_UUID_VAL     BT_UUID_128_ENCODE(0x7e570004, 0xb4d4, 0x4166, 0xa000, 0x000000000001)

static struct bt_uuid_128 tb_service_uuid = BT_UUID_INIT_128(TB_SERVICE_UUID_VAL);
static struct bt_uuid_128 tb_audio_uuid   = BT_UUID_INIT_128(TB_AUDIO_UUID_VAL);
static struct bt_uuid_128 tb_imu_uuid     = BT_UUID_INIT_128(TB_IMU_UUID_VAL);
static struct bt_uuid_128 tb_led_uuid     = BT_UUID_INIT_128(TB_LED_UUID_VAL);

static struct bt_conn *active_conn;
static bool audio_notify_on;
static bool imu_notify_on;
static tb_led_cmd_cb_t led_cmd_callback;

static void audio_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    audio_notify_on = (value == BT_GATT_CCC_NOTIFY);
}

static void imu_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    ARG_UNUSED(attr);
    imu_notify_on = (value == BT_GATT_CCC_NOTIFY);
}

static ssize_t on_led_write(
    struct bt_conn *conn,
    const struct bt_gatt_attr *attr,
    const void *buf,
    uint16_t len,
    uint16_t offset,
    uint8_t flags)
{
    ARG_UNUSED(conn);
    ARG_UNUSED(attr);
    ARG_UNUSED(flags);

    if (offset != 0U) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }
    if (len < 6U) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    }

    const uint8_t *cmd = (const uint8_t *)buf;
    if (led_cmd_callback) {
        led_cmd_callback(cmd[0], cmd[1], cmd[2], cmd[3], cmd[4], cmd[5]);
    }
    return len;
}

BT_GATT_SERVICE_DEFINE(
    tb_voice_svc,
    BT_GATT_PRIMARY_SERVICE(&tb_service_uuid),
    BT_GATT_CHARACTERISTIC(&tb_audio_uuid.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL, NULL),
    BT_GATT_CCC(audio_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
    BT_GATT_CHARACTERISTIC(&tb_imu_uuid.uuid, BT_GATT_CHRC_NOTIFY, BT_GATT_PERM_NONE, NULL, NULL, NULL),
    BT_GATT_CCC(imu_ccc_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),
    BT_GATT_CHARACTERISTIC(
        &tb_led_uuid.uuid,
        BT_GATT_CHRC_WRITE | BT_GATT_CHRC_WRITE_WITHOUT_RESP,
        BT_GATT_PERM_WRITE,
        NULL,
        on_led_write,
        NULL
    ),
);

static const struct bt_data ad[] = {
    BT_DATA_BYTES(BT_DATA_FLAGS, (BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR)),
    BT_DATA_BYTES(BT_DATA_UUID128_ALL, TB_SERVICE_UUID_VAL),
};

static const struct bt_data sd[] = {
    BT_DATA(BT_DATA_NAME_COMPLETE, CONFIG_BT_DEVICE_NAME, sizeof(CONFIG_BT_DEVICE_NAME) - 1),
};

static struct k_work adv_restart_work;

static void adv_restart_handler(struct k_work *work)
{
    ARG_UNUSED(work);
    int err = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
    if (err && err != -EALREADY) {
        LOG_ERR("Advertising restart failed: %d", err);
    }
}

static void on_connected(struct bt_conn *conn, uint8_t err)
{
    if (err) {
        LOG_ERR("BLE connect failed (err %u)", err);
        return;
    }
    active_conn = bt_conn_ref(conn);

    /* 2M PHY + max data length + 7.5-15 ms interval: 166-byte audio notifications
     * every 20 ms need ~66 kbit/s which the default 1M PHY / 27-byte PDUs /
     * 30-50 ms phone interval cannot sustain reliably. The phone may refuse. */
    const struct bt_conn_le_phy_param phy_param = {
        .options = BT_CONN_LE_PHY_OPT_NONE,
        .pref_tx_phy = BT_GAP_LE_PHY_2M,
        .pref_rx_phy = BT_GAP_LE_PHY_2M,
    };
    (void)bt_conn_le_phy_update(conn, &phy_param);
    (void)bt_conn_le_data_len_update(conn, BT_LE_DATA_LEN_PARAM_MAX);
    (void)bt_conn_le_param_update(conn, BT_LE_CONN_PARAM(6, 12, 0, 400));
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason)
{
    ARG_UNUSED(conn);
    LOG_INF("Disconnected (reason 0x%02x)", reason);
    audio_notify_on = false;
    imu_notify_on = false;
    if (active_conn) {
        bt_conn_unref(active_conn);
        active_conn = NULL;
    }
}

/* Called once the connection object is freed: the documented point to re-advertise. */
static void on_recycled(void)
{
    k_work_submit(&adv_restart_work);
}

BT_CONN_CB_DEFINE(tb_conn_callbacks) = {
    .connected = on_connected,
    .disconnected = on_disconnected,
    .recycled = on_recycled,
};

int tb_ble_voice_init(tb_led_cmd_cb_t led_cb)
{
    led_cmd_callback = led_cb;
    k_work_init(&adv_restart_work, adv_restart_handler);
    int err = bt_enable(NULL);
    if (err) {
        return err;
    }
    return bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, ad, ARRAY_SIZE(ad), sd, ARRAY_SIZE(sd));
}

bool tb_ble_is_connected(void) { return active_conn != NULL; }
bool tb_ble_audio_notify_enabled(void) { return active_conn != NULL && audio_notify_on; }
bool tb_ble_imu_notify_enabled(void) { return active_conn != NULL && imu_notify_on; }

size_t tb_ble_audio_max_samples(void)
{
    if (!active_conn) {
        return 0;
    }
    /* ATT notification payload = MTU - 3; audio packet = 6-byte header + samples/2. */
    uint16_t mtu = bt_gatt_get_mtu(active_conn);
    if (mtu < 3U + 6U + 1U) {
        return 0;
    }
    size_t samples = (size_t)(mtu - 3U - 6U) * 2U;
    return samples > 320U ? 320U : samples;
}

int tb_ble_notify_audio(const uint8_t *data, size_t len)
{
    if (!tb_ble_audio_notify_enabled()) return -ENOTCONN;
    if (len > (size_t)(bt_gatt_get_mtu(active_conn) - 3U)) return -EMSGSIZE;
    return bt_gatt_notify(active_conn, &tb_voice_svc.attrs[2], data, len);
}

int tb_ble_notify_imu(const uint8_t data[10])
{
    if (!tb_ble_imu_notify_enabled()) return -ENOTCONN;
    return bt_gatt_notify(active_conn, &tb_voice_svc.attrs[5], data, 10U);
}
