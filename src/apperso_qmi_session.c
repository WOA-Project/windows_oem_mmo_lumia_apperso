/*
 * apperso_qmi_session.c - QMI UIM client lifecycle.
 *
 * Recovered from the inner modem client's initialization (0x228b4, with
 * notifier setup 0x21edc, client setup 0x21d50 and callback/event setup
 * 0x21d30) and release (0x22020). Start-up sequence:
 *
 *   1. create a notifier client and wait up to 3 s for the UIM service;
 *   2. discover the service instances (growing the list as reported);
 *   3. initialize the UIM client on the first instance with the
 *      card-status indication handler;
 *   4. register the client error callback;
 *   5. enable card-status indications (QMI_UIM_EVENT_REG).
 *
 * Any failure releases what was created so far.
 */

#include "apperso_qmi_session.h"
#include "apperso_qmi_service.h"

#include <stdlib.h>
#include <string.h>

/* qmi_service_info is opaque: five words in the QCDK user-mode headers. */
typedef struct apperso_qmi_service_info {
    uint32_t info[5];
} apperso_qmi_service_info;

/* UIM service object version used by the original (IDL 1.19, tool 4). */
#define UIM_IDL_MAJOR                   1
#define UIM_IDL_MINOR                   0x13
#define UIM_IDL_TOOL                    4

/* Wait for the UIM service to appear. */
#define SERVICE_WAIT_MS                 3000

/* Win32 codes the original reports for start failures. */
#define START_MISSING_CODE              ERROR_INTERNAL_ERROR    /* 0x54f */
#define START_TIMEOUT_CODE              ERROR_TIMEOUT           /* 0x5b4 */
#define START_NO_MEMORY_CODE            ERROR_NOT_ENOUGH_MEMORY /* 8 */

/*
 * Routine Description:
 *
 *     QMI indication callback (dispatcher 0x213c0): decodes card-status
 *     indications and forwards them to the session's card callback. Other
 *     indications and decode failures are ignored.
 */
static void __cdecl
session_on_indication(
    void *client,
    uint32_t id,
    void *wire,
    uint32_t length,
    void *context)
{
    apperso_qmi_session *session = (apperso_qmi_session *)context;
    apperso_qmi_card_status status;
    int32_t error;

    if (session &&
        session->card_callback &&
        apperso_qmi_decode_card_status_indication(session->qmi, client, id, wire, length,
                                                   &status, &error) == APPERSO_QMI_STATUS_OK) {

        session->card_callback(session->context, &status);
    }
}

/*
 * Routine Description:
 *
 *     QMI client error callback: forwards the error (for example
 *     QMI_SERVICE_ERR when the modem service went away).
 */
static void __cdecl
session_on_error(
    void *client,
    int32_t error,
    void *context)
{
    apperso_qmi_session *session = (apperso_qmi_session *)context;

    (void)client;

    if (session && session->error_callback) {
        session->error_callback(session->context, error);
    }
}

/*
 * Routine Description:
 *
 *     Releases the client and the notifier (original 0x22020). A failed
 *     release keeps the remaining handles for a retry.
 *
 * Return Value:
 *
 *     0, the qmi_client_release error, or -1 for a NULL session.
 */
int32_t
apperso_qmi_session_stop(
    apperso_qmi_session *session)
{
    int32_t result;

    if (!session) {
        return -1;
    }

    if (!session->qmi) {
        return 0;
    }

    if (session->client) {
        result = session->qmi->release_client(session->client);
        if (result) {
            return result;
        }

        session->client = NULL;
    }

    if (session->notifier) {
        result = session->qmi->release_client(session->notifier);
        if (result) {
            return result;
        }

        session->notifier = NULL;
    }

    memset(session, 0, sizeof(*session));

    return 0;
}

/*
 * Routine Description:
 *
 *     Original 0x228b4: starts the UIM client (see the file header for the
 *     sequence).
 *
 * Arguments:
 *
 *     session - Stopped session.
 *
 *     qmi - Open QMI bridge that outlives the session.
 *
 *     context - Passed to both callbacks.
 *
 *     card_callback - Receives decoded card-status indications.
 *
 *     error_callback - Receives QMI client errors.
 *
 *     detail - Receives the failing stage, its error and the release
 *              result of the cleanup.
 *
 * Return Value:
 *
 *     APPERSO_QMI_START_OK or the failing stage. Every failure stops the
 *     session again, except a failed notifier release, which leaves the
 *     notifier in place because it cannot be released safely.
 */
apperso_qmi_start_stage
apperso_qmi_session_start(
    apperso_qmi_session *session,
    apperso_qmi *qmi,
    void *context,
    apperso_qmi_card_status_callback card_callback,
    apperso_qmi_error_callback error_callback,
    apperso_qmi_start_detail *detail)
{
    apperso_qmi_service_info *list = NULL;
    void *service;
    uint32_t capacity = 1, entries, total;
    DWORD wait;
    int32_t result;
    apperso_qmi_start_stage stage;
    apperso_qmi_status_result registration_result;

    if (!session || !qmi || !detail || session->qmi ||
        !qmi->notifier_init || !qmi->get_list || !qmi->init_client ||
        !qmi->register_error || !qmi->send_sync || !qmi->decode ||
        !qmi->release_client) {

        return APPERSO_QMI_START_ARGUMENT;
    }

    memset(detail, 0, sizeof(*detail));
    memset(session, 0, sizeof(*session));

    session->qmi = qmi;
    session->context = context;
    session->card_callback = card_callback;
    session->error_callback = error_callback;

    service = (void *)apperso_qmi_service_object(UIM_IDL_MAJOR, UIM_IDL_MINOR, UIM_IDL_TOOL);

    //
    // 1. Wait for the service through a notifier client.
    //

    stage = APPERSO_QMI_START_NOTIFIER;

    result = qmi->notifier_init(service, &session->signal, &session->notifier);
    if (result) {
        goto fail;
    }

    if (!session->notifier) {
        result = START_MISSING_CODE;
        goto fail;
    }

    stage = APPERSO_QMI_START_WAIT;

    wait = WaitForSingleObject(session->signal.event, SERVICE_WAIT_MS);
    if (wait != WAIT_OBJECT_0) {
        if (wait == WAIT_TIMEOUT) {
            result = START_TIMEOUT_CODE;
        } else if (wait == WAIT_FAILED) {
            result = (int32_t)GetLastError();
        } else {
            result = START_MISSING_CODE;
        }

        goto fail;
    }

    result = qmi->release_client(session->notifier);
    if (result) {
        /* The notifier is kept: the session cannot be released safely. */
        detail->stage = stage;
        detail->error = result;
        detail->release_error = result;
        return stage;
    }

    session->notifier = NULL;

    //
    // 2. Discover the service instances. The peer reports the total count;
    //    when it exceeds the list capacity, retry with a larger list.
    //

    stage = APPERSO_QMI_START_DISCOVERY;

    for (;;) {
        if ((uint64_t)capacity * sizeof(*list) > (uint64_t)SIZE_MAX) {
            result = START_NO_MEMORY_CODE;
            goto fail;
        }

        list = (apperso_qmi_service_info *)malloc((size_t)capacity * sizeof(*list));
        if (!list) {
            result = START_NO_MEMORY_CODE;
            goto fail;
        }

        entries = capacity;
        total = 0;

        result = qmi->get_list(service, list, &entries, &total);
        if (result) {
            goto fail;
        }

        if (total <= entries) {
            break;
        }

        free(list);
        list = NULL;
        capacity = total;
    }

    if (!entries) {
        result = START_MISSING_CODE;
        goto fail;
    }

    //
    // 3. Initialize the client on the first instance, without OS parameters.
    //

    stage = APPERSO_QMI_START_CLIENT;

    result = qmi->init_client(list, service, session_on_indication, session, NULL,
                              &session->client);
    free(list);
    list = NULL;

    if (result) {
        goto fail;
    }

    if (!session->client) {
        result = START_MISSING_CODE;
        goto fail;
    }

    //
    // 4. Error callback.
    //

    stage = APPERSO_QMI_START_ERROR_CALLBACK;

    result = qmi->register_error(session->client, session_on_error, session);
    if (result) {
        goto fail;
    }

    //
    // 5. Enable card-status indications.
    //

    stage = APPERSO_QMI_START_REGISTRATION;

    registration_result = apperso_qmi_register_card_status_indications(
        qmi, session->client, &detail->registration);

    if (registration_result != APPERSO_QMI_STATUS_OK) {
        if (registration_result == APPERSO_QMI_STATUS_TRANSPORT_ERROR) {
            result = detail->registration.transport_error;
        } else if (registration_result == APPERSO_QMI_STATUS_SERVICE_ERROR) {
            result = (int32_t)detail->registration.service_error;
        } else {
            result = START_MISSING_CODE;
        }

        goto fail;
    }

    return APPERSO_QMI_START_OK;

fail:
    free(list);

    detail->stage = stage;
    detail->error = result;
    detail->release_error = apperso_qmi_session_stop(session);

    return stage;
}
