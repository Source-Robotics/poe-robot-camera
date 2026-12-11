#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include "freertos/semphr.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_timer.h"
typedef struct {
    unsigned max, count, head;
    size_t item;
    unsigned char data[128];
} queue_t;
static int64_t now;
int64_t esp_timer_get_time(void) {
    return now;
}
void vTaskDelay(TickType_t n) {
    now += (int64_t)n * 1000;
}
SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    return calloc(1, sizeof(int));
}
int xSemaphoreTake(SemaphoreHandle_t m, TickType_t t) {
    (void)t;
    assert(!*(int *)m);
    *(int *)m = 1;
    return 1;
}
int xSemaphoreGive(SemaphoreHandle_t m) {
    assert(*(int *)m);
    *(int *)m = 0;
    return 1;
}
QueueHandle_t xQueueCreate(unsigned max, size_t item) {
    assert(max * item <= 128);
    queue_t *q = calloc(1, sizeof(*q));
    q->max = max;
    q->item = item;
    return q;
}
int xQueueSend(QueueHandle_t handle, const void *item, TickType_t t) {
    (void)t;
    queue_t *q = handle;
    if (q->count == q->max)
        return 0;
    memcpy(q->data + ((q->head + q->count) % q->max) * q->item, item, q->item);
    q->count++;
    return 1;
}
int xQueueReceive(QueueHandle_t handle, void *item, TickType_t t) {
    queue_t *q = handle;
    if (!q->count) {
        vTaskDelay(t);
        return 0;
    }
    memcpy(item, q->data + q->head * q->item, q->item);
    q->head = (q->head + 1) % q->max;
    q->count--;
    return 1;
}
unsigned uxQueueSpacesAvailable(QueueHandle_t handle) {
    queue_t *q = handle;
    return q->max - q->count;
}
