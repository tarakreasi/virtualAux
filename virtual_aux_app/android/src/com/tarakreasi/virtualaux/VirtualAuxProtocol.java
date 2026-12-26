package com.tarakreasi.virtualaux;

import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Locale;

public final class VirtualAuxProtocol {
    public static final int DEFAULT_CTRL_PORT = 47100;
    public static final int DEFAULT_RTP_PORT = 47102;
    public static final int SAMPLE_RATE = 48000;
    public static final int FRAME_SAMPLES = 960;
    public static final int PAYLOAD_TYPE_OPUS = 96;
    public static final int KEEPALIVE_INTERVAL_MS = 2000;
    public static final int SESSION_TIMEOUT_MS = 5000;
    public static final int SILENCE_WATCHDOG_MS = 2000;
    public static final String MDNS_SERVICE_TYPE = "_virtualaux._udp.";

    public static final class HostPort {
        public final String host;
        public final int port;

        public HostPort(String host, int port) {
            this.host = host;
            this.port = port;
        }
    }

    public static HostPort parseHostPort(String raw, int defaultPort) {
        if (raw == null) return new HostPort("", defaultPort);
        String s = raw.trim();
        int firstColon = s.indexOf(':');
        if (firstColon > 0 && firstColon == s.lastIndexOf(':')) {
            String h = s.substring(0, firstColon).trim();
            String pStr = s.substring(firstColon + 1).trim();
            try {
                int p = Integer.parseInt(pStr);
                if (p >= 1 && p <= 65535) {
                    return new HostPort(h, p);
                }
            } catch (NumberFormatException ignored) {}
            return new HostPort(h, defaultPort);
        }
        return new HostPort(s, defaultPort);
    }

    private VirtualAuxProtocol() {}

    public static byte[] wrapRtpOpus(int seq, long timestamp, long ssrc, byte[] opusPayload) {
        byte[] pkt = new byte[12 + opusPayload.length];
        pkt[0] = (byte) 0x80;
        pkt[1] = (byte) (PAYLOAD_TYPE_OPUS & 0x7F);
        pkt[2] = (byte) ((seq >> 8) & 0xFF);
        pkt[3] = (byte) (seq & 0xFF);
        pkt[4] = (byte) ((timestamp >> 24) & 0xFF);
        pkt[5] = (byte) ((timestamp >> 16) & 0xFF);
        pkt[6] = (byte) ((timestamp >> 8) & 0xFF);
        pkt[7] = (byte) (timestamp & 0xFF);
        pkt[8] = (byte) ((ssrc >> 24) & 0xFF);
        pkt[9] = (byte) ((ssrc >> 16) & 0xFF);
        pkt[10] = (byte) ((ssrc >> 8) & 0xFF);
        pkt[11] = (byte) (ssrc & 0xFF);
        System.arraycopy(opusPayload, 0, pkt, 12, opusPayload.length);
        return pkt;
    }

    public static final class RtpPacket {
        public final int payloadType;
        public final int seq;
        public final long timestamp;
        public final long ssrc;
        public final byte[] payload;

        public RtpPacket(int payloadType, int seq, long timestamp, long ssrc, byte[] payload) {
            this.payloadType = payloadType;
            this.seq = seq;
            this.timestamp = timestamp;
            this.ssrc = ssrc;
            this.payload = payload;
        }
    }

    public static RtpPacket parseRtp(byte[] data, int len) {
        if (data == null || len <= 12) return null;
        int ver = (data[0] >> 6) & 0x03;
        if (ver != 2) return null;
        int cc = data[0] & 0x0F;
        int offset = 12 + cc * 4;
        if ((data[0] & 0x10) != 0) {
            if (len < offset + 4) return null;
            int extWords = ((data[offset + 2] & 0xFF) << 8) | (data[offset + 3] & 0xFF);
            offset += 4 + extWords * 4;
        }
        int end = len;
        if ((data[0] & 0x20) != 0) {
            int pad = data[len - 1] & 0xFF;
            if (pad <= 0 || pad > (len - offset)) return null;
            end -= pad;
        }
        if (end <= offset) return null;
        int pt = data[1] & 0x7F;
        int seq = ((data[2] & 0xFF) << 8) | (data[3] & 0xFF);
        long ts = ((data[4] & 0xFFL) << 24) | ((data[5] & 0xFFL) << 16)
                | ((data[6] & 0xFFL) << 8) | (data[7] & 0xFFL);
        long ssrc = ((data[8] & 0xFFL) << 24) | ((data[9] & 0xFFL) << 16)
                | ((data[10] & 0xFFL) << 8) | (data[11] & 0xFFL);
        byte[] payload = new byte[end - offset];
        System.arraycopy(data, offset, payload, 0, payload.length);
        return new RtpPacket(pt, seq, ts, ssrc, payload);
    }

    public static final class RingJitterBuffer {
        private static final int CAP = 32;
        private final byte[][] slots = new byte[CAP][];
        private final int[] seqs = new int[CAP];
        private final boolean[] used = new boolean[CAP];
        private final int targetFrames;
        private boolean started = false;
        private int nextSeq = 0;

        public RingJitterBuffer(int targetFrames) {
            this.targetFrames = Math.max(1, targetFrames);
        }

        public synchronized void reset() {
            for (int i = 0; i < CAP; i++) {
                used[i] = false;
                slots[i] = null;
            }
            started = false;
            nextSeq = 0;
        }

        public synchronized boolean push(int seq, byte[] payload) {
            if (!started) {
                boolean any = false;
                for (boolean b : used) {
                    if (b) { any = true; break; }
                }
                if (!any) nextSeq = seq;
            }
            int delta = (short) (seq - nextSeq);
            if (delta < -8 || delta >= 24) {
                for (int i = 0; i < CAP; i++) {
                    used[i] = false;
                    slots[i] = null;
                }
                nextSeq = seq;
            } else if (delta < 0) {
                return false;
            }
            int idx = seq % CAP;
            used[idx] = true;
            seqs[idx] = seq;
            slots[idx] = payload;
            int count = 0;
            for (int i = 0; i < CAP; i++) {
                if (used[i] && (short) (seqs[i] - nextSeq) >= 0) count++;
            }
            if (!started) {
                if (count >= targetFrames) started = true;
            } else {
                // Gentle 24/7 clock-drift high-watermark slip: drop 1 oldest frame instead of wiping whole ring
                int highWater = Math.max(targetFrames + 6, 12);
                if (count >= highWater) {
                    int dropIdx = nextSeq % CAP;
                    used[dropIdx] = false;
                    slots[dropIdx] = null;
                    nextSeq = (nextSeq + 1) & 0xFFFF;
                }
            }
            return true;
        }

        // Returns null on PLC underrun; check isStarted() first.
        public synchronized byte[] pop() {
            if (!started) return null;
            int idx = nextSeq % CAP;
            if (used[idx] && seqs[idx] == nextSeq) {
                byte[] out = slots[idx];
                used[idx] = false;
                slots[idx] = null;
                nextSeq = (nextSeq + 1) & 0xFFFF;
                return out;
            }
            // Only skip nextSeq if a newer packet is actually queued ahead (real wire drop),
            // preventing clock drift / thread jitter from burning upcoming sequence numbers.
            for (int i = 0; i < CAP; i++) {
                if (used[i] && (short) (seqs[i] - nextSeq) > 0) {
                    nextSeq = (nextSeq + 1) & 0xFFFF;
                    break;
                }
            }
            return null;
        }

        public synchronized boolean isStarted() {
            return started;
        }
    }

    private static int findTopLevelJsonValuePos(String json, String key) {
        if (json == null || key == null) return -1;
        int depth = 0;
        int n = json.length();
        int i = 0;
        while (i < n) {
            char c = json.charAt(i);
            if (c == '{' || c == '[') { depth++; i++; continue; }
            if (c == '}' || c == ']') { depth--; i++; continue; }
            if (c == '"') {
                StringBuilder tok = new StringBuilder();
                i++;
                while (i < n) {
                    char ch = json.charAt(i);
                    if (ch == '\\' && i + 1 < n) {
                        tok.append(json.charAt(i + 1));
                        i += 2;
                    } else if (ch == '"') {
                        i++;
                        break;
                    } else {
                        tok.append(ch);
                        i++;
                    }
                }
                int j = i;
                while (j < n && Character.isWhitespace(json.charAt(j))) j++;
                if (depth == 1 && j < n && json.charAt(j) == ':') {
                    j++;
                    while (j < n && Character.isWhitespace(json.charAt(j))) j++;
                    if (key.equals(tok.toString()) && j < n) {
                        return j;
                    }
                }
                continue;
            }
            i++;
        }
        return -1;
    }

    public static long extractJsonLong(String json, String key, long fallback) {
        int p = findTopLevelJsonValuePos(json, key);
        if (p < 0) return fallback;
        int start = p;
        if (p < json.length() && json.charAt(p) == '-') p++;
        while (p < json.length() && Character.isDigit(json.charAt(p))) p++;
        if (p == start) return fallback;
        try {
            return Long.parseLong(json.substring(start, p));
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    public static String extractJsonString(String json, String key, String fallback) {
        int pos = findTopLevelJsonValuePos(json, key);
        if (pos < 0 || pos >= json.length() || json.charAt(pos) != '"') return fallback;
        StringBuilder sb = new StringBuilder();
        for (int i = pos + 1; i < json.length(); i++) {
            char c = json.charAt(i);
            if (c == '\\' && i + 1 < json.length()) {
                sb.append(json.charAt(++i));
            } else if (c == '"') {
                return sb.toString();
            } else {
                sb.append(c);
            }
        }
        return fallback;
    }

    public static int extractJsonInt(String json, String key, int fallback) {
        int p = findTopLevelJsonValuePos(json, key);
        if (p < 0) return fallback;
        int start = p;
        if (p < json.length() && json.charAt(p) == '-') p++;
        while (p < json.length() && Character.isDigit(json.charAt(p))) p++;
        if (p == start) return fallback;
        try {
            return Integer.parseInt(json.substring(start, p));
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    public static boolean extractJsonBool(String json, String key, boolean fallback) {
        int p = findTopLevelJsonValuePos(json, key);
        if (p < 0) return fallback;
        if (json.regionMatches(p, "true", 0, 4)) return true;
        if (json.regionMatches(p, "false", 0, 5)) return false;
        return fallback;
    }

    public static String escapeHtml(String s) {
        if (s == null) return "";
        return s.replace("&", "&amp;")
                .replace("<", "&lt;")
                .replace(">", "&gt;")
                .replace("\"", "&quot;")
                .replace("'", "&#39;");
    }

    public static String buildSessionStartRequest(String senderName, int channels, int bitrateKbps, boolean forceTakeover) {
        return buildSessionStartRequest(senderName, channels, bitrateKbps, forceTakeover, 0L);
    }

    public static String buildSessionStartRequest(String senderName, int channels, int bitrateKbps, boolean forceTakeover, long ssrc) {
        long maskedSsrc = ssrc & 0xFFFFFFFFL;
        if (maskedSsrc != 0) {
            return String.format(Locale.US,
                    "{\"sender_name\":\"%s\",\"codec\":\"opus\",\"sample_rate\":%d,\"channels\":%d,\"bitrate_kbps\":%d,\"ssrc\":%d,\"force_takeover\":%s}",
                    escapeJson(senderName), SAMPLE_RATE, channels, bitrateKbps, maskedSsrc, forceTakeover ? "true" : "false");
        }
        return String.format(Locale.US,
                "{\"sender_name\":\"%s\",\"codec\":\"opus\",\"sample_rate\":%d,\"channels\":%d,\"bitrate_kbps\":%d,\"force_takeover\":%s}",
                escapeJson(senderName), SAMPLE_RATE, channels, bitrateKbps, forceTakeover ? "true" : "false");
    }

    public static String escapeJson(String s) {
        if (s == null) return "";
        return s.replace("\\", "\\\\").replace("\"", "\\\"");
    }

    public static final class HttpReply {
        public final int statusCode;
        public final String contentType;
        public final String body;

        public HttpReply(int statusCode, String contentType, String body) {
            this.statusCode = statusCode;
            this.contentType = contentType;
            this.body = body;
        }

        public byte[] toHttpWireBytes() {
            byte[] bodyBytes = body.getBytes(StandardCharsets.UTF_8);
            String reason;
            switch (statusCode) {
                case 200: reason = "OK"; break;
                case 400: reason = "Bad Request"; break;
                case 403: reason = "Forbidden"; break;
                case 404: reason = "Not Found"; break;
                case 409: reason = "Conflict"; break;
                case 500: reason = "Internal Server Error"; break;
                default:  reason = "Status"; break;
            }
            String header = String.format(Locale.US,
                    "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\nConnection: close\r\n\r\n",
                    statusCode, reason, contentType, bodyBytes.length);
            byte[] hBytes = header.getBytes(StandardCharsets.US_ASCII);
            byte[] all = new byte[hBytes.length + bodyBytes.length];
            System.arraycopy(hBytes, 0, all, 0, hBytes.length);
            System.arraycopy(bodyBytes, 0, all, hBytes.length, bodyBytes.length);
            return all;
        }
    }

    public interface ReceiverHooks {
        boolean onSessionStart(int channels, int sampleRate);
        void onSessionStop();
        void onVolumeChanged(int volume, boolean muted);
    }

    public static final class ReceiverStateMachine {
        private final String deviceName;
        private final int rtpPort;
        private ReceiverHooks hooks;

        private String state = "IDLE";
        private String token = "";
        private String activeSenderIp = "";
        private String senderName = "";
        private int channels = 2;
        private int volume = 80;
        private boolean muted = false;
        private double levelDb = -90.0;
        private long rxPackets = 0;
        private long underruns = 0;
        private long lastKeepaliveMs = 0;
        private long sessionStartedMs = 0;
        private long lastRtpMs = 0;
        private long sessionGeneration = 0;
        private long expectedSsrc = 0;
        private final SecureRandom rng = new SecureRandom();

        public ReceiverStateMachine(String deviceName, int rtpPort) {
            this.deviceName = deviceName;
            this.rtpPort = rtpPort;
        }

        public synchronized long getSessionGeneration() { return sessionGeneration; }
        public synchronized long getExpectedSsrc() { return expectedSsrc; }

        public synchronized void forceStopSession() {
            state = "IDLE";
            token = "";
            activeSenderIp = "";
            senderName = "";
            expectedSsrc = 0;
            sessionGeneration++;
            if (hooks != null) hooks.onSessionStop();
        }

        public synchronized void setHooks(ReceiverHooks hooks) {
            this.hooks = hooks;
        }

        public synchronized void setVolume(int vol, boolean muted) {
            this.volume = Math.max(0, Math.min(100, vol));
            this.muted = muted;
            if (hooks != null) hooks.onVolumeChanged(this.volume, this.muted);
        }

        public synchronized int getVolume() { return volume; }
        public synchronized boolean isMuted() { return muted; }
        public synchronized boolean isBusy() { return "PLAYING".equals(state); }
        public synchronized String getActiveSenderIp() { return activeSenderIp; }
        public synchronized int getChannels() { return channels; }

        public synchronized void updateAudioTelemetry(double levelDb, long rxPackets, long underruns, long lastRtpMs) {
            this.levelDb = levelDb;
            this.rxPackets = rxPackets;
            this.underruns = underruns;
            this.lastRtpMs = lastRtpMs;
        }

        public synchronized boolean tickWatchdogs(long nowMs) {
            if (!"PLAYING".equals(state)) return false;
            long refRtp = Math.max(lastRtpMs, sessionStartedMs);
            if ((nowMs - lastKeepaliveMs) >= SESSION_TIMEOUT_MS || (nowMs - refRtp) >= SILENCE_WATCHDOG_MS) {
                state = "IDLE";
                token = "";
                activeSenderIp = "";
                senderName = "";
                expectedSsrc = 0;
                if (hooks != null) hooks.onSessionStop();
                return true;
            }
            return false;
        }

        public synchronized HttpReply handleRequest(String method, String path, String body, String remoteIp, long nowMs) {
            if ("GET".equals(method) && "/".equals(path)) {
                return new HttpReply(200, "text/html; charset=utf-8",
                        "<html><body><h2>Virtual AUX Android Receiver (" + escapeHtml(deviceName) + ")</h2><p>State: " + state + "</p></body></html>");
            }
            if ("GET".equals(method) && "/api/v1/status".equals(path)) {
                String json = String.format(Locale.US,
                        "{\"version\":1,\"name\":\"%s\",\"state\":\"%s\",\"active_sender_ip\":\"%s\",\"sender_name\":\"%s\",\"volume\":%d,\"muted\":%s,\"level_db\":%.1f,\"codec\":\"opus\",\"sample_rate\":%d,\"channels\":%d,\"jitter_ms\":0.0,\"underruns\":%d,\"rx_packets\":%d}",
                        escapeJson(deviceName), state, escapeJson(activeSenderIp), escapeJson(senderName),
                        volume, muted ? "true" : "false", levelDb, SAMPLE_RATE, channels, underruns, rxPackets);
                return new HttpReply(200, "application/json", json);
            }
            if ("POST".equals(method) && "/api/v1/session/start".equals(path)) {
                String codec = extractJsonString(body, "codec", "opus");
                int sr = extractJsonInt(body, "sample_rate", SAMPLE_RATE);
                int ch = extractJsonInt(body, "channels", 2);
                String sname = extractJsonString(body, "sender_name", "");
                long reqSsrc = extractJsonLong(body, "ssrc", 0L) & 0xFFFFFFFFL;
                boolean force = extractJsonBool(body, "force_takeover", false);
                if (!"opus".equals(codec) || sr != SAMPLE_RATE) {
                    return new HttpReply(400, "application/json", "{\"ok\":false,\"error\":\"unsupported format\"}");
                }
                if (ch != 1 && ch != 2) ch = 2;
                if ("PLAYING".equals(state) && !force && (nowMs - lastKeepaliveMs) < SESSION_TIMEOUT_MS) {
                    return new HttpReply(409, "application/json",
                            "{\"ok\":false,\"error\":\"busy by " + escapeJson(activeSenderIp) + "\"}");
                }
                if ("PLAYING".equals(state) && hooks != null) hooks.onSessionStop();
                if (hooks != null && !hooks.onSessionStart(ch, sr)) {
                    // Prevent phantom PLAYING state if previous session stopped but new audio init failed
                    state = "IDLE";
                    token = "";
                    activeSenderIp = "";
                    senderName = "";
                    expectedSsrc = 0;
                    sessionGeneration++;
                    return new HttpReply(500, "application/json", "{\"ok\":false,\"error\":\"audio start failed\"}");
                }
                state = "PLAYING";
                sessionGeneration++;
                token = String.format(Locale.US, "%016x", rng.nextLong());
                activeSenderIp = remoteIp == null ? "" : remoteIp;
                senderName = sname;
                channels = ch;
                expectedSsrc = reqSsrc;
                rxPackets = 0;
                underruns = 0;
                levelDb = -90.0;
                lastKeepaliveMs = nowMs;
                sessionStartedMs = nowMs;
                lastRtpMs = nowMs;
                return new HttpReply(200, "application/json",
                        String.format(Locale.US, "{\"ok\":true,\"session_token\":\"%s\",\"rtp_port\":%d,\"keepalive_sec\":2}",
                                token, rtpPort));
            }
            if ("POST".equals(method) && "/api/v1/session/keepalive".equals(path)) {
                String tok = extractJsonString(body, "session_token", "");
                if (!"PLAYING".equals(state) || tok.isEmpty() || !tok.equals(token)) {
                    return new HttpReply(409, "application/json", "{\"ok\":false,\"error\":\"invalid session\"}");
                }
                lastKeepaliveMs = nowMs;
                return new HttpReply(200, "application/json", "{\"ok\":true}");
            }
            if ("POST".equals(method) && "/api/v1/session/stop".equals(path)) {
                String tok = extractJsonString(body, "session_token", "");
                if (!"PLAYING".equals(state)) {
                    return new HttpReply(200, "application/json", "{\"ok\":false}");
                }
                if (tok.isEmpty() || !tok.equals(token)) {
                    return new HttpReply(403, "application/json", "{\"ok\":false,\"error\":\"valid session_token required\"}");
                }
                state = "IDLE";
                token = "";
                activeSenderIp = "";
                senderName = "";
                expectedSsrc = 0;
                if (hooks != null) hooks.onSessionStop();
                return new HttpReply(200, "application/json", "{\"ok\":true}");
            }
            if ("POST".equals(method) && "/api/v1/volume".equals(path)) {
                String tok = extractJsonString(body, "session_token", "");
                if ("PLAYING".equals(state) && (tok.isEmpty() || !tok.equals(token))) {
                    return new HttpReply(403, "application/json", "{\"ok\":false,\"error\":\"valid session_token required\"}");
                }
                int vol = extractJsonInt(body, "volume", volume);
                boolean m = extractJsonBool(body, "muted", muted);
                setVolume(vol, m);
                return new HttpReply(200, "application/json", "{\"ok\":true}");
            }
            return new HttpReply(404, "application/json", "{\"error\":\"not found\"}");
        }
    }
}
