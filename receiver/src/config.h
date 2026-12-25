#pragma once

#include <cstdint>
#include <string>

namespace virtualaux {

#if defined(VAUX_BOARD_ESP32_IPPA_OUT)
// Hardware wiring matching IP_PA `esp/` output board (ESP32-D0WD-V3 + W5500 VSPI + PCM5102A I2S)
constexpr int PIN_W5500_MOSI = 23;
constexpr int PIN_W5500_SCK  = 18;
constexpr int PIN_W5500_MISO = 19;
constexpr int PIN_W5500_CS   = 33;
constexpr int PIN_W5500_INT  = 32;
constexpr int PIN_W5500_RST  = 13;

constexpr int PIN_I2S_BCLK   = 27;
constexpr int PIN_I2S_WS     = 25;
constexpr int PIN_I2S_DOUT   = 26;
constexpr int PIN_DAC_XSMT   = -1; // PCM5102 module on IP_PA `esp/` has XSMT pulled HIGH in hardware

constexpr int PIN_LED_STATUS = 2;  // Onboard ESP32 blue status LED
constexpr int PIN_BTN_PAIR   = 0;  // Onboard BOOT button (hold 5s for factory reset)
#else
// Safe ESP32-S3-N16R8 GPIO Pinout (avoids Flash 26..32, OPI PSRAM 33..37, USB 19..20, Strapping 0,3,45,46)
constexpr int PIN_W5500_MOSI = 11;
constexpr int PIN_W5500_SCK  = 12;
constexpr int PIN_W5500_MISO = 13;
constexpr int PIN_W5500_CS   = 10;
constexpr int PIN_W5500_INT  = 14;
constexpr int PIN_W5500_RST  = 21;

constexpr int PIN_I2S_BCLK   = 4;
constexpr int PIN_I2S_WS     = 5;
constexpr int PIN_I2S_DOUT   = 6; // PCM5102A DIN (SCK grounded on module -> internal PLL)
constexpr int PIN_DAC_XSMT   = 8; // PCM5102A hardware Soft-Mute (LOW = muted, HIGH = unmuted; anti-pop on boot/reset)

constexpr int PIN_LED_STATUS = 1;
constexpr int PIN_BTN_PAIR   = 2;
#endif

constexpr uint16_t DEFAULT_CTRL_PORT       = 47100;
constexpr uint16_t DEFAULT_RTP_PORT        = 47102;
constexpr uint32_t DEFAULT_SAMPLE_RATE     = 48000;
constexpr uint16_t DEFAULT_FRAME_SAMPLES   = 960;   // Opus 20 ms
constexpr uint16_t PCM_FRAME_SAMPLES       = 240;   // PCM 5 ms (fits 1 Ethernet MTU for L24 stereo)
constexpr uint16_t ULL_PCM_FRAME_SAMPLES   = 96;    // Ultra-Low-Latency PCM 2.0 ms (direct cable P2P only)
constexpr uint8_t  DEFAULT_PAYLOAD_TYPE    = 96;    // Opus dynamic RTP PT
constexpr uint8_t  PAYLOAD_TYPE_PCM16      = 97;    // Hardware P2P L16 big-endian
constexpr uint8_t  PAYLOAD_TYPE_PCM24      = 98;    // Hardware P2P L24 packed big-endian
constexpr uint32_t SESSION_TIMEOUT_MS      = 5000;
constexpr uint32_t SILENCE_WATCHDOG_MS     = 2000;
constexpr int      DEFAULT_JITTER_MS       = 60;    // 3 frames @ 20ms (Opus) / ~12 frames (PCM)
constexpr uint32_t AUTOIP_DHCP_WAIT_MS      = 7000;   // Allow slow router/STP switch 7s before Link-Local
constexpr uint32_t AUTOIP_DHCP_REPROBE_MS   = 30000;  // First idle DHCP reprobe (then backs off up to 300s)
constexpr uint32_t AUTOIP_DHCP_MAX_BACKOFF  = 300000; // Max 5 min between idle reprobes in pure P2P cable mode
constexpr uint8_t  ROLE_TAG_RECEIVER        = 0x10;
constexpr uint8_t  ROLE_TAG_SENDER          = 0x20;

enum class ChannelMode : uint8_t {
    MONO = 1,
    STEREO = 2,
};

enum class AudioCodec : uint8_t {
    OPUS  = 0,
    PCM16 = 1,
    PCM24 = 2,
};

const char* audioCodecToStr(AudioCodec c);
AudioCodec  parseAudioCodecStr(const std::string& s, AudioCodec fallback = AudioCodec::OPUS);
void        deriveLinkLocalIpv4(uint64_t mac_seed, uint8_t out_octets[4], uint8_t role_tag = 0);
bool        isValidIpv4Str(const std::string& ip);
// Top-level JSON key value lookup that skips string literal contents (prevents key spoofing inside values)
bool        findTopLevelJsonValuePos(const std::string& json, const std::string& key, size_t& val_pos);

enum class NetworkMode : uint8_t {
    ETH_ONLY = 0,
};

struct ReceiverConfig {
    std::string device_name   = "Virtual-AUX-RX-01";
    ChannelMode channel_mode  = ChannelMode::STEREO;
    int         volume        = 80;    // 0..100
    bool        muted         = false;
    int         jitter_ms     = DEFAULT_JITTER_MS;
    uint16_t    ctrl_port     = DEFAULT_CTRL_PORT;
    uint16_t    rtp_port      = DEFAULT_RTP_PORT;

    NetworkMode network_mode  = NetworkMode::ETH_ONLY;
    bool        eth_dhcp      = true;
    bool        eth_autoip    = true; // RFC 3927 169.254.x.y fallback for direct RJ45 P2P
    std::string eth_ip        = "192.168.1.210";
    std::string eth_gw        = "192.168.1.1";
    std::string eth_mask      = "255.255.255.0";
    std::string admin_pin     = ""; // Empty = zero-config; non-empty protects config/takeover/volume

    static std::string toJson(const ReceiverConfig& cfg);
    static ReceiverConfig fromJsonPatch(const std::string& json, const ReceiverConfig& base);
};

class ConfigStore {
public:
    static bool load(ReceiverConfig& out);
    static bool save(const ReceiverConfig& cfg);
    static void resetFactory(ReceiverConfig& out);
};

} // namespace virtualaux
