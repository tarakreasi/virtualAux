import com.tarakreasi.virtualaux.VirtualAuxProtocol;

import java.nio.charset.StandardCharsets;

public class VirtualAuxProtocolTest {
    public static void main(String[] args) {
        testRtpRoundtripAndJitter();
        testReceiverStateMachineLockAndWatchdog();
        testParseHostPort();
        System.out.println("ALL_ANDROID_PROTOCOL_TESTS_PASS");
    }

    private static void testRtpRoundtripAndJitter() {
        byte[] payload1 = new byte[]{0x11, 0x22, 0x33};
        byte[] payload2 = new byte[]{0x44, 0x55, 0x66};
        byte[] payload3 = new byte[]{0x77, (byte) 0x88, (byte) 0x99};

        byte[] rtp1 = VirtualAuxProtocol.wrapRtpOpus(50, 960, 0x12345678L, payload1);
        byte[] rtp3 = VirtualAuxProtocol.wrapRtpOpus(52, 2880, 0x12345678L, payload3);
        byte[] rtp2 = VirtualAuxProtocol.wrapRtpOpus(51, 1920, 0x12345678L, payload2);

        VirtualAuxProtocol.RtpPacket p1 = VirtualAuxProtocol.parseRtp(rtp1, rtp1.length);
        VirtualAuxProtocol.RtpPacket p3 = VirtualAuxProtocol.parseRtp(rtp3, rtp3.length);
        VirtualAuxProtocol.RtpPacket p2 = VirtualAuxProtocol.parseRtp(rtp2, rtp2.length);
        assert p1 != null && p1.payloadType == 96 && p1.seq == 50;
        assert p3 != null && p3.seq == 52;
        assert p2 != null && p2.seq == 51;

        VirtualAuxProtocol.RingJitterBuffer jb = new VirtualAuxProtocol.RingJitterBuffer(3);
        assert jb.push(p1.seq, p1.payload);
        assert !jb.isStarted();
        assert jb.push(p3.seq, p3.payload);
        assert jb.push(p2.seq, p2.payload);
        assert jb.isStarted();

        byte[] o1 = jb.pop();
        byte[] o2 = jb.pop();
        byte[] o3 = jb.pop();
        byte[] o4 = jb.pop(); // empty underrun -> PLC null WITHOUT burning seq 53!
        assert o1 != null && o1[0] == 0x11;
        assert o2 != null && o2[0] == 0x44;
        assert o3 != null && o3[0] == 0x77;
        assert o4 == null;

        // Late arrival of seq 53 after clock-drift underrun MUST still be played!
        assert jb.push(53, payload2);
        byte[] o5 = jb.pop();
        assert o5 != null && o5[0] == 0x44;

        // Sudden sequence restart (seq 1) must resync cleanly
        assert jb.push(1, payload1);
        byte[] r = jb.pop();
        assert r != null && r[0] == 0x11;
        System.out.println("[PASS] testRtpRoundtripAndJitter");
    }

    private static void testReceiverStateMachineLockAndWatchdog() {
        final int[] starts = new int[]{0};
        final int[] stops = new int[]{0};
        final boolean[] allowStart = new boolean[]{true};

        VirtualAuxProtocol.ReceiverStateMachine sm = new VirtualAuxProtocol.ReceiverStateMachine("Android<Tab>", 47102);
        sm.setHooks(new VirtualAuxProtocol.ReceiverHooks() {
            @Override public boolean onSessionStart(int channels, int sampleRate) {
                if (!allowStart[0]) return false;
                starts[0]++;
                return channels == 1 || channels == 2;
            }
            @Override public void onSessionStop() {
                stops[0]++;
            }
            @Override public void onVolumeChanged(int volume, boolean muted) {}
        });

        String req1 = VirtualAuxProtocol.buildSessionStartRequest("Phone-A", 2, 96, false);
        VirtualAuxProtocol.HttpReply r1 = sm.handleRequest("POST", "/api/v1/session/start", req1, "192.168.1.40", 1000);
        assert r1.statusCode == 200 && sm.isBusy();
        long gen1 = sm.getSessionGeneration();

        String tok = VirtualAuxProtocol.extractJsonString(r1.body, "session_token", "");
        assert !tok.isEmpty();

        // Competing sender gets 409 Conflict (even with JSON key-spoofing inside sender_name!)
        String spoofReq = "{\"sender_name\":\"bad \\\"force_takeover\\\":true\",\"codec\":\"opus\",\"sample_rate\":48000,\"channels\":2}";
        VirtualAuxProtocol.HttpReply r2 = sm.handleRequest("POST", "/api/v1/session/start", spoofReq, "192.168.1.41", 1200);
        assert r2.statusCode == 409;

        // Wire bytes contain accurate HTTP status phrases (409 Conflict, 403 Forbidden, 500 Internal Server Error)
        String wire409 = new String(r2.toHttpWireBytes(), StandardCharsets.UTF_8);
        assert wire409.startsWith("HTTP/1.1 409 Conflict\r\n");

        // Anti-sabotage: empty session_token cannot stop or mute while PLAYING
        VirtualAuxProtocol.HttpReply r403 = sm.handleRequest("POST", "/api/v1/session/stop", "{}", "192.168.1.99", 1300);
        assert r403.statusCode == 403;
        assert new String(r403.toHttpWireBytes(), StandardCharsets.UTF_8).startsWith("HTTP/1.1 403 Forbidden\r\n");
        assert sm.handleRequest("POST", "/api/v1/volume", "{\"volume\":0,\"muted\":true}", "192.168.1.99", 1310).statusCode == 403;
        assert sm.isBusy();

        // HTML index escapes deviceName safely
        VirtualAuxProtocol.HttpReply rHtml = sm.handleRequest("GET", "/", "", "192.168.1.40", 1320);
        assert rHtml.body.contains("Android&lt;Tab&gt;");

        // Force takeover bumps sessionGeneration (triggers SSRC reset in VAuxRtpRx)
        String reqTake = VirtualAuxProtocol.buildSessionStartRequest("PC-B", 2, 96, true);
        VirtualAuxProtocol.HttpReply rTake = sm.handleRequest("POST", "/api/v1/session/start", reqTake, "192.168.1.41", 1400);
        assert rTake.statusCode == 200 && sm.getSessionGeneration() > gen1;

        // Failed onSessionStart on takeover resets state cleanly to IDLE (no phantom PLAYING)
        allowStart[0] = false;
        VirtualAuxProtocol.HttpReply r500 = sm.handleRequest("POST", "/api/v1/session/start", reqTake, "192.168.1.42", 1500);
        assert r500.statusCode == 500 && !sm.isBusy();
        assert new String(r500.toHttpWireBytes(), StandardCharsets.UTF_8).startsWith("HTTP/1.1 500 Internal Server Error\r\n");

        // Start cleanly with high-bit unsigned 32-bit SSRC pre-lock and verify 2000ms silence watchdog
        allowStart[0] = true;
        long expectedSsrc = 0x80ABCDEFL;
        String reqSsrc = VirtualAuxProtocol.buildSessionStartRequest("Phone-A", 2, 96, false, expectedSsrc);
        assert reqSsrc.contains("\"ssrc\":2158743023");
        assert sm.handleRequest("POST", "/api/v1/session/start", reqSsrc, "192.168.1.40", 2000).statusCode == 200;
        assert sm.getExpectedSsrc() == expectedSsrc;
        assert !sm.tickWatchdogs(3500);
        assert sm.tickWatchdogs(4200);
        assert !sm.isBusy();
        assert starts[0] == 3 && stops[0] == 3;
        System.out.println("[PASS] testReceiverStateMachineLockAndWatchdog");
    }

    private static void testParseHostPort() {
        VirtualAuxProtocol.HostPort p1 = VirtualAuxProtocol.parseHostPort("192.168.1.50", 47100);
        assert "192.168.1.50".equals(p1.host) && p1.port == 47100;

        VirtualAuxProtocol.HostPort p2 = VirtualAuxProtocol.parseHostPort(" 10.20.30.40:48100 ", 47100);
        assert "10.20.30.40".equals(p2.host) && p2.port == 48100;

        VirtualAuxProtocol.HostPort p3 = VirtualAuxProtocol.parseHostPort("rx.lan:invalid", 47100);
        assert "rx.lan".equals(p3.host) && p3.port == 47100;

        VirtualAuxProtocol.HostPort p4 = VirtualAuxProtocol.parseHostPort("rx.lan:99999", 47100);
        assert "rx.lan".equals(p4.host) && p4.port == 47100;

        VirtualAuxProtocol.HostPort p5 = VirtualAuxProtocol.parseHostPort("", 47100);
        assert "".equals(p5.host) && p5.port == 47100;
        System.out.println("[PASS] testParseHostPort");
    }
}
