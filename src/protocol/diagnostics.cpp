/**
 * @file diagnostics.cpp
 * @brief Clean-room Apple com.apple.mobile.diagnostics_relay client.
 */

#include "diagnostics.hpp"
#include "plist.hpp"

#include <cstring>
#include <vector>

namespace idevice {

namespace {

inline void write_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline uint32_t read_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8)  |
           static_cast<uint32_t>(src[3]);
}

bool recv_exact_diag(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

} // namespace

std::unique_ptr<DiagnosticsClient> DiagnosticsClient::connect(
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
    err = ld->start_service("com.apple.mobile.diagnostics_relay", svc, timeout_ms);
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
    return std::make_unique<DiagnosticsClient>(std::move(conn));
}

DiagnosticsClient::DiagnosticsClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

DiagnosticsClient::~DiagnosticsClient() {
    if (conn_) conn_->close();
}

idevice_status_t DiagnosticsClient::rpc_request(
    const std::string& request_name,
    PlistValue& out_resp,
    uint32_t timeout_ms)
{
    if (!conn_) return IDEVICE_ERR_CLOSED;

    PlistDict req;
    req["Request"] = request_name;
    std::string xml = plist_to_xml(PlistValue(std::move(req)));

    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());

    size_t sent = 0;
    idevice_status_t st = conn_->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t len_buf[4] = {};
    if (!recv_exact_diag(*conn_, len_buf, sizeof(len_buf), timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }
    const uint32_t resp_len = read_be32(len_buf);
    if (resp_len == 0 || resp_len > 4 * 1024 * 1024) return IDEVICE_ERR_PROTOCOL;

    std::vector<uint8_t> raw(resp_len);
    if (!recv_exact_diag(*conn_, raw.data(), resp_len, timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }

    auto parsed = plist_parse(raw);
    if (!parsed || !parsed->is_dict()) return IDEVICE_ERR_PROTOCOL;
    if (auto* status = parsed->find("Status"); status && status->as_string() && *status->as_string() != "Success") {
        return IDEVICE_ERR_PROTOCOL;
    }
    out_resp = std::move(*parsed);
    return IDEVICE_OK;
}

idevice_status_t DiagnosticsClient::get_battery_diagnostics(BatteryInfo& out_info, uint32_t timeout_ms) {
    out_info = {};
    PlistValue resp;
    idevice_status_t st = rpc_request("GasGauge", resp, timeout_ms);
    if (st != IDEVICE_OK) return st;

    const PlistValue* diag = resp.find("Diagnostics");
    const PlistValue* gg = diag ? diag->find("GasGauge") : nullptr;
    if (!gg || !gg->is_dict()) return IDEVICE_ERR_PROTOCOL;

    if (auto* p = gg->find("CurrentCapacity"); p && p->as_int()) {
        out_info.current_capacity = static_cast<int>(*p->as_int());
    }
    if (auto* p = gg->find("CycleCount"); p && p->as_int()) {
        out_info.cycle_count = static_cast<int>(*p->as_int());
    }
    if (auto* p = gg->find("DesignCapacity"); p && p->as_int()) {
        out_info.design_capacity_mah = static_cast<int>(*p->as_int());
    }
    if (auto* p = gg->find("NominalChargeCapacity"); p && p->as_int()) {
        out_info.max_capacity_mah = static_cast<int>(*p->as_int());
    }
    if (auto* p = gg->find("Voltage"); p && p->as_int()) {
        out_info.voltage_mv = static_cast<int>(*p->as_int());
    }
    if (auto* p = gg->find("Temperature"); p && p->as_int()) {
        out_info.temperature_c = static_cast<double>(*p->as_int()) / 100.0;
    }
    if (auto* p = gg->find("IsCharging"); p && p->as_bool()) {
        out_info.is_charging = *p->as_bool();
    }
    if (auto* p = gg->find("ExternalConnected"); p && p->as_bool()) {
        out_info.external_connected = *p->as_bool();
    }
    if (auto* p = gg->find("FullyCharged"); p && p->as_bool()) {
        out_info.fully_charged = *p->as_bool();
    }
    return IDEVICE_OK;
}

idevice_status_t DiagnosticsClient::restart(uint32_t timeout_ms) {
    PlistValue resp;
    return rpc_request("Restart", resp, timeout_ms);
}

idevice_status_t DiagnosticsClient::shutdown(uint32_t timeout_ms) {
    PlistValue resp;
    return rpc_request("Shutdown", resp, timeout_ms);
}

idevice_status_t DiagnosticsClient::sleep(uint32_t timeout_ms) {
    PlistValue resp;
    return rpc_request("Sleep", resp, timeout_ms);
}

idevice_status_t DiagnosticsClient::goodbye(uint32_t timeout_ms) {
    PlistValue resp;
    return rpc_request("Goodbye", resp, timeout_ms);
}

} // namespace idevice
