package com.tarakreasi.virtualaux;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Intent;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.os.Build;
import android.os.IBinder;
import android.os.PowerManager;

import java.io.BufferedReader;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Arrays;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

public class VirtualAuxService extends Service {
    public static final String ACTION_START_SENDER = "com.tarakreasi.virtualaux.START_SENDER";
    public static final String ACTION_START_RECEIVER = "com.tarakreasi.virtualaux.START_RECEIVER";
    public static final String ACTION_STOP = "com.tarakreasi.virtualaux.STOP";
    public static final String ACTION_SET_VOLUME = "com.tarakreasi.virtualaux.SET_VOLUME";
    public static final String EXTRA_TARGET_IP = "target_ip";
    public static final String EXTRA_CTRL_PORT = "ctrl_port";
    public static final String EXTRA_RTP_PORT = "rtp_port";
    public static final String EXTRA_BITRATE_KBPS = "bitrate_kbps";
    public static final String EXTRA_FORCE_TAKEOVER = "force_takeover";
    public static final String EXTRA_DEVICE_NAME = "device_name";
    public static final String EXTRA_JITTER_DEPTH = "jitter_depth";
    public static final String EXTRA_CHANNELS = "channels";
    public static final String EXTRA_VOLUME = "volume";
    public static final String EXTRA_MUTED = "muted";
    public static final String EXTRA_LEVEL_DB = "level_db";
    public static final String ACTION_STATUS_BROADCAST = "com.tarakreasi.virtualaux.STATUS";
    public static final String ACTION_METER_BROADCAST = "com.tarakreasi.virtualaux.METER";

    private static final String CHANNEL_ID = "virtual_aux_svc";

    private static final class HttpResult {
        final int code;
        final String body;
        HttpResult(int code, String body) {
            this.code = code;
            this.body = body;
        }
    }

    private final AtomicBoolean running = new AtomicBoolean(false);
    private Thread workerThread;
    private Thread auxThread;
    private Thread audioOutThread;
    private MdnsHelper mdnsHelper;
    private PowerManager.WakeLock wakeLock;

    private volatile String currentStatus = "IDLE";
    private volatile int masterVolume = 80;
    private volatile boolean muted = false;
    private volatile boolean senderMode = false;
    private volatile String activeTxTargetIp = "";
    private volatile String activeTxToken = "";
    private final AtomicBoolean txVolumeDirty = new AtomicBoolean(false);

    @Override
    public void onCreate() {
        super.onCreate();
        mdnsHelper = new MdnsHelper(this);
        createNotificationChannel();
        startForeground(101, buildNotification("Virtual AUX siap"));
    }

    private synchronized void acquireWakeLock() {
        try {
            if (wakeLock == null) {
                PowerManager pm = (PowerManager) getSystemService(POWER_SERVICE);
                if (pm != null) {
                    wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "VirtualAUX:AudioLock");
                    wakeLock.setReferenceCounted(false);
                }
            }
            if (wakeLock != null && !wakeLock.isHeld()) {
                wakeLock.acquire();
            }
        } catch (Exception ignored) {}
    }

    private synchronized void releaseWakeLock() {
        try {
            if (wakeLock != null && wakeLock.isHeld()) {
                wakeLock.release();
            }
        } catch (Exception ignored) {}
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent == null || ACTION_STOP.equals(intent.getAction())) {
            stopAll();
            broadcastStatus("IDLE");
            stopSelf();
            return START_NOT_STICKY;
        }
        if (ACTION_SET_VOLUME.equals(intent.getAction())) {
            masterVolume = Math.max(0, Math.min(100, intent.getIntExtra(EXTRA_VOLUME, masterVolume)));
            if (intent.hasExtra(EXTRA_MUTED)) {
                muted = intent.getBooleanExtra(EXTRA_MUTED, muted);
            }
            if (senderMode && running.get()) {
                txVolumeDirty.set(true);
            }
            return START_STICKY;
        }

        int channels = intent.getIntExtra(EXTRA_CHANNELS, 2);
        int ctrlPort = intent.getIntExtra(EXTRA_CTRL_PORT, VirtualAuxProtocol.DEFAULT_CTRL_PORT);
        if (ctrlPort < 1 || ctrlPort > 65535) ctrlPort = VirtualAuxProtocol.DEFAULT_CTRL_PORT;
        int rtpPort = intent.getIntExtra(EXTRA_RTP_PORT, VirtualAuxProtocol.DEFAULT_RTP_PORT);
        if (rtpPort < 1 || rtpPort > 65535) rtpPort = VirtualAuxProtocol.DEFAULT_RTP_PORT;
        int bitrateKbps = intent.getIntExtra(EXTRA_BITRATE_KBPS, 0);
        if (bitrateKbps != 0) bitrateKbps = Math.max(32, Math.min(160, bitrateKbps));
        boolean forceTakeover = intent.getBooleanExtra(EXTRA_FORCE_TAKEOVER, false);
        String deviceName = intent.getStringExtra(EXTRA_DEVICE_NAME);
        if (deviceName == null || deviceName.trim().isEmpty()) {
            deviceName = "Android-" + Build.MODEL;
        } else {
            deviceName = deviceName.trim();
        }
        int jitterDepth = Math.max(2, Math.min(10, intent.getIntExtra(EXTRA_JITTER_DEPTH, 3)));

        if (ACTION_START_SENDER.equals(intent.getAction())) {
            String targetIp = intent.getStringExtra(EXTRA_TARGET_IP);
            stopAll();
            startSender(targetIp, ctrlPort, channels, bitrateKbps, forceTakeover);
        } else if (ACTION_START_RECEIVER.equals(intent.getAction())) {
            stopAll();
            startReceiver(deviceName, ctrlPort, rtpPort, channels, jitterDepth);
        }
        return START_STICKY;
    }

    private void startSender(String targetIp, int ctrlPort, int channels, int bitrateKbps, boolean forceTakeover) {
        VirtualAuxProtocol.HostPort hp = VirtualAuxProtocol.parseHostPort(targetIp, ctrlPort);
        if (hp.host.isEmpty()) {
            broadcastStatus("ERROR: Target IP kosong");
            return;
        }
        senderMode = true;
        running.set(true);
        acquireWakeLock();
        workerThread = new Thread(
                () -> runSenderLoop(hp.host, hp.port, channels, bitrateKbps, forceTakeover),
                "VAuxSender");
        workerThread.start();
    }

    private void startReceiver(String deviceName, int ctrlPort, int rtpPort, int channels, int jitterDepth) {
        senderMode = false;
        running.set(true);
        acquireWakeLock();
        workerThread = new Thread(
                () -> runReceiverLoop(deviceName, ctrlPort, rtpPort, channels, jitterDepth),
                "VAuxReceiver");
        workerThread.start();
    }

    private void runSenderLoop(String targetHost, int resolvedCtrlPort, int channels, int bitrateKbps, boolean forceTakeover) {
        final SecureRandom rng = new SecureRandom();
        final int bitrate = bitrateKbps > 0 ? bitrateKbps : ((channels == 1) ? 48 : 96);
        long backoffMs = 1500;

        while (running.get()) {
            long enc = 0;
            AudioRecord rec = null;
            DatagramSocket udp = null;
            String token = "";
            String resolvedIp = targetHost;
            final AtomicBoolean sessionAlive = new AtomicBoolean(false);
            final AtomicLong pktCount = new AtomicLong(0);
            Thread keepaliveThread = null;

            try {
                broadcastStatus("Menghubungkan ke " + targetHost + "...");
                InetAddress dst = InetAddress.getByName(targetHost);
                resolvedIp = dst.getHostAddress();
                long ssrc = rng.nextInt() & 0xFFFFFFFFL;
                if (ssrc == 0) ssrc = 0x414E4452L;
                String req = VirtualAuxProtocol.buildSessionStartRequest(Build.MODEL, channels, bitrate, forceTakeover, ssrc);
                HttpResult startRes = httpPostJson("http://" + resolvedIp + ":" + resolvedCtrlPort + "/api/v1/session/start", req);
                if (startRes.code != 200 || !VirtualAuxProtocol.extractJsonBool(startRes.body, "ok", false)) {
                    String errMsg = VirtualAuxProtocol.extractJsonString(startRes.body, "error", "refused");
                    broadcastStatus(startRes.code == 409 ? "Receiver sibuk (" + errMsg + ")" : "Menunggu receiver (" + errMsg + ")");
                    sleepInterruptible(backoffMs);
                    backoffMs = Math.min(backoffMs * 2, 5000);
                    continue;
                }
                token = VirtualAuxProtocol.extractJsonString(startRes.body, "session_token", "");
                int rtpPort = VirtualAuxProtocol.extractJsonInt(startRes.body, "rtp_port", VirtualAuxProtocol.DEFAULT_RTP_PORT);
                if (token.isEmpty()) {
                    sleepInterruptible(backoffMs);
                    continue;
                }

                enc = OpusNative.createEncoder(VirtualAuxProtocol.SAMPLE_RATE, channels, bitrate);
                if (enc == 0) {
                    broadcastStatus("ERROR: Opus encoder gagal");
                    running.set(false);
                    break;
                }
                int chMask = (channels == 1) ? AudioFormat.CHANNEL_IN_MONO : AudioFormat.CHANNEL_IN_STEREO;
                int minBuf = AudioRecord.getMinBufferSize(VirtualAuxProtocol.SAMPLE_RATE, chMask, AudioFormat.ENCODING_PCM_16BIT);
                if (minBuf <= 0) minBuf = VirtualAuxProtocol.FRAME_SAMPLES * channels * 4;
                rec = new AudioRecord(MediaRecorder.AudioSource.MIC, VirtualAuxProtocol.SAMPLE_RATE,
                        chMask, AudioFormat.ENCODING_PCM_16BIT, Math.max(minBuf, VirtualAuxProtocol.FRAME_SAMPLES * channels * 8));
                if (rec.getState() != AudioRecord.STATE_INITIALIZED) {
                    broadcastStatus("ERROR: Mikrofon gagal dibuka (cek izin)");
                    running.set(false);
                    break;
                }
                rec.startRecording();

                udp = new DatagramSocket();
                try {
                    udp.setTrafficClass(0xB8); // DSCP EF (46) for multi-hop L3 QoS priority
                } catch (Exception ignored) {}
                short[] pcm = new short[VirtualAuxProtocol.FRAME_SAMPLES * channels];
                int seq = rng.nextInt(65536);
                long ts = rng.nextInt() & 0xFFFFFFFFL;

                backoffMs = 1500;
                activeTxTargetIp = resolvedIp;
                activeTxToken = token;
                sessionAlive.set(true);
                txVolumeDirty.set(true);

                // Dedicated keepalive & remote-volume thread so AudioRecord/RTP loop NEVER blocks on HTTP
                final String kaIp = resolvedIp;
                final String kaTok = token;
                keepaliveThread = new Thread(() -> {
                    long lastKa = System.currentTimeMillis();
                    int kaFailStreak = 0;
                    while (running.get() && sessionAlive.get()) {
                        if (txVolumeDirty.getAndSet(false)) {
                            try {
                                String volBody = "{\"session_token\":\"" + VirtualAuxProtocol.escapeJson(kaTok) +
                                        "\",\"volume\":" + masterVolume + ",\"muted\":" + (muted ? "true" : "false") + "}";
                                httpPostJson("http://" + kaIp + ":" + resolvedCtrlPort + "/api/v1/volume", volBody);
                            } catch (Exception ignored) {}
                        }
                        long now = System.currentTimeMillis();
                        if (now - lastKa >= VirtualAuxProtocol.KEEPALIVE_INTERVAL_MS) {
                            lastKa = now;
                            try {
                                HttpResult kr = httpPostJson("http://" + kaIp + ":" + resolvedCtrlPort + "/api/v1/session/keepalive",
                                        "{\"session_token\":\"" + VirtualAuxProtocol.escapeJson(kaTok) + "\"}");
                                if (kr.code == 200) {
                                    kaFailStreak = 0;
                                    broadcastStatus("TX LIVE • " + kaIp + " | Pkts: " + pktCount.get());
                                } else if (kr.code == 409 || kr.code == 403) {
                                    sessionAlive.set(false);
                                    broadcastStatus("Koneksi putus, menyambung ulang...");
                                    break;
                                } else {
                                    kaFailStreak++;
                                    if (kaFailStreak >= 2) {
                                        sessionAlive.set(false);
                                        broadcastStatus("Koneksi putus, menyambung ulang...");
                                        break;
                                    }
                                    broadcastStatus("Jalur L3 padat, menahan sesi...");
                                }
                            } catch (Exception e) {
                                kaFailStreak++;
                                if (kaFailStreak >= 2) {
                                    sessionAlive.set(false);
                                    broadcastStatus("Koneksi putus, menyambung ulang...");
                                    break;
                                }
                                broadcastStatus("Jalur L3 padat, menahan sesi...");
                            }
                        }
                        sleepInterruptible(80);
                    }
                }, "VAuxTxKeepalive");
                keepaliveThread.start();

                broadcastStatus("TX LIVE • " + resolvedIp + " (" + (channels == 2 ? "Stereo" : "Mono") + ")");

                long lastMeterMs = 0;
                while (running.get() && sessionAlive.get()) {
                    int read = rec.read(pcm, 0, pcm.length, AudioRecord.READ_BLOCKING);
                    if (read != pcm.length) continue;

                    long nowMeter = System.currentTimeMillis();
                    if (nowMeter - lastMeterMs >= 120) {
                        lastMeterMs = nowMeter;
                        double sq = 0;
                        for (int i = 0; i < read; i++) {
                            sq += (double) pcm[i] * pcm[i];
                        }
                        double rms = Math.sqrt(sq / read) / 32768.0;
                        double db = rms < 1e-5 ? -90.0 : Math.max(-90.0, 20.0 * Math.log10(rms));
                        broadcastMeter(db);
                    }

                    byte[] opus = OpusNative.encodeFrame(enc, pcm, VirtualAuxProtocol.FRAME_SAMPLES);
                    if (opus != null && opus.length > 0) {
                        byte[] rtp = VirtualAuxProtocol.wrapRtpOpus(seq++, ts, ssrc, opus);
                        ts += VirtualAuxProtocol.FRAME_SAMPLES;
                        DatagramPacket pkt = new DatagramPacket(rtp, rtp.length, dst, rtpPort);
                        udp.send(pkt);
                        pktCount.incrementAndGet();
                    }
                }
            } catch (Exception e) {
                broadcastStatus("Koneksi putus (" + e.getMessage() + "), menyambung ulang...");
            } finally {
                sessionAlive.set(false);
                activeTxTargetIp = "";
                activeTxToken = "";
                if (keepaliveThread != null) {
                    try { keepaliveThread.join(400); } catch (InterruptedException ignored) {}
                }
                if (!token.isEmpty()) {
                    try {
                        httpPostJson("http://" + resolvedIp + ":" + resolvedCtrlPort + "/api/v1/session/stop",
                                "{\"session_token\":\"" + VirtualAuxProtocol.escapeJson(token) + "\"}");
                    } catch (Exception ignored) {}
                }
                if (rec != null) { try { rec.stop(); rec.release(); } catch (Exception ignored) {} }
                if (udp != null) udp.close();
                if (enc != 0) OpusNative.destroyEncoder(enc);
            }

            if (running.get()) {
                sleepInterruptible(backoffMs);
                backoffMs = Math.min(backoffMs * 2, 5000);
            }
        }
        releaseWakeLock();
        broadcastStatus("IDLE");
    }

    private void runReceiverLoop(String deviceName, int ctrlPort, int rtpPort, int defaultChannels, int jitterDepth) {
        final VirtualAuxProtocol.ReceiverStateMachine sm =
                new VirtualAuxProtocol.ReceiverStateMachine(deviceName, rtpPort);
        final VirtualAuxProtocol.RingJitterBuffer jb = new VirtualAuxProtocol.RingJitterBuffer(jitterDepth);
        final Object audioLock = new Object();
        final long[] decHandle = new long[]{0};
        final AudioTrack[] trackHolder = new AudioTrack[]{null};
        final int[] activeCh = new int[]{defaultChannels};

        sm.setVolume(masterVolume, muted);
        sm.setHooks(new VirtualAuxProtocol.ReceiverHooks() {
            @Override
            public boolean onSessionStart(int channels, int sampleRate) {
                synchronized (audioLock) {
                    releaseAudioLocked(jb, trackHolder, decHandle);
                    activeCh[0] = channels;
                    decHandle[0] = OpusNative.createDecoder(sampleRate, channels);
                    if (decHandle[0] == 0) return false;
                    int chMask = (channels == 1) ? AudioFormat.CHANNEL_OUT_MONO : AudioFormat.CHANNEL_OUT_STEREO;
                    int minBuf = AudioTrack.getMinBufferSize(sampleRate, chMask, AudioFormat.ENCODING_PCM_16BIT);
                    if (minBuf <= 0) minBuf = VirtualAuxProtocol.FRAME_SAMPLES * channels * 4;
                    trackHolder[0] = new AudioTrack.Builder()
                            .setAudioAttributes(new AudioAttributes.Builder()
                                    .setUsage(AudioAttributes.USAGE_MEDIA)
                                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                                    .build())
                            .setAudioFormat(new AudioFormat.Builder()
                                    .setSampleRate(sampleRate)
                                    .setChannelMask(chMask)
                                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                                    .build())
                            .setBufferSizeInBytes(Math.max(minBuf, VirtualAuxProtocol.FRAME_SAMPLES * channels * 8))
                            .setTransferMode(AudioTrack.MODE_STREAM)
                            .build();
                    if (trackHolder[0].getState() != AudioTrack.STATE_INITIALIZED) {
                        releaseAudioLocked(jb, trackHolder, decHandle);
                        return false;
                    }
                    trackHolder[0].play();
                    jb.reset();
                }
                mdnsHelper.registerReceiver(deviceName, channels, ctrlPort, rtpPort, true);
                broadcastStatus("RX PLAYING (" + (channels == 2 ? "Stereo" : "Mono") + ")");
                return true;
            }

            @Override
            public void onSessionStop() {
                synchronized (audioLock) {
                    releaseAudioLocked(jb, trackHolder, decHandle);
                }
                mdnsHelper.registerReceiver(deviceName, defaultChannels, ctrlPort, rtpPort, false);
                broadcastStatus("RX STANDBY (:" + ctrlPort + ")");
            }

            @Override
            public void onVolumeChanged(int volume, boolean m) {
                masterVolume = volume;
                muted = m;
            }
        });

        mdnsHelper.registerReceiver(deviceName, defaultChannels, ctrlPort, rtpPort, false);
        broadcastStatus("RX STANDBY (:" + ctrlPort + ")");

        ServerSocket httpServer = null;
        DatagramSocket rtpSock = null;
        try {
            httpServer = new ServerSocket();
            httpServer.setReuseAddress(true);
            httpServer.bind(new InetSocketAddress(ctrlPort));
            httpServer.setSoTimeout(500);

            rtpSock = new DatagramSocket(null);
            rtpSock.setReuseAddress(true);
            rtpSock.bind(new InetSocketAddress(rtpPort));
            rtpSock.setSoTimeout(500);

            final DatagramSocket rtpRef = rtpSock;
            final AtomicLong rxCount = new AtomicLong(0);
            final AtomicLong lastRxMs = new AtomicLong(0);

            auxThread = new Thread(() -> {
                byte[] buf = new byte[1536];
                boolean hasSsrc = false;
                long lockedSsrc = 0;
                long lastGen = -1;
                while (running.get()) {
                    try {
                        DatagramPacket pkt = new DatagramPacket(buf, buf.length);
                        rtpRef.receive(pkt);
                        if (!sm.isBusy()) {
                            hasSsrc = false;
                            lastGen = -1;
                            continue;
                        }
                        // Reset SSRC lock cleanly whenever a new session or force_takeover starts!
                        long curGen = sm.getSessionGeneration();
                        if (curGen != lastGen) {
                            lastGen = curGen;
                            long expSsrc = sm.getExpectedSsrc();
                            if (expSsrc != 0) {
                                hasSsrc = true;
                                lockedSsrc = expSsrc;
                            } else {
                                hasSsrc = false;
                            }
                        }
                        String expectedIp = sm.getActiveSenderIp();
                        String peerIp = pkt.getAddress() != null ? pkt.getAddress().getHostAddress() : "";
                        if (!expectedIp.isEmpty() && !peerIp.isEmpty() && !expectedIp.equals(peerIp)) {
                            continue;
                        }
                        VirtualAuxProtocol.RtpPacket rtp = VirtualAuxProtocol.parseRtp(pkt.getData(), pkt.getLength());
                        if (rtp != null && rtp.payloadType == VirtualAuxProtocol.PAYLOAD_TYPE_OPUS) {
                            if (!hasSsrc) {
                                hasSsrc = true;
                                lockedSsrc = rtp.ssrc;
                            } else if (rtp.ssrc != lockedSsrc) {
                                continue;
                            }
                            rxCount.incrementAndGet();
                            lastRxMs.set(System.currentTimeMillis());
                            jb.push(rtp.seq, rtp.payload);
                        }
                    } catch (Exception ignored) {
                        sm.tickWatchdogs(System.currentTimeMillis());
                    }
                }
            }, "VAuxRtpRx");
            auxThread.start();

            audioOutThread = new Thread(() -> {
                long underrunCount = 0;
                int consecutivePlc = 0;
                long lastMeterMs = 0;
                short[] pcmBuf = new short[VirtualAuxProtocol.FRAME_SAMPLES * 2];
                while (running.get()) {
                    if (!sm.isBusy() || !jb.isStarted()) {
                        sleepInterruptible(10);
                        continue;
                    }
                    byte[] op = jb.pop();
                    double db = -90.0;
                    boolean wrote = false;
                    // Keep AudioTrack.write strictly inside audioLock so onSessionStop() can never release() mid-write
                    synchronized (audioLock) {
                        if (decHandle[0] != 0 && trackHolder[0] != null) {
                            int ch = activeCh[0];
                            int samplesLen = VirtualAuxProtocol.FRAME_SAMPLES * ch;
                            int n;
                            if (op != null) {
                                consecutivePlc = 0;
                                n = OpusNative.decodeFrame(decHandle[0], op, pcmBuf, VirtualAuxProtocol.FRAME_SAMPLES);
                            } else {
                                underrunCount++;
                                consecutivePlc++;
                                if (consecutivePlc <= 3) {
                                    n = OpusNative.decodeFrame(decHandle[0], null, pcmBuf, VirtualAuxProtocol.FRAME_SAMPLES);
                                } else {
                                    Arrays.fill(pcmBuf, 0, samplesLen, (short) 0);
                                    n = VirtualAuxProtocol.FRAME_SAMPLES;
                                }
                            }
                            if (n > 0) {
                                int total = n * ch;
                                double gain = muted ? 0.0 : (masterVolume / 100.0);
                                double sq = 0;
                                for (int i = 0; i < total; i++) {
                                    int s = (int) Math.max(-32768, Math.min(32767, Math.round(pcmBuf[i] * gain)));
                                    pcmBuf[i] = (short) s;
                                    sq += (double) s * s;
                                }
                                double rms = Math.sqrt(sq / total) / 32768.0;
                                db = rms < 1e-5 ? -90.0 : Math.max(-90.0, 20.0 * Math.log10(rms));
                                try {
                                    trackHolder[0].write(pcmBuf, 0, total);
                                    wrote = true;
                                } catch (Exception ignored) {}
                            }
                        }
                    }
                    if (wrote) {
                        sm.updateAudioTelemetry(db, rxCount.get(), underrunCount, lastRxMs.get());
                        long nowMeter = System.currentTimeMillis();
                        if (nowMeter - lastMeterMs >= 120) {
                            lastMeterMs = nowMeter;
                            broadcastMeter(db);
                        }
                    } else {
                        sleepInterruptible(10);
                    }
                }
            }, "VAuxAudioOut");
            audioOutThread.start();

            while (running.get()) {
                try {
                    Socket client = httpServer.accept();
                    handleSingleHttpClient(client, sm);
                } catch (Exception ignored) {
                    sm.tickWatchdogs(System.currentTimeMillis());
                }
            }
        } catch (Exception e) {
            broadcastStatus("RX Error: " + e.getMessage());
        } finally {
            running.set(false);
            if (httpServer != null) try { httpServer.close(); } catch (Exception ignored) {}
            if (rtpSock != null) rtpSock.close();
            if (audioOutThread != null) {
                try { audioOutThread.join(600); } catch (InterruptedException ignored) {}
                audioOutThread = null;
            }
            // Guarantee native OpusDecoder & AudioTrack cleanup on shutdown
            sm.forceStopSession();
            mdnsHelper.unregisterReceiver();
            releaseWakeLock();
            broadcastStatus("IDLE");
        }
    }

    private static void releaseAudioLocked(VirtualAuxProtocol.RingJitterBuffer jb, AudioTrack[] trackHolder, long[] decHandle) {
        jb.reset();
        if (trackHolder[0] != null) {
            try { trackHolder[0].stop(); } catch (Exception ignored) {}
            try { trackHolder[0].release(); } catch (Exception ignored) {}
            trackHolder[0] = null;
        }
        if (decHandle[0] != 0) {
            OpusNative.destroyDecoder(decHandle[0]);
            decHandle[0] = 0;
        }
    }

    private static void sleepInterruptible(long ms) {
        try { Thread.sleep(ms); } catch (InterruptedException ignored) {}
    }

    private static void handleSingleHttpClient(Socket client, VirtualAuxProtocol.ReceiverStateMachine sm) {
        try (Socket s = client) {
            s.setSoTimeout(2000);
            BufferedReader reader = new BufferedReader(new InputStreamReader(s.getInputStream(), StandardCharsets.UTF_8));
            String reqLine = reader.readLine();
            if (reqLine == null) return;
            String[] parts = reqLine.split(" ");
            if (parts.length < 2) return;
            String method = parts[0];
            String path = parts[1];
            int contentLen = 0;
            int headerLines = 0;
            String line;
            while ((line = reader.readLine()) != null && !line.isEmpty()) {
                if (++headerLines > 32) return;
                if (line.toLowerCase().startsWith("content-length:")) {
                    contentLen = Integer.parseInt(line.substring("content-length:".length()).trim());
                }
            }
            char[] cbuf = new char[Math.max(0, Math.min(contentLen, 8192))];
            int off = 0;
            while (off < cbuf.length) {
                int r = reader.read(cbuf, off, cbuf.length - off);
                if (r < 0) break;
                off += r;
            }
            String body = new String(cbuf, 0, off);
            String remoteIp = s.getInetAddress() != null ? s.getInetAddress().getHostAddress() : "";
            VirtualAuxProtocol.HttpReply reply = sm.handleRequest(method, path, body, remoteIp, System.currentTimeMillis());
            OutputStream os = s.getOutputStream();
            os.write(reply.toHttpWireBytes());
            os.flush();
        } catch (Exception ignored) {}
    }

    private static HttpResult httpPostJson(String urlStr, String jsonBody) throws Exception {
        HttpURLConnection conn = (HttpURLConnection) new URL(urlStr).openConnection();
        try {
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(2000);
            conn.setReadTimeout(2000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json");
            try (OutputStream os = conn.getOutputStream()) {
                os.write(jsonBody.getBytes(StandardCharsets.UTF_8));
            }
            int code = conn.getResponseCode();
            InputStream stream = (code >= 400) ? conn.getErrorStream() : conn.getInputStream();
            StringBuilder sb = new StringBuilder();
            if (stream != null) {
                try (BufferedReader br = new BufferedReader(new InputStreamReader(stream, StandardCharsets.UTF_8))) {
                    String l;
                    while ((l = br.readLine()) != null) sb.append(l);
                }
            }
            return new HttpResult(code, sb.toString());
        } finally {
            conn.disconnect();
        }
    }

    private void stopAll() {
        running.set(false);
        if (workerThread != null) {
            try { workerThread.join(800); } catch (InterruptedException ignored) {}
            workerThread = null;
        }
        if (auxThread != null) {
            try { auxThread.join(600); } catch (InterruptedException ignored) {}
            auxThread = null;
        }
        if (audioOutThread != null) {
            try { audioOutThread.join(600); } catch (InterruptedException ignored) {}
            audioOutThread = null;
        }
        releaseWakeLock();
    }

    private void broadcastStatus(String st) {
        currentStatus = st;
        Intent i = new Intent(ACTION_STATUS_BROADCAST);
        i.setPackage(getPackageName());
        i.putExtra("status", st);
        sendBroadcast(i);
        if ("IDLE".equals(st) || st.startsWith("ERROR")) {
            broadcastMeter(-90.0);
        }
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm != null) nm.notify(101, buildNotification(st));
    }

    private void broadcastMeter(double db) {
        Intent i = new Intent(ACTION_METER_BROADCAST);
        i.setPackage(getPackageName());
        i.putExtra(EXTRA_LEVEL_DB, db);
        sendBroadcast(i);
    }

    private void createNotificationChannel() {
        NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "Virtual AUX Service", NotificationManager.IMPORTANCE_LOW);
        NotificationManager nm = (NotificationManager) getSystemService(NOTIFICATION_SERVICE);
        if (nm != null) nm.createNotificationChannel(ch);
    }

    private Notification buildNotification(String text) {
        return new Notification.Builder(this, CHANNEL_ID)
                .setContentTitle("Virtual AUX")
                .setContentText(text)
                .setSmallIcon(android.R.drawable.ic_btn_speak_now)
                .build();
    }

    @Override
    public void onDestroy() {
        stopAll();
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
