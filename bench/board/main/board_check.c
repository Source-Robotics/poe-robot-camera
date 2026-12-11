#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/jpeg_encode.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_psram.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "robotcam_audio.h"

enum { WIDTH = 1920, HEIGHT = 1080 };
static const char *TAG = "board_check";
static const uint8_t *chart_jpeg;
static uint32_t chart_size;
static size_t psram_bytes;
static bool memory_passed;

/* ESP-IDF calls this weak hook during RAM app startup. This diagnostic
 * needs no flash writes, so leave the chip's protection registers alone. */
esp_err_t bootloader_flash_unlock(void) {
    return ESP_OK;
}

static bool check_memory(volatile uint32_t *buffer, size_t words) {
    for (size_t i = 0; i < words; ++i)
        buffer[i] = 0x9e3779b9U * (uint32_t)(i + 1);
    for (size_t i = 0; i < words; ++i) {
        if (buffer[i] != 0x9e3779b9U * (uint32_t)(i + 1)) {
            ESP_LOGE(TAG, "PSRAM mismatch at word %u", (unsigned)i);
            return false;
        }
    }
    return true;
}

static esp_err_t encode_chart(void) {
    const uint16_t colors[] = {0xffff, 0xffe0, 0x07ff, 0x07e0, 0xf81f, 0xf800, 0x001f, 0x0000};
    const jpeg_encode_memory_alloc_cfg_t input = {.buffer_direction = JPEG_ENC_ALLOC_INPUT_BUFFER};
    const jpeg_encode_memory_alloc_cfg_t output = {.buffer_direction = JPEG_ENC_ALLOC_OUTPUT_BUFFER};
    size_t input_size = 0, output_size = 0;
    uint16_t *pixels = jpeg_alloc_encoder_mem(WIDTH * HEIGHT * sizeof(*pixels), &input, &input_size);
    if (!pixels)
        return ESP_ERR_NO_MEM;

    memory_passed = check_memory((volatile uint32_t *)pixels, input_size / sizeof(uint32_t));
    if (!memory_passed) {
        free(pixels);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "PSRAM pattern passed on %u bytes", (unsigned)input_size);
    for (size_t y = 0; y < HEIGHT; ++y) {
        for (size_t x = 0; x < WIDTH; ++x)
            pixels[y * WIDTH + x] = colors[x / (WIDTH / 8)];
    }

    uint8_t *jpeg = jpeg_alloc_encoder_mem(1024 * 1024, &output, &output_size);
    if (!jpeg) {
        free(pixels);
        return ESP_ERR_NO_MEM;
    }
    const jpeg_encode_engine_cfg_t engine_config = {.timeout_ms = 250};
    const jpeg_encode_cfg_t config = {.width = WIDTH,
                                      .height = HEIGHT,
                                      .src_type = JPEG_ENCODE_IN_FORMAT_RGB565,
                                      .sub_sample = JPEG_DOWN_SAMPLING_YUV420,
                                      .image_quality = 85};
    jpeg_encoder_handle_t encoder = NULL;
    esp_err_t err = jpeg_new_encoder_engine(&engine_config, &encoder);
    if (err == ESP_OK) {
        uint32_t encoded_size = 0;
        int64_t start = esp_timer_get_time();
        err = jpeg_encoder_process(encoder, &config, (uint8_t *)pixels, input_size,
                                   jpeg, output_size, &encoded_size);
        unsigned elapsed_us = (unsigned)(esp_timer_get_time() - start);
        jpeg_del_encoder_engine(encoder);
        if (err == ESP_OK && (encoded_size < 4 || encoded_size > output_size ||
                              jpeg[0] != 0xff || jpeg[1] != 0xd8 ||
                              jpeg[encoded_size - 2] != 0xff || jpeg[encoded_size - 1] != 0xd9))
            err = ESP_ERR_INVALID_RESPONSE;
        if (err == ESP_OK) {
            chart_jpeg = jpeg;
            chart_size = encoded_size;
            ESP_LOGI(TAG, "Hardware JPEG passed: %dx%d, %u bytes, %u us for one synthetic frame",
                     WIDTH, HEIGHT, (unsigned)chart_size, elapsed_us);
        }
    }
    free(pixels);
    if (err != ESP_OK)
        free(jpeg);
    return err;
}

static esp_err_t health(httpd_req_t *req) {
    char body[192];
    int size = snprintf(body, sizeof(body),
                        "{\"source\":\"synthetic\",\"psram_bytes\":%u,\"memory_pattern_passed\":%s,"
                        "\"jpeg_bytes\":%u,\"uptime_ms\":%u}",
                        (unsigned)psram_bytes, memory_passed ? "true" : "false", (unsigned)chart_size,
                        (unsigned)(esp_timer_get_time() / 1000));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, size);
}

static esp_err_t test_jpeg(httpd_req_t *req) {
    if (!chart_size) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "Synthetic JPEG check failed; see UART log");
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "X-Image-Source", "synthetic-test-chart");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)chart_jpeg, chart_size);
}

static void on_link(void *arg, esp_event_base_t base, int32_t event_id, void *data) {
    (void)arg;
    (void)base;
    if (event_id == ETHERNET_EVENT_CONNECTED) {
        eth_speed_t speed;
        esp_eth_handle_t eth = *(esp_eth_handle_t *)data;
        if (esp_eth_ioctl(eth, ETH_CMD_G_SPEED, &speed) == ESP_OK)
            ESP_LOGI(TAG, "Ethernet link up at %d Mbit/s", speed == ETH_SPEED_100M ? 100 : 10);
        else
            ESP_LOGI(TAG, "Ethernet link up");
    } else if (event_id == ETHERNET_EVENT_DISCONNECTED) {
        ESP_LOGI(TAG, "Ethernet link down");
    }
}

static void on_ip(void *arg, esp_event_base_t base, int32_t event_id, void *data) {
    (void)arg;
    (void)base;
    (void)event_id;
    const ip_event_got_ip_t *event = data;
    ESP_LOGI(TAG, "Board check at http://" IPSTR "/health and /test.jpg", IP2STR(&event->ip_info.ip));
}

static void start_ethernet(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&netif_config);
    ESP_ERROR_CHECK(netif ? ESP_OK : ESP_ERR_NO_MEM);
    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = -1;
    phy_config.reset_gpio_num = 51;
    /* The P4 RMII pin defaults match the Waveshare IP101 schematic. */
    eth_esp32_emac_config_t emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_config, &mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&phy_config);
    ESP_ERROR_CHECK(mac && phy ? ESP_OK : ESP_ERR_NO_MEM);
    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth = NULL;
    ESP_ERROR_CHECK(esp_eth_driver_install(&config, &eth));
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_link, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip, NULL));

    httpd_config_t http_config = HTTPD_DEFAULT_CONFIG();
    http_config.max_open_sockets = 2;
    httpd_handle_t http = NULL;
    ESP_ERROR_CHECK(httpd_start(&http, &http_config));
    const httpd_uri_t health_uri = {.uri = "/health", .method = HTTP_GET, .handler = health};
    const httpd_uri_t jpeg_uri = {.uri = "/test.jpg", .method = HTTP_GET, .handler = test_jpeg};
    ESP_ERROR_CHECK(httpd_register_uri_handler(http, &health_uri));
    ESP_ERROR_CHECK(httpd_register_uri_handler(http, &jpeg_uri));
    ESP_ERROR_CHECK(esp_eth_start(eth));
    ESP_LOGI(TAG, "Waiting for Ethernet link and DHCP");
}

static esp_err_t start_audio(void) {
    const i2c_master_bus_config_t config = {.i2c_port = I2C_NUM_0,
                                            .sda_io_num = GPIO_NUM_7,
                                            .scl_io_num = GPIO_NUM_8,
                                            .clk_source = I2C_CLK_SRC_DEFAULT,
                                            .glitch_ignore_cnt = 7};
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t err = i2c_new_master_bus(&config, &bus);
    if (err != ESP_OK)
        return err;
    uint64_t boot_id = ((uint64_t)esp_random() << 32) | esp_random();
    err = rc_audio_start(bus, boot_id);
    if (err != ESP_OK)
        i2c_del_master_bus(bus);
    return err;
}

static void console_task(void *arg) {
    (void)arg;
    char line[64];
    for (;;) {
        if (!fgets(line, sizeof(line), stdin)) {
            vTaskDelay(pdMS_TO_TICKS(100));
            clearerr(stdin);
            continue;
        }
        line[strcspn(line, "\r\n")] = 0;
        if (line[0] && !rc_audio_console_command(line))
            ESP_LOGI(TAG, "Commands: mic on|off|status | speaker on|off|status");
    }
}

void app_main(void) {
    ESP_LOGI(TAG, "Temporary board check running from RAM");
    gpio_set_level(GPIO_NUM_53, 0);
    gpio_set_direction(GPIO_NUM_53, GPIO_MODE_OUTPUT);
    psram_bytes = esp_psram_get_size();
    ESP_LOGI(TAG, "Detected PSRAM: %u bytes", (unsigned)psram_bytes);
    esp_err_t jpeg_result = encode_chart();
    if (jpeg_result != ESP_OK)
        ESP_LOGE(TAG, "Hardware JPEG or PSRAM check failed: %s", esp_err_to_name(jpeg_result));
    start_ethernet();
    esp_err_t audio_result = start_audio();
    if (audio_result != ESP_OK)
        ESP_LOGW(TAG, "Audio unavailable: %s", esp_err_to_name(audio_result));
    ESP_ERROR_CHECK(uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, 256, 0, 0, NULL, 0));
    uart_vfs_dev_port_set_rx_line_endings(CONFIG_ESP_CONSOLE_UART_NUM, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
    ESP_ERROR_CHECK(xTaskCreate(console_task, "console", 4096, NULL, 2, NULL) == pdPASS ? ESP_OK
                                                                                    : ESP_ERR_NO_MEM);
    for (;;) {
        ESP_LOGI(TAG, "Uptime %u s, PSRAM test %s, JPEG %u bytes",
                 (unsigned)(esp_timer_get_time() / 1000000), memory_passed ? "pass" : "failed",
                 (unsigned)chart_size);
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}
