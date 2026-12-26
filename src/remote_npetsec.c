/*
 * remote_npetsec.c - dynamically loaded NPETSEC bridge.
 *
 * Shared by SimlockRemoteUnlock.dll and apperso.dll.  Each operation
 * resolves its NPETSEC export under the session lock, calls it, ignores the
 * direct return and records NPETSEC's global last error and text instead,
 * as the original wrappers do (SimlockRemoteUnlock 0xe0e4, 0xe194, 0xe290).
 */

#include "remote_npetsec.h"
#include <string.h>

//
// Defaults used by SimlockRemoteUnlock (original initializer 0x7344).
//

#define NPETSEC_MODULE_NAME         "npetsec.dll"
#define NPETSEC_REMOTE_LOG_NAME     "petsec_remoteunlockcsp.log"

//
// Bridge messages; the load and lookup texts are the original's.
//

#define NP_TEXT_ALREADY_OPEN        "NPETSEC session already open."
#define NP_TEXT_LOAD_FAILED         "Unable to load NPETSEC.DLL."
#define NP_TEXT_VITAL_MISSING       "Unable to load vital symbols from NPETSEC.DLL."
#define NP_TEXT_UNSUPPORTED         "Operation not supported by the current NPETSEC.DLL."

/*++

Routine Description:

    Records a status and its text in the session (original 0x750c, which
    copies at most 199 characters into a 200-byte buffer).

--*/

static void np_set_error(remote_npetsec *s, int32_t error, const char *text)
{
    size_t i = 0;

    s->error = error;
    if (text) {
        while (i < sizeof(s->error_text) - 1 && text[i]) {
            s->error_text[i] = text[i];
            ++i;
        }
    }

    s->error_text[i] = '\0';
}

/*++

Routine Description:

    Records NPETSEC's global last error and text after an operation.  The
    text is read first, as in the original.  The returned pointer belongs
    to NPETSEC and is copied immediately.

Return Value:

    The last error, 0 on success.

--*/

static uint32_t np_capture_last_error(remote_npetsec *s)
{
    const char *text = s->last_error_str();
    int32_t error = s->last_error();

    np_set_error(s, error, text);
    return (uint32_t)error;
}

/*++

Routine Description:

    Records REMOTE_NP_MISSING with the given text.

Return Value:

    REMOTE_NP_MISSING.

--*/

static uint32_t np_fail_missing(remote_npetsec *s, const char *text)
{
    np_set_error(s, (int32_t)REMOTE_NP_MISSING, text);
    return REMOTE_NP_MISSING;
}

/*++

Routine Description:

    Initializes a closed session.

--*/

void remote_np_init_session(remote_npetsec *s)
{
    memset(s, 0, sizeof(*s));
    InitializeSRWLock(&s->lock);
}

/*++

Routine Description:

    Opens npetsec.dll with the SimlockRemoteUnlock log name.

--*/

uint32_t remote_np_open(remote_npetsec *s)
{
    return remote_np_open_path(s, NPETSEC_MODULE_NAME);
}

/*++

Routine Description:

    Opens the given NPETSEC module with the SimlockRemoteUnlock log name.

--*/

uint32_t remote_np_open_path(remote_npetsec *s, const char *path)
{
    return remote_np_open_log_path(s, path, NPETSEC_REMOTE_LOG_NAME);
}

/*++

Routine Description:

    Loads an NPETSEC module, resolves its vital exports and initializes it
    (SimlockRemoteUnlock 0x7344).

    The module is loaded with LOAD_LIBRARY_SEARCH_DEFAULT_DIRS (0x1000).
    NPETSEC_Init, NPETSEC_InitSuppressedLogging, NPETSEC_Deinit,
    NPETSEC_LastError and NPETSEC_LastErrorStr must all exist.  NPETSEC_Init
    receives the log name and its outcome is taken from NPETSEC_LastError.
    On any failure the module is unloaded again; NPETSEC_Deinit is not
    called.

    Any reference counting across users is the caller's business; the
    SimlockRemoteUnlock provider keeps the original's process-wide count.

Arguments:

    s - Closed session.

    path - Module to load.

    log_name - Log file name passed to NPETSEC_Init.

Return Value:

    0, REMOTE_NP_MISSING (null argument, session already open, module or
    vital export missing), or the NPETSEC_Init last error.

--*/

uint32_t remote_np_open_log_path(remote_npetsec *s, const char *path, const char *log_name)
{
    uint32_t result;

    if (!s || !path || !log_name) {
        return REMOTE_NP_MISSING;
    }

    AcquireSRWLockExclusive(&s->lock);
    if (s->module) {
        result = np_fail_missing(s, NP_TEXT_ALREADY_OPEN);
        goto done;
    }

    s->module = LoadLibraryExA(path, NULL, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!s->module) {
        result = np_fail_missing(s, NP_TEXT_LOAD_FAILED);
        goto done;
    }

    s->init = (remote_np_init_fn)GetProcAddress(s->module, "NPETSEC_Init");
    s->init_suppressed = (remote_np_init_fn)GetProcAddress(s->module, "NPETSEC_InitSuppressedLogging");
    s->deinit = (remote_np_deinit_fn)GetProcAddress(s->module, "NPETSEC_Deinit");
    s->last_error = (remote_np_last_error_fn)GetProcAddress(s->module, "NPETSEC_LastError");
    s->last_error_str = (remote_np_last_error_str_fn)GetProcAddress(s->module, "NPETSEC_LastErrorStr");
    if (!s->init || !s->init_suppressed || !s->deinit || !s->last_error || !s->last_error_str) {
        result = np_fail_missing(s, NP_TEXT_VITAL_MISSING);
        FreeLibrary(s->module);
        s->module = NULL;
        goto done;
    }

    (void)s->init(log_name);
    result = np_capture_last_error(s);
    if (result != 0) {
        FreeLibrary(s->module);
        s->module = NULL;
        goto done;
    }

    s->initialized = 1;

done:
    ReleaseSRWLockExclusive(&s->lock);
    return result;
}

/*++

Routine Description:

    Deinitializes and unloads NPETSEC and forgets every resolved export
    (SimlockRemoteUnlock 0xe07c).  The caller must ensure that no operation
    on this session is still running or will start.

--*/

void remote_np_close(remote_npetsec *s)
{
    if (!s) {
        return;
    }

    AcquireSRWLockExclusive(&s->lock);
    if (s->module) {
        if (s->initialized) {
            s->deinit();
        }

        FreeLibrary(s->module);
        s->module = NULL;
    }

    s->initialized = 0;
    s->init = NULL;
    s->init_suppressed = NULL;
    s->deinit = NULL;
    s->last_error = NULL;
    s->last_error_str = NULL;
    s->status = NULL;
    s->active = NULL;
    s->unlock = NULL;
    s->dpp_read = NULL;
    np_set_error(s, 0, NULL);
    ReleaseSRWLockExclusive(&s->lock);
}

/*++

Routine Description:

    Reads the 48-byte SIM-lock status record through
    NPETSEC_GetSimlockStatus (SimlockRemoteUnlock 0xe0e4).

Arguments:

    context - Session.

    status - Receives the record.

Return Value:

    0, REMOTE_NP_MISSING (closed session or missing export), or the
    NPETSEC last error.

--*/

uint32_t remote_np_read_status(void *context, uint8_t status[48])
{
    remote_npetsec *s = (remote_npetsec *)context;
    uint32_t result;

    if (!s || !status) {
        return REMOTE_NP_MISSING;
    }

    AcquireSRWLockExclusive(&s->lock);
    if (s->initialized && !s->status) {
        s->status = (remote_np_status_fn)GetProcAddress(s->module, "NPETSEC_GetSimlockStatus");
    }

    if (!s->initialized || !s->status) {
        result = np_fail_missing(s, NP_TEXT_UNSUPPORTED);
    } else {
        (void)s->status(status);
        result = np_capture_last_error(s);
    }

    ReleaseSRWLockExclusive(&s->lock);
    return result;
}

/*++

Routine Description:

    Reads the SIM-lock active flag through NPETSEC_IsSimlockActive
    (SimlockRemoteUnlock 0xe290).

Return Value:

    0, REMOTE_NP_MISSING, or the NPETSEC last error.

--*/

uint32_t remote_np_read_active(void *context, uint32_t *active)
{
    remote_npetsec *s = (remote_npetsec *)context;
    uint32_t result;

    if (!s || !active) {
        return REMOTE_NP_MISSING;
    }

    AcquireSRWLockExclusive(&s->lock);
    if (s->initialized && !s->active) {
        s->active = (remote_np_active_fn)GetProcAddress(s->module, "NPETSEC_IsSimlockActive");
    }

    if (!s->initialized || !s->active) {
        result = np_fail_missing(s, NP_TEXT_UNSUPPORTED);
    } else {
        (void)s->active(active);
        result = np_capture_last_error(s);
    }

    ReleaseSRWLockExclusive(&s->lock);
    return result;
}

/*++

Routine Description:

    Submits an unlock code through NPETSEC_UnlockSimlock
    (SimlockRemoteUnlock 0xe194).

Arguments:

    context - Session.

    kind - Lock level; only the low byte is passed, zero-extended, as the
        original does ("kind & 0xff").

    code - 20 code bytes without a terminator.  NPETSEC reads at most 20
        bytes (strnlen).

Return Value:

    0, REMOTE_NP_MISSING, or the NPETSEC last error.

--*/

uint32_t remote_np_submit(void *context, uint32_t kind, const uint8_t code[20])
{
    remote_npetsec *s = (remote_npetsec *)context;
    uint32_t result;

    if (!s || !code) {
        return REMOTE_NP_MISSING;
    }

    AcquireSRWLockExclusive(&s->lock);
    if (s->initialized && !s->unlock) {
        s->unlock = (remote_np_unlock_fn)GetProcAddress(s->module, "NPETSEC_UnlockSimlock");
    }

    if (!s->initialized || !s->unlock) {
        result = np_fail_missing(s, NP_TEXT_UNSUPPORTED);
    } else {
        (void)s->unlock((uint8_t)kind, (const char *)code);
        result = np_capture_last_error(s);
    }

    ReleaseSRWLockExclusive(&s->lock);
    return result;
}

/*++

Routine Description:

    Reads a DPP item through NPETSEC_DppItemRead.  Used by apperso only.

Return Value:

    0, REMOTE_NP_MISSING, or the NPETSEC last error.

--*/

uint32_t remote_np_read_dpp(remote_npetsec *s, int32_t identifier,
                            uint32_t offset, void *output, uint32_t length)
{
    uint32_t result;

    if (!s || !output) {
        return REMOTE_NP_MISSING;
    }

    AcquireSRWLockExclusive(&s->lock);
    if (s->initialized && !s->dpp_read) {
        s->dpp_read = (remote_np_dpp_read_fn)GetProcAddress(s->module, "NPETSEC_DppItemRead");
    }

    if (!s->initialized || !s->dpp_read) {
        result = np_fail_missing(s, NP_TEXT_UNSUPPORTED);
    } else {
        (void)s->dpp_read(identifier, offset, output, length);
        result = np_capture_last_error(s);
    }

    ReleaseSRWLockExclusive(&s->lock);
    return result;
}
