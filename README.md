<div align="center">

<img src="resources/ciderbus_icon.png" alt="CiderBus Icon" width="164" height="164" />

# CiderBus

**Open-Source Apple Mobile Device USB Driver, USBMux Stack, Explorer Shell v3.1, 1:1 iTunes Parity, Pro Tools & 3u Toolbox Suite**

[![Version](https://img.shields.io/badge/version-1.6.0-c85a17?style=flat-square)](https://github.com/testednation/CiderBus/releases/tag/v1.6.0)
[![Windows](https://img.shields.io/badge/Windows-XP%20SP3%20%E2%80%93%2011%20(x86%2Fx64)-0078D6?style=flat-square&logo=windows)](https://github.com/testednation/CiderBus/releases/tag/v1.6.0)
[![POSIX](https://img.shields.io/badge/Linux%20%26%20macOS-C11%20%2F%20C%2B%2B20-2E7D32?style=flat-square)](https://github.com/testednation/CiderBus)
[![CI](https://img.shields.io/github/actions/workflow/status/testednation/CiderBus/ci.yml?style=flat-square&label=CI)](.github.workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](installer/LICENSE.txt)

*A clean-room, zero-telemetry C11 / C++20 replacement for iTunes' Apple Mobile Device Driver (`usbaapl.sys` / `usbaapl64.sys`), `AppleMobileDeviceService`, iTunes device management, and **3uTools** — featuring **instant USB auto-detection**, **Explorer Shell v3.1 (auto HEIC → JPG & MOV → MP4)**, **RFC 4918 WebDAV Virtual Drive (`I:`)**, **1:1 iTunes parity**, **14 Pro Tools**, and **13 clean-room 3u Toolbox utilities** (Offline 0–100 Component Authenticity Scorecard, Repair-Shop Hardware QC Checklist, SpringBoard Icon Layout Manager, Remote Accessibility Controller, Power/Erase/Batch-Activate, Junk & Cache Cleaner, Smart Flash Modes + Multi-Flash + Bootloop/DFU Rescue, GPX Route Simulator, Carrier `.ipcc` Updater, 90-Day OTA Blocker, Contact Deduplicator / `.m4b` Audiobooks / Photo Compressor, Jailbroken AFC2 Root + USB SSH Tunnel, and Local Offline IPA Re-Signer) inside a **9-tab Win32 Control Center** supporting **Windows XP SP3 through Windows 11**, plus **Linux & macOS**.*

[Downloads](#downloads) · [What's New in v1.6.0](#whats-new-in-v160-3u-toolbox-suite) · [Feature Parity Matrix](#feature-parity-matrix) · [Architecture](#architecture) · [CLI Reference](#cli-reference) · [Building](#building-from-source)

</div>

---

<div align="center">
  <img src="dist/installer/ciderbus_gui_xp_screenshot.png" alt="CiderBus v1.6.0 9-Tab Control Center GUI & 3u Toolbox on Windows XP" width="840" />
  <br />
  <sub><em>CiderBus v1.6.0 9-tab Win32 Control Center showcasing the new 3u Toolbox tab, Auto-Detect Notify/Explorer toolbar, and segmented GDI Storage Capacity Bar running natively on Windows XP (x86 Subsystem 5.01)</em></sub>
</div>

---

## Downloads

Prebuilt, SHA-256 Authenticode test-signed Windows installers and portable bundles are published on the [GitHub Releases](https://github.com/testednation/CiderBus/releases/tag/v1.6.0) page:

| Package | Target OS | Contents | Download |
| :--- | :--- | :--- | :--- |
| **XP & Legacy Installer** | Windows XP SP3 – Windows 11 (x86/x64) | Inno Setup 5.6.1, `usbaapl_oss.sys`, `CiderBusShell.dll` v3.1 (Auto HEIC→JPG) + AutoPlay, `CiderBusGUI.exe` (9-tab Pro Tools & 3u Toolbox + Tray Agent), `idevice-usbmuxd.exe`, `idevice_driver.dll` | [CiderBus-1.6.0-xp-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.6.0-xp-x86-x64-setup.exe) |
| **Modern Installer** | Windows 7 – Windows 11 (x86/x64) | Inno Setup 6.2.2, full x86/x64 stack + Explorer Shell v3.1 + AutoPlay + optional Login Tray Agent & Windows Service | [CiderBus-1.6.0-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.6.0-x86-x64-setup.exe) |
| **Release Bundle (ZIP)** | Windows XP SP3 – Windows 11 (x86/x64) | Portable x86 & x64 binaries, drivers, INFs, installers, icons, and test CA cert | [CiderBus-1.6.0-release-bundle.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.6.0-release-bundle.zip) |
| **Source Archive (ZIP)** | Windows / Linux / macOS | Complete C11 / C++20 source tree, 13 test suites, bindings, and build scripts | [CiderBus-1.6.0-source.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.6.0-source.zip) |

---

## What's New in v1.6.0 (3u Toolbox Suite)

All 13 clean-room 3uTools-inspired utilities run **100% locally offline with zero phone-home telemetry**:

### Verification Scorecard & Hardware QC ([`verification_report.cpp`](src/protocol/verification_report.cpp))
1. **3uTools-Style iDevice Verification Report & 0–100 Authenticity Scorecard (`verify-device`)**: Cross-checks Ex-Factory vs. Live Detected component serials (Storage NAND tier, Mainboard MLB, Battery, Front/Rear Cameras, Touch ID / Face ID `Pearl`, Display, Wi-Fi/BT MACs), decodes Apple Model prefixes (`M` Retail / `F` Refurbished / `N` Replacement / `3` Demo) and Sales Regions (`LL/A`, `C/A`, `B/A`, `J/A`, `CH/A`, `ZD/A`), and exports a printable **0–100 HTML/JSON Scorecard**.
2. **Repair-Shop Hardware QC Diagnostic Checklist (`hw-qc`)**: Single-click Pass/Fail telemetry audit covering Battery GasGauge, Thermal Sensor, Wi-Fi RSSI, Bluetooth, Cellular IMEI/ICCID, Baseband, NAND SMART health, Biometrics, Cameras, and Activation state.

### SpringBoard, Accessibility & Maintenance ([`springboard_and_accessibility.cpp`](src/protocol/springboard_and_accessibility.cpp))
3. **SpringBoard Home Screen Icon Layout Manager (`icons`)**: Connects to `com.apple.springboardservices` to fetch Dock & Home Screen pages (`getIconState`), auto-group loose apps into category folders (`Media`, `Productivity`, `Utilities`, `Apps`), back up/restore layouts across devices (`setIconState`), and download app PNG icons (`getIconPNGData`) & wallpapers.
4. **One-Click Accessibility Remote Controller (`accessibility`)**: Remotely toggles **AssistiveTouch**, **VoiceOver**, **Zoom**, **SmartInvert**, **ClassicInvert**, **BoldText**, **Grayscale**, and **ReduceTransparency** over USB.
5. **Device Power, Erase All Data (No Upgrade) & Batch Activate (`power`, `erase-all`, `batch-activate`)**: Remote Reboot/Shutdown/Sleep (`diagnostics_relay`), guarded `ERASE` data obliteration without upgrading iOS (`mobile_obliteration`), and parallel multi-device **Batch Activate + Skip Setup Assistant**.

### Smart Flash, Toolbox Utilities, AFC2 & Local IPA Signer ([`toolbox_utilities.cpp`](src/protocol/toolbox_utilities.cpp), [`smart_flash_and_advanced.cpp`](src/protocol/smart_flash_and_advanced.cpp))
6. **Junk & Cache Cleaner (`clean-junk`)**: Scans and safely purges stale AFC cache/temp files (`/PhotoData/Caches`, `/PublicStaging`, temp `/Downloads`) and old Crash Reports, reporting exact bytes freed.
7. **Smart Flash Modes, Multi-Flash & Bootloop/DFU Rescue Wizard (`smart-flash`, `multi-flash`, `rescue`)**: Explicit **Retain User Data**, **Quick Flash**, and **Anti-Recovery Zero-Fill Erase** profiles, concurrent multi-device flashing with auto-activate, and Recovery/Bootloop Rescue + timed DFU button guide.
8. **Virtual Location GPX Route & Speed Simulator (`gpx-route`, `gps-presets`)**: Pure-C++ `.gpx` parser, Haversine distance interpolation at selectable speed (Walk / Cycle / Drive), loop playback, and built-in city presets.
9. **Carrier Bundle (`.ipcc`) Inspector & Updater (`ipcc-inspect`, `ipcc-install`)**: Inspects `.ipcc` ZIP bundles (`Info.plist`/`carrier.plist`) and stages/installs carrier updates over USB.
10. **Stop iOS OTA Update Blocker / 90-Day Deferral Profile (`ota-block`, `ota-unblock`)**: Generates clean-room Apple `.mobileconfig` deferral profiles (`forceDelayedSoftwareUpdates`) and installs/removes them via `misagent`.
11. **Contact Deduplicator + `.m4b` Audiobook Sync + Batch Photo Compressor (`dedupe-contacts`, `sync-audiobook`, `compress-photos`)**: Merges duplicate `.vcf` contacts by phone/email/name, pushes `.m4b` audiobooks to `/Books/Audiobooks`, and losslessly strips oversized JPEG metadata / converts HEIC with original archival.
12. **Jailbroken Root Filesystem (`com.apple.afc2`) & 1-Click USB SSH Tunnel (`afc2-ls`, `ssh-tunnel`)**: Auto-detects `com.apple.afc2`/`afc2d` for `/` browsing on user-jailbroken devices and launches a 1-click USB SSH forwarder (`ssh root@127.0.0.1 -p 2222`).
13. **Local Offline IPA Certificate Re-Signer (`ipa-resign`)**: Pure-C++ stored-ZIP re-signer embedding user-owned `.mobileprovision` + Bundle ID / Display Name overrides and generating real FIPS 180-4 SHA-256 `_CodeSignature/CodeResources` seals.

---

## Feature Parity Matrix

| Capability | CiderBus v1.6.0 Implementation | GUI | CLI | Explorer Shell |
| :--- | :--- | :---: | :---: | :---: |
| **Apple USB Driver & USBMux Service** | `usbaapl_oss.sys` (XP–Win 11) + `MuxDaemon` (:27015 / Unix) + Coexistence Wizard | ✅ | ✅ | ✅ |
| **Auto-Detect + Notify + Open Explorer** | `WM_DEVICECHANGE` + `HotplugMonitor` + `NIF_INFO` + AutoPlay + `--tray` | ✅ | ✅ (`watch --notify --open-explorer`) | ✅ |
| **0–100 Verification Scorecard & Hardware QC** | `VerificationEngine` (Ex-Factory vs. Live Serials, HTML/JSON Scorecard & QC) | ✅ | ✅ (`verify-device`, `hw-qc`) | — |
| **SpringBoard Icons & Remote Accessibility** | `SpringBoardClient` (group/backup/restore/PNGs) + `AccessibilityClient` | ✅ | ✅ (`icons`, `accessibility`) | — |
| **Power, Erase (No Upgrade), Batch Activate & Junk** | `DeviceMaintenanceClient` + `JunkCleaner` | ✅ | ✅ (`power`, `erase-all`, `batch-activate`, `clean-junk`) | — |
| **Smart Flash, Multi-Flash, IPSW/SHSH2 & Rescue** | `SmartFlashEngine` (Retain/Quick/Anti-Recovery) + `FirmwareCatalogClient` | ✅ | ✅ (`smart-flash`, `multi-flash`, `rescue`, `save-shsh2`) | — |
| **Virtual Drive (`I:`), Auto HEIC→JPG & Mirror AVI** | `AfcWebDavServer` (RFC 4918) + `MediaTranscoder` + `ScreenMirrorSession` | ✅ | ✅ (`mount-drive`, `convert-heic`, `mirror`) | ✅ |
| **Encrypted Vault (AES-256), SMS/Calls & Auto-Backup** | `BackupVault` (FIPS 180-4 SHA-256/PBKDF2/AES-256-CTR) + `AutoBackupScheduler` | ✅ | ✅ (`vault-encrypt`, `vault-extract`, `auto-backup`, `migrate`) | — |
| **GPX Route GPS, Carrier `.ipcc` & OTA Blocker** | `GpxRouteSimulator` + `CarrierBundleClient` + `OtaBlockerClient` | ✅ | ✅ (`gpx-route`, `ipcc-install`, `ota-block`) | — |
| **Media, Ringtone Maker, Contacts Dedupe & `.m4b`** | `MediaSyncClient` + `RingtoneMaker` + `DataOptimizer` + `MobileSyncClient` | ✅ | ✅ (`media`, `make-ringtone`, `dedupe-contacts`, `compress-photos`) | ✅ |
| **AFC2 Root, USB SSH Tunnel & Local IPA Re-Signer** | `RootAndSshTools` + `UsbSshTunnel` + `IpaResigner` | ✅ | ✅ (`afc2-ls`, `ssh-tunnel`, `ipa-resign`) | — |
| **Battery 80% Forecast, Charger Audit, Fleet & Tether** | `BatteryAnalyticsEngine` + `FleetManager` + `TetherBridge` + `SelfUpdater` | ✅ | ✅ (`battery-forecast`, `charger-audit`, `fleet`, `reverse-tether`) | — |

---

## Architecture

```mermaid
flowchart TB
    subgraph Apps["User Interfaces, Auto-Detect & Language Bindings"]
        GUI["CiderBusGUI.exe<br/>(9-Tab Control Center: Pro Tools + 3u Toolbox, Auto-Detect Notify/Explorer, Capacity Bar, --tray)"]
        SHELL["CiderBusShell.dll v3.1<br/>(Explorer Namespace + AutoPlay + Transparent HEIC->JPG & MOV->MP4 Drag-Out)"]
        CLI["idevice-usbmuxd<br/>(Full iTunes Parity, Pro Tools & 3u Toolbox CLI, --json, Completions & Windows Service)"]
        BIND["C11 / C++20 / Python / Rust / C# / Go<br/>(idevice_driver.dll / libidevice_driver)"]
    end

    subgraph Services["Apple Device, iTunes Parity, Pro Tools & 3u Toolbox Protocol Suite"]
        LD["Lockdown + Native TLS, Admin & Accessibility<br/>(X.509 Pair, Rename, Wi-Fi Sync, Activate+Skip Setup, AssistiveTouch/VoiceOver)"]
        TOOL3U["3u Toolbox Engine<br/>(0-100 Verification Scorecard, Hardware QC, SpringBoard Icons, Junk Cleaner, GPX Routes, .ipcc, OTA Deferral, AFC2/SSH, IPA Re-Signer)"]
        PRO["Pro Tools & BackupVault<br/>(Battery 80% Forecast, Charger Audit, WebDAV I:, Mirror AVI, AES-256 Vault + SMS/Calls/Safari, Auto-Backup, Migration, Ringtone Maker, Fleet, Tether)"]
        FLASH["Smart Flash, MediaSync, MobileSync & Recovery/DFU<br/>(Retain/Quick/Anti-Recovery Flash, Multi-Flash, Rescue Wizard, SHSH2, iTunesDB, .vcf/.ics/Notes)"]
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
    LD & TOOL3U & PRO & FLASH --> USBMUX
    DAEMON --> USBMUX
    USBMUX --> Transport
```

---

## CLI Reference

Every command supports `--mock` (full simulated Normal/Recovery/DFU iDevice), `--json` (machine-readable output), and `--pcap <file.pcap>` (Wireshark USB/USBMux capture).

```bash
# v1.6.0 3u Toolbox: Verification Scorecard, Hardware QC, SpringBoard Icons, Accessibility & Junk Cleaner
idevice-usbmuxd --json verify-device 1 ./verification_report.html
idevice-usbmuxd --json hw-qc 1 ./hardware_qc.html
idevice-usbmuxd --json icons get 1
idevice-usbmuxd icons group 1
idevice-usbmuxd icons wallpaper 1 ./wallpaper.png
idevice-usbmuxd --json accessibility 1 AssistiveTouch on
idevice-usbmuxd --json clean-junk 1 --purge
idevice-usbmuxd power reboot 1
idevice-usbmuxd --json batch-activate

# v1.6.0 3u Toolbox: Smart Flash, Bootloop Rescue, GPX Routes, Carrier .ipcc, OTA Blocker, Optimizer, AFC2 & IPA Signer
idevice-usbmuxd smart-flash 1 ./iPhone_Restore.ipsw retain       # or quick / anti-recovery
idevice-usbmuxd --json rescue 2 --exit-recovery
idevice-usbmuxd gpx-route 1 ./walk.gpx 5.0
idevice-usbmuxd ipcc-install 1 ./Carrier.ipcc
idevice-usbmuxd ota-block 1 90
idevice-usbmuxd dedupe-contacts ./contacts.vcf ./contacts_clean.vcf
idevice-usbmuxd sync-audiobook 1 ./audiobook.m4b "My Book"
idevice-usbmuxd compress-photos ./DCIM_Raw ./DCIM_Compressed ./DCIM_Originals
idevice-usbmuxd --json afc2-ls 1 /
idevice-usbmuxd ssh-tunnel 1 2222
idevice-usbmuxd ipa-resign ./app.ipa ./signed.ipa ./dev.mobileprovision ./cert.pem com.me.app "My App"

# Pro Tools, 1:1 iTunes Parity & Windows Integration
idevice-usbmuxd watch --notify --open-explorer
idevice-usbmuxd mount-drive 1 I 8089
idevice-usbmuxd --json battery-forecast 1 ./battery_history.csv
idevice-usbmuxd --json vault-extract ./backups/<udid> mypassword ./extracted
idevice-usbmuxd make-ringtone 1 ./track.wav 5.0 30.0 "My Ringtone"
idevice-usbmuxd.exe shell-register                                # Windows Explorer Shell v3.1 + AutoPlay
CiderBusGUI.exe --tray                                            # Background auto-detect tray agent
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
# Native Linux build + full 13-suite CTest run (links OpenSSL & libusb-1.0 when present)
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

- **Windows XP SP3 Guarantee**: Every x86 (`Subsystem 5.01`) and x64 (`Subsystem 5.02`) binary — including `CiderBusGUI.exe`, `CiderBusShell.dll`, `idevice-usbmuxd.exe`, `idevice_driver.dll`, and WDM `usbaapl_oss.sys` — is PE/IAT audited (`objdump -p`) for **zero Vista+ static imports** (pure-C++ crypto replaces CNG/BCrypt, Tray Balloon/Toast uses XP-native `NIF_INFO`, and `wininet.dll`, High-DPI, DWM Dark Mode, `CancelIoEx`, and `winusb.dll` are dynamically probed via `LoadLibraryA`/`GetProcAddress`).
- **Automated Test Suite**:
  - **Linux Release & ASan/UBSan**: **13/13 CTest suites passed** (including `test_v16_features` verifying all 13 3u Toolbox features with zero memory leaks or UB).
  - **Windows XP (`wine --winxp`) x86 & x64**: **26/26 tests passed** (13 x86 + 13 x64, including `test_v16_features.exe` and `test_shell_namespace.exe`).

---

## Clean-Room & License

CiderBus is an independent clean-room open-source implementation licensed under the **MIT License** ([`installer/LICENSE.txt`](installer/LICENSE.txt)). *Apple, iPhone, iPad, iPod, and iTunes are trademarks of Apple Inc.; CiderBus is not affiliated with or endorsed by Apple Inc.*

**Mirrors:** [GitHub](https://github.com/testednation/CiderBus) · [GitLab](https://gitlab.com/ibay770/ciderbus) · [GitFlic](https://gitflic.ru/project/ibay770/ciderbus)
