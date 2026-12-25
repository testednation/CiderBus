<div align="center">

<img src="resources/ciderbus_icon.png" alt="CiderBus Icon" width="164" height="164" />

# CiderBus

**Open-Source Apple Mobile Device USB Driver, USBMux Stack, Explorer Shell v3.1, 1:1 iTunes Parity & Pro Tools Suite**

[![Version](https://img.shields.io/badge/version-1.5.0-c85a17?style=flat-square)](https://github.com/testednation/CiderBus/releases/tag/v1.5.0)
[![Windows](https://img.shields.io/badge/Windows-XP%20SP3%20%E2%80%93%2011%20(x86%2Fx64)-0078D6?style=flat-square&logo=windows)](https://github.com/testednation/CiderBus/releases/tag/v1.5.0)
[![POSIX](https://img.shields.io/badge/Linux%20%26%20macOS-C11%20%2F%20C%2B%2B20-2E7D32?style=flat-square)](https://github.com/testednation/CiderBus)
[![CI](https://img.shields.io/github/actions/workflow/status/testednation/CiderBus/ci.yml?style=flat-square&label=CI)](.github/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](installer/LICENSE.txt)

*A clean-room C11 / C++20 replacement for iTunes' Apple Mobile Device Driver (`usbaapl.sys` / `usbaapl64.sys`), `AppleMobileDeviceService`, and full iTunes device management — featuring **instant USB auto-detection**, **native Tray notifications**, **automatic Windows Explorer launch**, **1:1 iTunes parity**, and **14 zero-dependency Pro Tools** (Battery 80% Health Forecast, USB-PD Charger & Cable Auditor, Printable HTML/JSON Hardware Inspection Report, RFC 4918 WebDAV Virtual Drive Mounting `I:`, Transparent HEIC → JPEG & MOV → MP4 Auto-Conversion, Live Screen Mirroring & MJPEG AVI Recorder, Pure-C++ FIPS 180-4 SHA-256 / PBKDF2 / AES-256-CTR Encrypted Backup Decryptor + SMS/iMessage/Calls/Safari Extractor, Scheduled Auto-Backups with Retention, Device-to-Device Migration, Ringtone Trimmer & `.m4r` Creator, Multi-Device Parallel Fleet Runner, IPSW Signed Catalog + SHSH2 Blob Saver, USB Reverse-Tethering Proxy Bridge, and Signed Self-Update Verifier) inside an **8-tab Win32 Control Center** supporting **Windows XP SP3 through Windows 11**, plus **Linux & macOS**.*

[Downloads](#downloads) · [What's New in v1.5.0](#whats-new-in-v150) · [1:1 iTunes Parity Matrix](#11-itunes-feature-parity-matrix) · [Architecture](#architecture) · [CLI Reference](#cli-reference) · [Building](#building-from-source)

</div>

---

<div align="center">
  <img src="dist/installer/ciderbus_gui_xp_screenshot.png" alt="CiderBus v1.5.0 8-Tab Control Center GUI & Pro Tools on Windows XP" width="840" />
  <br />
  <sub><em>CiderBus v1.5.0 8-tab Win32 Control Center showcasing the new Pro Tools tab, Auto-Detect Notify/Explorer toolbar, and segmented GDI Storage Capacity Bar running natively on Windows XP (x86 Subsystem 5.01)</em></sub>
</div>

---

## Downloads

Prebuilt, SHA-256 Authenticode test-signed Windows installers and portable bundles are published on the [GitHub Releases](https://github.com/testednation/CiderBus/releases/tag/v1.5.0) page:

| Package | Target OS | Contents | Download |
| :--- | :--- | :--- | :--- |
| **XP & Legacy Installer** | Windows XP SP3 – Windows 11 (x86/x64) | Inno Setup 5.6.1, `usbaapl_oss.sys`, `CiderBusShell.dll` v3.1 (Auto HEIC→JPG) + AutoPlay, `CiderBusGUI.exe` (8-tab Pro Tools + optional Tray Auto-Start), `idevice-usbmuxd.exe`, `idevice_driver.dll` | [CiderBus-1.5.0-xp-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.5.0-xp-x86-x64-setup.exe) |
| **Modern Installer** | Windows 7 – Windows 11 (x86/x64) | Inno Setup 6.2.2, full x86/x64 stack + Explorer Shell v3.1 + AutoPlay + optional Login Tray Agent & Windows Service | [CiderBus-1.5.0-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.5.0-x86-x64-setup.exe) |
| **Release Bundle (ZIP)** | Windows XP SP3 – Windows 11 (x86/x64) | Portable x86 & x64 binaries, drivers, INFs, installers, icons, and test CA cert | [CiderBus-1.5.0-release-bundle.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.5.0-release-bundle.zip) |
| **Source Archive (ZIP)** | Windows / Linux / macOS | Complete C11 / C++20 source tree, 12 test suites, bindings, and build scripts | [CiderBus-1.5.0-source.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.5.0-source.zip) |

---

## What's New in v1.5.0 (14 Pro Tools Suite)

### Diagnostics, Battery & Hardware Reporting ([`battery_analytics.cpp`](src/protocol/battery_analytics.cpp))
1. **Battery Degradation History & 80% Health Forecast**: Appends live GasGauge snapshots (`cycle_count`, `design_mah`, `max_mah`, `health_pct`, voltage, temperature) to CSV and computes linear-regression wear slope (`%/100 cycles`) with estimated cycles and days remaining until 80% service threshold.
2. **USB-PD / Charger & Cable Wattage Auditor**: Inspects adapter family (`Apple USB-PD`, `Apple 5W/12W`, `Third-Party USB`, `Host USB`), rated wattage, live voltage/current (`mV`/`mA`), measured watts, and charge-health verdict (`Optimal Fast Charge` / `Standard Charge` / `Slow / Check Cable`).
3. **One-Click Printable Hardware & Authenticity Inspection Report (`HTML` / `JSON`)**: Generates a clean printable inspection certificate combining Lockdown identifiers, Apple factory serial origin decoder, battery health & 80% forecast, charger audit, storage breakdown, activation & MDM supervision status.

### Explorer, Virtual Drive, Media Transcoding & Mirroring ([`explorer_bridge.cpp`](src/protocol/explorer_bridge.cpp), [`ciderbus_shell.cpp`](src/shell/ciderbus_shell.cpp))
4. **Virtual Drive Letter Mounting (`I:`) via Embedded RFC 4918 WebDAV Loopback**: Runs a lightweight local AFC-backed WebDAV server (`OPTIONS`, `PROPFIND`, `GET`, `HEAD`, `PUT`, `MKCOL`, `DELETE`) mountable directly as a native drive letter on Windows XP SP3–Windows 11 (`net use I: ...`) or POSIX `davfs2` / Finder.
5. **Transparent Auto-Convert HEIC → Baseline JPEG & MOV → ISO MP4**: Explorer Shell v3.1 (`CiderBusShell.dll`) automatically transcodes `.heic`/`.heif` photos to `.jpg` and remuxes QuickTime `.mov` (`ftypqt  `) to ISO `.mp4` (`ftypisom`) on drag-out (controlled via `HKCU\Software\CiderBus\AutoConvertHeic`, also available standalone in GUI & CLI).
6. **Live Screen Mirroring & Pure-C++ RIFF/AVI MJPEG Video Recorder**: Streams live `screenshotr` frames at configurable intervals and writes standard RIFF/AVI MJPEG video files with zero external codecs or FFmpeg dependency.

### Encrypted Backup Vault, Automation & Device Migration ([`backup_vault.cpp`](src/protocol/backup_vault.cpp))
7. **Encrypted Backup Decryptor & Artifact Extractor (Pure-C++ Crypto)**: Built-in zero-dependency **FIPS 180-4 SHA-256**, **HMAC-SHA256**, **PBKDF2-HMAC-SHA256**, and **FIPS 197 AES-256-CTR** (`CBVK` vault format with tamper/MAC verification) plus extraction of **SMS/iMessage** (HTML & CSV), **Call History** (CSV), **Safari Bookmarks** (Netscape HTML), **Voicemails**, and **Voice Memos**.
8. **Scheduled Automatic Incremental Backups (USB + Wi-Fi mDNS) & Retention Pruning**: Background scheduler (`AutoBackupScheduler`) running incremental backups across connected Normal-mode devices while pruning oldest snapshots to a configurable `keep_last_n` retention limit.
9. **Device-to-Device Migration Wizard**: Orchestrates staged media, ringtone, book, photo, and backup transfers between two connected iOS devices with live stage progress reporting.

### Media Creation, Fleet Automation, Firmware & Tethering ([`fleet_and_tools.cpp`](src/protocol/fleet_and_tools.cpp), [`tether_and_updater.cpp`](src/protocol/tether_and_updater.cpp))
10. **Built-In Ringtone Trimmer & `.m4r` Creator**: Trims 16-bit PCM WAV (with linear fade-in/fade-out, clamped to iOS's 40-second ringtone limit) or audio files into an ISO BMFF `ftypM4A ` `.m4r` container and pushes directly to `/iTunes_Control/Ringtones`.
11. **Multi-Device Parallel Batch Fleet Runner**: Executes Device Info, Battery Audit, IPA Install, Profile Install, Screenshots, Crash Log ZIP export, Backup, or IPSW Restore concurrently across all connected devices with structured JSON reporting.
12. **IPSW Signed Firmware Catalog, SHA-256 Verifier & TSS/SHSH2 Blob Saver**: Queries compatible Apple-signed IPSW entries, verifies local `.ipsw` SHA-256 digests, and saves `.shsh2` XML plist tickets with custom generator (`0x1111111111111111`).
13. **USB Internet Tethering Status & Reverse-Tethering TCP/HTTP Proxy Bridge**: Reports USB NCM tethering status and launches an embedded loopback HTTP `CONNECT` / TCP relay bridge over USBMux.
14. **Self-Updating Check & Signed `SHA256SUMS.txt` Installer Verifier**: Dynamically probes `wininet.dll` via `LoadLibraryA`/`GetProcAddress` on Windows (zero static import on XP!) to check GitHub Releases and verifies downloaded installers against `SHA256SUMS.txt`.

---

## 1:1 iTunes Feature Parity Matrix

| Capability | CiderBus v1.5.0 Implementation | GUI | CLI | Explorer Shell |
| :--- | :--- | :---: | :---: | :---: |
| **Apple USB Driver & USBMux Service** | `usbaapl_oss.sys` (XP–Win 11) + `MuxDaemon` (:27015 / Unix) + Coexistence Wizard | ✅ | ✅ | ✅ |
| **Auto-Detect + Notify + Open Explorer** | `WM_DEVICECHANGE` + `HotplugMonitor` + `NIF_INFO` + AutoPlay + `--tray` | ✅ | ✅ (`watch --notify --open-explorer`) | ✅ |
| **Virtual Drive Letter (`I:`) & Auto HEIC→JPG** | `AfcWebDavServer` (RFC 4918) + `MediaTranscoder` + `CiderBusShell.dll` v3.1 | ✅ | ✅ (`mount-drive`, `convert-heic`, `convert-mov`) | ✅ |
| **Battery 80% Forecast, Charger Audit & Report** | `BatteryAnalyticsEngine` (CSV regression + USB-PD audit + HTML/JSON report) | ✅ | ✅ (`battery-forecast`, `charger-audit`, `hw-report`) | — |
| **Live Screen Mirroring & MJPEG AVI Recorder** | `ScreenMirrorSession` + pure-C++ RIFF/AVI MJPEG muxer | ✅ | ✅ (`mirror`) | — |
| **Encrypted Vault, SMS/Calls/Safari & Auto-Backup** | `BackupVault` (SHA-256/PBKDF2/AES-256-CTR) + `AutoBackupScheduler` | ✅ | ✅ (`vault-encrypt`, `vault-extract`, `auto-backup`) | — |
| **Device-to-Device Migration & Batch Fleet** | `DeviceMigrationEngine` + parallel `FleetManager` | ✅ | ✅ (`migrate`, `fleet`) | — |
| **Ringtone Maker (`.m4r`), Media & iTunesDB** | `RingtoneMaker` (PCM trim + fade) + `MediaSyncClient` (`mhbd`/`mhit`) | ✅ | ✅ (`make-ringtone`, `media`, `ringtones`, `books`, `photos`) | ✅ |
| **Storage Capacity Breakdown Bar** | `MediaSyncClient::get_storage_breakdown` + Owner-drawn GDI segmented bar | ✅ | ✅ (`storage`) | — |
| **Contacts, Calendars & Notes Sync** | `MobileSyncClient` (`com.apple.mobilesync`) → `.vcf`, `.ics`, JSON | ✅ | ✅ (`contacts`, `calendars`, `notes`) | — |
| **Device Summary, Rename, Wi-Fi Sync & Activate** | Lockdown + Native TLS/X.509 (`OpenSSL` / Schannel) + mDNS `wifi-scan` | ✅ | ✅ (`info`, `pair`, `rename`, `wifi-sync`, `activate`) | ✅ (`Device Info.txt`) |
| **IPSW Catalog, SHSH2 Blobs & Restore/DFU** | `FirmwareCatalogClient` + `IpswRestoreManager` + `RecoveryClient` + `DfuClient` | ✅ | ✅ (`ipsw-catalog`, `verify-sha256`, `save-shsh2`, `restore-ipsw`) | — |
| **Apps, IPA Sideloading & File Sharing** | `InstallProxyClient` + `HouseArrestClient` | ✅ | ✅ (`apps`, `ipa-install`, `app-files`) | ✅ (`App Documents`) |
| **USB Reverse-Tethering & Signed Self-Updater** | `TetherBridge` + `SelfUpdater` (`SHA256SUMS.txt` verifier) | ✅ | ✅ (`reverse-tether`, `check-app-update`) | — |

---

## Architecture

```mermaid
flowchart TB
    subgraph Apps["User Interfaces, Auto-Detect & Language Bindings"]
        GUI["CiderBusGUI.exe<br/>(8-Tab Control Center + Pro Tools, Auto-Detect Notify/Explorer, iTunes Capacity Bar, --tray)"]
        SHELL["CiderBusShell.dll v3.1<br/>(Explorer Namespace + AutoPlay + Transparent HEIC->JPG & MOV->MP4 Drag-Out)"]
        CLI["idevice-usbmuxd<br/>(Full iTunes Parity & Pro Tools CLI, --json, Completions & Windows Service)"]
        BIND["C11 / C++20 / Python / Rust / C# / Go<br/>(idevice_driver.dll / libidevice_driver)"]
    end

    subgraph Services["Apple Device, 1:1 iTunes Parity & v1.5.0 Pro Tools Suite"]
        LD["Lockdown + Native TLS & Admin<br/>(X.509 Pair, Rename, Wi-Fi Sync, Encrypt Backup, Activate)"]
        PRO["Pro Tools Engine<br/>(Battery Forecast, Charger Audit, HTML Report, WebDAV I:, Mirror AVI, Ringtone Maker, Fleet, Tether, Updater)"]
        VAULT["BackupVault & Migration<br/>(Pure-C++ SHA-256/PBKDF2/AES-256-CTR, SMS/Calls/Safari, Auto-Backup, Device-to-Device)"]
        MEDIA["MediaSync, MobileSync & IPSW/SHSH2<br/>(iTunesDB, Ringtones, Books, Photos, .vcf/.ics/Notes, IPSW Catalog, SHSH2, Recovery/DFU)"]
        DEV["AFC, InstallProxy, HouseArrest, Screenshotr, CrashReports, Syslog, Diagnostics, DDI, Procs, Profiles & GPS"]
    end

    subgraph Mux["Core Multiplexer, Discovery & Plist"]
        DAEMON["MuxDaemon, HotplugMonitor, PortProxy & mDNS Wi-Fi Sync<br/>(TCP :27015 / Unix Socket / PairRecord Store / Wireshark PCAP)"]
        USBMUX["USBMux v1/v2 Framing & XML/bplist00 Plist Engine"]
    end

    subgraph Transport["Pluggable Transports"]
        WIN["Windows Coexistence Transport<br/>(usbaapl_oss.sys / Apple usbaapl / runtime WinUSB)"]
        LIBUSB["libusb-1.0 Transport (Linux / macOS)"]
        MOCK["MockUsbTransport (--mock Full Simulator)"]
    end

    GUI & SHELL & CLI & BIND --> Services
    GUI & CLI --> DAEMON
    LD & PRO & VAULT & MEDIA & DEV --> USBMUX
    DAEMON --> USBMUX
    USBMUX --> Transport
```

---

## CLI Reference

Every command supports `--mock` (full simulated Normal/Recovery/DFU iDevice), `--json` (machine-readable output), and `--pcap <file.pcap>` (Wireshark USB/USBMux capture).

```bash
# Auto-Detect Hotplug Watch with Notification & Auto-Open Explorer
idevice-usbmuxd watch --notify --open-explorer
idevice-usbmuxd --json list
idevice-usbmuxd wifi-scan
idevice-usbmuxd driver-diag

# v1.5.0 Pro Tools: Battery Forecast, Charger Audit, Hardware Report, WebDAV I:, HEIC/MOV & Mirroring
idevice-usbmuxd --json battery-forecast 1 ./battery_history.csv
idevice-usbmuxd --json charger-audit 1
idevice-usbmuxd hw-report 1 ./inspection_report.html
idevice-usbmuxd mount-drive 1 I 8089
idevice-usbmuxd convert-heic ./IMG_0001.heic ./IMG_0001.jpg
idevice-usbmuxd convert-mov ./VID_0001.mov ./VID_0001.mp4
idevice-usbmuxd mirror 1 ./screen_recording.avi 20

# v1.5.0 Pro Tools: Encrypted Backup Vault, Auto-Backup, Migration, Ringtone Maker, Fleet, SHSH2 & Tether
idevice-usbmuxd vault-encrypt ./backups/<udid> mypassword
idevice-usbmuxd --json vault-extract ./backups/<udid> mypassword ./extracted
idevice-usbmuxd auto-backup ./auto_backups --keep 5 --once
idevice-usbmuxd migrate 1 2 ./migration_stage
idevice-usbmuxd make-ringtone 1 ./track.wav 5.0 30.0 "My Ringtone"
idevice-usbmuxd --json fleet battery
idevice-usbmuxd --json ipsw-catalog iPhone16,2
idevice-usbmuxd verify-sha256 ./iPhone_Restore.ipsw <expected_sha256_hex>
idevice-usbmuxd save-shsh2 1 ./shsh2_blobs
idevice-usbmuxd reverse-tether 1 8088 8080
idevice-usbmuxd --json check-app-update

# 1:1 iTunes Media, Ringtones, Books, Camera Roll, Contacts/Calendars/Notes & IPSW Restore
idevice-usbmuxd --json storage 1
idevice-usbmuxd media sync 1 ./song.m4a "Track Title" "Artist Name"
idevice-usbmuxd contacts 1 ./contacts.vcf
idevice-usbmuxd calendars 1 ./calendars.ics
idevice-usbmuxd notes 1 ./notes.json
idevice-usbmuxd restore-ipsw 1 ./iPhone_Restore.ipsw          # add --erase for clean restore
idevice-usbmuxd.exe shell-register                           # Windows Explorer Shell v3.1 + AutoPlay
CiderBusGUI.exe --tray                                       # Background auto-detect tray agent
```

---

## Language Bindings

The shared library (`idevice_driver.dll` / `libidevice_driver.so`) exports a clean C11 ABI ([`include/idevice/idevice_driver.h`](include/idevice/idevice_driver.h)) with bindings in [`bindings/`](bindings/):

| Language | Path | Usage |
| :--- | :--- | :--- |
| **C11 / C++20** | [`include/idevice/idevice_driver.h`](include/idevice/idevice_driver.h), [`idevice_driver.hpp`](include/idevice/idevice_driver.hpp) | Link `idevice_driver` via CMake |
| **Python (`ctypes`)** | [`bindings/python/ciderbus.py`](bindings/python/ciderbus.py) | `LD_LIBRARY_PATH=./build python3 bindings/python/ciderbus.py` |
| **Rust (FFI)** | [`bindings/rust/src/lib.rs`](bindings/rust/src/lib.rs) | `cargo build --manifest-path bindings/rust/Cargo.toml` |
| **C# / .NET** | [`bindings/csharp/CiderBus.cs`](bindings/csharp/CiderBus.cs) | P/Invoke against `idevice_driver.dll` |
| **Go (`cgo`)** | [`bindings/go/ciderbus.go`](bindings/go/ciderbus.go) | Import module from `bindings/go` |

---

## Building from Source

```bash
# Native Linux build + full 12-suite CTest run (links OpenSSL & libusb-1.0 when present)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Full multi-architecture build (Linux + Windows XP SP3+ x86 & x64: GUI, Shell v3.1 DLL, CLI, DLL, WDM .sys)
./scripts/build_all.sh

# Also compile both SHA-256 test-signed Inno Setup installers (XP 5.6.1 & Modern 6.2.2)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```

---

## Verification & Compatibility

- **Windows XP SP3 Guarantee**: Every x86 (`Subsystem 5.01`) and x64 (`Subsystem 5.02`) binary — including `CiderBusGUI.exe`, `CiderBusShell.dll`, `idevice-usbmuxd.exe`, `idevice_driver.dll`, and WDM `usbaapl_oss.sys` — is PE/IAT audited (`objdump -p`) for **zero Vista+ static imports** (pure-C++ crypto replaces CNG/BCrypt, Tray Balloon/Toast uses XP-native `NIF_INFO`, and `wininet.dll`, High-DPI, DWM Dark Mode, `CancelIoEx`, and `winusb.dll` are all dynamically probed via `LoadLibraryA`/`GetProcAddress`).
- **Automated Test Suite**:
  - **Linux Release & ASan/UBSan**: **12/12 CTest suites passed** (including `test_v15_features` verifying all 14 Pro Tools: FIPS 180-4 SHA-256 test vector, PBKDF2 + AES-256-CTR encrypted vault + tamper/wrong-password rejection, SMS/Calls/Safari extraction, 80% battery regression forecast, USB-PD charger audit, HTML/JSON inspection report, live RFC 4918 WebDAV OPTIONS/PROPFIND loopback, HEIC→JPEG & MOV→MP4, live MJPEG AVI screen mirroring, auto-backup retention pruning, device-to-device migration, WAV PCM fade/trim→`.m4r` ringtone maker, parallel fleet runner, IPSW catalog + SHSH2 plist saver, reverse-tether bridge, and `SHA256SUMS.txt` self-updater with zero leaks or UB).
  - **Windows XP (`wine --winxp`) x86 & x64**: **24/24 tests passed** (12 x86 + 12 x64, including `test_v15_features.exe` and `test_shell_namespace.exe`).

---

## Clean-Room & License

CiderBus is an independent clean-room open-source implementation licensed under the **MIT License** ([`installer/LICENSE.txt`](installer/LICENSE.txt)). *Apple, iPhone, iPad, iPod, and iTunes are trademarks of Apple Inc.; CiderBus is not affiliated with or endorsed by Apple Inc.*

**Mirrors:** [GitHub](https://github.com/testednation/CiderBus) · [GitLab](https://gitlab.com/ibay770/ciderbus) · [GitFlic](https://gitflic.ru/project/ibay770/ciderbus)
