#ifndef APPERSO_PROVIDER_H
#define APPERSO_PROVIDER_H

/*
 * QMI UIM card-status provider: the original state cache (0x24a50) together
 * with the modem client session that feeds it.
 */

#include "apperso_qmi_session.h"

/* A provisioning session needs re-validation (index 0..3). */
typedef void (*apperso_provider_change_fn)(void *context, uint32_t session);

/* The QMI client reported an error (for example QMI_SERVICE_ERR). */
typedef void (*apperso_provider_error_fn)(void *context, int32_t error);

typedef struct apperso_provider {
    CRITICAL_SECTION lock;                      /* guards status and status_present */
    apperso_qmi_card_status status;             /* last card status */
    apperso_qmi_session session;                /* modem client */
    apperso_provider_change_fn on_session_change;
    apperso_provider_error_fn on_qmi_error;
    void *callback_context;
    int status_present;                         /* original status-present flag */
} apperso_provider;

/*
 * The callbacks must queue work, not stop the session. Serialize start/stop
 * and keep the provider and QMI peer alive until stop succeeds.
 */
void
apperso_provider_init(
    apperso_provider *provider,
    void *context,
    apperso_provider_change_fn on_session_change,
    apperso_provider_error_fn on_qmi_error);

apperso_qmi_start_stage
apperso_provider_start(
    apperso_provider *provider,
    apperso_qmi *qmi,
    apperso_qmi_start_detail *detail,
    apperso_qmi_status_result *status_result,
    apperso_qmi_status_detail *status_detail);

int32_t
apperso_provider_stop(
    apperso_provider *provider);

void
apperso_provider_destroy(
    apperso_provider *provider);

/*
 * Original state-cache reset (0x24fb8): zero the status, mark the four
 * provisioning-session indices unused (0xffff) and mark the status present.
 */
void
apperso_provider_reset_status(
    apperso_provider *provider);

/*
 * Original client initialization only (0x228b4): notifier, client, error
 * callback and card-status event registration; no initial status read.
 */
apperso_qmi_start_stage
apperso_provider_start_session(
    apperso_provider *provider,
    apperso_qmi *qmi,
    apperso_qmi_start_detail *detail);

/*
 * Original initial status copy (0x24f08): QMI_UIM_GET_CARD_STATUS, then copy
 * the 0x4f4-byte status without transition processing. Returns the original
 * exception code (0 on success).
 */
uint32_t
apperso_provider_load_status(
    apperso_provider *provider);

/* Returns the original status-present flag with the copied status. */
int
apperso_provider_snapshot(
    apperso_provider *provider,
    apperso_qmi_card_status *status);

/* Reports every used provisioning session as changed (0x23eb0). */
void
apperso_provider_notify_all_sessions(
    apperso_provider *provider);

#endif
