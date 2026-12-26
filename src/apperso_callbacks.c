/*
 * apperso_callbacks.c - notification and response callback slots.
 *
 * The principal object keeps two notification and two response callbacks,
 * one of each per WMRIL instance (original methods 0x1be80, 0x1bdcc,
 * 0x1be30 and 0x1bb68). The rules differ by kind:
 *
 *   notification  register needs an empty slot and a non-NULL callback;
 *                 unregister needs a populated slot.
 *   response      may be replaced or cleared (NULL) at any time.
 *
 * The caller serializes slot changes against dispatch; nothing here locks.
 */

#include "apperso_callbacks.h"

#include <string.h>

/*
 * Routine Description:
 *
 *     Clears every callback slot.
 *
 * Arguments:
 *
 *     state - Slots to clear.
 */
void
apperso_callbacks_init(
    apperso_callback_state *state)
{
    memset(state, 0, sizeof(*state));
}

/*
 * Routine Description:
 *
 *     Principal method +0x08 (0x1be80): installs the notification callback
 *     of a WMRIL instance. A slot accepts exactly one callback.
 *
 * Arguments:
 *
 *     state - Callback slots.
 *
 *     slot - WMRIL instance (0 or 1).
 *
 *     callback - apperso_notification_fn; must not be NULL.
 *
 * Return Value:
 *
 *     0, or APPERSO_E_INVALIDARG for a bad slot, a NULL callback or an
 *     occupied slot.
 */
uint32_t
apperso_callbacks_register_notification(
    apperso_callback_state *state,
    uint32_t slot,
    uintptr_t callback)
{
    if (!state || slot >= APPERSO_WMRIL_COUNT || !callback || state->notification[slot]) {
        return APPERSO_E_INVALIDARG;
    }

    state->notification[slot] = callback;

    return 0;
}

/*
 * Routine Description:
 *
 *     Principal method +0x10 (0x1bdcc): removes the notification callback
 *     of a WMRIL instance.
 *
 * Arguments:
 *
 *     state - Callback slots.
 *
 *     slot - WMRIL instance (0 or 1).
 *
 * Return Value:
 *
 *     0, or APPERSO_E_INVALIDARG for a bad or empty slot.
 */
uint32_t
apperso_callbacks_unregister_notification(
    apperso_callback_state *state,
    uint32_t slot)
{
    if (!state || slot >= APPERSO_WMRIL_COUNT || !state->notification[slot]) {
        return APPERSO_E_INVALIDARG;
    }

    state->notification[slot] = 0;

    return 0;
}

/*
 * Routine Description:
 *
 *     Principal method +0x0c (0x1be30): sets the response callback of a
 *     WMRIL instance. Unlike notifications, responses may be replaced or
 *     cleared (NULL) freely.
 *
 * Arguments:
 *
 *     state - Callback slots.
 *
 *     slot - WMRIL instance (0 or 1).
 *
 *     callback - apperso_response_fn, or 0 to clear the slot.
 *
 * Return Value:
 *
 *     0, or APPERSO_E_INVALIDARG for a bad slot.
 */
uint32_t
apperso_callbacks_register_response(
    apperso_callback_state *state,
    uint32_t slot,
    uintptr_t callback)
{
    if (!state || slot >= APPERSO_WMRIL_COUNT) {
        return APPERSO_E_INVALIDARG;
    }

    state->response[slot] = callback;

    return 0;
}

/*
 * Routine Description:
 *
 *     Principal method +0x24 (0x1bb68): tells whether any notification
 *     callback is registered. The exported singleton lives exactly as long
 *     as this is true; response callbacks do not keep it alive.
 *
 * Return Value:
 *
 *     Nonzero when either notification slot is populated.
 */
int
apperso_callbacks_has_notification(
    const apperso_callback_state *state)
{
    return state && (state->notification[0] || state->notification[1]);
}

/*
 * Routine Description:
 *
 *     Invokes the notification callback of a slot, if one is registered.
 *     The callback's return value, if any, is ignored as in the original.
 */
void
apperso_callbacks_notify(
    const apperso_callback_state *state,
    uint32_t slot,
    uint32_t kind,
    void *payload,
    uint32_t length)
{
    apperso_notification_fn callback;

    if (!state || slot >= APPERSO_WMRIL_COUNT || !state->notification[slot]) {
        return;
    }

    callback = (apperso_notification_fn)state->notification[slot];
    callback(slot, kind, payload, length);
}

/*
 * Routine Description:
 *
 *     Invokes the response callback of a slot, if one is registered.
 */
void
apperso_callbacks_respond(
    const apperso_callback_state *state,
    uint32_t slot,
    uint32_t kind,
    uint32_t token,
    void *payload,
    uint32_t length,
    uint32_t result)
{
    apperso_response_fn callback;

    if (!state || slot >= APPERSO_WMRIL_COUNT || !state->response[slot]) {
        return;
    }

    callback = (apperso_response_fn)state->response[slot];
    callback(slot, kind, token, payload, length, result);
}
