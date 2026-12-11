#pragma once
#include "frame_wire.h"
#include "esp_err.h"
typedef struct rc_frame {
    uint8_t *data;
    size_t len, capacity;
    unsigned refs;
    bool writing;
    rc_metadata_t meta;
} rc_frame_t;
esp_err_t rc_store_init(bool h264, size_t capacity);
rc_frame_t *rc_store_reserve(void);
void rc_store_cancel(rc_frame_t *f);
bool rc_store_publish(rc_frame_t *f);
rc_frame_t *rc_store_latest(uint64_t after_id, uint64_t after_dma_us, uint32_t timeout_ms);
rc_frame_t *rc_store_h264_next(uint32_t timeout_ms);
void rc_store_release(rc_frame_t *f);
void rc_store_h264_client(bool connected);
bool rc_store_has_h264_client(void);
