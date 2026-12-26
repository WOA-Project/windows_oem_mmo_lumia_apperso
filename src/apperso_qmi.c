/*
 * apperso_qmi.c - QMI client library bridge and UIM transactions.
 *
 * Like the original, the DLL imports seven qmi_client_* functions from
 * qccium8994.dll statically (APPERSO_STATIC_IMPORTS). Host tests are built
 * without that definition and load a fixture library instead. The UIM transactions below rebuild the
 * request/response layouts of the original modem client (inner vtable
 * 0x36904): card status (0x227b4), event registration (0x21840),
 * transparent file read (0x222c4), SUBSCRIPTION_OK (0x22148) and the power
 * cycle (0x22090).
 *
 * Every transaction is synchronous with a 3000 ms timeout. Request and
 * response buffers are the decoded C structures of the QMI UIM v01 IDL (the
 * QMI library encodes and decodes the TLVs). Every response begins with the
 * standard qmi_response_type_v01: result word at +0 and error word at +4.
 * The original response checker (0x21988) raises an exception only when
 * both are nonzero; the port preserves that surprising rule.
 */

#include "apperso_qmi.h"
#include "apperso_status.h"

#include <string.h>

/* Module exporting the QMI client API on MSM8994. */
#define APPERSO_QMI_MODULE              "qccium8994.dll"

/* qmi_response_type_v01, as word indices into a response buffer. */
#define QMI_RESPONSE_RESULT             0
#define QMI_RESPONSE_ERROR              1

/* qmi_idl_type_of_message_type: QMI_IDL_INDICATION. */
#define QMI_IDL_INDICATION              2

/* QMI_UIM_GET_CARD_STATUS response (0x510 bytes). */
#define CARD_STATUS_RESPONSE_SIZE       0x510
#define CARD_STATUS_RESPONSE_VALID      8       /* byte: card_status_valid */
#define CARD_STATUS_RESPONSE_STATUS     12      /* card_status */

/* QMI_UIM_EVENT_REG: event mask bit 0 = card status. */
#define EVENT_REG_CARD_STATUS           1
#define EVENT_REG_RESPONSE_SIZE         16
#define EVENT_REG_RESPONSE_VALID        8       /* byte: event_mask_valid */
#define EVENT_REG_RESPONSE_MASK         3       /* word index: event_mask */

/* QMI_UIM_STATUS_CHANGE_IND decoded indication (0x4f8 bytes). */
#define CARD_STATUS_INDICATION_SIZE     0x4f8
#define CARD_STATUS_INDICATION_VALID    0       /* byte: card_status_valid */
#define CARD_STATUS_INDICATION_STATUS   4       /* card_status */

/* QMI_UIM_READ_TRANSPARENT request (0x4c bytes) and response (0x101c). */
#define READ_REQUEST_SIZE               0x4c
#define READ_REQUEST_SESSION            0       /* word index: session_type */
#define READ_REQUEST_FILE_ID            40      /* u16 file_id */
#define READ_REQUEST_PATH_LENGTH        11      /* word index: path_len */
#define READ_REQUEST_PATH               48      /* path bytes */
#define READ_PATH_LENGTH                4
#define READ_RESPONSE_SIZE              0x101c
#define READ_RESPONSE_VALID             11      /* byte: read_result_valid */
#define READ_RESPONSE_LENGTH            3       /* word index: content_len */
#define READ_RESPONSE_CONTENT           16      /* content bytes */
#define READ_CONTENT_MAX                4096

/* QMI_UIM_SUBSCRIPTION_OK request (0x130 bytes). */
#define SUBSCRIPTION_REQUEST_SIZE       0x130
#define SUBSCRIPTION_SESSION            0       /* word index: session_type */
#define SUBSCRIPTION_OK_FLAG            0x28    /* ok_for_subscription */
#define SUBSCRIPTION_IMSI_VALID         0x29    /* encrypted_imsi_valid */
#define SUBSCRIPTION_IMSI_LENGTH        0x2c    /* encrypted_imsi_len */
#define SUBSCRIPTION_IMSI_DATA          0x30    /* encrypted_imsi */

/* QMI_UIM_POWER_UP request: slot, then the zero ignore_hotswap_switch. */
#define POWER_UP_REQUEST_WORDS          2

/* Response of the requests that only return the result TLV. */
#define RESULT_ONLY_RESPONSE_WORDS      2

/*
 * Routine Description:
 *
 *     Zeroes a QMI bridge before its first open.
 */
void
apperso_qmi_init(
    apperso_qmi *qmi)
{
    memset(qmi, 0, sizeof(*qmi));
}

#ifdef APPERSO_STATIC_IMPORTS

/* Imported from qccium8994.dll (defs\qccium8994.def). */
__declspec(dllimport) int32_t __cdecl qmi_client_notifier_init(
    void *service, void *os_params, void **notifier);
__declspec(dllimport) int32_t __cdecl qmi_client_get_service_list(
    void *service, void *list, uint32_t *entries, uint32_t *total);
__declspec(dllimport) int32_t __cdecl qmi_client_init(
    void *info, void *service, apperso_qmi_indication indication, void *context,
    void *os_params, void **client);
__declspec(dllimport) int32_t __cdecl qmi_client_register_error_cb(
    void *client, apperso_qmi_error callback, void *context);
__declspec(dllimport) int32_t __cdecl qmi_client_send_msg_sync(
    void *client, uint32_t message_id, void *request, uint32_t request_length,
    void *response, uint32_t response_length, uint32_t timeout_ms);
__declspec(dllimport) int32_t __cdecl qmi_client_message_decode(
    void *client, uint32_t message_type, uint32_t message_id, void *wire,
    uint32_t wire_length, void *output, uint32_t output_length);
__declspec(dllimport) int32_t __cdecl qmi_client_release(
    void *client);

#endif

/*
 * Routine Description:
 *
 *     Opens the bridge on the production QMI client library.
 *
 * Return Value:
 *
 *     Nonzero on success, zero if the bridge is already open.
 */
int
apperso_qmi_open(
    apperso_qmi *qmi)
{
#ifdef APPERSO_STATIC_IMPORTS
    HMODULE module;

    if (!qmi || qmi->module) {
        return 0;
    }

    /* The module handle marks the bridge as open; apperso_qmi_close drops it. */
    if (!GetModuleHandleExA(0, APPERSO_QMI_MODULE, &module)) {
        return 0;
    }

    qmi->module = module;
    qmi->notifier_init = qmi_client_notifier_init;
    qmi->get_list = qmi_client_get_service_list;
    qmi->init_client = qmi_client_init;
    qmi->register_error = qmi_client_register_error_cb;
    qmi->send_sync = qmi_client_send_msg_sync;
    qmi->decode = qmi_client_message_decode;
    qmi->release_client = qmi_client_release;

    return 1;
#else
    return apperso_qmi_open_path(qmi, APPERSO_QMI_MODULE);
#endif
}

/*
 * Routine Description:
 *
 *     Loads a QMI client library and resolves the seven functions the
 *     original imports. The bridge is updated only when every function is
 *     present; otherwise the module is unloaded again.
 *
 * Arguments:
 *
 *     qmi - Closed bridge.
 *
 *     path - Module path, searched with the default DLL directories.
 *
 * Return Value:
 *
 *     Nonzero on success, zero if the bridge is already open, the module is
 *     absent or a function is missing.
 *
 * Locking:
 *
 *     The caller serializes open and close against all bridge calls.
 */
int
apperso_qmi_open_path(
    apperso_qmi *qmi,
    const char *path)
{
    apperso_qmi loaded;

    if (!qmi || !path || qmi->module) {
        return 0;
    }

    memset(&loaded, 0, sizeof(loaded));

    loaded.module = LoadLibraryExA(path, NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!loaded.module) {
        return 0;
    }

    loaded.notifier_init = (apperso_qmi_notifier_init)
        GetProcAddress(loaded.module, "qmi_client_notifier_init");
    loaded.get_list = (apperso_qmi_get_list)
        GetProcAddress(loaded.module, "qmi_client_get_service_list");
    loaded.init_client = (apperso_qmi_init_client)
        GetProcAddress(loaded.module, "qmi_client_init");
    loaded.register_error = (apperso_qmi_register_error)
        GetProcAddress(loaded.module, "qmi_client_register_error_cb");
    loaded.send_sync = (apperso_qmi_send_sync)
        GetProcAddress(loaded.module, "qmi_client_send_msg_sync");
    loaded.decode = (apperso_qmi_decode)
        GetProcAddress(loaded.module, "qmi_client_message_decode");
    loaded.release_client = (apperso_qmi_release_client)
        GetProcAddress(loaded.module, "qmi_client_release");

    if (!loaded.notifier_init ||
        !loaded.get_list ||
        !loaded.init_client ||
        !loaded.register_error ||
        !loaded.send_sync ||
        !loaded.decode ||
        !loaded.release_client) {

        FreeLibrary(loaded.module);
        return 0;
    }

    *qmi = loaded;

    return 1;
}

/*
 * Routine Description:
 *
 *     Unloads the QMI client library and clears the bridge. All clients must
 *     have been released first.
 */
void
apperso_qmi_close(
    apperso_qmi *qmi)
{
    if (!qmi) {
        return;
    }

    if (qmi->module) {
        FreeLibrary(qmi->module);
    }

    memset(qmi, 0, sizeof(*qmi));
}

/*
 * Routine Description:
 *
 *     QMI_UIM_GET_CARD_STATUS (original 0x227b4): empty request, 0x510-byte
 *     response. Copies the 0x4f4-byte card status out of the response.
 *
 * Arguments:
 *
 *     qmi, client - Open bridge and initialized UIM client.
 *
 *     output - Receives the card status; untouched on failure.
 *
 *     detail - Receives the transport and service results.
 *
 * Return Value:
 *
 *     APPERSO_QMI_STATUS_* result. A response without the optional
 *     card_status TLV is APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING (the
 *     original throws 0x54f).
 */
apperso_qmi_status_result
apperso_qmi_get_card_status(
    apperso_qmi *qmi,
    void *client,
    apperso_qmi_card_status *output,
    apperso_qmi_status_detail *detail)
{
    uint32_t response[CARD_STATUS_RESPONSE_SIZE / sizeof(uint32_t)] = {0};
    const uint8_t *bytes = (const uint8_t *)response;

    if (!qmi || !qmi->send_sync || !client || !output || !detail) {
        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    memset(detail, 0, sizeof(*detail));

    detail->transport_error = qmi->send_sync(client, QMI_UIM_GET_CARD_STATUS, NULL, 0,
                                              response, sizeof(response),
                                              APPERSO_QMI_TIMEOUT_MS);
    if (detail->transport_error) {
        return APPERSO_QMI_STATUS_TRANSPORT_ERROR;
    }

    detail->service_result = response[QMI_RESPONSE_RESULT];
    detail->service_error = response[QMI_RESPONSE_ERROR];

    if (detail->service_result && detail->service_error) {
        return APPERSO_QMI_STATUS_SERVICE_ERROR;
    }

    if (!bytes[CARD_STATUS_RESPONSE_VALID]) {
        return APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING;
    }

    memcpy(output->bytes, bytes + CARD_STATUS_RESPONSE_STATUS, sizeof(output->bytes));

    return APPERSO_QMI_STATUS_OK;
}

/*
 * Routine Description:
 *
 *     QMI_UIM_EVENT_REG (original 0x21840) for card-status indications:
 *     four-byte request with event mask 1, 16-byte response. The response
 *     must echo the card-status bit of the event mask.
 *
 * Return Value:
 *
 *     APPERSO_QMI_STATUS_* result.
 */
apperso_qmi_status_result
apperso_qmi_register_card_status_indications(
    apperso_qmi *qmi,
    void *client,
    apperso_qmi_status_detail *detail)
{
    uint32_t request = EVENT_REG_CARD_STATUS;
    uint32_t response[EVENT_REG_RESPONSE_SIZE / sizeof(uint32_t)] = {0};

    if (!qmi || !qmi->send_sync || !client || !detail) {
        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    memset(detail, 0, sizeof(*detail));

    detail->transport_error = qmi->send_sync(client, QMI_UIM_EVENT_REG, &request,
                                              sizeof(request), response,
                                              sizeof(response), APPERSO_QMI_TIMEOUT_MS);
    if (detail->transport_error) {
        return APPERSO_QMI_STATUS_TRANSPORT_ERROR;
    }

    detail->service_result = response[QMI_RESPONSE_RESULT];
    detail->service_error = response[QMI_RESPONSE_ERROR];

    if (detail->service_result && detail->service_error) {
        return APPERSO_QMI_STATUS_SERVICE_ERROR;
    }

    if (!((const uint8_t *)response)[EVENT_REG_RESPONSE_VALID] ||
        !(response[EVENT_REG_RESPONSE_MASK] & EVENT_REG_CARD_STATUS)) {

        return APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING;
    }

    return APPERSO_QMI_STATUS_OK;
}

/*
 * Routine Description:
 *
 *     Indication handler 0x21308 (selected by dispatcher 0x213c0): decodes a
 *     QMI_UIM_STATUS_CHANGE_IND into a card status.
 *
 * Arguments:
 *
 *     message_id - Indication identifier; anything other than 0x32 is
 *                  ignored.
 *
 *     wire, wire_length - Encoded indication.
 *
 *     output - Receives the card status; untouched on failure.
 *
 *     decode_error - Receives the qmi_client_message_decode result.
 *
 * Return Value:
 *
 *     APPERSO_QMI_STATUS_* result.
 */
apperso_qmi_status_result
apperso_qmi_decode_card_status_indication(
    apperso_qmi *qmi,
    void *client,
    uint32_t message_id,
    void *wire,
    uint32_t wire_length,
    apperso_qmi_card_status *output,
    int32_t *decode_error)
{
    uint32_t indication[CARD_STATUS_INDICATION_SIZE / sizeof(uint32_t)] = {0};
    const uint8_t *bytes = (const uint8_t *)indication;

    if (!qmi || !qmi->decode || !client || !output || !decode_error ||
        (!wire && wire_length)) {

        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    *decode_error = 0;

    if (message_id != QMI_UIM_STATUS_CHANGE_IND) {
        return APPERSO_QMI_STATUS_IGNORED;
    }

    *decode_error = qmi->decode(client, QMI_IDL_INDICATION, QMI_UIM_STATUS_CHANGE_IND, wire,
                                wire_length, indication, sizeof(indication));
    if (*decode_error) {
        return APPERSO_QMI_STATUS_TRANSPORT_ERROR;
    }

    if (!bytes[CARD_STATUS_INDICATION_VALID]) {
        return APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING;
    }

    memcpy(output->bytes, bytes + CARD_STATUS_INDICATION_STATUS, sizeof(output->bytes));

    return APPERSO_QMI_STATUS_OK;
}

/*
 * Routine Description:
 *
 *     QMI_UIM_READ_TRANSPARENT (original 0x222c4) of a whole elementary file
 *     under the GSM directory (7F20) or the USIM ADF (7FFF).
 *
 * Arguments:
 *
 *     session - Provisioning session: UIM_SESSION_PRIMARY_GW or
 *               UIM_SESSION_SECONDARY_GW.
 *
 *     application - APPERSO_QMI_PATH_GSM selects 3F00/7F20,
 *                   APPERSO_QMI_PATH_USIM selects 3F00/7FFF.
 *
 *     file_id - Elementary file identifier.
 *
 *     output, capacity - Destination buffer. On success capacity receives the
 *                        number of bytes copied (the content is truncated to
 *                        the buffer). Both are untouched on failure.
 *
 *     detail - Receives the transport and service results.
 *
 * Return Value:
 *
 *     APPERSO_QMI_STATUS_* result. The original throws 0x57 for a bad
 *     session, 0x65e for a bad application and 0x490 for a response
 *     without content.
 */
apperso_qmi_status_result
apperso_qmi_read_file(
    apperso_qmi *qmi,
    void *client,
    uint32_t session,
    uint32_t application,
    uint16_t file_id,
    uint8_t *output,
    uint32_t *capacity,
    apperso_qmi_status_detail *detail)
{
    uint32_t request[READ_REQUEST_SIZE / sizeof(uint32_t)] = {0};
    uint32_t response[READ_RESPONSE_SIZE / sizeof(uint32_t)] = {0};
    uint8_t *request_bytes = (uint8_t *)request;
    const uint8_t *response_bytes = (const uint8_t *)response;
    uint32_t count;

    /* Little-endian path words: 3F00/7F20 (SIM) and 3F00/7FFF (USIM). */
    static const uint8_t paths[2][READ_PATH_LENGTH] = {
        {0x00, 0x3f, 0x20, 0x7f},
        {0x00, 0x3f, 0xff, 0x7f}
    };

    if (!qmi || !qmi->send_sync || !client || !output || !capacity || !detail ||
        (session != UIM_SESSION_PRIMARY_GW && session != UIM_SESSION_SECONDARY_GW)) {

        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    if (application > APPERSO_QMI_PATH_USIM) {
        return APPERSO_QMI_STATUS_INVALID_APPLICATION;
    }

    memset(detail, 0, sizeof(*detail));

    /* session_information, file_id and the two-level path. */
    request[READ_REQUEST_SESSION] = session;
    memcpy(request_bytes + READ_REQUEST_FILE_ID, &file_id, sizeof(file_id));
    request[READ_REQUEST_PATH_LENGTH] = READ_PATH_LENGTH;
    memcpy(request_bytes + READ_REQUEST_PATH, paths[application], READ_PATH_LENGTH);

    detail->transport_error = qmi->send_sync(client, QMI_UIM_READ_TRANSPARENT, request,
                                              sizeof(request), response, sizeof(response),
                                              APPERSO_QMI_TIMEOUT_MS);
    if (detail->transport_error) {
        return APPERSO_QMI_STATUS_TRANSPORT_ERROR;
    }

    detail->service_result = response[QMI_RESPONSE_RESULT];
    detail->service_error = response[QMI_RESPONSE_ERROR];

    if (detail->service_result && detail->service_error) {
        return APPERSO_QMI_STATUS_SERVICE_ERROR;
    }

    if (!response_bytes[READ_RESPONSE_VALID]) {
        return APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING;
    }

    /* Port-only check: the content length cannot exceed its 4096-byte field. */
    count = response[READ_RESPONSE_LENGTH];
    if (count > READ_CONTENT_MAX) {
        return APPERSO_QMI_STATUS_MALFORMED_RESPONSE;
    }

    if (count > *capacity) {
        count = *capacity;
    }

    memcpy(output, response_bytes + READ_RESPONSE_CONTENT, count);
    *capacity = count;

    return APPERSO_QMI_STATUS_OK;
}

/*
 * Routine Description:
 *
 *     Sends a UIM request whose response carries only the result TLV.
 *
 * Return Value:
 *
 *     APPERSO_QMI_STATUS_* result.
 */
static apperso_qmi_status_result
qmi_send_result_only(
    apperso_qmi *qmi,
    void *client,
    uint32_t message,
    void *request,
    uint32_t request_length,
    apperso_qmi_status_detail *detail)
{
    uint32_t response[RESULT_ONLY_RESPONSE_WORDS] = {0};

    memset(detail, 0, sizeof(*detail));

    detail->transport_error = qmi->send_sync(client, message, request, request_length,
                                              response, sizeof(response),
                                              APPERSO_QMI_TIMEOUT_MS);
    if (detail->transport_error) {
        return APPERSO_QMI_STATUS_TRANSPORT_ERROR;
    }

    detail->service_result = response[QMI_RESPONSE_RESULT];
    detail->service_error = response[QMI_RESPONSE_ERROR];

    /* 0x21988 raises only when both the result and the error are nonzero. */
    if (detail->service_result && detail->service_error) {
        return APPERSO_QMI_STATUS_SERVICE_ERROR;
    }

    return APPERSO_QMI_STATUS_OK;
}

/*
 * Routine Description:
 *
 *     QMI_UIM_SUBSCRIPTION_OK (original 0x22148): tells the modem that the
 *     session may be used for subscription, optionally with the encrypted
 *     IMSI returned by NPETSEC validation.
 *
 * Arguments:
 *
 *     session_type - Provisioning session.
 *
 *     data, length - Optional encrypted IMSI (at most 255 bytes).
 *
 *     detail - Receives the transport and service results.
 *
 * Return Value:
 *
 *     APPERSO_QMI_STATUS_* result.
 */
apperso_qmi_status_result
apperso_qmi_subscription_ok(
    apperso_qmi *qmi,
    void *client,
    uint32_t session_type,
    const uint8_t *data,
    uint32_t length,
    apperso_qmi_status_detail *detail)
{
    uint32_t request[SUBSCRIPTION_REQUEST_SIZE / sizeof(uint32_t)] = {0};
    uint8_t *bytes = (uint8_t *)request;

    if (!qmi || !qmi->send_sync || !client || !detail) {
        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    /*
     * The original copies with memcpy_s into a 255-byte field; a longer blob
     * would end in the CRT invalid-parameter handler.
     */
    if (data && length > APPERSO_QMI_SUBSCRIPTION_DATA_MAX) {
        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    request[SUBSCRIPTION_SESSION] = session_type;
    bytes[SUBSCRIPTION_OK_FLAG] = 1;

    if (data && length) {
        memcpy(bytes + SUBSCRIPTION_IMSI_DATA, data, length);
        request[SUBSCRIPTION_IMSI_LENGTH / sizeof(uint32_t)] = length;
        bytes[SUBSCRIPTION_IMSI_VALID] = 1;
    }

    return qmi_send_result_only(qmi, client, QMI_UIM_SUBSCRIPTION_OK, request,
                                sizeof(request), detail);
}

/*
 * Routine Description:
 *
 *     QMI_UIM_POWER_DOWN (original 0x21670) of a card slot. The request is
 *     the single slot word.
 */
apperso_qmi_status_result
apperso_qmi_power_down(
    apperso_qmi *qmi,
    void *client,
    uint32_t slot,
    apperso_qmi_status_detail *detail)
{
    uint32_t request = slot;

    if (!qmi || !qmi->send_sync || !client || !detail) {
        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    return qmi_send_result_only(qmi, client, QMI_UIM_POWER_DOWN, &request,
                                sizeof(request), detail);
}

/*
 * Routine Description:
 *
 *     QMI_UIM_POWER_UP (original 0x21568) of a card slot; the second request
 *     word (ignore_hotswap_switch) stays zero.
 */
apperso_qmi_status_result
apperso_qmi_power_up(
    apperso_qmi *qmi,
    void *client,
    uint32_t slot,
    apperso_qmi_status_detail *detail)
{
    uint32_t request[POWER_UP_REQUEST_WORDS] = {0};

    if (!qmi || !qmi->send_sync || !client || !detail) {
        return APPERSO_QMI_STATUS_INVALID_ARGUMENT;
    }

    request[0] = slot;

    return qmi_send_result_only(qmi, client, QMI_UIM_POWER_UP, request,
                                sizeof(request), detail);
}

/*
 * Routine Description:
 *
 *     Maps a transaction result to the code of the ApPersoException that the
 *     original raises for it.
 *
 * Arguments:
 *
 *     result, detail - Transaction result and details.
 *
 *     missing_code - Code used when a required response value is absent
 *                    (each original call site throws its own value).
 *
 * Return Value:
 *
 *     0 on success, otherwise the exception code.
 */
uint32_t
apperso_qmi_exception_code(
    apperso_qmi_status_result result,
    const apperso_qmi_status_detail *detail,
    uint32_t missing_code)
{
    switch (result) {
    case APPERSO_QMI_STATUS_OK:
        return 0;

    case APPERSO_QMI_STATUS_TRANSPORT_ERROR:
        return (uint32_t)detail->transport_error;

    case APPERSO_QMI_STATUS_SERVICE_ERROR:
        return detail->service_error;

    case APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING:
        return missing_code;

    case APPERSO_QMI_STATUS_INVALID_ARGUMENT:
        return ERROR_INVALID_PARAMETER;

    case APPERSO_QMI_STATUS_INVALID_APPLICATION:
        return ERROR_UNSUPPORTED_TYPE;

    default:
        return APPERSO_CATCH_ALL_CODE;
    }
}
