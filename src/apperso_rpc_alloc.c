/*
 * apperso_rpc_alloc.c - MIDL allocation routines of the generated server stub.
 */

#include <rpc.h>
#include <stdlib.h>

void *__RPC_USER MIDL_user_allocate(size_t size)
{
    return malloc(size);
}

void __RPC_USER MIDL_user_free(void *memory)
{
    free(memory);
}
