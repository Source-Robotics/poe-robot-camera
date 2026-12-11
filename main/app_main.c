#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "robotcam.h"
#include "frame_store.h"
#include "robotcam_audio.h"

rc_mode_t g_mode;
uint64_t g_boot_id;
static const char *TAG = "robotcam";

void rc_print_status(void) {
    rc_stats_t s;
    rc_camera_stats(&s);
    ESP_LOGI(TAG,
             "mode=%d boot=%016" PRIx64 " captured=%" PRIu64 " encoded=%" PRIu64 " dropped=%" PRIu64
             " errors=%" PRIu64 " encode_us=%" PRIu32,
             g_mode, g_boot_id, s.captured, s.encoded, s.dropped, s.errors, s.last_encode_us);
}

static void console_task(void *arg) {
    (void)arg;
    char line[80];
    for (;;) {
        if (!fgets(line, sizeof(line), stdin)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            clearerr(stdin);
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (!line[0])
            continue;
        if (rc_audio_console_command(line))
            continue;
        if (!strcmp(line, "status")) {
            rc_print_status();
            continue;
        }
        int mode = -1;
        if (!strcmp(line, "mode auto"))
            mode = RC_AUTO;
        if (!strcmp(line, "mode ethernet"))
            mode = RC_ETHERNET;
        if (!strcmp(line, "mode usb"))
            mode = RC_USB;
        if (!strcmp(line, "mode h264"))
            mode = RC_H264;
        if (!strcmp(line, "mode record")) {
#ifdef CONFIG_ROBOTCAM_RECORDING
            mode = RC_RECORD;
#else
            ESP_LOGE(TAG, "Recording mode requires ROBOTCAM_RECORDING");
            continue;
#endif
        }
        if (mode < 0) {
            ESP_LOGI(TAG, "Commands: status | mode auto|ethernet|usb|h264|record | mic on|off|status | speaker on|off|status");
            continue;
        }
        if (mode == RC_USB && (!CONFIG_ROBOTCAM_USB_POWER_REWORKED || CONFIG_ROBOTCAM_USB_VBUS_GPIO < 0)) {
            ESP_LOGE(TAG,
                     "USB inhibited: qualify device power wiring and enable ROBOTCAM_USB_POWER_REWORKED");
            continue;
        }
        nvs_handle_t nvs;
        if (nvs_open("robotcam", NVS_READWRITE, &nvs) != ESP_OK)
            continue;
        esp_err_t err = nvs_set_u8(nvs, "mode", (uint8_t)mode);
        if (err == ESP_OK)
            err = nvs_commit(nvs);
        nvs_close(nvs);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "Saved mode %d; rebooting", mode);
            vTaskDelay(pdMS_TO_TICKS(100));
            esp_restart();
        }
    }
}

void app_main(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    uint8_t selected = CONFIG_ROBOTCAM_DEFAULT_MODE;
    nvs_handle_t nvs;
    if (nvs_open("robotcam", NVS_READONLY, &nvs) == ESP_OK) {
        nvs_get_u8(nvs, "mode", &selected);
        nvs_close(nvs);
    }
    if (selected > RC_RECORD)
        selected = RC_AUTO;
#ifndef CONFIG_ROBOTCAM_RECORDING
    if (selected == RC_RECORD) {
        ESP_LOGE(TAG, "Recording mode requires ROBOTCAM_RECORDING; starting Ethernet MJPEG");
        selected = RC_ETHERNET;
    }
#endif
    g_mode = (rc_mode_t)selected;
    if (g_mode == RC_AUTO) {
        g_mode = RC_ETHERNET;
#if CONFIG_ROBOTCAM_USB_VBUS_GPIO >= 0 && CONFIG_ROBOTCAM_USB_POWER_REWORKED
        gpio_config_t in = {.pin_bit_mask = 1ULL << CONFIG_ROBOTCAM_USB_VBUS_GPIO,
                            .mode = GPIO_MODE_INPUT,
                            .pull_down_en = GPIO_PULLDOWN_ENABLE};
        ESP_ERROR_CHECK(gpio_config(&in));
        vTaskDelay(pdMS_TO_TICKS(100));
        if (gpio_get_level(CONFIG_ROBOTCAM_USB_VBUS_GPIO))
            g_mode = RC_USB;
#endif
    }
    if (g_mode == RC_USB && (!CONFIG_ROBOTCAM_USB_POWER_REWORKED || CONFIG_ROBOTCAM_USB_VBUS_GPIO < 0)) {
        ESP_LOGE(TAG, "USB mode inhibited by stock power wiring; starting Ethernet instead");
        g_mode = RC_ETHERNET;
    }
    g_boot_id = ((uint64_t)esp_random() << 32) | esp_random();
    /* No Wi-Fi/Bluetooth path is used in either mode: hold C6 in reset. */
    gpio_set_direction(54, GPIO_MODE_OUTPUT);
    gpio_set_level(54, 0);
    gpio_set_level(GPIO_NUM_53, 0);
    gpio_set_direction(GPIO_NUM_53, GPIO_MODE_OUTPUT);
    ESP_LOGI(TAG, "v0.1.0 mode=%d boot=%016" PRIx64 "; timestamps=DMA-complete; sync=unqualified", g_mode,
             g_boot_id);
    ESP_ERROR_CHECK(rc_store_init(rc_mode_uses_h264(g_mode), CONFIG_ROBOTCAM_FRAME_BYTES));
    ESP_ERROR_CHECK(rc_camera_start());
    ESP_ERROR_CHECK(g_mode == RC_USB ? rc_webcam_start() : rc_network_start());
    if (g_mode != RC_USB) {
        /* The CSI sensor and the ES8311 share I2C0. The video driver owns the bus. */
        i2c_master_bus_handle_t bus = NULL;
        err = i2c_master_get_bus_handle(I2C_NUM_0, &bus);
        if (err == ESP_OK)
            err = rc_audio_start(bus, g_boot_id);
        if (err != ESP_OK)
            ESP_LOGW(TAG, "Audio unavailable: %s", esp_err_to_name(err));
    }
    /* The boot console uses polling reads. Switch stdin to a buffered, blocking
     * UART so a command typed in pieces is not parsed as separate fragments. */
    ESP_ERROR_CHECK(uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 256, 0, 0, NULL, 0));
    uart_vfs_dev_port_set_rx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
    ESP_ERROR_CHECK(xTaskCreate(console_task, "console", 4096, NULL, 2, NULL) == pdPASS ? ESP_OK
                                                                                        : ESP_ERR_NO_MEM);
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(10000));
        rc_print_status();
    }
}
