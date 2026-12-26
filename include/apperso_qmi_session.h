#ifndef APPERSO_QMI_SESSION_H
#define APPERSO_QMI_SESSION_H

/*
 * QMI UIM client lifecycle (original modem client initialization 0x228b4
 * and release 0x22020).
 */

#include "apperso_qmi.h"

typedef void (*apperso_qmi_card_status_callback)(void *context,
                                                 const apperso_qmi_card_status *status);
typedef void (*apperso_qmi_error_callback)(void *context, int32_t error);

/* Native QCDK user-mode signal layout (qmi_cci_os_signal_type), not ARM32. */
typedef struct apperso_qmi_signal {
    HANDLE event;
    BOOLEAN timed_out;
} apperso_qmi_signal;

typedef struct apperso_qmi_session {
    apperso_qmi *qmi;               /* bridge that outlives the session */
    void *client;                   /* qmi_client_type of the UIM client */
    void *notifier;                 /* service notifier while waiting */
    apperso_qmi_signal signal;      /* OS parameters of the notifier */
    void *context;                  /* passed to both callbacks */
    apperso_qmi_card_status_callback card_callback;
    apperso_qmi_error_callback error_callback;
} apperso_qmi_session;

/* Step at which apperso_qmi_session_start failed. */
typedef enum apperso_qmi_start_stage {
    APPERSO_QMI_START_OK,
    APPERSO_QMI_START_ARGUMENT,
    APPERSO_QMI_START_NOTIFIER,             /* qmi_client_notifier_init */
    APPERSO_QMI_START_WAIT,                 /* service did not appear */
    APPERSO_QMI_START_DISCOVERY,            /* qmi_client_get_service_list */
    APPERSO_QMI_START_CLIENT,               /* qmi_client_init */
    APPERSO_QMI_START_ERROR_CALLBACK,       /* qmi_client_register_error_cb */
    APPERSO_QMI_START_REGISTRATION,         /* QMI_UIM_EVENT_REG */
    APPERSO_QMI_START_INITIAL_STATUS        /* QMI_UIM_GET_CARD_STATUS */
} apperso_qmi_start_stage;

typedef struct apperso_qmi_start_detail {
    apperso_qmi_start_stage stage;
    int32_t error;                          /* QMI or Win32 error of the stage */
    int32_t release_error;                  /* result of the cleanup release */
    apperso_qmi_status_detail registration; /* QMI_UIM_EVENT_REG details */
} apperso_qmi_start_detail;

/*
 * Zero-initialize before first use. Callbacks and context must remain valid
 * until stop succeeds; serialize start/stop and peer closure externally.
 * Never stop or destroy the session from one of its peer callbacks.
 * On failed release retain session, peer and callback storage. Retry only
 * if that peer guarantees the handle remains valid after release failure.
 */
apperso_qmi_start_stage
apperso_qmi_session_start(
    apperso_qmi_session *session,
    apperso_qmi *qmi,
    void *context,
    apperso_qmi_card_status_callback card_callback,
    apperso_qmi_error_callback error_callback,
    apperso_qmi_start_detail *detail);

int32_t
apperso_qmi_session_stop(
    apperso_qmi_session *session);

#endif
