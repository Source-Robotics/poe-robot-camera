#include "frame_wire.h"
#include <string.h>
static const uint8_t magic[8] = {'S', 'R', 'C', 'A', 'M', '0', '0', '1'};
static const uint8_t uuid[16] = {0x53, 0x52, 0x43, 0x41, 0x4d, 0x45, 0x52, 0x41,
                                 0x54, 0x49, 0x4d, 0x45, 0x30, 0x30, 0x30, 0x31};
static void put(uint8_t *p, uint64_t v, unsigned n) {
    for (unsigned i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * (n - 1 - i)));
}
static uint64_t get(const uint8_t *p, unsigned n) {
    uint64_t v = 0;
    for (unsigned i = 0; i < n; i++)
        v = (v << 8) | p[i];
    return v;
}
void rc_meta_encode(uint8_t out[RC_META_SIZE], const rc_metadata_t *m) {
    memcpy(out, magic, 8);
    put(out + 8, 1, 2);
    put(out + 10, m->flags, 2);
    put(out + 12, RC_META_SIZE, 4);
    put(out + 16, m->boot_id, 8);
    put(out + 24, m->frame_id, 8);
    put(out + 32, m->dma_complete_us, 8);
    put(out + 40, m->dequeue_us, 8);
    put(out + 48, m->encode_done_us, 8);
    put(out + 56, m->exposure_us, 4);
    put(out + 60, m->width, 2);
    put(out + 62, m->height, 2);
}
bool rc_meta_decode(const uint8_t *p, size_t len, rc_metadata_t *m) {
    if (!p || !m || len != RC_META_SIZE || memcmp(p, magic, 8) || get(p + 8, 2) != 1 ||
        get(p + 12, 4) != RC_META_SIZE)
        return false;
    m->flags = (uint16_t)get(p + 10, 2);
    m->boot_id = get(p + 16, 8);
    m->frame_id = get(p + 24, 8);
    m->dma_complete_us = get(p + 32, 8);
    m->dequeue_us = get(p + 40, 8);
    m->encode_done_us = get(p + 48, 8);
    m->exposure_us = (uint32_t)get(p + 56, 4);
    m->width = (uint16_t)get(p + 60, 2);
    m->height = (uint16_t)get(p + 62, 2);
    return m->width > 0 && m->height > 0 && m->encode_done_us >= m->dequeue_us &&
           (!(m->flags & RC_FLAG_DMA_VALID) || m->dequeue_us >= m->dma_complete_us);
}
size_t rc_wrap_jpeg(uint8_t *dst, size_t capacity, const uint8_t *src, size_t len, const rc_metadata_t *m) {
    if (!dst || !src || !m || len < 4 || src[0] != 0xff || src[1] != 0xd8 || len > capacity ||
        capacity - len < RC_META_SIZE + 4)
        return 0;
    dst[0] = 0xff;
    dst[1] = 0xd8;
    dst[2] = 0xff;
    dst[3] = 0xef;
    put(dst + 4, RC_META_SIZE + 2, 2);
    rc_meta_encode(dst + 6, m);
    memcpy(dst + 6 + RC_META_SIZE, src + 2, len - 2);
    return len + RC_META_SIZE + 4;
}
size_t rc_h264_sei(uint8_t *dst, size_t capacity, const rc_metadata_t *m) {
    uint8_t rbsp[2 + 16 + RC_META_SIZE + 1];
    if (!dst || !m || capacity < 6)
        return 0;
    rbsp[0] = 5;
    rbsp[1] = 16 + RC_META_SIZE;
    memcpy(rbsp + 2, uuid, 16);
    rc_meta_encode(rbsp + 18, m);
    rbsp[sizeof(rbsp) - 1] = 0x80;
    dst[0] = 0;
    dst[1] = 0;
    dst[2] = 0;
    dst[3] = 1;
    dst[4] = 6;
    size_t n = 5;
    unsigned zeros = 0;
    for (size_t i = 0; i < sizeof(rbsp); i++) {
        if (zeros >= 2 && rbsp[i] <= 3) {
            if (n == capacity)
                return 0;
            dst[n++] = 3;
            zeros = 0;
        }
        if (n == capacity)
            return 0;
        dst[n++] = rbsp[i];
        zeros = rbsp[i] == 0 ? zeros + 1 : 0;
    }
    return n;
}
bool rc_h264_has_idr(const uint8_t *p, size_t n) {
    if (!p)
        return false;
    for (size_t i = 0; i + 3 < n; i++)
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && (p[i + 3] & 31) == 5)
            return true;
    return false;
}

/* Return the 00 00 01 suffix of an Annex B start code. */
static const uint8_t *start_code(const uint8_t *p, const uint8_t *end) {
    for (; end - p >= 3; p++)
        if (p[0] == 0 && p[1] == 0 && p[2] == 1)
            return p;
    return end;
}

bool rc_h264_rtp(const uint8_t *data, size_t len, uint32_t timestamp, uint32_t ssrc,
                 uint16_t *sequence, rc_rtp_emit_fn emit, void *ctx) {
    if (!data || len < 4 || !sequence || !emit)
        return false;
    const uint8_t *end = data + len;
    const uint8_t *code = start_code(data, end);
    if (code == end)
        return false;

    uint8_t packet[RC_RTP_PACKET_BYTES];
    packet[0] = 0x80;
    put(packet + 4, timestamp, 4);
    put(packet + 8, ssrc, 4);
    while (code != end) {
        const uint8_t *nal = code + 3;
        code = start_code(nal, end);
        const uint8_t *nal_end = code;
        while (nal_end > nal && nal_end[-1] == 0)
            nal_end--;  // Annex B padding or the zero byte of a four-byte start code.
        const size_t nal_len = (size_t)(nal_end - nal);
        if (!nal_len || (nal[0] & 0x80) || !(nal[0] & 31) || (nal[0] & 31) > 23)
            return false;

        if (nal_len <= sizeof(packet) - 12) {
            packet[1] = RC_RTP_H264_TYPE | (code == end ? 0x80 : 0);
            put(packet + 2, (*sequence)++, 2);
            memcpy(packet + 12, nal, nal_len);
            if (!emit(packet, 12 + nal_len, ctx))
                return false;
            continue;
        }

        /* RFC 6184 FU-A. The fragments carry the original NRI and NAL type. */
        packet[12] = (nal[0] & 0xe0) | 28;
        for (size_t pos = 1; pos < nal_len;) {
            const size_t available = sizeof(packet) - 14;
            const size_t left = nal_len - pos;
            const size_t amount = left < available ? left : available;
            const bool last_fragment = amount == left;
            packet[1] = RC_RTP_H264_TYPE | (last_fragment && code == end ? 0x80 : 0);
            put(packet + 2, (*sequence)++, 2);
            packet[13] = (nal[0] & 31) | (pos == 1 ? 0x80 : 0) | (last_fragment ? 0x40 : 0);
            memcpy(packet + 14, nal + pos, amount);
            if (!emit(packet, 14 + amount, ctx))
                return false;
            pos += amount;
        }
    }
    return true;
}
