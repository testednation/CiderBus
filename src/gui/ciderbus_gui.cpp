/**
 * @file ciderbus_gui.cpp
 * @brief Native Win32 GUI & System Tray Control Center for CiderBus.
 *
 * Compatible with Windows XP SP3 (NT 5.1 x86 / NT 5.2 x64) through Windows 11.
 * Exposes every CiderBus CLI option visually: device enumeration, real-time
 * hotplug, Lockdown device info, Enter/Exit Recovery, USBMux daemon + PCAP
 * packet capture, USB Port Forwarder (iproxy), Windows SCM service control,
 * iBoot commands/getenv/upload, and DFU status/send/abort.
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
#include "../daemon/mux_daemon.hpp"
#include "../daemon/port_proxy.hpp"
#include "../protocol/dfu.hpp"
#include "../protocol/lockdown.hpp"
#include "../protocol/pcap_writer.hpp"
#include "../protocol/recovery.hpp"
#include "../transport/mock_transport.hpp"

namespace {

constexpr int  IDI_CIDERBUS    = 101;
constexpr UINT WM_APP_TRAY     = WM_APP + 1;
constexpr UINT WM_APP_HOTPLUG  = WM_APP + 2;
constexpr UINT WM_APP_LOG      = WM_APP + 3;
constexpr UINT WM_APP_PROGRESS = WM_APP + 4;
constexpr UINT WM_APP_BUSY     = WM_APP + 5;

enum ControlId : int {
    IDC_CHK_MOCK          = 101,
    IDC_CHK_HOTPLUG       = 102,
    IDC_BTN_REFRESH       = 103,
    IDC_BTN_MIN_TRAY      = 104,
    IDC_LIST_DEVICES      = 105,

    IDC_BTN_INFO          = 201,
    IDC_BTN_COPY_ID       = 202,
    IDC_BTN_ENTER_REC     = 203,
    IDC_BTN_EXIT_REC      = 204,

    IDC_EDIT_DAEMON_PORT  = 301,
    IDC_BTN_DAEMON_TOGGLE = 302,
    IDC_CHK_PCAP          = 303,
    IDC_EDIT_PCAP_PATH    = 304,
    IDC_BTN_BROWSE_PCAP   = 305,
    IDC_EDIT_PROXY_LPORT  = 306,
    IDC_EDIT_PROXY_DPORT  = 307,
    IDC_BTN_PROXY_TOGGLE  = 308,
    IDC_BTN_SVC_INSTALL   = 309,
    IDC_BTN_SVC_UNINSTALL = 310,

    IDC_EDIT_REC_CMD      = 401,
    IDC_BTN_REC_SEND      = 402,
    IDC_BTN_REC_GETENV    = 403,
    IDC_EDIT_IMG_PATH     = 404,
    IDC_BTN_BROWSE_IMG    = 405,
    IDC_BTN_REC_UPLOAD    = 406,
    IDC_BTN_DFU_SEND      = 407,
    IDC_BTN_DFU_STATUS    = 408,
    IDC_BTN_DFU_ABORT     = 409,

    IDC_EDIT_LOG          = 501,
    IDC_BTN_CLEAR_LOG     = 502,
    IDC_PROGRESS          = 503,
    IDC_LBL_STATUS        = 504,

    IDM_TRAY_SHOW         = 601,
    IDM_TRAY_REFRESH      = 602,
    IDM_TRAY_DAEMON       = 603,
    IDM_TRAY_EXIT         = 604
};

struct AppState {
    HWND hwnd = nullptr;
    HFONT ui_font = nullptr;
    HFONT mono_font = nullptr;
    HICON icon_big = nullptr;
    HICON icon_small = nullptr;
    NOTIFYICONDATAA nid{};
    bool tray_added = false;

    bool use_mock = false;
    std::shared_ptr<idevice::DriverContext> ctx;
    std::unique_ptr<idevice::HotplugMonitor> hotplug;
    std::unique_ptr<idevice::MuxDaemon> daemon;
    std::shared_ptr<idevice::MuxSession> proxy_session;
    std::unique_ptr<idevice::PortProxy> proxy;

    std::vector<idevice::DeviceDescriptor> devices;

    std::mutex ui_mu;
    std::vector<std::string> pending_logs;
    std::string pending_status;
    std::atomic<bool> worker_busy{false};
    std::atomic<bool> shutting_down{false};
    std::thread worker_thread;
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
    if (g_app.hwnd) {
        PostMessageA(g_app.hwnd, WM_APP_LOG, 0, 0);
    }
}

void post_progress(int pct, const std::string& status_text) {
    if (g_app.shutting_down.load()) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    {
        std::lock_guard<std::mutex> lk(g_app.ui_mu);
        g_app.pending_status = status_text;
    }
    if (g_app.hwnd) {
        PostMessageA(g_app.hwnd, WM_APP_PROGRESS, static_cast<WPARAM>(pct), 0);
    }
}

void set_busy_ui(bool busy) {
    static const int kOpButtons[] = {
        IDC_BTN_INFO, IDC_BTN_ENTER_REC, IDC_BTN_EXIT_REC,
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
    if (g_app.worker_thread.joinable()) {
        g_app.worker_thread.join();
    }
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

std::shared_ptr<idevice::DriverContext> create_context(bool mock_mode) {
    if (!mock_mode) {
        return idevice::DriverContext::create_default();
    }
    auto mock = std::make_shared<idevice::MockUsbTransport>();

    idevice::MockDeviceConfig normal;
    normal.device_id  = 1;
    normal.product_id = IDEVICE_PID_IOS_COMPOSITE;
    normal.serial     = "00008110001A2B3C4D5E6F7A";
    normal.tcp_services[idevice::LOCKDOWN_PORT] = idevice::MockUsbTransport::make_lockdownd_handler(
        "CiderBus Test iPhone",
        "iPhone15,2",
        "18.2",
        "00008110-001A2B3C4D5E6F7A");
    normal.tcp_services[22] = [](std::span<const uint8_t> req) {
        std::string r = "SSH-2.0-CiderBusMock\r\n" +
                        std::string(reinterpret_cast<const char*>(req.data()), req.size());
        return std::vector<uint8_t>(r.begin(), r.end());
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

const idevice::DeviceDescriptor* get_selected_device() {
    HWND hList = GetDlgItem(g_app.hwnd, IDC_LIST_DEVICES);
    int sel = static_cast<int>(SendMessageA(hList, LB_GETCURSEL, 0, 0));
    if (sel < 0 || static_cast<size_t>(sel) >= g_app.devices.size()) {
        return nullptr;
    }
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
    if (g_app.proxy) { g_app.proxy->stop(); g_app.proxy.reset(); }
    if (g_app.proxy_session) { g_app.proxy_session->shutdown(); g_app.proxy_session.reset(); }
    if (g_app.daemon) { g_app.daemon->stop(); g_app.daemon.reset(); }
    SetDlgItemTextA(g_app.hwnd, IDC_BTN_DAEMON_TOGGLE, "Start Daemon");
    SetDlgItemTextA(g_app.hwnd, IDC_BTN_PROXY_TOGGLE, "Start Proxy");

    g_app.use_mock = mock_mode;
    g_app.ctx = create_context(mock_mode);
    refresh_device_list();

    bool hp = (IsDlgButtonChecked(g_app.hwnd, IDC_CHK_HOTPLUG) == BST_CHECKED);
    restart_hotplug(hp);
}

void run_cli_sibling(const std::string& args) {
    char exe_dir[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe_dir, MAX_PATH);
    char* slash = std::strrchr(exe_dir, '\\');
    std::string cli_path = slash
        ? std::string(exe_dir, static_cast<size_t>(slash - exe_dir + 1)) + "idevice-usbmuxd.exe"
        : "idevice-usbmuxd.exe";

    run_async_task("Service (" + args + ")", [cli_path, args]() {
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
            post_log("Service command (" + args + ") exited with code " + std::to_string(code));
        } else {
            post_log("Failed to launch " + cli_path + " (ensure idevice-usbmuxd.exe is beside CiderBusGUI.exe)");
        }
        post_progress(100, "Ready");
    });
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

void toggle_daemon() {
    if (g_app.daemon && g_app.daemon->is_running()) {
        g_app.daemon->stop();
        g_app.daemon.reset();
        SetDlgItemTextA(g_app.hwnd, IDC_BTN_DAEMON_TOGGLE, "Start Daemon");
        append_log("USBMux daemon stopped.");
        return;
    }

    uint16_t port = 27015;
    try {
        port = static_cast<uint16_t>(std::stoul(get_ctrl_text(IDC_EDIT_DAEMON_PORT)));
    } catch (...) {}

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
               " (Hotplug Listen enabled)");
    g_app.daemon = std::move(d);
    SetDlgItemTextA(g_app.hwnd, IDC_BTN_DAEMON_TOGGLE, "Stop Daemon");
}

void toggle_proxy() {
    if (g_app.proxy && g_app.proxy->is_running()) {
        g_app.proxy->stop();
        g_app.proxy.reset();
        if (g_app.proxy_session) { g_app.proxy_session->shutdown(); g_app.proxy_session.reset(); }
        SetDlgItemTextA(g_app.hwnd, IDC_BTN_PROXY_TOGGLE, "Start Proxy");
        append_log("USB Port Proxy stopped.");
        return;
    }

    const auto* dev = get_selected_device();
    if (!dev || dev->mode != IDEVICE_MODE_NORMAL) {
        append_log("Select a Normal-mode device first to start USB Port Proxy.");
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
    append_log("Port Proxy active: 127.0.0.1:" + std::to_string(p->local_port()) +
               " -> device[" + std::to_string(dev->device_id) + "]:" + std::to_string(dport));
    g_app.proxy_session = std::move(sess);
    g_app.proxy = std::move(p);
    SetDlgItemTextA(g_app.hwnd, IDC_BTN_PROXY_TOGGLE, "Stop Proxy");
}

void show_lockdown_info() {
    const auto* dev = get_selected_device();
    if (!dev) { append_log("Select a device first."); return; }
    if (dev->mode != IDEVICE_MODE_NORMAL) {
        append_log("Lockdown Info requires Normal mode. Current mode: " +
                   std::string(idevice_mode_str(dev->mode)));
        return;
    }
    auto ctx = g_app.ctx;
    uint32_t dev_id = dev->device_id;
    bool pcap_on = (IsDlgButtonChecked(g_app.hwnd, IDC_CHK_PCAP) == BST_CHECKED);
    std::string pcap_path = get_ctrl_text(IDC_EDIT_PCAP_PATH);

    run_async_task("Lockdown Info", [ctx, dev_id, pcap_on, pcap_path]() {
        post_progress(25, "Opening USBMux session...");
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->open_mux(dev_id, &st);
        if (!sess) {
            post_log(std::string("open_mux failed: ") + idevice_status_str(st));
            post_progress(0, "Ready");
            return;
        }
        attach_optional_pcap(sess, pcap_on, pcap_path, true);
        post_progress(60, "Querying lockdownd...");
        auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
        if (!ld) {
            post_log(std::string("lockdownd connect failed: ") + idevice_status_str(st));
            post_progress(0, "Ready");
            return;
        }

        idevice::LockdownDeviceInfo info{};
        st = ld->get_device_info(info);
        if (st != IDEVICE_OK) {
            post_log(std::string("Lockdown GetValue failed: ") + idevice_status_str(st));
            post_progress(0, "Ready");
            return;
        }
        post_progress(100, "Lockdown info retrieved");
        post_log("=== Lockdown Info [" + std::to_string(dev_id) + "] ===");
        post_log("  Name: " + info.device_name + "  |  Model: " + info.product_type +
                 " (" + info.hardware_model + ")");
        post_log("  iOS: " + info.product_version + " (" + info.build_version +
                 ")  |  Arch: " + info.cpu_architecture +
                 "  |  USBMux v" + std::to_string(sess->protocol_version()));
        post_log("  Serial: " + info.serial_number + "  |  UDID: " + info.udid);
    });
}

void copy_selected_identifier() {
    const auto* dev = get_selected_device();
    if (!dev) { append_log("Select a device first."); return; }
    std::string val = !dev->meta.udid.empty() ? dev->meta.udid : dev->serial;
    if (OpenClipboard(g_app.hwnd)) {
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
}

void browse_file_dialog(int target_edit_id, bool save_mode, const char* filter) {
    char path[MAX_PATH] = {};
    OPENFILENAMEA ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = g_app.hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = path;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = save_mode ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST;
    BOOL ok = save_mode ? GetSaveFileNameA(&ofn) : GetOpenFileNameA(&ofn);
    if (ok) {
        SetDlgItemTextA(g_app.hwnd, target_edit_id, path);
    }
}

HWND add_ctrl(const char* cls, const char* text, DWORD style,
              int x, int y, int w, int h, int id, HFONT font = nullptr)
{
    HWND child = CreateWindowExA(
        0, cls, text, WS_CHILD | WS_VISIBLE | style,
        x, y, w, h, g_app.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleA(nullptr), nullptr);
    SendMessageA(child, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : g_app.ui_font), TRUE);
    return child;
}

void create_ui(HWND hwnd) {
    g_app.hwnd = hwnd;

    g_app.ui_font = CreateFontA(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "Tahoma");

    g_app.mono_font = CreateFontA(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, "Courier New");

    /* Top Toolbar */
    add_ctrl("BUTTON", "Use Mock Simulator (Demo Mode)", BS_AUTOCHECKBOX, 14, 10, 220, 22, IDC_CHK_MOCK);
    add_ctrl("BUTTON", "Auto-Hotplug Watch",             BS_AUTOCHECKBOX, 244, 10, 155, 22, IDC_CHK_HOTPLUG);
    add_ctrl("BUTTON", "Refresh Devices",                BS_PUSHBUTTON,   542, 7,  126, 26, IDC_BTN_REFRESH);
    add_ctrl("BUTTON", "Minimize to Tray",               BS_PUSHBUTTON,   676, 7,  124, 26, IDC_BTN_MIN_TRAY);

    /* Group 1: Connected Devices */
    add_ctrl("BUTTON", "Connected Apple Mobile Devices (Normal / Recovery / DFU)", BS_GROUPBOX, 12, 38, 788, 144, 0);
    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             24, 58, 764, 82, IDC_LIST_DEVICES, g_app.mono_font);

    add_ctrl("BUTTON", "Device Info (Lockdown)", BS_PUSHBUTTON, 24,  147, 160, 26, IDC_BTN_INFO);
    add_ctrl("BUTTON", "Copy UDID / ECID",       BS_PUSHBUTTON, 192, 147, 134, 26, IDC_BTN_COPY_ID);
    add_ctrl("BUTTON", "Enter Recovery",         BS_PUSHBUTTON, 334, 147, 124, 26, IDC_BTN_ENTER_REC);
    add_ctrl("BUTTON", "Exit Recovery",          BS_PUSHBUTTON, 466, 147, 124, 26, IDC_BTN_EXIT_REC);

    /* Group 2: USBMux Daemon, PCAP & Port Proxy */
    add_ctrl("BUTTON", "USBMux Daemon, Wireshark PCAP && USB Port Forward (iproxy)", BS_GROUPBOX, 12, 190, 788, 126, 0);

    add_ctrl("STATIC", "Daemon Port:", 0, 24, 214, 86, 18, 0);
    add_ctrl("EDIT", "27015", WS_BORDER | ES_NUMBER, 112, 211, 58, 22, IDC_EDIT_DAEMON_PORT);
    add_ctrl("BUTTON", "Start Daemon", BS_PUSHBUTTON, 178, 209, 106, 26, IDC_BTN_DAEMON_TOGGLE);

    add_ctrl("BUTTON", "PCAP:", BS_AUTOCHECKBOX, 296, 211, 58, 22, IDC_CHK_PCAP);
    add_ctrl("EDIT", "ciderbus_capture.pcap", WS_BORDER | ES_AUTOHSCROLL, 356, 211, 338, 22, IDC_EDIT_PCAP_PATH);
    add_ctrl("BUTTON", "Browse...", BS_PUSHBUTTON, 702, 209, 86, 26, IDC_BTN_BROWSE_PCAP);

    add_ctrl("STATIC", "Proxy Local:", 0, 24, 249, 86, 18, 0);
    add_ctrl("EDIT", "2222", WS_BORDER | ES_NUMBER, 112, 246, 58, 22, IDC_EDIT_PROXY_LPORT);
    add_ctrl("STATIC", "Device Port:", 0, 180, 249, 76, 18, 0);
    add_ctrl("EDIT", "22", WS_BORDER | ES_NUMBER, 258, 246, 58, 22, IDC_EDIT_PROXY_DPORT);
    add_ctrl("BUTTON", "Start Proxy", BS_PUSHBUTTON, 326, 244, 106, 26, IDC_BTN_PROXY_TOGGLE);

    add_ctrl("STATIC", "Win Service:", 0, 448, 249, 76, 18, 0);
    add_ctrl("BUTTON", "Install Service",   BS_PUSHBUTTON, 526, 244, 126, 26, IDC_BTN_SVC_INSTALL);
    add_ctrl("BUTTON", "Uninstall Service", BS_PUSHBUTTON, 660, 244, 128, 26, IDC_BTN_SVC_UNINSTALL);

    add_ctrl("STATIC", "Tip: Daemon serves binary + XML plist usbmuxd clients (ListDevices, Listen, Connect) on loopback TCP.",
             0, 24, 284, 760, 18, 0);

    /* Group 3: Recovery & DFU Tools */
    add_ctrl("BUTTON", "Recovery (iBoot) && DFU (SecureROM) Tools", BS_GROUPBOX, 12, 324, 788, 98, 0);

    add_ctrl("STATIC", "iBoot Cmd/Var:", 0, 24, 348, 88, 18, 0);
    add_ctrl("EDIT", "build-version", WS_BORDER | ES_AUTOHSCROLL, 116, 345, 306, 22, IDC_EDIT_REC_CMD);
    add_ctrl("BUTTON", "Send iBoot Cmd", BS_PUSHBUTTON, 430, 343, 116, 26, IDC_BTN_REC_SEND);
    add_ctrl("BUTTON", "GetEnv",         BS_PUSHBUTTON, 554, 343, 74,  26, IDC_BTN_REC_GETENV);
    add_ctrl("BUTTON", "DFU Status",     BS_PUSHBUTTON, 636, 343, 78,  26, IDC_BTN_DFU_STATUS);
    add_ctrl("BUTTON", "DFU Abort",      BS_PUSHBUTTON, 720, 343, 68,  26, IDC_BTN_DFU_ABORT);

    add_ctrl("STATIC", "Image File:", 0, 24, 383, 88, 18, 0);
    add_ctrl("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 116, 380, 306, 22, IDC_EDIT_IMG_PATH);
    add_ctrl("BUTTON", "Browse...",       BS_PUSHBUTTON, 430, 378, 82,  26, IDC_BTN_BROWSE_IMG);
    add_ctrl("BUTTON", "Recovery Upload", BS_PUSHBUTTON, 520, 378, 130, 26, IDC_BTN_REC_UPLOAD);
    add_ctrl("BUTTON", "DFU Send Image",  BS_PUSHBUTTON, 658, 378, 130, 26, IDC_BTN_DFU_SEND);

    /* Group 4: Live Activity Log & Transfer Progress */
    add_ctrl("BUTTON", "Live Activity Log && Transfer Progress", BS_GROUPBOX, 12, 430, 788, 178, 0);
    add_ctrl("EDIT", "", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
             24, 450, 764, 112, IDC_EDIT_LOG, g_app.mono_font);
    add_ctrl("STATIC", "Ready", SS_ENDELLIPSIS, 24, 574, 210, 18, IDC_LBL_STATUS);
    HWND hProg = add_ctrl(PROGRESS_CLASSA, "", PBS_SMOOTH, 240, 572, 454, 20, IDC_PROGRESS);
    if (hProg) {
        SendMessageA(hProg, PBM_SETRANGE32, 0, 100);
        SendMessageA(hProg, PBM_SETPOS, 0, 0);
    }
    add_ctrl("BUTTON", "Clear Log", BS_PUSHBUTTON, 702, 569, 86, 26, IDC_BTN_CLEAR_LOG);

    /* System Tray Icon */
    g_app.nid.cbSize           = sizeof(g_app.nid);
    g_app.nid.hWnd             = hwnd;
    g_app.nid.uID              = 1;
    g_app.nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_app.nid.uCallbackMessage = WM_APP_TRAY;
    g_app.nid.hIcon            = g_app.icon_small ? g_app.icon_small
                                                  : LoadIconA(nullptr, IDI_APPLICATION);
    std::strncpy(g_app.nid.szTip, "CiderBus v1.1.1 - Apple Mobile Device Driver", sizeof(g_app.nid.szTip) - 1);
    g_app.tray_added = (Shell_NotifyIconA(NIM_ADD, &g_app.nid) != FALSE);

    CheckDlgButton(hwnd, IDC_CHK_HOTPLUG, BST_CHECKED);
    if (g_app.use_mock) {
        CheckDlgButton(hwnd, IDC_CHK_MOCK, BST_CHECKED);
    }

    append_log("CiderBus v1.1.1 Control Center started (Windows XP SP3 - Windows 11 compatible).");
    switch_transport(g_app.use_mock);
}

void show_tray_menu(HWND hwnd) {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuA(menu, MF_STRING, IDM_TRAY_SHOW,    "Open CiderBus Control Center");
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

    case WM_APP_HOTPLUG:
        refresh_device_list(false);
        return 0;

    case WM_APP_LOG: {
        std::vector<std::string> batch;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            batch.swap(g_app.pending_logs);
        }
        for (const auto& line : batch) {
            append_log(line);
        }
        return 0;
    }

    case WM_APP_PROGRESS: {
        HWND hProg = GetDlgItem(hwnd, IDC_PROGRESS);
        if (hProg) {
            SendMessageA(hProg, PBM_SETPOS, wp, 0);
        }
        std::string status;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            status = g_app.pending_status;
        }
        if (!status.empty()) {
            SetDlgItemTextA(hwnd, IDC_LBL_STATUS, status.c_str());
        }
        return 0;
    }

    case WM_APP_BUSY:
        set_busy_ui(wp != 0);
        return 0;

    case WM_APP_TRAY:
        if (lp == WM_LBUTTONDBLCLK) {
            ShowWindow(hwnd, SW_SHOW);
            ShowWindow(hwnd, SW_RESTORE);
            SetForegroundWindow(hwnd);
        } else if (lp == WM_RBUTTONUP) {
            show_tray_menu(hwnd);
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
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
        case IDM_TRAY_EXIT:
            DestroyWindow(hwnd);
            return 0;
        case IDC_BTN_INFO:
            show_lockdown_info();
            return 0;
        case IDC_BTN_COPY_ID:
            copy_selected_identifier();
            return 0;
        case IDC_BTN_ENTER_REC: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) {
                append_log("Select a Normal-mode device for Enter Recovery.");
                return 0;
            }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Enter Recovery", [ctx, dev_id]() {
                post_progress(35, "Connecting lockdownd...");
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                if (!sess) { post_log(std::string("open_mux failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                auto ld = idevice::LockdownClient::connect(sess, 5000, &st);
                if (!ld) { post_log(std::string("lockdownd connect failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                st = ld->enter_recovery();
                post_progress(100, "EnterRecovery sent");
                post_log(std::string("EnterRecovery -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_EXIT_REC: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_RECOVERY) {
                append_log("Select a Recovery-mode device for Exit Recovery.");
                return 0;
            }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Exit Recovery", [ctx, dev_id]() {
                post_progress(40, "Sending auto-boot & reboot...");
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                st = rec->exit_recovery();
                post_progress(100, "Exit Recovery complete");
                post_log(std::string("Exit Recovery (setenv auto-boot true; saveenv; reboot) -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_DAEMON_TOGGLE:
        case IDM_TRAY_DAEMON:
            toggle_daemon();
            return 0;
        case IDC_BTN_PROXY_TOGGLE:
            toggle_proxy();
            return 0;
        case IDC_BTN_BROWSE_PCAP:
            browse_file_dialog(IDC_EDIT_PCAP_PATH, true, "Wireshark PCAP (*.pcap)\0*.pcap\0All Files (*.*)\0*.*\0");
            return 0;
        case IDC_BTN_BROWSE_IMG:
            browse_file_dialog(IDC_EDIT_IMG_PATH, false, "Firmware Images (*.img4;*.img3;*.dfu;*.bin)\0*.img4;*.img3;*.dfu;*.bin\0All Files (*.*)\0*.*\0");
            return 0;
        case IDC_BTN_SVC_INSTALL:
            run_cli_sibling("install-service");
            return 0;
        case IDC_BTN_SVC_UNINSTALL:
            run_cli_sibling("uninstall-service");
            return 0;
        case IDC_BTN_REC_SEND: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_RECOVERY) { append_log("Select a Recovery-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string cmd = get_ctrl_text(IDC_EDIT_REC_CMD);
            run_async_task("iBoot Command", [ctx, dev_id, cmd]() {
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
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
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                std::string val;
                st = rec->getenv(var, val);
                post_progress(100, "iBoot GetEnv complete");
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
                if (!read_file_bytes(path, data)) {
                    post_log("Failed to read image file: " + path);
                    post_progress(0, "Ready");
                    return;
                }
                idevice_status_t st = IDEVICE_OK;
                auto rec = ctx->open_recovery(dev_id, &st);
                if (!rec) { post_log(std::string("open_recovery failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                st = rec->send_buffer(data, [](size_t sent, size_t total) {
                    int pct = (total > 0) ? static_cast<int>((sent * 100) / total) : 100;
                    post_progress(pct, "Recovery upload: " + std::to_string(pct) + "% (" +
                                       std::to_string(sent) + "/" + std::to_string(total) + " B)");
                });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Recovery upload complete" : "Recovery upload failed");
                post_log("Recovery upload (" + std::to_string(data.size()) + " bytes) -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_DFU_STATUS: {
            const auto* dev = get_selected_device();
            if (!dev || (dev->mode != IDEVICE_MODE_DFU && dev->mode != IDEVICE_MODE_WTF)) {
                append_log("Select a DFU-mode device.");
                return 0;
            }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("DFU Status", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto dfu = ctx->open_dfu(dev_id, &st);
                if (!dfu) { post_log(std::string("open_dfu failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                idevice::DfuStatus ds{};
                st = dfu->get_status(ds);
                post_progress(100, "DFU status queried");
                if (st == IDEVICE_OK) {
                    post_log("DFU status=" + std::to_string(ds.status) +
                             " state=" + std::to_string(ds.state) +
                             " poll_timeout=" + std::to_string(ds.poll_timeout_ms) + "ms");
                } else {
                    post_log(std::string("DFU GETSTATUS failed: ") + idevice_status_str(st));
                }
            });
            return 0;
        }
        case IDC_BTN_DFU_SEND: {
            const auto* dev = get_selected_device();
            if (!dev || (dev->mode != IDEVICE_MODE_DFU && dev->mode != IDEVICE_MODE_WTF)) {
                append_log("Select a DFU-mode device.");
                return 0;
            }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            std::string path = get_ctrl_text(IDC_EDIT_IMG_PATH);
            run_async_task("DFU Upload", [ctx, dev_id, path]() {
                std::vector<uint8_t> data;
                if (!read_file_bytes(path, data)) {
                    post_log("Failed to read image file: " + path);
                    post_progress(0, "Ready");
                    return;
                }
                idevice_status_t st = IDEVICE_OK;
                auto dfu = ctx->open_dfu(dev_id, &st);
                if (!dfu) { post_log(std::string("open_dfu failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                st = dfu->send_image(data, [](size_t sent, size_t total) {
                    int pct = (total > 0) ? static_cast<int>((sent * 100) / total) : 100;
                    post_progress(pct, "DFU upload: " + std::to_string(pct) + "% (" +
                                       std::to_string(sent) + "/" + std::to_string(total) + " B)");
                });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "DFU upload complete" : "DFU upload failed");
                post_log("DFU send_image (" + std::to_string(data.size()) + " bytes) -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_DFU_ABORT: {
            const auto* dev = get_selected_device();
            if (!dev || (dev->mode != IDEVICE_MODE_DFU && dev->mode != IDEVICE_MODE_WTF)) {
                append_log("Select a DFU-mode device.");
                return 0;
            }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("DFU Abort", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto dfu = ctx->open_dfu(dev_id, &st);
                if (!dfu) { post_log(std::string("open_dfu failed: ") + idevice_status_str(st)); post_progress(0, "Ready"); return; }
                st = dfu->abort();
                post_progress(100, "DFU abort sent");
                post_log(std::string("DFU ABORT -> ") + idevice_status_str(st));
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

    case WM_DESTROY:
        g_app.shutting_down.store(true);
        if (g_app.worker_thread.joinable()) g_app.worker_thread.join();
        if (g_app.hotplug) g_app.hotplug->stop();
        if (g_app.proxy) g_app.proxy->stop();
        if (g_app.proxy_session) g_app.proxy_session->shutdown();
        if (g_app.daemon) g_app.daemon->stop();
        if (g_app.tray_added) {
            Shell_NotifyIconA(NIM_DELETE, &g_app.nid);
        }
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
    if (lpCmdLine && std::strstr(lpCmdLine, "--mock") != nullptr) {
        g_app.use_mock = true;
    }

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS};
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
        "CiderBus v1.1.1 - Apple Mobile Device Driver & USBMux Control Center",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 822, 656,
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
