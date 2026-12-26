#ifndef APPERSO_STATUS_H
#define APPERSO_STATUS_H

/*
 * Status codes shared by the apperso sources.
 *
 * The exports and principal-object methods return HRESULTs; the work items
 * and QMI/NPETSEC helpers carry the 32-bit codes of the ApPersoException the
 * original throws, which are Win32 error values or peer error numbers.
 */

#include <windows.h>
#include <stdint.h>

/* Generic HRESULTs used by the exports and principal-object methods. */
#define APPERSO_E_FAIL                  UINT32_C(0x80004005)    /* E_FAIL */
#define APPERSO_E_INVALIDARG            UINT32_C(0x80070057)    /* E_INVALIDARG */
#define APPERSO_E_OUTOFMEMORY           UINT32_C(0x8007000e)    /* E_OUTOFMEMORY */

/* APPerso-specific HRESULTs of the original image. */
#define APPERSO_E_UNBLOCK_UNSUPPORTED   UINT32_C(0x81000005)    /* UnblockPersoFeature */
#define APPERSO_E_WRONG_KEY             UINT32_C(0x8100000a)    /* wrong control key */

/*
 * Code left by the original catch-all handlers (catch (...)) for anything
 * that is not an ApPersoException: ERROR_GEN_FAILURE.
 */
#define APPERSO_CATCH_ALL_CODE          ((uint32_t)ERROR_GEN_FAILURE)

#endif
