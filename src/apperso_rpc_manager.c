/*
 * apperso_rpc_manager.c - server managers of the apperso RPC interface.
 *
 * The original RPC component (0x13218) serves nine procedures to local
 * clients (the SIM-lock settings and remote-unlock services). Each manager
 * validates its arguments, then works on the dependencies attached by the
 * owner: the NPETSEC wrapper, the started QMI provider and the expiration
 * owner. Procedure numbers and NDR layouts are fixed by rpc\apperso_rpc.idl;
 * the procedure names are recovery names.
 *
 *   0  apperso_rpc_read_imeis                 0x16f84 / 0x15118 / 0x15cd8
 *   1  apperso_rpc_read_sim_identity          0x17098 / 0x151d0
 *   2  apperso_rpc_get_simlock_state          0x171a0 / 0x1545c
 *   3  apperso_rpc_get_unlock_end_time
 *   4  apperso_rpc_get_unlock_request
 *   5  apperso_rpc_process_unlock_response
 *   6  apperso_rpc_apply_unlock_changes
 *   7  apperso_rpc_notify_before_expiration   0x15b30
 *   8  apperso_rpc_reset_to_locked            0x17794 / 0x15c18
 *
 * Every manager returns a Win32 error or the NPETSEC last error as its
 * error_status_t.
 *
 * Locking: the attached dependencies are guarded by manager_lock; managers
 * hold it shared for the whole call, attach/detach take it exclusively, so
 * detaching waits for in-flight calls before the owner closes a dependency.
 */

#include "apperso_rpc_manager.h"
#include "apperso_rpc.h"

#include <stddef.h>
#include <string.h>

static SRWLOCK manager_lock = SRWLOCK_INIT;
static remote_npetsec *manager_peer;
static apperso_provider *manager_provider;
static apperso_expiration *manager_expiration;

/* Observed NPETSEC call shapes of the remote-unlock functions. */
typedef int32_t (__cdecl *np_get_end_time_fn)(void *times);
typedef int32_t (__cdecl *np_get_request_fn)(uint32_t kind, void *buffer, uint32_t *length);
typedef int32_t (__cdecl *np_process_response_fn)(const void *input, uint32_t input_length,
                                                  void *output, uint32_t *output_length);
typedef int32_t (__cdecl *np_read_imei_fn)(uint32_t slot, void *raw);
typedef int32_t (__cdecl *np_apply_changes_fn)(uint32_t changes);
typedef int32_t (__cdecl *np_reset_locked_fn)(void);

/* NPETSEC operations reached through call_peer (index into its name table). */
typedef enum peer_operation {
    PEER_GET_END_TIME,
    PEER_GET_REQUEST,
    PEER_PROCESS_RESPONSE,
    PEER_READ_IMEI,
    PEER_APPLY_CHANGES,
    PEER_RESET_LOCKED
} peer_operation;

/* Text recorded when NPETSEC lacks a function (as the original wrappers). */
#define NP_MISSING_TEXT                 "Operation not supported by the current NPETSEC.DLL."

/* Maximum remote-unlock request/response buffer (IDL size_is(4096)). */
#define RPC_BUFFER_MAX                  4096

/* IMEI slots read by procedure 0. */
#define IMEI_SLOT_1                     0
#define IMEI_SLOT_2                     1

/* Raw IMEI: 8 BCD bytes; the first carries only the high nibble digit. */
#define IMEI_RAW_SIZE                   8

/* SIM identity record: IMSI digits and group identifier bytes. */
#define RECORD_IMSI_DIGITS              15
#define RECORD_GID_SIZE                 8

C_ASSERT(sizeof(apperso_rpc_sim_identity) == 35);
C_ASSERT(offsetof(apperso_rpc_sim_identity, imsi) == 2);
C_ASSERT(offsetof(apperso_rpc_sim_identity, gid1_length) == 17);
C_ASSERT(offsetof(apperso_rpc_sim_identity, gid2_length) == 26);

/* NPETSEC_GetSimlockStatus record (48 bytes). */
#define STATUS_RECORD_SIZE              48
#define STATUS_RECORD_ERROR             4       /* nonzero: status unavailable */
#define STATUS_RECORD_STATE             44      /* SIM-lock state 0..2 */
#define STATUS_STATE_MAX                2

/* ------------------------------------------------------------------------ */
/* NPETSEC helpers                                                          */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Calls one NPETSEC remote-unlock function under the peer lock and
 *     records its last error, like every NPETSEC wrapper call. The direct
 *     return of the peer function is ignored, as in the original.
 *
 * Arguments:
 *
 *     peer - Attached NPETSEC wrapper.
 *
 *     operation - Function to call.
 *
 *     selector - Request kind, IMEI slot or change mask.
 *
 *     input, input_length - Remote-unlock response blob.
 *
 *     output - Output buffer of the operation.
 *
 *     output_length - In: capacity, out: bytes produced (32-bit on the
 *                     NPETSEC side).
 *
 *     missing - Optionally receives whether the function is absent.
 *
 * Return Value:
 *
 *     NPETSEC last error, or REMOTE_NP_MISSING.
 */
static uint32_t
call_peer(
    remote_npetsec *peer,
    peer_operation operation,
    uint32_t selector,
    const void *input,
    uint32_t input_length,
    void *output,
    long *output_length,
    int *missing)
{
    static const char *names[] = {
        "NPETSEC_SimlockGetTemporaryUnlockEndTime",
        "NPETSEC_SimlockGetRemoteUnlockRequest",
        "NPETSEC_SimlockProcessRemoteUnlockResponse",
        "NPETSEC_ReadImeiRawEx",
        "NPETSEC_SimlockApplyRemoteUnlockChanges",
        "NPETSEC_SimlockResetToLocked"
    };
    FARPROC function = NULL;
    const char *text;
    size_t i;
    uint32_t result;
    uint32_t native_length = 0;

    AcquireSRWLockExclusive(&peer->lock);

    if (peer->initialized) {
        function = GetProcAddress(peer->module, names[operation]);
    }

    if (missing != NULL) {
        *missing = function == NULL;
    }

    if (function == NULL) {
        peer->error = (int32_t)REMOTE_NP_MISSING;
        text = NP_MISSING_TEXT;
        result = REMOTE_NP_MISSING;
    } else {
        /* RPC lengths are long; NPETSEC takes a 32-bit length. */
        if (output_length != NULL) {
            memcpy(&native_length, output_length, sizeof(native_length));
        }

        if (operation == PEER_PROCESS_RESPONSE) {
            (void)((np_process_response_fn)function)(input, input_length, output,
                                                     &native_length);
        } else if (operation == PEER_GET_REQUEST) {
            (void)((np_get_request_fn)function)(selector, output, &native_length);
        } else if (operation == PEER_READ_IMEI) {
            (void)((np_read_imei_fn)function)(selector, output);
        } else if (operation == PEER_APPLY_CHANGES) {
            (void)((np_apply_changes_fn)function)(selector);
        } else if (operation == PEER_RESET_LOCKED) {
            (void)((np_reset_locked_fn)function)();
        } else {
            (void)((np_get_end_time_fn)function)(output);
        }

        if (output_length != NULL) {
            memcpy(output_length, &native_length, sizeof(native_length));
        }

        text = peer->last_error_str();
        peer->error = peer->last_error();
        result = (uint32_t)peer->error;
    }

    for (i = 0; text && i < sizeof(peer->error_text) - 1 && text[i]; ++i) {
        peer->error_text[i] = text[i];
    }

    peer->error_text[i] = '\0';

    ReleaseSRWLockExclusive(&peer->lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Reads the raw IMEI of a slot and converts it to ASCII digits. A failed
 *     or all-zero read yields an empty string, as in the original.
 *
 *     The raw value is swapped BCD: low nibble first, except in the first
 *     byte, whose low nibble is the type nibble and is skipped. The loop
 *     checks the capacity once per byte, so like the original it can write
 *     one digit more than a small even capacity (the RPC arrays are always
 *     16 bytes, which never triggers this).
 *
 * Arguments:
 *
 *     slot - IMEI slot (0 or 1).
 *
 *     output, length - In: buffer and capacity; out: digits written.
 *
 * Return Value:
 *
 *     0, or REMOTE_NP_MISSING when NPETSEC lacks the function.
 */
static uint32_t
read_imei(
    remote_npetsec *peer,
    uint32_t slot,
    unsigned char *output,
    long *length)
{
    uint8_t raw[IMEI_RAW_SIZE] = { 0 };
    uint32_t result;
    long count = 0, capacity = *length;
    unsigned i;
    int missing = 0, nonzero = 0;

    result = call_peer(peer, PEER_READ_IMEI, slot, NULL, 0, raw, NULL, &missing);
    if (missing) {
        return result;
    }

    for (i = 0; i < sizeof(raw); ++i) {
        nonzero |= raw[i];
    }

    if (result == 0 && nonzero) {
        for (i = 0; i < sizeof(raw) && count < capacity; ++i) {
            if (i != 0) {
                output[count++] = (unsigned char)((raw[i] & 15) + '0');
            }

            output[count++] = (unsigned char)((raw[i] >> 4) + '0');
        }
    }

    *length = count;

    return 0;
}

/* ------------------------------------------------------------------------ */
/* SIM identity (procedure 1)                                               */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Reads one SIM elementary file through the provider's QMI client.
 *
 * Return Value:
 *
 *     0 or the Win32 code the original raises for the failure.
 */
static error_status_t
read_card_file(
    apperso_provider *provider,
    uint32_t session,
    uint32_t application,
    uint16_t file,
    uint8_t *buffer,
    uint32_t *length)
{
    apperso_qmi_status_detail detail;
    apperso_qmi_status_result status = apperso_qmi_read_file(
        provider->session.qmi, provider->session.client, session, application,
        file, buffer, length, &detail);

    switch (status) {
    case APPERSO_QMI_STATUS_OK:
        return 0;

    case APPERSO_QMI_STATUS_TRANSPORT_ERROR:
        return (error_status_t)detail.transport_error;

    case APPERSO_QMI_STATUS_SERVICE_ERROR:
        return detail.service_error;

    case APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING:
        return ERROR_NOT_FOUND;

    case APPERSO_QMI_STATUS_INVALID_APPLICATION:
        return ERROR_UNSUPPORTED_TYPE;

    case APPERSO_QMI_STATUS_INVALID_ARGUMENT:
        return ERROR_INVALID_PARAMETER;

    default:
        return ERROR_INTERNAL_ERROR;
    }
}

/*
 * Routine Description:
 *
 *     Finds the first provisioning session (in index order) on a card slot.
 *
 * Return Value:
 *
 *     Session index, or CARD_STATUS_SESSION_COUNT when the card has none.
 */
static uint32_t
first_card_session(
    const apperso_qmi_card_status *status,
    uint32_t slot)
{
    uint32_t index;

    for (index = 0; index < CARD_STATUS_SESSION_COUNT; ++index) {
        if (CARD_STATUS_SESSION_CARD((uint32_t)card_status_read_u16(
                status->bytes + CARD_STATUS_INDEX(index))) == slot) {

            break;
        }
    }

    return index;
}

/*
 * Routine Description:
 *
 *     Selects the directory of the session's application: the GSM
 *     directory for a SIM, the ADF for a USIM. Anything else (including an
 *     out-of-range application) yields APPERSO_QMI_PATH_NONE, which makes
 *     the file reads fail with ERROR_UNSUPPORTED_TYPE.
 */
static uint32_t
session_file_path(
    const apperso_qmi_card_status *status,
    uint32_t slot,
    uint32_t session)
{
    uint32_t encoded = card_status_read_u16(status->bytes + CARD_STATUS_INDEX(session));
    uint32_t app = CARD_STATUS_SESSION_APP(encoded);
    uint32_t offset = CARD_STATUS_CARDS + slot * CARD_INFO_SIZE;
    uint32_t type;

    if (app >= CARD_STATUS_MAX_APPS ||
        app >= card_status_read_u32(status->bytes + offset + CARD_INFO_APP_COUNT)) {

        return APPERSO_QMI_PATH_NONE;
    }

    type = card_status_read_u32(status->bytes + offset + CARD_INFO_APPS + app * APP_INFO_SIZE);

    if (type == UIM_APP_TYPE_SIM) {
        return APPERSO_QMI_PATH_GSM;
    }

    if (type == UIM_APP_TYPE_USIM) {
        return APPERSO_QMI_PATH_USIM;
    }

    return APPERSO_QMI_PATH_NONE;
}

/*
 * Routine Description:
 *
 *     Converts EF IMSI to 15 ASCII digits (record helper of 0x151d0).
 *
 *     EF IMSI is a length byte followed by swapped BCD whose first nibble is
 *     the parity/type nibble. The original repacks the bytes so that each
 *     holds two consecutive digits, then emits high and low nibbles. When
 *     the length byte does not match the read size the digits stay zero.
 *     The original reads one byte past its nine-byte buffer for the last
 *     digit; the port substitutes zero.
 *
 * Arguments:
 *
 *     raw, length - EF IMSI content and the number of bytes read.
 *
 *     imsi - Receives 15 ASCII digits.
 */
static void
format_imsi(
    const uint8_t raw[UIM_EF_IMSI_SIZE],
    uint32_t length,
    uint8_t imsi[RECORD_IMSI_DIGITS])
{
    uint8_t digits[UIM_EF_IMSI_SIZE] = {0};
    uint32_t digit_count = UIM_EF_IMSI_SIZE, i, out;

    if (length && raw[0] == length - 1) {
        digit_count = length - 1;

        for (i = 0; i < digit_count; ++i) {
            digits[i] = (uint8_t)((raw[i + 1] & 0xf0) |
                                  (i + 2 < UIM_EF_IMSI_SIZE ? raw[i + 2] & 0x0f : 0));
        }
    }

    out = 0;

    for (i = 0; i < digit_count && out < RECORD_IMSI_DIGITS; ++i) {
        imsi[out++] = (uint8_t)(digits[i] >> 4);

        if (out < RECORD_IMSI_DIGITS) {
            imsi[out++] = (uint8_t)(digits[i] & 0x0f);
        }
    }

    for (i = 0; i < RECORD_IMSI_DIGITS; ++i) {
        imsi[i] = (uint8_t)(imsi[i] + '0');
    }
}

/*
 * Routine Description:
 *
 *     Reads a group identifier into its length-prefixed record field. On a
 *     failed read the length stays at 8, as in the original, which leaves
 *     the partially filled record behind.
 */
static error_status_t
read_group_identifier(
    apperso_provider *provider,
    uint32_t session,
    uint32_t application,
    uint16_t file,
    unsigned char *length_field,
    unsigned char *data)
{
    uint32_t length = RECORD_GID_SIZE;
    error_status_t result;

    *length_field = RECORD_GID_SIZE;

    result = read_card_file(provider, session, application, file, data, &length);
    if (result) {
        return result;
    }

    *length_field = (unsigned char)length;

    return 0;
}

/*
 * Routine Description:
 *
 *     Builds the SIM identity record of a card slot (0x151d0): presence,
 *     IMSI as 15 ASCII digits and both group identifiers.
 *
 * Arguments:
 *
 *     provider - Started provider.
 *
 *     selector - Card slot plus one (1 or 2).
 *
 *     record - Receives the record.
 *
 * Return Value:
 *
 *     0 or the file-read error (the fields read so far are kept). An absent
 *     card or a card without a session is reported in the record, not as
 *     an error.
 *
 * Locking:
 *
 *     Uses one provider snapshot for the lookups; the original takes the
 *     state cache lock separately for each.
 */
static error_status_t
read_sim_identity(
    apperso_provider *provider,
    uint32_t selector,
    apperso_rpc_sim_identity *record)
{
    apperso_qmi_card_status status;
    uint8_t raw[UIM_EF_IMSI_SIZE] = {0};
    uint32_t slot = selector - 1, session, application, length;
    error_status_t result;

    apperso_provider_snapshot(provider, &status);

    if (slot >= card_status_read_u32(status.bytes + CARD_STATUS_CARD_COUNT)) {
        record->card_present = 0;
        return 0;
    }

    record->card_present = 1;

    session = first_card_session(&status, slot);
    if (session == CARD_STATUS_SESSION_COUNT) {
        record->identity_valid = 0;
        return 0;
    }

    application = session_file_path(&status, slot, session);

    length = sizeof(raw);
    result = read_card_file(provider, session, application, UIM_EF_IMSI, raw, &length);
    if (result) {
        return result;
    }

    format_imsi(raw, length, record->imsi);

    result = read_group_identifier(provider, session, application, UIM_EF_GID1,
                                   &record->gid1_length, record->gid1);
    if (result) {
        return result;
    }

    result = read_group_identifier(provider, session, application, UIM_EF_GID2,
                                   &record->gid2_length, record->gid2);
    if (result) {
        return result;
    }

    record->identity_valid = 1;

    return 0;
}

/* ------------------------------------------------------------------------ */
/* Dependency attachment                                                    */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Attaches the NPETSEC wrapper; only one peer can be attached.
 *
 * Return Value:
 *
 *     Nonzero when attached.
 */
int
apperso_rpc_attach_peer(
    remote_npetsec *peer)
{
    int attached = 0;

    if (peer == NULL) {
        return 0;
    }

    AcquireSRWLockExclusive(&manager_lock);

    if (manager_peer == NULL) {
        manager_peer = peer;
        attached = 1;
    }

    ReleaseSRWLockExclusive(&manager_lock);

    return attached;
}

/* Detaches the peer together with the provider and expiration owner. */
void
apperso_rpc_detach_peer(
    remote_npetsec *peer)
{
    AcquireSRWLockExclusive(&manager_lock);

    if (manager_peer == peer) {
        manager_expiration = NULL;
        manager_provider = NULL;
        manager_peer = NULL;
    }

    ReleaseSRWLockExclusive(&manager_lock);
}

/*
 * Routine Description:
 *
 *     Attaches a started provider. Requires an attached peer and no
 *     provider.
 *
 * Return Value:
 *
 *     Nonzero when attached.
 */
int
apperso_rpc_attach_provider(
    apperso_provider *provider)
{
    int attached = 0;

    if (!provider || !provider->session.qmi || !provider->session.client) {
        return 0;
    }

    AcquireSRWLockExclusive(&manager_lock);

    if (manager_peer && !manager_provider) {
        manager_provider = provider;
        attached = 1;
    }

    ReleaseSRWLockExclusive(&manager_lock);

    return attached;
}

/* Detaches the provider and an expiration owner built on it. */
void
apperso_rpc_detach_provider(
    apperso_provider *provider)
{
    AcquireSRWLockExclusive(&manager_lock);

    if (manager_provider == provider) {
        manager_provider = NULL;
    }

    if (manager_expiration && manager_expiration->provider == provider) {
        manager_expiration = NULL;
    }

    ReleaseSRWLockExclusive(&manager_lock);
}

/*
 * Routine Description:
 *
 *     Attaches a registered expiration owner built on the attached peer and
 *     provider.
 *
 * Return Value:
 *
 *     Nonzero when attached.
 */
int
apperso_rpc_attach_expiration(
    apperso_expiration *expiration)
{
    int attached = 0;

    if (!expiration) {
        return 0;
    }

    AcquireSRWLockExclusive(&manager_lock);

    if (!manager_expiration &&
        expiration->registered &&
        expiration->peer == manager_peer &&
        expiration->provider == manager_provider) {

        manager_expiration = expiration;
        attached = 1;
    }

    ReleaseSRWLockExclusive(&manager_lock);

    return attached;
}

/* Detaches the expiration owner; must precede stopping it. */
void
apperso_rpc_detach_expiration(
    apperso_expiration *expiration)
{
    AcquireSRWLockExclusive(&manager_lock);

    if (manager_expiration == expiration) {
        manager_expiration = NULL;
    }

    ReleaseSRWLockExclusive(&manager_lock);
}

/* ------------------------------------------------------------------------ */
/* Managers                                                                 */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Procedure 0: IMEI of both radios as ASCII digits.
 */
error_status_t
apperso_rpc_read_imeis(
    handle_t binding,
    unsigned char *first,
    long *first_length,
    unsigned char *second,
    long *second_length)
{
    error_status_t result;

    if (binding == NULL || first == NULL || first_length == NULL ||
        second == NULL || second_length == NULL) {

        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_peer == NULL) {
        result = ERROR_INTERNAL_ERROR;
    } else {
        result = read_imei(manager_peer, IMEI_SLOT_1, first, first_length);
        if (result == 0) {
            result = read_imei(manager_peer, IMEI_SLOT_2, second, second_length);
        }
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 1: SIM identity record of card slot 1 or 2. Only the first
 *     element of the IDL record array is written. Requires an attached
 *     provider.
 */
error_status_t
apperso_rpc_read_sim_identity(
    handle_t binding,
    apperso_rpc_slot slot,
    apperso_rpc_sim_identity *records)
{
    error_status_t result;

    if (!binding ||
        (slot != APPERSO_RPC_SLOT_1 && slot != APPERSO_RPC_SLOT_2) ||
        !records) {

        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_peer && manager_provider) {
        result = read_sim_identity(manager_provider, (uint32_t)slot, records);
    } else {
        result = ERROR_INTERNAL_ERROR;
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 2: SIM-lock state (0..2) from NPETSEC_GetSimlockStatus.
 *
 *     As in the original, a completed status call's peer error is ignored in
 *     favor of the record fields. A missing peer or function fails instead
 *     of turning the zero-initialized record into a false success.
 *
 * Return Value:
 *
 *     0, ERROR_NOT_LOCKED when the status record reports an error,
 *     ERROR_INTERNAL_ERROR for an unknown state, or the peer error.
 */
error_status_t
apperso_rpc_get_simlock_state(
    handle_t binding,
    apperso_rpc_simlock_state *state)
{
    uint8_t status[STATUS_RECORD_SIZE] = { 0 };
    uint32_t peer_error, status_error, value;
    int available;
    error_status_t result;

    if (binding == NULL || state == NULL) {
        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_peer == NULL) {
        ReleaseSRWLockShared(&manager_lock);
        return ERROR_INTERNAL_ERROR;
    }

    peer_error = remote_np_read_status(manager_peer, status);

    AcquireSRWLockShared(&manager_peer->lock);
    available = manager_peer->initialized && manager_peer->status != NULL;
    ReleaseSRWLockShared(&manager_peer->lock);

    if (!available) {
        result = peer_error ? peer_error : REMOTE_NP_MISSING;
    } else {
        memcpy(&status_error, status + STATUS_RECORD_ERROR, sizeof(status_error));
        memcpy(&value, status + STATUS_RECORD_STATE, sizeof(value));

        if (status_error != 0) {
            result = ERROR_NOT_LOCKED;
        } else if (value > STATUS_STATE_MAX) {
            result = ERROR_INTERNAL_ERROR;
        } else {
            *state = (apperso_rpc_simlock_state)value;
            result = 0;
        }
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 3: temporary unlock end time (NPETSEC 64-bit values).
 */
error_status_t
apperso_rpc_get_unlock_end_time(
    handle_t binding,
    hyper *values)
{
    error_status_t result;

    if (binding == NULL || values == NULL) {
        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_peer) {
        result = call_peer(manager_peer, PEER_GET_END_TIME, 0, NULL, 0, values, NULL, NULL);
    } else {
        result = ERROR_INTERNAL_ERROR;
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 4: builds a remote-unlock request blob of the given kind.
 *
 * Arguments:
 *
 *     kind - Request kind (nonzero).
 *
 *     buffer, length - In: capacity (0..4096); out: blob length. The range
 *                      check is a port-only safety measure.
 */
error_status_t
apperso_rpc_get_unlock_request(
    handle_t binding,
    apperso_rpc_request_kind kind,
    unsigned char *buffer,
    long *length)
{
    error_status_t result;

    if (binding == NULL || kind == 0 || buffer == NULL || length == NULL ||
        *length < 0 || *length > RPC_BUFFER_MAX) {

        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_peer) {
        result = call_peer(manager_peer, PEER_GET_REQUEST, (uint32_t)kind, NULL, 0,
                           buffer, length, NULL);
    } else {
        result = ERROR_INTERNAL_ERROR;
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 5: processes a remote-unlock response blob.
 *
 * Arguments:
 *
 *     input, length - Nonempty response blob.
 *
 *     output, output_length - In: capacity (0..4096); out: reply length.
 */
error_status_t
apperso_rpc_process_unlock_response(
    handle_t binding,
    unsigned char *input,
    unsigned long length,
    unsigned char *output,
    long *output_length)
{
    error_status_t result;

    if (binding == NULL || input == NULL || length == 0 || output == NULL ||
        output_length == NULL || *output_length < 0 || *output_length > RPC_BUFFER_MAX) {

        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_peer) {
        result = call_peer(manager_peer, PEER_PROCESS_RESPONSE, 0, input, length,
                           output, output_length, NULL);
    } else {
        result = ERROR_INTERNAL_ERROR;
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 6: applies remote-unlock changes; on success every SIM is
 *     re-evaluated, since the lock policy changed.
 */
error_status_t
apperso_rpc_apply_unlock_changes(
    handle_t binding,
    long changes)
{
    error_status_t result;

    if (!binding) {
        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (!manager_peer || !manager_provider) {
        result = ERROR_INTERNAL_ERROR;
    } else {
        result = call_peer(manager_peer, PEER_APPLY_CHANGES, (uint32_t)changes,
                           NULL, 0, NULL, NULL, NULL);
        if (!result) {
            apperso_provider_notify_all_sessions(manager_provider);
        }
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 7: asks NPETSEC to signal the expiration event lead_time
 *     before the temporary unlock ends.
 */
error_status_t
apperso_rpc_notify_before_expiration(
    handle_t binding,
    long lead_time)
{
    error_status_t result;

    if (!binding) {
        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (manager_expiration) {
        result = apperso_expiration_notify_before(manager_expiration, (uint32_t)lead_time);
    } else {
        result = ERROR_INTERNAL_ERROR;
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Procedure 8: resets the SIM lock to locked. Like the original
 *     (0x15c18), the NPETSEC result is ignored once the function exists,
 *     and every SIM is re-evaluated. Unlike the original, a missing
 *     function fails.
 */
error_status_t
apperso_rpc_reset_to_locked(
    handle_t binding)
{
    error_status_t result;
    int missing = 0;

    if (!binding) {
        return ERROR_INVALID_PARAMETER;
    }

    AcquireSRWLockShared(&manager_lock);

    if (!manager_peer || !manager_provider) {
        result = ERROR_INTERNAL_ERROR;
    } else {
        result = call_peer(manager_peer, PEER_RESET_LOCKED, 0, NULL, 0, NULL, NULL, &missing);
        if (!missing) {
            apperso_provider_notify_all_sessions(manager_provider);
            result = 0;
        }
    }

    ReleaseSRWLockShared(&manager_lock);

    return result;
}
