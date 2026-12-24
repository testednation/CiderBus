/**
 * @file usb_transport.hpp
 * @brief Platform-agnostic USB transport abstraction for Apple Mobile Devices.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "idevice/idevice_driver.hpp"

namespace idevice {

struct UsbEndpointInfo {
    uint8_t  configuration_value = 0;
    uint8_t  interface_number = 0;
    uint8_t  alt_setting = 0;
    uint8_t  bulk_in_ep = 0;
    uint8_t  bulk_out_ep = 0;
    uint16_t bulk_in_max_packet = 512;
    uint16_t bulk_out_max_packet = 512;
};

/**
 * Open handle to a single USB iDevice.
 * Implementations must be thread-safe for concurrent bulk_read and bulk_write.
 */
class UsbDeviceHandle {
public:
    virtual ~UsbDeviceHandle() = default;

    virtual const DeviceDescriptor& descriptor() const noexcept = 0;
    virtual const UsbEndpointInfo& endpoints() const noexcept = 0;

    virtual idevice_status_t select_configuration(uint8_t config_value) = 0;
    virtual idevice_status_t set_alt_setting(uint8_t interface_num, uint8_t alt_setting) = 0;

    virtual idevice_status_t bulk_write(
        std::span<const uint8_t> data,
        size_t& out_transferred,
        uint32_t timeout_ms,
        bool send_zlp = false) = 0;

    virtual idevice_status_t bulk_read(
        std::span<uint8_t> buffer,
        size_t& out_transferred,
        uint32_t timeout_ms) = 0;

    virtual idevice_status_t control_transfer(
        uint8_t request_type,
        uint8_t request,
        uint16_t value,
        uint16_t index,
        std::span<uint8_t> data,
        size_t& out_transferred,
        uint32_t timeout_ms) = 0;

    virtual idevice_status_t clear_halt(uint8_t endpoint) = 0;
    virtual idevice_status_t reset_device() = 0;
    virtual void close() = 0;
};

/**
 * USB bus discovery and device opening backend.
 */
class UsbTransport {
public:
    virtual ~UsbTransport() = default;

    virtual std::string name() const = 0;
    virtual std::vector<DeviceDescriptor> enumerate() const = 0;
    virtual std::unique_ptr<UsbDeviceHandle> open(
        uint32_t device_id,
        idevice_status_t* out_err = nullptr) = 0;
};

} // namespace idevice
