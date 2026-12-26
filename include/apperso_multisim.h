#ifndef APPERSO_MULTISIM_H
#define APPERSO_MULTISIM_H

/*
 * Two-slot SIM identity build and NPETSEC multi-SIM validation (original
 * SIM-state work item prefix 0x1e3f4 / 0x1e1a4).
 */

#include "apperso_provider.h"
#include "remote_npetsec.h"

/* Serialized identity of one slot inside the NPETSEC input. */
#define APPERSO_IDENTITY_SIZE           26

/* NPETSEC_ValidateMultiSim input and output buffer sizes. */
#define APPERSO_VALIDATE_INPUT_SIZE     56
#define APPERSO_VALIDATE_OUTPUT_SIZE    256

/* Elementary files read per slot: EF IMSI, EF GID1, EF GID2. */
#define APPERSO_IDENTITY_FILE_COUNT     3

/* Card slots validated together. */
#define APPERSO_SLOT_COUNT              2

/* Validation input, output and the details of how they were obtained. */
typedef struct apperso_multisim_result {
    /* The two 26-byte slot identities in a zeroed 56-byte NPETSEC input. */
    uint8_t identities[APPERSO_VALIDATE_INPUT_SIZE];

    /* NPETSEC_ValidateMultiSim output. */
    uint8_t validation_output[APPERSO_VALIDATE_OUTPUT_SIZE];

    /* Provisioning session selected per slot, or APPERSO_SESSION_INVALID. */
    int32_t sessions[APPERSO_SLOT_COUNT];

    /* Result of each attempted file read (IGNORED when not attempted). */
    apperso_qmi_status_result read_results[APPERSO_SLOT_COUNT][APPERSO_IDENTITY_FILE_COUNT];

    /* Original 0x22bbc exception code of each read (0 on success). */
    uint32_t read_codes[APPERSO_SLOT_COUNT][APPERSO_IDENTITY_FILE_COUNT];

    /* NPETSEC last error after validation. */
    uint32_t peer_error;
} apperso_multisim_result;

/*
 * Executes the recovered two-slot QMI/NPETSEC validation prefix (0x1e3f4,
 * 0x1e1a4). The result policy that follows is in apperso_policy.c.
 */
uint32_t
apperso_multisim_validate(
    apperso_provider *provider,
    remote_npetsec *peer,
    int32_t preferred_session,
    apperso_multisim_result *result);

#endif
