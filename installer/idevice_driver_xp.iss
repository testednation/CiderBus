;
; idevice_driver_xp.iss
; Dual-Architecture Windows XP SP3 (x86 / x64) through Windows 11 Installer
; Compiled with Inno Setup 5.6.1 Unicode (ISCC.exe)
;

#define MyAppName      "CiderBus (XP+)"
#define MyAppVersion   "1.5.0"
#define MyAppPublisher "CiderBus Project"
#define MyAppExeName   "idevice-usbmuxd.exe"
#define MyGuiExeName   "CiderBusGUI.exe"

#ifndef StageDir
  #define StageDir "..\dist"
#endif

[Setup]
AppId={{8D53282F-7799-4E19-AAE3-D72CEE7F55B4}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={pf}\CiderBus
DefaultGroupName=CiderBus
AllowNoIcons=yes
LicenseFile=LICENSE.txt
SetupIconFile=..\resources\ciderbus.ico
OutputDir=..\dist\installer
OutputBaseFilename=CiderBus-{#MyAppVersion}-xp-x86-x64-setup
Compression=lzma2/max
SolidCompression=yes
PrivilegesRequired=admin
; Supports Windows XP SP3 (5.1.2600) x86, Windows XP x64 (5.2), Vista, 7, 8, 10, 11
MinVersion=5.1sp3
ArchitecturesInstallIn64BitMode=x64
ChangesEnvironment=yes
UninstallDisplayName={#MyAppName} {#MyAppVersion}
UninstallDisplayIcon={app}\bin\{#MyGuiExeName}

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Types]
Name: "full";    Description: "Full installation (CiderBus GUI + Explorer Shell + CLI + WDM Driver + SDK)"
Name: "compact"; Description: "CiderBus GUI, Explorer Shell, CLI & USB Kernel Driver only"
Name: "custom";  Description: "Custom installation"; Flags: iscustom

[Components]
Name: "core";    Description: "CiderBus GUI, Explorer Shell Extension, USBMux Service, CLI & DLL (XP SP3+ x86/x64)"; Types: full compact custom; Flags: fixed
Name: "driver";  Description: "CiderBus WDM Kernel Driver (usbaapl_oss.sys + XP/Modern INF)"; Types: full compact custom
Name: "sdk";     Description: "C11 / C++20 SDK & Language Bindings (Python, Rust, C#, Go)"; Types: full
Name: "sdk\x86"; Description: "32-bit (x86) Libraries & DLL (Windows XP SP3+)"; Types: full
Name: "sdk\x64"; Description: "64-bit (x64) Libraries & DLL (Windows XP x64+)"; Types: full; Check: Is64BitInstallMode

[Tasks]
Name: "desktopicon";    Description: "Create a Desktop shortcut for CiderBus Control Center"; GroupDescription: "Shortcuts:"
Name: "addpath";        Description: "Add {app}\bin to the system PATH environment variable"; GroupDescription: "System Integration:"
Name: "registershell";  Description: "Embed 'CiderBus Apple Devices' inside Windows Explorer (My Computer) & AutoPlay"; GroupDescription: "System Integration:"
Name: "autostart";      Description: "Start CiderBus Tray Agent on Windows login (auto-detect, notify & open Explorer)"; GroupDescription: "System Integration:"
Name: "installservice"; Description: "Register & start AppleMobileDeviceOSS Windows Service (port 27015)"; GroupDescription: "System Integration:"; Flags: unchecked
Name: "installdriver";  Description: "Install Apple Mobile Device OSS USB Driver (XP INF / pnputil)"; GroupDescription: "Driver Installation:"; Components: driver; Flags: unchecked

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "CiderBusTray"; ValueData: """{app}\bin\{#MyGuiExeName}"" --tray"; Flags: uninsdeletevalue; Tasks: autostart

[Files]
; --- Native x64 Runtime (Windows XP x64 through Windows 11 x64) ---
Source: "{#StageDir}\win-x64\bin\CiderBusGUI.exe";     DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: Is64BitInstallMode
Source: "{#StageDir}\win-x64\bin\CiderBusShell.dll";   DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: Is64BitInstallMode
Source: "{#StageDir}\win-x64\bin\idevice-usbmuxd.exe"; DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: Is64BitInstallMode
Source: "{#StageDir}\win-x64\bin\idevice_driver.dll";  DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: Is64BitInstallMode

; --- Native x86 Runtime (Windows XP SP3 x86 through Windows 10 x86) ---
Source: "{#StageDir}\win-x86\bin\CiderBusGUI.exe";     DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: not Is64BitInstallMode
Source: "{#StageDir}\win-x86\bin\CiderBusShell.dll";   DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: not Is64BitInstallMode
Source: "{#StageDir}\win-x86\bin\idevice-usbmuxd.exe"; DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: not Is64BitInstallMode
Source: "{#StageDir}\win-x86\bin\idevice_driver.dll";  DestDir: "{app}\bin"; Components: core; Flags: ignoreversion; Check: not Is64BitInstallMode

; --- Documentation ---
Source: "..\README.md";           DestDir: "{app}"; Flags: ignoreversion
Source: "LICENSE.txt";            DestDir: "{app}"; Flags: ignoreversion

; --- Compiled Windows XP+ WDM Kernel Driver (Subsystem 5.01 x86 / 5.02 x64) ---
Source: "..\driver\windows\wdm\usbaapl_oss_xp.inf";    DestDir: "{app}\driver"; Components: driver; Flags: ignoreversion
Source: "..\driver\windows\wdm\usbaapl_oss.inf";       DestDir: "{app}\driver"; Components: driver; Flags: ignoreversion
Source: "{#StageDir}\win-x64\driver\usbaapl_oss.sys";  DestDir: "{app}\driver"; Components: driver; Flags: ignoreversion; Check: Is64BitInstallMode
Source: "{#StageDir}\win-x86\driver\usbaapl_oss.sys";  DestDir: "{app}\driver"; Components: driver; Flags: ignoreversion; Check: not Is64BitInstallMode

#if FileExists(StageDir + "\certs\usbaapl_oss_test.cer")
Source: "{#StageDir}\certs\usbaapl_oss_test.cer";      DestDir: "{app}\driver"; Components: driver; Flags: ignoreversion
#endif

; --- Kernel Driver Sources (WDM + WDK KMDF) ---
Source: "..\driver\windows\wdm\usbaapl_wdm.h";         DestDir: "{app}\driver\src\wdm";  Components: driver; Flags: ignoreversion
Source: "..\driver\windows\wdm\usbaapl_wdm.c";         DestDir: "{app}\driver\src\wdm";  Components: driver; Flags: ignoreversion
Source: "..\driver\windows\usbaapl_oss.inf";           DestDir: "{app}\driver\src\kmdf"; Components: driver; Flags: ignoreversion
Source: "..\driver\windows\usbaapl_oss.vcxproj";       DestDir: "{app}\driver\src\kmdf"; Components: driver; Flags: ignoreversion
Source: "..\driver\windows\driver.h";                  DestDir: "{app}\driver\src\kmdf"; Components: driver; Flags: ignoreversion
Source: "..\driver\windows\driver.c";                  DestDir: "{app}\driver\src\kmdf"; Components: driver; Flags: ignoreversion
Source: "..\driver\windows\device.c";                  DestDir: "{app}\driver\src\kmdf"; Components: driver; Flags: ignoreversion
Source: "..\driver\windows\io.c";                      DestDir: "{app}\driver\src\kmdf"; Components: driver; Flags: ignoreversion

; --- C11 / C++20 SDK Headers & Language Bindings ---
Source: "..\include\idevice\*.h";       DestDir: "{app}\sdk\include\idevice"; Components: sdk; Flags: ignoreversion
Source: "..\include\idevice\*.hpp";     DestDir: "{app}\sdk\include\idevice"; Components: sdk; Flags: ignoreversion
Source: "..\bindings\python\*.py";      DestDir: "{app}\sdk\bindings\python"; Components: sdk; Flags: ignoreversion
Source: "..\bindings\csharp\*.cs";      DestDir: "{app}\sdk\bindings\csharp"; Components: sdk; Flags: ignoreversion
Source: "..\bindings\go\*";             DestDir: "{app}\sdk\bindings\go";     Components: sdk; Flags: ignoreversion
Source: "..\bindings\rust\Cargo.toml";  DestDir: "{app}\sdk\bindings\rust";   Components: sdk; Flags: ignoreversion
Source: "..\bindings\rust\src\*.rs";    DestDir: "{app}\sdk\bindings\rust\src"; Components: sdk; Flags: ignoreversion

; --- SDK 32-bit (x86) Artifacts ---
Source: "{#StageDir}\win-x86\bin\idevice_driver.dll";       DestDir: "{app}\sdk\x86\bin"; Components: sdk\x86; Flags: ignoreversion
Source: "{#StageDir}\win-x86\lib\libidevice_driver.a";      DestDir: "{app}\sdk\x86\lib"; Components: sdk\x86; Flags: ignoreversion
Source: "{#StageDir}\win-x86\lib\libidevice_driver.dll.a";  DestDir: "{app}\sdk\x86\lib"; Components: sdk\x86; Flags: ignoreversion

; --- SDK 64-bit (x64) Artifacts ---
Source: "{#StageDir}\win-x64\bin\idevice_driver.dll";       DestDir: "{app}\sdk\x64\bin"; Components: sdk\x64; Flags: ignoreversion
Source: "{#StageDir}\win-x64\lib\libidevice_driver.a";      DestDir: "{app}\sdk\x64\lib"; Components: sdk\x64; Flags: ignoreversion
Source: "{#StageDir}\win-x64\lib\libidevice_driver.dll.a";  DestDir: "{app}\sdk\x64\lib"; Components: sdk\x64; Flags: ignoreversion

[Icons]
Name: "{group}\CiderBus Control Center";          Filename: "{app}\bin\{#MyGuiExeName}"; WorkingDir: "{app}\bin"
Name: "{commondesktop}\CiderBus Control Center";  Filename: "{app}\bin\{#MyGuiExeName}"; WorkingDir: "{app}\bin"; Tasks: desktopicon
Name: "{group}\Start USBMux Daemon (Port 27015)"; Filename: "{app}\bin\{#MyAppExeName}"; Parameters: "daemon 27015"; WorkingDir: "{app}\bin"
Name: "{group}\List Connected iDevices";          Filename: "{cmd}"; Parameters: "/k """"{app}\bin\{#MyAppExeName}"" list"""; WorkingDir: "{app}\bin"
Name: "{group}\Documentation (README)";           Filename: "{app}\README.md"
Name: "{group}\{cm:UninstallProgram,CiderBus}";   Filename: "{uninstallexe}"

[Run]
Filename: "{sys}\regsvr32.exe"; Parameters: "/s ""{app}\bin\CiderBusShell.dll"""; StatusMsg: "Registering CiderBus Explorer Shell Namespace Extension..."; Flags: runhidden waituntilterminated; Tasks: registershell
Filename: "{app}\bin\{#MyAppExeName}"; Parameters: "install-service"; StatusMsg: "Registering AppleMobileDeviceOSS Windows Service..."; Flags: runhidden waituntilterminated; Tasks: installservice
Filename: "{sys}\sc.exe"; Parameters: "start AppleMobileDeviceOSS"; StatusMsg: "Starting AppleMobileDeviceOSS Windows Service..."; Flags: runhidden waituntilterminated; Tasks: installservice
Filename: "{sys}\pnputil.exe"; Parameters: "/add-driver ""{app}\driver\usbaapl_oss_xp.inf"" /install"; StatusMsg: "Installing CiderBus USB Driver..."; Flags: runhidden waituntilterminated; Tasks: installdriver; Check: IsVistaOrLater
Filename: "{sys}\rundll32.exe"; Parameters: "setupapi.dll,InstallHinfSection UsbAaplOss_Install.NT 132 {app}\driver\usbaapl_oss_xp.inf"; StatusMsg: "Installing CiderBus USB Driver (Windows XP)..."; Flags: runhidden waituntilterminated; Tasks: installdriver; Check: not IsVistaOrLater
Filename: "{app}\bin\{#MyGuiExeName}"; Description: "Launch CiderBus Control Center"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "{sys}\regsvr32.exe"; Parameters: "/s /u ""{app}\bin\CiderBusShell.dll"""; Flags: runhidden waituntilterminated; RunOnceId: "UnregisterCiderBusShell"
Filename: "{app}\bin\{#MyAppExeName}"; Parameters: "uninstall-service"; Flags: runhidden waituntilterminated; RunOnceId: "UninstallUsbmuxService"
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM {#MyGuiExeName}"; Flags: runhidden; RunOnceId: "StopCiderBusGui"
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM {#MyAppExeName}"; Flags: runhidden; RunOnceId: "StopUsbmuxDaemon"

[Code]
const
  EnvKey = 'SYSTEM\CurrentControlSet\Control\Session Manager\Environment';

function IsVistaOrLater: Boolean;
var
  Ver: TWindowsVersion;
begin
  GetWindowsVersionEx(Ver);
  Result := (Ver.Major >= 6);
end;

procedure AddToSystemPath(NewDir: String);
var
  Paths: String;
begin
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvKey, 'Path', Paths) then
    Paths := '';

  if Pos(';' + UpperCase(NewDir) + ';', ';' + UpperCase(Paths) + ';') = 0 then
  begin
    if (Length(Paths) > 0) and (Paths[Length(Paths)] <> ';') then
      Paths := Paths + ';';
    Paths := Paths + NewDir;
    RegWriteExpandStringValue(HKEY_LOCAL_MACHINE, EnvKey, 'Path', Paths);
  end;
end;

procedure RemoveFromSystemPath(TargetDir: String);
var
  Paths, UpperPaths, UpperTarget: String;
  P, Len: Integer;
begin
  if not RegQueryStringValue(HKEY_LOCAL_MACHINE, EnvKey, 'Path', Paths) then
    Exit;

  UpperPaths := ';' + UpperCase(Paths) + ';';
  UpperTarget := ';' + UpperCase(TargetDir) + ';';
  P := Pos(UpperTarget, UpperPaths);
  if P > 0 then
  begin
    Len := Length(TargetDir);
    if P = 1 then
      Delete(Paths, 1, Len + 1)
    else
      Delete(Paths, P - 1, Len + 1);
    RegWriteExpandStringValue(HKEY_LOCAL_MACHINE, EnvKey, 'Path', Paths);
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if (CurStep = ssPostInstall) and IsTaskSelected('addpath') then
    AddToSystemPath(ExpandConstant('{app}\bin'));
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usPostUninstall then
    RemoveFromSystemPath(ExpandConstant('{app}\bin'));
end;
