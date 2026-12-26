/*
 * apperso_rpc_native.c - Windows RPC platform table and exported-object
 * configuration.
 *
 * Binds the RPC platform table to the RPCRT4 and SecurityRuntime functions
 * the original imports, and supplies the default configuration of the
 * exported singleton.
 *
 * The thin wrappers exist because the table is also filled with fakes by
 * the host tests; the production table only forwards to the runtime.
 */

#include "apperso_rpc_security.h"
#include "apperso_owner.h"
#include "apperso_rpc.h"

/* ------------------------------------------------------------------------ */
/* RPCRT4 forwarders                                                        */
/* ------------------------------------------------------------------------ */

static RPC_STATUS RPC_ENTRY
native_use_protocol(
    RPC_CSTR protocol,
    unsigned int max_calls,
    void *security)
{
    return RpcServerUseProtseqA(protocol, max_calls, security);
}

static RPC_STATUS RPC_ENTRY
native_register_interface(
    RPC_IF_HANDLE handle,
    UUID *uuid,
    RPC_MGR_EPV *epv,
    unsigned int flags,
    unsigned int max_calls,
    unsigned int max_size,
    RPC_IF_CALLBACK_FN *callback,
    void *security)
{
    return RpcServerRegisterIf3(handle, uuid, epv, flags, max_calls, max_size, callback, security);
}

static RPC_STATUS RPC_ENTRY
native_inquire_bindings(
    RPC_BINDING_VECTOR **bindings)
{
    return RpcServerInqBindings(bindings);
}

static RPC_STATUS RPC_ENTRY
native_register_endpoint(
    RPC_IF_HANDLE handle,
    RPC_BINDING_VECTOR *bindings,
    UUID_VECTOR *uuids,
    RPC_CSTR annotation)
{
    return RpcEpRegisterA(handle, bindings, uuids, annotation);
}

static RPC_STATUS RPC_ENTRY
native_free_bindings(
    RPC_BINDING_VECTOR **bindings)
{
    return RpcBindingVectorFree(bindings);
}

static RPC_STATUS RPC_ENTRY
native_unregister_interface(
    RPC_IF_HANDLE handle,
    UUID *uuid,
    int rundown)
{
    return RpcServerUnregisterIfEx(handle, uuid, rundown);
}

/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     Returns the RPCRT4 and SecurityRuntime functions used by the
 *     production server.
 *
 * Return Value:
 *
 *     Static platform table; never NULL.
 */
const apperso_rpc_platform *
apperso_rpc_native_platform(
    void)
{
    static const apperso_rpc_platform platform = {
        QueryTransientObjectSecurityDescriptor,
        FreeTransientObjectSecurityDescriptor,
        native_use_protocol,
        native_register_interface,
        native_inquire_bindings,
        native_register_endpoint,
        native_free_bindings,
        native_unregister_interface
    };

    return &platform;
}

/*
 * Routine Description:
 *
 *     Starts the generated apperso interface on the native RPC runtime.
 *
 * Return Value:
 *
 *     Result of apperso_owner_start_rpc.
 */
uint32_t
apperso_owner_start_native_rpc(
    apperso_owner *owner,
    apperso_provider *provider)
{
    return apperso_owner_start_rpc(owner, provider, apperso_rpc_v1_0_s_ifspec,
                                   apperso_rpc_native_platform());
}

/*
 * Routine Description:
 *
 *     Returns the dependencies of the exported singleton: the genuine
 *     NPETSEC and QMI modules and simlock.log (NULL paths select the
 *     original defaults), and the generated RPC interface registered
 *     through the native RPC and SecurityRuntime functions.
 *
 * Return Value:
 *
 *     Static configuration; never NULL.
 */
const apperso_owner_config *
apperso_owner_default_config(
    void)
{
    static apperso_owner_config config;

    config.npetsec_path = NULL;
    config.qmi_path = NULL;
    config.log_path = NULL;
    config.rpc_interface = apperso_rpc_v1_0_s_ifspec;
    config.rpc_platform = apperso_rpc_native_platform();

    return &config;
}
