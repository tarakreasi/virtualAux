#include "opus_rtp_tx.h"

#include <opus/opus.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>

#ifdef ARDUINO
#include <esp_system.h>
#endif

namespace virtualaux {

namespace {

// Precomputed Q16 fixed-point linear gain LUT for -12..+18 dB (avoids std::pow + double math on ESP32-S3)
int64_t gainDbToQ16(int gain_db) {
    static constexpr int64_t kGainQ16[31] = {
        16462, 18471, 20724, 23253, 26090, 29274, // -12..-7 dB
        32846, 36854, 41350, 46396, 52057, 58409, // -6..-1 dB
        65536,                                    //   0 dB (exact 1.0)
        73533, 82505, 92572, 103868, 116541, 130761, // +1..+6 dB
        146716, 164618, 184705, 207242, 232529, 260902, // +7..+12 dB
        292737, 328457, 368535, 413503, 463958, 520570  // +13..+18 dB
    };
    int idx = std::clamp(gain_db, -12, 18) + 12;
    return kGainQ16[idx];
}

void writeRtpHeader(uint8_t* dst, uint8_t payload_type, uint16_t seq, uint32_t timestamp, uint32_t ssrc) {
    dst[0]  = 0x80; // RTP v2, no padding/ext/csrc
    dst[1]  = static_cast<uint8_t>(payload_type & 0x7F);
    dst[2]  = static_cast<uint8_t>((seq >> 8) & 0xFF);
    dst[3]  = static_cast<uint8_t>(seq & 0xFF);
    dst[4]  = static_cast<uint8_t>((timestamp >> 24) & 0xFF);
    dst[5]  = static_cast<uint8_t>((timestamp >> 16) & 0xFF);
    dst[6]  = static_cast<uint8_t>((timestamp >> 8) & 0xFF);
    dst[7]  = static_cast<uint8_t>(timestamp & 0xFF);
    dst[8]  = static_cast<uint8_t>((ssrc >> 24) & 0xFF);
    dst[9]  = static_cast<uint8_t>((ssrc >> 16) & 0xFF);
    dst[10] = static_cast<uint8_t>((ssrc >> 8) & 0xFF);
    dst[11] = static_cast<uint8_t>(ssrc & 0xFF);
}

} // namespace

uint32_t generateRandomSsrc() {
    uint32_t v = 0;
#ifdef ARDUINO
    v = esp_random();
#else
    std::random_device rd;
    v = rd();
#endif
    return (v == 0) ? 0x56415558U : v;
}

double processPcm1808I2s32(const int32_t* i2s_stereo_words,
                           size_t frames_per_ch,
                           int out_channels,
                           int input_gain_db,
                           int16_t* out_pcm) {
    if (!i2s_stereo_words || !out_pcm || frames_per_ch == 0) return -90.0;

    const int64_t gain_q16 = gainDbToQ16(input_gain_db);
    float sum_sq = 0.0f;
    size_t sample_count = 0;
    constexpr float kInv32768 = 1.0f / 32768.0f;

    for (size_t i = 0; i < frames_per_ch; ++i) {
        int64_t l = static_cast<int64_t>(i2s_stereo_words[i * 2] >> 16);
        int64_t r = static_cast<int64_t>(i2s_stereo_words[i * 2 + 1] >> 16);
        if (gain_q16 != 65536) {
            l = (l * gain_q16) >> 16;
            r = (r * gain_q16) >> 16;
        }

        if (out_channels == 1) {
            int64_t m = std::clamp<int64_t>((l + r) / 2, -32768LL, 32767LL);
            out_pcm[i] = static_cast<int16_t>(m);
            float fm = static_cast<float>(m) * kInv32768;
            sum_sq += fm * fm;
            ++sample_count;
        } else {
            l = std::clamp<int64_t>(l, -32768LL, 32767LL);
            r = std::clamp<int64_t>(r, -32768LL, 32767LL);
            out_pcm[i * 2]     = static_cast<int16_t>(l);
            out_pcm[i * 2 + 1] = static_cast<int16_t>(r);
            float fl = static_cast<float>(l) * kInv32768;
            float fr = static_cast<float>(r) * kInv32768;
            sum_sq += fl * fl + fr * fr;
            sample_count += 2;
        }
    }

    if (sample_count == 0) return -90.0;
    float rms = std::sqrt(sum_sq / static_cast<float>(sample_count));
    if (rms < 1e-5f) return -90.0;
    return std::max(-90.0, 20.0 * std::log10(static_cast<double>(rms)));
}

double measurePcm1808I2s32Db(const int32_t* i2s_stereo_words,
                             size_t frames_per_ch,
                             int input_gain_db) {
    if (!i2s_stereo_words || frames_per_ch == 0) return -90.0;
    const int64_t gain_q16 = gainDbToQ16(input_gain_db);
    float sum_sq = 0.0f;
    constexpr float kInv2e31 = 1.0f / 2147483648.0f;
    for (size_t i = 0; i < frames_per_ch * 2; ++i) {
        int64_t s = static_cast<int64_t>(i2s_stereo_words[i]);
        if (gain_q16 != 65536) s = (s * gain_q16) >> 16;
        s = std::clamp<int64_t>(s, -2147483648LL, 2147483647LL);
        float norm = static_cast<float>(s) * kInv2e31;
        sum_sq += norm * norm;
    }
    float rms = std::sqrt(sum_sq / static_cast<float>(frames_per_ch * 2));
    if (rms < 1e-5f) return -90.0;
    return std::max(-90.0, 20.0 * std::log10(static_cast<double>(rms)));
}

std::vector<uint8_t> wrapRtpPayloadPacket(uint8_t payload_type,
                                            uint16_t seq,
                                            uint32_t timestamp,
                                            uint32_t ssrc,
                                            const uint8_t* payload,
                                            size_t payload_len) {
    if (!payload || payload_len == 0) return {};
    std::vector<uint8_t> pkt(12 + payload_len);
    writeRtpHeader(pkt.data(), payload_type, seq, timestamp, ssrc);
    std::memcpy(pkt.data() + 12, payload, payload_len);
    return pkt;
}

std::vector<uint8_t> wrapRtpOpusPacket(uint16_t seq,
                                         uint32_t timestamp,
                                         uint32_t ssrc,
                                         const uint8_t* opus_payload,
                                         size_t opus_len) {
    return wrapRtpPayloadPacket(DEFAULT_PAYLOAD_TYPE, seq, timestamp, ssrc, opus_payload, opus_len);
}

OpusRtpTx::~OpusRtpTx() {
    destroy();
}

bool OpusRtpTx::init(int channels, int bitrate_kbps, int complexity, AudioCodec codec, uint32_t ssrc) {
    int ch = (channels == 1) ? 1 : 2;
    int clamped_br = std::clamp(bitrate_kbps, 32, 160);
    int clamped_cpx = std::clamp(complexity, 0, 1);
    OpusEncoder* enc = nullptr;
    if (codec == AudioCodec::OPUS) {
        int err = 0;
        enc = opus_encoder_create(DEFAULT_SAMPLE_RATE, ch, OPUS_APPLICATION_AUDIO, &err);
        if (err != OPUS_OK || !enc) return false;
        opus_encoder_ctl(enc, OPUS_SET_BITRATE(clamped_br * 1000));
        opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(clamped_cpx));
        opus_encoder_ctl(enc, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));
        opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
        opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(5));
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (enc_) opus_encoder_destroy(enc_);
    enc_ = enc;
    codec_ = codec;
    channels_ = ch;
    bitrate_kbps_ = clamped_br;
    complexity_ = clamped_cpx;
    seq_ = 1;
    timestamp_ = 0;
    ssrc_ = ssrc;
    tx_packets_.store(0);
    return true;
}

bool OpusRtpTx::resetSessionState(int channels, int bitrate_kbps, int complexity, AudioCodec codec, uint32_t ssrc) {
    int ch = (channels == 1) ? 1 : 2;
    int clamped_br = std::clamp(bitrate_kbps, 32, 160);
    int clamped_cpx = std::clamp(complexity, 0, 1);
    {
        std::lock_guard<std::mutex> lk(mu_);
        bool same_opus = (codec == AudioCodec::OPUS && enc_ != nullptr &&
                          bitrate_kbps_ == clamped_br && complexity_ == clamped_cpx);
        bool same_pcm = (codec != AudioCodec::OPUS);
        if (codec_ == codec && channels_ == ch && (same_opus || same_pcm)) {
            if (enc_) {
                opus_encoder_ctl(enc_, OPUS_RESET_STATE);
            }
            seq_ = 1;
            timestamp_ = 0;
            ssrc_ = ssrc;
            tx_packets_.store(0);
            return true;
        }
    }
    return init(channels, bitrate_kbps, complexity, codec, ssrc);
}

void OpusRtpTx::destroy() {
    std::lock_guard<std::mutex> lk(mu_);
    if (enc_) {
        opus_encoder_destroy(enc_);
        enc_ = nullptr;
    }
}

AudioCodec OpusRtpTx::codec() const {
    std::lock_guard<std::mutex> lk(mu_);
    return codec_;
}

int OpusRtpTx::channels() const {
    std::lock_guard<std::mutex> lk(mu_);
    return channels_;
}

uint16_t OpusRtpTx::nextSeq() const {
    std::lock_guard<std::mutex> lk(mu_);
    return seq_;
}

uint32_t OpusRtpTx::nextTimestamp() const {
    std::lock_guard<std::mutex> lk(mu_);
    return timestamp_;
}

size_t OpusRtpTx::encodeFrameToRtpInto(const int16_t* pcm, size_t frames_per_ch,
                                       uint8_t* out_rtp, size_t max_out_len) {
    if (!pcm || !out_rtp || max_out_len < 12 + 1275 || frames_per_ch != DEFAULT_FRAME_SAMPLES) return 0;

    std::lock_guard<std::mutex> lk(mu_);
    if (codec_ != AudioCodec::OPUS || !enc_) return 0;

    int encoded = opus_encode(enc_, pcm, static_cast<int>(frames_per_ch),
                              out_rtp + 12, static_cast<opus_int32>(std::min<size_t>(1275, max_out_len - 12)));
    if (encoded <= 0) return 0;

    writeRtpHeader(out_rtp, DEFAULT_PAYLOAD_TYPE, seq_, timestamp_, ssrc_);
    ++seq_;
    timestamp_ += DEFAULT_FRAME_SAMPLES;
    tx_packets_.fetch_add(1);
    return 12 + static_cast<size_t>(encoded);
}

std::vector<uint8_t> OpusRtpTx::encodeFrameToRtp(const int16_t* pcm, size_t frames_per_ch) {
    uint8_t buf[1536];
    size_t n = encodeFrameToRtpInto(pcm, frames_per_ch, buf, sizeof(buf));
    if (n == 0) return {};
    return std::vector<uint8_t>(buf, buf + n);
}

size_t OpusRtpTx::encodeRawI2s32ToPcmRtpInto(const int32_t* i2s_stereo_words,
                                             size_t frames_per_ch,
                                             int input_gain_db,
                                             uint8_t* out_rtp, size_t max_out_len) {
    if (!i2s_stereo_words || !out_rtp ||
        (frames_per_ch != PCM_FRAME_SAMPLES && frames_per_ch != ULL_PCM_FRAME_SAMPLES)) {
        return 0;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (codec_ != AudioCodec::PCM16 && codec_ != AudioCodec::PCM24) return 0;

    const int64_t gain_q16 = gainDbToQ16(input_gain_db);
    uint8_t* payload = out_rtp + 12;

    if (codec_ == AudioCodec::PCM24) {
        size_t pay_len = frames_per_ch * static_cast<size_t>(channels_) * 3;
        if (max_out_len < 12 + pay_len) return 0;
        auto packSample24 = [&](size_t idx, int32_t s24) {
            payload[idx * 3]     = static_cast<uint8_t>((s24 >> 16) & 0xFF);
            payload[idx * 3 + 1] = static_cast<uint8_t>((s24 >> 8) & 0xFF);
            payload[idx * 3 + 2] = static_cast<uint8_t>(s24 & 0xFF);
        };
        for (size_t i = 0; i < frames_per_ch; ++i) {
            int64_t l24 = static_cast<int64_t>(i2s_stereo_words[i * 2] >> 8);
            int64_t r24 = static_cast<int64_t>(i2s_stereo_words[i * 2 + 1] >> 8);
            if (gain_q16 != 65536) {
                l24 = std::clamp<int64_t>((l24 * gain_q16) >> 16, -8388608LL, 8388607LL);
                r24 = std::clamp<int64_t>((r24 * gain_q16) >> 16, -8388608LL, 8388607LL);
            }
            if (channels_ == 1) {
                packSample24(i, static_cast<int32_t>((l24 + r24) / 2));
            } else {
                packSample24(i * 2, static_cast<int32_t>(l24));
                packSample24(i * 2 + 1, static_cast<int32_t>(r24));
            }
        }
        writeRtpHeader(out_rtp, PAYLOAD_TYPE_PCM24, seq_, timestamp_, ssrc_);
        ++seq_;
        timestamp_ += static_cast<uint32_t>(frames_per_ch);
        tx_packets_.fetch_add(1);
        return 12 + pay_len;
    }

    // PCM16 (L16 big-endian)
    size_t pay_len = frames_per_ch * static_cast<size_t>(channels_) * 2;
    if (max_out_len < 12 + pay_len) return 0;
    auto packSample16 = [&](size_t idx, int16_t s16) {
        payload[idx * 2]     = static_cast<uint8_t>((static_cast<uint16_t>(s16) >> 8) & 0xFF);
        payload[idx * 2 + 1] = static_cast<uint8_t>(static_cast<uint16_t>(s16) & 0xFF);
    };
    for (size_t i = 0; i < frames_per_ch; ++i) {
        int64_t l = static_cast<int64_t>(i2s_stereo_words[i * 2] >> 16);
        int64_t r = static_cast<int64_t>(i2s_stereo_words[i * 2 + 1] >> 16);
        if (gain_q16 != 65536) {
            l = (l * gain_q16) >> 16;
            r = (r * gain_q16) >> 16;
        }
        if (channels_ == 1) {
            packSample16(i, static_cast<int16_t>(std::clamp<int64_t>((l + r) / 2, -32768LL, 32767LL)));
        } else {
            packSample16(i * 2, static_cast<int16_t>(std::clamp<int64_t>(l, -32768LL, 32767LL)));
            packSample16(i * 2 + 1, static_cast<int16_t>(std::clamp<int64_t>(r, -32768LL, 32767LL)));
        }
    }
    writeRtpHeader(out_rtp, PAYLOAD_TYPE_PCM16, seq_, timestamp_, ssrc_);
    ++seq_;
    timestamp_ += static_cast<uint32_t>(frames_per_ch);
    tx_packets_.fetch_add(1);
    return 12 + pay_len;
}

std::vector<uint8_t> OpusRtpTx::encodeRawI2s32ToPcmRtp(const int32_t* i2s_stereo_words,
                                                       size_t frames_per_ch,
                                                       int input_gain_db) {
    uint8_t buf[1536];
    size_t n = encodeRawI2s32ToPcmRtpInto(i2s_stereo_words, frames_per_ch, input_gain_db, buf, sizeof(buf));
    if (n == 0) return {};
    return std::vector<uint8_t>(buf, buf + n);
}

} // namespace virtualaux
