/*
 * apperso_policy.c - SIM personalization policy.
 *
 * The original keeps the QMI card status in a state cache object (0x24a50)
 * and evaluates it with small predicates; the work items 0x1e6ec (SIM state)
 * and 0x1d1a0 (check state) combine those predicates with the NPETSEC
 * multi-SIM validation and the QMI subscription/power transactions.
 *
 * Outcome of the SIM-state work item for each card slot:
 *
 *   SIM allowed       the session state becomes Pass, the modem is told
 *                     SUBSCRIPTION_OK and a Pass notification is sent.
 *   SIM rejected      once every card and session has settled, the session
 *                     state becomes Fail and a Fail notification is sent
 *                     (unless DPP item 7 disables failure reports);
 *                     before that the session is remembered as pending.
 *   already ready     a rejected SIM whose application is already ready is
 *                     power cycled so that the modem runs its check again.
 *
 * Each predicate takes its own provider snapshot, as each original accessor
 * takes the state cache lock separately.
 */

#include "apperso_policy.h"
#include "apperso_multisim.h"
#include "apperso_status.h"

#include <string.h>

/*
 * NPETSEC_ValidateMultiSim output (256 bytes): an overall result word, then
 * one record per card slot. A record starts with its "SIM allowed" word,
 * followed by the encrypted IMSI to pass to SUBSCRIPTION_OK.
 */
#define VALIDATE_OVERALL                0x00
#define VALIDATE_SLOT1                  0x0c
#define VALIDATE_SLOT2                  0x84
#define VALIDATE_RECORD_ALLOWED         0x00
#define VALIDATE_RECORD_DATA            0x04
#define VALIDATE_RECORD_LENGTH          0x74
#define VALIDATE_RECORD_DATA_MAX        0x70

/* DPP item 7, byte 1 bit 0 set: personalization failures are not reported. */
#define DPP_PERSO_FLAGS                 1
#define DPP_PERSO_REPORT_DISABLED       0x01

/* Card slot numbers as reported in notifications and the log (1-based). */
#define POLICY_SLOT_1                   1
#define POLICY_SLOT_2                   2

/* A card-status snapshot with its status-present flag. */
typedef struct status_view {
    apperso_qmi_card_status status;
    int valid;
} status_view;

/* Sessions waiting for a failure report (0x1dcf4 / 0x1dbf8). */
typedef struct pending_list {
    uint32_t count;
    struct {
        uint32_t slot;
        uint32_t session;
    } entry[2 * APPERSO_SESSION_COUNT];
} pending_list;

/* ------------------------------------------------------------------------ */
/* State-cache predicates                                                   */
/* ------------------------------------------------------------------------ */

/* Takes one locked snapshot of the card status and its present flag. */
static void
take_view(
    const apperso_policy_context *context,
    status_view *view)
{
    view->valid = apperso_provider_snapshot(context->provider, &view->status);
}

/* 0x232dc: provisioning-session index for a session type. */
static uint16_t
session_index(
    const status_view *view,
    int32_t session)
{
    if (session < 0 || session >= APPERSO_SESSION_COUNT) {
        return CARD_STATUS_SESSION_UNUSED;
    }

    return card_status_read_u16(view->status.bytes + CARD_STATUS_INDEX(session));
}

/* 0x23048: application record addressed by an encoded (card, app) index. */
static const uint8_t *
index_application(
    const status_view *view,
    uint16_t encoded)
{
    const uint8_t *bytes = view->status.bytes;
    uint32_t card = encoded >> 8, app = encoded & 0xff, offset;

    if (encoded == CARD_STATUS_SESSION_UNUSED || !view->valid) {
        return NULL;
    }

    if (card >= card_status_read_u32(bytes + CARD_STATUS_CARD_COUNT) ||
        card >= CARD_STATUS_MAX_CARDS) {

        return NULL;
    }

    offset = CARD_STATUS_CARDS + card * CARD_INFO_SIZE;

    if (app >= card_status_read_u32(bytes + offset + CARD_INFO_APP_COUNT) ||
        app >= CARD_STATUS_MAX_APPS) {

        return NULL;
    }

    return bytes + offset + CARD_INFO_APPS + app * APP_INFO_SIZE;
}

/* 0x2311c: application of a provisioning session (0x2445c range check). */
static const uint8_t *
session_application(
    const status_view *view,
    int32_t session)
{
    if (session < 0 || session >= APPERSO_SESSION_COUNT) {
        return NULL;
    }

    return index_application(view, session_index(view, session));
}

/* 0x249b8: the session's application is ready. */
static int
session_ready(
    const status_view *view,
    int32_t session)
{
    const uint8_t *app = session_application(view, session);

    return app && card_status_read_u32(app + APP_INFO_STATE) == UIM_APP_STATE_READY;
}

/* 0x2471c / 0x23868: the application waits for the personalization check. */
static int
app_waits_for_perso(
    const uint8_t *app)
{
    return app &&
           card_status_read_u32(app + APP_INFO_STATE) == UIM_APP_STATE_PERSO &&
           card_status_read_u32(app + APP_INFO_PERSO_STATE) == UIM_PERSO_STATE_READY;
}

/* 0x237ec: an unused session or a ready/perso-check application is settled. */
static int
index_settled(
    const status_view *view,
    uint16_t encoded)
{
    const uint8_t *app = index_application(view, encoded);

    if (!app) {
        return 1;
    }

    return card_status_read_u32(app + APP_INFO_STATE) == UIM_APP_STATE_READY ||
           app_waits_for_perso(app);
}

/* 0x2449c: all four provisioning sessions are settled. */
static int
all_sessions_settled(
    const status_view *view)
{
    int32_t session;

    if (!view->valid) {
        return 0;
    }

    for (session = 0; session < APPERSO_SESSION_COUNT; ++session) {
        if (!index_settled(view, session_index(view, session))) {
            return 0;
        }
    }

    return 1;
}

/*
 * 0x245bc (0x23690, 0x23528): every present card without a card error is
 * referenced by at least one provisioning session.
 */
static int
all_cards_have_session(
    const status_view *view)
{
    const uint8_t *bytes = view->status.bytes;
    uint32_t card, count;
    int32_t session;

    if (!view->valid) {
        return 1;
    }

    count = card_status_read_u32(bytes + CARD_STATUS_CARD_COUNT);

    for (card = 0; card < count && card < CARD_STATUS_MAX_CARDS; ++card) {
        const uint8_t *info = bytes + CARD_STATUS_CARDS + card * CARD_INFO_SIZE;
        int referenced = 0;

        if (card_status_read_u32(info + CARD_INFO_STATE) != UIM_CARD_STATE_PRESENT ||
            card_status_read_u32(info + CARD_INFO_ERROR_CODE) != 0) {

            continue;
        }

        for (session = 0; session < APPERSO_SESSION_COUNT; ++session) {
            if ((uint32_t)(session_index(view, session) >> 8) == card) {
                referenced = 1;
            }
        }

        if (!referenced) {
            return 0;
        }
    }

    return 1;
}

/* 0x24ccc: the 1X provisioning sessions (1 and 3). */
int
apperso_policy_is_1x_session(
    uint32_t session_type)
{
    return session_type == UIM_SESSION_PRIMARY_1X || session_type == UIM_SESSION_SECONDARY_1X;
}

/* ------------------------------------------------------------------------ */
/* Per-session check states                                                 */
/* ------------------------------------------------------------------------ */

/* Stores a per-session check state (state cache +0x18) under the lock. */
static void
set_session_state(
    const apperso_policy_context *context,
    int32_t session,
    uint32_t state)
{
    if (session < 0 || session >= APPERSO_SESSION_COUNT) {
        return;
    }

    EnterCriticalSection(context->lock);
    context->session_state[session] = state;
    LeaveCriticalSection(context->lock);
}

/* Reads a per-session check state; out-of-range sessions read as 0. */
static uint32_t
get_session_state(
    const apperso_policy_context *context,
    int32_t session)
{
    uint32_t state = 0;

    if (session < 0 || session >= APPERSO_SESSION_COUNT) {
        return 0;
    }

    EnterCriticalSection(context->lock);
    state = context->session_state[session];
    LeaveCriticalSection(context->lock);

    return state;
}

/* 0x24b14: every session returns to "not ready". */
void
apperso_policy_reset_sessions(
    const apperso_policy_context *context)
{
    int32_t session;

    EnterCriticalSection(context->lock);

    for (session = 0; session < APPERSO_SESSION_COUNT; ++session) {
        context->session_state[session] = APPERSO_SESSION_NOT_READY;
    }

    LeaveCriticalSection(context->lock);
}

/* ------------------------------------------------------------------------ */
/* Pending failure reports                                                  */
/* ------------------------------------------------------------------------ */

/* 0x1dcf4: remember (slot, session) once for a later failure report. */
static void
pending_add(
    pending_list *pending,
    uint32_t slot,
    uint32_t session)
{
    uint32_t i;

    for (i = 0; i < pending->count; ++i) {
        if (pending->entry[i].slot == slot && pending->entry[i].session == session) {
            return;
        }
    }

    if (pending->count < ARRAYSIZE(pending->entry)) {
        pending->entry[pending->count].slot = slot;
        pending->entry[pending->count].session = session;
        ++pending->count;
    }
}

/* 0x1dbf8: report every remembered session as failed, then forget them. */
static void
pending_flush(
    const apperso_policy_context *context,
    pending_list *pending)
{
    uint32_t i;

    for (i = 0; i < pending->count; ++i) {
        context->notify(context->notify_context, pending->entry[i].slot,
                        pending->entry[i].session, APPERSO_CHECK_FAIL,
                        UIM_PERSO_FEATURE_STATUS_GW_NETWORK);
    }

    pending->count = 0;
}

/* ------------------------------------------------------------------------ */
/* Modem actions                                                            */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     0x1ddcc: tells the modem the subscription may proceed. Failures are
 *     caught by the original: an ApPersoException yields its code, any
 *     other exception leaves 0x1f. Event 0x34 is written only after a
 *     successful transaction.
 *
 * Return Value:
 *
 *     0 or the exception code.
 */
static uint32_t
subscription_ok(
    const apperso_policy_context *context,
    uint32_t slot,
    int32_t session,
    const uint8_t *data,
    uint32_t length)
{
    apperso_qmi_status_detail detail;
    apperso_qmi_status_result result;

    /* The record holds at most 0x70 bytes; the original would read past it. */
    if (length > VALIDATE_RECORD_DATA_MAX) {
        return ERROR_INVALID_PARAMETER;
    }

    result = apperso_qmi_subscription_ok(context->provider->session.qmi,
                                         context->provider->session.client,
                                         (uint32_t)session, data, length, &detail);

    if (result != APPERSO_QMI_STATUS_OK) {
        if (result == APPERSO_QMI_STATUS_MALFORMED_RESPONSE) {
            return APPERSO_CATCH_ALL_CODE;
        }

        return apperso_qmi_exception_code(result, &detail, APPERSO_CATCH_ALL_CODE);
    }

    apperso_log3(context->logger, APPERSO_LOG_SUBSCRIPTION_OK, slot, (uint32_t)session, 0);

    return 0;
}

/*
 * Routine Description:
 *
 *     0x22090: powers the card down and up again so that the modem re-runs
 *     its personalization check.
 *
 * Return Value:
 *
 *     0 or the exception code of the failing transaction.
 */
static uint32_t
power_cycle(
    const apperso_policy_context *context,
    uint32_t slot)
{
    apperso_qmi_status_detail detail;
    apperso_qmi_status_result result;
    apperso_qmi *qmi = context->provider->session.qmi;
    void *client = context->provider->session.client;

    result = apperso_qmi_power_down(qmi, client, slot, &detail);
    if (result != APPERSO_QMI_STATUS_OK) {
        return apperso_qmi_exception_code(result, &detail, APPERSO_CATCH_ALL_CODE);
    }

    result = apperso_qmi_power_up(qmi, client, slot, &detail);
    if (result != APPERSO_QMI_STATUS_OK) {
        return apperso_qmi_exception_code(result, &detail, APPERSO_CATCH_ALL_CODE);
    }

    return 0;
}

/* ------------------------------------------------------------------------ */
/* SIM-state work item                                                      */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     0x1dec0: applies one validated slot record to a session that waits
 *     for the personalization check (or a 1X session).
 *
 *     An allowed SIM passes immediately. A rejected SIM is only reported
 *     once the whole card status has settled; until then it is remembered,
 *     so that a transient state does not produce a false failure.
 */
static void
apply_record(
    const apperso_policy_context *context,
    pending_list *pending,
    uint32_t slot,
    int32_t session,
    const uint8_t *record)
{
    status_view view;

    if (card_status_read_u32(record + VALIDATE_RECORD_ALLOWED) != 0) {
        set_session_state(context, session, APPERSO_SESSION_PASS);

        if (subscription_ok(context, slot, session, record + VALIDATE_RECORD_DATA,
                            card_status_read_u32(record + VALIDATE_RECORD_LENGTH)) == 0) {

            context->notify(context->notify_context, slot, (uint32_t)session,
                            APPERSO_CHECK_PASS, UIM_PERSO_FEATURE_STATUS_UNKNOWN);
        }

        return;
    }

    take_view(context, &view);

    if (!all_cards_have_session(&view) || !all_sessions_settled(&view)) {
        pending_add(pending, slot, (uint32_t)session);
        return;
    }

    if ((context->dpp[DPP_PERSO_FLAGS] & DPP_PERSO_REPORT_DISABLED) == 0) {
        set_session_state(context, session, APPERSO_SESSION_FAIL);
        pending_add(pending, slot, (uint32_t)session);
        pending_flush(context, pending);
    }
}

/*
 * Routine Description:
 *
 *     0x1e030: routes one slot's validation record. A session waiting for
 *     the personalization check, and every 1X session, is decided by
 *     apply_record; a rejected SIM whose application is already ready is
 *     power cycled.
 *
 * Return Value:
 *
 *     0, or the code of a QMI failure that ends the work item.
 */
static uint32_t
route_record(
    const apperso_policy_context *context,
    pending_list *pending,
    uint32_t slot,
    int32_t session,
    const uint8_t *record)
{
    status_view view;

    if (session < 0 || session >= APPERSO_SESSION_COUNT) {
        return 0;
    }

    take_view(context, &view);

    if (!app_waits_for_perso(session_application(&view, session)) &&
        !apperso_policy_is_1x_session((uint32_t)session)) {

        if (session_ready(&view, session) &&
            card_status_read_u32(record + VALIDATE_RECORD_ALLOWED) == 0) {

            return power_cycle(context, slot);
        }

        return 0;
    }

    apply_record(context, pending, slot, session, record);

    return 0;
}

/*
 * Routine Description:
 *
 *     SIM-state work item 0x1e6ec: validates both SIM identities through
 *     NPETSEC (events 0x30..0x33), then routes the slot records of the
 *     validation output (0x1e030 for slot 1 at +0x0c and slot 2 at +0x84).
 *
 * Arguments:
 *
 *     preferred_session - Session whose change queued the work, or a
 *                         negative value.
 *
 * Return Value:
 *
 *     0, or the code of the original exception that abandoned the item.
 */
uint32_t
apperso_policy_run_sim_state(
    const apperso_policy_context *context,
    int32_t preferred_session)
{
    apperso_multisim_result result;
    pending_list pending;
    uint32_t slot, code;
    const uint8_t *output;

    memset(&pending, 0, sizeof(pending));

    (void)apperso_multisim_validate(context->provider, context->peer, preferred_session,
                                    &result);

    /* Events 0x30/0x31 of the two identity builds (0x1e3f4, 0x22e50). */
    for (slot = 0; slot < APPERSO_SLOT_COUNT; ++slot) {
        int32_t session = result.sessions[slot];

        if (session < 0 || session >= APPERSO_SESSION_COUNT) {
            continue;
        }

        apperso_log3(context->logger, APPERSO_LOG_SIM_IDENTITY, slot + 1, (uint32_t)session,
                     result.identities[slot * APPERSO_IDENTITY_SIZE]);

        if (result.read_results[slot][0] != APPERSO_QMI_STATUS_IGNORED) {
            apperso_log4(context->logger, APPERSO_LOG_SIM_FILES, (uint32_t)session,
                         result.read_codes[slot][0], result.read_codes[slot][1],
                         result.read_codes[slot][2]);
        }
    }

    output = result.validation_output;

    apperso_log4(context->logger, APPERSO_LOG_VALIDATE, result.peer_error,
                 card_status_read_u32(output + 0), card_status_read_u32(output + 4),
                 card_status_read_u32(output + 8));

    /* Nothing is decided when NPETSEC failed or rejected the request. */
    if (result.peer_error != 0 || card_status_read_u32(output + VALIDATE_OVERALL) != 0) {
        return 0;
    }

    apperso_log2(context->logger, APPERSO_LOG_VALIDATE_SLOTS,
                 card_status_read_u32(output + VALIDATE_SLOT1),
                 card_status_read_u32(output + VALIDATE_SLOT2));

    code = route_record(context, &pending, POLICY_SLOT_1, result.sessions[0],
                        output + VALIDATE_SLOT1);
    if (code) {
        return code;
    }

    return route_record(context, &pending, POLICY_SLOT_2, result.sessions[1],
                        output + VALIDATE_SLOT2);
}

/* ------------------------------------------------------------------------ */
/* Check-state work item                                                    */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Check-state work item 0x1d1a0: Pass when the session application is
 *     ready or the cached state is Pass, Fail (feature GW network) when the
 *     cached state is Fail, otherwise NotReady (feature unknown).
 */
void
apperso_policy_check_state(
    const apperso_policy_context *context,
    DWORD wmril_index,
    uint32_t slot,
    uint32_t session_type,
    apperso_check_state *result)
{
    status_view view;
    uint32_t state;

    result->wmril_index = wmril_index;
    result->slot = slot;
    result->session_type = session_type;

    take_view(context, &view);
    state = get_session_state(context, (int32_t)session_type);

    if (session_ready(&view, (int32_t)session_type) || state == APPERSO_SESSION_PASS) {
        result->state = APPERSO_CHECK_PASS;
        result->feature = UIM_PERSO_FEATURE_STATUS_UNKNOWN;
    } else if (state == APPERSO_SESSION_FAIL) {
        result->state = APPERSO_CHECK_FAIL;
        result->feature = UIM_PERSO_FEATURE_STATUS_GW_NETWORK;
    } else {
        result->state = APPERSO_CHECK_NOT_READY;
        result->feature = UIM_PERSO_FEATURE_STATUS_UNKNOWN;
    }
}

/* 0x24d0c: sessions whose application waits for the personalization check. */
uint32_t
apperso_policy_get_perso_check_sessions(
    apperso_provider *provider,
    uint32_t sessions[APPERSO_SESSION_COUNT])
{
    status_view view;
    uint32_t count = 0;
    int32_t session;

    view.valid = apperso_provider_snapshot(provider, &view.status);
    if (!view.valid) {
        return 0;
    }

    for (session = 0; session < APPERSO_SESSION_COUNT; ++session) {
        if (app_waits_for_perso(index_application(&view, session_index(&view, session)))) {
            sessions[count++] = (uint32_t)session;
        }
    }

    return count;
}
