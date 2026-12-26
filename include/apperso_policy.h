#ifndef APPERSO_POLICY_H
#define APPERSO_POLICY_H

/*
 * SIM personalization policy.
 *
 * Recovered from the SIM-state work item (0x1e6ec, 0x1e3f4, 0x1e1a4, 0x1e030,
 * 0x1dec0, 0x1ddcc, 0x1dcf4, 0x1dbf8), the check-state work item (0x1d1a0)
 * and the state-cache predicates (0x23xxx/0x24xxx) they use. The QMI card
 * status is read from the provider; the four per-session check states that
 * the original keeps at state cache +0x18 are owned by the caller and guarded
 * by its lock.
 */

#include "apperso_logger.h"
#include "apperso_provider.h"
#include "apperso_public.h"
#include "remote_npetsec.h"

/* Provisioning sessions (uim_session_type_enum_v01 0..3). */
#define APPERSO_SESSION_COUNT           CARD_STATUS_SESSION_COUNT

/* Per-session check state values (state cache +0x18). */
#define APPERSO_SESSION_NOT_READY       APPERSO_CHECK_NOT_READY
#define APPERSO_SESSION_FAIL            APPERSO_CHECK_FAIL
#define APPERSO_SESSION_PASS            APPERSO_CHECK_PASS

/*
 * Principal-object interface +0x0c (0x1b834): broadcast a check-state
 * notification for (card slot, session) to every WMRIL instance.
 */
typedef void (*apperso_policy_notify_fn)(void *context, uint32_t slot, uint32_t session,
                                         uint32_t state, uint32_t feature);

typedef struct apperso_policy_context {
    apperso_provider *provider;     /* QMI modem client and card status */
    remote_npetsec *peer;           /* NPETSEC wrapper */
    apperso_logger *logger;         /* simlock.log */
    CRITICAL_SECTION *lock;         /* guards session_state */
    uint32_t *session_state;        /* APPERSO_SESSION_COUNT entries */
    const uint8_t *dpp;             /* DPP item 7 (8 bytes) */
    void *notify_context;           /* principal object */
    apperso_policy_notify_fn notify;
} apperso_policy_context;

/* 0x24b14: every session returns to "not ready". Caller holds no lock. */
void
apperso_policy_reset_sessions(
    const apperso_policy_context *context);

/*
 * 0x1e6ec: build both SIM identities, validate them through NPETSEC and run
 * the result policy. Returns 0, or the code of the original exception that
 * abandoned the work item.
 */
uint32_t
apperso_policy_run_sim_state(
    const apperso_policy_context *context,
    int32_t preferred_session);

/* 0x1d1a0: evaluate the APPersoCheckState answered for a request. */
void
apperso_policy_check_state(
    const apperso_policy_context *context,
    DWORD wmril_index,
    uint32_t slot,
    uint32_t session_type,
    apperso_check_state *result);

/* 0x24ccc: the 1X provisioning sessions (1 and 3) are always re-validated. */
int
apperso_policy_is_1x_session(
    uint32_t session_type);

/*
 * 0x24d0c: sessions whose application waits for the personalization check
 * (application state 4, personalization state 2). Returns the count.
 */
uint32_t
apperso_policy_get_perso_check_sessions(
    apperso_provider *provider,
    uint32_t sessions[APPERSO_SESSION_COUNT]);

#endif
