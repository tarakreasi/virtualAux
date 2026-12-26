#pragma once

#include "config.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace virtualaux {

struct DiscoveredReceiver {
    std::string name;
    std::string ip;
    uint16_t    ctrl_port = DEFAULT_CTRL_PORT;
    uint16_t    rtp_port  = DEFAULT_RTP_PORT;
    bool        busy      = false;
    bool        supports_pcm = false;
};

struct HandshakeResult {
    bool        ok            = false;
    int         http_status   = 0;
    std::string session_token;
    uint16_t    rtp_port      = DEFAULT_RTP_PORT;
    std::string error;
};

std::string buildSessionStartJson(const SenderConfig& cfg, bool force_takeover = false, uint32_t ssrc = 0);
HandshakeResult parseSessionStartResponseJson(int http_status, const std::string& json);

enum class AutoIpAction {
    NONE = 0,
    APPLY_LINK_LOCAL = 1,
    REARM_DHCP = 2,
};

enum class KeepaliveState {
    OK = 0,
    TRANSIENT_ERR = 1,
    EXPIRED_OR_REJECTED = 2,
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

class SenderNetwork {
public:
    bool begin(const SenderConfig& cfg);
    void loop(const SenderConfig& cfg, bool idle_allow_reprobe, int64_t now_ms);
    void applyNetworkConfig(const SenderConfig& cfg);
    bool isConnected() const;
    std::string activeIp() const;

    uint32_t resolveHostIpv4NetOrder(const std::string& host, std::string* out_ip_str = nullptr);
    bool discoverFirstReceiver(DiscoveredReceiver& out, bool require_pcm = false,
                               const std::string& paired_name = "",
                               uint16_t ctrl_port = DEFAULT_CTRL_PORT);
    HandshakeResult startSession(const std::string& host, uint16_t ctrl_port,
                                 const SenderConfig& cfg, bool force_takeover = false,
                                 uint32_t ssrc = 0);
    KeepaliveState sendKeepaliveState(const std::string& host, uint16_t ctrl_port, const std::string& token);
    bool sendKeepalive(const std::string& host, uint16_t ctrl_port, const std::string& token);
    bool stopSession(const std::string& host, uint16_t ctrl_port, const std::string& token);
    bool sendRtpPacket(const std::string& host, uint16_t rtp_port, const uint8_t* data, size_t len);
    bool sendRtpPacketToAddr(uint32_t ipv4_net_order, uint16_t rtp_port, const uint8_t* data, size_t len);

private:
    bool startEthernet(const SenderConfig& cfg);
    void recoverEthernetIfStuck(const SenderConfig& cfg, int64_t now_ms);

    AutoIpTracker autoip_;
    bool eth_started_ = false;
    int64_t eth_down_since_ms_ = 0;
    std::string last_ip_;
    std::string last_discovered_ip_;
    std::string mdns_hostname_ = "virtualaux-tx";
};

} // namespace virtualaux
