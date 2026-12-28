/**
 * @file ciderbus_gui.cpp
 * @brief Native Win32 Tabbed GUI & System Tray Control Center for CiderBus v1.4.0.
 *
 * Compatible with Windows XP SP3 (NT 5.1 x86 / NT 5.2 x64) through Windows 11.
 * Features:
 *   - Auto-Detect on USB plug-in (WM_DEVICECHANGE + HotplugMonitor) -> Native Tray
 *     Balloon/Toast Notification + Auto-Open Windows Explorer into CiderBus Shell
 *   - Iconic iTunes-style Owner-Drawn GDI Storage Capacity Bar
 *   - Tab 0: Devices, Lockdown Info, Pair/Unpair, Driver Wizard, Wi-Fi Scan & Explorer Shell
 *   - Tab 1: USBMux Daemon, Wireshark PCAP, Windows SCM Service & Multi-Port Proxy Manager
 *   - Tab 2: Interactive AFC File Browser (ls, navigate, pull, push, mkdir, delete, storage info)
 *   - Tab 3: Live iOS Syslog Streamer, Diagnostics/Battery/Power, Apps Export & IPA Sideloading
 *   - Tab 4: MobileBackup2, Live Screenshot, Crash Logs ZIP, Dev Disk Image, Processes, Profiles & GPS
 *   - Tab 5: iTunes Sync & Restore (Music/Videos, Ringtones, Books, Camera Roll, Contacts/Calendars/Notes,
 *            Device Rename, Wi-Fi Sync, Encrypted Backups, Check Update & IPSW Update/Restore)
 *   - Tab 6: Recovery (iBoot) & DFU (SecureROM) Tools with live Win32 progress bar
 */

#ifndef _WIN32
#error "ciderbus_gui.cpp is a Windows Win32 GUI target."
#endif

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dbt.h>
#include <shellapi.h>

#include <algorithm>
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
#include "../shell/ciderbus_shell_guid.h"
#include "../transport/mock_transport.hpp"
#include "../transport/win_ioctl_transport.hpp"

#ifndef NIN_BALLOONUSERCLICK
#define NIN_BALLOONUSERCLICK (WM_USER + 5)
#endif

namespace {

constexpr int  IDI_CIDERBUS        = 101;
constexpr int  kNumTabs            = 9;
constexpr UINT WM_APP_TRAY         = WM_APP + 1;
constexpr UINT WM_APP_HOTPLUG      = WM_APP + 2;
constexpr UINT WM_APP_LOG          = WM_APP + 3;
constexpr UINT WM_APP_PROGRESS     = WM_APP + 4;
constexpr UINT WM_APP_BUSY         = WM_APP + 5;
constexpr UINT WM_APP_AFC_LIST     = WM_APP + 6;
constexpr UINT WM_APP_NOTIFY_READY = WM_APP + 7;
constexpr UINT WM_APP_STORAGE_UPD  = WM_APP + 8;

enum ControlId : int {
    /* Shared top toolbar & device list */
    IDC_CHK_MOCK           = 101,
    IDC_CHK_HOTPLUG        = 102,
    IDC_BTN_REFRESH        = 103,
    IDC_BTN_MIN_TRAY       = 104,
    IDC_LIST_DEVICES       = 105,
    IDC_TAB_MAIN           = 106,
    IDC_CHK_DARK           = 107,
    IDC_CHK_AUTO_NOTIFY    = 108,
    IDC_CHK_AUTO_EXPLORER  = 109,
    IDC_BTN_SIM_PLUGIN     = 110,
    IDC_STORAGE_BAR        = 111,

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

    /* Tab 4: Backup, Media & Dev Tools */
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

    /* Tab 5: iTunes Sync & Restore */
    IDC_T6_GRP_MEDIA       = 900,
    IDC_BTN_SYNC_MEDIA     = 901,
    IDC_BTN_SYNC_RINGTONE  = 902,
    IDC_BTN_SYNC_BOOK      = 903,
    IDC_BTN_IMPORT_PHOTOS  = 904,
    IDC_BTN_LIST_MEDIA     = 905,
    IDC_BTN_EXP_CONTACTS   = 906,
    IDC_BTN_EXP_CALENDARS  = 907,
    IDC_BTN_EXP_NOTES      = 908,
    IDC_BTN_NEW_PLAYLIST   = 909,
    IDC_BTN_STORAGE_INFO   = 910,
    IDC_T6_GRP_ADMIN       = 911,
    IDC_T6_LBL_NAME        = 912,
    IDC_EDIT_DEV_NAME      = 913,
    IDC_BTN_RENAME_DEV     = 914,
    IDC_BTN_WIFI_TOGGLE    = 915,
    IDC_BTN_BKP_ENCRYPT    = 916,
    IDC_BTN_ACTIVATE_DEV   = 917,
    IDC_T6_LBL_IPSW        = 918,
    IDC_EDIT_IPSW_PATH     = 919,
    IDC_BTN_BROWSE_IPSW    = 920,
    IDC_BTN_INSPECT_IPSW   = 921,
    IDC_BTN_CHECK_UPDATE   = 922,
    IDC_BTN_RESTORE_IPSW   = 923,
    IDC_T6_LBL_TIP         = 924,

    /* Tab 6: Pro Tools (v1.5.0 All 14 Features) */
    IDC_T7_GRP_DIAG        = 950,
    IDC_BTN_BAT_GRAPH      = 951,
    IDC_BTN_CHARGER_AUDIT  = 952,
    IDC_BTN_HW_REPORT      = 953,
    IDC_BTN_MOUNT_DRIVE    = 954,
    IDC_BTN_LIVE_MIRROR    = 955,
    IDC_CHK_HEIC_CONV      = 956,
    IDC_BTN_CONV_HEIC      = 957,
    IDC_BTN_RING_MAKER     = 958,
    IDC_BTN_REV_TETHER     = 959,
    IDC_BTN_SELF_UPDATE    = 960,
    IDC_T7_LBL_TIP1        = 961,
    IDC_T7_GRP_VAULT       = 962,
    IDC_BTN_VAULT_SMS      = 963,
    IDC_BTN_AUTO_BKP       = 964,
    IDC_BTN_MIGRATE_DEV    = 965,
    IDC_BTN_FLEET_AUDIT    = 966,
    IDC_BTN_SAVE_SHSH2     = 967,
    IDC_BTN_IPSW_CATALOG   = 968,
    IDC_BTN_IPSW_VERIFY    = 969,
    IDC_BTN_VAULT_ENCRYPT  = 970,
    IDC_BTN_FLEET_SHOTS    = 971,
    IDC_BTN_FLEET_CRASHES  = 972,
    IDC_T7_LBL_TIP2        = 973,

    /* Tab 7: 3u Toolbox (v1.6.0 All 13 3uTools Features) */
    IDC_T8_GRP_CORE        = 1000,
    IDC_BTN_3U_VERIFY      = 1001,
    IDC_BTN_3U_HW_QC       = 1002,
    IDC_BTN_3U_ICONS       = 1003,
    IDC_BTN_3U_ASSISTIVE   = 1004,
    IDC_BTN_3U_CLEAN_JUNK  = 1005,
    IDC_BTN_3U_REBOOT      = 1006,
    IDC_BTN_3U_SHUTDOWN    = 1007,
    IDC_BTN_3U_BATCH_ACT   = 1008,
    IDC_BTN_3U_ERASE_ALL   = 1009,
    IDC_BTN_3U_RESCUE      = 1010,
    IDC_T8_LBL_TIP1        = 1011,
    IDC_T8_GRP_ADV         = 1012,
    IDC_BTN_3U_SMART_FLASH = 1013,
    IDC_BTN_3U_GPX_ROUTE   = 1014,
    IDC_BTN_3U_IPCC        = 1015,
    IDC_BTN_3U_OTA_BLOCK   = 1016,
    IDC_BTN_3U_DEDUPE_VCF  = 1017,
    IDC_BTN_3U_AUDIOBOOK   = 1018,
    IDC_BTN_3U_COMPRESS    = 1019,
    IDC_BTN_3U_AFC2_ROOT   = 1020,
    IDC_BTN_3U_SSH_TUNNEL  = 1021,
    IDC_BTN_3U_IPA_RESIGN  = 1022,
    IDC_T8_LBL_TIP2        = 1023,

    /* Tab 8: Recovery & DFU */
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
    bool start_in_tray = false;
    bool auto_notify = true;
    bool auto_open_explorer = true;
    bool auto_convert_heic = true;
    bool wifi_sync_state = true;
    bool backup_encrypt_state = false;
    bool assistive_touch_state = false;
    int  initial_tab = 0;
    int  current_tab = 0;
    std::vector<int> tab_controls[kNumTabs];

    std::shared_ptr<idevice::DriverContext> ctx;
    std::unique_ptr<idevice::HotplugMonitor> hotplug;
    std::unique_ptr<idevice::MuxDaemon> daemon;
    std::unique_ptr<idevice::AfcWebDavServer> webdav;
    std::unique_ptr<idevice::AutoBackupScheduler> auto_backup;
    std::unique_ptr<idevice::TetherBridge> tether;
    std::unique_ptr<idevice::ScreenMirrorSession> mirror;
    std::unique_ptr<idevice::GpxRouteSimulator> gpx_sim;
    std::unique_ptr<idevice::UsbSshTunnel> ssh_tunnel;
    std::vector<ProxyRule> proxies;

    std::vector<idevice::DeviceDescriptor> devices;
    std::vector<uint32_t> known_device_ids;
    std::vector<AfcListItem> afc_items;
    idevice::StorageUsageBreakdown storage_usage{};
    bool has_storage_usage = false;

    std::mutex ui_mu;
    std::vector<std::string> pending_logs;
    std::string pending_status;
    std::vector<AfcListItem> pending_afc_items;
    std::string pending_afc_path;
    std::string pending_notify_title;
    std::string pending_notify_body;
    bool        pending_notify_open_explorer = false;
    idevice::StorageUsageBreakdown pending_storage{};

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
    std::sort(g_app.devices.begin(), g_app.devices.end(),
              [](const idevice::DeviceDescriptor& a, const idevice::DeviceDescriptor& b) {
                  return a.device_id < b.device_id;
              });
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

bool load_pref_bool(const char* name, bool default_val) {
    HKEY hk = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, CIDERBUS_SHELL_REG_KEY, 0, KEY_READ, &hk) != ERROR_SUCCESS) {
        return default_val;
    }
    DWORD val = default_val ? 1u : 0u;
    DWORD sz = sizeof(val);
    DWORD type = 0;
    if (RegQueryValueExA(hk, name, nullptr, &type, reinterpret_cast<BYTE*>(&val), &sz) != ERROR_SUCCESS ||
        type != REG_DWORD) {
        RegCloseKey(hk);
        return default_val;
    }
    RegCloseKey(hk);
    return val != 0;
}

void save_pref_bool(const char* name, bool val) {
    HKEY hk = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, CIDERBUS_SHELL_REG_KEY, 0, nullptr, 0,
                        KEY_WRITE, nullptr, &hk, nullptr) == ERROR_SUCCESS) {
        DWORD v = val ? 1u : 0u;
        RegSetValueExA(hk, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
        RegCloseKey(hk);
    }
}

void show_tray_notification(const std::string& title, const std::string& body) {
    if (!g_app.tray_added || !g_app.hwnd) return;
    NOTIFYICONDATAA nid = g_app.nid;
    nid.uFlags      = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    nid.uTimeout    = 5000;
    std::memset(nid.szInfoTitle, 0, sizeof(nid.szInfoTitle));
    std::memset(nid.szInfo, 0, sizeof(nid.szInfo));
    std::strncpy(nid.szInfoTitle, title.c_str(), sizeof(nid.szInfoTitle) - 1);
    std::strncpy(nid.szInfo, body.c_str(), sizeof(nid.szInfo) - 1);
    Shell_NotifyIconA(NIM_MODIFY, &nid);
}

std::string format_gb(uint64_t bytes) {
    std::ostringstream os;
    double gb = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    os << std::fixed << std::setprecision(1) << gb << " GB";
    return os.str();
}

void draw_storage_bar(const DRAWITEMSTRUCT* dis) {
    if (!dis || !dis->hDC) return;
    HDC hdc = dis->hDC;
    RECT rc = dis->rcItem;

    HBRUSH bg = g_app.dark_mode ? g_app.dark_bg_brush : GetSysColorBrush(COLOR_BTNFACE);
    FillRect(hdc, &rc, bg);

    RECT bar = rc;
    bar.top    += 2;
    bar.bottom  = rc.top + 18;
    bar.left   += 2;
    bar.right  -= 2;

    const int bw = std::max(1, static_cast<int>(bar.right - bar.left));
    HBRUSH frame_br = CreateSolidBrush(g_app.dark_mode ? RGB(85, 92, 108) : RGB(150, 155, 165));
    HBRUSH free_br  = CreateSolidBrush(g_app.dark_mode ? RGB(52, 58, 70) : RGB(228, 231, 236));
    FillRect(hdc, &bar, free_br);

    std::string legend;
    if (g_app.has_storage_usage && g_app.storage_usage.total_bytes > 0) {
        const auto& u = g_app.storage_usage;
        const double tot = static_cast<double>(u.total_bytes);
        struct Seg { uint64_t bytes; COLORREF col; };
        const Seg segs[5] = {
            {u.audio_bytes, RGB(59, 130, 246)},  /* Blue: Audio */
            {u.photo_bytes, RGB(245, 158, 11)},  /* Amber/Orange: Photos */
            {u.apps_bytes,  RGB(139, 92, 246)},  /* Purple: Apps */
            {u.books_bytes, RGB(236, 72, 153)},  /* Rose: Books */
            {u.other_bytes, RGB(107, 114, 128)}  /* Slate: System/Other */
        };
        int cur_x = bar.left + 1;
        for (const auto& s : segs) {
            if (s.bytes == 0) continue;
            int sw = std::max(3, static_cast<int>((static_cast<double>(s.bytes) / tot) * (bw - 2)));
            if (cur_x + sw > bar.right - 1) sw = (bar.right - 1) - cur_x;
            if (sw <= 0) break;
            RECT sr{cur_x, bar.top + 1, cur_x + sw, bar.bottom - 1};
            HBRUSH sb = CreateSolidBrush(s.col);
            FillRect(hdc, &sr, sb);
            DeleteObject(sb);
            cur_x += sw;
        }
        legend = "Capacity (" + format_gb(u.total_bytes) + "):  "
                 "Audio " + format_gb(u.audio_bytes) + "  |  "
                 "Photos " + format_gb(u.photo_bytes) + "  |  "
                 "Apps " + format_gb(u.apps_bytes) + "  |  "
                 "Books " + format_gb(u.books_bytes) + "  |  "
                 "Other " + format_gb(u.other_bytes) + "  |  "
                 "Free " + format_gb(u.free_bytes);
    } else {
        legend = "Capacity: Connect an Apple iOS device (or enable Mock Demo) to inspect iTunes storage usage breakdown.";
    }

    FrameRect(hdc, &bar, frame_br);
    DeleteObject(frame_br);
    DeleteObject(free_br);

    RECT txt = rc;
    txt.top  = bar.bottom + 2;
    txt.left += 4;
    HGDIOBJ old_f = SelectObject(hdc, g_app.ui_font);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, g_app.dark_mode ? RGB(224, 228, 236) : RGB(40, 44, 52));
    DrawTextA(hdc, legend.c_str(), -1, &txt, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(hdc, old_f);
}

void refresh_storage_bar_async() {
    const auto* dev = get_selected_device();
    if (!dev || dev->mode != IDEVICE_MODE_NORMAL || !g_app.ctx) return;
    auto ctx = g_app.ctx;
    uint32_t dev_id = dev->device_id;
    std::thread([ctx, dev_id]() {
        auto sess = ctx->open_mux(dev_id);
        if (!sess) return;
        auto media = idevice::MediaSyncClient::connect(sess, 4000);
        if (!media) return;
        idevice::StorageUsageBreakdown u{};
        if (media->get_storage_breakdown(u, 4000) == IDEVICE_OK && !g_app.shutting_down.load()) {
            {
                std::lock_guard<std::mutex> lk(g_app.ui_mu);
                g_app.pending_storage = u;
            }
            if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_STORAGE_UPD, 0, 0);
        }
    }).detach();
}

void handle_device_arrival_async(uint32_t dev_id, bool trigger_explorer) {
    if (!g_app.ctx) return;
    auto ctx = g_app.ctx;
    std::thread([ctx, dev_id, trigger_explorer]() {
        std::string title = "CiderBus: Apple Device Connected";
        std::string body  = "Device #" + std::to_string(dev_id) + " detected on USB.";
        idevice::StorageUsageBreakdown usage{};
        bool got_usage = false;

        if (auto sess = ctx->open_mux(dev_id)) {
            std::string dev_name = "Apple iDevice";
            std::string model    = "iOS Device";
            std::string ios_ver;
            if (auto ld = idevice::LockdownClient::connect(sess, 4000)) {
                idevice::LockdownDeviceInfo di{};
                if (ld->get_device_info(di, 4000) == IDEVICE_OK) {
                    if (!di.device_name.empty()) dev_name = di.device_name;
                    if (!di.product_type.empty()) model = di.product_type;
                    ios_ver = di.product_version;
                }
            }
            int batt_pct = -1;
            if (auto diag = idevice::DiagnosticsClient::connect(sess, 3000)) {
                idevice::BatteryInfo bi{};
                if (diag->get_battery_diagnostics(bi, 3000) == IDEVICE_OK) {
                    batt_pct = bi.current_capacity;
                }
            }
            if (auto media = idevice::MediaSyncClient::connect(sess, 4000)) {
                if (media->get_storage_breakdown(usage, 4000) == IDEVICE_OK) {
                    got_usage = true;
                }
            }
            title = "CiderBus: " + dev_name + " Connected";
            std::ostringstream os;
            os << model;
            if (!ios_ver.empty()) os << " | iOS " << ios_ver;
            if (batt_pct >= 0)    os << " | Battery " << batt_pct << "%";
            os << " (Click to open in Windows Explorer)";
            body = os.str();
        }

        if (g_app.shutting_down.load()) return;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            g_app.pending_notify_title         = title;
            g_app.pending_notify_body          = body;
            g_app.pending_notify_open_explorer = trigger_explorer;
            if (got_usage) g_app.pending_storage = usage;
        }
        if (g_app.hwnd) {
            if (got_usage) PostMessageA(g_app.hwnd, WM_APP_STORAGE_UPD, 0, 0);
            PostMessageA(g_app.hwnd, WM_APP_NOTIFY_READY, 0, 0);
        }
    }).detach();
}

void restart_hotplug(bool enabled) {
    if (g_app.hotplug) {
        g_app.hotplug->stop();
        g_app.hotplug.reset();
    }
    if (enabled && g_app.ctx) {
        g_app.hotplug = std::make_unique<idevice::HotplugMonitor>(g_app.ctx);
        g_app.hotplug->start(
            [](const idevice::DeviceDescriptor& d) {
                if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_HOTPLUG, 1, static_cast<LPARAM>(d.device_id));
            },
            [](uint32_t dev_id) {
                if (g_app.hwnd) PostMessageA(g_app.hwnd, WM_APP_HOTPLUG, 0, static_cast<LPARAM>(dev_id));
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

    g_app.known_device_ids.clear();
    for (const auto& d : g_app.devices) g_app.known_device_ids.push_back(d.device_id);
    refresh_storage_bar_async();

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
    g_app.auto_notify        = load_pref_bool("AutoNotify", true);
    g_app.auto_open_explorer = load_pref_bool("AutoOpenExplorer", true);
    g_app.auto_convert_heic  = load_pref_bool("AutoConvertHeic", true);

    g_app.ui_font = CreateFontA(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY, DEFAULT_PITCH | FF_SWISS, "Tahoma");

    g_app.mono_font = CreateFontA(
        -12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY, FIXED_PITCH | FF_MODERN, "Courier New");

    /* Top Toolbar */
    add_ctrl("BUTTON", "Mock Demo",          BS_AUTOCHECKBOX, 14,  10, 88,  22, IDC_CHK_MOCK);
    add_ctrl("BUTTON", "Auto-Detect",        BS_AUTOCHECKBOX, 106, 10, 92,  22, IDC_CHK_HOTPLUG);
    add_ctrl("BUTTON", "Notify",             BS_AUTOCHECKBOX, 202, 10, 62,  22, IDC_CHK_AUTO_NOTIFY);
    add_ctrl("BUTTON", "Auto-Open Explorer", BS_AUTOCHECKBOX, 268, 10, 134, 22, IDC_CHK_AUTO_EXPLORER);
    add_ctrl("BUTTON", "Dark Mode",          BS_AUTOCHECKBOX, 406, 10, 84,  22, IDC_CHK_DARK);
    add_ctrl("BUTTON", "Simulate Plug-in",   BS_PUSHBUTTON,   498, 7,  112, 26, IDC_BTN_SIM_PLUGIN);
    add_ctrl("BUTTON", "Refresh",            BS_PUSHBUTTON,   616, 7,  86,  26, IDC_BTN_REFRESH);
    add_ctrl("BUTTON", "Minimize to Tray",   BS_PUSHBUTTON,   708, 7,  118, 26, IDC_BTN_MIN_TRAY);

    /* Shared Connected Devices List */
    add_ctrl("BUTTON", "Connected Apple Mobile Devices (Normal / Recovery / DFU)", BS_GROUPBOX, 12, 38, 814, 104, 0);
    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             24, 56, 790, 76, IDC_LIST_DEVICES, g_app.mono_font);

    /* Win32 9-Tab Control (all 9 tabs fit cleanly on a single row) */
    HWND hTab = add_ctrl(WC_TABCONTROLA, "", TCS_TABS | WS_CLIPSIBLINGS, 12, 150, 814, 296, IDC_TAB_MAIN);
    const char* kTabTitles[kNumTabs] = {
        "Devices",
        "Daemon && Proxy",
        "AFC",
        "Syslog && Apps",
        "Backup && Dev",
        "iTunes Sync",
        "Pro Tools",
        "3u Toolbox",
        "Recovery && DFU"
    };
    for (int i = 0; i < kNumTabs; ++i) {
        TCITEMA ti{};
        ti.mask    = TCIF_TEXT;
        ti.pszText = const_cast<LPSTR>(kTabTitles[i]);
        SendMessageA(hTab, TCM_INSERTITEMA, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&ti));
    }

    /* ================= TAB 0: Devices, Pairing & Explorer Shell ================= */
    add_ctrl("BUTTON", "Lockdown, TLS Pairing, Driver Coexistence && Wi-Fi Sync", BS_GROUPBOX, 24, 186, 790, 114, IDC_T0_GRP_LOCK, nullptr, 0);
    add_ctrl("BUTTON", "Device Info (Lockdown)", BS_PUSHBUTTON, 38,  212, 174, 28, IDC_BTN_INFO,       nullptr, 0);
    add_ctrl("BUTTON", "Copy UDID / ECID",       BS_PUSHBUTTON, 222, 212, 144, 28, IDC_BTN_COPY_ID,    nullptr, 0);
    add_ctrl("BUTTON", "Pair (X.509/TLS)",       BS_PUSHBUTTON, 376, 212, 134, 28, IDC_BTN_PAIR,       nullptr, 0);
    add_ctrl("BUTTON", "Unpair Device",          BS_PUSHBUTTON, 520, 212, 124, 28, IDC_BTN_UNPAIR,     nullptr, 0);
    add_ctrl("BUTTON", "Driver Wizard",          BS_PUSHBUTTON, 654, 212, 144, 28, IDC_BTN_DRIVER_WIZ, nullptr, 0);

    add_ctrl("BUTTON", "Enter Recovery",         BS_PUSHBUTTON, 38,  252, 174, 28, IDC_BTN_ENTER_REC,  nullptr, 0);
    add_ctrl("BUTTON", "Exit Recovery",          BS_PUSHBUTTON, 222, 252, 144, 28, IDC_BTN_EXIT_REC,   nullptr, 0);
    add_ctrl("BUTTON", "Battery Health (Quick)", BS_PUSHBUTTON, 376, 252, 168, 28, IDC_BTN_QUICK_BAT,  nullptr, 0);
    add_ctrl("BUTTON", "Wi-Fi Sync Scan (mDNS)", BS_PUSHBUTTON, 554, 252, 244, 28, IDC_BTN_WIFI_SCAN,  nullptr, 0);

    add_ctrl("BUTTON", "Windows Explorer Shell Namespace Extension v3 && AutoPlay (CiderBusShell.dll)", BS_GROUPBOX,
             24, 308, 790, 126, IDC_T0_GRP_SHELL, nullptr, 0);
    add_ctrl("STATIC", "Embed 'CiderBus Apple Devices' in My Computer / This PC (Photos + HEIC->JPG, Music, Ringtones, App Docs, Crash Logs).",
             0, 38, 332, 762, 18, IDC_T0_LBL_SHELL1, nullptr, 0);
    add_ctrl("BUTTON", "Register in Explorer",   BS_PUSHBUTTON,   38,  358, 160, 28, IDC_BTN_SHELL_REG,   nullptr, 0);
    add_ctrl("BUTTON", "Unregister",             BS_PUSHBUTTON,   208, 358, 118, 28, IDC_BTN_SHELL_UNREG, nullptr, 0);
    add_ctrl("BUTTON", "Open in Explorer",       BS_PUSHBUTTON,   336, 358, 142, 28, IDC_BTN_SHELL_OPEN,  nullptr, 0);
    add_ctrl("BUTTON", "Enable Explorer Mock Demo", BS_AUTOCHECKBOX, 494, 361, 220, 22, IDC_CHK_SHELL_MOCK, nullptr, 0);
    add_ctrl("STATIC", "Auto-Detect automatically notifies you in the tray && opens Windows Explorer when you plug in an iPhone/iPad/iPod.",
             0, 38, 398, 762, 18, IDC_T0_LBL_SHELL2, nullptr, 0);

    /* ================= TAB 1: USBMux Daemon & Multi-Port Proxy ================= */
    add_ctrl("BUTTON", "USBMux Daemon, Wireshark PCAP && Windows Service", BS_GROUPBOX,
             24, 186, 790, 102, IDC_T1_GRP_DAEMON, nullptr, 1);
    add_ctrl("STATIC", "Daemon Port:", 0, 38, 212, 82, 18, IDC_T1_LBL_DPORT, nullptr, 1);
    add_ctrl("EDIT", "27015", WS_BORDER | ES_NUMBER, 122, 209, 58, 22, IDC_EDIT_DAEMON_PORT, nullptr, 1);
    add_ctrl("BUTTON", "Start Daemon", BS_PUSHBUTTON, 188, 207, 106, 26, IDC_BTN_DAEMON_TOGGLE, nullptr, 1);
    add_ctrl("BUTTON", "PCAP:", BS_AUTOCHECKBOX, 306, 209, 56, 22, IDC_CHK_PCAP, nullptr, 1);
    add_ctrl("EDIT", "ciderbus_capture.pcap", WS_BORDER | ES_AUTOHSCROLL, 364, 209, 342, 22, IDC_EDIT_PCAP_PATH, nullptr, 1);
    add_ctrl("BUTTON", "Browse...", BS_PUSHBUTTON, 714, 207, 86, 26, IDC_BTN_BROWSE_PCAP, nullptr, 1);

    add_ctrl("STATIC", "Win Service:", 0, 38, 250, 82, 18, IDC_T1_LBL_SVC, nullptr, 1);
    add_ctrl("BUTTON", "Install Service",   BS_PUSHBUTTON, 122, 246, 126, 26, IDC_BTN_SVC_INSTALL,   nullptr, 1);
    add_ctrl("BUTTON", "Uninstall Service", BS_PUSHBUTTON, 256, 246, 128, 26, IDC_BTN_SVC_UNINSTALL, nullptr, 1);
    add_ctrl("STATIC", "Serves binary + XML plist usbmuxd clients (Listen + PairRecord store).",
             0, 396, 250, 404, 18, IDC_T1_LBL_DTIP, nullptr, 1);

    add_ctrl("BUTTON", "Multi-Port USB Proxy Manager (Concurrent iproxy Tunnels)", BS_GROUPBOX,
             24, 296, 790, 138, IDC_T1_GRP_PROXY, nullptr, 1);
    add_ctrl("STATIC", "Local Port:",  0, 38,  322, 70, 18, IDC_T1_LBL_LPORT, nullptr, 1);
    add_ctrl("EDIT", "2222", WS_BORDER | ES_NUMBER, 110, 319, 58, 22, IDC_EDIT_PROXY_LPORT, nullptr, 1);
    add_ctrl("STATIC", "Device Port:", 0, 178, 322, 76, 18, IDC_T1_LBL_PPORT, nullptr, 1);
    add_ctrl("EDIT", "22",   WS_BORDER | ES_NUMBER, 256, 319, 58, 22, IDC_EDIT_PROXY_DPORT, nullptr, 1);
    add_ctrl("BUTTON", "Add Tunnel",    BS_PUSHBUTTON, 326, 317, 104, 26, IDC_BTN_PROXY_ADD,      nullptr, 1);
    add_ctrl("BUTTON", "Stop Selected", BS_PUSHBUTTON, 438, 317, 110, 26, IDC_BTN_PROXY_STOP_ONE, nullptr, 1);
    add_ctrl("BUTTON", "Stop All",      BS_PUSHBUTTON, 556, 317, 86,  26, IDC_BTN_PROXY_STOP_ALL, nullptr, 1);
    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             38, 352, 762, 70, IDC_LIST_PROXIES, g_app.mono_font, 1);

    /* ================= TAB 2: AFC File Browser ================= */
    add_ctrl("STATIC", "Path:", 0, 26, 194, 38, 18, IDC_T2_LBL_PATH, nullptr, 2);
    add_ctrl("EDIT", "/", WS_BORDER | ES_AUTOHSCROLL, 66, 191, 326, 22, IDC_EDIT_AFC_PATH, nullptr, 2);
    add_ctrl("BUTTON", "Up",         BS_PUSHBUTTON, 400, 189, 52, 26, IDC_BTN_AFC_UP,      nullptr, 2);
    add_ctrl("BUTTON", "List / Go",  BS_PUSHBUTTON, 458, 189, 82, 26, IDC_BTN_AFC_REFRESH, nullptr, 2);
    add_ctrl("EDIT", "NewFolder", WS_BORDER | ES_AUTOHSCROLL, 550, 191, 152, 22, IDC_EDIT_AFC_NEWDIR, nullptr, 2);
    add_ctrl("BUTTON", "New Folder", BS_PUSHBUTTON, 708, 189, 104, 26, IDC_BTN_AFC_MKDIR,  nullptr, 2);

    add_ctrl("LISTBOX", "", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
             26, 222, 786, 174, IDC_LIST_AFC, g_app.mono_font, 2);

    add_ctrl("BUTTON", "Download (Pull)...", BS_PUSHBUTTON, 26,  404, 146, 28, IDC_BTN_AFC_PULL,    nullptr, 2);
    add_ctrl("BUTTON", "Upload (Push)...",   BS_PUSHBUTTON, 180, 404, 136, 28, IDC_BTN_AFC_PUSH,    nullptr, 2);
    add_ctrl("BUTTON", "Delete Selected",    BS_PUSHBUTTON, 324, 404, 128, 28, IDC_BTN_AFC_DELETE,  nullptr, 2);
    add_ctrl("BUTTON", "Storage Info",       BS_PUSHBUTTON, 460, 404, 114, 28, IDC_BTN_AFC_DEVINFO, nullptr, 2);

    /* ================= TAB 3: Syslog, Diagnostics & Apps ================= */
    add_ctrl("BUTTON", "Live iOS Syslog Streamer (com.apple.syslog_relay)", BS_GROUPBOX,
             24, 186, 790, 72, IDC_T3_GRP_SYSLOG, nullptr, 3);
    add_ctrl("STATIC", "Filter:", 0, 38, 216, 46, 18, IDC_T3_LBL_FILTER, nullptr, 3);
    add_ctrl("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 86, 213, 426, 22, IDC_EDIT_SYSLOG_FILTER, nullptr, 3);
    add_ctrl("BUTTON", "Start Syslog", BS_PUSHBUTTON, 524, 211, 124, 26, IDC_BTN_SYSLOG_START, nullptr, 3);
    add_ctrl("BUTTON", "Stop Syslog",  BS_PUSHBUTTON, 656, 211, 124, 26, IDC_BTN_SYSLOG_STOP,  nullptr, 3);

    add_ctrl("BUTTON", "Diagnostics && Power Controls (com.apple.mobile.diagnostics_relay)", BS_GROUPBOX,
             24, 266, 790, 74, IDC_T3_GRP_DIAG, nullptr, 3);
    add_ctrl("BUTTON", "Battery Health",  BS_PUSHBUTTON, 38,  296, 150, 28, IDC_BTN_DIAG_BATTERY,  nullptr, 3);
    add_ctrl("BUTTON", "Restart Device",  BS_PUSHBUTTON, 198, 296, 140, 28, IDC_BTN_DIAG_RESTART,  nullptr, 3);
    add_ctrl("BUTTON", "Sleep Device",    BS_PUSHBUTTON, 348, 296, 140, 28, IDC_BTN_DIAG_SLEEP,    nullptr, 3);
    add_ctrl("BUTTON", "Shutdown Device", BS_PUSHBUTTON, 498, 296, 150, 28, IDC_BTN_DIAG_SHUTDOWN, nullptr, 3);

    add_ctrl("BUTTON", "Installed Apps, IPA Sideloading && Export (installation_proxy)", BS_GROUPBOX,
             24, 348, 790, 84, IDC_T3_GRP_APPS, nullptr, 3);
    add_ctrl("STATIC", "App Type:", 0, 38, 382, 64, 18, IDC_T3_LBL_APPS, nullptr, 3);
    HWND hCmb = add_ctrl("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL, 104, 378, 100, 100, IDC_CMB_APP_TYPE, nullptr, 3);
    SendMessageA(hCmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("Any"));
    SendMessageA(hCmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("User"));
    SendMessageA(hCmb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("System"));
    SendMessageA(hCmb, CB_SETCURSEL, 0, 0);
    add_ctrl("BUTTON", "List Apps",      BS_PUSHBUTTON, 214, 376, 114, 28, IDC_BTN_APPS_LIST,   nullptr, 3);
    add_ctrl("BUTTON", "Install IPA...", BS_PUSHBUTTON, 336, 376, 126, 28, IDC_BTN_IPA_INSTALL, nullptr, 3);
    add_ctrl("BUTTON", "Export JSON...", BS_PUSHBUTTON, 470, 376, 120, 28, IDC_BTN_APPS_JSON,   nullptr, 3);
    add_ctrl("BUTTON", "Export CSV...",  BS_PUSHBUTTON, 598, 376, 120, 28, IDC_BTN_APPS_CSV,    nullptr, 3);

    /* ================= TAB 4: Backup, Media & Developer Toolkit ================= */
    add_ctrl("BUTTON", "Local Backup (MobileBackup2), Live Screenshot && Crash Reports", BS_GROUPBOX,
             24, 186, 790, 108, IDC_T5_GRP_BKP, nullptr, 4);
    add_ctrl("BUTTON", "Backup Device Now",      BS_PUSHBUTTON, 38,  216, 174, 28, IDC_BTN_BACKUP_NOW,     nullptr, 4);
    add_ctrl("BUTTON", "Restore Local Backup",   BS_PUSHBUTTON, 222, 216, 174, 28, IDC_BTN_BACKUP_RESTORE, nullptr, 4);
    add_ctrl("BUTTON", "Capture Screenshot...",  BS_PUSHBUTTON, 406, 216, 180, 28, IDC_BTN_SCREENSHOT,     nullptr, 4);
    add_ctrl("BUTTON", "Export Crash Logs ZIP",  BS_PUSHBUTTON, 596, 216, 202, 28, IDC_BTN_CRASH_ZIP,      nullptr, 4);

    add_ctrl("BUTTON", "Developer Disk Image, Processes, Profiles && GPS Simulator", BS_GROUPBOX,
             24, 304, 790, 128, IDC_T5_GRP_DEV, nullptr, 4);
    add_ctrl("BUTTON", "Mount Dev Image...",     BS_PUSHBUTTON, 38,  332, 174, 28, IDC_BTN_DDI_MOUNT,      nullptr, 4);
    add_ctrl("BUTTON", "List Running Processes", BS_PUSHBUTTON, 222, 332, 180, 28, IDC_BTN_PROCS,          nullptr, 4);
    add_ctrl("BUTTON", "List Device Profiles",   BS_PUSHBUTTON, 412, 332, 174, 28, IDC_BTN_PROFILES,       nullptr, 4);

    add_ctrl("STATIC", "GPS Lat/Lon:", 0, 38, 380, 82, 18, IDC_T5_LBL_GPS, nullptr, 4);
    add_ctrl("EDIT", "37.334900",   WS_BORDER | ES_AUTOHSCROLL, 124, 377, 110, 22, IDC_EDIT_GPS_LAT, nullptr, 4);
    add_ctrl("EDIT", "-122.009000", WS_BORDER | ES_AUTOHSCROLL, 242, 377, 116, 22, IDC_EDIT_GPS_LON, nullptr, 4);
    add_ctrl("BUTTON", "Simulate GPS", BS_PUSHBUTTON, 368, 374, 128, 28, IDC_BTN_GPS_SET,   nullptr, 4);
    add_ctrl("BUTTON", "Clear GPS",    BS_PUSHBUTTON, 506, 374, 112, 28, IDC_BTN_GPS_CLEAR, nullptr, 4);

    /* ================= TAB 5: iTunes Sync & Restore ================= */
    add_ctrl("BUTTON", "Media, Ringtones, Books, Camera Roll && MobileSync (iTunesDB + AFC + MobileSync)", BS_GROUPBOX,
             24, 186, 790, 102, IDC_T6_GRP_MEDIA, nullptr, 5);
    add_ctrl("BUTTON", "Sync Music/Video...", BS_PUSHBUTTON, 38,  212, 142, 26, IDC_BTN_SYNC_MEDIA,    nullptr, 5);
    add_ctrl("BUTTON", "Sync Ringtone...",    BS_PUSHBUTTON, 188, 212, 140, 26, IDC_BTN_SYNC_RINGTONE, nullptr, 5);
    add_ctrl("BUTTON", "Sync Book...",        BS_PUSHBUTTON, 336, 212, 126, 26, IDC_BTN_SYNC_BOOK,     nullptr, 5);
    add_ctrl("BUTTON", "Import Camera Roll",  BS_PUSHBUTTON, 470, 212, 152, 26, IDC_BTN_IMPORT_PHOTOS, nullptr, 5);
    add_ctrl("BUTTON", "List Media Library",  BS_PUSHBUTTON, 630, 212, 168, 26, IDC_BTN_LIST_MEDIA,    nullptr, 5);

    add_ctrl("BUTTON", "Export Contacts (.vcf)",  BS_PUSHBUTTON, 38,  248, 156, 26, IDC_BTN_EXP_CONTACTS,  nullptr, 5);
    add_ctrl("BUTTON", "Export Calendars (.ics)", BS_PUSHBUTTON, 202, 248, 162, 26, IDC_BTN_EXP_CALENDARS, nullptr, 5);
    add_ctrl("BUTTON", "Export Notes (JSON)",     BS_PUSHBUTTON, 372, 248, 146, 26, IDC_BTN_EXP_NOTES,     nullptr, 5);
    add_ctrl("BUTTON", "Create Playlist",         BS_PUSHBUTTON, 526, 248, 126, 26, IDC_BTN_NEW_PLAYLIST,  nullptr, 5);
    add_ctrl("BUTTON", "Refresh Capacity",        BS_PUSHBUTTON, 660, 248, 138, 26, IDC_BTN_STORAGE_INFO,  nullptr, 5);

    add_ctrl("BUTTON", "Device Admin, Wi-Fi Sync, Encrypted Backups && IPSW Update / Restore", BS_GROUPBOX,
             24, 296, 790, 138, IDC_T6_GRP_ADMIN, nullptr, 5);
    add_ctrl("STATIC", "Device Name:", 0, 38, 325, 80, 18, IDC_T6_LBL_NAME, nullptr, 5);
    add_ctrl("EDIT", "CiderBus iPhone", WS_BORDER | ES_AUTOHSCROLL, 120, 322, 168, 22, IDC_EDIT_DEV_NAME, nullptr, 5);
    add_ctrl("BUTTON", "Rename Device",     BS_PUSHBUTTON, 296, 320, 114, 26, IDC_BTN_RENAME_DEV,   nullptr, 5);
    add_ctrl("BUTTON", "Toggle Wi-Fi Sync", BS_PUSHBUTTON, 418, 320, 132, 26, IDC_BTN_WIFI_TOGGLE,  nullptr, 5);
    add_ctrl("BUTTON", "Encrypt Backups",   BS_PUSHBUTTON, 558, 320, 124, 26, IDC_BTN_BKP_ENCRYPT,  nullptr, 5);
    add_ctrl("BUTTON", "Activate",          BS_PUSHBUTTON, 690, 320, 108, 26, IDC_BTN_ACTIVATE_DEV, nullptr, 5);

    add_ctrl("STATIC", "IPSW File:", 0, 38, 363, 66, 18, IDC_T6_LBL_IPSW, nullptr, 5);
    add_ctrl("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 106, 360, 256, 22, IDC_EDIT_IPSW_PATH, nullptr, 5);
    add_ctrl("BUTTON", "Browse...",       BS_PUSHBUTTON, 368, 358, 74,  26, IDC_BTN_BROWSE_IPSW,  nullptr, 5);
    add_ctrl("BUTTON", "Inspect IPSW",    BS_PUSHBUTTON, 448, 358, 94,  26, IDC_BTN_INSPECT_IPSW, nullptr, 5);
    add_ctrl("BUTTON", "Check Update",    BS_PUSHBUTTON, 548, 358, 110, 26, IDC_BTN_CHECK_UPDATE, nullptr, 5);
    add_ctrl("BUTTON", "Update / Restore",BS_PUSHBUTTON, 664, 358, 134, 26, IDC_BTN_RESTORE_IPSW, nullptr, 5);

    add_ctrl("STATIC", "1:1 iTunes parity: Sync media/ringtones/books/photos, export Contacts/Calendars/Notes, rename, encrypt backups && restore IPSW.",
             0, 38, 400, 760, 18, IDC_T6_LBL_TIP, nullptr, 5);

    /* ================= TAB 6: Pro Tools (v1.5.0 All 14 Features) ================= */
    add_ctrl("BUTTON", "Battery Analytics, Virtual Drive (I:), HEIC/MOV, Mirroring, Ringtone Maker && Tethering", BS_GROUPBOX,
             24, 186, 790, 116, IDC_T7_GRP_DIAG, nullptr, 6);
    add_ctrl("BUTTON", "Battery Forecast",       BS_PUSHBUTTON, 38,  210, 146, 26, IDC_BTN_BAT_GRAPH,     nullptr, 6);
    add_ctrl("BUTTON", "Charger && Cable Audit", BS_PUSHBUTTON, 192, 210, 148, 26, IDC_BTN_CHARGER_AUDIT, nullptr, 6);
    add_ctrl("BUTTON", "Hardware Report (HTML)", BS_PUSHBUTTON, 348, 210, 156, 26, IDC_BTN_HW_REPORT,     nullptr, 6);
    add_ctrl("BUTTON", "Mount I: Drive",         BS_PUSHBUTTON, 512, 210, 128, 26, IDC_BTN_MOUNT_DRIVE,   nullptr, 6);
    add_ctrl("BUTTON", "Live Mirror / AVI",      BS_PUSHBUTTON, 648, 210, 150, 26, IDC_BTN_LIVE_MIRROR,   nullptr, 6);

    add_ctrl("BUTTON", "Auto HEIC->JPG (Shell)", BS_AUTOCHECKBOX, 38, 248, 168, 22, IDC_CHK_HEIC_CONV, nullptr, 6);
    add_ctrl("BUTTON", "Convert HEIC/MOV...",    BS_PUSHBUTTON, 214, 246, 136, 26, IDC_BTN_CONV_HEIC,     nullptr, 6);
    add_ctrl("BUTTON", "Ringtone Maker...",      BS_PUSHBUTTON, 358, 246, 138, 26, IDC_BTN_RING_MAKER,    nullptr, 6);
    add_ctrl("BUTTON", "Reverse Tether",         BS_PUSHBUTTON, 504, 246, 136, 26, IDC_BTN_REV_TETHER,    nullptr, 6);
    add_ctrl("BUTTON", "Check App Update",       BS_PUSHBUTTON, 648, 246, 150, 26, IDC_BTN_SELF_UPDATE,   nullptr, 6);
    add_ctrl("STATIC", "WebDAV Virtual Drive (I:), transparent HEIC->JPG drag-out, 80% battery forecast && MJPEG AVI screen mirroring.",
             0, 38, 280, 760, 18, IDC_T7_LBL_TIP1, nullptr, 6);

    add_ctrl("BUTTON", "Encrypted Backup Vault (SMS/Calls/Safari), Auto-Backup, Migration, Batch Fleet && SHSH2", BS_GROUPBOX,
             24, 308, 790, 126, IDC_T7_GRP_VAULT, nullptr, 6);
    add_ctrl("BUTTON", "Extract SMS/Calls...",   BS_PUSHBUTTON, 38,  332, 146, 26, IDC_BTN_VAULT_SMS,     nullptr, 6);
    add_ctrl("BUTTON", "Auto-Backup Watch",      BS_PUSHBUTTON, 192, 332, 148, 26, IDC_BTN_AUTO_BKP,      nullptr, 6);
    add_ctrl("BUTTON", "Migrate Device->Dev",    BS_PUSHBUTTON, 348, 332, 156, 26, IDC_BTN_MIGRATE_DEV,   nullptr, 6);
    add_ctrl("BUTTON", "Batch Fleet Audit",      BS_PUSHBUTTON, 512, 332, 128, 26, IDC_BTN_FLEET_AUDIT,   nullptr, 6);
    add_ctrl("BUTTON", "Save SHSH2 Blob",        BS_PUSHBUTTON, 648, 332, 150, 26, IDC_BTN_SAVE_SHSH2,    nullptr, 6);

    add_ctrl("BUTTON", "IPSW Signed Catalog",    BS_PUSHBUTTON, 38,  368, 146, 26, IDC_BTN_IPSW_CATALOG,  nullptr, 6);
    add_ctrl("BUTTON", "Verify IPSW SHA-256",    BS_PUSHBUTTON, 192, 368, 148, 26, IDC_BTN_IPSW_VERIFY,   nullptr, 6);
    add_ctrl("BUTTON", "Encrypt Vault (AES256)", BS_PUSHBUTTON, 348, 368, 156, 26, IDC_BTN_VAULT_ENCRYPT, nullptr, 6);
    add_ctrl("BUTTON", "Fleet Screenshots",      BS_PUSHBUTTON, 512, 368, 128, 26, IDC_BTN_FLEET_SHOTS,   nullptr, 6);
    add_ctrl("BUTTON", "Fleet Crash ZIPs",       BS_PUSHBUTTON, 648, 368, 150, 26, IDC_BTN_FLEET_CRASHES, nullptr, 6);
    add_ctrl("STATIC", "Zero-dependency FIPS 180-4 SHA-256, PBKDF2, AES-256-CTR, RFC 4918 WebDAV && TSS/SHSH2 built in (XP SP3-Win 11).",
             0, 38, 404, 760, 18, IDC_T7_LBL_TIP2, nullptr, 6);

    /* ================= TAB 7: 3u Toolbox (v1.6.0 All 13 3uTools Features) ================= */
    add_ctrl("BUTTON", "Verification Scorecard, Hardware QC, SpringBoard Icons, Accessibility, Power && Junk Cleaner", BS_GROUPBOX,
             24, 186, 790, 116, IDC_T8_GRP_CORE, nullptr, 7);
    add_ctrl("BUTTON", "Verification Report",     BS_PUSHBUTTON, 38,  210, 146, 26, IDC_BTN_3U_VERIFY,     nullptr, 7);
    add_ctrl("BUTTON", "Hardware QC Check",       BS_PUSHBUTTON, 192, 210, 148, 26, IDC_BTN_3U_HW_QC,      nullptr, 7);
    add_ctrl("BUTTON", "SpringBoard Icons",       BS_PUSHBUTTON, 348, 210, 156, 26, IDC_BTN_3U_ICONS,      nullptr, 7);
    add_ctrl("BUTTON", "AssistiveTouch",          BS_PUSHBUTTON, 512, 210, 128, 26, IDC_BTN_3U_ASSISTIVE,  nullptr, 7);
    add_ctrl("BUTTON", "Clean Junk Cache",        BS_PUSHBUTTON, 648, 210, 150, 26, IDC_BTN_3U_CLEAN_JUNK, nullptr, 7);

    add_ctrl("BUTTON", "Reboot Device",           BS_PUSHBUTTON, 38,  246, 146, 26, IDC_BTN_3U_REBOOT,     nullptr, 7);
    add_ctrl("BUTTON", "Shutdown Device",         BS_PUSHBUTTON, 192, 246, 148, 26, IDC_BTN_3U_SHUTDOWN,   nullptr, 7);
    add_ctrl("BUTTON", "Batch Activate+Skip",     BS_PUSHBUTTON, 348, 246, 156, 26, IDC_BTN_3U_BATCH_ACT,  nullptr, 7);
    add_ctrl("BUTTON", "Erase All (No Upd)",      BS_PUSHBUTTON, 512, 246, 128, 26, IDC_BTN_3U_ERASE_ALL,  nullptr, 7);
    add_ctrl("BUTTON", "Bootloop / DFU Rescue",   BS_PUSHBUTTON, 648, 246, 150, 26, IDC_BTN_3U_RESCUE,     nullptr, 7);
    add_ctrl("STATIC", "Offline 0-100 authenticity scorecard, repair QC, icon grouping, AssistiveTouch, power/wipe && junk cleaner.",
             0, 38, 280, 760, 18, IDC_T8_LBL_TIP1, nullptr, 7);

    add_ctrl("BUTTON", "Smart Flash, GPX Route Simulator, Carrier (.ipcc), OTA Blocker, Optimizer, AFC2 && IPA Signer", BS_GROUPBOX,
             24, 308, 790, 126, IDC_T8_GRP_ADV, nullptr, 7);
    add_ctrl("BUTTON", "Smart Flash IPSW...",     BS_PUSHBUTTON, 38,  332, 146, 26, IDC_BTN_3U_SMART_FLASH, nullptr, 7);
    add_ctrl("BUTTON", "GPX Route Sim...",        BS_PUSHBUTTON, 192, 332, 148, 26, IDC_BTN_3U_GPX_ROUTE,   nullptr, 7);
    add_ctrl("BUTTON", "Install Carrier .ipcc",   BS_PUSHBUTTON, 348, 332, 156, 26, IDC_BTN_3U_IPCC,        nullptr, 7);
    add_ctrl("BUTTON", "Stop iOS OTA (90d)",      BS_PUSHBUTTON, 512, 332, 128, 26, IDC_BTN_3U_OTA_BLOCK,   nullptr, 7);
    add_ctrl("BUTTON", "Dedupe Contacts .vcf",    BS_PUSHBUTTON, 648, 332, 150, 26, IDC_BTN_3U_DEDUPE_VCF,  nullptr, 7);

    add_ctrl("BUTTON", "Sync Audiobook .m4b",     BS_PUSHBUTTON, 38,  368, 146, 26, IDC_BTN_3U_AUDIOBOOK,   nullptr, 7);
    add_ctrl("BUTTON", "Compress Photos...",      BS_PUSHBUTTON, 192, 368, 148, 26, IDC_BTN_3U_COMPRESS,    nullptr, 7);
    add_ctrl("BUTTON", "Browse AFC2 Root /",      BS_PUSHBUTTON, 348, 368, 156, 26, IDC_BTN_3U_AFC2_ROOT,   nullptr, 7);
    add_ctrl("BUTTON", "SSH Tunnel (:2222)",      BS_PUSHBUTTON, 512, 368, 128, 26, IDC_BTN_3U_SSH_TUNNEL,  nullptr, 7);
    add_ctrl("BUTTON", "Local IPA Re-Signer...",  BS_PUSHBUTTON, 648, 368, 150, 26, IDC_BTN_3U_IPA_RESIGN,  nullptr, 7);
    add_ctrl("STATIC", "100% clean-room, offline, zero-telemetry 3uTools alternative for Windows XP SP3-Win 11, Linux && macOS.",
             0, 38, 404, 760, 18, IDC_T8_LBL_TIP2, nullptr, 7);

    /* ================= TAB 8: Recovery & DFU ================= */
    add_ctrl("BUTTON", "Recovery Mode (iBoot)", BS_GROUPBOX, 24, 186, 790, 114, IDC_T4_GRP_REC, nullptr, 8);
    add_ctrl("STATIC", "iBoot Cmd/Var:", 0, 38, 214, 92, 18, IDC_T4_LBL_CMD, nullptr, 8);
    add_ctrl("EDIT", "build-version", WS_BORDER | ES_AUTOHSCROLL, 132, 211, 396, 22, IDC_EDIT_REC_CMD, nullptr, 8);
    add_ctrl("BUTTON", "Send iBoot Cmd", BS_PUSHBUTTON, 538, 209, 132, 26, IDC_BTN_REC_SEND,   nullptr, 8);
    add_ctrl("BUTTON", "GetEnv",         BS_PUSHBUTTON, 678, 209, 120, 26, IDC_BTN_REC_GETENV, nullptr, 8);

    add_ctrl("STATIC", "Image File:", 0, 38, 254, 92, 18, IDC_T4_LBL_IMG, nullptr, 8);
    add_ctrl("EDIT", "", WS_BORDER | ES_AUTOHSCROLL, 132, 251, 396, 22, IDC_EDIT_IMG_PATH, nullptr, 8);
    add_ctrl("BUTTON", "Browse...",       BS_PUSHBUTTON, 538, 249, 100, 26, IDC_BTN_BROWSE_IMG, nullptr, 8);
    add_ctrl("BUTTON", "Recovery Upload", BS_PUSHBUTTON, 646, 249, 152, 26, IDC_BTN_REC_UPLOAD, nullptr, 8);

    add_ctrl("BUTTON", "DFU Mode (SecureROM USB DFU 1.1)", BS_GROUPBOX, 24, 310, 790, 116, IDC_T4_GRP_DFU, nullptr, 8);
    add_ctrl("BUTTON", "DFU Status",     BS_PUSHBUTTON, 38,  340, 150, 28, IDC_BTN_DFU_STATUS, nullptr, 8);
    add_ctrl("BUTTON", "DFU Send Image", BS_PUSHBUTTON, 198, 340, 160, 28, IDC_BTN_DFU_SEND,   nullptr, 8);
    add_ctrl("BUTTON", "DFU Abort",      BS_PUSHBUTTON, 368, 340, 140, 28, IDC_BTN_DFU_ABORT,  nullptr, 8);
    add_ctrl("STATIC", "Tip: Choose an Image File above, select a DFU-mode device, and click DFU Send Image (2048B blocks with live progress).",
             0, 38, 384, 762, 18, IDC_T4_LBL_DFUTIP, nullptr, 8);

    /* ================= Iconic iTunes-Style Storage Capacity Bar ================= */
    add_ctrl("STATIC", "", SS_OWNERDRAW, 12, 452, 814, 38, IDC_STORAGE_BAR);

    /* ================= Shared Bottom Activity Log & Progress ================= */
    add_ctrl("BUTTON", "Live Activity Log && Transfer Progress", BS_GROUPBOX, 12, 496, 814, 182, 0);
    add_ctrl("EDIT", "", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
             24, 516, 790, 118, IDC_EDIT_LOG, g_app.mono_font);
    add_ctrl("STATIC", "Ready", SS_ENDELLIPSIS, 24, 646, 220, 18, IDC_LBL_STATUS);
    HWND hProg = add_ctrl(PROGRESS_CLASSA, "", PBS_SMOOTH, 250, 644, 470, 20, IDC_PROGRESS);
    if (hProg) {
        SendMessageA(hProg, PBM_SETRANGE32, 0, 100);
        SendMessageA(hProg, PBM_SETPOS, 0, 0);
    }
    add_ctrl("BUTTON", "Clear Log", BS_PUSHBUTTON, 728, 641, 86, 26, IDC_BTN_CLEAR_LOG);

    /* System Tray Icon */
    g_app.nid.cbSize           = sizeof(g_app.nid);
    g_app.nid.hWnd             = hwnd;
    g_app.nid.uID              = 1;
    g_app.nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_app.nid.uCallbackMessage = WM_APP_TRAY;
    g_app.nid.hIcon            = g_app.icon_small ? g_app.icon_small
                                                  : LoadIconA(nullptr, IDI_APPLICATION);
    std::strncpy(g_app.nid.szTip, "CiderBus v1.6.0 - Apple Mobile Device Driver & 3u Toolbox", sizeof(g_app.nid.szTip) - 1);
    g_app.tray_added = (Shell_NotifyIconA(NIM_ADD, &g_app.nid) != FALSE);

    CheckDlgButton(hwnd, IDC_CHK_HOTPLUG,       BST_CHECKED);
    CheckDlgButton(hwnd, IDC_CHK_AUTO_NOTIFY,   g_app.auto_notify ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_AUTO_EXPLORER, g_app.auto_open_explorer ? BST_CHECKED : BST_UNCHECKED);
    CheckDlgButton(hwnd, IDC_CHK_HEIC_CONV,     g_app.auto_convert_heic ? BST_CHECKED : BST_UNCHECKED);
    if (g_app.use_mock) CheckDlgButton(hwnd, IDC_CHK_MOCK, BST_CHECKED);

    SendMessageA(hTab, TCM_SETCURSEL, static_cast<WPARAM>(g_app.initial_tab), 0);
    select_tab(g_app.initial_tab);

    append_log("CiderBus v1.6.0 Control Center started (Auto-Detect + iTunes Parity + Pro Tools + 3u Toolbox).");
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

    case WM_DRAWITEM: {
        auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        if (dis && dis->CtlID == IDC_STORAGE_BAR) {
            draw_storage_bar(dis);
            return TRUE;
        }
        break;
    }

    case WM_DEVICECHANGE:
        if ((wp == DBT_DEVICEARRIVAL || wp == DBT_DEVICEREMOVECOMPLETE) &&
            IsDlgButtonChecked(hwnd, IDC_CHK_HOTPLUG) == BST_CHECKED) {
            refresh_device_list(false);
            if (wp == DBT_DEVICEARRIVAL) {
                for (const auto& d : g_app.devices) {
                    if (std::find(g_app.known_device_ids.begin(), g_app.known_device_ids.end(), d.device_id) == g_app.known_device_ids.end()) {
                        g_app.known_device_ids.push_back(d.device_id);
                        append_log("USB Device Arrival detected: Apple Device #" + std::to_string(d.device_id) +
                                   " (" + idevice_mode_str(d.mode) + ")");
                        handle_device_arrival_async(d.device_id, g_app.auto_open_explorer);
                    }
                }
            } else {
                g_app.known_device_ids.clear();
                for (const auto& d : g_app.devices) g_app.known_device_ids.push_back(d.device_id);
            }
        }
        return TRUE;

    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(lp);
        if (nm && nm->idFrom == IDC_TAB_MAIN && nm->code == TCN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageA(nm->hwndFrom, TCM_GETCURSEL, 0, 0));
            select_tab(sel);
        }
        return 0;
    }

    case WM_APP_HOTPLUG: {
        bool attached = (wp != 0);
        uint32_t dev_id = static_cast<uint32_t>(lp);
        refresh_device_list(false);
        if (attached && dev_id != 0) {
            if (std::find(g_app.known_device_ids.begin(), g_app.known_device_ids.end(), dev_id) == g_app.known_device_ids.end()) {
                g_app.known_device_ids.push_back(dev_id);
                append_log("Auto-Detect: Apple device #" + std::to_string(dev_id) + " connected!");
                handle_device_arrival_async(dev_id, g_app.auto_open_explorer);
            }
        } else if (!attached && dev_id != 0) {
            g_app.known_device_ids.erase(
                std::remove(g_app.known_device_ids.begin(), g_app.known_device_ids.end(), dev_id),
                g_app.known_device_ids.end());
            append_log("Auto-Detect: Apple device #" + std::to_string(dev_id) + " disconnected.");
            if (g_app.auto_notify) {
                show_tray_notification("CiderBus: Apple Device Disconnected",
                                       "Device #" + std::to_string(dev_id) + " was safely removed.");
            }
        }
        return 0;
    }

    case WM_APP_STORAGE_UPD: {
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            g_app.storage_usage     = g_app.pending_storage;
            g_app.has_storage_usage = true;
        }
        HWND hBar = GetDlgItem(hwnd, IDC_STORAGE_BAR);
        if (hBar) InvalidateRect(hBar, nullptr, TRUE);
        return 0;
    }

    case WM_APP_NOTIFY_READY: {
        std::string title, body;
        bool open_exp = false;
        {
            std::lock_guard<std::mutex> lk(g_app.ui_mu);
            title    = g_app.pending_notify_title;
            body     = g_app.pending_notify_body;
            open_exp = g_app.pending_notify_open_explorer;
        }
        if (g_app.auto_notify) {
            show_tray_notification(title, body);
            append_log("[NOTIFY] " + title + " — " + body);
        }
        if (open_exp && g_app.auto_open_explorer) {
            open_in_explorer();
        }
        return 0;
    }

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
        } else if (lp == NIN_BALLOONUSERCLICK) {
            open_in_explorer();
        } else if (lp == WM_RBUTTONUP) {
            show_tray_menu(hwnd);
        }
        return 0;

    case WM_COMMAND: {
        const int id   = LOWORD(wp);
        const int code = HIWORD(wp);

        if (id == IDC_LIST_DEVICES && code == LBN_SELCHANGE) {
            refresh_storage_bar_async();
            return 0;
        }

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
                           ? "Auto-Detect USB monitoring enabled."
                           : "Auto-Detect USB monitoring paused.");
            return 0;
        case IDC_CHK_AUTO_NOTIFY:
            g_app.auto_notify = (IsDlgButtonChecked(hwnd, IDC_CHK_AUTO_NOTIFY) == BST_CHECKED);
            save_pref_bool("AutoNotify", g_app.auto_notify);
            append_log(std::string("Plug-in Tray Notification ") + (g_app.auto_notify ? "ENABLED" : "DISABLED") +
                       " (saved to HKCU\\Software\\CiderBus\\AutoNotify).");
            return 0;
        case IDC_CHK_AUTO_EXPLORER:
            g_app.auto_open_explorer = (IsDlgButtonChecked(hwnd, IDC_CHK_AUTO_EXPLORER) == BST_CHECKED);
            save_pref_bool("AutoOpenExplorer", g_app.auto_open_explorer);
            append_log(std::string("Auto-Open Windows Explorer on plug-in ") +
                       (g_app.auto_open_explorer ? "ENABLED" : "DISABLED") +
                       " (saved to HKCU\\Software\\CiderBus\\AutoOpenExplorer).");
            return 0;
        case IDC_BTN_SIM_PLUGIN: {
            const auto* dev = get_selected_device();
            uint32_t dev_id = dev ? dev->device_id : 1u;
            append_log("Simulating USB Plug-in event for Apple Device #" + std::to_string(dev_id) + "...");
            handle_device_arrival_async(dev_id, g_app.auto_open_explorer);
            return 0;
        }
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
        /* Tab 5: iTunes Sync & Restore (v1.4.0) */
        case IDC_BTN_SYNC_MEDIA: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to sync media."); return 0; }
            std::string src = browse_file_dialog(false, "Media Files (*.mp3;*.m4a;*.aac;*.mp4;*.mov)\0*.mp3;*.m4a;*.aac;*.mp4;*.mov\0All Files (*.*)\0*.*\0");
            if (src.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Sync Media Track", [ctx, dev_id, src]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!media) { post_log(std::string("MediaSync connect failed: ") + idevice_status_str(st)); return; }
                size_t sl = src.find_last_of("\\/");
                idevice::MediaTrackInfo meta{};
                meta.title = (sl != std::string::npos) ? src.substr(sl + 1) : src;
                meta.artist = "CiderBus Sync";
                meta.album  = "Synced Library";
                idevice::MediaTrackInfo synced{};
                st = media->sync_track(src, meta, synced);
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Media synced" : "Sync failed");
                post_log("Synced Media #" + std::to_string(synced.track_id) + " -> " + synced.remote_path +
                         " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_SYNC_RINGTONE: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to sync ringtone."); return 0; }
            std::string src = browse_file_dialog(false, "iPhone Ringtones (*.m4r;*.m4a)\0*.m4r;*.m4a\0All Files (*.*)\0*.*\0");
            if (src.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Sync Ringtone", [ctx, dev_id, src]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!media) { post_log(std::string("MediaSync connect failed: ") + idevice_status_str(st)); return; }
                st = media->sync_ringtone(src, "");
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Ringtone synced" : "Failed");
                post_log("Sync Ringtone (" + src + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_SYNC_BOOK: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to sync book."); return 0; }
            std::string src = browse_file_dialog(false, "Books (*.epub;*.pdf)\0*.epub;*.pdf\0All Files (*.*)\0*.*\0");
            if (src.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Sync Book", [ctx, dev_id, src]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!media) { post_log(std::string("MediaSync connect failed: ") + idevice_status_str(st)); return; }
                st = media->sync_book(src);
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Book synced" : "Failed");
                post_log("Sync Book (" + src + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_IMPORT_PHOTOS: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to import Camera Roll."); return 0; }
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string dst_dir = std::string(tmp) + "CiderBusCameraRoll";
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Import Camera Roll", [ctx, dev_id, dst_dir]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!media) { post_log(std::string("MediaSync connect failed: ") + idevice_status_str(st)); return; }
                size_t cnt = 0;
                st = media->import_camera_roll(dst_dir, cnt, [](size_t done, size_t tot, const std::string& item) {
                    int pct = tot ? static_cast<int>((done * 100) / tot) : 100;
                    post_progress(pct, "Importing " + item);
                });
                post_progress(st == IDEVICE_OK ? 100 : 0, "Camera Roll imported");
                post_log("Imported " + std::to_string(cnt) + " Camera Roll photo(s) -> " + dst_dir +
                         " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_LIST_MEDIA: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("List Media Library", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!media) { post_log(std::string("MediaSync connect failed: ") + idevice_status_str(st)); return; }
                std::vector<idevice::MediaTrackInfo> tracks;
                std::vector<std::string> tones, books;
                media->list_tracks(tracks);
                media->list_ringtones(tones);
                media->list_books(books);
                post_progress(100, "Library loaded");
                post_log("=== iTunes Media Library: " + std::to_string(tracks.size()) + " track(s), " +
                         std::to_string(tones.size()) + " ringtone(s), " + std::to_string(books.size()) + " book(s) ===");
                for (const auto& t : tracks) {
                    post_log("  [" + t.media_type + " #" + std::to_string(t.track_id) + "] " + t.title +
                             " - " + t.artist + " (" + t.remote_path + ")");
                }
                for (const auto& r : tones) post_log("  [Ringtone] " + r);
                for (const auto& b : books) post_log("  [Book] " + b);
            });
            return 0;
        }
        case IDC_BTN_NEW_PLAYLIST: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Create Playlist", [ctx, dev_id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto media = sess ? idevice::MediaSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!media) { post_log(std::string("MediaSync connect failed: ") + idevice_status_str(st)); return; }
                std::vector<idevice::MediaTrackInfo> tracks;
                media->list_tracks(tracks);
                std::vector<uint32_t> ids;
                for (const auto& t : tracks) ids.push_back(t.track_id);
                st = media->create_playlist("CiderBus Favorites", ids);
                post_progress(100, "Playlist saved");
                post_log("Saved iTunesDB playlist 'CiderBus Favorites' (" + std::to_string(ids.size()) +
                         " tracks) -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_STORAGE_INFO:
            refresh_storage_bar_async();
            append_log("Refreshed iTunes storage capacity usage bar.");
            return 0;
        case IDC_BTN_EXP_CONTACTS:
        case IDC_BTN_EXP_CALENDARS:
        case IDC_BTN_EXP_NOTES: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for MobileSync."); return 0; }
            std::string dst;
            if (id == IDC_BTN_EXP_CONTACTS) {
                dst = browse_file_dialog(true, "vCard Contacts (*.vcf)\0*.vcf\0", "idevice_contacts.vcf");
            } else if (id == IDC_BTN_EXP_CALENDARS) {
                dst = browse_file_dialog(true, "iCalendar (*.ics)\0*.ics\0", "idevice_calendars.ics");
            } else {
                dst = browse_file_dialog(true, "JSON Notes (*.json)\0*.json\0", "idevice_notes.json");
            }
            if (dst.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("MobileSync Export", [ctx, dev_id, id, dst]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(dev_id, &st);
                auto ms = sess ? idevice::MobileSyncClient::connect(sess, 5000, &st) : nullptr;
                if (!ms) { post_log(std::string("mobilesync connect failed: ") + idevice_status_str(st)); return; }
                std::string body;
                size_t count = 0;
                if (id == IDC_BTN_EXP_CONTACTS) {
                    std::vector<idevice::ContactRecord> v;
                    st = ms->fetch_contacts(v);
                    count = v.size();
                    body = idevice::MobileSyncClient::contacts_to_vcard(v);
                } else if (id == IDC_BTN_EXP_CALENDARS) {
                    std::vector<idevice::CalendarEventRecord> v;
                    st = ms->fetch_calendars(v);
                    count = v.size();
                    body = idevice::MobileSyncClient::calendars_to_ics(v);
                } else {
                    std::vector<idevice::NoteRecord> v;
                    st = ms->fetch_notes(v);
                    count = v.size();
                    body = idevice::MobileSyncClient::notes_to_json(v);
                }
                std::vector<uint8_t> bytes(body.begin(), body.end());
                if (st == IDEVICE_OK && write_file_bytes(dst, bytes)) {
                    post_progress(100, "MobileSync export complete");
                    post_log("MobileSync exported " + std::to_string(count) + " item(s) -> " + dst);
                } else {
                    post_progress(0, "MobileSync export failed");
                    post_log("MobileSync export failed: " + std::string(idevice_status_str(st)));
                }
            });
            return 0;
        }
        case IDC_BTN_RENAME_DEV: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to rename."); return 0; }
            std::string new_name = get_ctrl_text(IDC_EDIT_DEV_NAME);
            if (new_name.empty()) { append_log("Enter a non-empty Device Name first."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Rename Device", [ctx, dev_id, new_name]() {
                auto sess = ctx->open_mux(dev_id);
                idevice_status_t st = sess ? idevice::ItunesAdminClient::rename_device(sess, new_name) : IDEVICE_ERR_IO;
                post_progress(100, "Rename complete");
                post_log("Renamed device -> \"" + new_name + "\" (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_WIFI_TOGGLE: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            g_app.wifi_sync_state = !g_app.wifi_sync_state;
            bool enable = g_app.wifi_sync_state;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Toggle Wi-Fi Sync", [ctx, dev_id, enable]() {
                auto sess = ctx->open_mux(dev_id);
                idevice_status_t st = sess ? idevice::ItunesAdminClient::set_wifi_sync(sess, enable) : IDEVICE_ERR_IO;
                post_progress(100, "Wi-Fi Sync updated");
                post_log(std::string("Wi-Fi Sync -> ") + (enable ? "ENABLED" : "DISABLED") + " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_BKP_ENCRYPT: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            g_app.backup_encrypt_state = !g_app.backup_encrypt_state;
            bool enable = g_app.backup_encrypt_state;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Backup Encryption", [ctx, dev_id, enable]() {
                auto sess = ctx->open_mux(dev_id);
                idevice_status_t st = sess ? idevice::ItunesAdminClient::set_backup_encryption(sess, enable, "ciderbus") : IDEVICE_ERR_IO;
                post_progress(100, "Backup encryption updated");
                post_log(std::string("Encrypted Local Backups -> ") + (enable ? "ENABLED" : "DISABLED") + " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_ACTIVATE_DEV: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Activate Device", [ctx, dev_id]() {
                auto sess = ctx->open_mux(dev_id);
                idevice_status_t st = sess ? idevice::ItunesAdminClient::activate_device(sess, true) : IDEVICE_ERR_IO;
                post_progress(100, "Activation complete");
                post_log(std::string("Device Activation -> ") + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_BROWSE_IPSW: {
            std::string p = browse_file_dialog(false, "Apple iOS Firmware (*.ipsw)\0*.ipsw\0All Files (*.*)\0*.*\0");
            if (!p.empty()) SetDlgItemTextA(hwnd, IDC_EDIT_IPSW_PATH, p.c_str());
            return 0;
        }
        case IDC_BTN_INSPECT_IPSW: {
            std::string p = get_ctrl_text(IDC_EDIT_IPSW_PATH);
            if (p.empty()) { append_log("Select an .ipsw file first via Browse..."); return 0; }
            idevice::IpswManifestInfo m{};
            idevice_status_t st = idevice::IpswRestoreManager::inspect_ipsw(p, m);
            if (st == IDEVICE_OK) {
                append_log("IPSW Manifest: " + m.product_type + " | iOS " + m.product_version +
                           " (" + m.build_version + ") | entries=" + std::to_string(m.entry_count) +
                           " | size=" + std::to_string(m.archive_size_bytes) + " B");
            } else {
                append_log("IPSW inspection failed: " + std::string(idevice_status_str(st)));
            }
            return 0;
        }
        case IDC_BTN_CHECK_UPDATE: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to check for iOS updates."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Check iOS Update", [ctx, dev_id]() {
                auto sess = ctx->open_mux(dev_id);
                std::string ptype = "iPhone15,2", pver = "17.5";
                if (sess) {
                    if (auto ld = idevice::LockdownClient::connect(sess)) {
                        idevice::LockdownDeviceInfo di{};
                        if (ld->get_device_info(di) == IDEVICE_OK) {
                            if (!di.product_type.empty()) ptype = di.product_type;
                            if (!di.product_version.empty()) pver = di.product_version;
                        }
                    }
                }
                auto u = idevice::IpswRestoreManager::check_for_update(ptype, pver);
                post_progress(100, "Update check complete");
                post_log("iOS Update Check (" + u.product_type + "): current=" + u.current_version +
                         " | latest=" + u.latest_version + " (" + u.latest_build + ") -> " +
                         (u.update_available ? "UPDATE AVAILABLE" : "Up to date"));
            });
            return 0;
        }
        case IDC_BTN_RESTORE_IPSW: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a device (Normal / Recovery / DFU) to update or restore."); return 0; }
            std::string ipsw = get_ctrl_text(IDC_EDIT_IPSW_PATH);
            if (ipsw.empty()) { append_log("Choose an .ipsw file via Browse... first."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("IPSW Update / Restore", [ctx, dev_id, ipsw]() {
                idevice_status_t st = idevice::IpswRestoreManager::restore_or_update(
                    ctx, dev_id, ipsw, true, [](int pct, const std::string& stage) {
                        post_progress(pct, stage);
                        post_log("[IPSW " + std::to_string(pct) + "%] " + stage);
                    });
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "IPSW Update complete" : "IPSW Restore failed");
                post_log("IPSW Update/Restore -> " + std::string(idevice_status_str(st)));
            });
            return 0;
        }
        /* Tab 6: Pro Tools (v1.5.0 All 14 Features) */
        case IDC_BTN_BAT_GRAPH: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Battery Forecast."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string hist_csv = std::string(tmp) + "ciderbus_battery_history.csv";
            run_async_task("Battery History & 80% Forecast", [ctx, dev_id, hist_csv]() {
                auto sess = ctx->open_mux(dev_id);
                if (!sess) { post_log("open_mux failed."); return; }
                idevice::BatterySnapshot snap{};
                idevice::ChargerAuditInfo chg{};
                idevice_status_t st = idevice::BatteryAnalyticsEngine::capture_snapshot(sess, snap, chg);
                if (st != IDEVICE_OK) { post_log("Battery capture failed."); return; }
                idevice::BatteryAnalyticsEngine::append_history_csv(hist_csv, snap);
                std::vector<idevice::BatterySnapshot> hist;
                idevice::BatteryAnalyticsEngine::load_history_csv(hist_csv, hist, snap.udid);
                auto fc = idevice::BatteryAnalyticsEngine::compute_forecast(hist);
                post_progress(100, "Battery forecast ready");
                std::ostringstream os;
                os << std::fixed << std::setprecision(1)
                   << "Battery Forecast (" << fc.sample_count << " sample(s)): Health=" << fc.current_health_pct
                   << "% (" << snap.max_mah << "/" << snap.design_mah << " mAh, " << snap.max_wh << " Wh) | "
                   << "Status=" << fc.status << " | Est. to 80%: ~" << fc.est_cycles_to_80pct
                   << " cycles (~" << fc.est_days_to_80pct << " days) | History: " << hist_csv;
                post_log(os.str());
            });
            return 0;
        }
        case IDC_BTN_CHARGER_AUDIT: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Charger Audit."); return 0; }
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Charger & Cable Audit", [ctx, dev_id]() {
                auto sess = ctx->open_mux(dev_id);
                idevice::BatterySnapshot snap{};
                idevice::ChargerAuditInfo chg{};
                if (!sess || idevice::BatteryAnalyticsEngine::capture_snapshot(sess, snap, chg) != IDEVICE_OK) {
                    post_log("Charger audit failed."); return;
                }
                post_progress(100, "Charger audit complete");
                std::ostringstream os;
                os << std::fixed << std::setprecision(1)
                   << "Charger Audit: " << chg.adapter_name << " [" << chg.family << "] | "
                   << chg.measured_watts << " W (" << chg.voltage_mv << " mV @ " << chg.current_ma
                   << " mA) -> " << chg.verdict;
                post_log(os.str());
            });
            return 0;
        }
        case IDC_BTN_HW_REPORT: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Hardware Report."); return 0; }
            std::string dst = browse_file_dialog(true, "HTML Report (*.html)\0*.html\0JSON (*.json)\0*.json\0", "ciderbus_hardware_report.html");
            if (dst.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Hardware Inspection Report", [ctx, dev_id, dst]() {
                auto sess = ctx->open_mux(dev_id);
                if (!sess) return;
                idevice::HardwareInspectionReport rep{};
                idevice_status_t st = idevice::BatteryAnalyticsEngine::generate_inspection_report(sess, "", rep);
                if (st != IDEVICE_OK) { post_log("Report generation failed."); return; }
                bool is_json = (dst.size() > 5 && dst.substr(dst.size() - 5) == ".json");
                std::string body = is_json ? idevice::BatteryAnalyticsEngine::report_to_json(rep)
                                           : idevice::BatteryAnalyticsEngine::report_to_html(rep);
                std::vector<uint8_t> bytes(body.begin(), body.end());
                if (write_file_bytes(dst, bytes)) {
                    post_progress(100, "Hardware report saved");
                    post_log("Exported Hardware & Authenticity Report -> " + dst);
                }
            });
            return 0;
        }
        case IDC_BTN_MOUNT_DRIVE: {
            if (g_app.webdav && g_app.webdav->is_running()) {
                idevice::AfcWebDavServer::unmount_drive_letter('I');
                g_app.webdav->stop();
                g_app.webdav.reset();
                SetDlgItemTextA(hwnd, IDC_BTN_MOUNT_DRIVE, "Mount I: Drive");
                append_log("Unmounted Virtual Drive I: and stopped AFC WebDAV loopback server.");
                return 0;
            }
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device to mount Virtual Drive I:."); return 0; }
            auto sess = g_app.ctx->open_mux(dev->device_id);
            if (!sess) { append_log("open_mux failed."); return 0; }
            auto srv = std::make_unique<idevice::AfcWebDavServer>(sess);
            if (!srv->start(0)) { append_log("Failed to start AFC WebDAV server."); return 0; }
            uint16_t port = srv->bound_port();
            std::string url = srv->base_url();
            g_app.webdav = std::move(srv);
            SetDlgItemTextA(hwnd, IDC_BTN_MOUNT_DRIVE, "Unmount I:");
            idevice_status_t mst = idevice::AfcWebDavServer::mount_drive_letter('I', port);
            append_log("AFC WebDAV Virtual Drive active at " + url + " (net use I: -> " + idevice_status_str(mst) + ")");
            return 0;
        }
        case IDC_BTN_LIVE_MIRROR: {
            if (g_app.mirror && g_app.mirror->is_running()) {
                uint64_t frames = g_app.mirror->frames_captured();
                g_app.mirror->stop();
                g_app.mirror.reset();
                SetDlgItemTextA(hwnd, IDC_BTN_LIVE_MIRROR, "Live Mirror / AVI");
                append_log("Stopped Live Screen Mirroring (" + std::to_string(frames) + " frames captured).");
                return 0;
            }
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Live Screen Mirroring."); return 0; }
            auto sess = g_app.ctx->open_mux(dev->device_id);
            if (!sess) return 0;
            auto mir = std::make_unique<idevice::ScreenMirrorSession>(sess);
            if (mir->start([](const idevice::MirrorFrame& f) {
                    if (f.frame_index == 1 || (f.frame_index % 10) == 0) {
                        post_log("[MIRROR] Frame #" + std::to_string(f.frame_index) + " (" +
                                 std::to_string(f.png_bytes.size()) + " B PNG)");
                    }
                }, 400)) {
                g_app.mirror = std::move(mir);
                SetDlgItemTextA(hwnd, IDC_BTN_LIVE_MIRROR, "Stop Mirror");
                append_log("Started Live Screen Mirroring stream over screenshotr.");
            }
            return 0;
        }
        case IDC_CHK_HEIC_CONV:
            g_app.auto_convert_heic = (IsDlgButtonChecked(hwnd, IDC_CHK_HEIC_CONV) == BST_CHECKED);
            save_pref_bool("AutoConvertHeic", g_app.auto_convert_heic);
            append_log(std::string("Explorer Shell Auto-Convert HEIC->JPG & MOV->MP4 ") +
                       (g_app.auto_convert_heic ? "ENABLED" : "DISABLED") + ".");
            return 0;
        case IDC_BTN_CONV_HEIC: {
            std::string src = browse_file_dialog(false, "iOS Media (*.heic;*.heif;*.mov)\0*.heic;*.heif;*.mov\0All Files (*.*)\0*.*\0");
            if (src.empty()) return 0;
            bool is_mov = (src.size() > 4 && (src.substr(src.size() - 4) == ".mov" || src.substr(src.size() - 4) == ".MOV"));
            std::string dst = src + (is_mov ? ".mp4" : ".jpg");
            idevice_status_t st = is_mov ? idevice::MediaTranscoder::convert_mov_file(src, dst)
                                         : idevice::MediaTranscoder::convert_heic_file(src, dst);
            append_log(std::string(is_mov ? "MOV->MP4" : "HEIC->JPG") + " (" + src + " -> " + dst + "): " + idevice_status_str(st));
            return 0;
        }
        case IDC_BTN_RING_MAKER: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Ringtone Maker."); return 0; }
            std::string src = browse_file_dialog(false, "Audio (*.wav;*.mp3;*.m4a)\0*.wav;*.mp3;*.m4a\0All Files (*.*)\0*.*\0");
            if (src.empty()) return 0;
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Ringtone Maker (.m4r)", [ctx, dev_id, src]() {
                auto sess = ctx->open_mux(dev_id);
                if (!sess) return;
                idevice::RingtoneBuildOptions opts{};
                opts.start_sec = 0.0; opts.duration_sec = 30.0; opts.fade_in_sec = 0.5; opts.fade_out_sec = 1.0;
                opts.title = "CiderBusCustom";
                idevice::RingtoneBuildResult res{};
                idevice_status_t st = idevice::RingtoneMaker::create_and_push(sess, src, opts, res);
                post_progress(st == IDEVICE_OK ? 100 : 0, st == IDEVICE_OK ? "Ringtone synced" : "Failed");
                post_log("Ringtone Maker (" + std::to_string(res.output_bytes) + " B .m4r, trimmed=" +
                         (res.pcm_trimmed ? "PCM+Fade" : "Container") + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_REV_TETHER: {
            if (g_app.tether && g_app.tether->status().reverse_bridge_up) {
                auto st = g_app.tether->status();
                g_app.tether->stop();
                g_app.tether.reset();
                SetDlgItemTextA(hwnd, IDC_BTN_REV_TETHER, "Reverse Tether");
                append_log("Stopped Reverse-Tether Bridge (served " + std::to_string(st.connections_served) +
                           " conn(s), TX=" + std::to_string(st.bytes_tx) + " B, RX=" + std::to_string(st.bytes_rx) + " B).");
                return 0;
            }
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode device for Reverse Tethering."); return 0; }
            auto sess = g_app.ctx->open_mux(dev->device_id);
            if (!sess) return 0;
            auto tb = std::make_unique<idevice::TetherBridge>(sess);
            if (tb->start_reverse_bridge(0, 8080)) {
                auto st = tb->status();
                g_app.tether = std::move(tb);
                SetDlgItemTextA(hwnd, IDC_BTN_REV_TETHER, "Stop Tether");
                append_log("Reverse-Tethering Proxy Bridge active on 127.0.0.1:" + std::to_string(st.bridge_local_port) +
                           " -> USB device:8080 (" + st.interface_hint + ")");
            }
            return 0;
        }
        case IDC_BTN_SELF_UPDATE: {
            run_async_task("Check CiderBus Updates", []() {
                auto u = idevice::SelfUpdater::check_github_updates(idevice::SelfUpdater::kCurrentVersion, false);
                post_progress(100, "Update check complete");
                post_log("CiderBus Self-Updater: current=v" + u.current_version + " | latest=" + u.latest_version +
                         " (" + (u.update_available ? "UPDATE AVAILABLE" : "Up to date") + ") -> " + u.release_url);
            });
            return 0;
        }
        case IDC_BTN_VAULT_SMS: {
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string bkp_dir = std::string(tmp) + "CiderBusBackups\\00008110-001A2B3C4D5E6F7A";
            std::string dst = browse_file_dialog(true, "SMS HTML Archive (*.html)\0*.html\0CSV (*.csv)\0*.csv\0", "ciderbus_sms_export.html");
            if (dst.empty()) return 0;
            idevice::BackupArtifacts art{};
            idevice_status_t st = idevice::BackupVault::extract_artifacts(bkp_dir, "ciderbus", art);
            if (st != IDEVICE_OK) {
                append_log("No local backup found at " + bkp_dir + " — run 'Backup Device Now' on Tab 4 first.");
                return 0;
            }
            bool is_csv = (dst.size() > 4 && dst.substr(dst.size() - 4) == ".csv");
            std::string body = is_csv ? idevice::BackupVault::sms_to_csv(art.messages)
                                      : idevice::BackupVault::sms_to_html(art.messages);
            std::vector<uint8_t> bytes(body.begin(), body.end());
            write_file_bytes(dst, bytes);
            append_log("BackupVault extracted " + std::to_string(art.messages.size()) + " SMS/iMessage(s), " +
                       std::to_string(art.calls.size()) + " call(s), " + std::to_string(art.bookmarks.size()) +
                       " Safari bookmark(s) -> " + dst);
            return 0;
        }
        case IDC_BTN_VAULT_ENCRYPT: {
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string bkp_dir = std::string(tmp) + "CiderBusBackups\\00008110-001A2B3C4D5E6F7A";
            idevice_status_t st = idevice::BackupVault::encrypt_backup_directory(bkp_dir, "ciderbus");
            append_log("BackupVault PBKDF2-HMAC-SHA256 + AES-256-CTR encrypt (" + bkp_dir + ") -> " + idevice_status_str(st));
            return 0;
        }
        case IDC_BTN_AUTO_BKP: {
            if (g_app.auto_backup && g_app.auto_backup->is_running()) {
                g_app.auto_backup->stop();
                g_app.auto_backup.reset();
                SetDlgItemTextA(hwnd, IDC_BTN_AUTO_BKP, "Auto-Backup Watch");
                append_log("Stopped Scheduled Auto-Backup Scheduler.");
                return 0;
            }
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            idevice::AutoBackupConfig cfg{};
            cfg.backup_root_dir   = std::string(tmp) + "CiderBusAutoBackups";
            cfg.interval_sec      = 1800;
            cfg.keep_last_n       = 5;
            cfg.include_wifi_mdns = true;
            auto sched = std::make_unique<idevice::AutoBackupScheduler>(g_app.ctx, cfg);
            sched->start([](const std::string& udid, idevice_status_t st, const idevice::BackupSummary& sum) {
                post_log("[AUTO-BACKUP] " + udid + ": " + std::to_string(sum.file_count) +
                         " files -> " + idevice_status_str(st));
            });
            g_app.auto_backup = std::move(sched);
            SetDlgItemTextA(hwnd, IDC_BTN_AUTO_BKP, "Stop Auto-Backup");
            append_log("Started Auto-Backup Scheduler (USB + Wi-Fi mDNS, keep last 5 snapshots).");
            return 0;
        }
        case IDC_BTN_MIGRATE_DEV: {
            const auto* dev = get_selected_device();
            if (!dev || dev->mode != IDEVICE_MODE_NORMAL) { append_log("Select a Normal-mode source device to migrate."); return 0; }
            uint32_t src_id = dev->device_id;
            uint32_t dst_id = src_id;
            for (const auto& d : g_app.devices) {
                if (d.mode == IDEVICE_MODE_NORMAL && d.device_id != src_id) { dst_id = d.device_id; break; }
            }
            auto ctx = g_app.ctx;
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string stage = std::string(tmp) + "CiderBusMigration";
            run_async_task("Device-to-Device Migration", [ctx, src_id, dst_id, stage]() {
                idevice::MigrationOptions opts{};
                opts.staging_dir = stage;
                idevice::MigrationSummary sum{};
                idevice_status_t st = idevice::DeviceMigrationEngine::migrate_device(
                    ctx, src_id, dst_id, opts, sum, [](int pct, const std::string& stage_msg) {
                        post_progress(pct, stage_msg);
                    });
                post_log("Migration [" + std::to_string(src_id) + " -> " + std::to_string(dst_id) + "]: " +
                         std::to_string(sum.tracks_copied) + " tracks, " + std::to_string(sum.ringtones_copied) +
                         " ringtones, " + std::to_string(sum.photos_copied) + " photos, " +
                         std::to_string(sum.backup_files) + " backup files (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_FLEET_AUDIT:
        case IDC_BTN_FLEET_SHOTS:
        case IDC_BTN_FLEET_CRASHES: {
            std::vector<uint32_t> ids;
            for (const auto& d : g_app.devices) {
                if (d.mode == IDEVICE_MODE_NORMAL) ids.push_back(d.device_id);
            }
            if (ids.empty()) { append_log("No Normal-mode devices connected for Batch Fleet op."); return 0; }
            auto ctx = g_app.ctx;
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string out_dir = std::string(tmp) + "CiderBusFleet";
            idevice::FleetOpKind op = (id == IDC_BTN_FLEET_AUDIT) ? idevice::FleetOpKind::BatteryAudit
                : ((id == IDC_BTN_FLEET_SHOTS) ? idevice::FleetOpKind::CaptureScreenshot : idevice::FleetOpKind::ExportCrashZip);
            run_async_task("Batch Fleet Op", [ctx, ids, op, out_dir]() {
                auto res = idevice::FleetManager::run_batch(ctx, ids, op, "", out_dir);
                post_progress(100, "Batch fleet complete");
                post_log("=== Batch Fleet (" + std::to_string(res.size()) + " device(s)) ===");
                for (const auto& r : res) {
                    post_log("  Device #" + std::to_string(r.device_id) + " [" + idevice_status_str(r.status) + "] " + r.detail);
                }
            });
            return 0;
        }
        case IDC_BTN_SAVE_SHSH2: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a device to save SHSH2 blob."); return 0; }
            char tmp[MAX_PATH] = {};
            GetTempPathA(MAX_PATH, tmp);
            std::string out_dir = std::string(tmp) + "CiderBusSHSH2";
            auto ctx = g_app.ctx;
            uint32_t dev_id = dev->device_id;
            run_async_task("Save SHSH2 Blob", [ctx, dev_id, out_dir]() {
                idevice::Shsh2BlobResult res{};
                idevice_status_t st = idevice::FirmwareCatalogClient::save_shsh2_blob(ctx, dev_id, out_dir, res);
                post_progress(st == IDEVICE_OK ? 100 : 0, "SHSH2 saved");
                post_log("Saved SHSH2 (" + res.product_type + " iOS " + res.ios_version + " / ECID " + res.ecid_hex +
                         ") -> " + res.saved_path + " (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_IPSW_CATALOG: {
            auto entries = idevice::FirmwareCatalogClient::lookup_signed_firmwares("iPhone15,2");
            append_log("=== IPSW Firmware Catalog (iPhone15,2) ===");
            for (const auto& e : entries) {
                append_log("  iOS " + e.version + " (" + e.build_id + ") [" + (e.signed_by_apple ? "SIGNED" : "UNSIGNED") + "] " + e.url);
            }
            return 0;
        }
        case IDC_BTN_IPSW_VERIFY: {
            std::string p = browse_file_dialog(false, "Apple IPSW (*.ipsw)\0*.ipsw\0All Files (*.*)\0*.*\0");
            if (p.empty()) return 0;
            std::string hex;
            idevice_status_t st = idevice::sha256_file_hex(p, hex);
            append_log(st == IDEVICE_OK ? ("SHA-256 (" + p + ") = " + hex) : "Failed to hash file.");
            return 0;
        }
        /* Tab 7: 3u Toolbox (v1.6.0 All 13 3uTools Features) */
        case IDC_BTN_3U_VERIFY: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device for Verification Report."); return 0; }
            std::string save = browse_file_dialog(true, "HTML Report (*.html)\0*.html\0JSON (*.json)\0*.json\0", "ciderbus_verification.html");
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Verification Report", [ctx, id, save]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(id, &st);
                idevice::DeviceVerificationReport rep{};
                if (sess) st = idevice::VerificationEngine::run_verification(sess, rep);
                if (st == IDEVICE_OK) {
                    if (!save.empty()) {
                        bool is_js = (save.size() >= 5 && save.substr(save.size() - 5) == ".json");
                        std::ofstream f(save, std::ios::binary | std::ios::trunc);
                        f << (is_js ? idevice::VerificationEngine::verification_to_json(rep)
                                    : idevice::VerificationEngine::verification_to_html(rep));
                    }
                    post_progress(100, "Verification complete");
                    post_log("=== Verification Scorecard: " + std::to_string(rep.score) + "/100 (" + rep.verdict + ") ===");
                    post_log("  " + rep.sales_channel + " | " + rep.region_country + " | Factory: " + rep.factory_origin);
                } else {
                    post_log("Verification failed: " + std::string(idevice_status_str(st)));
                }
            });
            return 0;
        }
        case IDC_BTN_3U_HW_QC: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device for Hardware QC."); return 0; }
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Hardware QC Check", [ctx, id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(id, &st);
                idevice::HardwareQcReport qc{};
                if (sess) st = idevice::VerificationEngine::run_hardware_qc(sess, qc);
                if (st == IDEVICE_OK) {
                    post_progress(100, "Hardware QC complete");
                    post_log("=== Hardware QC: " + std::string(qc.overall_pass ? "PASS" : "FAIL") + " (" +
                             std::to_string(qc.passed_count) + " pass / " + std::to_string(qc.failed_count) + " fail) ===");
                    for (const auto& c : qc.checks) {
                        post_log("  [" + std::string(c.passed ? "PASS" : "FAIL") + "] " + c.subsystem + ": " + c.reading);
                    }
                } else {
                    post_log("Hardware QC failed: " + std::string(idevice_status_str(st)));
                }
            });
            return 0;
        }
        case IDC_BTN_3U_ICONS: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device for SpringBoard Icon Manager."); return 0; }
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("SpringBoard Icons", [ctx, id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(id, &st);
                auto sb = sess ? idevice::SpringBoardClient::connect(sess, 5000, &st) : nullptr;
                if (sb) {
                    idevice::SpringBoardLayout lay{};
                    st = sb->get_icon_state(lay);
                    if (st == IDEVICE_OK) {
                        idevice::SpringBoardClient::auto_group_into_folders(lay);
                        st = sb->set_icon_state(lay);
                        post_progress(100, "Icons grouped");
                        post_log("SpringBoard Icons auto-grouped into folders (dock=" + std::to_string(lay.dock.size()) +
                                 ", pages=" + std::to_string(lay.pages.size()) + ") -> " + idevice_status_str(st));
                    }
                }
                if (st != IDEVICE_OK) post_log("SpringBoard failed: " + std::string(idevice_status_str(st)));
            });
            return 0;
        }
        case IDC_BTN_3U_ASSISTIVE: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to toggle AssistiveTouch."); return 0; }
            g_app.assistive_touch_state = !g_app.assistive_touch_state;
            bool target = g_app.assistive_touch_state;
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Toggle AssistiveTouch", [ctx, id, target]() {
                auto sess = ctx->open_mux(id);
                idevice_status_t st = sess ? idevice::AccessibilityClient::set_feature(sess, "AssistiveTouch", target) : IDEVICE_ERR_IO;
                post_progress(100, "Accessibility updated");
                post_log("Accessibility AssistiveTouch=" + std::string(target ? "ON" : "OFF") + " -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_3U_CLEAN_JUNK: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to clean junk cache."); return 0; }
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Clean Junk Cache", [ctx, id]() {
                auto sess = ctx->open_mux(id);
                idevice::JunkCleanReport rep{};
                idevice_status_t st = sess ? idevice::JunkCleaner::scan_or_clean(sess, true, rep) : IDEVICE_ERR_IO;
                post_progress(100, "Junk cleaned");
                post_log("Junk Cleaner: removed " + std::to_string(rep.files_removed) + "/" +
                         std::to_string(rep.files_found) + " files, freed " + std::to_string(rep.bytes_freed) +
                         " B (" + idevice_status_str(st) + ")");
            });
            return 0;
        }
        case IDC_BTN_3U_REBOOT:
        case IDC_BTN_3U_SHUTDOWN: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device for power control."); return 0; }
            bool do_reboot = (LOWORD(wp) == IDC_BTN_3U_REBOOT);
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task(do_reboot ? "Reboot Device" : "Shutdown Device", [ctx, id, do_reboot]() {
                auto sess = ctx->open_mux(id);
                idevice_status_t st = !sess ? IDEVICE_ERR_IO
                    : (do_reboot ? idevice::DeviceMaintenanceClient::reboot(sess)
                                 : idevice::DeviceMaintenanceClient::shutdown(sess));
                post_progress(100, "Power command sent");
                post_log(std::string(do_reboot ? "Reboot" : "Shutdown") + " -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_3U_BATCH_ACT: {
            auto ctx = g_app.ctx;
            std::vector<uint32_t> ids;
            for (const auto& d : g_app.devices) if (d.mode == IDEVICE_MODE_NORMAL) ids.push_back(d.device_id);
            run_async_task("Batch Activate + Skip Setup", [ctx, ids]() {
                auto res = idevice::DeviceMaintenanceClient::batch_activate(ctx, ids, true);
                post_progress(100, "Batch Activate complete");
                for (const auto& r : res) post_log("  Device #" + std::to_string(r.device_id) + ": " + r.detail);
            });
            return 0;
        }
        case IDC_BTN_3U_ERASE_ALL: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to erase."); return 0; }
            if (MessageBoxA(hwnd, "Erase ALL data and settings on this device without upgrading iOS?\nThis cannot be undone.",
                            "CiderBus Erase All Data", MB_YESNO | MB_ICONWARNING) != IDYES) return 0;
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Erase All Data", [ctx, id]() {
                auto sess = ctx->open_mux(id);
                idevice_status_t st = sess ? idevice::DeviceMaintenanceClient::erase_all_data(sess, "ERASE") : IDEVICE_ERR_IO;
                post_progress(100, "Erase command sent");
                post_log("Erase All Data (no iOS upgrade) -> " + std::string(idevice_status_str(st)));
            });
            return 0;
        }
        case IDC_BTN_3U_RESCUE: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a device for Bootloop / DFU Rescue."); return 0; }
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Bootloop / DFU Rescue", [ctx, id]() {
                idevice::RescueDiagnosis d{};
                idevice_status_t st = idevice::SmartFlashEngine::rescue_device(ctx, id, true, d);
                post_progress(100, "Rescue diagnosis ready");
                post_log("=== Rescue [" + d.detected_mode + "] (" + idevice_status_str(st) + ") === " + d.recommendation);
                for (const auto& s : d.dfu_steps) post_log("  " + s);
            });
            return 0;
        }
        case IDC_BTN_3U_SMART_FLASH: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a device to Smart Flash."); return 0; }
            std::string ipsw = browse_file_dialog(false, "Apple IPSW (*.ipsw)\0*.ipsw\0All Files (*.*)\0*.*\0");
            if (ipsw.empty()) return 0;
            int ans = MessageBoxA(hwnd, "YES = Retain User Data (Update)\nNO = Quick Flash (Clean Wipe)",
                                  "CiderBus Smart Flash Mode", MB_YESNOCANCEL | MB_ICONQUESTION);
            if (ans == IDCANCEL) return 0;
            auto mode = (ans == IDYES) ? idevice::SmartFlashMode::RetainUserData : idevice::SmartFlashMode::QuickFlash;
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Smart Flash IPSW", [ctx, id, ipsw, mode]() {
                idevice_status_t st = idevice::SmartFlashEngine::flash_device(ctx, id, ipsw, mode,
                    [](int pct, const std::string& stage) { post_progress(pct, stage); });
                post_log("Smart Flash (" + std::string(idevice::SmartFlashEngine::mode_name(mode)) + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_3U_GPX_ROUTE: {
            if (g_app.gpx_sim && g_app.gpx_sim->is_running()) {
                g_app.gpx_sim->stop();
                SetDlgItemTextA(hwnd, IDC_BTN_3U_GPX_ROUTE, "GPX Route Sim...");
                append_log("GPX Virtual Location route playback stopped.");
                return 0;
            }
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device for GPX Route Simulation."); return 0; }
            std::string gpx = browse_file_dialog(false, "GPX Route (*.gpx)\0*.gpx\0All Files (*.*)\0*.*\0");
            std::vector<idevice::GpxWaypoint> pts;
            if (!gpx.empty()) (void)idevice::GpxRouteSimulator::load_gpx_file(gpx, pts);
            if (pts.empty()) pts = idevice::GpxRouteSimulator::favorite_presets();
            auto sess = g_app.ctx->open_mux(dev->device_id);
            if (!sess) { append_log("Failed to open USBMux session for GPX Simulator."); return 0; }
            g_app.gpx_sim = std::make_unique<idevice::GpxRouteSimulator>(sess);
            if (g_app.gpx_sim->start_route(pts, 15.0, true, 500)) {
                SetDlgItemTextA(hwnd, IDC_BTN_3U_GPX_ROUTE, "Stop GPX Sim");
                append_log("GPX Route Simulator started (" + std::to_string(pts.size()) + " waypoints at 15 km/h).");
            }
            return 0;
        }
        case IDC_BTN_3U_IPCC: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to install Carrier Bundle (.ipcc)."); return 0; }
            std::string p = browse_file_dialog(false, "Carrier Bundle (*.ipcc)\0*.ipcc\0All Files (*.*)\0*.*\0");
            if (p.empty()) return 0;
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Install Carrier .ipcc", [ctx, id, p]() {
                auto sess = ctx->open_mux(id);
                idevice::CarrierBundleInfo info{};
                idevice_status_t st = sess ? idevice::CarrierBundleClient::install_ipcc(sess, p, &info) : IDEVICE_ERR_IO;
                post_progress(100, "Carrier bundle updated");
                post_log("Carrier Bundle (" + info.carrier_name + " v" + info.bundle_version + ") -> " + idevice_status_str(st));
            });
            return 0;
        }
        case IDC_BTN_3U_OTA_BLOCK: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to install 90-day OTA Deferral profile."); return 0; }
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Install OTA Blocker", [ctx, id]() {
                auto sess = ctx->open_mux(id);
                idevice_status_t st = sess ? idevice::OtaBlockerClient::install_ota_blocker(sess, 90) : IDEVICE_ERR_IO;
                post_progress(100, "OTA Deferral installed");
                post_log("Stop iOS OTA Updates (90-day deferral profile) -> " + std::string(idevice_status_str(st)));
            });
            return 0;
        }
        case IDC_BTN_3U_DEDUPE_VCF: {
            std::string in_v = browse_file_dialog(false, "vCard Contacts (*.vcf)\0*.vcf\0All Files (*.*)\0*.*\0");
            if (in_v.empty()) return 0;
            std::string out_v = browse_file_dialog(true, "Merged vCard (*.vcf)\0*.vcf\0", "contacts_deduped.vcf");
            if (out_v.empty()) return 0;
            idevice::ContactDedupeStats stats{};
            idevice_status_t st = idevice::DataOptimizer::deduplicate_vcards(in_v, out_v, stats);
            append_log("Contact Deduplicator: " + std::to_string(stats.input_contacts) + " -> " +
                       std::to_string(stats.unique_contacts) + " unique (" + std::to_string(stats.duplicates_merged) +
                       " merged) [" + idevice_status_str(st) + "]");
            return 0;
        }
        case IDC_BTN_3U_AUDIOBOOK: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to sync .m4b audiobook."); return 0; }
            std::string p = browse_file_dialog(false, "Audiobook (*.m4b)\0*.m4b\0All Files (*.*)\0*.*\0");
            if (p.empty()) return 0;
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Sync Audiobook .m4b", [ctx, id, p]() {
                auto sess = ctx->open_mux(id);
                idevice_status_t st = sess ? idevice::DataOptimizer::sync_audiobook_m4b(sess, p) : IDEVICE_ERR_IO;
                post_progress(100, "Audiobook synced");
                post_log("Audiobook .m4b sync -> " + std::string(idevice_status_str(st)));
            });
            return 0;
        }
        case IDC_BTN_3U_COMPRESS: {
            std::string src_f = browse_file_dialog(false, "Pick any photo in source folder\0*.jpg;*.jpeg;*.heic\0All Files (*.*)\0*.*\0");
            if (src_f.empty()) return 0;
            auto slash = src_f.find_last_of("/\\");
            std::string src_dir = (slash == std::string::npos) ? "." : src_f.substr(0, slash);
            std::string out_dir = src_dir + "\\CiderBus_Compressed";
            std::string bak_dir = src_dir + "\\CiderBus_Originals";
            idevice::PhotoCompressStats stats{};
            idevice_status_t st = idevice::DataOptimizer::compress_photo_batch(src_dir, out_dir, bak_dir, stats);
            append_log("Photo Compressor: " + std::to_string(stats.photos_processed) + " photos, saved " +
                       std::to_string(stats.bytes_saved) + " B -> " + out_dir + " (" + idevice_status_str(st) + ")");
            return 0;
        }
        case IDC_BTN_3U_AFC2_ROOT: {
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to browse AFC2 Root (/)."); return 0; }
            auto ctx = g_app.ctx; uint32_t id = dev->device_id;
            run_async_task("Browse AFC2 Root", [ctx, id]() {
                idevice_status_t st = IDEVICE_OK;
                auto sess = ctx->open_mux(id, &st);
                auto afc2 = sess ? idevice::RootAndSshTools::connect_afc2(sess, 5000, &st) : nullptr;
                if (!afc2) {
                    post_log("AFC2 Root (/) unavailable (device not jailbroken with afc2): " + std::string(idevice_status_str(st)));
                    return;
                }
                std::vector<std::string> entries;
                st = afc2->read_directory("/", entries);
                post_progress(100, "AFC2 listed");
                std::string joined;
                for (const auto& e : entries) joined += e + "  ";
                post_log("AFC2 Root (/): " + joined);
            });
            return 0;
        }
        case IDC_BTN_3U_SSH_TUNNEL: {
            if (g_app.ssh_tunnel && g_app.ssh_tunnel->is_running()) {
                g_app.ssh_tunnel->stop();
                SetDlgItemTextA(hwnd, IDC_BTN_3U_SSH_TUNNEL, "SSH Tunnel (:2222)");
                append_log("USB SSH Tunnel stopped.");
                return 0;
            }
            const auto* dev = get_selected_device();
            if (!dev) { append_log("Select a Normal-mode device to start USB SSH Tunnel."); return 0; }
            auto sess = g_app.ctx->open_mux(dev->device_id);
            if (!sess) { append_log("Failed to open USBMux session for SSH tunnel."); return 0; }
            g_app.ssh_tunnel = std::make_unique<idevice::UsbSshTunnel>(sess, 22);
            if (g_app.ssh_tunnel->start(2222)) {
                SetDlgItemTextA(hwnd, IDC_BTN_3U_SSH_TUNNEL, "Stop SSH Tunnel");
                append_log("USB SSH Tunnel active -> Run: " + g_app.ssh_tunnel->ssh_command());
            } else {
                append_log("Failed to bind USB SSH Tunnel on port 2222.");
            }
            return 0;
        }
        case IDC_BTN_3U_IPA_RESIGN: {
            std::string in_ipa = browse_file_dialog(false, "iOS App (*.ipa)\0*.ipa\0All Files (*.*)\0*.*\0");
            if (in_ipa.empty()) return 0;
            std::string prov = browse_file_dialog(false, "Mobile Provision (*.mobileprovision)\0*.mobileprovision\0All Files (*.*)\0*.*\0");
            std::string out_ipa = browse_file_dialog(true, "Signed IPA (*.ipa)\0*.ipa\0", "resigned_app.ipa");
            if (out_ipa.empty()) return 0;
            idevice::IpaResignOptions opts;
            opts.input_ipa_path       = in_ipa;
            opts.output_ipa_path      = out_ipa;
            opts.mobileprovision_path = prov;
            idevice::IpaResignResult res{};
            idevice_status_t st = idevice::IpaResigner::resign_ipa(opts, res);
            append_log("Local IPA Re-Signer -> " + res.output_ipa_path + " (sealed " + std::to_string(res.files_sealed) +
                       " files, " + std::to_string(res.output_bytes) + " B, " + idevice_status_str(st) + ")");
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
        if (g_app.gpx_sim) g_app.gpx_sim->stop();
        if (g_app.ssh_tunnel) g_app.ssh_tunnel->stop();
        if (g_app.mirror) g_app.mirror->stop();
        if (g_app.auto_backup) g_app.auto_backup->stop();
        if (g_app.tether) g_app.tether->stop();
        if (g_app.webdav) {
            idevice::AfcWebDavServer::unmount_drive_letter('I');
            g_app.webdav->stop();
        }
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
        if (std::strstr(lpCmdLine, "--tray") != nullptr) g_app.start_in_tray = true;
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
        "CiderBus v1.6.0 - Apple Mobile Device Driver, Pro Tools & 3u Toolbox",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 848, 720,
        nullptr, nullptr, hInst, nullptr);

    if (!hwnd) return 1;

    ShowWindow(hwnd, g_app.start_in_tray ? SW_HIDE : nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageA(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    return static_cast<int>(msg.wParam);
}
