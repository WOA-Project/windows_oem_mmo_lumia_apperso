/*
 * apperso_expiration.c - temporary-unlock expiration owner.
 *
 * Recovered from the RPC component's expiration object (event creation
 * 0x16b80, start 0x147c4, wait setup 0x14b00/0x14bc8, callback 0x14d90,
 * stop 0x148a0). A temporary SIM unlock granted through remote unlock ends
 * at a time only NPETSEC knows, so the object registers an event with
 * NPETSEC and waits for it on the threadpool. When it fires, the OEM
 * device-manufacturer notification trigger is raised (so that the OEM
 * settings app can tell the user) and every SIM is re-evaluated, since the
 * SIM lock is active again.
 */

#include "apperso_expiration.h"

#include <string.h>

typedef int32_t (__cdecl *np_event_fn)(HANDLE event);
typedef int32_t (__cdecl *np_event_notify_fn)(HANDLE event, uint32_t lead_time);
typedef uint32_t (WINAPI *raise_trigger_fn)(const wchar_t *trigger_id);

/* OEM trigger raised when a temporary unlock expires (0x143c0). */
#define OEM_TRIGGER_MODULE              L"OemTriggerHelper.dll"
#define OEM_TRIGGER_FUNCTION            "RaiseDeviceManufacturerNotificationTrigger"
#define OEM_TRIGGER_EXPIRATION_ID       L"6B45152B-86DB-496C-98EC-8B3CEA02587D"

#ifdef APPERSO_STATIC_IMPORTS

/* Imported from OemTriggerHelper.dll, as in the original (defs\OemTriggerHelper.def). */
__declspec(dllimport) uint32_t WINAPI RaiseDeviceManufacturerNotificationTrigger(
    const wchar_t *trigger_id);

#endif

/* NPETSEC expiration notification functions. */
#define NP_REGISTER_EXPIRATION          "NPETSEC_SimlockRegisterUnlockExpirationNotification"
#define NP_UNREGISTER_EXPIRATION        "NPETSEC_SimlockUnregisterUnlockExpirationNotification"
#define NP_NOTIFY_BEFORE_EXPIRATION     "NPETSEC_SimlockNotifyBeforeTemporaryUnlockExpires"

/* Text recorded when NPETSEC lacks a function (as the original wrappers). */
#define NP_MISSING_TEXT                 "Operation not supported by the current NPETSEC.DLL."

/* Owner whose callback runs on the current thread (reentrancy guard). */
static __declspec(thread) apperso_expiration *callback_owner;

/*
 * Routine Description:
 *
 *     Tells whether the current thread is running the owner's expiration
 *     callback; start/stop from there would deadlock waiting for the
 *     threadpool callback to finish.
 */
int
apperso_expiration_in_callback(
    const apperso_expiration *owner)
{
    return owner && callback_owner == owner;
}

/*
 * Routine Description:
 *
 *     Calls one of the NPETSEC event functions with the owner's event and
 *     records the peer's last error, like every NPETSEC wrapper call.
 *
 * Arguments:
 *
 *     name - NPETSEC function name.
 *
 *     lead_time - Argument of the notify function.
 *
 *     notify - Nonzero for the (event, lead_time) notify signature.
 *
 * Return Value:
 *
 *     NPETSEC last error, or REMOTE_NP_MISSING.
 *
 * Locking:
 *
 *     Takes the peer lock exclusively.
 */
static uint32_t
call_peer_event(
    apperso_expiration *owner,
    const char *name,
    uint32_t lead_time,
    int notify)
{
    remote_npetsec *peer = owner->peer;
    FARPROC function;
    uint32_t result;
    const char *text;
    size_t i;

    AcquireSRWLockExclusive(&peer->lock);

    function = peer->initialized ? GetProcAddress(peer->module, name) : NULL;

    if (!function) {
        result = REMOTE_NP_MISSING;
        text = NP_MISSING_TEXT;
    } else {
        if (notify) {
            (void)((np_event_notify_fn)function)(owner->event, lead_time);
        } else {
            (void)((np_event_fn)function)(owner->event);
        }

        text = peer->last_error_str();
        result = (uint32_t)peer->last_error();
    }

    peer->error = (int32_t)result;

    for (i = 0; text && i < sizeof(peer->error_text) - 1 && text[i]; ++i) {
        peer->error_text[i] = text[i];
    }

    peer->error_text[i] = '\0';

    ReleaseSRWLockExclusive(&peer->lock);

    return result;
}

/*
 * Routine Description:
 *
 *     Threadpool wait callback (0x14d90). Re-arms the wait while the owner
 *     runs (a threadpool wait fires once per arming), then raises the OEM
 *     trigger and reports every used SIM session as changed.
 */
static void CALLBACK
expiration_wait_callback(
    PTP_CALLBACK_INSTANCE instance,
    void *context,
    PTP_WAIT wait,
    TP_WAIT_RESULT result)
{
    apperso_expiration *owner = (apperso_expiration *)context;
    int running;

    (void)instance;

    AcquireSRWLockExclusive(&owner->lock);

    running = owner->running;
    if (running) {
        SetThreadpoolWait(wait, owner->event, NULL);
    }

    ReleaseSRWLockExclusive(&owner->lock);

    if (running && result == WAIT_OBJECT_0) {
        apperso_expiration *previous = callback_owner;

        callback_owner = owner;

        (void)((raise_trigger_fn)owner->raise_trigger)(OEM_TRIGGER_EXPIRATION_ID);
        apperso_provider_notify_all_sessions(owner->provider);

        callback_owner = previous;
    }
}

/*
 * Routine Description:
 *
 *     Stops the threadpool wait (waiting for a running callback), closes the
 *     event and unloads the trigger module.
 */
static void
release_resources(
    apperso_expiration *owner)
{
    if (owner->wait) {
        AcquireSRWLockExclusive(&owner->lock);
        owner->running = 0;
        SetThreadpoolWait(owner->wait, NULL, NULL);
        ReleaseSRWLockExclusive(&owner->lock);

        WaitForThreadpoolWaitCallbacks(owner->wait, TRUE);
        CloseThreadpoolWait(owner->wait);
        owner->wait = NULL;
    }

    if (owner->event) {
        CloseHandle(owner->event);
    }

    if (owner->trigger_module) {
        FreeLibrary(owner->trigger_module);
    }

    owner->event = NULL;
    owner->trigger_module = NULL;
    owner->raise_trigger = NULL;
}

/*
 * Routine Description:
 *
 *     Original 0x147c4: loads the OEM trigger, creates the event and its
 *     threadpool wait and registers the event with NPETSEC. A failed
 *     registration unregisters and releases everything again.
 *
 * Arguments:
 *
 *     owner - Stopped owner.
 *
 *     peer - Open NPETSEC wrapper that outlives the owner.
 *
 *     provider - Started provider that outlives the owner.
 *
 * Return Value:
 *
 *     0, a Win32 error, REMOTE_NP_MISSING or the NPETSEC error.
 *
 * Locking:
 *
 *     The caller serializes start and stop; neither may be called from the
 *     owner's callback.
 */
uint32_t
apperso_expiration_start(
    apperso_expiration *owner,
    remote_npetsec *peer,
    apperso_provider *provider)
{
    uint32_t result;
    FARPROC register_fn, unregister_fn, notify_fn;

    if (!owner || !peer || !provider || !provider->session.qmi || !provider->session.client) {
        return ERROR_INVALID_PARAMETER;
    }

    if (owner->registered || owner->event || owner->wait || owner->trigger_module) {
        return ERROR_INVALID_PARAMETER;
    }

    memset(owner, 0, sizeof(*owner));
    InitializeSRWLock(&owner->lock);
    owner->peer = peer;
    owner->provider = provider;

    //
    // All three NPETSEC expiration functions are required up front, so that
    // a registered event can always be unregistered again.
    //

    AcquireSRWLockShared(&peer->lock);

    register_fn = peer->initialized ? GetProcAddress(peer->module, NP_REGISTER_EXPIRATION) :
                                      NULL;
    unregister_fn = peer->initialized ? GetProcAddress(peer->module, NP_UNREGISTER_EXPIRATION) :
                                        NULL;
    notify_fn = peer->initialized ? GetProcAddress(peer->module, NP_NOTIFY_BEFORE_EXPIRATION) :
                                    NULL;

    ReleaseSRWLockShared(&peer->lock);

    if (!register_fn || !unregister_fn || !notify_fn) {
        return REMOTE_NP_MISSING;
    }

    //
    // OEM trigger, event and threadpool wait.
    //

#ifdef APPERSO_STATIC_IMPORTS
    if (!GetModuleHandleExW(0, OEM_TRIGGER_MODULE, &owner->trigger_module)) {
        return GetLastError();
    }

    owner->raise_trigger = (FARPROC)RaiseDeviceManufacturerNotificationTrigger;
#else
    /* Host tests load a fixture library. */
    owner->trigger_module = LoadLibraryExW(OEM_TRIGGER_MODULE, NULL,
                                           LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
                                           LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!owner->trigger_module) {
        return GetLastError();
    }

    owner->raise_trigger = GetProcAddress(owner->trigger_module, OEM_TRIGGER_FUNCTION);
#endif
    if (!owner->raise_trigger) {
        result = GetLastError();
        release_resources(owner);
        return result;
    }

    /* Unnamed auto-reset event, as CreateEventExW(NULL, NULL, 0, 0x1f0003). */
    owner->event = CreateEventExW(NULL, NULL, 0, EVENT_ALL_ACCESS);
    if (!owner->event) {
        result = GetLastError();
        release_resources(owner);
        return result;
    }

    owner->wait = CreateThreadpoolWait(expiration_wait_callback, owner, NULL);
    if (!owner->wait) {
        result = GetLastError();
        release_resources(owner);
        return result;
    }

    owner->running = 1;
    SetThreadpoolWait(owner->wait, owner->event, NULL);

    //
    // Register the event with NPETSEC.
    //

    owner->registered = 1;

    result = call_peer_event(owner, NP_REGISTER_EXPIRATION, 0, 0);
    if (result) {
        uint32_t unregister_result = apperso_expiration_stop(owner);

        if (unregister_result) {
            return unregister_result;
        }
    }

    return result;
}

/*
 * Routine Description:
 *
 *     Original 0x148a0: unregisters the event from NPETSEC and releases the
 *     resources. A failed unregistration keeps everything for a retry: the
 *     peer may still hold the event handle, so it must not be closed.
 *
 * Return Value:
 *
 *     0, ERROR_BUSY from the owner's callback, or the NPETSEC error.
 */
uint32_t
apperso_expiration_stop(
    apperso_expiration *owner)
{
    uint32_t result;

    if (!owner) {
        return ERROR_INVALID_PARAMETER;
    }

    if (apperso_expiration_in_callback(owner)) {
        return ERROR_BUSY;
    }

    if (owner->registered) {
        result = call_peer_event(owner, NP_UNREGISTER_EXPIRATION, 0, 0);
        if (result) {
            return result;
        }

        owner->registered = 0;
    }

    release_resources(owner);

    return 0;
}

/*
 * Routine Description:
 *
 *     Asks NPETSEC to signal the event lead_time before the temporary
 *     unlock expires (RPC procedure 7, 0x15b30).
 *
 * Return Value:
 *
 *     NPETSEC last error, REMOTE_NP_MISSING or ERROR_INVALID_PARAMETER when
 *     the owner is not registered.
 */
uint32_t
apperso_expiration_notify_before(
    apperso_expiration *owner,
    uint32_t lead_time)
{
    if (!owner || !owner->registered) {
        return ERROR_INVALID_PARAMETER;
    }

    return call_peer_event(owner, NP_NOTIFY_BEFORE_EXPIRATION, lead_time, 1);
}
