<div align="center">

<img src="resources/ciderbus_icon.png" alt="CiderBus Icon" width="164" height="164" />

# CiderBus

**Open-Source Apple Mobile Device USB Driver, USBMux Stack, Explorer Shell v3 & 1:1 iTunes Parity Suite**

[![Version](https://img.shields.io/badge/version-1.4.0-c85a17?style=flat-square)](https://github.com/testednation/CiderBus/releases/tag/v1.4.0)
[![Windows](https://img.shields.io/badge/Windows-XP%20SP3%20%E2%80%93%2011%20(x86%2Fx64)-0078D6?style=flat-square&logo=windows)](https://github.com/testednation/CiderBus/releases/tag/v1.4.0)
[![POSIX](https://img.shields.io/badge/Linux%20%26%20macOS-C11%20%2F%20C%2B%2B20-2E7D32?style=flat-square)](https://github.com/testednation/CiderBus)
[![CI](https://img.shields.io/github/actions/workflow/status/testednation/CiderBus/ci.yml?style=flat-square&label=CI)](.github/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](installer/LICENSE.txt)

*A clean-room C11 / C++20 replacement for iTunes' Apple Mobile Device Driver (`usbaapl.sys` / `usbaapl64.sys`), `AppleMobileDeviceService`, and full iTunes device management — featuring **instant USB auto-detection**, **native Windows Tray Balloon/Toast notifications**, **automatic Windows Explorer launch** directly into your device, **1:1 iTunes feature parity** (Music/Video/Playlist/iTunesDB sync, Ringtones, Books, Camera Roll, Contacts `.vcf`, Calendars `.ics`, Notes, Device Rename, Activation, Wi-Fi Sync, Encrypted Backups, iOS Update Checker & IPSW Update/Restore, iconic segmented Storage Capacity Bar), and a **7-tab Win32 Control Center** supporting **Windows XP SP3 through Windows 11**, plus **Linux & macOS**.*

[Downloads](#downloads) · [What's New in v1.4.0](#whats-new-in-v140) · [1:1 iTunes Parity Matrix](#11-itunes-feature-parity-matrix) · [Architecture](#architecture) · [CLI Reference](#cli-reference) · [Building](#building-from-source)

</div>

---

<div align="center">
  <img src="dist/installer/ciderbus_gui_xp_screenshot.png" alt="CiderBus v1.4.0 7-Tab Control Center GUI & iTunes Capacity Bar on Windows XP" width="840" />
  <br />
  <sub><em>CiderBus v1.4.0 7-tab Win32 Control Center with Auto-Detect Notify/Explorer toolbar, iTunes Sync tab & segmented GDI Storage Capacity Bar running natively on Windows XP (x86 Subsystem 5.01)</em></sub>
</div>

---

## Downloads

Prebuilt, SHA-256 Authenticode test-signed Windows installers and portable bundles are published on the [GitHub Releases](https://github.com/testednation/CiderBus/releases/tag/v1.4.0) page:

| Package | Target OS | Contents | Download |
| :--- | :--- | :--- | :--- |
| **XP & Legacy Installer** | Windows XP SP3 – Windows 11 (x86/x64) | Inno Setup 5.6.1, `usbaapl_oss.sys`, `CiderBusShell.dll` v3 + AutoPlay, `CiderBusGUI.exe` (+ optional Tray Auto-Start), `idevice-usbmuxd.exe`, `idevice_driver.dll` | [CiderBus-1.4.0-xp-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.4.0-xp-x86-x64-setup.exe) |
| **Modern Installer** | Windows 7 – Windows 11 (x86/x64) | Inno Setup 6.2.2, full x86/x64 stack + Explorer Shell v3 + AutoPlay + optional Login Tray Agent & Windows Service | [CiderBus-1.4.0-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.4.0-x86-x64-setup.exe) |
| **Release Bundle (ZIP)** | Windows XP SP3 – Windows 11 (x86/x64) | Portable x86 & x64 binaries, drivers, INFs, installers, icons, and test CA cert | [CiderBus-1.4.0-release-bundle.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.4.0-release-bundle.zip) |
| **Source Archive (ZIP)** | Windows / Linux / macOS | Complete C11 / C++20 source tree, tests, bindings, and build scripts | [CiderBus-1.4.0-source.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.4.0-source.zip) |

---

## What's New in v1.4.0

### 1. Plug-In Auto-Detect, Native Notifications & Auto-Open Windows Explorer
- **Instant USB Detection (`WM_DEVICECHANGE` + `HotplugMonitor`)**: The moment an iPhone, iPad, or iPod is plugged in, CiderBus automatically queries Lockdown (device name, model, iOS version), battery percentage, and storage capacity.
- **Native Windows Notifications (`NIF_INFO` / `NIIF_INFO`)**: Displays a native Windows Tray Balloon on XP–Win 7 and a modern Action Center Toast on Windows 10/11 (clicking the notification opens the device in Windows Explorer!).
- **Automatic Windows Explorer Launch & AutoPlay Handler**: Automatically opens Windows Explorer straight into **My Computer / This PC → CiderBus Apple Devices** (`::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\::{C1DE8B05-1200-4A77-9E41-55A8B3C50001}`), backed by Windows AutoPlay handler registration (`CiderBusOpenExplorerHandler`) and persisted `HKCU\Software\CiderBus` toggles (`AutoNotify`, `AutoOpenExplorer`).
- **Background Tray Agent (`--tray`)**: Both Inno Setup installers include an optional **Start CiderBus Tray Agent on Windows login** task (`CiderBusGUI.exe --tray`) so plug-in detection works seamlessly even when the window is closed.
- **Explorer Shell v3 Virtual Folders**: Exposes `Photos (DCIM)`, `Music & Media`, `Ringtones`, `App Documents (HouseArrest)`, `Crash Logs`, and `Device Info.txt` directly inside Windows Explorer with two-way Drag & Drop and live DCIM thumbnails.

### 2. Full 1:1 iTunes Feature Parity
- **Media, Playlists, Ringtones, Books & Camera Roll Sync ([`media_sync.cpp`](src/protocol/media_sync.cpp))**: Sync/export/remove music & video tracks, create playlists, generate clean-room binary **iTunesDB (`mhbd`/`mhsd`/`mhlt`/`mhit`/`mhlp`/`mhyp`)** catalogs, sync `.m4r` ringtones and `.epub`/`.pdf` books, import Camera Roll (`/DCIM`), and push photo albums.
- **Iconic iTunes Storage Capacity Bar**: Pure Win32 GDI owner-drawn segmented storage bar in `CiderBusGUI.exe` breaking down **Audio**, **Photos**, **Apps**, **Books**, **Other**, and **Free** space in real time.
- **Contacts, Calendars & Notes via MobileSync ([`itunes_admin.cpp`](src/protocol/itunes_admin.cpp))**: Clean-room `com.apple.mobilesync` client exporting Contacts to standard **vCard (`.vcf`)**, Calendars to **iCalendar (`.ics`)**, and Notes to **JSON**.
- **Device Administration & Activation ([`itunes_admin.cpp`](src/protocol/itunes_admin.cpp))**: Rename device (`Lockdown SetValue DeviceName`), toggle **Wi-Fi Sync** (`com.apple.mobile.wireless_lockdown`), toggle **Encrypted Local Backups** (`com.apple.mobile.backup`), and check/trigger device activation.
- **IPSW Firmware Inspector, Update Checker & Update/Restore Orchestrator ([`ipsw_restore.cpp`](src/protocol/ipsw_restore.cpp))**: Pure-C++ ZIP `.ipsw` & `BuildManifest.plist` parser, iOS update availability checker, and full Normal → Recovery (iBoot) / DFU (SecureROM) update (preserve user data) or clean restore orchestration.

---

## 1:1 iTunes Feature Parity Matrix

| iTunes Capability | CiderBus v1.4.0 Implementation | GUI | CLI | Explorer Shell |
| :--- | :--- | :---: | :---: | :---: |
| **Apple USB Driver & USBMux Service** | `usbaapl_oss.sys` (XP–Win 11) + `MuxDaemon` (:27015 / Unix) + Coexistence Wizard | ✅ | ✅ | ✅ |
| **Auto-Detect + Notify + Open Explorer** | `WM_DEVICECHANGE` + `HotplugMonitor` + `NIF_INFO` + AutoPlay + `--tray` | ✅ | ✅ (`watch --notify --open-explorer`) | ✅ |
| **Device Summary, Pairing & Activation** | Lockdown + Native TLS/X.509 (`OpenSSL` / Win32 Schannel) + `activate` | ✅ | ✅ | ✅ (`Device Info.txt`) |
| **Storage Capacity Breakdown Bar** | `MediaSyncClient::get_storage_breakdown` + Owner-drawn GDI segmented bar | ✅ | ✅ (`storage`) | — |
| **Music, Videos & Playlists (iTunesDB)** | `MediaSyncClient` + binary `mhbd`/`mhsd`/`mhlt`/`mhit`/`mhlp`/`mhyp` writer | ✅ | ✅ (`media`) | ✅ (`Music & Media`) |
| **Ringtones (`.m4r`) & Books (`.epub`/`.pdf`)** | `sync_ringtone`, `list_ringtones`, `sync_book`, `list_books` | ✅ | ✅ (`ringtones`, `books`) | ✅ (`Ringtones`) |
| **Photos / Camera Roll Import & Sync** | `import_camera_roll` (`/DCIM`), `sync_photo_album`, Explorer DCIM Thumbnails | ✅ | ✅ (`photos`) | ✅ (`Photos (DCIM)`) |
| **Contacts, Calendars & Notes Sync** | `MobileSyncClient` (`com.apple.mobilesync`) → `.vcf`, `.ics`, JSON | ✅ | ✅ (`contacts`, `calendars`, `notes`) | — |
| **Local & Encrypted Backups / Restore** | `MobileBackup2Client` (full/incremental, offline inspect/extract) + `backup-encrypt` | ✅ | ✅ (`backup`, `restore`, `backup-encrypt`) | — |
| **Device Rename & Wi-Fi Sync** | `Lockdown SetValue DeviceName` + `wifi-sync` + RFC 6762 mDNS `wifi-scan` | ✅ | ✅ (`rename`, `wifi-sync`, `wifi-scan`) | — |
| **Apps, IPA Sideloading & File Sharing** | `InstallProxyClient` (list/install/uninstall/CSV/JSON) + `HouseArrestClient` | ✅ | ✅ (`apps`, `ipa-install`, `app-files`) | ✅ (`App Documents`) |
| **iOS Update Check & IPSW Update/Restore** | `IpswRestoreManager` (ZIP `BuildManifest.plist` + Normal/Recovery/DFU) | ✅ | ✅ (`ipsw-inspect`, `check-update`, `restore-ipsw`) | — |
| **Recovery (iBoot) & DFU (SecureROM)** | `RecoveryClient` (`getenv`/commands/bulk upload) + `DfuClient` (USB DFU 1.1) | ✅ | ✅ (`recovery*`, `dfu*`) | — |
| **Developer & Diagnostics Suite** | Syslog, Battery GasGauge, Screenshots, Crash ZIPs, DDI, Procs, Profiles, GPS, PCAP | ✅ | ✅ | ✅ (`Crash Logs`) |

---

## Architecture

```mermaid
flowchart TB
    subgraph Apps["User Interfaces, Auto-Detect & Language Bindings"]
        GUI["CiderBusGUI.exe<br/>(7-Tab Control Center, Auto-Detect Notify/Explorer, iTunes Capacity Bar, --tray)"]
        SHELL["CiderBusShell.dll v3<br/>(Explorer Namespace + AutoPlay: Photos, Music, Ringtones, App Docs, Crash Logs)"]
        CLI["idevice-usbmuxd<br/>(Full iTunes Parity CLI, --json, Completions & Windows Service)"]
        BIND["C11 / C++20 / Python / Rust / C# / Go<br/>(idevice_driver.dll / libidevice_driver)"]
    end

    subgraph Services["Apple Device & 1:1 iTunes Parity Protocol Suite"]
        LD["Lockdown + Native TLS & Admin<br/>(X.509 Pair, Rename, Wi-Fi Sync, Encrypt Backup, Activate)"]
        MEDIA["MediaSync & MobileSync<br/>(iTunesDB mhbd/mhit, Ringtones, Books, Photos, .vcf/.ics/Notes)"]
        IPSW["IPSW Restore, Recovery & DFU<br/>(BuildManifest ZIP, Update Check, iBoot & SecureROM)"]
        BKP["MobileBackup2, AFC, InstallProxy & HouseArrest"]
        DEV["Screenshotr, CrashReports, Syslog, Diagnostics, DDI, Procs, Profiles & GPS"]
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
    LD & MEDIA & BKP & DEV --> USBMUX
    DAEMON --> USBMUX
    USBMUX & IPSW --> Transport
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

# 1:1 iTunes Media, Ringtones, Books, Camera Roll & Capacity Breakdown
idevice-usbmuxd --json storage 1
idevice-usbmuxd media sync 1 ./song.m4a "Track Title" "Artist Name"
idevice-usbmuxd --json media list 1
idevice-usbmuxd media playlist 1 "Favorites" 1000
idevice-usbmuxd ringtones sync 1 ./chime.m4r
idevice-usbmuxd books sync 1 ./manual.epub
idevice-usbmuxd photos import 1 ./CameraRoll

# Contacts (.vcf), Calendars (.ics) & Notes via com.apple.mobilesync
idevice-usbmuxd contacts 1 ./contacts.vcf
idevice-usbmuxd calendars 1 ./calendars.ics
idevice-usbmuxd notes 1 ./notes.json

# Device Administration, Wi-Fi Sync, Encrypted Backups & IPSW Firmware Update/Restore
idevice-usbmuxd --json admin-status 1
idevice-usbmuxd rename 1 "My iPhone"
idevice-usbmuxd wifi-sync 1 on
idevice-usbmuxd backup-encrypt 1 on mypassword
idevice-usbmuxd activate 1 on
idevice-usbmuxd --json check-update 1
idevice-usbmuxd --json ipsw-inspect ./iPhone_Restore.ipsw
idevice-usbmuxd restore-ipsw 1 ./iPhone_Restore.ipsw          # add --erase for clean restore

# Backup2, AFC, Apps, Diagnostics, Dev Tools, Proxy, Daemon & Windows Integration
idevice-usbmuxd backup 1 ./backups --incremental
idevice-usbmuxd afc ls 1 /DCIM/100APPLE
idevice-usbmuxd ipa-install 1 ./MyApp.ipa
idevice-usbmuxd screenshot 1 ./screen.png
idevice-usbmuxd crashes-zip 1 ./crashes.zip
idevice-usbmuxd diagnostics 1 battery
idevice-usbmuxd proxy 1 2222:22
idevice-usbmuxd daemon 27015
idevice-usbmuxd.exe shell-register         # Windows Explorer Shell v3 + AutoPlay
CiderBusGUI.exe --tray                     # Background auto-detect tray agent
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
# Native Linux build + full 11-suite CTest run (links OpenSSL & libusb-1.0 when present)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Full multi-architecture build (Linux + Windows XP SP3+ x86 & x64: GUI, Shell v3 DLL, CLI, DLL, WDM .sys)
./scripts/build_all.sh

# Also compile both SHA-256 test-signed Inno Setup installers (XP 5.6.1 & Modern 6.2.2)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```

---

## Verification & Compatibility

- **Windows XP SP3 Guarantee**: Every x86 (`Subsystem 5.01`) and x64 (`Subsystem 5.02`) binary is PE/IAT audited (`objdump -p`) for **zero Vista+ static imports** (Tray Balloon/Toast uses XP-native `NIF_INFO`, and High-DPI, DWM Dark Mode, `CancelIoEx`, and `winusb.dll` are all dynamically probed via `GetProcAddress`).
- **Automated Test Suite**:
  - **Linux Release & ASan/UBSan**: **11/11 CTest suites passed** (including `test_v14_features` verifying MediaSync + binary `mhbd`/`mhit` iTunesDB, IPSW ZIP manifest + Normal/Recovery/DFU restore, Lockdown `SetValue` rename/Wi-Fi Sync/Backup Encryption/Activation, and MobileSync `.vcf`/`.ics`/Notes with zero leaks or UB).
  - **Windows XP (`wine --winxp`) x86 & x64**: **22/22 tests passed** (including `test_shell_namespace.exe` verifying `Music & Media`, `Ringtones`, `IDataObject`, `IDropTarget`, `IExtractImage` thumbnails, AutoPlay registration, and `DllCanUnloadNow() == S_OK`).

---

## Clean-Room & License

CiderBus is an independent clean-room open-source implementation licensed under the **MIT License** ([`installer/LICENSE.txt`](installer/LICENSE.txt)). *Apple, iPhone, iPad, iPod, and iTunes are trademarks of Apple Inc.; CiderBus is not affiliated with or endorsed by Apple Inc.*

**Mirrors:** [GitHub](https://github.com/testednation/CiderBus) · [GitLab](https://gitlab.com/ibay770/ciderbus) · [GitFlic](https://gitflic.ru/project/ibay770/ciderbus)
