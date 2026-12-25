#pragma once

#include "config.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

namespace virtualaux {

struct SenderStatus {
    bool        streaming      = false;
    std::string target_ip;
    std::string target_name;
    double      input_level_db = -90.0;
    uint64_t    tx_packets     = 0;
    std::string last_error;
    uint64_t    uptime_sec     = 0;
    uint32_t    free_heap      = 0;
    uint32_t    min_free_heap  = 0;
    uint32_t    stack_hwm      = 0;
    std::string reset_reason   = "host";
};

struct WebReply {
    int         status_code  = 200;
    std::string content_type = "application/json";
    std::string body;
};

class SenderWebSetup {
public:
    using ConfigChangedCb = std::function<void(const SenderConfig&)>;
    using StreamToggleCb  = std::function<void(bool start)>;

    explicit SenderWebSetup(SenderConfig cfg = SenderConfig{});

    void setConfig(const SenderConfig& cfg);
    void setCallbacks(ConfigChangedCb on_cfg, StreamToggleCb on_toggle);
    void updateStatus(const SenderStatus& st);

    SenderConfig config() const;
    SenderStatus status() const;

    WebReply handleRequest(const std::string& method,
                           const std::string& path,
                           const std::string& body);

private:
    mutable std::mutex mu_;
    SenderConfig cfg_;
    SenderStatus status_;
    ConfigChangedCb on_cfg_;
    StreamToggleCb  on_toggle_;
};

} // namespace virtualaux
