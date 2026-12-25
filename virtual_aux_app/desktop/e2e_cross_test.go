//go:build e2e

package main

import (
	"fmt"
	"math"
	"net"
	"net/http/httptest"
	"net/url"
	"os"
	"os/exec"
	"strconv"
	"testing"
	"time"
)

func TestCrossComponentCppAndGoE2E(t *testing.T) {
	bridgeBin := os.Getenv("VAUX_CPP_BRIDGE")
	cppRxCtrlStr := os.Getenv("VAUX_CPP_RX_CTRL")
	if bridgeBin == "" || cppRxCtrlStr == "" {
		t.Fatal("VAUX_CPP_BRIDGE and VAUX_CPP_RX_CTRL must be set")
	}
	cppCtrlPort, err := strconv.Atoi(cppRxCtrlStr)
	if err != nil {
		t.Fatal(err)
	}

	// 1. Go Sender -> C++ Hardware Receiver Simulation (Stereo + 409 Conflict check)
	client := NewCtrlClient()
	res, code, err := client.StartSession("127.0.0.1", cppCtrlPort, SessionStartRequest{
		SenderName: "Go-Desktop-TX", Codec: "opus", SampleRate: SampleRate, Channels: 2, BitrateKbps: 96,
	})
	if err != nil || code != 200 || res.SessionToken == "" {
		t.Fatalf("Go->C++ session start failed: code=%d err=%v", code, err)
	}

	// Competing sender must get 409 Conflict
	_, codeConflict, _ := client.StartSession("127.0.0.1", cppCtrlPort, SessionStartRequest{
		SenderName: "Hijack-TX", Codec: "opus", SampleRate: SampleRate, Channels: 2,
	})
	if codeConflict != 409 {
		t.Fatalf("expected 409 Conflict on busy C++ Receiver, got %d", codeConflict)
	}

	enc, err := NewOpusEncoderSession(2, 96, 1)
	if err != nil {
		t.Fatal(err)
	}
	udpOut, err := net.DialUDP("udp4", nil, &net.UDPAddr{IP: net.ParseIP("127.0.0.1"), Port: res.RtpPort})
	if err != nil {
		t.Fatal(err)
	}
	pcm := make([]int16, FrameSamples*2)
	for i := 0; i < FrameSamples; i++ {
		s := int16(12000 * math.Sin(2*math.Pi*880.0*float64(i)/float64(SampleRate)))
		pcm[i*2] = s
		pcm[i*2+1] = s
	}
	for p := 0; p < 20; p++ {
		pkt, err := enc.EncodeRTP(pcm)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := udpOut.Write(pkt); err != nil {
			t.Fatal(err)
		}
		time.Sleep(18 * time.Millisecond)
	}
	time.Sleep(25 * time.Millisecond)

	st, err := client.GetStatus("127.0.0.1", cppCtrlPort)
	if err != nil {
		t.Fatal(err)
	}
	if st.State != "PLAYING" || st.RxPackets < 15 || st.LevelDB <= -35.0 {
		t.Fatalf("Go->C++ receiver status mismatch: %+v", st)
	}
	client.StopSession("127.0.0.1", cppCtrlPort, res.SessionToken)
	udpOut.Close()

	// 2. C++ Hardware Sender Simulation -> Go Desktop Receiver (Stereo & Mono)
	for _, ch := range []int{2, 1} {
		probe, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 0})
		if err != nil {
			t.Fatal(err)
		}
		rtpPort := probe.LocalAddr().(*net.UDPAddr).Port
		probe.Close()

		eng := NewSoftReceiverEngine(rtpPort, true)
		srv := NewReceiverServer(fmt.Sprintf("Go-RX-%dch", ch), 0, rtpPort, eng)
		ts := httptest.NewServer(srv.Handler())
		u, _ := url.Parse(ts.URL)
		gh, pstr, _ := net.SplitHostPort(u.Host)
		gp, _ := strconv.Atoi(pstr)

		// Desktop app MUST reject Hardware-only pcm24 with 400 Bad Request
		_, codePcm, _ := NewCtrlClient().StartSession(gh, gp, SessionStartRequest{
			SenderName: "HW-P2P", Codec: "pcm24", SampleRate: SampleRate, Channels: 2,
		})
		if codePcm != 400 {
			t.Fatalf("expected Desktop Go Receiver to reject pcm24 with 400, got %d", codePcm)
		}

		cmd := exec.Command(bridgeBin, "127.0.0.1", pstr, strconv.Itoa(ch), strconv.Itoa(ch*48), "opus")
		out, err := cmd.CombinedOutput()
		ts.Close()
		eng.OnSessionStopped()
		if err != nil {
			t.Fatalf("C++->Go ch=%d failed: %v\n%s", ch, err, string(out))
		}
		t.Logf("C++->Go ch=%d output: %s", ch, string(out))
	}
}
