#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"
#include "frame_wire.h"
#ifndef CONFIG_ROBOTCAM_USB_POWER_REWORKED
#define CONFIG_ROBOTCAM_USB_POWER_REWORKED 0
#endif

typedef enum { RC_AUTO = 0, RC_ETHERNET = 1, RC_USB = 2, RC_H264 = 3, RC_RECORD = 4 } rc_mode_t;

enum { RC_CAMERA_FPS = 30 };

typedef struct {
    uint16_t width, height;
} rc_resolution_t;

static inline bool rc_mode_uses_h264(rc_mode_t mode) {
    return mode == RC_H264 || mode == RC_RECORD;
}

static inline rc_resolution_t rc_mode_resolution(rc_mode_t mode) {
    if (mode == RC_RECORD)
        return (rc_resolution_t){1280, 960};
    return (rc_resolution_t){1920, 1080};
}

typedef struct {
    uint64_t captured, encoded, dropped, errors;
    uint32_t last_encode_us;
    rc_metadata_t last;
} rc_stats_t;

extern rc_mode_t g_mode;
extern uint64_t g_boot_id;
esp_err_t rc_camera_start(void);
void rc_camera_stats(rc_stats_t *out);
esp_err_t rc_network_start(void);
esp_err_t rc_webcam_start(void);
bool rc_webcam_take_request(void);
void rc_print_status(void);
