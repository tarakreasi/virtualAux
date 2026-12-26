package main

import (
	"context"
	"encoding/binary"
	"fmt"
	"net"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"

	"golang.org/x/net/ipv4"
)

const (
	MDNSServiceUDP = "_virtualaux._udp.local."
	MDNSAddr       = "224.0.0.251"
	MDNSPort       = 5353
)

type DiscoveredReceiver struct {
	Instance   string
	Name       string
	IP         string
	CtrlPort   int
	RtpPort    int
	Channels   int
	Busy       bool
	Platform   string
	LastSeenMs int64
}

func isVirtualInterface(name string) bool {
	return platformIsVirtualInterface(name)
}

func activeLanInterfaces() []net.Interface {
	ifaces, err := net.Interfaces()
	if err != nil {
		return nil
	}
	var out []net.Interface
	for _, ifc := range ifaces {
		if (ifc.Flags&net.FlagUp) == 0 || (ifc.Flags&net.FlagLoopback) != 0 {
			continue
		}
		if isVirtualInterface(ifc.Name) {
			continue
		}
		addrs, _ := ifc.Addrs()
		hasV4 := false
		for _, a := range addrs {
			if ipn, ok := a.(*net.IPNet); ok && ipn.IP.To4() != nil {
				hasV4 = true
				break
			}
		}
		if hasV4 {
			out = append(out, ifc)
		}
	}
	sort.SliceStable(out, func(i, j int) bool {
		return out[i].Name < out[j].Name
	})
	return out
}

func firstLocalIPv4() net.IP {
	for _, ifc := range activeLanInterfaces() {
		addrs, _ := ifc.Addrs()
		for _, a := range addrs {
			if ipn, ok := a.(*net.IPNet); ok {
				if v4 := ipn.IP.To4(); v4 != nil {
					return v4
				}
			}
		}
	}
	return net.IPv4(127, 0, 0, 1)
}

func encodeDNSName(name string) []byte {
	name = strings.TrimSuffix(strings.TrimSpace(name), ".")
	if name == "" {
		return []byte{0}
	}
	var buf []byte
	for _, lbl := range strings.Split(name, ".") {
		if len(lbl) > 63 {
			lbl = lbl[:63]
		}
		buf = append(buf, byte(len(lbl)))
		buf = append(buf, []byte(lbl)...)
	}
	buf = append(buf, 0)
	return buf
}

func decodeDNSName(pkt []byte, off int) (string, int, bool) {
	if off < 0 || off >= len(pkt) {
		return "", off, false
	}
	var parts []string
	cur := off
	endOff := -1
	visited := 0
	for {
		if cur >= len(pkt) || visited > 32 {
			return "", off, false
		}
		visited++
		l := int(pkt[cur])
		if l == 0 {
			if endOff < 0 {
				endOff = cur + 1
			}
			break
		}
		if (l & 0xC0) == 0xC0 {
			if cur+1 >= len(pkt) {
				return "", off, false
			}
			ptr := ((l & 0x3F) << 8) | int(pkt[cur+1])
			if endOff < 0 {
				endOff = cur + 2
			}
			cur = ptr
			continue
		}
		cur++
		if cur+l > len(pkt) {
			return "", off, false
		}
		parts = append(parts, string(pkt[cur:cur+l]))
		cur += l
	}
	return strings.Join(parts, ".") + ".", endOff, true
}

// BuildMDNSQuery builds a standard RFC 6762 PTR query for _virtualaux._udp.local.
func BuildMDNSQuery() []byte {
	var pkt []byte
	pkt = append(pkt, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0) // 1 Question
	pkt = append(pkt, encodeDNSName(MDNSServiceUDP)...)
	pkt = append(pkt, 0, 12, 0, 1) // QTYPE=PTR(12), QCLASS=IN(1)
	return pkt
}

// BuildMDNSAnnouncement builds an unsolicited mDNS response packet containing PTR + SRV + TXT + A records.
func BuildMDNSAnnouncement(name string, ip net.IP, ctrlPort, rtpPort, channels int, busy bool, platform string, ttlSec uint32) []byte {
	clean := sanitizeInstance(name)
	instanceFQDN := clean + "." + MDNSServiceUDP
	hostFQDN := strings.ToLower(strings.ReplaceAll(clean, " ", "-")) + ".local."
	if platform == "" {
		platform = "desktop"
	}
	v4 := ip.To4()
	if v4 == nil {
		v4 = firstLocalIPv4()
	}

	var pkt []byte
	// Header: Flags=0x8400 (Response, Authoritative), Answers=4 (PTR, SRV, TXT, A)
	hdr := make([]byte, 12)
	binary.BigEndian.PutUint16(hdr[2:4], 0x8400)
	binary.BigEndian.PutUint16(hdr[6:8], 4)
	pkt = append(pkt, hdr...)

	appendRR := func(rrName string, rrType, rrClass uint16, rdata []byte) {
		pkt = append(pkt, encodeDNSName(rrName)...)
		meta := make([]byte, 10)
		binary.BigEndian.PutUint16(meta[0:2], rrType)
		binary.BigEndian.PutUint16(meta[2:4], rrClass)
		binary.BigEndian.PutUint32(meta[4:8], ttlSec)
		binary.BigEndian.PutUint16(meta[8:10], uint16(len(rdata)))
		pkt = append(pkt, meta...)
		pkt = append(pkt, rdata...)
	}

	// 1. PTR: _virtualaux._udp.local. -> <instance>._virtualaux._udp.local.
	appendRR(MDNSServiceUDP, 12, 0x0001, encodeDNSName(instanceFQDN))

	// 2. SRV: <instance>._virtualaux._udp.local. -> rtpPort on hostFQDN
	var srv []byte
	srvMeta := make([]byte, 6)
	binary.BigEndian.PutUint16(srvMeta[4:6], uint16(rtpPort))
	srv = append(srv, srvMeta...)
	srv = append(srv, encodeDNSName(hostFQDN)...)
	appendRR(instanceFQDN, 33, 0x8001, srv)

	// 3. TXT: key=val pairs
	busyFlag := "0"
	if busy {
		busyFlag = "1"
	}
	txts := []string{
		"ver=1",
		"name=" + name,
		"kind=receiver",
		"platform=" + platform,
		"codec=opus",
		"rate=48000",
		fmt.Sprintf("ch=%d", channels),
		fmt.Sprintf("ctrl=%d", ctrlPort),
		fmt.Sprintf("rtp=%d", rtpPort),
		"busy=" + busyFlag,
	}
	var txtData []byte
	for _, kv := range txts {
		if len(kv) > 250 {
			kv = kv[:250]
		}
		txtData = append(txtData, byte(len(kv)))
		txtData = append(txtData, []byte(kv)...)
	}
	appendRR(instanceFQDN, 16, 0x8001, txtData)

	// 4. A: hostFQDN -> IPv4
	appendRR(hostFQDN, 1, 0x8001, []byte{v4[0], v4[1], v4[2], v4[3]})
	return pkt
}

func sanitizeInstance(s string) string {
	s = strings.TrimSpace(s)
	if s == "" {
		return "Virtual-AUX"
	}
	return strings.ReplaceAll(s, ".", "-")
}

// ParseMDNSPacket extracts Virtual AUX receiver entries from an mDNS response packet.
func ParseMDNSPacket(pkt []byte, fallbackIP string) []DiscoveredReceiver {
	if len(pkt) < 12 {
		return nil
	}
	flags := binary.BigEndian.Uint16(pkt[2:4])
	if (flags & 0x8000) == 0 {
		return nil // query, not response
	}
	qdCount := int(binary.BigEndian.Uint16(pkt[4:6]))
	totalRR := int(binary.BigEndian.Uint16(pkt[6:8])) +
		int(binary.BigEndian.Uint16(pkt[8:10])) +
		int(binary.BigEndian.Uint16(pkt[10:12]))

	off := 12
	for i := 0; i < qdCount; i++ {
		_, nextOff, ok := decodeDNSName(pkt, off)
		if !ok || nextOff+4 > len(pkt) {
			return nil
		}
		off = nextOff + 4
	}

	hosts := make(map[string]string)
	byInstance := make(map[string]*DiscoveredReceiver)
	kindByInst := make(map[string]string)
	ensure := func(inst string) *DiscoveredReceiver {
		if r, ok := byInstance[inst]; ok {
			return r
		}
		r := &DiscoveredReceiver{
			Instance:   inst,
			Name:       strings.TrimSuffix(inst, "."+MDNSServiceUDP),
			CtrlPort:   DefaultCtrlPort,
			RtpPort:    DefaultRtpPort,
			Channels:   2,
			LastSeenMs: time.Now().UnixMilli(),
		}
		byInstance[inst] = r
		return r
	}

	hostTargetForInst := make(map[string]string)
	for i := 0; i < totalRR; i++ {
		rrName, nextOff, ok := decodeDNSName(pkt, off)
		if !ok || nextOff+10 > len(pkt) {
			break
		}
		rrType := binary.BigEndian.Uint16(pkt[nextOff : nextOff+2])
		ttl := binary.BigEndian.Uint32(pkt[nextOff+4 : nextOff+8])
		rdLen := int(binary.BigEndian.Uint16(pkt[nextOff+8 : nextOff+10]))
		rdataStart := nextOff + 10
		rdataEnd := rdataStart + rdLen
		if rdataEnd > len(pkt) {
			break
		}
		off = rdataEnd
		if ttl == 0 {
			continue
		}

		lowName := strings.ToLower(rrName)
		switch rrType {
		case 1: // A
			if rdLen == 4 {
				ipStr := fmt.Sprintf("%d.%d.%d.%d", pkt[rdataStart], pkt[rdataStart+1], pkt[rdataStart+2], pkt[rdataStart+3])
				hosts[lowName] = ipStr
			}
		case 12: // PTR
			if lowName == MDNSServiceUDP {
				target, _, tok := decodeDNSName(pkt, rdataStart)
				if tok && strings.HasSuffix(strings.ToLower(target), MDNSServiceUDP) {
					ensure(target)
				}
			}
		case 33: // SRV
			if rdLen >= 6 && strings.HasSuffix(lowName, MDNSServiceUDP) {
				port := int(binary.BigEndian.Uint16(pkt[rdataStart+4 : rdataStart+6]))
				targetHost, _, tok := decodeDNSName(pkt, rdataStart+6)
				r := ensure(rrName)
				if port > 0 {
					r.RtpPort = port
				}
				if tok {
					hostTargetForInst[rrName] = strings.ToLower(targetHost)
				}
			}
		case 16: // TXT
			if strings.HasSuffix(lowName, MDNSServiceUDP) {
				r := ensure(rrName)
				pos := rdataStart
				for pos < rdataEnd {
					tl := int(pkt[pos])
					pos++
					if pos+tl > rdataEnd {
						break
					}
					kv := string(pkt[pos : pos+tl])
					pos += tl
					if k, v, found := strings.Cut(kv, "="); found {
						switch k {
						case "name":
							if v != "" {
								r.Name = v
							}
						case "ctrl":
							if n, err := strconv.Atoi(v); err == nil && n > 0 {
								r.CtrlPort = n
							}
						case "rtp":
							if n, err := strconv.Atoi(v); err == nil && n > 0 {
								r.RtpPort = n
							}
						case "ch":
							if n, err := strconv.Atoi(v); err == nil && (n == 1 || n == 2) {
								r.Channels = n
							}
						case "busy":
							r.Busy = (v == "1" || v == "true")
						case "platform":
							r.Platform = v
						case "kind":
							kindByInst[rrName] = strings.ToLower(v)
						}
					}
				}
			}
		}
	}

	var out []DiscoveredReceiver
	for inst, r := range byInstance {
		if k, ok := kindByInst[inst]; ok && k != "" && k != "receiver" {
			continue
		}
		if h, ok := hostTargetForInst[inst]; ok {
			if ip, found := hosts[h]; found {
				r.IP = ip
			}
		}
		if r.IP == "" {
			r.IP = fallbackIP
		}
		parsedIP := net.ParseIP(r.IP)
		if parsedIP == nil || parsedIP.IsUnspecified() || parsedIP.IsMulticast() || parsedIP.IsLoopback() {
			continue
		}
		if r.CtrlPort < 1024 || r.RtpPort < 1024 {
			continue
		}
		out = append(out, *r)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Name < out[j].Name })
	return out
}

// ParseResolvSearchDomains parses search/domain suffixes from /etc/resolv.conf content.
func ParseResolvSearchDomains(resolvContent string) []string {
	seen := make(map[string]bool)
	var out []string
	for _, line := range strings.Split(resolvContent, "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") || strings.HasPrefix(line, ";") {
			continue
		}
		fields := strings.Fields(line)
		if len(fields) < 2 {
			continue
		}
		if fields[0] == "search" || fields[0] == "domain" {
			for _, dom := range fields[1:] {
				dom = strings.TrimSuffix(strings.TrimSpace(dom), ".")
				if dom != "" && !seen[dom] {
					seen[dom] = true
					out = append(out, dom)
				}
			}
		}
	}
	return out
}

// ExpandSubnetTargets parses comma/space-separated IPs, hostnames, or IPv4 CIDRs (/24../30, max 254 hosts/CIDR)
// for multi-hop L3 discovery where L2 mDNS multicast cannot cross routers.
func ExpandSubnetTargets(spec string) []string {
	seen := make(map[string]bool)
	var out []string
	add := func(t string) {
		t = strings.TrimSpace(t)
		if t != "" && !seen[t] {
			seen[t] = true
			out = append(out, t)
		}
	}
	tokens := strings.FieldsFunc(spec, func(r rune) bool {
		return r == ',' || r == ';' || r == ' ' || r == '\t' || r == '\n'
	})
	for _, tok := range tokens {
		tok = strings.TrimSpace(tok)
		if tok == "" {
			continue
		}
		if strings.Contains(tok, "/") {
			ip, ipNet, err := net.ParseCIDR(tok)
			if err != nil || ip.To4() == nil {
				continue
			}
			ones, bits := ipNet.Mask.Size()
			if bits != 32 || ones < 24 || ones > 32 {
				continue // Cap CIDR scan safely to <= 254 hosts
			}
			base := binary.BigEndian.Uint32(ipNet.IP.To4())
			hostBits := uint32(32 - ones)
			total := uint32(1) << hostBits
			if total <= 2 {
				add(ip.To4().String())
				continue
			}
			for i := uint32(1); i < total-1; i++ {
				var b [4]byte
				binary.BigEndian.PutUint32(b[:], base+i)
				add(net.IPv4(b[0], b[1], b[2], b[3]).String())
			}
			continue
		}
		// Strip optional :port suffix if user typed IP:port
		if h, _, ok := strings.Cut(tok, ":"); ok && h != "" {
			tok = h
		}
		add(tok)
	}
	return out
}

// ProbeTargetsParallel probes candidate L3 targets concurrently over HTTP GET /api/v1/status.
func ProbeTargetsParallel(targets []string, ctrlPort int, perReqTimeout time.Duration) []DiscoveredReceiver {
	if len(targets) == 0 {
		return nil
	}
	if ctrlPort <= 0 {
		ctrlPort = DefaultCtrlPort
	}
	if perReqTimeout <= 0 {
		perReqTimeout = 450 * time.Millisecond
	}
	cli := NewCtrlClientWithTimeout(perReqTimeout)
	jobs := make(chan string, len(targets))
	for _, t := range targets {
		jobs <- t
	}
	close(jobs)

	workers := 32
	if len(targets) < workers {
		workers = len(targets)
	}
	var mu sync.Mutex
	var out []DiscoveredReceiver
	var wg sync.WaitGroup
	for i := 0; i < workers; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for host := range jobs {
				ipStr := host
				if parsed := net.ParseIP(host); parsed == nil || parsed.To4() == nil {
					ctx, cancel := context.WithTimeout(context.Background(), perReqTimeout)
					ips, err := net.DefaultResolver.LookupIP(ctx, "ip4", host)
					cancel()
					if err != nil || len(ips) == 0 {
						continue
					}
					ipStr = ips[0].String()
				}
				parsedIP := net.ParseIP(ipStr)
				if parsedIP == nil || parsedIP.To4() == nil || parsedIP.IsUnspecified() || parsedIP.IsMulticast() {
					continue
				}
				if st, err := cli.GetStatus(ipStr, ctrlPort); err == nil && st.Version >= 1 {
					mu.Lock()
					out = append(out, DiscoveredReceiver{
						Instance:   st.Name + "@" + ipStr,
						Name:       st.Name,
						IP:         ipStr,
						CtrlPort:   ctrlPort,
						RtpPort:    DefaultRtpPort,
						Channels:   st.Channels,
						Busy:       st.State == "PLAYING",
						Platform:   "l3-unicast",
						LastSeenMs: time.Now().UnixMilli(),
					})
					mu.Unlock()
				}
			}
		}()
	}
	wg.Wait()
	return out
}

// DiscoverUnicastDNS discovers Virtual AUX receivers across routed subnets/VLANs via Unicast DNS-SD & hostname lookup.
func DiscoverUnicastDNS(timeout time.Duration, ctrlPort int) []DiscoveredReceiver {
	if timeout <= 0 {
		timeout = 1200 * time.Millisecond
	}
	if ctrlPort <= 0 {
		ctrlPort = DefaultCtrlPort
	}
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()

	var mu sync.Mutex
	var candidates []string
	seenIP := make(map[string]bool)
	addIP := func(ipStr string) {
		ip := net.ParseIP(strings.TrimSpace(ipStr))
		if ip == nil || ip.To4() == nil || ip.IsUnspecified() || ip.IsMulticast() || ip.IsLoopback() {
			return
		}
		s := ip.String()
		mu.Lock()
		if !seenIP[s] {
			seenIP[s] = true
			candidates = append(candidates, s)
		}
		mu.Unlock()
	}

	var wg sync.WaitGroup
	// 1. Query DNS-SD SRV _virtualaux._udp.<search_domain> concurrently
	for _, dom := range platformSearchDomains() {
		wg.Add(1)
		go func(d string) {
			defer wg.Done()
			if _, addrs, err := net.DefaultResolver.LookupSRV(ctx, "virtualaux", "udp", d); err == nil {
				for _, srv := range addrs {
					if ips, err2 := net.DefaultResolver.LookupHost(ctx, srv.Target); err2 == nil {
						for _, ip := range ips {
							addIP(ip)
						}
					}
				}
			}
		}(dom)
	}

	// 2. Query default receiver hostnames concurrently
	for _, host := range []string{"Virtual-AUX-RX-01", "virtual-aux-rx-01"} {
		wg.Add(1)
		go func(h string) {
			defer wg.Done()
			if ips, err := net.DefaultResolver.LookupHost(ctx, h); err == nil {
				for _, ip := range ips {
					addIP(ip)
				}
			}
		}(host)
	}
	wg.Wait()

	return ProbeTargetsParallel(candidates, ctrlPort, 500*time.Millisecond)
}

func browseMDNSOnly(timeout time.Duration) []DiscoveredReceiver {
	if timeout <= 0 {
		timeout = 1200 * time.Millisecond
	}
	maddr, err := net.ResolveUDPAddr("udp4", fmt.Sprintf("%s:%d", MDNSAddr, MDNSPort))
	if err != nil {
		return nil
	}
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: 0})
	if err != nil {
		return nil
	}
	defer conn.Close()

	query := BuildMDNSQuery()
	ifaces := activeLanInterfaces()
	pc := ipv4.NewPacketConn(conn)
	if len(ifaces) > 0 {
		for _, ifc := range ifaces {
			_ = pc.SetMulticastInterface(&ifc)
			_, _ = conn.WriteToUDP(query, maddr)
		}
	} else {
		_, _ = conn.WriteToUDP(query, maddr)
	}

	found := make(map[string]DiscoveredReceiver)
	_ = conn.SetReadDeadline(time.Now().Add(timeout))
	buf := make([]byte, 2048)
	for {
		n, peer, err := conn.ReadFromUDP(buf)
		if err != nil {
			break
		}
		peerIP := ""
		if peer != nil && peer.IP != nil {
			peerIP = peer.IP.String()
		}
		for _, rec := range ParseMDNSPacket(buf[:n], peerIP) {
			key := fmt.Sprintf("%s:%d", rec.IP, rec.CtrlPort)
			found[key] = rec
		}
	}
	out := make([]DiscoveredReceiver, 0, len(found))
	for _, r := range found {
		out = append(out, r)
	}
	return out
}

// BrowseReceiversL3 combines L2 mDNS, parallel Unicast DNS-SD, and explicit L3 subnet/host probes concurrently.
func BrowseReceiversL3(timeout time.Duration, ctrlPort int, hintSpecs ...string) []DiscoveredReceiver {
	if timeout <= 0 {
		timeout = 1200 * time.Millisecond
	}
	if ctrlPort <= 0 {
		ctrlPort = DefaultCtrlPort
	}
	hints := ExpandSubnetTargets(strings.Join(hintSpecs, ","))

	var mu sync.Mutex
	merged := make(map[string]DiscoveredReceiver)
	addAll := func(list []DiscoveredReceiver) {
		mu.Lock()
		for _, r := range list {
			key := fmt.Sprintf("%s:%d", r.IP, r.CtrlPort)
			if _, exists := merged[key]; !exists {
				merged[key] = r
			}
		}
		mu.Unlock()
	}

	var wg sync.WaitGroup
	wg.Add(2)
	go func() {
		defer wg.Done()
		addAll(browseMDNSOnly(timeout))
	}()
	go func() {
		defer wg.Done()
		addAll(DiscoverUnicastDNS(timeout, ctrlPort))
	}()
	if len(hints) > 0 {
		wg.Add(1)
		go func() {
			defer wg.Done()
			addAll(ProbeTargetsParallel(hints, ctrlPort, 450*time.Millisecond))
		}()
	}
	wg.Wait()

	out := make([]DiscoveredReceiver, 0, len(merged))
	for _, r := range merged {
		out = append(out, r)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Name < out[j].Name })
	return out
}

// BrowseMDNS sends RFC 6762 PTR queries across active physical NICs and falls back/merges Unicast DNS-SD.
func BrowseMDNS(timeout time.Duration) []DiscoveredReceiver {
	return BrowseReceiversL3(timeout, DefaultCtrlPort)
}

// StartMDNSResponder listens on 224.0.0.251:5353 (and announces periodically) when running in Receiver mode.
func StartMDNSResponder(getMeta func() (name string, ctrlPort, rtpPort, channels int, busy bool)) func() {
	stopCh := make(chan struct{})
	var stopOnce sync.Once
	maddr, err := net.ResolveUDPAddr("udp4", fmt.Sprintf("%s:%d", MDNSAddr, MDNSPort))
	if err != nil {
		return func() {}
	}
	conn, err := net.ListenMulticastUDP("udp4", nil, maddr)
	if err != nil {
		// Fallback to ephemeral send-only announcer if port 5353 is already held by Avahi/systemd-resolved
		sendOnly, err2 := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4zero, Port: 0})
		if err2 != nil {
			return func() {}
		}
		go func() {
			defer sendOnly.Close()
			tk := time.NewTicker(2 * time.Second)
			defer tk.Stop()
			for {
				name, cp, rp, ch, busy := getMeta()
				pkt := BuildMDNSAnnouncement(name, firstLocalIPv4(), cp, rp, ch, busy, runtime.GOOS, 120)
				_, _ = sendOnly.WriteToUDP(pkt, maddr)
				select {
				case <-stopCh:
					return
				case <-tk.C:
				}
			}
		}()
		return func() { stopOnce.Do(func() { close(stopCh) }) }
	}

	pc := ipv4.NewPacketConn(conn)
	joinAll := func() {
		for _, ifc := range activeLanInterfaces() {
			ifcCopy := ifc
			_ = pc.JoinGroup(&ifcCopy, &net.UDPAddr{IP: maddr.IP})
		}
	}
	joinAll()

	sendAnnounce := func() {
		name, cp, rp, ch, busy := getMeta()
		pkt := BuildMDNSAnnouncement(name, firstLocalIPv4(), cp, rp, ch, busy, runtime.GOOS, 120)
		_, _ = conn.WriteToUDP(pkt, maddr)
	}

	go func() {
		tk := time.NewTicker(3 * time.Second)
		defer tk.Stop()
		sendAnnounce()
		ticks := 0
		for {
			select {
			case <-stopCh:
				return
			case <-tk.C:
				ticks++
				if ticks%5 == 0 {
					// Re-join LAN interfaces every 15s to survive Ethernet cable / USB-LAN hotplug
					joinAll()
				}
				sendAnnounce()
			}
		}
	}()

	go func() {
		buf := make([]byte, 1500)
		for {
			_ = conn.SetReadDeadline(time.Now().Add(500 * time.Millisecond))
			n, _, err := conn.ReadFromUDP(buf)
			select {
			case <-stopCh:
				_ = conn.Close()
				return
			default:
			}
			if err != nil {
				continue
			}
			if n >= 12 && (binary.BigEndian.Uint16(buf[2:4])&0x8000) == 0 && bytesContainsService(buf[:n]) {
				sendAnnounce()
			}
		}
	}()

	return func() {
		stopOnce.Do(func() { close(stopCh) })
		_ = conn.Close()
	}
}

func bytesContainsService(pkt []byte) bool {
	return strings.Contains(strings.ToLower(string(pkt)), "_virtualaux")
}
