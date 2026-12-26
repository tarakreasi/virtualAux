#pragma once

#include <cstdint>
#include <string>

namespace virtualaux {

#if defined(VAUX_BOARD_ESP32_IPPA_IN)
#ifndef VAUX_PIN_W5500_MOSI
#define VAUX_PIN_W5500_MOSI 23
#endif
#ifndef VAUX_PIN_W5500_SCK
#define VAUX_PIN_W5500_SCK 18
#endif
#ifndef VAUX_PIN_W5500_MISO
#define VAUX_PIN_W5500_MISO 19
#endif
#ifndef VAUX_PIN_W5500_CS
#define VAUX_PIN_W5500_CS 33
#endif
#ifndef VAUX_PIN_W5500_INT
#define VAUX_PIN_W5500_INT 32
#endif
#ifndef VAUX_PIN_W5500_RST
#define VAUX_PIN_W5500_RST 13
#endif

// ESP32 (D0WD) supports hardware MCLK CLK_OUT1 on GPIO0; PCM1808 BCK/WS/DOUT avoid W5500 SPI
#ifndef VAUX_PIN_I2S_BCLK
#define VAUX_PIN_I2S_BCLK 27
#endif
#ifndef VAUX_PIN_I2S_WS
#define VAUX_PIN_I2S_WS 25
#endif
#ifndef VAUX_PIN_I2S_DIN
#define VAUX_PIN_I2S_DIN 26
#endif
#ifndef VAUX_PIN_I2S_MCLK
#define VAUX_PIN_I2S_MCLK 0
#endif

#ifndef VAUX_PIN_LED_STATUS
#define VAUX_PIN_LED_STATUS 2
#endif
#ifndef VAUX_PIN_BTN_STREAM
#define VAUX_PIN_BTN_STREAM 14
#endif
#else
// Safe ESP32-S3-N16R8 GPIO Pinout (avoids Flash 26..32, OPI PSRAM 33..37, USB 19..20, Strapping 0,3,45,46)
#ifndef VAUX_PIN_W5500_MOSI
#define VAUX_PIN_W5500_MOSI 11
#endif
#ifndef VAUX_PIN_W5500_SCK
#define VAUX_PIN_W5500_SCK 12
#endif
#ifndef VAUX_PIN_W5500_MISO
#define VAUX_PIN_W5500_MISO 13
#endif
#ifndef VAUX_PIN_W5500_CS
#define VAUX_PIN_W5500_CS 10
#endif
#ifndef VAUX_PIN_W5500_INT
#define VAUX_PIN_W5500_INT 14
#endif
#ifndef VAUX_PIN_W5500_RST
#define VAUX_PIN_W5500_RST 21
#endif

// PCM1808 I2S Slave ADC requires 256*Fs MCLK = 12.288 MHz on GPIO7
#ifndef VAUX_PIN_I2S_BCLK
#define VAUX_PIN_I2S_BCLK 4
#endif
#ifndef VAUX_PIN_I2S_WS
#define VAUX_PIN_I2S_WS 5
#endif
#ifndef VAUX_PIN_I2S_DIN
#define VAUX_PIN_I2S_DIN 6
#endif
#ifndef VAUX_PIN_I2S_MCLK
#define VAUX_PIN_I2S_MCLK 7
#endif

#ifndef VAUX_PIN_LED_STATUS
#define VAUX_PIN_LED_STATUS 1
#endif
#ifndef VAUX_PIN_BTN_STREAM
#define VAUX_PIN_BTN_STREAM 2
#endif
#endif

#ifndef VAUX_W5500_SPI_CLOCK_HZ
#define VAUX_W5500_SPI_CLOCK_HZ 16000000
#endif
#ifndef VAUX_SENDER_WEB_PORT
#define VAUX_SENDER_WEB_PORT 80
#endif
#ifndef VAUX_DEFAULT_TX_NAME
#define VAUX_DEFAULT_TX_NAME "Virtual-AUX-TX-01"
#endif
#ifndef VAUX_DEFAULT_TX_IP
#define VAUX_DEFAULT_TX_IP "192.168.1.211"
#endif
#ifndef VAUX_DEFAULT_ETH_GW
#define VAUX_DEFAULT_ETH_GW "192.168.1.1"
#endif
#ifndef VAUX_DEFAULT_ETH_MASK
#define VAUX_DEFAULT_ETH_MASK "255.255.255.0"
#endif
#ifndef VAUX_DEFAULT_ETH_DNS
#define VAUX_DEFAULT_ETH_DNS ""
#endif

constexpr int PIN_W5500_MOSI = VAUX_PIN_W5500_MOSI;
constexpr int PIN_W5500_SCK  = VAUX_PIN_W5500_SCK;
constexpr int PIN_W5500_MISO = VAUX_PIN_W5500_MISO;
constexpr int PIN_W5500_CS   = VAUX_PIN_W5500_CS;
constexpr int PIN_W5500_INT  = VAUX_PIN_W5500_INT;
constexpr int PIN_W5500_RST  = VAUX_PIN_W5500_RST;

constexpr int PIN_I2S_BCLK   = VAUX_PIN_I2S_BCLK;
constexpr int PIN_I2S_WS     = VAUX_PIN_I2S_WS;
constexpr int PIN_I2S_DIN    = VAUX_PIN_I2S_DIN;
constexpr int PIN_I2S_MCLK   = VAUX_PIN_I2S_MCLK;

constexpr int PIN_LED_STATUS = VAUX_PIN_LED_STATUS;
constexpr int PIN_BTN_STREAM = VAUX_PIN_BTN_STREAM;

constexpr uint16_t DEFAULT_CTRL_PORT     = 47100;
constexpr uint16_t DEFAULT_RTP_PORT      = 47102;
constexpr uint32_t DEFAULT_SAMPLE_RATE   = 48000;
constexpr uint16_t DEFAULT_FRAME_SAMPLES = 960;  // Opus 20 ms @ 48 kHz
constexpr uint16_t PCM_FRAME_SAMPLES     = 240;  // PCM 5 ms @ 48 kHz (fits 1 MTU for 24-bit stereo)
constexpr uint16_t ULL_PCM_FRAME_SAMPLES = 96;   // Ultra-Low-Latency PCM 2.0 ms (direct cable only)
constexpr uint8_t  DEFAULT_PAYLOAD_TYPE  = 96;   // Opus dynamic RTP PT
constexpr uint8_t  PAYLOAD_TYPE_PCM16    = 97;   // Hardware P2P L16 big-endian
constexpr uint8_t  PAYLOAD_TYPE_PCM24    = 98;   // Hardware P2P L24 packed big-endian
constexpr uint32_t AUTOIP_DHCP_WAIT_MS     = 7000;   // Allow slow router/STP switch 7s before Link-Local
constexpr uint32_t AUTOIP_DHCP_REPROBE_MS  = 30000;  // First idle DHCP reprobe (then backs off up to 300s)
constexpr uint32_t AUTOIP_DHCP_MAX_BACKOFF = 300000; // Max 5 min between idle reprobes in pure P2P mode
constexpr uint8_t  ROLE_TAG_RECEIVER       = 0x10;
constexpr uint8_t  ROLE_TAG_SENDER         = 0x20;

enum class ChannelMode : uint8_t {
    MONO   = 1,
    STEREO = 2,
};

enum class AudioCodec : uint8_t {
    OPUS  = 0, // Default everywhere (Desktop/Android/Hardware)
    PCM16 = 1, // Hardware Point-to-Point only
    PCM24 = 2, // Hardware Point-to-Point Audiophile 24-bit only
};

enum class NetworkMode : uint8_t {
    ETH_ONLY = 0,
};

const char* audioCodecToStr(AudioCodec c);
AudioCodec  parseAudioCodecStr(const std::string& s, AudioCodec fallback = AudioCodec::OPUS);
void        deriveLinkLocalIpv4(uint64_t mac_seed, uint8_t out_octets[4], uint8_t role_tag = 0);
bool        isValidIpv4Str(const std::string& ip);
std::string escapeJsonString(const std::string& s);
bool        findTopLevelJsonValuePos(const std::string& json, const std::string& key, size_t& val_pos);

struct SenderConfig {
    std::string device_name          = VAUX_DEFAULT_TX_NAME;
    std::string target_host          = ""; // Empty = mDNS / DNS-SD auto-discover
    std::string paired_receiver_name = ""; // Optional: lock auto-discover to exact receiver name
    uint16_t    target_ctrl_port = DEFAULT_CTRL_PORT;
    uint16_t    target_rtp_port  = DEFAULT_RTP_PORT;
    bool        auto_discover    = true;
    bool        auto_stream      = true;
    bool        force_takeover   = false;

    AudioCodec  codec             = AudioCodec::OPUS;
    bool        ultra_low_latency = false; // Allowed ONLY when codec != OPUS (direct RJ45 cable P2P)
    ChannelMode channel_mode      = ChannelMode::STEREO;
    int         bitrate_kbps     = 96; // Opus: Stereo default 96 kbps, Mono 48-64 kbps
    int         opus_complexity  = 1;  // 0 or 1 for single-core real-time on ESP32-S3
    int         input_gain_db    = 0;  // -12 .. +18 dB

    NetworkMode network_mode     = NetworkMode::ETH_ONLY;
    bool        eth_dhcp         = true;
    bool        eth_autoip       = true; // RFC 3927 169.254.x.y fallback for direct RJ45 P2P
    std::string eth_ip           = VAUX_DEFAULT_TX_IP;
    std::string eth_gw           = VAUX_DEFAULT_ETH_GW;
    std::string eth_mask         = VAUX_DEFAULT_ETH_MASK;
    std::string eth_dns          = VAUX_DEFAULT_ETH_DNS; // Empty = fallback to eth_gw in static mode
    std::string admin_pin        = ""; // Optional: empty = zero-config; non-empty protects web setup/control

    static std::string toJson(const SenderConfig& cfg);
    static SenderConfig fromJsonPatch(const std::string& json, const SenderConfig& base);
};

class SenderConfigStore {
public:
    static bool load(SenderConfig& out);
    static bool save(const SenderConfig& cfg);
    static void resetFactory(SenderConfig& out);
};

} // namespace virtualaux
