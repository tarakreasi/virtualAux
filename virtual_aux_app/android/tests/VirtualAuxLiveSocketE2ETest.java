import com.tarakreasi.virtualaux.VirtualAuxProtocol;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

public class VirtualAuxLiveSocketE2ETest {

    public static void main(String[] args) throws Exception {
        runJavaSelfLoopbackSocketE2E();
        if (args.length >= 2) {
            int cppRxCtrlPort = Integer.parseInt(args[0]);
            String cppTxBin = args[1];
            runJavaClientAgainstCppReceiver(cppRxCtrlPort);
            runCppSenderAgainstJavaReceiver(cppTxBin);
        }
        System.out.println("ALL_ANDROID_LIVE_SOCKET_E2E_PASS");
    }

    private static void runJavaSelfLoopbackSocketE2E() throws Exception {
        DatagramSocket udp = new DatagramSocket(0, InetAddress.getByName("127.0.0.1"));
        int rtpPort = udp.getLocalPort();
        ServerSocket tcp = new ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"));
        int ctrlPort = tcp.getLocalPort();
        udp.setSoTimeout(200);
        tcp.setSoTimeout(200);

        VirtualAuxProtocol.ReceiverStateMachine sm = new VirtualAuxProtocol.ReceiverStateMachine("Java-Live-RX", rtpPort);
        VirtualAuxProtocol.RingJitterBuffer jb = new VirtualAuxProtocol.RingJitterBuffer(3);
        AtomicBoolean run = new AtomicBoolean(true);
        AtomicLong rxCount = new AtomicLong(0);

        Thread udpThr = new Thread(() -> {
            byte[] buf = new byte[1536];
            while (run.get()) {
                try {
                    DatagramPacket p = new DatagramPacket(buf, buf.length);
                    udp.receive(p);
                    VirtualAuxProtocol.RtpPacket rtp = VirtualAuxProtocol.parseRtp(p.getData(), p.getLength());
                    if (rtp != null && rtp.payloadType == 96 && sm.isBusy()) {
                        jb.push(rtp.seq, rtp.payload);
                        long cnt = rxCount.incrementAndGet();
                        sm.updateAudioTelemetry(-14.0, cnt, 0, System.currentTimeMillis());
                    }
                } catch (Exception ignored) {}
            }
        });
        Thread httpThr = new Thread(() -> {
            while (run.get()) {
                try {
                    handleHttp(tcp.accept(), sm);
                } catch (Exception ignored) {}
            }
        });
        udpThr.start();
        httpThr.start();

        String base = "http://127.0.0.1:" + ctrlPort;
        HttpRes r1 = post(base + "/api/v1/session/start",
                VirtualAuxProtocol.buildSessionStartRequest("Java-TX-A", 2, 96, false));
        assert r1.code == 200;
        HttpRes rConflict = post(base + "/api/v1/session/start",
                VirtualAuxProtocol.buildSessionStartRequest("Java-TX-B", 2, 96, false));
        assert rConflict.code == 409;
        HttpRes rTake = post(base + "/api/v1/session/start",
                VirtualAuxProtocol.buildSessionStartRequest("Java-TX-B", 2, 96, true));
        assert rTake.code == 200;
        String tok = VirtualAuxProtocol.extractJsonString(rTake.body, "session_token", "");

        DatagramSocket txUdp = new DatagramSocket();
        for (int i = 0; i < 10; i++) {
            byte[] pkt = VirtualAuxProtocol.wrapRtpOpus(100 + i, i * 960L, 0x11223344L, new byte[]{0x01, 0x02, 0x03, 0x04});
            txUdp.send(new DatagramPacket(pkt, pkt.length, InetAddress.getByName("127.0.0.1"), rtpPort));
            Thread.sleep(5);
        }
        Thread.sleep(40);
        HttpRes st = get(base + "/api/v1/status");
        assert st.code == 200;
        assert VirtualAuxProtocol.extractJsonString(st.body, "state", "").equals("PLAYING");
        assert VirtualAuxProtocol.extractJsonInt(st.body, "rx_packets", 0) == 10;

        HttpRes stop = post(base + "/api/v1/session/stop", "{\"session_token\":\"" + tok + "\"}");
        assert stop.code == 200;

        txUdp.close();
        run.set(false);
        udp.close();
        tcp.close();
        udpThr.join(500);
        httpThr.join(500);
        System.out.println("[PASS] runJavaSelfLoopbackSocketE2E");
    }

    private static void runJavaClientAgainstCppReceiver(int cppCtrlPort) throws Exception {
        String base = "http://127.0.0.1:" + cppCtrlPort;
        HttpRes stBefore = get(base + "/api/v1/status");
        assert stBefore.code == 200;
        assert VirtualAuxProtocol.extractJsonString(stBefore.body, "state", "").equals("IDLE");

        // Send PCM24 negative test check? No, C++ HW supports PCM24, verify Java TX Opus handshake -> lock -> stop!
        HttpRes r1 = post(base + "/api/v1/session/start",
                VirtualAuxProtocol.buildSessionStartRequest("Android-App-E2E", 2, 96, false));
        assert r1.code == 200;
        String tok = VirtualAuxProtocol.extractJsonString(r1.body, "session_token", "");
        int rtpPort = VirtualAuxProtocol.extractJsonInt(r1.body, "rtp_port", 47102);

        DatagramSocket txUdp = new DatagramSocket();
        // Minimal valid Opus DTX/silence frame (TOC byte 0xF8 20ms stereo)
        byte[] dummyOpus = new byte[]{(byte) 0xFC, (byte) 0xFF, (byte) 0xFE};
        for (int i = 0; i < 6; i++) {
            byte[] pkt = VirtualAuxProtocol.wrapRtpOpus(1 + i, i * 960L, 0x414E4452L, dummyOpus);
            txUdp.send(new DatagramPacket(pkt, pkt.length, InetAddress.getByName("127.0.0.1"), rtpPort));
            Thread.sleep(15);
        }
        Thread.sleep(30);
        HttpRes stPlay = get(base + "/api/v1/status");
        assert stPlay.code == 200 : "stPlay.code=" + stPlay.code;
        assert VirtualAuxProtocol.extractJsonString(stPlay.body, "state", "").equals("PLAYING") : "stPlay=" + stPlay.body;
        assert VirtualAuxProtocol.extractJsonInt(stPlay.body, "rx_packets", 0) >= 5 : "stPlay=" + stPlay.body;

        HttpRes stop = post(base + "/api/v1/session/stop", "{\"session_token\":\"" + tok + "\"}");
        assert stop.code == 200 : "stop.code=" + stop.code + " body=" + stop.body + " tok=" + tok + " r1=" + r1.body;
        txUdp.close();
        System.out.println("[PASS] runJavaClientAgainstCppReceiver");
    }

    private static void runCppSenderAgainstJavaReceiver(String cppTxBin) throws Exception {
        DatagramSocket udp = new DatagramSocket(0, InetAddress.getByName("127.0.0.1"));
        int rtpPort = udp.getLocalPort();
        ServerSocket tcp = new ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"));
        int ctrlPort = tcp.getLocalPort();
        udp.setSoTimeout(200);
        tcp.setSoTimeout(200);

        VirtualAuxProtocol.ReceiverStateMachine sm = new VirtualAuxProtocol.ReceiverStateMachine("Android-Tab-E2E", rtpPort);
        AtomicBoolean run = new AtomicBoolean(true);
        AtomicLong rxCount = new AtomicLong(0);

        Thread udpThr = new Thread(() -> {
            byte[] buf = new byte[1536];
            while (run.get()) {
                try {
                    DatagramPacket p = new DatagramPacket(buf, buf.length);
                    udp.receive(p);
                    VirtualAuxProtocol.RtpPacket rtp = VirtualAuxProtocol.parseRtp(p.getData(), p.getLength());
                    if (rtp != null && rtp.payloadType == 96 && sm.isBusy()) {
                        long cnt = rxCount.incrementAndGet();
                        sm.updateAudioTelemetry(-12.5, cnt, 0, System.currentTimeMillis());
                    }
                } catch (Exception ignored) {}
            }
        });
        Thread httpThr = new Thread(() -> {
            while (run.get()) {
                try {
                    handleHttp(tcp.accept(), sm);
                } catch (Exception ignored) {}
            }
        });
        udpThr.start();
        httpThr.start();

        Process p = new ProcessBuilder(cppTxBin, "127.0.0.1", String.valueOf(ctrlPort), "2", "96", "opus")
                .inheritIO().start();
        int exit = p.waitFor();
        assert exit == 0;
        assert rxCount.get() >= 15;

        run.set(false);
        udp.close();
        tcp.close();
        udpThr.join(500);
        httpThr.join(500);
        System.out.println("[PASS] runCppSenderAgainstJavaReceiver (rxPackets=" + rxCount.get() + ")");
    }

    private static void handleHttp(Socket s, VirtualAuxProtocol.ReceiverStateMachine sm) {
        try (Socket sock = s) {
            sock.setSoTimeout(2000);
            BufferedReader reader = new BufferedReader(new InputStreamReader(sock.getInputStream(), StandardCharsets.UTF_8));
            String reqLine = reader.readLine();
            if (reqLine == null) return;
            String[] parts = reqLine.split(" ");
            if (parts.length < 2) return;
            int contentLen = 0;
            String line;
            while ((line = reader.readLine()) != null && !line.isEmpty()) {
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
            String remoteIp = sock.getInetAddress() != null ? sock.getInetAddress().getHostAddress() : "127.0.0.1";
            VirtualAuxProtocol.HttpReply rep = sm.handleRequest(parts[0], parts[1], body, remoteIp, System.currentTimeMillis());
            OutputStream os = sock.getOutputStream();
            os.write(rep.toHttpWireBytes());
            os.flush();
        } catch (Exception ignored) {}
    }

    private static final class HttpRes {
        final int code;
        final String body;
        HttpRes(int code, String body) { this.code = code; this.body = body; }
    }

    private static HttpRes get(String u) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(u).openConnection();
        c.setConnectTimeout(2000);
        c.setReadTimeout(2000);
        int code = c.getResponseCode();
        BufferedReader br = new BufferedReader(new InputStreamReader(
                code >= 400 ? c.getErrorStream() : c.getInputStream(), StandardCharsets.UTF_8));
        StringBuilder sb = new StringBuilder();
        String l;
        while ((l = br.readLine()) != null) sb.append(l);
        c.disconnect();
        return new HttpRes(code, sb.toString());
    }

    private static HttpRes post(String u, String json) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(u).openConnection();
        c.setRequestMethod("POST");
        c.setConnectTimeout(2000);
        c.setReadTimeout(2000);
        c.setDoOutput(true);
        c.setRequestProperty("Content-Type", "application/json");
        try (OutputStream os = c.getOutputStream()) {
            os.write(json.getBytes(StandardCharsets.UTF_8));
        }
        int code = c.getResponseCode();
        BufferedReader br = new BufferedReader(new InputStreamReader(
                code >= 400 ? c.getErrorStream() : c.getInputStream(), StandardCharsets.UTF_8));
        StringBuilder sb = new StringBuilder();
        String l;
        while ((l = br.readLine()) != null) sb.append(l);
        c.disconnect();
        return new HttpRes(code, sb.toString());
    }
}
