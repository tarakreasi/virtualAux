package main

import (
	"bytes"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"html"
	"io"
	"net"
	"net/http"
	"strings"
	"sync"
	"time"
)

const (
	DefaultCtrlPort      = 47100
	DefaultRtpPort       = 47102
	SampleRate           = 48000
	FrameSamples         = 960 // 20 ms @ 48 kHz
	PayloadTypeOpus      = 96
	KeepaliveIntervalSec = 2
	SessionTimeoutMs     = 5000
	SilenceWatchdogMs    = 2000
)

var ErrSessionExpired = fmt.Errorf("session expired or replaced")

type StatusResponse struct {
	Version        int     `json:"version"`
	Name           string  `json:"name"`
	State          string  `json:"state"`
	ActiveSenderIP string  `json:"active_sender_ip"`
	SenderName     string  `json:"sender_name,omitempty"`
	Volume         int     `json:"volume"`
	Muted          bool    `json:"muted"`
	LevelDB        float64 `json:"level_db"`
	Codec          string  `json:"codec"`
	SampleRate     int     `json:"sample_rate"`
	Channels       int     `json:"channels"`
	JitterMs       float64 `json:"jitter_ms"`
	Underruns      uint64  `json:"underruns"`
	RxPackets      uint64  `json:"rx_packets"`
}

type SessionStartRequest struct {
	SenderName    string `json:"sender_name"`
	Codec         string `json:"codec"`
	SampleRate    int    `json:"sample_rate"`
	Channels      int    `json:"channels"`
	BitrateKbps   int    `json:"bitrate_kbps,omitempty"`
	SSRC          uint32 `json:"ssrc,omitempty"`
	ForceTakeover bool   `json:"force_takeover"`
	AdminPin      string `json:"admin_pin,omitempty"`
}

type SessionStartResponse struct {
	OK           bool   `json:"ok"`
	SessionToken string `json:"session_token,omitempty"`
	RtpPort      int    `json:"rtp_port,omitempty"`
	KeepaliveSec int    `json:"keepalive_sec,omitempty"`
	Error        string `json:"error,omitempty"`
}

type SessionTokenRequest struct {
	SessionToken string `json:"session_token"`
	AdminPin     string `json:"admin_pin,omitempty"`
}

type VolumeRequest struct {
	SessionToken string `json:"session_token,omitempty"`
	AdminPin     string `json:"admin_pin,omitempty"`
	Volume       int    `json:"volume"`
	Muted        bool   `json:"muted"`
}

type SessionParams struct {
	Token      string
	SenderIP   string
	SenderName string
	Channels   int
	SampleRate int
	SSRC       uint32
}

type ReceiverCallbacks interface {
	OnSessionStarted(p SessionParams) error
	OnSessionStopped()
	OnVolumeChanged(vol int, muted bool)
	GetAudioStats() (levelDB float64, jitterMs float64, underruns uint64, rxPackets uint64, lastRtpMs int64)
}

type ReceiverServer struct {
	sessMu       sync.Mutex
	mu           sync.Mutex
	name         string
	ctrlPort     int
	rtpPort      int
	volume       int
	muted        bool
	state        string
	token        string
	senderIP     string
	senderName   string
	channels     int
	lastAliveMs  int64
	timeoutMs    int64
	cb           ReceiverCallbacks
	httpSrv      *http.Server
	stopCh       chan struct{}
}

func NewReceiverServer(name string, ctrlPort, rtpPort int, cb ReceiverCallbacks) *ReceiverServer {
	if ctrlPort <= 0 {
		ctrlPort = DefaultCtrlPort
	}
	if rtpPort <= 0 {
		rtpPort = DefaultRtpPort
	}
	return &ReceiverServer{
		name:      name,
		ctrlPort:  ctrlPort,
		rtpPort:   rtpPort,
		volume:    80,
		state:     "IDLE",
		channels:  2,
		timeoutMs: SessionTimeoutMs,
		cb:        cb,
		stopCh:    make(chan struct{}),
	}
}

func randomToken() string {
	var b [8]byte
	_, _ = rand.Read(b[:])
	return hex.EncodeToString(b[:])
}

func extractPeerIP(r *http.Request) string {
	host, _, err := net.SplitHostPort(r.RemoteAddr)
	if err != nil {
		return r.RemoteAddr
	}
	return host
}

func writeJSON(w http.ResponseWriter, code int, v interface{}) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	_ = json.NewEncoder(w).Encode(v)
}

func (s *ReceiverServer) IsBusy() bool {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.state == "PLAYING" && s.token != ""
}

func (s *ReceiverServer) ActiveSenderIP() string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.senderIP
}

func (s *ReceiverServer) VolumeState() (int, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.volume, s.muted
}

func (s *ReceiverServer) Handler() http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("/", s.handleIndex)
	mux.HandleFunc("/api/v1/status", s.handleStatus)
	mux.HandleFunc("/api/v1/session/start", s.handleSessionStart)
	mux.HandleFunc("/api/v1/session/keepalive", s.handleKeepalive)
	mux.HandleFunc("/api/v1/session/stop", s.handleStop)
	mux.HandleFunc("/api/v1/volume", s.handleVolume)
	return mux
}

func (s *ReceiverServer) Start() error {
	ln, err := net.Listen("tcp", fmt.Sprintf(":%d", s.ctrlPort))
	if err != nil {
		return err
	}
	s.httpSrv = &http.Server{Handler: s.Handler(), ReadHeaderTimeout: 3 * time.Second}
	go s.watchdogLoop()
	go func() {
		_ = s.httpSrv.Serve(ln)
	}()
	return nil
}

func (s *ReceiverServer) Close() {
	select {
	case <-s.stopCh:
	default:
		close(s.stopCh)
	}
	if s.httpSrv != nil {
		_ = s.httpSrv.Close()
	}
}

func (s *ReceiverServer) watchdogLoop() {
	tk := time.NewTicker(500 * time.Millisecond)
	defer tk.Stop()
	for {
		select {
		case <-s.stopCh:
			return
		case <-tk.C:
			s.CheckTimeout(time.Now().UnixMilli())
		}
	}
}

func (s *ReceiverServer) CheckTimeout(nowMs int64) {
	s.sessMu.Lock()
	defer s.sessMu.Unlock()
	var expired bool
	s.mu.Lock()
	if s.state == "PLAYING" && s.token != "" {
		// Enforce keepalive timeout independently so dead/stale HTTP sessions cannot linger indefinitely
		if nowMs-s.lastAliveMs > s.timeoutMs {
			s.state = "IDLE"
			s.token = ""
			s.senderIP = ""
			s.senderName = ""
			expired = true
		}
	}
	s.mu.Unlock()
	if expired && s.cb != nil {
		s.cb.OnSessionStopped()
	}
}

func (s *ReceiverServer) handleIndex(w http.ResponseWriter, r *http.Request) {
	if r.URL.Path != "/" {
		http.NotFound(w, r)
		return
	}
	s.mu.Lock()
	st, name, snd, vol, muted := s.state, s.name, s.senderIP, s.volume, s.muted
	s.mu.Unlock()
	escName := html.EscapeString(name)
	escSnd := html.EscapeString(snd)
	w.Header().Set("Content-Type", "text/html; charset=utf-8")
	fmt.Fprintf(w, `<!doctype html><html><head><meta charset="utf-8"><meta http-equiv="refresh" content="2"><title>%s</title>
<style>body{font-family:system-ui,sans-serif;background:#111418;color:#e2e8f0;padding:24px;max-width:480px;margin:auto}
.card{background:#1c2128;border:1px solid #2d333b;border-radius:10px;padding:16px}h2{margin-top:0;color:#60a5fa}</style></head>
<body><div class="card"><h2>Virtual AUX Receiver: %s</h2><p>Status: <b>%s</b></p><p>Active Sender: <b>%s</b></p><p>Volume: <b>%d%%</b> (Muted: %v)</p><p>RTP Port: <b>%d</b> • Opus 48 kHz</p></div></body></html>`,
		escName, escName, st, escSnd, vol, muted, s.rtpPort)
}

func (s *ReceiverServer) handleStatus(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodGet {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "method not allowed"})
		return
	}
	var levelDB, jitterMs float64 = -100.0, 0
	var underruns, rxPkts uint64
	if s.cb != nil {
		levelDB, jitterMs, underruns, rxPkts, _ = s.cb.GetAudioStats()
	}
	s.mu.Lock()
	resp := StatusResponse{
		Version:        1,
		Name:           s.name,
		State:          s.state,
		ActiveSenderIP: s.senderIP,
		SenderName:     s.senderName,
		Volume:         s.volume,
		Muted:          s.muted,
		LevelDB:        levelDB,
		Codec:          "opus",
		SampleRate:     SampleRate,
		Channels:       s.channels,
		JitterMs:       jitterMs,
		Underruns:      underruns,
		RxPackets:      rxPkts,
	}
	s.mu.Unlock()
	writeJSON(w, http.StatusOK, resp)
}

func (s *ReceiverServer) handleSessionStart(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "method not allowed"})
		return
	}
	body, err := io.ReadAll(io.LimitReader(r.Body, 8192))
	if err != nil {
		writeJSON(w, http.StatusBadRequest, SessionStartResponse{Error: "invalid body"})
		return
	}
	var req SessionStartRequest
	if err := json.Unmarshal(body, &req); err != nil {
		writeJSON(w, http.StatusBadRequest, SessionStartResponse{Error: "invalid json"})
		return
	}
	if req.Codec != "" && req.Codec != "opus" {
		writeJSON(w, http.StatusBadRequest, SessionStartResponse{Error: "unsupported codec"})
		return
	}
	if req.SampleRate != 0 && req.SampleRate != SampleRate {
		writeJSON(w, http.StatusBadRequest, SessionStartResponse{Error: "sample_rate must be 48000"})
		return
	}
	ch := req.Channels
	if ch != 1 && ch != 2 {
		ch = 2
	}
	peerIP := extractPeerIP(r)

	// Serialize session start/stop transitions so concurrent takeovers cannot race on UDP/audio handles
	s.sessMu.Lock()
	defer s.sessMu.Unlock()

	s.mu.Lock()
	if s.state == "PLAYING" && s.token != "" && !req.ForceTakeover {
		curSender := s.senderName
		if curSender == "" {
			curSender = s.senderIP
		}
		s.mu.Unlock()
		writeJSON(w, http.StatusConflict, SessionStartResponse{
			OK:    false,
			Error: fmt.Sprintf("receiver sedang dipakai oleh %s", curSender),
		})
		return
	}
	tok := randomToken()
	s.state = "PLAYING"
	s.token = tok
	s.senderIP = peerIP
	s.senderName = strings.TrimSpace(req.SenderName)
	s.channels = ch
	s.lastAliveMs = time.Now().UnixMilli()
	s.mu.Unlock()

	if s.cb != nil {
		if err := s.cb.OnSessionStarted(SessionParams{
			Token:      tok,
			SenderIP:   peerIP,
			SenderName: req.SenderName,
			Channels:   ch,
			SampleRate: SampleRate,
			SSRC:       req.SSRC,
		}); err != nil {
			s.mu.Lock()
			s.state = "IDLE"
			s.token = ""
			s.senderIP = ""
			s.senderName = ""
			s.mu.Unlock()
			writeJSON(w, http.StatusInternalServerError, SessionStartResponse{Error: err.Error()})
			return
		}
	}

	writeJSON(w, http.StatusOK, SessionStartResponse{
		OK:           true,
		SessionToken: tok,
		RtpPort:      s.rtpPort,
		KeepaliveSec: KeepaliveIntervalSec,
	})
}

func (s *ReceiverServer) handleKeepalive(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "method not allowed"})
		return
	}
	var req SessionTokenRequest
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid json"})
		return
	}
	s.mu.Lock()
	ok := s.state == "PLAYING" && s.token != "" && req.SessionToken == s.token
	if ok {
		s.lastAliveMs = time.Now().UnixMilli()
	}
	s.mu.Unlock()
	if !ok {
		writeJSON(w, http.StatusConflict, map[string]interface{}{"ok": false, "error": "session expired"})
		return
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"ok": true})
}

func (s *ReceiverServer) handleStop(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "method not allowed"})
		return
	}
	var req SessionTokenRequest
	_ = json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req)
	s.sessMu.Lock()
	defer s.sessMu.Unlock()
	stopped := false
	unauthorized := false
	s.mu.Lock()
	if s.state == "PLAYING" && s.token != "" {
		if req.SessionToken != "" && req.SessionToken == s.token {
			s.state = "IDLE"
			s.token = ""
			s.senderIP = ""
			s.senderName = ""
			stopped = true
		} else {
			unauthorized = true
		}
	}
	s.mu.Unlock()
	if unauthorized {
		writeJSON(w, http.StatusForbidden, map[string]interface{}{"ok": false, "error": "valid session_token required"})
		return
	}
	if stopped && s.cb != nil {
		s.cb.OnSessionStopped()
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"ok": stopped})
}

func (s *ReceiverServer) handleVolume(w http.ResponseWriter, r *http.Request) {
	if r.Method != http.MethodPost {
		writeJSON(w, http.StatusMethodNotAllowed, map[string]string{"error": "method not allowed"})
		return
	}
	var req VolumeRequest
	if err := json.NewDecoder(io.LimitReader(r.Body, 4096)).Decode(&req); err != nil {
		writeJSON(w, http.StatusBadRequest, map[string]string{"error": "invalid json"})
		return
	}
	vol := req.Volume
	if vol < 0 {
		vol = 0
	}
	if vol > 100 {
		vol = 100
	}
	s.mu.Lock()
	if s.state == "PLAYING" && s.token != "" && req.SessionToken != s.token {
		s.mu.Unlock()
		writeJSON(w, http.StatusForbidden, map[string]interface{}{"ok": false, "error": "valid session_token required while PLAYING"})
		return
	}
	s.volume = vol
	s.muted = req.Muted
	s.mu.Unlock()
	if s.cb != nil {
		s.cb.OnVolumeChanged(vol, req.Muted)
	}
	writeJSON(w, http.StatusOK, map[string]interface{}{"ok": true, "volume": vol, "muted": req.Muted})
}

// CtrlClient calls Receiver HTTP/JSON APIs.
type CtrlClient struct {
	http *http.Client
}

func NewCtrlClient() *CtrlClient {
	return NewCtrlClientWithTimeout(2 * time.Second)
}

func NewCtrlClientWithTimeout(timeout time.Duration) *CtrlClient {
	if timeout <= 0 {
		timeout = 2 * time.Second
	}
	tr := &http.Transport{
		MaxIdleConns:        16,
		MaxIdleConnsPerHost: 2,
		IdleConnTimeout:     15 * time.Second,
	}
	return &CtrlClient{http: &http.Client{Timeout: timeout, Transport: tr}}
}

func drainAndClose(r io.ReadCloser) {
	if r == nil {
		return
	}
	_, _ = io.Copy(io.Discard, io.LimitReader(r, 8192))
	_ = r.Close()
}

func (c *CtrlClient) GetStatus(ip string, ctrlPort int) (StatusResponse, error) {
	var out StatusResponse
	resp, err := c.http.Get(fmt.Sprintf("http://%s:%d/api/v1/status", ip, ctrlPort))
	if err != nil {
		return out, err
	}
	defer drainAndClose(resp.Body)
	if resp.StatusCode != 200 {
		return out, fmt.Errorf("status %d", resp.StatusCode)
	}
	err = json.NewDecoder(io.LimitReader(resp.Body, 16384)).Decode(&out)
	return out, err
}

func (c *CtrlClient) StartSession(ip string, ctrlPort int, req SessionStartRequest) (SessionStartResponse, int, error) {
	var out SessionStartResponse
	b, _ := json.Marshal(req)
	resp, err := c.http.Post(fmt.Sprintf("http://%s:%d/api/v1/session/start", ip, ctrlPort),
		"application/json", bytes.NewReader(b))
	if err != nil {
		return out, 0, err
	}
	defer drainAndClose(resp.Body)
	_ = json.NewDecoder(io.LimitReader(resp.Body, 8192)).Decode(&out)
	if resp.StatusCode != 200 {
		return out, resp.StatusCode, fmt.Errorf("%s", out.Error)
	}
	return out, resp.StatusCode, nil
}

func (c *CtrlClient) Keepalive(ip string, ctrlPort int, token string) error {
	b, _ := json.Marshal(SessionTokenRequest{SessionToken: token})
	resp, err := c.http.Post(fmt.Sprintf("http://%s:%d/api/v1/session/keepalive", ip, ctrlPort),
		"application/json", bytes.NewReader(b))
	if err != nil {
		return err
	}
	defer drainAndClose(resp.Body)
	if resp.StatusCode == http.StatusConflict || resp.StatusCode == http.StatusForbidden {
		return ErrSessionExpired
	}
	if resp.StatusCode != 200 {
		return fmt.Errorf("keepalive status %d", resp.StatusCode)
	}
	return nil
}

func (c *CtrlClient) StopSession(ip string, ctrlPort int, token string) {
	b, _ := json.Marshal(SessionTokenRequest{SessionToken: token})
	resp, err := c.http.Post(fmt.Sprintf("http://%s:%d/api/v1/session/stop", ip, ctrlPort),
		"application/json", bytes.NewReader(b))
	if err == nil {
		drainAndClose(resp.Body)
	}
}

func (c *CtrlClient) SetVolume(ip string, ctrlPort int, token string, vol int, muted bool) error {
	b, _ := json.Marshal(VolumeRequest{SessionToken: token, Volume: vol, Muted: muted})
	resp, err := c.http.Post(fmt.Sprintf("http://%s:%d/api/v1/volume", ip, ctrlPort),
		"application/json", bytes.NewReader(b))
	if err != nil {
		return err
	}
	defer drainAndClose(resp.Body)
	if resp.StatusCode != 200 {
		return fmt.Errorf("volume status %d", resp.StatusCode)
	}
	return nil
}
