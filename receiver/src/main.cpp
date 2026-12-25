#ifdef ARDUINO

#include "audio_out_pcm5102.h"
#include "config.h"
#include "control_http.h"
#include "jitter_opus_rx.h"
#include "net_w5500.h"

#include <Arduino.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <atomic>

namespace {

virtualaux::ReceiverConfig  g_cfg;
virtualaux::ControlState    g_ctrl;
virtualaux::JitterOpusRx    g_rx;
virtualaux::Pcm5102Output   g_dac;
virtualaux::ReceiverNetwork g_net;
std::atomic<bool>           g_desired_ull{false};
std::atomic<uint32_t>       g_audio_stack_hwm{0};

const char* resetReasonToStr(esp_reset_reason_t r) {
    switch (r) {
        case ESP_RST_POWERON:  return "poweron";
        case ESP_RST_SW:       return "sw_reset";
        case ESP_RST_PANIC:    return "panic";
        case ESP_RST_INT_WDT:  return "int_wdt";
        case ESP_RST_TASK_WDT: return "task_wdt";
        case ESP_RST_WDT:      return "wdt";
        case ESP_RST_BROWNOUT: return "brownout";
        default:               return "other";
    }
}

void initHardwareWatchdog() {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    esp_task_wdt_config_t wdt_cfg = {};
    wdt_cfg.timeout_ms = 8000;
    wdt_cfg.idle_core_mask = 0;
    wdt_cfg.trigger_panic = true;
    esp_task_wdt_reconfigure(&wdt_cfg);
#else
    esp_task_wdt_init(8, true);
#endif
    esp_task_wdt_add(nullptr);
}

void rtpRxTask(void* /*arg*/) {
    esp_task_wdt_add(nullptr);
    for (;;) {
        g_net.pollRtpOnce(g_rx, virtualaux::monotonicMs());
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

void audioTask(void* /*arg*/) {
    esp_task_wdt_add(nullptr);
    static int32_t stereo_i2s32[virtualaux::DEFAULT_FRAME_SAMPLES * 2];
    bool logged_hwm = false;
    for (;;) {
        bool want_ull = g_desired_ull.load();
        if (want_ull != g_dac.isUltraLowLatency()) {
            g_dac.reconfigureLatency(virtualaux::DEFAULT_SAMPLE_RATE, want_ull);
        }
        int frames = g_rx.decodeNextFrame32(stereo_i2s32, virtualaux::DEFAULT_FRAME_SAMPLES);
        uint32_t hwm = static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t));
        g_audio_stack_hwm.store(hwm);
        if (frames > 0) {
            if (!logged_hwm) {
                logged_hwm = true;
                Serial.printf("[AUDIO] First frame decoded OK (stack_hwm=%u B free, min_heap=%u B)\n",
                              hwm, ESP.getMinFreeHeap());
            }
            g_dac.writeStereoSamples32(stereo_i2s32, static_cast<size_t>(frames));
        } else {
            g_dac.writeSilence(want_ull ? virtualaux::ULL_PCM_FRAME_SAMPLES : virtualaux::PCM_FRAME_SAMPLES);
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        esp_task_wdt_reset();
    }
}

void ledTaskCheck(int64_t now_ms) {
    static int64_t last_toggle = 0;
    static bool led_on = false;
    if (g_ctrl.isBusy()) {
        digitalWrite(virtualaux::PIN_LED_STATUS, HIGH);
    } else if (now_ms - last_toggle >= 700) {
        last_toggle = now_ms;
        led_on = !led_on;
        digitalWrite(virtualaux::PIN_LED_STATUS, led_on ? HIGH : LOW);
    }
}

void checkFactoryResetButton(int64_t now_ms) {
    static int64_t pressed_since = 0;
    if (digitalRead(virtualaux::PIN_BTN_PAIR) == LOW) {
        if (pressed_since == 0) pressed_since = now_ms;
        if (now_ms - pressed_since >= 5000) {
            // Engage hardware DAC soft-mute BEFORE reboot to prevent PA pop/thump
            g_dac.setHardwareMute(true);
            virtualaux::ConfigStore::resetFactory(g_cfg);
            delay(50);
            ESP.restart();
        }
    } else {
        pressed_since = 0;
    }
}

} // namespace

void setup() {
    // Engage PCM5102A hardware mute immediately at boot before Serial/I2S init
    g_dac.setHardwareMute(true);
    Serial.begin(115200);
    delay(200);
    Serial.printf("\n[Virtual AUX RX] Booting (I2S BCLK=%d WS=%d DOUT=%d, FreeHeap=%u)\n",
                  virtualaux::PIN_I2S_BCLK, virtualaux::PIN_I2S_WS, virtualaux::PIN_I2S_DOUT,
                  ESP.getFreeHeap());
    pinMode(virtualaux::PIN_LED_STATUS, OUTPUT);
    pinMode(virtualaux::PIN_BTN_PAIR, INPUT_PULLUP);
    initHardwareWatchdog();

    virtualaux::ConfigStore::load(g_cfg);
    g_rx.setTargetJitterMs(g_cfg.jitter_ms);
    g_rx.setVolume(g_cfg.volume, g_cfg.muted);

    g_ctrl.setConfig(g_cfg);
    g_ctrl.setCallbacks(
        [](int ch, uint32_t sr, virtualaux::AudioCodec codec, bool ull, const std::string& remote_ip, uint32_t expected_ssrc) {
            bool use_ull = (codec != virtualaux::AudioCodec::OPUS) && ull;
            g_desired_ull.store(use_ull);
            bool ok = g_rx.startSession(ch, sr, codec, use_ull, remote_ip, expected_ssrc);
            if (ok) g_net.refreshMdns(g_cfg, true);
            return ok;
        },
        []() {
            g_desired_ull.store(false);
            g_rx.stopSession();
            g_net.refreshMdns(g_cfg, false);
        },
        [](int vol, bool muted) { g_rx.setVolume(vol, muted); },
        []() { return g_rx.stats(); },
        [](const virtualaux::ReceiverConfig& updated) {
            bool net_changed = (updated.eth_dhcp != g_cfg.eth_dhcp ||
                                updated.eth_ip != g_cfg.eth_ip ||
                                updated.eth_gw != g_cfg.eth_gw ||
                                updated.eth_mask != g_cfg.eth_mask);
            g_cfg = updated;
            g_rx.setTargetJitterMs(updated.jitter_ms);
            if (net_changed) {
                g_net.applyNetworkConfig(updated);
            }
            g_net.refreshMdns(updated, g_ctrl.isBusy());
        },
        []() {
            virtualaux::SystemHealthSnapshot h;
            h.uptime_sec = static_cast<uint64_t>(virtualaux::monotonicMs() / 1000LL);
            h.free_heap = ESP.getFreeHeap();
            h.min_free_heap = ESP.getMinFreeHeap();
            h.stack_hwm = g_audio_stack_hwm.load();
            h.reset_reason = resetReasonToStr(esp_reset_reason());
            return h;
        });

    bool dac_ok = g_dac.begin(virtualaux::DEFAULT_SAMPLE_RATE, false);
    Serial.printf("[AUDIO] PCM5102A I2S init %s\n", dac_ok ? "OK" : "FAILED");
    g_net.begin(g_cfg, g_ctrl, g_rx);

    // Pin audio decoder + I2S output strictly to Core 1; RTP UDP RX gets dedicated high-prio task on Core 0
    // so slow HTTP clients in loop() can NEVER starve incoming audio packets.
    constexpr uint32_t kAudioStackBytes =
#if defined(CONFIG_IDF_TARGET_ESP32S3)
        32768;
#else
        24576;
#endif
    xTaskCreatePinnedToCore(rtpRxTask, "vaux_rx_rtp", 6144, nullptr, 4, nullptr, 0);
    xTaskCreatePinnedToCore(audioTask, "vaux_rx_audio", kAudioStackBytes, nullptr, 5, nullptr, 1);
}

void loop() {
    int64_t now_ms = virtualaux::monotonicMs();
    g_net.loop(g_ctrl.config(), g_ctrl, g_rx, now_ms);
    ledTaskCheck(now_ms);
    checkFactoryResetButton(now_ms);
    esp_task_wdt_reset();
    delay(2);
}

#endif
