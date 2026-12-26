#include "config.h"
#include "control_http.h"
#include "jitter_opus_rx.h"
#include "net_w5500.h"

#include <opus/opus.h>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

using namespace virtualaux;

namespace {

std::vector<uint8_t> buildRtpPacket(uint8_t pt, uint16_t seq, uint32_t ts, uint32_t ssrc,
                                    const uint8_t* payload, size_t payload_len) {
    std::vector<uint8_t> pkt(12 + payload_len);
    pkt[0] = 0x80; // V=2
    pkt[1] = static_cast<uint8_t>(pt & 0x7F);
    pkt[2] = static_cast<uint8_t>((seq >> 8) & 0xFF);
    pkt[3] = static_cast<uint8_t>(seq & 0xFF);
    pkt[4] = static_cast<uint8_t>((ts >> 24) & 0xFF);
    pkt[5] = static_cast<uint8_t>((ts >> 16) & 0xFF);
    pkt[6] = static_cast<uint8_t>((ts >> 8) & 0xFF);
    pkt[7] = static_cast<uint8_t>(ts & 0xFF);
    pkt[8] = static_cast<uint8_t>((ssrc >> 24) & 0xFF);
    pkt[9] = static_cast<uint8_t>((ssrc >> 16) & 0xFF);
    pkt[10] = static_cast<uint8_t>((ssrc >> 8) & 0xFF);
    pkt[11] = static_cast<uint8_t>(ssrc & 0xFF);
    std::memcpy(pkt.data() + 12, payload, payload_len);
    return pkt;
}

void testConfigAndControlLockAndWatchdog() {
    ReceiverConfig cfg;
    cfg.device_name = "Test-RX";
    cfg.channel_mode = ChannelMode::STEREO;
    cfg.jitter_ms = 60;

    JitterOpusRx rx(cfg.jitter_ms);
    ControlState ctrl(cfg);
    ctrl.setCallbacks(
        [&](int ch, uint32_t sr, AudioCodec codec, bool ull, const std::string& rip, uint32_t ssrc) {
            return rx.startSession(ch, sr, codec, ull, rip, ssrc);
        },
        [&]() { rx.stopSession(); },
        [&](int vol, bool muted) { rx.setVolume(vol, muted); },
        [&]() { return rx.stats(); });

    // Start sender 1
    auto r1 = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"CS Desk","codec":"opus","sample_rate":48000,"channels":2,"force_takeover":false})",
        "192.168.1.50", 1000);
    assert(r1.status_code == 200);
    assert(ctrl.isBusy());

    // Competing sender blocked with 409 Conflict
    auto r2 = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"Lobby","codec":"opus","sample_rate":48000,"channels":2,"force_takeover":false})",
        "192.168.1.51", 1200);
    assert(r2.status_code == 409);

    // Sabotage check: empty/missing token cannot stop or change volume during active session!
    assert(ctrl.handleHttpRequest("POST", "/api/v1/session/stop", "{}", "192.168.1.99", 1300).status_code == 403);
    assert(ctrl.handleHttpRequest("POST", "/api/v1/volume", R"({"volume":0,"muted":true})", "192.168.1.99", 1310).status_code == 403);
    assert(ctrl.isBusy());

    // Silence watchdog triggers after 2000 ms without RTP
    assert(!ctrl.tickWatchdogs(2500));
    assert(ctrl.tickWatchdogs(3100));
    assert(!ctrl.isBusy());

    // New sender can take over cleanly once IDLE
    auto r3 = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"Lobby","codec":"opus","sample_rate":48000,"channels":1,"force_takeover":false})",
        "192.168.1.51", 3200);
    assert(r3.status_code == 200);
    assert(ctrl.activeChannels() == 1);

    size_t tp = r3.body.find("\"session_token\":\"");
    assert(tp != std::string::npos);
    tp += 17;
    size_t te = r3.body.find('"', tp);
    std::string tok3 = r3.body.substr(tp, te - tp);
    auto rv = ctrl.handleHttpRequest("POST", "/api/v1/volume",
                                     "{\"session_token\":\"" + tok3 + "\",\"volume\":55,\"muted\":false}",
                                     "192.168.1.51", 3300);
    assert(rv.status_code == 200);
    assert(ctrl.volume() == 55);

    std::cout << "[PASS] testConfigAndControlLockAndWatchdog\n";
}

void testJitterBufferOpusDecodeAndPLC(int channels) {
    int err = 0;
    OpusEncoder* enc = opus_encoder_create(DEFAULT_SAMPLE_RATE, channels, OPUS_APPLICATION_AUDIO, &err);
    assert(err == OPUS_OK && enc != nullptr);
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(channels == 2 ? 96000 : 48000));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(1));

    JitterOpusRx rx(60); // 3 frames prebuffer
    assert(rx.startSession(channels, DEFAULT_SAMPLE_RATE));
    rx.setVolume(100, false);

    std::vector<int16_t> tone(DEFAULT_FRAME_SAMPLES * channels);
    double phase = 0.0;
    const double step = 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;

    std::vector<std::vector<uint8_t>> packets;
    for (int f = 0; f < 6; ++f) {
        for (int i = 0; i < static_cast<int>(DEFAULT_FRAME_SAMPLES); ++i) {
            int16_t s = static_cast<int16_t>(std::sin(phase) * 14000.0);
            phase += step;
            for (int c = 0; c < channels; ++c) {
                tone[i * channels + c] = s;
            }
        }
        uint8_t opus_out[512];
        int n = opus_encode(enc, tone.data(), DEFAULT_FRAME_SAMPLES, opus_out, sizeof(opus_out));
        assert(n > 0);
        packets.push_back(buildRtpPacket(
            DEFAULT_PAYLOAD_TYPE, static_cast<uint16_t>(100 + f),
            static_cast<uint32_t>(f * DEFAULT_FRAME_SAMPLES), 0x11223344,
            opus_out, static_cast<size_t>(n)));
    }

    // Deliver frames out of order (0, 2, 1) to prime 60ms jitter buffer, skip frame 3 to exercise PLC, then 4, 5
    assert(rx.pushRtpPacket(packets[0].data(), packets[0].size(), 1000));
    int16_t pcm_out[DEFAULT_FRAME_SAMPLES * 2];
    assert(rx.decodeNextFrame(pcm_out, DEFAULT_FRAME_SAMPLES * 2, true) == 0); // Still prebuffering

    assert(rx.pushRtpPacket(packets[2].data(), packets[2].size(), 1020));
    assert(rx.pushRtpPacket(packets[1].data(), packets[1].size(), 1040));

    // Push 4 and 5 (dropping 3)
    assert(rx.pushRtpPacket(packets[4].data(), packets[4].size(), 1080));
    assert(rx.pushRtpPacket(packets[5].data(), packets[5].size(), 1100));

    int decoded_frames = 0;
    for (int f = 0; f < 6; ++f) {
        int n = rx.decodeNextFrame(pcm_out, DEFAULT_FRAME_SAMPLES * 2, true);
        assert(n == static_cast<int>(DEFAULT_FRAME_SAMPLES));
        ++decoded_frames;
    }
    assert(decoded_frames == 6);

    auto st = rx.stats();
    assert(st.rx_packets == 5);
    assert(st.underruns == 1); // Frame 3 dropped -> 1 PLC underrun
    assert(st.level_db > -25.0);

    // Extended underrun (>3 frames) mutes smoothly to silence (-90 dBFS)
    for (int f = 0; f < 4; ++f) {
        assert(rx.decodeNextFrame(pcm_out, DEFAULT_FRAME_SAMPLES * 2, true) == static_cast<int>(DEFAULT_FRAME_SAMPLES));
    }
    assert(rx.stats().level_db <= -89.9);

    // Sudden sequence restart (seq 10) resyncs cleanly instead of locking out
    auto pkt_resync = buildRtpPacket(DEFAULT_PAYLOAD_TYPE, 10, 9600, 0x11223344,
                                     packets[0].data() + 12, packets[0].size() - 12);
    assert(rx.pushRtpPacket(pkt_resync.data(), pkt_resync.size(), 1300));
    assert(rx.decodeNextFrame(pcm_out, DEFAULT_FRAME_SAMPLES * 2, true) == static_cast<int>(DEFAULT_FRAME_SAMPLES));
    assert(rx.stats().level_db > -25.0);

    rx.stopSession();
    opus_encoder_destroy(enc);
    std::cout << "[PASS] testJitterBufferOpusDecodeAndPLC (ch=" << channels << ", level_db=" << st.level_db << ")\n";
}

void testQueryStripAndHtmlEscape() {
    ReceiverConfig cfg;
    cfg.device_name = "Aux'<Test>";
    ControlState ctrl(cfg);
    auto r_html = ctrl.handleHttpRequest("GET", "/?v=123", "", "127.0.0.1", 100);
    assert(r_html.status_code == 200);
    assert(r_html.body.find("Aux&#39;&lt;Test&gt;") != std::string::npos);
    assert(ctrl.handleHttpRequest("GET", "/api/v1/status?ts=1", "", "127.0.0.1", 100).status_code == 200);
    std::cout << "[PASS] testQueryStripAndHtmlEscape\n";
}

void testAutoIpDerivationAndPcm24AudiophileRx() {
    uint8_t ipA[4] = {}, ipB[4] = {};
    deriveLinkLocalIpv4(0xAABBCC112233ULL, ipA);
    deriveLinkLocalIpv4(0xAABBCC112234ULL, ipB);
    assert(ipA[0] == 169 && ipA[1] == 254 && ipA[2] >= 1 && ipA[2] <= 254 && ipA[3] >= 1 && ipA[3] <= 254);
    assert(ipB[0] == 169 && ipB[1] == 254 && ipB[2] >= 1 && ipB[2] <= 254 && ipB[3] >= 1 && ipB[3] <= 254);
    assert(ipA[2] != ipB[2] || ipA[3] != ipB[3]);

    ReceiverConfig cfg;
    JitterOpusRx rx(20);
    ControlState ctrl(cfg);
    ctrl.setCallbacks(
        [&](int ch, uint32_t sr, AudioCodec codec, bool ull, const std::string& rip, uint32_t ssrc) {
            return rx.startSession(ch, sr, codec, ull, rip, ssrc);
        },
        [&]() { rx.stopSession(); },
        [&](int vol, bool muted) { rx.setVolume(vol, muted); },
        [&]() { return rx.stats(); });

    // 1. Verify Opus ALWAYS stays standard (ultra_low_latency: true ignored)
    auto r_opus_ull = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"TX-Opus","codec":"opus","sample_rate":48000,"channels":2,"ultra_low_latency":true,"force_takeover":true})",
        "192.168.1.50", 900);
    assert(r_opus_ull.status_code == 200);
    assert(!rx.isUltraLowLatency());
    assert(ctrl.statusJson(900).find("\"ultra_low_latency\":false") != std::string::npos);

    // 2. Verify PCM24 with ultra_low_latency=true switches to 96-sample (2ms) framing + 1-slot prebuffer
    auto rs = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"TX-Audiophile","codec":"pcm24","sample_rate":48000,"channels":2,"ultra_low_latency":true,"force_takeover":true})",
        "169.254.10.20", 1000);
    assert(rs.status_code == 200);
    assert(rx.isUltraLowLatency());
    assert(rx.frameSamples() == ULL_PCM_FRAME_SAMPLES);
    auto st_json = ctrl.statusJson(1000);
    assert(st_json.find("\"codec\":\"pcm24\"") != std::string::npos);
    assert(st_json.find("\"ultra_low_latency\":true") != std::string::npos);

    rx.setVolume(100, false);
    std::vector<uint8_t> ull_l24(ULL_PCM_FRAME_SAMPLES * 2 * 3);
    for (int i = 0; i < static_cast<int>(ULL_PCM_FRAME_SAMPLES * 2); ++i) {
        int32_t s24 = (i % 2 == 0) ? 0x123456 : -0x234567;
        ull_l24[i * 3]     = static_cast<uint8_t>((s24 >> 16) & 0xFF);
        ull_l24[i * 3 + 1] = static_cast<uint8_t>((s24 >> 8) & 0xFF);
        ull_l24[i * 3 + 2] = static_cast<uint8_t>(s24 & 0xFF);
    }
    int32_t i2s32[ULL_PCM_FRAME_SAMPLES * 2];
    // 2-slot ULL prebuffer (4.0 ms) primes cleanly on pkt1 + pkt2, then emits frames immediately
    auto pkt1 = buildRtpPacket(PAYLOAD_TYPE_PCM24, 1, 0, 0x50434D32U, ull_l24.data(), ull_l24.size());
    auto pkt2 = buildRtpPacket(PAYLOAD_TYPE_PCM24, 2, ULL_PCM_FRAME_SAMPLES, 0x50434D32U, ull_l24.data(), ull_l24.size());
    auto pkt3 = buildRtpPacket(PAYLOAD_TYPE_PCM24, 3, ULL_PCM_FRAME_SAMPLES * 2, 0x50434D32U, ull_l24.data(), ull_l24.size());
    assert(rx.pushRtpPacket(pkt1.data(), pkt1.size(), 1000));
    assert(rx.decodeNextFrame32(i2s32, ULL_PCM_FRAME_SAMPLES) == 0);
    assert(rx.pushRtpPacket(pkt2.data(), pkt2.size(), 1002));
    assert(rx.decodeNextFrame32(i2s32, ULL_PCM_FRAME_SAMPLES) == static_cast<int>(ULL_PCM_FRAME_SAMPLES));
    assert(rx.pushRtpPacket(pkt3.data(), pkt3.size(), 1004));
    assert(rx.decodeNextFrame32(i2s32, ULL_PCM_FRAME_SAMPLES) == static_cast<int>(ULL_PCM_FRAME_SAMPLES));
    assert((i2s32[0] >> 8) == 0x123456);
    assert((i2s32[1] >> 8) == -0x234567);

    std::cout << "[PASS] testAutoIpDerivationAndPcm24AudiophileRx\n";
}

void testAutoIpStateMachineAndStereoSeparationAndStress() {
    // 1. AutoIpTracker RFC 3927 state transitions (7s DHCP wait -> Link-Local -> 30s idle reprobe -> cable unplug)
    uint8_t rx_ll[4] = {};
    deriveLinkLocalIpv4(0x112233445566ULL, rx_ll, ROLE_TAG_RECEIVER);
    assert(rx_ll[0] == 169 && rx_ll[1] == 254 && rx_ll[2] >= 10 && rx_ll[2] <= 119);

    AutoIpTracker tr;
    assert(tr.update(true, true, true, false, true, 1000) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, false, true, 7500) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, false, true, 8000) == AutoIpAction::APPLY_LINK_LOCAL);
    assert(tr.isAutoIpApplied());
    // While streaming (!idle_allow_reprobe), must NOT drop Link-Local to probe DHCP
    assert(tr.update(true, true, true, true, false, 45000) == AutoIpAction::NONE);
    // When idle after 30s, reprobes DHCP once so router reboot/migration is followed automatically
    assert(tr.update(true, true, true, true, true, 45000) == AutoIpAction::REARM_DHCP);
    assert(!tr.isAutoIpApplied());
    // Unplugging cable while on Auto-IP also re-arms DHCP cleanly
    assert(tr.update(true, true, true, false, true, 46000) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, false, true, 53000) == AutoIpAction::APPLY_LINK_LOCAL);
    assert(tr.update(false, true, true, true, true, 54000) == AutoIpAction::REARM_DHCP);
    assert(!tr.isAutoIpApplied());
    // If router DHCP gives IP within 7s, never triggers link-local
    assert(tr.update(true, true, true, true, true, 60000) == AutoIpAction::NONE);

    // 2. Stereo L/R separation + exact volume gain scaling (PCM24)
    JitterOpusRx rx(20);
    assert(rx.startSession(2, DEFAULT_SAMPLE_RATE, AudioCodec::PCM24, true));
    rx.setVolume(50, false); // ~0.5x amplitude
    std::vector<uint8_t> sep(ULL_PCM_FRAME_SAMPLES * 2 * 3);
    for (size_t i = 0; i < ULL_PCM_FRAME_SAMPLES; ++i) {
        int32_t L = 0x400000;
        int32_t R = -0x200000;
        size_t b = i * 6;
        sep[b] = (L >> 16) & 0xFF; sep[b + 1] = (L >> 8) & 0xFF; sep[b + 2] = L & 0xFF;
        sep[b + 3] = (R >> 16) & 0xFF; sep[b + 4] = (R >> 8) & 0xFF; sep[b + 5] = R & 0xFF;
    }
    auto p1 = buildRtpPacket(PAYLOAD_TYPE_PCM24, 1, 0, 1, sep.data(), sep.size());
    auto p2 = buildRtpPacket(PAYLOAD_TYPE_PCM24, 2, ULL_PCM_FRAME_SAMPLES, 1, sep.data(), sep.size());
    assert(rx.pushRtpPacket(p1.data(), p1.size(), 100));
    assert(rx.pushRtpPacket(p2.data(), p2.size(), 102));
    int32_t out32[ULL_PCM_FRAME_SAMPLES * 2];
    assert(rx.decodeNextFrame32(out32, ULL_PCM_FRAME_SAMPLES) == static_cast<int>(ULL_PCM_FRAME_SAMPLES));
    assert(rx.decodeNextFrame32(out32, ULL_PCM_FRAME_SAMPLES) == static_cast<int>(ULL_PCM_FRAME_SAMPLES));
    // Verify L (~ +0x200000) and R (~ -0x100000) stay strictly separated & half gain!
    int32_t outL = out32[0] >> 8;
    int32_t outR = out32[1] >> 8;
    assert(std::abs(outL - 0x200000) <= 2);
    assert(std::abs(outR - (-0x100000)) <= 2);

    // 3. Opus packet-loss & out-of-order stress over 40 frames
    int err = 0;
    OpusEncoder* enc = opus_encoder_create(DEFAULT_SAMPLE_RATE, 2, OPUS_APPLICATION_AUDIO, &err);
    assert(err == OPUS_OK && enc);
    assert(rx.startSession(2, DEFAULT_SAMPLE_RATE, AudioCodec::OPUS, false));
    rx.setVolume(80, false);
    std::vector<int16_t> tone(DEFAULT_FRAME_SAMPLES * 2, 3000);
    std::vector<std::vector<uint8_t>> pkts;
    for (int i = 0; i < 40; ++i) {
        uint8_t ob[256];
        int n = opus_encode(enc, tone.data(), DEFAULT_FRAME_SAMPLES, ob, sizeof(ob));
        assert(n > 0);
        pkts.push_back(buildRtpPacket(DEFAULT_PAYLOAD_TYPE, static_cast<uint16_t>(500 + i),
                                      static_cast<uint32_t>(i * DEFAULT_FRAME_SAMPLES), 99, ob, static_cast<size_t>(n)));
    }
    int16_t out16[DEFAULT_FRAME_SAMPLES * 2];
    int pushed = 0;
    for (int i = 0; i < 40; ++i) {
        if (i % 7 == 3) continue; // ~15% packet loss (6/40 dropped -> 34 received)
        int idx = (i % 5 == 1 && i + 1 < 40) ? (i + 1) : ((i % 5 == 2 && i > 0) ? (i - 1) : i);
        if (rx.pushRtpPacket(pkts[idx].data(), pkts[idx].size(), 1000 + i * 20)) ++pushed;
        if (i >= 3) {
            rx.decodeNextFrame(out16, DEFAULT_FRAME_SAMPLES * 2, true);
        }
    }
    assert(pushed == 34);
    assert(rx.stats().rx_packets == 34);
    assert(rx.stats().underruns >= 1);
    opus_encoder_destroy(enc);

    std::cout << "[PASS] testAutoIpStateMachineAndStereoSeparationAndStress\n";
}

void testSabotageMitigations() {
    ReceiverConfig cfg;
    JitterOpusRx rx(20);
    ControlState ctrl(cfg);
    ctrl.setCallbacks(
        [&](int ch, uint32_t sr, AudioCodec codec, bool ull, const std::string& rip, uint32_t ssrc) {
            return rx.startSession(ch, sr, codec, ull, rip, ssrc);
        },
        [&]() { rx.stopSession(); },
        [&](int vol, bool muted) { rx.setVolume(vol, muted); },
        [&]() { return rx.stats(); });

    // 1. Set admin_pin and verify plaintext PIN is NEVER exposed in /api/v1/config JSON
    auto rset = ctrl.handleHttpRequest("POST", "/api/v1/config", R"({"admin_pin":"4321","device_name":"Locked-Amp"})", "192.168.1.10", 100);
    assert(rset.status_code == 200);
    assert(rset.body.find("\"pin_protected\":true") != std::string::npos);
    assert(rset.body.find("4321") == std::string::npos);

    // Unauthenticated config/volume modifications blocked with 403
    assert(ctrl.handleHttpRequest("POST", "/api/v1/config", R"({"device_name":"Hacked"})", "192.168.1.99", 200).status_code == 403);
    assert(ctrl.handleHttpRequest("POST", "/api/v1/volume", R"({"volume":100,"muted":false})", "192.168.1.99", 210).status_code == 403);

    // Start valid session from 192.168.1.50
    auto r1 = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"CS-Legit","codec":"pcm24","sample_rate":48000,"channels":2,"ultra_low_latency":true})",
        "192.168.1.50", 300);
    assert(r1.status_code == 200);

    // Saboteur attempting force_takeover without admin_pin blocked with 403
    auto rhijack = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"Rogue","codec":"opus","sample_rate":48000,"channels":2,"force_takeover":true})",
        "192.168.1.99", 350);
    assert(rhijack.status_code == 403);

    // UDP RTP source IP spoofing & SSRC spoofing dropped
    std::vector<uint8_t> payload(ULL_PCM_FRAME_SAMPLES * 2 * 3, 0x10);
    auto legit1 = buildRtpPacket(PAYLOAD_TYPE_PCM24, 1, 0, 0x11112222U, payload.data(), payload.size());
    auto spoof_ip = buildRtpPacket(PAYLOAD_TYPE_PCM24, 2, ULL_PCM_FRAME_SAMPLES, 0x11112222U, payload.data(), payload.size());
    auto spoof_ssrc = buildRtpPacket(PAYLOAD_TYPE_PCM24, 2, ULL_PCM_FRAME_SAMPLES, 0xDEADBEEFU, payload.data(), payload.size());

    assert(rx.pushRtpPacket(legit1.data(), legit1.size(), 360, "192.168.1.50"));
    assert(!rx.pushRtpPacket(spoof_ip.data(), spoof_ip.size(), 362, "192.168.1.99"));
    assert(!rx.pushRtpPacket(spoof_ssrc.data(), spoof_ssrc.size(), 362, "192.168.1.50"));
    assert(rx.stats().rx_packets == 1);

    // Takeover succeeds when valid admin_pin is presented
    auto rtake = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"Admin","codec":"opus","sample_rate":48000,"channels":2,"force_takeover":true,"admin_pin":"4321"})",
        "192.168.1.10", 400);
    assert(rtake.status_code == 200);

    std::cout << "[PASS] testSabotageMitigations\n";
}

void testReliabilityAndHardeningRegressions() {
    // 1. JSON string value key-spoofing MUST NOT bypass force_takeover / conflict lock
    ReceiverConfig cfg;
    JitterOpusRx rx(20);
    bool allow_start = true;
    ControlState ctrl(cfg);
    ctrl.setCallbacks(
        [&](int ch, uint32_t sr, AudioCodec codec, bool ull, const std::string& rip, uint32_t ssrc) {
            if (!allow_start) return false;
            return rx.startSession(ch, sr, codec, ull, rip, ssrc);
        },
        [&]() { rx.stopSession(); },
        [&](int vol, bool muted) { rx.setVolume(vol, muted); },
        [&]() { return rx.stats(); },
        nullptr,
        []() {
            SystemHealthSnapshot h;
            h.uptime_sec = 86400;
            h.free_heap = 210000;
            h.reset_reason = "poweron";
            return h;
        });

    // Use >49.7-day 64-bit timestamps (> uint32_t max 4294967295) to confirm wrap-around immunity
    const int64_t t_base = 5000000000LL;
    auto r1 = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"Legit","codec":"opus","sample_rate":48000,"channels":2})",
        "192.168.1.50", t_base);
    assert(r1.status_code == 200);

    auto r_spoof = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"evil \"force_takeover\":true","codec":"opus","sample_rate":48000,"channels":2})",
        "192.168.1.99", t_base + 100);
    assert(r_spoof.status_code == 409);

    // 2. Health telemetry present in /api/v1/status
    auto st_json = ctrl.statusJson(t_base + 200);
    assert(st_json.find("\"uptime_sec\":86400") != std::string::npos);
    assert(st_json.find("\"free_heap\":210000") != std::string::npos);
    assert(st_json.find("\"reset_reason\":\"poweron\"") != std::string::npos);

    // 3. Phantom PLAYING guard: failed decoder init during takeover MUST drop state cleanly to IDLE
    allow_start = false;
    auto r_fail = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"Fail","codec":"opus","sample_rate":48000,"channels":2,"force_takeover":true})",
        "192.168.1.51", t_base + 300);
    assert(r_fail.status_code == 500);
    assert(!ctrl.isBusy());

    // 4. Invalid IPv4 rejected in ReceiverConfig::fromJsonPatch
    ReceiverConfig bad_ip = ReceiverConfig::fromJsonPatch(
        R"({"eth_ip":"999.1.2.3","eth_gw":"bad","eth_mask":"255.255.255.0"})", cfg);
    assert(bad_ip.eth_ip == cfg.eth_ip);
    assert(bad_ip.eth_gw == cfg.eth_gw);
    assert(bad_ip.eth_mask == "255.255.255.0");

    // 5. AutoIpTracker exponential backoff (30s -> 60s) reduces idle P2P blackout, resets on link drop
    AutoIpTracker tr;
    assert(tr.update(true, true, true, false, true, 1000) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, false, true, 8000) == AutoIpAction::APPLY_LINK_LOCAL);
    assert(tr.update(true, true, true, true, true, 38000) == AutoIpAction::REARM_DHCP);
    assert(tr.currentReprobeIntervalMs() == 60000);
    assert(tr.update(true, true, true, false, true, 45000) == AutoIpAction::APPLY_LINK_LOCAL);
    assert(tr.update(true, true, true, true, true, 80000) == AutoIpAction::NONE); // 35s < 60s backoff
    assert(tr.update(true, true, true, true, true, 106000) == AutoIpAction::REARM_DHCP);
    assert(tr.currentReprobeIntervalMs() == 120000);
    assert(tr.update(false, true, true, false, true, 107000) == AutoIpAction::NONE);
    assert(tr.currentReprobeIntervalMs() == AUTOIP_DHCP_REPROBE_MS);

    // 6. Gentle clock-drift slip: pushing 16 frames ahead keeps stream gliding without wiping all slots
    JitterOpusRx drift_rx(20);
    assert(drift_rx.startSession(2, DEFAULT_SAMPLE_RATE, AudioCodec::PCM24, true));
    std::vector<uint8_t> pay(ULL_PCM_FRAME_SAMPLES * 2 * 3, 0x22);
    for (uint16_t s = 1; s <= 16; ++s) {
        auto p = buildRtpPacket(PAYLOAD_TYPE_PCM24, s, s * ULL_PCM_FRAME_SAMPLES, 77, pay.data(), pay.size());
        assert(drift_rx.pushRtpPacket(p.data(), p.size(), 1000 + s * 2));
    }
    int32_t out32[ULL_PCM_FRAME_SAMPLES * 2];
    int got_frames = 0;
    for (int i = 0; i < 10; ++i) {
        if (drift_rx.decodeNextFrame32(out32, ULL_PCM_FRAME_SAMPLES) == static_cast<int>(ULL_PCM_FRAME_SAMPLES)) {
            ++got_frames;
        }
    }
    assert(got_frames == 10);
    assert(drift_rx.stats().underruns == 0);

    // 7. Web UI HTML includes live volume slider + mute toggle & /api/v1/config applies unmute cleanly
    auto ui_res = ctrl.handleHttpRequest("GET", "/", "", "192.168.1.20", t_base + 1100);
    assert(ui_res.status_code == 200);
    assert(ui_res.body.find("id='volRange'") != std::string::npos);
    assert(ui_res.body.find("id='mt'") != std::string::npos);
    assert(ui_res.body.find("muted:mt.checked") != std::string::npos);
    assert(ctrl.handleHttpRequest("POST", "/api/v1/config", R"({"volume":45,"muted":true})", "192.168.1.20", t_base + 1110).status_code == 200);
    assert(ctrl.volume() == 45 && ctrl.muted());
    assert(ctrl.handleHttpRequest("POST", "/api/v1/config", R"({"volume":82,"muted":false})", "192.168.1.20", t_base + 1120).status_code == 200);
    assert(ctrl.volume() == 82 && !ctrl.muted());

    // 8. Same-IP/NAT force_takeover with SSRC pre-lock MUST reject lingering old-sender RTP packets
    allow_start = true;
    auto r_take = ctrl.handleHttpRequest(
        "POST", "/api/v1/session/start",
        R"({"sender_name":"NewNatTX","codec":"opus","sample_rate":48000,"channels":2,"ssrc":305419896,"force_takeover":true})",
        "192.168.1.50", t_base + 1200);
    assert(r_take.status_code == 200);
    std::vector<uint8_t> opus_dummy(16, 0x01);
    auto stale_old_pkt = buildRtpPacket(DEFAULT_PAYLOAD_TYPE, 1, 960, 0x11111111u, opus_dummy.data(), opus_dummy.size());
    auto valid_new_pkt = buildRtpPacket(DEFAULT_PAYLOAD_TYPE, 1, 960, 305419896u, opus_dummy.data(), opus_dummy.size());
    assert(!rx.pushRtpPacket(stale_old_pkt.data(), stale_old_pkt.size(), t_base + 1210, "192.168.1.50"));
    assert(rx.pushRtpPacket(valid_new_pkt.data(), valid_new_pkt.size(), t_base + 1220, "192.168.1.50"));

    // 9. High-jitter L3 profile (jitter_ms > 100) extends silence watchdog from 2000ms to 4000ms
    assert(ctrl.handleHttpRequest("POST", "/api/v1/config", R"({"jitter_ms":140})", "192.168.1.50", t_base + 1230).status_code == 200);
    assert(!ctrl.tickWatchdogs(t_base + 3800)); // 2580ms since last RTP (< 4000ms) -> stays PLAYING
    assert(ctrl.tickWatchdogs(t_base + 5300));  // > 4000ms silence -> expires cleanly

    // 10. Optional static DNS field validates IPv4, ignores invalid, and allows clearing
    ReceiverConfig rx_base;
    ReceiverConfig rx_dns = ReceiverConfig::fromJsonPatch(R"({"eth_dns":"10.0.0.53"})", rx_base);
    assert(rx_dns.eth_dns == "10.0.0.53");
    assert(ReceiverConfig::toJson(rx_dns).find("\"eth_dns\":\"10.0.0.53\"") != std::string::npos);
    assert(ReceiverConfig::fromJsonPatch(R"({"eth_dns":"bad-dns"})", rx_dns).eth_dns == "10.0.0.53");
    assert(ReceiverConfig::fromJsonPatch(R"({"eth_dns":""})", rx_dns).eth_dns.empty());

    std::cout << "[PASS] testReliabilityAndHardeningRegressions\n";
}

} // namespace

int main() {
    testConfigAndControlLockAndWatchdog();
    testJitterBufferOpusDecodeAndPLC(2);
    testJitterBufferOpusDecodeAndPLC(1);
    testQueryStripAndHtmlEscape();
    testAutoIpDerivationAndPcm24AudiophileRx();
    testAutoIpStateMachineAndStereoSeparationAndStress();
    testSabotageMitigations();
    testReliabilityAndHardeningRegressions();
    std::cout << "ALL_RECEIVER_PROTOCOL_TESTS_PASS\n";
    return 0;
}
