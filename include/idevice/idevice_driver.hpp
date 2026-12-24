/**
 * @file idevice_driver.hpp
 * @brief Public C++20 API for the Apple iDevice Driver & USBMux stack.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "idevice_driver.h"

namespace idevice {

class UsbTransport;

struct SerialMetadata {
    std::optional<uint16_t> cpid;
    std::optional<uint8_t>  cprv;
    std::optional<uint8_t>  cpfm;
    std::optional<uint8_t>  scep;
    std::optional<uint8_t>  bdid;
    std::optional<uint64_t> ecid;
    std::optional<uint8_t>  ibfl;
    std::string srtg;
    std::string srnm;
    std::string nonc;
    std::string udid;

    static SerialMetadata parse(std::string_view serial);
};

struct DeviceDescriptor {
    uint32_t       device_id = 0;
    uint16_t       vendor_id = 0;
    uint16_t       product_id = 0;
    uint16_t       bcd_device = 0;
    uint8_t        bus_number = 0;
    uint8_t        device_address = 0;
    idevice_mode_t mode = IDEVICE_MODE_UNKNOWN;
    std::string    serial;
    SerialMetadata meta;
};

struct DfuStatus {
    uint8_t  status = 0;
    uint32_t poll_timeout_ms = 0;
    uint8_t  state = 0;
    uint8_t  string_index = 0;
};

using ProgressCallback = std::function<void(size_t bytes_sent, size_t total_bytes)>;

class MuxConnection;
class MuxSession;
class RecoveryClient;
class DfuClient;

/**
 * Top-level driver context managing USB transport backends and device discovery.
 */
class DriverContext {
public:
    /** Creates a context backed by the platform's default native USB transport. */
    static std::shared_ptr<DriverContext> create_default();

    /** Creates a context backed by a custom or mock UsbTransport implementation. */
    explicit DriverContext(std::shared_ptr<UsbTransport> transport);
    ~DriverContext();

    std::vector<DeviceDescriptor> enumerate() const;
    std::shared_ptr<UsbTransport> transport() const noexcept { return transport_; }

    std::shared_ptr<MuxSession> open_mux(uint32_t device_id, idevice_status_t* err = nullptr);
    std::unique_ptr<RecoveryClient> open_recovery(uint32_t device_id, idevice_status_t* err = nullptr);
    std::unique_ptr<DfuClient> open_dfu(uint32_t device_id, idevice_status_t* err = nullptr);

private:
    std::shared_ptr<UsbTransport> transport_;
};

} // namespace idevice
