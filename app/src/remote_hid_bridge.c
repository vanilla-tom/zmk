/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/endpoint_changed.h>
#include <zmk/hid.h>
#include <zmk/hog.h>
#include <zmk/remote_hid_bridge.h>
#include <zmk/remote_hid_bridge_protocol.h>
#include <zmk/remote_hid_bridge_state.h>

LOG_MODULE_REGISTER(zmk_remote_hid_bridge, CONFIG_ZMK_REMOTE_HID_BRIDGE_LOG_LEVEL);

#define RHB_CONTROL_CHARACTERISTIC_ATTRIBUTE 3
#define RHB_REPORT_CHARACTERISTIC_ATTRIBUTE 6

#define RHB_U16_LSB(value) ((uint8_t)((value) & 0xFFU))
#define RHB_U16_MSB(value) ((uint8_t)(((value) >> 8) & 0xFFU))

#define RHB_KEYBOARD_MASK BIT(ZMK_RHB_REPORT_TYPE_KEYBOARD - 1)
#define RHB_CONSUMER_MASK BIT(ZMK_RHB_REPORT_TYPE_CONSUMER - 1)
#define RHB_ALL_RELEASED_MASK BIT(ZMK_RHB_REPORT_TYPE_ALL_RELEASED - 1)

#define RHB_KEYBOARD_MAX_FRAME_LENGTH                                                           \
    (ZMK_RHB_REPORT_HEADER_LENGTH + ZMK_RHB_KEYBOARD_MAX_PAYLOAD_LENGTH)
#define RHB_STAGE1_MAX_FRAME_LENGTH                                                              \
    COND_CODE_1(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER, (ZMK_RHB_V1_MAX_REPORT_FRAME_LENGTH),    \
                (RHB_KEYBOARD_MAX_FRAME_LENGTH))
#define RHB_STAGE1_REPORT_MASK                                                                   \
    (RHB_KEYBOARD_MASK | RHB_ALL_RELEASED_MASK |                                                \
     COND_CODE_1(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER, (RHB_CONSUMER_MASK), (0)))

static const uint8_t bridge_capabilities[] = {
    ZMK_RHB_PROTOCOL_VERSION,
    ZMK_RHB_CAPABILITY_FLAG_CONTROL_SUPPORTED,
    RHB_STAGE1_REPORT_MASK,
    RHB_STAGE1_MAX_FRAME_LENGTH,
    RHB_U16_LSB(CONFIG_ZMK_REMOTE_HID_BRIDGE_MIN_LEASE_MS),
    RHB_U16_MSB(CONFIG_ZMK_REMOTE_HID_BRIDGE_MIN_LEASE_MS),
    RHB_U16_LSB(CONFIG_ZMK_REMOTE_HID_BRIDGE_LEASE_MS),
    RHB_U16_MSB(CONFIG_ZMK_REMOTE_HID_BRIDGE_LEASE_MS),
    RHB_U16_LSB(CONFIG_ZMK_REMOTE_HID_BRIDGE_MAX_LEASE_MS),
    RHB_U16_MSB(CONFIG_ZMK_REMOTE_HID_BRIDGE_MAX_LEASE_MS),
    ZMK_RHB_KEYBOARD_MAX_PAYLOAD_LENGTH,
    COND_CODE_1(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER,
                (ZMK_RHB_CONSUMER_MAX_PAYLOAD_LENGTH), (0)),
};

BUILD_ASSERT(ARRAY_SIZE(bridge_capabilities) == ZMK_RHB_CAPABILITIES_LENGTH,
             "RHB capability payload length differs from protocol v1");
BUILD_ASSERT(IS_ENABLED(CONFIG_ZMK_HID_REPORT_TYPE_HKRO), "RHB v1 requires HKRO");
BUILD_ASSERT(CONFIG_ZMK_HID_KEYBOARD_REPORT_SIZE <= ZMK_RHB_KEYBOARD_MAX_USAGES,
             "RHB v1 supports at most six HKRO keys");
BUILD_ASSERT(CONFIG_ZMK_REMOTE_HID_BRIDGE_MIN_LEASE_MS <=
                 CONFIG_ZMK_REMOTE_HID_BRIDGE_LEASE_MS,
             "RHB minimum lease must not exceed the default");
BUILD_ASSERT(CONFIG_ZMK_REMOTE_HID_BRIDGE_LEASE_MS <=
                 CONFIG_ZMK_REMOTE_HID_BRIDGE_MAX_LEASE_MS,
             "RHB default lease must not exceed the maximum");
#if IS_ENABLED(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER)
BUILD_ASSERT(CONFIG_ZMK_HID_CONSUMER_REPORT_SIZE <= ZMK_RHB_CONSUMER_MAX_USAGES,
             "RHB v1 supports at most six Consumer usages");
#endif

static atomic_t report_sequence;
static atomic_t pending_initial_snapshot;
static atomic_t session_reports_ready;
static struct zmk_rhb_session bridge_session;
static struct bt_conn *session_conn;

K_MUTEX_DEFINE(session_mutex);
K_SEM_DEFINE(control_indication_sem, 1, 1);

static void transition_to_wait_for_neutral(const char *reason);
static void initial_snapshot_work_handler(struct k_work *work);
static void neutral_check_work_handler(struct k_work *work);
static void lease_expiry_work_handler(struct k_work *work);
static void control_indication_complete(struct bt_conn *conn,
                                        struct bt_gatt_indicate_params *params, uint8_t err);

K_WORK_DEFINE(initial_snapshot_work, initial_snapshot_work_handler);
K_WORK_DEFINE(neutral_check_work, neutral_check_work_handler);
K_WORK_DELAYABLE_DEFINE(lease_expiry_work, lease_expiry_work_handler);

static uint8_t control_response[ZMK_RHB_CONTROL_RESPONSE_LENGTH];
static struct bt_gatt_indicate_params control_indicate_params = {
    .data = control_response,
    .len = sizeof(control_response),
    .func = control_indication_complete,
};

static ssize_t read_capabilities(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                 uint16_t len, uint16_t offset) {
    return bt_gatt_attr_read(conn, attr, buf, len, offset, bridge_capabilities,
                             sizeof(bridge_capabilities));
}

static ssize_t write_control(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                             uint16_t len, uint16_t offset, uint8_t flags);

static void control_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value) {
    ARG_UNUSED(attr);

    if ((value & BT_GATT_CCC_INDICATE) == 0U) {
        transition_to_wait_for_neutral("CONTROL indications disabled");
    }
}

static void report_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value) {
    ARG_UNUSED(attr);

    if ((value & BT_GATT_CCC_NOTIFY) != 0U) {
        LOG_INF("RHB report notifications enabled");
    } else {
        LOG_INF("RHB report notifications disabled");
        transition_to_wait_for_neutral("REPORT notifications disabled");
    }
}

BT_GATT_SERVICE_DEFINE(
    remote_hid_bridge, BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(ZMK_RHB_SERVICE_UUID)),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ZMK_RHB_CAPABILITIES_UUID), BT_GATT_CHRC_READ,
                           BT_GATT_PERM_READ_ENCRYPT, read_capabilities, NULL, NULL),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ZMK_RHB_CONTROL_UUID),
                           BT_GATT_CHRC_WRITE | BT_GATT_CHRC_INDICATE,
                           BT_GATT_PERM_WRITE_ENCRYPT, NULL, write_control, NULL),
    BT_GATT_CCC(control_ccc_changed,
                BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ZMK_RHB_REPORT_UUID), BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ_ENCRYPT, NULL, NULL, NULL),
    BT_GATT_CCC(report_ccc_changed,
                BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT));

static uint16_t next_report_sequence(void) {
    return (uint16_t)atomic_inc(&report_sequence);
}

static int notify_report(struct bt_conn *conn, const uint8_t *frame, size_t frame_length) {
    if (conn == NULL) {
        return -ENOTCONN;
    }
    if (bt_conn_get_security(conn) < BT_SECURITY_L2) {
        return -EACCES;
    }
    const struct bt_gatt_attr *report_attr =
        &remote_hid_bridge.attrs[RHB_REPORT_CHARACTERISTIC_ATTRIBUTE];
    if (!bt_gatt_is_subscribed(conn, report_attr, BT_GATT_CCC_NOTIFY)) {
        return -EACCES;
    }
    if (bt_gatt_get_mtu(conn) < frame_length + 3U) {
        return -EMSGSIZE;
    }
    return bt_gatt_notify(conn, report_attr, frame, frame_length);
}

static int send_all_released(struct bt_conn *conn) {
    uint8_t report[ZMK_RHB_REPORT_HEADER_LENGTH] = {
        ZMK_RHB_PROTOCOL_VERSION,
        ZMK_RHB_REPORT_TYPE_ALL_RELEASED,
        0x00,
        0x00,
        0x00,
    };
    uint16_t sequence = next_report_sequence();
    sys_put_le16(sequence, &report[2]);
    return notify_report(conn, report, sizeof(report));
}

static int send_keyboard_snapshot(struct bt_conn *conn,
                                  const struct zmk_hid_keyboard_report_body *snapshot) {
    uint8_t frame[RHB_KEYBOARD_MAX_FRAME_LENGTH] = {
        ZMK_RHB_PROTOCOL_VERSION,
        ZMK_RHB_REPORT_TYPE_KEYBOARD,
        0x00,
        0x00,
        0x00,
        snapshot->modifiers,
        0x00,
    };
    uint8_t key_count = 0;

    for (int i = 0; i < CONFIG_ZMK_HID_KEYBOARD_REPORT_SIZE; i++) {
        uint8_t usage = snapshot->keys[i];
        if (usage != 0U) {
            frame[7 + key_count++] = usage;
        }
    }

    uint16_t sequence = next_report_sequence();
    sys_put_le16(sequence, &frame[2]);
    frame[4] = 2U + key_count;
    frame[6] = key_count;
    return notify_report(conn, frame, ZMK_RHB_REPORT_HEADER_LENGTH + frame[4]);
}

#if IS_ENABLED(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER)
static int send_consumer_snapshot(struct bt_conn *conn,
                                  const struct zmk_hid_consumer_report_body *snapshot) {
    uint8_t frame[ZMK_RHB_V1_MAX_REPORT_FRAME_LENGTH] = {
        ZMK_RHB_PROTOCOL_VERSION,
        ZMK_RHB_REPORT_TYPE_CONSUMER,
        0x00,
        0x00,
        0x00,
        0x00,
    };
    uint8_t usage_count = 0;

    for (int i = 0; i < CONFIG_ZMK_HID_CONSUMER_REPORT_SIZE; i++) {
        uint16_t usage = snapshot->keys[i];
        if (usage != 0U) {
            sys_put_le16(usage, &frame[6 + usage_count * 2]);
            usage_count++;
        }
    }

    uint16_t sequence = next_report_sequence();
    sys_put_le16(sequence, &frame[2]);
    frame[4] = 1U + usage_count * 2U;
    frame[5] = usage_count;
    return notify_report(conn, frame, ZMK_RHB_REPORT_HEADER_LENGTH + frame[4]);
}
#endif

static int send_hogp_all_released(void) {
    const struct zmk_hid_keyboard_report_body keyboard = {0};
    const struct zmk_hid_consumer_report_body consumer = {0};
    int keyboard_err = zmk_hog_send_keyboard_report(&keyboard);
    int consumer_err = zmk_hog_send_consumer_report(&consumer);
    return keyboard_err != 0 ? keyboard_err : consumer_err;
}

static bool hid_reports_are_neutral(void) {
    const struct zmk_hid_keyboard_report_body *keyboard =
        &zmk_hid_get_keyboard_report()->body;
    const struct zmk_hid_consumer_report_body *consumer =
        &zmk_hid_get_consumer_report()->body;

    if (keyboard->modifiers != 0U) {
        return false;
    }
    for (int i = 0; i < CONFIG_ZMK_HID_KEYBOARD_REPORT_SIZE; i++) {
        if (keyboard->keys[i] != 0U) {
            return false;
        }
    }
    for (int i = 0; i < CONFIG_ZMK_HID_CONSUMER_REPORT_SIZE; i++) {
        if (consumer->keys[i] != 0U) {
            return false;
        }
    }
    return true;
}

static void neutral_check_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    bool neutral = hid_reports_are_neutral();
    k_mutex_lock(&session_mutex, K_FOREVER);
    bool resumed = zmk_rhb_session_finish_wait_if_neutral(&bridge_session, neutral);
    k_mutex_unlock(&session_mutex);

    if (!resumed) {
        return;
    }

    int err = send_hogp_all_released();
    if (err != 0) {
        LOG_WRN("Failed to send HOGP all-released while resuming (%d)", err);
    }
    LOG_INF("RHB state WAIT_FOR_NEUTRAL -> NORMAL_HID");
}

static void complete_wait_entry(struct bt_conn *conn) {
    atomic_set(&session_reports_ready, 0);
    k_work_cancel_delayable(&lease_expiry_work);
    if (conn != NULL) {
        int err = send_all_released(conn);
        if (err != 0) {
            LOG_DBG("Best-effort RHB all-released was not delivered (%d)", err);
        }
        bt_conn_unref(conn);
    }
    k_work_submit(&neutral_check_work);
}

static void transition_to_wait_for_neutral(const char *reason) {
    struct bt_conn *conn = NULL;

    k_mutex_lock(&session_mutex, K_FOREVER);
    bool transitioned = zmk_rhb_session_fail(&bridge_session);
    if (transitioned) {
        conn = session_conn;
        session_conn = NULL;
    }
    k_mutex_unlock(&session_mutex);

    if (transitioned) {
        LOG_WRN("RHB state REMOTE_ACTIVE -> WAIT_FOR_NEUTRAL: %s", reason);
        complete_wait_entry(conn);
    }
}

static void lease_expiry_work_handler(struct k_work *work) {
    ARG_UNUSED(work);
    transition_to_wait_for_neutral("lease expired");
}

static enum zmk_rhb_mode get_route_mode(struct bt_conn **conn) {
    k_mutex_lock(&session_mutex, K_FOREVER);
    enum zmk_rhb_mode mode = bridge_session.mode;
    if (mode == ZMK_RHB_MODE_REMOTE_ACTIVE && session_conn != NULL) {
        *conn = bt_conn_ref(session_conn);
    } else {
        *conn = NULL;
    }
    k_mutex_unlock(&session_mutex);
    return mode;
}

bool zmk_remote_hid_bridge_is_active(void) {
    struct bt_conn *conn;
    enum zmk_rhb_mode mode = get_route_mode(&conn);
    if (conn != NULL) {
        bt_conn_unref(conn);
    }
    return mode == ZMK_RHB_MODE_REMOTE_ACTIVE;
}

void zmk_remote_hid_bridge_hid_state_changed(void) {
    k_mutex_lock(&session_mutex, K_FOREVER);
    bool waiting = bridge_session.mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL;
    k_mutex_unlock(&session_mutex);

    if (waiting) {
        k_work_submit(&neutral_check_work);
    }
}

enum zmk_remote_hid_bridge_route_result
zmk_remote_hid_bridge_route_keyboard(const struct zmk_hid_keyboard_report_body *snapshot) {
    struct bt_conn *conn;
    enum zmk_rhb_mode mode = get_route_mode(&conn);

    if (mode == ZMK_RHB_MODE_NORMAL_HID) {
        return ZMK_REMOTE_HID_BRIDGE_NOT_HANDLED;
    }
    if (mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL) {
        k_work_submit(&neutral_check_work);
        return ZMK_REMOTE_HID_BRIDGE_HANDLED;
    }
    if (conn == NULL) {
        transition_to_wait_for_neutral("session connection missing");
        return ZMK_REMOTE_HID_BRIDGE_HANDLED;
    }
    if (atomic_get(&session_reports_ready) == 0) {
        bt_conn_unref(conn);
        return ZMK_REMOTE_HID_BRIDGE_HANDLED;
    }

    int err = send_keyboard_snapshot(conn, snapshot);
    bt_conn_unref(conn);
    if (err != 0) {
        LOG_WRN("Failed to route RHB keyboard snapshot (%d)", err);
        transition_to_wait_for_neutral("keyboard report transport failed");
    }
    return ZMK_REMOTE_HID_BRIDGE_HANDLED;
}

enum zmk_remote_hid_bridge_route_result
zmk_remote_hid_bridge_route_consumer(const struct zmk_hid_consumer_report_body *snapshot) {
    struct bt_conn *conn;
    enum zmk_rhb_mode mode = get_route_mode(&conn);

    if (mode == ZMK_RHB_MODE_NORMAL_HID) {
        return ZMK_REMOTE_HID_BRIDGE_NOT_HANDLED;
    }
    if (mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL) {
        k_work_submit(&neutral_check_work);
        return ZMK_REMOTE_HID_BRIDGE_HANDLED;
    }
    if (conn == NULL) {
        transition_to_wait_for_neutral("session connection missing");
        return ZMK_REMOTE_HID_BRIDGE_HANDLED;
    }
    if (atomic_get(&session_reports_ready) == 0) {
        bt_conn_unref(conn);
        return ZMK_REMOTE_HID_BRIDGE_HANDLED;
    }

#if IS_ENABLED(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER)
    int err = send_consumer_snapshot(conn, snapshot);
    bt_conn_unref(conn);
    if (err != 0) {
        LOG_WRN("Failed to route RHB Consumer snapshot (%d)", err);
        transition_to_wait_for_neutral("Consumer report transport failed");
    }
#else
    ARG_UNUSED(snapshot);
    bt_conn_unref(conn);
#endif
    return ZMK_REMOTE_HID_BRIDGE_HANDLED;
}

static void initial_snapshot_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    struct zmk_hid_keyboard_report *keyboard = zmk_hid_get_keyboard_report();
    zmk_remote_hid_bridge_route_keyboard(&keyboard->body);
#if IS_ENABLED(CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER)
    struct zmk_hid_consumer_report *consumer = zmk_hid_get_consumer_report();
    zmk_remote_hid_bridge_route_consumer(&consumer->body);
#endif
}

static uint8_t state_result_to_protocol_error(enum zmk_rhb_state_result result) {
    switch (result) {
    case ZMK_RHB_STATE_OK:
        return ZMK_RHB_ERROR_NONE;
    case ZMK_RHB_STATE_INVALID_NONCE:
        return ZMK_RHB_ERROR_INVALID_NONCE;
    case ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER:
        return ZMK_RHB_ERROR_DUPLICATE_OR_OUT_OF_ORDER;
    case ZMK_RHB_STATE_BUSY:
        return ZMK_RHB_ERROR_BUSY;
    }
    return ZMK_RHB_ERROR_INTERNAL;
}

static uint8_t validate_control_environment(struct bt_conn *conn) {
    if (bt_conn_get_security(conn) < BT_SECURITY_L2) {
        return ZMK_RHB_ERROR_NOT_ENCRYPTED;
    }
    if (zmk_endpoint_get_selected().transport != ZMK_TRANSPORT_BLE) {
        return ZMK_RHB_ERROR_ENDPOINT_NOT_BLE;
    }

    struct bt_conn *active_conn = zmk_ble_active_profile_conn();
    bool is_active = active_conn == conn;
    if (active_conn != NULL) {
        bt_conn_unref(active_conn);
    }
    return is_active ? ZMK_RHB_ERROR_NONE : ZMK_RHB_ERROR_ENDPOINT_NOT_BLE;
}

static int indicate_control_response(struct bt_conn *conn, uint8_t request_opcode,
                                     uint8_t error_code, uint16_t client_sequence,
                                     uint16_t accepted_lease_ms, uint64_t nonce,
                                     bool send_initial_snapshot) {
    control_response[0] = ZMK_RHB_PROTOCOL_VERSION;
    control_response[1] = error_code == ZMK_RHB_ERROR_NONE ? ZMK_RHB_RESPONSE_ACK
                                                           : ZMK_RHB_RESPONSE_ERROR;
    control_response[2] = request_opcode;
    control_response[3] = error_code;
    sys_put_le16(client_sequence, &control_response[4]);
    sys_put_le16(accepted_lease_ms, &control_response[6]);
    sys_put_le64(nonce, &control_response[8]);

    control_indicate_params.attr =
        &remote_hid_bridge.attrs[RHB_CONTROL_CHARACTERISTIC_ATTRIBUTE];
    atomic_set(&pending_initial_snapshot, send_initial_snapshot ? 1 : 0);
    int err = bt_gatt_indicate(conn, &control_indicate_params);
    if (err != 0) {
        atomic_set(&pending_initial_snapshot, 0);
        k_sem_give(&control_indication_sem);
    }
    return err;
}

static void control_indication_complete(struct bt_conn *conn,
                                        struct bt_gatt_indicate_params *params, uint8_t err) {
    ARG_UNUSED(conn);
    ARG_UNUSED(params);

    bool send_initial = atomic_set(&pending_initial_snapshot, 0) != 0;
    k_sem_give(&control_indication_sem);
    if (err != 0U) {
        LOG_WRN("RHB CONTROL indication failed (%u)", err);
        transition_to_wait_for_neutral("CONTROL indication failed");
    } else if (send_initial) {
        atomic_set(&session_reports_ready, 1);
        k_work_submit(&initial_snapshot_work);
    }
}

static void complete_explicit_exit(struct bt_conn *conn) {
    LOG_INF("RHB state REMOTE_ACTIVE -> WAIT_FOR_NEUTRAL: EXIT");
    complete_wait_entry(conn);
}

static ssize_t write_control(struct bt_conn *conn, const struct bt_gatt_attr *attr, const void *buf,
                             uint16_t len, uint16_t offset, uint8_t flags) {
    ARG_UNUSED(attr);

    const struct bt_gatt_attr *control_attr =
        &remote_hid_bridge.attrs[RHB_CONTROL_CHARACTERISTIC_ATTRIBUTE];
    if (!bt_gatt_is_subscribed(conn, control_attr, BT_GATT_CCC_INDICATE)) {
        return BT_GATT_ERR(BT_ATT_ERR_CCC_IMPROPER_CONF);
    }
    if (offset != 0U || (flags & BT_GATT_WRITE_FLAG_PREPARE) != 0U) {
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_OFFSET);
    }
    if (k_sem_take(&control_indication_sem, K_NO_WAIT) != 0) {
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }

    const uint8_t *request = buf;
    uint8_t opcode = len > 1U ? request[1] : 0U;
    uint16_t client_sequence = len >= 4U ? sys_get_le16(&request[2]) : 0U;
    uint64_t nonce = len >= ZMK_RHB_CONTROL_REQUEST_HEADER_LENGTH
                         ? sys_get_le64(&request[4])
                         : 0U;
    uint16_t accepted_lease_ms = 0;
    uint64_t response_nonce = nonce;
    uint8_t error_code = ZMK_RHB_ERROR_NONE;
    bool send_initial = false;

    if (len == 0U) {
        error_code = ZMK_RHB_ERROR_MALFORMED;
    } else if (request[0] != ZMK_RHB_PROTOCOL_VERSION) {
        error_code = ZMK_RHB_ERROR_UNSUPPORTED_VERSION;
    } else if ((opcode == ZMK_RHB_COMMAND_ENTER && len != ZMK_RHB_ENTER_REQUEST_LENGTH) ||
               (opcode != ZMK_RHB_COMMAND_ENTER &&
                len != ZMK_RHB_CONTROL_REQUEST_HEADER_LENGTH)) {
        error_code = ZMK_RHB_ERROR_MALFORMED;
    } else if (opcode < ZMK_RHB_COMMAND_ENTER || opcode > ZMK_RHB_COMMAND_GET_STATE) {
        error_code = ZMK_RHB_ERROR_MALFORMED;
    } else {
        error_code = validate_control_environment(conn);
    }

    if (error_code == ZMK_RHB_ERROR_NONE && opcode == ZMK_RHB_COMMAND_ENTER &&
        !bt_gatt_is_subscribed(conn,
                               &remote_hid_bridge.attrs[RHB_REPORT_CHARACTERISTIC_ATTRIBUTE],
                               BT_GATT_CCC_NOTIFY)) {
        error_code = ZMK_RHB_ERROR_REPORT_NOT_SUBSCRIBED;
    }

    if (error_code == ZMK_RHB_ERROR_NONE) {
        switch (opcode) {
        case ZMK_RHB_COMMAND_ENTER: {
            uint16_t requested_lease_ms = sys_get_le16(&request[12]);
            k_mutex_lock(&session_mutex, K_FOREVER);
            enum zmk_rhb_state_result result = zmk_rhb_session_enter(
                &bridge_session, nonce, client_sequence, requested_lease_ms,
                CONFIG_ZMK_REMOTE_HID_BRIDGE_MIN_LEASE_MS,
                CONFIG_ZMK_REMOTE_HID_BRIDGE_LEASE_MS,
                CONFIG_ZMK_REMOTE_HID_BRIDGE_MAX_LEASE_MS);
            error_code = state_result_to_protocol_error(result);
            if (result == ZMK_RHB_STATE_OK) {
                atomic_set(&session_reports_ready, 0);
                session_conn = bt_conn_ref(conn);
                accepted_lease_ms = bridge_session.accepted_lease_ms;
            }
            k_mutex_unlock(&session_mutex);

            if (error_code == ZMK_RHB_ERROR_NONE) {
                int err = send_hogp_all_released();
                if (err == 0) {
                    err = k_work_reschedule(&lease_expiry_work,
                                            K_MSEC(accepted_lease_ms));
                }
                if (err < 0) {
                    transition_to_wait_for_neutral("ENTER initialization failed");
                    error_code = ZMK_RHB_ERROR_INTERNAL;
                    accepted_lease_ms = 0;
                } else {
                    LOG_INF("RHB state NORMAL_HID -> REMOTE_ACTIVE, lease %u ms",
                            accepted_lease_ms);
                    send_initial = true;
                }
            }
            break;
        }
        case ZMK_RHB_COMMAND_RENEW: {
            k_mutex_lock(&session_mutex, K_FOREVER);
            enum zmk_rhb_state_result result =
                zmk_rhb_session_renew(&bridge_session, nonce, client_sequence);
            error_code = state_result_to_protocol_error(result);
            if (result == ZMK_RHB_STATE_OK) {
                accepted_lease_ms = bridge_session.accepted_lease_ms;
            }
            k_mutex_unlock(&session_mutex);
            if (error_code == ZMK_RHB_ERROR_NONE &&
                k_work_reschedule(&lease_expiry_work, K_MSEC(accepted_lease_ms)) < 0) {
                transition_to_wait_for_neutral("RENEW scheduling failed");
                error_code = ZMK_RHB_ERROR_INTERNAL;
                accepted_lease_ms = 0;
            }
            break;
        }
        case ZMK_RHB_COMMAND_EXIT: {
            struct bt_conn *detached_conn = NULL;
            k_mutex_lock(&session_mutex, K_FOREVER);
            enum zmk_rhb_state_result result =
                zmk_rhb_session_exit(&bridge_session, nonce, client_sequence);
            error_code = state_result_to_protocol_error(result);
            if (result == ZMK_RHB_STATE_OK) {
                detached_conn = session_conn;
                session_conn = NULL;
            }
            k_mutex_unlock(&session_mutex);
            if (error_code == ZMK_RHB_ERROR_NONE) {
                complete_explicit_exit(detached_conn);
            }
            break;
        }
        case ZMK_RHB_COMMAND_GET_STATE: {
            k_mutex_lock(&session_mutex, K_FOREVER);
            enum zmk_rhb_state_result result = zmk_rhb_session_get_state(
                &bridge_session, nonce, client_sequence, &accepted_lease_ms, &response_nonce);
            error_code = state_result_to_protocol_error(result);
            k_mutex_unlock(&session_mutex);
            break;
        }
        default:
            error_code = ZMK_RHB_ERROR_MALFORMED;
            break;
        }
    }

    int indication_err = indicate_control_response(conn, opcode, error_code, client_sequence,
                                                   accepted_lease_ms, response_nonce, send_initial);
    if (indication_err != 0) {
        transition_to_wait_for_neutral("CONTROL response could not be indicated");
        return BT_GATT_ERR(BT_ATT_ERR_UNLIKELY);
    }
    return len;
}

static void remote_hid_bridge_disconnected(struct bt_conn *conn, uint8_t reason) {
    struct bt_conn *detached_conn = NULL;

    k_mutex_lock(&session_mutex, K_FOREVER);
    if (session_conn == conn && zmk_rhb_session_fail(&bridge_session)) {
        detached_conn = session_conn;
        session_conn = NULL;
    }
    k_mutex_unlock(&session_mutex);

    if (detached_conn != NULL) {
        LOG_WRN("RHB connection lost (reason %u), entering WAIT_FOR_NEUTRAL", reason);
        complete_wait_entry(detached_conn);
    }
}

BT_CONN_CB_DEFINE(remote_hid_bridge_conn_callbacks) = {
    .disconnected = remote_hid_bridge_disconnected,
};

static int remote_hid_bridge_endpoint_listener(const zmk_event_t *eh) {
    ARG_UNUSED(eh);
    transition_to_wait_for_neutral("endpoint changed");
    return 0;
}

ZMK_LISTENER(remote_hid_bridge_endpoint_listener, remote_hid_bridge_endpoint_listener);
ZMK_SUBSCRIPTION(remote_hid_bridge_endpoint_listener, zmk_endpoint_changed);

static int remote_hid_bridge_init(void) {
    zmk_rhb_session_init(&bridge_session);
    session_conn = NULL;
    atomic_set(&report_sequence, 0);
    atomic_set(&pending_initial_snapshot, 0);
    atomic_set(&session_reports_ready, 0);
    return 0;
}

SYS_INIT(remote_hid_bridge_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
