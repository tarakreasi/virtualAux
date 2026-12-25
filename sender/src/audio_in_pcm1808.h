#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>

namespace virtualaux {

class Pcm1808Input {
public:
    bool begin(uint32_t sample_rate = DEFAULT_SAMPLE_RATE, bool ultra_low_latency = false);
    bool reconfigureLatency(uint32_t sample_rate, bool ultra_low_latency);
    bool isUltraLowLatency() const { return ull_; }
    // Reads frames_per_ch raw stereo 32-bit MSB-aligned I2S words (960 for Opus 20ms, 240 for PCM 5ms).
    bool readRawI2sWords(int32_t* out_stereo_words, size_t frames_per_ch);
    // Legacy helper: reads 960 frames, scales, optional mono mix, returns dBFS.
    double readFrame(int out_channels, int input_gain_db, int16_t* out_pcm, size_t max_samples);
    void end();

private:
    bool initialized_ = false;
    bool ull_ = false;
};

} // namespace virtualaux
