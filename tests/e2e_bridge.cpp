// Host E2E loopback harness exercising real C++ Receiver & Sender binaries over POSIX TCP/UDP.

#ifdef E2E_ROLE_RX
#include "../receiver/src/control_http.h"
#include "../receiver/src/jitter_opus_rx.h"
#endif

#ifdef E2E_ROLE_TX
#include "../sender/src/config.h"
#include "../sender/src/net_w5500.h"
#include "../sender/src/opus_rtp_tx.h"
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

#ifdef E2E_ROLE_RX
int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

int bindLoopbackTcp(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    assert(bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    assert(listen(fd, 16) == 0);
    return fd;
}

int bindLoopbackUdp(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(fd >= 0);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);
    assert(bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
    return fd;
}

int runReceiverServer(uint16_t ctrl_port, uint16_t rtp_port, int duration_ms) {
    virtualaux::ReceiverConfig cfg;
    cfg.device_name = "Cpp-ESP32S3-Sim-RX";
    cfg.ctrl_port = ctrl_port;
    cfg.rtp_port = rtp_port;
    cfg.jitter_ms = 60;

    virtualaux::JitterOpusRx rx(cfg.jitter_ms);
    virtualaux::ControlState ctrl(cfg);
    ctrl.setCallbacks(
        [&](int ch, uint32_t sr, virtualaux::AudioCodec codec, bool ull, const std::string& rip, uint32_t ssrc) {
            return rx.startSession(ch, sr, codec, ull, rip, ssrc);
        },
        [&]() { rx.stopSession(); },
        [&](int vol, bool muted) { rx.setVolume(vol, muted); },
        [&]() { return rx.stats(); });

    int tcp_fd = bindLoopbackTcp(ctrl_port);
    int udp_fd = bindLoopbackUdp(rtp_port);
    timeval tv{0, 20000};
    setsockopt(tcp_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(udp_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    std::atomic<bool> stop{false};

    std::thread udp_thr([&]() {
        uint8_t buf[1536];
        while (!stop.load()) {
            sockaddr_in src{};
            socklen_t slen = sizeof(src);
            ssize_t n = recvfrom(udp_fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&src), &slen);
            if (n > 0) {
                char ipbuf[INET_ADDRSTRLEN] = "127.0.0.1";
                inet_ntop(AF_INET, &src.sin_addr, ipbuf, sizeof(ipbuf));
                rx.pushRtpPacket(buf, static_cast<size_t>(n), nowMs(), ipbuf);
            }
        }
    });

    std::thread audio_thr([&]() {
        int32_t i2s32[virtualaux::DEFAULT_FRAME_SAMPLES * 2];
        while (!stop.load()) {
            int decoded = rx.decodeNextFrame32(i2s32, virtualaux::DEFAULT_FRAME_SAMPLES);
            if (decoded <= 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } else {
                int ms = (rx.activeCodec() == virtualaux::AudioCodec::OPUS) ? 20 : (rx.isUltraLowLatency() ? 2 : 5);
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            }
        }
    });

    std::cout << "CPP_RX_READY " << ctrl_port << " " << rtp_port << std::endl;
    int64_t end_ms = nowMs() + duration_ms;
    while (nowMs() < end_ms) {
        sockaddr_in cli{};
        socklen_t clen = sizeof(cli);
        int cfd = accept(tcp_fd, reinterpret_cast<sockaddr*>(&cli), &clen);
        if (cfd >= 0) {
            char rbuf[4096];
            std::string raw;
            size_t hdr_end = std::string::npos;
            size_t content_len = 0;
            for (;;) {
                ssize_t n = recv(cfd, rbuf, sizeof(rbuf), 0);
                if (n <= 0) break;
                raw.append(rbuf, static_cast<size_t>(n));
                if (hdr_end == std::string::npos) {
                    hdr_end = raw.find("\r\n\r\n");
                    if (hdr_end != std::string::npos) {
                        std::string hdrs = raw.substr(0, hdr_end);
                        for (char& c : hdrs) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                        size_t clp = hdrs.find("content-length:");
                        if (clp != std::string::npos) {
                            content_len = static_cast<size_t>(std::strtoul(hdrs.c_str() + clp + 15, nullptr, 10));
                        }
                    }
                }
                if (hdr_end != std::string::npos && raw.size() >= hdr_end + 4 + content_len) {
                    break;
                }
            }
            size_t line_end = raw.find("\r\n");
            if (line_end != std::string::npos) {
                std::istringstream ls(raw.substr(0, line_end));
                std::string method, path;
                ls >> method >> path;
                std::string body = (hdr_end != std::string::npos && raw.size() >= hdr_end + 4)
                                       ? raw.substr(hdr_end + 4, content_len)
                                       : "";
                char ipbuf[INET_ADDRSTRLEN] = "127.0.0.1";
                inet_ntop(AF_INET, &cli.sin_addr, ipbuf, sizeof(ipbuf));

                auto resp = ctrl.handleHttpRequest(method, path, body, ipbuf, nowMs());
                std::ostringstream wire;
                wire << "HTTP/1.1 " << resp.status_code << " OK\r\n"
                     << "Content-Type: " << resp.content_type << "\r\n"
                     << "Content-Length: " << resp.body.size() << "\r\n"
                     << "Connection: close\r\n\r\n"
                     << resp.body;
                std::string w = wire.str();
                send(cfd, w.data(), w.size(), 0);
            }
            close(cfd);
        }
        ctrl.tickWatchdogs(nowMs());
    }

    stop.store(true);
    udp_thr.join();
    audio_thr.join();
    close(tcp_fd);
    close(udp_fd);
    return 0;
}
#endif

#ifdef E2E_ROLE_TX
std::pair<int, std::string> httpRequestLoopback(const std::string& host, uint16_t port,
                                                const std::string& method, const std::string& path,
                                                const std::string& body) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return {0, ""};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, host.c_str(), &addr.sin_addr);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return {0, ""};
    }

    std::ostringstream req;
    req << method << " " << path << " HTTP/1.1\r\n"
        << "Host: " << host << ":" << port << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Content-Length: " << body.size() << "\r\n"
        << "Connection: close\r\n\r\n"
        << body;
    std::string raw = req.str();
    size_t sent = 0;
    while (sent < raw.size()) {
        ssize_t n = send(fd, raw.data() + sent, raw.size() - sent, 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }

    std::string resp;
    char buf[4096];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
    }
    close(fd);

    size_t hdr_end = resp.find("\r\n\r\n");
    int code = 0;
    size_t sp = resp.find(' ');
    if (sp != std::string::npos) code = std::atoi(resp.c_str() + sp + 1);
    std::string resp_body = hdr_end == std::string::npos ? "" : resp.substr(hdr_end + 4);
    return {code, resp_body};
}

int runSenderClient(const std::string& host, uint16_t ctrl_port, int channels,
                    int bitrate_kbps, const std::string& codec_name = "opus", bool ull = false) {
    virtualaux::SenderConfig cfg;
    cfg.device_name = "Cpp-ESP32S3-Sim-TX";
    cfg.codec = virtualaux::parseAudioCodecStr(codec_name, virtualaux::AudioCodec::OPUS);
    cfg.ultra_low_latency = ull;
    cfg.channel_mode = (channels == 1) ? virtualaux::ChannelMode::MONO : virtualaux::ChannelMode::STEREO;
    cfg.bitrate_kbps = bitrate_kbps;
    cfg.opus_complexity = 1;

    std::string start_req = virtualaux::buildSessionStartJson(cfg, false);
    auto [code, body] = httpRequestLoopback(host, ctrl_port, "POST", "/api/v1/session/start", start_req);
    auto hs = virtualaux::parseSessionStartResponseJson(code, body);
    assert(hs.ok && hs.http_status == 200 && !hs.session_token.empty());

    virtualaux::OpusRtpTx tx;
    assert(tx.init(channels, bitrate_kbps, cfg.opus_complexity, cfg.codec));

    int udp_fd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(udp_fd >= 0);
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port = htons(hs.rtp_port);
    inet_pton(AF_INET, host.c_str(), &dst.sin_addr);

    bool active_ull = (cfg.codec != virtualaux::AudioCodec::OPUS) && ull;
    size_t frame_n = (cfg.codec == virtualaux::AudioCodec::OPUS)
                         ? virtualaux::DEFAULT_FRAME_SAMPLES
                         : (active_ull ? virtualaux::ULL_PCM_FRAME_SAMPLES : virtualaux::PCM_FRAME_SAMPLES);
    int num_pkts = (cfg.codec == virtualaux::AudioCodec::OPUS) ? 16 : (active_ull ? 40 : 30);
    int sleep_ms = (cfg.codec == virtualaux::AudioCodec::OPUS) ? 18 : (active_ull ? 2 : 5);

    std::vector<int32_t> i2s_words(frame_n * 2);
    std::vector<int16_t> pcm(frame_n * channels);
    double phase = 0.0;
    const double step = 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;

    std::string sb;
    for (int f = 0; f < num_pkts; ++f) {
        for (size_t i = 0; i < frame_n; ++i) {
            int32_t s24 = static_cast<int32_t>(std::sin(phase) * 3500000.0);
            phase += step;
            i2s_words[i * 2] = s24 << 8;
            i2s_words[i * 2 + 1] = s24 << 8;
        }
        std::vector<uint8_t> rtp;
        if (cfg.codec == virtualaux::AudioCodec::OPUS) {
            virtualaux::processPcm1808I2s32(i2s_words.data(), frame_n, channels, 0, pcm.data());
            rtp = tx.encodeFrameToRtp(pcm.data(), frame_n);
        } else {
            rtp = tx.encodeRawI2s32ToPcmRtp(i2s_words.data(), frame_n, 0);
        }
        assert(!rtp.empty());
        ssize_t snt = sendto(udp_fd, rtp.data(), rtp.size(), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
        assert(snt == static_cast<ssize_t>(rtp.size()));
        if (f == num_pkts - 2) {
            auto [sc, body_st] = httpRequestLoopback(host, ctrl_port, "GET", "/api/v1/status", "");
            assert(sc == 200);
            sb = body_st;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(sleep_ms));
    }

    auto [kc, kb] = httpRequestLoopback(host, ctrl_port, "POST", "/api/v1/session/keepalive",
                                        "{\"session_token\":\"" + hs.session_token + "\"}");
    assert(kc == 200);

    assert(sb.find("\"state\":\"PLAYING\"") != std::string::npos);
    assert(sb.find("\"codec\":\"" + codec_name + "\"") != std::string::npos);
    if (active_ull) {
        assert(sb.find("\"ultra_low_latency\":true") != std::string::npos);
    }
    if (sb.find("\"level_db\":-90.0") != std::string::npos) {
        std::cerr << "UNEXPECTED_SILENCE_STATUS: " << sb << "\n";
        assert(false);
    }

    auto [stc, stb] = httpRequestLoopback(host, ctrl_port, "POST", "/api/v1/session/stop",
                                          "{\"session_token\":\"" + hs.session_token + "\"}");
    assert(stc == 200);
    close(udp_fd);

    std::cout << "[PASS] CPP_SENDER_TO_TARGET_OK codec=" << codec_name
              << " ull=" << (active_ull ? 1 : 0) << " ch=" << channels << " status=" << sb << "\n";
    return 0;
}
#endif

} // namespace

int main(int argc, char** argv) {
#ifdef E2E_ROLE_RX
    if (argc >= 4) {
        return runReceiverServer(static_cast<uint16_t>(std::atoi(argv[1])),
                                 static_cast<uint16_t>(std::atoi(argv[2])),
                                 std::atoi(argv[3]));
    }
#endif
#ifdef E2E_ROLE_TX
    if (argc >= 5) {
        std::string codec = (argc >= 6) ? argv[5] : "opus";
        bool ull = (argc >= 7 && std::atoi(argv[6]) != 0);
        return runSenderClient(argv[1], static_cast<uint16_t>(std::atoi(argv[2])),
                               std::atoi(argv[3]), std::atoi(argv[4]), codec, ull);
    }
#endif
    (void)argc;
    (void)argv;
    return 2;
}
