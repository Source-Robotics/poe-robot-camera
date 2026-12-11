#include "audio_wav.h"

#include <string.h>

bool rc_mic_parse_duration(const char *text, unsigned *duration_ms) {
    unsigned value = 0;
    for (; *text >= '0' && *text <= '9'; ++text) {
        value = value * 10 + (unsigned)(*text - '0');
        if (value > RC_AUDIO_MAX_MS)
            return false;
    }
    if (*text || value < RC_MIC_MIN_MS)
        return false;
    *duration_ms = value;
    return true;
}

static void write_le16(uint8_t *dst, uint16_t value) {
    dst[0] = (uint8_t)value;
    dst[1] = (uint8_t)(value >> 8);
}

static void write_le32(uint8_t *dst, uint32_t value) {
    write_le16(dst, (uint16_t)value);
    write_le16(dst + 2, (uint16_t)(value >> 16));
}

void rc_wav_header(uint8_t header[RC_WAV_HEADER_BYTES], uint32_t pcm_bytes) {
    memcpy(header, "RIFF", 4);
    write_le32(header + 4, RC_WAV_HEADER_BYTES - 8 + pcm_bytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    write_le32(header + 16, 16);  /* Size of the PCM format chunk. */
    write_le16(header + 20, 1);   /* Uncompressed PCM. */
    write_le16(header + 22, RC_AUDIO_CHANNELS);
    write_le32(header + 24, RC_AUDIO_RATE_HZ);
    write_le32(header + 28, RC_AUDIO_RATE_HZ * RC_AUDIO_FRAME_BYTES);
    write_le16(header + 32, RC_AUDIO_FRAME_BYTES);
    write_le16(header + 34, RC_AUDIO_BITS);
    memcpy(header + 36, "data", 4);
    write_le32(header + 40, pcm_bytes);
}

bool rc_wav_valid(const uint8_t *wav, size_t size) {
    if (size <= RC_WAV_HEADER_BYTES || size > RC_WAV_HEADER_BYTES + RC_AUDIO_MAX_PCM_BYTES)
        return false;
    uint32_t pcm_bytes = (uint32_t)(size - RC_WAV_HEADER_BYTES);
    if (pcm_bytes % RC_AUDIO_FRAME_BYTES)
        return false;
    uint8_t header[RC_WAV_HEADER_BYTES];
    rc_wav_header(header, pcm_bytes);
    return memcmp(wav, header, sizeof(header)) == 0;
}

static void scale_pcm16(uint8_t *sample, int32_t numerator, int32_t denominator) {
    int32_t value = sample[0] | (int32_t)sample[1] << 8;
    if (value >= 0x8000)
        value -= 0x10000;
    write_le16(sample, (uint16_t)(value * numerator / denominator));
}

void rc_wav_fade_edges(uint8_t *pcm, size_t size) {
    const size_t frames = size / RC_AUDIO_FRAME_BYTES;
    size_t fade_frames = RC_AUDIO_RATE_HZ * 5 / 1000;
    if (fade_frames > frames / 2)
        fade_frames = frames / 2;
    for (size_t i = 0; i < fade_frames; ++i) {
        scale_pcm16(pcm + i * RC_AUDIO_FRAME_BYTES, (int32_t)i, (int32_t)fade_frames);
        scale_pcm16(pcm + (frames - 1 - i) * RC_AUDIO_FRAME_BYTES,
                    (int32_t)i, (int32_t)fade_frames);
    }
}
