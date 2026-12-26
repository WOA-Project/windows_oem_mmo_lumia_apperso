/*
 * apperso_owner.c - process-wide APPerso object and its seven exports.
 *
 * Recovered from the principal object (vtable 0x3656c and its seven
 * secondary interfaces), the work dispatcher (0x1e94c, worker 0x1ec84) and
 * the work items it runs:
 *
 *   startup          0x1ac00 -> 0x1d5ac -> 0x1b294
 *   QMI restart      0x1ac8c -> 0x1d6c0 -> 0x1b48c
 *   SIM state        0x1b0d4 -> 0x1e6ec          (apperso_policy.c)
 *   check state      0x1af6c -> 0x1d1a0          (apperso_policy.c)
 *   deactivation     0x1ad18 -> 0x1d824
 *
 * All slow work (QMI transactions, NPETSEC calls, client callbacks) runs on
 * one worker thread in FIFO order, so the exports return immediately and
 * answer through the registered response callbacks.
 *
 * Callbacks into the client are made without holding the object lock, from a
 * snapshot of the registered pointers. The original exports share the
 * singleton without synchronization; the port protects it with an SRW lock
 * and keeps the object alive while an export uses it.
 */

#include "apperso_owner.h"
#include "apperso_status.h"
#include "apperso_deactivation.h"
#include "apperso_expiration.h"
#include "apperso_logger.h"
#include "apperso_policy.h"
#include "apperso_public.h"
#include "apperso_rpc_manager.h"

#include <windows.h>
#include <string.h>

#define APPERSO_NPETSEC_DLL         "npetsec.dll"

/* Worker idle interval configured at 0x1eab4: the thread exits when idle. */
#define APPERSO_WORKER_IDLE_MS      60000

/* DPP item read during initialization (0x1f700). */
#define APPERSO_DPP_ITEM            7
#define APPERSO_DPP_LENGTH          8

/* Initial activated record appended by 0x1f750: feature 0, 10/10 retries. */
#define APPERSO_INITIAL_FEATURE     0
#define APPERSO_INITIAL_RETRIES     10

/* A failed deactivation below this many control-key retries restarts at 10. */
#define APPERSO_MINIMUM_RETRIES     4

/* Deactivation input: 20 control-key bytes, optionally a selector digit. */
#define APPERSO_KEY_LENGTH          20
#define APPERSO_KEY_WITH_SELECTOR   21
#define APPERSO_DEFAULT_SELECTOR    7

/* QMI error callback value for a service that went away (qmi_err_codes.h). */
#define QMI_SERVICE_ERR             (-2)

typedef enum apperso_task_kind {
    APPERSO_TASK_STARTUP,
    APPERSO_TASK_QMI_RESTART,
    APPERSO_TASK_SIM_STATE,
    APPERSO_TASK_CHECK_STATE,
    APPERSO_TASK_DEACTIVATE,
    APPERSO_TASK_FLUSH              /* port-only: signals an event */
} apperso_task_kind;

/* One queued work item; owned by the queue, freed after it ran. */
typedef struct apperso_task {
    struct apperso_task *next;
    apperso_task_kind kind;

    union {
        int32_t preferred_session;  /* SIM_STATE */

        struct {
            DWORD wmril_index;
            uint32_t slot;
            uint32_t session_type;
            DWORD transaction;
        } check;                    /* CHECK_STATE */

        struct {
            uint32_t feature;
            uint32_t transaction;
            uint8_t selector;
            uint8_t key[APPERSO_KEY_WITH_SELECTOR];
        } deactivate;               /* DEACTIVATE: copy of the caller's key */

        HANDLE flushed;             /* FLUSH */
    } u;
} apperso_task;

struct apperso_owner {
    CRITICAL_SECTION lock;

    /* Configuration. */
    char npetsec_path[MAX_PATH];
    char qmi_path[MAX_PATH];
    RPC_IF_HANDLE rpc_interface;
    const apperso_rpc_platform *rpc_platform;

    /* Object state. */
    int sim_state_queued;           /* a SIM-state item was ever queued */
    int stopping;                   /* the worker exits once the queue is empty */
    int finalized;                  /* dependencies released */

    /* Callback slots (+0x50 notification, +0x58 response). */
    apperso_callback_state callbacks;

    /* Activated-feature cache (+0x80). */
    uint8_t dpp[APPERSO_DPP_LENGTH];
    apperso_activated_feature activated[1];
    uint32_t activated_count;

    /* Per-session check states (state cache +0x18). */
    uint32_t session_state[APPERSO_SESSION_COUNT];

    /* Dependencies. */
    remote_npetsec peer;
    int peer_closed;
    apperso_qmi qmi;
    apperso_provider provider;
    apperso_logger logger;
    apperso_policy_context policy;

    /* Work dispatcher. */
    HANDLE work_event;              /* auto-reset: work queued or stop */
    HANDLE thread;
    DWORD worker_id;
    int worker_running;
    int dispatcher_ready;           /* configured by initialization */
    int free_on_worker_exit;        /* last unregister came from the worker */
    apperso_task *queue_head;
    apperso_task *queue_tail;

    /* RPC service. */
    SRWLOCK rpc_lock;               /* serializes RPC start/stop/finalize */
    apperso_provider *rpc_provider;
    apperso_expiration expiration;
    apperso_rpc_server rpc_server;
};

/*
 * singleton_owner is the published object of the exports; constructed_owner
 * stays set until the object is freed, so that a second object cannot be
 * built while the first is still shutting down.
 */
static SRWLOCK singleton_lock = SRWLOCK_INIT;
static apperso_owner *singleton_owner;
static apperso_owner *constructed_owner;

static void owner_free(apperso_owner *owner);
static uint32_t owner_release_dependencies(apperso_owner *owner);

/* ------------------------------------------------------------------------ */
/* Client callbacks                                                         */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     0x1a970 (with 0x1a8a8): invokes one notification callback. Events
 *     0x2e and 0x37 are written only when the slot has a callback.
 */
static void
notify_client(
    apperso_owner *owner,
    uint32_t slot,
    uint32_t kind,
    void *payload,
    uint32_t length)
{
    apperso_callback_state snapshot;

    apperso_callbacks_init(&snapshot);

    EnterCriticalSection(&owner->lock);
    snapshot.notification[slot] = owner->callbacks.notification[slot];
    LeaveCriticalSection(&owner->lock);

    if (!snapshot.notification[slot]) {
        return;
    }

    if (kind == APPERSO_NOTIFY_PERSO_CHECK_STATE) {
        if (payload) {
            const apperso_check_state *state = (const apperso_check_state *)payload;

            apperso_log2(&owner->logger, APPERSO_LOG_CHECK_NOTIFICATION, state->slot,
                         state->state);
        }
    } else if (kind == APPERSO_NOTIFY_DEPERSO_STATE) {
        apperso_log1(&owner->logger, APPERSO_LOG_DEPERSO_NOTIFICATION,
                     length / sizeof(apperso_activated_feature));
    }

    apperso_callbacks_notify(&snapshot, slot, kind, payload, length);
}

/*
 * Routine Description:
 *
 *     0x1aaac (with 0x1a90c): invokes one response callback. Events 0x2d
 *     and 0x36 are written only when the slot has a callback.
 */
static void
respond_client(
    apperso_owner *owner,
    uint32_t slot,
    uint32_t kind,
    uint32_t token,
    void *payload,
    uint32_t length,
    uint32_t result)
{
    apperso_callback_state snapshot;

    if (slot >= APPERSO_WMRIL_COUNT) {
        return;
    }

    apperso_callbacks_init(&snapshot);

    EnterCriticalSection(&owner->lock);
    snapshot.response[slot] = owner->callbacks.response[slot];
    LeaveCriticalSection(&owner->lock);

    if (!snapshot.response[slot]) {
        return;
    }

    if (kind == APPERSO_REQUEST_GET_CHECK_STATE) {
        if (payload) {
            const apperso_check_state *state = (const apperso_check_state *)payload;

            apperso_log3(&owner->logger, APPERSO_LOG_CHECK_RESPONSE, result, state->slot,
                         state->state);
        }
    } else if (kind == APPERSO_REQUEST_DEACTIVATE) {
        apperso_log1(&owner->logger, APPERSO_LOG_DEPERSO_RESPONSE, result);
    }

    apperso_callbacks_respond(&snapshot, slot, kind, token, payload, length, result);
}

/*
 * Routine Description:
 *
 *     Interface +0x0c (0x1b834): broadcasts a perso check-state
 *     notification to both WMRIL instances (apperso_policy_notify_fn).
 */
static void
broadcast_check_state(
    void *context,
    uint32_t slot,
    uint32_t session,
    uint32_t state,
    uint32_t feature)
{
    apperso_owner *owner = (apperso_owner *)context;
    uint32_t wmril;

    for (wmril = 0; wmril < APPERSO_WMRIL_COUNT; ++wmril) {
        apperso_check_state payload;

        payload.wmril_index = wmril;
        payload.slot = slot;
        payload.session_type = session;
        payload.feature = feature;
        payload.state = state;

        notify_client(owner, wmril, APPERSO_NOTIFY_PERSO_CHECK_STATE, &payload,
                      sizeof(payload));
    }
}

/* ------------------------------------------------------------------------ */
/* Work dispatcher                                                          */
/* ------------------------------------------------------------------------ */

static void task_run(apperso_owner *owner, apperso_task *task);

/*
 * Routine Description:
 *
 *     Worker (0x1ec84): runs queued tasks in FIFO order. The thread ends
 *     after the idle interval, or once a stop has been requested and the
 *     queue is empty. A later enqueue starts a new worker.
 */
static DWORD WINAPI
dispatcher_worker(
    void *context)
{
    apperso_owner *owner = (apperso_owner *)context;
    int free_owner = 0;

    for (;;) {
        apperso_task *task;

        EnterCriticalSection(&owner->lock);

        task = owner->queue_head;
        if (task) {
            owner->queue_head = task->next;
            if (!owner->queue_head) {
                owner->queue_tail = NULL;
            }

            LeaveCriticalSection(&owner->lock);

            task_run(owner, task);
            HeapFree(GetProcessHeap(), 0, task);
            continue;
        }

        if (owner->stopping) {
            owner->worker_running = 0;
            free_owner = owner->free_on_worker_exit;
            LeaveCriticalSection(&owner->lock);
            break;
        }

        LeaveCriticalSection(&owner->lock);

        if (WaitForSingleObject(owner->work_event, APPERSO_WORKER_IDLE_MS) == WAIT_TIMEOUT) {
            EnterCriticalSection(&owner->lock);

            if (!owner->queue_head && !owner->stopping) {
                owner->worker_running = 0;
                LeaveCriticalSection(&owner->lock);
                return 0;
            }

            LeaveCriticalSection(&owner->lock);
        }
    }

    /*
     * The last callback was unregistered from a callback on this thread:
     * the object is released here, after the worker can no longer use it.
     */
    if (free_owner) {
        if (owner_release_dependencies(owner) == 0) {
            owner_free(owner);
        }
    }

    return 0;
}

/*
 * Routine Description:
 *
 *     Enqueue (0x1ea30): appends a task and makes sure a worker runs. The
 *     original dereferences an unconfigured dispatcher; the port refuses.
 *
 * Return Value:
 *
 *     0, or APPERSO_E_FAIL. The task is freed on failure.
 */
static uint32_t
dispatcher_enqueue(
    apperso_owner *owner,
    apperso_task *task)
{
    uint32_t result = 0;

    task->next = NULL;

    EnterCriticalSection(&owner->lock);

    if (!owner->dispatcher_ready || owner->stopping) {
        result = APPERSO_E_FAIL;
    } else {
        if (!owner->worker_running) {
            if (owner->thread) {
                /* The previous worker has left its loop; reap it. */
                WaitForSingleObject(owner->thread, INFINITE);
                CloseHandle(owner->thread);
                owner->thread = NULL;
            }

            owner->thread = CreateThread(NULL, 0, dispatcher_worker, owner, 0,
                                         &owner->worker_id);
            owner->worker_running = owner->thread != NULL;
        }

        if (!owner->worker_running) {
            result = APPERSO_E_FAIL;
        } else {
            if (owner->queue_tail) {
                owner->queue_tail->next = task;
            } else {
                owner->queue_head = task;
            }

            owner->queue_tail = task;
            SetEvent(owner->work_event);
        }
    }

    LeaveCriticalSection(&owner->lock);

    if (result) {
        HeapFree(GetProcessHeap(), 0, task);
    }

    return result;
}

/* Allocates a zeroed work item of the given kind (NULL on exhaustion). */
static apperso_task *
task_allocate(
    apperso_task_kind kind)
{
    apperso_task *task = (apperso_task *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                   sizeof(*task));
    if (task) {
        task->kind = kind;
    }

    return task;
}

/* Queues a work item without arguments (startup, QMI restart). */
static uint32_t
queue_task(
    apperso_owner *owner,
    apperso_task_kind kind)
{
    apperso_task *task = task_allocate(kind);

    if (!task) {
        return APPERSO_E_OUTOFMEMORY;
    }

    return dispatcher_enqueue(owner, task);
}

/*
 * Routine Description:
 *
 *     0x1b0d4: queues SIM-state validation for a preferred session. The
 *     "queued once" flag is set even if the allocation fails, as in the
 *     original.
 */
static uint32_t
queue_sim_state(
    apperso_owner *owner,
    int32_t preferred_session)
{
    apperso_task *task = task_allocate(APPERSO_TASK_SIM_STATE);

    EnterCriticalSection(&owner->lock);
    owner->sim_state_queued = 1;
    LeaveCriticalSection(&owner->lock);

    if (!task) {
        return APPERSO_E_OUTOFMEMORY;
    }

    task->u.preferred_session = preferred_session;

    return dispatcher_enqueue(owner, task);
}

/*
 * Routine Description:
 *
 *     Waits until every work item queued before this call has run. Port
 *     only (tests and shutdown).
 *
 * Return Value:
 *
 *     0, APPERSO_E_FAIL from the worker itself or when the dispatcher is
 *     not accepting work, or APPERSO_E_OUTOFMEMORY.
 */
uint32_t
apperso_owner_flush(
    apperso_owner *owner)
{
    apperso_task *task;
    HANDLE flushed;
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    /* The worker would wait for itself. */
    EnterCriticalSection(&owner->lock);

    if (owner->worker_running && owner->worker_id == GetCurrentThreadId()) {
        LeaveCriticalSection(&owner->lock);
        return APPERSO_E_FAIL;
    }

    LeaveCriticalSection(&owner->lock);

    flushed = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!flushed) {
        return APPERSO_E_FAIL;
    }

    task = task_allocate(APPERSO_TASK_FLUSH);
    if (!task) {
        CloseHandle(flushed);
        return APPERSO_E_OUTOFMEMORY;
    }

    task->u.flushed = flushed;

    result = dispatcher_enqueue(owner, task);
    if (!result) {
        WaitForSingleObject(flushed, INFINITE);
    }

    CloseHandle(flushed);

    return result;
}

/* ------------------------------------------------------------------------ */
/* QMI provider callbacks                                                   */
/* ------------------------------------------------------------------------ */

/*
 * Interface +0x08 (0x1b974): a provisioning session changed state; queue
 * its validation. Runs under the provider lock, so it only queues.
 */
static void
on_session_change(
    void *context,
    uint32_t session)
{
    apperso_owner *owner = (apperso_owner *)context;

    (void)queue_sim_state(owner, (int32_t)session);
    apperso_log1(&owner->logger, APPERSO_LOG_CARD_CHANGE, 0);
}

/*
 * Interface +0x04 (0x1b9f0): QMI client error. When the service went away
 * the cached status and session states are reset and the client is
 * restarted from the worker.
 */
static void
on_qmi_error(
    void *context,
    int32_t error)
{
    apperso_owner *owner = (apperso_owner *)context;

    apperso_log1(&owner->logger, APPERSO_LOG_QMI_ERROR, (uint32_t)error);

    if (error != QMI_SERVICE_ERR) {
        return;
    }

    apperso_provider_reset_status(&owner->provider);
    apperso_policy_reset_sessions(&owner->policy);
    (void)queue_task(owner, APPERSO_TASK_QMI_RESTART);
}

/* ------------------------------------------------------------------------ */
/* Work items                                                               */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     QMI client initialization (0x228b4) with its event 0x28. A failed
 *     start has already released the client, as the original cleanup
 *     handler does.
 *
 * Return Value:
 *
 *     0 on success, the failure code otherwise (0x1f for a failure without
 *     one, such as a missing QMI library).
 */
static uint32_t
start_qmi_client(
    apperso_owner *owner)
{
    apperso_qmi_start_detail detail;
    uint32_t code = 0;

    memset(&detail, 0, sizeof(detail));

    if (!owner->qmi.module &&
        !(owner->qmi_path[0] ? apperso_qmi_open_path(&owner->qmi, owner->qmi_path) :
                               apperso_qmi_open(&owner->qmi))) {

        code = APPERSO_CATCH_ALL_CODE;
    } else if (!owner->provider.session.client) {
        if (apperso_provider_start_session(&owner->provider, &owner->qmi, &detail) !=
            APPERSO_QMI_START_OK) {

            code = detail.error ? (uint32_t)detail.error : APPERSO_CATCH_ALL_CODE;
        }
    }

    apperso_log1(&owner->logger, APPERSO_LOG_QMI_INIT, code);

    return code;
}

/*
 * Routine Description:
 *
 *     Startup (0x1b294): resets the cached status, initializes the QMI
 *     client, starts the RPC service and loads the initial card status. Any
 *     failure ends the task, as the original exception does.
 */
static void
run_startup(
    apperso_owner *owner)
{
    apperso_provider_reset_status(&owner->provider);

    if (start_qmi_client(owner)) {
        return;
    }

    if (owner->rpc_interface && owner->rpc_platform) {
        if (apperso_owner_start_rpc(owner, &owner->provider, owner->rpc_interface,
                                    owner->rpc_platform)) {
            return;
        }
    }

    (void)apperso_provider_load_status(&owner->provider);
}

/* QMI restart (0x1b48c): release the client (0x22020), then initialize it. */
static void
run_qmi_restart(
    apperso_owner *owner)
{
    if (owner->provider.session.client && apperso_provider_stop(&owner->provider) != 0) {
        return;
    }

    (void)start_qmi_client(owner);
}

/* Check state (0x1d1a0, answered through interface +0x10 at 0x1b790). */
static void
run_check_state(
    apperso_owner *owner,
    const apperso_task *task)
{
    apperso_check_state result;

    apperso_policy_check_state(&owner->policy, task->u.check.wmril_index, task->u.check.slot,
                               task->u.check.session_type, &result);

    respond_client(owner, task->u.check.wmril_index, APPERSO_REQUEST_GET_CHECK_STATE,
                   task->u.check.transaction, &result, sizeof(result), 0);
}

/*
 * Routine Description:
 *
 *     Deactivation (0x1d824): submits the control key to NPETSEC, updates
 *     the activated cache, answers through interface +0x14 (0x1b604) and
 *     notifies the remaining records (0x1b570).
 *
 *     Success clears the cache. A failure consumes one control-key retry of
 *     every record; below APPERSO_MINIMUM_RETRIES the counter restarts at
 *     10 (NPETSEC enforces the real limit). A successful deactivation also
 *     re-validates every session that waits for the personalization check,
 *     because the SIM may now be accepted.
 */
static void
run_deactivate(
    apperso_owner *owner,
    const apperso_task *task)
{
    apperso_activated_feature records[ARRAYSIZE(owner->activated)];
    uint32_t sessions[APPERSO_SESSION_COUNT];
    uint32_t result, count, i, slot;

    result = apperso_deactivation_map_result(
        remote_np_submit(&owner->peer, task->u.deactivate.selector, task->u.deactivate.key));

    EnterCriticalSection(&owner->lock);

    if ((int32_t)result < 0) {
        for (i = 0; i < owner->activated_count; ++i) {
            --owner->activated[i].ck_retries_left;

            if (owner->activated[i].ck_retries_left < APPERSO_MINIMUM_RETRIES) {
                owner->activated[i].ck_retries_left = APPERSO_INITIAL_RETRIES;
            }
        }
    } else {
        owner->activated_count = 0;
    }

    count = owner->activated_count;
    if (count) {
        memcpy(records, owner->activated, count * sizeof(records[0]));
    }

    LeaveCriticalSection(&owner->lock);

    for (slot = 0; slot < APPERSO_WMRIL_COUNT; ++slot) {
        respond_client(owner, slot, APPERSO_REQUEST_DEACTIVATE, task->u.deactivate.transaction,
                       NULL, 0, result);
    }

    if ((int32_t)result >= 0) {
        count = apperso_policy_get_perso_check_sessions(&owner->provider, sessions);

        for (i = 0; i < count; ++i) {
            (void)queue_sim_state(owner, (int32_t)sessions[i]);
        }

        EnterCriticalSection(&owner->lock);
        count = owner->activated_count;
        LeaveCriticalSection(&owner->lock);
    }

    for (slot = 0; slot < APPERSO_WMRIL_COUNT; ++slot) {
        notify_client(owner, slot, APPERSO_NOTIFY_DEPERSO_STATE, count ? records : NULL,
                      count * (uint32_t)sizeof(records[0]));
    }
}

/* Dispatches one work item on the worker thread (0x1ec84 body). */
static void
task_run(
    apperso_owner *owner,
    apperso_task *task)
{
    switch (task->kind) {
    case APPERSO_TASK_STARTUP:
        run_startup(owner);
        break;

    case APPERSO_TASK_QMI_RESTART:
        run_qmi_restart(owner);
        break;

    case APPERSO_TASK_SIM_STATE:
        (void)apperso_policy_run_sim_state(&owner->policy, task->u.preferred_session);
        break;

    case APPERSO_TASK_CHECK_STATE:
        run_check_state(owner, task);
        break;

    case APPERSO_TASK_DEACTIVATE:
        run_deactivate(owner, task);
        break;

    case APPERSO_TASK_FLUSH:
        SetEvent(task->u.flushed);
        break;
    }
}

/* ------------------------------------------------------------------------ */
/* RPC service                                                              */
/* ------------------------------------------------------------------------ */

/*
 * Routine Description:
 *
 *     0x136e4: stops the expiration owner (0x148a0) first, then unregisters
 *     the interface (0x1407c), then detaches the provider from the
 *     managers. Each step that fails leaves the later ones in place.
 *
 * Locking:
 *
 *     Caller holds rpc_lock exclusively.
 */
static uint32_t
stop_rpc_locked(
    apperso_owner *owner)
{
    uint32_t result;

    apperso_rpc_detach_expiration(&owner->expiration);

    result = apperso_expiration_stop(&owner->expiration);
    if (result) {
        return result;
    }

    if (owner->rpc_server.registered) {
        result = apperso_rpc_server_stop(&owner->rpc_server);
        if (owner->rpc_server.registered) {
            return result;
        }
    }

    if (owner->rpc_provider) {
        apperso_rpc_detach_provider(owner->rpc_provider);
    }

    owner->rpc_provider = NULL;

    return 0;
}

/*
 * Routine Description:
 *
 *     Stops the RPC service (original order: expiration owner, then the
 *     interface). A failure leaves the remaining parts for a retry.
 *
 * Return Value:
 *
 *     0, APPERSO_E_FAIL from the expiration callback, or the failing
 *     NPETSEC/RPC status.
 */
uint32_t
apperso_owner_stop_rpc(
    apperso_owner *owner)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    if (apperso_expiration_in_callback(&owner->expiration)) {
        return APPERSO_E_FAIL;
    }

    AcquireSRWLockExclusive(&owner->rpc_lock);
    result = stop_rpc_locked(owner);
    ReleaseSRWLockExclusive(&owner->rpc_lock);

    return result;
}

/*
 * Routine Description:
 *
 *     0x13638: attaches the started provider to the managers, registers the
 *     interface (0x13b8c), then starts the expiration owner (0x147c4) and
 *     attaches it. Any failure undoes the steps already taken.
 *
 * Return Value:
 *
 *     0, APPERSO_E_INVALIDARG, APPERSO_E_FAIL, or the RPC/NPETSEC status of
 *     the failing step (or of a failing cleanup).
 */
uint32_t
apperso_owner_start_rpc(
    apperso_owner *owner,
    apperso_provider *provider,
    RPC_IF_HANDLE interface_handle,
    const apperso_rpc_platform *platform)
{
    apperso_rpc_result rpc_result;
    uint32_t result, cleanup;
    int attached = 0;

    if (!owner || !provider || !interface_handle || !platform) {
        return APPERSO_E_INVALIDARG;
    }

    if (apperso_expiration_in_callback(&owner->expiration)) {
        return APPERSO_E_FAIL;
    }

    AcquireSRWLockExclusive(&owner->rpc_lock);

    EnterCriticalSection(&owner->lock);
    result = owner->finalized || owner->peer_closed || owner->rpc_provider ? APPERSO_E_FAIL : 0;
    LeaveCriticalSection(&owner->lock);

    if (!result && !apperso_rpc_attach_provider(provider)) {
        result = APPERSO_E_FAIL;
    }

    if (!result) {
        owner->rpc_provider = provider;
        attached = 1;

        rpc_result = apperso_rpc_server_start(&owner->rpc_server, interface_handle, platform);
        if (rpc_result.stage != APPERSO_RPC_OK) {
            result = rpc_result.status ? (uint32_t)rpc_result.status : APPERSO_E_FAIL;
        }
    }

    if (!result) {
        result = apperso_expiration_start(&owner->expiration, &owner->peer, provider);
    }

    if (!result && !apperso_rpc_attach_expiration(&owner->expiration)) {
        result = APPERSO_E_FAIL;
    }

    if (result && attached) {
        cleanup = stop_rpc_locked(owner);
        if (cleanup) {
            result = cleanup;
        }
    }

    ReleaseSRWLockExclusive(&owner->rpc_lock);

    return result;
}

/* ------------------------------------------------------------------------ */
/* Construction, initialization and destruction                             */
/* ------------------------------------------------------------------------ */

/* Copies a configured module path or its default. */
static void
copy_path(
    char *destination,
    const char *source,
    const char *fallback)
{
    strcpy_s(destination, MAX_PATH, source ? source : fallback);
}

/*
 * Routine Description:
 *
 *     Constructor 0x1c17c and object graph 0x1c3e0: allocates the single
 *     process-wide object, builds its dependencies (none loaded yet) and
 *     publishes it as the singleton.
 *
 * Arguments:
 *
 *     output - Receives the object.
 *
 *     config - Module paths and RPC interface.
 *
 * Return Value:
 *
 *     0, APPERSO_E_FAIL when an object already exists, or
 *     APPERSO_E_OUTOFMEMORY.
 *
 * Locking:
 *
 *     Takes the singleton lock exclusively.
 */
uint32_t
apperso_owner_construct(
    apperso_owner **output,
    const apperso_owner_config *config)
{
    apperso_owner *owner;

    if (!output || !config) {
        return APPERSO_E_INVALIDARG;
    }

    *output = NULL;

    AcquireSRWLockExclusive(&singleton_lock);

    if (constructed_owner) {
        ReleaseSRWLockExclusive(&singleton_lock);
        return APPERSO_E_FAIL;
    }

    owner = (apperso_owner *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*owner));
    if (!owner) {
        ReleaseSRWLockExclusive(&singleton_lock);
        return APPERSO_E_OUTOFMEMORY;
    }

    owner->work_event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!owner->work_event) {
        HeapFree(GetProcessHeap(), 0, owner);
        ReleaseSRWLockExclusive(&singleton_lock);
        return APPERSO_E_FAIL;
    }

    InitializeCriticalSection(&owner->lock);
    InitializeSRWLock(&owner->rpc_lock);

    copy_path(owner->npetsec_path, config->npetsec_path, APPERSO_NPETSEC_DLL);
    copy_path(owner->qmi_path, config->qmi_path, "");
    owner->rpc_interface = config->rpc_interface;
    owner->rpc_platform = config->rpc_platform;

    remote_np_init_session(&owner->peer);
    apperso_qmi_init(&owner->qmi);
    apperso_provider_init(&owner->provider, owner, on_session_change, on_qmi_error);
    apperso_logger_init(&owner->logger, config->log_path);

    /* State cache construction (0x24a50) starts every session "not ready". */
    owner->policy.provider = &owner->provider;
    owner->policy.peer = &owner->peer;
    owner->policy.logger = &owner->logger;
    owner->policy.lock = &owner->lock;
    owner->policy.session_state = owner->session_state;
    owner->policy.dpp = owner->dpp;
    owner->policy.notify_context = owner;
    owner->policy.notify = broadcast_check_state;
    apperso_policy_reset_sessions(&owner->policy);

    /* The RPC managers share the NPETSEC wrapper from construction on. */
    if (!apperso_rpc_attach_peer(&owner->peer)) {
        apperso_logger_destroy(&owner->logger);
        apperso_provider_destroy(&owner->provider);
        DeleteCriticalSection(&owner->lock);
        CloseHandle(owner->work_event);
        HeapFree(GetProcessHeap(), 0, owner);
        ReleaseSRWLockExclusive(&singleton_lock);
        return APPERSO_E_FAIL;
    }

    constructed_owner = owner;
    singleton_owner = owner;
    *output = owner;

    ReleaseSRWLockExclusive(&singleton_lock);

    return 0;
}

/*
 * Routine Description:
 *
 *     Initialization 0x1beec: NPETSEC init (logged, never fatal), DPP item
 *     7, the initial activated record, the dispatcher and the queued startup
 *     work item (QMI client, RPC service, initial card status).
 *
 * Return Value:
 *
 *     0, or the DPP/queue error. A failure leaves the object constructed
 *     and published, as the original's catch-all does.
 */
uint32_t
apperso_owner_initialize(
    apperso_owner *owner)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    /* 0x1b230: NPETSEC initialization; its result is only logged. */
    result = apperso_npetsec_open(&owner->peer, owner->npetsec_path);
    apperso_log1(&owner->logger, APPERSO_LOG_NPETSEC_INIT, result);

    /*
     * 0x1faa4: DPP item 7 (a failure raises and ends initialization), then
     * the initial activated record (0, 10, 10).
     */
    result = remote_np_read_dpp(&owner->peer, APPERSO_DPP_ITEM, 0, owner->dpp,
                                APPERSO_DPP_LENGTH);
    if (result) {
        return result;
    }

    EnterCriticalSection(&owner->lock);

    owner->activated[0].feature = APPERSO_INITIAL_FEATURE;
    owner->activated[0].ck_retries_left = APPERSO_INITIAL_RETRIES;
    owner->activated[0].puk_retries_left = APPERSO_INITIAL_RETRIES;
    owner->activated_count = 1;

    /* 0x1eab4: configure the dispatcher. */
    owner->dispatcher_ready = 1;

    LeaveCriticalSection(&owner->lock);

    /* 0x1ac00: queue the startup task. */
    return queue_task(owner, APPERSO_TASK_STARTUP);
}

/* Construct and initialize; a failed initialization destroys the object. */
uint32_t
apperso_owner_create_config(
    apperso_owner **output,
    const apperso_owner_config *config)
{
    uint32_t result, cleanup;

    result = apperso_owner_construct(output, config);
    if (result) {
        return result;
    }

    result = apperso_owner_initialize(*output);
    if (result) {
        cleanup = apperso_owner_destroy(*output);
        if (!cleanup) {
            *output = NULL;
        }
    }

    return result;
}

/* apperso_owner_create_config with only the NPETSEC path configured. */
uint32_t
apperso_owner_create(
    apperso_owner **output,
    const char *peer_path)
{
    apperso_owner_config config;

    if (!peer_path) {
        return APPERSO_E_INVALIDARG;
    }

    memset(&config, 0, sizeof(config));
    config.npetsec_path = peer_path;

    return apperso_owner_create_config(output, &config);
}

/*
 * Routine Description:
 *
 *     Releases every dependency (destructor 0x1bfc4 after the dispatcher
 *     stopped): RPC service, QMI client, NPETSEC. Idempotent, so that a
 *     failed RPC shutdown can be retried.
 *
 * Return Value:
 *
 *     0, the RPC/NPETSEC stop status, or APPERSO_E_FAIL for a failed QMI
 *     release.
 */
static uint32_t
owner_release_dependencies(
    apperso_owner *owner)
{
    uint32_t result;

    AcquireSRWLockExclusive(&owner->rpc_lock);

    result = stop_rpc_locked(owner);

    if (!result) {
        if (owner->provider.session.client && apperso_provider_stop(&owner->provider) != 0) {
            result = APPERSO_E_FAIL;
        }
    }

    if (!result && !owner->peer_closed) {
        apperso_rpc_detach_peer(&owner->peer);
        remote_np_close(&owner->peer);
        owner->peer_closed = 1;
    }

    ReleaseSRWLockExclusive(&owner->rpc_lock);

    if (!result) {
        EnterCriticalSection(&owner->lock);
        owner->finalized = 1;
        LeaveCriticalSection(&owner->lock);
    }

    return result;
}

/*
 * Routine Description:
 *
 *     Unpublishes the object, frees the remaining work items (signalling
 *     flush waiters), unloads QMI and frees the object. The worker has
 *     exited.
 */
static void
owner_free(
    apperso_owner *owner)
{
    apperso_task *task;

    AcquireSRWLockExclusive(&singleton_lock);

    if (singleton_owner == owner) {
        singleton_owner = NULL;
    }

    if (constructed_owner == owner) {
        constructed_owner = NULL;
    }

    ReleaseSRWLockExclusive(&singleton_lock);

    while ((task = owner->queue_head) != NULL) {
        owner->queue_head = task->next;

        if (task->kind == APPERSO_TASK_FLUSH) {
            SetEvent(task->u.flushed);
        }

        HeapFree(GetProcessHeap(), 0, task);
    }

    apperso_qmi_close(&owner->qmi);
    apperso_provider_destroy(&owner->provider);
    apperso_logger_destroy(&owner->logger);

    if (owner->thread) {
        CloseHandle(owner->thread);
    }

    CloseHandle(owner->work_event);
    DeleteCriticalSection(&owner->lock);
    HeapFree(GetProcessHeap(), 0, owner);
}

/*
 * Routine Description:
 *
 *     Drops the exports' last reference (unregistration of the last
 *     notification callback): stops the dispatcher after the queued tasks
 *     ran, releases the dependencies and frees the object.
 *
 *     From the worker itself the object cannot join its own thread: with
 *     defer set, the worker releases and frees the object when it leaves its
 *     loop.
 *
 * Return Value:
 *
 *     0, or APPERSO_E_FAIL (from a callback, or a failed release that keeps
 *     the object allocated rather than freeing memory still in use).
 */
static uint32_t
owner_release_last_reference(
    apperso_owner *owner,
    int defer)
{
    HANDLE thread = NULL;

    if (apperso_expiration_in_callback(&owner->expiration)) {
        return APPERSO_E_FAIL;
    }

    EnterCriticalSection(&owner->lock);

    if (owner->worker_running && owner->worker_id == GetCurrentThreadId()) {
        if (!defer) {
            LeaveCriticalSection(&owner->lock);
            return APPERSO_E_FAIL;
        }

        owner->stopping = 1;
        owner->free_on_worker_exit = 1;
        SetEvent(owner->work_event);
        LeaveCriticalSection(&owner->lock);
        return 0;
    }

    owner->stopping = 1;
    if (owner->worker_running) {
        SetEvent(owner->work_event);
    }

    thread = owner->thread;
    owner->thread = NULL;

    LeaveCriticalSection(&owner->lock);

    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }

    if (owner_release_dependencies(owner)) {
        return APPERSO_E_FAIL;
    }

    owner_free(owner);

    return 0;
}

/*
 * Routine Description:
 *
 *     Destructor 0x1bfc4: stops the worker after the queued work ran, then
 *     releases the RPC service, QMI client and NPETSEC and frees the object.
 *
 * Return Value:
 *
 *     0, APPERSO_E_FAIL when called from the worker or the expiration
 *     callback, or the RPC/peer failure (the object is kept for a retry).
 */
uint32_t
apperso_owner_destroy(
    apperso_owner *owner)
{
    uint32_t result;
    HANDLE thread;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    if (apperso_expiration_in_callback(&owner->expiration)) {
        return APPERSO_E_FAIL;
    }

    EnterCriticalSection(&owner->lock);

    if (owner->worker_running && owner->worker_id == GetCurrentThreadId()) {
        LeaveCriticalSection(&owner->lock);
        return APPERSO_E_FAIL;
    }

    owner->stopping = 1;
    if (owner->worker_running) {
        SetEvent(owner->work_event);
    }

    thread = owner->thread;
    owner->thread = NULL;

    LeaveCriticalSection(&owner->lock);

    if (thread) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
    }

    /* Keep the exact RPC/peer failure for a retry. */
    result = owner_release_dependencies(owner);
    if (result) {
        return result;
    }

    owner_free(owner);

    return 0;
}

/* ------------------------------------------------------------------------ */
/* Principal object methods (vtable 0x3656c)                                */
/* ------------------------------------------------------------------------ */

/* +0x08 (0x1be80): a slot accepts one non-null notification callback. */
uint32_t
apperso_owner_register_notification(
    apperso_owner *owner,
    uint32_t slot,
    uintptr_t callback)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    EnterCriticalSection(&owner->lock);
    result = apperso_callbacks_register_notification(&owner->callbacks, slot, callback);
    LeaveCriticalSection(&owner->lock);

    return result;
}

/* +0x10 (0x1bdcc): only a populated slot can be cleared. */
uint32_t
apperso_owner_unregister_notification(
    apperso_owner *owner,
    uint32_t slot)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    EnterCriticalSection(&owner->lock);
    result = apperso_callbacks_unregister_notification(&owner->callbacks, slot);
    LeaveCriticalSection(&owner->lock);

    return result;
}

/* +0x24 (0x1bb68): either notification slot is populated. */
int
apperso_owner_has_notification(
    apperso_owner *owner)
{
    int result;

    if (!owner) {
        return 0;
    }

    EnterCriticalSection(&owner->lock);
    result = apperso_callbacks_has_notification(&owner->callbacks);
    LeaveCriticalSection(&owner->lock);

    return result;
}

/* +0x0c (0x1be30): response callbacks may be replaced or cleared. */
uint32_t
apperso_owner_register_response(
    apperso_owner *owner,
    uint32_t slot,
    uintptr_t callback)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    EnterCriticalSection(&owner->lock);
    result = apperso_callbacks_register_response(&owner->callbacks, slot, callback);
    LeaveCriticalSection(&owner->lock);

    return result;
}

/* +0x14 (0x1bd80 -> 0x1f9dc) with event 0x2a. */
uint32_t
apperso_owner_read_supported(
    apperso_owner *owner,
    uint32_t *count,
    apperso_supported_feature *records)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    result = apperso_features_read_supported(count, records);
    apperso_log1(&owner->logger, APPERSO_LOG_GET_SUPPORTED, result);

    return result;
}

/* +0x18 (0x1bd34 -> 0x1f92c) with event 0x2b. */
uint32_t
apperso_owner_read_activated(
    apperso_owner *owner,
    uint32_t *count,
    apperso_activated_feature *records)
{
    uint32_t result;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    EnterCriticalSection(&owner->lock);
    result = apperso_features_read_activated(owner->activated, owner->activated_count, count,
                                             records);
    LeaveCriticalSection(&owner->lock);

    apperso_log1(&owner->logger, APPERSO_LOG_GET_ACTIVATED, result);

    return result;
}

/*
 * Routine Description:
 *
 *     +0x1c (0x1bc40): queues a check-state request. The requesting instance
 *     needs a response callback. The first request, and every request for a
 *     1X session, queues SIM validation ahead of the check-state work item,
 *     so that the answer reflects a fresh decision.
 *
 * Return Value:
 *
 *     0, APPERSO_E_INVALIDARG without a response callback, or a queue
 *     error. Event 0x2c logs the result.
 */
uint32_t
apperso_owner_get_check_state(
    apperso_owner *owner,
    uint32_t wmril_index,
    uint32_t slot,
    uint32_t session_type,
    uint32_t transaction)
{
    apperso_task *task;
    uint32_t result = APPERSO_E_INVALIDARG;
    int has_callback, validate;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    EnterCriticalSection(&owner->lock);
    has_callback = wmril_index < APPERSO_WMRIL_COUNT && owner->callbacks.response[wmril_index];
    validate = !owner->sim_state_queued;
    LeaveCriticalSection(&owner->lock);

    if (has_callback) {
        if (validate || apperso_policy_is_1x_session(session_type)) {
            (void)queue_sim_state(owner, (int32_t)session_type);
        }

        task = task_allocate(APPERSO_TASK_CHECK_STATE);
        if (!task) {
            result = APPERSO_E_OUTOFMEMORY;
        } else {
            task->u.check.wmril_index = wmril_index;
            task->u.check.slot = slot;
            task->u.check.session_type = session_type;
            task->u.check.transaction = transaction;

            result = dispatcher_enqueue(owner, task);
        }
    }

    apperso_log3(&owner->logger, APPERSO_LOG_GET_CHECK_STATE, result, slot, session_type);

    return result;
}

/*
 * Routine Description:
 *
 *     +0x20 (0x1bbe0, work item 0x1ad18): copies the control key and queues
 *     its submission. A 21-byte key carries the NPETSEC selector as a final
 *     ASCII digit; otherwise selector 7 is used. Keys longer than 21 bytes
 *     are rejected; the original memcpy_s would end in the CRT
 *     invalid-parameter handler.
 *
 * Return Value:
 *
 *     0, APPERSO_E_INVALIDARG, APPERSO_E_OUTOFMEMORY or a queue error.
 *     Event 0x35 logs the result.
 */
uint32_t
apperso_owner_deactivate(
    apperso_owner *owner,
    uint32_t feature,
    const uint8_t *input,
    size_t length,
    uint32_t token)
{
    apperso_task *task;
    size_t copy_length = length;
    uint32_t result = APPERSO_E_INVALIDARG;

    if (!owner) {
        return APPERSO_E_INVALIDARG;
    }

    if (length && input) {
        if (length > APPERSO_KEY_WITH_SELECTOR) {
            result = APPERSO_E_INVALIDARG;
        } else if ((task = task_allocate(APPERSO_TASK_DEACTIVATE)) == NULL) {
            result = APPERSO_E_OUTOFMEMORY;
        } else {
            task->u.deactivate.feature = feature;
            task->u.deactivate.transaction = token;
            task->u.deactivate.selector = APPERSO_DEFAULT_SELECTOR;

            if (length == APPERSO_KEY_WITH_SELECTOR) {
                task->u.deactivate.selector =
                    (uint8_t)(input[APPERSO_KEY_LENGTH] - (uint8_t)'0');
                copy_length = APPERSO_KEY_LENGTH;
            }

            memcpy(task->u.deactivate.key, input, copy_length);
            result = dispatcher_enqueue(owner, task);
        }
    }

    apperso_log1(&owner->logger, APPERSO_LOG_DEACTIVATE, result);

    return result;
}

/* ------------------------------------------------------------------------ */
/* Exports                                                                  */
/* ------------------------------------------------------------------------ */

/*
 * APPerso_RegisterNotificationCallback (ordinal 5, RVA 0x1a494)
 *
 * Constructs, publishes and initializes the singleton when none exists, then
 * registers the callback. A failed initialization ends in the export's
 * catch-all handler: the result stays E_FAIL and the published object is
 * kept, so a later call only registers.
 */
HRESULT
APPerso_RegisterNotificationCallback(
    DWORD wmril_index,
    APPersoNotificationCallback callback)
{
    apperso_owner *owner;
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockExclusive(&singleton_lock);
    owner = singleton_owner;
    ReleaseSRWLockExclusive(&singleton_lock);

    if (!owner) {
        if (apperso_owner_construct(&owner, apperso_owner_default_config())) {
            return (HRESULT)result;
        }

        if (apperso_owner_initialize(owner)) {
            return (HRESULT)result;
        }
    }

    AcquireSRWLockShared(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_register_notification(singleton_owner, wmril_index,
                                                     (uintptr_t)callback);
    }

    ReleaseSRWLockShared(&singleton_lock);

    return (HRESULT)result;
}

/*
 * APPerso_UnRegisterNotificationCallback (ordinal 7, RVA 0x1a21c)
 *
 * Releases the singleton whenever no notification callback remains, even if
 * the removal itself failed; response callbacks do not keep it alive.
 */
HRESULT
APPerso_UnRegisterNotificationCallback(
    DWORD wmril_index)
{
    apperso_owner *owner = NULL;
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockExclusive(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_unregister_notification(singleton_owner, wmril_index);

        if (!apperso_owner_has_notification(singleton_owner)) {
            owner = singleton_owner;
            singleton_owner = NULL;
        }
    }

    ReleaseSRWLockExclusive(&singleton_lock);

    /*
     * The last reference: run the destructor. A failed RPC shutdown leaves
     * the object allocated rather than freeing memory still in use.
     */
    if (owner) {
        (void)owner_release_last_reference(owner, 1);
    }

    return (HRESULT)result;
}

/* APPerso_RegisterResponseCallback (ordinal 6, RVA 0x1a38c) */
HRESULT
APPerso_RegisterResponseCallback(
    DWORD wmril_index,
    APPersoResponseCallback callback)
{
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockShared(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_register_response(singleton_owner, wmril_index,
                                                 (uintptr_t)callback);
    }

    ReleaseSRWLockShared(&singleton_lock);

    return (HRESULT)result;
}

/* APPerso_GetSupportedPersoFeatures (ordinal 4, RVA 0x1a110) */
HRESULT
APPerso_GetSupportedPersoFeatures(
    DWORD *count,
    apperso_supported_feature features[])
{
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockShared(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_read_supported(singleton_owner, (uint32_t *)count, features);
    }

    ReleaseSRWLockShared(&singleton_lock);

    return (HRESULT)result;
}

/* APPerso_GetActivatedPersoFeatures (ordinal 2, RVA 0x1a004) */
HRESULT
APPerso_GetActivatedPersoFeatures(
    DWORD *count,
    apperso_activated_feature features[])
{
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockShared(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_read_activated(singleton_owner, (uint32_t *)count, features);
    }

    ReleaseSRWLockShared(&singleton_lock);

    return (HRESULT)result;
}

/* APPerso_GetPersoCheckState (ordinal 3, RVA 0x19eec) */
HRESULT
APPerso_GetPersoCheckState(
    DWORD wmril_index,
    uint32_t slot,
    uint32_t session_type,
    DWORD transaction)
{
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockShared(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_get_check_state(singleton_owner, wmril_index, slot,
                                               session_type, transaction);
    }

    ReleaseSRWLockShared(&singleton_lock);

    return (HRESULT)result;
}

/* APPerso_DeactivatePersoFeature (ordinal 1, RVA 0x19dd4) */
HRESULT
APPerso_DeactivatePersoFeature(
    uint32_t feature,
    DWORD key_length,
    const char *key,
    DWORD transaction)
{
    uint32_t result = APPERSO_E_FAIL;

    AcquireSRWLockShared(&singleton_lock);

    if (singleton_owner) {
        result = apperso_owner_deactivate(singleton_owner, feature, (const uint8_t *)key,
                                          key_length, transaction);
    }

    ReleaseSRWLockShared(&singleton_lock);

    return (HRESULT)result;
}
