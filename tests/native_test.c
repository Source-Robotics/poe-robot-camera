#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "frame_store.h"
#include "frame_wire.h"
#include "audio_wav.h"
static void fill(rc_frame_t *f, unsigned id) {
    assert(f);
    f->meta = (rc_metadata_t){.flags = RC_FLAG_DMA_VALID,
                              .frame_id = id,
                              .dma_complete_us = id * 100,
                              .width = 1920,
                              .height = 1080};
    f->data[0] = (uint8_t)id;
    f->len = 1;
}
static void save(const char *dir, const char *name, const uint8_t *data, size_t n) {
    char path[1024];
    int count = snprintf(path, sizeof(path), "%s/%s", dir, name);
    assert(count > 0 && count < (int)sizeof(path));
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(data, 1, n, f) == n);
    fclose(f);
}
typedef struct {
    uint8_t data[3 * RC_RTP_PACKET_BYTES];
    size_t size;
} rtp_vector_t;

static bool collect_rtp(const uint8_t *packet, size_t len, void *ctx) {
    rtp_vector_t *vector = ctx;
    assert(len <= RC_RTP_PACKET_BYTES && vector->size + 2 + len <= sizeof(vector->data));
    vector->data[vector->size++] = (uint8_t)(len >> 8);
    vector->data[vector->size++] = (uint8_t)len;
    memcpy(vector->data + vector->size, packet, len);
    vector->size += len;
    return true;
}

static void rtp_wire_test(const char *dir, const rc_metadata_t *metadata) {
    uint8_t frame[RC_RTP_PACKET_BYTES + 512];
    size_t pos = rc_h264_sei(frame, sizeof(frame), metadata);
    assert(pos > 0);
    const uint8_t nals[] = {0, 0, 1, 0x67, 0x80, 0, 0, 0, 1, 0x68, 0x80, 0, 0, 1, 0x65};
    memcpy(frame + pos, nals, sizeof(nals));
    pos += sizeof(nals);
    memset(frame + pos, 0xab, RC_RTP_PACKET_BYTES);
    pos += RC_RTP_PACKET_BYTES;
    frame[pos++] = 0;
    uint16_t sequence = UINT16_MAX - 1;
    rtp_vector_t vector = {0};
    assert(rc_h264_rtp(frame, pos, 0x12345678, 0xabcdef01, &sequence, collect_rtp, &vector));
    assert(sequence == 3);
    save(dir, "rtp.bin", vector.data, vector.size);
}

static void wire_tests(const char *dir) {
    rc_metadata_t m = {.flags = 15,
                       .boot_id = 0x0123456789abcdefULL,
                       .frame_id = 42,
                       .dma_complete_us = 1000000,
                       .dequeue_us = 1000123,
                       .encode_done_us = 1003456,
                       .exposure_us = 5000,
                       .width = 1920,
                       .height = 1080},
                  out;
    uint8_t data[512], meta[RC_META_SIZE];
    rc_meta_encode(meta, &m);
    assert(rc_meta_decode(meta, sizeof(meta), &out));
    assert(out.boot_id == m.boot_id && out.frame_id == 42 && out.exposure_us == 5000);
    for (size_t n = 0; n < RC_META_SIZE; n++)
        assert(!rc_meta_decode(meta, n, &out));
    meta[8] = 1;
    assert(!rc_meta_decode(meta, sizeof(meta), &out));
    rc_meta_encode(meta, &m);
    const uint8_t jpeg[] = {255, 216, 255, 224, 0, 4, 'A', 'B', 255, 217};
    memset(data, 0xcc, sizeof(data));
    assert(!rc_wrap_jpeg(data, sizeof(jpeg) + RC_META_SIZE + 3, jpeg, sizeof(jpeg), &m));
    assert(data[0] == 0xcc);
    size_t n = rc_wrap_jpeg(data, sizeof(data), jpeg, sizeof(jpeg), &m);
    assert(n == sizeof(jpeg) + RC_META_SIZE + 4);
    assert(data[n] == 0xcc && data[3] == 0xef && data[n - 1] == 0xd9);
    save(dir, "frame.jpg", data, n);
    save(dir, "metadata.bin", meta, sizeof(meta));
    n = rc_h264_sei(data, sizeof(data), &m);
    assert(n > RC_META_SIZE);
    save(dir, "sei.h264", data, n);
    assert(!rc_h264_sei(data, 5, &m));
    const uint8_t idr[] = {0, 0, 0, 1, 0x65, 0x88};
    assert(rc_h264_has_idr(idr, sizeof(idr)));
    assert(!rc_h264_has_idr(idr, 4));
    rtp_wire_test(dir, &m);
}
static void audio_wire_tests(const char *dir) {
    unsigned duration = 0;
    assert(rc_mic_parse_duration("100", &duration) && duration == RC_MIC_MIN_MS);
    assert(rc_mic_parse_duration("5000", &duration) && duration == RC_AUDIO_MAX_MS);
    const char *invalid[] = {"", "99", "5001", "-100", "+100", "100&duration_ms=101",
                             "100ms", "100 ", "9999999999999999999999"};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(!rc_mic_parse_duration(invalid[i], &duration));

    enum { pcm_bytes = RC_MIC_MIN_MS * (RC_AUDIO_RATE_HZ / 1000) * RC_AUDIO_FRAME_BYTES };
    uint8_t wav[RC_WAV_HEADER_BYTES + pcm_bytes] = {0};
    rc_wav_header(wav, pcm_bytes);
    wav[RC_WAV_HEADER_BYTES] = 0x34;
    wav[RC_WAV_HEADER_BYTES + 1] = 0x12;
    save(dir, "mic.wav", wav, sizeof(wav));
    assert(rc_wav_valid(wav, sizeof(wav)));
    assert(!rc_wav_valid(wav, sizeof(wav) - 1));
    assert(!rc_wav_valid(wav, sizeof(wav) - 2));
    assert(!rc_wav_valid(wav, RC_WAV_HEADER_BYTES));
    assert(!rc_wav_valid(wav, RC_WAV_HEADER_BYTES + RC_AUDIO_MAX_PCM_BYTES + 2));
    wav[22] = 2;
    assert(!rc_wav_valid(wav, sizeof(wav)));
    wav[22] = 1;
    wav[24] ^= 1;
    assert(!rc_wav_valid(wav, sizeof(wav)));

    uint8_t short_clip[] = {0, 0x80, 0, 0x80, 0xa2, 0x1a, 0, 0x40, 0, 0x40};
    const uint8_t faded[] = {0, 0, 0, 0xc0, 0xa2, 0x1a, 0, 0x20, 0, 0};
    rc_wav_fade_edges(short_clip, sizeof(short_clip));
    assert(!memcmp(short_clip, faded, sizeof(faded)));
}

int main(int argc, char **argv) {
    assert(argc == 3);
    bool h264 = !strcmp(argv[1], "h264");
    wire_tests(argv[2]);
    audio_wire_tests(argv[2]);
    assert(rc_store_init(h264, 512) == ESP_OK);
    rc_frame_t *a, *b, *c;
    if (!h264) {
        a = rc_store_reserve();
        fill(a, 1);
        assert(rc_store_publish(a));
        assert(rc_store_latest(0, 0, 0) == a);
        b = rc_store_reserve();
        fill(b, 2);
        assert(rc_store_publish(b));
        assert(rc_store_latest(1, 0, 0) == b);
        c = rc_store_reserve();
        fill(c, 3);
        assert(rc_store_publish(c));
        assert(rc_store_latest(2, 0, 0) == c);
        assert(!rc_store_reserve());
        assert(!rc_store_latest(3, 0, 0));
        assert(!rc_store_latest(0, 300, 0));
        rc_store_release(a);
        assert(rc_store_reserve() == a);
        assert(b->data[0] == 2 && c->data[0] == 3);
        rc_store_cancel(a);
        rc_store_release(b);
        rc_store_release(c);
        assert(rc_store_latest(0, 299, 0) == c);
        rc_store_release(c);
        assert(!rc_store_latest(3, 0, 5));
    } else {
        assert(!rc_store_reserve());
        rc_store_h264_client(true);
        a = rc_store_reserve();
        fill(a, 1);
        assert(rc_store_publish(a));
        b = rc_store_reserve();
        fill(b, 2);
        assert(rc_store_publish(b));
        assert(!rc_store_reserve()); /* Full FIFO prevents encoding another reference frame. */
        assert(rc_store_h264_next(0) == a);
        c = rc_store_reserve();
        fill(c, 3);
        assert(rc_store_publish(c));
        assert(!rc_store_reserve());
        rc_store_release(a);
        assert(!rc_store_reserve());
        assert(rc_store_h264_next(0) == b);
        rc_store_release(b);
        assert(rc_store_h264_next(0) == c);
        rc_store_release(c);
        a = rc_store_reserve();
        fill(a, 4);
        rc_store_h264_client(false);
        assert(!rc_store_publish(a));
        assert(!rc_store_reserve());
        rc_store_h264_client(true);
        assert(rc_store_reserve());
    }
    puts(h264 ? "PASS: C wire format + H264 FIFO ownership/backpressure"
              : "PASS: C wire format + JPEG ownership/freshness");
    return 0;
}
