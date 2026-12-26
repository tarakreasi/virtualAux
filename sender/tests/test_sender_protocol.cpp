#include "config.h"
#include "net_w5500.h"
#include "opus_rtp_tx.h"
#include "web_setup.h"

#include <opus/opus.h>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <vector>

using namespace virtualaux;

namespace {

void testSenderConfigAndHandshakeJson() {
    SenderConfig base;
    SenderConfig patched = SenderConfig::fromJsonPatch(
        R"({"device_name":"Cashier-LineIn","target_host":"192.168.1.210","channel_mode":"mono","bitrate_kbps":48,"opus_complexity":0,"input_gain_db":6})",
        base);
    assert(patched.device_name == "Cashier-LineIn");
    assert(patched.target_host == "192.168.1.210");
    assert(patched.channel_mode == ChannelMode::MONO);
    assert(patched.bitrate_kbps == 48);
    assert(patched.opus_complexity == 0);
    assert(patched.input_gain_db == 6);

    std::string start_json = buildSessionStartJson(patched, false);
    assert(start_json.find("\"codec\":\"opus\"") != std::string::npos);
    assert(start_json.find("\"sample_rate\":48000") != std::string::npos);
    assert(start_json.find("\"channels\":1") != std::string::npos);

    auto ok = parseSessionStartResponseJson(200, R"({"ok":true,"session_token":"abc-123","rtp_port":47102,"keepalive_sec":3})");
    assert(ok.ok);
    assert(ok.session_token == "abc-123");
    assert(ok.rtp_port == 47102);

    auto conflict = parseSessionStartResponseJson(409, R"({"ok":false,"error":"busy by 192.168.1.50"})");
    assert(!conflict.ok);
    assert(conflict.http_status == 409);

    SenderWebSetup web(patched);
    auto cfg_rep = web.handleRequest("GET", "/api/config", "");
    assert(cfg_rep.status_code == 200);
    assert(cfg_rep.body.find("Cashier-LineIn") != std::string::npos);

    // Anti-sabotage: setting admin_pin blocks unauthorized config/start/stop (403) and hides PIN
    auto pin_set = web.handleRequest("POST", "/api/config", R"({"admin_pin":"9876","paired_receiver_name":"Lobby-Amp-Aux"})");
    assert(pin_set.status_code == 200);
    assert(pin_set.body.find("\"pin_protected\":true") != std::string::npos);
    assert(pin_set.body.find("9876") == std::string::npos);
    assert(web.handleRequest("POST", "/api/config", R"({"target_host":"10.0.0.99"})").status_code == 403);
    assert(web.handleRequest("POST", "/api/start", "{}").status_code == 403);
    assert(web.handleRequest("POST", "/api/stop", "{}").status_code == 403);
    assert(web.handleRequest("POST", "/api/start", R"({"admin_pin":"9876"})").status_code == 200);

    std::cout << "[PASS] testSenderConfigAndHandshakeJson\n";
}

void testPcm1808ConversionAndOpusEncode(int channels, int complexity, int bitrate_kbps) {
    // Generate synthetic 32-bit MSB-aligned I2S stereo words from PCM1808
    std::vector<int32_t> i2s_words(DEFAULT_FRAME_SAMPLES * 2);
    double phase = 0.0;
    const double step = 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
    for (size_t i = 0; i < DEFAULT_FRAME_SAMPLES; ++i) {
        int16_t s16 = static_cast<int16_t>(std::sin(phase) * 12000.0);
        phase += step;
        i2s_words[i * 2]     = static_cast<int32_t>(s16) << 16;
        i2s_words[i * 2 + 1] = static_cast<int32_t>(s16) << 16;
    }

    std::vector<int16_t> pcm(DEFAULT_FRAME_SAMPLES * channels);
    double db = processPcm1808I2s32(i2s_words.data(), DEFAULT_FRAME_SAMPLES, channels, 0, pcm.data());
    assert(db > -20.0 && db < -5.0);

    OpusRtpTx tx;
    assert(tx.init(channels, bitrate_kbps, complexity));

    auto rtp1 = tx.encodeFrameToRtp(pcm.data(), DEFAULT_FRAME_SAMPLES);
    auto rtp2 = tx.encodeFrameToRtp(pcm.data(), DEFAULT_FRAME_SAMPLES);
    assert(rtp1.size() > 12);
    assert(rtp2.size() > 12);
    assert((rtp1[0] >> 6) == 2);
    assert((rtp1[1] & 0x7F) == DEFAULT_PAYLOAD_TYPE);

    uint16_t seq1 = static_cast<uint16_t>((rtp1[2] << 8) | rtp1[3]);
    uint16_t seq2 = static_cast<uint16_t>((rtp2[2] << 8) | rtp2[3]);
    assert(seq2 == static_cast<uint16_t>(seq1 + 1));

    uint32_t ts1 = (static_cast<uint32_t>(rtp1[4]) << 24) | (static_cast<uint32_t>(rtp1[5]) << 16) |
                   (static_cast<uint32_t>(rtp1[6]) << 8) | rtp1[7];
    uint32_t ts2 = (static_cast<uint32_t>(rtp2[4]) << 24) | (static_cast<uint32_t>(rtp2[5]) << 16) |
                   (static_cast<uint32_t>(rtp2[6]) << 8) | rtp2[7];
    assert(ts2 - ts1 == DEFAULT_FRAME_SAMPLES);

    // Decode with libopus to confirm valid bitstream
    int err = 0;
    OpusDecoder* dec = opus_decoder_create(DEFAULT_SAMPLE_RATE, channels, &err);
    assert(err == OPUS_OK && dec != nullptr);
    std::vector<int16_t> out(DEFAULT_FRAME_SAMPLES * channels);
    int n = opus_decode(dec, rtp2.data() + 12, static_cast<opus_int32>(rtp2.size() - 12),
                        out.data(), DEFAULT_FRAME_SAMPLES, 0);
    assert(n == static_cast<int>(DEFAULT_FRAME_SAMPLES));
    opus_decoder_destroy(dec);

    std::cout << "[PASS] testPcm1808ConversionAndOpusEncode (ch=" << channels
              << ", cpx=" << complexity << ", kbps=" << bitrate_kbps
              << ", rtp_bytes=" << rtp2.size() << ")\n";
}

void testAutoIpAndAudiophilePcm24AndPcm16Tx() {
    uint8_t ip1[4] = {}, ip2[4] = {};
    deriveLinkLocalIpv4(0x112233445566ULL, ip1);
    deriveLinkLocalIpv4(0x112233445567ULL, ip2);
    assert(ip1[0] == 169 && ip1[1] == 254 && ip1[2] >= 1 && ip1[2] <= 254);
    assert(ip1[2] != ip2[2] || ip1[3] != ip2[3]);

    SenderConfig base;
    assert(base.codec == AudioCodec::OPUS); // Default MUST remain Opus
    assert(!base.ultra_low_latency);
    // Opus MUST force ultra_low_latency=false
    SenderConfig opus_try = SenderConfig::fromJsonPatch(R"({"codec":"opus","ultra_low_latency":true})", base);
    assert(!opus_try.ultra_low_latency);
    assert(buildSessionStartJson(opus_try, false).find("\"ultra_low_latency\":false") != std::string::npos);

    SenderConfig pcm_cfg = SenderConfig::fromJsonPatch(R"({"codec":"pcm24","ultra_low_latency":true,"channel_mode":"stereo"})", base);
    assert(pcm_cfg.codec == AudioCodec::PCM24);
    assert(pcm_cfg.ultra_low_latency);
    std::string pcm_req = buildSessionStartJson(pcm_cfg, false);
    assert(pcm_req.find("\"codec\":\"pcm24\"") != std::string::npos);
    assert(pcm_req.find("\"ultra_low_latency\":true") != std::string::npos);

    // 24-bit Stereo PCM24 TX (PT=98, 240 frames * 2ch * 3B + 12B = 1452B)
    OpusRtpTx tx24;
    assert(tx24.init(2, 96, 1, AudioCodec::PCM24));
    std::vector<int32_t> i2s_words(PCM_FRAME_SAMPLES * 2);
    for (size_t i = 0; i < PCM_FRAME_SAMPLES; ++i) {
        i2s_words[i * 2]     = static_cast<int32_t>(0x123456) * 256;
        i2s_words[i * 2 + 1] = static_cast<int32_t>(-0x234567) * 256;
    }
    assert(measurePcm1808I2s32Db(i2s_words.data(), PCM_FRAME_SAMPLES, 0) > -20.0);
    auto rtp24 = tx24.encodeRawI2s32ToPcmRtp(i2s_words.data(), PCM_FRAME_SAMPLES, 0);
    assert(rtp24.size() == 12 + PCM_FRAME_SAMPLES * 2 * 3); // 1452 B
    assert((rtp24[1] & 0x7F) == PAYLOAD_TYPE_PCM24);
    assert(rtp24[12] == 0x12 && rtp24[13] == 0x34 && rtp24[14] == 0x56);

    // Ultra-Low-Latency direct-cable PCM24 (96 samples = 2.0ms -> 576B + 12B = 588B)
    auto rtp24_ull = tx24.encodeRawI2s32ToPcmRtp(i2s_words.data(), ULL_PCM_FRAME_SAMPLES, 0);
    assert(rtp24_ull.size() == 12 + ULL_PCM_FRAME_SAMPLES * 2 * 3); // 588 B
    assert((rtp24_ull[1] & 0x7F) == PAYLOAD_TYPE_PCM24);

    // 16-bit Stereo PCM16 TX (PT=97, 240 frames * 2ch * 2B + 12B = 972B)
    OpusRtpTx tx16;
    assert(tx16.init(2, 96, 1, AudioCodec::PCM16));
    auto rtp16 = tx16.encodeRawI2s32ToPcmRtp(i2s_words.data(), PCM_FRAME_SAMPLES, 0);
    assert(rtp16.size() == 12 + PCM_FRAME_SAMPLES * 2 * 2); // 972 B
    assert((rtp16[1] & 0x7F) == PAYLOAD_TYPE_PCM16);

    // Mono PCM24 downmix + +12dB clipping clamp (no wraparound!) + AutoIpTracker check
    OpusRtpTx tx24_mono;
    assert(tx24_mono.init(1, 96, 1, AudioCodec::PCM24));
    std::vector<int32_t> asym(ULL_PCM_FRAME_SAMPLES * 2);
    for (size_t i = 0; i < ULL_PCM_FRAME_SAMPLES; ++i) {
        asym[i * 2]     = static_cast<int32_t>(0x700000) * 256;
        asym[i * 2 + 1] = 0;
    }
    auto rtp_mono = tx24_mono.encodeRawI2s32ToPcmRtp(asym.data(), ULL_PCM_FRAME_SAMPLES, 0);
    assert(rtp_mono.size() == 12 + ULL_PCM_FRAME_SAMPLES * 3);
    int32_t downmixed = (rtp_mono[12] << 16) | (rtp_mono[13] << 8) | rtp_mono[14];
    assert(downmixed == 0x380000);
    auto rtp_clip = tx24.encodeRawI2s32ToPcmRtp(asym.data(), ULL_PCM_FRAME_SAMPLES, 12);
    int32_t clipped_l = (static_cast<int8_t>(rtp_clip[12]) << 16) | (rtp_clip[13] << 8) | rtp_clip[14];
    assert(clipped_l == 0x7FFFFF);

    uint8_t ip_tx[4] = {}, ip_rx[4] = {};
    deriveLinkLocalIpv4(0x112233445566ULL, ip_tx, ROLE_TAG_SENDER);
    deriveLinkLocalIpv4(0x112233445566ULL, ip_rx, ROLE_TAG_RECEIVER);
    assert(ip_tx[0] == 169 && ip_tx[1] == 254 && ip_tx[2] >= 130 && ip_tx[2] <= 239);
    assert(ip_rx[0] == 169 && ip_rx[1] == 254 && ip_rx[2] >= 10 && ip_rx[2] <= 119);
    assert(ip_tx[2] != ip_rx[2]); // Same MAC seed across opposite roles never collides!

    AutoIpTracker tr;
    assert(tr.update(true, true, true, false, true, 1000) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, false, true, 7500) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, false, true, 8000) == AutoIpAction::APPLY_LINK_LOCAL);
    assert(tr.update(true, true, true, true, false, 45000) == AutoIpAction::NONE);
    assert(tr.update(true, true, true, true, true, 45000) == AutoIpAction::REARM_DHCP);
    assert(tr.currentReprobeIntervalMs() == 60000);
    assert(tr.update(false, true, true, true, true, 46000) == AutoIpAction::NONE);
    assert(tr.currentReprobeIntervalMs() == AUTOIP_DHCP_REPROBE_MS);

    // Zero-alloc hot-path buffer API + JSON escaping + IPv4 validation + random SSRC
    uint8_t stack_rtp[1536];
    size_t n_ull = tx24.encodeRawI2s32ToPcmRtpInto(i2s_words.data(), ULL_PCM_FRAME_SAMPLES, 0, stack_rtp, sizeof(stack_rtp));
    assert(n_ull == 12 + ULL_PCM_FRAME_SAMPLES * 2 * 3);
    assert((stack_rtp[1] & 0x7F) == PAYLOAD_TYPE_PCM24);

    SenderConfig quoted_cfg = SenderConfig::fromJsonPatch(R"({"device_name":"Mixer \"Main\"","eth_ip":"999.0.0.1","eth_dns":"10.0.0.53"})", base);
    assert(quoted_cfg.eth_ip == base.eth_ip); // Invalid IPv4 rejected
    assert(quoted_cfg.eth_dns == "10.0.0.53");
    assert(SenderConfig::toJson(quoted_cfg).find("\"eth_dns\":\"10.0.0.53\"") != std::string::npos);
    SenderConfig bad_dns = SenderConfig::fromJsonPatch(R"({"eth_dns":"not-an-ip"})", quoted_cfg);
    assert(bad_dns.eth_dns == "10.0.0.53");
    SenderConfig clear_dns = SenderConfig::fromJsonPatch(R"({"eth_dns":""})", quoted_cfg);
    assert(clear_dns.eth_dns.empty());
    std::string escaped_req = buildSessionStartJson(quoted_cfg, false);
    assert(escaped_req.find("Mixer \\\"Main\\\"") != std::string::npos);
    assert(generateRandomSsrc() != 0);

    // Opus session reuse via OPUS_RESET_STATE resets seq/ts/ssrc without recreating encoder
    OpusRtpTx tx_reuse;
    assert(tx_reuse.init(2, 96, 1, AudioCodec::OPUS, 0x11111111));
    std::vector<int16_t> zeros(DEFAULT_FRAME_SAMPLES * 2, 0);
    auto first_pkt = tx_reuse.encodeFrameToRtp(zeros.data(), DEFAULT_FRAME_SAMPLES);
    assert(!first_pkt.empty() && tx_reuse.txPackets() == 1);
    assert(tx_reuse.resetSessionState(2, 96, 1, AudioCodec::OPUS, 0x22222222));
    assert(tx_reuse.txPackets() == 0);
    assert(tx_reuse.nextSeq() == 1 && tx_reuse.nextTimestamp() == 0);

    // Sender Web UI includes toast animation, force_takeover control & min_free_heap telemetry
    SenderConfig ft_cfg = SenderConfig::fromJsonPatch(R"({"force_takeover":true})", base);
    assert(ft_cfg.force_takeover);
    SenderWebSetup ft_web(ft_cfg);
    auto ui_html = ft_web.handleRequest("GET", "/", "");
    assert(ui_html.status_code == 200);
    assert(ui_html.body.find("id='ft'") != std::string::npos);
    assert(ui_html.body.find("id='toast'") != std::string::npos);
    assert(ui_html.body.find("min_free_heap") != std::string::npos);

    std::cout << "[PASS] testAutoIpAndAudiophilePcm24AndPcm16Tx\n";
}

} // namespace

int main() {
    testSenderConfigAndHandshakeJson();
    testPcm1808ConversionAndOpusEncode(2, 1, 96);
    testPcm1808ConversionAndOpusEncode(1, 0, 48);
    testAutoIpAndAudiophilePcm24AndPcm16Tx();
    std::cout << "ALL_SENDER_PROTOCOL_TESTS_PASS\n";
    return 0;
}
