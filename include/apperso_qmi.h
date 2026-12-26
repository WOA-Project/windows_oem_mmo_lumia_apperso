#ifndef APPERSO_QMI_H
#define APPERSO_QMI_H

/*
 * QMI client library bridge and the QMI UIM transactions of apperso.
 *
 * As in the original, the seven qmi_client_* functions are static imports
 * from qccium8994.dll (apperso_qmi_open). apperso_qmi_open_path binds another
 * library at run time and exists for host tests. Message
 * numbers and structure offsets follow the public QMI UIM v01 IDL, which
 * the original was compiled against (service object version 1.19).
 */

#include <stdint.h>
#include <string.h>
#include <windows.h>

/* ------------------------------------------------------------------------ */
/* qmi_client_* call shapes                                                 */
/* ------------------------------------------------------------------------ */

/*
 * QMI service objects, OS parameters and service-info storage stay opaque:
 * only the QCDK user-mode layouts matter and the port never looks inside.
 */
typedef void (__cdecl *apperso_qmi_indication)(void *client, uint32_t message_id,
                                               void *wire, uint32_t wire_length,
                                               void *context);
typedef void (__cdecl *apperso_qmi_error)(void *client, int32_t error, void *context);
typedef int32_t (__cdecl *apperso_qmi_notifier_init)(void *service, void *os_params,
                                                     void **notifier);
typedef int32_t (__cdecl *apperso_qmi_get_list)(void *service, void *list,
                                                uint32_t *entries, uint32_t *total);
typedef int32_t (__cdecl *apperso_qmi_init_client)(void *info, void *service,
                                                   apperso_qmi_indication indication,
                                                   void *context, void *os_params,
                                                   void **client);
typedef int32_t (__cdecl *apperso_qmi_register_error)(void *client, apperso_qmi_error callback,
                                                      void *context);
typedef int32_t (__cdecl *apperso_qmi_send_sync)(void *client, uint32_t message_id,
                                                 void *request, uint32_t request_length,
                                                 void *response, uint32_t response_length,
                                                 uint32_t timeout_ms);
typedef int32_t (__cdecl *apperso_qmi_decode)(void *client, uint32_t message_type,
                                              uint32_t message_id, void *wire,
                                              uint32_t wire_length, void *output,
                                              uint32_t output_length);
typedef int32_t (__cdecl *apperso_qmi_release_client)(void *client);

/* QMI client library functions. */
typedef struct apperso_qmi {
    HMODULE module;
    apperso_qmi_notifier_init notifier_init;        /* qmi_client_notifier_init */
    apperso_qmi_get_list get_list;                  /* qmi_client_get_service_list */
    apperso_qmi_init_client init_client;            /* qmi_client_init */
    apperso_qmi_register_error register_error;      /* qmi_client_register_error_cb */
    apperso_qmi_send_sync send_sync;                /* qmi_client_send_msg_sync */
    apperso_qmi_decode decode;                      /* qmi_client_message_decode */
    apperso_qmi_release_client release_client;      /* qmi_client_release */
} apperso_qmi;

/*
 * Initialize once; release all peer handles before closing. Callers must
 * serialize open/close against all peer calls and callbacks.
 */
void
apperso_qmi_init(
    apperso_qmi *qmi);

int
apperso_qmi_open(
    apperso_qmi *qmi);

int
apperso_qmi_open_path(
    apperso_qmi *qmi,
    const char *path);

void
apperso_qmi_close(
    apperso_qmi *qmi);

/* ------------------------------------------------------------------------ */
/* QMI UIM protocol constants                                               */
/* ------------------------------------------------------------------------ */

/* UIM message identifiers (public QMI UIM v01 numbering) used by apperso. */
#define QMI_UIM_READ_TRANSPARENT        0x20
#define QMI_UIM_EVENT_REG               0x2e
#define QMI_UIM_GET_CARD_STATUS         0x2f
#define QMI_UIM_POWER_DOWN              0x30
#define QMI_UIM_POWER_UP                0x31
#define QMI_UIM_STATUS_CHANGE_IND       0x32
#define QMI_UIM_SUBSCRIPTION_OK         0x40

/* Every apperso transaction is synchronous with this timeout. */
#define APPERSO_QMI_TIMEOUT_MS          3000

/* Capacity of the SUBSCRIPTION_OK encrypted_imsi field. */
#define APPERSO_QMI_SUBSCRIPTION_DATA_MAX 0xff

/*
 * Provisioning sessions (uim_session_type_enum_v01 0..3). The card status
 * lists one encoded index per session in this order.
 */
#define UIM_SESSION_PRIMARY_GW          0
#define UIM_SESSION_PRIMARY_1X          1
#define UIM_SESSION_SECONDARY_GW        2
#define UIM_SESSION_SECONDARY_1X        3

/* SIM elementary files read by apperso (3GPP TS 31.102 / 51.011). */
#define UIM_EF_IMSI                     0x6f07
#define UIM_EF_GID1                     0x6f3e
#define UIM_EF_GID2                     0x6f3f
#define UIM_EF_IMSI_SIZE                9       /* length byte + 8 BCD bytes */
#define UIM_EF_GID_SIZE                 8       /* bytes kept per group id */

/*
 * Directory selector of apperso_qmi_read_file: the GSM directory
 * 3F00/7F20 for a SIM application, the USIM ADF 3F00/7FFF for a USIM.
 * NONE is what the callers pass for any other application type; the read
 * then fails with APPERSO_QMI_STATUS_INVALID_APPLICATION.
 */
#define APPERSO_QMI_PATH_GSM            0
#define APPERSO_QMI_PATH_USIM           1
#define APPERSO_QMI_PATH_NONE           0xff

/* ------------------------------------------------------------------------ */
/* Card status                                                              */
/* ------------------------------------------------------------------------ */

/*
 * Card-status payload copied by original RVA 0x227b4: the QMI UIM v01
 * card_status structure, kept as raw bytes because the ARM32 layout is the
 * wire layout shared by both architectures.
 */
#define APPERSO_QMI_CARD_STATUS_SIZE    0x4f4

typedef struct apperso_qmi_card_status {
    uint8_t bytes[APPERSO_QMI_CARD_STATUS_SIZE];
} apperso_qmi_card_status;

/*
 * card_status layout. Four u16 provisioning-session indices (GW primary,
 * 1X primary, GW secondary, 1X secondary) encode (card << 8 | application);
 * 0xffff marks an unused session. Then the card count and up to two cards,
 * each with up to eight applications.
 */
#define CARD_STATUS_INDEX(session)      ((session) * 2)
#define CARD_STATUS_CARD_COUNT          0x08
#define CARD_STATUS_CARDS               0x0c
#define CARD_INFO_SIZE                  0x274
#define CARD_INFO_STATE                 0x00
#define CARD_INFO_ERROR_CODE            0x0c
#define CARD_INFO_APP_COUNT             0x10
#define CARD_INFO_APPS                  0x14
#define APP_INFO_SIZE                   0x4c
#define APP_INFO_TYPE                   0x00
#define APP_INFO_STATE                  0x04
#define APP_INFO_PERSO_STATE            0x08
#define APP_INFO_PIN1_STATE             0x3c

#define CARD_STATUS_MAX_CARDS           2
#define CARD_STATUS_MAX_APPS            8
#define CARD_STATUS_SESSION_COUNT       4
#define CARD_STATUS_SESSION_UNUSED      0xffff

/* Session index meaning "no session" in the original (0x80000001). */
#define APPERSO_SESSION_INVALID         ((int32_t)0x80000001)

#define CARD_STATUS_SESSION_CARD(encoded)   ((encoded) >> 8)
#define CARD_STATUS_SESSION_APP(encoded)    ((encoded) & 0xff)

/* uim_card_state, uim_app_type, uim_app_state, uim_perso_state, uim_pin_state. */
#define UIM_CARD_STATE_ABSENT           0
#define UIM_CARD_STATE_PRESENT          1
#define UIM_APP_TYPE_SIM                1
#define UIM_APP_TYPE_USIM               2
#define UIM_APP_STATE_PERSO             4       /* personalization check */
#define UIM_APP_STATE_READY             7
#define UIM_PERSO_STATE_READY           2       /* perso data ready for the check */
#define UIM_PIN_STATE_ENABLED_VERIFIED  2
#define UIM_PIN_STATE_DISABLED          3

/* Unaligned little-endian reads from a card-status image. */
static __inline uint16_t
card_status_read_u16(
    const uint8_t *p)
{
    uint16_t value;

    memcpy(&value, p, sizeof(value));

    return value;
}

static __inline uint32_t
card_status_read_u32(
    const uint8_t *p)
{
    uint32_t value;

    memcpy(&value, p, sizeof(value));

    return value;
}

/* ------------------------------------------------------------------------ */
/* Transactions                                                             */
/* ------------------------------------------------------------------------ */

typedef enum apperso_qmi_status_result {
    APPERSO_QMI_STATUS_OK,
    APPERSO_QMI_STATUS_INVALID_ARGUMENT,
    APPERSO_QMI_STATUS_TRANSPORT_ERROR,         /* qmi_client_* failed */
    APPERSO_QMI_STATUS_SERVICE_ERROR,           /* result TLV reported an error */
    APPERSO_QMI_STATUS_REQUIRED_VALUE_MISSING,  /* optional TLV absent */
    APPERSO_QMI_STATUS_IGNORED,                 /* not the expected indication */
    APPERSO_QMI_STATUS_INVALID_APPLICATION,
    APPERSO_QMI_STATUS_MALFORMED_RESPONSE       /* port-only sanity check */
} apperso_qmi_status_result;

typedef struct apperso_qmi_status_detail {
    int32_t transport_error;        /* qmi_client_send_msg_sync result */
    uint32_t service_result;        /* response result word */
    uint32_t service_error;         /* response error word (qmi_error_type_v01) */
} apperso_qmi_status_detail;

/*
 * A client must already be initialized and remain alive for the call.
 * Output is untouched on failure; details are cleared before each valid call.
 */
apperso_qmi_status_result
apperso_qmi_get_card_status(
    apperso_qmi *qmi,
    void *client,
    apperso_qmi_card_status *output,
    apperso_qmi_status_detail *detail);

/*
 * Sends the original event-registration request; this does not install a
 * callback or construct the client.
 */
apperso_qmi_status_result
apperso_qmi_register_card_status_indications(
    apperso_qmi *qmi,
    void *client,
    apperso_qmi_status_detail *detail);

/*
 * Decodes indication 0x32; other IDs are ignored. The output remains
 * untouched if decoding fails or the optional status is absent.
 */
apperso_qmi_status_result
apperso_qmi_decode_card_status_indication(
    apperso_qmi *qmi,
    void *client,
    uint32_t message_id,
    void *wire,
    uint32_t wire_length,
    apperso_qmi_card_status *output,
    int32_t *decode_error);

/*
 * Original UIM transparent read: session 0 or 2, path APPERSO_QMI_PATH_GSM
 * or APPERSO_QMI_PATH_USIM. Output and capacity stay untouched on failure.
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
    apperso_qmi_status_detail *detail);

/*
 * Original QMI_UIM_SUBSCRIPTION_OK (0x22148): session type at +0, the
 * ok_for_subscription byte at +0x28 is always 1 and the optional encrypted
 * IMSI (validity +0x29, length +0x2c, bytes +0x30) is sent when present.
 */
apperso_qmi_status_result
apperso_qmi_subscription_ok(
    apperso_qmi *qmi,
    void *client,
    uint32_t session_type,
    const uint8_t *data,
    uint32_t length,
    apperso_qmi_status_detail *detail);

/* Original QMI_UIM_POWER_DOWN (0x21670) and QMI_UIM_POWER_UP (0x21568). */
apperso_qmi_status_result
apperso_qmi_power_down(
    apperso_qmi *qmi,
    void *client,
    uint32_t slot,
    apperso_qmi_status_detail *detail);

apperso_qmi_status_result
apperso_qmi_power_up(
    apperso_qmi *qmi,
    void *client,
    uint32_t slot,
    apperso_qmi_status_detail *detail);

/*
 * Code carried by the ApPersoException the original would throw for a
 * failed transaction: the transport or QMI service error, missing_code for an
 * absent required value, 0x57/0x65e for argument errors. A malformed response
 * (a port-only check) maps to 0x1f, the original catch-all value.
 */
uint32_t
apperso_qmi_exception_code(
    apperso_qmi_status_result result,
    const apperso_qmi_status_detail *detail,
    uint32_t missing_code);

#endif
