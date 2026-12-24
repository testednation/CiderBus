<div align="center">

<img src="resources/ciderbus_icon.png" alt="CiderBus Icon" width="160" height="160" />

# CiderBus

**Open-Source Apple Mobile Device USB Driver, USBMux Stack & Windows Explorer Shell Extension**

[![Version](https://img.shields.io/badge/version-1.2.0-c85a17?style=flat-square)](https://github.com/testednation/CiderBus/releases/tag/v1.2.0)
[![Windows](https://img.shields.io/badge/Windows-XP%20SP3%20%E2%80%93%2011%20(x86%2Fx64)-0078D6?style=flat-square&logo=windows)](https://github.com/testednation/CiderBus/releases/tag/v1.2.0)
[![POSIX](https://img.shields.io/badge/Linux%20%26%20macOS-C11%20%2F%20C%2B%2B20-2E7D32?style=flat-square)](https://github.com/testednation/CiderBus)
[![CI](https://img.shields.io/github/actions/workflow/status/testednation/CiderBus/ci.yml?style=flat-square&label=CI)](.github/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue?style=flat-square)](installer/LICENSE.txt)

*A clean-room C11 / C++20 replacement for the iTunes Apple Mobile Device Driver (`usbaapl.sys` / `usbaapl64.sys`) and `AppleMobileDeviceService` — featuring native Windows Explorer integration, AFC file browsing, live syslog, diagnostics, Lockdown pairing, Recovery/DFU tools, and a zero-dependency Win32 Control Center that runs from **Windows XP SP3** all the way to **Windows 11**, plus **Linux & macOS**.*

[Download v1.2.0](#-downloads) · [Features](#-features) · [Architecture](#-architecture) · [CLI Reference](#-cli-reference) · [Bindings](#-language-bindings) · [Building](#-building-from-source)

</div>

---

<div align="center">
  <img src="dist/installer/ciderbus_gui_xp_screenshot.png" alt="CiderBus v1.2.0 Tabbed Control Center GUI on Windows XP" width="840" />
  <br />
  <sub><em>CiderBus v1.2.0 5-tab Win32 Control Center running natively on Windows XP (x86 Subsystem 5.01)</em></sub>
</div>

---

## Downloads

Prebuilt, SHA-256 Authenticode test-signed Windows installers and portable bundles are published on the [GitHub Releases](https://github.com/testednation/CiderBus/releases/tag/v1.2.0) page:

| Package | Target OS | Contents | Download |
| :--- | :--- | :--- | :--- |
| **XP & Legacy Installer** | Windows XP SP3 – Windows 11 (x86/x64) | Inno Setup 5.6.1, `usbaapl_oss.sys`, `CiderBusShell.dll`, `CiderBusGUI.exe`, `idevice-usbmuxd.exe`, `idevice_driver.dll` | [CiderBus-1.2.0-xp-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.2.0-xp-x86-x64-setup.exe) |
| **Modern Installer** | Windows 7 – Windows 11 (x86/x64) | Inno Setup 6.2.2, full x86/x64 stack + Explorer Shell Extension + optional Windows Service | [CiderBus-1.2.0-x86-x64-setup.exe](https://github.com/testednation/CiderBus/raw/main/dist/installer/CiderBus-1.2.0-x86-x64-setup.exe) |
| **Release Bundle (ZIP)** | Windows XP SP3 – Windows 11 (x86/x64) | Portable x86 & x64 binaries, drivers, INFs, installers, and test CA certificate | [CiderBus-1.2.0-release-bundle.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.2.0-release-bundle.zip) |
| **Source Archive (ZIP)** | Windows / Linux / macOS | Complete C11 / C++20 source tree, tests, bindings, and build scripts | [CiderBus-1.2.0-source.zip](https://github.com/testednation/CiderBus/raw/main/dist/CiderBus-1.2.0-source.zip) |

---

## Features

### Windows Explorer Shell Namespace Extension (`CiderBusShell.dll`)
- Embeds **"CiderBus Apple Devices"** (`CLSID {C1DE8B05-1200-4A77-9E41-55A8B3C50001}`) directly inside **My Computer / This PC** on Windows XP SP3 through Windows 11.
- Implements native COM shell interfaces (`IShellFolder2`, `IPersistFolder2`, `IEnumIDList`, `IExtractIconA/W`, `IContextMenu`, `DllRegisterServer`/`DllUnregisterServer`) with **zero Vista+ API imports**.
- Browse connected iDevices and navigate AFC directories (`/DCIM`, `/Downloads`, `/Books`, `/Recordings`) right inside Windows Explorer, with right-click **"Save Copy from iDevice..."** and **"Open CiderBus Control Center"**.
- Supports both per-machine (`HKLM`/`HKCR`) and per-user (`HKCU`) registration via `regsvr32 CiderBusShell.dll`, `idevice-usbmuxd shell-register`, the GUI button, or the Inno Setup installer task.

### Complete Apple Device Protocol Stack
- **USBMux v1 / v2 (`usbmux_usb` & `MuxDaemon`)**: Cross-transfer bulk frame reassembly, `PROTO_SETUP (8)`, live hotplug `Listen` streaming, TCP (`127.0.0.1:27015`) & POSIX Unix domain socket (`/var/run/usbmuxd`), persistent `ReadPairRecord`/`SavePairRecord`/`DeletePairRecord` store, and Wireshark `.pcap` USB/mux capture.
- **Lockdown (`com.apple.mobile.lockdown`)**: `QueryType`, `GetValue` (including `com.apple.mobile.battery`), `Pair`, `ValidatePair`, `Unpair`, `StartSession`, `StopSession`, `StartService`, and `EnterRecovery`.
- **Apple File Conduit (`com.apple.afc`)**: Clean-room `CFA6LPAA` binary client supporting `ls`, `info`, `get` (pull), `put` (push), `mkdir`, `rename`, and `rm` with streaming progress callbacks.
- **Live iOS Syslog (`com.apple.syslog_relay`)**: Real-time NUL/newline-delimited device console streaming with keyword filtering.
- **Diagnostics & Power (`com.apple.mobile.diagnostics_relay`)**: `GasGauge` battery health telemetry (`CycleCount`, `DesignCapacity`, `MaxCapacity`, `Voltage`, `Temperature`) plus `Restart`, `Sleep`, and `Shutdown`.
- **Installed Apps (`com.apple.mobile.installation_proxy`)**: Browse `User`, `System`, or `Any` installed apps and export inventories to JSON or CSV.
- **Recovery (iBoot) & DFU (SecureROM)**: Send iBoot commands, query environment variables, upload images (`iBEC`/`iBSS`), query DFU status, send firmware payloads, and exit recovery mode.
- **Recursive Plist Engine**: Full XML and Binary (`bplist00`) property list parser and serializer.

### 5-Tab Win32 Control Center GUI (`CiderBusGUI.exe`)
- Zero-dependency native Win32 `SysTabControl32` interface compiled for **Subsystem 5.01 (x86)** and **Subsystem 5.02 (x64)** with system tray minimization, auto-hotplug watch, async worker thread, and live transfer progress bar:
  1. **Devices & Shell** — Lockdown info, Pair/Unpair, quick Battery Health, Recovery mode switching, and Explorer Shell Namespace registration/launch.
  2. **Daemon & Multi-Proxy** — Built-in `usbmuxd` daemon control, Wireshark `.pcap` toggle, and concurrent `PortProxy` (`local:device`) tunnel manager.
  3. **AFC File Browser** — Interactive directory navigation, double-click traversal, Pull/Push files, Create Folder, Delete, and Storage Info.
  4. **Syslog, Diag & Apps** — Live filtered syslog stream, battery diagnostics & power controls, and installed apps viewer with JSON/CSV export.
  5. **Recovery & DFU** — iBoot command console, `getenv`, firmware image upload, and DFU status/send/abort controls.

### Windows Kernel Drivers (`driver/windows/`)
- **Hardened WDM Driver (`driver/windows/wdm/usbaapl_wdm.c`)**: Cross-compiles cleanly with MinGW-w64 to `usbaapl_oss.sys` (x86 `5.01` & x64 `5.02`, `WDM_DRIVER`) with Bulk OUT ZLP follow-up URB, synchronous URB timeouts via `IoCancelIrp`, `IRP_MJ_CLEANUP` pipe abort, and both XP (`usbaapl_oss_xp.inf`) and Modern (`usbaapl_oss.inf`) INF packages.
- **KMDF Project (`driver/windows/`)**: Full WDK KMDF driver implementation (`driver.c`, `device.c`, `io.c`, `usbaapl_oss.vcxproj`) for Visual Studio / Windows Driver Kit builds.

---

## Architecture

```mermaid
flowchart TB
    subgraph Apps["User Interfaces & Language Bindings"]
        GUI["CiderBusGUI.exe<br/>(5-Tab Win32 Control Center)"]
        SHELL["CiderBusShell.dll<br/>(Explorer Namespace Extension)"]
        CLI["idevice-usbmuxd<br/>(CLI & Windows Service)"]
        BIND["C11 / C++20 / Python / Rust / C# / Go<br/>(idevice_driver.dll / libidevice_driver)"]
    end

    subgraph Services["High-Level Apple Device Services"]
        LD["Lockdown<br/>(Pairing, Sessions, StartService)"]
        AFC["AFC Client<br/>(com.apple.afc)"]
        SYS["Syslog Relay<br/>(com.apple.syslog_relay)"]
        DIAG["Diagnostics & Power<br/>(diagnostics_relay)"]
        INST["Installation Proxy<br/>(installation_proxy)"]
        REC["Recovery (iBoot) &<br/>DFU (SecureROM)"]
    end

    subgraph Mux["Core Multiplexer & Plist Engine"]
        DAEMON["MuxDaemon & PortProxy<br/>(TCP :27015 / Unix Socket / PairRecord Store / PCAP)"]
        USBMUX["USBMux v1/v2 Framing & Plist (XML + bplist00)"]
    end

    subgraph Transport["Pluggable USB Transports"]
        WIN["Windows IOCTL Transport<br/>(usbaapl_oss.sys WDM / KMDF)"]
        LIBUSB["libusb-1.0 Transport<br/>(Linux / macOS)"]
        MOCK["MockUsbTransport<br/>(--mock Built-in Simulator)"]
    end

    GUI & SHELL & CLI & BIND --> Services
    GUI & CLI --> DAEMON
    LD & AFC & SYS & DIAG & INST --> USBMUX
    DAEMON --> USBMUX
    USBMUX & REC --> Transport
```

---

## Installation

### Windows (XP SP3 through Windows 11)
1. Download the appropriate installer:
   - **Windows XP SP3 / Server 2003 / Vista**: `CiderBus-1.2.0-xp-x86-x64-setup.exe`
   - **Windows 7 / 8 / 10 / 11**: `CiderBus-1.2.0-x86-x64-setup.exe`
2. Run the installer. Optional tasks let you:
   - Install and register the **Windows Explorer Shell Namespace Extension** (`CiderBusShell.dll`) under **My Computer / This PC**.
   - Install `usbaapl_oss.sys` kernel driver and test certificate (`usbaapl_oss_test.cer`).
   - Register `idevice-usbmuxd` as a Windows Service and create Desktop / Start Menu shortcuts.
3. *(Optional)* To try every feature without a physical iPhone/iPad plugged in, check **Use Mock Simulator (Demo Mode)** in `CiderBusGUI.exe` (or pass `--mock` to the CLI).

### Registering Explorer Shell Extension Manually
```cmd
:: Per-machine (Administrator) or automatic per-user HKCU fallback
regsvr32 CiderBusShell.dll

:: Or via the CLI
idevice-usbmuxd.exe shell-register
idevice-usbmuxd.exe shell-unregister
```

---

## CLI Reference

Every command supports `--mock` (built-in iPhone/Recovery/DFU simulator) and `--pcap <file.pcap>` (Wireshark USB/USBMux packet capture).

```bash
# Device discovery & hotplug monitoring
idevice-usbmuxd list
idevice-usbmuxd watch

# Lockdown device info, pairing & mode transitions
idevice-usbmuxd info 1
idevice-usbmuxd pair 1
idevice-usbmuxd unpair 1
idevice-usbmuxd enter-recovery 1
idevice-usbmuxd exit-recovery 2

# Apple File Conduit (com.apple.afc)
idevice-usbmuxd afc ls 1 /DCIM/100APPLE
idevice-usbmuxd afc info 1
idevice-usbmuxd afc get 1 /Downloads/CiderBus_Welcome.txt ./welcome.txt
idevice-usbmuxd afc put 1 ./notes.txt /Downloads/notes.txt
idevice-usbmuxd afc mkdir 1 /Downloads/Backups
idevice-usbmuxd afc rm 1 /Downloads/notes.txt

# Live Syslog, Battery Diagnostics & Installed Apps
idevice-usbmuxd syslog 1 --filter SpringBoard
idevice-usbmuxd diagnostics 1 battery
idevice-usbmuxd diagnostics 1 restart      # also: sleep, shutdown
idevice-usbmuxd apps 1 User json          # Scope: Any|User|System, Format: text|json|csv

# TCP Port Forwarding (iproxy) & USBMux Daemon
idevice-usbmuxd --pcap capture.pcap proxy 1 2222:22
idevice-usbmuxd --pcap mux.pcap daemon 27015
idevice-usbmuxd daemon --unix /var/run/usbmuxd   # Linux / macOS

# Recovery (iBoot) & DFU (SecureROM)
idevice-usbmuxd recovery 2 "setenv auto-boot true"
idevice-usbmuxd recovery-getenv 2 build-version
idevice-usbmuxd recovery-upload 2 iBEC.img4
idevice-usbmuxd dfu-status 3
idevice-usbmuxd dfu-send 3 iBSS.img4
idevice-usbmuxd dfu-abort 3

# Windows Explorer Shell Namespace & Windows Service
idevice-usbmuxd.exe shell-register
idevice-usbmuxd.exe shell-unregister
idevice-usbmuxd.exe install-service
idevice-usbmuxd.exe uninstall-service
```

---

## Language Bindings

The shared library (`idevice_driver.dll` / `libidevice_driver.so`) exports a clean, ABI-stable C11 interface ([include/idevice/idevice_driver.h](include/idevice/idevice_driver.h)) with ready-to-use wrappers in [`bindings/`](bindings/):

| Language | Path | Quick Usage |
| :--- | :--- | :--- |
| **C11 / C++20** | [include/idevice/idevice_driver.h](include/idevice/idevice_driver.h), [idevice_driver.hpp](include/idevice/idevice_driver.hpp) | Link against `idevice_driver` via CMake |
| **Python (`ctypes`)** | [bindings/python/ciderbus.py](bindings/python/ciderbus.py) | `LD_LIBRARY_PATH=./build python3 bindings/python/ciderbus.py` |
| **Rust (FFI)** | [bindings/rust/src/lib.rs](bindings/rust/src/lib.rs) | `cargo build --manifest-path bindings/rust/Cargo.toml` |
| **C# / .NET (P/Invoke)** | [bindings/csharp/CiderBus.cs](bindings/csharp/CiderBus.cs) | Add `CiderBus.cs` alongside `idevice_driver.dll` |
| **Go (cgo)** | [bindings/go/ciderbus.go](bindings/go/ciderbus.go) | Import module from `bindings/go` |

---

## Building from Source

### Prerequisites
- **Linux / macOS**: CMake 3.16+, GCC 11+ or Clang 14+ (C11/C++20), `libusb-1.0-dev` (optional; builds with mock transport if absent).
- **Windows Cross-Compilation (from Linux)**: `mingw-w64` (`i686-w64-mingw32-g++`, `x86_64-w64-mingw32-g++`), `osslsigncode` (optional test-signing), and Wine + Inno Setup 5.6.1 (XP) / 6.2.2 (Modern) for `.exe` installers.
- **Native Windows**: Visual Studio / MinGW-w64 + CMake (`scripts/build_windows.ps1`).

### Build Commands
```bash
# 1. Native Linux build + full CTest suite
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure

# 2. Full multi-architecture build (Linux + Windows XP+ x86 & x64: GUI, Shell DLL, CLI, DLL, WDM .sys)
./scripts/build_all.sh

# 3. Also compile both Inno Setup installers (XP 5.6.1 & Modern 6.2.2)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```

---

## Repository Layout

```text
├── include/idevice/       # Public C11 & C++20 headers, USB IDs, Windows IOCTLs
├── src/
│   ├── api/               # High-level C++ Driver & C11 ABI implementation
│   ├── compat/            # Windows XP SP3 compatibility shims
│   ├── daemon/            # MuxDaemon, Hotplug watcher, PortProxy, CLI entrypoint
│   ├── gui/               # Native Win32 5-tab Control Center (CiderBusGUI.exe)
│   ├── protocol/          # USBMux, Plist, Lockdown, AFC, Syslog, Diagnostics, InstallProxy, Recovery, DFU, PCAP
│   ├── shell/             # Windows Explorer Shell Namespace Extension (CiderBusShell.dll)
│   └── transport/         # Windows IOCTL, libusb-1.0, and MockUsbTransport backends
├── driver/windows/        # WDM (usbaapl_oss.sys) & WDK KMDF kernel driver sources + XP/Modern INFs
├── bindings/              # Python, Rust, C#/.NET, and Go bindings
├── resources/             # Multi-res XP-compatible ciderbus.ico, ciderbus_icon.png, Win32 .rc manifests
├── installer/             # Inno Setup 5.6.1 (XP) & 6.2.2 (Modern) installer scripts + MIT LICENSE
├── scripts/               # Automated Linux/MinGW cross-build & native Windows PowerShell scripts
└── tests/                 # 9 CTest targets (C11 ABI, USBMux, Recovery/DFU, v1.1/v1.2 protocols, COM Shell)
```

---

## Verification & Compatibility

- **Windows XP SP3 Guarantee**: Every x86 (`Subsystem 5.01`) and x64 (`Subsystem 5.02`) binary is audited against its PE Import Address Table (`objdump -p`) to enforce **zero Vista+ hard imports** (no `GetTickCount64`, `RegDeleteTree`, `SHGetKnownFolderPath`, `std::filesystem`, etc.).
- **Test Coverage**:
  - **Linux Release & ASan/UBSan**: 9/9 CTest suites pass with zero leaks or undefined behavior.
  - **Windows XP (`wine --winxp`) x86 & x64**: 18/18 tests pass, including end-to-end COM tests of `CiderBusShell.dll` (`DllRegisterServer`, `IShellFolder2`, `IEnumIDList`, `IExtractIcon`, `IContextMenu`).

---

## Clean-Room & License

CiderBus is an independent clean-room open-source implementation licensed under the **MIT License** ([installer/LICENSE.txt](installer/LICENSE.txt)). *Apple, iPhone, iPad, iPod, and iTunes are trademarks of Apple Inc.; CiderBus is not affiliated with or endorsed by Apple Inc.*
