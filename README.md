# CiderBus v1.1.1

A clean-room **C11 / C++20** open-source implementation of the Apple Mobile Device USB driver (`usbaapl`) and `usbmux` stack shipped with iTunes — supporting **Windows XP SP3 (x86/x64) through Windows 11**, plus **Linux & macOS**.

![CiderBus Control Center GUI (Windows XP+)](dist/installer/ciderbus_gui_xp_screenshot.png)

## What's New in v1.1.1

1. **USBMux USB Bulk Frame Reassembly & `PROTO_SETUP (8)`**:
   - Persistent `rx_accum_` cross-transfer reassembly across arbitrary USB bulk IN fragments, iOS 16–18 `PROTO_SETUP` (`8`) handling, and signed modular 32-bit TCP sequence/window arithmetic.
2. **WDM Kernel Driver Hardening (`usbaapl_oss.sys`)**:
   - Automatic Zero-Length Packet (ZLP) follow-up URB on Bulk OUT multiples of `wMaxPacketSize`, real synchronous URB & EP0 control transfer timeouts (`KeWaitForSingleObject` + `IoCancelIrp`), and `IRP_MJ_CLEANUP` (`URB_FUNCTION_ABORT_PIPE`) on handle close.
3. **Dynamic Worker Thread Reaping**:
   - `MuxDaemon` and `PortProxy` track and reap detached client workers immediately on disconnect and unblock all active sockets cleanly on `stop()`.
4. **Non-Blocking Win32 GUI, Progress Bar, Custom Icon & `VS_VERSION_INFO`**:
   - Background USB worker thread keeps `CiderBusGUI.exe` responsive during Lockdown/Recovery/DFU transfers with a live Win32 `PROGRESS_CLASSA` bar, custom multi-size CiderBus `.ico` (window, tray, installers), and embedded `VS_VERSION_INFO` resources in GUI, CLI, DLL, and `.sys`.
5. **Recursive XML & Binary (`bplist00`) Plist Engine**:
   - Full clean-room DOM parser & serializer (`src/protocol/plist.hpp/.cpp`) with XML entity escaping, Base64 `<data>`, and `bplist00` binary plist support wired into `LockdownClient` and `MuxDaemon`.
6. **POSIX Unix Domain Socket (`/var/run/usbmuxd`)**:
   - `MuxDaemon::start_unix()` and `idevice-usbmuxd daemon --unix /var/run/usbmuxd` for drop-in `libimobiledevice` compatibility on Linux/macOS.

## Core Capabilities

- **Native Win32 GUI & System Tray (`CiderBusGUI.exe`)**: Exposes every CLI option visually (`Subsystem 5.1` x86 / `5.2` x64 — runs natively from **Windows XP SP3** to **Windows 11**).
- **Lockdown, Port Proxy & Wireshark `.pcap`**: `LockdownClient` (`port 62078`), drop-in `iproxy` (`PortProxy`), and `LINKTYPE_RAW` `.pcap` packet capture (`PcapWriter`).
- **Real-Time Hotplug & `usbmuxd` `Listen` Streaming**: `HotplugMonitor` pushes live `Attached` / `Detached` events over binary and XML plist `Listen` streams.
- **Windows Kernel Drivers (`driver/windows/`)**: Compiled **WDM** `usbaapl_oss.sys` (`5.01` x86 & `5.02` x64, `WDM_DRIVER`, SHA-256 test-signed) + XP/Modern INFs, plus a complete **WDK KMDF** project (`Win32`/`x64`/`ARM64`).
- **CI/CD & Language Bindings (`bindings/`)**: GitHub Actions ([.github/workflows/ci.yml](.github/workflows/ci.yml)) + **Python** (`ctypes`), **Rust**, **C#/.NET** (`P/Invoke`), and **Go** (`cgo`) bindings.

## CLI Reference

```bash
# Enumerate connected Apple USB devices (add --mock to try built-in simulator)
idevice-usbmuxd list
idevice-usbmuxd watch

# Query Lockdown device info & mode switching
idevice-usbmuxd info 1
idevice-usbmuxd enter-recovery 1
idevice-usbmuxd exit-recovery 2

# Built-in USB port forwarder (iproxy) + optional Wireshark PCAP capture
idevice-usbmuxd --pcap capture.pcap proxy 1 2222:22

# Start local usbmuxd-compatible TCP server or POSIX Unix domain socket
idevice-usbmuxd --pcap mux.pcap daemon 27015
idevice-usbmuxd daemon --unix /var/run/usbmuxd   # Linux / macOS

# Recovery (iBoot) & DFU (SecureROM) operations
idevice-usbmuxd recovery 2 "setenv auto-boot true"
idevice-usbmuxd recovery-getenv 2 build-version
idevice-usbmuxd recovery-upload 2 iBEC.img4
idevice-usbmuxd dfu-status 3
idevice-usbmuxd dfu-send 3 iBSS.img4
idevice-usbmuxd dfu-abort 3

# Windows Service Control Manager (Administrator)
idevice-usbmuxd.exe install-service
sc start AppleMobileDeviceOSS
```

## Building & Testing

```bash
# Build native Linux + Windows XP+ x86/x64 (GUI, CLI, DLL, WDM .sys) + Authenticode test-signing
./scripts/build_all.sh

# Also compile both Inno Setup installers (XP 5.6.1 & Modern 6.x)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```
