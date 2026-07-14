/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>

#include <zmk/hid.h>

enum zmk_remote_hid_bridge_route_result {
    ZMK_REMOTE_HID_BRIDGE_NOT_HANDLED = 0,
    ZMK_REMOTE_HID_BRIDGE_HANDLED = 1,
};

bool zmk_remote_hid_bridge_is_active(void);

enum zmk_remote_hid_bridge_route_result
zmk_remote_hid_bridge_route_keyboard(const struct zmk_hid_keyboard_report_body *report);

/*
 * Consumer HOGP is suppressed in REMOTE_ACTIVE and WAIT_FOR_NEUTRAL even when
 * CONFIG_ZMK_REMOTE_HID_BRIDGE_CONSUMER is disabled.
 */
enum zmk_remote_hid_bridge_route_result
zmk_remote_hid_bridge_route_consumer(const struct zmk_hid_consumer_report_body *report);

void zmk_remote_hid_bridge_hid_state_changed(void);
