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
#endif

#include "idevice/idevice_driver.hpp"
#include "hotplug.hpp"
#include "mux_daemon.hpp"
#include "port_proxy.hpp"
#include "../protocol/afc.hpp"
#include "../protocol/dfu.hpp"
#include "../protocol/diagnostics.hpp"
#include "../protocol/install_proxy.hpp"
#include "../protocol/lockdown.hpp"
#include "../protocol/pcap_writer.hpp"
#include "../protocol/recovery.hpp"
#include "../protocol/syslog_relay.hpp"
#include "../transport/mock_transport.hpp"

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
        << "CiderBus v1.2.0 - Apple Mobile Device USB Driver, USBMux & Explorer Shell CLI\n\n"
        << "Usage: " << prog << " [options] <command> [args...]\n\n"
        << "Global Options:\n"
        << "  --mock                          Use built-in simulated Normal/Recovery/DFU devices\n"
        << "  --pcap <file.pcap>              Capture USBMux TCP-over-USB traffic to Wireshark .pcap\n"
#ifndef _WIN32
        << "  --unix <socket_path>            Bind daemon to a POSIX Unix domain socket (e.g. /var/run/usbmuxd)\n"
#endif
        << "\nCommands:\n"
        << "  list                            Enumerate connected Apple Mobile Devices\n"
        << "  watch                           Watch live USB hotplug attach/detach events\n"
        << "  info <id>                       Query Lockdown device info (model, iOS version, UDID)\n"
        << "  pair <id>                       Pair host with iDevice via lockdownd\n"
        << "  unpair <id>                     Unpair host from iDevice via lockdownd\n"
        << "  afc ls <id> [path]              List iDevice Media files over com.apple.afc\n"
        << "  afc info <id> [path]            Query AFC storage or file info\n"
        << "  afc get <id> <remote> <local>   Download file from iDevice over AFC\n"
        << "  afc put <id> <local> <remote>   Upload file to iDevice over AFC\n"
        << "  afc mkdir <id> <path>           Create directory on iDevice over AFC\n"
        << "  afc rm <id> <path>              Remove file/directory on iDevice over AFC\n"
        << "  syslog <id> [--filter <txt>]    Stream live iOS console syslog (com.apple.syslog_relay)\n"
        << "  diagnostics <id> [cmd]          Battery health / power (battery|restart|shutdown|sleep)\n"
        << "  apps <id> [type] [fmt]          List installed apps (Any|User|System) (text|json|csv)\n"
        << "  proxy <id> <lport>:<dport>      Forward local TCP port to iDevice port (iproxy)\n"
        << "  daemon [port|--unix <path>]     Run usbmuxd-compatible TCP or Unix socket server (default: 27015)\n"
        << "  enter-recovery <id>             Reboot Normal-mode device into Recovery mode\n"
        << "  exit-recovery <id>              Set auto-boot=true, saveenv, and reboot Recovery device\n"
        << "  recovery <id> <cmd>             Send an iBoot command to a Recovery-mode device\n"
        << "  recovery-getenv <id> <var>      Query an iBoot environment variable\n"
        << "  recovery-upload <id> <file>     Upload an image file to Recovery mode over Bulk OUT\n"
        << "  dfu-status <id>                 Query USB DFU status & state\n"
        << "  dfu-send <id> <file>            Upload an image file over USB DFU 1.1 (2048B blocks)\n"
        << "  dfu-abort <id>                  Send DFU_ABORT to a DFU-mode device\n"
#ifdef _WIN32
        << "  shell-register                  Register CiderBus Windows Explorer Shell Namespace\n"
        << "  shell-unregister                Unregister CiderBus Windows Explorer Shell Namespace\n"
        << "  service                         Run under Windows Service Control Manager (SCM)\n"
        << "  install-service                 Register AppleMobileDeviceOSS Windows Service\n"
        << "  uninstall-service               Stop & remove AppleMobileDeviceOSS Windows Service\n"
#endif
        ;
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
    bool use_mock = false;
    std::string pcap_path;
    std::string unix_path;
    int argi = 1;

    while (argi < argc && std::string_view(argv[argi]).starts_with("--")) {
        std::string_view opt = argv[argi];
        if (opt == "--mock") {
            use_mock = true;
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
        if (fmt == "json") std::cout << idevice::InstallProxyClient::to_json(apps);
        else if (fmt == "csv") std::cout << idevice::InstallProxyClient::to_csv(apps);
        else {
            for (const auto& a : apps) {
                std::cout << "[" << a.app_type << "] " << a.bundle_id
                          << " (" << a.display_name << " v" << a.short_version << ")\n";
            }
        }
        return 0;
    }

    if (cmd == "list") {
        auto devs = ctx->enumerate();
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
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);
        idevice::HotplugMonitor mon(ctx);
        std::cout << "Watching Apple USB devices (Ctrl+C to stop)...\n";
        mon.start(
            [](const idevice::DeviceDescriptor& d) {
                std::cout << "[ATTACH] id=" << d.device_id
                          << " mode=" << idevice_mode_str(d.mode)
                          << " serial=\"" << d.serial << "\"\n";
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
        std::cout << "DeviceName:      " << info.device_name << "\n"
                  << "ProductType:     " << info.product_type << "\n"
                  << "ProductVersion:  " << info.product_version << "\n"
                  << "BuildVersion:    " << info.build_version << "\n"
                  << "HardwareModel:   " << info.hardware_model << "\n"
                  << "SerialNumber:    " << info.serial_number << "\n"
                  << "UniqueDeviceID:  " << info.udid << "\n"
                  << "CPUArchitecture: " << info.cpu_architecture << "\n"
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
