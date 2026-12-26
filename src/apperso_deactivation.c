/*
 * apperso_deactivation.c - NPETSEC session and deactivation helpers.
 *
 * Used by the initialization (0x1b230) and the deactivation work item
 * (0x1d824) of apperso_owner.c.
 */

#include "apperso_deactivation.h"
#include "apperso_status.h"

/* NPETSEC log file name passed by the original initialization (0x1b230). */
#define APPERSO_NPETSEC_LOG             "C:\\test\\npetsec_apperso.log"

/*
 * Routine Description:
 *
 *     Opens the NPETSEC session with the log file name the original passes
 *     to NPETSEC_Init (0x1b230).
 *
 * Arguments:
 *
 *     peer - Initialized, closed NPETSEC wrapper.
 *
 *     path - NPETSEC module path.
 *
 * Return Value:
 *
 *     0, REMOTE_NP_MISSING or the NPETSEC_Init last error.
 */
uint32_t
apperso_npetsec_open(
    remote_npetsec *peer,
    const char *path)
{
    return remote_np_open_log_path(peer, path, APPERSO_NPETSEC_LOG);
}

/*
 * Routine Description:
 *
 *     Result helper 0x1d7d4: maps the NPETSEC_UnlockSimlock last error to
 *     the HRESULT reported to the deactivation response callback.
 *
 * Return Value:
 *
 *     S_OK for success, APPERSO_E_WRONG_KEY for a wrong control key (0x72),
 *     otherwise APPERSO_E_FAIL.
 */
uint32_t
apperso_deactivation_map_result(
    uint32_t peer_result)
{
    if (!peer_result) {
        return 0;
    }

    if (peer_result == NPETSEC_ERROR_WRONG_KEY) {
        return APPERSO_E_WRONG_KEY;
    }

    return APPERSO_E_FAIL;
}
