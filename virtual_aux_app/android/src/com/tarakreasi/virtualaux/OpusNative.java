package com.tarakreasi.virtualaux;

public final class OpusNative {
    static {
        System.loadLibrary("virtualaux_opus");
    }

    private OpusNative() {}

    public static native long createEncoder(int sampleRate, int channels, int bitrateKbps);
    public static native void destroyEncoder(long handle);
    public static native byte[] encodeFrame(long handle, short[] pcmIn, int frameSamples);

    public static native long createDecoder(int sampleRate, int channels);
    public static native void destroyDecoder(long handle);
    public static native int decodeFrame(long handle, byte[] opusIn, short[] pcmOut, int frameSamples);
}
