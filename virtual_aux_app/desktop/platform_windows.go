//go:build windows

package main

import (
	"strings"

	"github.com/gen2brain/malgo"
	"golang.org/x/sys/windows/registry"
)

func platformAudioBackends(sourceMode string) []malgo.Backend {
	// WASAPI is required on Windows for system speaker loopback capture
	if sourceMode == "system" {
		return []malgo.Backend{malgo.BackendWasapi}
	}
	return nil
}

func platformExtraAudioDevices(_ string) ([]CaptureDeviceInfo, bool) {
	return nil, true
}

func tryStartPlatformLoopback(_ <-chan struct{}, _ string, _ CaptureDeviceInfo,
	_ int, _ func(pcm []int16), _ func(string)) bool {
	return false
}

func platformCaptureDeviceType(sourceMode string) malgo.DeviceType {
	if sourceMode == "system" {
		return malgo.Loopback
	}
	return malgo.Capture
}

func platformDeviceListKind(sourceMode string) malgo.DeviceType {
	// In miniaudio WASAPI loopback mode, target device IDs are Playback (speaker/DAC) endpoints
	if sourceMode == "system" {
		return malgo.Playback
	}
	return malgo.Capture
}

func platformDefaultDeviceLabel(sourceMode string) string {
	if sourceMode == "system" {
		return "Audio PC Utama (WASAPI)"
	}
	return "Mikrofon Utama"
}

func platformIsVirtualInterface(name string) bool {
	low := strings.ToLower(strings.TrimSpace(name))
	for _, token := range []string{
		"vethernet", "hyper-v", "vmware", "virtualbox", "vbox",
		"tailscale", "wintun", "zerotier", "nordlynx", "wireguard",
		"loopback", "teredo", "isatap", "wsl", "docker",
	} {
		if strings.Contains(low, token) {
			return true
		}
	}
	return false
}

func platformSearchDomains() []string {
	k, err := registry.OpenKey(
		registry.LOCAL_MACHINE,
		`SYSTEM\CurrentControlSet\Services\Tcpip\Parameters`,
		registry.QUERY_VALUE,
	)
	if err != nil {
		return nil
	}
	defer k.Close()

	seen := make(map[string]bool)
	var out []string
	add := func(raw string) {
		for _, part := range strings.FieldsFunc(raw, func(r rune) bool {
			return r == ',' || r == ';' || r == ' '
		}) {
			dom := strings.TrimSuffix(strings.TrimSpace(part), ".")
			if dom != "" && !seen[dom] {
				seen[dom] = true
				out = append(out, dom)
			}
		}
	}
	for _, keyName := range []string{"SearchList", "Domain", "DhcpDomain"} {
		if v, _, err := k.GetStringValue(keyName); err == nil {
			add(v)
		}
	}
	return out
}
