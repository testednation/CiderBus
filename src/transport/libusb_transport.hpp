/**
 * @file libusb_transport.hpp
 * @brief Cross-platform libusb-1.0 USB transport implementation.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "usb_transport.hpp"

struct libusb_context;

namespace idevice {

class LibUsbTransport final : public UsbTransport {
public:
    LibUsbTransport();
    ~LibUsbTransport() override;

    LibUsbTransport(const LibUsbTransport&) = delete;
    LibUsbTransport& operator=(const LibUsbTransport&) = delete;

    bool is_initialized() const noexcept { return ctx_ != nullptr; }

    std::string name() const override { return "libusb-1.0"; }
    std::vector<DeviceDescriptor> enumerate() const override;
    std::unique_ptr<UsbDeviceHandle> open(
        uint32_t device_id,
        idevice_status_t* out_err = nullptr) override;

private:
    libusb_context* ctx_ = nullptr;
};

} // namespace idevice
