/**
 * @file syslog_relay.cpp
 * @brief Clean-room Apple com.apple.syslog_relay live console streamer.
 */

#include "syslog_relay.hpp"
#include "lockdown.hpp"

#include <vector>

namespace idevice {

std::unique_ptr<SyslogRelayClient> SyslogRelayClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    LockdownService svc{};
    err = ld->start_service("com.apple.syslog_relay", svc, timeout_ms);
    if (err != IDEVICE_OK) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<SyslogRelayClient>(std::move(conn));
}

SyslogRelayClient::SyslogRelayClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

SyslogRelayClient::~SyslogRelayClient() {
    if (conn_) conn_->close();
}

idevice_status_t SyslogRelayClient::stream(
    const std::function<void(const std::string&)>& on_line,
    const std::atomic<bool>& stop_flag,
    std::string_view filter,
    size_t max_lines,
    uint32_t poll_timeout_ms)
{
    if (!conn_) return IDEVICE_ERR_CLOSED;

    /* Send standard watch trigger byte (harmless on real iOS, primes mock stream) */
    const uint8_t watch_cmd[] = {'w', 'a', 't', 'c', 'h', '\n'};
    size_t sent = 0;
    (void)conn_->send(watch_cmd, sent, poll_timeout_ms);

    std::vector<uint8_t> buf(8192);
    std::string accum;
    size_t delivered = 0;

    while (!stop_flag.load()) {
        size_t got = 0;
        idevice_status_t st = conn_->recv(buf, got, poll_timeout_ms);
        if (st == IDEVICE_ERR_TIMEOUT) {
            if (max_lines > 0 && delivered >= max_lines) break;
            continue;
        }
        if (st != IDEVICE_OK || got == 0) {
            return delivered > 0 ? IDEVICE_OK : st;
        }

        for (size_t i = 0; i < got; ++i) {
            char c = static_cast<char>(buf[i]);
            if (c == '\0' || c == '\n') {
                while (!accum.empty() && accum.back() == '\r') accum.pop_back();
                if (!accum.empty()) {
                    if (filter.empty() || accum.find(filter) != std::string::npos) {
                        if (on_line) on_line(accum);
                        ++delivered;
                        if (max_lines > 0 && delivered >= max_lines) {
                            return IDEVICE_OK;
                        }
                    }
                    accum.clear();
                }
            } else {
                accum.push_back(c);
            }
        }
    }
    return IDEVICE_OK;
}

} // namespace idevice
