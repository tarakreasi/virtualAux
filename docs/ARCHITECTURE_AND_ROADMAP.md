[<- Kembali ke README](../README.md) · [Konsep](CONCEPT.md) · [Spesifikasi Protokol](OPEN_PROTOCOL_SPEC.md) · **Arsitektur & Hardware**

# Virtual AUX - Arsitektur Repo, Fitur & Referensi Hardware

Dokumen ini memetakan struktur implementasi, daftar fitur terverifikasi, konfigurasi GPIO perangkat keras, serta rangkaian pengujian repositori **Virtual AUX** (`tarakreasi.com`).

---

## 1. Struktur Direktori Repositori

```text
open_tarakreasi/
├── LICENSE                         # MIT License (Open Source)
├── README.md                       # Halaman utama repositori & quickstart
├── .github/workflows/build.yml     # CI Linux, Windows (.exe), dan C++ host unit tests
├── docs/
│   ├── CONCEPT.md                  # Batas ruang lingkup & matriks Mix & Match
│   ├── OPEN_PROTOCOL_SPEC.md       # Spesifikasi mDNS, HTTP/JSON, RTP/Opus/PCM24, & DSCP QoS
│   └── ARCHITECTURE_AND_ROADMAP.md # Arsitektur modul, GPIO hardware, & daftar fitur
├── sender/                         # Firmware Hardware Sender (ESP32 / ESP32-S3 + W5500 + PCM1808) + test C++
├── receiver/                       # Firmware Hardware Receiver (ESP32 / ESP32-S3 + W5500 + PCM5102A) + test C++
├── virtual_aux_app/
│   ├── desktop/                    # Aplikasi Go Desktop Khusus Sender (Win/Linux GUI + --headless CLI)
│   └── android/                    # Aplikasi Android APK (Mode PENGIRIM + PENERIMA, JNI Opus arm64-v8a)
└── tests/                          # Clean-room audit & verifikasi E2E lintas komponen (C++ <-> Go <-> Java)
```

---

## 2. Status Implementasi per Komponen

### A. Receiver (`receiver/` Hardware & `android/` Mode `PENERIMA`)

- [x] **mDNS Service Advertiser (`_virtualaux._udp.local.`):** Mengiklankan 11 atribut TXT (`ver`, `name`, `kind`, `platform`, `codec`, `codecs`, `rate`, `ch`, `ctrl`, `rtp`, `busy`) dengan pembaruan status `busy=1/0` otomatis.
- [x] **HTTP/JSON Control Server (`:47100`):** Endpoint `GET /`, `GET /api/v1/status`, `GET/POST /api/v1/config`, `POST /api/v1/session/start`, `POST /api/v1/session/keepalive`, `POST /api/v1/session/stop`, dan `POST /api/v1/volume`.
- [x] **Decoder & Jitter Engine (`:47102`):** Ring jitter buffer `32` slot (`20-200 ms`, default `60 ms`), `Opus 48 kHz` (`PT=96`, PLC/FEC), serta mode hardware P2P `PCM 16-bit` (`PT=97`) dan `PCM 24-bit` (`PT=98`, pipeline I2S 32-bit MSB-aligned). Memvalidasi IP sumber + `SSRC`, fade-in anti-klik, serta timeout adaptif (`5s` keepalive / `2s` silence; otomatis `10s` / `4s` saat `jitter_ms > 100`).
- [x] **Arsitektur Dual-Core & Output:** `rtpRxTask` di Core 0 dan `audioTask` di Core 1 dengan `PCM5102A` I2S + hardware soft-mute `XSMT` (`esp32s3`); `AudioTrack` di Android mode `PENERIMA`. *(Di `desktop/`, `SoftReceiverEngine` dipertahankan sebagai modul internal uji loopback/E2E.)*
- [x] **Web Console Sony Ipela (`http://<ip>:47100/`):** 2 tab (`KONSOL` & `ATUR`), **LED VU Meter 24-segmen + peak-hold (`-60..0 dBFS`)**, metrik (`PENGIRIM`, `PAKET RX`, `UNDERRUN`), slider volume + tombol step `-`/`+` + `MUTE / MUTE AKTIF`, **`Mode IP` (`Otomatis`/`Manual`)**, **`Admin PIN`**, NVS `Preferences`, Hardware Task WDT `8 detik`, 64-bit `monotonicMs()`, serta tombol `BOOT` `5 detik` factory reset.

### B. Aplikasi Pengirim (`virtual_aux_app/`)

| Platform | Peran | Sumber Audio | Discovery & Transport | Fitur UX & Operasional |
| :--- | :--- | :--- | :--- | :--- |
| **Desktop (`desktop/`)** *(Windows / Linux)* | Khusus **Sender** | `Audio PC` (WASAPI Playback Loopback / PipeWire-PulseAudio monitor & per-app), `Mikrofon`, `Folder Musik` (`.mp3`/`.wav` + *Berikutnya*) | mDNS + Unicast DNS-SD + probe HTTP paralel (`/24../30` via `--scan-cidr` / target) + DSCP EF (`0xB8`) | UI **Sony Ipela**, **LED VU Meter 24-segmen**, `last_target` + 5 `recent_targets`, konfirmasi takeover `409`, System Tray, **`--headless`** CLI |
| **Android (`android/`)** | **`PENGIRIM`** & **`PENERIMA`** | Input audio Android (`AudioRecord` -> JNI Opus `arm64-v8a`) | Antrean `NsdManager` FIFO + IP/host manual + DSCP EF (`0xB8`) + SSRC lock | UI **Sony Ipela**, `STEREO`/`MONO`, `LEVEL dBFS`, tombol step `-`/`+` + `MUTE`, `ForegroundService` + `PARTIAL_WAKE_LOCK` |

### C. Hardware Device Sender (`sender/`)

- [x] **Line-In `PCM1808` (I2S Slave + MCLK `12.288 MHz`):** `input_gain_db` (`-12..+18 dB`), encoder Core 1 *zero-allocation*, dan socket UDP RTP Core 0 dengan **DSCP EF (`0xB8`)**.
- [x] **Network & Discovery 3-Lapis:** Auto-DHCP `7 detik` -> RFC 3927 (`169.254.130..239.x`) + re-probe backoff (`30s -> 300s`) -> fast unicast reprobe IP terakhir -> mDNS `_virtualaux._udp` -> round-robin unicast DNS untuk lintas VLAN, lengkap dengan kunci target `paired_receiver_name`.
- [x] **Web Setup Sony Ipela (`http://<ip>:80/`):** Tab `KONSOL` (**LED VU Meter Input 24-segmen + peak-hold**, `TARGET`, `RECEIVER`, `PAKET TX`, `MULAI`/`STOP`, `Admin PIN`) dan Tab `ATUR` (`Mode IP`, `Kunci Receiver`, `IP Receiver`, `Ambil alih sesi saat sibuk`, `Codec` `opus`/`pcm24`/`pcm16`, `Kanal`, `Bitrate kbps`, `Gain dB`, `Kompleksitas Opus`, `Ultra-Low Latency`, telemetri `UPTIME`/`HEAP`/`STACK`/`RESET`).
- [x] **Tombol Fisik Hardware:** Tekan singkat (`50-1500 ms`) memaksa discovery ulang; tekan tahan `5 detik` mereset NVS ke factory default.

### D. Referensi Hardware Device (`ESP32-S3` & `ESP32-D0WD-V3` + `W5500`)

#### Pinout GPIO per Target PlatformIO

| Fungsi / Sinyal | `[env:esp32s3]` (`ESP32-S3-N16R8`) | `[env:esp32dev]` (`ESP32-D0WD-V3`) | Catatan |
| :--- | :---: | :---: | :--- |
| **W5500 SPI (`MOSI / SCK / MISO / CS`)** | `11 / 12 / 13 / 10` | `23 / 18 / 19 / 33` | SPI Ethernet LAN murni |
| **W5500 Kontrol (`INT / RST`)** | `14 / 21` | `32 / 13` | Reset hardware stabil saat boot |
| **I2S Audio (`BCLK / WS / DOUT\|DIN`)** | `4 / 5 / 6` | `27 / 25 / 26` | `PCM5102A` (`SCK` -> `GND`) atau `PCM1808` |
| **Sender `MCLK` (`PCM1808`)** | `7` | `0` (`CLK_OUT1`) | `12.288 MHz` (`256 * 48 kHz`) |
| **Receiver `XSMT` (`PCM5102A` Mute)** | `8` | `-1` *(pull-up HW)* | Anti-pop hardware pada boot/reset |
| **Status LED / Tombol Reset-Pair** | `1` / `2` | `2` / `0` *(RX)* · `14` *(TX)* | Tahan `5 detik` untuk factory reset |

#### Catu Daya & Dimensi Mekanis Box

- **Catu Daya:** PSU eksternal **`5V DC 2A`** (USB-C atau Barrel Jack).
- **Box Aluminium `120 x 60 x 30 mm`:** Mencukupi untuk **Carrier PCB custom *low-profile*** dengan panel Network/Power (`RJ45 + 5V DC + LED/Reset`) berseberangan dengan panel Audio (`Euroblock 3.81mm L/G/R` dan/atau `Dual RCA`).

> [!IMPORTANT]
> Bila merakit menggunakan modul breakout dengan pin-header bertumpuk, naikkan tinggi box menjadi **`35 mm`** (`120 x 75 x 35 mm`). Konektor **XLR standar** berflange `31 mm` tidak muat di box `30 mm`, dan `PCM1808`/`PCM5102A` bertipe *single-ended* (`unbalanced`).

---

## 3. Suite Verifikasi & Uji Kualitas

| Lapisan Pengujian | Perintah / Target | Cakupan Verifikasi |
| :--- | :--- | :--- |
| **Full Host E2E Suite** | `./tests/run_e2e.sh` | Audit clean-room, C++ unit test `receiver/` & `sender/`, Go `-race`, build Android APK + JVM socket tests, serta E2E lintas komponen (`Opus`, `pcm24 5ms`, `pcm24 2ms`) |
| **CI Pipeline** | [`.github/workflows/build.yml`](../.github/workflows/build.yml) | Ubuntu (`g++`, `go test -race`, binary Linux) + Windows (`MSYS2 UCRT64`, `VirtualAUX.exe`) |
| **Uji Hardware Langsung** | `pio run -e esp32dev -t upload` (`/dev/ttyUSB0`) | Serial boot log `PCM5102A I2S init OK`, `W5500 aktif`, live stream Opus dari host dengan `underruns: 0`, dan Web Console `http://<ip>:47100/` |
