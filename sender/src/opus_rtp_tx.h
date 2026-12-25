#pragma once

#include "config.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct OpusEncoder;

namespace virtualaux {

// Converts 32-bit MSB-aligned signed I2S stereo words (from PCM1808) to 16-bit PCM
// with gain adjustment, optional stereo->mono downmix, and RMS dBFS estimation.
double processPcm1808I2s32(const int32_t* i2s_stereo_words,
                           size_t frames_per_ch,
                           int out_channels,
                           int input_gain_db,
                           int16_t* out_pcm);

// Measures RMS dBFS of 32-bit MSB-aligned PCM1808 I2S words directly without 16-bit truncation.
double measurePcm1808I2s32Db(const int32_t* i2s_stereo_words,
                             size_t frames_per_ch,
                             int input_gain_db);

// Builds a standard 12-byte RFC 3550 RTP packet with arbitrary dynamic PT wrapping a payload.
std::vector<uint8_t> wrapRtpPayloadPacket(uint8_t payload_type,
                                            uint16_t seq,
                                            uint32_t timestamp,
                                            uint32_t ssrc,
                                            const uint8_t* payload,
                                            size_t payload_len);

std::vector<uint8_t> wrapRtpOpusPacket(uint16_t seq,
                                         uint32_t timestamp,
                                         uint32_t ssrc,
                                         const uint8_t* opus_payload,
                                         size_t opus_len);

// Generate a non-zero randomized RTP SSRC per session (hardware TRNG on ESP32-S3)
uint32_t generateRandomSsrc();

class OpusRtpTx {
public:
    OpusRtpTx() = default;
    ~OpusRtpTx();

    OpusRtpTx(const OpusRtpTx&) = delete;
    OpusRtpTx& operator=(const OpusRtpTx&) = delete;

    bool init(int channels, int bitrate_kbps, int complexity = 1,
              AudioCodec codec = AudioCodec::OPUS, uint32_t ssrc = 0x56415558);
    // Reuses existing OpusEncoder state across reconnects via OPUS_RESET_STATE when params match.
    bool resetSessionState(int channels, int bitrate_kbps, int complexity = 1,
                           AudioCodec codec = AudioCodec::OPUS, uint32_t ssrc = 0x56415558);
    void destroy();

    // Zero-allocation hot-path encoders (write directly into caller stack buffer; returns RTP byte count)
    size_t encodeFrameToRtpInto(const int16_t* pcm, size_t frames_per_ch,
                                uint8_t* out_rtp, size_t max_out_len);
    size_t encodeRawI2s32ToPcmRtpInto(const int32_t* i2s_stereo_words,
                                      size_t frames_per_ch,
                                      int input_gain_db,
                                      uint8_t* out_rtp, size_t max_out_len);

    // Convenience allocating wrappers (for host tests & tools)
    std::vector<uint8_t> encodeFrameToRtp(const int16_t* pcm, size_t frames_per_ch);
    std::vector<uint8_t> encodeRawI2s32ToPcmRtp(const int32_t* i2s_stereo_words,
                                                size_t frames_per_ch,
                                                int input_gain_db);

    AudioCodec codec() const;
    int channels() const;
    uint16_t nextSeq() const;
    uint32_t nextTimestamp() const;
    uint64_t txPackets() const { return tx_packets_.load(); }

private:
    mutable std::mutex mu_;
    OpusEncoder* enc_ = nullptr;
    AudioCodec codec_ = AudioCodec::OPUS;
    int channels_ = 2;
    int bitrate_kbps_ = 96;
    int complexity_ = 1;
    uint16_t seq_ = 1;
    uint32_t timestamp_ = 0;
    uint32_t ssrc_ = 0x56415558;
    std::atomic<uint64_t> tx_packets_{0};
};

} // namespace virtualaux
