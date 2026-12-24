/**
 * @file main.cpp
 * @brief Command-line utility, USBMux daemon, and Windows SCM service (`idevice-usbmuxd`).
 */

#include <atomic>
#include <csignal>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <string>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "idevice/idevice_driver.hpp"
#include "mux_daemon.hpp"
#include "../protocol/dfu.hpp"
#include "../protocol/recovery.hpp"
#include "../transport/mock_transport.hpp"

namespace {

std::atomic<bool> g_stop{false};

void signal_handler(int) {
    g_stop.store(true);
}

#ifdef _WIN32
constexpr const char* kServiceName        = "AppleMobileDeviceOSS";
constexpr const char* kServiceDisplayName = "Apple Mobile Device OSS Service (USBMux)";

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
#endif

void print_usage(const char* prog) {
    std::cout
        << "Usage: " << prog << " [options] <command>\n\n"
        << "Options:\n"
        << "  --mock                 Use built-in simulated iDevices (Normal, Recovery, DFU)\n\n"
        << "Commands:\n"
        << "  list                   Enumerate connected Apple Mobile Devices\n"
        << "  daemon [port]          Run usbmuxd-compatible TCP daemon (default port: 27015)\n"
        << "  recovery <id> <cmd>    Send an iBoot command to a Recovery-mode device\n"
        << "  dfu-status <id>        Query USB DFU status/state of a DFU-mode device\n"
#ifdef _WIN32
        << "  service                Run under Windows Service Control Manager (SCM)\n"
        << "  install-service        Register AppleMobileDeviceOSS Windows Service\n"
        << "  uninstall-service      Stop & remove AppleMobileDeviceOSS Windows Service\n"
#endif
        ;
}

std::shared_ptr<idevice::DriverContext> make_context(bool use_mock) {
    if (!use_mock) {
        return idevice::DriverContext::create_default();
    }
    auto mock = std::make_shared<idevice::MockUsbTransport>();

    idevice::MockDeviceConfig normal;
    normal.device_id  = 1;
    normal.product_id = IDEVICE_PID_IOS_COMPOSITE;
    normal.serial     = "00008110001A2B3C4D5E6F7A";
    normal.tcp_services[62078] = [](std::span<const uint8_t> req) {
        std::string resp = "lockdownd-ack:" + std::string(reinterpret_cast<const char*>(req.data()), req.size());
        return std::vector<uint8_t>(resp.begin(), resp.end());
    };
    mock->add_device(std::move(normal));

    idevice::MockDeviceConfig rec;
    rec.device_id  = 2;
    rec.product_id = IDEVICE_PID_RECOVERY_V2;
    rec.serial     = "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:001A2B3C4D5E6F7A IBFL:3C SRNM:[F2LXYZ1234]";
    rec.recovery_env["auto-boot"]     = "false";
    rec.recovery_env["build-version"] = "iBoot-8419.80.7";
    mock->add_device(std::move(rec));

    idevice::MockDeviceConfig dfu;
    dfu.device_id  = 3;
    dfu.product_id = IDEVICE_PID_DFU;
    dfu.serial     = "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:001A2B3C4D5E6F7A IBFL:3C SRTG:[iBoot-6338.0.0.200.19]";
    mock->add_device(std::move(dfu));

    return std::make_shared<idevice::DriverContext>(mock);
}

} // namespace

int main(int argc, char** argv) {
    bool use_mock = false;
    int argi = 1;

    while (argi < argc && std::string_view(argv[argi]).starts_with("--")) {
        if (std::string_view(argv[argi]) == "--mock") {
            use_mock = true;
            ++argi;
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
#endif

    auto ctx = make_context(use_mock);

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
            if (!d.meta.udid.empty()) {
                std::cout << " UDID=" << d.meta.udid;
            }
            if (d.meta.ecid) {
                std::cout << " ECID=0x" << std::hex << *d.meta.ecid << std::dec;
            }
            std::cout << "\n";
        }
        return 0;
    }

    if (cmd == "daemon") {
        uint16_t port = 27015;
        if (argi < argc) {
            port = static_cast<uint16_t>(std::stoul(argv[argi]));
        }
        std::signal(SIGINT, signal_handler);
        std::signal(SIGTERM, signal_handler);

        idevice::MuxDaemon daemon(ctx);
        if (!daemon.start_tcp(port)) {
            std::cerr << "Failed to bind TCP port " << port << "\n";
            return 1;
        }
        daemon.scan_devices();
        std::cout << "idevice-usbmuxd listening on 127.0.0.1:" << daemon.bound_port()
                  << " (transport=" << ctx->transport()->name() << ")\n";
        while (!g_stop.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        daemon.stop();
        return 0;
    }

    if (cmd == "recovery" && argi + 1 < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        std::string rcmd = argv[argi + 1];
        idevice_status_t st = IDEVICE_OK;
        auto rec = ctx->open_recovery(id, &st);
        if (!rec) {
            std::cerr << "Failed to open recovery device " << id << ": " << idevice_status_str(st) << "\n";
            return 1;
        }
        st = rec->send_command(rcmd);
        std::cout << "send_command(\"" << rcmd << "\") -> " << idevice_status_str(st) << "\n";
        return st == IDEVICE_OK ? 0 : 1;
    }

    if (cmd == "dfu-status" && argi < argc) {
        uint32_t id = static_cast<uint32_t>(std::stoul(argv[argi]));
        idevice_status_t st = IDEVICE_OK;
        auto dfu = ctx->open_dfu(id, &st);
        if (!dfu) {
            std::cerr << "Failed to open DFU device " << id << ": " << idevice_status_str(st) << "\n";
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

    print_usage(argv[0]);
    return 1;
}
