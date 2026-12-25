<div align="center">

<img src="resources/ciderbus_icon.png" alt="CiderBus Icon" width="164" height="164" />

# CiderBus

**Open-Source Apple Mobile Device USB Driver, USBMux Stack & Windows Explorer Shell Extension v2**

[![Version](https://img.shields.io/badge/version-1.3.0-c85a17?style=flat-square)](https://github.com/testednation/CiderBus/releases/tag/v1.3.0)
[![Windows](https://img.shields.io/badge/Windows-XP%20SP3%20%E2%80%93%2011%20(x86%2Fx64)-0078D6?style=flat-square&logo=windows)](https://github.com/testednation/CiderBus/releases/tag/v1.3.0)
[![POSIX](https://img.shields.io/badge/Linux%20%26%20macOS-C11%20%2F%20C%2B%2B20-2E7D32?style=flat-square)](https://github.com/testednation/CiderBus)
[![CI](https://img.shields.io/github/actions/workflow/status/testednation/CiderBus/ci.yml?style=flat-square&label=CI)](.github/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](installer/LICENSE.txt)

*A clean-room C11 / C++20 replacement for the iTunes Apple Mobile Device Driver (`usbaapl.sys` / `usbaapl64.sys`) and `AppleMobileDeviceService` — now with **native TLS/X.509 Lockdown pairing**, **MobileBackup2 local backup & restore**, **Windows Explorer Shell v2** (two-way Drag & Drop, DCIM Photo Thumbnails, Virtual Folders), **zero-conflict driver coexistence**, **IPA sideloading & App File Sharing**, **Live Screenshots & Crash Log ZIPs**, **Wi-Fi Sync mDNS**, **Developer Disk Image Mounter**, **GPS Simulator**, **universal `--json` CLI**, and a **6-tab Win32 Control Center** with runtime **High-DPI & Dark Mode** supporting **Windows XP SP3 through Windows 11**, plus **Linux & macOS**.*

[Downloads](#downloads) · [What's New in v1.3.0](#whats-new-in-v130) · [Architecture](#architecture) · [CLI Reference](#cli-reference) · [Bindings](#language-bindings) · [Building](#building-from-source)

</div>

---

<div align="center">
  <img src="dist/installer/ciderbus_gui_xp_screenshot.png" alt="CiderBus v1.3.0 6-Tab Control Center GUI on Windows XP" width="840" />
  <br />
  <sub><em>CiderBus v1.3.0 6-tab Win32 Control Center running natively on Windows XP (x86 Subsystem 5.01)</em></sub>
</div>

---

## Downloads

Prebuilt, SHA-256 Authenticode test-signed Windows installers and portable bundles are published on the [GitHub Releases](https://github.com/testednation/CiderBus/releases/tag/v1.3.0) page:

| Package | Target OS | Contents | Download |
| :--- | :--- | :--- | :--- |
| **XP & Legacy Installer** | Windows XP SP3 – Windows 11 (x86/x64) | Inno Setup 5.6.1, `usbaapl_oss.sys`, `CiderBusShell.dll` v2, `CiderBusGUI.exe`, `idevice-usbmuxd.exe`, `idevice_driver.dll` | [CiderBus-1.3.0-xp-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.3.0-xp-x86-x64-setup.exe) |
| **Modern Installer** | Windows 7 – Windows 11 (x86/x64) | Inno Setup 6.2.2, full x86/x64 stack + Explorer Shell v2 + optional Windows Service | [CiderBus-1.3.0-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.3.0-x86-x64-setup.exe) |
| **Release Bundle (ZIP)** | Windows XP SP3 – Windows 11 (x86/x64) | Portable x86 & x64 binaries, drivers, INFs, installers, icons, and test CA cert | [CiderBus-1.3.0-release-bundle.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.3.0-release-bundle.zip) |
| **Source Archive (ZIP)** | Windows / Linux / macOS | Complete C11 / C++20 source tree, tests, bindings, and build scripts | [CiderBus-1.3.0-source.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.3.0-source.zip) |

---

## What's New in v1.3.0

### 1. Real-Hardware TLS, Backup2 & Driver Coexistence
- **Native TLS Lockdown & X.509 Pairing ([`tls_session.cpp`](src/protocol/tls_session.cpp))**: Generates genuine X.509 `RootCertificate`, `HostCertificate`, and `DeviceCertificate` PEMs and upgrades `StartSession` over USBMux using **OpenSSL** on Linux/macOS and **XP-native CryptoAPI + Schannel SSPI** (`crypt32.dll`/`secur32.dll`, zero Vista+ imports) on Windows.
- **Local Backup & Restore ([`mobilebackup2.cpp`](src/protocol/mobilebackup2.cpp))**: Clean-room `com.apple.mobilebackup2` client supporting full & incremental local snapshots (`Info.plist`, `Manifest.plist`, `Status.plist`), restore, offline inspection (`backup-info`), and single-file extraction (`backup-extract`).
- **Zero-Conflict Windows Driver Coexistence ([`win_ioctl_transport.cpp`](src/transport/win_ioctl_transport.cpp))**: Automatically coexists across CiderBus `usbaapl_oss.sys`, Apple's stock `usbaapl.sys`/`usbaapl64.sys`, and runtime-loaded `winusb.dll` (via `LoadLibraryA`/`GetProcAddress`), with a built-in **Driver Wizard** (`driver-diag`).

### 2. Windows Explorer Shell Namespace Extension v2 ([`ciderbus_shell.cpp`](src/shell/ciderbus_shell.cpp))
- **Two-Way Drag-and-Drop (`IDropTarget` + `IDataObject`)**: Drag files *out* of **My Computer → CiderBus Apple Devices** onto Desktop/folders via `CF_HDROP`, and drag files *in* to upload via AFC with XP-native `IProgressDialog`.
- **Explorer Photo Thumbnails (`IExtractImage`)**: Native 32-bit DIB `HBITMAP` thumbnail previews for `/DCIM` images right inside Windows Explorer.
- **Virtual Device Sub-Folders**: Exposes `Photos (DCIM)`, `App Documents (HouseArrest)`, `Crash Logs`, and `Device Info.txt` directly under each iDevice alongside raw AFC storage, plus `SetNameOf` rename, Upload, New Folder, and Delete context-menu verbs.

### 3. App Management, Media, Crash Logs & Wi-Fi Sync
- **IPA Install / Uninstall / Archive & HouseArrest File Sharing ([`install_proxy.cpp`](src/protocol/install_proxy.cpp), [`house_arrest.cpp`](src/protocol/house_arrest.cpp))**: Stage & install `.ipa` packages, uninstall/archive apps, and browse per-app Documents folders (`VendDocuments`/`VendContainer`).
- **Live Screenshots & Crash Log ZIP Bundles ([`screenshotr.cpp`](src/protocol/screenshotr.cpp), [`crash_report.cpp`](src/protocol/crash_report.cpp))**: One-click PNG screenshot capture (`com.apple.mobile.screenshotr`) and filtered `.ips`/`.crash` collection into a pure-C++ stored-ZIP archive (zero external zip deps).
- **Wi-Fi / LAN Sync Discovery ([`mdns_discovery.cpp`](src/daemon/mdns_discovery.cpp))**: Clean-room RFC 6762 mDNS scanner (`224.0.0.251:5353`, `_apple-mobdev2._tcp.local.`) for paired LAN iOS devices.

### 4. Developer Toolkit, `--json` Scripting & Modern Win32 Polish
- **Developer Disk Image Mounter & Process Inspector ([`dev_tools.cpp`](src/protocol/dev_tools.cpp))**: `LookupImage`/`ReceiveBytes`/`MountImage`/`UnmountImage` (`mobile_image_mounter`) plus running process inspection, app launch, and process kill.
- **Profile Manager & GPS Simulator ([`profiles_and_gps.cpp`](src/protocol/profiles_and_gps.cpp))**: List/install/remove `.mobileprovision` & `.mobileconfig` profiles (`misagent`/`MCInstall`) and simulate/clear GPS coordinates (`com.apple.dt.simulatelocation`).
- **Universal `--json`, Shell Completions & Runtime High-DPI / Dark Mode**: Machine-readable `--json` output across CLI commands, `completions bash|zsh|powershell`, and runtime-detected Per-Monitor High-DPI + Windows 10/11 Dark Mode toggle in the 6-tab Win32 GUI (zero Vista+ static imports!).

---

## Architecture

```mermaid
flowchart TB
    subgraph Apps["User Interfaces & Language Bindings"]
        GUI["CiderBusGUI.exe<br/>(6-Tab Win32 Control Center + DPI / Dark Mode)"]
        SHELL["CiderBusShell.dll v2<br/>(Explorer Namespace: DnD, Thumbnails, Virtual Folders)"]
        CLI["idevice-usbmuxd<br/>(CLI, --json, Completions & Windows Service)"]
        BIND["C11 / C++20 / Python / Rust / C# / Go<br/>(idevice_driver.dll / libidevice_driver)"]
    end

    subgraph Services["Apple Device Protocol Suite"]
        LD["Lockdown + Native TLS<br/>(OpenSSL / Win32 Schannel & X.509)"]
        BKP["MobileBackup2 & AFC<br/>(Backup/Restore + File Conduit)"]
        APP["InstallProxy & HouseArrest<br/>(IPA Sideload + App Documents)"]
        MED["Screenshotr, CrashReports & Syslog<br/>(PNG Capture, ZIP Logs, Diagnostics)"]
        DEV["ImageMounter, Procs, Profiles & GPS<br/>(Dev Disk Images, misagent, Location)"]
        REC["Recovery (iBoot) & DFU (SecureROM)"]
    end

    subgraph Mux["Core Multiplexer, Discovery & Plist"]
        DAEMON["MuxDaemon, PortProxy & mDNS Wi-Fi Sync<br/>(TCP :27015 / Unix Socket / PairRecord Store / PCAP)"]
        USBMUX["USBMux v1/v2 Framing & XML/bplist00 Plist Engine"]
    end

    subgraph Transport["Pluggable Transports"]
        WIN["Windows Coexistence Transport<br/>(usbaapl_oss.sys / Apple usbaapl / runtime WinUSB)"]
        LIBUSB["libusb-1.0 Transport (Linux / macOS)"]
        MOCK["MockUsbTransport (--mock Full Simulator)"]
    end

    GUI & SHELL & CLI & BIND --> Services
    GUI & CLI --> DAEMON
    LD & BKP & APP & MED & DEV --> USBMUX
    DAEMON --> USBMUX
    USBMUX & REC --> Transport
```

---

## CLI Reference

Every command supports `--mock` (full simulated Normal/Recovery/DFU iDevice), `--json` (machine-readable output), and `--pcap <file.pcap>` (Wireshark USB/USBMux capture).

```bash
# Discovery, Driver Coexistence & Wi-Fi Sync
idevice-usbmuxd --json list
idevice-usbmuxd watch
idevice-usbmuxd wifi-scan
idevice-usbmuxd driver-diag

# Lockdown Info, X.509/TLS Pairing & Mode Switching
idevice-usbmuxd --json info 1
idevice-usbmuxd pair 1
idevice-usbmuxd unpair 1
idevice-usbmuxd enter-recovery 1
idevice-usbmuxd exit-recovery 2

# Local Device Backup, Offline Browser & Restore (com.apple.mobilebackup2)
idevice-usbmuxd backup 1 ./backups --incremental
idevice-usbmuxd --json backup-info ./backups/<udid>
idevice-usbmuxd backup-extract ./backups/<udid> Documents/Notes.txt ./notes.txt
idevice-usbmuxd restore 1 ./backups

# AFC Storage, App File Sharing (HouseArrest) & IPA Management
idevice-usbmuxd afc ls 1 /DCIM/100APPLE
idevice-usbmuxd afc get 1 /Downloads/CiderBus_Welcome.txt ./welcome.txt
idevice-usbmuxd afc put 1 ./notes.txt /Downloads/notes.txt
idevice-usbmuxd app-files 1 com.ciderbus.companion /
idevice-usbmuxd apps 1 User json
idevice-usbmuxd ipa-install 1 ./MyApp.ipa
idevice-usbmuxd app-uninstall 1 com.example.myapp

# Screenshots, Crash Reports, Syslog & Battery Diagnostics
idevice-usbmuxd screenshot 1 ./screen.png
idevice-usbmuxd crashes 1
idevice-usbmuxd crashes-zip 1 ./crashes.zip
idevice-usbmuxd syslog 1 --filter SpringBoard
idevice-usbmuxd diagnostics 1 battery      # also: restart, sleep, shutdown

# Developer Toolkit (DDI, Processes, Profiles & GPS Simulation)
idevice-usbmuxd ddi mount 1 DeveloperDiskImage.dmg DeveloperDiskImage.dmg.signature
idevice-usbmuxd --json procs 1
idevice-usbmuxd launch 1 com.ciderbus.companion
idevice-usbmuxd kill 1 500
idevice-usbmuxd profiles list 1
idevice-usbmuxd gps 1 37.3349 -122.0090
idevice-usbmuxd gps-clear 1

# USBMux Daemon, TCP Port Proxy, Recovery/DFU & Shell Completions
idevice-usbmuxd --pcap capture.pcap proxy 1 2222:22
idevice-usbmuxd daemon 27015               # or: daemon --unix /var/run/usbmuxd
idevice-usbmuxd completions bash           # also: zsh, powershell
idevice-usbmuxd.exe shell-register         # Windows Explorer Shell Namespace v2
idevice-usbmuxd.exe install-service        # Windows SCM Service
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
# Native Linux build + full 10-suite CTest run (links OpenSSL & libusb-1.0 when present)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# Full multi-architecture build (Linux + Windows XP SP3+ x86 & x64: GUI, Shell v2 DLL, CLI, DLL, WDM .sys)
./scripts/build_all.sh

# Also compile both SHA-256 test-signed Inno Setup installers (XP 5.6.1 & Modern 6.2.2)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```

---

## Verification & Compatibility

- **Windows XP SP3 Guarantee**: Every x86 (`Subsystem 5.01`) and x64 (`Subsystem 5.02`) binary is PE/IAT audited (`objdump -p`) for **zero Vista+ static imports** (High-DPI, DWM Dark Mode, `CancelIoEx`, and `winusb.dll` are all dynamically probed via `GetProcAddress`).
- **Automated Test Suite**:
  - **Linux Release & ASan/UBSan**: **10/10 CTest suites passed** (including `test_v13_features` exercising all 12 new v1.3.0 modules with zero leaks/UB).
  - **Windows XP (`wine --winxp`) x86 & x64**: **20/20 tests passed** (including `test_shell_namespace.exe` verifying `IDataObject`, `IDropTarget`, `IExtractImage` thumbnails, Virtual Folders, and `DllCanUnloadNow() == S_OK`).

---

## Clean-Room & License

CiderBus is an independent clean-room open-source implementation licensed under the **MIT License** ([`installer/LICENSE.txt`](installer/LICENSE.txt)). *Apple, iPhone, iPad, iPod, and iTunes are trademarks of Apple Inc.; CiderBus is not affiliated with or endorsed by Apple Inc.*

**Mirrors:** [GitHub](https://github.com/testednation/CiderBus) · [GitLab](https://gitlab.com/ibay770/ciderbus) · [GitFlic](https://gitflic.ru/project/ibay770/ciderbus)
