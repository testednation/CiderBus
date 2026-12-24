#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

echo "==> [1/6] Building Linux native (x64)..."
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure

echo "==> [2/6] Cross-compiling Windows XP+ x86 (32-bit, Subsystem 5.01)..."
cmake -S . -B build-win-x86 -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw-x86.cmake
cmake --build build-win-x86

echo "==> [3/6] Cross-compiling Windows XP+ x64 (64-bit, Subsystem 5.02)..."
cmake -S . -B build-win-x64 -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-mingw-x64.cmake
cmake --build build-win-x64

echo "==> [4/6] Cross-compiling Windows XP+ WDM kernel driver usbaapl_oss.sys (5.01 x86 & 5.02 x64)..."
mkdir -p dist/win-x86/bin dist/win-x86/lib dist/win-x86/driver \
         dist/win-x64/bin dist/win-x64/lib dist/win-x64/driver \
         dist/installer dist/certs

i686-w64-mingw32-windres resources/usbaapl_wdm.rc -O coff -o build-win-x86/usbaapl_wdm_res.o
i686-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Werror \
    -Iinclude -I/usr/i686-w64-mingw32/include/ddk \
    -nostdlib -Wl,--subsystem,native:5.01 -Wl,--entry,_DriverEntry@8 \
    -Wl,--major-os-version,5 -Wl,--minor-os-version,1 \
    -Wl,--wdmdriver -Wl,--dynamicbase -Wl,--nxcompat -Wl,--enable-reloc-section \
    -Wl,--image-base,0x10000 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
    driver/windows/wdm/usbaapl_wdm.c build-win-x86/usbaapl_wdm_res.o \
    -o dist/win-x86/driver/usbaapl_oss.sys \
    -lntoskrnl -lusbd -lhal

x86_64-w64-mingw32-windres resources/usbaapl_wdm.rc -O coff -o build-win-x64/usbaapl_wdm_res.o
x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -Werror \
    -Iinclude -I/usr/x86_64-w64-mingw32/include/ddk \
    -nostdlib -Wl,--subsystem,native:5.02 -Wl,--entry,DriverEntry \
    -Wl,--major-os-version,5 -Wl,--minor-os-version,2 \
    -Wl,--wdmdriver -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va \
    -Wl,--enable-reloc-section \
    -Wl,--image-base,0x140000000 -Wl,--file-alignment,0x200 -Wl,--section-alignment,0x1000 \
    driver/windows/wdm/usbaapl_wdm.c build-win-x64/usbaapl_wdm_res.o \
    -o dist/win-x64/driver/usbaapl_oss.sys \
    -lntoskrnl -lusbd -lhal

cp driver/windows/wdm/usbaapl_oss.inf driver/windows/wdm/usbaapl_oss_xp.inf dist/win-x86/driver/
cp driver/windows/wdm/usbaapl_oss.inf driver/windows/wdm/usbaapl_oss_xp.inf dist/win-x64/driver/

echo "==> [5/6] Staging user-space binaries (GUI + Explorer Shell DLL + CLI + DLL) & Authenticode test-signing..."
cp build-win-x86/CiderBusGUI.exe build-win-x86/CiderBusShell.dll build-win-x86/idevice-usbmuxd.exe build-win-x86/idevice_driver.dll dist/win-x86/bin/
cp build-win-x86/libidevice_driver.a build-win-x86/libidevice_driver.dll.a dist/win-x86/lib/
cp build-win-x64/CiderBusGUI.exe build-win-x64/CiderBusShell.dll build-win-x64/idevice-usbmuxd.exe build-win-x64/idevice_driver.dll dist/win-x64/bin/
cp build-win-x64/libidevice_driver.a build-win-x64/libidevice_driver.dll.a dist/win-x64/lib/

sign_pe() {
    local target="$1"
    local tmp="${target}.signed"
    osslsigncode sign \
        -certs dist/certs/usbaapl_oss_test.pem \
        -key   dist/certs/usbaapl_oss_test.key \
        -h sha256 \
        -n "CiderBus v1.2.0 - Apple Mobile Device USB Driver & Explorer Shell (Windows XP+)" \
        -in "$target" -out "$tmp" >/dev/null
    mv "$tmp" "$target"
}

if command -v openssl >/dev/null && command -v osslsigncode >/dev/null; then
    if [[ ! -f dist/certs/usbaapl_oss_test.key ]]; then
        openssl req -x509 -newkey rsa:2048 -nodes -sha256 -days 3650 \
            -subj "/CN=CiderBus Test Signing/O=CiderBus Project" \
            -addext "keyUsage=digitalSignature" \
            -addext "extendedKeyUsage=codeSigning" \
            -keyout dist/certs/usbaapl_oss_test.key \
            -out    dist/certs/usbaapl_oss_test.pem 2>/dev/null
        openssl x509 -in dist/certs/usbaapl_oss_test.pem -outform DER \
            -out dist/certs/usbaapl_oss_test.cer
    fi
    sign_pe dist/win-x86/driver/usbaapl_oss.sys
    sign_pe dist/win-x64/driver/usbaapl_oss.sys
    sign_pe dist/win-x86/bin/idevice_driver.dll
    sign_pe dist/win-x64/bin/idevice_driver.dll
    sign_pe dist/win-x86/bin/CiderBusShell.dll
    sign_pe dist/win-x64/bin/CiderBusShell.dll
    sign_pe dist/win-x86/bin/idevice-usbmuxd.exe
    sign_pe dist/win-x64/bin/idevice-usbmuxd.exe
    sign_pe dist/win-x86/bin/CiderBusGUI.exe
    sign_pe dist/win-x64/bin/CiderBusGUI.exe
fi

echo "==> [6/6] Building CiderBus v1.2.0 Inno Setup installers (XP 5.6.1 & Modern 6.x)..."
if [[ -n "${ISCC_XP_CMD:-}" ]]; then
    $ISCC_XP_CMD /Q installer/idevice_driver_xp.iss
    if command -v osslsigncode >/dev/null && [[ -f dist/certs/usbaapl_oss_test.key ]]; then
        sign_pe dist/installer/CiderBus-1.2.0-xp-x86-x64-setup.exe
    fi
fi
if [[ -n "${ISCC_CMD:-}" ]]; then
    $ISCC_CMD /Q installer/idevice_driver.iss
    if command -v osslsigncode >/dev/null && [[ -f dist/certs/usbaapl_oss_test.key ]]; then
        sign_pe dist/installer/CiderBus-1.2.0-x86-x64-setup.exe
    fi
fi

echo "Done. All CiderBus v1.2.0 XP-compatible x86/x64 binaries, GUI, Explorer Shell DLL, WDM .sys drivers, and installers staged under $ROOT_DIR/dist/"
