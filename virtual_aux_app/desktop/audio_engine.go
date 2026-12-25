package main

import (
	"encoding/binary"
	"fmt"
	"io"
	"math"
	"math/rand"
	"net"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"sync/atomic"
	"time"

	"github.com/gen2brain/malgo"
	"github.com/hajimehoshi/go-mp3"
	"github.com/hraban/opus"
	"github.com/pion/rtp"
)

type JitterSlot struct {
	seq     uint16
	valid   bool
	payload []byte
}

// AdaptiveJitterBuffer buffers RTP Opus packets (20 ms/frame) to smooth LAN network jitter.
type AdaptiveJitterBuffer struct {
	mu           sync.Mutex
	slots        [32]JitterSlot
	targetDepth  int
	initialized  bool
	nextExpected uint16
	lastArrival  time.Time
	ewmaJitterUs float64
	lastTransit  int64
}

func NewAdaptiveJitterBuffer(depthPackets int) *AdaptiveJitterBuffer {
	if depthPackets < 2 {
		depthPackets = 2
	}
	if depthPackets > 10 {
		depthPackets = 10
	}
	return &AdaptiveJitterBuffer{targetDepth: depthPackets}
}

func seqDiff(a, b uint16) int {
	return int(int16(a - b))
}

func (jb *AdaptiveJitterBuffer) Reset(depth int) {
	jb.mu.Lock()
	defer jb.mu.Unlock()
	for i := range jb.slots {
		jb.slots[i].valid = false
		jb.slots[i].payload = nil
	}
	if depth >= 2 && depth <= 10 {
		jb.targetDepth = depth
	}
	jb.initialized = false
	jb.ewmaJitterUs = 0
	jb.lastArrival = time.Time{}
}

func (jb *AdaptiveJitterBuffer) Push(pkt *rtp.Packet) {
	jb.mu.Lock()
	defer jb.mu.Unlock()

	now := time.Now()
	if !jb.lastArrival.IsZero() {
		deltaUs := float64(now.Sub(jb.lastArrival).Microseconds())
		d := math.Abs(deltaUs - 20000.0)
		jb.ewmaJitterUs += (d - jb.ewmaJitterUs) / 16.0
		if jb.ewmaJitterUs > 45000 && jb.targetDepth < 5 {
			jb.targetDepth = 5
		} else if jb.ewmaJitterUs > 22000 && jb.targetDepth < 3 {
			jb.targetDepth = 3
		}
	}
	jb.lastArrival = now

	if !jb.initialized {
		jb.nextExpected = pkt.SequenceNumber
		jb.initialized = true
	} else if diff := seqDiff(pkt.SequenceNumber, jb.nextExpected); diff < -8 || diff > 24 {
		for i := range jb.slots {
			jb.slots[i].valid = false
		}
		jb.nextExpected = pkt.SequenceNumber
	}

	idx := int(pkt.SequenceNumber) & 31
	cp := make([]byte, len(pkt.Payload))
	copy(cp, pkt.Payload)
	jb.slots[idx] = JitterSlot{seq: pkt.SequenceNumber, valid: true, payload: cp}
}

func (jb *AdaptiveJitterBuffer) BufferedCountLocked() int {
	cnt := 0
	for i := range jb.slots {
		if jb.slots[i].valid && seqDiff(jb.slots[i].seq, jb.nextExpected) >= 0 {
			cnt++
		}
	}
	return cnt
}

func (jb *AdaptiveJitterBuffer) JitterMs() float64 {
	jb.mu.Lock()
	defer jb.mu.Unlock()
	return jb.ewmaJitterUs / 1000.0
}

// Pop returns (payload, hasFrame, isPLC).
func (jb *AdaptiveJitterBuffer) Pop(minKeep int) ([]byte, bool, bool) {
	jb.mu.Lock()
	defer jb.mu.Unlock()
	if !jb.initialized {
		return nil, false, false
	}
	if jb.BufferedCountLocked() <= minKeep {
		return nil, false, false
	}
	idx := int(jb.nextExpected) & 31
	slot := jb.slots[idx]
	if slot.valid && slot.seq == jb.nextExpected {
		jb.slots[idx].valid = false
		jb.nextExpected++
		return slot.payload, true, false
	}
	// Check if a newer packet is queued ahead -> real packet loss -> trigger PLC
	for i := range jb.slots {
		if jb.slots[i].valid && seqDiff(jb.slots[i].seq, jb.nextExpected) > 0 {
			jb.nextExpected++
			return nil, false, true
		}
	}
	return nil, false, false
}

// ScaleAndMeasureDB scales interleaved S16 samples in place and returns level in [-100.0 .. 0.0] dBFS.
func ScaleAndMeasureDB(samples []int16, gain float64) float64 {
	if len(samples) == 0 {
		return -100.0
	}
	var sumSq float64
	for i, s := range samples {
		v := math.Round(float64(s) * gain)
		if v > 32767 {
			v = 32767
		} else if v < -32768 {
			v = -32768
		}
		iv := int16(v)
		samples[i] = iv
		norm := float64(iv) / 32768.0
		sumSq += norm * norm
	}
	rms := math.Sqrt(sumSq / float64(len(samples)))
	if rms <= 1e-5 {
		return -100.0
	}
	db := 20.0 * math.Log10(rms)
	if db < -100.0 {
		return -100.0
	}
	return db
}

// CaptureDeviceInfo describes an OS capture or loopback endpoint.
type CaptureDeviceInfo struct {
	ID   string // malgo DeviceID hex, or PulseAudio/PipeWire target ("@DEFAULT_MONITOR@", "<sink>.monitor", or sink-input ID)
	Kind string // "malgo", "parec-device", or "parec-stream"
	Name string
}

// DecodeS16LE converts little-endian S16 PCM bytes into int16 samples.
func DecodeS16LE(raw []byte, out []int16) {
	for i := range out {
		out[i] = int16(binary.LittleEndian.Uint16(raw[i*2 : i*2+2]))
	}
}

// Stereo48kBytesToPCM converts stereo S16LE 48 kHz frames into mono (L+R)/2 or stereo int16 samples.
func Stereo48kBytesToPCM(stereoBytes []byte, outCh int, outPCM []int16) {
	if outCh == 1 {
		for i := range outPCM {
			off := i * 4
			l := int32(int16(binary.LittleEndian.Uint16(stereoBytes[off : off+2])))
			r := int32(int16(binary.LittleEndian.Uint16(stereoBytes[off+2 : off+4])))
			outPCM[i] = int16((l + r) / 2)
		}
		return
	}
	DecodeS16LE(stereoBytes, outPCM)
}

func truncateAudioLabel(s string, maxRunes int) string {
	r := []rune(strings.TrimSpace(s))
	if len(r) <= maxRunes || maxRunes < 4 {
		return string(r)
	}
	return string(r[:maxRunes-3]) + "..."
}

// ParsePulseSinkInputs extracts per-application playback streams from `pactl list sink-inputs`.
func ParsePulseSinkInputs(out string) []CaptureDeviceInfo {
	var res []CaptureDeviceInfo
	var curIdx, curApp, curMedia string
	flush := func() {
		if curIdx == "" {
			return
		}
		name := curApp
		if name == "" {
			name = "Aplikasi"
		}
		if curMedia != "" && curMedia != "Playback" && curMedia != "ALSA Playback" {
			name += " - " + curMedia
		}
		res = append(res, CaptureDeviceInfo{
			ID:   curIdx,
			Kind: "parec-stream",
			Name: truncateAudioLabel(fmt.Sprintf("App: %s · #%s", name, curIdx), 46),
		})
	}
	for _, raw := range strings.Split(out, "\n") {
		line := strings.TrimSpace(raw)
		if strings.HasPrefix(line, "Sink Input #") {
			flush()
			curIdx = strings.TrimPrefix(line, "Sink Input #")
			curApp = ""
			curMedia = ""
		} else if strings.HasPrefix(line, "application.name = ") {
			curApp = strings.Trim(strings.TrimPrefix(line, "application.name = "), `"`)
		} else if strings.HasPrefix(line, "media.name = ") {
			curMedia = strings.Trim(strings.TrimPrefix(line, "media.name = "), `"`)
		}
	}
	flush()
	return res
}

// ParsePulseShortSinks extracts sink monitor sources from `pactl list short sinks`.
func ParsePulseShortSinks(out string) []CaptureDeviceInfo {
	var res []CaptureDeviceInfo
	for _, raw := range strings.Split(out, "\n") {
		fields := strings.Fields(raw)
		if len(fields) < 2 {
			continue
		}
		sinkName := fields[1]
		short := sinkName
		if idx := strings.LastIndex(short, "__"); idx >= 0 && idx+2 < len(short) {
			short = strings.TrimSuffix(short[idx+2:], "__sink")
		} else if dot := strings.LastIndex(short, "."); dot >= 0 && dot+1 < len(short) {
			short = short[dot+1:]
		}
		res = append(res, CaptureDeviceInfo{
			ID:   sinkName + ".monitor",
			Kind: "parec-device",
			Name: truncateAudioLabel(fmt.Sprintf("Monitor: %s · #%s", short, fields[0]), 46),
		})
	}
	return res
}

func ResampleInterleaved48k(in []int16, inRate, inCh, outCh int) []int16 {
	if len(in) == 0 || inRate <= 0 || inCh <= 0 || (outCh != 1 && outCh != 2) {
		return nil
	}
	inFrames := len(in) / inCh
	if inFrames == 0 {
		return nil
	}
	ratio := float64(inRate) / float64(SampleRate)
	outFrames := inFrames
	if inRate != SampleRate {
		outFrames = int(float64(inFrames) / ratio)
	}
	if outFrames <= 0 {
		return nil
	}
	out := make([]int16, outFrames*outCh)
	for i := 0; i < outFrames; i++ {
		pos := float64(i)
		if inRate != SampleRate {
			pos = float64(i) * ratio
		}
		idx := int(pos)
		if idx >= inFrames {
			idx = inFrames - 1
		}
		idxNext := idx + 1
		if idxNext >= inFrames {
			idxNext = idx
		}
		frac := pos - float64(idx)

		if outCh == 1 {
			var s0, s1 float64
			for c := 0; c < inCh; c++ {
				s0 += float64(in[idx*inCh+c])
				s1 += float64(in[idxNext*inCh+c])
			}
			s0 /= float64(inCh)
			s1 /= float64(inCh)
			out[i] = int16(math.Round(s0 + frac*(s1-s0)))
		} else {
			l0 := float64(in[idx*inCh])
			r0 := l0
			if inCh >= 2 {
				r0 = float64(in[idx*inCh+1])
			}
			l1 := float64(in[idxNext*inCh])
			r1 := l1
			if inCh >= 2 {
				r1 = float64(in[idxNext*inCh+1])
			}
			out[i*2] = int16(math.Round(l0 + frac*(l1-l0)))
			out[i*2+1] = int16(math.Round(r0 + frac*(r1-r0)))
		}
	}
	return out
}

func DecodeAudioFile48k(path string, outCh int) ([]int16, error) {
	ext := strings.ToLower(filepath.Ext(path))
	if ext == ".wav" {
		return decodeWavFile48k(path, outCh)
	}
	if ext == ".mp3" {
		return decodeMp3File48k(path, outCh)
	}
	return nil, fmt.Errorf("format tidak didukung: %s (gunakan WAV/MP3)", ext)
}

const maxWavDataBytes = 64 * 1024 * 1024 // Cap single-shot WAV RAM read at 64 MB

type wavStreamHeader struct {
	sampleRate int
	channels   int
	dataBytes  int64
}

func parseWavHeader(f *os.File) (wavStreamHeader, error) {
	var hdr [12]byte
	if _, err := io.ReadFull(f, hdr[:]); err != nil {
		return wavStreamHeader{}, err
	}
	if string(hdr[0:4]) != "RIFF" || string(hdr[8:12]) != "WAVE" {
		return wavStreamHeader{}, fmt.Errorf("bukan file WAV valid")
	}
	var out wavStreamHeader
	var bps int
	for {
		var chdr [8]byte
		if _, err := io.ReadFull(f, chdr[:]); err != nil {
			break
		}
		sz := int64(binary.LittleEndian.Uint32(chdr[4:8]))
		id := string(chdr[0:4])
		if id == "fmt " && sz >= 16 && sz <= 1024 {
			fb := make([]byte, sz)
			if _, err := io.ReadFull(f, fb); err != nil {
				return wavStreamHeader{}, err
			}
			if binary.LittleEndian.Uint16(fb[0:2]) != 1 {
				return wavStreamHeader{}, fmt.Errorf("hanya WAV PCM uncompressed yang didukung")
			}
			out.channels = int(binary.LittleEndian.Uint16(fb[2:4]))
			out.sampleRate = int(binary.LittleEndian.Uint32(fb[4:8]))
			bps = int(binary.LittleEndian.Uint16(fb[14:16]))
		} else if id == "data" && sz > 0 {
			out.dataBytes = sz
			break
		} else if sz > 0 {
			if _, err := f.Seek(sz, io.SeekCurrent); err != nil {
				break
			}
		}
		if sz%2 == 1 {
			_, _ = f.Seek(1, io.SeekCurrent)
		}
	}
	if out.dataBytes <= 0 || out.sampleRate < 8000 || out.sampleRate > 192000 || out.channels < 1 || out.channels > 8 || bps != 16 {
		return wavStreamHeader{}, fmt.Errorf("format WAV harus 16-bit PCM (8-192 kHz, 1-8 ch)")
	}
	return out, nil
}

// StreamAudioFile48k decodes WAV/MP3 incrementally with constant low memory (<64 KB) and yields exact 20ms 48 kHz frames.
// Prevents >1 GB RAM spikes and >2s track-transition pauses that would trip Receiver silence watchdogs.
func StreamAudioFile48k(path string, outCh int, stopCh <-chan struct{}, onFrame func(frame []int16) bool) error {
	if outCh != 1 && outCh != 2 {
		outCh = 2
	}
	ext := strings.ToLower(filepath.Ext(path))
	f, err := os.Open(path)
	if err != nil {
		return err
	}
	defer f.Close()

	var reader io.Reader
	var inRate, inCh int
	switch ext {
	case ".wav":
		wh, err := parseWavHeader(f)
		if err != nil {
			return err
		}
		inRate = wh.sampleRate
		inCh = wh.channels
		reader = io.LimitReader(f, wh.dataBytes)
	case ".mp3":
		dec, err := mp3.NewDecoder(f)
		if err != nil {
			return err
		}
		inRate = dec.SampleRate()
		inCh = 2
		reader = dec
	default:
		return fmt.Errorf("format tidak didukung: %s (gunakan WAV/MP3)", ext)
	}
	if inRate <= 0 || inCh <= 0 {
		return fmt.Errorf("header audio tidak valid")
	}

	frameSamplesOut := FrameSamples * outCh
	bytesPerInFrame := inCh * 2
	readBuf := make([]byte, 4096-(4096%bytesPerInFrame))
	if len(readBuf) < bytesPerInFrame {
		readBuf = make([]byte, bytesPerInFrame*64)
	}
	ratio := float64(inRate) / float64(SampleRate)
	var pendingIn []int16
	var outAccum []int16
	srcPos := 0.0
	emittedAny := false

	for {
		select {
		case <-stopCh:
			return nil
		default:
		}
		n, rerr := reader.Read(readBuf)
		if n > 0 {
			aligned := n - (n % bytesPerInFrame)
			for i := 0; i < aligned; i += 2 {
				pendingIn = append(pendingIn, int16(binary.LittleEndian.Uint16(readBuf[i:i+2])))
			}
			inFrames := len(pendingIn) / inCh
			for inFrames >= 2 && srcPos < float64(inFrames-1) {
				idx := int(srcPos)
				frac := srcPos - float64(idx)
				idxNext := idx + 1
				if outCh == 1 {
					var s0, s1 float64
					for c := 0; c < inCh; c++ {
						s0 += float64(pendingIn[idx*inCh+c])
						s1 += float64(pendingIn[idxNext*inCh+c])
					}
					s0 /= float64(inCh)
					s1 /= float64(inCh)
					outAccum = append(outAccum, int16(math.Round(s0+frac*(s1-s0))))
				} else {
					l0 := float64(pendingIn[idx*inCh])
					r0 := l0
					if inCh >= 2 {
						r0 = float64(pendingIn[idx*inCh+1])
					}
					l1 := float64(pendingIn[idxNext*inCh])
					r1 := l1
					if inCh >= 2 {
						r1 = float64(pendingIn[idxNext*inCh+1])
					}
					outAccum = append(outAccum,
						int16(math.Round(l0+frac*(l1-l0))),
						int16(math.Round(r0+frac*(r1-r0))))
				}
				srcPos += ratio
			}
			consumed := int(srcPos)
			if consumed > 0 && consumed < inFrames {
				drop := consumed * inCh
				copy(pendingIn, pendingIn[drop:])
				pendingIn = pendingIn[:len(pendingIn)-drop]
				srcPos -= float64(consumed)
			}

			for len(outAccum) >= frameSamplesOut {
				frame := make([]int16, frameSamplesOut)
				copy(frame, outAccum[:frameSamplesOut])
				copy(outAccum, outAccum[frameSamplesOut:])
				outAccum = outAccum[:len(outAccum)-frameSamplesOut]
				emittedAny = true
				if !onFrame(frame) {
					return nil
				}
			}
		}
		if rerr != nil {
			if rerr == io.EOF {
				break
			}
			return rerr
		}
	}

	if len(outAccum) > 0 {
		frame := make([]int16, frameSamplesOut)
		copy(frame, outAccum)
		emittedAny = true
		_ = onFrame(frame)
	}
	if !emittedAny {
		return fmt.Errorf("file audio kosong atau korup")
	}
	return nil
}

func decodeWavFile48k(path string, outCh int) ([]int16, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	wh, err := parseWavHeader(f)
	if err != nil {
		return nil, err
	}
	if wh.dataBytes > maxWavDataBytes {
		return nil, fmt.Errorf("file WAV melebihi batas 64 MB untuk decode penuh; gunakan StreamAudioFile48k")
	}
	rawData := make([]byte, wh.dataBytes)
	if _, err := io.ReadFull(f, rawData); err != nil {
		return nil, err
	}
	pcm := make([]int16, len(rawData)/2)
	for i := range pcm {
		pcm[i] = int16(binary.LittleEndian.Uint16(rawData[i*2 : i*2+2]))
	}
	return ResampleInterleaved48k(pcm, wh.sampleRate, wh.channels, outCh), nil
}

func decodeMp3File48k(path string, outCh int) ([]int16, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	dec, err := mp3.NewDecoder(f)
	if err != nil {
		return nil, err
	}
	raw, err := io.ReadAll(dec)
	if err != nil {
		return nil, err
	}
	pcm := make([]int16, len(raw)/2)
	for i := range pcm {
		pcm[i] = int16(binary.LittleEndian.Uint16(raw[i*2 : i*2+2]))
	}
	// go-mp3 outputs stereo S16LE at dec.SampleRate()
	return ResampleInterleaved48k(pcm, dec.SampleRate(), 2, outCh), nil
}

func ListMusicFiles(dir string) []string {
	entries, err := os.ReadDir(dir)
	if err != nil {
		return nil
	}
	var out []string
	for _, e := range entries {
		if e.IsDir() {
			continue
		}
		ext := strings.ToLower(filepath.Ext(e.Name()))
		if ext == ".mp3" || ext == ".wav" {
			out = append(out, filepath.Join(dir, e.Name()))
		}
	}
	sort.Strings(out)
	return out
}

// OpusEncoderSession wraps Opus 48 kHz (1/2 ch) + RTP PT=96 encoding.
type OpusEncoderSession struct {
	enc      *opus.Encoder
	channels int
	seq      uint16
	ts       uint32
	ssrc     uint32
	opusBuf  []byte
}

// RandomNonZeroSSRC generates a non-zero RTP SSRC for session pre-locking on takeover.
func RandomNonZeroSSRC() uint32 {
	s := rand.Uint32()
	if s == 0 {
		s = 0x56415558
	}
	return s
}

func NewOpusEncoderSession(channels, bitrateKbps, complexity int) (*OpusEncoderSession, error) {
	return NewOpusEncoderSessionWithSSRC(channels, bitrateKbps, complexity, RandomNonZeroSSRC())
}

func NewOpusEncoderSessionWithSSRC(channels, bitrateKbps, complexity int, ssrc uint32) (*OpusEncoderSession, error) {
	if ssrc == 0 {
		ssrc = RandomNonZeroSSRC()
	}
	if channels != 1 && channels != 2 {
		channels = 2
	}
	enc, err := opus.NewEncoder(SampleRate, channels, opus.AppAudio)
	if err != nil {
		return nil, err
	}
	if bitrateKbps <= 0 {
		if channels == 2 {
			bitrateKbps = 96
		} else {
			bitrateKbps = 64
		}
	}
	_ = enc.SetBitrate(bitrateKbps * 1000)
	_ = enc.SetInBandFEC(true)
	_ = enc.SetPacketLossPerc(5)
	_ = enc.SetComplexity(complexity)
	return &OpusEncoderSession{
		enc:      enc,
		channels: channels,
		seq:      uint16(rand.Intn(65536)),
		ts:       rand.Uint32(),
		ssrc:     ssrc,
		opusBuf:  make([]byte, 1400),
	}, nil
}

func (s *OpusEncoderSession) EncodeRTP(pcm []int16) ([]byte, error) {
	n, err := s.enc.Encode(pcm, s.opusBuf)
	if err != nil {
		return nil, err
	}
	pkt := rtp.Packet{
		Header: rtp.Header{
			Version:        2,
			PayloadType:    PayloadTypeOpus,
			SequenceNumber: s.seq,
			Timestamp:      s.ts,
			SSRC:           s.ssrc,
		},
		Payload: s.opusBuf[:n],
	}
	s.seq++
	s.ts += FrameSamples
	return pkt.Marshal()
}

// SoftReceiverEngine implements ReceiverCallbacks: RTP UDP :47102 -> AdaptiveJitterBuffer -> Opus Decode -> ALSA/Null + Silence Watchdog.
type SoftReceiverEngine struct {
	decMu        sync.Mutex
	mu           sync.Mutex
	rtpPort      int
	udpConn      *net.UDPConn
	jb           *AdaptiveJitterBuffer
	dec          *opus.Decoder
	channels     int
	volume       int
	muted        bool
	active       bool
	senderIP     string
	hasSSRC      bool
	lockedSSRC   uint32
	levelDB      atomic.Int64 // x100
	rxPackets    atomic.Uint64
	underruns    atomic.Uint64
	lastRtpMs    atomic.Int64
	watchdogMs   int64
	fadeGain     float64
	needFadeIn   bool
	pcmRing      []int16
	ringMu       sync.Mutex
	malgoCtx     *malgo.AllocatedContext
	malgoDev     *malgo.Device
	stopCh       chan struct{}
	disableAudio bool
}

func NewSoftReceiverEngine(rtpPort int, disableHardwareAudio bool) *SoftReceiverEngine {
	if rtpPort <= 0 {
		rtpPort = DefaultRtpPort
	}
	r := &SoftReceiverEngine{
		rtpPort:      rtpPort,
		jb:           NewAdaptiveJitterBuffer(3),
		channels:     2,
		volume:       80,
		watchdogMs:   SilenceWatchdogMs,
		disableAudio: disableHardwareAudio,
	}
	r.levelDB.Store(-10000)
	return r
}

func (r *SoftReceiverEngine) OnSessionStarted(p SessionParams) error {
	r.OnSessionStopped()

	ch := p.Channels
	if ch != 1 && ch != 2 {
		ch = 2
	}
	dec, err := opus.NewDecoder(SampleRate, ch)
	if err != nil {
		return err
	}
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: r.rtpPort})
	if err != nil {
		return err
	}

	r.mu.Lock()
	r.channels = ch
	r.dec = dec
	r.udpConn = conn
	r.senderIP = p.SenderIP
	r.hasSSRC = (p.SSRC != 0)
	r.lockedSSRC = p.SSRC
	r.active = true
	r.needFadeIn = true
	r.fadeGain = 0
	r.stopCh = make(chan struct{})
	r.jb.Reset(3)
	r.rxPackets.Store(0)
	r.underruns.Store(0)
	r.lastRtpMs.Store(time.Now().UnixMilli())
	r.mu.Unlock()

	if !r.disableAudio {
		if err := r.startPlayback(ch); err != nil {
			r.OnSessionStopped()
			return fmt.Errorf("audio output init failed: %w", err)
		}
	}
	go r.rxLoop(conn, r.stopCh)
	go r.decodeLoop(r.stopCh)
	return nil
}

func (r *SoftReceiverEngine) OnSessionStopped() {
	r.decMu.Lock()
	r.mu.Lock()
	r.active = false
	ch := r.stopCh
	conn := r.udpConn
	r.stopCh = nil
	r.udpConn = nil
	r.dec = nil
	r.senderIP = ""
	r.hasSSRC = false
	r.lockedSSRC = 0
	r.mu.Unlock()
	r.decMu.Unlock()

	if ch != nil {
		select {
		case <-ch:
		default:
			close(ch)
		}
	}
	if conn != nil {
		_ = conn.Close()
	}
	r.stopPlayback()
	r.ringMu.Lock()
	r.pcmRing = nil
	r.ringMu.Unlock()
	r.levelDB.Store(-10000)
}

func (r *SoftReceiverEngine) OnVolumeChanged(vol int, muted bool) {
	r.mu.Lock()
	r.volume = vol
	r.muted = muted
	r.mu.Unlock()
}

func (r *SoftReceiverEngine) GetAudioStats() (float64, float64, uint64, uint64, int64) {
	return float64(r.levelDB.Load()) / 100.0,
		r.jb.JitterMs(),
		r.underruns.Load(),
		r.rxPackets.Load(),
		r.lastRtpMs.Load()
}

func (r *SoftReceiverEngine) rxLoop(conn *net.UDPConn, stopCh chan struct{}) {
	buf := make([]byte, 2048)
	for {
		_ = conn.SetReadDeadline(time.Now().Add(200 * time.Millisecond))
		n, peer, err := conn.ReadFromUDP(buf)
		select {
		case <-stopCh:
			return
		default:
		}
		if err != nil {
			continue
		}
		r.mu.Lock()
		allowedIP := r.senderIP
		r.mu.Unlock()
		if allowedIP != "" && peer != nil && peer.IP != nil {
			if allowedIP != "127.0.0.1" && peer.IP.String() != allowedIP {
				continue
			}
		}
		var pkt rtp.Packet
		if err := pkt.Unmarshal(buf[:n]); err != nil {
			continue
		}
		if pkt.PayloadType != PayloadTypeOpus || len(pkt.Payload) == 0 {
			continue
		}
		r.mu.Lock()
		if !r.hasSSRC {
			r.hasSSRC = true
			r.lockedSSRC = pkt.SSRC
		} else if pkt.SSRC != r.lockedSSRC {
			r.mu.Unlock()
			continue
		}
		r.mu.Unlock()
		r.rxPackets.Add(1)
		r.lastRtpMs.Store(time.Now().UnixMilli())
		r.jb.Push(&pkt)
	}
}

func (r *SoftReceiverEngine) decodeLoop(stopCh chan struct{}) {
	tk := time.NewTicker(20 * time.Millisecond)
	defer tk.Stop()

	for {
		select {
		case <-stopCh:
			return
		case <-tk.C:
			r.stepDecodeOnce(time.Now().UnixMilli())
		}
	}
}

func (r *SoftReceiverEngine) stepDecodeOnce(nowMs int64) {
	r.decMu.Lock()
	defer r.decMu.Unlock()

	r.mu.Lock()
	if !r.active || r.dec == nil {
		r.mu.Unlock()
		return
	}
	dec := r.dec
	ch := r.channels
	vol := r.volume
	muted := r.muted
	wdMs := r.watchdogMs
	r.mu.Unlock()

	// 2-second anti-buzz silence watchdog
	if nowMs-r.lastRtpMs.Load() > wdMs {
		r.levelDB.Store(-10000)
		r.ringMu.Lock()
		if len(r.pcmRing) > 0 {
			r.pcmRing = r.pcmRing[:0]
		}
		r.ringMu.Unlock()
		return
	}

	pcm := make([]int16, FrameSamples*ch)
	payload, ok, plc := r.jb.Pop(1)
	if !ok && !plc {
		return
	}
	var nSamples int
	var err error
	if ok {
		nSamples, err = dec.Decode(payload, pcm)
	} else {
		err = dec.DecodePLC(pcm)
		if err == nil {
			nSamples = FrameSamples
		}
		r.underruns.Add(1)
	}
	if err != nil || nSamples <= 0 {
		return
	}
	total := nSamples * ch
	outSlice := pcm[:total]

	r.mu.Lock()
	doFade := r.needFadeIn
	r.needFadeIn = false
	r.mu.Unlock()
	if doFade {
		ramp := nSamples
		if ramp > 240 {
			ramp = 240 // 5ms soft fade-in
		}
		for i := 0; i < ramp; i++ {
			f := float64(i+1) / float64(ramp)
			for c := 0; c < ch; c++ {
				outSlice[i*ch+c] = int16(float64(outSlice[i*ch+c]) * f)
			}
		}
	}

	gain := float64(vol) / 100.0
	if muted {
		gain = 0
	}
	db := ScaleAndMeasureDB(outSlice, gain)
	r.levelDB.Store(int64(math.Round(db * 100.0)))

	r.ringMu.Lock()
	// Clamp playback ring to <=160ms (8 frames) to prevent long-term 24/7 crystal clock-drift latency creep
	maxRing := 8 * FrameSamples * ch
	if len(r.pcmRing)+len(outSlice) > maxRing {
		drop := FrameSamples * ch
		if drop < len(r.pcmRing) {
			copy(r.pcmRing, r.pcmRing[drop:])
			r.pcmRing = r.pcmRing[:len(r.pcmRing)-drop]
		} else {
			r.pcmRing = r.pcmRing[:0]
		}
	}
	r.pcmRing = append(r.pcmRing, outSlice...)
	r.ringMu.Unlock()
}

func (r *SoftReceiverEngine) startPlayback(channels int) error {
	ctx, err := malgo.InitContext(nil, malgo.ContextConfig{}, nil)
	if err != nil {
		return err
	}
	cfg := malgo.DefaultDeviceConfig(malgo.Playback)
	cfg.Playback.Format = malgo.FormatS16
	cfg.Playback.Channels = uint32(channels)
	cfg.SampleRate = SampleRate
	cfg.PeriodSizeInMilliseconds = 20

	dev, err := malgo.InitDevice(ctx.Context, cfg, malgo.DeviceCallbacks{
		Data: func(outputSamples, _ []byte, framecount uint32) {
			need := int(framecount) * channels
			r.ringMu.Lock()
			avail := len(r.pcmRing)
			copyN := need
			if copyN > avail {
				copyN = avail
			}
			for i := 0; i < copyN; i++ {
				binary.LittleEndian.PutUint16(outputSamples[i*2:i*2+2], uint16(r.pcmRing[i]))
			}
			for i := copyN; i < need; i++ {
				outputSamples[i*2] = 0
				outputSamples[i*2+1] = 0
			}
			if copyN > 0 {
				copy(r.pcmRing, r.pcmRing[copyN:])
				r.pcmRing = r.pcmRing[:avail-copyN]
			}
			r.ringMu.Unlock()
		},
	})
	if err != nil {
		_ = ctx.Uninit()
		ctx.Free()
		return err
	}
	if err := dev.Start(); err != nil {
		dev.Uninit()
		_ = ctx.Uninit()
		ctx.Free()
		return err
	}
	r.mu.Lock()
	r.malgoCtx = ctx
	r.malgoDev = dev
	r.mu.Unlock()
	return nil
}

func (r *SoftReceiverEngine) stopPlayback() {
	r.mu.Lock()
	dev := r.malgoDev
	ctx := r.malgoCtx
	r.malgoDev = nil
	r.malgoCtx = nil
	r.mu.Unlock()
	if dev != nil {
		_ = dev.Stop()
		dev.Uninit()
	}
	if ctx != nil {
		_ = ctx.Uninit()
		ctx.Free()
	}
}
