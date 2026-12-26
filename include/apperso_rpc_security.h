#ifndef APPERSO_RPC_SECURITY_H
#define APPERSO_RPC_SECURITY_H

#include <Windows.h>
#include <rpc.h>
#include <SecurityRuntime.h>

/*
 * RPC runtime and SecurityRuntime functions used to register the server
 * (the original imports them statically). Host tests substitute a fake
 * table; apperso_rpc_native_platform returns the real one.
 */

typedef struct apperso_rpc_platform {
    NTSTATUS (WINAPI *query)(TransientObject_Type, LPCWSTR, PSECURITY_DESCRIPTOR *);
    void (WINAPI *free_descriptor)(PSECURITY_DESCRIPTOR);
    RPC_STATUS (RPC_ENTRY *use_protocol)(RPC_CSTR, unsigned int, void *);
    RPC_STATUS (RPC_ENTRY *register_interface)(RPC_IF_HANDLE, UUID *, RPC_MGR_EPV *,
        unsigned int, unsigned int, unsigned int, RPC_IF_CALLBACK_FN *, void *);
    RPC_STATUS (RPC_ENTRY *inquire_bindings)(RPC_BINDING_VECTOR **);
    RPC_STATUS (RPC_ENTRY *register_endpoint)(RPC_IF_HANDLE, RPC_BINDING_VECTOR *,
        UUID_VECTOR *, RPC_CSTR);
    RPC_STATUS (RPC_ENTRY *free_bindings)(RPC_BINDING_VECTOR **);
    RPC_STATUS (RPC_ENTRY *unregister_interface)(RPC_IF_HANDLE, UUID *, int);
} apperso_rpc_platform;

/* Step at which apperso_rpc_server_start failed. */
typedef enum apperso_rpc_stage {
    APPERSO_RPC_OK,
    APPERSO_RPC_INVALID_STATE,
    APPERSO_RPC_QUERY_PORT_SECURITY,        /* DefaultRpcAccess descriptor */
    APPERSO_RPC_USE_PROTOCOL,               /* RpcServerUseProtseqA */
    APPERSO_RPC_QUERY_INTERFACE_SECURITY,   /* InteropRPC\\Interface descriptor */
    APPERSO_RPC_REGISTER_INTERFACE,         /* RpcServerRegisterIf3 */
    APPERSO_RPC_INQUIRE_BINDINGS,           /* RpcServerInqBindings */
    APPERSO_RPC_REGISTER_ENDPOINT           /* RpcEpRegisterA */
} apperso_rpc_stage;

typedef struct apperso_rpc_result {
    apperso_rpc_stage stage;
    unsigned long status;           /* NTSTATUS or RPC_STATUS of the stage */
    RPC_STATUS cleanup_status;      /* unregistration after a late failure */
} apperso_rpc_result;

typedef struct apperso_rpc_server {
    RPC_IF_HANDLE interface_handle;
    const apperso_rpc_platform *platform;
    int registered;
} apperso_rpc_server;

/* Zero-initialize the server and keep the platform table alive until stop. */
apperso_rpc_result
apperso_rpc_server_start(
    apperso_rpc_server *server,
    RPC_IF_HANDLE interface_handle,
    const apperso_rpc_platform *platform);

RPC_STATUS
apperso_rpc_server_stop(
    apperso_rpc_server *server);

const apperso_rpc_platform *
apperso_rpc_native_platform(
    void);

#endif
