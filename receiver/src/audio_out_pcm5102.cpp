#include "audio_out_pcm5102.h"

#include <algorithm>
#include <cstring>

#ifdef ARDUINO
#include <Arduino.h>
#include <driver/i2s.h>

namespace virtualaux {

namespace {
constexpr i2s_port_t kI2sPort = I2S_NUM_0;
int32_t g_silence_buf[DEFAULT_FRAME_SAMPLES * 2] = {0};
} // namespace

void Pcm5102Output::setHardwareMute(bool muted) {
    hw_muted_ = muted;
    if (PIN_DAC_XSMT < 0) return;
    pinMode(PIN_DAC_XSMT, OUTPUT);
    // PCM5102A XSMT: LOW = soft-mute engaged, HIGH = audio output active
    digitalWrite(PIN_DAC_XSMT, muted ? LOW : HIGH);
}

bool Pcm5102Output::begin(uint32_t sample_rate, bool ultra_low_latency) {
    if (initialized_) return true;
    setHardwareMute(true);

    i2s_config_t cfg = {};
    cfg.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_TX);
    cfg.sample_rate = sample_rate;
    // 32-bit I2S slot natively transports 16-bit Opus (<< 16) AND full 24-bit PCM (<< 8) to PCM5102A
    cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT;
    cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
    cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
    cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
    // Direct-cable Ultra-Low-Latency uses short 3 x 96-frame (2ms) DMA ring; standard uses 6 x 240
    cfg.dma_buf_count = ultra_low_latency ? 3 : 6;
    cfg.dma_buf_len = ultra_low_latency ? ULL_PCM_FRAME_SAMPLES : PCM_FRAME_SAMPLES;
    // ESP32 (D0WD) supports hardware APLL for low-jitter PCM5102A PLL; ESP32-S3 does not.
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    cfg.use_apll = false;
#else
    cfg.use_apll = true;
#endif
    cfg.tx_desc_auto_clear = true;
    cfg.fixed_mclk = 0;

    if (i2s_driver_install(kI2sPort, &cfg, 0, nullptr) != ESP_OK) {
        if (cfg.use_apll) {
            cfg.use_apll = false;
            if (i2s_driver_install(kI2sPort, &cfg, 0, nullptr) != ESP_OK) {
                return false;
            }
        } else {
            return false;
        }
    }

    i2s_pin_config_t pins = {};
    pins.mck_io_num = I2S_PIN_NO_CHANGE; // PCM5102A uses internal PLL (SCK tied to GND)
    pins.bck_io_num = PIN_I2S_BCLK;
    pins.ws_io_num = PIN_I2S_WS;
    pins.data_out_num = PIN_I2S_DOUT;
    pins.data_in_num = I2S_PIN_NO_CHANGE;

    if (i2s_set_pin(kI2sPort, &pins) != ESP_OK) {
        i2s_driver_uninstall(kI2sPort);
        return false;
    }
    i2s_zero_dma_buffer(kI2sPort);
    ull_ = ultra_low_latency;
    initialized_ = true;
    delay(5);
    setHardwareMute(false);
    return true;
}

bool Pcm5102Output::reconfigureLatency(uint32_t sample_rate, bool ultra_low_latency) {
    if (initialized_ && ull_ == ultra_low_latency) return true;
    end();
    return begin(sample_rate, ultra_low_latency);
}

void Pcm5102Output::writeStereoSamples32(const int32_t* stereo_i2s32, size_t frames_per_ch) {
    if (!initialized_ || !stereo_i2s32 || frames_per_ch == 0) return;
    size_t written = 0;
    i2s_write(kI2sPort, stereo_i2s32, frames_per_ch * 2 * sizeof(int32_t), &written, pdMS_TO_TICKS(100));
}

void Pcm5102Output::writeSilence(size_t frames_per_ch) {
    if (!initialized_) return;
    size_t chunk = std::min<size_t>(frames_per_ch, DEFAULT_FRAME_SAMPLES);
    size_t written = 0;
    i2s_write(kI2sPort, g_silence_buf, chunk * 2 * sizeof(int32_t), &written, pdMS_TO_TICKS(100));
}

void Pcm5102Output::end() {
    setHardwareMute(true);
    if (!initialized_) return;
    delay(2);
    i2s_driver_uninstall(kI2sPort);
    initialized_ = false;
}

} // namespace virtualaux

#else

namespace virtualaux {
void Pcm5102Output::setHardwareMute(bool muted) { hw_muted_ = muted; }
bool Pcm5102Output::begin(uint32_t, bool ultra_low_latency) {
    ull_ = ultra_low_latency;
    initialized_ = true;
    hw_muted_ = false;
    return true;
}
bool Pcm5102Output::reconfigureLatency(uint32_t sr, bool ultra_low_latency) {
    if (initialized_ && ull_ == ultra_low_latency) return true;
    end();
    return begin(sr, ultra_low_latency);
}
void Pcm5102Output::writeStereoSamples32(const int32_t*, size_t) {}
void Pcm5102Output::writeSilence(size_t) {}
void Pcm5102Output::end() {
    hw_muted_ = true;
    initialized_ = false;
}
} // namespace virtualaux

#endif
