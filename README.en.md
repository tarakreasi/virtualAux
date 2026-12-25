<div align="center">

# Virtual AUX

**Open-source 1-to-1 LAN Network Audio Cable replacing analog `3.5mm` / RCA runs over Ethernet.**

[![Build & Test](https://github.com/tarakreasi/virtualAux/actions/workflows/build.yml/badge.svg)](https://github.com/tarakreasi/virtualAux/actions/workflows/build.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)
[![Hardware: ESP32 / ESP32-S3](https://img.shields.io/badge/Hardware-ESP32%20%7C%20ESP32--S3-red.svg)](docs/ARCHITECTURE_AND_ROADMAP.md)
[![Desktop: Win / Linux](https://img.shields.io/badge/Desktop-Windows%20%7C%20Linux-2ea44f.svg)](virtual_aux_app/desktop/)
[![Android: arm64-v8a](https://img.shields.io/badge/Android-arm64--v8a-3ddc84.svg)](virtual_aux_app/android/)
[![Audio: Opus 48kHz / PCM24](https://img.shields.io/badge/Audio-Opus%2048kHz%20%7C%20PCM24-orange.svg)](docs/OPEN_PROTOCOL_SPEC.md)

[Bahasa Indonesia](README.md) · **English** | [Concept](docs/CONCEPT.md) · [Protocol Spec](docs/OPEN_PROTOCOL_SPEC.md) · [Architecture & Hardware](docs/ARCHITECTURE_AND_ROADMAP.md)

</div>

---

**Virtual AUX** replaces long analog audio cables (`3.5mm` / RCA) between an operator / front-desk PC and an amplifier rack located tens or hundreds of meters away, over your existing **LAN Ethernet** network - with a strict **1 Sender <-> 1 Receiver Direct Unicast** design.

Every layer - embedded firmware, Desktop/Android applications, and the 100% open IETF wire protocol (**mDNS RFC 6762/6763**, **HTTP/JSON**, **RTP RFC 3550**, **Opus RFC 6716**, and **RFC 3927**) - is open source under the **MIT License**.

<div align="center">
  <img src="docs/images/hardware-pair.jpg" alt="Virtual AUX Hardware Sender and Receiver Box (RJ45 LAN, 5V DC Barrel Jack, Dual RCA)" width="580"/>
  <br/>
  <sub><i>Concept enclosure showcase of the hardware Sender (RCA Line-In) &amp; Receiver (RCA Line-Out) with RJ45 Ethernet and 5V DC barrel power input.</i></sub>
</div>

## Table of Contents

- [Why Virtual AUX?](#why-virtual-aux)
- [Who Is This For?](#who-is-this-for)
- [Comparison](#comparison)
- [Topology & Compatibility](#topology--compatibility)
- [Screenshots](#screenshots)
- [Key Features](#key-features)
- [Hardware Reference](#hardware-reference)
- [Quick Start & Build](#quick-start--build)
- [Tech Stack & Repository Layout](#tech-stack--repository-layout)
- [Disclaimer & Contact](#disclaimer--contact)

---

## Why Virtual AUX?

In many shops, cafes, clinics, and office lobbies, the physical layout creates the same recurring headache:
- The amplifier rack sits inside a closed server room or utility closet (`20-100 meters` away from the cashier / reception desk).
- Pulling new `3.5mm` / RCA analog audio lines through ceilings is costly and prone to AC *ground-loop hum*.
- Consumer Bluetooth receivers drop out beyond `< 10 meters`, fail behind concrete walls, and require frequent re-pairing.
- Enterprise commercial IP-PA systems are overkill when you only need simple one-way background music (BGM).

**Virtual AUX** follows a straightforward philosophy: **honor and reuse existing infrastructure.** Keep your reliable analog amplifier and the building's structured LAN cabling; Virtual AUX simply bridges the two so non-technical staff can plug in, pick the receiver, and press `PUTAR` (Play).

---

## Who Is This For?

- ✅ **Great for:** Shops, cafes, hotel lounges/spas/restaurants, clinics, or offices where the operator desk and amplifier rack are far apart but share LAN/switch cabling.
- ✅ **Great for:** System integrators and field technicians looking for a *zero-config* device (plug-and-play) or a portable single-binary `VirtualAUX.exe` with no extra runtime dependencies on front-desk PCs.
- ✅ **Great for:** Audio enthusiasts connecting two endpoints via a direct point-to-point RJ45 cable with optional `PCM 24-bit` hardware transport.
- ❌ **Not intended for:** Multi-floor buildings needing multi-zone paging matrices, complex bell scheduling, SIP/PBX integration, or life-safety fire/evacuation (EVAC) compliance. Use a dedicated commercial enterprise IP-PA system for those requirements.

---

## Comparison

| Dimension | **Virtual AUX** | Bluetooth Receiver | Long Analog AUX (30m) | Enterprise IP-PA |
| :--- | :--- | :--- | :--- | :--- |
| **Range** | Anywhere across LAN / L3 VLAN | Short (`< 10 m`), blocked by walls | Requires pulling dedicated cable | Building-wide Enterprise LAN |
| **Ground-Loop Hum Immunity** | Digital over Ethernet (`W5500` isolation) | Wireless, prone to dropouts | Susceptible to noise & AC hum | Digital |
| **Scope** | Strictly **1 Sender <-> 1 Receiver** | 1-to-1 short range | 1-to-1 physical cable | Dozens/hundreds of zones + EVAC |
| **Non-Tech Setup** | Zero-config (mDNS / Auto-IP / 1-click Play) | Repeated pairing | Plug directly | Dedicated server & IT admin |
| **Cost & License** | Open Source (MIT), affordable BOM | Cheap | High cabling labor cost | Expensive & proprietary |

---

## Topology & Compatibility

```text
  [ Operator / Front Desk ]              [ LAN Network ]                [ Amplifier Rack ]
  ┌─────────────────────┐                                              ┌──────────────────┐
  │ Desktop (Win/Linux) │──┐                                        ┌─>│ Hardware RX Box  │─> Amp Line-In
  │ Android (SENDER)    │──┼──> Ethernet / Switch / VLAN / P2P RJ45 ┼─>│ Android RECEIVER │─> Line-Out
  │ Hardware TX Box     │──┘     HTTP/JSON :47100 + RTP UDP :47102  │  └──────────────────┘
  └─────────────────────┘        (Opus 48 kHz / Hardware P2P PCM)   │
```

Because the apps and dedicated hardware share the exact same open wire protocol, every sender and receiver pair is cross-compatible:

| Sender Side | Receiver Side | Audio Source | Codec | Notes |
| :--- | :--- | :--- | :--- | :--- |
| **Desktop App** (`Win`/`Linux`/`--headless`) | **Hardware RX** / **Android `PENERIMA`** | `Audio PC` (WASAPI / PipeWire), `Mikrofon`, `Folder Musik` (`.mp3`/`.wav`) | Opus `48 kHz` | Dedicated Sender; supports L3 `/24../30` probing & System Tray |
| **Android App** (`PENGIRIM`) | **Hardware RX** / **Android `PENERIMA`** | Android mic/audio input (JNI Opus) | Opus `48 kHz` | `ForegroundService` + `WakeLock` + serialized FIFO `NsdManager` |
| **Hardware TX Box** (`sender/`) | **Hardware RX Box** (`receiver/`) | Analog Line-In `PCM1808` (`3.5mm`/RCA/Euroblock) | Opus / `pcm24` / `pcm16` | *Zero-software* on desk PC; supports `2.0 ms` direct RJ45 P2P mode |

---

## Screenshots

| Desktop Sender (`Windows / Linux`) | Receiver Web Console (`:47100`) |
| :---: | :---: |
| <img src="docs/images/desktop-sender.png" alt="Virtual AUX Desktop App streaming PC audio to Virtual-AUX-RX-01" width="380"/> | <img src="docs/images/receiver-console.png" alt="Sony Ipela styled Virtual AUX Receiver Web Console showing PLAYING status" width="420"/> |
| `ON AIR` badge, `Audio PC / Mikrofon / Folder Musik` source picker, and 24-segment LED VU meter. | `KONSOL / ATUR` tabs, `PENGIRIM / PAKET RX / UNDERRUN` telemetry, `-`/`+` volume step buttons, `MUTE`, and `ADMIN PIN`. |

---

## Key Features

- **Zero-Config Across Topologies:** Waits up to **`7 seconds`** for a router DHCP lease (`AUTOIP_DHCP_WAIT_MS`) before falling back to collision-free **RFC 3927 Link-Local** addressing (`Sender 169.254.130..239.x`, `Receiver 169.254.10..119.x`) for direct point-to-point RJ45 cables, with exponential-backoff DHCP reprobing (`30-300 s`) and **`Manual IP Mode`** for static VLANs.
- **L2 & Multi-Hop L3 Discovery:** Advertises `_virtualaux._udp.local.` (11 TXT attributes), supports Unicast DNS-SD, parallel HTTP probing across hostnames/IPs/CIDRs (`/24../30`), and remembers recent targets.
- **Sony Ipela Web Console (`:47100` RX / `:80` TX):** Dark rack-inspired 2-tab web interface (**`KONSOL`** & **`ATUR`**) with a **24-segment peak-hold LED VU meter (`-60..0 dBFS`)**, step volume `-`/`+` controls, mute toggle, target locking (`Kunci Receiver`), and hardware health telemetry.
- **Single-Binary Desktop Experience:** On Windows, `VirtualAUX.exe` runs as a self-contained GUI binary with zero console window or external DLLs (`-H=windowsgui` + static libopus), auto-saves preferences, and minimizes to the System Tray while `ON AIR`.
- **Audio Protection & Anti-Tamper Hardening:** Tags outbound RTP UDP audio packets with **DSCP EF (`0xB8`)** QoS, locks sessions by source IP + `SSRC`, supports an optional **`Admin PIN`**, triggers a `<= 2 s` (`4 s` when `jitter_ms > 100`) fade-out silence watchdog, provides hardware `XSMT` soft-mute (`esp32s3`), an `8 s` hardware task watchdog, and a `5 s` physical factory-reset button.

---

## Hardware Reference

Firmware targets two ESP32 boards in `platformio.ini`: **`[env:esp32s3]`** (`ESP32-S3-N16R8`) and **`[env:esp32dev]`** (`ESP32-D0WD-V3`).

### Bill of Materials (Summary)

| Component | Specification | Role |
| :--- | :--- | :--- |
| **MCU** | `ESP32-S3-N16R8` *(or `ESP32-D0WD-V3`)* | Dual-core host (Core 0 Ethernet/HTTP, Core 1 I2S/Opus audio) |
| **Ethernet PHY/MAC** | `W5500` SPI Ethernet | Pure wired RJ45 LAN connectivity (no Wi-Fi dependency) |
| **Line-In ADC (`sender/`)** | `PCM1808` 24-bit I2S Slave + MCLK | Digitizes analog line-level audio from laptops or mixers |
| **Line-Out DAC (`receiver/`)** | `PCM5102A` 32-bit I2S (`SCK` to `GND`) | Clean line-level analog output feeding existing amplifiers |
| **Power & Enclosure** | External `5V DC 2A` PSU + `120 x 60 x 30 mm` Aluminum Box | Separates Network/Power panel from Audio RCA / Euroblock panel |

> [!NOTE]
> The `120 x 60 x 30 mm` enclosure fits a *low-profile* custom carrier PCB. If assembling stacked pin-header breakout modules, use at least `35 mm` height (e.g. `120 x 75 x 35 mm`). Complete GPIO pinouts are documented in [`docs/ARCHITECTURE_AND_ROADMAP.md`](docs/ARCHITECTURE_AND_ROADMAP.md#d-referensi-hardware-device-esp32-s3--esp32-d0wd-v3--w5500).

---

## Quick Start & Build

### 1. Desktop App (Windows `.exe` & Linux)

**Windows:** Double-click `VirtualAUX.exe` (no terminal window), pick your LAN receiver, choose the source (`Audio PC` / `Mikrofon` / `Folder Musik`), and click **`PUTAR`**.

**Build from Source:**
```bash
# Build native Linux GUI & headless CLI
cd virtual_aux_app/desktop
go build -tags nolibopusfile -trimpath -ldflags="-s -w" -o VirtualAUX .

# Run 24/7 headless BGM sender (optional L3 CIDR scan)
./VirtualAUX --headless --name "Lobby-BGM" --scan-cidr "192.168.110.0/24" --dir ~/Music

# Cross-compile standalone Windows 64-bit .exe (zero external DLLs, from Linux MinGW-w64)
./virtual_aux_app/desktop/build_windows.sh

# Native Windows build (PowerShell + MSYS2 UCRT64)
.\virtual_aux_app\desktop\build_windows.ps1
```

### 2. Android App (`arm64-v8a` APK)

Install `virtual-aux.apk`, switch between **`PENGIRIM`** (Sender) or **`PENERIMA`** (Receiver), tap **`SCAN`**, and press **`PUTAR`**.

```bash
./virtual_aux_app/android/build.sh
# APK output: virtual_aux_app/android/build/virtual-aux.apk
```

### 3. ESP32 Hardware Firmware (`receiver/` & `sender/`)

```bash
# Flash Receiver (use -e esp32s3 for ESP32-S3-N16R8 hardware)
cd receiver && pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0

# Flash Sender
cd sender && pio run -e esp32dev -t upload --upload-port /dev/ttyUSB0
```

Once connected to Ethernet, open the Receiver Web Console at `http://<receiver-ip>:47100/` or the Sender Web Setup at `http://<sender-ip>/`.

### 4. Host Verification & Cross-Component E2E Suite

```bash
./tests/run_e2e.sh
```

---

## Tech Stack & Repository Layout

- **Embedded Firmware:** C++17 (Arduino-ESP32 / ESP-IDF 4.4 & 5.x), PlatformIO, fixed-point **Opus 1.3.1**, SPI **W5500**.
- **Desktop App:** **Go 1.21+** (`Fyne` GUI, `malgo` WASAPI/PipeWire audio, `pion/rtp`, `hraban/opus`).
- **Android App:** Java + C++ JNI (`Opus 1.3.1` `arm64-v8a`, `NsdManager`, `AudioRecord` / `AudioTrack`).

| Path | Description |
| :--- | :--- |
| [`docs/`](docs/) | Product scope ([`CONCEPT.md`](docs/CONCEPT.md)), wire protocol ([`OPEN_PROTOCOL_SPEC.md`](docs/OPEN_PROTOCOL_SPEC.md)), & hardware pinouts ([`ARCHITECTURE_AND_ROADMAP.md`](docs/ARCHITECTURE_AND_ROADMAP.md)) |
| [`sender/`](sender/) | Hardware LAN Sender firmware (`W5500 + PCM1808`, Web Setup `:80`) + C++ host unit tests |
| [`receiver/`](receiver/) | Hardware LAN Receiver firmware (`W5500 + PCM5102A`, Web Console `:47100`) + C++ host unit tests |
| [`virtual_aux_app/desktop/`](virtual_aux_app/desktop/) | Go Desktop Sender app (Windows/Linux GUI + `--headless` CLI + Go unit tests) |
| [`virtual_aux_app/android/`](virtual_aux_app/android/) | Android APK (`PENGIRIM` / `PENERIMA`, JNI Opus `arm64-v8a`, `NsdManager`) |
| [`tests/`](tests/) | Clean-room static audit and live cross-component E2E harness (`C++ <-> Go <-> Java`) |
| [`.github/workflows/build.yml`](.github/workflows/build.yml) | CI workflow for C++/Go tests and Linux + Windows `.exe` builds |

---

## Disclaimer & Contact

This open-source project is distributed under the **[MIT License](LICENSE)** *"AS IS"* without warranty of any kind. Users are solely responsible for hardware assembly, power supplies, and deployment safety in their audio installations.

- **GitHub:** [tarakreasi/virtualAux](https://github.com/tarakreasi/virtualAux)
- **Website:** [tarakreasi.com](https://tarakreasi.com)
- **LinkedIn:** [Tri Wantoro](https://www.linkedin.com/in/twantoro)
- **Email:** ajarsinau@gmail.com

---
Tri Wantoro | taraKreasi.com - *"Stay humble, keep learning."*
