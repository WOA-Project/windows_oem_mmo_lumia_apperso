/*
 * apperso_multisim.c - two-slot SIM identity build and NPETSEC validation.
 *
 * Recovered from the SIM-state work item: 0x1e3f4 builds the identity of
 * each card slot (application type, IMSI and the two group identifiers read
 * from the SIM), 0x1e1a4 submits both identities to
 * NPETSEC_ValidateMultiSim, which decides whether each SIM is allowed by
 * the SIM lock. The result policy that consumes the validation output is in
 * apperso_policy.c.
 */

#include "apperso_multisim.h"

#include <string.h>

typedef int32_t (__cdecl *validate_multisim_fn)(const void *identities, void *output);

/*
 * Serialized identity of one slot (26 bytes, unknown bytes 0xff):
 *
 *   +0   application (0 = SIM, 1 = USIM, 0xff = none)
 *   +1   EF IMSI (6F07), 9 bytes
 *   +10  EF GID1 (6F3E), 8 bytes
 *   +18  EF GID2 (6F3F), 8 bytes
 *
 * The application byte uses the APPERSO_QMI_PATH_* values, which are also
 * the directory selector of the file reads.
 */
#define IDENTITY_APPLICATION            0
#define IDENTITY_IMSI                   1
#define IDENTITY_GID1                   10
#define IDENTITY_GID2                   18

/*
 * NPETSEC_ValidateMultiSim output: each slot record announces the capacity
 * of its data field in a word the caller fills in before the call.
 */
#define VALIDATE_SLOT1_CAPACITY         0x80
#define VALIDATE_SLOT2_CAPACITY         0xf8
#define VALIDATE_RECORD_CAPACITY        0x70

/* Exception code of 0x22bbc for a read without file content. */
#define READ_MISSING_CODE               ERROR_NOT_FOUND         /* 0x490 */

/*
 * Routine Description:
 *
 *     Original 0x23048: application record addressed by an encoded
 *     (card << 8 | application) session index.
 *
 * Return Value:
 *
 *     Pointer into the status image, or NULL for an unused or out-of-range
 *     index.
 */
static const uint8_t *
find_application(
    const uint8_t *status,
    uint16_t encoded)
{
    uint32_t slot = CARD_STATUS_SESSION_CARD(encoded);
    uint32_t index = CARD_STATUS_SESSION_APP(encoded);
    uint32_t card;

    if (encoded == CARD_STATUS_SESSION_UNUSED ||
        slot >= CARD_STATUS_MAX_CARDS ||
        slot >= card_status_read_u32(status + CARD_STATUS_CARD_COUNT)) {

        return NULL;
    }

    card = CARD_STATUS_CARDS + slot * CARD_INFO_SIZE;

    if (index >= CARD_STATUS_MAX_APPS ||
        index >= card_status_read_u32(status + card + CARD_INFO_APP_COUNT)) {

        return NULL;
    }

    return status + card + CARD_INFO_APPS + index * APP_INFO_SIZE;
}

/*
 * Routine Description:
 *
 *     Original 0x2465c: provisioning session used for a card slot. The
 *     preferred session wins when it is on this card; otherwise the GW
 *     sessions are searched before the 1X ones (0, 2, 1, 3), first for an
 *     application waiting for the personalization check, then for any
 *     session on the card.
 *
 * Return Value:
 *
 *     Session index, or APPERSO_SESSION_INVALID.
 */
static int32_t
select_session(
    const uint8_t *status,
    uint32_t slot,
    int32_t preferred)
{
    static const uint32_t order[CARD_STATUS_SESSION_COUNT] = {
        UIM_SESSION_PRIMARY_GW,
        UIM_SESSION_SECONDARY_GW,
        UIM_SESSION_PRIMARY_1X,
        UIM_SESSION_SECONDARY_1X
    };
    uint32_t i;

    if (preferred >= 0 &&
        preferred < CARD_STATUS_SESSION_COUNT &&
        CARD_STATUS_SESSION_CARD((uint32_t)card_status_read_u16(
            status + CARD_STATUS_INDEX(preferred))) == slot) {

        return preferred;
    }

    for (i = 0; i < CARD_STATUS_SESSION_COUNT; ++i) {
        uint32_t index = order[i];
        uint16_t encoded = card_status_read_u16(status + CARD_STATUS_INDEX(index));
        const uint8_t *app = find_application(status, encoded);

        if (CARD_STATUS_SESSION_CARD((uint32_t)encoded) == slot &&
            app &&
            card_status_read_u32(app + APP_INFO_STATE) == UIM_APP_STATE_PERSO &&
            card_status_read_u32(app + APP_INFO_PERSO_STATE) == UIM_PERSO_STATE_READY) {

            return (int32_t)index;
        }
    }

    for (i = 0; i < CARD_STATUS_SESSION_COUNT; ++i) {
        if (CARD_STATUS_SESSION_CARD((uint32_t)card_status_read_u16(
                status + CARD_STATUS_INDEX(order[i]))) == slot) {

            return (int32_t)order[i];
        }
    }

    return APPERSO_SESSION_INVALID;
}

/*
 * Routine Description:
 *
 *     Original 0x1e3f4: builds the identity of one card slot. The SIM files
 *     are read only for a present card whose selected session is a GW
 *     session (0 or 2) with PIN1 verified or disabled - the files are not
 *     readable otherwise. Each read is attempted independently; a failed
 *     read leaves its field at 0xff.
 *
 * Arguments:
 *
 *     provider - Started provider (its QMI client performs the reads).
 *
 *     status - Card-status snapshot.
 *
 *     slot - Card slot (0 or 1).
 *
 *     preferred - Preferred session index, or a negative value.
 *
 *     identity - Receives the 26-byte identity.
 *
 *     selected - Receives the selected session or APPERSO_SESSION_INVALID.
 *
 *     reads, codes - Receive each read result and its exception code.
 */
static void
build_identity(
    apperso_provider *provider,
    const uint8_t *status,
    uint32_t slot,
    int32_t preferred,
    uint8_t *identity,
    int32_t *selected,
    apperso_qmi_status_result *reads,
    uint32_t *codes)
{
    static const uint16_t files[APPERSO_IDENTITY_FILE_COUNT] = {
        UIM_EF_IMSI, UIM_EF_GID1, UIM_EF_GID2
    };
    static const uint32_t offsets[APPERSO_IDENTITY_FILE_COUNT] = {
        IDENTITY_IMSI, IDENTITY_GID1, IDENTITY_GID2
    };
    static const uint32_t capacities[APPERSO_IDENTITY_FILE_COUNT] = {
        UIM_EF_IMSI_SIZE, UIM_EF_GID_SIZE, UIM_EF_GID_SIZE
    };
    uint32_t card, application, type, i, capacity;
    const uint8_t *app;
    apperso_qmi_status_detail detail;

    memset(identity, 0xff, APPERSO_IDENTITY_SIZE);
    *selected = APPERSO_SESSION_INVALID;

    for (i = 0; i < APPERSO_IDENTITY_FILE_COUNT; ++i) {
        reads[i] = APPERSO_QMI_STATUS_IGNORED;
        codes[i] = 0;
    }

    //
    // Only a present card gets a session and an application type.
    //

    if (slot >= card_status_read_u32(status + CARD_STATUS_CARD_COUNT) ||
        slot >= CARD_STATUS_MAX_CARDS) {

        return;
    }

    card = CARD_STATUS_CARDS + slot * CARD_INFO_SIZE;

    if (card_status_read_u32(status + card + CARD_INFO_STATE) != UIM_CARD_STATE_PRESENT) {
        return;
    }

    *selected = select_session(status, slot, preferred);
    if (*selected < 0 || *selected > UIM_SESSION_SECONDARY_1X) {
        return;
    }

    app = find_application(status, card_status_read_u16(status + CARD_STATUS_INDEX(*selected)));
    type = app ? card_status_read_u32(app + APP_INFO_TYPE) : 0;

    application = type == UIM_APP_TYPE_SIM  ? APPERSO_QMI_PATH_GSM :
                  type == UIM_APP_TYPE_USIM ? APPERSO_QMI_PATH_USIM :
                                              APPERSO_QMI_PATH_NONE;

    identity[IDENTITY_APPLICATION] = (uint8_t)application;

    //
    // The files are read on GW sessions only, and only once PIN1 no longer
    // blocks access.
    //

    if ((*selected != UIM_SESSION_PRIMARY_GW && *selected != UIM_SESSION_SECONDARY_GW) ||
        !app ||
        (card_status_read_u32(app + APP_INFO_PIN1_STATE) != UIM_PIN_STATE_ENABLED_VERIFIED &&
         card_status_read_u32(app + APP_INFO_PIN1_STATE) != UIM_PIN_STATE_DISABLED)) {

        return;
    }

    for (i = 0; i < APPERSO_IDENTITY_FILE_COUNT; ++i) {
        capacity = capacities[i];

        reads[i] = apperso_qmi_read_file(provider->session.qmi, provider->session.client,
                                         (uint32_t)*selected, application, files[i],
                                         identity + offsets[i], &capacity, &detail);

        /* 0x22bbc: 0 on success, the exception code otherwise. */
        codes[i] = apperso_qmi_exception_code(reads[i], &detail, READ_MISSING_CODE);
    }
}

/*
 * Routine Description:
 *
 *     Builds both slot identities and submits them to
 *     NPETSEC_ValidateMultiSim (0x1e3f4 for each slot, then 0x1e1a4).
 *
 * Arguments:
 *
 *     provider - Provider holding the card status and QMI client.
 *
 *     peer - Open NPETSEC wrapper.
 *
 *     preferred_session - Preferred session index, or a negative value.
 *
 *     result - Receives the identities, the 256-byte validation output,
 *              the selected sessions and each read result.
 *
 * Return Value:
 *
 *     NPETSEC last error after validation, REMOTE_NP_MISSING if the peer
 *     lacks the function, or ERROR_INVALID_PARAMETER.
 *
 * Locking:
 *
 *     Takes one provider snapshot for both identities (the original locks
 *     each lookup separately) and the peer lock exclusively for the
 *     validation call.
 */
uint32_t
apperso_multisim_validate(
    apperso_provider *provider,
    remote_npetsec *peer,
    int32_t preferred_session,
    apperso_multisim_result *result)
{
    apperso_qmi_card_status status;
    FARPROC function;
    const char *text;
    uint32_t length = VALIDATE_RECORD_CAPACITY, error;
    size_t i;

    /*
     * A missing QMI client only affects the file reads: like the original,
     * validation is still submitted with the unknown (0xff) identities.
     */
    if (!provider || !peer || !result) {
        return ERROR_INVALID_PARAMETER;
    }

    memset(result, 0, sizeof(*result));
    apperso_provider_snapshot(provider, &status);

    build_identity(provider, status.bytes, 0, preferred_session, result->identities,
                   &result->sessions[0], result->read_results[0], result->read_codes[0]);

    build_identity(provider, status.bytes, 1, preferred_session,
                   result->identities + APPERSO_IDENTITY_SIZE, &result->sessions[1],
                   result->read_results[1], result->read_codes[1]);

    /* Each output record announces its data capacity to NPETSEC. */
    memcpy(result->validation_output + VALIDATE_SLOT1_CAPACITY, &length, sizeof(length));
    memcpy(result->validation_output + VALIDATE_SLOT2_CAPACITY, &length, sizeof(length));

    AcquireSRWLockExclusive(&peer->lock);

    function = peer->initialized ? GetProcAddress(peer->module, "NPETSEC_ValidateMultiSim") :
                                   NULL;

    if (!function) {
        error = REMOTE_NP_MISSING;
        text = "Operation not supported by the current NPETSEC.DLL.";
    } else {
        /* Like every NPETSEC wrapper, use the last error, not the return. */
        (void)((validate_multisim_fn)function)(result->identities, result->validation_output);
        text = peer->last_error_str();
        error = (uint32_t)peer->last_error();
    }

    /* Record the error like every other NPETSEC wrapper call. */
    peer->error = (int32_t)error;

    for (i = 0; text && i < sizeof(peer->error_text) - 1 && text[i]; ++i) {
        peer->error_text[i] = text[i];
    }

    peer->error_text[i] = '\0';

    ReleaseSRWLockExclusive(&peer->lock);

    result->peer_error = error;

    return error;
}
