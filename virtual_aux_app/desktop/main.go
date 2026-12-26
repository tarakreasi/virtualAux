package main

import (
	"bytes"
	"errors"
	"flag"
	"fmt"
	"image/color"
	"math"
	"net"
	"os"
	"os/signal"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"fyne.io/fyne/v2"
	"fyne.io/fyne/v2/app"
	"fyne.io/fyne/v2/canvas"
	"fyne.io/fyne/v2/container"
	"fyne.io/fyne/v2/dialog"
	"fyne.io/fyne/v2/driver/desktop"
	"fyne.io/fyne/v2/layout"
	"fyne.io/fyne/v2/theme"
	"fyne.io/fyne/v2/widget"
	"github.com/gen2brain/malgo"
	"golang.org/x/net/ipv4"
)

// listAudioInputDevices returns selectable endpoints for the active sourceMode:
//   - Linux "system": PipeWire/PulseAudio monitor & per-app sink-inputs via parec/pactl (BGM parity)
//   - Windows "system": WASAPI Playback outputs (for speaker loopback capture)
//   - "mic" / fallback: OS Capture inputs via malgo
func listAudioInputDevices(sourceMode string) []CaptureDeviceInfo {
	extra, includeMalgo := platformExtraAudioDevices(sourceMode)
	if !includeMalgo && len(extra) > 0 {
		return extra
	}

	out := append([]CaptureDeviceInfo{}, extra...)
	if len(out) == 0 {
		out = append(out, CaptureDeviceInfo{ID: "", Kind: "malgo", Name: platformDefaultDeviceLabel(sourceMode)})
	}
	backends := platformAudioBackends(sourceMode)
	ctx, err := malgo.InitContext(backends, malgo.ContextConfig{}, nil)
	if err != nil {
		return out
	}
	defer func() {
		_ = ctx.Uninit()
		ctx.Free()
	}()
	devs, err := ctx.Devices(platformDeviceListKind(sourceMode))
	if err != nil {
		return out
	}
	for _, d := range devs {
		name := strings.TrimSpace(d.Name())
		if name == "" {
			continue
		}
		out = append(out, CaptureDeviceInfo{ID: d.ID.String(), Kind: "malgo", Name: name})
	}
	return out
}

type DesktopSender struct {
	mu            sync.Mutex
	running       bool
	stopCh        chan struct{}
	sessStopCh    chan struct{}
	skipCh        chan struct{}
	ctrl          *CtrlClient
	targetIP      string
	senderName    string
	ctrlPort      int
	rtpPort       int
	token         string
	channels      int
	bitrateKbps   int
	adminPin      string
	volume        int
	muted         bool
	sourceMode    string // "system", "mic", or "playlist"
	musicDir      string
	captureDev    CaptureDeviceInfo
	remoteSummary string
	liveSource    string
	lastDB        float64
	volNotifyCh   chan struct{}

	onStatus func(connected bool, stateKind string, txt string, db float64)
}

func NewDesktopSender() *DesktopSender {
	s := &DesktopSender{
		ctrl:        NewCtrlClient(),
		channels:    2,
		bitrateKbps: 96,
		volume:      80,
		sourceMode:  "system",
		skipCh:      make(chan struct{}, 1),
		volNotifyCh: make(chan struct{}, 1),
	}
	go s.volumeDebounceWorker()
	return s
}

func (s *DesktopSender) IsRunning() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.running
}

func (s *DesktopSender) SetAdminPin(pin string) {
	s.mu.Lock()
	s.adminPin = strings.TrimSpace(pin)
	s.mu.Unlock()
}

func (s *DesktopSender) getAdminPin() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.adminPin
}

func (s *DesktopSender) VolumeState() (int, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.volume, s.muted
}

func (s *DesktopSender) SkipTrack() {
	select {
	case s.skipCh <- struct{}{}:
	default:
	}
}

func (s *DesktopSender) volumeDebounceWorker() {
	for range s.volNotifyCh {
		time.Sleep(60 * time.Millisecond)
		s.mu.Lock()
		run, ip, cp, tok, vol, muted := s.running, s.targetIP, s.ctrlPort, s.token, s.volume, s.muted
		s.mu.Unlock()
		if run && ip != "" && tok != "" {
			_ = s.ctrl.SetVolume(ip, cp, tok, vol, muted)
		}
	}
}

func resolveTargetHostIPv4(host string) (string, error) {
	host = strings.TrimSpace(host)
	if host == "" {
		return "", fmt.Errorf("target kosong")
	}
	if ip := net.ParseIP(host); ip != nil && ip.To4() != nil {
		return ip.To4().String(), nil
	}
	ips, err := net.LookupIP(host)
	if err != nil {
		return "", fmt.Errorf("gagal resolve %s: %w", host, err)
	}
	for _, ip := range ips {
		if v4 := ip.To4(); v4 != nil && !v4.IsUnspecified() && !v4.IsMulticast() {
			return v4.String(), nil
		}
	}
	return "", fmt.Errorf("tidak ada alamat IPv4 valid untuk %s", host)
}

func (s *DesktopSender) Start(targetHost string, ctrlPort int, senderName string,
	channels, bitrateKbps int, sourceMode, musicDir string, captureDev CaptureDeviceInfo,
	forceTakeover bool) error {
	s.Stop()

	targetIP, err := resolveTargetHostIPv4(targetHost)
	if err != nil {
		return err
	}

	ssrc := RandomNonZeroSSRC()
	res, code, err := s.ctrl.StartSession(targetIP, ctrlPort, SessionStartRequest{
		SenderName:    senderName,
		Codec:         "opus",
		SampleRate:    SampleRate,
		Channels:      channels,
		BitrateKbps:   bitrateKbps,
		SSRC:          ssrc,
		ForceTakeover: forceTakeover,
		AdminPin:      s.getAdminPin(),
	})
	if err != nil {
		if code == 409 {
			return fmt.Errorf("Receiver sibuk: %s", res.Error)
		}
		return err
	}

	stopCh := make(chan struct{})
	s.mu.Lock()
	s.running = true
	s.stopCh = stopCh
	s.targetIP = targetIP
	s.senderName = senderName
	s.ctrlPort = ctrlPort
	s.rtpPort = res.RtpPort
	s.token = res.SessionToken
	s.channels = channels
	s.bitrateKbps = bitrateKbps
	s.sourceMode = sourceMode
	s.musicDir = musicDir
	s.captureDev = captureDev
	s.remoteSummary = targetIP
	s.liveSource = ""
	s.lastDB = -100.0
	vol, muted := s.volume, s.muted
	s.mu.Unlock()

	_ = s.ctrl.SetVolume(targetIP, ctrlPort, res.SessionToken, vol, muted)

	go s.sessionSupervisorLoop(stopCh, targetHost, targetIP, ctrlPort, senderName,
		channels, bitrateKbps, sourceMode, musicDir, captureDev, res.SessionToken, res.RtpPort, ssrc)
	return nil
}

func formatLiveStatusText(srcLabel, rem string, muted bool) string {
	msg := srcLabel
	if rem != "" {
		msg = fmt.Sprintf("%s -> %s", srcLabel, rem)
	}
	if muted {
		msg += " [MUTE]"
	}
	return msg
}

func mergeRecentTargets(existingCSV, newTarget string, maxCount int) string {
	if maxCount <= 0 {
		maxCount = 5
	}
	clean := strings.TrimSpace(newTarget)
	out := make([]string, 0, maxCount)
	seen := make(map[string]struct{})
	add := func(raw string) {
		t := strings.TrimSpace(raw)
		if t == "" || strings.Contains(t, "/") {
			return
		}
		key := strings.ToLower(t)
		if _, exists := seen[key]; exists || len(out) >= maxCount {
			return
		}
		seen[key] = struct{}{}
		out = append(out, t)
	}
	add(clean)
	for _, part := range strings.Split(existingCSV, ",") {
		add(part)
	}
	return strings.Join(out, ",")
}

func (s *DesktopSender) emitLiveAudioStatus(srcLabel string, db float64) {
	s.mu.Lock()
	if !s.running {
		s.mu.Unlock()
		return
	}
	s.liveSource = srcLabel
	s.lastDB = db
	rem := s.remoteSummary
	muted := s.muted
	cb := s.onStatus
	s.mu.Unlock()
	if cb != nil {
		cb(true, "live", formatLiveStatusText(srcLabel, rem, muted), db)
	}
}

func (s *DesktopSender) setRemoteStatus(summary string) {
	s.mu.Lock()
	if !s.running {
		s.mu.Unlock()
		return
	}
	s.remoteSummary = summary
	src := s.liveSource
	db := s.lastDB
	muted := s.muted
	cb := s.onStatus
	s.mu.Unlock()
	if cb != nil && src != "" {
		cb(true, "live", formatLiveStatusText(src, summary, muted), db)
	}
}

func (s *DesktopSender) sessionSupervisorLoop(stopCh chan struct{}, targetHost, targetIP string,
	ctrlPort int, senderName string, channels, bitrateKbps int,
	sourceMode, musicDir string, captureDev CaptureDeviceInfo, initTok string, initRtpPort int, initSSRC uint32) {

	curIP := targetIP
	curTok := initTok
	curRtpPort := initRtpPort
	curSSRC := initSSRC
	backoff := 1500 * time.Millisecond

	for {
		select {
		case <-stopCh:
			return
		default:
		}

		encSess, errEnc := NewOpusEncoderSessionWithSSRC(channels, bitrateKbps, 3, curSSRC)
		rtpAddr, errAddr := net.ResolveUDPAddr("udp4", net.JoinHostPort(curIP, strconv.Itoa(curRtpPort)))
		var udpConn *net.UDPConn
		var errDial error
		if errEnc == nil && errAddr == nil {
			udpConn, errDial = net.DialUDP("udp4", nil, rtpAddr)
			if errDial == nil && udpConn != nil {
				// Mark RTP audio UDP packets DSCP EF (46 -> TOS 0xB8) for multi-hop L3 QoS priority
				_ = ipv4.NewPacketConn(udpConn).SetTOS(0xB8)
			}
		}
		if errEnc != nil || errAddr != nil || errDial != nil {
			if s.onStatus != nil {
				s.onStatus(false, "warn", "Menyambung ulang...", -100.0)
			}
		} else {
			sessStop := make(chan struct{})
			streamDone := make(chan struct{})
			s.mu.Lock()
			s.sessStopCh = sessStop
			s.token = curTok
			s.targetIP = curIP
			s.rtpPort = curRtpPort
			s.mu.Unlock()

			go func() {
				defer close(streamDone)
				s.streamLoop(sessStop, encSess, udpConn, channels, sourceMode, musicDir, captureDev)
			}()

			tk := time.NewTicker(KeepaliveIntervalSec * time.Second)
			sessionAlive := true
			kaFailStreak := 0
			backoff = 1500 * time.Millisecond
			for sessionAlive {
				select {
				case <-stopCh:
					tk.Stop()
					close(sessStop)
					<-streamDone
					return
				case <-streamDone:
					tk.Stop()
					s.ctrl.StopSession(curIP, ctrlPort, curTok)
					s.mu.Lock()
					s.running = false
					s.token = ""
					s.mu.Unlock()
					return
				case <-tk.C:
					if err := s.ctrl.Keepalive(curIP, ctrlPort, curTok); err != nil {
						kaFailStreak++
						if errors.Is(err, ErrSessionExpired) || kaFailStreak >= 2 {
							sessionAlive = false
							if s.onStatus != nil {
								s.onStatus(false, "warn", "Menyambung ulang...", -100.0)
							}
						} else if s.onStatus != nil {
							s.onStatus(true, "warn", "Jalur L3 padat, menahan sesi...", -100.0)
						}
					} else {
						kaFailStreak = 0
						if st, err := s.ctrl.GetStatus(curIP, ctrlPort); err == nil {
							s.setRemoteStatus(fmt.Sprintf("%s (%d ch • RX %d)", st.Name, st.Channels, st.RxPackets))
						}
					}
				}
			}
			tk.Stop()
			close(sessStop)
			<-streamDone
		}

		for {
			select {
			case <-stopCh:
				return
			case <-time.After(backoff):
			}
			if backoff < 5*time.Second {
				backoff *= 2
				if backoff > 5*time.Second {
					backoff = 5 * time.Second
				}
			}
			resolved, rerr := resolveTargetHostIPv4(targetHost)
			if rerr != nil {
				continue
			}
			nextSSRC := RandomNonZeroSSRC()
			res, code, err := s.ctrl.StartSession(resolved, ctrlPort, SessionStartRequest{
				SenderName:    senderName,
				Codec:         "opus",
				SampleRate:    SampleRate,
				Channels:      channels,
				BitrateKbps:   bitrateKbps,
				SSRC:          nextSSRC,
				ForceTakeover: false,
				AdminPin:      s.getAdminPin(),
			})
			if err == nil && res.OK {
				curIP = resolved
				curTok = res.SessionToken
				curRtpPort = res.RtpPort
				curSSRC = nextSSRC
				vol, muted := s.VolumeState()
				_ = s.ctrl.SetVolume(curIP, ctrlPort, curTok, vol, muted)
				break
			}
			if code == 409 {
				if s.onStatus != nil {
					s.onStatus(false, "warn", "Receiver sibuk, menunggu...", -100.0)
				}
			}
		}
	}
}

func (s *DesktopSender) Stop() {
	s.mu.Lock()
	wasRun := s.running
	stopCh := s.stopCh
	ip := s.targetIP
	cp := s.ctrlPort
	tok := s.token
	s.running = false
	s.stopCh = nil
	s.sessStopCh = nil
	s.token = ""
	s.mu.Unlock()

	if stopCh != nil {
		close(stopCh)
	}
	if wasRun && ip != "" && tok != "" {
		s.ctrl.StopSession(ip, cp, tok)
	}
	if s.onStatus != nil {
		s.onStatus(false, "idle", "Siap", -100.0)
	}
}

func (s *DesktopSender) SetVolume(vol int, muted bool) {
	s.mu.Lock()
	s.volume = vol
	s.muted = muted
	run := s.running
	src := s.liveSource
	rem := s.remoteSummary
	db := s.lastDB
	cb := s.onStatus
	s.mu.Unlock()
	select {
	case s.volNotifyCh <- struct{}{}:
	default:
	}
	if run && cb != nil && src != "" {
		cb(true, "live", formatLiveStatusText(src, rem, muted), db)
	}
}

func (s *DesktopSender) streamLoop(stopCh chan struct{}, enc *OpusEncoderSession, conn *net.UDPConn,
	channels int, sourceMode, musicDir string, capDev CaptureDeviceInfo) {
	defer conn.Close()

	if sourceMode == "playlist" {
		files := ListMusicFiles(musicDir)
		if len(files) == 0 {
			if s.onStatus != nil {
				s.onStatus(false, "error", "Folder musik kosong", -100.0)
			}
			return
		}
		idx := 0
		failedStreak := 0
		nextTick := time.Now()
		for {
			select {
			case <-stopCh:
				return
			default:
			}
			// Drain stale skip signal before starting next track
			select {
			case <-s.skipCh:
			default:
			}

			trackName := filepath.Base(files[idx])
			trackStop := make(chan struct{})
			trackDone := make(chan struct{})
			go func() {
				select {
				case <-stopCh:
					close(trackStop)
				case <-s.skipCh:
					close(trackStop)
				case <-trackDone:
				}
			}()

			frameNum := 0
			err := StreamAudioFile48k(files[idx], channels, trackStop, func(chunk []int16) bool {
				select {
				case <-trackStop:
					return false
				default:
				}
				db := ScaleAndMeasureDB(chunk, 1.0)
				if rtpBytes, err := enc.EncodeRTP(chunk); err == nil {
					_, _ = conn.Write(rtpBytes)
				}
				if frameNum%4 == 0 {
					s.emitLiveAudioStatus("Memutar: "+trackName, db)
				}
				frameNum++
				nextTick = nextTick.Add(20 * time.Millisecond)
				if wait := time.Until(nextTick); wait > 0 {
					select {
					case <-trackStop:
						return false
					case <-time.After(wait):
					}
				} else if wait < -100*time.Millisecond {
					nextTick = time.Now()
				}
				return true
			})
			close(trackDone)
			select {
			case <-stopCh:
				return
			default:
			}
			if err != nil {
				failedStreak++
				if failedStreak >= len(files) {
					if s.onStatus != nil {
						s.onStatus(false, "error", "Tidak ada file audio valid", -100.0)
					}
					return
				}
			} else {
				failedStreak = 0
			}
			idx = (idx + 1) % len(files)
		}
	}

	// Audio PC (Linux parec monitor / Windows WASAPI Loopback) or Microphone capture
	txLabel := "Audio PC"
	if sourceMode == "mic" {
		txLabel = "Mikrofon"
	} else if capDev.Kind == "parec-stream" && capDev.Name != "" {
		txLabel = capDev.Name
	}

	frameCounter := 0
	emitLiveFrame := func(chunk []int16) {
		db := ScaleAndMeasureDB(chunk, 1.0)
		if rtpBytes, err := enc.EncodeRTP(chunk); err == nil {
			_, _ = conn.Write(rtpBytes)
		}
		frameCounter++
		if frameCounter%4 == 0 {
			s.emitLiveAudioStatus(txLabel, db)
		}
	}

	if tryStartPlatformLoopback(stopCh, sourceMode, capDev, channels, emitLiveFrame, func(msg string) {
		if s.onStatus != nil {
			s.onStatus(false, "error", msg, -100.0)
		}
	}) {
		return
	}

	backends := platformAudioBackends(sourceMode)
	ctx, err := malgo.InitContext(backends, malgo.ContextConfig{}, nil)
	if err != nil {
		if s.onStatus != nil {
			s.onStatus(false, "error", "Audio gagal dibuka: "+err.Error(), -100.0)
		}
		return
	}
	defer func() {
		_ = ctx.Uninit()
		ctx.Free()
	}()

	devType := platformCaptureDeviceType(sourceMode)
	cfg := malgo.DefaultDeviceConfig(devType)
	cfg.Capture.Format = malgo.FormatS16
	cfg.Capture.Channels = uint32(channels)
	cfg.SampleRate = SampleRate
	cfg.PeriodSizeInMilliseconds = 20
	cfg.Periods = 4

	var selectedID malgo.DeviceID
	if capDev.ID != "" {
		if devs, derr := ctx.Devices(platformDeviceListKind(sourceMode)); derr == nil {
			for _, d := range devs {
				if d.ID.String() == capDev.ID {
					selectedID = d.ID
					cfg.Capture.DeviceID = selectedID.Pointer()
					break
				}
			}
		}
	}

	frameLen := FrameSamples * channels
	frameBytes := frameLen * 2
	var pcmBuf bytes.Buffer
	var devMu sync.Mutex
	pcmCh := make(chan []int16, 8)

	txDone := make(chan struct{})
	go func() {
		defer close(txDone)
		for {
			select {
			case <-stopCh:
				return
			case chunk := <-pcmCh:
				emitLiveFrame(chunk)
			}
		}
	}()

	callbacks := malgo.DeviceCallbacks{
		Data: func(_, inputSamples []byte, _ uint32) {
			if len(inputSamples) == 0 {
				return
			}
			devMu.Lock()
			defer devMu.Unlock()
			pcmBuf.Write(inputSamples)
			for pcmBuf.Len() >= frameBytes {
				raw := pcmBuf.Next(frameBytes)
				chunk := make([]int16, frameLen)
				DecodeS16LE(raw, chunk)
				select {
				case pcmCh <- chunk:
				default:
				}
			}
		},
	}

	dev, err := malgo.InitDevice(ctx.Context, cfg, callbacks)
	if err != nil && devType == malgo.Loopback {
		cfg.DeviceType = malgo.Capture
		dev, err = malgo.InitDevice(ctx.Context, cfg, callbacks)
	}
	if err != nil {
		if s.onStatus != nil {
			s.onStatus(false, "error", "Perangkat audio gagal dibuka: "+err.Error(), -100.0)
		}
		return
	}
	if err := dev.Start(); err != nil {
		dev.Uninit()
		return
	}
	<-stopCh
	_ = dev.Stop()
	dev.Uninit()
	<-txDone
}

func resolveOpusBitrate(channels, overrideKbps int) int {
	if overrideKbps >= 32 && overrideKbps <= 160 {
		return overrideKbps
	}
	if channels == 1 {
		return 64
	}
	return 96
}

func runHeadlessSender(name, targetHost string, ctrlPort, channels, bitrateKbps int, musicDir, adminPin string) {
	sender := NewDesktopSender()
	sender.SetAdminPin(adminPin)
	sender.onStatus = func(_ bool, _ string, txt string, _ float64) {
		fmt.Printf("[Virtual AUX TX] %s\n", txt)
	}
	srcMode := "system"
	if strings.TrimSpace(musicDir) != "" {
		srcMode = "playlist"
	}
	br := resolveOpusBitrate(channels, bitrateKbps)
	for {
		err := sender.Start(targetHost, ctrlPort, name, channels, br, srcMode, musicDir, CaptureDeviceInfo{}, false)
		if err == nil {
			break
		}
		fmt.Fprintf(os.Stderr, "[Virtual AUX TX] Menunggu receiver %s:%d (%v)...\n", targetHost, ctrlPort, err)
		time.Sleep(2 * time.Second)
	}
	sigCh := make(chan os.Signal, 1)
	signal.Notify(sigCh, syscall.SIGINT, syscall.SIGTERM)
	<-sigCh
	sender.Stop()
}

func main() {
	headlessFlag := flag.Bool("headless", false, "Run headless without GUI (24/7 BGM PC / server)")
	nameFlag := flag.String("name", "VirtualAUX-PC", "Sender device name")
	targetFlag := flag.String("target", "", "Target receiver IP or hostname (for headless sender)")
	scanCidrFlag := flag.String("scan-cidr", "", "Optional L3 subnet/IP hints for discovery (e.g. 10.20.30.0/24)")
	dirFlag := flag.String("dir", "", "Music folder path (.mp3/.wav) for headless BGM sender")
	ctrlFlag := flag.Int("ctrl", DefaultCtrlPort, "Control HTTP/JSON port")
	chFlag := flag.Int("ch", 2, "Default audio channels (1=mono, 2=stereo)")
	bitrateFlag := flag.Int("bitrate", 0, "Opus bitrate in kbps (0=auto: 96 stereo / 64 mono, range 32..160)")
	adminPinFlag := flag.String("admin-pin", "", "Optional receiver admin PIN for PIN-protected receivers")
	flag.Parse()

	if *headlessFlag {
		target := strings.TrimSpace(*targetFlag)
		if target == "" {
			recs := BrowseReceiversL3(1500*time.Millisecond, *ctrlFlag, *scanCidrFlag)
			if len(recs) > 0 {
				target = recs[0].IP
			}
		}
		if target == "" {
			fmt.Fprintln(os.Stderr, "Headless sender membutuhkan --target <ip/host> atau receiver aktif di LAN")
			os.Exit(1)
		}
		runHeadlessSender(*nameFlag, target, *ctrlFlag, *chFlag, *bitrateFlag, *dirFlag, *adminPinFlag)
		return
	}

	a := app.NewWithID("com.tarakreasi.virtualaux")
	a.Settings().SetTheme(&virtualAuxTheme{})
	iconRes := appIconResource()
	a.SetIcon(iconRes)

	w := a.NewWindow("Virtual AUX")
	w.SetIcon(iconRes)
	w.Resize(fyne.NewSize(520, 590))
	w.SetFixedSize(false)
	prefs := a.Preferences()

	// Rack header: clean title + concise subtitle + hardware LED indicator
	titleTxt := canvas.NewText("VIRTUAL AUX", color.NRGBA{R: 237, G: 235, B: 230, A: 255})
	titleTxt.TextSize = 17
	titleTxt.TextStyle = fyne.TextStyle{Bold: true, Monospace: true}
	subTxt := canvas.NewText("48 kHz Opus", color.NRGBA{R: 148, G: 145, B: 136, A: 255})
	subTxt.TextSize = 10.5
	subTxt.TextStyle = fyne.TextStyle{Monospace: true}
	badge := NewStatusBadge("STANDBY")
	header := container.NewBorder(nil, nil,
		container.NewVBox(titleTxt, subTxt),
		container.NewCenter(badge.Object()),
		layout.NewSpacer(),
	)

	sender := NewDesktopSender()
	sender.SetAdminPin(*adminPinFlag)
	var discMu sync.Mutex
	var discovered []DiscoveredReceiver

	receiverSel := widget.NewSelect([]string{}, nil)
	receiverSel.PlaceHolder = "Pilih receiver di LAN"
	manualIPEnt := widget.NewEntry()
	manualIPEnt.SetPlaceHolder("IP, host, atau subnet /24")
	if savedTarget := prefs.StringWithFallback("last_target", *targetFlag); savedTarget != "" {
		manualIPEnt.SetText(savedTarget)
	}
	var programmaticSelect bool
	receiverSel.OnChanged = func(selected string) {
		if programmaticSelect || selected == "" {
			return
		}
		// Selecting from dropdown clears stale single-IP manual entry so Putar targets the chosen receiver;
		// keep /24 CIDR hints intact since Putar ignores CIDR strings for target IP resolution.
		cur := strings.TrimSpace(manualIPEnt.Text)
		if cur != "" && !strings.Contains(cur, "/") {
			manualIPEnt.SetText("")
		}
	}

	srcRadio := widget.NewRadioGroup([]string{"Audio PC", "Mikrofon", "Folder Musik"}, nil)
	srcRadio.Horizontal = true
	savedSrc := prefs.StringWithFallback("last_source", "Audio PC")
	if savedSrc != "Audio PC" && savedSrc != "Mikrofon" && savedSrc != "Folder Musik" {
		savedSrc = "Audio PC"
	}
	srcRadio.SetSelected(savedSrc)

	// Audio input/loopback device selector
	var devMu sync.Mutex
	var audioDevs []CaptureDeviceInfo
	devSel := widget.NewSelect([]string{}, nil)

	txVU := NewLedVUMeter()
	txStatusLbl := NewSafeStatusLine("Standby")
	txMetaLbl := widget.NewLabel("IDLE")
	txMetaLbl.TextStyle = fyne.TextStyle{Monospace: true, Bold: true}
	txMetaLbl.Alignment = fyne.TextAlignTrailing

	var txBtn *widget.Button
	var scanBtn *widget.Button
	var reloadDevBtn *widget.Button
	var browseBtn *widget.Button
	var dirEnt *widget.Entry
	var chRadio *widget.RadioGroup
	setRoutingEnabled := func(en bool) {
		toggle := func(ok bool, w fyne.Disableable) {
			if !ok {
				return
			}
			if en {
				w.Enable()
			} else {
				w.Disable()
			}
		}
		toggle(receiverSel != nil, receiverSel)
		toggle(manualIPEnt != nil, manualIPEnt)
		toggle(scanBtn != nil, scanBtn)
		toggle(srcRadio != nil, srcRadio)
		toggle(devSel != nil, devSel)
		toggle(reloadDevBtn != nil, reloadDevBtn)
		toggle(chRadio != nil, chRadio)
		toggle(dirEnt != nil, dirEnt)
		toggle(browseBtn != nil, browseBtn)
	}
	setTxButtonState := func(active bool) {
		if txBtn == nil {
			return
		}
		if active {
			txBtn.SetText("STOP")
			txBtn.SetIcon(theme.MediaStopIcon())
			txBtn.Importance = widget.DangerImportance
			setRoutingEnabled(false)
		} else {
			txBtn.SetText("PUTAR")
			txBtn.SetIcon(theme.MediaPlayIcon())
			txBtn.Importance = widget.HighImportance
			setRoutingEnabled(true)
		}
		txBtn.Refresh()
	}

	// Single-writer UI dispatcher (serializes all Fyne mutations & coalesces high-rate VU frames)
	uiActions := make(chan func(), 64)
	liveNotify := make(chan struct{}, 1)
	uiStop := make(chan struct{})
	var liveMu sync.Mutex
	var livePending struct {
		dirty bool
		conn  bool
		kind  string
		txt   string
		db    float64
	}
	postUI := func(fn func()) {
		select {
		case <-uiStop:
			return
		default:
		}
		select {
		case uiActions <- fn:
		case <-uiStop:
		}
	}
	applyLiveUI := func() {
		liveMu.Lock()
		if !livePending.dirty {
			liveMu.Unlock()
			return
		}
		snap := livePending
		livePending.dirty = false
		liveMu.Unlock()

		if srcPart, remPart, ok := strings.Cut(snap.txt, " -> "); ok {
			txStatusLbl.SetText(srcPart)
			txMetaLbl.SetText(remPart)
		} else {
			txStatusLbl.SetText(snap.txt)
			if snap.conn {
				txMetaLbl.SetText("LIVE")
			} else {
				txMetaLbl.SetText("IDLE")
			}
		}
		txVU.SetLevelDB(snap.db)
		switch snap.kind {
		case "live":
			badge.Set("ON AIR", "live")
		case "warn":
			badge.Set("SYNCING", "warn")
		case "error":
			badge.Set("ERROR", "error")
			setTxButtonState(false)
		default:
			badge.Set("STANDBY", "idle")
		}
		if !snap.conn && snap.kind == "idle" {
			setTxButtonState(false)
		}
	}
	go func() {
		for {
			select {
			case <-uiStop:
				return
			case fn := <-uiActions:
				fn()
			case <-liveNotify:
				applyLiveUI()
			}
		}
	}()

	reloadAudioDevs := func(srcLabel string) {
		modeKey := "system"
		if srcLabel == "Mikrofon" {
			modeKey = "mic"
		}
		go func() {
			list := listAudioInputDevices(modeKey)
			names := make([]string, 0, len(list))
			for _, d := range list {
				names = append(names, d.Name)
			}
			devMu.Lock()
			audioDevs = list
			devMu.Unlock()
			postUI(func() {
				devSel.Options = names
				if len(names) > 0 {
					devSel.SetSelectedIndex(0)
				}
				devSel.Refresh()
			})
		}()
	}
	reloadDevBtn = widget.NewButtonWithIcon("", theme.ViewRefreshIcon(), func() {
		reloadAudioDevs(srcRadio.Selected)
	})
	devRow := container.NewBorder(nil, nil, nil, reloadDevBtn, devSel)

	// Music folder selector + Next Track control
	dirEnt = widget.NewEntry()
	dirEnt.SetPlaceHolder("Folder musik")
	if savedDir := prefs.StringWithFallback("last_music_dir", *dirFlag); savedDir != "" {
		dirEnt.SetText(savedDir)
	}
	browseBtn = widget.NewButtonWithIcon("Folder", theme.FolderOpenIcon(), func() {
		dialog.ShowFolderOpen(func(u fyne.ListableURI, err error) {
			if err == nil && u != nil {
				dirEnt.SetText(u.Path())
				prefs.SetString("last_music_dir", u.Path())
			}
		}, w)
	})
	nextBtn := widget.NewButtonWithIcon("Berikutnya", theme.MediaSkipNextIcon(), func() {
		sender.SkipTrack()
	})
	playlistRow := container.NewBorder(
		nil, nil, nil,
		container.NewHBox(browseBtn, nextBtn),
		dirEnt,
	)

	syncSourceUI := func(sel string) {
		prefs.SetString("last_source", sel)
		if sel == "Folder Musik" {
			devRow.Hide()
			playlistRow.Show()
		} else {
			playlistRow.Hide()
			devRow.Show()
			reloadAudioDevs(sel)
		}
	}
	srcRadio.OnChanged = syncSourceUI
	syncSourceUI(savedSrc)

	chRadio = widget.NewRadioGroup([]string{"Stereo", "Mono"}, nil)
	chRadio.Horizontal = true
	savedCh := prefs.StringWithFallback("last_channel", "Stereo")
	if *chFlag == 1 {
		savedCh = "Mono"
	}
	chRadio.SetSelected(savedCh)
	chRadio.OnChanged = func(v string) { prefs.SetString("last_channel", v) }

	initVol := prefs.IntWithFallback("last_volume", 80)
	if initVol < 0 || initVol > 100 {
		initVol = 80
	}
	sender.SetVolume(initVol, false)
	volLbl := widget.NewLabel(fmt.Sprintf("%3d%%", initVol))
	volLbl.TextStyle = fyne.TextStyle{Monospace: true, Bold: true}
	var mutedState bool
	var muteBtn *widget.Button
	muteBtn = widget.NewButton("MUTE", func() {
		mutedState = !mutedState
		vol, _ := sender.VolumeState()
		sender.SetVolume(vol, mutedState)
		if mutedState {
			muteBtn.SetText("MUTE AKTIF")
			muteBtn.Importance = widget.DangerImportance
		} else {
			muteBtn.SetText("MUTE")
			muteBtn.Importance = widget.MediumImportance
		}
		muteBtn.Refresh()
	})
	muteBtn.Importance = widget.MediumImportance

	volSlider := widget.NewSlider(0, 100)
	volSlider.SetValue(float64(initVol))
	volSlider.OnChanged = func(v float64) {
		iv := int(math.Round(v))
		volLbl.SetText(fmt.Sprintf("%3d%%", iv))
		prefs.SetInt("last_volume", iv)
		sender.SetVolume(iv, mutedState)
	}

	refreshReceivers := func() {
		postUI(func() {
			if scanBtn != nil {
				scanBtn.Disable()
			}
			txStatusLbl.SetText("Mencari receiver...")
			txMetaLbl.SetText("SCAN")
		})
		hintText := strings.TrimSpace(manualIPEnt.Text)
		savedHint := prefs.String("last_target")
		recentHints := prefs.String("recent_targets")
		cidrHint := strings.TrimSpace(*scanCidrFlag)
		go func() {
			list := BrowseReceiversL3(1200*time.Millisecond, *ctrlFlag, hintText, savedHint, recentHints, cidrHint)
			discMu.Lock()
			discovered = list
			discMu.Unlock()
			opts := make([]string, 0, len(list))
			for _, r := range list {
				if r.Busy {
					opts = append(opts, fmt.Sprintf("%s · %s · Sibuk", r.Name, r.IP))
				} else {
					opts = append(opts, fmt.Sprintf("%s · %s", r.Name, r.IP))
				}
			}
			postUI(func() {
				if scanBtn != nil {
					scanBtn.Enable()
				}
				receiverSel.Options = opts
				if len(opts) > 0 && receiverSel.Selected == "" {
					programmaticSelect = true
					receiverSel.SetSelectedIndex(0)
					programmaticSelect = false
				}
				receiverSel.Refresh()
				if len(opts) == 0 {
					txStatusLbl.SetText("Receiver tidak ditemukan")
					txMetaLbl.SetText("0 DEV")
				} else {
					txStatusLbl.SetText("Receiver siap")
					txMetaLbl.SetText(fmt.Sprintf("%d DEV", len(opts)))
				}
			})
		}()
	}

	sender.onStatus = func(conn bool, kind string, txt string, db float64) {
		liveMu.Lock()
		livePending.dirty = true
		livePending.conn = conn
		livePending.kind = kind
		livePending.txt = txt
		livePending.db = db
		liveMu.Unlock()
		select {
		case liveNotify <- struct{}{}:
		default:
		}
	}

	var txConnecting atomic.Bool
	txBtn = widget.NewButtonWithIcon("PUTAR", theme.MediaPlayIcon(), func() {
		if sender.IsRunning() {
			sender.Stop()
			postUI(func() { setTxButtonState(false) })
			return
		}
		if !txConnecting.CompareAndSwap(false, true) {
			return
		}

		targetIP := strings.TrimSpace(manualIPEnt.Text)
		if strings.Contains(targetIP, "/") {
			// User entered a /24 CIDR solely for discovery scan; use selected discovered receiver
			targetIP = ""
		}
		ctrlPort := *ctrlFlag
		if targetIP == "" && receiverSel.Selected != "" {
			idx := receiverSel.SelectedIndex()
			discMu.Lock()
			if idx >= 0 && idx < len(discovered) {
				targetIP = discovered[idx].IP
				ctrlPort = discovered[idx].CtrlPort
			}
			discMu.Unlock()
		}
		if host, pStr, ok := strings.Cut(targetIP, ":"); ok {
			if pn, err := strconv.Atoi(pStr); err == nil && pn > 0 {
				targetIP = host
				ctrlPort = pn
			}
		}
		if targetIP == "" {
			txConnecting.Store(false)
			dialog.ShowInformation("Receiver", "Pilih receiver atau isi IP", w)
			return
		}
		prefs.SetString("last_target", strings.TrimSpace(manualIPEnt.Text))
		recentEntry := targetIP
		if ctrlPort != *ctrlFlag && ctrlPort > 0 {
			recentEntry = fmt.Sprintf("%s:%d", targetIP, ctrlPort)
		}
		prefs.SetString("recent_targets", mergeRecentTargets(prefs.String("recent_targets"), recentEntry, 5))

		ch := 2
		if chRadio.Selected == "Mono" {
			ch = 1
		}
		br := resolveOpusBitrate(ch, *bitrateFlag)
		srcMode := "system"
		switch srcRadio.Selected {
		case "Mikrofon":
			srcMode = "mic"
		case "Folder Musik":
			srcMode = "playlist"
		}
		var capDev CaptureDeviceInfo
		if srcMode != "playlist" {
			dIdx := devSel.SelectedIndex()
			devMu.Lock()
			if dIdx >= 0 && dIdx < len(audioDevs) {
				capDev = audioDevs[dIdx]
			}
			devMu.Unlock()
		}
		hostname, _ := os.Hostname()
		if hostname == "" {
			hostname = "VirtualAUX-PC"
		}

		var startAsync func(force bool)
		startAsync = func(force bool) {
			postUI(func() {
				setRoutingEnabled(false)
				txBtn.SetText("MENYAMBUNG...")
				txBtn.Disable()
				badge.Set("SYNCING", "warn")
				txStatusLbl.SetText("Handshake " + targetIP)
				txMetaLbl.SetText("CONN")
			})
			go func() {
				err := sender.Start(targetIP, ctrlPort, hostname, ch, br, srcMode, dirEnt.Text, capDev, force)
				postUI(func() {
					txConnecting.Store(false)
					txBtn.Enable()
					if err == nil {
						setTxButtonState(true)
						badge.Set("ON AIR", "live")
						return
					}
					setTxButtonState(false)
					if strings.Contains(err.Error(), "sibuk") && !force {
						badge.Set("STANDBY", "idle")
						txStatusLbl.SetText("Receiver sibuk")
						txMetaLbl.SetText("409 BUSY")
						dialog.ShowConfirm("Receiver Sibuk", "Ambil alih sesi?", func(ok bool) {
							if ok && txConnecting.CompareAndSwap(false, true) {
								startAsync(true)
							}
						}, w)
					} else {
						badge.Set("STANDBY", "idle")
						txStatusLbl.SetText("Standby")
						txMetaLbl.SetText("ERR")
						dialog.ShowError(err, w)
					}
				})
			}()
		}
		startAsync(false)
	})
	txBtn.Importance = widget.HighImportance

	scanBtn = widget.NewButtonWithIcon("Scan", theme.SearchIcon(), refreshReceivers)
	refreshReceivers()

	receiverPanel := makeSectionPanel("RECEIVER", container.NewVBox(
		container.NewBorder(nil, nil, nil, scanBtn, receiverSel),
		manualIPEnt,
	))
	sourcePanel := makeSectionPanel("SUMBER", container.NewVBox(
		srcRadio,
		devRow,
		playlistRow,
		container.NewBorder(nil, nil, widget.NewLabel("Kanal"), nil, chRadio),
	))
	statusBar := container.NewBorder(nil, nil, nil, txMetaLbl, txStatusLbl)
	kontrolPanel := makeSectionPanel("KONTROL", container.NewVBox(
		txVU,
		statusBar,
		container.NewBorder(nil, nil, volLbl, muteBtn, volSlider),
		txBtn,
	))

	footerTxt := canvas.NewText("Virtual AUX · taraKreasi.com", color.NRGBA{R: 94, G: 92, B: 86, A: 255})
	footerTxt.TextSize = 9.5
	footerTxt.TextStyle = fyne.TextStyle{Monospace: true}
	footerTxt.Alignment = fyne.TextAlignCenter

	root := container.NewPadded(container.NewBorder(
		header,
		container.NewVBox(kontrolPanel, footerTxt),
		nil, nil,
		container.NewVScroll(container.NewVBox(sourcePanel, receiverPanel)),
	))
	w.SetContent(root)

	// System Tray integration (prevents accidental closing while BGM is ON AIR)
	hasTray := false
	if desk, ok := a.(desktop.App); ok {
		hasTray = true
		desk.SetSystemTrayIcon(iconRes)
		trayMenu := fyne.NewMenu("Virtual AUX",
			fyne.NewMenuItem("Tampilkan", func() { w.Show() }),
			fyne.NewMenuItemSeparator(),
			fyne.NewMenuItem("Keluar", func() {
				sender.Stop()
				a.Quit()
			}),
		)
		desk.SetSystemTrayMenu(trayMenu)
	}

	w.SetCloseIntercept(func() {
		if hasTray && sender.IsRunning() {
			w.Hide()
			return
		}
		sender.Stop()
		w.Close()
	})

	w.ShowAndRun()
	close(uiStop)
}
