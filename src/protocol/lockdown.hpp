/**
 * @file lockdown.hpp
 * @brief Clean-room Apple lockdownd client (port 62078) over USBMux.
 *
 * Implements Apple's 4-byte big-endian length-prefixed XML plist RPC protocol
 * for QueryType, GetValue (device name, product type, iOS version, build,
 * serial, hardware model, battery), and EnterRecovery.
 */

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>

#include "usbmux_usb.hpp"

namespace idevice {

constexpr uint16_t LOCKDOWN_PORT = 62078;

struct LockdownDeviceInfo {
    std::string device_name;
    std::string product_type;      /* e.g. "iPhone15,2" */
    std::string product_version;   /* e.g. "18.2" */
    std::string build_version;     /* e.g. "22C150" */
    std::string hardware_model;    /* e.g. "D73AP" */
    std::string serial_number;
    std::string udid;
    std::string cpu_architecture;
    std::map<std::string, std::string> raw_values;
};

class LockdownClient {
public:
    static std::unique_ptr<LockdownClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit LockdownClient(std::shared_ptr<MuxConnection> conn);
    ~LockdownClient();

    idevice_status_t query_type(std::string& out_type, uint32_t timeout_ms = 5000);
    idevice_status_t get_value(
        std::string_view domain,
        std::string_view key,
        std::string& out_value,
        uint32_t timeout_ms = 5000);

    idevice_status_t get_device_info(LockdownDeviceInfo& out_info, uint32_t timeout_ms = 5000);
    idevice_status_t enter_recovery(uint32_t timeout_ms = 5000);

private:
    idevice_status_t rpc_plist(
        const std::string& request_xml,
        std::string& response_xml,
        uint32_t timeout_ms);

    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
