#include "robotcam.h"
#include "frame_store.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <string.h>
#include <stdlib.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_video_init.h"
#include "esp_video_device.h"
#include "esp_video_ioctl.h"
#include "esp_video_isp_ioctl.h"

#define CAP_COUNT 3
static const char *TAG = "camera";
static int cap_fd = -1, enc_fd = -1;
static uint8_t *raw[CAP_COUNT], *encoded;
static size_t raw_size[CAP_COUNT], encoded_size;
static bool h264_mode;
static uint32_t manual_exposure;
static portMUX_TYPE irq_lock = portMUX_INITIALIZER_UNLOCKED;
static portMUX_TYPE stats_lock = portMUX_INITIALIZER_UNLOCKED;
static rc_stats_t stats;
static struct {
    void *buffer;
    uint64_t id, time_us;
} irq_record[CAP_COUNT];
static uint64_t irq_sequence;

/* Called by our pinned esp_video patch immediately before publishing a DMA buffer.
 * No allocation, logging, I2C or blocking operations are allowed here. */
void IRAM_ATTR robotcam_on_capture_done(void *buffer, size_t length) {
    (void)length;
    uint64_t now = (uint64_t)esp_timer_get_time();
    portENTER_CRITICAL_ISR(&irq_lock);
    uint64_t id = ++irq_sequence;
    for (unsigned i = 0; i < CAP_COUNT; i++)
        if (irq_record[i].buffer == buffer) {
            irq_record[i].time_us = now;
            irq_record[i].id = id;
            break;
        }
    portEXIT_CRITICAL_ISR(&irq_lock);
}

void rc_camera_stats(rc_stats_t *out) {
    portENTER_CRITICAL(&stats_lock);
    *out = stats;
    portEXIT_CRITICAL(&stats_lock);
}

static esp_err_t sensor_reg(bool write, uint32_t reg, uint32_t *value) {
    esp_cam_sensor_reg_val_t v = {.regaddr = reg, .value = *value};
    struct v4l2_ext_control c = {.id = write ? ESP_CAM_SENSOR_IOC_S_REG : ESP_CAM_SENSOR_IOC_G_REG,
                                 .size = sizeof(v),
                                 .p_u8 = (uint8_t *)&v};
    struct v4l2_ext_controls cs = {.ctrl_class = V4L2_CTRL_CLASS_ESP_CAM_IOCTL, .count = 1, .controls = &c};
    if (ioctl(cap_fd, write ? VIDIOC_S_EXT_CTRLS : VIDIOC_G_EXT_CTRLS, &cs) != 0)
        return ESP_FAIL;
    *value = v.value;
    return ESP_OK;
}
static esp_err_t read_sensor_u16(uint32_t high_reg, uint32_t *value) {
    uint32_t high = 0, low = 0;
    if (sensor_reg(false, high_reg, &high) != ESP_OK || sensor_reg(false, high_reg + 1, &low) != ESP_OK)
        return ESP_FAIL;
    *value = (high << 8) | low;
    return ESP_OK;
}

static esp_err_t write_checked_sensor_reg(uint16_t address, uint32_t value) {
    uint32_t readback = 0;
    if (sensor_reg(true, address, &value) != ESP_OK ||
        sensor_reg(false, address, &readback) != ESP_OK || readback != value)
        return ESP_FAIL;
    return ESP_OK;
}

static esp_err_t select_recording_sensor_mode(rc_resolution_t resolution) {
    struct v4l2_sensor_format_enum candidate = {0};
    for (; ioctl(cap_fd, VIDIOC_ENUM_SENSOR_FMT, &candidate) == 0; ++candidate.index) {
        if (candidate.format.width == resolution.width && candidate.format.height == resolution.height &&
            candidate.format.format == ESP_CAM_SENSOR_PIXFORMAT_RAW10 && candidate.format.fps == 45)
            return ioctl(cap_fd, VIDIOC_S_SENSOR_FMT, &candidate.format) == 0 ? ESP_OK : ESP_FAIL;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t configure_exposure(void) {
    /* Hold the vertical frame length in both automatic and manual exposure modes. */
    if (write_checked_sensor_reg(0x3503, CONFIG_ROBOTCAM_EXPOSURE_US ? 0x07 : 0x04) != ESP_OK)
        return ESP_FAIL;
    if (!CONFIG_ROBOTCAM_EXPOSURE_US && g_mode != RC_RECORD)
        return ESP_OK;
    esp_cam_sensor_format_t mode = {0};
    if (ioctl(cap_fd, VIDIOC_G_SENSOR_FMT, &mode) != 0 || !mode.isp_info)
        return ESP_FAIL;
    const uint32_t pclk = mode.isp_info->isp_v1_info.pclk;
    /* The OV5647 mode descriptor and the programmed line/frame lengths can differ. */
    uint32_t hts, vts;
    if (read_sensor_u16(0x380c, &hts) != ESP_OK || read_sensor_u16(0x380e, &vts) != ESP_OK)
        return ESP_FAIL;
    if (!pclk || !hts || vts < 8)
        return ESP_ERR_INVALID_STATE;
    if (g_mode == RC_RECORD) {
        /* Lengthen the sensor's binned 45 fps mode to a uniform 30 fps cadence. */
        const uint32_t fps_times_hts = hts * RC_CAMERA_FPS;
        const uint32_t recording_vts = (pclk + fps_times_hts / 2) / fps_times_hts;
        if (recording_vts < vts || recording_vts > UINT16_MAX)
            return ESP_ERR_INVALID_STATE;
        if (write_checked_sensor_reg(0x380e, recording_vts >> 8) != ESP_OK ||
            write_checked_sensor_reg(0x380f, recording_vts & 255) != ESP_OK)
            return ESP_FAIL;
        vts = recording_vts;
        ESP_LOGI(TAG, "Recording sensor timing HTS=%" PRIu32 " VTS=%" PRIu32, hts, vts);
    }
    if (!CONFIG_ROBOTCAM_EXPOSURE_US)
        return ESP_OK;
    const uint64_t line_us_numerator = (uint64_t)hts * 1000000;
    uint32_t lines = (uint32_t)(((uint64_t)CONFIG_ROBOTCAM_EXPOSURE_US * pclk + line_us_numerator / 2) /
                                line_us_numerator);
    if (!lines)
        lines = 1;
    if (lines > vts - 4)
        return ESP_ERR_INVALID_ARG;
    const uint32_t exposure_x16 = lines << 4;
    const struct {
        uint16_t address;
        uint8_t value;
    } settings[] = {
        {0x3500, (exposure_x16 >> 16) & 15},
        {0x3501, (exposure_x16 >> 8) & 255},
        {0x3502, exposure_x16 & 255},
        {0x350a, (CONFIG_ROBOTCAM_GAIN_X16 >> 8) & 3},
        {0x350b, CONFIG_ROBOTCAM_GAIN_X16 & 255},
    };
    for (size_t i = 0; i < sizeof(settings) / sizeof(settings[0]); ++i) {
        if (write_checked_sensor_reg(settings[i].address, settings[i].value) != ESP_OK)
            return ESP_FAIL;
    }
    manual_exposure = (uint32_t)(lines * line_us_numerator / pclk);
    ESP_LOGI(TAG, "Manual exposure setting %" PRIu32 " us (%" PRIu32 " lines); gain setting %d/16x; HTS=%" PRIu32
                  " VTS=%" PRIu32, manual_exposure, lines, CONFIG_ROBOTCAM_GAIN_X16, hts, vts);
    return ESP_OK;
}

#ifdef CONFIG_ROBOTCAM_ISP_TONE_CURVE
static esp_err_t configure_isp(void) {
    esp_video_isp_demosaic_t demosaic = {.enable = true, .gradient_ratio = 2.5f};
    /* Sample the sRGB transfer curve at the ISP's 16 supported breakpoints. */
    esp_video_isp_gamma_t gamma = {
        .enable = true,
        .points = {{16, 71}, {32, 99}, {48, 120}, {64, 137}, {80, 152}, {96, 165}, {112, 177}, {128, 188},
                   {144, 198}, {160, 208}, {176, 216}, {192, 225}, {208, 233}, {224, 241}, {240, 248}, {255, 255}},
    };
    struct v4l2_ext_control control[] = {
        {.id = V4L2_CID_USER_ESP_ISP_DEMOSAIC, .size = sizeof(demosaic), .p_u8 = (uint8_t *)&demosaic},
        {.id = V4L2_CID_USER_ESP_ISP_GAMMA, .size = sizeof(gamma), .p_u8 = (uint8_t *)&gamma},
    };
    struct v4l2_ext_controls controls = {
        .ctrl_class = V4L2_CTRL_CLASS_USER, .count = sizeof(control) / sizeof(control[0]), .controls = control};
    int isp_fd = open(ESP_VIDEO_ISP1_DEVICE_NAME, O_RDWR);
    if (isp_fd < 0)
        return ESP_ERR_NOT_SUPPORTED;
    int result = ioctl(isp_fd, VIDIOC_S_EXT_CTRLS, &controls);
    close(isp_fd);
    if (result != 0)
        return ESP_FAIL;
    ESP_LOGI(TAG, "Hardware demosaic and display gamma enabled");
    return ESP_OK;
}
#endif

static esp_err_t set_control(uint32_t cls, uint32_t id, int value) {
    struct v4l2_ext_control c = {.id = id, .value = value};
    struct v4l2_ext_controls cs = {.ctrl_class = cls, .count = 1, .controls = &c};
    return ioctl(enc_fd, VIDIOC_S_EXT_CTRLS, &cs) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t init_devices(void) {
    static const esp_video_init_csi_config_t csi = {
        .sccb_config = {.init_sccb = true,
                        .i2c_config = {.port = 0, .scl_pin = 8, .sda_pin = 7},
                        .freq = 100000},
        .reset_pin = -1,
        .pwdn_pin = -1,
        .dont_init_ldo = false};
    static const esp_video_init_config_t init = {.csi = &csi};
    ESP_ERROR_CHECK(esp_video_init(&init));
    cap_fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDWR);
    enc_fd = open(h264_mode ? ESP_VIDEO_H264_DEVICE_NAME : ESP_VIDEO_JPEG_DEVICE_NAME, O_RDWR);
    if (cap_fd < 0 || enc_fd < 0)
        return ESP_FAIL;
    const rc_resolution_t resolution = rc_mode_resolution(g_mode);
    if (g_mode == RC_RECORD)
        ESP_ERROR_CHECK(select_recording_sensor_mode(resolution));
    uint32_t fmt = h264_mode ? V4L2_PIX_FMT_YUV420 : V4L2_PIX_FMT_RGB565;
    struct v4l2_format f = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    f.fmt.pix.width = resolution.width;
    f.fmt.pix.height = resolution.height;
    f.fmt.pix.pixelformat = fmt;
    if (ioctl(cap_fd, VIDIOC_S_FMT, &f) != 0 || f.fmt.pix.width != resolution.width ||
        f.fmt.pix.height != resolution.height || f.fmt.pix.pixelformat != fmt)
        return ESP_ERR_NOT_SUPPORTED;
    ESP_ERROR_CHECK(configure_exposure());
    struct timeval timeout = {.tv_sec = 1, .tv_usec = 0};
    if (ioctl(cap_fd, VIDIOC_S_DQBUF_TIMEOUT, &timeout) != 0)
        return ESP_FAIL;
    struct v4l2_requestbuffers r = {
        .count = CAP_COUNT, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    if (ioctl(cap_fd, VIDIOC_REQBUFS, &r) != 0 || r.count != CAP_COUNT)
        return ESP_FAIL;
    for (unsigned i = 0; i < CAP_COUNT; i++) {
        struct v4l2_buffer b = {.index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
        if (ioctl(cap_fd, VIDIOC_QUERYBUF, &b) != 0)
            return ESP_FAIL;
        raw[i] = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, cap_fd, b.m.offset);
        raw_size[i] = b.length;
        if (raw[i] == MAP_FAILED || !raw[i])
            return ESP_ERR_NO_MEM;
        irq_record[i].buffer = raw[i];
        if (ioctl(cap_fd, VIDIOC_QBUF, &b) != 0)
            return ESP_FAIL;
    }
    f.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (ioctl(enc_fd, VIDIOC_S_FMT, &f) != 0)
        return ESP_FAIL;
    r = (struct v4l2_requestbuffers){
        .count = 1, .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_USERPTR};
    if (ioctl(enc_fd, VIDIOC_REQBUFS, &r) != 0)
        return ESP_FAIL;
    f.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    f.fmt.pix.pixelformat = h264_mode ? V4L2_PIX_FMT_H264 : V4L2_PIX_FMT_JPEG;
    if (ioctl(enc_fd, VIDIOC_S_FMT, &f) != 0)
        return ESP_FAIL;
    r = (struct v4l2_requestbuffers){
        .count = 1, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    if (ioctl(enc_fd, VIDIOC_REQBUFS, &r) != 0)
        return ESP_FAIL;
    struct v4l2_buffer b = {.index = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
    if (ioctl(enc_fd, VIDIOC_QUERYBUF, &b) != 0)
        return ESP_FAIL;
    encoded = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, enc_fd, b.m.offset);
    encoded_size = b.length;
    if (encoded == MAP_FAILED || !encoded)
        return ESP_ERR_NO_MEM;
    if (ioctl(enc_fd, VIDIOC_QBUF, &b) != 0)
        return ESP_FAIL;
    if (h264_mode) {
        ESP_ERROR_CHECK(set_control(V4L2_CID_CODEC_CLASS, V4L2_CID_MPEG_VIDEO_H264_I_PERIOD, 15));
        ESP_ERROR_CHECK(
            set_control(V4L2_CID_CODEC_CLASS, V4L2_CID_MPEG_VIDEO_BITRATE, CONFIG_ROBOTCAM_H264_BITRATE));
    } else
        ESP_ERROR_CHECK(set_control(V4L2_CID_JPEG_CLASS, V4L2_CID_JPEG_COMPRESSION_QUALITY,
                                    CONFIG_ROBOTCAM_JPEG_QUALITY));
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(enc_fd, VIDIOC_STREAMON, &type) != 0 || ioctl(cap_fd, VIDIOC_STREAMON, &type) != 0)
        return ESP_FAIL;
    type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    if (ioctl(enc_fd, VIDIOC_STREAMON, &type) != 0)
        return ESP_FAIL;
#ifdef CONFIG_ROBOTCAM_ISP_TONE_CURVE
    ESP_ERROR_CHECK(configure_isp());
#endif
    return ESP_OK;
}

static void capture_task(void *arg) {
    (void)arg;
    const rc_resolution_t resolution = rc_mode_resolution(g_mode);
    unsigned warmup = 30;
    for (;;) {
        struct v4l2_buffer cap = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
        if (ioctl(cap_fd, VIDIOC_DQBUF, &cap) != 0) {
            portENTER_CRITICAL(&stats_lock);
            stats.errors++;
            portEXIT_CRITICAL(&stats_lock);
            vTaskDelay(1);
            continue;
        }
        int64_t dq = esp_timer_get_time();
        if (cap.index >= CAP_COUNT || cap.bytesused > raw_size[cap.index]) {
            ESP_LOGE(TAG, "Invalid capture descriptor");
            abort();
        }
        rc_metadata_t m = {.flags = RC_FLAG_UNSYNCHRONIZED | RC_FLAG_EXPOSURE_UNCALIBRATED,
                           .boot_id = g_boot_id,
                           .dequeue_us = dq,
                           .width = resolution.width,
                           .height = resolution.height,
                           .exposure_us = manual_exposure};
        portENTER_CRITICAL(&irq_lock);
        m.frame_id = irq_record[cap.index].id;
        m.dma_complete_us = irq_record[cap.index].time_us;
        portEXIT_CRITICAL(&irq_lock);
        if (m.frame_id && m.dma_complete_us)
            m.flags |= RC_FLAG_DMA_VALID;
        if (m.exposure_us)
            m.flags |= RC_FLAG_MANUAL_SETTINGS;
        portENTER_CRITICAL(&stats_lock);
        stats.captured++;
        portEXIT_CRITICAL(&stats_lock);
        rc_frame_t *slot = NULL;
        if (warmup)
            warmup--;
        else if (g_mode != RC_USB || rc_webcam_take_request())
            slot = rc_store_reserve();
        if (!slot) {
            ESP_ERROR_CHECK(ioctl(cap_fd, VIDIOC_QBUF, &cap) == 0 ? ESP_OK : ESP_FAIL);
            portENTER_CRITICAL(&stats_lock);
            stats.dropped++;
            portEXIT_CRITICAL(&stats_lock);
            continue;
        }
        int64_t enc_start = esp_timer_get_time();
        struct v4l2_buffer in = {.index = 0,
                                 .type = V4L2_BUF_TYPE_VIDEO_OUTPUT,
                                 .memory = V4L2_MEMORY_USERPTR,
                                 .length = cap.bytesused};
        in.m.userptr = (unsigned long)raw[cap.index];
        struct v4l2_buffer out = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP};
        bool ok = ioctl(enc_fd, VIDIOC_QBUF, &in) == 0 && ioctl(enc_fd, VIDIOC_DQBUF, &out) == 0;
        if (ok)
            ok = ioctl(enc_fd, VIDIOC_DQBUF, &in) == 0;
        m.encode_done_us = esp_timer_get_time();
        if (!ok) {
            rc_store_cancel(slot);
            ESP_LOGE(TAG, "Encoder failed; resetting without reusing DMA-owned input");
            abort();
        }
        /* The encoder has released USERPTR before the camera buffer is requeued. */
        ESP_ERROR_CHECK(ioctl(cap_fd, VIDIOC_QBUF, &cap) == 0 ? ESP_OK : ESP_FAIL);
        slot->meta = m;
        slot->len = 0;
        if (ok && out.bytesused <= encoded_size) {
            if (h264_mode) {
                size_t prefix = rc_h264_sei(slot->data, slot->capacity, &m);
                if (prefix && out.bytesused <= slot->capacity - prefix) {
                    memcpy(slot->data + prefix, encoded, out.bytesused);
                    slot->len = prefix + out.bytesused;
                }
            } else
                slot->len = rc_wrap_jpeg(slot->data, slot->capacity, encoded, out.bytesused, &m);
        }
        if (ok)
            ESP_ERROR_CHECK(ioctl(enc_fd, VIDIOC_QBUF, &out) == 0 ? ESP_OK : ESP_FAIL);
        if (slot->len) {
            bool published = rc_store_publish(slot);
            portENTER_CRITICAL(&stats_lock);
            stats.encoded++;
            if (!published)
                stats.dropped++;
            stats.last = m;
            stats.last_encode_us = (uint32_t)(m.encode_done_us - enc_start);
            portEXIT_CRITICAL(&stats_lock);
        } else {
            rc_store_cancel(slot);
            portENTER_CRITICAL(&stats_lock);
            stats.errors++;
            portEXIT_CRITICAL(&stats_lock);
            /* A missing encoded reference frame invalidates subsequent P-frames.
             * Restart rather than continue a damaged H.264 stream. */
            if (h264_mode) {
                ESP_LOGE(TAG, "H264 output exceeded the bounded frame slot or was empty");
                abort();
            }
        }
    }
}

esp_err_t rc_camera_start(void) {
    h264_mode = rc_mode_uses_h264(g_mode);
    esp_err_t err = init_devices();
    if (err != ESP_OK)
        return err;
    return xTaskCreatePinnedToCore(capture_task, "capture", 6144, NULL, 12, NULL, 1) == pdPASS
               ? ESP_OK
               : ESP_ERR_NO_MEM;
}
