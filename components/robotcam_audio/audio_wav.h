#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    RC_AUDIO_RATE_HZ = 16000,
    RC_AUDIO_BITS = 16,
    RC_AUDIO_CHANNELS = 1,
    RC_AUDIO_FRAME_BYTES = RC_AUDIO_CHANNELS * RC_AUDIO_BITS / 8,
    RC_AUDIO_MAX_MS = 5000,
    RC_AUDIO_MAX_PCM_BYTES = RC_AUDIO_MAX_MS * (RC_AUDIO_RATE_HZ / 1000) * RC_AUDIO_FRAME_BYTES,
    RC_MIC_MIN_MS = 100,
    RC_MIC_DEFAULT_MS = 1000,
    RC_WAV_HEADER_BYTES = 44,
};

bool rc_mic_parse_duration(const char *text, unsigned *duration_ms);
void rc_wav_header(uint8_t header[RC_WAV_HEADER_BYTES], uint32_t pcm_bytes);
bool rc_wav_valid(const uint8_t *wav, size_t size);
void rc_wav_fade_edges(uint8_t *pcm, size_t size);
