/**
 * @file win_ioctl_transport.hpp
 * @brief Windows user-space transport with zero-conflict driver coexistence across:
 *   1. CiderBus usbaapl_oss.sys (WDM/KMDF IOCTL interface)
 *   2. Apple stock usbaapl.sys / usbaapl64.sys (Apple Mobile Device USB interface)
 *   3. WinUSB (runtime-loaded winusb.dll via GetProcAddress — zero XP static imports)
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "usb_transport.hpp"

namespace idevice {

struct WindowsDriverDiagnostic {
    std::string device_path;
    std::string vid_pid;
    std::string backend;        /* "usbaapl_oss.sys", "apple-usbaapl", "winusb", or "host-posix" */
    std::string service_name;
    std::string status;         /* "Ready", "Coexisting", "NeedsDriver", "Info" */
    std::string recommendation;
};

/** Inspects attached Apple USB devices and active Windows/host kernel drivers. */
std::vector<WindowsDriverDiagnostic> inspect_windows_drivers();

/** Formats driver diagnostics as JSON. */
std::string driver_diagnostics_to_json(const std::vector<WindowsDriverDiagnostic>& diags);

class WinIoctlTransport final : public UsbTransport {
public:
    WinIoctlTransport() = default;
    ~WinIoctlTransport() override = default;

    std::string name() const override { return "windows-coexist(usbaapl_oss/usbaapl/winusb)"; }
    std::vector<DeviceDescriptor> enumerate() const override;
    std::unique_ptr<UsbDeviceHandle> open(
        uint32_t device_id,
        idevice_status_t* out_err = nullptr) override;
};

} // namespace idevice
