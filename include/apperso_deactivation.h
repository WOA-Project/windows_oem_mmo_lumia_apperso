#ifndef APPERSO_DEACTIVATION_H
#define APPERSO_DEACTIVATION_H

/*
 * NPETSEC session opening and deactivation result mapping used by the
 * initialization and the deactivation work item of apperso_owner.c.
 */

#include "apperso_callbacks.h"
#include "apperso_features.h"
#include "remote_npetsec.h"

/* NPETSEC_UnlockSimlock error for a wrong control key. */
#define NPETSEC_ERROR_WRONG_KEY         0x72

/* Maps an NPETSEC unlock result to the deactivation HRESULT. */
uint32_t
apperso_deactivation_map_result(
    uint32_t peer_result);

/* Opens NPETSEC with the original apperso log file name. */
uint32_t
apperso_npetsec_open(
    remote_npetsec *peer,
    const char *path);

#endif
