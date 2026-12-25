#include "audio_in_pcm1808.h"
#include "opus_rtp_tx.h"

#ifdef ARDUINO
#include <driver/i2s.h>

namespace virtualaux {

namespace {
constexpr i2s_port_t kI2sPort = I2S_NUM_0;
int32_t g_i2s_raw_buf[DEFAULT_FRAME_SAMPLES * 2] = {0};
} // namespace

bool Pcm1808Input::begin(uint32_t sample_rate, bool ultra_low_latency) {
    if (initialized_) return true;

    i2s_config_t cfg = {};
    cfg.mode = static_cast<i2s_mode_t>(I2S_MODE_MASTER | I2S_MODE_RX);
    cfg.sample_rate = sample_rate;
    cfg.bits_per_sample = I2S_BITS_PER_SAMPLE_32BIT; // PCM1808 sends 24-bit MSB-aligned in 32-bit slot
    cfg.channel_format = I2S_CHANNEL_FMT_RIGHT_LEFT;
    cfg.communication_format = I2S_COMM_FORMAT_STAND_I2S;
    cfg.intr_alloc_flags = ESP_INTR_FLAG_LEVEL1;
    cfg.dma_buf_count = ultra_low_latency ? 3 : 6;
    cfg.dma_buf_len = ultra_low_latency ? ULL_PCM_FRAME_SAMPLES : PCM_FRAME_SAMPLES;
#if defined(CONFIG_IDF_TARGET_ESP32S3)
    // ESP32-S3 has NO hardware APLL (SOC_I2S_SUPPORTS_APLL=0); uses PLL_D2_CLK + fixed_mclk 12.288 MHz
    cfg.use_apll = false;
#else
    // Classic ESP32 uses hardware APLL for low-jitter 12.288 MHz MCLK required by PCM1808
    cfg.use_apll = true;
#endif
    cfg.fixed_mclk = sample_rate * 256; // 12.288 MHz MCLK required by PCM1808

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
    pins.mck_io_num = PIN_I2S_MCLK; // GPIO7 -> PCM1808 SCKI
    pins.bck_io_num = PIN_I2S_BCLK; // GPIO4 -> PCM1808 BCK
    pins.ws_io_num  = PIN_I2S_WS;   // GPIO5 -> PCM1808 LRCK
    pins.data_out_num = I2S_PIN_NO_CHANGE;
    pins.data_in_num  = PIN_I2S_DIN; // GPIO6 <- PCM1808 DOUT

    if (i2s_set_pin(kI2sPort, &pins) != ESP_OK) {
        i2s_driver_uninstall(kI2sPort);
        return false;
    }
    ull_ = ultra_low_latency;
    initialized_ = true;
    return true;
}

bool Pcm1808Input::reconfigureLatency(uint32_t sample_rate, bool ultra_low_latency) {
    if (initialized_ && ull_ == ultra_low_latency) return true;
    end();
    return begin(sample_rate, ultra_low_latency);
}

bool Pcm1808Input::readRawI2sWords(int32_t* out_stereo_words, size_t frames_per_ch) {
    if (!initialized_ || !out_stereo_words || frames_per_ch == 0) return false;
    size_t want_bytes = frames_per_ch * 2 * sizeof(int32_t);
    size_t bytes_read = 0;
    esp_err_t res = i2s_read(kI2sPort, out_stereo_words, want_bytes, &bytes_read, pdMS_TO_TICKS(100));
    return res == ESP_OK && bytes_read == want_bytes;
}

double Pcm1808Input::readFrame(int out_channels, int input_gain_db, int16_t* out_pcm, size_t max_samples) {
    if (!out_pcm) return -90.0;
    size_t req_samples = static_cast<size_t>(DEFAULT_FRAME_SAMPLES) * (out_channels == 1 ? 1 : 2);
    if (max_samples < req_samples) return -90.0;
    if (!readRawI2sWords(g_i2s_raw_buf, DEFAULT_FRAME_SAMPLES)) return -90.0;
    return processPcm1808I2s32(g_i2s_raw_buf, DEFAULT_FRAME_SAMPLES, out_channels, input_gain_db, out_pcm);
}

void Pcm1808Input::end() {
    if (!initialized_) return;
    i2s_driver_uninstall(kI2sPort);
    initialized_ = false;
}

} // namespace virtualaux

#else

namespace virtualaux {
bool Pcm1808Input::begin(uint32_t, bool ultra_low_latency) {
    ull_ = ultra_low_latency;
    initialized_ = true;
    return true;
}
bool Pcm1808Input::reconfigureLatency(uint32_t sr, bool ultra_low_latency) {
    if (initialized_ && ull_ == ultra_low_latency) return true;
    end();
    return begin(sr, ultra_low_latency);
}
bool Pcm1808Input::readRawI2sWords(int32_t*, size_t) { return false; }
double Pcm1808Input::readFrame(int, int, int16_t*, size_t) { return -90.0; }
void Pcm1808Input::end() { initialized_ = false; }
} // namespace virtualaux

#endif
