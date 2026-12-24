# Apple Mobile Device Open-Source Driver (`usbaapl_oss` + `idevice-usbmuxd`)

A clean-room C11 / C++20 implementation of the Apple Mobile Device USB driver stack shipped with iTunes:

1. **Windows KMDF Kernel-Mode USB Driver (`driver/windows/`)** — Pure C11 WDF/KMDF driver (`usbaapl_oss.sys` + `usbaapl_oss.inf` + Visual Studio/WDK `.vcxproj`) replacing `usbaapl64.sys`.
2. **Cross-Platform C++20 User-Space Stack & C11 Public API (`include/`, `src/`)** — Full Normal Mode (`usbmux` v1/v2 TCP-over-USB multiplexer + `usbmuxd`-compatible local TCP daemon on port `27015`), Recovery Mode (`iBoot`/`iBEC`/`iBSS`), and DFU Mode (USB DFU 1.1 + Apple SecureROM).

---

## Architecture

```
+----------------------------------------------------------------------+
|  Client Apps (C11 API, C++20 API, or usbmuxd TCP 127.0.0.1:27015)    |
+----------------------------------------------------------------------+
|  MuxDaemon (local binary & XML plist usbmuxd server)                 |
|  MuxSession / MuxConnection (USBMux v1 & v2 0xFEEDFACE, TCP-over-USB)|
|  RecoveryClient (iBoot 0x40/0xC0/0x41 + Bulk OUT)                    |
|  DfuClient (USB DFU 1.1 DNLOAD/GETSTATUS/CLRSTATUS/ABORT/Manifest)   |
+----------------------------------+-----------------------------------+
|  WinIoctlTransport (Windows)     |  LibUsbTransport (Linux/macOS/Win)|
|  SetupDi + DeviceIoControl       |  libusb-1.0 (0xFF/0xFE/0x02 cfg)  |
+----------------------------------+-----------------------------------+
|  usbaapl_oss.sys (Windows KMDF)  |  OS USB Stack / WinUSB            |
+----------------------------------+-----------------------------------+
```

### Supported Apple USB Modes (`VID = 0x05AC`)

| Mode | Product IDs | USB Interface / Protocol |
| --- | --- | --- |
| **Normal (USBMux)** | `0x1290`–`0x12AF` (composite `0x12A8`, iPad `0x12AB`) | Class `0xFF`, SubClass `0xFE`, Protocol `0x02`, Bulk IN/OUT, USBMux v1 & v2 (`0xFEEDFACE`) |
| **Recovery (iBoot)** | `0x1280`–`0x1283` (`0x1281` standard) | Vendor Control `0x40`/`0xC0`/`0x41` + Alt Setting 1 Bulk OUT (`0x04`) |
| **DFU / WTF (SecureROM)** | `0x1227`, `0x1222`, `0x1881` | USB DFU 1.1 Class Control (`0x21`/`0xA1`), 2048-byte packets |

---

## Building & Testing (Linux / macOS)

Requires a C11 / C++20 compiler, CMake 3.20+, and `libusb-1.0`:

```bash
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

### CLI / Daemon Usage

```bash
# Enumerate connected physical Apple USB devices
./build/idevice-usbmuxd list

# Start local usbmuxd-compatible TCP server on 127.0.0.1:27015
./build/idevice-usbmuxd daemon 27015

# Try all commands with built-in simulated Normal/Recovery/DFU devices
./build/idevice-usbmuxd --mock list
./build/idevice-usbmuxd --mock recovery 2 "setenv auto-boot true"
./build/idevice-usbmuxd --mock dfu-status 3
```

---

## Building Windows x86 / x64 Binaries & Inno Setup Installer

### Cross-Compiling from Linux (MinGW-w64 + Inno Setup)

```bash
# Build native Linux + Windows x86 (PE32) + Windows x64 (PE32+) and stage under dist/
./scripts/build_all.sh

# Compile the dual-architecture Windows installer (x86 + x64) with ISCC.exe
ISCC_CMD="wine /path/to/ISCC.exe" ./scripts/build_all.sh
# Output: dist/installer/idevice-driver-1.0.0-x86-x64-setup.exe
```

### Native Windows Build (MSVC + WDK KMDF + Inno Setup)

1. Install **Visual Studio 2022** (**Desktop development with C++**), **Windows Driver Kit (WDK) 10/11**, and **Inno Setup 6**.
2. Run the PowerShell build script to build `x86` (`Win32`), `x64`, optional KMDF kernel driver (`usbaapl_oss.sys`), and the Inno Setup installer:
   ```powershell
   .\scripts\build_windows.ps1 -BuildKmdfDriver
   ```
3. Note: Kernel-mode `.sys` binaries (`usbaapl_oss.sys` for `Win32`/`x64`/`ARM64`) require Microsoft's WDK (`driver/windows/usbaapl_oss.vcxproj`) and must be signed before loading on Windows (`bcdedit /set testsigning on` for test-signed builds). When `dist/win-x86/driver/usbaapl_oss.sys` and `dist/win-x64/driver/usbaapl_oss.sys` are present, `installer/idevice_driver.iss` bundles and installs them automatically via `pnputil`.

On Linux, CTest target `test_kmdf_c11_syntax` automatically syntax-checks `driver/windows/*.c` with strict `-std=c11 -Wall -Wextra -Werror` against minimal WDK type shims.
