/**
 * @file win_ioctl_transport.hpp
 * @brief Windows user-space transport communicating directly with our
 *        usbaapl_oss.sys KMDF kernel driver via SetupDi + DeviceIoControl.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "usb_transport.hpp"

namespace idevice {

class WinIoctlTransport final : public UsbTransport {
public:
    WinIoctlTransport() = default;
    ~WinIoctlTransport() override = default;

    std::string name() const override { return "windows-kmdf-usbaapl_oss"; }
    std::vector<DeviceDescriptor> enumerate() const override;
    std::unique_ptr<UsbDeviceHandle> open(
        uint32_t device_id,
        idevice_status_t* out_err = nullptr) override;
};

} // namespace idevice
