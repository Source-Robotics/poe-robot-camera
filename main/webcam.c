#include "robotcam.h"
#include "frame_store.h"
#include "usb_device_uvc.h"
#include "tusb.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

static portMUX_TYPE active_lock = portMUX_INITIALIZER_UNLOCKED;
static bool initialized, requested;
static rc_frame_t *held;
static uint64_t last_id;
static uvc_fb_t fb;
static bool streaming(void) {
    portENTER_CRITICAL(&active_lock);
    bool ready = initialized;
    portEXIT_CRITICAL(&active_lock);
    return ready && tud_mounted() && !tud_suspended() && tud_video_n_streaming(0, 0);
}
bool rc_webcam_take_request(void) {
    if (!streaming())
        return false;
    portENTER_CRITICAL(&active_lock);
    bool need = requested;
    requested = false;
    portEXIT_CRITICAL(&active_lock);
    return need;
}
static esp_err_t start(uvc_format_t format, int width, int height, int rate, void *ctx) {
    (void)ctx;
    if (format != UVC_FORMAT_JPEG || width != 1920 || height != 1080 || rate != 30)
        return ESP_ERR_NOT_SUPPORTED;
    return ESP_OK;
}
static void stop(void *ctx) {
    (void)ctx;
    /* Stack state controls capture gating, including resume without a new commit.
     * The driver returns an outstanding frame through fb_return_cb. */
}
static uvc_fb_t *get(void *ctx) {
    (void)ctx;
    if (!streaming() || held)
        return NULL;
    /* One bounded work request. A stalled/closed bulk reader cannot cause
     * continuous encoding just because its UVC commit remains configured. */
    portENTER_CRITICAL(&active_lock);
    requested = true;
    portEXIT_CRITICAL(&active_lock);
    held = rc_store_latest(last_id, 0, 100);
    if (!held)
        return NULL;
    last_id = held->meta.frame_id;
    fb.buf = held->data;
    fb.len = held->len;
    fb.width = 1920;
    fb.height = 1080;
    fb.format = UVC_FORMAT_JPEG;
    fb.timestamp.tv_sec = held->meta.dma_complete_us / 1000000;
    fb.timestamp.tv_usec = held->meta.dma_complete_us % 1000000;
    return &fb;
}
static void release(uvc_fb_t *frame, void *ctx) {
    (void)frame;
    (void)ctx;
    rc_store_release(held);
    held = NULL;
}
esp_err_t rc_webcam_start(void) {
    uint8_t *transfer = heap_caps_malloc(CONFIG_ROBOTCAM_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!transfer)
        return ESP_ERR_NO_MEM;
    uvc_device_config_t cfg = {.uvc_buffer = transfer,
                               .uvc_buffer_size = CONFIG_ROBOTCAM_FRAME_BYTES,
                               .start_cb = start,
                               .stop_cb = stop,
                               .fb_get_cb = get,
                               .fb_return_cb = release,
                               .cb_ctx = NULL};
    ESP_ERROR_CHECK(uvc_device_config(0, &cfg));
    esp_err_t err = uvc_device_init();
    portENTER_CRITICAL(&active_lock);
    initialized = err == ESP_OK;
    portEXIT_CRITICAL(&active_lock);
    return err;
}
