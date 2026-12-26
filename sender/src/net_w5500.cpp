#include "net_w5500.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <sstream>

namespace virtualaux {

namespace {

bool extractJsonStr(const std::string& json, const std::string& key, std::string& out) {
    size_t pos = 0;
    if (!findTopLevelJsonValuePos(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] != '"') return false;
    std::string val;
    for (size_t i = pos + 1; i < json.size(); ++i) {
        if (json[i] == '\\' && i + 1 < json.size()) val.push_back(json[++i]);
        else if (json[i] == '"') { out = val; return true; }
        else val.push_back(json[i]);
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
    if (json.compare(pos, 4, "true") == 0) { out = true; return true; }
    if (json.compare(pos, 5, "false") == 0) { out = false; return true; }
    return false;
}

} // namespace

std::string buildSessionStartJson(const SenderConfig& cfg, bool force_takeover, uint32_t ssrc) {
    bool ull = (cfg.codec != AudioCodec::OPUS) && cfg.ultra_low_latency;
    std::ostringstream os;
    os << "{"
       << "\"sender_name\":\"" << escapeJsonString(cfg.device_name) << "\","
       << "\"codec\":\"" << audioCodecToStr(cfg.codec) << "\","
       << "\"sample_rate\":" << DEFAULT_SAMPLE_RATE << ","
       << "\"channels\":" << static_cast<int>(cfg.channel_mode) << ","
       << "\"bitrate_kbps\":" << cfg.bitrate_kbps << ","
       << "\"ultra_low_latency\":" << (ull ? "true" : "false") << ","
       << "\"force_takeover\":" << (force_takeover ? "true" : "false");
    if (ssrc != 0) {
        os << ",\"ssrc\":" << ssrc;
    }
    os << "}";
    return os.str();
}

HandshakeResult parseSessionStartResponseJson(int http_status, const std::string& json) {
    HandshakeResult res;
    res.http_status = http_status;
    extractJsonBool(json, "ok", res.ok);
    extractJsonStr(json, "session_token", res.session_token);
    int rp = DEFAULT_RTP_PORT;
    if (extractJsonInt(json, "rtp_port", rp) && rp > 0 && rp <= 65535) {
        res.rtp_port = static_cast<uint16_t>(rp);
    }
    extractJsonStr(json, "error", res.error);
    if (http_status != 200) res.ok = false;
    return res;
}

AutoIpAction AutoIpTracker::update(bool link_up, bool dhcp_enabled, bool autoip_enabled,
                                   bool has_valid_ip, bool idle_allow_reprobe, int64_t now_ms) {
    if (!link_up) {
        has_link_up_since_ = false;
        link_up_since_ms_ = 0;
        autoip_since_ms_ = 0;
        reprobe_interval_ms_ = AUTOIP_DHCP_REPROBE_MS;
        if (autoip_applied_) {
            autoip_applied_ = false;
            if (dhcp_enabled) return AutoIpAction::REARM_DHCP;
        }
        return AutoIpAction::NONE;
    }
    if (!has_link_up_since_) {
        has_link_up_since_ = true;
        link_up_since_ms_ = now_ms;
    }
    if (!autoip_applied_ && has_valid_ip) {
        reprobe_interval_ms_ = AUTOIP_DHCP_REPROBE_MS;
    }
    if (dhcp_enabled && autoip_enabled && !autoip_applied_ && !has_valid_ip &&
        (now_ms - link_up_since_ms_) >= static_cast<int64_t>(AUTOIP_DHCP_WAIT_MS)) {
        autoip_applied_ = true;
        autoip_since_ms_ = now_ms;
        return AutoIpAction::APPLY_LINK_LOCAL;
    }
    if (autoip_applied_ && dhcp_enabled && idle_allow_reprobe &&
        (now_ms - autoip_since_ms_) >= static_cast<int64_t>(reprobe_interval_ms_)) {
        autoip_applied_ = false;
        has_link_up_since_ = true;
        link_up_since_ms_ = now_ms;
        autoip_since_ms_ = 0;
        reprobe_interval_ms_ = std::min<uint32_t>(reprobe_interval_ms_ * 2U, AUTOIP_DHCP_MAX_BACKOFF);
        return AutoIpAction::REARM_DHCP;
    }
    return AutoIpAction::NONE;
}

} // namespace virtualaux

#ifdef ARDUINO

#include <Arduino.h>
#include <HTTPClient.h>
#include <arpa/inet.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
#include <ETH.h>
#include <ESPmDNS.h>
#include <SPI.h>
#else
#include <driver/gpio.h>
#include <driver/spi_master.h>
#include <esp_eth.h>
#include <esp_eth_mac.h>
#include <esp_eth_netif_glue.h>
#include <esp_eth_phy.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <lwip/dns.h>
#include <lwip/netdb.h>
#include <mdns.h>
#endif

namespace virtualaux {

int64_t monotonicMs() {
    // 64-bit monotonic ms avoids 32-bit millis() wrap-around after 49.7 days
    return esp_timer_get_time() / 1000LL;
}

namespace {
int g_tx_udp_fd = -1;
#ifndef VAUX_W5500_SPI_HOST
#define VAUX_W5500_SPI_HOST SPI3_HOST
#endif

std::string sanitizeMdnsHostname(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (unsigned char c : name) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::tolower(c)));
        else if ((c == '-' || c == '_' || c == ' ') && !out.empty() && out.back() != '-') out.push_back('-');
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out.empty() ? std::string("virtualaux-tx") : out.substr(0, 32);
}

bool g_mdns_init = false;

IPAddress parseIpOr(const std::string& s, IPAddress fallback) {
    IPAddress out;
    if (!s.empty() && out.fromString(s.c_str())) return out;
    return fallback;
}

#if !defined(ESP_IDF_VERSION_MAJOR) || ESP_IDF_VERSION_MAJOR < 5
volatile bool       g_idf_eth_link = false;
volatile bool       g_idf_eth_has_ip = false;
IPAddress           g_idf_eth_ip(0, 0, 0, 0);
esp_netif_t*        g_idf_eth_netif = nullptr;
esp_eth_handle_t    g_idf_eth_handle = nullptr;
spi_device_handle_t g_idf_spi_hdl = nullptr;
uint8_t             g_idf_eth_mac[6] = {0};
bool                g_idf_handlers_reg = false;

void onIdfTxEthEvent(void* /*arg*/, esp_event_base_t base, int32_t id, void* data) {
    if (base == ETH_EVENT) {
        if (id == ETHERNET_EVENT_CONNECTED) {
            g_idf_eth_link = true;
            Serial.println("[ETH-TX] Kabel LAN terhubung");
        } else if (id == ETHERNET_EVENT_DISCONNECTED) {
            g_idf_eth_link = false;
            g_idf_eth_has_ip = false;
            g_idf_eth_ip = IPAddress(0, 0, 0, 0);
            Serial.println("[ETH-TX] Kabel LAN terputus");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        auto* ev = static_cast<ip_event_got_ip_t*>(data);
        uint32_t raw_ip = ev->ip_info.ip.addr;
        g_idf_eth_ip = IPAddress(raw_ip & 0xFF, (raw_ip >> 8) & 0xFF, (raw_ip >> 16) & 0xFF, (raw_ip >> 24) & 0xFF);
        g_idf_eth_has_ip = (g_idf_eth_ip != IPAddress(0, 0, 0, 0));
        Serial.printf("[ETH-TX] IP=%u.%u.%u.%u\n", g_idf_eth_ip[0], g_idf_eth_ip[1], g_idf_eth_ip[2], g_idf_eth_ip[3]);
    }
}

bool ethTxHwBegin() {
    if (g_idf_eth_handle) return true;
    esp_err_t er = esp_netif_init();
    if (er != ESP_OK && er != ESP_ERR_INVALID_STATE) return false;
    er = esp_event_loop_create_default();
    if (er != ESP_OK && er != ESP_ERR_INVALID_STATE) return false;
    er = gpio_install_isr_service(0);
    if (er != ESP_OK && er != ESP_ERR_INVALID_STATE) return false;

    pinMode(PIN_W5500_RST, OUTPUT);
    digitalWrite(PIN_W5500_RST, LOW);
    delay(20);
    digitalWrite(PIN_W5500_RST, HIGH);
    delay(150);

    spi_bus_config_t buscfg = {};
    buscfg.miso_io_num = PIN_W5500_MISO;
    buscfg.mosi_io_num = PIN_W5500_MOSI;
    buscfg.sclk_io_num = PIN_W5500_SCK;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    er = spi_bus_initialize(VAUX_W5500_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (er != ESP_OK && er != ESP_ERR_INVALID_STATE) return false;

    if (!g_idf_spi_hdl) {
        spi_device_interface_config_t devcfg = {};
        devcfg.command_bits = 16;
        devcfg.address_bits = 8;
        devcfg.mode = 0;
        devcfg.clock_speed_hz = VAUX_W5500_SPI_CLOCK_HZ;
        devcfg.spics_io_num = PIN_W5500_CS;
        devcfg.queue_size = 20;
        if (spi_bus_add_device(VAUX_W5500_SPI_HOST, &devcfg, &g_idf_spi_hdl) != ESP_OK || !g_idf_spi_hdl) return false;
    }

    if (!g_idf_eth_netif) {
        esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
        g_idf_eth_netif = esp_netif_new(&netif_cfg);
        if (!g_idf_eth_netif) return false;
    }

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.reset_gpio_num = PIN_W5500_RST;
    eth_w5500_config_t w5500_cfg = ETH_W5500_DEFAULT_CONFIG(g_idf_spi_hdl);
    w5500_cfg.int_gpio_num = PIN_W5500_INT;

    esp_eth_mac_t* mac = esp_eth_mac_new_w5500(&w5500_cfg, &mac_cfg);
    esp_eth_phy_t* phy = esp_eth_phy_new_w5500(&phy_cfg);
    if (!mac || !phy) return false;

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    if (esp_eth_driver_install(&eth_cfg, &g_idf_eth_handle) != ESP_OK || !g_idf_eth_handle) return false;

    esp_read_mac(g_idf_eth_mac, ESP_MAC_ETH);
    esp_eth_ioctl(g_idf_eth_handle, ETH_CMD_S_MAC_ADDR, g_idf_eth_mac);
    esp_netif_attach(g_idf_eth_netif, esp_eth_new_netif_glue(g_idf_eth_handle));

    if (!g_idf_handlers_reg) {
        esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &onIdfTxEthEvent, nullptr);
        esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &onIdfTxEthEvent, nullptr);
        g_idf_handlers_reg = true;
    }
    return esp_eth_start(g_idf_eth_handle) == ESP_OK;
}

void ethTxSetManualOrLinkLocal(IPAddress ip, IPAddress gw, IPAddress mask, IPAddress dns = IPAddress(0, 0, 0, 0)) {
    if (!g_idf_eth_netif) return;
    esp_netif_dhcpc_stop(g_idf_eth_netif);
    esp_netif_ip_info_t info = {};
    info.ip.addr = static_cast<uint32_t>(ip);
    info.gw.addr = static_cast<uint32_t>(gw);
    info.netmask.addr = static_cast<uint32_t>(mask);
    if (esp_netif_set_ip_info(g_idf_eth_netif, &info) == ESP_OK) {
        g_idf_eth_ip = ip;
        g_idf_eth_has_ip = (ip != IPAddress(0, 0, 0, 0));
    }
    if (dns != IPAddress(0, 0, 0, 0)) {
        esp_netif_dns_info_t dinfo = {};
        dinfo.ip.type = ESP_IPADDR_TYPE_V4;
        dinfo.ip.u_addr.ip4.addr = static_cast<uint32_t>(dns);
        esp_netif_set_dns_info(g_idf_eth_netif, ESP_NETIF_DNS_MAIN, &dinfo);
    }
}

void ethTxEnableDhcp() {
    if (!g_idf_eth_netif) return;
    esp_netif_dhcpc_stop(g_idf_eth_netif);
    esp_netif_ip_info_t zero = {};
    esp_netif_set_ip_info(g_idf_eth_netif, &zero);
    g_idf_eth_ip = IPAddress(0, 0, 0, 0);
    g_idf_eth_has_ip = false;
    esp_netif_dhcpc_start(g_idf_eth_netif);
}

bool ethTxIsLinkUp() { return g_idf_eth_link; }
IPAddress ethTxActiveIpv4() { return g_idf_eth_has_ip ? g_idf_eth_ip : IPAddress(0, 0, 0, 0); }
uint64_t ethTxMacSeed64() {
    uint64_t s = 0;
    for (int i = 0; i < 6; ++i) s = (s << 8) | g_idf_eth_mac[i];
    return s ? s : ESP.getEfuseMac();
}
#endif
} // namespace

bool SenderNetwork::startEthernet(const SenderConfig& cfg) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    pinMode(PIN_W5500_RST, OUTPUT);
    digitalWrite(PIN_W5500_RST, LOW);
    delay(20);
    digitalWrite(PIN_W5500_RST, HIGH);
    delay(150);

    SPI.begin(PIN_W5500_SCK, PIN_W5500_MISO, PIN_W5500_MOSI, PIN_W5500_CS);
    bool ok = ETH.begin(ETH_PHY_W5500, 1, PIN_W5500_CS, PIN_W5500_INT, PIN_W5500_RST, SPI);
    eth_started_ = ok;
    if (ok && !cfg.eth_dhcp) {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ETH.config(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 211)),
                   gw,
                   parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                   dns);
    }
    return ok;
#else
    bool ok = ethTxHwBegin();
    eth_started_ = ok;
    if (ok && !cfg.eth_dhcp) {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ethTxSetManualOrLinkLocal(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 211)),
                                  gw,
                                  parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                                  dns);
    }
    return ok;
#endif
}

bool SenderNetwork::begin(const SenderConfig& cfg) {
    mdns_hostname_ = sanitizeMdnsHostname(cfg.device_name);
    // LAN Ethernet only (W5500 SPI, Auto-DHCP + RFC 3927 Link-Local fallback)
    bool ok = startEthernet(cfg);
    if (g_tx_udp_fd < 0) {
        g_tx_udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (g_tx_udp_fd >= 0) {
            // Mark outgoing RTP audio packets as DSCP EF (46 -> TOS 0xB8) for multi-hop L3 QoS priority
            int dscp_ef = 0xB8;
            setsockopt(g_tx_udp_fd, IPPROTO_IP, IP_TOS, &dscp_ef, sizeof(dscp_ef));
        }
    }
    return ok;
}

void SenderNetwork::applyNetworkConfig(const SenderConfig& cfg) {
    mdns_hostname_ = sanitizeMdnsHostname(cfg.device_name);
    if (!eth_started_) return;
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    if (cfg.eth_dhcp) {
        ETH.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
    } else {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ETH.config(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 211)),
                   gw,
                   parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                   dns);
    }
    if (g_mdns_init) {
        MDNS.end();
        g_mdns_init = false;
    }
#else
    if (cfg.eth_dhcp) {
        ethTxEnableDhcp();
    } else {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ethTxSetManualOrLinkLocal(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 211)),
                                  gw,
                                  parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                                  dns);
    }
    if (g_mdns_init) {
        mdns_free();
        g_mdns_init = false;
    }
#endif
    last_ip_.clear();
}

void SenderNetwork::recoverEthernetIfStuck(const SenderConfig& cfg, int64_t now_ms) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    bool link = ETH.linkUp();
#else
    bool link = ethTxIsLinkUp();
#endif
    if (link) {
        eth_down_since_ms_ = 0;
        return;
    }
    if (!eth_started_) {
        if (eth_down_since_ms_ == 0) eth_down_since_ms_ = now_ms;
        if (now_ms - eth_down_since_ms_ >= 10000) {
            eth_down_since_ms_ = now_ms;
            startEthernet(cfg);
        }
    }
}

static bool probeReceiverHttpStatus(const std::string& ip, uint16_t ctrl_port,
                                    bool require_pcm, const std::string& paired_name,
                                    DiscoveredReceiver& out) {
    HTTPClient http;
    std::ostringstream url;
    url << "http://" << ip << ":" << ctrl_port << "/api/v1/status";
    if (!http.begin(url.str().c_str())) return false;
    http.setTimeout(1000);
    int code = http.GET();
    std::string body = (code == 200) ? std::string(http.getString().c_str()) : "";
    http.end();
    if (code != 200 || body.find("\"version\":1") == std::string::npos || body.find("\"codec\":") == std::string::npos) {
        return false;
    }
    std::string rx_name = ip;
    extractJsonStr(body, "name", rx_name);
    if (!paired_name.empty() && rx_name != paired_name) {
        return false;
    }
    // Check codecs capability via /api/v1/config on hardware receiver if PCM required
    if (require_pcm) {
        HTTPClient cfgHttp;
        std::ostringstream cfgUrl;
        cfgUrl << "http://" << ip << ":" << ctrl_port << "/api/v1/config";
        if (!cfgHttp.begin(cfgUrl.str().c_str())) return false;
        cfgHttp.setTimeout(1000);
        int c2 = cfgHttp.GET();
        cfgHttp.end();
        if (c2 != 200) return false; // Software desktop/android apps have no /api/v1/config & no PCM
    }
    out.ip = ip;
    out.ctrl_port = ctrl_port;
    out.rtp_port = DEFAULT_RTP_PORT;
    out.name = rx_name;
    out.busy = (body.find("\"state\":\"PLAYING\"") != std::string::npos);
    out.supports_pcm = require_pcm;
    return true;
}

static bool isSafeUnicastReceiverIp(const IPAddress& ip) {
    if (ip == IPAddress(0, 0, 0, 0)) return false;
    uint8_t first = ip[0];
    if (first == 127 || first >= 224) return false; // Reject loopback spoofs & multicast
    return true;
}

void SenderNetwork::loop(const SenderConfig& cfg, bool idle_allow_reprobe, int64_t now_ms) {
    recoverEthernetIfStuck(cfg, now_ms);

#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    bool link_up = ETH.linkUp();
    IPAddress local_ip = ETH.localIP();
#else
    bool link_up = ethTxIsLinkUp();
    IPAddress local_ip = ethTxActiveIpv4();
#endif
    bool has_ip = (local_ip != IPAddress(0, 0, 0, 0));
    std::string cur_ip = has_ip ? std::string(local_ip.toString().c_str()) : "";
    std::string desired_host = sanitizeMdnsHostname(cfg.device_name);
    if (desired_host != mdns_hostname_) {
        mdns_hostname_ = desired_host;
        if (g_mdns_init) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
            MDNS.end();
#else
            mdns_free();
#endif
            g_mdns_init = false;
        }
    }
    if (g_mdns_init && (!link_up || cur_ip != last_ip_)) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        MDNS.end();
#else
        mdns_free();
#endif
        g_mdns_init = false;
    }
    last_ip_ = cur_ip;

    AutoIpAction act = autoip_.update(link_up, cfg.eth_dhcp, cfg.eth_autoip, has_ip, idle_allow_reprobe, now_ms);
    if (act == AutoIpAction::REARM_DHCP) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        ETH.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
        if (g_mdns_init) {
            MDNS.end();
            g_mdns_init = false;
        }
#else
        ethTxEnableDhcp();
        if (g_mdns_init) {
            mdns_free();
            g_mdns_init = false;
        }
#endif
        last_ip_.clear();
    } else if (act == AutoIpAction::APPLY_LINK_LOCAL) {
        uint8_t oct[4];
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        deriveLinkLocalIpv4(ESP.getEfuseMac(), oct, ROLE_TAG_SENDER);
        IPAddress ll(oct[0], oct[1], oct[2], oct[3]);
        ETH.config(ll, IPAddress(0, 0, 0, 0), IPAddress(255, 255, 0, 0));
#else
        deriveLinkLocalIpv4(ethTxMacSeed64(), oct, ROLE_TAG_SENDER);
        IPAddress ll(oct[0], oct[1], oct[2], oct[3]);
        ethTxSetManualOrLinkLocal(ll, IPAddress(0, 0, 0, 0), IPAddress(255, 255, 0, 0));
#endif
    }
}

bool SenderNetwork::isConnected() const {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    return ETH.linkUp() && ETH.localIP() != IPAddress(0, 0, 0, 0);
#else
    return ethTxIsLinkUp() && ethTxActiveIpv4() != IPAddress(0, 0, 0, 0);
#endif
}

std::string SenderNetwork::activeIp() const {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    if (ETH.linkUp() && ETH.localIP() != IPAddress(0, 0, 0, 0)) {
        return ETH.localIP().toString().c_str();
    }
#else
    if (ethTxIsLinkUp() && ethTxActiveIpv4() != IPAddress(0, 0, 0, 0)) {
        return ethTxActiveIpv4().toString().c_str();
    }
#endif
    return "0.0.0.0";
}

uint32_t SenderNetwork::resolveHostIpv4NetOrder(const std::string& host, std::string* out_ip_str) {
    if (host.empty()) return 0;
    in_addr addr{};
    if (inet_pton(AF_INET, host.c_str(), &addr) == 1) {
        if (out_ip_str) *out_ip_str = host;
        return addr.s_addr;
    }
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    IPAddress resolved;
    if (ETH.hostByName(host.c_str(), resolved) && isSafeUnicastReceiverIp(resolved)) {
        std::string ip_s = resolved.toString().c_str();
        if (inet_pton(AF_INET, ip_s.c_str(), &addr) == 1) {
            if (out_ip_str) *out_ip_str = ip_s;
            return addr.s_addr;
        }
    }
#else
    struct hostent* he = gethostbyname(host.c_str());
    if (he && he->h_addrtype == AF_INET && he->h_addr_list && he->h_addr_list[0]) {
        uint32_t net_ip = *reinterpret_cast<uint32_t*>(he->h_addr_list[0]);
        IPAddress resolved(net_ip & 0xFF, (net_ip >> 8) & 0xFF, (net_ip >> 16) & 0xFF, (net_ip >> 24) & 0xFF);
        if (isSafeUnicastReceiverIp(resolved)) {
            if (out_ip_str) *out_ip_str = resolved.toString().c_str();
            return net_ip;
        }
    }
#endif
    return 0;
}

bool SenderNetwork::discoverFirstReceiver(DiscoveredReceiver& out, bool require_pcm,
                                          const std::string& paired_name, uint16_t ctrl_port) {
    if (!isConnected()) return false;
    if (ctrl_port == 0) ctrl_port = DEFAULT_CTRL_PORT;

    // Fast Unicast L3 Reprobe of last known Receiver before spending 1.2s on mDNS/DNS
    if (!last_discovered_ip_.empty()) {
        esp_task_wdt_reset();
        if (probeReceiverHttpStatus(last_discovered_ip_, ctrl_port, require_pcm, paired_name, out)) {
            if (!out.busy) return true;
        } else {
            last_discovered_ip_.clear();
        }
    }
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    if (!g_mdns_init) {
        g_mdns_init = MDNS.begin(mdns_hostname_.c_str());
    }
    if (g_mdns_init) {
        esp_task_wdt_reset();
        int n = MDNS.queryService("virtualaux", "udp");
        esp_task_wdt_reset();
        for (int i = 0; i < n; ++i) {
            IPAddress ip = MDNS.IP(i);
            if (!isSafeUnicastReceiverIp(ip)) continue;
            uint16_t rtp_port = static_cast<uint16_t>(MDNS.port(i));
            if (rtp_port < 1024) continue;
            String kind = MDNS.txt(i, "kind");
            if (kind.length() > 0 && kind != "receiver") continue;
            String codecsTxt = MDNS.txt(i, "codecs");
            bool hasPcm = (codecsTxt.indexOf("pcm24") >= 0 || codecsTxt.indexOf("pcm16") >= 0);
            if (require_pcm && !hasPcm) continue;

            String nameTxt = MDNS.txt(i, "name");
            std::string cand_name = nameTxt.length() > 0 ? nameTxt.c_str() : MDNS.hostname(i).c_str();
            if (!paired_name.empty() && cand_name != paired_name) continue;

            bool busy = (MDNS.txt(i, "busy") == "1");
            if (busy) continue;

            String ctrlTxt = MDNS.txt(i, "ctrl");
            uint16_t ctrl_p = ctrlTxt.length() > 0 ? static_cast<uint16_t>(ctrlTxt.toInt()) : DEFAULT_CTRL_PORT;
            if (ctrl_p < 1024) ctrl_p = DEFAULT_CTRL_PORT;
            out.ip = ip.toString().c_str();
            out.rtp_port = rtp_port;
            out.ctrl_port = ctrl_p;
            out.name = cand_name;
            out.busy = false;
            out.supports_pcm = hasPcm;
            last_discovered_ip_ = out.ip;
            return true;
        }
    }
#else
    if (!g_mdns_init && mdns_init() == ESP_OK) {
        mdns_hostname_set(mdns_hostname_.c_str());
        g_mdns_init = true;
    }
    if (g_mdns_init) {
        esp_task_wdt_reset();
        mdns_result_t* results = nullptr;
        if (mdns_query_ptr("_virtualaux", "_udp", 1200, 12, &results) == ESP_OK && results) {
            esp_task_wdt_reset();
            for (mdns_result_t* r = results; r != nullptr; r = r->next) {
                IPAddress ip(0, 0, 0, 0);
                for (mdns_ip_addr_t* a = r->addr; a != nullptr; a = a->next) {
                    if (a->addr.type == ESP_IPADDR_TYPE_V4) {
                        uint32_t raw = a->addr.u_addr.ip4.addr;
                        ip = IPAddress(raw & 0xFF, (raw >> 8) & 0xFF, (raw >> 16) & 0xFF, (raw >> 24) & 0xFF);
                        break;
                    }
                }
                if (!isSafeUnicastReceiverIp(ip) || r->port < 1024) continue;
                std::string kind, codecsTxt, nameTxt;
                uint16_t ctrl_p = DEFAULT_CTRL_PORT;
                bool busy = false;
                for (size_t i = 0; i < r->txt_count; ++i) {
                    if (!r->txt[i].key || !r->txt[i].value) continue;
                    std::string k = r->txt[i].key;
                    std::string v = r->txt[i].value;
                    if (k == "kind") kind = v;
                    else if (k == "codecs") codecsTxt = v;
                    else if (k == "name") nameTxt = v;
                    else if (k == "busy") busy = (v == "1" || v == "true");
                    else if (k == "ctrl") {
                        int cp = std::atoi(v.c_str());
                        if (cp >= 1024 && cp <= 65535) ctrl_p = static_cast<uint16_t>(cp);
                    }
                }
                if (!kind.empty() && kind != "receiver") continue;
                bool hasPcm = (codecsTxt.find("pcm24") != std::string::npos || codecsTxt.find("pcm16") != std::string::npos);
                if (require_pcm && !hasPcm) continue;
                std::string cand_name = !nameTxt.empty() ? nameTxt : (r->instance_name ? r->instance_name : ip.toString().c_str());
                if (!paired_name.empty() && cand_name != paired_name) continue;
                if (busy) continue;

                out.ip = ip.toString().c_str();
                out.rtp_port = r->port;
                out.ctrl_port = ctrl_p;
                out.name = cand_name;
                out.busy = false;
                out.supports_pcm = hasPcm;
                last_discovered_ip_ = out.ip;
                mdns_query_results_free(results);
                return true;
            }
            mdns_query_results_free(results);
        }
    }
#endif

    // Cross-VLAN / Multi-Subnet Unicast DNS fallback (skip on Link-Local 169.254.x.y; round-robin 1 host/scan for anti-WDT)
    if (autoip_.isAutoIpApplied()) {
        return false;
    }
    const char* candidates[3] = {
        paired_name.empty() ? nullptr : paired_name.c_str(),
        "Virtual-AUX-RX-01",
        "virtual-aux-rx-01"
    };
    static size_t dns_rr_idx = 0;
    size_t start_idx = dns_rr_idx % 3;
    dns_rr_idx = (dns_rr_idx + 1) % 3;
    for (size_t offset = 0; offset < 3; ++offset) {
        const char* host = candidates[(start_idx + offset) % 3];
        if (!host || !host[0]) continue;
        esp_task_wdt_reset();
        std::string resolved_ip;
        if (resolveHostIpv4NetOrder(host, &resolved_ip) != 0 && !resolved_ip.empty()) {
            if (probeReceiverHttpStatus(resolved_ip, ctrl_port, require_pcm, paired_name, out)) {
                if (!out.busy) {
                    last_discovered_ip_ = out.ip;
                    return true;
                }
            }
        }
        esp_task_wdt_reset();
        break; // Max 1 DNS lookup per scan cycle to avoid >3s blocking
    }
    return false;
}

HandshakeResult SenderNetwork::startSession(const std::string& host, uint16_t ctrl_port,
                                            const SenderConfig& cfg, bool force_takeover,
                                            uint32_t ssrc) {
    HTTPClient http;
    std::ostringstream url;
    url << "http://" << host << ":" << ctrl_port << "/api/v1/session/start";
    if (!http.begin(url.str().c_str())) {
        return {false, 0, "", DEFAULT_RTP_PORT, "http begin failed"};
    }
    http.addHeader("Content-Type", "application/json");
    http.setTimeout(2000);
    std::string req = buildSessionStartJson(cfg, force_takeover, ssrc);
    int code = http.POST(req.c_str());
    std::string resp = code > 0 ? http.getString().c_str() : "";
    http.end();
    return parseSessionStartResponseJson(code, resp);
}

KeepaliveState SenderNetwork::sendKeepaliveState(const std::string& host, uint16_t ctrl_port, const std::string& token) {
    HTTPClient http;
    std::ostringstream url;
    url << "http://" << host << ":" << ctrl_port << "/api/v1/session/keepalive";
    if (!http.begin(url.str().c_str())) return KeepaliveState::TRANSIENT_ERR;
    http.setReuse(true);
    http.addHeader("Content-Type", "application/json");
    http.setTimeout(1200);
    std::string body = "{\"session_token\":\"" + escapeJsonString(token) + "\"}";
    int code = http.POST(body.c_str());
    http.end();
    if (code == 200) return KeepaliveState::OK;
    if (code == 409 || code == 403) return KeepaliveState::EXPIRED_OR_REJECTED;
    return KeepaliveState::TRANSIENT_ERR;
}

bool SenderNetwork::sendKeepalive(const std::string& host, uint16_t ctrl_port, const std::string& token) {
    return sendKeepaliveState(host, ctrl_port, token) == KeepaliveState::OK;
}

bool SenderNetwork::stopSession(const std::string& host, uint16_t ctrl_port, const std::string& token) {
    HTTPClient http;
    std::ostringstream url;
    url << "http://" << host << ":" << ctrl_port << "/api/v1/session/stop";
    if (!http.begin(url.str().c_str())) return false;
    http.addHeader("Content-Type", "application/json");
    http.setTimeout(1200);
    std::string body = "{\"session_token\":\"" + escapeJsonString(token) + "\"}";
    int code = http.POST(body.c_str());
    http.end();
    return code == 200;
}

bool SenderNetwork::sendRtpPacketToAddr(uint32_t ipv4_net_order, uint16_t rtp_port, const uint8_t* data, size_t len) {
    if (g_tx_udp_fd < 0 || !data || len == 0 || ipv4_net_order == 0) return false;
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(rtp_port);
    dst.sin_addr.s_addr = ipv4_net_order;
    ssize_t sent = sendto(g_tx_udp_fd, data, len, 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
    if (sent < 0 && (errno == EBADF || errno == ENOTCONN)) {
        close(g_tx_udp_fd);
        g_tx_udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (g_tx_udp_fd >= 0) {
            int dscp_ef = 0xB8;
            setsockopt(g_tx_udp_fd, IPPROTO_IP, IP_TOS, &dscp_ef, sizeof(dscp_ef));
            sent = sendto(g_tx_udp_fd, data, len, 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        }
    }
    return sent == static_cast<ssize_t>(len);
}

bool SenderNetwork::sendRtpPacket(const std::string& host, uint16_t rtp_port, const uint8_t* data, size_t len) {
    uint32_t ip_net = resolveHostIpv4NetOrder(host);
    return sendRtpPacketToAddr(ip_net, rtp_port, data, len);
}

} // namespace virtualaux

#else

#include <arpa/inet.h>
#include <chrono>

namespace virtualaux {
int64_t monotonicMs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}
bool SenderNetwork::begin(const SenderConfig&) { return true; }
void SenderNetwork::loop(const SenderConfig&, bool, int64_t) {}
void SenderNetwork::applyNetworkConfig(const SenderConfig&) {}
bool SenderNetwork::isConnected() const { return true; }
std::string SenderNetwork::activeIp() const { return "127.0.0.1"; }
uint32_t SenderNetwork::resolveHostIpv4NetOrder(const std::string& host, std::string* out_ip_str) {
    in_addr addr{};
    if (inet_pton(AF_INET, host.c_str(), &addr) == 1) {
        if (out_ip_str) *out_ip_str = host;
        return addr.s_addr;
    }
    return 0;
}
bool SenderNetwork::discoverFirstReceiver(DiscoveredReceiver&, bool, const std::string&, uint16_t) { return false; }
HandshakeResult SenderNetwork::startSession(const std::string&, uint16_t, const SenderConfig&, bool, uint32_t) {
    return {false, 0, "", DEFAULT_RTP_PORT, "host stub"};
}
KeepaliveState SenderNetwork::sendKeepaliveState(const std::string&, uint16_t, const std::string&) { return KeepaliveState::TRANSIENT_ERR; }
bool SenderNetwork::sendKeepalive(const std::string&, uint16_t, const std::string&) { return false; }
bool SenderNetwork::stopSession(const std::string&, uint16_t, const std::string&) { return false; }
bool SenderNetwork::sendRtpPacket(const std::string&, uint16_t, const uint8_t*, size_t) { return false; }
bool SenderNetwork::sendRtpPacketToAddr(uint32_t, uint16_t, const uint8_t*, size_t) { return false; }
} // namespace virtualaux

#endif
