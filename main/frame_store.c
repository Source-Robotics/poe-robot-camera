#include "frame_store.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <assert.h>

static rc_frame_t slots[3];
static rc_frame_t *latest;
static SemaphoreHandle_t lock;
static QueueHandle_t pending;
static bool is_h264, client;

esp_err_t rc_store_init(bool h264, size_t capacity) {
    is_h264 = h264;
    lock = xSemaphoreCreateMutex();
    pending = xQueueCreate(2, sizeof(rc_frame_t *));
    if (!lock || !pending)
        return ESP_ERR_NO_MEM;
    for (unsigned i = 0; i < 3; i++) {
        slots[i].data = heap_caps_malloc(capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!slots[i].data)
            return ESP_ERR_NO_MEM;
        slots[i].capacity = capacity;
    }
    return ESP_OK;
}
rc_frame_t *rc_store_reserve(void) {
    rc_frame_t *f = NULL;
    xSemaphoreTake(lock, portMAX_DELAY);
    if ((!is_h264 || client) && (!is_h264 || uxQueueSpacesAvailable(pending) > 0))
        for (unsigned i = 0; i < 3; i++) {
            if (!slots[i].writing && !slots[i].refs && &slots[i] != latest) {
                f = &slots[i];
                f->writing = true;
                break;
            }
        }
    xSemaphoreGive(lock);
    return f;
}
void rc_store_cancel(rc_frame_t *f) {
    xSemaphoreTake(lock, portMAX_DELAY);
    assert(f->writing);
    f->writing = false;
    xSemaphoreGive(lock);
}
bool rc_store_publish(rc_frame_t *f) {
    bool ok = true;
    xSemaphoreTake(lock, portMAX_DELAY);
    assert(f->writing);
    f->writing = false;
    if (is_h264) {
        if (client) {
            f->refs = 1;
            if (xQueueSend(pending, &f, 0) != pdTRUE) {
                f->refs = 0;
                ok = false;
            }
        } else
            ok = false;
    } else
        latest = f;
    xSemaphoreGive(lock);
    return ok;
}
rc_frame_t *rc_store_latest(uint64_t after_id, uint64_t after_dma_us, uint32_t timeout_ms) {
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    do {
        rc_frame_t *f = NULL;
        xSemaphoreTake(lock, portMAX_DELAY);
        if (latest && latest->meta.frame_id > after_id &&
            (!after_dma_us ||
             ((latest->meta.flags & RC_FLAG_DMA_VALID) && latest->meta.dma_complete_us > after_dma_us))) {
            f = latest;
            f->refs++;
        }
        xSemaphoreGive(lock);
        if (f)
            return f;
        if (!timeout_ms)
            return NULL;
        vTaskDelay(pdMS_TO_TICKS(2));
    } while (esp_timer_get_time() < deadline);
    return NULL;
}
rc_frame_t *rc_store_h264_next(uint32_t timeout_ms) {
    rc_frame_t *f = NULL;
    xQueueReceive(pending, &f, pdMS_TO_TICKS(timeout_ms));
    return f;
}
void rc_store_release(rc_frame_t *f) {
    if (!f)
        return;
    xSemaphoreTake(lock, portMAX_DELAY);
    assert(f->refs);
    f->refs--;
    xSemaphoreGive(lock);
}
void rc_store_h264_client(bool connected) {
    xSemaphoreTake(lock, portMAX_DELAY);
    client = connected;
    rc_frame_t *f;
    while (xQueueReceive(pending, &f, 0) == pdTRUE) {
        assert(f->refs);
        f->refs--;
    }
    xSemaphoreGive(lock);
}
bool rc_store_has_h264_client(void) {
    xSemaphoreTake(lock, portMAX_DELAY);
    bool c = client;
    xSemaphoreGive(lock);
    return c;
}
