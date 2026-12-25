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
#include <vector>

#include "plist.hpp"
#include "tls_session.hpp"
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

struct PairRecord {
    std::string host_id      = "CIDERBUS-HOST-ID-0001";
    std::string system_buid  = "CIDERBUS-HOST-BUID-0001";
    std::vector<uint8_t> host_certificate;
    std::vector<uint8_t> host_private_key;
    std::vector<uint8_t> device_certificate;
    std::vector<uint8_t> root_certificate;
    std::vector<uint8_t> root_private_key;
    std::vector<uint8_t> escrow_bag;

    PlistValue to_plist() const;
    static bool from_plist(const PlistValue& v, PairRecord& out);
};

struct LockdownService {
    std::string service_name;
    uint16_t    port       = 0;
    bool        enable_ssl = false;
};

struct BatteryInfo {
    int  current_capacity    = -1;   /* 0-100 % */
    bool is_charging         = false;
    bool fully_charged       = false;
    bool external_connected  = false;
    int  cycle_count         = -1;
    int  design_capacity_mah = -1;
    int  max_capacity_mah    = -1;
    int  voltage_mv          = -1;
    double temperature_c     = 0.0;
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
    idevice_status_t get_value_plist(
        std::string_view domain,
        std::string_view key,
        PlistValue& out_value,
        uint32_t timeout_ms = 5000);
    idevice_status_t set_value(
        std::string_view domain,
        std::string_view key,
        const PlistValue& value,
        uint32_t timeout_ms = 5000);

    idevice_status_t get_device_info(LockdownDeviceInfo& out_info, uint32_t timeout_ms = 5000);
    idevice_status_t get_battery_info(BatteryInfo& out_battery, uint32_t timeout_ms = 5000);
    idevice_status_t enter_recovery(uint32_t timeout_ms = 5000);

    /* Pairing, Session, TLS Upgrade & Service lifecycle */
    idevice_status_t pair(PairRecord& in_out_record, uint32_t timeout_ms = 5000);
    idevice_status_t validate_pair(const PairRecord& record, uint32_t timeout_ms = 5000);
    idevice_status_t unpair(const PairRecord& record, uint32_t timeout_ms = 5000);
    idevice_status_t start_session(
        const PairRecord& record,
        std::string& out_session_id,
        bool& out_enable_ssl,
        uint32_t timeout_ms = 5000);
    idevice_status_t upgrade_session_tls(
        const PairRecord& record,
        uint32_t timeout_ms = 8000,
        bool allow_mock_fallback = false);
    bool is_tls_active() const noexcept;
    std::string tls_backend() const;

    idevice_status_t stop_session(const std::string& session_id, uint32_t timeout_ms = 5000);
    idevice_status_t start_service(
        std::string_view service_name,
        LockdownService& out_service,
        uint32_t timeout_ms = 5000);

private:
    idevice_status_t rpc_plist(
        const std::string& request_xml,
        std::string& response_xml,
        uint32_t timeout_ms);
    idevice_status_t rpc_dict(
        const PlistDict& req,
        PlistValue& out_resp,
        uint32_t timeout_ms);

    std::shared_ptr<MuxConnection> conn_;
    std::unique_ptr<TlsChannel>    tls_;
};

} // namespace idevice
