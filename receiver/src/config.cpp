#include "config.h"

#include <algorithm>
#include <cctype>
#include <sstream>

#ifdef ARDUINO
#include <Preferences.h>
#endif

namespace virtualaux {

namespace {

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c >= 0x20) {
            out.push_back(c);
        }
    }
    return out;
}

bool extractJsonString(const std::string& json, const std::string& key, std::string& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] != '"') return false;
    std::string val;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) {
            val.push_back(json[++i]);
        } else if (json[i] == '"') {
            out = val;
            return true;
        } else {
            val.push_back(json[i]);
        }
    }
    return false;
}

bool extractJsonInt(const std::string& json, const std::string& key, int& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size()) return false;
    char* endptr = nullptr;
    long v = std::strtol(json.c_str() + pos, &endptr, 10);
    if (endptr == json.c_str() + pos) return false;
    out = static_cast<int>(v);
    return true;
}

bool extractJsonBool(const std::string& json, const std::string& key, bool& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (json.compare(pos, 4, "true") == 0) {
        out = true;
        return true;
    }
    if (json.compare(pos, 5, "false") == 0) {
        out = false;
        return true;
    }
    return false;
}

} // namespace

bool findTopLevelJsonValuePos(const std::string& json, const std::string& key, size_t& val_pos) {
    int depth = 0;
    size_t n = json.size();
    size_t i = 0;
    while (i < n) {
        char c = json[i];
        if (c == '{' || c == '[') {
            ++depth;
            ++i;
            continue;
        }
        if (c == '}' || c == ']') {
            --depth;
            ++i;
            continue;
        }
        if (c == '"') {
            size_t start = i + 1;
            std::string tok;
            ++i;
            while (i < n) {
                if (json[i] == '\\' && i + 1 < n) {
                    tok.push_back(json[i + 1]);
                    i += 2;
                } else if (json[i] == '"') {
                    ++i;
                    break;
                } else {
                    tok.push_back(json[i++]);
                }
            }
            (void)start;
            size_t j = i;
            while (j < n && std::isspace(static_cast<unsigned char>(json[j]))) ++j;
            if (depth == 1 && j < n && json[j] == ':') {
                ++j;
                while (j < n && std::isspace(static_cast<unsigned char>(json[j]))) ++j;
                if (tok == key && j < n) {
                    val_pos = j;
                    return true;
                }
            }
            continue;
        }
        ++i;
    }
    return false;
}

bool isValidIpv4Str(const std::string& ip) {
    int octets = 0;
    size_t i = 0;
    while (i < ip.size()) {
        if (octets >= 4 || !std::isdigit(static_cast<unsigned char>(ip[i]))) return false;
        int val = 0;
        int digits = 0;
        while (i < ip.size() && std::isdigit(static_cast<unsigned char>(ip[i]))) {
            val = val * 10 + (ip[i++] - '0');
            if (++digits > 3 || val > 255) return false;
        }
        ++octets;
        if (i < ip.size()) {
            if (ip[i] != '.' || octets == 4) return false;
            ++i;
            if (i == ip.size()) return false;
        }
    }
    return octets == 4;
}

const char* audioCodecToStr(AudioCodec c) {
    switch (c) {
        case AudioCodec::PCM16: return "pcm16";
        case AudioCodec::PCM24: return "pcm24";
        case AudioCodec::OPUS:
        default: return "opus";
    }
}

AudioCodec parseAudioCodecStr(const std::string& s, AudioCodec fallback) {
    if (s == "opus") return AudioCodec::OPUS;
    if (s == "pcm16") return AudioCodec::PCM16;
    if (s == "pcm24") return AudioCodec::PCM24;
    return fallback;
}

void deriveLinkLocalIpv4(uint64_t mac_seed, uint8_t out_octets[4], uint8_t role_tag) {
    // Disjoint RFC 3927 ranges by role (Receiver 169.254.10..119.x, Sender 169.254.130..239.x)
    // combined with 48-bit MAC hash so Sender<->Receiver conflict is impossible.
    uint32_t h = static_cast<uint32_t>(mac_seed ^ (mac_seed >> 24) ^ 0x56415558ULL ^ (static_cast<uint32_t>(role_tag) << 16));
    uint8_t oct3 = 0;
    if (role_tag == ROLE_TAG_RECEIVER) {
        oct3 = static_cast<uint8_t>((h >> 8) % 110U) + 10U;  // 10..119
    } else if (role_tag == ROLE_TAG_SENDER) {
        oct3 = static_cast<uint8_t>((h >> 8) % 110U) + 130U; // 130..239
    } else {
        oct3 = static_cast<uint8_t>((h >> 8) % 254U) + 1U;
    }
    uint8_t oct4 = static_cast<uint8_t>((h & 0xFFU) % 252U) + 2U; // 2..253
    out_octets[0] = 169;
    out_octets[1] = 254;
    out_octets[2] = oct3;
    out_octets[3] = oct4;
}

std::string ReceiverConfig::toJson(const ReceiverConfig& cfg) {
    std::ostringstream os;
    os << "{"
       << "\"device_name\":\"" << jsonEscape(cfg.device_name) << "\","
       << "\"channel_mode\":\"" << (cfg.channel_mode == ChannelMode::MONO ? "mono" : "stereo") << "\","
       << "\"channels\":" << static_cast<int>(cfg.channel_mode) << ","
       << "\"volume\":" << cfg.volume << ","
       << "\"muted\":" << (cfg.muted ? "true" : "false") << ","
       << "\"jitter_ms\":" << cfg.jitter_ms << ","
       << "\"ctrl_port\":" << cfg.ctrl_port << ","
       << "\"rtp_port\":" << cfg.rtp_port << ","
       << "\"network_mode\":\"eth_only\","
       << "\"eth_dhcp\":" << (cfg.eth_dhcp ? "true" : "false") << ","
       << "\"eth_autoip\":" << (cfg.eth_autoip ? "true" : "false") << ","
       << "\"eth_ip\":\"" << jsonEscape(cfg.eth_ip) << "\","
       << "\"eth_gw\":\"" << jsonEscape(cfg.eth_gw) << "\","
       << "\"eth_mask\":\"" << jsonEscape(cfg.eth_mask) << "\","
       << "\"eth_dns\":\"" << jsonEscape(cfg.eth_dns) << "\","
       << "\"pin_protected\":" << (!cfg.admin_pin.empty() ? "true" : "false")
       << "}";
    return os.str();
}

ReceiverConfig ReceiverConfig::fromJsonPatch(const std::string& json, const ReceiverConfig& base) {
    ReceiverConfig cfg = base;
    std::string s;
    int v = 0;
    bool b = false;

    if (extractJsonString(json, "device_name", s) && !s.empty()) {
        cfg.device_name = s.substr(0, 48);
    }
    if (extractJsonString(json, "channel_mode", s)) {
        cfg.channel_mode = (s == "mono") ? ChannelMode::MONO : ChannelMode::STEREO;
    }
    if (extractJsonInt(json, "channels", v)) {
        cfg.channel_mode = (v == 1) ? ChannelMode::MONO : ChannelMode::STEREO;
    }
    if (extractJsonInt(json, "volume", v)) {
        cfg.volume = std::clamp(v, 0, 100);
    }
    if (extractJsonBool(json, "muted", b)) {
        cfg.muted = b;
    }
    if (extractJsonInt(json, "jitter_ms", v)) {
        cfg.jitter_ms = std::clamp(v, 20, 200);
    }
    cfg.network_mode = NetworkMode::ETH_ONLY;
    if (extractJsonBool(json, "eth_dhcp", b)) cfg.eth_dhcp = b;
    if (extractJsonBool(json, "eth_autoip", b)) cfg.eth_autoip = b;
    if (extractJsonString(json, "eth_ip", s) && isValidIpv4Str(s)) cfg.eth_ip = s;
    if (extractJsonString(json, "eth_gw", s) && isValidIpv4Str(s)) cfg.eth_gw = s;
    if (extractJsonString(json, "eth_mask", s) && isValidIpv4Str(s)) cfg.eth_mask = s;
    if (extractJsonString(json, "eth_dns", s) && (s.empty() || isValidIpv4Str(s))) cfg.eth_dns = s;
    if (extractJsonString(json, "new_admin_pin", s)) {
        cfg.admin_pin = s.substr(0, 32);
    } else if (cfg.admin_pin.empty() && extractJsonString(json, "admin_pin", s)) {
        // Initial PIN setup allowed directly when currently unprotected
        cfg.admin_pin = s.substr(0, 32);
    }
    return cfg;
}

#ifdef ARDUINO

bool ConfigStore::load(ReceiverConfig& out) {
    Preferences prefs;
    if (!prefs.begin("vaux_rx", true)) {
        save(out);
        return false;
    }
    out.device_name  = prefs.getString("name", out.device_name.c_str()).c_str();
    out.channel_mode = prefs.getUChar("ch", 2) == 1 ? ChannelMode::MONO : ChannelMode::STEREO;
    out.volume       = std::clamp(static_cast<int>(prefs.getInt("vol", 80)), 0, 100);
    out.muted        = prefs.getBool("muted", false);
    out.jitter_ms    = std::clamp(static_cast<int>(prefs.getInt("jitter", DEFAULT_JITTER_MS)), 20, 200);
    out.network_mode = NetworkMode::ETH_ONLY;
    out.eth_dhcp     = prefs.getBool("eth_dhcp", true);
    out.eth_autoip   = prefs.getBool("eth_auto", true);
    out.eth_ip       = prefs.getString("eth_ip", out.eth_ip.c_str()).c_str();
    out.eth_gw       = prefs.getString("eth_gw", out.eth_gw.c_str()).c_str();
    out.eth_mask     = prefs.getString("eth_mask", out.eth_mask.c_str()).c_str();
    out.eth_dns      = prefs.getString("eth_dns", out.eth_dns.c_str()).c_str();
    out.admin_pin    = prefs.getString("adm_pin", "").c_str();
    prefs.end();
    return true;
}

bool ConfigStore::save(const ReceiverConfig& cfg) {
    Preferences prefs;
    if (!prefs.begin("vaux_rx", false)) return false;
    prefs.putString("name", cfg.device_name.c_str());
    prefs.putUChar("ch", static_cast<uint8_t>(cfg.channel_mode));
    prefs.putInt("vol", cfg.volume);
    prefs.putBool("muted", cfg.muted);
    prefs.putInt("jitter", cfg.jitter_ms);
    prefs.putBool("eth_dhcp", cfg.eth_dhcp);
    prefs.putBool("eth_auto", cfg.eth_autoip);
    prefs.putString("eth_ip", cfg.eth_ip.c_str());
    prefs.putString("eth_gw", cfg.eth_gw.c_str());
    prefs.putString("eth_mask", cfg.eth_mask.c_str());
    prefs.putString("eth_dns", cfg.eth_dns.c_str());
    prefs.putString("adm_pin", cfg.admin_pin.c_str());
    prefs.end();
    return true;
}

void ConfigStore::resetFactory(ReceiverConfig& out) {
    Preferences prefs;
    if (prefs.begin("vaux_rx", false)) {
        prefs.clear();
        prefs.end();
    }
    out = ReceiverConfig{};
}

#else

bool ConfigStore::load(ReceiverConfig&) { return true; }
bool ConfigStore::save(const ReceiverConfig&) { return true; }
void ConfigStore::resetFactory(ReceiverConfig& out) { out = ReceiverConfig{}; }

#endif

} // namespace virtualaux
