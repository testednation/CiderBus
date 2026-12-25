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
#include "../protocol/crash_report.hpp"
#include "../protocol/dev_tools.hpp"
#include "../protocol/dfu.hpp"
#include "../protocol/diagnostics.hpp"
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
#include "../protocol/syslog_relay.hpp"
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
        << "CiderBus v1.4.0 - Apple Mobile Device USB Driver, USBMux, Explorer Shell & iTunes Parity CLI\n\n"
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
        << "  info <id>                       Query Lockdown device info (model, iOS version, UDID)\n"
        << "  pair / unpair <id>              Pair or unpair host with iDevice (X.509 PairRecord certs)\n"
        << "  admin-status <id>               Show device name, activation, Wi-Fi sync & backup encryption\n"
        << "  rename <id> <new_name>          Rename iDevice via lockdownd SetValue\n"
        << "  wifi-sync <id> <on|off>         Enable or disable iTunes Wi-Fi Sync\n"
        << "  backup-encrypt <id> <on|off> [pw] Enable or disable encrypted local backups\n"
        << "  activate <id> [on|off]          Activate or deactivate device via lockdownd\n"
        << "  media list|sync|export|rm|playlist <id> ... Sync Music/Videos/Playlists & iTunesDB\n"
        << "  ringtones list|sync <id> ...    List or sync .m4r ringtones\n"
        << "  books list|sync <id> ...        List or sync .epub/.pdf books\n"
        << "  photos import|sync <id> ...     Import Camera Roll (DCIM) or sync photo albums\n"
        << "  storage <id>                    Show iTunes-style storage usage breakdown\n"
        << "  contacts <id> [out.vcf]         Export Contacts via com.apple.mobilesync (vCard)\n"
        << "  calendars <id> [out.ics]        Export Calendars via com.apple.mobilesync (iCalendar)\n"
        << "  notes <id> [out.json]           Export Notes via com.apple.mobilesync (JSON)\n"
        << "  ipsw-inspect <file.ipsw>        Inspect local .ipsw ZIP & BuildManifest.plist\n"
        << "  check-update <id>               Check latest compatible iOS update for device\n"
        << "  restore-ipsw <id> <file.ipsw> [--erase] Update (preserve data) or clean restore .ipsw\n"
        << "  backup / restore / backup-info / backup-extract Local backup via mobilebackup2\n"
        << "  afc ls/info/get/put/mkdir/rm    Browse and transfer files over com.apple.afc\n"
        << "  app-files <id> <bundle> [path]  Browse App File Sharing (com.apple.mobile.house_arrest)\n"
        << "  ipa-install / app-uninstall     Install .ipa or uninstall apps via installation_proxy\n"
        << "  screenshot / crashes / crashes-zip Capture live PNG screenshot or export crash logs ZIP\n"
        << "  ddi / procs / launch / kill / profiles / gps / gps-clear Developer & QA toolkit\n"
        << "  syslog / diagnostics / apps     Live syslog, battery/power diagnostics & app export\n"
        << "  proxy / daemon                  USB TCP port forwarder (iproxy) & usbmuxd server\n"
        << "  enter-recovery / exit-recovery / recovery / recovery-getenv / recovery-upload\n"
        << "  dfu-status / dfu-send / dfu-abort SecureROM USB DFU 1.1 tools\n"
        << "  completions <bash|zsh|powershell> Print shell completion script\n"
#ifdef _WIN32
        << "  shell-register / shell-unregister Register or remove CiderBus Explorer Shell & AutoPlay\n"
        << "  service / install-service / uninstall-service Windows SCM service management\n"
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
                       "ipsw-inspect check-update restore-ipsw backup restore backup-info backup-extract "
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

    print_usage(argv[0]);
    return 1;
}
