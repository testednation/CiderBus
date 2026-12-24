# CiderBus v1.1.0

A clean-room **C11 / C++20** open-source implementation of the Apple Mobile Device USB driver (`usbaapl`) and `usbmux` stack shipped with iTunes — supporting **Windows XP SP3 (x86/x64) through Windows 11**, plus **Linux & macOS**.

![CiderBus Control Center GUI (Windows XP+)](dist/installer/ciderbus_gui_xp_screenshot.png)

## Highlights in v1.1.0

1. **Native Win32 GUI & System Tray (`CiderBusGUI.exe`)**:
   - Exposes every CLI option visually in a zero-dependency native Win32 Control Center (`Subsystem 5.1` x86 / `5.2` x64 — runs natively from **Windows XP SP3** to **Windows 11**).
   - Live device list, auto-hotplug watch, Lockdown info, Copy UDID/ECID, Enter/Exit Recovery, USBMux Daemon + Wireshark `.pcap` toggle, USB Port Proxy (`iproxy`), Windows Service SCM buttons, iBoot command/getenv/upload, DFU status/send/abort, and minimize-to-tray menu.
2. **Lockdown Client, USB Port Proxy & Wireshark `.pcap` Capture**:
   - `LockdownClient` (`port 62078` XML plist RPC: `QueryType`, `GetValue`, `EnterRecovery`).
   - Built-in `PortProxy` (`idevice-usbmuxd proxy <id> 2222:22`) drop-in `iproxy` replacement.
   - `PcapWriter` (`--pcap capture.pcap`) wrapping USBMux TCP-over-USB frames in `LINKTYPE_RAW` IPv4/TCP so Wireshark decodes streams immediately.
3. **Real-Time Hotplug & `usbmuxd` `Listen` Streaming**:
   - `HotplugMonitor` pushes live `Attached` / `Detached` events over both binary (`MSG_DEVICE_ADD`/`MSG_DEVICE_REMOVE`) and XML plist `Listen` streams.
4. **Windows Kernel Drivers (`driver/windows/`)**:
   - Compiled **WDM** `usbaapl_oss.sys` (`Subsystem 5.1` x86 & `5.2` x64, `WDM_DRIVER`, SHA-256 test-signed) + XP (`Class=USB`) and modern INFs.
   - Complete **WDK KMDF** project (`driver/windows/usbaapl_oss.vcxproj`, `Win32`/`x64`/`ARM64`).
5. **CI/CD & Language Bindings (`bindings/`)**:
   - GitHub Actions workflow ([.github/workflows/ci.yml](.github/workflows/ci.yml)) testing Linux (Release + ASan/UBSan + Python binding) and Windows XP x86/x64 (MinGW + WDM `.sys` + zero-Vista-import check + Wine `winxp` tests).
   - Language bindings over the C11 ABI (`include/idevice/idevice_driver.h`): **Python** (`ctypes`), **Rust**, **C#/.NET** (`P/Invoke`), and **Go** (`cgo`).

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

# Start local usbmuxd-compatible TCP server (binary + XML plist, ListDevices, Listen, Connect)
idevice-usbmuxd --pcap mux.pcap daemon 27015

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
