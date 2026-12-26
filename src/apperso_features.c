/*
 * apperso_features.c - supported and activated personalization features.
 *
 * Bodies of principal methods +0x14 (0x1bd80 -> 0x1f9dc) and +0x18
 * (0x1bd34 -> 0x1f92c). The caller provides locking for the activated
 * cache.
 */

#include "apperso_features.h"
#include "apperso_status.h"

#include <string.h>

/*
 * Features 0..4 (GW network, network subset, service provider, corporate
 * and UIM in the public QMI UIM v01 numbering), each unlocked with a
 * control key of up to 21 characters.
 */
#define SUPPORTED_FEATURE_COUNT         5
#define FEATURE_MAX_KEY_LENGTH          21

/*
 * Routine Description:
 *
 *     Principal method +0x14 (0x1bd80): returns the fixed list of supported
 *     features.
 *
 * Arguments:
 *
 *     count - On input, the capacity of out (at least 5). On success,
 *             receives 5.
 *
 *     out - Receives the feature records.
 *
 * Return Value:
 *
 *     0, or APPERSO_E_INVALIDARG when an argument is NULL or the buffer is
 *     too small (count is then left unchanged).
 */
uint32_t
apperso_features_read_supported(
    uint32_t *count,
    apperso_supported_feature *out)
{
    uint32_t i;

    if (!count || !out || *count < SUPPORTED_FEATURE_COUNT) {
        return APPERSO_E_INVALIDARG;
    }

    *count = SUPPORTED_FEATURE_COUNT;

    for (i = 0; i < SUPPORTED_FEATURE_COUNT; ++i) {
        out[i].feature = i;
        out[i].max_key_length = FEATURE_MAX_KEY_LENGTH;
    }

    return 0;
}

/*
 * Routine Description:
 *
 *     Principal method +0x18 (0x1bd34): copies the cached activated-feature
 *     records.
 *
 * Arguments:
 *
 *     entries, entry_count - Cached records.
 *
 *     count - On input, the capacity of out. On success, receives the
 *             number of records copied.
 *
 *     out - Receives the records.
 *
 * Return Value:
 *
 *     0, or APPERSO_E_INVALIDARG when an argument is invalid or the buffer
 *     is too small (count is then left unchanged).
 */
uint32_t
apperso_features_read_activated(
    const apperso_activated_feature *entries,
    size_t entry_count,
    uint32_t *count,
    apperso_activated_feature *out)
{
    if (!count ||
        !out ||
        entry_count > UINT32_MAX ||
        entry_count > SIZE_MAX / sizeof(*entries) ||
        *count < entry_count ||
        (entry_count && !entries)) {

        return APPERSO_E_INVALIDARG;
    }

    if (entry_count) {
        memcpy(out, entries, entry_count * sizeof(*entries));
    }

    *count = (uint32_t)entry_count;

    return 0;
}
