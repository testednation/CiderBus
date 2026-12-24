# PowerShell build script for native Windows (MSVC + WDK KMDF + Inno Setup)
param(
    [switch]$BuildKmdfDriver,
    [string]$IsccPath = "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe"
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $PSScriptRoot
Set-Location $Root

Write-Host "==> Configuring & building x86 (Win32)..."
cmake -S . -B build-msvc-x86 -A Win32
cmake --build build-msvc-x86 --config Release

Write-Host "==> Configuring & building x64..."
cmake -S . -B build-msvc-x64 -A x64
cmake --build build-msvc-x64 --config Release

New-Item -ItemType Directory -Force -Path dist\win-x86\bin, dist\win-x86\lib, dist\win-x64\bin, dist\win-x64\lib, dist\installer | Out-Null

Copy-Item build-msvc-x86\Release\idevice-usbmuxd.exe, build-msvc-x86\Release\idevice_driver.dll dist\win-x86\bin\
Copy-Item build-msvc-x86\Release\idevice_driver.lib dist\win-x86\lib\libidevice_driver.a
Copy-Item build-msvc-x86\Release\idevice_driver.lib dist\win-x86\lib\libidevice_driver.dll.a

Copy-Item build-msvc-x64\Release\idevice-usbmuxd.exe, build-msvc-x64\Release\idevice_driver.dll dist\win-x64\bin\
Copy-Item build-msvc-x64\Release\idevice_driver.lib dist\win-x64\lib\libidevice_driver.a
Copy-Item build-msvc-x64\Release\idevice_driver.lib dist\win-x64\lib\libidevice_driver.dll.a

if ($BuildKmdfDriver) {
    Write-Host "==> Building KMDF kernel driver usbaapl_oss.sys (x86 & x64) via MSBuild..."
    msbuild driver\windows\usbaapl_oss.vcxproj /p:Configuration=Release /p:Platform=Win32
    msbuild driver\windows\usbaapl_oss.vcxproj /p:Configuration=Release /p:Platform=x64
    New-Item -ItemType Directory -Force -Path dist\win-x86\driver, dist\win-x64\driver | Out-Null
    Copy-Item driver\windows\Release\usbaapl_oss.sys dist\win-x86\driver\
    Copy-Item driver\windows\x64\Release\usbaapl_oss.sys dist\win-x64\driver\
}

if (Test-Path $IsccPath) {
    Write-Host "==> Compiling Inno Setup installer..."
    & $IsccPath "installer\idevice_driver.iss"
} else {
    Write-Warning "ISCC.exe not found at $IsccPath. Install Inno Setup 6 to compile installer\idevice_driver.iss."
}
