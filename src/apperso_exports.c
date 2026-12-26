/*
 * apperso_exports.c - the self-contained apperso.dll export.
 *
 * The remaining seven exports operate on the process-wide APPerso object and
 * are implemented in apperso_owner.c.
 */

#include "apperso_public.h"
#include "apperso_status.h"

/*
 * APPerso_UnblockPersoFeature (export ordinal 8, RVA 0x19d64)
 *
 * Routine Description:
 *
 *     The original never forwards its arguments: after optional WPP tracing
 *     it returns 0x81000005 for every input, so unblocking a feature with a
 *     PUK is reported as unsupported without touching the singleton.
 *
 * Return Value:
 *
 *     APPERSO_E_UNBLOCK_UNSUPPORTED.
 */
HRESULT
APPerso_UnblockPersoFeature(
    uint32_t feature,
    DWORD key_length,
    const char *key,
    DWORD transaction)
{
    UNREFERENCED_PARAMETER(feature);
    UNREFERENCED_PARAMETER(key_length);
    UNREFERENCED_PARAMETER(key);
    UNREFERENCED_PARAMETER(transaction);

    return (HRESULT)APPERSO_E_UNBLOCK_UNSUPPORTED;
}
