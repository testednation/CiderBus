/**
 * @file syslog_relay.hpp
 * @brief Clean-room Apple com.apple.syslog_relay live console streamer.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "usbmux_usb.hpp"

namespace idevice {

class SyslogRelayClient {
public:
    static std::unique_ptr<SyslogRelayClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit SyslogRelayClient(std::shared_ptr<MuxConnection> conn);
    ~SyslogRelayClient();

    /**
     * Streams NUL/newline-delimited console log lines until stop_flag becomes true,
     * max_lines (if > 0) are delivered, or the connection closes.
     */
    idevice_status_t stream(
        const std::function<void(const std::string&)>& on_line,
        const std::atomic<bool>& stop_flag,
        std::string_view filter = {},
        size_t max_lines = 0,
        uint32_t poll_timeout_ms = 250);

private:
    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
