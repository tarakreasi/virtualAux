[<- Kembali ke README](../README.md) · **Konsep** · [Spesifikasi Protokol](OPEN_PROTOCOL_SPEC.md) · [Arsitektur & Hardware](ARCHITECTURE_AND_ROADMAP.md)

# Virtual AUX - Konsep & Batas Produk

> **Publikasi:** `tarakreasi.com` · **Posisi:** *Point-to-Point Network AUX Extender over LAN Ethernet* · **Lisensi:** MIT

---

## 1. Masalah Nyata yang Diselesaikan

Di banyak toko, lobi kantor, klinik, kafe, maupun gedung kecil:

1. **Rak amplifier / audio sentral berada di ruang server tertutup** (berjarak `20-100 meter` dari meja resepsionis / Customer Service).
2. **Staf CS atau operator** yang memutar musik latar (*BGM*) dan pengumuman terpaksa memilih solusi rapuh:
   - Menarik kabel analog `3.5mm` / RCA / XLR panjang menembus dinding (mahal, rawan *ground-loop hum*, noise, dan putus), atau
   - Memakai *Bluetooth receiver* yang jangkauannya pendek (`< 10 m`), terhalang sekat tembok, dan sering *re-pairing*.

**Virtual AUX** menyelesaikan satu kasus spesifik tersebut: **menggantikan kabel AUX fisik antar ruangan melalui jaringan LAN Ethernet yang sudah terpasang di gedung.**

---

## 2. Batas Ruang Lingkup

### Yang Dikerjakan Virtual AUX

- **1 Pengirim (*Sender*) <-> 1 Penerima (*Receiver*)** secara **Direct Unicast**.
- **2 Model Pengirim & Penerima yang Saling Kompatibel:**
  1. **Model A - Aplikasi (`virtual_aux_app/`):**
     - **Desktop App (`desktop/`, Windows & Linux):** Aplikasi khusus **Pengirim (Sender)** yang menangkap audio sistem (`Audio PC` loopback / per-app), input `Mikrofon`, atau `Folder Musik` lokal (`.mp3`/`.wav`), serta mendukung mode CLI **`--headless`** untuk komputer BGM 24/7.
     - **Android App (`android/`, `arm64-v8a`):** Berperan ganda sebagai **`PENGIRIM`** (input audio/mikrofon HP) maupun **`PENERIMA`** (`AudioTrack` ke port audio HP/tablet).
  2. **Model B - Hardware Device (`sender/` & `receiver/`, *Zero-Software* di Meja CS):**
     - **Device Sender (`sender/`):** Kotak hardware berbasis `ESP32 / ESP32-S3 + W5500 Ethernet + PCM1808` yang menerima input Line-In `3.5mm`/RCA/Euroblock di meja CS tanpa instalasi software di PC kasir.
     - **Device Receiver (`receiver/`):** Kotak hardware berbasis `ESP32 / ESP32-S3 + W5500 Ethernet + PCM5102A` di rak server yang langsung terhubung ke port **`LINE-IN / AUX`** amplifier eksisting.
- **Full Open Source:** Kode aplikasi, firmware embedded, spesifikasi protokol, hingga rancangan pinout dibuka untuk publik.
- **Zero-Config & L3 Ready:** Auto-discover via mDNS (`_virtualaux._udp.local.`), Auto-IP Link-Local (`169.254.x.y`) untuk kabel RJ45 langsung tanpa router, serta opsi IP Statis & discovery lintas VLAN (`/24../30` + QoS DSCP EF).

### Matriks Kombinasi (*Mix & Match*)

| Pengirim (Sender) | Penerima (Receiver) | Media / Codec | Kasus Penggunaan Umum |
| :--- | :--- | :--- | :--- |
| **Desktop Sender** (GUI / `--headless`) | **Hardware Receiver** (`receiver/`) | LAN/VLAN · Opus `48 kHz` | Musik latar & audio browser/Spotify dari PC kasir ke rak amplifier |
| **Android `PENGIRIM`** | **Hardware Receiver** (`receiver/`) | Wi-Fi/LAN Bridge · Opus `48 kHz` | Siaran/BGM praktis dari ponsel operator ke rak amplifier |
| **Hardware Sender** (`sender/`) | **Hardware Receiver** (`receiver/`) | LAN / RJ45 P2P · Opus / `pcm24` / `pcm16` | *Zero-software* di meja resepsionis atau link audiophile latensi rendah |
| **Desktop / Android / Hardware Sender** | **Android `PENERIMA`** | LAN · Opus `48 kHz` | Memanfaatkan ponsel/tablet Android lama di dekat amplifier aktif |

### Yang Sengaja TIDAK Dikerjakan

> [!IMPORTANT]
> Batas berikut dijaga ketat agar produk tetap ringkas bagi pengguna non-teknis dan terpisah tegas dari sistem Public Address / EVAC enterprise:

- **Tidak** ada kontrol multi-zona simultan, scheduler bel gedung, atau matriks relay zona.
- **Tidak** ada fitur evakuasi darurat (EVAC), override fire-alarm, maupun interkoneksi PBX/SIP.
- **Tidak** ada manajemen terpusat untuk ratusan unit speaker.
- **Tidak** memakai protokol proprietary atau artefak sistem audio pihak ketiga.

---

## 3. Nilai Utama bagi Pengguna & Komunitas `tarakreasi.com`

1. **Zero-Config untuk Operator:** Nyalakan alat atau buka aplikasi bertema **Sony Ipela** dengan **LED VU Meter** real-time, pilih Receiver (`Virtual-AUX-RX-01`), lalu tekan **`PUTAR`**.
2. **Bebas Dengung & Jangkauan Seluas LAN:** Audio digital `48 kHz` (Opus dengan jitter buffer adaptif & DSCP EF `0xB8`), bebas *ground-loop hum* kabel analog panjang dan bekerja lintas switch/VLAN.
3. **Aman Dipasang 24/7:** Dilengkapi penguncian 1-pengirim + validasi `SSRC`, opsional **`Admin PIN`**, *silence watchdog* fade-out `<= 2 detik` saat kabel putus, serta tombol reset fisik `5 detik`.
4. **100% Standar Terbuka:** Dibangun murni di atas RFC IETF (**RFC 3927**, **RFC 6762/6763**, **RFC 3550**, **RFC 6716**, **HTTP/JSON**) dengan lisensi MIT.
