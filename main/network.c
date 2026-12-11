#include "robotcam.h"
#include "frame_store.h"
#include "calibration_led.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>
#include <string.h>
#include <unistd.h>
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_phy.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "lwip/sockets.h"

static const char *TAG = "ethernet";
static esp_eth_handle_t eth;
static httpd_handle_t control_server, stream_server;

static esp_err_t open_camera_socket(httpd_handle_t server, int fd) {
    (void)server;
    /* The HTTP server writes each chunk header, payload and terminator separately.
     * Send short writes promptly instead of waiting for a TCP acknowledgment. */
    const int enabled = 1;
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) < 0)
        ESP_LOGW(TAG, "Could not set TCP_NODELAY: errno=%d", errno);
    return ESP_OK;
}

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    (void)base;
    (void)id;
    ip_event_got_ip_t *ip = data;
    ESP_LOGI(TAG, "Camera: http://" IPSTR "/health ; stream http://" IPSTR ":81/%s", IP2STR(&ip->ip_info.ip),
             IP2STR(&ip->ip_info.ip), rc_mode_uses_h264(g_mode) ? "video.h264" : "stream");
}
static esp_err_t health(httpd_req_t *req) {
    rc_stats_t s;
    rc_camera_stats(&s);
    const rc_resolution_t resolution = rc_mode_resolution(g_mode);
    char body[1024];
    int n = snprintf(
        body, sizeof(body),
        "{\"version\":\"0.1.0\",\"mode\":\"%s\",\"boot_id\":\"%016" PRIx64
        "\",\"width\":%u,\"height\":%u,\"sensor_fps\":%d,\"uptime_us\":%" PRId64 ",\"captured\":%" PRIu64
        ",\"encoded\":%" PRIu64 ",\"dropped\":%" PRIu64 ",\"errors\":%" PRIu64 ",\"encode_us\":%" PRIu32
        ",\"last_frame_id\":%" PRIu64 ",\"exposure_setting_us\":%u,\"gain_setting_x16\":%d,\"free_psram\":%u,"
        "\"timestamp_kind\":\"dma_complete_isr\",\"clock_synchronized\":false,\"exposure_calibrated\":false}",
        rc_mode_uses_h264(g_mode) ? "ethernet_h264" : "ethernet_mjpeg", g_boot_id,
        (unsigned)resolution.width, (unsigned)resolution.height, RC_CAMERA_FPS, esp_timer_get_time(), s.captured,
        s.encoded, s.dropped, s.errors, s.last_encode_us, s.last.frame_id, (unsigned)s.last.exposure_us,
        CONFIG_ROBOTCAM_EXPOSURE_US ? CONFIG_ROBOTCAM_GAIN_X16 : 0,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    if (n < 0 || (size_t)n >= sizeof(body))
        return ESP_FAIL;
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}
static esp_err_t clock_reply(httpd_req_t *req) {
    int64_t rx = esp_timer_get_time();
    char body[220];
    int n = snprintf(body, sizeof(body),
                     "{\"boot_id\":\"%016" PRIx64 "\",\"device_rx_us\":%" PRId64 ",\"device_tx_us\":%" PRId64
                     ",\"clock\":\"monotonic_since_boot\",\"ptp\":false}",
                     g_boot_id, rx, esp_timer_get_time());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body, n);
}
static esp_err_t snapshot(httpd_req_t *req) {
    uint64_t requested = (uint64_t)esp_timer_get_time();
    if (rc_mode_uses_h264(g_mode)) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "Snapshots require Ethernet MJPEG mode");
    }
    long guard_ms = 100;
    if (httpd_req_get_url_query_len(req)) {
        char query[80], value[24];
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
            httpd_query_key_value(query, "guard_ms", value, sizeof(value)) != ESP_OK)
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected guard_ms=0..2000");
        char *end;
        guard_ms = strtol(value, &end, 10);
        if (!value[0] || *end || guard_ms < 0 || guard_ms > 2000)
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "guard_ms out of range");
    }
    rc_frame_t *f = rc_store_latest(0, requested + (uint64_t)guard_ms * 1000, 3000);
    if (!f) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "No fresh timestamped frame");
    }
    char id[32], boot[24], ts[32];
    snprintf(id, sizeof(id), "%" PRIu64, f->meta.frame_id);
    snprintf(boot, sizeof(boot), "%016" PRIx64, f->meta.boot_id);
    snprintf(ts, sizeof(ts), "%" PRIu64, f->meta.dma_complete_us);
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Id", id);
    httpd_resp_set_hdr(req, "X-Boot-Id", boot);
    httpd_resp_set_hdr(req, "X-DMA-Complete-Us", ts);
    esp_err_t err = httpd_resp_send(req, (const char *)f->data, f->len);
    rc_store_release(f);
    return err;
}
static esp_err_t mjpeg(httpd_req_t *req) {
    if (rc_mode_uses_h264(g_mode))
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Use /video.h264");
    httpd_resp_set_type(req, "multipart/x-mixed-replace; boundary=robotcam");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    uint64_t last = 0;
    for (;;) {
        rc_frame_t *f = rc_store_latest(last, 0, 2000);
        if (!f)
            return ESP_FAIL;
        char hdr[160];
        int n = snprintf(
            hdr, sizeof(hdr),
            "--robotcam\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\nX-Frame-Id: %" PRIu64 "\r\n\r\n",
            (unsigned)f->len, f->meta.frame_id);
        esp_err_t err = httpd_resp_send_chunk(req, hdr, n);
        if (err == ESP_OK)
            err = httpd_resp_send_chunk(req, (char *)f->data, f->len);
        last = f->meta.frame_id;
        rc_store_release(f);
        if (err == ESP_OK)
            err = httpd_resp_send_chunk(req, "\r\n", 2);
        if (err != ESP_OK)
            return err;
    }
}
static esp_err_t h264(httpd_req_t *req) {
    if (!rc_mode_uses_h264(g_mode))
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Use /stream");
    httpd_resp_set_type(req, "video/H264");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    rc_store_h264_client(true);
    bool started = false;
    esp_err_t err = ESP_OK;
    for (;;) {
        rc_frame_t *f = rc_store_h264_next(2000);
        if (!f) {
            err = ESP_FAIL;
            break;
        }
        if (!started)
            started = rc_h264_has_idr(f->data, f->len);
        if (started)
            err = httpd_resp_send_chunk(req, (char *)f->data, f->len);
        rc_store_release(f);
        if (err != ESP_OK)
            break;
    }
    rc_store_h264_client(false);
    return err;
}

static uint16_t *address_port(struct sockaddr_storage *address) {
    if (address->ss_family == AF_INET)
        return &((struct sockaddr_in *)address)->sin_port;
#if LWIP_IPV6
    if (address->ss_family == AF_INET6)
        return &((struct sockaddr_in6 *)address)->sin6_port;
#endif
    return NULL;
}

static bool rtp_datagram(const uint8_t *packet, size_t len, void *ctx) {
    return send(*(const int *)ctx, packet, len, MSG_DONTWAIT) == (ssize_t)len;
}

static bool rtp_control_open(int fd) {
    char byte;
    const ssize_t result = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
    return result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
}

static esp_err_t rtp(httpd_req_t *req) {
    char query[32], value[8];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "port", value, sizeof(value)) != ESP_OK ||
        !value[0] || strspn(value, "0123456789") != strlen(value))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected a UDP port");
    const unsigned long destination_port = strtoul(value, NULL, 10);
    if (!destination_port || destination_port > UINT16_MAX)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "UDP port out of range");

    // Send only to the same host as the connected HTTP client.
    const int control = httpd_req_to_sockfd(req);
    struct sockaddr_storage peer;
    socklen_t address_len = sizeof(peer);
    if (getpeername(control, (struct sockaddr *)&peer, &address_len) < 0)
        return ESP_FAIL;
#if LWIP_IPV6
    // The dual-stack HTTP listener represents IPv4 peers as mapped IPv6 addresses.
    // Open a native IPv4 UDP socket so lwIP matches incoming IPv4 datagrams.
    if (peer.ss_family == AF_INET6) {
        const struct sockaddr_in6 *ipv6 = (const struct sockaddr_in6 *)&peer;
        const uint8_t *bytes = ipv6->sin6_addr.s6_addr;
        const uint8_t mapped_prefix[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
        if (memcmp(bytes, mapped_prefix, sizeof(mapped_prefix)) == 0) {
            struct sockaddr_in ipv4 = {.sin_family = AF_INET};
            memcpy(&ipv4.sin_addr, bytes + sizeof(mapped_prefix), sizeof(ipv4.sin_addr));
            memcpy(&peer, &ipv4, sizeof(ipv4));
            address_len = sizeof(ipv4);
        }
    }
#endif
    uint16_t *port = address_port(&peer);
    if (!port)
        return ESP_FAIL;
    *port = htons((uint16_t)destination_port);
    int udp = socket(peer.ss_family, SOCK_DGRAM, IPPROTO_UDP);
    if (udp < 0)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not open RTP socket");

    const struct timeval timeout = {.tv_sec = 2};
    struct sockaddr_storage local;
    socklen_t local_len = sizeof(local);
    if (connect(udp, (struct sockaddr *)&peer, address_len) < 0 ||
        getsockname(udp, (struct sockaddr *)&local, &local_len) < 0 ||
        setsockopt(udp, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0) {
        close(udp);
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not set up RTP socket");
    }

    const uint32_t ssrc = esp_random();
    const uint32_t timestamp_base = esp_random();
    uint16_t sequence = (uint16_t)esp_random();
    const uint16_t *source_port = address_port(&local);
    if (!source_port || !*source_port) {
        close(udp);
        return ESP_FAIL;
    }
    char body[128];
    snprintf(body, sizeof(body), "{\"boot_id\":\"%016" PRIx64 "\",\"ssrc\":%" PRIu32 ",\"source_port\":%u}",
             g_boot_id, ssrc, (unsigned)ntohs(*source_port));
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (httpd_resp_sendstr(req, body) != ESP_OK) {
        close(udp);
        return ESP_FAIL;
    }
    uint32_t hello[2];
    const ssize_t hello_len = recv(udp, hello, sizeof(hello), 0);
    if (hello_len != (ssize_t)sizeof(uint32_t) || ntohl(hello[0]) != ssrc) {
        ESP_LOGW(TAG, "RTP receiver did not confirm the session (bytes=%d, errno=%d)", (int)hello_len, errno);
        close(udp);
        return ESP_FAIL;
    }

    // The TCP and RTP handlers share the single-task video server and its FIFO.
    rc_store_h264_client(true);
    bool started = false;
    int64_t last_frame = esp_timer_get_time();
    while (rtp_control_open(control) && esp_timer_get_time() - last_frame < 2000000) {
        rc_frame_t *frame = rc_store_h264_next(200);
        if (!frame)
            continue;
        last_frame = esp_timer_get_time();
        if (started || rc_h264_has_idr(frame->data, frame->len)) {
            const uint64_t us = frame->meta.dma_complete_us;
            const uint32_t ticks = timestamp_base + (uint32_t)(us / 100 * 9 + us % 100 * 9 / 100);
            started = (frame->meta.flags & RC_FLAG_DMA_VALID) &&
                      rc_h264_rtp(frame->data, frame->len, ticks, ssrc, &sequence, rtp_datagram, &udp);
        }
        rc_store_release(frame);
    }
    rc_store_h264_client(false);
    close(udp);
    return ESP_FAIL;  // Close the control session when its stream ends.
}

esp_err_t rc_network_start(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&ncfg);
    if (!netif)
        return ESP_ERR_NO_MEM;
    eth_mac_config_t mc = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t pc = ETH_PHY_DEFAULT_CONFIG();
    pc.phy_addr = -1;
    pc.reset_gpio_num = 51;
    eth_esp32_emac_config_t ec = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    /* P4 default RMII pins match Waveshare's schematic: MDC31 MDIO52,
     * TX_EN49 TXD0/1=34/35 CRS_DV28 RXD0/1=29/30 REF_CLK50. */
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&ec, &mc);
    esp_eth_phy_t *phy = esp_eth_phy_new_ip101(&pc);
    if (!mac || !phy)
        return ESP_ERR_NO_MEM;
    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_ERROR_CHECK(esp_eth_driver_install(&cfg, &eth));
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_ip, NULL));
    ESP_ERROR_CHECK(esp_eth_start(eth));
    httpd_config_t http = HTTPD_DEFAULT_CONFIG();
    http.stack_size = 6144;
    http.max_open_sockets = 4;
    http.send_wait_timeout = 2;
    http.recv_wait_timeout = 2;
    http.open_fn = open_camera_socket;
    ESP_ERROR_CHECK(httpd_start(&control_server, &http));
    const httpd_uri_t uris[] = {{.uri = "/health", .method = HTTP_GET, .handler = health},
                                {.uri = "/clock", .method = HTTP_GET, .handler = clock_reply},
                                {.uri = "/snapshot", .method = HTTP_GET, .handler = snapshot}};
    for (unsigned i = 0; i < sizeof(uris) / sizeof(uris[0]); i++)
        ESP_ERROR_CHECK(httpd_register_uri_handler(control_server, &uris[i]));
    ESP_ERROR_CHECK(rc_led_calibration_register(control_server));
    http.server_port = 81;
    http.ctrl_port = 32769;
    http.max_open_sockets = 1;
    http.lru_purge_enable = true;
    http.keep_alive_enable = true;
    http.keep_alive_idle = 10;
    http.keep_alive_interval = 3;
    http.keep_alive_count = 3;
    ESP_ERROR_CHECK(httpd_start(&stream_server, &http));
    const bool encoded_video = rc_mode_uses_h264(g_mode);
    const httpd_uri_t stream = {.uri = encoded_video ? "/video.h264" : "/stream",
                                .method = HTTP_GET,
                                .handler = encoded_video ? h264 : mjpeg};
    ESP_ERROR_CHECK(httpd_register_uri_handler(stream_server, &stream));
    if (encoded_video) {
        const httpd_uri_t udp_stream = {.uri = "/video.rtp", .method = HTTP_GET, .handler = rtp};
        return httpd_register_uri_handler(stream_server, &udp_stream);
    }
    return ESP_OK;
}
