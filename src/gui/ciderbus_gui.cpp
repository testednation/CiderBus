/**
 * @file ciderbus_gui.cpp
 * @brief Native Win32 Tabbed GUI & System Tray Control Center for CiderBus v1.2.0.
 *
 * Compatible with Windows XP SP3 (NT 5.1 x86 / NT 5.2 x64) through Windows 11.
 * Features:
 *   - Tab 0: Devices, Lockdown Info, Pair/Unpair, Enter/Exit Recovery & Explorer Shell Namespace
 *   - Tab 1: USBMux Daemon, Wireshark PCAP, Windows SCM Service & Multi-Port Proxy Manager
 *   - Tab 2: Interactive AFC File Browser (ls, navigate, pull, push, mkdir, delete, storage info)
 *   - Tab 3: Live iOS Syslog Streamer, Diagnostics/Battery/Power & Installed Apps JSON/CSV Export
 *   - Tab 4: Recovery (iBoot) & DFU (SecureROM) Tools with live Win32 progress bar
 */

#ifndef _WIN32
#error "ciderbus_gui.cpp is a Windows Win32 GUI target."
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "../daemon/hotplug.hpp"
#include "../daemon/mdns_discovery.hpp"
#include "../daemon/mux_daemon.hpp"
#include "../daemon/port_proxy.hpp"
#include "../protocol/afc.hpp"
#include "../protocol/crash_report.hpp"
#include "../protocol/dev_tools.hpp"
#include "../protocol/dfu.hpp"
#include "../protocol/diagnostics.hpp"
#include "../protocol/house_arrest.hpp"
#include "../protocol/install_proxy.hpp"
#include "../protocol/lockdown.hpp"
#include "../protocol/mobilebackup2.hpp"
#include "../protocol/pcap_writer.hpp"
#include "../protocol/profiles_and_gps.hpp"
#include "../protocol/recovery.hpp"
#include "../protocol/screenshotr.hpp"
#include "../protocol/syslog_relay.hpp"
#include "../shell/ciderbus_shell_guid.h"
#include "../transport/mock_transport.hpp"
#include "../transport/win_ioctl_transport.hpp"

namespace {

constexpr int  IDI_CIDERBUS    = 101;
constexpr int  kNumTabs        = 6;
constexpr UINT WM_APP_TRAY     = WM_APP + 1;
constexpr UINT WM_APP_HOTPLUG  = WM_APP + 2;
constexpr UINT WM_APP_LOG      = WM_APP + 3;
constexpr UINT WM_APP_PROGRESS = WM_APP + 4;
constexpr UINT WM_APP_BUSY     = WM_APP + 5;
constexpr UINT WM_APP_AFC_LIST = WM_APP + 6;

enum ControlId : int {
    /* Shared top toolbar & device list */
    IDC_CHK_MOCK           = 101,
    IDC_CHK_HOTPLUG        = 102,
    IDC_BTN_REFRESH        = 103,
    IDC_BTN_MIN_TRAY       = 104,
    IDC_LIST_DEVICES       = 105,
    IDC_TAB_MAIN           = 106,
    IDC_CHK_DARK           = 107,

    /* Tab 0: Devices & Shell */
    IDC_T0_GRP_LOCK        = 200,
    IDC_BTN_INFO           = 201,
    IDC_BTN_COPY_ID        = 202,
    IDC_BTN_PAIR           = 203,
    IDC_BTN_UNPAIR         = 204,
    IDC_BTN_ENTER_REC      = 205,
    IDC_BTN_EXIT_REC       = 206,
    IDC_BTN_QUICK_BAT      = 207,
    IDC_T0_GRP_SHELL       = 208,
    IDC_T0_LBL_SHELL1      = 209,
    IDC_BTN_SHELL_REG      = 210,
    IDC_BTN_SHELL_UNREG    = 211,
    IDC_BTN_SHELL_OPEN     = 212,
    IDC_CHK_SHELL_MOCK     = 213,
    IDC_T0_LBL_SHELL2      = 214,
    IDC_BTN_DRIVER_WIZ     = 215,
    IDC_BTN_WIFI_SCAN      = 216,

    /* Tab 1: Daemon & Multi-Proxy */
    IDC_T1_GRP_DAEMON      = 300,
    IDC_T1_LBL_DPORT       = 301,
    IDC_EDIT_DAEMON_PORT   = 302,
    IDC_BTN_DAEMON_TOGGLE  = 303,
    IDC_CHK_PCAP           = 304,
    IDC_EDIT_PCAP_PATH     = 305,
    IDC_BTN_BROWSE_PCAP    = 306,
    IDC_T1_LBL_SVC         = 307,
    IDC_BTN_SVC_INSTALL    = 308,
    IDC_BTN_SVC_UNINSTALL  = 309,
    IDC_T1_LBL_DTIP        = 310,
    IDC_T1_GRP_PROXY       = 311,
    IDC_T1_LBL_LPORT       = 312,
    IDC_EDIT_PROXY_LPORT   = 313,
    IDC_T1_LBL_PPORT       = 314,
    IDC_EDIT_PROXY_DPORT   = 315,
    IDC_BTN_PROXY_ADD      = 316,
    IDC_BTN_PROXY_STOP_ONE = 317,
    IDC_BTN_PROXY_STOP_ALL = 318,
    IDC_LIST_PROXIES       = 319,

    /* Tab 2: AFC File Browser */
    IDC_T2_LBL_PATH        = 400,
    IDC_EDIT_AFC_PATH      = 401,
    IDC_BTN_AFC_UP         = 402,
    IDC_BTN_AFC_REFRESH    = 403,
    IDC_BTN_AFC_MKDIR      = 404,
    IDC_LIST_AFC           = 405,
    IDC_BTN_AFC_PULL       = 406,
    IDC_BTN_AFC_PUSH       = 407,
    IDC_BTN_AFC_DELETE     = 408,
    IDC_BTN_AFC_DEVINFO    = 409,
    IDC_EDIT_AFC_NEWDIR    = 410,

    /* Tab 3: Syslog, Diagnostics & Apps */
    IDC_T3_GRP_SYSLOG      = 500,
    IDC_T3_LBL_FILTER      = 501,
    IDC_EDIT_SYSLOG_FILTER = 502,
    IDC_BTN_SYSLOG_START   = 503,
    IDC_BTN_SYSLOG_STOP    = 504,
    IDC_T3_GRP_DIAG        = 505,
    IDC_BTN_DIAG_BATTERY   = 506,
    IDC_BTN_DIAG_RESTART   = 507,
    IDC_BTN_DIAG_SLEEP     = 508,
    IDC_BTN_DIAG_SHUTDOWN  = 509,
    IDC_T3_GRP_APPS        = 510,
    IDC_T3_LBL_APPS        = 511,
    IDC_CMB_APP_TYPE       = 512,
    IDC_BTN_APPS_LIST      = 513,
    IDC_BTN_APPS_JSON      = 514,
    IDC_BTN_APPS_CSV       = 515,
    IDC_BTN_IPA_INSTALL    = 516,

    /* Tab 4: Backup, Media & Dev Tools (v1.3.0) */
    IDC_T5_GRP_BKP         = 650,
    IDC_BTN_BACKUP_NOW     = 651,
    IDC_BTN_BACKUP_RESTORE = 652,
    IDC_BTN_SCREENSHOT     = 653,
    IDC_BTN_CRASH_ZIP      = 654,
    IDC_T5_GRP_DEV         = 655,
    IDC_BTN_DDI_MOUNT      = 656,
    IDC_BTN_PROCS          = 657,
    IDC_BTN_PROFILES       = 658,
    IDC_T5_LBL_GPS         = 659,
    IDC_EDIT_GPS_LAT       = 660,
    IDC_EDIT_GPS_LON       = 661,
    IDC_BTN_GPS_SET        = 662,
    IDC_BTN_GPS_CLEAR      = 663,

    /* Tab 5: Recovery & DFU */
    IDC_T4_GRP_REC         = 600,
    IDC_T4_LBL_CMD         = 601,
    IDC_EDIT_REC_CMD       = 602,
    IDC_BTN_REC_SEND       = 603,
    IDC_BTN_REC_GETENV     = 604,
    IDC_T4_LBL_IMG         = 605,
    IDC_EDIT_IMG_PATH      = 606,
    IDC_BTN_BROWSE_IMG     = 607,
    IDC_BTN_REC_UPLOAD     = 608,
    IDC_T4_GRP_DFU         = 609,
    IDC_BTN_DFU_STATUS     = 610,
    IDC_BTN_DFU_SEND       = 611,
    IDC_BTN_DFU_ABORT      = 612,
    IDC_T4_LBL_DFUTIP      = 613,

    /* Shared bottom log & progress */
    IDC_EDIT_LOG           = 701,
    IDC_BTN_CLEAR_LOG      = 702,
    IDC_PROGRESS           = 703,
    IDC_LBL_STATUS         = 704,

    /* Tray menu */
    IDM_TRAY_SHOW          = 801,
    IDM_TRAY_REFRESH       = 802,
    IDM_TRAY_DAEMON        = 803,
    IDM_TRAY_EXPLORER      = 804,
    IDM_TRAY_EXIT          = 805
};

struct ProxyRule {
    uint32_t device_id = 0;
    uint16_t local_port = 0;
    uint16_t device_port = 0;
    std::shared_ptr<idevice::MuxSession> session;
    std::unique_ptr<idevice::PortProxy> proxy;
};

struct AfcListItem {
    std::string name;
    std::string full_path;
    bool        is_dir = false;
    uint64_t    size   = 0;
};

struct AppState {
    HWND hwnd = nullptr;
    HFONT ui_font = nullptr;
    HFONT mono_font = nullptr;
    HICON icon_big = nullptr;
    HICON icon_small = nullptr;
    HBRUSH dark_bg_brush = nullptr;
    HBRUSH dark_edit_brush = nullptr;
    bool   dark_mode = false;
    NOTIFYICONDATAA nid{};
    bool tray_added = false;

    bool use_mock = false;
    int  initial_tab = 0;
    int  current_tab = 0;
    std::vector<int> tab_controls[kNumTabs];

    std::shared_ptr<idevice::DriverContext> ctx;
    std::unique_ptr<idevice::HotplugMonitor> hotplug;
    std::unique_ptr<idevice::MuxDaemon> daemon;
    std::vector<ProxyRule> proxies;

    std::vector<idevice::DeviceDescriptor> devices;
    std::vector<AfcListItem> afc_items;

    std::mutex ui_mu;
    std::vector<std::string> pending_logs;
    std::string pending_status;
    std::vector<AfcListItem> pending_afc_items;
    std::string pending_afc_path;

    std::atomic<bool> worker_busy{false};
    std::atomic<bool> shutting_down{false};
    std::thread worker_thread;

    std::atomic<bool> syslog_stop{true};
    std::thread syslog_thread;
};

AppState g_app;

std::string get_ctrl_text(int id) {
    HWND h = GetDlgItem(g_app.hwnd, id);
    if (!h) return {};
    int len = GetWindowTextLengthA(h);
    if (len <= 0) return {};
    std::string s(static_cast<size_t>(len), '\0');
    GetWindowTextA(h, s.data(), len + 1);
    return s;
}

void append_log(const std::string& line) {
    HWND hLog = GetDlgItem(g_app.hwnd, IDC_EDIT_LOG);
    if (!hLog) return;
    int len = GetWindowTextLengthA(hLog);
    SendMessageA(hLog, EM_SETSEL, static_cast<WPARAM>(len), static_cast<LPARAM>(len));
    std::string msg = line + "\r\n";
    SendMessageA(hLog, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(msg.c_str()));
}

void post_log(const std::string& line) {
    if (g_app.shutting_down.load()) return;
    {
        std::lock_guard<std::mutex> lk(g_app.ui_mu);
        g_app.pending_logs.push_back(line);
    }
    if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_LOG, 0, 0);
}

void post_progress(int pct, const std::string& status_text) {
    if (g_app.shutting_down.load()) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    {
        std::lock_guard<std::mutex> lk(g_app.ui_mu);
        g_app.pending_status = status_text;
    }
    if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_PROGRESS, static_cast<WPARAM>(pct), 0);
}

void set_busy_ui(bool busy) {
    static const int kOpButtons[] = {
        IDC_BTN_INFO, IDC_BTN_PAIR, IDC_BTN_UNPAIR, IDC_BTN_ENTER_REC, IDC_BTN_EXIT_REC, IDC_BTN_QUICK_BAT,
        IDC_BTN_AFC_REFRESH, IDC_BTN_AFC_UP, IDC_BTN_AFC_MKDIR, IDC_BTN_AFC_PULL, IDC_BTN_AFC_PUSH, IDC_BTN_AFC_DELETE, IDC_BTN_AFC_DEVINFO,
        IDC_BTN_DIAG_BATTERY, IDC_BTN_DIAG_RESTART, IDC_BTN_DIAG_SLEEP, IDC_BTN_DIAG_SHUTDOWN,
        IDC_BTN_APPS_LIST, IDC_BTN_APPS_JSON, IDC_BTN_APPS_CSV,
        IDC_BTN_REC_SEND, IDC_BTN_REC_GETENV, IDC_BTN_REC_UPLOAD,
        IDC_BTN_DFU_STATUS, IDC_BTN_DFU_SEND, IDC_BTN_DFU_ABORT,
        IDC_BTN_SVC_INSTALL, IDC_BTN_SVC_UNINSTALL, IDC_CHK_MOCK
    };
    for (int id : kOpButtons) {
        HWND h = GetDlgItem(g_app.hwnd, id);
        if (h) EnableWindow(h, busy ? FALSE : TRUE);
    }
    if (!busy) {
        SetDlgItemTextA(g_app.hwnd, IDC_LBL_STATUS, "Ready");
    }
}

void run_async_task(const std::string& label, std::function<void()> task) {
    if (g_app.worker_busy.exchange(true)) {
        append_log("Another USB operation is already in progress. Please wait...");
        return;
    }
    if (g_app.worker_thread.joinable()) g_app.worker_thread.join();
    set_busy_ui(true);
    HWND hProg = GetDlgItem(g_app.hwnd, IDC_PROGRESS);
    if (hProg) SendMessageA(hProg, PBM_SETPOS, 0, 0);
    SetDlgItemTextA(g_app.hwnd, IDC_LBL_STATUS, ("Working: " + label + "...").c_str());

    g_app.worker_thread = std::thread([fn = std::move(task)]() {
        try {
            fn();
        } catch (const std::exception& ex) {
            post_log(std::string("Unhandled error: ") + ex.what());
        } catch (...) {
            post_log("Unhandled unknown error in background USB worker.");
        }
        g_app.worker_busy.store(false);
        if (g_app.hwnd && !g_app.shutting_down.load()) {
            PostMessageA(g_app.hwnd, WM_APP_BUSY, 0, 0);
        }
    });
}

void stop_syslog_stream() {
    g_app.syslog_stop.store(true);
    if (g_app.syslog_thread.joinable()) {
        g_app.syslog_thread.join();
    }
}

std::shared_ptr<idevice::DriverContext> create_context(bool mock_mode) {
    if (!mock_mode) return idevice::DriverContext::create_default();
    return std::make_shared<idevice::DriverContext>(
        idevice::MockUsbTransport::create_demo_transport());
}

const idevice::DeviceDescriptor* get_selected_device() {
    HWND hList = GetDlgItem(g_app.hwnd, IDC_LIST_DEVICES);
    int sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));
    if (sel < 0 || static_cast<size_t>(sel) >= g_app.devices.size()) return nullptr;
    return &g_app.devices[static_cast<size_t>(sel)];
}

void refresh_device_list(bool verbose = true) {
    if (!g_app.ctx) return;
    HWND hList = GetDlgItem(g_app.hwnd, IDC_LIST_DEVICES);
    int prev_sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));

    g_app.devices = g_app.ctx->enumerate();
    SendMessageA(hList, LB_RESETCONTENT, 0, 0);

    for (const auto& d : g_app.devices) {
        std::ostringstream os;
        os << "[" << d.device_id << "] "
           << idevice_mode_str(d.mode)
           << "  |  VID:0x" << std::hex << std::setw(4) << std::setfill('0') << d.vendor_id
           << " PID:0x" << std::setw(4) << d.product_id << std::dec;
        if (!d.meta.udid.empty()) {
            os << "  |  UDID: " << d.meta.udid;
        } else if (d.meta.ecid) {
            os << "  |  ECID: 0x" << std::hex << *d.meta.ecid << std::dec;
        }
        SendMessageA(hList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(os.str().c_str()));
    }

    if (!g_app.devices.empty()) {
        int idx = (prev_sel >= 0 && static_cast<size_t>(prev_sel) < g_app.devices.size()) ? prev_sel : 0;
        SendMessageA(hList, LB_SETCURSEL, static_cast<WPARAM>(idx), 0);
    }

    if (verbose) {
        std::ostringstream msg;
        msg << "Refreshed [" << g_app.ctx->transport()->name() << "]: "
            << g_app.devices.size() << " Apple USB device(s) detected.";
        append_log(msg.str());
    }
}

void refresh_proxy_list() {
    HWND hList = GetDlgItem(g_app.hwnd, IDC_LIST_PROXIES);
    if (!hList) return;
    SendMessageA(hList, LB_RESETCONTENT, 0, 0);
    for (size_t i = 0; i < g_app.proxies.size(); ++i) {
        const auto& r = g_app.proxies[i];
        std::ostringstream os;
        os << "#" << (i + 1) << "  127.0.0.1:" << r.local_port
           << "  ->  device[" << r.device_id << "]:" << r.device_port;
        SendMessageA(hList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(os.str().c_str()));
    }
}

void stop_all_proxies() {
    for (auto& r : g_app.proxies) {
        if (r.proxy) r.proxy->stop();
        if (r.session) r.session->shutdown();
    }
    g_app.proxies.clear();
    refresh_proxy_list();
}

void restart_hotplug(bool enabled) {
    if (g_app.hotplug) {
        g_app.hotplug->stop();
        g_app.hotplug.reset();
    }
    if (enabled && g_app.ctx) {
        g_app.hotplug = std::make_unique<idevice::HotplugMonitor>(g_app.ctx);
        g_app.hotplug->start(
            [](const idevice::DeviceDescriptor&) {
                if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_HOTPLUG, 1, 0);
            },
            [](uint32_t) {
                if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_HOTPLUG, 0, 0);
            },
            400);
    }
}

void switch_transport(bool mock_mode) {
    stop_syslog_stream();
    stop_all_proxies();
    if (g_app.daemon) { g_app.daemon->stop(); g_app.daemon.reset(); }
    SetDlgItemTextA(g_app.hwnd, IDC_BTN_DAEMON_TOGGLE, "Start Daemon");

    g_app.use_mock = mock_mode;
    g_app.ctx = create_context(mock_mode);
    refresh_device_list();

    bool hp = (IsDlgButtonChecked(g_app.hwnd, IDC_CHK_HOTPLUG) == BST_CHECKED);
    restart_hotplug(hp);
}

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

void attach_optional_pcap(const std::shared_ptr<idevice::MuxSession>& sess,
                          bool enabled, const std::string& path, bool from_worker) {
    if (enabled && !path.empty() && sess) {
        auto w = std::make_shared<idevice::PcapWriter>();
        if (w->open(path)) {
            sess->set_pcap_writer(std::move(w));
            if (from_worker) post_log("PCAP capture active -> " + path);
            else append_log("PCAP capture active -> " + path);
        }
    }
}

void run_cli_sibling(const std::string& args) {
    char exe_dir[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe_dir, MAX_PATH);
    char* slash = std::strrchr(exe_dir, '\\');
    std::string cli_path = slash
        ? std::string(exe_dir, static_cast<size_t>(slash - exe_dir + 1)) + "idevice-usbmuxd.exe"
        : "idevice-usbmuxd.exe";

    run_async_task("CLI (" + args + ")", [cli_path, args]() {
        std::string cmd = "\"" + cli_path + "\" " + args;
        STARTUPINFOA si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESHOWWINDOW;
        si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi{};

        if (CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            WaitForSingleObject(pi.hProcess, 5000);
            DWORD code = 0;
            GetExitCodeProcess(pi.hProcess, &code);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            post_log("Command (" + args + ") exited with code " + std::to_string(code));
        } else {
            post_log("Failed to launch " + cli_path);
        }
        post_progress(100, "Ready");
    });
}

void toggle_shell_mock_registry(bool enabled) {
    HKEY hk = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, CIDERBUS_SHELL_REG_KEY, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &hk, nullptr) == ERROR_SUCCESS) {
        DWORD v = enabled ? 1u : 0u;
        RegSetValueExA(hk, "ShellMock", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
        RegCloseKey(hk);
        append_log(std::string("Explorer Shell Mock Mode ") + (enabled ? "ENABLED" : "DISABLED") +
                   " (HKCU\\Software\\CiderBus\\ShellMock).");
    }
}

void open_in_explorer() {
    std::string target = std::string("::{20D04FE0-3AEA-1069-A2D8-08002B30309D}\\::") + CIDERBUS_SHELL_CLSID_STR;
    ShellExecuteA(g_app.hwnd, "open", "explorer.exe", target.c_str(), nullptr, SW_SHOWNORMAL);
    append_log("Opened CiderBus Apple Devices in Windows Explorer.");
}

void toggle_daemon() {
    if (g_app.daemon && g_app.daemon->is_running()) {
        g_app.daemon->stop();
        g_app.daemon.reset();
        SetDlgItemTextA(g_app.hwnd, IDC_BTN_DAEMON_TOGGLE, "Start Daemon");
        append_log("USBMux daemon stopped.");
        return;
    }

    uint16_t port = 27015;
    try { port = static_cast<uint16_t>(std::stoul(get_ctrl_text(IDC_EDIT_DAEMON_PORT))); } catch (...) {}

    auto d = std::make_unique<idevice::MuxDaemon>(g_app.ctx);
    if (IsDlgButtonChecked(g_app.hwnd, IDC_CHK_PCAP) == BST_CHECKED) {
        std::string p = get_ctrl_text(IDC_EDIT_PCAP_PATH);
        if (!p.empty() && d->enable_pcap(p)) {
            append_log("Daemon PCAP capture enabled: " + p);
        }
    }
    if (!d->start_tcp(port)) {
        append_log("ERROR: Failed to bind USBMux daemon on 127.0.0.1:" + std::to_string(port));
        return;
    }
    d->scan_devices();
    append_log("USBMux daemon listening on 127.0.0.1:" + std::to_string(d->bound_port()) +
               " (Hotplug Listen + PairRecord store active)");
    g_app.daemon = std::move(d);
    SetDlgItemTextA(g_app.hwnd, IDC_BTN_DAEMON_TOGGLE, "Stop Daemon");
}

void add_proxy_rule() {
    const auto* dev = get_selected_device();
    if (!dev || dev->mode != IDEVICE_MODE_NORMAL) {
        append_log("Select a Normal-mode device first to add a USB Port Proxy tunnel.");
        return;
    }
    uint16_t lport = 2222, dport = 22;
    try {
        lport = static_cast<uint16_t>(std::stoul(get_ctrl_text(IDC_EDIT_PROXY_LPORT)));
        dport = static_cast<uint16_t>(std::stoul(get_ctrl_text(IDC_EDIT_PROXY_DPORT)));
    } catch (...) {}

    idevice_status_t st = IDEVICE_OK;
    auto sess = g_app.ctx->open_mux(dev->device_id, &st);
    if (!sess) {
        append_log(std::string("open_mux failed: ") + idevice_status_str(st));
        return;
    }
    attach_optional_pcap(
        sess,
        IsDlgButtonChecked(g_app.hwnd, IDC_CHK_PCAP) == BST_CHECKED,
        get_ctrl_text(IDC_EDIT_PCAP_PATH),
        false);

    auto p = std::make_unique<idevice::PortProxy>(sess, dport);
    if (!p->start(lport)) {
        append_log("ERROR: Failed to bind local proxy port " + std::to_string(lport));
        return;
    }
    ProxyRule rule;
    rule.device_id   = dev->device_id;
    rule.local_port  = p->local_port();
    rule.device_port = dport;
    rule.session     = std::move(sess);
    rule.proxy       = std::move(p);
    append_log("Added Port Proxy tunnel: 127.0.0.1:" + std::to_string(rule.local_port) +
               " -> device[" + std::to_string(rule.device_id) + "]:" + std::to_string(rule.device_port));
    g_app.proxies.push_back(std::move(rule));
    refresh_proxy_list();
}

void stop_selected_proxy() {
    HWND hList = GetDlgItem(g_app.hwnd, IDC_LIST_PROXIES);
    int sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));
    if (sel < 0 || static_cast<size_t>(sel) >= g_app.proxies.size()) {
        append_log("Select an active proxy tunnel to stop.");
        return;
    }
    auto& r = g_app.proxies[static_cast<size_t>(sel)];
    if (r.proxy) r.proxy->stop();
    if (r.session) r.session->shutdown();
    append_log("Stopped Port Proxy tunnel on 127.0.0.1:" + std::to_string(r.local_port));
    g_app.proxies.erase(g_app.proxies.begin() + sel);
    refresh_proxy_list();
}

void afc_refresh_path(const std::string& path) {
    const auto* dev = get_selected_device();
    if (!dev || dev->mode != IDEVICE_MODE_NORMAL) {
        append_log("Select a Normal-mode device to browse AFC files.");
        return;
    }
    auto ctx = g_app.ctx;
    uint32_t dev_id = dev->device_id;
    std::string clean_path = path.empty() ? "/" : path;

    run_async_task("AFC List " + clean_path, [ctx, dev_id, clean_path]() {
        post_progress(30, "Connecting AFC...");
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(dev_id, &st);
        if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
        auto afc = idevice::AfcClient::connect(sess, 5000, &st);
        if (!afc) { post_log(std::string("AFC connect failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }

        std::vector<std::string> names;
        st = afc->read_directory(clean_path, names);
        if (st != IDEVICE_OK) {
            post_log("AFC read_directory(" + clean_path + ") failed: " + idevice_status_str(st));
            post_progress(0, "Ready");
            return;
        }
        std::vector<AfcListItem> items;
        items.reserve(names.size());
        for (const auto& name : names) {
            std::string full = (clean_path == "/") ? ("/" + name) : (clean_path + "/" + name);
            idevice::AfcFileInfo fi{};
            afc->get_file_info(full, fi);
            items.push_back({name, full, fi.is_dir, fi.size});
        }
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            g_app.pending_afc_items = std::move(items);
            g_app.pending_afc_path  = clean_path;
        }
        if (g_app.hwnd && !g_app.shutting_down.load()) {
            PostMessageA(g_app.hwnd, WM_APP_AFC_LIST, 0, 0);
        }
        post_progress(100, "AFC directory loaded");
        post_log("AFC listed " + clean_path + " (" + std::to_string(names.size()) + " entries).");
    });
}

void query_battery_diagnostics() {
    const auto* dev = get_selected_device();
    if (!dev || dev->mode != IDEVICE_MODE_NORMAL) {
        append_log("Select a Normal-mode device for Battery Diagnostics.");
        return;
    }
    auto ctx = g_app.ctx;
    uint32_t dev_id = dev->device_id;
    run_async_task("Battery Diagnostics", [ctx, dev_id]() {
        post_progress(40, "Querying diagnostics_relay...");
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(dev_id, &st);
        if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
        auto diag = idevice::DiagnosticsClient::connect(sess, 5000, &st);
        if (!diag) { post_log(std::string("diagnostics_relay failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
        idevice::BatteryInfo bi{};
        st = diag->get_battery_diagnostics(bi);
        if (st != IDEVICE_OK) { post_log(std::string("GasGauge query failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
        std::ostringstream os;
        os << "Battery: " << bi.current_capacity << "% (" << (bi.is_charging ? "Charging" : "Discharging")
           << ")  |  Cycles: " << bi.cycle_count
           << "  |  Health: " << bi.max_capacity_mah << "/" << bi.design_capacity_mah << " mAh"
           << "  |  " << bi.voltage_mv << " mV  |  " << std::fixed << std::setprecision(1) << bi.temperature_c << " C";
        post_progress(100, "Battery diagnostics complete");
        post_log(os.str());
    });
}

std::string browse_file_dialog(bool save_mode, const char* filter, const std::string& default_name = {}) {
    char path[MAX_PATH] = {};
    if (!default_name.empty()) {
        std::strncpy(path, default_name.c_str(), MAX_PATH - 1);
    }
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = g_app.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = path;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = save_mode ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST;
    BOOL ok = save_mode ? GetSaveFileNameA(&ofn) : GetOpenFileNameA(&ofn);
    return ok ? std::string(path) : std::string{};
}

void init_dpi_awareness() {
    HMODULE u32 = GetModuleHandleA("user32.dll");
    if (!u32) return;
    using PfnDpiCtx = BOOL(WINAPI*)(HANDLE);
    auto pCtx = reinterpret_cast<PfnDpiCtx>(reinterpret_cast<void*>(GetProcAddress(u32, "SetProcessDpiAwarenessContext")));
    if (pCtx) {
        /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (HANDLE)-4 */
        if (pCtx(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)))) return;
    }
    using PfnDpiAware = BOOL(WINAPI*)();
    auto pAware = reinterpret_cast<PfnDpiAware>(reinterpret_cast<void*>(GetProcAddress(u32, "SetProcessDPIAware")));
    if (pAware) pAware();
}

void apply_dark_mode(HWND hwnd, bool enable) {
    g_app.dark_mode = enable;
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    if (dwm) {
        using PfnDwmSet = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        auto pSet = reinterpret_cast<PfnDwmSet>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
        if (pSet) {
            BOOL val = enable ? TRUE : FALSE;
            /* DWMWA_USE_IMMERSIVE_DARK_MODE (20 on Win10 2004+/Win11, 19 on Win10 1903) */
            if (FAILED(pSet(hwnd, 20, &val, sizeof(val)))) {
                pSet(hwnd, 19, &val, sizeof(val));
            }
        }
        FreeLibrary(dwm);
    }
    InvalidateRect(hwnd, nullptr, TRUE);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN);
}

HWND add_ctrl(const char* cls, const char* text, DWORD style,
              int x, int y, int w, int h, int id, HFONT font = nullptr, int tab_idx = -1)
{
    HWND child = CreateWindowExA(
        0, cls, text, WS_CHILD | WS_VISIBLE | style,
        x, y, w, h, g_app.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleA(nullptr), nullptr);
    SendMessageA(child, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : g_app.ui_font), TRUE);
    if (tab_idx >= 0 && tab_idx < kNumTabs) {
        g_app.tab_controls[tab_idx].push_back(id);
    }
    return child;
}

void select_tab(int idx) {
    if (idx < 0 || idx >= kNumTabs) return;
    g_app.current_tab = idx;
    for (int t = 0; t < kNumTabs; ++t) {
        int cmd = (t == idx) ? SW_SHOW : SW_HIDE;
        for (int id : g_app.tab_controls[t]) {
            HWND h = GetDlgItem(g_app.hwnd, id);
            if (h) ShowWindow(h, cmd);
        }
    }
}

void create_ui(HWND hwnd) {
    g_app.hwnd = hwnd;
    g_app.dark_bg_brush   = CreateSolidBrush(RGB(30, 34, 42));
    g_app.dark_edit_brush = CreateSolidBrush(RGB(43, 48, 59));

    g_app.ui_font = CreateFontA(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "Tahoma");

    g_app.mono_font = CreateFontA(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, "Courier New");

    /* Top Toolbar */
    add_ctrl("BUTTON", "Use Mock Simulator (Demo Mode)", BS_AUTOCHECKBOX, 14,  10, 218, 22, IDC_CHK_MOCK);
    add_ctrl("BUTTON", "Auto-Hotplug Watch",             BS_AUTOCHECKBOX, 238, 10, 148, 22, IDC_CHK_HOTPLUG);
    add_ctrl("BUTTON", "Dark Mode",                      BS_AUTOCHECKBOX, 394, 10, 96,  22, IDC_CHK_DARK);
    add_ctrl("BUTTON", "Refresh Devices",                BS_PUSHBUTTON,   562, 7,  126, 26, IDC_BTN_REFRESH);
    add_ctrl("BUTTON", "Minimize to Tray",               BS_PUSHBUTTON,   696, 7,  124, 26, IDC_BTN_MIN_TRAY);

    /* Shared Connected Devices List */
    add_ctrl("BUTTON", "Connected Apple Mobile Devices (Normal / Recovery / DFU)", BS_GROUPBOX, 12, 38, 808, 108, 0);
    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             24, 58, 784, 78, IDC_LIST_DEVICES, g_app.mono_font);

    /* Win32 6-Tab Control */
    HWND hTab = add_ctrl(WC_TABCONTROLA, "", TCS_TABS | WS_CLIPSIBLINGS, 12, 154, 808, 294, IDC_TAB_MAIN);
    const char* kTabTitles[kNumTabs] = {
        "Devices && Shell",
        "Daemon && Proxy",
        "AFC Browser",
        "Syslog, Diag && Apps",
        "Backup, Media && Dev",
        "Recovery && DFU"
    };
    for (int i = 0; i < kNumTabs; ++i) {
        TCITEMA ti{};
        ti.mask    = TCIF_TEXT;
        ti.pszText = const_cast<LPSTR>(kTabTitles[i]);
        SendMessageA(hTab, TCM_INSERTITEMA, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&ti));
    }

    /* ================= TAB 0: Devices, Pairing & Explorer Shell ================= */
    add_ctrl("BUTTON", "Lockdown, TLS Pairing, Driver Coexistence && Wi-Fi Sync", BS_GROUPBOX, 24, 188, 784, 114, IDC_T0_GRP_LOCK, nullptr, 0);
    add_ctrl("BUTTON", "Device Info (Lockdown)", BS_PUSHBUTTON, 38,  214, 174, 28, IDC_BTN_INFO,       nullptr, 0);
    add_ctrl("BUTTON", "Copy UDID / ECID",       BS_PUSHBUTTON, 222, 214, 144, 28, IDC_BTN_COPY_ID,    nullptr, 0);
    add_ctrl("BUTTON", "Pair (X.509/TLS)",       BS_PUSHBUTTON, 376, 214, 134, 28, IDC_BTN_PAIR,       nullptr, 0);
    add_ctrl("BUTTON", "Unpair Device",          BS_PUSHBUTTON, 520, 214, 124, 28, IDC_BTN_UNPAIR,     nullptr, 0);
    add_ctrl("BUTTON", "Driver Wizard",          BS_PUSHBUTTON, 654, 214, 138, 28, IDC_BTN_DRIVER_WIZ, nullptr, 0);

    add_ctrl("BUTTON", "Enter Recovery",         BS_PUSHBUTTON, 38,  254, 174, 28, IDC_BTN_ENTER_REC,  nullptr, 0);
    add_ctrl("BUTTON", "Exit Recovery",          BS_PUSHBUTTON, 222, 254, 144, 28, IDC_BTN_EXIT_REC,   nullptr, 0);
    add_ctrl("BUTTON", "Battery Health (Quick)", BS_PUSHBUTTON, 376, 254, 168, 28, IDC_BTN_QUICK_BAT,  nullptr, 0);
    add_ctrl("BUTTON", "Wi-Fi Sync Scan (mDNS)", BS_PUSHBUTTON, 554, 254, 238, 28, IDC_BTN_WIFI_SCAN,  nullptr, 0);

    add_ctrl("BUTTON", "Windows Explorer Shell Namespace Extension v2 (CiderBusShell.dll)", BS_GROUPBOX,
             24, 312, 784, 122, IDC_T0_GRP_SHELL, nullptr, 0);
    add_ctrl("STATIC", "Embed 'CiderBus Apple Devices' inside My Computer / This PC with Drag && Drop, DCIM Thumbnails, App Docs && Crash Logs.",
             0, 38, 336, 756, 18, IDC_T0_LBL_SHELL1, nullptr, 0);
    add_ctrl("BUTTON", "Register in Explorer",   BS_PUSHBUTTON,   38,  362, 160, 28, IDC_BTN_SHELL_REG,   nullptr, 0);
    add_ctrl("BUTTON", "Unregister",             BS_PUSHBUTTON,   208, 362, 118, 28, IDC_BTN_SHELL_UNREG, nullptr, 0);
    add_ctrl("BUTTON", "Open in Explorer",       BS_PUSHBUTTON,   336, 362, 142, 28, IDC_BTN_SHELL_OPEN,  nullptr, 0);
    add_ctrl("BUTTON", "Enable Explorer Mock Demo", BS_AUTOCHECKBOX, 494, 365, 220, 22, IDC_CHK_SHELL_MOCK, nullptr, 0);
    add_ctrl("STATIC", "Tip: Works per-machine (Admin) or per-user (HKCU) on Windows XP SP3 through Windows 11.",
             0, 38, 402, 756, 18, IDC_T0_LBL_SHELL2, nullptr, 0);

    /* ================= TAB 1: USBMux Daemon & Multi-Port Proxy ================= */
    add_ctrl("BUTTON", "USBMux Daemon, Wireshark PCAP && Windows Service", BS_GROUPBOX,
             24, 188, 784, 102, IDC_T1_GRP_DAEMON, nullptr, 1);
    add_ctrl("STATIC", "Daemon Port:", 0, 38, 214, 82, 18, IDC_T1_LBL_DPORT, nullptr, 1);
    add_ctrl("EDIT", "27015", WS_BORDER | ES_NUMBER, 122, 211, 58, 22, IDC_EDIT_DAEMON_PORT, nullptr, 1);
    add_ctrl("BUTTON", "Start Daemon", BS_PUSHBUTTON, 188, 209, 106, 26, IDC_BTN_DAEMON_TOGGLE, nullptr, 1);
    add_ctrl("BUTTON", "PCAP:", BS_AUTOCHECKBOX, 306, 211, 56, 22, IDC_CHK_PCAP, nullptr, 1);
    add_ctrl("EDIT", "ciderbus_capture.pcap", WS_BORDER | ES_AUTOHSCROLL, 364, 211, 336, 22, IDC_EDIT_PCAP_PATH, nullptr, 1);
    add_ctrl("BUTTON", "Browse...", BS_PUSHBUTTON, 708, 209, 86, 26, IDC_BTN_BROWSE_PCAP, nullptr, 1);

    add_ctrl("STATIC", "Win Service:", 0, 38, 252, 82, 18, IDC_T1_LBL_SVC, nullptr, 1);
    add_ctrl("BUTTON", "Install Service",   BS_PUSHBUTTON, 122, 248, 126, 26, IDC_BTN_SVC_INSTALL,   nullptr, 1);
    add_ctrl("BUTTON", "Uninstall Service", BS_PUSHBUTTON, 256, 248, 128, 26, IDC_BTN_SVC_UNINSTALL, nullptr, 1);
    add_ctrl("STATIC", "Serves binary + XML plist usbmuxd clients (Listen + PairRecord store).",
             0, 396, 252, 400, 18, IDC_T1_LBL_DTIP, nullptr, 1);

    add_ctrl("BUTTON", "Multi-Port USB Proxy Manager (Concurrent iproxy Tunnels)", BS_GROUPBOX,
             24, 298, 784, 138, IDC_T1_GRP_PROXY, nullptr, 1);
    add_ctrl("STATIC", "Local Port:",  0, 38,  324, 70, 18, IDC_T1_LBL_LPORT, nullptr, 1);
    add_ctrl("EDIT", "2222", WS_BORDER | ES_NUMBER, 110, 321, 58, 22, IDC_EDIT_PROXY_LPORT, nullptr, 1);
    add_ctrl("STATIC", "Device Port:", 0, 178, 324, 76, 18, IDC_T1_LBL_PPORT, nullptr, 1);
    add_ctrl("EDIT", "22",   WS_BORDER | ES_NUMBER, 256, 321, 58, 22, IDC_EDIT_PROXY_DPORT, nullptr, 1);
    add_ctrl("BUTTON", "Add Tunnel",    BS_PUSHBUTTON, 326, 319, 104, 26, IDC_BTN_PROXY_ADD,      nullptr, 1);
    add_ctrl("BUTTON", "Stop Selected", BS_PUSHBUTTON, 438, 319, 110, 26, IDC_BTN_PROXY_STOP_ONE, nullptr, 1);
    add_ctrl("BUTTON", "Stop All",      BS_PUSHBUTTON, 556, 319, 86,  26, IDC_BTN_PROXY_STOP_ALL, nullptr, 1);
    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             38, 354, 756, 70, IDC_LIST_PROXIES, g_app.mono_font, 1);

    /* ================= TAB 2: AFC File Browser ================= */
    add_ctrl("STATIC", "Path:", 0, 26, 196, 38, 18, IDC_T2_LBL_PATH, nullptr, 2);
    add_ctrl("EDIT", "/", WS_BORDER | ES_AUTOHSCROLL, 66, 193, 320, 22, IDC_EDIT_AFC_PATH, nullptr, 2);
    add_ctrl("BUTTON", "Up",         BS_PUSHBUTTON, 394, 191, 52, 26, IDC_BTN_AFC_UP,      nullptr, 2);
    add_ctrl("BUTTON", "List / Go",  BS_PUSHBUTTON, 452, 191, 82, 26, IDC_BTN_AFC_REFRESH, nullptr, 2);
    add_ctrl("EDIT", "NewFolder", WS_BORDER | ES_AUTOHSCROLL, 544, 193, 152, 22, IDC_EDIT_AFC_NEWDIR, nullptr, 2);
    add_ctrl("BUTTON", "New Folder", BS_PUSHBUTTON, 702, 191, 104, 26, IDC_BTN_AFC_MKDIR,  nullptr, 2);

    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             26, 224, 780, 174, IDC_LIST_AFC, g_app.mono_font, 2);

    add_ctrl("BUTTON", "Download (Pull)...", BS_PUSHBUTTON, 26,  406, 146, 28, IDC_BTN_AFC_PULL,    nullptr, 2);
    add_ctrl("BUTTON", "Upload (Push)...",   BS_PUSHBUTTON, 180, 406, 136, 28, IDC_BTN_AFC_PUSH,    nullptr, 2);
    add_ctrl("BUTTON", "Delete Selected",    BS_PUSHBUTTON, 324, 406, 128, 28, IDC_BTN_AFC_DELETE,  nullptr, 2);
    add_ctrl("BUTTON", "Storage Info",       BS_PUSHBUTTON, 460, 406, 114, 28, IDC_BTN_AFC_DEVINFO, nullptr, 2);

    /* ================= TAB 3: Syslog, Diagnostics & Apps ================= */
    add_ctrl("BUTTON", "Live iOS Syslog Streamer (com.apple.syslog_relay)", BS_GROUPBOX,
             24, 188, 784, 72, IDC_T3_GRP_SYSLOG, nullptr, 3);
    add_ctrl("STATIC", "Filter:", 0, 38, 218, 46, 18, IDC_T3_LBL_FILTER, nullptr, 3);
    add_ctrl("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 86, 215, 420, 22, IDC_EDIT_SYSLOG_FILTER, nullptr, 3);
    add_ctrl("BUTTON", "Start Syslog", BS_PUSHBUTTON, 518, 213, 124, 26, IDC_BTN_SYSLOG_START, nullptr, 3);
    add_ctrl("BUTTON", "Stop Syslog",  BS_PUSHBUTTON, 650, 213, 124, 26, IDC_BTN_SYSLOG_STOP,  nullptr, 3);

    add_ctrl("BUTTON", "Diagnostics && Power Controls (com.apple.mobile.diagnostics_relay)", BS_GROUPBOX,
             24, 268, 784, 74, IDC_T3_GRP_DIAG, nullptr, 3);
    add_ctrl("BUTTON", "Battery Health",  BS_PUSHBUTTON, 38,  298, 150, 28, IDC_BTN_DIAG_BATTERY,  nullptr, 3);
    add_ctrl("BUTTON", "Restart Device",  BS_PUSHBUTTON, 198, 298, 140, 28, IDC_BTN_DIAG_RESTART,  nullptr, 3);
    add_ctrl("BUTTON", "Sleep Device",    BS_PUSHBUTTON, 348, 298, 140, 28, IDC_BTN_DIAG_SLEEP,    nullptr, 3);
    add_ctrl("BUTTON", "Shutdown Device", BS_PUSHBUTTON, 498, 298, 150, 28, IDC_BTN_DIAG_SHUTDOWN, nullptr, 3);

    add_ctrl("BUTTON", "Installed Apps, IPA Sideloading && Export (installation_proxy)", BS_GROUPBOX,
             24, 350, 784, 84, IDC_T3_GRP_APPS, nullptr, 3);
    add_ctrl("STATIC", "App Type:", 0, 38, 384, 64, 18, IDC_T3_LBL_APPS, nullptr, 3);
    HWND hCmb = add_ctrl("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL, 104, 380, 100, 100, IDC_CMB_APP_TYPE, nullptr, 3);
    SendMessageA(hCmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("Any"));
    SendMessageA(hCmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("User"));
    SendMessageA(hCmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("System"));
    SendMessageA(hCmb, CB_SETCURSEL, 0, 0);
    add_ctrl("BUTTON", "List Apps",      BS_PUSHBUTTON, 214, 378, 114, 28, IDC_BTN_APPS_LIST,   nullptr, 3);
    add_ctrl("BUTTON", "Install IPA...", BS_PUSHBUTTON, 336, 378, 126, 28, IDC_BTN_IPA_INSTALL, nullptr, 3);
    add_ctrl("BUTTON", "Export JSON...", BS_PUSHBUTTON, 470, 378, 120, 28, IDC_BTN_APPS_JSON,   nullptr, 3);
    add_ctrl("BUTTON", "Export CSV...",  BS_PUSHBUTTON, 598, 378, 120, 28, IDC_BTN_APPS_CSV,    nullptr, 3);

    /* ================= TAB 4: Backup, Media & Developer Toolkit (v1.3.0) ================= */
    add_ctrl("BUTTON", "Local Backup (MobileBackup2), Live Screenshot && Crash Reports", BS_GROUPBOX,
             24, 188, 784, 108, IDC_T5_GRP_BKP, nullptr, 4);
    add_ctrl("BUTTON", "Backup Device Now",      BS_PUSHBUTTON, 38,  218, 174, 28, IDC_BTN_BACKUP_NOW,     nullptr, 4);
    add_ctrl("BUTTON", "Restore Local Backup",   BS_PUSHBUTTON, 222, 218, 174, 28, IDC_BTN_BACKUP_RESTORE, nullptr, 4);
    add_ctrl("BUTTON", "Capture Screenshot...",  BS_PUSHBUTTON, 406, 218, 180, 28, IDC_BTN_SCREENSHOT,     nullptr, 4);
    add_ctrl("BUTTON", "Export Crash Logs ZIP",  BS_PUSHBUTTON, 596, 218, 196, 28, IDC_BTN_CRASH_ZIP,      nullptr, 4);

    add_ctrl("BUTTON", "Developer Disk Image, Processes, Profiles && GPS Simulator", BS_GROUPBOX,
             24, 306, 784, 128, IDC_T5_GRP_DEV, nullptr, 4);
    add_ctrl("BUTTON", "Mount Dev Image...",     BS_PUSHBUTTON, 38,  334, 174, 28, IDC_BTN_DDI_MOUNT,      nullptr, 4);
    add_ctrl("BUTTON", "List Running Processes", BS_PUSHBUTTON, 222, 334, 180, 28, IDC_BTN_PROCS,          nullptr, 4);
    add_ctrl("BUTTON", "List Device Profiles",   BS_PUSHBUTTON, 412, 334, 174, 28, IDC_BTN_PROFILES,       nullptr, 4);

    add_ctrl("STATIC", "GPS Lat/Lon:", 0, 38, 382, 82, 18, IDC_T5_LBL_GPS, nullptr, 4);
    add_ctrl("EDIT", "37.334900",   WS_BORDER | ES_AUTOHSCROLL, 124, 379, 110, 22, IDC_EDIT_GPS_LAT, nullptr, 4);
    add_ctrl("EDIT", "-122.009000", WS_BORDER | ES_AUTOHSCROLL, 242, 379, 116, 22, IDC_EDIT_GPS_LON, nullptr, 4);
    add_ctrl("BUTTON", "Simulate GPS", BS_PUSHBUTTON, 368, 376, 128, 28, IDC_BTN_GPS_SET,   nullptr, 4);
    add_ctrl("BUTTON", "Clear GPS",    BS_PUSHBUTTON, 506, 376, 112, 28, IDC_BTN_GPS_CLEAR, nullptr, 4);

    /* ================= TAB 5: Recovery & DFU ================= */
    add_ctrl("BUTTON", "Recovery Mode (iBoot)", BS_GROUPBOX, 24, 188, 784, 114, IDC_T4_GRP_REC, nullptr, 5);
    add_ctrl("STATIC", "iBoot Cmd/Var:", 0, 38, 216, 92, 18, IDC_T4_LBL_CMD, nullptr, 5);
    add_ctrl("EDIT", "build-version", WS_BORDER | ES_AUTOHSCROLL, 132, 213, 390, 22, IDC_EDIT_REC_CMD, nullptr, 5);
    add_ctrl("BUTTON", "Send iBoot Cmd", BS_PUSHBUTTON, 532, 211, 132, 26, IDC_BTN_REC_SEND,   nullptr, 5);
    add_ctrl("BUTTON", "GetEnv",         BS_PUSHBUTTON, 672, 211, 120, 26, IDC_BTN_REC_GETENV, nullptr, 5);

    add_ctrl("STATIC", "Image File:", 0, 38, 256, 92, 18, IDC_T4_LBL_IMG, nullptr, 5);
    add_ctrl("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 132, 253, 390, 22, IDC_EDIT_IMG_PATH, nullptr, 5);
    add_ctrl("BUTTON", "Browse...",       BS_PUSHBUTTON, 532, 251, 100, 26, IDC_BTN_BROWSE_IMG, nullptr, 5);
    add_ctrl("BUTTON", "Recovery Upload", BS_PUSHBUTTON, 640, 251, 152, 26, IDC_BTN_REC_UPLOAD, nullptr, 5);

    add_ctrl("BUTTON", "DFU Mode (SecureROM USB DFU 1.1)", BS_GROUPBOX, 24, 312, 784, 116, IDC_T4_GRP_DFU, nullptr, 5);
    add_ctrl("BUTTON", "DFU Status",     BS_PUSHBUTTON, 38,  342, 150, 28, IDC_BTN_DFU_STATUS, nullptr, 5);
    add_ctrl("BUTTON", "DFU Send Image", BS_PUSHBUTTON, 198, 342, 160, 28, IDC_BTN_DFU_SEND,   nullptr, 5);
    add_ctrl("BUTTON", "DFU Abort",      BS_PUSHBUTTON, 368, 342, 140, 28, IDC_BTN_DFU_ABORT,  nullptr, 5);
    add_ctrl("STATIC", "Tip: Choose an Image File above, select a DFU-mode device, and click DFU Send Image (2048B blocks with live progress).",
             0, 38, 386, 756, 18, IDC_T4_LBL_DFUTIP, nullptr, 5);

    /* ================= Shared Bottom Activity Log & Progress ================= */
    add_ctrl("BUTTON", "Live Activity Log && Transfer Progress", BS_GROUPBOX, 12, 456, 808, 184, 0);
    add_ctrl("EDIT", "", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
             24, 476, 784, 120, IDC_EDIT_LOG, g_app.mono_font);
    add_ctrl("STATIC", "Ready", SS_ENDELLIPSIS, 24, 608, 220, 18, IDC_LBL_STATUS);
    HWND hProg = add_ctrl(PROGRESS_CLASSA, "", PBS_SMOOTH, 250, 606, 464, 20, IDC_PROGRESS);
    if (hProg) {
        SendMessageA(hProg, PBM_SETRANGE32, 0, 100);
        SendMessageA(hProg, PBM_SETPOS, 0, 0);
    }
    add_ctrl("BUTTON", "Clear Log", BS_PUSHBUTTON, 722, 603, 86, 26, IDC_BTN_CLEAR_LOG);

    /* System Tray Icon */
    g_app.nid.cbSize           = sizeof(g_app.nid);
    g_app.nid.hWnd             = hwnd;
    g_app.nid.uID              = 1;
    g_app.nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_app.nid.uCallbackMessage = WM_APP_TRAY;
    g_app.nid.hIcon            = g_app.icon_small ? g_app.icon_small
                                                  : LoadIconA(nullptr, IDI_APPLICATION);
    std::strncpy(g_app.nid.szTip, "CiderBus v1.3.0 - Apple Mobile Device Driver", sizeof(g_app.nid.szTip) - 1);
    g_app.tray_added = (Shell_NotifyIconA(NIM_ADD, &g_app.nid) != FALSE);

    CheckDlgButton(hwnd, IDC_CHK_HOTPLUG, BST_CHECKED);
    if (g_app.use_mock) CheckDlgButton(hwnd, IDC_CHK_MOCK, BST_CHECKED);

    SendMessageA(hTab, TCM_SETCURSEL, static_cast<WPARAM>(g_app.initial_tab), 0);
    select_tab(g_app.initial_tab);

    append_log("CiderBus v1.3.0 Control Center started (XP SP3 - Win 11 | Shell v2 + TLS + Backup2 + Media + Dev).");
    switch_transport(g_app.use_mock);
}

void show_tray_menu(HWND hwnd) {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuA(menu, MF_STRING, IDM_TRAY_SHOW,    "Open CiderBus Control Center");
    AppendMenuA(menu, MF_STRING, IDM_TRAY_EXPLORER,"Browse Devices in Windows Explorer");
    AppendMenuA(menu, MF_STRING, IDM_TRAY_REFRESH, "Refresh Devices");
    AppendMenuA(menu, MF_STRING, IDM_TRAY_DAEMON,
                (g_app.daemon && g_app.daemon->is_running()) ? "Stop USBMux Daemon" : "Start USBMux Daemon");
    AppendMenuA(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuA(menu, MF_STRING, IDM_TRAY_EXIT, "Exit CiderBus");

    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        create_ui(hwnd);
        return 0;

    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(lp);
        if (nm && nm->idFrom == IDC_TAB_MAIN && nm->code == TCN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageA(nm->hwndFrom, TCM_GETCURSEL, 0, 0));
            select_tab(sel);
        }
        return 0;
    }

    case WM_APP_HOTPLUG:
        refresh_device_list(false);
        return 0;

    case WM_APP_LOG: {
        std::vector<std::string> batch;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            batch.swap(g_app.pending_logs);
        }
        for (const auto& line : batch) append_log(line);
        return 0;
    }

    case WM_APP_PROGRESS: {
        HWND hProg = GetDlgItem(hwnd, IDC_PROGRESS);
        if (hProg) SendMessageA(hProg, PBM_SETPOS, wp, 0);
        std::string status;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            status = g_app.pending_status;
        }
        if (!status.empty()) SetDlgItemTextA(hwnd, IDC_LBL_STATUS, status.c_str());
        return 0;
    }

    case WM_APP_BUSY:
        set_busy_ui(wp != 0);
        return 0;

    case WM_APP_AFC_LIST: {
        std::vector<AfcListItem> items;
        std::string cur_path;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            items.swap(g_app.pending_afc_items);
            cur_path = g_app.pending_afc_path;
        }
        g_app.afc_items = std::move(items);
        SetDlgItemTextA(hwnd, IDC_EDIT_AFC_PATH, cur_path.c_str());
        HWND hList = GetDlgItem(hwnd, IDC_LIST_AFC);
        SendMessageA(hList, LB_RESETCONTENT, 0, 0);
        for (const auto& it : g_app.afc_items) {
            std::ostringstream os;
            os << (it.is_dir ? "[DIR]   " : "[FILE]  ")
               << std::setw(10) << it.size << " B   " << it.name;
            SendMessageA(hList, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(os.str().c_str()));
        }
        return 0;
    }

    case WM_APP_TRAY:
        if (lp == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd, SW_SHOW);
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (lp == WM_RBUTTONUP) {
            show_tray_menu(hwnd);
        }
        return 0;

    case WM_COMMAND: {
        const int id   = LOWORD(wp);
        const int code = HIWORD(wp);

        if (id == IDC_LIST_AFC && code == LBN_DBLCLK) {
            HWND hList = GetDlgItem(hwnd, IDC_LIST_AFC);
            int sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));
            if (sel >= 0 && static_cast<size_t>(sel) < g_app.afc_items.size() && g_app.afc_items[static_cast<size_t>(sel)].is_dir) {
                afc_refresh_path(g_app.afc_items[static_cast<size_t>(sel)].full_path);
            }
            return 0;
        }

        switch (id) {
        case IDC_CHK_MOCK:
            switch_transport(IsDlgButtonChecked(hwnd, IDC_CHK_MOCK) == BST_CHECKED);
            return 0;
        case IDC_CHK_HOTPLUG:
            restart_hotplug(IsDlgButtonChecked(hwnd, IDC_CHK_HOTPLUG) == BST_CHECKED);
            append_log(IsDlgButtonChecked(hwnd, IDC_CHK_HOTPLUG) == BST_CHECKED
                           ? "Auto-Hotplug monitoring enabled."
                           : "Auto-Hotplug monitoring paused.");
            return 0;
        case IDC_BTN_REFRESH:
        case IDM_TRAY_REFRESH:
            refresh_device_list();
            return 0;
        case IDC_BTN_MIN_TRAY:
            ShowWindow(hwnd, SW_HIDE);
            return 0;
        case IDM_TRAY_SHOW:
            ShowWindow(hwnd, SW_SHOW);
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
            return 0;
        case IDM_TRAY_EXPLORER:
        case IDC_BTN_SHELL_OPEN:
            open_in_explorer();
            return 0;
        case IDM_TRAY_EXIT:
            DestroyWindow(hwnd);
            return 0;

        /* Tab 0 */
        case IDC_BTN_INFO: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Lockdown Info."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            bool pcap_on = (IsDlgButtonChecked(hwnd, IDC_CHK_PCAP) == BST_CHECKED);
            std::string pcap_path = get_ctrl_text(IDC_EDIT_PCAP_PATH);
            run_async_task("Lockdown Info", [ctx, dev_id, pcap_on, pcap_path]() {
                post_progress(30, "Querying lockdownd...");
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                attach_optional_pcap(sess, pcap_on, pcap_path, true);
                auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
                if (!ld) { post_log(std::string("lockdownd connect failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                idevice::LockdownDeviceInfo info{};
                st = ld->get_device_info(info);
                if (st != IDEVICE_OK) { post_log(std::string("GetValue failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                post_progress(100, "Lockdown info retrieved");
                post_log("=== Lockdown Info [" + std::to_string(dev_id) + "] ===");
                post_log("  Name: " + info.device_name + "  |  Model: " + info.product_type + " (" + info.hardware_model + ")");
                post_log("  iOS: " + info.product_version + " (" + info.build_version + ")  |  Arch: " + info.cpu_architecture +
                         "  |  USBMux v" + std::to_string(sess->protocol_version()));
                post_log("  Serial: " + info.serial_number + "  |  UDID: " + info.udid);
            });
            return 0;
        }
        case IDC_BTN_COPY_ID: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a device first."); return 0; }
            std::string val = !dev->meta.udid.empty() ? dev->meta.udid : dev->serial;
            if (OpenClipboard(hwnd)) {
                EmptyClipboard();
                HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, val.size() + 1);
                if (hg) {
                    void* p = GlobalLock(hg);
                    std::memcpy(p, val.c_str(), val.size() + 1);
                    GlobalUnlock(hg);
                    SetClipboardData(CF_TEXT, hg);
                }
                CloseClipboard();
                append_log("Copied to clipboard: " + val);
            }
            return 0;
        }
        case IDC_BTN_PAIR:
        case IDC_BTN_UNPAIR: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Pair/Unpair."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            bool do_pair = (id == IDC_BTN_PAIR);
            run_async_task(do_pair ? "Pair Device" : "Unpair Device", [ctx, dev_id, do_pair]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
                if (!ld) { post_log(std::string("lockdownd connect failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                idevice::PairRecord rec;
                st = do_pair ? ld->pair(rec) : ld->unpair(rec);
                post_progress(100, do_pair ? "Pair finished" : "Unpair finished");
                post_log(std::string(do_pair ? "Lockdown Pair -> " : "Lockdown Unpair -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_ENTER_REC: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Enter Recovery", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); return; }
                auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
                if (!ld) { post_log(std::string("lockdownd connect failed: ") + idevice_status_str(st)); return; }
                st = ld->enter_recovery();
                post_progress(100, "EnterRecovery sent");
                post_log(std::string("EnterRecovery -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_EXIT_REC: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_RECOVERY) { append_log("Select a Recovery-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Exit Recovery", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); return; }
                st = rec->exit_recovery();
                post_progress(100, "Exit Recovery sent");
                post_log(std::string("Exit Recovery -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_QUICK_BAT:
        case IDC_BTN_DIAG_BATTERY:
            query_battery_diagnostics();
            return 0;
        case IDC_BTN_SHELL_REG:
            run_cli_sibling("shell-register");
            return 0;
        case IDC_BTN_SHELL_UNREG:
            run_cli_sibling("shell-unregister");
            return 0;
        case IDC_CHK_SHELL_MOCK:
            toggle_shell_mock_registry(IsDlgButtonChecked(hwnd, IDC_CHK_SHELL_MOCK) == BST_CHECKED);
            return 0;

        /* Tab 1 */
        case IDC_BTN_DAEMON_TOGGLE:
        case IDM_TRAY_DAEMON:
            toggle_daemon();
            return 0;
        case IDC_BTN_BROWSE_PCAP: {
            std::string p = browse_file_dialog(true, "Wireshark PCAP (*.pcap)\0*.pcap\0All Files (*.*)\0*.*\0", "ciderbus_capture.pcap");
            if (!p.empty()) SetDlgItemTextA(hwnd, IDC_EDIT_PCAP_PATH, p.c_str());
            return 0;
        }
        case IDC_BTN_SVC_INSTALL:
            run_cli_sibling("install-service");
            return 0;
        case IDC_BTN_SVC_UNINSTALL:
            run_cli_sibling("uninstall-service");
            return 0;
        case IDC_BTN_PROXY_ADD:
            add_proxy_rule();
            return 0;
        case IDC_BTN_PROXY_STOP_ONE:
            stop_selected_proxy();
            return 0;
        case IDC_BTN_PROXY_STOP_ALL:
            stop_all_proxies();
            append_log("Stopped all active USB Port Proxy tunnels.");
            return 0;

        /* Tab 2: AFC */
        case IDC_BTN_AFC_REFRESH:
            afc_refresh_path(get_ctrl_text(IDC_EDIT_AFC_PATH));
            return 0;
        case IDC_BTN_AFC_UP: {
            std::string cur = get_ctrl_text(IDC_EDIT_AFC_PATH);
            while (cur.size() > 1 && cur.back() == '/') cur.pop_back();
            size_t slash = cur.find_last_of('/');
            std::string parent = (slash == std::string::npos || slash == 0) ? "/" : cur.substr(0, slash);
            afc_refresh_path(parent);
            return 0;
        }
        case IDC_BTN_AFC_MKDIR: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            std::string cur = get_ctrl_text(IDC_EDIT_AFC_PATH);
            std::string sub = get_ctrl_text(IDC_EDIT_AFC_NEWDIR);
            if (sub.empty()) return 0;
            std::string target = (cur.empty() || cur == "/") ? ("/" + sub) : (cur + "/" + sub);
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("AFC Mkdir", [ctx, dev_id, target]() {
                auto sess = ctx->open_mux(dev_id);
                auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
                idevice_status_t st = afc ? afc->make_directory(target) : IDEVICE_ERR_IO;
                post_progress(100, "Mkdir complete");
                post_log("AFC mkdir(" + target + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_AFC_PULL: {
            const auto* dev = get_selected_device();
            HWND hList = GetDlgItem(hwnd, IDC_LIST_AFC);
            int sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));
            if (!dev || sel < 0 || static_cast<size_t>(sel) >= g_app.afc_items.size() ||
                g_app.afc_items[static_cast<size_t>(sel)].is_dir) {
                append_log("Select an AFC file to download.");
                return 0;
            }
            const auto item = g_app.afc_items[static_cast<size_t>(sel)];
            std::string dst = browse_file_dialog(true, "All Files (*.*)\0*.*\0", item.name);
            if (dst.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("AFC Pull " + item.name, [ctx, dev_id, item, dst]() {
                auto sess = ctx->open_mux(dev_id);
                auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
                if (!afc) { post_log("AFC connect failed."); post_progress(0, "Ready"); return; }
                std::vector<uint8_t> data;
                idevice_status_t st = afc->read_file(item.full_path, data, [](size_t got, size_t tot) {
                    int pct = (tot > 0) ? static_cast<int>((got * 100) / tot) : 100;
                    post_progress(pct, "AFC Download: " + std::to_string(pct) + "%");
                });
                if (st == IDEVICE_OK && write_file_bytes(dst, data)) {
                    post_progress(100, "Download complete");
                    post_log("AFC downloaded " + std::to_string(data.size()) + " B -> " + dst);
                } else {
                    post_progress(0, "Download failed");
                    post_log("AFC download failed: " + std::string(idevice_status_str(st)));
                }
            });
            return 0;
        }
        case IDC_BTN_AFC_PUSH: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            std::string src = browse_file_dialog(false, "All Files (*.*)\0*.*\0");
            if (src.empty()) return 0;
            size_t sl = src.find_last_of("\\/");
            std::string fname = (sl != std::string::npos) ? src.substr(sl + 1) : src;
            std::string cur = get_ctrl_text(IDC_EDIT_AFC_PATH);
            std::string dst = (cur.empty() || cur == "/") ? ("/" + fname) : (cur + "/" + fname);
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("AFC Push " + fname, [ctx, dev_id, src, dst]() {
                std::vector<uint8_t> data;
                if (!read_file_bytes(src, data)) { post_log("Failed to read local file: " + src); return; }
                auto sess = ctx->open_mux(dev_id);
                auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
                if (!afc) { post_log("AFC connect failed."); return; }
                idevice_status_t st = afc->write_file(dst, data, [](size_t sent, size_t tot) {
                    int pct = (tot > 0) ? static_cast<int>((sent * 100) / tot) : 100;
                    post_progress(pct, "AFC Upload: " + std::to_string(pct) + "%");
                });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Upload complete" : "Upload failed");
                post_log("AFC uploaded " + std::to_string(data.size()) + " B -> " + dst + " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_AFC_DELETE: {
            const auto* dev = get_selected_device();
            HWND hList = GetDlgItem(hwnd, IDC_LIST_AFC);
            int sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));
            if (!dev || sel < 0 || static_cast<size_t>(sel) >= g_app.afc_items.size()) {
                append_log("Select an AFC entry to delete.");
                return 0;
            }
            std::string target = g_app.afc_items[static_cast<size_t>(sel)].full_path;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("AFC Delete", [ctx, dev_id, target]() {
                auto sess = ctx->open_mux(dev_id);
                auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
                idevice_status_t st = afc ? afc->remove_path(target) : IDEVICE_ERR_IO;
                post_progress(100, "Delete complete");
                post_log("AFC remove(" + target + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_AFC_DEVINFO: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("AFC Storage Info", [ctx, dev_id]() {
                auto sess = ctx->open_mux(dev_id);
                auto afc = sess ? idevice::AfcClient::connect(sess) : nullptr;
                std::map<std::string, std::string> info;
                idevice_status_t st = afc ? afc->get_device_info(info) : IDEVICE_ERR_IO;
                post_progress(100, "Storage info queried");
                if (st == IDEVICE_OK) {
                    std::ostringstream os;
                    os << "AFC Storage:";
                    for (const auto& [k, v] : info) os << "  " << k << "=" << v;
                    post_log(os.str());
                } else {
                    post_log("AFC get_device_info failed.");
                }
            });
            return 0;
        }

        /* Tab 3: Syslog, Diagnostics & Apps */
        case IDC_BTN_SYSLOG_START: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Syslog."); return 0; }
            stop_syslog_stream();
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string filter = get_ctrl_text(IDC_EDIT_SYSLOG_FILTER);
            g_app.syslog_stop.store(false);
            append_log("Starting live iOS Syslog stream" + (filter.empty() ? "" : (" (filter=\"" + filter + "\")")) + "...");
            g_app.syslog_thread = std::thread([ctx, dev_id, filter]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto sl = sess ? idevice::SyslogRelayClient::connect(sess, 5000, &st) : nullptr;
                if (!sl) {
                    post_log(std::string("syslog_relay connect failed: ") + idevice_status_str(st));
                    return;
                }
                (void)sl->stream([](const std::string& line) {
                    post_log("[SYSLOG] " + line);
                }, g_app.syslog_stop, filter, 0, 200);
                post_log("Syslog stream stopped.");
            });
            return 0;
        }
        case IDC_BTN_SYSLOG_STOP:
            stop_syslog_stream();
            return 0;
        case IDC_BTN_DIAG_RESTART:
        case IDC_BTN_DIAG_SLEEP:
        case IDC_BTN_DIAG_SHUTDOWN: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string act = (id == IDC_BTN_DIAG_RESTART) ? "Restart" : ((id == IDC_BTN_DIAG_SLEEP) ? "Sleep" : "Shutdown");
            run_async_task("Diagnostics " + act, [ctx, dev_id, id, act]() {
                auto sess = ctx->open_mux(dev_id);
                auto diag = sess ? idevice::DiagnosticsClient::connect(sess) : nullptr;
                idevice_status_t st = IDEVICE_ERR_IO;
                if (diag) {
                    if (id == IDC_BTN_DIAG_RESTART)       st = diag->restart();
                    else if (id == IDC_BTN_DIAG_SLEEP)    st = diag->sleep();
                    else                                  st = diag->shutdown();
                }
                post_progress(100, act + " sent");
                post_log("Diagnostics " + act + " -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_APPS_LIST:
        case IDC_BTN_APPS_JSON:
        case IDC_BTN_APPS_CSV: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            HWND hCmb = GetDlgItem(hwnd, IDC_CMB_APP_TYPE);
            int csel = static_cast<int>(SendMessageA(hCmb, CB_GETCURSEL, 0, 0));
            std::string app_type = (csel == 1) ? "User" : ((csel == 2) ? "System" : "Any");
            std::string export_path;
            if (id == IDC_BTN_APPS_JSON) {
                export_path = browse_file_dialog(true, "JSON Files (*.json)\0*.json\0", "installed_apps.json");
                if (export_path.empty()) return 0;
            } else if (id == IDC_BTN_APPS_CSV) {
                export_path = browse_file_dialog(true, "CSV Files (*.csv)\0*.csv\0", "installed_apps.csv");
                if (export_path.empty()) return 0;
            }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Installed Apps", [ctx, dev_id, app_type, id, export_path]() {
                auto sess = ctx->open_mux(dev_id);
                auto ip = sess ? idevice::InstallProxyClient::connect(sess) : nullptr;
                if (!ip) { post_log("installation_proxy connect failed."); return; }
                std::vector<idevice::InstalledAppInfo> apps;
                idevice_status_t st = ip->browse_apps(app_type, apps);
                if (st != IDEVICE_OK) { post_log(std::string("browse_apps failed: ") + idevice_status_str(st)); return; }
                post_progress(100, "Apps retrieved (" + std::to_string(apps.size()) + ")");
                if (id == IDC_BTN_APPS_LIST) {
                    post_log("=== Installed Apps (" + app_type + ": " + std::to_string(apps.size()) + ") ===");
                    for (const auto& a : apps) {
                        post_log("  [" + a.app_type + "] " + a.bundle_id + "  (" + a.display_name + " v" + a.short_version + ")");
                    }
                } else {
                    std::string body = (id == IDC_BTN_APPS_JSON)
                        ? idevice::InstallProxyClient::to_json(apps)
                        : idevice::InstallProxyClient::to_csv(apps);
                    std::vector<uint8_t> bytes(body.begin(), body.end());
                    if (write_file_bytes(export_path, bytes)) {
                        post_log("Exported " + std::to_string(apps.size()) + " apps -> " + export_path);
                    }
                }
            });
            return 0;
        }

        /* Tab 4: Recovery & DFU */
        case IDC_BTN_BROWSE_IMG: {
            std::string p = browse_file_dialog(false, "Firmware Images (*.img4;*.img3;*.dfu;*.bin)\0*.img4;*.img3;*.dfu;*.bin\0All Files (*.*)\0*.*\0");
            if (!p.empty()) SetDlgItemTextA(hwnd, IDC_EDIT_IMG_PATH, p.c_str());
            return 0;
        }
        case IDC_BTN_REC_SEND: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_RECOVERY) { append_log("Select a Recovery-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string cmd = get_ctrl_text(IDC_EDIT_REC_CMD);
            run_async_task("iBoot Command", [ctx, dev_id, cmd]() {
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); return; }
                st = rec->send_command(cmd);
                post_progress(100, "iBoot command sent");
                post_log("iBoot send_command(\"" + cmd + "\") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_REC_GETENV: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_RECOVERY) { append_log("Select a Recovery-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string var = get_ctrl_text(IDC_EDIT_REC_CMD);
            run_async_task("iBoot GetEnv", [ctx, dev_id, var]() {
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); return; }
                std::string val;
                st = rec->getenv(var, val);
                post_progress(100, "GetEnv complete");
                post_log(st == IDEVICE_OK ? ("iBoot getenv(" + var + ") = " + val)
                                          : (std::string("getenv failed: ") + idevice_status_str(st)));
            });
            return 0;
        }
        case IDC_BTN_REC_UPLOAD: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_RECOVERY) { append_log("Select a Recovery-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string path = get_ctrl_text(IDC_EDIT_IMG_PATH);
            run_async_task("Recovery Upload", [ctx, dev_id, path]() {
                std::vector<uint8_t> data;
                if (!read_file_bytes(path, data)) { post_log("Failed to read image file: " + path); return; }
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); return; }
                st = rec->send_buffer(data, [](size_t sent, size_t total) {
                    int pct = (total > 0) ? static_cast<int>((sent * 100) / total) : 100;
                    post_progress(pct, "Recovery upload: " + std::to_string(pct) + "%");
                });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Recovery upload complete" : "Upload failed");
                post_log("Recovery upload (" + std::to_string(data.size()) + " B) -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_DFU_STATUS: {
            const auto* dev = get_selected_device();
            if (!dev || (dev->mode != IDEVICE_MODE_DFU && dev->mode != IDEVICE_MODE_WTF)) { append_log("Select a DFU-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("DFU Status", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto dfu = ctx->open_dfu(dev_id, &st);
                if (!dfu) { post_log(std::string("open_dfu failed: ") + idevice_status_str(st)); return; }
                idevice::DfuStatus ds{};
                st = dfu->get_status(ds);
                post_progress(100, "DFU status queried");
                if (st == IDEVICE_OK) {
                    post_log("DFU status=" + std::to_string(ds.status) + " state=" + std::to_string(ds.state) +
                             " poll_timeout=" + std::to_string(ds.poll_timeout_ms) + "ms");
                } else {
                    post_log(std::string("DFU GETSTATUS failed: ") + idevice_status_str(st));
                }
            });
            return 0;
        }
        case IDC_BTN_DFU_SEND: {
            const auto* dev = get_selected_device();
            if (!dev || (dev->mode != IDEVICE_MODE_DFU && dev->mode != IDEVICE_MODE_WTF)) { append_log("Select a DFU-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string path = get_ctrl_text(IDC_EDIT_IMG_PATH);
            run_async_task("DFU Upload", [ctx, dev_id, path]() {
                std::vector<uint8_t> data;
                if (!read_file_bytes(path, data)) { post_log("Failed to read image file: " + path); return; }
                idevice_status_t st = IDEVICE_OK;
                auto dfu = ctx->open_dfu(dev_id, &st);
                if (!dfu) { post_log(std::string("open_dfu failed: ") + idevice_status_str(st)); return; }
                st = dfu->send_image(data, [](size_t sent, size_t total) {
                    int pct = (total > 0) ? static_cast<int>((sent * 100) / total) : 100;
                    post_progress(pct, "DFU upload: " + std::to_string(pct) + "%");
                });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "DFU upload complete" : "Upload failed");
                post_log("DFU send_image (" + std::to_string(data.size()) + " B) -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_DFU_ABORT: {
            const auto* dev = get_selected_device();
            if (!dev || (dev->mode != IDEVICE_MODE_DFU && dev->mode != IDEVICE_MODE_WTF)) { append_log("Select a DFU-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("DFU Abort", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto dfu = ctx->open_dfu(dev_id, &st);
                if (!dfu) { post_log(std::string("open_dfu failed: ") + idevice_status_str(st)); return; }
                st = dfu->abort();
                post_progress(100, "DFU abort sent");
                post_log(std::string("DFU ABORT -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_CHK_DARK:
            apply_dark_mode(hwnd, IsDlgButtonChecked(hwnd, IDC_CHK_DARK) == BST_CHECKED);
            append_log(g_app.dark_mode ? "Dark Mode enabled (runtime DWM + Win32 palette)." : "Classic Light Mode restored.");
            return 0;
        case IDC_BTN_DRIVER_WIZ: {
            auto diags = idevice::inspect_windows_drivers();
            append_log("=== Windows Driver Coexistence Wizard ===");
            for (const auto& d : diags) {
                append_log("[" + d.status + "] " + d.vid_pid + " backend=" + d.backend +
                           " svc=" + d.service_name + " -> " + d.recommendation);
            }
            return 0;
        }
        case IDC_BTN_WIFI_SCAN: {
            bool mock = g_app.use_mock;
            run_async_task("Wi-Fi mDNS Scan", [mock]() {
                post_progress(35, "Scanning _apple-mobdev2._tcp...");
                auto devs = idevice::discover_wifi_devices(900, mock);
                post_progress(100, "Wi-Fi scan complete");
                post_log("Wi-Fi Sync mDNS found " + std::to_string(devs.size()) + " device(s):");
                for (const auto& d : devs) {
                    post_log("  " + d.host_name + " (" + d.ip_address + ":" + std::to_string(d.port) + ") MAC=" + d.mac_hint);
                }
            });
            return 0;
        }
        case IDC_BTN_IPA_INSTALL: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to install an IPA."); return 0; }
            std::string ipa = browse_file_dialog(false, "iOS App Packages (*.ipa)\0*.ipa\0All Files (*.*)\0*.*\0");
            if (ipa.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("IPA Install", [ctx, dev_id, ipa]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto ip = sess ? idevice::InstallProxyClient::connect(sess, 5000, &st) : nullptr;
                if (!ip) { post_log(std::string("installation_proxy failed: ") + idevice_status_str(st)); return; }
                st = ip->install_ipa(sess, ipa, [](int pct, const std::string& msg) { post_progress(pct, msg); });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "IPA installed" : "IPA install failed");
                post_log("IPA Install (" + ipa + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_BACKUP_NOW:
        case IDC_BTN_BACKUP_RESTORE: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Backup/Restore."); return 0; }
            bool is_backup = (LOWORD(wp) == IDC_BTN_BACKUP_NOW);
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string bkp_root = std::string(tmp) + "CiderBusBackups";
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task(is_backup ? "MobileBackup2 Backup" : "MobileBackup2 Restore", [ctx, dev_id, bkp_root, is_backup]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); return; }
                std::string udid = "00008110-001A2B3C4D5E6F7A";
                if (auto ld = idevice::LockdownClient::connect(sess)) {
                    idevice::LockdownDeviceInfo di{};
                    if (ld->get_device_info(di) == IDEVICE_OK && !di.udid.empty()) udid = di.udid;
                }
                auto mb = idevice::MobileBackup2Client::connect(sess, 5000, &st);
                if (!mb) { post_log(std::string("mobilebackup2 failed: ") + idevice_status_str(st)); return; }
                idevice::BackupSummary sum{};
                auto cb = [](size_t done, size_t total, const std::string& status) {
                    int pct = total ? static_cast<int>((done * 100) / total) : 100;
                    post_progress(pct, status);
                };
                st = is_backup ? mb->backup_to_directory(udid, bkp_root, false, sum, cb)
                               : mb->restore_from_directory(udid, bkp_root, sum, cb);
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Done" : "Failed");
                post_log(std::string(is_backup ? "Backup" : "Restore") + " (" + bkp_root + "\\" + udid + "): " +
                         std::to_string(sum.file_count) + " file(s), " + std::to_string(sum.total_bytes) +
                         " B -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_SCREENSHOT: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Screenshot."); return 0; }
            std::string dst = browse_file_dialog(true, "PNG Image (*.png)\0*.png\0", "idevice_screenshot.png");
            if (dst.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Screenshot Capture", [ctx, dev_id, dst]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto ss = sess ? idevice::ScreenshotClient::connect(sess, 5000, &st) : nullptr;
                if (!ss) { post_log(std::string("screenshotr failed: ") + idevice_status_str(st)); return; }
                st = ss->capture_to_file(dst);
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Screenshot saved" : "Failed");
                post_log("Screenshot -> " + dst + " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_CRASH_ZIP: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Crash Logs."); return 0; }
            std::string dst = browse_file_dialog(true, "ZIP Archive (*.zip)\0*.zip\0", "idevice_crashes.zip");
            if (dst.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Crash Reports ZIP", [ctx, dev_id, dst]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto cr = sess ? idevice::CrashReportClient::connect(sess, 5000, &st) : nullptr;
                if (!cr) { post_log(std::string("crashreportcopymobile failed: ") + idevice_status_str(st)); return; }
                size_t cnt = 0;
                st = cr->export_zip(dst, "", &cnt);
                post_progress(st == IDEVICE_OK ? 100 : 0, "Crash logs exported");
                post_log("Exported " + std::to_string(cnt) + " crash report(s) -> " + dst + " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_DDI_MOUNT: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to mount DeveloperDiskImage."); return 0; }
            std::string dmg = browse_file_dialog(false, "Disk Images (*.dmg)\0*.dmg\0All Files (*.*)\0*.*\0");
            if (dmg.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Mount Dev Disk Image", [ctx, dev_id, dmg]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto im = sess ? idevice::ImageMounterClient::connect(sess, 5000, &st) : nullptr;
                if (!im) { post_log(std::string("mobile_image_mounter failed: ") + idevice_status_str(st)); return; }
                st = im->mount_image(dmg, "");
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Image mounted" : "Mount failed");
                post_log("Mount DeveloperDiskImage (" + dmg + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_PROCS: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to list processes."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("List Processes", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto pi = sess ? idevice::ProcessInspectorClient::connect(sess, 5000, &st) : nullptr;
                if (!pi) { post_log(std::string("ProcessInspector failed: ") + idevice_status_str(st)); return; }
                std::vector<idevice::DeviceProcessInfo> procs;
                st = pi->list_processes(procs);
                post_progress(100, "Processes listed");
                post_log("Running Processes (" + std::to_string(procs.size()) + "):");
                for (const auto& p : procs) {
                    post_log("  PID " + std::to_string(p.pid) + "  " + p.name + (p.bundle_id.empty() ? "" : (" [" + p.bundle_id + "]")));
                }
            });
            return 0;
        }
        case IDC_BTN_PROFILES: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to list profiles."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("List Profiles", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto pm = sess ? idevice::ProfileManagerClient::connect(sess, 5000, &st) : nullptr;
                if (!pm) { post_log(std::string("misagent failed: ") + idevice_status_str(st)); return; }
                std::vector<idevice::DeviceProfileInfo> profs;
                st = pm->list_profiles(profs);
                post_progress(100, "Profiles listed");
                post_log("Installed Profiles (" + std::to_string(profs.size()) + "):");
                for (const auto& p : profs) {
                    post_log("  [" + p.type + "] " + p.name + " (" + p.uuid + ", exp " + p.expiration + ")");
                }
            });
            return 0;
        }
        case IDC_BTN_GPS_SET:
        case IDC_BTN_GPS_CLEAR: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for GPS Simulator."); return 0; }
            bool do_set = (LOWORD(wp) == IDC_BTN_GPS_SET);
            double lat = std::atof(get_ctrl_text(IDC_EDIT_GPS_LAT).c_str());
            double lon = std::atof(get_ctrl_text(IDC_EDIT_GPS_LON).c_str());
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("GPS Simulator", [ctx, dev_id, do_set, lat, lon]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto loc = sess ? idevice::LocationSimulatorClient::connect(sess, 5000, &st) : nullptr;
                if (!loc) { post_log(std::string("simulatelocation failed: ") + idevice_status_str(st)); return; }
                st = do_set ? loc->set_location(lat, lon) : loc->clear_location();
                post_progress(100, do_set ? "GPS simulated" : "GPS cleared");
                post_log(do_set ? ("Simulated GPS (" + std::to_string(lat) + ", " + std::to_string(lon) + ") -> " + idevice_status_str(st))
                                : (std::string("Cleared simulated GPS -> ") + idevice_status_str(st)));
            });
            return 0;
        }
        case IDC_BTN_CLEAR_LOG:
            SetDlgItemTextA(hwnd, IDC_EDIT_LOG, "");
            return 0;
        default:
            break;
        }
        break;
    }

    case WM_ERASEBKGND:
        if (g_app.dark_mode && g_app.dark_bg_brush) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, g_app.dark_bg_brush);
            return 1;
        }
        break;

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
        if (g_app.dark_mode && g_app.dark_bg_brush) {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(234, 236, 239));
            SetBkColor(hdc, RGB(30, 34, 42));
            return reinterpret_cast<LRESULT>(g_app.dark_bg_brush);
        }
        break;

    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        if (g_app.dark_mode && g_app.dark_edit_brush) {
            HDC hdc = reinterpret_cast<HDC>(wp);
            SetTextColor(hdc, RGB(234, 236, 239));
            SetBkColor(hdc, RGB(43, 48, 59));
            return reinterpret_cast<LRESULT>(g_app.dark_edit_brush);
        }
        break;

    case WM_DESTROY:
        g_app.shutting_down.store(true);
        stop_syslog_stream();
        if (g_app.worker_thread.joinable()) g_app.worker_thread.join();
        if (g_app.hotplug) g_app.hotplug->stop();
        stop_all_proxies();
        if (g_app.daemon) g_app.daemon->stop();
        if (g_app.tray_added) Shell_NotifyIconA(NIM_DELETE, &g_app.nid);
        if (g_app.dark_bg_brush) DeleteObject(g_app.dark_bg_brush);
        if (g_app.dark_edit_brush) DeleteObject(g_app.dark_edit_brush);
        if (g_app.ui_font) DeleteObject(g_app.ui_font);
        if (g_app.mono_font) DeleteObject(g_app.mono_font);
        if (g_app.icon_big) DestroyIcon(g_app.icon_big);
        if (g_app.icon_small) DestroyIcon(g_app.icon_small);
        PostQuitMessage(0);
        return 0;
    }

    return DefWindowProcA(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR lpCmdLine, int nCmdShow) {
    init_dpi_awareness();
    if (lpCmdLine) {
        if (std::strstr(lpCmdLine, "--mock") != nullptr) g_app.use_mock = true;
        if (const char* t = std::strstr(lpCmdLine, "--tab ")) {
            int idx = std::atoi(t + 6);
            if (idx >= 0 && idx < kNumTabs) g_app.initial_tab = idx;
        }
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_TAB_CLASSES | ICC_PROGRESS_CLASS};
    InitCommonControlsEx(&icc);

    g_app.icon_big = static_cast<HICON>(LoadImageA(
        hInst, MAKEINTRESOURCEA(IDI_CIDERBUS), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
    g_app.icon_small = static_cast<HICON>(LoadImageA(
        hInst, MAKEINTRESOURCEA(IDI_CIDERBUS), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));

    WNDCLASSEXA wc{};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = wnd_proc;
    wc.hInstance     = hInst;
    wc.hIcon         = g_app.icon_big   ? g_app.icon_big   : LoadIconA(nullptr, IDI_APPLICATION);
    wc.hIconSm       = g_app.icon_small ? g_app.icon_small : LoadIconA(nullptr, IDI_APPLICATION);
    wc.hCursor       = LoadCursorA(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = "CiderBusMainWnd";
    RegisterClassExA(&wc);

    HWND hwnd = CreateWindowExA(
        0, "CiderBusMainWnd",
        "CiderBus v1.3.0 - Apple Mobile Device Driver & USBMux Control Center",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 842, 686,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) return 1;

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageA(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return static_cast<int>(msg.wParam);
}
