//go:build !windows

package main

import (
	"io"
	"os"
	"os/exec"
	"runtime"
	"strings"

	"github.com/gen2brain/malgo"
)

func platformExtraAudioDevices(sourceMode string) ([]CaptureDeviceInfo, bool) {
	// On Linux, `parec` captures real Desktop/PipeWire/PulseAudio monitor & per-app audio streams
	if runtime.GOOS == "linux" && sourceMode == "system" {
		if _, err := exec.LookPath("parec"); err == nil {
			opts := []CaptureDeviceInfo{
				{ID: "@DEFAULT_MONITOR@", Kind: "parec-device", Name: "Audio PC Utama (Monitor Default)"},
			}
			if out, err := exec.Command("pactl", "list", "sink-inputs").Output(); err == nil {
				opts = append(opts, ParsePulseSinkInputs(string(out))...)
			}
			if out, err := exec.Command("pactl", "list", "short", "sinks").Output(); err == nil {
				opts = append(opts, ParsePulseShortSinks(string(out))...)
			}
			return opts, false
		}
	}
	return nil, true
}

func tryStartPlatformLoopback(stopCh <-chan struct{}, sourceMode string, capDev CaptureDeviceInfo,
	channels int, onFrame func(pcm []int16), onErr func(string)) bool {
	if runtime.GOOS != "linux" || sourceMode != "system" || capDev.Kind == "malgo" {
		return false
	}
	parecPath, err := exec.LookPath("parec")
	if err != nil {
		return false
	}
	var args []string
	if capDev.Kind == "parec-stream" && capDev.ID != "" {
		args = []string{"--monitor-stream=" + capDev.ID}
	} else {
		dev := capDev.ID
		if dev == "" {
			dev = "@DEFAULT_MONITOR@"
		}
		args = []string{"-d", dev}
	}
	// Capture stereo 48kHz S16LE with 20ms latency and downmix cleanly if TX is mono (matches BGM)
	args = append(args, "--rate=48000", "--channels=2", "--format=s16le", "--latency-msec=20")

	cmd := exec.Command(parecPath, args...)
	stdout, pipeErr := cmd.StdoutPipe()
	if pipeErr != nil {
		return false
	}
	if err := cmd.Start(); err != nil {
		return false
	}

	readDone := make(chan struct{})
	go func() {
		defer close(readDone)
		buf := make([]byte, FrameSamples*2*2)
		pcm := make([]int16, FrameSamples*channels)
		for {
			if _, rerr := io.ReadFull(stdout, buf); rerr != nil {
				select {
				case <-stopCh:
				default:
					if onErr != nil {
						onErr("Sumber audio desktop terputus")
					}
				}
				return
			}
			Stereo48kBytesToPCM(buf, channels, pcm)
			onFrame(pcm)
		}
	}()

	select {
	case <-stopCh:
	case <-readDone:
	}
	if cmd.Process != nil {
		_ = cmd.Process.Kill()
	}
	<-readDone
	_ = cmd.Wait()
	return true
}

func platformAudioBackends(_ string) []malgo.Backend {
	return nil
}

func platformCaptureDeviceType(_ string) malgo.DeviceType {
	return malgo.Capture
}

func platformDeviceListKind(_ string) malgo.DeviceType {
	return malgo.Capture
}

func platformDefaultDeviceLabel(sourceMode string) string {
	if sourceMode == "system" {
		return "Audio PC Utama"
	}
	return "Mikrofon Utama"
}

func platformIsVirtualInterface(name string) bool {
	low := strings.ToLower(strings.TrimSpace(name))
	for _, p := range []string{"docker", "veth", "lxc", "virbr", "waydroid", "br-", "tun", "tap", "tailscale"} {
		if strings.HasPrefix(low, p) {
			return true
		}
	}
	return false
}

func platformSearchDomains() []string {
	raw, err := os.ReadFile("/etc/resolv.conf")
	if err != nil {
		return nil
	}
	return ParseResolvSearchDomains(string(raw))
}
