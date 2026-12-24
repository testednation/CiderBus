# CiderBus v1.2.0

A clean-room **C11 / C++20** open-source implementation of the Apple Mobile Device USB driver (`usbaapl`), `usbmux` stack, and **Windows Explorer Shell Namespace Extension** — supporting **Windows XP SP3 (x86/x64) through Windows 11**, plus **Linux & macOS**.

![CiderBus v1.2.0 Tabbed Control Center GUI (Windows XP+)](dist/installer/ciderbus_gui_xp_screenshot.png)

## What's New in v1.2.0

1. **Windows Explorer Shell Namespace Extension (`CiderBusShell.dll`)**:
   - Embeds **"CiderBus Apple Devices"** directly inside **My Computer / This PC** on Windows XP SP3 through Windows 11 (`IShellFolder2`, `IPersistFolder2`, `IEnumIDList`, `IExtractIcon`, `IContextMenu`).
   - Browse connected iDevices and navigate AFC storage (`/DCIM`, `/Downloads`, `/Books`) natively inside Windows Explorer, with right-click **"Save Copy from iDevice..."** and **"Open CiderBus Control Center"**.
   - Register/unregister via `regsvr32 CiderBusShell.dll`, `idevice-usbmuxd shell-register`, the GUI button, or the Inno Setup installer task.
2. **Lockdown Pairing, StartService & `MuxDaemon` PairRecord Store**:
   - Full `Pair`, `ValidatePair`, `Unpair`, `StartSession`, `StopSession`, `StartService`, and `com.apple.mobile.battery` domain queries in `LockdownClient`, plus `ReadPairRecord`/`SavePairRecord`/`DeletePairRecord` in `MuxDaemon`.
3. **Apple File Conduit (`com.apple.afc`) Client & GUI File Browser**:
   - Clean-room `CFA6LPAA` binary protocol supporting `ls`, `info`, `get` (pull), `put` (push), `mkdir`, `rename`, and `rm` with progress callbacks in CLI, GUI, and Windows Explorer.
4. **Live iOS Syslog Streamer (`com.apple.syslog_relay`)**:
   - Real-time console log streaming with keyword filtering in both CLI (`idevice-usbmuxd syslog`) and GUI.
5. **Diagnostics & Power Controls (`com.apple.mobile.diagnostics_relay`)**:
   - Query battery health (`CycleCount`, `DesignCapacity`, `MaxCapacity`, `Voltage`, `Temperature`) and trigger `Restart`, `Sleep`, or `Shutdown`.
6. **Installed Apps Inspector (`com.apple.mobile.installation_proxy`)**:
   - Browse installed `User`/`System`/`Any` apps and export inventories as JSON or CSV.
7. **Win32 Tabbed GUI (`SysTabControl32`) & Multi-Port Proxy Manager**:
   - 5-tab native Win32 Control Center (`Subsystem 5.1` x86 / `5.2` x64) with concurrent `PortProxy` tunnel management, custom icon, async worker thread, and live Win32 progress bar.

## Core Capabilities

- **Windows Kernel Drivers (`driver/windows/`)**: Hardened WDM `usbaapl_oss.sys` (Bulk OUT ZLP follow-up URB, sync URB timeouts via `IoCancelIrp`, `IRP_MJ_CLEANUP` pipe abort, `5.01` x86 / `5.02` x64, `WDM_DRIVER`, SHA-256 test-signed) + XP/Modern INFs, plus a WDK KMDF project.
- **USBMux v1/v2 & Daemon**: Cross-transfer bulk frame reassembly, `PROTO_SETUP (8)`, POSIX Unix domain socket (`--unix /var/run/usbmuxd`), live Hotplug `Listen` streaming, Wireshark `.pcap` capture, and recursive XML + Binary (`bplist00`) Plist engine.
- **CI/CD & Language Bindings (`bindings/`)**: GitHub Actions ([.github/workflows/ci.yml](.github/workflows/ci.yml)) + **Python**, **Rust**, **C#/.NET**, and **Go** bindings.

## CLI Reference

```bash
# Enumerate connected Apple USB devices (add --mock to try built-in simulator)
idevice-usbmuxd list
idevice-usbmuxd watch

# Lockdown device info, pairing & mode switching
idevice-usbmuxd info 1
idevice-usbmuxd pair 1
idevice-usbmuxd unpair 1
idevice-usbmuxd enter-recovery 1
idevice-usbmuxd exit-recovery 2

# AFC File Transfer (com.apple.afc)
idevice-usbmuxd afc ls 1 /DCIM/100APPLE
idevice-usbmuxd afc get 1 /Downloads/CiderBus_Welcome.txt ./welcome.txt
idevice-usbmuxd afc put 1 ./notes.txt /Downloads/notes.txt
idevice-usbmuxd afc mkdir 1 /Downloads/Backups
idevice-usbmuxd afc rm 1 /Downloads/notes.txt

# Live Syslog, Battery Diagnostics & Installed Apps
idevice-usbmuxd syslog 1 --filter SpringBoard
idevice-usbmuxd diagnostics 1 battery
idevice-usbmuxd apps 1 User json

# Built-in USB port forwarder (iproxy) & USBMux daemon (+ Wireshark PCAP / POSIX Unix socket)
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
idevice-usbmuxd.exe install-service
```

## Building & Testing

```bash
# Build native Linux + Windows XP+ x86/x64 (GUI, Explorer Shell DLL, CLI, DLL, WDM .sys)
./scripts/build_all.sh

# Also compile both Inno Setup installers (XP 5.6.1 & Modern 6.x)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```
