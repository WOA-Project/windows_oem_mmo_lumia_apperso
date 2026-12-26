/*
 * remote_npetsec.h - dynamically loaded NPETSEC bridge shared by
 * SimlockRemoteUnlock.dll and apperso.dll.
 *
 * Only the NPETSEC exports these DLLs call are declared.  The prototypes
 * match the recovered NPETSEC header (npetsec.h): every NPETSEC_STATUS
 * export returns 0 or a failure status that is also recorded as the
 * library's global last error, and NPETSEC_LastErrorStr returns a pointer
 * to the library's own static message buffer (not owned by the caller).
 */

#ifndef SIMLOCK_REMOTE_NPETSEC_H
#define SIMLOCK_REMOTE_NPETSEC_H

#include <stdint.h>
#include <windows.h>

typedef int32_t (__cdecl *remote_np_init_fn)(const char *log_file);
typedef void (__cdecl *remote_np_deinit_fn)(void);
typedef int32_t (__cdecl *remote_np_last_error_fn)(void);
typedef const char *(__cdecl *remote_np_last_error_str_fn)(void);
typedef int32_t (__cdecl *remote_np_status_fn)(void *status);
typedef int32_t (__cdecl *remote_np_active_fn)(uint32_t *active);
typedef int32_t (__cdecl *remote_np_unlock_fn)(uint32_t level, const char *code);
typedef int32_t (__cdecl *remote_np_dpp_read_fn)(int32_t identifier, uint32_t offset,
                                                 void *output, uint32_t length);

//
// Bridge session.  Exports are resolved through the module handle: the
// five vital ones when the session opens, the others on first use.
//

typedef struct remote_npetsec {
    SRWLOCK lock;                       // Serializes this session's calls.
    HMODULE module;                     // npetsec.dll, or NULL when closed.
    remote_np_init_fn init;             // NPETSEC_Init
    remote_np_init_fn init_suppressed;  // NPETSEC_InitSuppressedLogging
    remote_np_deinit_fn deinit;         // NPETSEC_Deinit
    remote_np_last_error_fn last_error; // NPETSEC_LastError
    remote_np_last_error_str_fn last_error_str; // NPETSEC_LastErrorStr
    remote_np_status_fn status;         // NPETSEC_GetSimlockStatus (lazy)
    remote_np_active_fn active;         // NPETSEC_IsSimlockActive (lazy)
    remote_np_unlock_fn unlock;         // NPETSEC_UnlockSimlock (lazy)
    remote_np_dpp_read_fn dpp_read;     // NPETSEC_DppItemRead (lazy)
    int32_t error;                      // Last status recorded by the bridge.
    char error_text[200];               // Its text, truncated to 199 chars.
    int initialized;                    // NPETSEC_Init succeeded.
} remote_npetsec;

//
// Status recorded when npetsec.dll or one of its exports is missing (the
// original wrappers use 0x4e2b = 20011).
//

#define REMOTE_NP_MISSING UINT32_C(0x4e2b)

//
// Initialize once before open.  Close only after the last operation has
// completed.  The session lock serializes calls made through this session,
// not NPETSEC use by other sessions or modules, which share NPETSEC's
// global last-error state.
//

void remote_np_init_session(remote_npetsec *session);
uint32_t remote_np_open(remote_npetsec *session);
uint32_t remote_np_open_path(remote_npetsec *session, const char *path);
uint32_t remote_np_open_log_path(remote_npetsec *session, const char *path,
                                 const char *log_name);
void remote_np_close(remote_npetsec *session);
uint32_t remote_np_read_status(void *session, uint8_t status[48]);
uint32_t remote_np_read_active(void *session, uint32_t *active);
uint32_t remote_np_submit(void *session, uint32_t kind, const uint8_t code[20]);
uint32_t remote_np_read_dpp(remote_npetsec *session, int32_t identifier,
                            uint32_t offset, void *output, uint32_t length);

#endif
