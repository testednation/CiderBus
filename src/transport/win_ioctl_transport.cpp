/**
 * @file win_ioctl_transport.cpp
 * @brief Windows zero-conflict USB transport supporting CiderBus usbaapl_oss.sys,
 *        Apple stock usbaapl.sys/usbaapl64.sys, and runtime-loaded WinUSB.
 */

#include "win_ioctl_transport.hpp"

#include "idevice/idevice_ioctl.h"
#include "idevice/idevice_usb_ids.h"

#include <cstdio>
#include <sstream>

namespace idevice {

namespace {

std::string json_esc_drv(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

} // namespace

std::string driver_diagnostics_to_json(const std::vector<WindowsDriverDiagnostic>& diags) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < diags.size(); ++i) {
        const auto& d = diags[i];
        os << "  {\"device_path\":\"" << json_esc_drv(d.device_path)
           << "\",\"vid_pid\":\"" << json_esc_drv(d.vid_pid)
           << "\",\"backend\":\"" << json_esc_drv(d.backend)
           << "\",\"service\":\"" << json_esc_drv(d.service_name)
           << "\",\"status\":\"" << json_esc_drv(d.status)
           << "\",\"recommendation\":\"" << json_esc_drv(d.recommendation) << "\"}";
        if (i + 1 < diags.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

} // namespace idevice

#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <algorithm>
#include <cstring>
#include <functional>

#ifdef _MSC_VER
#pragma comment(lib, "setupapi.lib")
#endif

namespace idevice {

namespace {

/* CiderBus usbaapl_oss.sys interfaces */
DEFINE_GUID(kGuidAppleUsbmux,
    0xF0B32BE3, 0x6678, 0x4879, 0x92, 0x30, 0x0E, 0x38, 0x58, 0xA8, 0xB3, 0xC5);

DEFINE_GUID(kGuidAppleDfuRec,
    0xED82A167, 0xD61A, 0x4AF6, 0x9A, 0xB6, 0x11, 0xE5, 0x22, 0x36, 0xC5, 0x76);

/* Apple stock usbaapl.sys / usbaapl64.sys legacy & modern interfaces */
DEFINE_GUID(kGuidAppleStockLegacy,
    0xB8085869, 0xFEB9, 0x404B, 0x8C, 0xB1, 0x1E, 0x5C, 0x14, 0xFA, 0x8C, 0x54);

/* Standard USB Device Interface GUID (catches WinUSB / Zadig / stock Apple USB) */
DEFINE_GUID(kGuidDevInterfaceUsbDevice,
    0xA5DCBF10, 0x6530, 0x11D2, 0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED);

uint32_t hash_device_path(const std::wstring& path) {
    uint32_t h = 2166136261u;
    for (wchar_t ch : path) {
        h ^= static_cast<uint32_t>(ch);
        h *= 16777619u;
    }
    return h ? h : 1u;
}

std::string narrow_ascii(const std::wstring& ws) {
    std::string out;
    out.reserve(ws.size());
    for (wchar_t ch : ws) out.push_back(ch < 128 ? static_cast<char>(ch) : '?');
    return out;
}

bool parse_vid_pid_from_path(const std::string& lower_path, uint16_t& vid, uint16_t& pid) {
    auto pos_v = lower_path.find("vid_");
    auto pos_p = lower_path.find("pid_");
    if (pos_v == std::string::npos || pos_p == std::string::npos) return false;
    unsigned int v = 0, p = 0;
    if (std::sscanf(lower_path.c_str() + pos_v + 4, "%4x", &v) != 1) return false;
    if (std::sscanf(lower_path.c_str() + pos_p + 4, "%4x", &p) != 1) return false;
    vid = static_cast<uint16_t>(v);
    pid = static_cast<uint16_t>(p);
    return true;
}

std::string to_lower_copy(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

idevice_status_t map_win32_error(DWORD err) {
    switch (err) {
    case ERROR_SUCCESS:              return IDEVICE_OK;
    case ERROR_INVALID_PARAMETER:    return IDEVICE_ERR_INVALID_ARG;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_DEVICE_NOT_CONNECTED: return IDEVICE_ERR_NOT_FOUND;
    case ERROR_SEM_TIMEOUT:
    case WAIT_TIMEOUT:               return IDEVICE_ERR_TIMEOUT;
    case ERROR_BUSY:                 return IDEVICE_ERR_BUSY;
    default:                         return IDEVICE_ERR_IO;
    }
}

struct EnumeratedInterface {
    std::wstring path;
    std::string  service;
};

std::vector<EnumeratedInterface> enumerate_interfaces_with_service(const GUID& guid) {
    std::vector<EnumeratedInterface> out;
    HDEVINFO devInfo = SetupDiGetClassDevsW(
        &guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (devInfo == INVALID_HANDLE_VALUE) return out;

    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);

    for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(devInfo, nullptr, &guid, idx, &ifData); ++idx) {
        DWORD reqSize = 0;
        SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, nullptr, 0, &reqSize, nullptr);
        if (reqSize == 0) continue;

        std::vector<uint8_t> buf(reqSize);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        SP_DEVINFO_DATA devData{};
        devData.cbSize = sizeof(devData);

        if (SetupDiGetDeviceInterfaceDetailW(devInfo, &ifData, detail, reqSize, nullptr, &devData)) {
            EnumeratedInterface ei;
            ei.path = detail->DevicePath;
            char svcBuf[128] = {};
            if (SetupDiGetDeviceRegistryPropertyA(
                    devInfo, &devData, SPDRP_SERVICE, nullptr,
                    reinterpret_cast<PBYTE>(svcBuf), sizeof(svcBuf) - 1, nullptr)) {
                ei.service = svcBuf;
            }
            out.push_back(std::move(ei));
        }
    }

    SetupDiDestroyDeviceInfoList(devInfo);
    return out;
}

void cancel_io_compat(HANDLE h, LPOVERLAPPED ov) {
    using PfnCancelIoEx = BOOL(WINAPI*)(HANDLE, LPOVERLAPPED);
    static PfnCancelIoEx pfn = reinterpret_cast<PfnCancelIoEx>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "CancelIoEx")));
    if (pfn) {
        pfn(h, ov);
    } else {
        CancelIo(h);
    }
}

bool query_device_info_ioctl(HANDLE h, idevice_ioctl_device_info_t& out) {
    DWORD returned = 0;
    return DeviceIoControl(
        h,
        IOCTL_IDEVICE_GET_DEVICE_INFO,
        nullptr, 0,
        &out, sizeof(out),
        &returned,
        nullptr) && returned >= sizeof(out);
}

/* Runtime-loaded WinUSB API (zero static dependency so Windows XP SP3 stays clean!). */
struct WinUsbRuntime {
    using PfnInit    = BOOL(WINAPI*)(HANDLE, PVOID*);
    using PfnFree    = BOOL(WINAPI*)(PVOID);
    using PfnRead    = BOOL(WINAPI*)(PVOID, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
    using PfnWrite   = BOOL(WINAPI*)(PVOID, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);
    using PfnReset   = BOOL(WINAPI*)(PVOID, UCHAR);
    struct SetupPacket {
        UCHAR  RequestType;
        UCHAR  Request;
        USHORT Value;
        USHORT Index;
        USHORT Length;
    };
    using PfnControl = BOOL(WINAPI*)(PVOID, SetupPacket, PUCHAR, ULONG, PULONG, LPOVERLAPPED);

    HMODULE    mod     = nullptr;
    PfnInit    init    = nullptr;
    PfnFree    free_fn = nullptr;
    PfnRead    read    = nullptr;
    PfnWrite   write   = nullptr;
    PfnReset   reset   = nullptr;
    PfnControl control = nullptr;

    static const WinUsbRuntime& get() {
        static WinUsbRuntime rt = []() {
            WinUsbRuntime r;
            r.mod = LoadLibraryA("winusb.dll");
            if (r.mod) {
                r.init    = reinterpret_cast<PfnInit>(reinterpret_cast<void*>(GetProcAddress(r.mod, "WinUsb_Initialize")));
                r.free_fn = reinterpret_cast<PfnFree>(reinterpret_cast<void*>(GetProcAddress(r.mod, "WinUsb_Free")));
                r.read    = reinterpret_cast<PfnRead>(reinterpret_cast<void*>(GetProcAddress(r.mod, "WinUsb_ReadPipe")));
                r.write   = reinterpret_cast<PfnWrite>(reinterpret_cast<void*>(GetProcAddress(r.mod, "WinUsb_WritePipe")));
                r.reset   = reinterpret_cast<PfnReset>(reinterpret_cast<void*>(GetProcAddress(r.mod, "WinUsb_ResetPipe")));
                r.control = reinterpret_cast<PfnControl>(reinterpret_cast<void*>(GetProcAddress(r.mod, "WinUsb_ControlTransfer")));
            }
            return r;
        }();
        return rt;
    }

    bool available() const { return mod && init && free_fn && read && write && control; }
};

class WinUsbCoexistHandle final : public UsbDeviceHandle {
public:
    WinUsbCoexistHandle(HANDLE file_h, PVOID winusb_h, DeviceDescriptor desc, UsbEndpointInfo ep)
        : file_handle_(file_h), winusb_handle_(winusb_h), desc_(std::move(desc)), ep_(ep) {}

    ~WinUsbCoexistHandle() override { close(); }

    const DeviceDescriptor& descriptor() const noexcept override { return desc_; }
    const UsbEndpointInfo& endpoints() const noexcept override { return ep_; }

    idevice_status_t select_configuration(uint8_t config_value) override {
        ep_.configuration_value = config_value;
        return IDEVICE_OK;
    }

    idevice_status_t set_alt_setting(uint8_t interface_num, uint8_t alt_setting) override {
        ep_.interface_number = interface_num;
        ep_.alt_setting      = alt_setting;
        return IDEVICE_OK;
    }

    idevice_status_t bulk_write(
        std::span<const uint8_t> data,
        size_t& out_transferred,
        uint32_t /*timeout_ms*/,
        bool /*send_zlp*/) override
    {
        out_transferred = 0;
        const auto& rt = WinUsbRuntime::get();
        if (!winusb_handle_ || !rt.available()) return IDEVICE_ERR_CLOSED;
        ULONG written = 0;
        if (!rt.write(winusb_handle_, ep_.bulk_out_ep,
                      const_cast<PUCHAR>(data.data()), static_cast<ULONG>(data.size()),
                      &written, nullptr)) {
            return map_win32_error(GetLastError());
        }
        out_transferred = written;
        return IDEVICE_OK;
    }

    idevice_status_t bulk_read(
        std::span<uint8_t> buffer,
        size_t& out_transferred,
        uint32_t /*timeout_ms*/) override
    {
        out_transferred = 0;
        const auto& rt = WinUsbRuntime::get();
        if (!winusb_handle_ || !rt.available()) return IDEVICE_ERR_CLOSED;
        ULONG got = 0;
        if (!rt.read(winusb_handle_, ep_.bulk_in_ep,
                     buffer.data(), static_cast<ULONG>(buffer.size()),
                     &got, nullptr)) {
            return map_win32_error(GetLastError());
        }
        out_transferred = got;
        return IDEVICE_OK;
    }

    idevice_status_t control_transfer(
        uint8_t request_type,
        uint8_t request,
        uint16_t value,
        uint16_t index,
        std::span<uint8_t> data,
        size_t& out_transferred,
        uint32_t /*timeout_ms*/) override
    {
        out_transferred = 0;
        const auto& rt = WinUsbRuntime::get();
        if (!winusb_handle_ || !rt.available()) return IDEVICE_ERR_CLOSED;
        WinUsbRuntime::SetupPacket sp{request_type, request, value, index, static_cast<USHORT>(data.size())};
        ULONG got = 0;
        if (!rt.control(winusb_handle_, sp, data.empty() ? nullptr : data.data(),
                        static_cast<ULONG>(data.size()), &got, nullptr)) {
            return map_win32_error(GetLastError());
        }
        out_transferred = got;
        return IDEVICE_OK;
    }

    idevice_status_t clear_halt(uint8_t endpoint) override {
        const auto& rt = WinUsbRuntime::get();
        if (!winusb_handle_ || !rt.reset) return IDEVICE_ERR_CLOSED;
        return rt.reset(winusb_handle_, endpoint) ? IDEVICE_OK : map_win32_error(GetLastError());
    }

    idevice_status_t reset_device() override { return IDEVICE_OK; }

    void close() override {
        const auto& rt = WinUsbRuntime::get();
        if (winusb_handle_ && rt.free_fn) {
            rt.free_fn(winusb_handle_);
            winusb_handle_ = nullptr;
        }
        if (file_handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(file_handle_);
            file_handle_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    HANDLE           file_handle_   = INVALID_HANDLE_VALUE;
    PVOID            winusb_handle_ = nullptr;
    DeviceDescriptor desc_;
    UsbEndpointInfo  ep_;
};

class WinIoctlDeviceHandle final : public UsbDeviceHandle {
public:
    WinIoctlDeviceHandle(HANDLE h, DeviceDescriptor desc, UsbEndpointInfo ep)
        : handle_(h), desc_(std::move(desc)), ep_(ep) {}

    ~WinIoctlDeviceHandle() override { close(); }

    const DeviceDescriptor& descriptor() const noexcept override { return desc_; }
    const UsbEndpointInfo& endpoints() const noexcept override { return ep_; }

    idevice_status_t select_configuration(uint8_t config_value) override {
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;
        idevice_ioctl_select_config_t req{};
        req.configuration_value = config_value;
        DWORD returned = 0;
        if (!DeviceIoControl(handle_, IOCTL_IDEVICE_SELECT_CONFIG,
                             &req, sizeof(req), nullptr, 0, &returned, nullptr)) {
            return map_win32_error(GetLastError());
        }
        idevice_ioctl_device_info_t info{};
        if (query_device_info_ioctl(handle_, info)) {
            ep_.configuration_value = info.active_configuration;
            ep_.interface_number    = info.interface_number;
            ep_.alt_setting         = info.alt_setting;
            ep_.bulk_in_ep          = info.bulk_in_endpoint;
            ep_.bulk_out_ep         = info.bulk_out_endpoint;
            ep_.bulk_in_max_packet  = info.bulk_in_max_packet;
            ep_.bulk_out_max_packet = info.bulk_out_max_packet;
        }
        return IDEVICE_OK;
    }

    idevice_status_t set_alt_setting(uint8_t interface_num, uint8_t alt_setting) override {
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;
        idevice_ioctl_alt_setting_t req{};
        req.interface_number  = interface_num;
        req.alternate_setting = alt_setting;
        DWORD returned = 0;
        if (!DeviceIoControl(handle_, IOCTL_IDEVICE_SET_ALT_SETTING,
                             &req, sizeof(req), nullptr, 0, &returned, nullptr)) {
            return map_win32_error(GetLastError());
        }
        ep_.interface_number = interface_num;
        ep_.alt_setting      = alt_setting;
        return IDEVICE_OK;
    }

    idevice_status_t bulk_write(
        std::span<const uint8_t> data,
        size_t& out_transferred,
        uint32_t timeout_ms,
        bool /*send_zlp*/) override
    {
        out_transferred = 0;
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ov.hEvent) return IDEVICE_ERR_NO_MEM;

        DWORD written = 0;
        BOOL ok = WriteFile(handle_, data.data(), static_cast<DWORD>(data.size()), &written, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                CloseHandle(ov.hEvent);
                return map_win32_error(err);
            }
            DWORD wait = WaitForSingleObject(ov.hEvent, timeout_ms ? timeout_ms : INFINITE);
            if (wait == WAIT_TIMEOUT) {
                cancel_io_compat(handle_, &ov);
                CloseHandle(ov.hEvent);
                return IDEVICE_ERR_TIMEOUT;
            }
            if (!GetOverlappedResult(handle_, &ov, &written, FALSE)) {
                DWORD resErr = GetLastError();
                CloseHandle(ov.hEvent);
                return map_win32_error(resErr);
            }
        }
        CloseHandle(ov.hEvent);
        out_transferred = written;
        return IDEVICE_OK;
    }

    idevice_status_t bulk_read(
        std::span<uint8_t> buffer,
        size_t& out_transferred,
        uint32_t timeout_ms) override
    {
        out_transferred = 0;
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;

        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ov.hEvent) return IDEVICE_ERR_NO_MEM;

        DWORD bytesRead = 0;
        BOOL ok = ReadFile(handle_, buffer.data(), static_cast<DWORD>(buffer.size()), &bytesRead, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) {
                CloseHandle(ov.hEvent);
                return map_win32_error(err);
            }
            DWORD wait = WaitForSingleObject(ov.hEvent, timeout_ms ? timeout_ms : INFINITE);
            if (wait == WAIT_TIMEOUT) {
                cancel_io_compat(handle_, &ov);
                CloseHandle(ov.hEvent);
                return IDEVICE_ERR_TIMEOUT;
            }
            if (!GetOverlappedResult(handle_, &ov, &bytesRead, FALSE)) {
                DWORD resErr = GetLastError();
                CloseHandle(ov.hEvent);
                return map_win32_error(resErr);
            }
        }
        CloseHandle(ov.hEvent);
        out_transferred = bytesRead;
        return IDEVICE_OK;
    }

    idevice_status_t control_transfer(
        uint8_t request_type,
        uint8_t request,
        uint16_t value,
        uint16_t index,
        std::span<uint8_t> data,
        size_t& out_transferred,
        uint32_t timeout_ms) override
    {
        out_transferred = 0;
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;

        const bool is_in = (request_type & 0x80u) != 0;
        std::vector<uint8_t> inBuf(
            sizeof(idevice_ioctl_control_transfer_t) + (is_in ? 0 : data.size()));

        auto* hdr = reinterpret_cast<idevice_ioctl_control_transfer_t*>(inBuf.data());
        hdr->request_type = request_type;
        hdr->request      = request;
        hdr->value        = value;
        hdr->index        = index;
        hdr->length       = static_cast<uint16_t>(data.size());
        hdr->timeout_ms   = timeout_ms;

        if (!is_in && !data.empty()) {
            std::memcpy(inBuf.data() + sizeof(*hdr), data.data(), data.size());
        }

        DWORD returned = 0;
        BOOL ok = DeviceIoControl(
            handle_,
            IOCTL_IDEVICE_CONTROL_TRANSFER,
            inBuf.data(), static_cast<DWORD>(inBuf.size()),
            is_in && !data.empty() ? data.data() : nullptr,
            is_in ? static_cast<DWORD>(data.size()) : 0,
            &returned,
            nullptr);

        if (!ok) return map_win32_error(GetLastError());
        out_transferred = is_in ? returned : data.size();
        return IDEVICE_OK;
    }

    idevice_status_t clear_halt(uint8_t /*endpoint*/) override {
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;
        DWORD returned = 0;
        return DeviceIoControl(handle_, IOCTL_IDEVICE_RESET_PIPES,
                               nullptr, 0, nullptr, 0, &returned, nullptr)
            ? IDEVICE_OK : map_win32_error(GetLastError());
    }

    idevice_status_t reset_device() override {
        if (handle_ == INVALID_HANDLE_VALUE) return IDEVICE_ERR_CLOSED;
        DWORD returned = 0;
        return DeviceIoControl(handle_, IOCTL_IDEVICE_RESET_DEVICE,
                               nullptr, 0, nullptr, 0, &returned, nullptr)
            ? IDEVICE_OK : map_win32_error(GetLastError());
    }

    void close() override {
        if (handle_ != INVALID_HANDLE_VALUE) {
            CloseHandle(handle_);
            handle_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    HANDLE handle_ = INVALID_HANDLE_VALUE;
    DeviceDescriptor desc_;
    UsbEndpointInfo ep_;
};

} // namespace

std::vector<WindowsDriverDiagnostic> inspect_windows_drivers() {
    std::vector<WindowsDriverDiagnostic> diags;
    std::vector<uint32_t> seen;

    auto inspect_guid = [&](const GUID& guid, const char* default_backend) {
        for (const auto& ei : enumerate_interfaces_with_service(guid)) {
            std::string path_str = narrow_ascii(ei.path);
            std::string lower = to_lower_copy(path_str);
            uint16_t vid = 0, pid = 0;
            if (!parse_vid_pid_from_path(lower, vid, pid) || vid != IDEVICE_APPLE_VID) continue;
            uint32_t id = hash_device_path(ei.path);
            if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
            seen.push_back(id);

            char vp[32];
            std::snprintf(vp, sizeof(vp), "0x%04x:0x%04x", vid, pid);
            std::string svc_l = to_lower_copy(ei.service);

            WindowsDriverDiagnostic d;
            d.device_path  = path_str;
            d.vid_pid      = vp;
            d.service_name = ei.service.empty() ? "unknown" : ei.service;
            if (svc_l.find("usbaapl_oss") != std::string::npos) {
                d.backend = "usbaapl_oss.sys";
                d.status  = "Ready";
                d.recommendation = "Native CiderBus WDM/KMDF driver active.";
            } else if (svc_l.find("usbaapl") != std::string::npos) {
                d.backend = "apple-usbaapl";
                d.status  = "Coexisting";
                d.recommendation = "Apple stock driver detected; CiderBus coexists without replacing iTunes driver.";
            } else if (svc_l.find("winusb") != std::string::npos) {
                d.backend = "winusb";
                d.status  = WinUsbRuntime::get().available() ? "Coexisting" : "NeedsDriver";
                d.recommendation = WinUsbRuntime::get().available()
                    ? "WinUSB detected; runtime winusb.dll bridge active."
                    : "WinUSB service bound but winusb.dll unavailable on this OS; install CiderBus usbaapl_oss.sys.";
            } else {
                d.backend = default_backend;
                d.status  = "NeedsDriver";
                d.recommendation = "Install CiderBus usbaapl_oss.sys INF via installer or Device Manager.";
            }
            diags.push_back(std::move(d));
        }
    };

    inspect_guid(kGuidAppleUsbmux, "usbaapl_oss.sys");
    inspect_guid(kGuidAppleDfuRec, "usbaapl_oss.sys");
    inspect_guid(kGuidAppleStockLegacy, "apple-usbaapl");
    inspect_guid(kGuidDevInterfaceUsbDevice, "generic-usb");

    if (diags.empty()) {
        WindowsDriverDiagnostic info;
        info.device_path    = "none";
        info.vid_pid        = "0x05ac:----";
        info.backend        = "windows-coexist";
        info.service_name   = "usbaapl_oss / usbaapl / winusb";
        info.status         = "Info";
        info.recommendation = "No physical Apple USB device currently attached (use --mock for built-in demo).";
        diags.push_back(std::move(info));
    }
    return diags;
}

std::vector<DeviceDescriptor> WinIoctlTransport::enumerate() const {
    std::vector<DeviceDescriptor> out;
    std::vector<uint32_t> seen;

    auto collect = [&](const GUID& guid, bool require_apple_vid) {
        for (const auto& ei : enumerate_interfaces_with_service(guid)) {
            uint32_t id = hash_device_path(ei.path);
            if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;

            std::string lower = to_lower_copy(narrow_ascii(ei.path));
            uint16_t path_vid = 0, path_pid = 0;
            bool has_vp = parse_vid_pid_from_path(lower, path_vid, path_pid);
            if (require_apple_vid && (!has_vp || path_vid != IDEVICE_APPLE_VID)) continue;

            HANDLE h = CreateFileW(
                ei.path.c_str(), GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) continue;

            idevice_ioctl_device_info_t info{};
            if (query_device_info_ioctl(h, info)) {
                DeviceDescriptor d;
                d.device_id  = id;
                d.vendor_id  = info.vendor_id;
                d.product_id = info.product_id;
                d.bcd_device = info.bcd_device;
                d.mode       = static_cast<idevice_mode_t>(info.mode);
                d.serial     = info.serial_number;
                d.meta       = SerialMetadata::parse(d.serial);
                seen.push_back(id);
                out.push_back(std::move(d));
            } else if (has_vp && path_vid == IDEVICE_APPLE_VID) {
                /* Coexisting Apple stock usbaapl.sys or WinUSB device */
                DeviceDescriptor d;
                d.device_id  = id;
                d.vendor_id  = path_vid;
                d.product_id = path_pid;
                d.mode       = idevice_mode_from_pid(path_vid, path_pid);
                d.serial     = ei.service.empty() ? "COEXIST-APPLE-USB" : ("COEXIST-" + ei.service);
                d.meta       = SerialMetadata::parse(d.serial);
                seen.push_back(id);
                out.push_back(std::move(d));
            }
            CloseHandle(h);
        }
    };

    collect(kGuidAppleUsbmux, false);
    collect(kGuidAppleDfuRec, false);
    collect(kGuidAppleStockLegacy, true);
    collect(kGuidDevInterfaceUsbDevice, true);
    return out;
}

std::unique_ptr<UsbDeviceHandle> WinIoctlTransport::open(
    uint32_t device_id,
    idevice_status_t* out_err)
{
    auto try_guid = [&](const GUID& guid) -> std::unique_ptr<UsbDeviceHandle> {
        for (const auto& ei : enumerate_interfaces_with_service(guid)) {
            if (hash_device_path(ei.path) != device_id) continue;
            HANDLE h = CreateFileW(
                ei.path.c_str(), GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                if (out_err) *out_err = map_win32_error(GetLastError());
                return nullptr;
            }
            idevice_ioctl_device_info_t info{};
            if (query_device_info_ioctl(h, info)) {
                DeviceDescriptor d;
                d.device_id  = device_id;
                d.vendor_id  = info.vendor_id;
                d.product_id = info.product_id;
                d.bcd_device = info.bcd_device;
                d.mode       = static_cast<idevice_mode_t>(info.mode);
                d.serial     = info.serial_number;
                d.meta       = SerialMetadata::parse(d.serial);

                UsbEndpointInfo ep;
                ep.configuration_value = info.active_configuration;
                ep.interface_number    = info.interface_number;
                ep.alt_setting         = info.alt_setting;
                ep.bulk_in_ep          = info.bulk_in_endpoint;
                ep.bulk_out_ep         = info.bulk_out_endpoint;
                ep.bulk_in_max_packet  = info.bulk_in_max_packet;
                ep.bulk_out_max_packet = info.bulk_out_max_packet;

                if (out_err) *out_err = IDEVICE_OK;
                return std::make_unique<WinIoctlDeviceHandle>(h, std::move(d), ep);
            }

            /* Try runtime WinUSB coexistence bridge if bound to WinUSB */
            const auto& rt = WinUsbRuntime::get();
            PVOID wuh = nullptr;
            if (rt.available() && rt.init(h, &wuh) && wuh) {
                uint16_t vid = IDEVICE_APPLE_VID, pid = 0x12a8;
                parse_vid_pid_from_path(to_lower_copy(narrow_ascii(ei.path)), vid, pid);
                DeviceDescriptor d;
                d.device_id  = device_id;
                d.vendor_id  = vid;
                d.product_id = pid;
                d.mode       = idevice_mode_from_pid(vid, pid);
                d.serial     = "WINUSB-COEXIST";
                UsbEndpointInfo ep;
                ep.bulk_in_ep  = 0x85;
                ep.bulk_out_ep = 0x04;
                if (out_err) *out_err = IDEVICE_OK;
                return std::make_unique<WinUsbCoexistHandle>(h, wuh, std::move(d), ep);
            }

            /* Fallback: direct ReadFile/WriteFile handle for stock Apple usbaapl.sys */
            uint16_t vid = IDEVICE_APPLE_VID, pid = 0x12a8;
            parse_vid_pid_from_path(to_lower_copy(narrow_ascii(ei.path)), vid, pid);
            DeviceDescriptor d;
            d.device_id  = device_id;
            d.vendor_id  = vid;
            d.product_id = pid;
            d.mode       = idevice_mode_from_pid(vid, pid);
            d.serial     = "APPLE-USBAAPL-COEXIST";
            UsbEndpointInfo ep;
            if (out_err) *out_err = IDEVICE_OK;
            return std::make_unique<WinIoctlDeviceHandle>(h, std::move(d), ep);
        }
        return nullptr;
    };

    if (auto h = try_guid(kGuidAppleUsbmux)) return h;
    if (auto h = try_guid(kGuidAppleDfuRec)) return h;
    if (auto h = try_guid(kGuidAppleStockLegacy)) return h;
    if (auto h = try_guid(kGuidDevInterfaceUsbDevice)) return h;
    if (out_err) *out_err = IDEVICE_ERR_NOT_FOUND;
    return nullptr;
}

} // namespace idevice

#else /* Non-Windows platforms */

namespace idevice {

std::vector<WindowsDriverDiagnostic> inspect_windows_drivers() {
    WindowsDriverDiagnostic d;
    d.device_path    = "/dev/bus/usb";
    d.vid_pid        = "0x05ac:*";
    d.backend        = "libusb-1.0";
    d.service_name   = "usbfs / libusb";
    d.status         = "Ready";
    d.recommendation = "POSIX host detected; CiderBus uses libusb-1.0 directly without a Windows kernel driver.";
    return {d};
}

std::vector<DeviceDescriptor> WinIoctlTransport::enumerate() const {
    return {};
}

std::unique_ptr<UsbDeviceHandle> WinIoctlTransport::open(
    uint32_t /*device_id*/,
    idevice_status_t* out_err)
{
    if (out_err) *out_err = IDEVICE_ERR_UNSUPPORTED;
    return nullptr;
}

} // namespace idevice

#endif
