#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ANALYSIS_RATE 48000u
#define ANALYSIS_CHANNELS 8u
#define ANALYSIS_BANDS 16u
#ifndef ANALYSIS_MAX_SECONDS
#define ANALYSIS_MAX_SECONDS (24u * 60u * 60u)
#endif
struct audio_analyzer;
struct analysis_snapshot {
    bool supported, paused, capped;
    unsigned channels, rate;
    uint64_t frames, integrated_frames;
    double momentary, short_term, integrated, maximum_momentary, maximum_short_term;
    double true_peak[ANALYSIS_CHANNELS], maximum_true_peak[ANALYSIS_CHANNELS];
    bool spectrum_enabled, spectrum_ready;
    double spectrum_dbfs[ANALYSIS_BANDS];
};
extern const unsigned analysis_band_hz[ANALYSIS_BANDS];
/* Standard channel positions; unknown multichannel maps do not produce LUFS. */
struct audio_analyzer *audio_analyzer_create(unsigned channels, const uint32_t *positions);
void audio_analyzer_destroy(struct audio_analyzer *a);
void audio_analyzer_process(struct audio_analyzer *a, const float *pcm, size_t frames);
void audio_analyzer_snapshot(struct audio_analyzer *a, struct analysis_snapshot *s, bool final);
void audio_analyzer_reset(struct audio_analyzer *a);
void audio_analyzer_pause(struct audio_analyzer *a, bool paused);
int audio_analyzer_spectrum(struct audio_analyzer *a, bool enabled);
/* Advance the display peak window without altering accumulated maxima. */
void audio_analyzer_step(struct audio_analyzer *a);
