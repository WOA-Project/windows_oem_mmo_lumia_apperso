#ifndef APPERSO_RPC_MANAGER_H
#define APPERSO_RPC_MANAGER_H

/*
 * Dependencies of the RPC managers (apperso_rpc_manager.c). The owner
 * attaches the NPETSEC wrapper at construction and the started provider and
 * expiration owner when the RPC service starts. Detaching waits for
 * in-flight manager calls.
 */

#include "remote_npetsec.h"
#include "apperso_provider.h"
#include "apperso_expiration.h"

/* The peer must stay alive until detach has completed. */
int
apperso_rpc_attach_peer(
    remote_npetsec *peer);

void
apperso_rpc_detach_peer(
    remote_npetsec *peer);

/* Keep the started provider and its QMI peer alive until detach completes. */
int
apperso_rpc_attach_provider(
    apperso_provider *provider);

void
apperso_rpc_detach_provider(
    apperso_provider *provider);

/* Detach before stopping the expiration owner. */
int
apperso_rpc_attach_expiration(
    apperso_expiration *expiration);

void
apperso_rpc_detach_expiration(
    apperso_expiration *expiration);

#endif
