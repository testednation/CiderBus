/**
 * @file main.cpp
 * @brief CiderBus CLI, USBMux daemon, Lockdown client, Port Forwarder (iproxy),
 *        Recovery/DFU tool, Hotplug watcher, and Windows SCM service.
 */

#include <atomic>
#include <csignal>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include "../shell/ciderbus_shell_guid.h"
#endif

#include "idevice/idevice_driver.hpp"
#include "hotplug.hpp"
#include "mdns_discovery.hpp"
#include "mux_daemon.hpp"
#include "port_proxy.hpp"
#include "../protocol/afc.hpp"
#include "../protocol/backup_vault.hpp"
#include "../protocol/battery_analytics.hpp"
#include "../protocol/crash_report.hpp"
#include "../protocol/dev_tools.hpp"
#include "../protocol/dfu.hpp"
#include "../protocol/diagnostics.hpp"
#include "../protocol/explorer_bridge.hpp"
#include "../protocol/fleet_and_tools.hpp"
#include "../protocol/house_arrest.hpp"
#include "../protocol/install_proxy.hpp"
#include "../protocol/ipsw_restore.hpp"
#include "../protocol/itunes_admin.hpp"
#include "../protocol/lockdown.hpp"
#include "../protocol/media_sync.hpp"
#include "../protocol/mobilebackup2.hpp"
#include "../protocol/pcap_writer.hpp"
#include "../protocol/profiles_and_gps.hpp"
#include "../protocol/recovery.hpp"
#include "../protocol/screenshotr.hpp"
#include "../protocol/smart_flash_and_advanced.hpp"
#include "../protocol/springboard_and_accessibility.hpp"
#include "../protocol/syslog_relay.hpp"
#include "../protocol/tether_and_updater.hpp"
#include "../protocol/toolbox_utilities.hpp"
#include "../protocol/verification_report.hpp"
#include "../transport/mock_transport.hpp"
#include "../transport/win_ioctl_transport.hpp"

namespace {

std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true);
}

#ifdef _WIN32
constexpr const char* kServiceName        = "AppleMobileDeviceOSS";
constexpr const char* kServiceDisplayName = "CiderBus Apple Mobile Device Service (USBMux)";

SERVICE_STATUS        g_svc_status{};
SERVICE_STATUS_HANDLE g_svc_status_handle = nullptr;

void WINAPI service_ctrl_handler(DWORD ctrl_code) {
    if (ctrl_code == SERVICE_CONTROL_STOP || ctrl_code == SERVICE_CONTROL_SHUTDOWN) {
        g_svc_status.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_svc_status_handle, &g_svc_status);
        g_stop.store(true);
    }
}

void WINAPI service_main(DWORD /*argc*/, LPSTR* /*argv*/) {
    g_svc_status_handle = RegisterServiceCtrlHandlerA(kServiceName, service_ctrl_handler);
    if (!g_svc_status_handle) return;

    g_svc_status.dwServiceType             = SERVICE_WIN32_OWN_PROCESS;
    g_svc_status.dwCurrentState            = SERVICE_START_PENDING;
    g_svc_status.dwControlsAccepted        = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_svc_status.dwWin32ExitCode           = NO_ERROR;
    SetServiceStatus(g_svc_status_handle, &g_svc_status);

    auto ctx = idevice::DriverContext::create_default();
    idevice::MuxDaemon daemon(ctx);

    if (!daemon.start_tcp(27015)) {
        g_svc_status.dwCurrentState  = SERVICE_STOPPED;
        g_svc_status.dwWin32ExitCode = ERROR_SERVICE_SPECIFIC_ERROR;
        SetServiceStatus(g_svc_status_handle, &g_svc_status);
        return;
    }
    daemon.scan_devices();

    g_svc_status.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(g_svc_status_handle, &g_svc_status);

    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }

    daemon.stop();
    g_svc_status.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_svc_status_handle, &g_svc_status);
}

int install_windows_service() {
    char exe_path[MAX_PATH] = {};
    if (GetModuleFileNameA(nullptr, exe_path, MAX_PATH) == 0) {
        std::cerr << "GetModuleFileNameA failed\n";
        return 1;
    }
    std::string bin_cmd = std::string("\"") + exe_path + "\" service";

    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_CREATE_SERVICE);
    if (!scm) {
        std::cerr << "OpenSCManager failed (run as Administrator)\n";
        return 1;
    }

    SC_HANDLE svc = CreateServiceA(
        scm,
        kServiceName,
        kServiceDisplayName,
        SERVICE_ALL_ACCESS,
        SERVICE_WIN32_OWN_PROCESS,
        SERVICE_AUTO_START,
        SERVICE_ERROR_NORMAL,
        bin_cmd.c_str(),
        nullptr, nullptr, nullptr, nullptr, nullptr);

    if (!svc) {
        DWORD err = GetLastError();
        CloseServiceHandle(scm);
        if (err == ERROR_SERVICE_EXISTS) {
            std::cout << "Service '" << kServiceName << "' is already installed.\n";
            return 0;
        }
        std::cerr << "CreateService failed: error " << err << "\n";
        return 1;
    }

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    std::cout << "Installed Windows Service '" << kServiceName << "'.\n";
    return 0;
}

int uninstall_windows_service() {
    SC_HANDLE scm = OpenSCManagerA(nullptr, nullptr, SC_MANAGER_ALL_ACCESS);
    if (!scm) {
        std::cerr << "OpenSCManager failed (run as Administrator)\n";
        return 1;
    }
    SC_HANDLE svc = OpenServiceA(scm, kServiceName, SERVICE_STOP | DELETE | SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return 0;
    }

    SERVICE_STATUS status{};
    ControlService(svc, SERVICE_CONTROL_STOP, &status);
    DeleteService(svc);

    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    std::cout << "Uninstalled Windows Service '" << kServiceName << "'.\n";
    return 0;
}

int register_shell_extension(bool reg) {
    char exe_path[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe_path, MAX_PATH);
    char* slash = std::strrchr(exe_path, '\\');
    std::string dll_path = slash
        ? std::string(exe_path, static_cast<size_t>(slash - exe_path + 1)) + "CiderBusShell.dll"
        : "CiderBusShell.dll";

    HMODULE h = LoadLibraryA(dll_path.c_str());
    if (!h) {
        std::cerr << "Failed to load " << dll_path << " (error " << GetLastError() << ")\n";
        return 1;
    }
    using RegFn = HRESULT (STDAPICALLTYPE*)();
    auto fn = reinterpret_cast<RegFn>(
        GetProcAddress(h, reg ? "DllRegisterServer" : "DllUnregisterServer"));
    HRESULT hr = fn ? fn() : E_FAIL;
    FreeLibrary(h);
    if (SUCCEEDED(hr)) {
        std::cout << (reg ? "Registered " : "Unregistered ") << "CiderBus Explorer Shell Namespace Extension.\n";
        return 0;
    }
    std::cerr << "Shell extension " << (reg ? "registration" : "unregistration")
              << " failed (HRESULT=0x" << std::hex << hr << std::dec << ")\n";
    return 1;
}
#endif

bool read_file_bytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open()) return false;
    auto sz = ifs.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
}

bool write_file_bytes(const std::string& path, const std::vector<uint8_t>& data) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    if (!data.empty()) {
        ofs.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }
    return static_cast<bool>(ofs);
}

void print_usage(const char* prog) {
    std::cout
        << "CiderBus v1.6.0 - Apple Mobile Device USB Driver, Explorer Shell, iTunes Parity, Pro Tools & 3u Toolbox CLI\n\n"
        << "Usage: " << prog << " [options] <command> [args...]\n\n"
        << "Global Options:\n"
        << "  --mock                          Use built-in simulated Normal/Recovery/DFU devices\n"
        << "  --pcap <file.pcap>              Capture USBMux TCP-over-USB traffic to Wireshark .pcap\n"
        << "  --json                          Emit machine-readable JSON output where supported\n"
#ifndef _WIN32
        << "  --unix <socket_path>            Bind daemon to a POSIX Unix domain socket (e.g. /var/run/usbmuxd)\n"
#endif
        << "\nCommands:\n"
        << "  list                            Enumerate connected Apple Mobile Devices\n"
        << "  watch [--notify] [--open-explorer] Watch live USB hotplug attach/detach events\n"
        << "  wifi-scan [timeout_ms]          Discover paired Wi-Fi Sync iOS devices via mDNS\n"
        << "  driver-diag                     Inspect active Windows/host USB drivers (coexistence wizard)\n"
        << "  info / pair / unpair / admin-status / rename / wifi-sync / backup-encrypt / activate\n"
        << "  media / ringtones / books / photos / storage / contacts / calendars / notes\n"
        << "  ipsw-inspect / check-update / restore-ipsw / ipsw-catalog / verify-sha256 / save-shsh2\n"
        << "  battery-forecast / charger-audit / hw-report / mount-drive / convert-heic / convert-mov / mirror\n"
        << "  vault-encrypt / vault-extract / auto-backup / migrate / make-ringtone / fleet / reverse-tether / check-app-update\n"
        << "  verify-device <id> [out.html|json] 3uTools-style 0-100 Component Authenticity Scorecard\n"
        << "  hw-qc <id> [out.html|json]      Repair-shop Pass/Fail Hardware QC Diagnostic Checklist\n"
        << "  icons <get|group|backup|restore|icon-png|wallpaper> <id> [arg] SpringBoard Icon Manager\n"
        << "  accessibility <id> [feat on|off] Remote toggle AssistiveTouch, VoiceOver, Zoom, Invert, etc.\n"
        << "  power <reboot|shutdown|sleep> <id> / erase-all <id> ERASE / batch-activate [--no-skip]\n"
        << "  clean-junk <id> [--purge]       Scan or clean AFC/staging/crash junk cache files\n"
        << "  smart-flash <id> <ipsw> [retain|quick|anti-recovery] / multi-flash <ipsw> [mode] / rescue <id> [--exit-recovery]\n"
        << "  gpx-route <id> <file.gpx> [kmh] [max_pts] / gps-presets Virtual Location GPX Route Simulator\n"
        << "  ipcc-inspect <file.ipcc> / ipcc-install <id> <file.ipcc> Carrier Bundle (.ipcc) Updater\n"
        << "  ota-block <id> [days] [save.mobileconfig] / ota-unblock <id> Stop iOS OTA Update Deferral Profile\n"
        << "  dedupe-contacts <in.vcf> <out.vcf> / sync-audiobook <id> <file.m4b> [title] / compress-photos <src> <out> [bak]\n"
        << "  afc2-ls <id> [path] / ssh-tunnel <id> [local_port] Jailbroken Root AFC2 & 1-Click USB SSH Tunnel\n"
        << "  ipa-resign <in.ipa> <out.ipa> [prov] [cert] [bundle_id] [name] Local offline IPA certificate re-signer\n"
        << "  backup / restore / backup-info / backup-extract / afc / app-files / ipa-install / app-uninstall\n"
        << "  screenshot / crashes / crashes-zip / ddi / procs / launch / kill / profiles / gps / gps-clear\n"
        << "  syslog / diagnostics / apps / proxy / daemon / enter-recovery / exit-recovery / recovery* / dfu*\n"
        << "  completions <bash|zsh|powershell> Print shell completion script\n"
#ifdef _WIN32
        << "  shell-register / shell-unregister / service / install-service / uninstall-service\n"
#endif
        ;
}

std::string json_esc_cli(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

void print_completions(const std::string& shell) {
    const char* cmds = "list watch wifi-scan driver-diag info pair unpair admin-status rename wifi-sync "
                       "backup-encrypt activate media ringtones books photos storage contacts calendars notes "
                       "ipsw-inspect check-update restore-ipsw battery-forecast charger-audit hw-report "
                       "mount-drive convert-heic convert-mov mirror vault-encrypt vault-extract auto-backup "
                       "migrate make-ringtone fleet ipsw-catalog verify-sha256 save-shsh2 reverse-tether "
                       "check-app-update verify-device hw-qc icons accessibility power erase-all batch-activate "
                       "clean-junk smart-flash multi-flash rescue gpx-route gps-presets ipcc-inspect ipcc-install "
                       "ota-block ota-unblock dedupe-contacts sync-audiobook compress-photos afc2-ls ssh-tunnel "
                       "ipa-resign backup restore backup-info backup-extract "
                       "afc app-files ipa-install app-uninstall screenshot crashes crashes-zip ddi procs launch kill "
                       "profiles gps gps-clear syslog diagnostics apps proxy daemon enter-recovery exit-recovery "
                       "recovery recovery-getenv recovery-upload dfu-status dfu-send dfu-abort completions";
    if (shell == "zsh") {
        std::cout << "#compdef idevice-usbmuxd\n_idevice_usbmuxd() {\n  local -a cmds=(" << cmds << ")\n"
                  << "  _describe 'command' cmds\n}\ncompdef _idevice_usbmuxd idevice-usbmuxd\n";
    } else if (shell == "powershell" || shell == "ps") {
        std::cout << "Register-ArgumentCompleter -Native -CommandName idevice-usbmuxd -ScriptBlock {\n"
                  << "  param($wordToComplete, $commandAst, $cursorPosition)\n"
                  << "  '" << cmds << "' -split ' ' | Where-Object { $_ -like \"$wordToComplete*\" } |\n"
                  << "    ForEach-Object { [System.Management.Automation.CompletionResult]::new($_, $_, 'ParameterValue', $_) }\n}\n";
    } else {
        std::cout << "_idevice_usbmuxd_comp() {\n  COMPREPLY=($(compgen -W \"" << cmds << "\" -- \"${COMP_WORDS[COMP_CWORD]}\"))\n}\n"
                  << "complete -F _idevice_usbmuxd_comp idevice-usbmuxd\n";
    }
}

std::shared_ptr<idevice::DriverContext> make_context(bool use_mock) {
    if (!use_mock) {
        return idevice::DriverContext::create_default();
    }
    return std::make_shared<idevice::DriverContext>(
        idevice::MockUsbTransport::create_demo_transport());
}

} // namespace

int main(int argc, char** argv) {
    bool use_mock  = false;
    bool json_mode = false;
    std::string pcap_path;
    std::string unix_path;
    int argi = 1;

    while (argi < argc && std::string_view(argv[argi]).starts_with("--")) {
        std::string_view opt = argv[argi];
        if (opt == "--mock") {
            use_mock = true;
            ++argi;
        } else if (opt == "--json") {
            json_mode = true;
            ++argi;
        } else if (opt == "--pcap" && argi + 1 < argc) {
            pcap_path = argv[argi + 1];
            argi += 2;
        } else if (opt == "--unix" && argi + 1 < argc) {
            unix_path = argv[argi + 1];
            argi += 2;
        } else {
            print_usage(argv[0]);
            return 1;
        }
    }

    if (argi >= argc) {
        print_usage(argv[0]);
        return 1;
    }

    const std::string cmd = argv[argi++];

    if (cmd == "completions") {
        std::string sh = (argi < argc) ? argv[argi] : "bash";
        print_completions(sh);
        return 0;
    }

    if (cmd == "wifi-scan") {
        uint32_t tmo = (argi < argc) ? static_cast<uint32_t>(std::stoul(argv[argi])) : 800u;
        auto devs = idevice::discover_wifi_devices(tmo, use_mock);
        if (json_mode) {
            std::cout << idevice::wifi_devices_to_json(devs);
        } else {
            std::cout << "Wi-Fi Sync mDNS (_apple-mobdev2._tcp): " << devs.size() << " device(s)\n";
            for (const auto& d : devs) {
                std::cout << "  " << d.host_name << " (" << d.ip_address << ":" << d.port
                          << ") MAC=" << d.mac_hint << "\n";
            }
        }
        return 0;
    }

    if (cmd == "driver-diag") {
        auto diags = idevice::inspect_windows_drivers();
        if (json_mode) {
            std::cout << idevice::driver_diagnostics_to_json(diags);
        } else {
            for (const auto& d : diags) {
                std::cout << "[" << d.status << "] " << d.vid_pid << " backend=" << d.backend
                          << " service=" << d.service_name << " -> " << d.recommendation << "\n";
            }
        }
        return 0;
    }

    if (cmd == "backup-info" && argi < argc) {
        idevice::BackupSummary sum{};
        idevice_status_t st = idevice::MobileBackup2Client::inspect_backup(argv[argi], sum);
        if (st != IDEVICE_OK) { std::cerr << "backup-info failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) {
            std::cout << idevice::MobileBackup2Client::summary_to_json(sum);
        } else {
            std::cout << "Backup: " << sum.device_name << " (" << sum.product_type << " iOS " << sum.product_version
                      << ") UDID=" << sum.udid << " Files=" << sum.file_count << " Bytes=" << sum.total_bytes << "\n";
            for (const auto& f : sum.files) std::cout << "  [" << f.domain << "] " << f.relative_path << " (" << f.size << " B)\n";
        }
        return 0;
    }

    if (cmd == "backup-extract" && argi + 2 < argc) {
        idevice_status_t st = idevice::MobileBackup2Client::extract_backup_file(argv[argi], argv[argi + 1], argv[argi + 2]);
        std::cout << "backup-extract -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "convert-heic" && argi + 1 < argc) {
        std::string src = argv[argi], dst = argv[argi + 1];
        idevice_status_t st = idevice::MediaTranscoder::convert_heic_file(src, dst);
        if (json_mode) {
            std::cout << "{\"source\":\"" << json_esc_cli(src) << "\",\"output\":\"" << json_esc_cli(dst)
                      << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        } else {
            std::cout << "convert-heic " << src << " -> " << dst << " (" << idevice_status_str(st) << ")\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "convert-mov" && argi + 1 < argc) {
        std::string src = argv[argi], dst = argv[argi + 1];
        idevice_status_t st = idevice::MediaTranscoder::convert_mov_file(src, dst);
        if (json_mode) {
            std::cout << "{\"source\":\"" << json_esc_cli(src) << "\",\"output\":\"" << json_esc_cli(dst)
                      << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        } else {
            std::cout << "convert-mov " << src << " -> " << dst << " (" << idevice_status_str(st) << ")\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "vault-encrypt" && argi + 1 < argc) {
        std::string dir = argv[argi], pw = argv[argi + 1];
        idevice_status_t st = idevice::BackupVault::encrypt_backup_directory(dir, pw);
        if (json_mode) {
            std::cout << "{\"backup_dir\":\"" << json_esc_cli(dir) << "\",\"encrypted\":"
                      << (st == IDEVICE_OK ? "true" : "false") << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        } else {
            std::cout << "vault-encrypt(" << dir << ") -> " << idevice_status_str(st) << "\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "vault-extract" && argi + 1 < argc) {
        std::string dir = argv[argi], pw = argv[argi + 1];
        std::string out_pfx = (argi + 2 < argc) ? argv[argi + 2] : "";
        idevice::BackupArtifacts art{};
        idevice_status_t st = idevice::BackupVault::extract_artifacts(dir, pw, art);
        if (st != IDEVICE_OK) {
            std::cerr << "vault-extract failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        if (!out_pfx.empty()) {
            { std::ofstream f(out_pfx + "_sms.html", std::ios::binary | std::ios::trunc); f << idevice::BackupVault::sms_to_html(art.messages); }
            { std::ofstream f(out_pfx + "_sms.csv", std::ios::binary | std::ios::trunc); f << idevice::BackupVault::sms_to_csv(art.messages); }
            { std::ofstream f(out_pfx + "_calls.csv", std::ios::binary | std::ios::trunc); f << idevice::BackupVault::calls_to_csv(art.calls); }
            { std::ofstream f(out_pfx + "_bookmarks.html", std::ios::binary | std::ios::trunc); f << idevice::BackupVault::bookmarks_to_html(art.bookmarks); }
        }
        if (json_mode) {
            std::cout << idevice::BackupVault::artifacts_to_json(art);
        } else {
            std::cout << "Extracted artifacts: messages=" << art.messages.size()
                      << " calls=" << art.calls.size()
                      << " bookmarks=" << art.bookmarks.size()
                      << " voicemails=" << art.voicemails.size()
                      << " voice_memos=" << art.voice_memos.size() << "\n";
            if (!out_pfx.empty()) {
                std::cout << "Wrote " << out_pfx << "_{sms.html,sms.csv,calls.csv,bookmarks.html}\n";
            }
        }
        return 0;
    }

    if (cmd == "ipsw-catalog" && argi < argc) {
        std::string pt = argv[argi];
        auto entries = idevice::FirmwareCatalogClient::lookup_signed_firmwares(pt);
        if (json_mode) {
            std::cout << idevice::FirmwareCatalogClient::catalog_to_json(entries);
        } else {
            std::cout << "Signed IPSW Catalog for " << pt << " (" << entries.size() << " entries):\n";
            for (const auto& e : entries) {
                std::cout << "  iOS " << e.version << " (" << e.build_id << ") "
                          << (e.signed_by_apple ? "[SIGNED] " : "[UNSIGNED] ") << e.url << "\n";
            }
        }
        return 0;
    }

    if (cmd == "verify-sha256" && argi + 1 < argc) {
        std::string fpath = argv[argi], expected = argv[argi + 1];
        std::string actual;
        bool ok = idevice::FirmwareCatalogClient::verify_ipsw_sha256(fpath, expected, &actual);
        if (json_mode) {
            std::cout << "{\"file\":\"" << json_esc_cli(fpath) << "\",\"actual_sha256\":\"" << actual
                      << "\",\"expected_sha256\":\"" << json_esc_cli(expected)
                      << "\",\"verified\":" << (ok ? "true" : "false") << "}\n";
        } else {
            std::cout << (ok ? "[VERIFIED] " : "[MISMATCH] ") << fpath << " sha256=" << actual << "\n";
        }
        return ok ? 0 : 1;
    }

    if (cmd == "check-app-update") {
        auto info = idevice::SelfUpdater::check_github_updates(idevice::SelfUpdater::kCurrentVersion, use_mock);
        if (json_mode) {
            std::cout << idevice::SelfUpdater::update_to_json(info);
        } else {
            std::cout << "CiderBus current=" << info.current_version
                      << " latest=" << info.latest_version
                      << (info.update_available ? " [UPDATE AVAILABLE]" : " [UP TO DATE]")
                      << " url=" << info.release_url << "\n";
        }
        return 0;
    }

    if (cmd == "gps-presets") {
        auto presets = idevice::GpxRouteSimulator::favorite_presets();
        if (json_mode) {
            std::cout << "[";
            for (size_t i = 0; i < presets.size(); ++i) {
                std::cout << (i ? "," : "") << "{\"name\":\"" << json_esc_cli(presets[i].name)
                          << "\",\"lat\":" << presets[i].lat << ",\"lon\":" << presets[i].lon << "}";
            }
            std::cout << "]\n";
        } else {
            for (const auto& p : presets) std::cout << "  " << p.name << ": " << p.lat << ", " << p.lon << "\n";
        }
        return 0;
    }

    if (cmd == "ipcc-inspect" && argi < argc) {
        idevice::CarrierBundleInfo info{};
        idevice_status_t st = idevice::CarrierBundleClient::inspect_ipcc(argv[argi], info);
        if (st != IDEVICE_OK) { std::cerr << "ipcc-inspect failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) std::cout << idevice::CarrierBundleClient::info_to_json(info);
        else std::cout << "Carrier Bundle: " << info.carrier_name << " (" << info.bundle_id
                       << " v" << info.bundle_version << ", " << info.entry_count << " entries)\n";
        return 0;
    }

    if (cmd == "dedupe-contacts" && argi + 1 < argc) {
        idevice::ContactDedupeStats stats{};
        idevice_status_t st = idevice::DataOptimizer::deduplicate_vcards(argv[argi], argv[argi + 1], stats);
        if (st != IDEVICE_OK) { std::cerr << "dedupe-contacts failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) std::cout << idevice::DataOptimizer::dedupe_to_json(stats);
        else std::cout << "Deduplicated " << stats.input_contacts << " -> " << stats.unique_contacts
                       << " unique contacts (" << stats.duplicates_merged << " duplicates merged)\n";
        return 0;
    }

    if (cmd == "compress-photos" && argi + 1 < argc) {
        std::string src = argv[argi], dst = argv[argi + 1];
        std::string bak = (argi + 2 < argc) ? argv[argi + 2] : "";
        idevice::PhotoCompressStats stats{};
        idevice_status_t st = idevice::DataOptimizer::compress_photo_batch(src, dst, bak, stats);
        if (st != IDEVICE_OK) { std::cerr << "compress-photos failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) std::cout << idevice::DataOptimizer::compress_to_json(stats);
        else std::cout << "Compressed " << stats.photos_processed << " photo(s), saved " << stats.bytes_saved << " B\n";
        return 0;
    }

    if (cmd == "ipa-resign" && argi + 1 < argc) {
        idevice::IpaResignOptions opts;
        opts.input_ipa_path  = argv[argi];
        opts.output_ipa_path = argv[argi + 1];
        if (argi + 2 < argc && std::string_view(argv[argi + 2]) != "-") opts.mobileprovision_path = argv[argi + 2];
        if (argi + 3 < argc && std::string_view(argv[argi + 3]) != "-") opts.certificate_path     = argv[argi + 3];
        if (argi + 4 < argc && std::string_view(argv[argi + 4]) != "-") opts.new_bundle_id        = argv[argi + 4];
        if (argi + 5 < argc) opts.new_display_name = argv[argi + 5];
        idevice::IpaResignResult res{};
        idevice_status_t st = idevice::IpaResigner::resign_ipa(opts, res);
        if (st != IDEVICE_OK) { std::cerr << "ipa-resign failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) std::cout << idevice::IpaResigner::result_to_json(res);
        else std::cout << "Re-signed IPA -> " << res.output_ipa_path << " (" << res.bundle_id
                       << ", sealed " << res.files_sealed << " files, " << res.output_bytes << " B)\n";
        return 0;
    }

#ifdef _WIN32
    if (cmd == "service") {
        SERVICE_TABLE_ENTRYA table[] = {
            { const_cast<LPSTR>(kServiceName), service_main },
            { nullptr, nullptr }
        };
        return StartServiceCtrlDispatcherA(table) ? 0 : 1;
    }
    if (cmd == "install-service") {
        return install_windows_service();
    }
    if (cmd == "uninstall-service") {
        return uninstall_windows_service();
    }
    if (cmd == "shell-register") {
        return register_shell_extension(true);
    }
    if (cmd == "shell-unregister") {
        return register_shell_extension(false);
    }
#endif

    auto ctx = make_context(use_mock);

    auto attach_pcap = [&](const std::shared_ptr<idevice::MuxSession>& sess) {
        if (!pcap_path.empty() && sess) {
            auto w = std::make_shared<idevice::PcapWriter>();
            if (w->open(pcap_path)) {
                sess->set_pcap_writer(std::move(w));
                std::cout << "Capturing USBMux packets to " << pcap_path << "\n";
            } else {
                std::cerr << "Warning: failed to open PCAP file " << pcap_path << "\n";
            }
        }
    };

    if ((cmd == "pair" || cmd == "unpair") && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        attach_pcap(sess);
        auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
        if (!ld) { std::cerr << "lockdownd connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::PairRecord rec;
        if (cmd == "pair") {
            st = ld->pair(rec);
            std::cout << "Pair -> " << idevice_status_str(st)
                      << " (HostID=" << rec.host_id << ")\n";
        } else {
            st = ld->unpair(rec);
            std::cout << "Unpair -> " << idevice_status_str(st) << "\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "afc" && argi + 1 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        attach_pcap(sess);
        auto afc = idevice::AfcClient::connect(sess, 5000, &st);
        if (!afc) { std::cerr << "AFC connect failed: " << idevice_status_str(st) << "\n"; return 1; }

        if (sub == "ls") {
            std::string path = (argi < argc) ? argv[argi] : "/";
            std::vector<std::string> entries;
            st = afc->read_directory(path, entries);
            if (st != IDEVICE_OK) { std::cerr << "afc ls failed: " << idevice_status_str(st) << "\n"; return 1; }
            for (const auto& name : entries) {
                std::string full = (path == "/") ? ("/" + name) : (path + "/" + name);
                idevice::AfcFileInfo fi{};
                afc->get_file_info(full, fi);
                std::cout << (fi.is_dir ? "[DIR]  " : "[FILE] ")
                          << std::setw(10) << fi.size << "  " << name << "\n";
            }
            return 0;
        }
        if (sub == "info") {
            if (argi < argc) {
                idevice::AfcFileInfo fi{};
                st = afc->get_file_info(argv[argi], fi);
                if (st != IDEVICE_OK) { std::cerr << "afc info failed: " << idevice_status_str(st) << "\n"; return 1; }
                for (const auto& [k, v] : fi.raw) std::cout << k << ": " << v << "\n";
            } else {
                std::map<std::string, std::string> dev_info;
                st = afc->get_device_info(dev_info);
                if (st != IDEVICE_OK) { std::cerr << "afc devinfo failed: " << idevice_status_str(st) << "\n"; return 1; }
                for (const auto& [k, v] : dev_info) std::cout << k << ": " << v << "\n";
            }
            return 0;
        }
        if (sub == "get" && argi + 1 < argc) {
            std::string remote = argv[argi], local = argv[argi + 1];
            std::vector<uint8_t> data;
            st = afc->read_file(remote, data);
            if (st != IDEVICE_OK) { std::cerr << "afc get failed: " << idevice_status_str(st) << "\n"; return 1; }
            if (!write_file_bytes(local, data)) { std::cerr << "Failed to write " << local << "\n"; return 1; }
            std::cout << "Downloaded " << data.size() << " bytes: " << remote << " -> " << local << "\n";
            return 0;
        }
        if (sub == "put" && argi + 1 < argc) {
            std::string local = argv[argi], remote = argv[argi + 1];
            std::vector<uint8_t> data;
            if (!read_file_bytes(local, data)) { std::cerr << "Failed to read " << local << "\n"; return 1; }
            st = afc->write_file(remote, data);
            if (st != IDEVICE_OK) { std::cerr << "afc put failed: " << idevice_status_str(st) << "\n"; return 1; }
            std::cout << "Uploaded " << data.size() << " bytes: " << local << " -> " << remote << "\n";
            return 0;
        }
        if (sub == "mkdir" && argi < argc) {
            st = afc->make_directory(argv[argi]);
            std::cout << "afc mkdir -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "rm" && argi < argc) {
            st = afc->remove_path(argv[argi]);
            std::cout << "afc rm -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        print_usage(argv[0]);
        return 1;
    }

    if (cmd == "syslog" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        std::string filter;
        size_t max_lines = 0;
        while (argi < argc) {
            std::string_view a = argv[argi];
            if (a == "--filter" && argi + 1 < argc) { filter = argv[argi + 1]; argi += 2; }
            else if (a == "--max" && argi + 1 < argc) { max_lines = std::stoul(argv[argi + 1]); argi += 2; }
            else ++argi;
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto sl = idevice::SyslogRelayClient::connect(sess, 5000, &st);
        if (!sl) { std::cerr << "syslog_relay connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        st = sl->stream([](const std::string& line) { std::cout << line << "\n"; }, g_stop, filter, max_lines);
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "diagnostics" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        std::string action = (argi < argc) ? argv[argi] : "battery";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto diag = idevice::DiagnosticsClient::connect(sess, 5000, &st);
        if (!diag) { std::cerr << "diagnostics_relay connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (action == "battery") {
            idevice::BatteryInfo bi{};
            st = diag->get_battery_diagnostics(bi);
            if (st != IDEVICE_OK) { std::cerr << "battery diagnostics failed: " << idevice_status_str(st) << "\n"; return 1; }
            std::cout << "Capacity:       " << bi.current_capacity << "%\n"
                      << "Charging:       " << (bi.is_charging ? "Yes" : "No") << "\n"
                      << "CycleCount:     " << bi.cycle_count << "\n"
                      << "DesignCapacity: " << bi.design_capacity_mah << " mAh\n"
                      << "MaxCapacity:    " << bi.max_capacity_mah << " mAh\n"
                      << "Voltage:        " << bi.voltage_mv << " mV\n"
                      << "Temperature:    " << std::fixed << std::setprecision(2) << bi.temperature_c << " C\n";
            return 0;
        }
        if (action == "restart")  st = diag->restart();
        else if (action == "shutdown") st = diag->shutdown();
        else if (action == "sleep")    st = diag->sleep();
        else { print_usage(argv[0]); return 1; }
        std::cout << "diagnostics " << action << " -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "apps" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        std::string app_type = (argi < argc) ? argv[argi++] : "Any";
        std::string fmt      = (argi < argc) ? argv[argi++] : "text";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto ip = idevice::InstallProxyClient::connect(sess, 5000, &st);
        if (!ip) { std::cerr << "installation_proxy connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        std::vector<idevice::InstalledAppInfo> apps;
        st = ip->browse_apps(app_type, apps);
        if (st != IDEVICE_OK) { std::cerr << "browse_apps failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode || fmt == "json") std::cout << idevice::InstallProxyClient::to_json(apps);
        else if (fmt == "csv") std::cout << idevice::InstallProxyClient::to_csv(apps);
        else {
            for (const auto& a : apps) {
                std::cout << "[" << a.app_type << "] " << a.bundle_id
                          << " (" << a.display_name << " v" << a.short_version << ")"
                          << (a.file_sharing_enabled ? " [FileSharing]" : "") << "\n";
            }
        }
        return 0;
    }

    if ((cmd == "backup" || cmd == "restore") && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string dir = argv[argi + 1];
        bool incr = (argi + 2 < argc && std::string_view(argv[argi + 2]) == "--incremental");
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        attach_pcap(sess);
        std::string udid = "00008110-001A2B3C4D5E6F7A";
        if (auto ld = idevice::LockdownClient::connect(sess)) {
            idevice::LockdownDeviceInfo di{};
            if (ld->get_device_info(di) == IDEVICE_OK && !di.udid.empty()) udid = di.udid;
        }
        auto mb = idevice::MobileBackup2Client::connect(sess, 5000, &st);
        if (!mb) { std::cerr << "mobilebackup2 connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::BackupSummary sum{};
        if (cmd == "backup") {
            st = mb->backup_to_directory(udid, dir, incr, sum);
        } else {
            st = mb->restore_from_directory(udid, dir, sum);
        }
        if (st != IDEVICE_OK) { std::cerr << cmd << " failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) std::cout << idevice::MobileBackup2Client::summary_to_json(sum);
        else std::cout << cmd << " complete: " << sum.file_count << " file(s), " << sum.total_bytes << " bytes (" << udid << ")\n";
        return 0;
    }

    if (cmd == "ipa-install" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string ipa = argv[argi + 1];
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto ip = idevice::InstallProxyClient::connect(sess, 5000, &st);
        if (!ip) { std::cerr << "installation_proxy failed: " << idevice_status_str(st) << "\n"; return 1; }
        st = ip->install_ipa(sess, ipa, [&](int pct, const std::string& msg) {
            if (!json_mode) std::cout << "[" << pct << "%] " << msg << "\n";
        });
        if (json_mode) std::cout << "{\"command\":\"ipa-install\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "ipa-install -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "app-uninstall" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string bid = argv[argi + 1];
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto ip = idevice::InstallProxyClient::connect(sess, 5000, &st);
        if (!ip) { std::cerr << "installation_proxy failed: " << idevice_status_str(st) << "\n"; return 1; }
        st = ip->uninstall_app(bid);
        if (json_mode) std::cout << "{\"command\":\"app-uninstall\",\"bundle_id\":\"" << json_esc_cli(bid) << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "app-uninstall(" << bid << ") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "app-files" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string bid = argv[argi + 1];
        std::string path = (argi + 2 < argc) ? argv[argi + 2] : "/";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto afc = idevice::HouseArrestClient::open_app_afc(sess, bid, false, 5000, &st);
        if (!afc) { std::cerr << "house_arrest failed: " << idevice_status_str(st) << "\n"; return 1; }
        std::vector<std::string> entries;
        st = afc->read_directory(path, entries);
        if (st != IDEVICE_OK) { std::cerr << "read_directory failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) {
            std::cout << "[";
            for (size_t i = 0; i < entries.size(); ++i) std::cout << (i ? "," : "") << "\"" << json_esc_cli(entries[i]) << "\"";
            std::cout << "]\n";
        } else {
            for (const auto& e : entries) std::cout << "  " << e << "\n";
        }
        return 0;
    }

    if (cmd == "screenshot" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string out_path = argv[argi + 1];
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto ss = idevice::ScreenshotClient::connect(sess, 5000, &st);
        if (!ss) { std::cerr << "screenshotr connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        st = ss->capture_to_file(out_path);
        if (json_mode) std::cout << "{\"file\":\"" << json_esc_cli(out_path) << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "Screenshot saved to " << out_path << " -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if ((cmd == "crashes" || cmd == "crashes-zip") && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto cr = idevice::CrashReportClient::connect(sess, 5000, &st);
        if (!cr) { std::cerr << "crashreportcopymobile failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (cmd == "crashes") {
            std::string filt = (argi + 1 < argc) ? argv[argi + 1] : "";
            std::vector<idevice::CrashReportEntry> list;
            st = cr->list_reports(list, filt);
            if (st != IDEVICE_OK) return 1;
            if (json_mode) std::cout << idevice::CrashReportClient::to_json(list);
            else for (const auto& r : list) std::cout << "  " << r.path << " (" << r.size << " B)\n";
            return 0;
        }
        if (argi + 1 >= argc) { print_usage(argv[0]); return 1; }
        std::string zip_out = argv[argi + 1];
        std::string filt = (argi + 2 < argc) ? argv[argi + 2] : "";
        size_t count = 0;
        st = cr->export_zip(zip_out, filt, &count);
        if (json_mode) std::cout << "{\"zip\":\"" << json_esc_cli(zip_out) << "\",\"count\":" << count << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "Exported " << count << " crash report(s) to " << zip_out << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "ddi" && argi + 1 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto im = idevice::ImageMounterClient::connect(sess, 5000, &st);
        if (!im) { std::cerr << "mobile_image_mounter failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (sub == "list") {
            std::vector<idevice::MountedImageInfo> imgs;
            st = im->lookup_images("Developer", imgs);
            if (json_mode) std::cout << idevice::ImageMounterClient::to_json(imgs);
            else {
                std::cout << "Mounted Developer Images: " << imgs.size() << "\n";
                for (const auto& m : imgs) std::cout << "  [" << m.image_type << "] sig=" << m.signature_hex << "\n";
            }
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "mount" && argi < argc) {
            std::string dmg = argv[argi];
            std::string sig = (argi + 1 < argc) ? argv[argi + 1] : "";
            st = im->mount_image(dmg, sig);
            std::cout << "ddi mount -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "unmount") {
            st = im->unmount_image();
            std::cout << "ddi unmount -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        return 1;
    }

    if ((cmd == "procs" || cmd == "launch" || cmd == "kill") && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto pi = idevice::ProcessInspectorClient::connect(sess, 5000, &st);
        if (!pi) { std::cerr << "instruments.remoteserver failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (cmd == "procs") {
            std::vector<idevice::DeviceProcessInfo> procs;
            st = pi->list_processes(procs);
            if (json_mode) std::cout << idevice::ProcessInspectorClient::to_json(procs);
            else for (const auto& p : procs) std::cout << std::setw(6) << p.pid << "  " << p.name << (p.bundle_id.empty() ? "" : (" (" + p.bundle_id + ")")) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (cmd == "launch" && argi + 1 < argc) {
            int pid = 0;
            st = pi->launch_app(argv[argi + 1], pid);
            if (json_mode) std::cout << "{\"pid\":" << pid << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
            else std::cout << "Launched PID=" << pid << " -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (cmd == "kill" && argi + 1 < argc) {
            st = pi->kill_process(std::stoi(argv[argi + 1]));
            std::cout << "kill -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        return 1;
    }

    if (cmd == "profiles" && argi + 1 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        auto pm = idevice::ProfileManagerClient::connect(sess, 5000, &st);
        if (!pm) { std::cerr << "misagent connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (sub == "list") {
            std::vector<idevice::DeviceProfileInfo> profs;
            st = pm->list_profiles(profs);
            if (json_mode) std::cout << idevice::ProfileManagerClient::to_json(profs);
            else for (const auto& p : profs) std::cout << "  [" << p.type << "] " << p.uuid << "  " << p.name << " (exp " << p.expiration << ")\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "install" && argi < argc) {
            st = pm->install_profile(argv[argi]);
            std::cout << "profiles install -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "remove" && argi < argc) {
            st = pm->remove_profile(argv[argi]);
            std::cout << "profiles remove -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        return 1;
    }

    if (cmd == "gps" && argi + 2 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        double lat = std::stod(argv[argi + 1]), lon = std::stod(argv[argi + 2]);
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) return 1;
        auto loc = idevice::LocationSimulatorClient::connect(sess, 5000, &st);
        if (!loc) return 1;
        st = loc->set_location(lat, lon);
        if (json_mode) std::cout << "{\"lat\":" << lat << ",\"lon\":" << lon << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "GPS simulated (" << lat << ", " << lon << ") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "gps-clear" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) return 1;
        auto loc = idevice::LocationSimulatorClient::connect(sess, 5000, &st);
        if (!loc) return 1;
        st = loc->clear_location();
        std::cout << "GPS cleared -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "list") {
        auto devs = ctx->enumerate();
        if (json_mode) {
            std::cout << "{\"transport\":\"" << json_esc_cli(ctx->transport()->name()) << "\",\"devices\":[\n";
            for (size_t i = 0; i < devs.size(); ++i) {
                const auto& d = devs[i];
                std::cout << "  {\"id\":" << d.device_id
                          << ",\"vid\":" << d.vendor_id
                          << ",\"pid\":" << d.product_id
                          << ",\"mode\":\"" << idevice_mode_str(d.mode)
                          << "\",\"serial\":\"" << json_esc_cli(d.serial)
                          << "\",\"udid\":\"" << json_esc_cli(d.meta.udid) << "\"}"
                          << (i + 1 < devs.size() ? "," : "") << "\n";
            }
            std::cout << "]}\n";
            return 0;
        }
        std::cout << "Transport: " << ctx->transport()->name()
                  << " (" << devs.size() << " device(s))\n";
        for (const auto& d : devs) {
            std::cout << "  [" << d.device_id << "] "
                      << "VID=0x" << std::hex << std::setw(4) << std::setfill('0') << d.vendor_id
                      << " PID=0x" << std::setw(4) << d.product_id << std::dec
                      << " Mode=" << idevice_mode_str(d.mode)
                      << " Serial=\"" << d.serial << "\"";
            if (!d.meta.udid.empty()) std::cout << " UDID=" << d.meta.udid;
            if (d.meta.ecid) std::cout << " ECID=0x" << std::hex << *d.meta.ecid << std::dec;
            std::cout << "\n";
        }
        return 0;
    }

    if (cmd == "watch") {
        bool notify_on = false;
        bool open_exp  = false;
        while (argi < argc) {
            std::string_view fl = argv[argi++];
            if (fl == "--notify")        notify_on = true;
            else if (fl == "--open-explorer") open_exp = true;
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        idevice::HotplugMonitor mon(ctx);
        std::cout << "Watching Apple USB devices"
                  << (notify_on ? " [notify=ON]" : "")
                  << (open_exp ? " [auto-open-explorer=ON]" : "")
                  << " (Ctrl+C to stop)...\n";
        mon.start(
            [notify_on, open_exp](const idevice::DeviceDescriptor& d) {
                std::cout << "[ATTACH] id=" << d.device_id
                          << " mode=" << idevice_mode_str(d.mode)
                          << " serial=\"" << d.serial << "\"\n";
                if (notify_on) {
                    std::cout << "[NOTIFY] CiderBus: Apple Device #" << d.device_id
                              << " (" << idevice_mode_str(d.mode) << ") connected!\n";
                }
                if (open_exp) {
#ifdef _WIN32
                    std::string target = std::string("::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::") + CIDERBUS_SHELL_CLSID_STR;
                    ShellExecuteA(nullptr, "open", "explorer.exe", target.c_str(), nullptr, SW_SHOWNORMAL);
#endif
                    std::cout << "[EXPLORER] Opening CiderBus Apple Devices in Explorer...\n";
                }
            },
            [](uint32_t id) {
                std::cout << "[DETACH] id=" << id << "\n";
            },
            250);
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        mon.stop();
        return 0;
    }

    if (cmd == "ipsw-inspect" && argi < argc) {
        idevice::IpswManifestInfo m{};
        idevice_status_t st = idevice::IpswRestoreManager::inspect_ipsw(argv[argi], m);
        if (st != IDEVICE_OK) { std::cerr << "ipsw-inspect failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) {
            std::cout << idevice::IpswRestoreManager::manifest_to_json(m);
        } else {
            std::cout << "IPSW: " << m.product_type << " iOS " << m.product_version
                      << " (" << m.build_version << ") entries=" << m.entry_count
                      << " size=" << m.archive_size_bytes << " B\n";
        }
        return 0;
    }

    if (cmd == "check-update" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string ptype = "iPhone15,2", pver = "17.5";
        if (auto sess = ctx->open_mux(id)) {
            if (auto ld = idevice::LockdownClient::connect(sess)) {
                idevice::LockdownDeviceInfo di{};
                if (ld->get_device_info(di) == IDEVICE_OK) {
                    if (!di.product_type.empty()) ptype = di.product_type;
                    if (!di.product_version.empty()) pver = di.product_version;
                }
            }
        }
        auto u = idevice::IpswRestoreManager::check_for_update(ptype, pver);
        if (json_mode) {
            std::cout << idevice::IpswRestoreManager::update_to_json(u);
        } else {
            std::cout << u.product_type << ": current=" << u.current_version
                      << " latest=" << u.latest_version << " (" << u.latest_build << ")"
                      << (u.update_available ? " [UPDATE AVAILABLE]" : " [UP TO DATE]") << "\n";
        }
        return 0;
    }

    if (cmd == "restore-ipsw" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string ipsw = argv[argi + 1];
        bool erase = (argi + 2 < argc && std::string_view(argv[argi + 2]) == "--erase");
        idevice_status_t st = idevice::IpswRestoreManager::restore_or_update(
            ctx, id, ipsw, !erase, [](int pct, const std::string& stage) {
                std::cout << "[" << pct << "%] " << stage << "\n";
            });
        std::cout << "restore-ipsw -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "admin-status" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::DeviceAdminStatus as{};
        st = idevice::ItunesAdminClient::get_admin_status(sess, as);
        if (st != IDEVICE_OK) { std::cerr << "admin-status failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) {
            std::cout << idevice::ItunesAdminClient::status_to_json(as);
        } else {
            std::cout << "DeviceName:      " << as.device_name << "\n"
                      << "ActivationState: " << as.activation_state << "\n"
                      << "WiFiSync:        " << (as.wifi_sync_enabled ? "Enabled" : "Disabled") << "\n"
                      << "BackupEncrypted: " << (as.backup_encrypted ? "Enabled" : "Disabled") << "\n";
        }
        return 0;
    }

    if (cmd == "rename" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        auto sess = ctx->open_mux(id);
        idevice_status_t st = sess ? idevice::ItunesAdminClient::rename_device(sess, argv[argi + 1]) : IDEVICE_ERR_IO;
        std::cout << "rename -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "wifi-sync" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        bool on = (std::string_view(argv[argi + 1]) == "on" || std::string_view(argv[argi + 1]) == "1" || std::string_view(argv[argi + 1]) == "true");
        auto sess = ctx->open_mux(id);
        idevice_status_t st = sess ? idevice::ItunesAdminClient::set_wifi_sync(sess, on) : IDEVICE_ERR_IO;
        std::cout << "wifi-sync (" << (on ? "on" : "off") << ") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "backup-encrypt" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        bool on = (std::string_view(argv[argi + 1]) == "on" || std::string_view(argv[argi + 1]) == "1" || std::string_view(argv[argi + 1]) == "true");
        std::string pw = (argi + 2 < argc) ? argv[argi + 2] : "ciderbus";
        auto sess = ctx->open_mux(id);
        idevice_status_t st = sess ? idevice::ItunesAdminClient::set_backup_encryption(sess, on, pw) : IDEVICE_ERR_IO;
        std::cout << "backup-encrypt (" << (on ? "on" : "off") << ") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "activate" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        bool on = (argi + 1 >= argc || std::string_view(argv[argi + 1]) != "off");
        auto sess = ctx->open_mux(id);
        idevice_status_t st = sess ? idevice::ItunesAdminClient::activate_device(sess, on) : IDEVICE_ERR_IO;
        std::cout << "activate (" << (on ? "on" : "off") << ") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "storage" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
        if (!media) { std::cerr << "MediaSync failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::StorageUsageBreakdown u{};
        st = media->get_storage_breakdown(u);
        if (st != IDEVICE_OK) return 1;
        if (json_mode) {
            std::cout << idevice::MediaSyncClient::storage_to_json(u);
        } else {
            std::cout << "Total: " << u.total_bytes << " B | Free: " << u.free_bytes
                      << " B | Audio: " << u.audio_bytes << " B | Photos: " << u.photo_bytes
                      << " B | Apps: " << u.apps_bytes << " B | Books: " << u.books_bytes << " B\n";
        }
        return 0;
    }

    if (cmd == "media" && argi + 1 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
        if (!media) { std::cerr << "MediaSync failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (sub == "list") {
            std::vector<idevice::MediaTrackInfo> tracks;
            st = media->list_tracks(tracks);
            if (json_mode) std::cout << idevice::MediaSyncClient::tracks_to_json(tracks);
            else {
                for (const auto& t : tracks) {
                    std::cout << "  #" << t.track_id << " [" << t.media_type << "] " << t.title
                              << " - " << t.artist << " (" << t.remote_path << ")\n";
                }
            }
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "sync" && argi < argc) {
            idevice::MediaTrackInfo meta{}, synced{};
            meta.title  = (argi + 1 < argc) ? argv[argi + 1] : argv[argi];
            meta.artist = (argi + 2 < argc) ? argv[argi + 2] : "CiderBus";
            st = media->sync_track(argv[argi], meta, synced);
            std::cout << "media sync #" << synced.track_id << " -> " << synced.remote_path
                      << " (" << idevice_status_str(st) << ")\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "export" && argi + 1 < argc) {
            uint32_t tid = static_cast<uint32_t>(std::stoul(argv[argi]));
            st = media->export_track(tid, argv[argi + 1]);
            std::cout << "media export -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "rm" && argi < argc) {
            uint32_t tid = static_cast<uint32_t>(std::stoul(argv[argi]));
            st = media->remove_track(tid);
            std::cout << "media rm -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "playlist" && argi < argc) {
            std::string pname = argv[argi++];
            std::vector<uint32_t> tids;
            while (argi < argc) tids.push_back(static_cast<uint32_t>(std::stoul(argv[argi++])));
            st = media->create_playlist(pname, tids);
            std::cout << "media playlist -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        return 1;
    }

    if ((cmd == "ringtones" || cmd == "books") && argi + 1 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
        if (!media) return 1;
        if (sub == "list") {
            std::vector<std::string> items;
            st = (cmd == "ringtones") ? media->list_ringtones(items) : media->list_books(items);
            for (const auto& s : items) std::cout << "  " << s << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "sync" && argi < argc) {
            st = (cmd == "ringtones") ? media->sync_ringtone(argv[argi], "") : media->sync_book(argv[argi]);
            std::cout << cmd << " sync -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        return 1;
    }

    if (cmd == "photos" && argi + 2 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
        if (!media) return 1;
        if (sub == "import") {
            size_t cnt = 0;
            st = media->import_camera_roll(argv[argi], cnt);
            std::cout << "photos import: " << cnt << " photo(s) -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "sync") {
            std::string album = (argi + 1 < argc) ? argv[argi + 1] : "CiderBus";
            st = media->sync_photo_album(argv[argi], album);
            std::cout << "photos sync -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        return 1;
    }

    if ((cmd == "contacts" || cmd == "calendars" || cmd == "notes") && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        std::string out_file = (argi < argc) ? argv[argi] : "";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto ms = sess ? idevice::MobileSyncClient::connect(sess, 5000, &st) : nullptr;
        if (!ms) { std::cerr << "mobilesync connect failed: " << idevice_status_str(st) << "\n"; return 1; }
        std::string body;
        if (cmd == "contacts") {
            std::vector<idevice::ContactRecord> v;
            st = ms->fetch_contacts(v);
            body = idevice::MobileSyncClient::contacts_to_vcard(v);
        } else if (cmd == "calendars") {
            std::vector<idevice::CalendarEventRecord> v;
            st = ms->fetch_calendars(v);
            body = idevice::MobileSyncClient::calendars_to_ics(v);
        } else {
            std::vector<idevice::NoteRecord> v;
            st = ms->fetch_notes(v);
            body = idevice::MobileSyncClient::notes_to_json(v);
        }
        if (st != IDEVICE_OK) return 1;
        if (!out_file.empty()) {
            std::vector<uint8_t> bytes(body.begin(), body.end());
            if (!write_file_bytes(out_file, bytes)) return 1;
            std::cout << "Exported " << cmd << " -> " << out_file << "\n";
        } else {
            std::cout << body;
        }
        return 0;
    }

    if (cmd == "info" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) {
            std::cerr << "open_mux(" << id << ") failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        attach_pcap(sess);
        auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
        if (!ld) {
            std::cerr << "lockdownd connect failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        idevice::LockdownDeviceInfo info{};
        st = ld->get_device_info(info);
        if (st != IDEVICE_OK) {
            std::cerr << "lockdownd get_device_info failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        if (json_mode) {
            std::cout << "{\"device_name\":\"" << json_esc_cli(info.device_name)
                      << "\",\"product_type\":\"" << json_esc_cli(info.product_type)
                      << "\",\"product_version\":\"" << json_esc_cli(info.product_version)
                      << "\",\"build_version\":\"" << json_esc_cli(info.build_version)
                      << "\",\"hardware_model\":\"" << json_esc_cli(info.hardware_model)
                      << "\",\"serial_number\":\"" << json_esc_cli(info.serial_number)
                      << "\",\"udid\":\"" << json_esc_cli(info.udid)
                      << "\",\"cpu\":\"" << json_esc_cli(info.cpu_architecture)
                      << "\",\"tls_backend\":\"" << json_esc_cli(ld->tls_backend())
                      << "\",\"usbmux_version\":" << sess->protocol_version() << "}\n";
            return 0;
        }
        std::cout << "DeviceName:      " << info.device_name << "\n"
                  << "ProductType:     " << info.product_type << "\n"
                  << "ProductVersion:  " << info.product_version << "\n"
                  << "BuildVersion:    " << info.build_version << "\n"
                  << "HardwareModel:   " << info.hardware_model << "\n"
                  << "SerialNumber:    " << info.serial_number << "\n"
                  << "UniqueDeviceID:  " << info.udid << "\n"
                  << "CPUArchitecture: " << info.cpu_architecture << "\n"
                  << "TLSBackend:      " << ld->tls_backend() << "\n"
                  << "USBMuxProtocol:  v" << sess->protocol_version() << "\n";
        return 0;
    }

    if (cmd == "enter-recovery" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) {
            std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        attach_pcap(sess);
        auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
        if (!ld) {
            std::cerr << "lockdownd connect failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = ld->enter_recovery();
        std::cout << "EnterRecovery -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "proxy" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string spec = argv[argi + 1];
        size_t colon = spec.find(':');
        if (colon == std::string::npos) {
            std::cerr << "Expected <local_port>:<device_port> (e.g. 2222:22)\n";
            return 1;
        }
        uint16_t lport = static_cast<uint16_t>(std::stoul(spec.substr(0, colon)));
        uint16_t dport = static_cast<uint16_t>(std::stoul(spec.substr(colon + 1)));

        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) {
            std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        attach_pcap(sess);

        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);

        idevice::PortProxy proxy(sess, dport);
        if (!proxy.start(lport)) {
            std::cerr << "Failed to bind local TCP port " << lport << "\n";
            return 1;
        }
        std::cout << "Forwarding 127.0.0.1:" << proxy.local_port()
                  << " -> device[" << id << "]:" << dport << " (Ctrl+C to stop)\n";
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        proxy.stop();
        return 0;
    }

    if (cmd == "daemon") {
        uint16_t port = 27015;
        while (argi < argc) {
            std::string_view arg = argv[argi];
            if (arg == "--unix" && argi + 1 < argc) {
                unix_path = argv[argi + 1];
                argi += 2;
            } else {
                port = static_cast<uint16_t>(std::stoul(argv[argi]));
                ++argi;
            }
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);

        idevice::MuxDaemon daemon(ctx);
        if (!pcap_path.empty()) {
            if (daemon.enable_pcap(pcap_path)) {
                std::cout << "PCAP capture enabled: " << pcap_path << "\n";
            } else {
                std::cerr << "Failed to open PCAP file: " << pcap_path << "\n";
            }
        }
        if (!unix_path.empty()) {
            if (!daemon.start_unix(unix_path)) {
                std::cerr << "Failed to bind Unix domain socket " << unix_path << "\n";
                return 1;
            }
            daemon.scan_devices();
            std::cout << "CiderBus usbmuxd listening on unix://" << daemon.unix_socket_path()
                      << " (transport=" << ctx->transport()->name() << ")\n";
        } else {
            if (!daemon.start_tcp(port)) {
                std::cerr << "Failed to bind TCP port " << port << "\n";
                return 1;
            }
            daemon.scan_devices();
            std::cout << "CiderBus usbmuxd listening on 127.0.0.1:" << daemon.bound_port()
                      << " (transport=" << ctx->transport()->name() << ")\n";
        }
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        daemon.stop();
        return 0;
    }

    if (cmd == "exit-recovery" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto rec = ctx->open_recovery(id, &st);
        if (!rec) {
            std::cerr << "open_recovery failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = rec->exit_recovery();
        std::cout << "exit_recovery -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "recovery" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string rcmd = argv[argi + 1];
        idevice_status_t st = IDEVICE_OK;
        auto rec = ctx->open_recovery(id, &st);
        if (!rec) {
            std::cerr << "open_recovery failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = rec->send_command(rcmd);
        std::cout << "send_command(\"" << rcmd << "\") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "recovery-getenv" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string var = argv[argi + 1];
        idevice_status_t st = IDEVICE_OK;
        auto rec = ctx->open_recovery(id, &st);
        if (!rec) {
            std::cerr << "open_recovery failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        std::string val;
        st = rec->getenv(var, val);
        if (st != IDEVICE_OK) {
            std::cerr << "getenv failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        std::cout << var << "=" << val << "\n";
        return 0;
    }

    if (cmd == "recovery-upload" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::vector<uint8_t> data;
        if (!read_file_bytes(argv[argi + 1], data)) {
            std::cerr << "Failed to read file: " << argv[argi + 1] << "\n";
            return 1;
        }
        idevice_status_t st = IDEVICE_OK;
        auto rec = ctx->open_recovery(id, &st);
        if (!rec) {
            std::cerr << "open_recovery failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = rec->send_buffer(data, [](size_t sent, size_t total) {
            std::cout << "\rUploading: " << sent << "/" << total << " bytes" << std::flush;
        });
        std::cout << "\nrecovery-upload -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "dfu-status" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto dfu = ctx->open_dfu(id, &st);
        if (!dfu) {
            std::cerr << "open_dfu failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        idevice::DfuStatus ds{};
        st = dfu->get_status(ds);
        if (st != IDEVICE_OK) {
            std::cerr << "DFU GETSTATUS failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        std::cout << "DFU status=" << static_cast<int>(ds.status)
                  << " state=" << static_cast<int>(ds.state)
                  << " poll_timeout=" << ds.poll_timeout_ms << "ms\n";
        return 0;
    }

    if (cmd == "dfu-send" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::vector<uint8_t> data;
        if (!read_file_bytes(argv[argi + 1], data)) {
            std::cerr << "Failed to read file: " << argv[argi + 1] << "\n";
            return 1;
        }
        idevice_status_t st = IDEVICE_OK;
        auto dfu = ctx->open_dfu(id, &st);
        if (!dfu) {
            std::cerr << "open_dfu failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = dfu->send_image(data, [](size_t sent, size_t total) {
            std::cout << "\rDFU Upload: " << sent << "/" << total << " bytes" << std::flush;
        });
        std::cout << "\ndfu-send -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "dfu-abort" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto dfu = ctx->open_dfu(id, &st);
        if (!dfu) {
            std::cerr << "open_dfu failed: " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = dfu->abort();
        std::cout << "dfu-abort -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "battery-forecast" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string hist_csv = (argi + 1 < argc) ? argv[argi + 1] : "ciderbus_battery_history.csv";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::BatterySnapshot snap{};
        idevice::ChargerAuditInfo chg{};
        st = idevice::BatteryAnalyticsEngine::capture_snapshot(sess, snap, chg);
        if (st != IDEVICE_OK) { std::cerr << "battery-forecast failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::BatteryAnalyticsEngine::append_history_csv(hist_csv, snap);
        std::vector<idevice::BatterySnapshot> hist;
        idevice::BatteryAnalyticsEngine::load_history_csv(hist_csv, hist, snap.udid);
        auto fc = idevice::BatteryAnalyticsEngine::compute_forecast(hist);
        if (json_mode) {
            std::cout << idevice::BatteryAnalyticsEngine::forecast_to_json(fc);
        } else {
            std::cout << "Battery Health: " << std::fixed << std::setprecision(1) << fc.current_health_pct
                      << "% (" << snap.cycle_count << " cycles, " << snap.max_mah << "/" << snap.design_mah << " mAh)\n"
                      << "Samples: " << fc.sample_count << " | Loss/100 cycles: " << fc.loss_per_100_cycles
                      << "% | Est. cycles to 80%: " << fc.est_cycles_to_80pct
                      << " | Est. days: " << fc.est_days_to_80pct
                      << " | Status: " << fc.status << "\n";
        }
        return 0;
    }

    if (cmd == "charger-audit" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::BatterySnapshot snap{};
        idevice::ChargerAuditInfo chg{};
        st = idevice::BatteryAnalyticsEngine::capture_snapshot(sess, snap, chg);
        if (st != IDEVICE_OK) { std::cerr << "charger-audit failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) {
            std::cout << idevice::BatteryAnalyticsEngine::charger_to_json(chg);
        } else {
            std::cout << "Charger: " << chg.adapter_name << " (" << chg.family << ")\n"
                      << "Rated: " << chg.rated_watts << "W | Live: " << chg.voltage_mv << " mV @ "
                      << chg.current_ma << " mA (" << std::fixed << std::setprecision(1) << chg.measured_watts
                      << " W) | Verdict: " << chg.verdict << "\n";
        }
        return 0;
    }

    if (cmd == "hw-report" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string out_path = argv[argi + 1];
        std::string hist_csv = (argi + 2 < argc) ? argv[argi + 2] : "";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::HardwareInspectionReport rep{};
        st = idevice::BatteryAnalyticsEngine::generate_inspection_report(sess, hist_csv, rep);
        if (st != IDEVICE_OK) { std::cerr << "hw-report failed: " << idevice_status_str(st) << "\n"; return 1; }
        bool want_json = json_mode || (out_path.size() >= 5 && out_path.substr(out_path.size() - 5) == ".json");
        std::string content = want_json
            ? idevice::BatteryAnalyticsEngine::report_to_json(rep)
            : idevice::BatteryAnalyticsEngine::report_to_html(rep);
        std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) { std::cerr << "Failed to write " << out_path << "\n"; return 1; }
        ofs << content;
        ofs.close();
        if (json_mode) {
            std::cout << content;
        } else {
            std::cout << "Hardware inspection report written to " << out_path
                      << " (" << content.size() << " B, factory=" << rep.factory_origin << ")\n";
        }
        return 0;
    }

    if (cmd == "mount-drive" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        char drive_letter = (argi + 1 < argc && argv[argi + 1][0]) ? argv[argi + 1][0] : 'I';
        uint16_t port = (argi + 2 < argc) ? static_cast<uint16_t>(std::stoul(argv[argi + 2])) : 0u;
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::AfcWebDavServer dav(sess);
        if (!dav.start(port)) { std::cerr << "Failed to start AFC WebDAV server\n"; return 1; }
        idevice::AfcWebDavServer::mount_drive_letter(drive_letter, dav.bound_port());
        std::cout << "AFC WebDAV mounted (" << drive_letter << ":) on " << dav.base_url() << " (Ctrl+C to unmount)\n";
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        idevice::AfcWebDavServer::unmount_drive_letter(drive_letter);
        dav.stop();
        return 0;
    }

    if (cmd == "mirror" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string out_avi = argv[argi + 1];
        size_t max_frames = (argi + 2 < argc) ? static_cast<size_t>(std::stoul(argv[argi + 2])) : 4u;
        if (max_frames == 0) max_frames = 1;
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        std::vector<std::vector<uint8_t>> jpegs;
        std::mutex fmu;
        idevice::ScreenMirrorSession mir(sess);
        mir.start([&](const idevice::MirrorFrame& f) {
            std::vector<uint8_t> jpg;
            if (idevice::MediaTranscoder::convert_heic_to_jpeg(f.png_bytes, jpg)) {
                std::lock_guard<std::mutex> lk(fmu);
                if (jpegs.size() < max_frames) jpegs.push_back(std::move(jpg));
            }
        }, 50);
        for (int waited = 0; waited < 200; ++waited) {
            {
                std::lock_guard<std::mutex> lk(fmu);
                if (jpegs.size() >= max_frames) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        mir.stop();
        st = idevice::ScreenMirrorSession::write_mjpeg_avi(out_avi, jpegs, 16, 16, 4);
        if (json_mode) {
            std::cout << "{\"avi\":\"" << json_esc_cli(out_avi) << "\",\"frames\":" << jpegs.size()
                      << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        } else {
            std::cout << "Recorded " << jpegs.size() << " frame(s) to " << out_avi
                      << " -> " << idevice_status_str(st) << "\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "auto-backup" && argi < argc) {
        idevice::AutoBackupConfig cfg;
        cfg.backup_root_dir = argv[argi++];
        bool run_once = false;
        while (argi < argc) {
            std::string_view fl = argv[argi++];
            if (fl == "--keep" && argi < argc) cfg.keep_last_n = static_cast<size_t>(std::stoul(argv[argi++]));
            else if (fl == "--once") run_once = true;
            else if (fl == "--interval" && argi < argc) cfg.interval_sec = static_cast<uint32_t>(std::stoul(argv[argi++]));
        }
        idevice::AutoBackupScheduler sched(ctx, cfg);
        if (run_once) {
            size_t n = sched.run_once([&](const std::string& udid, idevice_status_t st, const idevice::BackupSummary& sum) {
                if (!json_mode) {
                    std::cout << "  [AutoBackup] " << udid << " -> " << idevice_status_str(st)
                              << " (" << sum.file_count << " files)\n";
                }
            });
            if (json_mode) {
                std::cout << "{\"root\":\"" << json_esc_cli(cfg.backup_root_dir)
                          << "\",\"devices_backed_up\":" << n << ",\"keep_last_n\":" << cfg.keep_last_n << "}\n";
            } else {
                std::cout << "AutoBackup pass completed (" << n << " device(s) backed up)\n";
            }
            return 0;
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        sched.start([](const std::string& udid, idevice_status_t st, const idevice::BackupSummary& sum) {
            std::cout << "[AutoBackup] " << udid << " -> " << idevice_status_str(st)
                      << " (" << sum.file_count << " files)\n";
        });
        std::cout << "Scheduled AutoBackup running into " << cfg.backup_root_dir
                  << " (keep=" << cfg.keep_last_n << ", interval=" << cfg.interval_sec << "s; Ctrl+C to stop)\n";
        while (!g_stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        sched.stop();
        return 0;
    }

    if (cmd == "migrate" && argi + 1 < argc) {
        uint32_t src_id = static_cast<uint32_t>(std::stoul(argv[argi]));
        uint32_t dst_id = static_cast<uint32_t>(std::stoul(argv[argi + 1]));
        idevice::MigrationOptions opts;
        if (argi + 2 < argc) opts.staging_dir = argv[argi + 2];
        idevice::MigrationSummary sum{};
        idevice_status_t st = idevice::DeviceMigrationEngine::migrate_device(
            ctx, src_id, dst_id, opts, sum,
            [json_mode](int pct, const std::string& stage) {
                if (!json_mode) std::cout << "[" << pct << "%] " << stage << "\n";
            });
        if (json_mode) {
            std::cout << idevice::DeviceMigrationEngine::summary_to_json(sum);
        } else {
            std::cout << "migrate(" << src_id << " -> " << dst_id << ") -> " << idevice_status_str(st)
                      << " (tracks=" << sum.tracks_copied << ", ringtones=" << sum.ringtones_copied
                      << ", books=" << sum.books_copied << ", photos=" << sum.photos_copied
                      << ", backup_files=" << sum.backup_files << ")\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "make-ringtone" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string audio = argv[argi + 1];
        idevice::RingtoneBuildOptions opts;
        if (argi + 2 < argc) opts.start_sec = std::stod(argv[argi + 2]);
        if (argi + 3 < argc) opts.duration_sec = std::stod(argv[argi + 3]);
        if (argi + 4 < argc) opts.title = argv[argi + 4];
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::RingtoneBuildResult res{};
        st = idevice::RingtoneMaker::create_and_push(sess, audio, opts, res);
        if (json_mode) {
            std::cout << "{\"output\":\"" << json_esc_cli(res.output_m4r_path)
                      << "\",\"bytes\":" << res.output_bytes
                      << ",\"duration_sec\":" << res.actual_duration
                      << ",\"pcm_trimmed\":" << (res.pcm_trimmed ? "true" : "false")
                      << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        } else {
            std::cout << "Ringtone pushed (" << res.output_m4r_path << ", " << res.output_bytes
                      << " B, " << res.actual_duration << "s) -> " << idevice_status_str(st) << "\n";
        }
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "fleet" && argi < argc) {
        std::string op_str = argv[argi++];
        std::string out_dir = (argi < argc) ? argv[argi++] : "";
        idevice::FleetOpKind op = idevice::FleetOpKind::DeviceInfo;
        if (op_str == "battery") op = idevice::FleetOpKind::BatteryAudit;
        else if (op_str == "screenshot") op = idevice::FleetOpKind::CaptureScreenshot;
        else if (op_str == "crashes") op = idevice::FleetOpKind::ExportCrashZip;
        else if (op_str == "backup") op = idevice::FleetOpKind::BackupDevice;
        else if (op_str != "info") { std::cerr << "Unknown fleet op: " << op_str << "\n"; return 1; }
        auto devs = ctx->enumerate();
        std::vector<uint32_t> ids;
        for (const auto& d : devs) {
            if (d.mode == IDEVICE_MODE_NORMAL) ids.push_back(d.device_id);
        }
        auto results = idevice::FleetManager::run_batch(ctx, ids, op, "", out_dir);
        if (json_mode) {
            std::cout << idevice::FleetManager::results_to_json(results);
        } else {
            std::cout << "Fleet [" << op_str << "] across " << results.size() << " Normal device(s):\n";
            for (const auto& r : results) {
                std::cout << "  [" << r.device_id << "] " << idevice_status_str(r.status)
                          << " - " << r.detail << "\n";
            }
        }
        return 0;
    }

    if (cmd == "save-shsh2" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string out_dir = argv[argi + 1];
        idevice::Shsh2BlobResult res{};
        idevice_status_t st = idevice::FirmwareCatalogClient::save_shsh2_blob(ctx, id, out_dir, res);
        if (st != IDEVICE_OK) { std::cerr << "save-shsh2 failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (json_mode) {
            std::cout << idevice::FirmwareCatalogClient::shsh2_to_json(res);
        } else {
            std::cout << "Saved SHSH2 blob: " << res.saved_path << " (ECID=" << res.ecid_hex
                      << ", " << res.product_type << " iOS " << res.ios_version << ")\n";
        }
        return 0;
    }

    if (cmd == "reverse-tether" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        uint16_t lport = (argi + 1 < argc) ? static_cast<uint16_t>(std::stoul(argv[argi + 1])) : 8088u;
        uint16_t dport = (argi + 2 < argc) ? static_cast<uint16_t>(std::stoul(argv[argi + 2])) : 8080u;
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::TetherBridge tb(sess);
        if (!tb.start_reverse_bridge(lport, dport)) {
            std::cerr << "Failed to start reverse-tether bridge on port " << lport << "\n";
            return 1;
        }
        auto ts = tb.status();
        if (json_mode) {
            std::cout << idevice::TetherBridge::status_to_json(ts);
            tb.stop();
            return 0;
        }
        std::cout << "Reverse-tether bridge active on 127.0.0.1:" << ts.bridge_local_port
                  << " -> device:" << ts.bridge_device_port << " (" << ts.interface_hint << "; Ctrl+C to stop)\n";
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        while (!g_stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        tb.stop();
        return 0;
    }

    if (cmd == "verify-device" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string out_path = (argi + 1 < argc) ? argv[argi + 1] : "";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::DeviceVerificationReport rep{};
        st = idevice::VerificationEngine::run_verification(sess, rep);
        if (st != IDEVICE_OK) { std::cerr << "verify-device failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (!out_path.empty()) {
            bool is_js = (out_path.size() >= 5 && out_path.substr(out_path.size() - 5) == ".json");
            std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
            ofs << (is_js ? idevice::VerificationEngine::verification_to_json(rep)
                          : idevice::VerificationEngine::verification_to_html(rep));
        }
        if (json_mode) {
            std::cout << idevice::VerificationEngine::verification_to_json(rep);
        } else {
            std::cout << "Verification Score: " << rep.score << "/100 (" << rep.verdict << ")\n"
                      << "  Channel: " << rep.sales_channel << " | Region: " << rep.region_country
                      << " | Battery: " << rep.battery_cycles << " cycles\n";
            for (const auto& it : rep.items) {
                std::cout << "  [" << it.status << "] " << it.part_name << ": " << it.live_value << "\n";
            }
        }
        return 0;
    }

    if (cmd == "hw-qc" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string out_path = (argi + 1 < argc) ? argv[argi + 1] : "";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        idevice::HardwareQcReport qc{};
        st = idevice::VerificationEngine::run_hardware_qc(sess, qc);
        if (st != IDEVICE_OK) { std::cerr << "hw-qc failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (!out_path.empty()) {
            bool is_js = (out_path.size() >= 5 && out_path.substr(out_path.size() - 5) == ".json");
            std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
            ofs << (is_js ? idevice::VerificationEngine::qc_to_json(qc)
                          : idevice::VerificationEngine::qc_to_html(qc));
        }
        if (json_mode) std::cout << idevice::VerificationEngine::qc_to_json(qc);
        else {
            std::cout << "Hardware QC: " << (qc.overall_pass ? "PASS" : "FAIL")
                      << " (" << qc.passed_count << " passed, " << qc.failed_count << " failed)\n";
            for (const auto& c : qc.checks) {
                std::cout << "  [" << (c.passed ? "PASS" : "FAIL") << "] " << c.subsystem << ": " << c.reading << "\n";
            }
        }
        return 0;
    }

    if (cmd == "icons" && argi + 1 < argc) {
        std::string sub = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto sb = sess ? idevice::SpringBoardClient::connect(sess, 5000, &st) : nullptr;
        if (!sb) { std::cerr << "springboardservices failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (sub == "get") {
            idevice::SpringBoardLayout lay{};
            st = sb->get_icon_state(lay);
            if (st != IDEVICE_OK) return 1;
            if (json_mode) std::cout << idevice::SpringBoardClient::layout_to_json(lay);
            else std::cout << "SpringBoard Dock=" << lay.dock.size() << " icons, Pages=" << lay.pages.size() << "\n";
            return 0;
        }
        if (sub == "group") {
            idevice::SpringBoardLayout lay{};
            st = sb->get_icon_state(lay);
            if (st == IDEVICE_OK) {
                idevice::SpringBoardClient::auto_group_into_folders(lay);
                st = sb->set_icon_state(lay);
            }
            if (json_mode) std::cout << idevice::SpringBoardClient::layout_to_json(lay);
            else std::cout << "Auto-grouped SpringBoard icons into folders -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "backup" && argi < argc) {
            idevice::SpringBoardLayout lay{};
            st = sb->get_icon_state(lay);
            if (st == IDEVICE_OK) st = idevice::SpringBoardClient::save_layout_plist(argv[argi], lay);
            std::cout << "icons backup -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "restore" && argi < argc) {
            idevice::SpringBoardLayout lay{};
            st = idevice::SpringBoardClient::load_layout_plist(argv[argi], lay);
            if (st == IDEVICE_OK) st = sb->set_icon_state(lay);
            std::cout << "icons restore -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        }
        if (sub == "icon-png" && argi + 1 < argc) {
            std::vector<uint8_t> png;
            st = sb->get_icon_png(argv[argi], png);
            if (st == IDEVICE_OK && write_file_bytes(argv[argi + 1], png)) {
                std::cout << "Saved icon PNG (" << png.size() << " B) -> " << argv[argi + 1] << "\n";
                return 0;
            }
            return 1;
        }
        if (sub == "wallpaper" && argi < argc) {
            std::vector<uint8_t> png;
            st = sb->get_wallpaper_png(png);
            if (st == IDEVICE_OK && write_file_bytes(argv[argi], png)) {
                std::cout << "Saved wallpaper PNG (" << png.size() << " B) -> " << argv[argi] << "\n";
                return 0;
            }
            return 1;
        }
        return 1;
    }

    if (cmd == "accessibility" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) { std::cerr << "open_mux failed: " << idevice_status_str(st) << "\n"; return 1; }
        if (argi + 1 < argc) {
            std::string feat = argv[argi];
            bool on = (std::string_view(argv[argi + 1]) == "on" || std::string_view(argv[argi + 1]) == "1" || std::string_view(argv[argi + 1]) == "true");
            st = idevice::AccessibilityClient::set_feature(sess, feat, on);
            if (st != IDEVICE_OK) { std::cerr << "accessibility set failed: " << idevice_status_str(st) << "\n"; return 1; }
        }
        idevice::AccessibilityState ax{};
        st = idevice::AccessibilityClient::get_state(sess, ax);
        if (st != IDEVICE_OK) return 1;
        if (json_mode) std::cout << idevice::AccessibilityClient::state_to_json(ax);
        else std::cout << "Accessibility: AssistiveTouch=" << (ax.assistive_touch ? "ON" : "OFF")
                       << " VoiceOver=" << (ax.voice_over ? "ON" : "OFF")
                       << " Zoom=" << (ax.zoom ? "ON" : "OFF")
                       << " SmartInvert=" << (ax.smart_invert ? "ON" : "OFF")
                       << " BoldText=" << (ax.bold_text ? "ON" : "OFF") << "\n";
        return 0;
    }

    if (cmd == "power" && argi + 1 < argc) {
        std::string action = argv[argi++];
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi++]));
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        if (!sess) return 1;
        if (action == "reboot") st = idevice::DeviceMaintenanceClient::reboot(sess);
        else if (action == "shutdown") st = idevice::DeviceMaintenanceClient::shutdown(sess);
        else if (action == "sleep") st = idevice::DeviceMaintenanceClient::sleep_device(sess);
        else return 1;
        if (json_mode) std::cout << "{\"action\":\"" << json_esc_cli(action) << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "power " << action << " -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "erase-all" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string confirm = argv[argi + 1];
        auto sess = ctx->open_mux(id);
        idevice_status_t st = sess ? idevice::DeviceMaintenanceClient::erase_all_data(sess, confirm) : IDEVICE_ERR_IO;
        if (json_mode) std::cout << "{\"device_id\":" << id << ",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << "erase-all (no iOS upgrade) -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "batch-activate") {
        bool skip = !(argi < argc && std::string_view(argv[argi]) == "--no-skip");
        auto devs = ctx->enumerate();
        std::vector<uint32_t> ids;
        for (const auto& d : devs) if (d.mode == IDEVICE_MODE_NORMAL) ids.push_back(d.device_id);
        auto res = idevice::DeviceMaintenanceClient::batch_activate(ctx, ids, skip);
        if (json_mode) std::cout << idevice::DeviceMaintenanceClient::batch_results_to_json(res);
        else {
            for (const auto& r : res) std::cout << "  [" << r.device_id << "] " << r.detail << "\n";
        }
        return 0;
    }

    if (cmd == "clean-junk" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        bool purge = (argi + 1 < argc && std::string_view(argv[argi + 1]) == "--purge");
        auto sess = ctx->open_mux(id);
        if (!sess) return 1;
        idevice::JunkCleanReport rep{};
        idevice_status_t st = idevice::JunkCleaner::scan_or_clean(sess, purge, rep);
        if (st != IDEVICE_OK) return 1;
        if (json_mode) std::cout << idevice::JunkCleaner::report_to_json(rep);
        else std::cout << "Junk " << (purge ? "Cleaned" : "Scan") << ": found=" << rep.files_found
                       << " (" << rep.bytes_reclaimable << " B), freed=" << rep.bytes_freed << " B\n";
        return 0;
    }

    if ((cmd == "smart-flash" && argi + 1 < argc) || (cmd == "multi-flash" && argi < argc)) {
        auto parse_mode = [](std::string_view s) {
            if (s == "quick") return idevice::SmartFlashMode::QuickFlash;
            if (s == "anti-recovery" || s == "erase") return idevice::SmartFlashMode::AntiRecoveryErase;
            return idevice::SmartFlashMode::RetainUserData;
        };
        if (cmd == "smart-flash") {
            uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
            std::string ipsw = argv[argi + 1];
            auto mode = (argi + 2 < argc) ? parse_mode(argv[argi + 2]) : idevice::SmartFlashMode::RetainUserData;
            idevice_status_t st = idevice::SmartFlashEngine::flash_device(ctx, id, ipsw, mode,
                [json_mode](int pct, const std::string& stage) {
                    if (!json_mode) std::cout << "[" << pct << "%] " << stage << "\n";
                });
            if (json_mode) std::cout << "{\"device_id\":" << id << ",\"mode\":\"" << idevice::SmartFlashEngine::mode_name(mode)
                                     << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
            else std::cout << "smart-flash (" << idevice::SmartFlashEngine::mode_name(mode) << ") -> " << idevice_status_str(st) << "\n";
            return st == IDEVICE_OK ? 0 : 1;
        } else {
            std::string ipsw = argv[argi];
            auto mode = (argi + 1 < argc) ? parse_mode(argv[argi + 1]) : idevice::SmartFlashMode::RetainUserData;
            auto devs = ctx->enumerate();
            std::vector<uint32_t> ids;
            for (const auto& d : devs) if (d.mode == IDEVICE_MODE_NORMAL) ids.push_back(d.device_id);
            auto res = idevice::SmartFlashEngine::multi_flash(ctx, ids, ipsw, mode, true);
            if (json_mode) std::cout << idevice::SmartFlashEngine::flash_results_to_json(res);
            else for (const auto& r : res) std::cout << "  [" << r.device_id << "] " << r.detail << "\n";
            return 0;
        }
    }

    if (cmd == "rescue" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        bool exit_rec = (argi + 1 < argc && std::string_view(argv[argi + 1]) == "--exit-recovery");
        idevice::RescueDiagnosis diag{};
        idevice_status_t st = idevice::SmartFlashEngine::rescue_device(ctx, id, exit_rec, diag);
        if (st != IDEVICE_OK) return 1;
        if (json_mode) std::cout << idevice::SmartFlashEngine::rescue_to_json(diag);
        else {
            std::cout << "Rescue [" << diag.detected_mode << "]: " << diag.recommendation << "\n";
            for (const auto& step : diag.dfu_steps) std::cout << "  " << step << "\n";
        }
        return 0;
    }

    if (cmd == "gpx-route" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string gpx = argv[argi + 1];
        double kmh = (argi + 2 < argc) ? std::stod(argv[argi + 2]) : 15.0;
        size_t max_pts = (argi + 3 < argc) ? static_cast<size_t>(std::stoul(argv[argi + 3])) : 5u;
        std::vector<idevice::GpxWaypoint> pts;
        idevice_status_t st = idevice::GpxRouteSimulator::load_gpx_file(gpx, pts);
        if (st != IDEVICE_OK) { std::cerr << "load_gpx_file failed\n"; return 1; }
        auto sess = ctx->open_mux(id, &st);
        if (!sess) return 1;
        idevice::GpxRouteSimulator sim(sess);
        sim.start_route(pts, kmh, false, 30);
        for (int i = 0; i < 100 && sim.is_running() && sim.points_sent() < max_pts; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        sim.stop();
        if (json_mode) std::cout << "{\"waypoints\":" << pts.size() << ",\"points_sent\":" << sim.points_sent() << ",\"speed_kmh\":" << kmh << "}\n";
        else std::cout << "GPX Route simulated: " << sim.points_sent() << " point(s) sent at " << kmh << " km/h\n";
        return 0;
    }

    if (cmd == "ipcc-install" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        auto sess = ctx->open_mux(id);
        if (!sess) return 1;
        idevice::CarrierBundleInfo info{};
        idevice_status_t st = idevice::CarrierBundleClient::install_ipcc(sess, argv[argi + 1], &info);
        if (json_mode) std::cout << idevice::CarrierBundleClient::info_to_json(info);
        else std::cout << "ipcc-install (" << info.carrier_name << ") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if ((cmd == "ota-block" || cmd == "ota-unblock") && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        auto sess = ctx->open_mux(id);
        if (!sess) return 1;
        idevice_status_t st = IDEVICE_OK;
        if (cmd == "ota-block") {
            int days = (argi + 1 < argc) ? std::stoi(argv[argi + 1]) : 90;
            std::string save_copy = (argi + 2 < argc) ? argv[argi + 2] : "";
            st = idevice::OtaBlockerClient::install_ota_blocker(sess, days, save_copy);
        } else {
            st = idevice::OtaBlockerClient::remove_ota_blocker(sess);
        }
        if (json_mode) std::cout << "{\"command\":\"" << cmd << "\",\"status\":\"" << idevice_status_str(st) << "\"}\n";
        else std::cout << cmd << " -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "sync-audiobook" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string title = (argi + 2 < argc) ? argv[argi + 2] : "";
        auto sess = ctx->open_mux(id);
        idevice_status_t st = sess ? idevice::DataOptimizer::sync_audiobook_m4b(sess, argv[argi + 1], title) : IDEVICE_ERR_IO;
        std::cout << "sync-audiobook -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "afc2-ls" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string path = (argi + 1 < argc) ? argv[argi + 1] : "/";
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(id, &st);
        auto afc2 = sess ? idevice::RootAndSshTools::connect_afc2(sess, 5000, &st) : nullptr;
        if (!afc2) { std::cerr << "com.apple.afc2 unavailable (jailbreak required): " << idevice_status_str(st) << "\n"; return 1; }
        std::vector<std::string> entries;
        st = afc2->read_directory(path, entries);
        if (st != IDEVICE_OK) return 1;
        if (json_mode) {
            std::cout << "[";
            for (size_t i = 0; i < entries.size(); ++i) std::cout << (i ? "," : "") << "\"" << json_esc_cli(entries[i]) << "\"";
            std::cout << "]\n";
        } else {
            for (const auto& e : entries) std::cout << "  " << e << "\n";
        }
        return 0;
    }

    if (cmd == "ssh-tunnel" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        uint16_t lport = (argi + 1 < argc) ? static_cast<uint16_t>(std::stoul(argv[argi + 1])) : 2222u;
        auto sess = ctx->open_mux(id);
        if (!sess) return 1;
        idevice::UsbSshTunnel tun(sess, 22);
        if (!tun.start(lport)) { std::cerr << "Failed to bind SSH tunnel port " << lport << "\n"; return 1; }
        if (json_mode) {
            std::cout << "{\"local_port\":" << tun.local_port() << ",\"command\":\"" << json_esc_cli(tun.ssh_command()) << "\"}\n";
            tun.stop();
            return 0;
        }
        std::cout << "USB SSH Tunnel active -> Run: " << tun.ssh_command() << " (Ctrl+C to stop)\n";
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        while (!g_stop.load()) std::this_thread::sleep_for(std::chrono::milliseconds(100));
        tun.stop();
        return 0;
    }

    print_usage(argv[0]);
    return 1;
}
