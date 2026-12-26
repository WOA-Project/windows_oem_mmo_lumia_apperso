#ifndef APPERSO_EXPIRATION_H
#define APPERSO_EXPIRATION_H

/*
 * Temporary-unlock expiration owner (RPC component start 0x147c4, stop
 * 0x148a0): the event NPETSEC signals when a temporary SIM unlock ends, its
 * threadpool wait and the OEM notification trigger raised from it.
 */

#include "apperso_provider.h"
#include "remote_npetsec.h"

typedef struct apperso_expiration {
    SRWLOCK lock;                   /* guards running against the wait callback */
    remote_npetsec *peer;           /* NPETSEC wrapper (not owned) */
    apperso_provider *provider;     /* started provider (not owned) */
    HANDLE event;                   /* auto-reset event registered with NPETSEC */
    PTP_WAIT wait;                  /* threadpool wait on event */
    HMODULE trigger_module;         /* OemTriggerHelper.dll */
    FARPROC raise_trigger;          /* RaiseDeviceManufacturerNotificationTrigger */
    int running;                    /* the wait is re-armed while set */
    int registered;                 /* event registered with NPETSEC */
} apperso_expiration;

/*
 * Zero-initialize before first start. The peer and started provider must
 * outlive this object. Calls to start and stop are serialized by the caller
 * and must not originate in its callback. A failed stop retains resources
 * and must be retried before destroying them.
 */
uint32_t
apperso_expiration_start(
    apperso_expiration *owner,
    remote_npetsec *peer,
    apperso_provider *provider);

uint32_t
apperso_expiration_stop(
    apperso_expiration *owner);

/* RPC procedure 7: NPETSEC signals the event lead_time before expiration. */
uint32_t
apperso_expiration_notify_before(
    apperso_expiration *owner,
    uint32_t lead_time);

/* Nonzero on the thread running the owner's expiration callback. */
int
apperso_expiration_in_callback(
    const apperso_expiration *owner);

#endif
