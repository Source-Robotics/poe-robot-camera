#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define RC_META_SIZE 64u
#define RC_FLAG_DMA_VALID 1u
#define RC_FLAG_MANUAL_SETTINGS 2u
#define RC_FLAG_UNSYNCHRONIZED 4u
#define RC_FLAG_EXPOSURE_UNCALIBRATED 8u
#define RC_RTP_PACKET_BYTES 1200u
#define RC_RTP_H264_TYPE 96u
typedef struct {
    uint16_t flags;
    uint64_t boot_id, frame_id, dma_complete_us, dequeue_us, encode_done_us;
    uint32_t exposure_us;
    uint16_t width, height;
} rc_metadata_t;
void rc_meta_encode(uint8_t out[RC_META_SIZE], const rc_metadata_t *m);
bool rc_meta_decode(const uint8_t *data, size_t len, rc_metadata_t *m);
size_t rc_wrap_jpeg(uint8_t *dst, size_t capacity, const uint8_t *src, size_t len, const rc_metadata_t *m);
size_t rc_h264_sei(uint8_t *dst, size_t capacity, const rc_metadata_t *m);
bool rc_h264_has_idr(const uint8_t *data, size_t len);
typedef bool (*rc_rtp_emit_fn)(const uint8_t *packet, size_t len, void *ctx);
bool rc_h264_rtp(const uint8_t *data, size_t len, uint32_t timestamp, uint32_t ssrc,
                 uint16_t *sequence, rc_rtp_emit_fn emit, void *ctx);
