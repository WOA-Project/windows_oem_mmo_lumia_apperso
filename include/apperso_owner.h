#ifndef APPERSO_OWNER_H
#define APPERSO_OWNER_H

/*
 * Process-wide APPerso object.
 *
 * Native C form of the original principal object (constructor 0x1c17c,
 * graph 0x1c3e0, initialization 0x1beec, destructor 0x1bfc4) with its
 * dependencies: NPETSEC wrapper, QMI modem client and state cache
 * (apperso_provider), simlock.log writer, activated-feature cache, FIFO
 * work dispatcher and RPC service. This is not the ARM32 C++ object layout.
 */

#include "apperso_callbacks.h"
#include "apperso_features.h"
#include "apperso_rpc_security.h"
#include "apperso_provider.h"
#include <stddef.h>

typedef struct apperso_owner apperso_owner;

/* Dependency locations; NULL members select the original defaults. */
typedef struct apperso_owner_config {
    const char *npetsec_path;               /* "npetsec.dll" */
    const char *qmi_path;                   /* host tests only; NULL = static import */
    const char *log_path;                   /* APPERSO_LOG_PATH */
    RPC_IF_HANDLE rpc_interface;            /* no RPC service when NULL */
    const apperso_rpc_platform *rpc_platform;
} apperso_owner_config;

/*
 * Configuration used by APPerso_RegisterNotificationCallback. The DLL build
 * supplies the generated RPC interface and the native platform; host tests
 * replace this function with a fixture configuration.
 */
const apperso_owner_config *
apperso_owner_default_config(
    void);

/*
 * Construct the object graph and publish it as the process singleton
 * (0x1c3e0). Fails if a singleton already exists.
 */
uint32_t
apperso_owner_construct(
    apperso_owner **owner,
    const apperso_owner_config *config);

/*
 * Original initialization (0x1beec): NPETSEC init, DPP item 7 and initial
 * activated record, dispatcher configuration, queued startup task. On
 * failure the object stays constructed but is not started, as in the
 * original where the exception leaves the published singleton behind.
 */
uint32_t
apperso_owner_initialize(
    apperso_owner *owner);

/* construct + initialize; a failed initialization destroys the object. */
uint32_t
apperso_owner_create(
    apperso_owner **owner,
    const char *peer_path);

uint32_t
apperso_owner_create_config(
    apperso_owner **owner,
    const apperso_owner_config *config);

/* Principal-object methods (vtable 0x3656c). */
uint32_t
apperso_owner_register_notification(
    apperso_owner *owner,
    uint32_t slot,
    uintptr_t callback);

uint32_t
apperso_owner_unregister_notification(
    apperso_owner *owner,
    uint32_t slot);

int
apperso_owner_has_notification(
    apperso_owner *owner);

uint32_t
apperso_owner_register_response(
    apperso_owner *owner,
    uint32_t slot,
    uintptr_t callback);

uint32_t
apperso_owner_read_supported(
    apperso_owner *owner,
    uint32_t *count,
    apperso_supported_feature *records);

uint32_t
apperso_owner_read_activated(
    apperso_owner *owner,
    uint32_t *count,
    apperso_activated_feature *records);

uint32_t
apperso_owner_get_check_state(
    apperso_owner *owner,
    uint32_t wmril_index,
    uint32_t slot,
    uint32_t session_type,
    uint32_t transaction);

uint32_t
apperso_owner_deactivate(
    apperso_owner *owner,
    uint32_t feature,
    const uint8_t *input,
    size_t length,
    uint32_t token);

/* Wait until every task queued so far has run (test and shutdown helper). */
uint32_t
apperso_owner_flush(
    apperso_owner *owner);

/*
 * RPC service start (0x13638) with an already started provider: interface
 * registration, then the expiration owner. Stop (0x136e4) reverses this:
 * expiration owner first, then interface unregistration. Failed shutdown
 * retains the remaining resources for a retry. Neither may be called from
 * the expiration wait callback.
 */
uint32_t
apperso_owner_start_rpc(
    apperso_owner *owner,
    apperso_provider *provider,
    RPC_IF_HANDLE interface_handle,
    const apperso_rpc_platform *platform);

uint32_t
apperso_owner_start_native_rpc(
    apperso_owner *owner,
    apperso_provider *provider);

uint32_t
apperso_owner_stop_rpc(
    apperso_owner *owner);

/*
 * Stop the dispatcher, RPC, QMI and NPETSEC and free the object. Callers
 * serialize destruction against other calls. From a worker or expiration
 * callback this fails without freeing; a failed RPC shutdown retains the
 * object for a later retry.
 */
uint32_t
apperso_owner_destroy(
    apperso_owner *owner);

#endif
