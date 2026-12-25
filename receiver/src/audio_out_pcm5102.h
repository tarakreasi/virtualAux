#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>

namespace virtualaux {

class Pcm5102Output {
public:
    bool begin(uint32_t sample_rate = DEFAULT_SAMPLE_RATE, bool ultra_low_latency = false);
    bool reconfigureLatency(uint32_t sample_rate, bool ultra_low_latency);
    // Writes stereo 32-bit MSB-aligned I2S frames (handles both 16-bit Opus and 24-bit PCM)
    void writeStereoSamples32(const int32_t* stereo_i2s32, size_t frames_per_ch);
    void writeSilence(size_t frames_per_ch);
    void setHardwareMute(bool muted);
    void end();

    bool isUltraLowLatency() const { return ull_; }
    bool isHardwareMuted() const { return hw_muted_; }

private:
    bool initialized_ = false;
    bool ull_ = false;
    bool hw_muted_ = true;
};

} // namespace virtualaux
