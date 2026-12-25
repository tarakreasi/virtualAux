#include <jni.h>
#include <opus/opus.h>
#include <algorithm>
#include <cstdint>

namespace {

struct OpusEncBox {
    OpusEncoder* enc = nullptr;
    int channels = 2;
};

struct OpusDecBox {
    OpusDecoder* dec = nullptr;
    int channels = 2;
};

} // namespace

extern "C" {

JNIEXPORT jlong JNICALL
Java_com_tarakreasi_virtualaux_OpusNative_createEncoder(JNIEnv*, jclass, jint sampleRate, jint channels, jint bitrateKbps) {
    int err = 0;
    int ch = (channels == 1) ? 1 : 2;
    OpusEncoder* enc = opus_encoder_create(sampleRate, ch, OPUS_APPLICATION_AUDIO, &err);
    if (err != OPUS_OK || !enc) return 0;
    int br = std::clamp<int>(bitrateKbps, 32, 160) * 1000;
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(br));
    opus_encoder_ctl(enc, OPUS_SET_COMPLEXITY(3));
    opus_encoder_ctl(enc, OPUS_SET_INBAND_FEC(1));
    opus_encoder_ctl(enc, OPUS_SET_PACKET_LOSS_PERC(5));
    auto* box = new OpusEncBox{enc, ch};
    return reinterpret_cast<jlong>(box);
}

JNIEXPORT void JNICALL
Java_com_tarakreasi_virtualaux_OpusNative_destroyEncoder(JNIEnv*, jclass, jlong handle) {
    auto* box = reinterpret_cast<OpusEncBox*>(handle);
    if (!box) return;
    if (box->enc) opus_encoder_destroy(box->enc);
    delete box;
}

JNIEXPORT jbyteArray JNICALL
Java_com_tarakreasi_virtualaux_OpusNative_encodeFrame(JNIEnv* env, jclass, jlong handle, jshortArray pcmIn, jint frameSamples) {
    auto* box = reinterpret_cast<OpusEncBox*>(handle);
    if (!box || !box->enc || !pcmIn || frameSamples <= 0) return nullptr;
    jsize needed = static_cast<jsize>(frameSamples) * box->channels;
    if (env->GetArrayLength(pcmIn) < needed) return nullptr;

    jshort* pcm = env->GetShortArrayElements(pcmIn, nullptr);
    if (!pcm) return nullptr;

    uint8_t out[1275];
    int n = opus_encode(box->enc, pcm, frameSamples, out, sizeof(out));
    env->ReleaseShortArrayElements(pcmIn, pcm, JNI_ABORT);
    if (n <= 0) return nullptr;

    jbyteArray arr = env->NewByteArray(n);
    if (arr) {
        env->SetByteArrayRegion(arr, 0, n, reinterpret_cast<const jbyte*>(out));
    }
    return arr;
}

JNIEXPORT jlong JNICALL
Java_com_tarakreasi_virtualaux_OpusNative_createDecoder(JNIEnv*, jclass, jint sampleRate, jint channels) {
    int err = 0;
    int ch = (channels == 1) ? 1 : 2;
    OpusDecoder* dec = opus_decoder_create(sampleRate, ch, &err);
    if (err != OPUS_OK || !dec) return 0;
    auto* box = new OpusDecBox{dec, ch};
    return reinterpret_cast<jlong>(box);
}

JNIEXPORT void JNICALL
Java_com_tarakreasi_virtualaux_OpusNative_destroyDecoder(JNIEnv*, jclass, jlong handle) {
    auto* box = reinterpret_cast<OpusDecBox*>(handle);
    if (!box) return;
    if (box->dec) opus_decoder_destroy(box->dec);
    delete box;
}

JNIEXPORT jint JNICALL
Java_com_tarakreasi_virtualaux_OpusNative_decodeFrame(JNIEnv* env, jclass, jlong handle, jbyteArray opusIn, jshortArray pcmOut, jint frameSamples) {
    auto* box = reinterpret_cast<OpusDecBox*>(handle);
    if (!box || !box->dec || !pcmOut || frameSamples <= 0) return -1;
    jsize needed = static_cast<jsize>(frameSamples) * box->channels;
    if (env->GetArrayLength(pcmOut) < needed) return -1;

    jshort* pcm = env->GetShortArrayElements(pcmOut, nullptr);
    if (!pcm) return -1;

    int decoded = 0;
    if (opusIn == nullptr) {
        decoded = opus_decode(box->dec, nullptr, 0, pcm, frameSamples, 0);
    } else {
        jsize len = env->GetArrayLength(opusIn);
        jbyte* raw = env->GetByteArrayElements(opusIn, nullptr);
        if (!raw) {
            env->ReleaseShortArrayElements(pcmOut, pcm, JNI_ABORT);
            return -1;
        }
        decoded = opus_decode(box->dec, reinterpret_cast<const uint8_t*>(raw), len, pcm, frameSamples, 0);
        env->ReleaseByteArrayElements(opusIn, raw, JNI_ABORT);
    }
    env->ReleaseShortArrayElements(pcmOut, pcm, 0);
    return decoded;
}

} // extern "C"
