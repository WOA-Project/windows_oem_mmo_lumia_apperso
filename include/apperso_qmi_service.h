#ifndef APPERSO_QMI_SERVICE_H
#define APPERSO_QMI_SERVICE_H

#include <stdint.h>

/* Native pointer tables reconstructed from the original UIM service metadata. */
void *apperso_qmi_service_object(int32_t major, int32_t minor, int32_t tool);

#endif
