#include "robotcam_audio.h"
#include "audio_wav.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"

enum {
    AUDIO_PORT = 82,
    AUDIO_CTRL_PORT = 32770,
    AUDIO_I2S_MCLK = 13,
    AUDIO_I2S_BCLK = 12,
    AUDIO_I2S_WS = 10,
    AUDIO_I2S_DIN = 11,
    AUDIO_I2S_DOUT = 9,
    AUDIO_DMA_BUFFERS = 4,
    AUDIO_DMA_FRAMES = RC_AUDIO_RATE_HZ / 100,
    AUDIO_BLOCK_BYTES = AUDIO_DMA_FRAMES * RC_AUDIO_FRAME_BYTES,
    MIC_WARMUP_BLOCKS = 10,
    SPEAKER_GAIN_DB = -18,
};

typedef struct {
    i2s_chan_handle_t channel;
    const audio_codec_if_t *codec;
} audio_path_t;

static const char *TAG = "robotcam_audio";
static const audio_codec_ctrl_if_t *codec_ctrl;
static uint64_t audio_boot_id;
static bool ready;
/* Odd while armed. A request keeps its original value across disarm and rearm. */
static atomic_uint mic_generation;
static atomic_uint speaker_generation;
static atomic_bool rx_overrun;

bool rc_audio_console_command(const char *line) {
    atomic_uint *generation;
    const char *device;
    if (!strncmp(line, "mic ", 4)) {
        device = "Microphone";
        generation = &mic_generation;
        line += 4;
    } else if (!strncmp(line, "speaker ", 8)) {
        device = "Speaker";
        generation = &speaker_generation;
        line += 8;
    } else {
        return false;
    }
    bool on = !strcmp(line, "on");
    bool off = !strcmp(line, "off");
    if (!on && !off && strcmp(line, "status"))
        return false;
    if (!ready) {
        ESP_LOGI(TAG, "%s unavailable", device);
        return true;
    }
    unsigned current = atomic_load(generation);
    if ((on && !(current & 1)) || (off && (current & 1)))
        atomic_store(generation, ++current);
    ESP_LOGI(TAG, "%s %s", device, current & 1 ? "armed" : "disarmed");
    return true;
}

static bool IRAM_ATTR on_rx_overrun(i2s_chan_handle_t channel, i2s_event_data_t *event, void *ctx) {
    (void)channel;
    (void)event;
    (void)ctx;
    atomic_store_explicit(&rx_overrun, true, memory_order_relaxed);
    return false;
}

static esp_err_t init_i2s(i2s_dir_t direction, i2s_chan_handle_t *handle) {
    bool transmit = direction == I2S_DIR_TX;
    if (!transmit) {
        /* The I2S driver enables input but leaves the pad's output state intact. */
        const gpio_config_t input = {.pin_bit_mask = 1ULL << AUDIO_I2S_DIN, .mode = GPIO_MODE_INPUT};
        ESP_RETURN_ON_ERROR(gpio_config(&input), TAG, "Cannot configure codec data input");
    }
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_desc_num = AUDIO_DMA_BUFFERS;
    channel.dma_frame_num = AUDIO_DMA_FRAMES;
    channel.auto_clear_after_cb = transmit;
    i2s_std_config_t i2s = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RC_AUDIO_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.mclk = AUDIO_I2S_MCLK, .bclk = AUDIO_I2S_BCLK, .ws = AUDIO_I2S_WS,
                     .dout = transmit ? AUDIO_I2S_DOUT : I2S_GPIO_UNUSED,
                     .din = transmit ? I2S_GPIO_UNUSED : AUDIO_I2S_DIN},
    };
    i2s.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, transmit ? handle : NULL,
                                       transmit ? NULL : handle), TAG, "Cannot allocate I2S");
    esp_err_t err = i2s_channel_init_std_mode(*handle, &i2s);
    if (err == ESP_OK && !transmit) {
        const i2s_event_callbacks_t callbacks = {.on_recv_q_ovf = on_rx_overrun};
        err = i2s_channel_register_event_callback(*handle, &callbacks, NULL);
    }
    if (err == ESP_OK)
        err = i2s_channel_enable(*handle);
    if (err != ESP_OK)
        i2s_del_channel(*handle);
    return err;
}

static esp_err_t close_audio_path(const audio_path_t *path, esp_err_t err) {
    if (path->codec) {
        if (path->codec->enable(path->codec, false) != ESP_CODEC_DEV_OK && err == ESP_OK)
            err = ESP_FAIL;
        audio_codec_delete_codec_if(path->codec);
    }
    esp_err_t stop_err = i2s_channel_disable(path->channel);
    esp_err_t delete_err = i2s_del_channel(path->channel);
    if (err != ESP_OK)
        return err;
    return stop_err == ESP_OK ? delete_err : stop_err;
}

static esp_err_t open_audio_path(i2s_dir_t direction, audio_path_t *path) {
    esp_err_t err = init_i2s(direction, &path->channel);
    if (err != ESP_OK)
        return err;
    es8311_codec_cfg_t codec_config = {
        .codec_mode = direction == I2S_DIR_TX ? ESP_CODEC_DEV_WORK_MODE_DAC : ESP_CODEC_DEV_WORK_MODE_ADC,
        .ctrl_if = codec_ctrl,
        .pa_pin = -1,
        .use_mclk = true,
        .no_dac_ref = true,
    };
    path->codec = es8311_codec_new(&codec_config);
    esp_codec_dev_sample_info_t format = {.sample_rate = RC_AUDIO_RATE_HZ,
                                          .bits_per_sample = RC_AUDIO_BITS,
                                          .channel = RC_AUDIO_CHANNELS};
    const audio_codec_if_t *codec = path->codec;
    if (!codec || codec->set_fs(codec, &format) != ESP_CODEC_DEV_OK ||
        codec->enable(codec, true) != ESP_CODEC_DEV_OK)
        return close_audio_path(path, ESP_FAIL);
    return ESP_OK;
}

static esp_err_t read_block(i2s_chan_handle_t rx, void *buffer, size_t size, unsigned generation) {
    if (atomic_load(&mic_generation) != generation)
        return ESP_ERR_INVALID_STATE;
    size_t read = 0;
    esp_err_t err = i2s_channel_read(rx, buffer, size, &read, 100);
    return err == ESP_OK && read != size ? ESP_ERR_INVALID_SIZE : err;
}

static esp_err_t capture_pcm(uint8_t *pcm, size_t size, unsigned generation,
                             int64_t *read_start_us, int64_t *read_end_us) {
    audio_path_t path = {0};
    esp_err_t err = open_audio_path(I2S_DIR_RX, &path);
    if (err != ESP_OK)
        return err;
    if (path.codec->set_mic_gain(path.codec, 24.0f) != ESP_CODEC_DEV_OK)
        return close_audio_path(&path, ESP_FAIL);

    /* Drain the ADC startup transient and the samples queued while configuring it. */
    uint8_t discard[AUDIO_BLOCK_BYTES];
    for (unsigned i = 0; i < MIC_WARMUP_BLOCKS && err == ESP_OK; ++i)
        err = read_block(path.channel, discard, sizeof(discard), generation);

    atomic_store_explicit(&rx_overrun, false, memory_order_relaxed);
    *read_start_us = esp_timer_get_time();
    for (size_t offset = 0; offset < size && err == ESP_OK;) {
        size_t block = size - offset < AUDIO_BLOCK_BYTES ? size - offset : AUDIO_BLOCK_BYTES;
        err = read_block(path.channel, pcm + offset, block, generation);
        if (atomic_load_explicit(&rx_overrun, memory_order_relaxed))
            err = ESP_ERR_INVALID_RESPONSE;
        offset += block;
    }
    *read_end_us = esp_timer_get_time();

    return close_audio_path(&path, err);
}

static esp_err_t audio_status(httpd_req_t *req) {
    char body[240];
    snprintf(body, sizeof(body),
             "{\"armed\":%s,\"speaker_armed\":%s,\"boot_id\":\"%016" PRIx64 "\",\"sample_rate_hz\":%d,"
             "\"bits_per_sample\":%d,\"channels\":%d,\"min_duration_ms\":%d,\"max_duration_ms\":%d}",
             atomic_load(&mic_generation) & 1 ? "true" : "false",
             atomic_load(&speaker_generation) & 1 ? "true" : "false", audio_boot_id,
             RC_AUDIO_RATE_HZ, RC_AUDIO_BITS, RC_AUDIO_CHANNELS, RC_MIC_MIN_MS, RC_AUDIO_MAX_MS);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, body);
}

static esp_err_t mic_wav(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    unsigned generation = atomic_load(&mic_generation);
    if (!(generation & 1)) {
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "Microphone disarmed. Use mic on at the programming UART.");
    }

    unsigned duration_ms = RC_MIC_DEFAULT_MS;
    if (httpd_req_get_url_query_len(req)) {
        const char prefix[] = "duration_ms=";
        char query[32];
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
            strncmp(query, prefix, sizeof(prefix) - 1) ||
            !rc_mic_parse_duration(query + sizeof(prefix) - 1, &duration_ms)) {
            httpd_resp_set_status(req, "400 Bad Request");
            return httpd_resp_sendstr(req, "Expected duration_ms from 100 to 5000.");
        }
    }

    uint32_t pcm_bytes = duration_ms * (RC_AUDIO_RATE_HZ / 1000) * RC_AUDIO_FRAME_BYTES;
    size_t total_bytes = RC_WAV_HEADER_BYTES + pcm_bytes;
    uint8_t *wav = heap_caps_malloc(total_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "Audio buffer unavailable.");
    }
    int64_t read_start_us = 0, read_end_us = 0;
    esp_err_t err = capture_pcm(wav + RC_WAV_HEADER_BYTES, pcm_bytes, generation,
                                &read_start_us, &read_end_us);
    if (atomic_load(&mic_generation) != generation) {
        httpd_resp_set_status(req, "403 Forbidden");
        err = httpd_resp_sendstr(req, "Microphone disarmed during capture.");
    } else if (err != ESP_OK) {
        ESP_LOGW(TAG, "Audio capture failed: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "503 Service Unavailable");
        err = httpd_resp_sendstr(req, "Audio capture failed. See UART log.");
    } else {
        char boot[17], start[24], end[24];
        snprintf(boot, sizeof(boot), "%016" PRIx64, audio_boot_id);
        snprintf(start, sizeof(start), "%" PRId64, read_start_us);
        snprintf(end, sizeof(end), "%" PRId64, read_end_us);
        rc_wav_header(wav, pcm_bytes);
        httpd_resp_set_type(req, "audio/wav");
        httpd_resp_set_hdr(req, "X-Boot-Id", boot);
        httpd_resp_set_hdr(req, "X-Audio-Read-Start-Us", start);
        httpd_resp_set_hdr(req, "X-Audio-Read-End-Us", end);
        err = httpd_resp_send(req, (const char *)wav, total_bytes);
    }
    free(wav);
    return err;
}

static esp_err_t write_block(i2s_chan_handle_t tx, const void *data, size_t size, unsigned generation) {
    if (atomic_load(&speaker_generation) != generation)
        return ESP_ERR_INVALID_STATE;
    size_t written = 0;
    esp_err_t err = i2s_channel_write(tx, data, size, &written, 100);
    return err == ESP_OK && written != size ? ESP_ERR_INVALID_SIZE : err;
}

static esp_err_t play_pcm(const uint8_t *pcm, size_t size, unsigned generation) {
    audio_path_t path = {0};
    esp_err_t err = open_audio_path(I2S_DIR_TX, &path);
    if (err != ESP_OK)
        return err;
    if (path.codec->set_vol(path.codec, SPEAKER_GAIN_DB) != ESP_CODEC_DEV_OK)
        return close_audio_path(&path, ESP_FAIL);

    /* Clocks and quiet output settle before the amplifier is enabled. */
    const uint8_t silence[AUDIO_BLOCK_BYTES] = {0};
    for (unsigned i = 0; i < AUDIO_DMA_BUFFERS + 1 && err == ESP_OK; ++i)
        err = write_block(path.channel, silence, sizeof(silence), generation);
    if (err == ESP_OK && atomic_load(&speaker_generation) == generation)
        err = gpio_set_level(GPIO_NUM_53, 1);
    for (size_t offset = 0; offset < size && err == ESP_OK;) {
        size_t block = size - offset < AUDIO_BLOCK_BYTES ? size - offset : AUDIO_BLOCK_BYTES;
        err = write_block(path.channel, pcm + offset, block, generation);
        offset += block;
    }
    /* Fill a full ring with silence to let the last PCM samples leave DMA. */
    for (unsigned i = 0; i < AUDIO_DMA_BUFFERS + 1 && err == ESP_OK; ++i)
        err = write_block(path.channel, silence, sizeof(silence), generation);
    gpio_set_level(GPIO_NUM_53, 0);
    return close_audio_path(&path, err);
}

static esp_err_t speaker_reply(httpd_req_t *req, const char *status, const char *message) {
    httpd_resp_set_status(req, status);
    httpd_resp_set_hdr(req, "Connection", "close");
    httpd_resp_sendstr(req, message);
    /* Unread request bytes must not occupy the only audio socket. */
    return ESP_FAIL;
}

static esp_err_t speaker_wav(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    unsigned generation = atomic_load(&speaker_generation);
    if (!(generation & 1))
        return speaker_reply(req, "403 Forbidden", "Speaker disarmed. Use speaker on at the programming UART.");
    if (req->content_len > RC_WAV_HEADER_BYTES + RC_AUDIO_MAX_PCM_BYTES)
        return speaker_reply(req, "413 Payload Too Large", "Maximum clip duration is five seconds.");
    char content_type[24];
    if (httpd_req_get_hdr_value_str(req, "Content-Type", content_type, sizeof(content_type)) != ESP_OK ||
        strcasecmp(content_type, "audio/wav"))
        return speaker_reply(req, "415 Unsupported Media Type", "Expected Content-Type audio/wav.");
    size_t size = req->content_len;
    if (size <= RC_WAV_HEADER_BYTES)
        return speaker_reply(req, "400 Bad Request", "Expected a PCM WAV clip.");
    uint8_t *wav = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav)
        return speaker_reply(req, "503 Service Unavailable", "Audio buffer unavailable.");

    int64_t deadline = esp_timer_get_time() + 3000000;
    for (size_t received = 0; received < size;) {
        if (atomic_load(&speaker_generation) != generation) {
            free(wav);
            return speaker_reply(req, "403 Forbidden", "Speaker disarmed during upload.");
        }
        int count = httpd_req_recv(req, (char *)wav + received, size - received);
        if (count == HTTPD_SOCK_ERR_TIMEOUT || esp_timer_get_time() > deadline) {
            free(wav);
            return speaker_reply(req, "408 Request Timeout", "Audio upload timed out.");
        }
        if (count <= 0) {
            free(wav);
            return ESP_FAIL;
        }
        received += (size_t)count;
    }
    if (!rc_wav_valid(wav, size)) {
        free(wav);
        return speaker_reply(req, "400 Bad Request", "Expected canonical 16 kHz, 16-bit mono PCM WAV.");
    }
    size_t pcm_bytes = size - RC_WAV_HEADER_BYTES;
    uint8_t *pcm = wav + RC_WAV_HEADER_BYTES;
    rc_wav_fade_edges(pcm, pcm_bytes);
    esp_err_t err = play_pcm(pcm, pcm_bytes, generation);
    free(wav);

    if (atomic_load(&speaker_generation) != generation)
        return speaker_reply(req, "403 Forbidden", "Speaker disarmed during playback.");
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Audio playback failed: %s", esp_err_to_name(err));
        return speaker_reply(req, "503 Service Unavailable", "Audio playback failed. See UART log.");
    }
    char body[106];
    snprintf(body, sizeof(body),
             "{\"samples_played\":%u,\"sample_rate_hz\":%d,\"boot_id\":\"%016" PRIx64 "\"}",
             (unsigned)(pcm_bytes / RC_AUDIO_FRAME_BYTES), RC_AUDIO_RATE_HZ, audio_boot_id);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, body);
}

esp_err_t rc_audio_start(i2c_master_bus_handle_t bus, uint64_t boot_id) {
    ESP_RETURN_ON_ERROR(i2c_master_probe(bus, ES8311_CODEC_DEFAULT_ADDR >> 1, 100),
                        TAG, "ES8311 did not respond");
    audio_codec_i2c_cfg_t i2c = {.port = I2C_NUM_0,
                                 .addr = ES8311_CODEC_DEFAULT_ADDR,
                                 .bus_handle = bus};
    codec_ctrl = audio_codec_new_i2c_ctrl(&i2c);
    if (!codec_ctrl)
        return ESP_ERR_NO_MEM;

    audio_boot_id = boot_id;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = AUDIO_PORT;
    config.ctrl_port = AUDIO_CTRL_PORT;
    config.stack_size = 6144;
    config.max_open_sockets = 1;
    config.lru_purge_enable = true;
    config.send_wait_timeout = 2;
    config.recv_wait_timeout = 2;
    httpd_handle_t server = NULL;
    esp_err_t err = httpd_start(&server, &config);
    const httpd_uri_t status = {.uri = "/health", .method = HTTP_GET, .handler = audio_status};
    const httpd_uri_t wav = {.uri = "/audio.wav", .method = HTTP_GET, .handler = mic_wav};
    if (err == ESP_OK)
        err = httpd_register_uri_handler(server, &status);
    if (err == ESP_OK)
        err = httpd_register_uri_handler(server, &wav);
    const httpd_uri_t speaker = {.uri = "/speaker.wav", .method = HTTP_POST, .handler = speaker_wav};
    if (err == ESP_OK)
        err = httpd_register_uri_handler(server, &speaker);
    if (err != ESP_OK) {
        if (server)
            httpd_stop(server);
        audio_codec_delete_ctrl_if(codec_ctrl);
        codec_ctrl = NULL;
        return err;
    }
    ready = true;
    ESP_LOGI(TAG, "ES8311 detected, audio HTTP port %d, microphone and speaker disarmed", AUDIO_PORT);
    return ESP_OK;
}
