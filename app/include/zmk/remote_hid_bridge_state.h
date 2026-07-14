/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

enum zmk_rhb_mode {
    ZMK_RHB_MODE_NORMAL_HID = 0,
    ZMK_RHB_MODE_REMOTE_ACTIVE,
    ZMK_RHB_MODE_WAIT_FOR_NEUTRAL,
};

enum zmk_rhb_state_result {
    ZMK_RHB_STATE_OK = 0,
    ZMK_RHB_STATE_INVALID_NONCE,
    ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER,
    ZMK_RHB_STATE_BUSY,
};

struct zmk_rhb_session {
    enum zmk_rhb_mode mode;
    uint64_t nonce;
    uint16_t last_client_sequence;
    uint16_t accepted_lease_ms;
    bool has_client_sequence;
};

void zmk_rhb_session_init(struct zmk_rhb_session *session);

bool zmk_rhb_client_sequence_is_newer(uint16_t candidate, uint16_t previous);

uint16_t zmk_rhb_accept_lease(uint16_t requested, uint16_t minimum, uint16_t default_value,
                              uint16_t maximum);

enum zmk_rhb_state_result zmk_rhb_session_enter(struct zmk_rhb_session *session, uint64_t nonce,
                                                 uint16_t client_sequence,
                                                 uint16_t requested_lease_ms,
                                                 uint16_t minimum_lease_ms,
                                                 uint16_t default_lease_ms,
                                                 uint16_t maximum_lease_ms);

enum zmk_rhb_state_result zmk_rhb_session_renew(struct zmk_rhb_session *session, uint64_t nonce,
                                                 uint16_t client_sequence);

enum zmk_rhb_state_result zmk_rhb_session_exit(struct zmk_rhb_session *session, uint64_t nonce,
                                                uint16_t client_sequence);

enum zmk_rhb_state_result zmk_rhb_session_get_state(struct zmk_rhb_session *session,
                                                     uint64_t nonce, uint16_t client_sequence,
                                                     uint16_t *accepted_lease_ms,
                                                     uint64_t *active_nonce);

bool zmk_rhb_session_fail(struct zmk_rhb_session *session);

bool zmk_rhb_session_finish_wait_if_neutral(struct zmk_rhb_session *session, bool neutral);
