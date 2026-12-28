/**
 * @file diagnostics.hpp
 * @brief Clean-room Apple com.apple.mobile.diagnostics_relay client.
 *
 * Queries battery health / GasGauge metrics (cycle count, design vs max capacity,
 * voltage, temperature) and sends power actions (Restart, Shutdown, Sleep).
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "lockdown.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

class DiagnosticsClient {
public:
    static std::unique_ptr<DiagnosticsClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit DiagnosticsClient(std::shared_ptr<MuxConnection> conn);
    ~DiagnosticsClient();

    idevice_status_t get_battery_diagnostics(BatteryInfo& out_info, uint32_t timeout_ms = 5000);
    idevice_status_t restart(uint32_t timeout_ms = 5000);
    idevice_status_t shutdown(uint32_t timeout_ms = 5000);
    idevice_status_t sleep(uint32_t timeout_ms = 5000);
    idevice_status_t goodbye(uint32_t timeout_ms = 5000);
    idevice_status_t query_raw(
        const std::string& request_name,
        PlistValue& out_resp,
        uint32_t timeout_ms = 5000) {
        return rpc_request(request_name, out_resp, timeout_ms);
    }

private:
    idevice_status_t rpc_request(
        const std::string& request_name,
        PlistValue& out_resp,
        uint32_t timeout_ms);

    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
