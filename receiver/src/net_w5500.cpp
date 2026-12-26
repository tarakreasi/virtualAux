#include "net_w5500.h"

#include <algorithm>

namespace virtualaux {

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
        // Real DHCP lease acquired -> reset backoff interval
        reprobe_interval_ms_ = AUTOIP_DHCP_REPROBE_MS;
    }
    if (dhcp_enabled && autoip_enabled && !autoip_applied_ && !has_valid_ip &&
        (now_ms - link_up_since_ms_) >= static_cast<int64_t>(AUTOIP_DHCP_WAIT_MS)) {
        autoip_applied_ = true;
        autoip_since_ms_ = now_ms;
        return AutoIpAction::APPLY_LINK_LOCAL;
    }
    // If temporarily on Link-Local (e.g. router booted slowly or cable moved to router switch) and idle,
    // reprobe DHCP with exponential backoff (30s -> 60s -> 120s -> 240s -> 300s) so pure P2P cables
    // stay reachable >97% of idle time instead of dropping out every 30s.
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
#include <WebServer.h>
#include <esp_idf_version.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <fcntl.h>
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
#include <mdns.h>
#endif

namespace virtualaux {

int64_t monotonicMs() {
    // 64-bit monotonic ms avoids 32-bit millis() wrap-around after 49.7 days of 24/7 operation
    return esp_timer_get_time() / 1000LL;
}

namespace {
WebServer g_http(DEFAULT_CTRL_PORT);
ControlState* g_ctrl = nullptr;
JitterOpusRx* g_rx   = nullptr;
uint8_t   g_udp_buf[1536];

IPAddress parseIpOr(const std::string& s, IPAddress fallback) {
    IPAddress out;
    if (!s.empty() && out.fromString(s.c_str())) return out;
    return fallback;
}

void forwardHttpToControl(const char* method, const char* path) {
    if (!g_ctrl) {
        g_http.send(500, "application/json", "{\"error\":\"uninitialized\"}");
        return;
    }
    std::string body = g_http.hasArg("plain") ? g_http.arg("plain").c_str() : "";
    std::string remote = g_http.client().remoteIP().toString().c_str();
    HttpResponse resp = g_ctrl->handleHttpRequest(method, path, body, remote, monotonicMs());
    g_http.send(resp.status_code, resp.content_type.c_str(), resp.body.c_str());
}

std::string sanitizeMdnsHostname(const std::string& name) {
    std::string host;
    host.reserve(name.size());
    bool has_alnum = false;
    for (char c : name) {
        if (isalnum(static_cast<unsigned char>(c))) {
            host.push_back(static_cast<char>(tolower(static_cast<unsigned char>(c))));
            has_alnum = true;
        } else if (c == '-' || c == ' ' || c == '_') {
            if (!host.empty() && host.back() != '-') host.push_back('-');
        }
    }
    while (!host.empty() && host.back() == '-') host.pop_back();
    return has_alnum ? host.substr(0, 32) : "virtual-aux-rx";
}

#if !defined(ESP_IDF_VERSION_MAJOR) || ESP_IDF_VERSION_MAJOR < 5
// ESP-IDF 4.4 native W5500 Ethernet + pure-LAN mDNS driver (matches IP_PA esp/ hardware wiring)
volatile bool     g_idf_eth_link = false;
volatile bool     g_idf_eth_has_ip = false;
IPAddress         g_idf_eth_ip(0, 0, 0, 0);
esp_netif_t*      g_idf_eth_netif = nullptr;
esp_eth_handle_t  g_idf_eth_handle = nullptr;
spi_device_handle_t g_idf_spi_hdl = nullptr;
uint8_t           g_idf_eth_mac[6] = {0};
bool              g_idf_handlers_reg = false;

void onIdfEthEvent(void* /*arg*/, esp_event_base_t base, int32_t id, void* data) {
    if (base == ETH_EVENT) {
        if (id == ETHERNET_EVENT_CONNECTED) {
            g_idf_eth_link = true;
            Serial.println("[ETH] Kabel LAN terhubung (link UP)");
        } else if (id == ETHERNET_EVENT_DISCONNECTED) {
            g_idf_eth_link = false;
            g_idf_eth_has_ip = false;
            g_idf_eth_ip = IPAddress(0, 0, 0, 0);
            Serial.println("[ETH] Kabel LAN terputus (link DOWN)");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        auto* ev = static_cast<ip_event_got_ip_t*>(data);
        uint32_t raw_ip = ev->ip_info.ip.addr;
        g_idf_eth_ip = IPAddress(raw_ip & 0xFF, (raw_ip >> 8) & 0xFF, (raw_ip >> 16) & 0xFF, (raw_ip >> 24) & 0xFF);
        g_idf_eth_has_ip = (g_idf_eth_ip != IPAddress(0, 0, 0, 0));
        Serial.printf("[ETH] Terhubung! IP=%u.%u.%u.%u\n",
                      g_idf_eth_ip[0], g_idf_eth_ip[1], g_idf_eth_ip[2], g_idf_eth_ip[3]);
    }
}

bool ethHwBegin() {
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
#ifndef VAUX_W5500_SPI_HOST
#define VAUX_W5500_SPI_HOST SPI3_HOST
#endif
    er = spi_bus_initialize(VAUX_W5500_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (er != ESP_OK && er != ESP_ERR_INVALID_STATE) {
        Serial.printf("[ETH] spi_bus_initialize gagal: %d\n", er);
        return false;
    }

    if (!g_idf_spi_hdl) {
        spi_device_interface_config_t devcfg = {};
        devcfg.command_bits = 16;
        devcfg.address_bits = 8;
        devcfg.mode = 0;
        devcfg.clock_speed_hz = VAUX_W5500_SPI_CLOCK_HZ;
        devcfg.spics_io_num = PIN_W5500_CS;
        devcfg.queue_size = 20;
        if (spi_bus_add_device(VAUX_W5500_SPI_HOST, &devcfg, &g_idf_spi_hdl) != ESP_OK || !g_idf_spi_hdl) {
            Serial.println("[ETH] spi_bus_add_device W5500 gagal");
            return false;
        }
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
    if (!mac || !phy) {
        Serial.println("[ETH] W5500 tidak terdeteksi di bus SPI");
        return false;
    }

    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    if (esp_eth_driver_install(&eth_cfg, &g_idf_eth_handle) != ESP_OK || !g_idf_eth_handle) {
        Serial.println("[ETH] esp_eth_driver_install W5500 gagal");
        return false;
    }

    esp_read_mac(g_idf_eth_mac, ESP_MAC_ETH);
    esp_eth_ioctl(g_idf_eth_handle, ETH_CMD_S_MAC_ADDR, g_idf_eth_mac);
    esp_netif_attach(g_idf_eth_netif, esp_eth_new_netif_glue(g_idf_eth_handle));

    if (!g_idf_handlers_reg) {
        esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &onIdfEthEvent, nullptr);
        esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &onIdfEthEvent, nullptr);
        g_idf_handlers_reg = true;
    }
    if (esp_eth_start(g_idf_eth_handle) != ESP_OK) {
        Serial.println("[ETH] esp_eth_start gagal");
        return false;
    }
    Serial.printf("[ETH] W5500 aktif (SCK=%d MISO=%d MOSI=%d CS=%d INT=%d RST=%d MAC=%02x:%02x:%02x:%02x:%02x:%02x)\n",
                  PIN_W5500_SCK, PIN_W5500_MISO, PIN_W5500_MOSI, PIN_W5500_CS, PIN_W5500_INT, PIN_W5500_RST,
                  g_idf_eth_mac[0], g_idf_eth_mac[1], g_idf_eth_mac[2], g_idf_eth_mac[3], g_idf_eth_mac[4], g_idf_eth_mac[5]);
    return true;
}

void ethSetManualOrLinkLocal(IPAddress ip, IPAddress gw, IPAddress mask, IPAddress dns = IPAddress(0, 0, 0, 0)) {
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

void ethEnableDhcp() {
    if (!g_idf_eth_netif) return;
    esp_netif_dhcpc_stop(g_idf_eth_netif);
    esp_netif_ip_info_t zero = {};
    esp_netif_set_ip_info(g_idf_eth_netif, &zero);
    g_idf_eth_ip = IPAddress(0, 0, 0, 0);
    g_idf_eth_has_ip = false;
    esp_netif_dhcpc_start(g_idf_eth_netif);
}

bool ethIsLinkUp() { return g_idf_eth_link; }
IPAddress ethActiveIpv4() { return g_idf_eth_has_ip ? g_idf_eth_ip : IPAddress(0, 0, 0, 0); }
uint64_t ethMacSeed64() {
    uint64_t s = 0;
    for (int i = 0; i < 6; ++i) s = (s << 8) | g_idf_eth_mac[i];
    return s ? s : ESP.getEfuseMac();
}
#endif

} // namespace

bool ReceiverNetwork::startEthernet(const ReceiverConfig& cfg) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    // Hardware-reset W5500 PHY cleanly before SPI attach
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
        ETH.config(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 210)),
                   gw,
                   parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                   dns);
    }
    return ok;
#else
    bool ok = ethHwBegin();
    eth_started_ = ok;
    if (ok && !cfg.eth_dhcp) {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ethSetManualOrLinkLocal(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 210)),
                                gw,
                                parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                                dns);
    }
    return ok;
#endif
}

void ReceiverNetwork::applyNetworkConfig(const ReceiverConfig& cfg) {
    if (!eth_started_) return;
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    if (cfg.eth_dhcp) {
        ETH.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
    } else {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ETH.config(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 210)),
                   gw,
                   parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                   dns);
    }
    if (mdns_started_) {
        MDNS.end();
        mdns_started_ = false;
    }
#else
    if (cfg.eth_dhcp) {
        ethEnableDhcp();
    } else {
        IPAddress gw = parseIpOr(cfg.eth_gw, IPAddress(192, 168, 1, 1));
        IPAddress dns = parseIpOr(cfg.eth_dns, gw);
        ethSetManualOrLinkLocal(parseIpOr(cfg.eth_ip, IPAddress(192, 168, 1, 210)),
                                gw,
                                parseIpOr(cfg.eth_mask, IPAddress(255, 255, 255, 0)),
                                dns);
    }
    if (mdns_started_) {
        mdns_free();
        mdns_started_ = false;
    }
#endif
    last_ip_.clear();
}

void ReceiverNetwork::recoverEthernetIfStuck(const ReceiverConfig& cfg, int64_t now_ms) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    bool link = ETH.linkUp();
#else
    bool link = ethIsLinkUp();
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

void ReceiverNetwork::handleAutoIpFallback(const ReceiverConfig& cfg, bool is_busy, int64_t now_ms) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    bool link_up = ETH.linkUp();
    bool has_ip = (ETH.localIP() != IPAddress(0, 0, 0, 0));
#else
    bool link_up = ethIsLinkUp();
    bool has_ip = (ethActiveIpv4() != IPAddress(0, 0, 0, 0));
#endif
    AutoIpAction act = autoip_.update(link_up, cfg.eth_dhcp, cfg.eth_autoip, has_ip, !is_busy, now_ms);
    if (act == AutoIpAction::REARM_DHCP) {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        ETH.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
        if (mdns_started_) {
            MDNS.end();
            mdns_started_ = false;
        }
#else
        ethEnableDhcp();
        if (mdns_started_) {
            mdns_free();
            mdns_started_ = false;
        }
#endif
        last_ip_.clear();
    } else if (act == AutoIpAction::APPLY_LINK_LOCAL) {
        uint8_t oct[4];
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        deriveLinkLocalIpv4(ESP.getEfuseMac(), oct, ROLE_TAG_RECEIVER);
        IPAddress ll(oct[0], oct[1], oct[2], oct[3]);
        ETH.config(ll, IPAddress(0, 0, 0, 0), IPAddress(255, 255, 0, 0));
#else
        deriveLinkLocalIpv4(ethMacSeed64(), oct, ROLE_TAG_RECEIVER);
        IPAddress ll(oct[0], oct[1], oct[2], oct[3]);
        Serial.printf("[ETH] Tidak ada DHCP, aktifkan Link-Local %u.%u.%u.%u\n", oct[0], oct[1], oct[2], oct[3]);
        ethSetManualOrLinkLocal(ll, IPAddress(0, 0, 0, 0), IPAddress(255, 255, 0, 0));
#endif
    }
}

bool ReceiverNetwork::begin(const ReceiverConfig& cfg, ControlState& ctrl, JitterOpusRx& rx) {
    g_ctrl = &ctrl;
    g_rx   = &rx;

    startEthernet(cfg);

    g_http.on("/", HTTP_GET, []() { forwardHttpToControl("GET", "/"); });
    g_http.on("/", HTTP_HEAD, []() { g_http.send(200, "text/html; charset=utf-8", ""); });
    g_http.on("/api/v1/status", HTTP_GET, []() { forwardHttpToControl("GET", "/api/v1/status"); });
    g_http.on("/api/v1/config", HTTP_GET, []() { forwardHttpToControl("GET", "/api/v1/config"); });
    g_http.on("/api/v1/config", HTTP_POST, []() { forwardHttpToControl("POST", "/api/v1/config"); });
    g_http.on("/api/v1/session/start", HTTP_POST, []() { forwardHttpToControl("POST", "/api/v1/session/start"); });
    g_http.on("/api/v1/session/keepalive", HTTP_POST, []() { forwardHttpToControl("POST", "/api/v1/session/keepalive"); });
    g_http.on("/api/v1/session/stop", HTTP_POST, []() { forwardHttpToControl("POST", "/api/v1/session/stop"); });
    g_http.on("/api/v1/volume", HTTP_POST, []() { forwardHttpToControl("POST", "/api/v1/volume"); });
    g_http.enableDelay(false);
    g_http.begin();

    rtp_sock_fd_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (rtp_sock_fd_ >= 0) {
        int reuse = 1;
        setsockopt(rtp_sock_fd_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        int rcvbuf = 32768;
        setsockopt(rtp_sock_fd_, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));
        int flags = fcntl(rtp_sock_fd_, F_GETFL, 0);
        fcntl(rtp_sock_fd_, F_SETFL, flags | O_NONBLOCK);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(cfg.rtp_port);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind(rtp_sock_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    }

    refreshMdns(cfg, false);
    return true;
}

void ReceiverNetwork::refreshMdns(const ReceiverConfig& cfg, bool busy) {
    if (!isConnected()) return;
    std::string cur_ip = activeIp();
    std::string host = sanitizeMdnsHostname(cfg.device_name);

#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    if (mdns_started_ && cur_ip != last_ip_) {
        MDNS.end();
        mdns_started_ = false;
    }
    if (!mdns_started_) {
        if (MDNS.begin(host.c_str())) {
            MDNS.addService("virtualaux", "udp", cfg.rtp_port);
            mdns_started_ = true;
            last_ip_ = cur_ip;
        }
    }
    if (mdns_started_) {
        MDNS.addServiceTxt("virtualaux", "udp", "ver", "1");
        MDNS.addServiceTxt("virtualaux", "udp", "name", cfg.device_name.c_str());
        MDNS.addServiceTxt("virtualaux", "udp", "kind", "receiver");
#if defined(CONFIG_IDF_TARGET_ESP32S3)
        MDNS.addServiceTxt("virtualaux", "udp", "platform", "esp32s3");
#elif defined(CONFIG_IDF_TARGET_ESP32)
        MDNS.addServiceTxt("virtualaux", "udp", "platform", "esp32");
#else
        MDNS.addServiceTxt("virtualaux", "udp", "platform", "esp32-idf5");
#endif
        MDNS.addServiceTxt("virtualaux", "udp", "codec", "opus");
        MDNS.addServiceTxt("virtualaux", "udp", "codecs", "opus,pcm24,pcm16");
        MDNS.addServiceTxt("virtualaux", "udp", "rate", "48000");
        MDNS.addServiceTxt("virtualaux", "udp", "ch",
                           cfg.channel_mode == ChannelMode::MONO ? "1" : "2");
        MDNS.addServiceTxt("virtualaux", "udp", "ctrl", String(cfg.ctrl_port).c_str());
        MDNS.addServiceTxt("virtualaux", "udp", "rtp", String(cfg.rtp_port).c_str());
        MDNS.addServiceTxt("virtualaux", "udp", "busy", busy ? "1" : "0");
        last_busy_ = busy;
    }
#else
    if (mdns_started_ && cur_ip != last_ip_) {
        mdns_free();
        mdns_started_ = false;
    }
    String ctrl_str(cfg.ctrl_port);
    String rtp_str(cfg.rtp_port);
    mdns_txt_item_t txts[11] = {
        {"ver", "1"},
        {"name", cfg.device_name.c_str()},
        {"kind", "receiver"},
        {"platform", "esp32"},
        {"codec", "opus"},
        {"codecs", "opus,pcm24,pcm16"},
        {"rate", "48000"},
        {"ch", cfg.channel_mode == ChannelMode::MONO ? "1" : "2"},
        {"ctrl", ctrl_str.c_str()},
        {"rtp", rtp_str.c_str()},
        {"busy", busy ? "1" : "0"},
    };
    if (!mdns_started_) {
        if (mdns_init() == ESP_OK) {
            mdns_hostname_set(host.c_str());
            mdns_instance_name_set(cfg.device_name.c_str());
            mdns_service_add(cfg.device_name.c_str(), "_virtualaux", "_udp", cfg.rtp_port, txts, 11);
            mdns_started_ = true;
            last_ip_ = cur_ip;
            last_busy_ = busy;
            Serial.printf("[mDNS] Aktif: %s.local (_virtualaux._udp) -> http://%s:%u/ (RTP %u)\n",
                          host.c_str(), cur_ip.c_str(), cfg.ctrl_port, cfg.rtp_port);
        }
    } else {
        mdns_service_txt_set("_virtualaux", "_udp", txts, 11);
        last_busy_ = busy;
    }
#endif
}

void ReceiverNetwork::pollRtpOnce(JitterOpusRx& rx, int64_t now_ms) {
    if (rtp_sock_fd_ < 0) return;
    for (int i = 0; i < 16; ++i) {
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        int n = recvfrom(rtp_sock_fd_, g_udp_buf, sizeof(g_udp_buf), 0,
                         reinterpret_cast<sockaddr*>(&src), &slen);
        if (n <= 0) break;
        char ip_buf[20] = "";
        uint32_t ip = ntohl(src.sin_addr.s_addr);
        snprintf(ip_buf, sizeof(ip_buf), "%u.%u.%u.%u",
                 (ip >> 24) & 0xFF, (ip >> 16) & 0xFF, (ip >> 8) & 0xFF, ip & 0xFF);
        rx.pushRtpPacket(g_udp_buf, static_cast<size_t>(n), now_ms, ip_buf);
    }
}

void ReceiverNetwork::loop(const ReceiverConfig& cfg, ControlState& ctrl, JitterOpusRx& /*rx*/, int64_t now_ms) {
    recoverEthernetIfStuck(cfg, now_ms);
    handleAutoIpFallback(cfg, ctrl.isBusy(), now_ms);
    g_http.handleClient();

    bool expired = ctrl.tickWatchdogs(now_ms);
    bool busy = ctrl.isBusy();
    if (!mdns_started_ || expired || busy != last_busy_ || activeIp() != last_ip_) {
        refreshMdns(ctrl.config(), busy);
    }
}

std::string ReceiverNetwork::activeIp() const {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    if (ETH.linkUp() && ETH.localIP() != IPAddress(0, 0, 0, 0)) {
        return ETH.localIP().toString().c_str();
    }
#else
    if (ethIsLinkUp() && ethActiveIpv4() != IPAddress(0, 0, 0, 0)) {
        return ethActiveIpv4().toString().c_str();
    }
#endif
    return "0.0.0.0";
}

bool ReceiverNetwork::isConnected() const {
#if defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
    return ETH.linkUp() && ETH.localIP() != IPAddress(0, 0, 0, 0);
#else
    return ethIsLinkUp() && ethActiveIpv4() != IPAddress(0, 0, 0, 0);
#endif
}

} // namespace virtualaux

#else

#include <chrono>

namespace virtualaux {
int64_t monotonicMs() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
}
bool ReceiverNetwork::begin(const ReceiverConfig&, ControlState&, JitterOpusRx&) { return true; }
void ReceiverNetwork::loop(const ReceiverConfig&, ControlState&, JitterOpusRx&, int64_t) {}
void ReceiverNetwork::pollRtpOnce(JitterOpusRx&, int64_t) {}
void ReceiverNetwork::applyNetworkConfig(const ReceiverConfig&) {}
void ReceiverNetwork::refreshMdns(const ReceiverConfig&, bool) {}
std::string ReceiverNetwork::activeIp() const { return "127.0.0.1"; }
bool ReceiverNetwork::isConnected() const { return true; }
} // namespace virtualaux

#endif
