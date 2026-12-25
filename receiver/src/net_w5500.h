#pragma once

#include "config.h"
#include "control_http.h"
#include "jitter_opus_rx.h"

#include <cstdint>
#include <string>

namespace virtualaux {

enum class AutoIpAction {
    NONE = 0,
    APPLY_LINK_LOCAL = 1,
    REARM_DHCP = 2,
};

class AutoIpTracker {
public:
    AutoIpAction update(bool link_up, bool dhcp_enabled, bool autoip_enabled,
                        bool has_valid_ip, bool idle_allow_reprobe, int64_t now_ms);
    bool isAutoIpApplied() const { return autoip_applied_; }
    uint32_t currentReprobeIntervalMs() const { return reprobe_interval_ms_; }

private:
    bool autoip_applied_ = false;
    bool has_link_up_since_ = false;
    int64_t link_up_since_ms_ = 0;
    int64_t autoip_since_ms_ = 0;
    uint32_t reprobe_interval_ms_ = AUTOIP_DHCP_REPROBE_MS;
};

int64_t monotonicMs();

class ReceiverNetwork {
public:
    bool begin(const ReceiverConfig& cfg, ControlState& ctrl, JitterOpusRx& rx);
    void loop(const ReceiverConfig& cfg, ControlState& ctrl, JitterOpusRx& rx, int64_t now_ms);
    void pollRtpOnce(JitterOpusRx& rx, int64_t now_ms);
    void applyNetworkConfig(const ReceiverConfig& cfg);
    void refreshMdns(const ReceiverConfig& cfg, bool busy);

    std::string activeIp() const;
    bool isConnected() const;

private:
    bool startEthernet(const ReceiverConfig& cfg);
    void recoverEthernetIfStuck(const ReceiverConfig& cfg, int64_t now_ms);
    void handleAutoIpFallback(const ReceiverConfig& cfg, bool is_busy, int64_t now_ms);

    AutoIpTracker autoip_;
    bool eth_started_ = false;
    bool mdns_started_ = false;
    bool last_busy_ = false;
    int64_t eth_down_since_ms_ = 0;
    std::string last_ip_;
    int rtp_sock_fd_ = -1;
};

} // namespace virtualaux
