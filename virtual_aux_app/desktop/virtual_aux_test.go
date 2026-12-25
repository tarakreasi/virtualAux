package main

import (
	"encoding/binary"
	"fmt"
	"math"
	"net"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	fyneTest "fyne.io/fyne/v2/test"
)

func TestMDNSAnnouncementRoundtrip(t *testing.T) {
	pkt := BuildMDNSAnnouncement("Lobby-Amp-Aux", net.IPv4(192, 168, 10, 44), 47100, 47102, 2, false, "esp32", 120)
	recs := ParseMDNSPacket(pkt, "192.168.10.44")
	if len(recs) != 1 {
		t.Fatalf("expected 1 mDNS receiver, got %d", len(recs))
	}
	r := recs[0]
	if r.Name != "Lobby-Amp-Aux" || r.IP != "192.168.10.44" || r.CtrlPort != 47100 || r.RtpPort != 47102 || r.Channels != 2 || r.Busy || r.Platform != "esp32" {
		t.Fatalf("unexpected parsed mDNS record: %+v", r)
	}

	// Reject rogue multicast IP, loopback IP, & privileged port spoofing
	roguePkt := BuildMDNSAnnouncement("Rogue-Amp", net.IPv4(224, 0, 0, 251), 80, 53, 2, false, "rogue", 120)
	if rogueRecs := ParseMDNSPacket(roguePkt, ""); len(rogueRecs) != 0 {
		t.Fatalf("expected rogue mDNS record to be rejected, got %+v", rogueRecs)
	}
	loopbackPkt := BuildMDNSAnnouncement("Loop-Amp", net.IPv4(127, 0, 0, 1), 47100, 47102, 2, false, "rogue", 120)
	if lbRecs := ParseMDNSPacket(loopbackPkt, ""); len(lbRecs) != 0 {
		t.Fatalf("expected loopback mDNS record to be rejected, got %+v", lbRecs)
	}

	// Test DNS search domain parsing for multi-VLAN Unicast DNS discovery
	doms := ParseResolvSearchDomains("# generated\nsearch corp.lan audio.local\ndomain backup.lan\n")
	if len(doms) != 3 || doms[0] != "corp.lan" || doms[2] != "backup.lan" {
		t.Fatalf("unexpected search domains: %+v", doms)
	}
}

func TestSingleSenderLockAndTimeout(t *testing.T) {
	eng := NewSoftReceiverEngine(0, true)
	srv := NewReceiverServer("Test-Amp", 47100, 47102, eng)
	srv.timeoutMs = 150
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()
	defer eng.OnSessionStopped()

	u, _ := url.Parse(ts.URL)
	host, portStr, _ := net.SplitHostPort(u.Host)
	port, _ := strconv.Atoi(portStr)
	client := NewCtrlClient()

	// 1. Sender A starts session cleanly
	r1, code1, err := client.StartSession(host, port, SessionStartRequest{
		SenderName: "CS-1", Codec: "opus", SampleRate: 48000, Channels: 2,
	})
	if err != nil || code1 != 200 || r1.SessionToken == "" {
		t.Fatalf("sender A start failed: code=%d err=%v", code1, err)
	}

	// 2. Sender B rejected with 409 Conflict; empty-token sabotage on volume/stop rejected (403)
	_, code2, err2 := client.StartSession(host, port, SessionStartRequest{
		SenderName: "CS-2", Codec: "opus", SampleRate: 48000, Channels: 2,
	})
	if code2 != 409 || err2 == nil {
		t.Fatalf("expected 409 Conflict for second sender, got code=%d err=%v", code2, err2)
	}
	if err := client.SetVolume(host, port, "", 0, true); err == nil {
		t.Fatalf("expected empty-token SetVolume sabotage during PLAYING to fail")
	}
	client.StopSession(host, port, "")
	if !srv.IsBusy() {
		t.Fatalf("expected empty-token StopSession sabotage during PLAYING to be rejected")
	}

	// 3. Volume validation with token
	if err := client.SetVolume(host, port, r1.SessionToken, 65, true); err != nil {
		t.Fatalf("SetVolume failed: %v", err)
	}
	st, err := client.GetStatus(host, port)
	if err != nil || st.Volume != 65 || !st.Muted || st.State != "PLAYING" {
		t.Fatalf("unexpected status after volume: %+v err=%v", st, err)
	}

	// 4. Timeout releases lock back to IDLE
	time.Sleep(220 * time.Millisecond)
	srv.CheckTimeout(time.Now().UnixMilli())
	st2, _ := client.GetStatus(host, port)
	if st2.State != "IDLE" || srv.IsBusy() {
		t.Fatalf("expected IDLE after timeout, got %+v", st2)
	}
}

func TestOpusStereoAndMonoRTPAndLiveLoopbackE2E(t *testing.T) {
	// Test both Mono (ch=1) & Stereo (ch=2) RTP PT=96 encode -> UDP -> SoftReceiverEngine -> HTTP /status
	for _, ch := range []int{1, 2} {
		// Pick an ephemeral free UDP port cleanly
		probe, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 0})
		if err != nil {
			t.Fatal(err)
		}
		rtpPort := probe.LocalAddr().(*net.UDPAddr).Port
		probe.Close()

		eng := NewSoftReceiverEngine(rtpPort, true)
		srv := NewReceiverServer("E2E-Amp", 0, rtpPort, eng)
		ts := httptest.NewServer(srv.Handler())

		u, _ := url.Parse(ts.URL)
		host, portStr, _ := net.SplitHostPort(u.Host)
		ctrlPort, _ := strconv.Atoi(portStr)
		client := NewCtrlClient()

		res, code, err := client.StartSession(host, ctrlPort, SessionStartRequest{
			SenderName: fmt.Sprintf("CS-%dch", ch),
			Codec:      "opus",
			SampleRate: SampleRate,
			Channels:   ch,
		})
		if err != nil || code != 200 {
			t.Fatalf("ch=%d start failed: code=%d err=%v", ch, code, err)
		}

		enc, err := NewOpusEncoderSession(ch, 64*ch, 0)
		if err != nil {
			t.Fatal(err)
		}
		udpOut, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.ParseIP("127.0.0.1"), Port: res.RtpPort})
		if err != nil {
			t.Fatal(err)
		}

		pcm := make([]int16, FrameSamples*ch)
		for i := 0; i < FrameSamples; i++ {
			v := int16(8000 * math.Sin(2*math.Pi*440.0*float64(i)/float64(SampleRate)))
			if ch == 1 {
				pcm[i] = v
			} else {
				pcm[i*2] = v
				pcm[i*2+1] = int16(8000 * math.Sin(2*math.Pi*660.0*float64(i)/float64(SampleRate)))
			}
		}

		for p := 0; p < 15; p++ {
			rtpBytes, err := enc.EncodeRTP(pcm)
			if err != nil {
				t.Fatal(err)
			}
			if _, err := udpOut.Write(rtpBytes); err != nil {
				t.Fatal(err)
			}
			time.Sleep(18 * time.Millisecond)
		}
		time.Sleep(80 * time.Millisecond)

		st, err := client.GetStatus(host, ctrlPort)
		if err != nil {
			t.Fatal(err)
		}
		if st.State != "PLAYING" || st.Channels != ch || st.RxPackets < 12 || st.LevelDB <= -45.0 {
			t.Fatalf("ch=%d E2E status unexpected: %+v", ch, st)
		}

		client.StopSession(host, ctrlPort, res.SessionToken)
		stAfter, _ := client.GetStatus(host, ctrlPort)
		if stAfter.State != "IDLE" {
			t.Fatalf("ch=%d expected IDLE after stop, got %s", ch, stAfter.State)
		}

		udpOut.Close()
		eng.OnSessionStopped()
		ts.Close()
	}
}

func TestForceTakeoverAndWavResampleAndPlaylistGuard(t *testing.T) {
	eng := NewSoftReceiverEngine(0, true)
	srv := NewReceiverServer("Lobby-Takeover", 47100, 47102, eng)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()
	defer eng.OnSessionStopped()

	u, _ := url.Parse(ts.URL)
	host, portStr, _ := net.SplitHostPort(u.Host)
	port, _ := strconv.Atoi(portStr)
	client := NewCtrlClient()

	// 1. Sender A connects
	rA, codeA, err := client.StartSession(host, port, SessionStartRequest{
		SenderName: "CS-A", Codec: "opus", SampleRate: SampleRate, Channels: 2,
	})
	if err != nil || codeA != 200 {
		t.Fatalf("Sender A failed: %d %v", codeA, err)
	}

	// 2. Sender B uses ForceTakeover: true with SSRC pre-lock -> steals lock & rejects lingering old SSRC
	rB, codeB, err := client.StartSession(host, port, SessionStartRequest{
		SenderName: "CS-B", Codec: "opus", SampleRate: SampleRate, Channels: 1, SSRC: 0x22334455, ForceTakeover: true,
	})
	if err != nil || codeB != 200 || rB.SessionToken == rA.SessionToken {
		t.Fatalf("ForceTakeover failed: code=%d err=%v", codeB, err)
	}
	eng.mu.Lock()
	lockedOK := eng.hasSSRC && eng.lockedSSRC == 0x22334455
	eng.mu.Unlock()
	if !lockedOK {
		t.Fatalf("expected SoftReceiverEngine to pre-lock SSRC 0x22334455 on ForceTakeover")
	}
	if err := client.Keepalive(host, port, rA.SessionToken); err == nil {
		t.Fatalf("expected old Sender A keepalive to be rejected after ForceTakeover")
	}
	if err := client.Keepalive(host, port, rB.SessionToken); err != nil {
		t.Fatalf("expected Sender B keepalive to succeed: %v", err)
	}

	// 3. Test 44.1 kHz Stereo -> 48 kHz Mono WAV decode & linear resample
	tmpDir := t.TempDir()
	wavPath := filepath.Join(tmpDir, "test_44k.wav")
	const inRate = 44100
	const numFrames = 441 // 10ms @ 44.1kHz
	dataBytes := numFrames * 2 * 2
	buf := make([]byte, 44+dataBytes)
	copy(buf[0:4], "RIFF")
	binary.LittleEndian.PutUint32(buf[4:8], uint32(36+dataBytes))
	copy(buf[8:12], "WAVE")
	copy(buf[12:16], "fmt ")
	binary.LittleEndian.PutUint32(buf[16:20], 16)
	binary.LittleEndian.PutUint16(buf[20:22], 1) // PCM
	binary.LittleEndian.PutUint16(buf[22:24], 2) // Stereo
	binary.LittleEndian.PutUint32(buf[24:28], inRate)
	binary.LittleEndian.PutUint32(buf[28:32], inRate*4)
	binary.LittleEndian.PutUint16(buf[32:34], 4)
	binary.LittleEndian.PutUint16(buf[34:36], 16)
	copy(buf[36:40], "data")
	binary.LittleEndian.PutUint32(buf[40:44], uint32(dataBytes))
	for i := 0; i < numFrames; i++ {
		s := uint16(int16(10000))
		binary.LittleEndian.PutUint16(buf[44+i*4:44+i*4+2], s)
		binary.LittleEndian.PutUint16(buf[44+i*4+2:44+i*4+4], s)
	}
	if err := os.WriteFile(wavPath, buf, 0644); err != nil {
		t.Fatal(err)
	}
	pcmOut, err := DecodeAudioFile48k(wavPath, 1)
	if err != nil || len(pcmOut) < 470 || len(pcmOut) > 490 {
		t.Fatalf("unexpected resampled mono WAV length=%d err=%v", len(pcmOut), err)
	}

	// 4. Test constant-memory streaming WAV decoder yields exact 960-sample 48 kHz frames
	stopCh := make(chan struct{})
	streamedFrames := 0
	if err := StreamAudioFile48k(wavPath, 2, stopCh, func(frame []int16) bool {
		if len(frame) != FrameSamples*2 {
			t.Fatalf("expected %d samples per frame, got %d", FrameSamples*2, len(frame))
		}
		streamedFrames++
		return true
	}); err != nil || streamedFrames == 0 {
		t.Fatalf("StreamAudioFile48k failed: frames=%d err=%v", streamedFrames, err)
	}

	// 5. Reject malformed WAV claiming huge chunk size without OOM panic
	badWav := filepath.Join(tmpDir, "bogus.wav")
	bogus := make([]byte, 44)
	copy(bogus[0:4], "RIFF")
	binary.LittleEndian.PutUint32(bogus[4:8], 36)
	copy(bogus[8:12], "WAVE")
	copy(bogus[12:16], "fmt ")
	binary.LittleEndian.PutUint32(bogus[16:20], 16)
	binary.LittleEndian.PutUint16(bogus[20:22], 1)
	binary.LittleEndian.PutUint16(bogus[22:24], 2)
	binary.LittleEndian.PutUint32(bogus[24:28], 48000)
	binary.LittleEndian.PutUint16(bogus[34:36], 16)
	copy(bogus[36:40], "data")
	binary.LittleEndian.PutUint32(bogus[40:44], 0x7FFFFFFF)
	_ = os.WriteFile(badWav, bogus, 0644)
	if _, err := DecodeAudioFile48k(badWav, 2); err == nil {
		t.Fatalf("expected bogus 2GB WAV header to be rejected safely")
	}

	// 6. Test PulseAudio sink-input & sink monitor parsers + stereo-to-mono downmix (BGM parity)
	sinkInputsRaw := "Sink Input #42\n\tapplication.name = \"Firefox\"\n\tmedia.name = \"YouTube Audio\"\nSink Input #43\n\tapplication.name = \"VLC\"\n\tmedia.name = \"Playback\"\n"
	parsedStreams := ParsePulseSinkInputs(sinkInputsRaw)
	if len(parsedStreams) != 2 || parsedStreams[0].Kind != "parec-stream" || parsedStreams[0].ID != "42" ||
		!strings.Contains(parsedStreams[0].Name, "Firefox - YouTube Audio") {
		t.Fatalf("unexpected parsed sink-inputs: %+v", parsedStreams)
	}
	if strings.Contains(parsedStreams[1].Name, "Playback") {
		t.Fatalf("generic media.name 'Playback' should be omitted: %+v", parsedStreams[1])
	}
	parsedSinks := ParsePulseShortSinks("0\talsa_output.pci-0000_00_1f.3.analog-stereo\tPipeWire\ts32le 2ch 48000Hz\tRUNNING\n")
	if len(parsedSinks) != 1 || parsedSinks[0].Kind != "parec-device" ||
		parsedSinks[0].ID != "alsa_output.pci-0000_00_1f.3.analog-stereo.monitor" {
		t.Fatalf("unexpected parsed sinks: %+v", parsedSinks)
	}
	stereoRaw := make([]byte, 8) // 2 frames stereo (L=1000, R=3000) -> mono 2000
	for f := 0; f < 2; f++ {
		binary.LittleEndian.PutUint16(stereoRaw[f*4:f*4+2], uint16(int16(1000)))
		binary.LittleEndian.PutUint16(stereoRaw[f*4+2:f*4+4], uint16(int16(3000)))
	}
	monoOut := make([]int16, 2)
	Stereo48kBytesToPCM(stereoRaw, 1, monoOut)
	if monoOut[0] != 2000 || monoOut[1] != 2000 {
		t.Fatalf("expected mono downmix [2000, 2000], got %+v", monoOut)
	}
}

func TestSafeStatusLineAndConcurrentSenderStatusRace(t *testing.T) {
	testApp := fyneTest.NewApp()
	defer testApp.Quit()

	statusLine := NewSafeStatusLine("Siap")
	s := NewDesktopSender()
	s.mu.Lock()
	s.running = true
	s.remoteSummary = "Virtual-AUX-RX-01"
	s.mu.Unlock()
	s.onStatus = func(_ bool, _ string, txt string, _ float64) {
		statusLine.SetText(txt)
	}

	var wg sync.WaitGroup
	for g := 0; g < 4; g++ {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			for i := 0; i < 150; i++ {
				if id%2 == 0 {
					s.emitLiveAudioStatus("Audio PC", -14.5)
				} else {
					s.setRemoteStatus(fmt.Sprintf("Virtual-AUX-RX-01 (2 ch • RX %d)", i))
				}
			}
		}(g)
	}
	wg.Wait()
}

func TestL3SubnetExpansionParallelProbeAndKeepaliveExpiry(t *testing.T) {
	// 1. Verify CIDR expansion caps safely and parses mixed host/CIDR/IP:port hints
	targets := ExpandSubnetTargets("10.20.30.0/30, 192.168.110.249:47100, audio.corp.lan")
	if len(targets) != 4 || targets[0] != "10.20.30.1" || targets[1] != "10.20.30.2" ||
		targets[2] != "192.168.110.249" || targets[3] != "audio.corp.lan" {
		t.Fatalf("unexpected ExpandSubnetTargets result: %+v", targets)
	}
	if tooWide := ExpandSubnetTargets("10.0.0.0/16"); len(tooWide) != 0 {
		t.Fatalf("expected /16 CIDR to be rejected to avoid LAN flood, got %d entries", len(tooWide))
	}

	// 2. Verify parallel HTTP L3 unicast discovery against httptest server (no mDNS multicast)
	eng := NewSoftReceiverEngine(0, true)
	srv := NewReceiverServer("L3-Rack-01", 47100, 47102, eng)
	ts := httptest.NewServer(srv.Handler())
	defer ts.Close()
	defer eng.OnSessionStopped()

	u, _ := url.Parse(ts.URL)
	host, portStr, _ := net.SplitHostPort(u.Host)
	port, _ := strconv.Atoi(portStr)

	found := BrowseReceiversL3(400*time.Millisecond, port, host)
	matched := false
	for _, r := range found {
		if r.IP == host && r.CtrlPort == port && r.Name == "L3-Rack-01" {
			matched = true
		}
	}
	if !matched {
		t.Fatalf("expected BrowseReceiversL3 to find unicast server %s:%d, got %+v", host, port, found)
	}

	// 3. Verify Keepalive classifies HTTP 409 as ErrSessionExpired (distinct from transient L3 timeout)
	client := NewCtrlClient()
	if err := client.Keepalive(host, port, "stale-token"); err != ErrSessionExpired {
		t.Fatalf("expected ErrSessionExpired on invalid/replaced session keepalive, got %v", err)
	}
}

func TestRecentTargetsMergeAndMuteStatusIndicator(t *testing.T) {
	// 1. mergeRecentTargets deduplicates, prepends newest, ignores /24 CIDRs, and caps at 5
	merged := mergeRecentTargets("10.10.1.5, 192.168.110.249, 10.20.30.0/24, 172.16.0.10, 172.16.0.11, 172.16.0.12", "192.168.110.249", 5)
	expected := "192.168.110.249,10.10.1.5,172.16.0.10,172.16.0.11,172.16.0.12"
	if merged != expected {
		t.Fatalf("expected merged recent_targets=%q, got %q", expected, merged)
	}
	if skipped := mergeRecentTargets("10.10.1.5", "10.10.1.0/24", 5); skipped != "10.10.1.5" {
		t.Fatalf("expected CIDR input not to be stored in recent_targets, got %q", skipped)
	}

	// 2. Muted status indicator appears in formatLiveStatusText and SetVolume refreshes live UI text
	if got := formatLiveStatusText("Audio PC", "192.168.110.249", true); got != "Audio PC -> 192.168.110.249 [MUTE]" {
		t.Fatalf("unexpected muted status text: %q", got)
	}
	if got := formatLiveStatusText("Audio PC", "192.168.110.249", false); got != "Audio PC -> 192.168.110.249" {
		t.Fatalf("unexpected unmuted status text: %q", got)
	}

	s := NewDesktopSender()
	var lastTxt string
	s.mu.Lock()
	s.running = true
	s.liveSource = "Audio PC"
	s.remoteSummary = "192.168.110.249"
	s.mu.Unlock()
	s.onStatus = func(_ bool, _ string, txt string, _ float64) {
		lastTxt = txt
	}
	s.SetVolume(80, true)
	if !strings.Contains(lastTxt, "[MUTE]") {
		t.Fatalf("expected [MUTE] in status after SetVolume(80, true), got %q", lastTxt)
	}
	s.SetVolume(80, false)
	if strings.Contains(lastTxt, "[MUTE]") {
		t.Fatalf("expected [MUTE] cleared after SetVolume(80, false), got %q", lastTxt)
	}
}
