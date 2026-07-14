/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <zephyr/bluetooth/uuid.h>

/*
 * Mirrored from remote-hid-workspace/protocol/constants.yaml. Run
 * tools/verify_protocol_constants.py in that workspace after changing this file.
 */
#define ZMK_RHB_PROTOCOL_VERSION 0x01

#define ZMK_RHB_SERVICE_UUID_STR "a7b02d7f-2ce9-4229-a5a3-cc6fc3b5257d"
#define ZMK_RHB_CAPABILITIES_UUID_STR "a6ea299b-b288-489e-83ba-4a58ad088135"
#define ZMK_RHB_CONTROL_UUID_STR "022b3c7e-765b-420d-beff-89e660c12bcb"
#define ZMK_RHB_REPORT_UUID_STR "0c11887e-e6b3-4534-8a70-4fafef9ab796"

#define ZMK_RHB_SERVICE_UUID                                                                        \
    BT_UUID_128_ENCODE(0xa7b02d7f, 0x2ce9, 0x4229, 0xa5a3, 0xcc6fc3b5257d)
#define ZMK_RHB_CAPABILITIES_UUID                                                                   \
    BT_UUID_128_ENCODE(0xa6ea299b, 0xb288, 0x489e, 0x83ba, 0x4a58ad088135)
#define ZMK_RHB_CONTROL_UUID                                                                        \
    BT_UUID_128_ENCODE(0x022b3c7e, 0x765b, 0x420d, 0xbeff, 0x89e660c12bcb)
#define ZMK_RHB_REPORT_UUID                                                                         \
    BT_UUID_128_ENCODE(0x0c11887e, 0xe6b3, 0x4534, 0x8a70, 0x4fafef9ab796)

#define ZMK_RHB_COMMAND_ENTER 0x01
#define ZMK_RHB_COMMAND_RENEW 0x02
#define ZMK_RHB_COMMAND_EXIT 0x03
#define ZMK_RHB_COMMAND_GET_STATE 0x04
#define ZMK_RHB_RESPONSE_ACK 0x80
#define ZMK_RHB_RESPONSE_ERROR 0x81

#define ZMK_RHB_CONTROL_REQUEST_HEADER_LENGTH 12
#define ZMK_RHB_ENTER_REQUEST_LENGTH 14
#define ZMK_RHB_CONTROL_RESPONSE_LENGTH 16

#define ZMK_RHB_REPORT_TYPE_KEYBOARD 0x01
#define ZMK_RHB_REPORT_TYPE_CONSUMER 0x02
#define ZMK_RHB_REPORT_TYPE_ALL_RELEASED 0x03

#define ZMK_RHB_CAPABILITY_FLAG_CONTROL_SUPPORTED 0x01
#define ZMK_RHB_CAPABILITY_FLAG_FEASIBILITY_PROBE 0x80
#define ZMK_RHB_CAPABILITIES_LENGTH 12
#define ZMK_RHB_REPORT_HEADER_LENGTH 5
#define ZMK_RHB_PROBE_MAX_REPORT_FRAME_LENGTH 5
#define ZMK_RHB_V1_MAX_REPORT_FRAME_LENGTH 18
#define ZMK_RHB_KEYBOARD_MAX_PAYLOAD_LENGTH 8
#define ZMK_RHB_CONSUMER_MAX_PAYLOAD_LENGTH 13
#define ZMK_RHB_KEYBOARD_MAX_USAGES 6
#define ZMK_RHB_CONSUMER_MAX_USAGES 6

#define ZMK_RHB_LEASE_MIN_MS 1000
#define ZMK_RHB_LEASE_DEFAULT_MS 4000
#define ZMK_RHB_LEASE_MAX_MS 10000

#define ZMK_RHB_ERROR_NONE 0
#define ZMK_RHB_ERROR_MALFORMED 1
#define ZMK_RHB_ERROR_UNSUPPORTED_VERSION 2
#define ZMK_RHB_ERROR_REPORT_NOT_SUBSCRIBED 3
#define ZMK_RHB_ERROR_INVALID_NONCE 4
#define ZMK_RHB_ERROR_DUPLICATE_OR_OUT_OF_ORDER 5
#define ZMK_RHB_ERROR_BUSY 6
#define ZMK_RHB_ERROR_ENDPOINT_NOT_BLE 7
#define ZMK_RHB_ERROR_NOT_ENCRYPTED 8
#define ZMK_RHB_ERROR_UNSUPPORTED_REPORT_MODE 9
#define ZMK_RHB_ERROR_INTERNAL 10
