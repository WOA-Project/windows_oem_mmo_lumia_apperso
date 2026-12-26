/*
 * apperso_rpc_security.c - RPC interface registration with OS security.
 *
 * Recovered from the RPC component's registration (0x13b8c) and
 * unregistration (0x1407c): ncalrpc with the default ALPC port security
 * descriptor, interface registration restricted to secure local callers
 * with the interop RPC transient-object descriptor, and endpoint
 * registration. The platform table makes the RPC runtime replaceable in
 * host tests.
 */

#include "apperso_rpc_security.h"

/* Maximum concurrent calls on the protocol sequence and the interface. */
#define RPC_PROTSEQ_MAX_CALLS           10
#define RPC_INTERFACE_MAX_CALLS         0x4d2

/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Unregisters the interface (0x1407c), waiting for outstanding calls.
 *     An interface the runtime no longer knows counts as unregistered, so
 *     a second stop, or a stop after the runtime dropped the interface,
 *     leaves the server clean instead of stuck in the registered state.
 *
 * Arguments:
 *
 *     server - Server to stop; NULL or never started is accepted.
 *
 * Return Value:
 *
 *     RPC status of RpcServerUnregisterIfEx (RPC_S_OK when not registered).
 */
RPC_STATUS
apperso_rpc_server_stop(
    apperso_rpc_server *server)
{
    RPC_STATUS status;

    if (server == NULL || !server->registered) {
        return RPC_S_OK;
    }

    status = server->platform->unregister_interface(server->interface_handle, NULL, TRUE);

    if (status == RPC_S_OK ||
        status == RPC_S_UNKNOWN_MGR_TYPE ||
        status == RPC_S_UNKNOWN_IF) {

        server->registered = 0;
        server->platform = NULL;
        server->interface_handle = NULL;
    }

    return status;
}

/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Registers the interface (0x13b8c). After the interface is registered,
 *     a failing binding or endpoint step unregisters it again and reports
 *     that cleanup status, so a failed start never leaves a half-registered
 *     interface behind.
 *
 * Arguments:
 *
 *     server - Zero-initialized or stopped server.
 *
 *     interface_handle - Generated server interface specification.
 *
 *     platform - RPC/SecurityRuntime functions; must outlive the server.
 *
 * Return Value:
 *
 *     Failing stage and its status (APPERSO_RPC_OK on success).
 */
apperso_rpc_result
apperso_rpc_server_start(
    apperso_rpc_server *server,
    RPC_IF_HANDLE interface_handle,
    const apperso_rpc_platform *platform)
{
    apperso_rpc_result result = { APPERSO_RPC_OK, 0, RPC_S_OK };
    PSECURITY_DESCRIPTOR descriptor = NULL;
    RPC_BINDING_VECTOR *bindings = NULL;
    NTSTATUS ntstatus;
    RPC_STATUS status;

    if (server == NULL || server->registered || interface_handle == NULL ||
        platform == NULL || platform->query == NULL || platform->free_descriptor == NULL ||
        platform->use_protocol == NULL || platform->register_interface == NULL ||
        platform->inquire_bindings == NULL || platform->register_endpoint == NULL ||
        platform->free_bindings == NULL || platform->unregister_interface == NULL) {

        result.stage = APPERSO_RPC_INVALID_STATE;
        return result;
    }

    //
    // 1. ncalrpc with the default ALPC port security.
    //

    ntstatus = platform->query(TransientObject_Type_AlpcPort, L"DefaultRpcAccess", &descriptor);
    if (ntstatus < 0) {
        result.stage = APPERSO_RPC_QUERY_PORT_SECURITY;
        result.status = (unsigned long)ntstatus;
        return result;
    }

    status = platform->use_protocol((RPC_CSTR)"ncalrpc", RPC_PROTSEQ_MAX_CALLS, descriptor);
    platform->free_descriptor(descriptor);

    if (status != RPC_S_OK) {
        result.stage = APPERSO_RPC_USE_PROTOCOL;
        result.status = status;
        return result;
    }

    //
    // 2. Secure, local-only, auto-listening interface protected by the
    //    interop RPC interface descriptor.
    //

    descriptor = NULL;
    ntstatus = platform->query(TransientObject_Type_Rpc, OBJPATH_INTEROP_RPC_INTERFACE,
        &descriptor);
    if (ntstatus < 0) {
        result.stage = APPERSO_RPC_QUERY_INTERFACE_SECURITY;
        result.status = (unsigned long)ntstatus;
        return result;
    }

    status = platform->register_interface(interface_handle, NULL, NULL,
        RPC_IF_AUTOLISTEN | RPC_IF_ALLOW_SECURE_ONLY | RPC_IF_ALLOW_LOCAL_ONLY,
        RPC_INTERFACE_MAX_CALLS, 0, NULL, descriptor);
    platform->free_descriptor(descriptor);

    if (status != RPC_S_OK) {
        result.stage = APPERSO_RPC_REGISTER_INTERFACE;
        result.status = status;
        return result;
    }

    //
    // 3. Endpoint registration. From here on a failure must unregister the
    //    interface again.
    //

    server->interface_handle = interface_handle;
    server->platform = platform;
    server->registered = 1;

    status = platform->inquire_bindings(&bindings);

    if (status != RPC_S_OK) {
        result.stage = APPERSO_RPC_INQUIRE_BINDINGS;
        result.status = status;
    } else {
        status = platform->register_endpoint(interface_handle, bindings, NULL, NULL);
        if (status != RPC_S_OK) {
            result.stage = APPERSO_RPC_REGISTER_ENDPOINT;
            result.status = status;
        }
    }

    if (bindings != NULL) {
        (void)platform->free_bindings(&bindings);
    }

    if (result.stage != APPERSO_RPC_OK) {
        result.cleanup_status = apperso_rpc_server_stop(server);
    }

    return result;
}
