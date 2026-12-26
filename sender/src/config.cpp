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
    return escapeJsonString(s);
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

std::string escapeJsonString(const std::string& s) {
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

bool findTopLevelJsonValuePos(const std::string& json, const std::string& key, size_t& val_pos) {
    int depth = 0;
    size_t n = json.size();
    size_t i = 0;
    while (i < n) {
        char c = json[i];
        if (c == '{' || c == '[') { ++depth; ++i; continue; }
        if (c == '}' || c == ']') { --depth; ++i; continue; }
        if (c == '"') {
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

std::string SenderConfig::toJson(const SenderConfig& cfg) {
    std::ostringstream os;
    os << "{"
       << "\"device_name\":\"" << jsonEscape(cfg.device_name) << "\","
       << "\"target_host\":\"" << jsonEscape(cfg.target_host) << "\","
       << "\"paired_receiver_name\":\"" << jsonEscape(cfg.paired_receiver_name) << "\","
       << "\"target_ctrl_port\":" << cfg.target_ctrl_port << ","
       << "\"target_rtp_port\":" << cfg.target_rtp_port << ","
       << "\"auto_discover\":" << (cfg.auto_discover ? "true" : "false") << ","
       << "\"auto_stream\":" << (cfg.auto_stream ? "true" : "false") << ","
       << "\"force_takeover\":" << (cfg.force_takeover ? "true" : "false") << ","
       << "\"codec\":\"" << audioCodecToStr(cfg.codec) << "\","
       << "\"ultra_low_latency\":" << ((cfg.codec != AudioCodec::OPUS && cfg.ultra_low_latency) ? "true" : "false") << ","
       << "\"channel_mode\":\"" << (cfg.channel_mode == ChannelMode::MONO ? "mono" : "stereo") << "\","
       << "\"channels\":" << static_cast<int>(cfg.channel_mode) << ","
       << "\"bitrate_kbps\":" << cfg.bitrate_kbps << ","
       << "\"opus_complexity\":" << cfg.opus_complexity << ","
       << "\"input_gain_db\":" << cfg.input_gain_db << ","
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

SenderConfig SenderConfig::fromJsonPatch(const std::string& json, const SenderConfig& base) {
    SenderConfig cfg = base;
    std::string s;
    int v = 0;
    bool b = false;

    if (extractJsonString(json, "device_name", s) && !s.empty()) {
        cfg.device_name = s.substr(0, 48);
    }
    if (extractJsonString(json, "target_host", s)) {
        cfg.target_host = s;
    }
    if (extractJsonString(json, "paired_receiver_name", s)) {
        cfg.paired_receiver_name = s.substr(0, 48);
    }
    if (extractJsonInt(json, "target_ctrl_port", v) && v > 0 && v <= 65535) {
        cfg.target_ctrl_port = static_cast<uint16_t>(v);
    }
    if (extractJsonInt(json, "target_rtp_port", v) && v > 0 && v <= 65535) {
        cfg.target_rtp_port = static_cast<uint16_t>(v);
    }
    if (extractJsonBool(json, "auto_discover", b)) cfg.auto_discover = b;
    if (extractJsonBool(json, "auto_stream", b)) cfg.auto_stream = b;
    if (extractJsonBool(json, "force_takeover", b)) cfg.force_takeover = b;
    if (extractJsonString(json, "codec", s)) {
        cfg.codec = parseAudioCodecStr(s, cfg.codec);
    }
    if (extractJsonBool(json, "ultra_low_latency", b)) {
        cfg.ultra_low_latency = b;
    }
    // Enforce: Opus ALWAYS uses standard framing/latency
    if (cfg.codec == AudioCodec::OPUS) {
        cfg.ultra_low_latency = false;
    }
    if (extractJsonString(json, "channel_mode", s)) {
        cfg.channel_mode = (s == "mono") ? ChannelMode::MONO : ChannelMode::STEREO;
    }
    if (extractJsonInt(json, "channels", v)) {
        cfg.channel_mode = (v == 1) ? ChannelMode::MONO : ChannelMode::STEREO;
    }
    if (extractJsonInt(json, "bitrate_kbps", v)) {
        cfg.bitrate_kbps = std::clamp(v, 32, 160);
    }
    if (extractJsonInt(json, "opus_complexity", v)) {
        cfg.opus_complexity = std::clamp(v, 0, 1);
    }
    if (extractJsonInt(json, "input_gain_db", v)) {
        cfg.input_gain_db = std::clamp(v, -12, 18);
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
        cfg.admin_pin = s.substr(0, 32);
    }
    return cfg;
}

#ifdef ARDUINO

bool SenderConfigStore::load(SenderConfig& out) {
    Preferences prefs;
    if (!prefs.begin("vaux_tx", true)) {
        save(out);
        return false;
    }
    out.device_name      = prefs.getString("name", out.device_name.c_str()).c_str();
    out.target_host          = prefs.getString("t_host", "").c_str();
    out.paired_receiver_name = prefs.getString("pair_rx", "").c_str();
    out.target_ctrl_port = prefs.getUShort("t_ctrl", DEFAULT_CTRL_PORT);
    out.target_rtp_port  = prefs.getUShort("t_rtp", DEFAULT_RTP_PORT);
    out.auto_discover    = prefs.getBool("autodisc", true);
    out.auto_stream      = prefs.getBool("autostr", true);
    out.force_takeover   = prefs.getBool("takeover", false);
    out.codec             = static_cast<AudioCodec>(prefs.getUChar("codec", 0));
    out.ultra_low_latency = (out.codec != AudioCodec::OPUS) && prefs.getBool("ull", false);
    out.channel_mode      = prefs.getUChar("ch", 2) == 1 ? ChannelMode::MONO : ChannelMode::STEREO;
    out.bitrate_kbps     = std::clamp(static_cast<int>(prefs.getInt("br", 96)), 32, 160);
    out.opus_complexity  = std::clamp(static_cast<int>(prefs.getInt("cpx", 1)), 0, 1);
    out.input_gain_db    = std::clamp(static_cast<int>(prefs.getInt("gain", 0)), -12, 18);
    out.network_mode     = NetworkMode::ETH_ONLY;
    out.eth_dhcp         = prefs.getBool("eth_dhcp", true);
    out.eth_autoip       = prefs.getBool("eth_auto", true);
    out.eth_ip           = prefs.getString("eth_ip", out.eth_ip.c_str()).c_str();
    out.eth_gw           = prefs.getString("eth_gw", out.eth_gw.c_str()).c_str();
    out.eth_mask         = prefs.getString("eth_mask", out.eth_mask.c_str()).c_str();
    out.eth_dns          = prefs.getString("eth_dns", out.eth_dns.c_str()).c_str();
    out.admin_pin        = prefs.getString("adm_pin", "").c_str();
    prefs.end();
    return true;
}

bool SenderConfigStore::save(const SenderConfig& cfg) {
    Preferences prefs;
    if (!prefs.begin("vaux_tx", false)) return false;
    prefs.putString("name", cfg.device_name.c_str());
    prefs.putString("t_host", cfg.target_host.c_str());
    prefs.putString("pair_rx", cfg.paired_receiver_name.c_str());
    prefs.putUShort("t_ctrl", cfg.target_ctrl_port);
    prefs.putUShort("t_rtp", cfg.target_rtp_port);
    prefs.putBool("autodisc", cfg.auto_discover);
    prefs.putBool("autostr", cfg.auto_stream);
    prefs.putBool("takeover", cfg.force_takeover);
    prefs.putUChar("codec", static_cast<uint8_t>(cfg.codec));
    prefs.putBool("ull", (cfg.codec != AudioCodec::OPUS) && cfg.ultra_low_latency);
    prefs.putUChar("ch", static_cast<uint8_t>(cfg.channel_mode));
    prefs.putInt("br", cfg.bitrate_kbps);
    prefs.putInt("cpx", cfg.opus_complexity);
    prefs.putInt("gain", cfg.input_gain_db);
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

void SenderConfigStore::resetFactory(SenderConfig& out) {
    Preferences prefs;
    if (prefs.begin("vaux_tx", false)) {
        prefs.clear();
        prefs.end();
    }
    out = SenderConfig{};
}

#else

bool SenderConfigStore::load(SenderConfig&) { return true; }
bool SenderConfigStore::save(const SenderConfig&) { return true; }
void SenderConfigStore::resetFactory(SenderConfig& out) { out = SenderConfig{}; }

#endif

} // namespace virtualaux
