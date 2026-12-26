#ifndef APPERSO_LOGGER_H
#define APPERSO_LOGGER_H

/*
 * simlock.log event writer (original object constructed at 0x1f660).
 *
 * Every event opens the log, appends one "%d:%08x[,%08x...]" line and closes
 * it again under the logger mutex. The first successful open truncates the
 * file ("wt") and writes the image version line; later opens append ("at").
 */

#include <windows.h>
#include <stdint.h>

#define APPERSO_LOG_PATH        "C:\\Data\\SharedData\\OEM\\Public\\simlock.log"
#define APPERSO_LOG_VERSION     "21.1078.417.212"

/* Event identifiers written by the original image, with their values. */
#define APPERSO_LOG_QMI_INIT            0x28
#define APPERSO_LOG_NPETSEC_INIT        0x29
#define APPERSO_LOG_GET_SUPPORTED       0x2a
#define APPERSO_LOG_GET_ACTIVATED       0x2b
#define APPERSO_LOG_GET_CHECK_STATE     0x2c
#define APPERSO_LOG_CHECK_RESPONSE      0x2d
#define APPERSO_LOG_CHECK_NOTIFICATION  0x2e
#define APPERSO_LOG_CARD_CHANGE         0x2f
#define APPERSO_LOG_SIM_IDENTITY        0x30
#define APPERSO_LOG_SIM_FILES           0x31
#define APPERSO_LOG_VALIDATE            0x32
#define APPERSO_LOG_VALIDATE_SLOTS      0x33
#define APPERSO_LOG_SUBSCRIPTION_OK     0x34
#define APPERSO_LOG_DEACTIVATE          0x35
#define APPERSO_LOG_DEPERSO_RESPONSE    0x36
#define APPERSO_LOG_DEPERSO_NOTIFICATION 0x37
#define APPERSO_LOG_QMI_ERROR           0x38

typedef struct apperso_logger {
    CRITICAL_SECTION lock;          /* serializes whole open/write/close cycles */
    char path[MAX_PATH];
    BOOL opened_once;               /* the file was truncated once already */
} apperso_logger;

/* A NULL path selects APPERSO_LOG_PATH. */
void
apperso_logger_init(
    apperso_logger *logger,
    const char *path);

void
apperso_logger_destroy(
    apperso_logger *logger);

/* One event line with one to four 32-bit values ("%d:%08x[,%08x...]"). */
void
apperso_log1(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a);

void
apperso_log2(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a,
    uint32_t b);

void
apperso_log3(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a,
    uint32_t b,
    uint32_t c);

void
apperso_log4(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a,
    uint32_t b,
    uint32_t c,
    uint32_t d);

#endif
