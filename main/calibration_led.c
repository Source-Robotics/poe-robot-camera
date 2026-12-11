#include "calibration_led.h"
#include "robotcam.h"
#include <inttypes.h>
#include <stdio.h>
#include "driver/gpio.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

#define LED_PIN GPIO_NUM_20
#define EDGE_COUNT 100u
#define INITIAL_OFF_US 500000u
#define MIN_DWELL_US 170000u
#define DWELL_SPREAD_US 50000u

typedef enum { LED_IDLE, LED_RUNNING, LED_COMPLETE, LED_FAILED } led_state_t;
typedef struct {
    int64_t before_us, after_us;
} led_edge_t;

static esp_timer_handle_t led_timer;
static portMUX_TYPE led_lock = portMUX_INITIALIZER_UNLOCKED;
static led_state_t led_state;
static uint32_t run_id;
static unsigned edge_count;
static led_edge_t edges[EDGE_COUNT];

static void led_failed(void) {
    gpio_set_level(LED_PIN, 0);
    portENTER_CRITICAL(&led_lock);
    led_state = LED_FAILED;
    portEXIT_CRITICAL(&led_lock);
}

static void toggle_led(void *arg) {
    (void)arg;
    portENTER_CRITICAL(&led_lock);
    const unsigned index = edge_count;
    portEXIT_CRITICAL(&led_lock);

    // The camera's DMA-completion ISR reads this same device timer.
    const int64_t before_us = esp_timer_get_time();
    const esp_err_t err = gpio_set_level(LED_PIN, index % 2 == 0);
    const int64_t after_us = esp_timer_get_time();
    if (err != ESP_OK) {
        led_failed();
        return;
    }
    edges[index] = (led_edge_t){before_us, after_us};
    portENTER_CRITICAL(&led_lock);
    const bool complete = ++edge_count == EDGE_COUNT;
    if (complete)
        led_state = LED_COMPLETE;
    portEXIT_CRITICAL(&led_lock);

    // Use different delays so the flashes sample different parts of the frame period.
    if (!complete && esp_timer_start_once(led_timer, MIN_DWELL_US + esp_random() % (DWELL_SPREAD_US + 1)) != ESP_OK)
        led_failed();
}

static led_state_t read_state(void) {
    portENTER_CRITICAL(&led_lock);
    const led_state_t state = led_state;
    portEXIT_CRITICAL(&led_lock);
    return state;
}

static esp_err_t send_run(httpd_req_t *req, led_state_t state) {
    const char *names[] = {"idle", "running", "complete", "failed"};
    char body[160];
    int n = snprintf(body, sizeof(body), "{\"boot_id\":\"%016" PRIx64 "\",\"run_id\":%" PRIu32 ",\"status\":\"%s\"",
                     g_boot_id, run_id, names[state]);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (state != LED_COMPLETE) {
        body[n++] = '}';
        return httpd_resp_send(req, body, n);
    }

    // POST and GET run on the same HTTP server task. After completion the log
    // is immutable until that task accepts the next POST.
    esp_err_t err = httpd_resp_send_chunk(req, body, n);
    if (err == ESP_OK)
        err = httpd_resp_sendstr_chunk(req, ",\"edges\":[");
    for (unsigned i = 0; err == ESP_OK && i < EDGE_COUNT; i++) {
        n = snprintf(body, sizeof(body), "%s{\"before_us\":%" PRId64 ",\"after_us\":%" PRId64 ",\"on\":%s}",
                     i ? "," : "", edges[i].before_us, edges[i].after_us, i % 2 ? "false" : "true");
        err = httpd_resp_send_chunk(req, body, n);
    }
    if (err == ESP_OK)
        err = httpd_resp_sendstr_chunk(req, "]}");
    return err == ESP_OK ? httpd_resp_send_chunk(req, NULL, 0) : err;
}

static esp_err_t start_led_run(httpd_req_t *req) {
    if (req->content_len)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected an empty request body");
    if (!rc_mode_uses_h264(g_mode) || !CONFIG_ROBOTCAM_EXPOSURE_US || CONFIG_ROBOTCAM_USB_VBUS_GPIO == LED_PIN) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "LED calibration needs Ethernet H.264, fixed exposure, and GPIO20 free");
    }
    if (read_state() == LED_RUNNING) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "LED calibration is already running");
    }
    if (!led_timer) {
        const gpio_config_t gpio = {.pin_bit_mask = 1ULL << LED_PIN, .mode = GPIO_MODE_OUTPUT};
        const esp_timer_create_args_t timer = {.callback = toggle_led, .name = "calibration_led"};
        if (gpio_set_level(LED_PIN, 0) != ESP_OK || gpio_config(&gpio) != ESP_OK ||
            esp_timer_create(&timer, &led_timer) != ESP_OK)
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not set up calibration LED");
    }
    run_id++;
    portENTER_CRITICAL(&led_lock);
    edge_count = 0;
    led_state = LED_RUNNING;
    portEXIT_CRITICAL(&led_lock);
    if (esp_timer_start_once(led_timer, INITIAL_OFF_US) != ESP_OK) {
        led_failed();
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start calibration LED");
    }
    return send_run(req, LED_RUNNING);
}

static esp_err_t get_led_run(httpd_req_t *req) {
    return send_run(req, read_state());
}

esp_err_t rc_led_calibration_register(httpd_handle_t server) {
    const httpd_uri_t start = {.uri = "/calibration/led", .method = HTTP_POST, .handler = start_led_run};
    const httpd_uri_t get = {.uri = "/calibration/led", .method = HTTP_GET, .handler = get_led_run};
    const esp_err_t err = httpd_register_uri_handler(server, &start);
    return err == ESP_OK ? httpd_register_uri_handler(server, &get) : err;
}
