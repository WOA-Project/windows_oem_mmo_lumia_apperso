/*
 * apperso_provider.c - QMI UIM card-status provider (state cache).
 *
 * Owns the QMI session of the modem client and the last card status (the
 * original state cache 0x24a50). Every card-status indication is compared
 * with the cached status and the provisioning sessions that need a new
 * personalization decision are reported through the change callback:
 *
 *   - sessions whose application newly waits for the personalization
 *     check (0x23c04), or
 *   - when there is none, every used session after a card removal
 *     (0x23464).
 */

#include "apperso_provider.h"

#include <string.h>

/* Bytes of the four provisioning-session indices at the start of the status. */
#define SESSION_INDEX_BYTES             (CARD_STATUS_SESSION_COUNT * sizeof(uint16_t))

/* Original code for an absent card status value (0x54f). */
#define STATUS_MISSING_CODE             ERROR_INTERNAL_ERROR

/*
 * Routine Description:
 *
 *     Original 0x23c04 applied to every session: selects the sessions whose
 *     application entered the personalization check (application state 4,
 *     personalization state 2) between the old and the current status.
 *
 * Arguments:
 *
 *     old, current - Card-status images.
 *
 * Return Value:
 *
 *     Bit mask of sessions (bit n = session n).
 */
static uint32_t
perso_check_transitions(
    const uint8_t *old,
    const uint8_t *current)
{
    uint32_t index, mask = 0;

    for (index = 0; index < CARD_STATUS_SESSION_COUNT; ++index) {
        uint16_t encoded = card_status_read_u16(current + CARD_STATUS_INDEX(index));
        uint32_t slot = CARD_STATUS_SESSION_CARD(encoded), app = CARD_STATUS_SESSION_APP(encoded);
        uint32_t card, application;

        /* Both statuses must contain the addressed card... */
        if (encoded == CARD_STATUS_SESSION_UNUSED ||
            slot >= CARD_STATUS_MAX_CARDS ||
            slot >= card_status_read_u32(old + CARD_STATUS_CARD_COUNT) ||
            slot >= card_status_read_u32(current + CARD_STATUS_CARD_COUNT)) {

            continue;
        }

        /* ...and the addressed application. */
        card = CARD_STATUS_CARDS + slot * CARD_INFO_SIZE;

        if (app >= CARD_STATUS_MAX_APPS ||
            app >= card_status_read_u32(old + card + CARD_INFO_APP_COUNT) ||
            app >= card_status_read_u32(current + card + CARD_INFO_APP_COUNT)) {

            continue;
        }

        /* Waiting for the check now, but not before. */
        application = card + CARD_INFO_APPS + app * APP_INFO_SIZE;

        if (card_status_read_u32(current + application + APP_INFO_STATE) == UIM_APP_STATE_PERSO &&
            card_status_read_u32(current + application + APP_INFO_PERSO_STATE) == UIM_PERSO_STATE_READY &&
            (card_status_read_u32(old + application + APP_INFO_STATE) != UIM_APP_STATE_PERSO ||
             card_status_read_u32(old + application + APP_INFO_PERSO_STATE) != UIM_PERSO_STATE_READY)) {

            mask |= 1u << index;
        }
    }

    return mask;
}

/*
 * Routine Description:
 *
 *     Original 0x23464: tells whether a card present in the old status is
 *     absent in the current one.
 */
static uint32_t
card_was_removed(
    const uint8_t *old,
    const uint8_t *current)
{
    uint32_t i, old_count = card_status_read_u32(old + CARD_STATUS_CARD_COUNT);
    uint32_t new_count = card_status_read_u32(current + CARD_STATUS_CARD_COUNT);

    for (i = 0; i < CARD_STATUS_MAX_CARDS && i < old_count && i < new_count; ++i) {
        uint32_t offset = CARD_STATUS_CARDS + i * CARD_INFO_SIZE;

        if (card_status_read_u32(old + offset) == UIM_CARD_STATE_PRESENT &&
            card_status_read_u32(current + offset) == UIM_CARD_STATE_ABSENT) {

            return 1;
        }
    }

    return 0;
}

/*
 * Routine Description:
 *
 *     Card-status indication handler (QMI listener interface +4, 0x1bb1c,
 *     reached through the state cache at 0x24b44). Stores the new status
 *     and reports the selected sessions in index order.
 *
 * Locking:
 *
 *     The change callback runs under the provider lock; it must only queue
 *     work.
 */
static void
provider_on_card_status(
    void *context,
    const apperso_qmi_card_status *status)
{
    apperso_provider *provider = (apperso_provider *)context;
    uint32_t i, mask;

    EnterCriticalSection(&provider->lock);

    mask = perso_check_transitions(provider->status.bytes, status->bytes);

    /* After a removal every session still in use is re-evaluated. */
    if (!mask && card_was_removed(provider->status.bytes, status->bytes)) {
        for (i = 0; i < CARD_STATUS_SESSION_COUNT; ++i) {
            if (card_status_read_u16(status->bytes + CARD_STATUS_INDEX(i)) !=
                CARD_STATUS_SESSION_UNUSED) {

                mask |= 1u << i;
            }
        }
    }

    provider->status = *status;

    if (provider->on_session_change) {
        for (i = 0; i < CARD_STATUS_SESSION_COUNT; ++i) {
            if (mask & (1u << i)) {
                provider->on_session_change(provider->callback_context, i);
            }
        }
    }

    LeaveCriticalSection(&provider->lock);
}

/* QMI client error callback (original 0x1b9f0 path): forwarded unchanged. */
static void
provider_on_qmi_error(
    void *context,
    int32_t error)
{
    apperso_provider *provider = (apperso_provider *)context;

    if (provider->on_qmi_error) {
        provider->on_qmi_error(provider->callback_context, error);
    }
}

/*
 * Routine Description:
 *
 *     Initializes a stopped provider. The four session indices start unused
 *     and the status is flagged absent.
 *
 * Arguments:
 *
 *     context - Passed to both callbacks.
 *
 *     on_session_change - Session-change callback (may be NULL).
 *
 *     on_qmi_error - QMI error callback (may be NULL).
 */
void
apperso_provider_init(
    apperso_provider *provider,
    void *context,
    apperso_provider_change_fn on_session_change,
    apperso_provider_error_fn on_qmi_error)
{
    memset(provider, 0, sizeof(*provider));
    InitializeCriticalSection(&provider->lock);
    memset(provider->status.bytes, 0xff, SESSION_INDEX_BYTES);

    provider->callback_context = context;
    provider->on_session_change = on_session_change;
    provider->on_qmi_error = on_qmi_error;
}

/*
 * Routine Description:
 *
 *     Starts the QMI session and reads the initial card status. A failed
 *     status read stops the session again.
 *
 * Arguments:
 *
 *     qmi - Open QMI bridge that outlives the session.
 *
 *     detail - Receives the failing stage and its error.
 *
 *     status_result, status_detail - Result of the initial status read.
 *
 * Return Value:
 *
 *     APPERSO_QMI_START_OK or the failing stage.
 */
apperso_qmi_start_stage
apperso_provider_start(
    apperso_provider *provider,
    apperso_qmi *qmi,
    apperso_qmi_start_detail *detail,
    apperso_qmi_status_result *status_result,
    apperso_qmi_status_detail *status_detail)
{
    apperso_qmi_card_status initial;
    apperso_qmi_start_stage stage;

    if (!provider || !qmi || !detail || !status_result || !status_detail) {
        return APPERSO_QMI_START_ARGUMENT;
    }

    *status_result = APPERSO_QMI_STATUS_INVALID_ARGUMENT;

    stage = apperso_qmi_session_start(&provider->session, qmi, provider,
                                      provider_on_card_status, provider_on_qmi_error,
                                      detail);
    if (stage != APPERSO_QMI_START_OK) {
        return stage;
    }

    *status_result = apperso_qmi_get_card_status(qmi, provider->session.client, &initial,
                                                 status_detail);

    if (*status_result != APPERSO_QMI_STATUS_OK) {
        if (*status_result == APPERSO_QMI_STATUS_TRANSPORT_ERROR) {
            detail->error = status_detail->transport_error;
        } else if (*status_result == APPERSO_QMI_STATUS_SERVICE_ERROR) {
            detail->error = (int32_t)status_detail->service_error;
        } else {
            detail->error = STATUS_MISSING_CODE;
        }

        detail->release_error = apperso_qmi_session_stop(&provider->session);
        detail->stage = APPERSO_QMI_START_INITIAL_STATUS;

        return detail->stage;
    }

    EnterCriticalSection(&provider->lock);
    provider->status = initial;
    provider->status_present = 1;
    LeaveCriticalSection(&provider->lock);

    return APPERSO_QMI_START_OK;
}

/*
 * Routine Description:
 *
 *     Releases the QMI client (0x22020). A failed release keeps the session
 *     for a retry.
 *
 * Return Value:
 *
 *     qmi_client_release result, or -1 for a NULL provider.
 */
int32_t
apperso_provider_stop(
    apperso_provider *provider)
{
    return provider ? apperso_qmi_session_stop(&provider->session) : -1;
}

/* Deletes the lock of a provider whose session is stopped. */
void
apperso_provider_destroy(
    apperso_provider *provider)
{
    if (provider && !provider->session.qmi) {
        DeleteCriticalSection(&provider->lock);
    }
}

/*
 * Routine Description:
 *
 *     Copies the cached card status.
 *
 * Return Value:
 *
 *     The original status-present flag.
 */
int
apperso_provider_snapshot(
    apperso_provider *provider,
    apperso_qmi_card_status *status)
{
    int present;

    EnterCriticalSection(&provider->lock);
    *status = provider->status;
    present = provider->status_present;
    LeaveCriticalSection(&provider->lock);

    return present;
}

/*
 * Routine Description:
 *
 *     Original state-cache reset (0x24fb8): an empty status with every
 *     session unused, flagged present.
 */
void
apperso_provider_reset_status(
    apperso_provider *provider)
{
    EnterCriticalSection(&provider->lock);

    memset(provider->status.bytes, 0, sizeof(provider->status.bytes));
    memset(provider->status.bytes, 0xff, SESSION_INDEX_BYTES);
    provider->status_present = 1;

    LeaveCriticalSection(&provider->lock);
}

/*
 * Routine Description:
 *
 *     Original client initialization (0x228b4) without the initial status
 *     read: notifier, client, error callback and indication registration.
 *
 * Return Value:
 *
 *     APPERSO_QMI_START_OK or the failing stage.
 */
apperso_qmi_start_stage
apperso_provider_start_session(
    apperso_provider *provider,
    apperso_qmi *qmi,
    apperso_qmi_start_detail *detail)
{
    if (!provider || !qmi || !detail) {
        return APPERSO_QMI_START_ARGUMENT;
    }

    return apperso_qmi_session_start(&provider->session, qmi, provider,
                                     provider_on_card_status, provider_on_qmi_error,
                                     detail);
}

/*
 * Routine Description:
 *
 *     Original initial status copy (0x24f08): QMI_UIM_GET_CARD_STATUS into
 *     the cache without transition processing.
 *
 * Return Value:
 *
 *     0, or the code of the exception the original raises.
 */
uint32_t
apperso_provider_load_status(
    apperso_provider *provider)
{
    apperso_qmi_card_status initial;
    apperso_qmi_status_detail detail;
    apperso_qmi_status_result result;

    if (!provider || !provider->session.qmi || !provider->session.client) {
        return ERROR_INVALID_PARAMETER;
    }

    result = apperso_qmi_get_card_status(provider->session.qmi, provider->session.client,
                                         &initial, &detail);
    if (result != APPERSO_QMI_STATUS_OK) {
        return apperso_qmi_exception_code(result, &detail, STATUS_MISSING_CODE);
    }

    EnterCriticalSection(&provider->lock);
    provider->status = initial;
    provider->status_present = 1;
    LeaveCriticalSection(&provider->lock);

    return 0;
}

/*
 * Routine Description:
 *
 *     Original 0x23eb0: reports every used session through the change
 *     callback. Used when SIM-lock state changed outside the card (temporary
 *     unlock expiration, remote-unlock changes, reset to locked), so that
 *     every SIM is re-evaluated.
 *
 * Locking:
 *
 *     The callback runs under the provider lock.
 */
void
apperso_provider_notify_all_sessions(
    apperso_provider *provider)
{
    uint32_t i;

    EnterCriticalSection(&provider->lock);

    if (provider->on_session_change) {
        for (i = 0; i < CARD_STATUS_SESSION_COUNT; ++i) {
            if (card_status_read_u16(provider->status.bytes + CARD_STATUS_INDEX(i)) !=
                CARD_STATUS_SESSION_UNUSED) {

                provider->on_session_change(provider->callback_context, i);
            }
        }
    }

    LeaveCriticalSection(&provider->lock);
}
