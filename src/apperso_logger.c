/*
 * apperso_logger.c - simlock.log writer.
 *
 * Recovered from 0x1f184 (close), 0x1f27c (formatted write), 0x1f2d4 (open)
 * and the event helpers 0x1f440, 0x1f4d0, 0x1f564 and 0x1f3a4. The original
 * reaches fopen_s/vfprintf_s/fclose through its system wrapper object; the
 * port calls the CRT directly. The WPP copy of each line (0x1f1d0) is omitted
 * with the rest of the WPP tracing.
 *
 * As in the original, the file is opened and closed for every event, so
 * nothing stays open between events.
 */

#include "apperso_logger.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/*
 * Routine Description:
 *
 *     Prepares a logger; nothing is opened yet.
 *
 * Arguments:
 *
 *     path - Log file path, or NULL for simlock.log.
 */
void
apperso_logger_init(
    apperso_logger *logger,
    const char *path)
{
    InitializeCriticalSection(&logger->lock);
    strcpy_s(logger->path, sizeof(logger->path), path ? path : APPERSO_LOG_PATH);
    logger->opened_once = FALSE;
}

/* Deletes the logger lock; no file is held open between events. */
void
apperso_logger_destroy(
    apperso_logger *logger)
{
    DeleteCriticalSection(&logger->lock);
}

/*
 * Routine Description:
 *
 *     Opens the log for one event (0x1f2d4). The first successful open of
 *     each logger truncates the file and records the image version;
 *     afterwards lines are appended.
 *
 * Return Value:
 *
 *     Open file, or NULL.
 */
static FILE *
logger_open(
    apperso_logger *logger)
{
    FILE *file = NULL;

    if (!logger->opened_once) {
        if (fopen_s(&file, logger->path, "wt") == 0 && file) {
            logger->opened_once = TRUE;
            fprintf_s(file, "%s\n", APPERSO_LOG_VERSION);
        }
    } else {
        (void)fopen_s(&file, logger->path, "at");
    }

    return file;
}

/* 0x1f27c: writes one formatted event line under the logger lock. */
static void
logger_write(
    apperso_logger *logger,
    const char *format,
    ...)
{
    FILE *file;
    va_list arguments;

    EnterCriticalSection(&logger->lock);

    file = logger_open(logger);
    if (file) {
        va_start(arguments, format);
        vfprintf_s(file, format, arguments);
        va_end(arguments);

        fclose(file);
    }

    LeaveCriticalSection(&logger->lock);
}

/* Event helpers: "<event>:<a>[,<b>...]" with 8-digit hexadecimal values. */
void
apperso_log1(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a)
{
    logger_write(logger, "%d:%08x\n", (int)event, a);
}

void
apperso_log2(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a,
    uint32_t b)
{
    logger_write(logger, "%d:%08x,%08x\n", (int)event, a, b);
}

void
apperso_log3(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a,
    uint32_t b,
    uint32_t c)
{
    logger_write(logger, "%d:%08x,%08x,%08x\n", (int)event, a, b, c);
}

void
apperso_log4(
    apperso_logger *logger,
    uint32_t event,
    uint32_t a,
    uint32_t b,
    uint32_t c,
    uint32_t d)
{
    logger_write(logger, "%d:%08x,%08x,%08x,%08x\n", (int)event, a, b, c, d);
}
