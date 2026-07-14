/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include <zmk/remote_hid_bridge_state.h>

static void clear_session_values(struct zmk_rhb_session *session) {
    session->nonce = 0;
    session->last_client_sequence = 0;
    session->accepted_lease_ms = 0;
    session->has_client_sequence = false;
}

void zmk_rhb_session_init(struct zmk_rhb_session *session) {
    session->mode = ZMK_RHB_MODE_NORMAL_HID;
    clear_session_values(session);
}

bool zmk_rhb_client_sequence_is_newer(uint16_t candidate, uint16_t previous) {
    uint16_t distance = (uint16_t)(candidate - previous);
    return distance != 0U && distance < 0x8000U;
}

uint16_t zmk_rhb_accept_lease(uint16_t requested, uint16_t minimum, uint16_t default_value,
                              uint16_t maximum) {
    uint16_t accepted = requested == 0U ? default_value : requested;
    if (accepted < minimum) {
        return minimum;
    }
    if (accepted > maximum) {
        return maximum;
    }
    return accepted;
}

static enum zmk_rhb_state_result validate_active_command(struct zmk_rhb_session *session,
                                                          uint64_t nonce,
                                                          uint16_t client_sequence) {
    if (session->mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL) {
        return ZMK_RHB_STATE_BUSY;
    }
    if (session->mode != ZMK_RHB_MODE_REMOTE_ACTIVE || nonce == 0U ||
        nonce != session->nonce) {
        return ZMK_RHB_STATE_INVALID_NONCE;
    }
    if (!session->has_client_sequence ||
        !zmk_rhb_client_sequence_is_newer(client_sequence, session->last_client_sequence)) {
        return ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER;
    }
    return ZMK_RHB_STATE_OK;
}

enum zmk_rhb_state_result zmk_rhb_session_enter(struct zmk_rhb_session *session, uint64_t nonce,
                                                 uint16_t client_sequence,
                                                 uint16_t requested_lease_ms,
                                                 uint16_t minimum_lease_ms,
                                                 uint16_t default_lease_ms,
                                                 uint16_t maximum_lease_ms) {
    if (nonce == 0U) {
        return ZMK_RHB_STATE_INVALID_NONCE;
    }
    if (session->mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL) {
        return ZMK_RHB_STATE_BUSY;
    }
    if (session->mode == ZMK_RHB_MODE_REMOTE_ACTIVE) {
        return nonce == session->nonce ? ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER
                                       : ZMK_RHB_STATE_BUSY;
    }

    session->mode = ZMK_RHB_MODE_REMOTE_ACTIVE;
    session->nonce = nonce;
    session->last_client_sequence = client_sequence;
    session->accepted_lease_ms =
        zmk_rhb_accept_lease(requested_lease_ms, minimum_lease_ms, default_lease_ms,
                             maximum_lease_ms);
    session->has_client_sequence = true;
    return ZMK_RHB_STATE_OK;
}

enum zmk_rhb_state_result zmk_rhb_session_renew(struct zmk_rhb_session *session, uint64_t nonce,
                                                 uint16_t client_sequence) {
    enum zmk_rhb_state_result result =
        validate_active_command(session, nonce, client_sequence);
    if (result == ZMK_RHB_STATE_OK) {
        session->last_client_sequence = client_sequence;
    }
    return result;
}

enum zmk_rhb_state_result zmk_rhb_session_exit(struct zmk_rhb_session *session, uint64_t nonce,
                                                uint16_t client_sequence) {
    enum zmk_rhb_state_result result =
        validate_active_command(session, nonce, client_sequence);
    if (result != ZMK_RHB_STATE_OK) {
        return result;
    }

    session->mode = ZMK_RHB_MODE_WAIT_FOR_NEUTRAL;
    clear_session_values(session);
    return ZMK_RHB_STATE_OK;
}

enum zmk_rhb_state_result zmk_rhb_session_get_state(struct zmk_rhb_session *session,
                                                     uint64_t nonce, uint16_t client_sequence,
                                                     uint16_t *accepted_lease_ms,
                                                     uint64_t *active_nonce) {
    if (session->mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL) {
        return ZMK_RHB_STATE_BUSY;
    }
    if (session->mode == ZMK_RHB_MODE_NORMAL_HID) {
        if (nonce != 0U) {
            return ZMK_RHB_STATE_INVALID_NONCE;
        }
        *accepted_lease_ms = 0;
        *active_nonce = 0;
        return ZMK_RHB_STATE_OK;
    }

    enum zmk_rhb_state_result result =
        validate_active_command(session, nonce, client_sequence);
    if (result != ZMK_RHB_STATE_OK) {
        return result;
    }

    session->last_client_sequence = client_sequence;
    *accepted_lease_ms = session->accepted_lease_ms;
    *active_nonce = session->nonce;
    return ZMK_RHB_STATE_OK;
}

bool zmk_rhb_session_fail(struct zmk_rhb_session *session) {
    if (session->mode != ZMK_RHB_MODE_REMOTE_ACTIVE) {
        return false;
    }
    session->mode = ZMK_RHB_MODE_WAIT_FOR_NEUTRAL;
    clear_session_values(session);
    return true;
}

bool zmk_rhb_session_finish_wait_if_neutral(struct zmk_rhb_session *session, bool neutral) {
    if (session->mode != ZMK_RHB_MODE_WAIT_FOR_NEUTRAL || !neutral) {
        return false;
    }
    zmk_rhb_session_init(session);
    return true;
}
