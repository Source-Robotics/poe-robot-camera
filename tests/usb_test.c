#include <assert.h>
#include <stdio.h>
#include "robotcam.h"
#include "frame_store.h"
#include "usb_device_uvc.h"

static bool mounted, suspended, streaming;
static uvc_device_config_t callbacks;
bool tud_mounted(void) {
    return mounted;
}
bool tud_suspended(void) {
    return suspended;
}
bool tud_video_n_streaming(unsigned camera, unsigned stream) {
    assert(camera == 0 && stream == 0);
    return streaming;
}
esp_err_t uvc_device_config(int index, uvc_device_config_t *config) {
    assert(index == 0);
    callbacks = *config;
    return ESP_OK;
}
esp_err_t uvc_device_init(void) {
    return ESP_OK;
}
static rc_frame_t *publish(unsigned id) {
    rc_frame_t *f = rc_store_reserve();
    assert(f);
    f->meta = (rc_metadata_t){.frame_id = id, .dma_complete_us = id * 100};
    f->len = 1;
    f->data[0] = (uint8_t)id;
    assert(rc_store_publish(f));
    return f;
}
int main(void) {
    assert(!rc_webcam_take_request());
    assert(rc_store_init(false, 512) == ESP_OK);
    assert(rc_webcam_start() == ESP_OK);
    assert(callbacks.start_cb(UVC_FORMAT_JPEG, 1280, 720, 30, NULL) == ESP_ERR_NOT_SUPPORTED);
    assert(callbacks.start_cb(UVC_FORMAT_JPEG, 1920, 1080, 30, NULL) == ESP_OK);
    mounted = streaming = true;
    assert(!rc_webcam_take_request()); /* Negotiation alone does not request continuous encoding. */
    assert(!callbacks.fb_get_cb(NULL));
    assert(rc_webcam_take_request());
    assert(!rc_webcam_take_request()); /* A stalled host consumes at most one work request. */
    rc_frame_t *first = publish(1);
    uvc_fb_t *fb = callbacks.fb_get_cb(NULL);
    assert(fb && fb->buf == first->data && first->refs == 1);
    assert(rc_webcam_take_request());
    assert(!callbacks.fb_get_cb(NULL)); /* No second reference while driver owns the first. */
    assert(!rc_webcam_take_request());
    rc_frame_t *second = publish(2);
    assert(first->data[0] == 1 && second != first); /* Retained source is immutable during copy. */
    callbacks.fb_return_cb(fb, NULL);
    assert(!first->refs);
    suspended = true;
    callbacks.stop_cb(NULL);
    assert(!callbacks.fb_get_cb(NULL) && !rc_webcam_take_request());
    suspended = false; /* Resume without a fresh format commit. */
    fb = callbacks.fb_get_cb(NULL);
    assert(fb && fb->buf == second->data && second->refs == 1);
    callbacks.fb_return_cb(fb, NULL);
    assert(!second->refs);
    assert(callbacks.start_cb(UVC_FORMAT_JPEG, 1920, 1080, 30, NULL) == ESP_OK);
    assert(!callbacks.fb_get_cb(NULL)); /* Recommit must not replay the old frame ID. */
    assert(rc_webcam_take_request() && !rc_webcam_take_request());
    mounted = false;
    assert(!callbacks.fb_get_cb(NULL) && !rc_webcam_take_request());
    puts("PASS: actual USB adapter demand, ownership, resume and recommit behavior (fake USB/RTOS)");
    return 0;
}
