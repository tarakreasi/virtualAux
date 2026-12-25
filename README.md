<div align="center">

# Virtual AUX

**Open-source 1-to-1 LAN Network Audio Cable replacing analog `3.5mm` / RCA runs over Ethernet.**

[![Build & Test](https://github.com/tarakreasi/virtualAux/actions/workflows/build.yml/badge.svg)](https://github.com/tarakreasi/virtualAux/actions/workflows/build.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Hardware: ESP32 / ESP32-S3](https://img.shields.io/badge/Hardware-ESP32%20%7C%20ESP32--S3-red.svg)](docs/ARCHITECTURE_AND_ROADMAP.md)
[![Desktop: Win / Linux](https://img.shields.io/badge/Desktop-Windows%20%7C%20Linux-2ea44f.svg)](virtual_aux_app/desktop/)
[![Android: arm64-v8a](https://img.shields.io/badge/Android-arm64--v8a-3ddc84.svg)](virtual_aux_app/android/)
[![Audio: Opus 48kHz / PCM24](https://img.shields.io/badge/Audio-Opus%2048kHz%20%7C%20PCM24-orange.svg)](docs/OPEN_PROTOCOL_SPEC.md)

[Konsep](docs/CONCEPT.md) · [Spesifikasi Protokol](docs/OPEN_PROTOCOL_SPEC.md) · [Arsitektur & Hardware](docs/ARCHITECTURE_AND_ROADMAP.md)

</div>

---

**Virtual AUX** memindahkan sinyal audio latar (*BGM*) atau pengumuman dari meja resepsionis / Customer Service ke rak amplifier yang berjarak puluhan hingga ratusan meter melalui jaringan **LAN Ethernet** yang sudah ada, dengan fokus tunggal **1 Sender <-> 1 Receiver Direct Unicast**.

Semua komponen - mulai dari firmware mikrokontroler, aplikasi Desktop/Android, hingga spesifikasi protokol IETF (**mDNS RFC 6762/6763**, **HTTP/JSON**, **RTP RFC 3550**, **Opus RFC 6716**, dan **RFC 3927**) - terbuka penuh di bawah lisensi **MIT**.

## Daftar Isi

- [Topologi & Kombinasi](#topologi--kombinasi)
- [Fitur Utama](#fitur-utama)
- [Referensi Hardware](#referensi-hardware)
- [Quick Start](#quick-start)
- [Struktur Repositori](#struktur-repositori)
- [Lisensi](#lisensi)

---

## Topologi & Kombinasi

```text
  [ Meja Operator / CS ]                [ Jaringan LAN ]                [ Rak Amplifier ]
  ┌─────────────────────┐                                              ┌──────────────────┐
  │ Desktop (Win/Linux) │──┐                                        ┌─>│ Hardware RX Box  │─> Line-In Amp
  │ Android (PENGIRIM)  │──┼──> Ethernet / Switch / VLAN / P2P RJ45 ┼─>│ Android PENERIMA │─> Line-Out
  │ Hardware TX Box     │──┘     HTTP/JSON :47100 + RTP UDP :47102  │  └──────────────────┘
  └─────────────────────┘        (Opus 48 kHz / Hardware P2P PCM)   │
```

Karena aplikasi dan perangkat keras memakai *wire protocol* yang sama persis, seluruh jalur berikut langsung kompatibel:

| Sisi Pengirim (Sender) | Sisi Penerima (Receiver) | Sumber Audio | Codec | Keterangan |
| :--- | :--- | :--- | :--- | :--- |
| **Desktop App** (`Win`/`Linux`/`--headless`) | **Hardware RX** / **Android `PENERIMA`** | `Audio PC` (WASAPI / PipeWire), `Mikrofon`, `Folder Musik` (`.mp3`/`.wav`) | Opus `48 kHz` | Khusus Sender; mendukung L3 scan `/24../30` & System Tray |
| **Android App** (`PENGIRIM`) | **Hardware RX** / **Android `PENERIMA`** | Input audio Android (JNI Opus) | Opus `48 kHz` | `ForegroundService` + `WakeLock` + FIFO `NsdManager` |
| **Hardware TX Box** (`sender/`) | **Hardware RX Box** (`receiver/`) | Analog Line-In `PCM1808` (`3.5mm`/RCA/Euroblock) | Opus / `pcm24` / `pcm16` | *Zero-software* di PC CS; mendukung kabel RJ45 langsung `2.0 ms` |

---

## Fitur Utama

- **Plug & Play Lintas Topologi:** Menunggu DHCP router hingga **`7 detik`** (`AUTOIP_DHCP_WAIT_MS`) lalu fallback otomatis ke **Link-Local RFC 3927** anti-bentrok (`Sender 169.254.130..239.x`, `Receiver 169.254.10..119.x`) untuk kabel RJ45 langsung, disertai re-probe DHCP ber-backoff (`30-300 detik`) dan opsi **`Mode IP: Manual`** untuk VLAN statis.
- **Discovery L2 & L3 Multi-Hop:** Iklan mDNS `_virtualaux._udp.local.` (11 atribut TXT), Unicast DNS-SD, serta parallel HTTP probe ke IP/host/CIDR (`/24../30`) dan riwayat target terbaru.
- **Web Console Sony Ipela (`:47100` RX / `:80` TX):** Antarmuka rack studio gelap 2-tab (**`KONSOL`** & **`ATUR`**) dengan **LED VU Meter 24-segmen + peak-hold (`-60..0 dBFS`)**, kontrol volume step `-`/`+` & mute, `Kunci Receiver`, dan telemetri kesehatan hardware.
- **Kualitas Audio & Proteksi Anti-Sabotase:** Penandaan QoS **DSCP EF (`0xB8`)** pada paket RTP UDP, penguncian IP sumber + `SSRC`, opsi **`Admin PIN`**, *silence watchdog* fade-out `<= 2 detik` (`4 detik` saat `jitter_ms > 100`), DAC hardware soft-mute `XSMT` (`esp32s3`), Watchdog Timer `8 detik`, serta tombol fisik factory reset `5 detik`.

---

## Referensi Hardware

Firmware mendukung dua target papan ESP32 di `platformio.ini`: **`[env:esp32s3]`** (`ESP32-S3-N16R8`) dan **`[env:esp32dev]`** (`ESP32-D0WD-V3`).

### Bill of Materials (Ringkas)

| Komponen | Spesifikasi | Peran |
| :--- | :--- | :--- |
| **MCU** | `ESP32-S3-N16R8` *(atau `ESP32-D0WD-V3`)* | Host dual-core (Core 0 Ethernet/HTTP, Core 1 Audio I2S/Opus) |
| **Ethernet PHY/MAC** | `W5500` SPI Ethernet | Konektivitas kabel LAN RJ45 murni (tanpa ketergantungan Wi-Fi) |
| **ADC Line-In (`sender/`)** | `PCM1808` 24-bit I2S Slave + MCLK | Menangkap sinyal audio analog dari laptop / mixer |
| **DAC Line-Out (`receiver/`)** | `PCM5102A` 32-bit I2S (`SCK` ke `GND`) | Output analog Line-Out bebas noise ke amplifier |
| **Catu Daya & Casing** | PSU `5V DC 2A` + Box Aluminium `120 x 60 x 30 mm` | Panel Network/PSU terpisah dari panel Audio Euroblock / RCA |

> [!NOTE]
> Box `120 x 60 x 30 mm` dirancang untuk carrier PCB *low-profile*. Jika merakit dengan modul pin-header bertumpuk, gunakan box tinggi minimal `35 mm` (mis. `120 x 75 x 35 mm`). Spesifikasi pinout GPIO lengkap tersedia di [Arsitektur & Hardware](docs/ARCHITECTURE_AND_ROADMAP.md#d-referensi-hardware-device-esp32-s3--esp32-d0wd-v3--w5500).

---

## Quick Start

### 1. Aplikasi Desktop (Windows `.exe` & Linux)

```bash
# Build native Linux GUI & headless CLI
cd virtual_aux_app/desktop
go build -tags nolibopusfile -trimpath -ldflags="-s -w" -o VirtualAUX .

# Contoh menjalankan mode headless BGM 24/7 (scan L3 subnet opsional)
./VirtualAUX --headless --name "Lobby-BGM" --scan-cidr "192.168.110.0/24" --dir ~/Music

# Cross-compile standalone Windows 64-bit (.exe tanpa DLL eksternal, dari Linux MinGW-w64)
./virtual_aux_app/desktop/build_windows.sh

# Build native langsung di Windows (PowerShell + MSYS2 UCRT64)
.\virtual_aux_app\desktop\build_windows.ps1
```

### 2. Aplikasi Android (`arm64-v8a` APK)

```bash
./virtual_aux_app/android/build.sh
# Output APK: virtual_aux_app/android/build/virtual-aux.apk
```

### 3. Firmware Hardware ESP32 (`receiver/` & `sender/`)

```bash
# Flash Receiver (ganti esp32dev menjadi esp32s3 jika memakai board ESP32-S3-N16R8)
cd receiver && pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0

# Flash Sender
cd sender && pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0
```

Setelah menyala, buka Web Console Receiver di `http://<ip-receiver>:47100/` atau Web Setup Sender di `http://<ip-sender>/`.

### 4. Suite Pengujian & E2E (Host)

```bash
./tests/run_e2e.sh
```

---

## Struktur Repositori

| Direktori / File | Fungsi |
| :--- | :--- |
| [`docs/`](docs/) | Konsep produk, spesifikasi protokol v1, arsitektur & pinout hardware, serta konsep landing page |
| [`sender/`](sender/) | Firmware Hardware LAN Sender (`W5500 + PCM1808`, Web Setup `:80`) + unit test host C++ |
| [`receiver/`](receiver/) | Firmware Hardware LAN Receiver (`W5500 + PCM5102A`, Web Console `:47100`) + unit test host C++ |
| [`virtual_aux_app/desktop/`](virtual_aux_app/desktop/) | Aplikasi Go Desktop Sender (Windows/Linux GUI + `--headless` CLI + test Go) |
| [`virtual_aux_app/android/`](virtual_aux_app/android/) | Aplikasi Android APK (`PENGIRIM` / `PENERIMA`, JNI Opus `arm64-v8a`, `NsdManager`) |
| [`tests/`](tests/) | Audit statis *clean-room* dan uji integrasi langsung lintas komponen (`C++ <-> Go <-> Java`) |
| [`.github/workflows/build.yml`](.github/workflows/build.yml) | Pipeline CI untuk uji unit C++/Go serta build binary Linux & Windows `.exe` |

---

## Lisensi

Didistribusikan di bawah **MIT License**. Lihat berkas [LICENSE](LICENSE) untuk detail lengkap.

---
Tri Wantoro | [taraKreasi.com](https://tarakreasi.com)
