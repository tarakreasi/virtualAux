#ifdef ARDUINO

#include "audio_in_pcm1808.h"
#include "config.h"
#include "net_w5500.h"
#include "opus_rtp_tx.h"
#include "web_setup.h"

#include <Arduino.h>
#include <WebServer.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <algorithm>
#include <atomic>
#include <mutex>

namespace {

WebServer                    g_portal(virtualaux::VAUX_SENDER_WEB_PORT);
virtualaux::SenderConfig     g_cfg;
virtualaux::SenderWebSetup   g_setup;
virtualaux::SenderNetwork    g_net;
virtualaux::Pcm1808Input     g_adc;
virtualaux::OpusRtpTx        g_tx;

std::mutex                   g_session_mu;
std::atomic<bool>            g_tx_enabled{false};
std::atomic<bool>            g_want_stream{true};
std::string                  g_target_ip;
uint16_t                     g_target_ctrl_port = virtualaux::DEFAULT_CTRL_PORT;
std::string                  g_session_token;
std::atomic<int>             g_input_db_x100{-9000};

// Lock-free hot-path audio parameters read by Core 1 encoderTask (zero std::string / heap alloc per frame!)
std::atomic<uint8_t>         g_hot_codec{static_cast<uint8_t>(virtualaux::AudioCodec::OPUS)};
std::atomic<int>             g_hot_ch{2};
std::atomic<bool>            g_hot_ull{false};
std::atomic<int>             g_hot_gain_db{0};
std::atomic<uint32_t>        g_hot_target_ip_net{0};
std::atomic<uint16_t>        g_hot_target_rtp_port{virtualaux::DEFAULT_RTP_PORT};
std::atomic<uint32_t>        g_encoder_stack_hwm{0};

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

void syncHotAudioConfig(const virtualaux::SenderConfig& cfg) {
    g_hot_codec.store(static_cast<uint8_t>(cfg.codec));
    g_hot_ch.store(static_cast<int>(cfg.channel_mode));
    g_hot_ull.store((cfg.codec != virtualaux::AudioCodec::OPUS) && cfg.ultra_low_latency);
    g_hot_gain_db.store(cfg.input_gain_db);
}

void forwardWeb(const char* method, const char* path) {
    std::string body = g_portal.hasArg("plain") ? g_portal.arg("plain").c_str() : "";
    auto reply = g_setup.handleRequest(method, path, body);
    g_portal.send(reply.status_code, reply.content_type.c_str(), reply.body.c_str());
}

void encoderTask(void* /*arg*/) {
    esp_task_wdt_add(nullptr);
    static int32_t raw_i2s[virtualaux::DEFAULT_FRAME_SAMPLES * 2];
    static int16_t pcm16[virtualaux::DEFAULT_FRAME_SAMPLES * 2];
    static uint8_t rtp_buf[1536];

    for (;;) {
        auto codec = static_cast<virtualaux::AudioCodec>(g_hot_codec.load());
        int ch = g_hot_ch.load();
        bool use_ull = g_hot_ull.load();
        int gain_db = g_hot_gain_db.load();

        if (use_ull != g_adc.isUltraLowLatency()) {
            g_adc.reconfigureLatency(virtualaux::DEFAULT_SAMPLE_RATE, use_ull);
        }
        size_t frames = (codec == virtualaux::AudioCodec::OPUS)
                            ? virtualaux::DEFAULT_FRAME_SAMPLES
                            : (use_ull ? virtualaux::ULL_PCM_FRAME_SAMPLES : virtualaux::PCM_FRAME_SAMPLES);

        if (!g_adc.readRawI2sWords(raw_i2s, frames)) {
            g_encoder_stack_hwm.store(static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
            esp_task_wdt_reset();
            vTaskDelay(pdMS_TO_TICKS(2));
            continue;
        }

        double db = (codec == virtualaux::AudioCodec::OPUS)
                        ? virtualaux::processPcm1808I2s32(raw_i2s, frames, ch, gain_db, pcm16)
                        : virtualaux::measurePcm1808I2s32Db(raw_i2s, frames, gain_db);
        g_input_db_x100.store(static_cast<int>(db * 100.0));

        if (g_tx_enabled.load()) {
            uint32_t dst_ip = g_hot_target_ip_net.load();
            uint16_t dst_port = g_hot_target_rtp_port.load();
            if (dst_ip != 0) {
                size_t rtp_len = (codec == virtualaux::AudioCodec::OPUS)
                                     ? g_tx.encodeFrameToRtpInto(pcm16, frames, rtp_buf, sizeof(rtp_buf))
                                     : g_tx.encodeRawI2s32ToPcmRtpInto(raw_i2s, frames, gain_db, rtp_buf, sizeof(rtp_buf));
                if (rtp_len > 0) {
                    g_net.sendRtpPacketToAddr(dst_ip, dst_port, rtp_buf, rtp_len);
                }
            }
        }
        g_encoder_stack_hwm.store(static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr) * sizeof(StackType_t)));
        esp_task_wdt_reset();
    }
}

void stopActiveSession(bool notify_remote = true) {
    std::string ip, tok;
    uint16_t cport = virtualaux::DEFAULT_CTRL_PORT;
    bool was_enabled = g_tx_enabled.exchange(false);
    g_hot_target_ip_net.store(0);
    {
        std::lock_guard<std::mutex> lk(g_session_mu);
        ip = g_target_ip;
        cport = g_target_ctrl_port;
        tok = g_session_token;
        g_session_token.clear();
    }
    if (notify_remote && was_enabled && !tok.empty() && !ip.empty()) {
        g_net.stopSession(ip, cport, tok);
    }
}

void ensureSessionLoop(int64_t now_ms) {
    static int64_t last_keepalive = 0;
    static int64_t last_connect_try = 0;
    static int64_t connect_backoff_ms = 1500;
    static uint8_t ka_fails = 0;
    auto cfg = g_setup.config();

    if (!g_want_stream.load()) {
        if (g_tx_enabled.load()) stopActiveSession(true);
        connect_backoff_ms = 1500;
        return;
    }

    if (!g_net.isConnected()) {
        // Immediately halt Core 1 TX on cable unplug so reconnection starts cleanly as soon as LAN returns
        if (g_tx_enabled.load()) {
            stopActiveSession(false);
        }
        connect_backoff_ms = 1500;
        return;
    }

    if (!g_tx_enabled.load()) {
        if (now_ms - last_connect_try < connect_backoff_ms) return;
        last_connect_try = now_ms;

        std::string host = cfg.target_host;
        uint16_t ctrl_port = cfg.target_ctrl_port;
        std::string tname = cfg.target_host;
        if (host.empty() && cfg.auto_discover) {
            virtualaux::DiscoveredReceiver rx;
            bool need_pcm = (cfg.codec != virtualaux::AudioCodec::OPUS);
            if (g_net.discoverFirstReceiver(rx, need_pcm, cfg.paired_receiver_name, ctrl_port)) {
                host = rx.ip;
                ctrl_port = rx.ctrl_port;
                tname = rx.name;
            }
        }
        if (host.empty()) return;

        // Resolve hostname (if user entered FQDN / .local / DNS name) to literal IPv4 for both HTTP & UDP RTP
        esp_task_wdt_reset();
        std::string resolved_ip;
        uint32_t ip_net = g_net.resolveHostIpv4NetOrder(host, &resolved_ip);
        esp_task_wdt_reset();
        if (ip_net == 0 || resolved_ip.empty()) {
            connect_backoff_ms = std::min<int64_t>(connect_backoff_ms * 2, 10000);
            return;
        }

        uint32_t ssrc = virtualaux::generateRandomSsrc();
        auto hs = g_net.startSession(resolved_ip, ctrl_port, cfg, cfg.force_takeover, ssrc);
        virtualaux::SenderStatus st = g_setup.status();
        st.target_ip = resolved_ip;
        st.target_name = tname.empty() ? resolved_ip : tname;
        if (hs.ok) {
            ka_fails = 0;
            g_tx.resetSessionState(static_cast<int>(cfg.channel_mode), cfg.bitrate_kbps, cfg.opus_complexity, cfg.codec, ssrc);
            syncHotAudioConfig(cfg);
            {
                std::lock_guard<std::mutex> lk(g_session_mu);
                g_target_ip = resolved_ip;
                g_target_ctrl_port = ctrl_port;
                g_session_token = hs.session_token;
            }
            g_hot_target_rtp_port.store(hs.rtp_port);
            g_hot_target_ip_net.store(ip_net);
            g_tx_enabled.store(true);
            last_keepalive = now_ms;
            connect_backoff_ms = 1500;
            st.streaming = true;
            st.last_error.clear();
        } else {
            st.streaming = false;
            st.last_error = hs.error;
            // Back off on 409 Conflict or connect error so we never hammer an active Receiver's HTTP server
            connect_backoff_ms = std::min<int64_t>(connect_backoff_ms * 2, 10000);
        }
        g_setup.updateStatus(st);
        return;
    }

    if (now_ms - last_keepalive >= 2000) {
        last_keepalive = now_ms;
        std::string ip, tok;
        uint16_t cport = virtualaux::DEFAULT_CTRL_PORT;
        {
            std::lock_guard<std::mutex> lk(g_session_mu);
            ip = g_target_ip;
            cport = g_target_ctrl_port;
            tok = g_session_token;
        }
        auto ks = g_net.sendKeepaliveState(ip, cport, tok);
        if (ks == virtualaux::KeepaliveState::OK) {
            ka_fails = 0;
        } else if (ks == virtualaux::KeepaliveState::EXPIRED_OR_REJECTED || ++ka_fails >= 2) {
            ka_fails = 0;
            stopActiveSession(false);
            connect_backoff_ms = 1500;
        }
    }
}

void checkPairOrResetButton(int64_t now_ms) {
    static bool was_low = false;
    static int64_t down_since = 0;
    bool low = (digitalRead(virtualaux::PIN_BTN_STREAM) == LOW);
    if (low) {
        if (!was_low) {
            was_low = true;
            down_since = now_ms;
        } else if (now_ms - down_since >= 5000) {
            virtualaux::SenderConfigStore::resetFactory(g_cfg);
            delay(100);
            ESP.restart();
        }
    } else if (was_low) {
        int64_t held = now_ms - down_since;
        was_low = false;
        if (held >= 50 && held < 1500) {
            // Short press forces fresh auto-pair discovery on LAN
            stopActiveSession(true);
        }
    }
}

} // namespace

void setup() {
    Serial.begin(115200);
    pinMode(virtualaux::PIN_LED_STATUS, OUTPUT);
    pinMode(virtualaux::PIN_BTN_STREAM, INPUT_PULLUP);
    initHardwareWatchdog();

    virtualaux::SenderConfigStore::load(g_cfg);
    g_want_stream.store(g_cfg.auto_stream);
    syncHotAudioConfig(g_cfg);
    g_setup.setConfig(g_cfg);
    g_setup.setCallbacks(
        [](const virtualaux::SenderConfig& updated) {
            bool net_changed = (updated.eth_dhcp != g_cfg.eth_dhcp ||
                                updated.eth_ip != g_cfg.eth_ip ||
                                updated.eth_gw != g_cfg.eth_gw ||
                                updated.eth_mask != g_cfg.eth_mask);
            g_cfg = updated;
            syncHotAudioConfig(updated);
            stopActiveSession(true);
            if (net_changed) {
                g_net.applyNetworkConfig(updated);
            }
            g_tx.init(static_cast<int>(updated.channel_mode), updated.bitrate_kbps,
                      updated.opus_complexity, updated.codec, virtualaux::generateRandomSsrc());
        },
        [](bool start) {
            g_want_stream.store(start);
            if (!start) stopActiveSession(true);
        });

    g_adc.begin(virtualaux::DEFAULT_SAMPLE_RATE);
    g_tx.init(static_cast<int>(g_cfg.channel_mode), g_cfg.bitrate_kbps,
              g_cfg.opus_complexity, g_cfg.codec, virtualaux::generateRandomSsrc());
    g_net.begin(g_cfg);

    g_portal.on("/", HTTP_GET, []() { forwardWeb("GET", "/"); });
    g_portal.on("/", HTTP_HEAD, []() { g_portal.send(200, "text/html; charset=utf-8", ""); });
    g_portal.on("/api/status", HTTP_GET, []() { forwardWeb("GET", "/api/status"); });
    g_portal.on("/api/config", HTTP_GET, []() { forwardWeb("GET", "/api/config"); });
    g_portal.on("/api/config", HTTP_POST, []() { forwardWeb("POST", "/api/config"); });
    g_portal.on("/api/start", HTTP_POST, []() { forwardWeb("POST", "/api/start"); });
    g_portal.on("/api/stop", HTTP_POST, []() { forwardWeb("POST", "/api/stop"); });
    g_portal.enableDelay(false);
    g_portal.begin();

    // Pin PCM1808 I2S RX + zero-alloc encoder to Core 1; W5500 Ethernet LAN stays on Core 0
    constexpr uint32_t kEncoderStackBytes =
#if defined(CONFIG_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        32768;
#else
        28672;
#endif
    xTaskCreatePinnedToCore(encoderTask, "vaux_tx_audio", kEncoderStackBytes, nullptr, 5, nullptr, 1);
}

void loop() {
    int64_t now_ms = virtualaux::monotonicMs();
    g_net.loop(g_setup.config(), !g_tx_enabled.load(), now_ms);
    g_portal.handleClient();
    ensureSessionLoop(now_ms);
    checkPairOrResetButton(now_ms);

    static int64_t last_ui = 0;
    if (now_ms - last_ui >= 250) {
        last_ui = now_ms;
        auto st = g_setup.status();
        st.streaming = g_tx_enabled.load();
        st.input_level_db = static_cast<double>(g_input_db_x100.load()) / 100.0;
        st.tx_packets = g_tx.txPackets();
        st.uptime_sec = static_cast<uint64_t>(now_ms / 1000LL);
        st.free_heap = ESP.getFreeHeap();
        st.min_free_heap = ESP.getMinFreeHeap();
        st.stack_hwm = g_encoder_stack_hwm.load();
        st.reset_reason = resetReasonToStr(esp_reset_reason());
        g_setup.updateStatus(st);
        digitalWrite(virtualaux::PIN_LED_STATUS, st.streaming ? HIGH : LOW);
    }
    esp_task_wdt_reset();
    delay(2);
}

#endif
