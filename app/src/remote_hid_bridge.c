/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/util.h>

#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/remote_hid_bridge_protocol.h>

LOG_MODULE_REGISTER(zmk_remote_hid_bridge, CONFIG_ZMK_REMOTE_HID_BRIDGE_LOG_LEVEL);

#define RHB_REPORT_CHARACTERISTIC_ATTRIBUTE 3
#define RHB_ALL_RELEASED_MASK BIT(ZMK_RHB_REPORT_TYPE_ALL_RELEASED - 1)

static const uint8_t probe_capabilities[] = {
    ZMK_RHB_PROTOCOL_VERSION,
    ZMK_RHB_CAPABILITY_FLAG_FEASIBILITY_PROBE,
    RHB_ALL_RELEASED_MASK,
    ZMK_RHB_PROBE_MAX_REPORT_FRAME_LENGTH,
    0x00, /* minimum lease, little-endian */
    0x00,
    0x00, /* default lease, little-endian */
    0x00,
    0x00, /* maximum lease, little-endian */
    0x00,
    0x00, /* keyboard payload length */
    0x00, /* Consumer payload length */
};

BUILD_ASSERT(ARRAY_SIZE(probe_capabilities) == ZMK_RHB_CAPABILITIES_LENGTH,
             "RHB capability payload length differs from protocol v1");
BUILD_ASSERT(ZMK_RHB_REPORT_HEADER_LENGTH == ZMK_RHB_PROBE_MAX_REPORT_FRAME_LENGTH,
             "Stage-0 ALL_RELEASED frame must contain only the report header");

static atomic_t report_sequence;

static ssize_t read_capabilities(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                                 uint16_t len, uint16_t offset) {
    return bt_gatt_attr_read(conn, attr, buf, len, offset, probe_capabilities,
                             sizeof(probe_capabilities));
}

static void send_probe_report_work(struct k_work *work);
K_WORK_DEFINE(probe_report_work, send_probe_report_work);

static void report_ccc_changed(const struct bt_gatt_attr *attr, uint16_t value) {
    ARG_UNUSED(attr);

    if ((value & BT_GATT_CCC_NOTIFY) != 0U) {
        LOG_INF("RHB stage-0 report notifications enabled");
        k_work_submit(&probe_report_work);
    } else {
        LOG_INF("RHB stage-0 report notifications disabled");
    }
}

BT_GATT_SERVICE_DEFINE(
    remote_hid_bridge, BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(ZMK_RHB_SERVICE_UUID)),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ZMK_RHB_CAPABILITIES_UUID), BT_GATT_CHRC_READ,
                           BT_GATT_PERM_READ_ENCRYPT, read_capabilities, NULL, NULL),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(ZMK_RHB_REPORT_UUID), BT_GATT_CHRC_NOTIFY,
                           BT_GATT_PERM_READ_ENCRYPT, NULL, NULL, NULL),
    BT_GATT_CCC(report_ccc_changed,
                BT_GATT_PERM_READ_ENCRYPT | BT_GATT_PERM_WRITE_ENCRYPT));

static void send_probe_report_work(struct k_work *work) {
    ARG_UNUSED(work);

    struct zmk_endpoint_instance endpoint = zmk_endpoint_get_selected();
    if (endpoint.transport != ZMK_TRANSPORT_BLE) {
        LOG_WRN("RHB probe skipped because the selected endpoint is not BLE");
        return;
    }

    struct bt_conn *conn = zmk_ble_active_profile_conn();
    if (conn == NULL) {
        LOG_WRN("RHB probe skipped because the active BLE profile is disconnected");
        return;
    }

    if (bt_conn_get_security(conn) < BT_SECURITY_L2) {
        LOG_WRN("RHB probe skipped because the BLE link is not encrypted");
        bt_conn_unref(conn);
        return;
    }

    const struct bt_gatt_attr *report_attr =
        &remote_hid_bridge.attrs[RHB_REPORT_CHARACTERISTIC_ATTRIBUTE];
    uint8_t report[ZMK_RHB_REPORT_HEADER_LENGTH] = {
        ZMK_RHB_PROTOCOL_VERSION,
        ZMK_RHB_REPORT_TYPE_ALL_RELEASED,
        0x00,
        0x00,
        0x00,
    };
    uint16_t sequence = (uint16_t)atomic_inc(&report_sequence);
    sys_put_le16(sequence, &report[2]);

    int err = bt_gatt_notify(conn, report_attr, report, sizeof(report));
    if (err < 0) {
        LOG_WRN("Failed to send RHB stage-0 probe report (%d)", err);
    } else {
        LOG_INF("Sent RHB stage-0 probe report sequence %u", sequence);
    }

    bt_conn_unref(conn);
}
