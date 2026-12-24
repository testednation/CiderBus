# CiderBus

A clean-room **C11 / C++20** open-source implementation of the Apple Mobile Device USB driver (`usbaapl`) and `usbmux` stack shipped with iTunes — supporting **Windows XP SP3 (x86/x64) through Windows 11**, plus **Linux & macOS**.

![CiderBus Windows XP Installer](dist/installer/ciderbus_xp_installer_screenshot.png)

## Components

1. **Windows Kernel-Mode USB Drivers (`driver/windows/`)**
   - **WDM Driver (`driver/windows/wdm/`)**: Pure C11 WDM driver compiled to native PE32 (`x86`, Subsystem `5.1`) and PE32+ (`x64`, Subsystem `5.2`) `usbaapl_oss.sys` binaries with zero external framework dependencies.
   - **KMDF Driver (`driver/windows/`)**: Pure C11 WDF/KMDF driver + Visual Studio / WDK 10/11 `.vcxproj` (`Win32`, `x64`, `ARM64`).
2. **Cross-Platform C++20 Protocol Stack & C11 Public API (`include/`, `src/`)**
   - **Normal Mode**: USB configuration discovery (`0xFF / 0xFE / 0x02`), USBMux v1 & v2 (`0xFEEDFACE` + sequence tracking), full TCP-over-USB multiplexer, and a local `usbmuxd`-compatible TCP daemon (`127.0.0.1:27015`, binary + XML plist) with native Windows SCM service support (`AppleMobileDeviceOSS`).
   - **Recovery Mode**: iBoot/iBEC/iBSS vendor control transfers (`0x40`/`0xC0`/`0x41`), `getenv`/`setenv`/`saveenv`/`exit-recovery`, and alt-setting 1 bulk image upload.
   - **DFU Mode**: USB DFU 1.1 (`DNLOAD`, `GETSTATUS`, `CLRSTATUS`, `GETSTATE`, `ABORT`, 2048-byte packets, manifest polling) and BootROM/iBoot serial string parsing (`CPID`, `ECID`, `BDID`, `SRTG`, `UDID`).
3. **Dual-Architecture Inno Setup Installers (`installer/`)**
   - `CiderBus-1.0.0-xp-x86-x64-setup.exe` — Inno Setup 5.6.1 Unicode installer supporting **Windows XP SP3 (x86/x64)** through Windows 11.
   - `CiderBus-1.0.0-x86-x64-setup.exe` — Modern Inno Setup 6.x installer for Windows 7–11.

## Architecture

```
+----------------------------------------------------------------------+
|  Client Apps (C11 API, C++20 API, or usbmuxd TCP 127.0.0.1:27015)    |
+----------------------------------------------------------------------+
|  MuxDaemon (local binary & XML plist usbmuxd server + Win SCM)       |
|  MuxSession / MuxConnection (USBMux v1 & v2 0xFEEDFACE, TCP-over-USB)|
|  RecoveryClient (iBoot 0x40/0xC0/0x41 + Bulk OUT)                    |
|  DfuClient (USB DFU 1.1 DNLOAD/GETSTATUS/CLRSTATUS/ABORT/Manifest)   |
+----------------------------------+-----------------------------------+
|  WinIoctlTransport (Windows XP+) |  LibUsbTransport (Linux/macOS)    |
|  SetupDi + DeviceIoControl       |  libusb-1.0 (0xFF/0xFE/0x02 cfg)  |
+----------------------------------+-----------------------------------+
|  usbaapl_oss.sys (WDM / KMDF)    |  OS USB Stack / WinUSB            |
+----------------------------------+-----------------------------------+
```

### Supported Apple USB Modes (`VID = 0x05AC`)

| Mode | Product IDs | USB Interface / Protocol |
| --- | --- | --- |
| **Normal (USBMux)** | `0x1290`–`0x12AF` (composite `0x12A8`, iPad `0x12AB`) | Class `0xFF`, SubClass `0xFE`, Protocol `0x02`, Bulk IN/OUT, USBMux v1 & v2 (`0xFEEDFACE`) |
| **Recovery (iBoot)** | `0x1280`–`0x1283` (`0x1281` standard) | Vendor Control `0x40`/`0xC0`/`0x41` + Alt Setting 1 Bulk OUT (`0x04`) |
| **DFU / WTF (SecureROM)** | `0x1227`, `0x1222`, `0x1881` | USB DFU 1.1 Class Control (`0x21`/`0xA1`), 2048-byte packets |

## Building & Testing

### Linux / macOS + Windows XP/x86/x64 Cross-Compilation

```bash
# Build native Linux + Windows XP+ x86/x64 user-space + WDM usbaapl_oss.sys + Authenticode test-signing
./scripts/build_all.sh

# Also compile both Inno Setup installers (XP 5.6.1 & Modern 6.x)
ISCC_XP_CMD="wine /path/to/is561/ISCC.exe" \
ISCC_CMD="wine /path/to/is622/ISCC.exe" \
./scripts/build_all.sh
```

### CLI & Service Usage

```bash
# Enumerate connected Apple USB devices
idevice-usbmuxd list

# Run local usbmuxd-compatible TCP daemon on 127.0.0.1:27015
idevice-usbmuxd daemon 27015

# Test without physical hardware using built-in Normal/Recovery/DFU simulator
idevice-usbmuxd --mock list

# Windows Service Control Manager (Administrator)
idevice-usbmuxd.exe install-service
sc start AppleMobileDeviceOSS
```

### Native Windows Build (MSVC + WDK KMDF + Inno Setup)

```powershell
.\scripts\build_windows.ps1 -BuildKmdfDriver
```
