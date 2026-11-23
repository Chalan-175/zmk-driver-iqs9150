/* SPDX-License-Identifier: MIT */
#ifndef IQS915X_ALP_CAPTURE_H
#define IQS915X_ALP_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>
#include <zephyr/device.h>

#define IQS915X_ALP_ENGINES 13

struct iqs915x_alp_sample {
    uint32_t info_ms, count_ms;
    uint16_t info, count, lta, individual[IQS915X_ALP_ENGINES];
    int error;
};

/* Callbacks run in thread context. Do not call driver diagnostic APIs from
 * them. When keep_recording returns false the driver restores its mode. */
struct iqs915x_alp_capture_callbacks {
    bool (*keep_recording)(void);
    void (*sample)(const struct iqs915x_alp_sample *sample);
    void (*complete)(int status, int restore_status);
};

int iqs915x_alp_capture_start(const struct device *dev,
                              const struct iqs915x_alp_capture_callbacks *callbacks);

#endif
