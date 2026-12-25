#pragma once

#include "config.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace virtualaux {

struct ReceiverStatsSnapshot {
    double   level_db   = -90.0;
    double   jitter_ms  = 0.0;
    uint64_t underruns  = 0;
    uint64_t rx_packets = 0;
    int64_t  last_rtp_ms = 0;
};

struct SystemHealthSnapshot {
    uint64_t    uptime_sec    = 0;
    uint32_t    free_heap     = 0;
    uint32_t    min_free_heap = 0;
    uint32_t    stack_hwm     = 0;
    std::string reset_reason  = "host";
};

struct HttpResponse {
    int         status_code = 200;
    std::string content_type = "application/json";
    std::string body;
};

class ControlState {
public:
    using StartCallback  = std::function<bool(int channels, uint32_t sample_rate, AudioCodec codec, bool ultra_low_latency, const std::string& remote_ip, uint32_t expected_ssrc)>;
    using StopCallback   = std::function<void()>;
    using VolumeCallback = std::function<void(int volume, bool muted)>;
    using StatsCallback  = std::function<ReceiverStatsSnapshot()>;
    using ConfigCallback = std::function<void(const ReceiverConfig&)>;
    using HealthCallback = std::function<SystemHealthSnapshot()>;

    explicit ControlState(ReceiverConfig cfg = ReceiverConfig{});

    void setConfig(const ReceiverConfig& cfg);
    void setCallbacks(StartCallback on_start,
                      StopCallback on_stop,
                      VolumeCallback on_volume,
                      StatsCallback on_stats,
                      ConfigCallback on_config = nullptr,
                      HealthCallback on_health = nullptr);

    HttpResponse handleHttpRequest(const std::string& method,
                                   const std::string& path,
                                   const std::string& body,
                                   const std::string& remote_ip,
                                   int64_t now_ms);

    // Returns true if session expired (watchdog or keepalive timeout)
    bool tickWatchdogs(int64_t now_ms);

    bool isBusy() const;
    std::string statusJson(int64_t now_ms) const;
    ReceiverConfig config() const;
    int activeChannels() const;
    int volume() const;
    bool muted() const;

private:
    std::string generateToken(int64_t now_ms);

    mutable std::mutex mu_;
    ReceiverConfig cfg_;
    std::string state_ = "IDLE";
    std::string token_;
    std::string active_sender_ip_;
    std::string sender_name_;
    AudioCodec active_codec_ = AudioCodec::OPUS;
    bool active_ull_ = false;
    int active_channels_ = 2;
    int64_t last_keepalive_ms_ = 0;
    int64_t session_started_ms_ = 0;
    uint64_t token_seq_ = 1;

    StartCallback  on_start_;
    StopCallback   on_stop_;
    VolumeCallback on_volume_;
    StatsCallback  on_stats_;
    ConfigCallback on_config_;
    HealthCallback on_health_;
};

} // namespace virtualaux
