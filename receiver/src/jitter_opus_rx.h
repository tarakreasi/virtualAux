#pragma once

#include "control_http.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

struct OpusDecoder;

namespace virtualaux {

struct RtpPacketView {
    uint8_t  payload_type = 0;
    uint16_t seq = 0;
    uint32_t timestamp = 0;
    uint32_t ssrc = 0;
    const uint8_t* payload = nullptr;
    size_t   payload_len = 0;
};

bool parseRtpPacket(const uint8_t* data, size_t len, RtpPacketView& out);
double scaleAndMeasureDb(int16_t* pcm, size_t total_samples, double gain);
double scaleAndMeasureDb32(int32_t* pcm_msb32, size_t total_samples, double gain);

class JitterOpusRx {
public:
    explicit JitterOpusRx(int target_jitter_ms = DEFAULT_JITTER_MS);
    ~JitterOpusRx();

    JitterOpusRx(const JitterOpusRx&) = delete;
    JitterOpusRx& operator=(const JitterOpusRx&) = delete;

    bool startSession(int channels, uint32_t sample_rate, AudioCodec codec = AudioCodec::OPUS,
                      bool ultra_low_latency = false, const std::string& expected_sender_ip = "",
                      uint32_t expected_ssrc = 0);
    void stopSession();
    void setVolume(int volume, bool muted);
    void setTargetJitterMs(int jitter_ms);

    // Push raw UDP RTP packet into the jitter buffer (validates locked source IP & SSRC)
    bool pushRtpPacket(const uint8_t* data, size_t len, int64_t now_ms, const std::string& remote_ip = "");

    // Pop and decode one frame into 16-bit PCM (960/ch Opus, 240/ch PCM)
    int decodeNextFrame(int16_t* out_pcm, size_t max_samples, bool upmix_mono_to_stereo = false);

    // Pop and decode one frame into stereo 32-bit MSB-aligned I2S frames (preserves full 24-bit PCM24)
    int decodeNextFrame32(int32_t* out_stereo_i2s32, size_t max_frames_per_ch);

    ReceiverStatsSnapshot stats() const;
    int activeChannels() const;
    AudioCodec activeCodec() const;
    bool isUltraLowLatency() const;
    size_t frameSamples() const;

private:
    struct Slot {
        bool occupied = false;
        uint16_t seq = 0;
        size_t len = 0;
        uint8_t data[1536] = {};
    };

    static constexpr size_t kRingCapacity = 32;

    uint8_t expectedPayloadTypeLocked() const;
    int targetPrebufferFramesLocked() const;
    size_t frameSamplesLocked() const;

    // Lock order: dec_mu_ ALWAYS acquired before mu_ (never reverse).
    // dec_mu_ protects OpusDecoder* lifetime so decodeNextFrame32 runs lock-free wrt pushRtpPacket.
    mutable std::mutex dec_mu_;
    mutable std::mutex mu_;
    OpusDecoder* dec_ = nullptr;
    AudioCodec codec_ = AudioCodec::OPUS;
    bool ull_ = false;
    int channels_ = 2;
    uint32_t sample_rate_ = DEFAULT_SAMPLE_RATE;
    int target_jitter_ms_ = DEFAULT_JITTER_MS;

    bool active_ = false;
    bool started_ = false;
    bool need_fade_in_ = false;
    uint16_t next_seq_ = 0;
    int consecutive_plc_ = 0;
    std::string expected_sender_ip_;
    bool has_locked_ssrc_ = false;
    uint32_t locked_ssrc_ = 0;
    Slot slots_[kRingCapacity];
    // Protected by dec_mu_: keeps 5.4 KB off Core 1 audio task stack during Opus VAR_ARRAYS decode
    uint8_t decode_pkt_buf_[1536] = {};
    int16_t decode_tmp16_[DEFAULT_FRAME_SAMPLES * 2] = {};

    std::atomic<int> volume_{80};
    std::atomic<bool> muted_{false};
    std::atomic<uint64_t> rx_packets_{0};
    std::atomic<uint64_t> underruns_{0};
    std::atomic<int64_t> last_rtp_ms_{0};
    std::atomic<int> level_db_x100_{-9000};
    double jitter_ewma_ms_ = 0.0;
    int64_t last_arrival_ms_ = 0;
};

} // namespace virtualaux
