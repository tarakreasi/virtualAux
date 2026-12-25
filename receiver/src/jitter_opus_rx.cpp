#include "jitter_opus_rx.h"

#include <opus/opus.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace virtualaux {

namespace {

inline uint16_t readBE16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t readBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline int32_t readSignedBE24ToMsb32(const uint8_t* p) {
    // Sign-extend 24-bit big-endian sample and place MSB-aligned in 32-bit I2S slot (bits 31..8)
    int32_t s24 = (static_cast<int32_t>(p[0]) << 16) |
                  (static_cast<int32_t>(p[1]) << 8) |
                  static_cast<int32_t>(p[2]);
    if (s24 & 0x800000) s24 |= static_cast<int32_t>(0xFF000000U);
    return s24 << 8;
}

inline int16_t seqDiff(uint16_t a, uint16_t b) {
    return static_cast<int16_t>(a - b);
}

} // namespace

bool parseRtpPacket(const uint8_t* data, size_t len, RtpPacketView& out) {
    if (!data || len < 12) return false;
    uint8_t ver = (data[0] >> 6) & 0x03;
    if (ver != 2) return false;
    bool padding = (data[0] & 0x20) != 0;
    bool ext = (data[0] & 0x10) != 0;
    uint8_t cc = data[0] & 0x0F;

    size_t offset = 12 + static_cast<size_t>(cc) * 4;
    if (len < offset) return false;

    if (ext) {
        if (len < offset + 4) return false;
        uint16_t ext_words = readBE16(data + offset + 2);
        offset += 4 + static_cast<size_t>(ext_words) * 4;
        if (len < offset) return false;
    }

    size_t end = len;
    if (padding) {
        uint8_t pad = data[len - 1];
        if (pad == 0 || pad > (len - offset)) return false;
        end -= pad;
    }
    if (end <= offset) return false;

    out.payload_type = data[1] & 0x7F;
    out.seq          = readBE16(data + 2);
    out.timestamp    = readBE32(data + 4);
    out.ssrc         = readBE32(data + 8);
    out.payload      = data + offset;
    out.payload_len  = end - offset;
    return true;
}

double scaleAndMeasureDb(int16_t* pcm, size_t total_samples, double gain) {
    if (!pcm || total_samples == 0) return -90.0;
    const int64_t gain_q16 = std::llround(std::max(0.0, gain) * 65536.0);
    float sum_sq = 0.0f;
    for (size_t i = 0; i < total_samples; ++i) {
        int64_t v = (static_cast<int64_t>(pcm[i]) * gain_q16) >> 16;
        if (v > 32767) v = 32767;
        else if (v < -32768) v = -32768;
        pcm[i] = static_cast<int16_t>(v);
        float f = static_cast<float>(v) * (1.0f / 32768.0f);
        sum_sq += f * f;
    }
    float rms = std::sqrt(sum_sq / static_cast<float>(total_samples));
    if (rms < 1e-5f) return -90.0;
    double db = 20.0 * std::log10(static_cast<double>(rms));
    return std::max(db, -90.0);
}

double scaleAndMeasureDb32(int32_t* pcm_msb32, size_t total_samples, double gain) {
    if (!pcm_msb32 || total_samples == 0) return -90.0;
    // Fixed-point Q16 gain keeps 100% volume bit-exact for 24-bit PCM and avoids slow software double math on ESP32-S3
    const int64_t gain_q16 = std::llround(std::max(0.0, gain) * 65536.0);
    float sum_sq = 0.0f;
    constexpr float kInv2e31 = 1.0f / 2147483648.0f;
    for (size_t i = 0; i < total_samples; ++i) {
        int64_t scaled = (gain_q16 == 65536)
                             ? static_cast<int64_t>(pcm_msb32[i])
                             : ((static_cast<int64_t>(pcm_msb32[i]) * gain_q16) >> 16);
        if (scaled > 2147483647LL) scaled = 2147483647LL;
        else if (scaled < -2147483648LL) scaled = -2147483648LL;
        pcm_msb32[i] = static_cast<int32_t>(scaled);
        float norm = static_cast<float>(scaled) * kInv2e31;
        sum_sq += norm * norm;
    }
    float rms = std::sqrt(sum_sq / static_cast<float>(total_samples));
    if (rms < 1e-5f) return -90.0;
    double db = 20.0 * std::log10(static_cast<double>(rms));
    return std::max(db, -90.0);
}

JitterOpusRx::JitterOpusRx(int target_jitter_ms) {
    setTargetJitterMs(target_jitter_ms);
}

JitterOpusRx::~JitterOpusRx() {
    stopSession();
}

void JitterOpusRx::setTargetJitterMs(int jitter_ms) {
    std::lock_guard<std::mutex> lk(mu_);
    target_jitter_ms_ = std::clamp(jitter_ms, 20, 200);
}

void JitterOpusRx::setVolume(int volume, bool muted) {
    volume_.store(std::clamp(volume, 0, 100));
    muted_.store(muted);
}

uint8_t JitterOpusRx::expectedPayloadTypeLocked() const {
    switch (codec_) {
        case AudioCodec::PCM16: return PAYLOAD_TYPE_PCM16;
        case AudioCodec::PCM24: return PAYLOAD_TYPE_PCM24;
        case AudioCodec::OPUS:
        default: return DEFAULT_PAYLOAD_TYPE;
    }
}

int JitterOpusRx::targetPrebufferFramesLocked() const {
    if (codec_ == AudioCodec::OPUS) {
        return std::max(1, (target_jitter_ms_ + 19) / 20);
    }
    if (ull_) {
        return 2; // 2 x 2.0ms (4ms) cushion for jitter-free direct cable PCM
    }
    return std::clamp((target_jitter_ms_ + 4) / 10, 2, 8);
}

size_t JitterOpusRx::frameSamplesLocked() const {
    if (codec_ == AudioCodec::OPUS) return DEFAULT_FRAME_SAMPLES;
    return ull_ ? ULL_PCM_FRAME_SAMPLES : PCM_FRAME_SAMPLES;
}

bool JitterOpusRx::startSession(int channels, uint32_t sample_rate, AudioCodec codec,
                                bool ultra_low_latency, const std::string& expected_sender_ip,
                                uint32_t expected_ssrc) {
    stopSession();

    int ch = (channels == 1) ? 1 : 2;
    bool use_ull = (codec != AudioCodec::OPUS) && ultra_low_latency;
    OpusDecoder* dec = nullptr;
    if (codec == AudioCodec::OPUS) {
        int err = 0;
        dec = opus_decoder_create(static_cast<opus_int32>(sample_rate), ch, &err);
        if (err != OPUS_OK || !dec) {
            return false;
        }
    }

    std::lock_guard<std::mutex> dlk(dec_mu_);
    std::lock_guard<std::mutex> lk(mu_);
    dec_ = dec;
    codec_ = codec;
    ull_ = use_ull;
    channels_ = ch;
    sample_rate_ = sample_rate;
    active_ = true;
    started_ = false;
    need_fade_in_ = true;
    next_seq_ = 0;
    consecutive_plc_ = 0;
    expected_sender_ip_ = expected_sender_ip;
    has_locked_ssrc_ = (expected_ssrc != 0);
    locked_ssrc_ = expected_ssrc;
    last_arrival_ms_ = 0;
    jitter_ewma_ms_ = 0.0;
    for (auto& s : slots_) {
        s.occupied = false;
        s.len = 0;
    }
    rx_packets_.store(0);
    underruns_.store(0);
    last_rtp_ms_.store(0);
    level_db_x100_.store(-9000);
    return true;
}

void JitterOpusRx::stopSession() {
    std::lock_guard<std::mutex> dlk(dec_mu_);
    std::lock_guard<std::mutex> lk(mu_);
    active_ = false;
    started_ = false;
    if (dec_) {
        opus_decoder_destroy(dec_);
        dec_ = nullptr;
    }
    for (auto& s : slots_) {
        s.occupied = false;
        s.len = 0;
    }
    level_db_x100_.store(-9000);
}

bool JitterOpusRx::pushRtpPacket(const uint8_t* data, size_t len, int64_t now_ms,
                                 const std::string& remote_ip) {
    RtpPacketView rtp;
    if (!parseRtpPacket(data, len, rtp)) return false;

    std::lock_guard<std::mutex> lk(mu_);
    if (!active_) return false;
    if (rtp.payload_type != expectedPayloadTypeLocked()) return false;
    // Anti-sabotage: reject RTP packets from unauthorized source IPs or rogue SSRCs
    if (!expected_sender_ip_.empty() && !remote_ip.empty() && remote_ip != expected_sender_ip_) {
        return false;
    }
    if (!has_locked_ssrc_) {
        has_locked_ssrc_ = true;
        locked_ssrc_ = rtp.ssrc;
    } else if (rtp.ssrc != locked_ssrc_) {
        return false;
    }

    double nominal_ms = (codec_ == AudioCodec::OPUS) ? 20.0 : (ull_ ? 2.0 : 5.0);
    if (last_arrival_ms_ > 0 && now_ms >= last_arrival_ms_) {
        double dt = static_cast<double>(now_ms - last_arrival_ms_);
        double err_ms = std::abs(dt - nominal_ms);
        jitter_ewma_ms_ = jitter_ewma_ms_ * 0.875 + err_ms * 0.125;
    }
    last_arrival_ms_ = now_ms;
    last_rtp_ms_.store(now_ms);
    rx_packets_.fetch_add(1);

    if (!started_) {
        bool any = false;
        for (const auto& s : slots_) {
            if (s.occupied) { any = true; break; }
        }
        if (!any) next_seq_ = rtp.seq;
    }

    int16_t delta = seqDiff(rtp.seq, next_seq_);
    if (delta < -8 || delta >= 24) {
        for (auto& s : slots_) {
            s.occupied = false;
            s.len = 0;
        }
        next_seq_ = rtp.seq;
        need_fade_in_ = true;
    } else if (delta < 0) {
        return false;
    }

    Slot& slot = slots_[rtp.seq % kRingCapacity];
    size_t copy_len = std::min(rtp.payload_len, sizeof(slot.data));
    slot.seq = rtp.seq;
    slot.len = copy_len;
    std::memcpy(slot.data, rtp.payload, copy_len);
    slot.occupied = true;

    int buffered = 0;
    for (const auto& s : slots_) {
        if (s.occupied && seqDiff(s.seq, next_seq_) >= 0) ++buffered;
    }
    if (!started_) {
        if (buffered >= targetPrebufferFramesLocked()) {
            started_ = true;
        }
    } else {
        // Gentle 24/7 crystal clock-drift guard: if sender runs slightly faster than receiver,
        // slip 1 oldest frame cleanly with fade-in instead of letting latency creep to a full ring wipe.
        int high_water = std::max(targetPrebufferFramesLocked() + 6, 12);
        if (buffered >= high_water) {
            slots_[next_seq_ % kRingCapacity].occupied = false;
            slots_[next_seq_ % kRingCapacity].len = 0;
            next_seq_ = static_cast<uint16_t>(next_seq_ + 1);
            need_fade_in_ = true;
        }
    }
    return true;
}

int JitterOpusRx::decodeNextFrame32(int32_t* out_stereo_i2s32, size_t max_frames_per_ch) {
    if (!out_stereo_i2s32) return 0;

    std::lock_guard<std::mutex> dlk(dec_mu_);

    size_t pkt_len = 0;
    bool has_pkt = false;
    bool do_fade = false;
    int ch = 2;
    int frame_samples = static_cast<int>(DEFAULT_FRAME_SAMPLES);
    int plc_streak = 0;
    AudioCodec codec = AudioCodec::OPUS;

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!active_ || !started_) return 0;

        frame_samples = static_cast<int>(frameSamplesLocked());
        if (max_frames_per_ch < static_cast<size_t>(frame_samples)) return 0;

        Slot& slot = slots_[next_seq_ % kRingCapacity];
        has_pkt = (slot.occupied && slot.seq == next_seq_);
        if (has_pkt) {
            pkt_len = std::min(slot.len, sizeof(decode_pkt_buf_));
            std::memcpy(decode_pkt_buf_, slot.data, pkt_len);
            slot.occupied = false;
            slot.len = 0;
            if (consecutive_plc_ > 3) {
                need_fade_in_ = true;
            }
            consecutive_plc_ = 0;
            next_seq_ = static_cast<uint16_t>(next_seq_ + 1);
        } else {
            ++consecutive_plc_;
            underruns_.fetch_add(1);
            // Only skip next_seq_ if a newer packet is actually queued ahead (real wire drop),
            // preventing clock drift / thread jitter from burning upcoming sequence numbers.
            for (const auto& s : slots_) {
                if (s.occupied && seqDiff(s.seq, next_seq_) > 0) {
                    next_seq_ = static_cast<uint16_t>(next_seq_ + 1);
                    break;
                }
            }
        }
        plc_streak = consecutive_plc_;
        do_fade = need_fade_in_;
        need_fade_in_ = false;
        ch = channels_;
        codec = codec_;
    }
    // mu_ is released here: Core 0 UDP RTP ingestion runs unblocked during Opus decode + DSP!

    int out_frames = frame_samples;
    if (codec == AudioCodec::OPUS) {
        if (!dec_) return 0;
        int decoded = 0;
        if (has_pkt) {
            decoded = opus_decode(dec_, decode_pkt_buf_, static_cast<opus_int32>(pkt_len), decode_tmp16_, DEFAULT_FRAME_SAMPLES, 0);
        } else if (plc_streak <= 3) {
            decoded = opus_decode(dec_, nullptr, 0, decode_tmp16_, DEFAULT_FRAME_SAMPLES, 0);
        } else {
            std::memset(out_stereo_i2s32, 0, static_cast<size_t>(DEFAULT_FRAME_SAMPLES) * 2 * sizeof(int32_t));
            level_db_x100_.store(-9000);
            return DEFAULT_FRAME_SAMPLES;
        }
        if (decoded <= 0) return 0;
        if (decoded > static_cast<int>(max_frames_per_ch)) decoded = static_cast<int>(max_frames_per_ch);
        for (int i = 0; i < decoded; ++i) {
            int32_t l = static_cast<int32_t>(decode_tmp16_[ch == 1 ? i : i * 2]) << 16;
            int32_t r = static_cast<int32_t>(decode_tmp16_[ch == 1 ? i : i * 2 + 1]) << 16;
            out_stereo_i2s32[i * 2] = l;
            out_stereo_i2s32[i * 2 + 1] = r;
        }
        out_frames = decoded;
    } else if (codec == AudioCodec::PCM16) {
        size_t expected = static_cast<size_t>(frame_samples) * ch * 2;
        if (!has_pkt || pkt_len < expected) {
            std::memset(out_stereo_i2s32, 0, static_cast<size_t>(frame_samples) * 2 * sizeof(int32_t));
            if (plc_streak > 3) level_db_x100_.store(-9000);
            return frame_samples;
        }
        for (int i = 0; i < frame_samples; ++i) {
            size_t base = static_cast<size_t>(i) * ch * 2;
            int16_t s16l = static_cast<int16_t>(readBE16(decode_pkt_buf_ + base));
            int16_t s16r = (ch == 1) ? s16l : static_cast<int16_t>(readBE16(decode_pkt_buf_ + base + 2));
            out_stereo_i2s32[i * 2]     = static_cast<int32_t>(s16l) << 16;
            out_stereo_i2s32[i * 2 + 1] = static_cast<int32_t>(s16r) << 16;
        }
    } else { // AudioCodec::PCM24 (bit-exact L24 packed big-endian)
        size_t expected = static_cast<size_t>(frame_samples) * ch * 3;
        if (!has_pkt || pkt_len < expected) {
            std::memset(out_stereo_i2s32, 0, static_cast<size_t>(frame_samples) * 2 * sizeof(int32_t));
            if (plc_streak > 3) level_db_x100_.store(-9000);
            return frame_samples;
        }
        for (int i = 0; i < frame_samples; ++i) {
            size_t base = static_cast<size_t>(i) * ch * 3;
            int32_t l32 = readSignedBE24ToMsb32(decode_pkt_buf_ + base);
            int32_t r32 = (ch == 1) ? l32 : readSignedBE24ToMsb32(decode_pkt_buf_ + base + 3);
            out_stereo_i2s32[i * 2]     = l32;
            out_stereo_i2s32[i * 2 + 1] = r32;
        }
    }

    if (do_fade) {
        int ramp = std::min(out_frames, 240);
        for (int i = 0; i < ramp; ++i) {
            float f = static_cast<float>(i + 1) / static_cast<float>(ramp);
            out_stereo_i2s32[i * 2]     = static_cast<int32_t>(static_cast<float>(out_stereo_i2s32[i * 2]) * f);
            out_stereo_i2s32[i * 2 + 1] = static_cast<int32_t>(static_cast<float>(out_stereo_i2s32[i * 2 + 1]) * f);
        }
    }

    double gain = muted_.load() ? 0.0 : (static_cast<double>(volume_.load()) / 100.0);
    double db = scaleAndMeasureDb32(out_stereo_i2s32, static_cast<size_t>(out_frames) * 2, gain);
    level_db_x100_.store(static_cast<int>(std::lround(db * 100.0)));
    return out_frames;
}

int JitterOpusRx::decodeNextFrame(int16_t* out_pcm, size_t max_samples, bool upmix_mono_to_stereo) {
    if (!out_pcm) return 0;
    int ch = activeChannels();
    int32_t tmp32[DEFAULT_FRAME_SAMPLES * 2];
    int frames = decodeNextFrame32(tmp32, DEFAULT_FRAME_SAMPLES);
    if (frames <= 0) return 0;

    bool stereo_out = upmix_mono_to_stereo || (ch == 2);
    size_t req = static_cast<size_t>(frames) * (stereo_out ? 2 : 1);
    if (max_samples < req) return 0;

    for (int i = 0; i < frames; ++i) {
        if (stereo_out) {
            out_pcm[i * 2]     = static_cast<int16_t>(tmp32[i * 2] >> 16);
            out_pcm[i * 2 + 1] = static_cast<int16_t>(tmp32[i * 2 + 1] >> 16);
        } else {
            out_pcm[i] = static_cast<int16_t>(tmp32[i * 2] >> 16);
        }
    }
    return frames;
}

ReceiverStatsSnapshot JitterOpusRx::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    ReceiverStatsSnapshot s;
    s.level_db   = static_cast<double>(level_db_x100_.load()) / 100.0;
    s.jitter_ms  = jitter_ewma_ms_;
    s.underruns  = underruns_.load();
    s.rx_packets = rx_packets_.load();
    s.last_rtp_ms = last_rtp_ms_.load();
    return s;
}

int JitterOpusRx::activeChannels() const {
    std::lock_guard<std::mutex> lk(mu_);
    return channels_;
}

AudioCodec JitterOpusRx::activeCodec() const {
    std::lock_guard<std::mutex> lk(mu_);
    return codec_;
}

bool JitterOpusRx::isUltraLowLatency() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ull_;
}

size_t JitterOpusRx::frameSamples() const {
    std::lock_guard<std::mutex> lk(mu_);
    return frameSamplesLocked();
}

} // namespace virtualaux
