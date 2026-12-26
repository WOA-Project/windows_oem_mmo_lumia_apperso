#ifndef APPERSO_QMI_SERVICE_LAYOUT_H
#define APPERSO_QMI_SERVICE_LAYOUT_H

#include <stdint.h>

typedef struct apperso_qmi_type_entry {
    uint32_t size;
    const uint8_t *data;
} apperso_qmi_type_entry;

typedef struct apperso_qmi_message_entry {
    uint32_t size;
    const uint8_t *data;
} apperso_qmi_message_entry;

typedef struct apperso_qmi_service_entry {
    uint16_t message_id, type_id, max_length;
} apperso_qmi_service_entry;

typedef struct apperso_qmi_type_table {
    uint16_t type_count, message_count;
    uint8_t reference_count;
    const apperso_qmi_type_entry *types;
    const apperso_qmi_message_entry *messages;
    const struct apperso_qmi_type_table *const *references;
    const void *ranges;
} apperso_qmi_type_table;

typedef struct apperso_qmi_service_layout {
    uint32_t library_version, idl_version, service_id, max_length;
    uint16_t message_count[3];
    const apperso_qmi_service_entry *messages[3];
    const apperso_qmi_type_table *types;
    uint32_t minor_version;
    struct apperso_qmi_service_layout *parent;
} apperso_qmi_service_layout;

#endif
