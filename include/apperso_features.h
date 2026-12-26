#ifndef APPERSO_FEATURES_H
#define APPERSO_FEATURES_H

/*
 * Personalization feature records, laid out like APPersoSupportedFeature and
 * APPersoActivatedFeature of the QCDK APPerso.h. Features use the QMI UIM
 * uim_perso_feature_enum_v01 numbering.
 */

#include <stddef.h>
#include <stdint.h>

/* APPersoSupportedFeature (8 bytes). */
typedef struct apperso_supported_feature {
    uint32_t feature;               /* uim_perso_feature_enum_v01 */
    uint32_t max_key_length;        /* dwMaxPwdLen: control key / PUK length */
} apperso_supported_feature;

/* APPersoActivatedFeature (12 bytes). */
typedef struct apperso_activated_feature {
    uint32_t feature;               /* uim_perso_feature_enum_v01 */
    uint32_t ck_retries_left;       /* dwCKRetriesLeft */
    uint32_t puk_retries_left;      /* dwPUKRetriesLeft */
} apperso_activated_feature;

uint32_t
apperso_features_read_supported(
    uint32_t *count,
    apperso_supported_feature *out);

uint32_t
apperso_features_read_activated(
    const apperso_activated_feature *entries,
    size_t entry_count,
    uint32_t *count,
    apperso_activated_feature *out);

#endif
