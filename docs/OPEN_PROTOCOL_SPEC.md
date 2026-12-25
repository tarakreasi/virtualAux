[<- Kembali ke README](../README.md) · [Konsep](CONCEPT.md) · **Spesifikasi Protokol** · [Arsitektur & Hardware](ARCHITECTURE_AND_ROADMAP.md)

# Virtual AUX - Open Wire & Control Protocol Specification (v1)

Dokumen ini mendefinisikan protokol komunikasi terbuka **Virtual AUX v1** berbasis 100% standar IETF tanpa header, opcode, atau port proprietary.

---

## 0. Network Addressing: Auto-DHCP, Manual Static & RFC 3927 Link-Local (`169.254.x.y`)

| Mode (`eth_dhcp` / `eth_autoip`) | Perilaku Pengalamatan Ethernet (`W5500`) | Kapan Digunakan |
| :--- | :--- | :--- |
| **`Otomatis` (`eth_dhcp: true`)** | Menunggu DHCP lease hingga **`7 detik`** (`AUTOIP_DHCP_WAIT_MS = 7000`) sebelum fallback ke Link-Local | Switch/router LAN kantor (toleran STP switch lambat) |
| **Fallback Link-Local (`eth_autoip: true`)** | Menurunkan IP `169.254.A.B` (`255.255.0.0`) dari MAC efuse + re-probe DHCP backoff `30s -> 60s -> 120s -> 240s -> 300s` | Kabel RJ45 langsung **Point-to-Point** tanpa router/switch |
| **`Manual` (`eth_dhcp: false`)** | Menggunakan IP statis eksplisit (`eth_ip`, `eth_gw`, `eth_mask`) tanpa DHCP/Auto-IP | Segmen VLAN khusus / router L3 dengan IP tetap |

Untuk mencegah tabrakan IP saat kabel RJ45 dicolok langsung, alamat Link-Local (`deriveLinkLocalIpv4`) dipisah berdasarkan peran perangkat:
- **Receiver (`ROLE_TAG_RECEIVER`):** `169.254.10..119.x`
- **Sender (`ROLE_TAG_SENDER`):** `169.254.130..239.x`

---

## 1. Discovery Layer: mDNS / DNS-SD & L3 Multi-Hop Discovery

Setiap node **Receiver** mengiklankan layanan mDNS berikut pada jaringan lokal:

- **Service Type:** `_virtualaux._udp.local.`
- **Instance Name:** Nama ramah perangkat (default `Virtual-AUX-RX-01`)
- **Default Ports:** Control HTTP/JSON **`47100`** (TCP) · Audio RTP **`47102`** (UDP Unicast) · Hardware Sender Setup **`80`** (TCP)

### TXT Record Metadata (11 Atribut)

| Key | Contoh Nilai | Keterangan |
| :--- | :--- | :--- |
| `ver` | `1` | Versi protokol |
| `name` | `Virtual-AUX-RX-01` | Nama unit Receiver |
| `kind` | `receiver` | Peran node |
| `platform` | `esp32` \| `esp32s3` \| `android` | Target platform |
| `codec` | `opus` | Codec default |
| `codecs` | `opus,pcm24,pcm16` | Daftar codec yang didukung *(Android: `opus`)* |
| `rate` | `48000` | Sample rate wajib (`48 kHz`) |
| `ch` | `1` \| `2` | Konfigurasi kanal |
| `ctrl` | `47100` | Port Control HTTP/JSON |
| `rtp` | `47102` | Port UDP RTP |
| `busy` | `0` \| `1` | Status sesi live (`PLAYING` = `1`) |

### Strategi Discovery Lintas Subnet / L3

> [!TIP]
> Saat mDNS multicast (`224.0.0.251`) diblokir antar-VLAN oleh router, komponen Sender otomatis mengaktifkan jalur L3 berikut:

- **Hardware Sender (`sender/`):** (1) Fast unicast HTTP probe ke `last_discovered_ip` -> (2) mDNS `_virtualaux._udp` dengan filter `paired_receiver_name` & kapabilitas PCM -> (3) Round-robin Unicast DNS lookup pada mode router (`paired_receiver_name`, `Virtual-AUX-RX-01`, `virtual-aux-rx-01`).
- **Desktop Sender (`virtual_aux_app/desktop/`):** Menggabungkan L2 mDNS browse, Unicast DNS-SD, dan `ProbeTargetsParallel()` via `GET /api/v1/status` untuk IP/host, `last_target`, `recent_targets` (maks 5), serta ekspansi CIDR `/24../30` (`ExpandSubnetTargets`, maks 254 host/blok).
- **Android App (`virtual_aux_app/android/`):** `NsdManager` dengan antrean resolusi FIFO terserialisasi (mencegah `FAILURE_ALREADY_ACTIVE` pada multi-receiver) + input IP/host manual.

---

## 2. Control & Telemetry Layer: HTTP/JSON

### Ringkasan Endpoint Receiver (Port `47100`)

| Method | Path | Proteksi `admin_pin` / Token | Fungsi |
| :--- | :--- | :--- | :--- |
| `GET` | `/` | Publik | Halaman Web Console Sony Ipela (2 tab: `KONSOL` & `ATUR`) |
| `GET` | `/api/v1/status` | Publik | Status sesi, VU `level_db`, jitter, paket RX, heap/stack/uptime |
| `GET` | `/api/v1/config` | Publik (`pin_protected` flag) | Membaca konfigurasi NVS Receiver saat ini |
| `POST` | `/api/v1/config` | Wajib `admin_pin` jika terproteksi | Simpan patch config (support `new_admin_pin`) ke NVS |
| `POST` | `/api/v1/session/start` | `admin_pin` bila `force_takeover: true` | Memulai sesi 1-to-1; mengembalikan `409 Conflict` jika sibuk |
| `POST` | `/api/v1/session/keepalive` | Wajib `session_token` aktif | Memperpanjang lease sesi (`keepalive_sec: 3`, dikirim tiap `2s`) |
| `POST` | `/api/v1/session/stop` | `session_token` atau `admin_pin` | Mengakhiri sesi dan fade-out playback ke `IDLE` |
| `POST` | `/api/v1/volume` | `session_token` *(saat `PLAYING`)* / `admin_pin` | Mengatur `volume` (`0..100`) dan `muted` (`true`/`false`) |

### A. `GET /api/v1/status`

```json
{
  "version": 1,
  "name": "Virtual-AUX-RX-01",
  "state": "IDLE",
  "active_sender_ip": "",
  "sender_name": "",
  "volume": 80,
  "muted": false,
  "level_db": -90.0,
  "codec": "opus",
  "ultra_low_latency": false,
  "sample_rate": 48000,
  "channels": 2,
  "jitter_ms": 0.0,
  "underruns": 0,
  "rx_packets": 0,
  "uptime_sec": 120,
  "free_heap": 137332,
  "min_free_heap": 134200,
  "stack_hwm": 16232,
  "reset_reason": "poweron"
}
```

Nilai `state`: `"IDLE"` atau `"PLAYING"`. Saat `level_db <= -65`, Web UI menampilkan `-inf dB`.

### B. `POST /api/v1/session/start`

- **Request:**
  ```json
  {
    "sender_name": "VirtualAUX-PC",
    "codec": "opus",
    "sample_rate": 48000,
    "channels": 2,
    "bitrate_kbps": 96,
    "ultra_low_latency": false,
    "ssrc": 2402918211,
    "force_takeover": false,
    "admin_pin": ""
  }
  ```
- **Response `200 OK`:**
  ```json
  {
    "ok": true,
    "session_token": "8f3c12a901b2c3d4",
    "rtp_port": 47102,
    "keepalive_sec": 3
  }
  ```
- **Kode Error:** `400 Bad Request` (`sample_rate != 48000` atau codec PCM dikirim ke App yang Opus-only), `409 Conflict` (sedang dipakai Sender lain & `force_takeover: false`), `403 Forbidden` (takeover ke Receiver ber-PIN tanpa `admin_pin` valid).
- Jika `codec == "opus"`, flag `ultra_low_latency` otomatis dinonaktifkan (`false`).

### C. Watchdog & Keepalive Adaptif

| Parameter | Nilai Default (`jitter_ms <= 100`) | Mode L3/WAN (`jitter_ms > 100`) | Efek Saat Terlewati |
| :--- | :--- | :--- | :--- |
| Interval kirim keepalive client | `2.000 ms` | `2.000 ms` | Toleransi maksimal 2x gagal beruntun di sisi Sender |
| Keepalive session timeout | `5.000 ms` | `10.000 ms` | Sesi diputus & lock dilepas ke `IDLE` |
| Silence RTP watchdog | `2.000 ms` | `4.000 ms` | Audio di-*fade-out* hening agar amplifier bebas dengung |

### D. Hardware Sender Local Setup API (Port `80`)

Unit `sender/` menyediakan REST API & Web UI pada TCP port **`80`**:

| Method | Path | Fungsi |
| :--- | :--- | :--- |
| `GET` | `/` | Portal Web Setup Sony Ipela (`KONSOL` & `ATUR` + LED VU Input 24-segmen) |
| `GET` | `/api/status` | `streaming`, `target_ip`, `target_name`, `input_level_db`, `tx_packets`, `last_error`, `uptime_sec`, `free_heap`, `min_free_heap`, `stack_hwm`, `reset_reason` |
| `GET` / `POST` | `/api/config` | Baca / simpan NVS (`device_name`, `target_host`, `paired_receiver_name`, `codec`, `ultra_low_latency`, `channel_mode`, `bitrate_kbps` `32..160`, `opus_complexity` `0..1`, `input_gain_db` `-12..+18`, `eth_*`, `admin_pin`/`new_admin_pin`) |
| `POST` | `/api/start` · `/api/stop` | Kontrol stream manual dari konsol web (menggunakan `admin_pin` bila aktif) |

---

## 3. Audio Transport Layer: RTP (RFC 3550), Codec & QoS

- **Transport & QoS:** UDP Unicast ke `rtp_port` (`47102`). Semua Sender menandai paket keluar dengan **DSCP EF (46 / IP TOS `0xB8`)** untuk prioritas trafik suara di router L3.
- **Header RTP (12 Byte RFC 3550):** `V=2, P=0, X=0, CC=0` (`0x80`), `SequenceNumber` 16-bit, `Timestamp` 32-bit, `SSRC` 32-bit non-nol unik per sesi.

| Codec | RTP `PT` | Sampel / Paket | Durasi Frame | Ketersediaan |
| :--- | :---: | :---: | :---: | :--- |
| **`opus`** *(default)* | `96` | `960` / ch | `20 ms` | Semua (`sender/`, `receiver/`, `desktop/`, `android/`) |
| **`pcm16`** (L16 Big-Endian) | `97` | `240` / ch | `5.0 ms` | Khusus Hardware P2P (`sender/` <-> `receiver/`) |
| **`pcm24`** (L24 Packed Big-Endian) | `98` | `240` / ch | `5.0 ms` | Khusus Hardware P2P (`sender/` <-> `receiver/`) |
| **`pcm16` / `pcm24` + `ultra_low_latency: true`** | `97` / `98` | `96` / ch | `2.0 ms` | Khusus kabel RJ45 langsung tanpa switch (delay `~6-10 ms`, DMA `3 x 96`, prebuffer `1` slot) |

---

## 4. Perlindungan Kualitas Audio & Anti-Sabotase Receiver

1. **Validasi IP Sumber & `SSRC`:** `JitterOpusRx::pushRtpPacket()` menolak paket UDP dari pengirim yang tidak sesuai sesi aktif.
2. **Adaptive Jitter Buffer (`32` Slot, `20-200 ms`):** Menjaga kestabilan pemutaran di switch LAN maupun jalur L3.
3. **Opus PLC + Fade-In Halus:** Memperhalus paket hilang sesaat serta mencegah suara *pop* saat stream mulai.
4. **Hardware Soft-Mute (`XSMT`) & Watchdog:** Mengamankan output amplifier rak saat boot, reset, atau kabel terputus.
