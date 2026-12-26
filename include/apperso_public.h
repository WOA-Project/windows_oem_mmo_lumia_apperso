#ifndef APPERSO_PUBLIC_H
#define APPERSO_PUBLIC_H

/*
 * Public APPerso ABI.
 *
 * The declarations follow the QCDK header APPerso.h
 * (qcdk/threshold/latest/inc/APPerso.h, change 8455274), which documents the
 * eight exports of the original apperso.dll. That header includes
 * user_identity_module_v01.h, which is not part of the supplied QCDK tree;
 * the UIM enumerations it references are therefore carried here as 32-bit
 * integers with the public QMI UIM v01 values that the recovered code uses.
 */

#include <windows.h>
#include <stdint.h>

#include "apperso_callbacks.h"
#include "apperso_features.h"

#ifdef __cplusplus
extern "C" {
#endif

/* APPersoCheckStateEnum */
#define APPERSO_CHECK_NOT_READY             1
#define APPERSO_CHECK_FAIL                  2
#define APPERSO_CHECK_PASS                  3

/* APPersoNotificationMsgEnum */
#define APPERSO_NOTIFY_PERSO_CHECK_STATE    1
#define APPERSO_NOTIFY_DEPERSO_STATE        2

/* APPersoAsyncRequestMsgEnum */
#define APPERSO_REQUEST_GET_CHECK_STATE     1
#define APPERSO_REQUEST_DEACTIVATE          2
#define APPERSO_REQUEST_UNBLOCK             3

/* uim_perso_feature_status_enum_v01 values used by the original image. */
#define UIM_PERSO_FEATURE_STATUS_GW_NETWORK 0x00
#define UIM_PERSO_FEATURE_STATUS_UNKNOWN    0x0b

/* APPersoCheckState: response and notification payload (20 bytes). */
typedef struct apperso_check_state {
    DWORD wmril_index;
    uint32_t slot;
    uint32_t session_type;
    uint32_t feature;
    uint32_t state;
} apperso_check_state;

typedef apperso_notification_fn APPersoNotificationCallback;
typedef apperso_response_fn APPersoResponseCallback;

HRESULT APPerso_RegisterNotificationCallback(DWORD wmril_index,
                                             APPersoNotificationCallback callback);
HRESULT APPerso_RegisterResponseCallback(DWORD wmril_index,
                                         APPersoResponseCallback callback);
HRESULT APPerso_UnRegisterNotificationCallback(DWORD wmril_index);
HRESULT APPerso_GetSupportedPersoFeatures(DWORD *count,
                                          apperso_supported_feature features[]);
HRESULT APPerso_GetActivatedPersoFeatures(DWORD *count,
                                          apperso_activated_feature features[]);
HRESULT APPerso_GetPersoCheckState(DWORD wmril_index, uint32_t slot,
                                   uint32_t session_type, DWORD transaction);
HRESULT APPerso_DeactivatePersoFeature(uint32_t feature, DWORD key_length,
                                       const char *key, DWORD transaction);
HRESULT APPerso_UnblockPersoFeature(uint32_t feature, DWORD key_length,
                                    const char *key, DWORD transaction);

#ifdef __cplusplus
}
#endif

#endif
