#ifndef APPERSO_CALLBACKS_H
#define APPERSO_CALLBACKS_H

/*
 * Client callback slots of the principal object.
 *
 * The object keeps one notification and one response callback per WMRIL
 * instance (two instances, one per radio). The callback shapes match
 * APPersoNotificationCallback (WMRIL index, notification kind, payload,
 * length) and APPersoResponseCallback (WMRIL index, request kind,
 * transaction, payload, length, HRESULT) of the QCDK APPerso.h. The slots
 * store them as integers so that one structure serves both callback types.
 *
 * None of these routines lock: the owner serializes slot changes against
 * dispatch (see apperso_owner.c).
 */

#include <stdint.h>

#include "apperso_status.h"

/* Number of WMRIL instances, and therefore of slots of each kind. */
#define APPERSO_WMRIL_COUNT             2

typedef void (*apperso_notification_fn)(uint32_t slot, uint32_t kind,
                                        void *payload, uint32_t length);

typedef void (*apperso_response_fn)(uint32_t slot, uint32_t kind, uint32_t token,
                                    void *payload, uint32_t length, uint32_t result);

typedef struct apperso_callback_state {
    uintptr_t notification[APPERSO_WMRIL_COUNT];    /* apperso_notification_fn */
    uintptr_t response[APPERSO_WMRIL_COUNT];        /* apperso_response_fn */
} apperso_callback_state;

void
apperso_callbacks_init(
    apperso_callback_state *state);

uint32_t
apperso_callbacks_register_notification(
    apperso_callback_state *state,
    uint32_t slot,
    uintptr_t callback);

uint32_t
apperso_callbacks_unregister_notification(
    apperso_callback_state *state,
    uint32_t slot);

uint32_t
apperso_callbacks_register_response(
    apperso_callback_state *state,
    uint32_t slot,
    uintptr_t callback);

int
apperso_callbacks_has_notification(
    const apperso_callback_state *state);

void
apperso_callbacks_notify(
    const apperso_callback_state *state,
    uint32_t slot,
    uint32_t kind,
    void *payload,
    uint32_t length);

void
apperso_callbacks_respond(
    const apperso_callback_state *state,
    uint32_t slot,
    uint32_t kind,
    uint32_t token,
    void *payload,
    uint32_t length,
    uint32_t result);

#endif
