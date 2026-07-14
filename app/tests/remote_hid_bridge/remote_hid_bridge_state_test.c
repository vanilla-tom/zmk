/*
 * Copyright (c) 2026 The ZMK Contributors
 *
 * SPDX-License-Identifier: MIT
 */

#include <assert.h>
#include <stdint.h>

#include <zmk/remote_hid_bridge_state.h>

#define NONCE_A UINT64_C(0x0102030405060708)
#define NONCE_B UINT64_C(0x1112131415161718)

static struct zmk_rhb_session fresh_session(void) {
    struct zmk_rhb_session session;
    zmk_rhb_session_init(&session);
    return session;
}

static void test_default_and_lease_selection(void) {
    struct zmk_rhb_session session = fresh_session();
    assert(session.mode == ZMK_RHB_MODE_NORMAL_HID);
    assert(session.nonce == 0U);
    assert(zmk_rhb_accept_lease(0, 1000, 4000, 10000) == 4000);
    assert(zmk_rhb_accept_lease(500, 1000, 4000, 10000) == 1000);
    assert(zmk_rhb_accept_lease(12000, 1000, 4000, 10000) == 10000);
}

static void test_sequence_ordering(void) {
    assert(!zmk_rhb_client_sequence_is_newer(1, 1));
    assert(zmk_rhb_client_sequence_is_newer(2, 1));
    assert(zmk_rhb_client_sequence_is_newer(0, UINT16_MAX));
    assert(!zmk_rhb_client_sequence_is_newer(0x8001, 1));
}

static void test_enter_and_duplicate_enter(void) {
    struct zmk_rhb_session session = fresh_session();
    assert(zmk_rhb_session_enter(&session, 0, 10, 4000, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_INVALID_NONCE);
    assert(zmk_rhb_session_enter(&session, NONCE_A, 10, 0, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_OK);
    assert(session.mode == ZMK_RHB_MODE_REMOTE_ACTIVE);
    assert(session.accepted_lease_ms == 4000);
    assert(zmk_rhb_session_enter(&session, NONCE_A, 11, 4000, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER);
    assert(zmk_rhb_session_enter(&session, NONCE_B, 11, 4000, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_BUSY);
}

static void test_renew_nonce_and_ordering(void) {
    struct zmk_rhb_session session = fresh_session();
    assert(zmk_rhb_session_renew(&session, NONCE_A, 1) == ZMK_RHB_STATE_INVALID_NONCE);
    assert(zmk_rhb_session_enter(&session, NONCE_A, UINT16_MAX, 4000, 1000, 4000,
                                 10000) == ZMK_RHB_STATE_OK);
    assert(zmk_rhb_session_renew(&session, NONCE_B, 0) == ZMK_RHB_STATE_INVALID_NONCE);
    assert(zmk_rhb_session_renew(&session, NONCE_A, UINT16_MAX) ==
           ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER);
    assert(zmk_rhb_session_renew(&session, NONCE_A, 0) == ZMK_RHB_STATE_OK);
}

static void test_exit_and_wait_for_neutral(void) {
    struct zmk_rhb_session session = fresh_session();
    assert(zmk_rhb_session_enter(&session, NONCE_A, 1, 4000, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_OK);
    assert(zmk_rhb_session_exit(&session, NONCE_A, 2) == ZMK_RHB_STATE_OK);
    assert(session.mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL);
    assert(session.nonce == 0U);
    assert(!zmk_rhb_session_finish_wait_if_neutral(&session, false));
    assert(session.mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL);
    assert(zmk_rhb_session_finish_wait_if_neutral(&session, true));
    assert(session.mode == ZMK_RHB_MODE_NORMAL_HID);
}

static void test_timeout_or_disconnect(void) {
    struct zmk_rhb_session session = fresh_session();
    assert(!zmk_rhb_session_fail(&session));
    assert(zmk_rhb_session_enter(&session, NONCE_A, 1, 4000, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_OK);
    assert(zmk_rhb_session_fail(&session));
    assert(session.mode == ZMK_RHB_MODE_WAIT_FOR_NEUTRAL);
    assert(!zmk_rhb_session_fail(&session));
}

static void test_get_state(void) {
    struct zmk_rhb_session session = fresh_session();
    uint16_t lease = UINT16_MAX;
    uint64_t nonce = UINT64_MAX;

    assert(zmk_rhb_session_get_state(&session, 0, 7, &lease, &nonce) == ZMK_RHB_STATE_OK);
    assert(lease == 0U);
    assert(nonce == 0U);
    assert(zmk_rhb_session_get_state(&session, NONCE_A, 7, &lease, &nonce) ==
           ZMK_RHB_STATE_INVALID_NONCE);

    assert(zmk_rhb_session_enter(&session, NONCE_A, 7, 4000, 1000, 4000, 10000) ==
           ZMK_RHB_STATE_OK);
    assert(zmk_rhb_session_get_state(&session, NONCE_A, 8, &lease, &nonce) ==
           ZMK_RHB_STATE_OK);
    assert(lease == 4000U);
    assert(nonce == NONCE_A);
    assert(zmk_rhb_session_get_state(&session, NONCE_A, 8, &lease, &nonce) ==
           ZMK_RHB_STATE_DUPLICATE_OR_OUT_OF_ORDER);
}

int main(void) {
    test_default_and_lease_selection();
    test_sequence_ordering();
    test_enter_and_duplicate_enter();
    test_renew_nonce_and_ordering();
    test_exit_and_wait_for_neutral();
    test_timeout_or_disconnect();
    test_get_state();
    return 0;
}
