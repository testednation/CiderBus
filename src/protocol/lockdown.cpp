/**
 * @file lockdown.cpp
 * @brief Clean-room Apple lockdownd protocol client over USBMux (port 62078).
 */

#include "lockdown.hpp"

#include <cstring>
#include <sstream>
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

std::string xml_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        default:  out.push_back(c); break;
        }
    }
    return out;
}

std::string extract_plist_value(const std::string& xml, const std::string& key) {
    const std::string needle = "<key>" + key + "</key>";
    size_t pos = xml.find(needle);
    if (pos == std::string::npos) return {};
    pos += needle.size();
    while (pos < xml.size() && (xml[pos] == ' ' || xml[pos] == '\n' || xml[pos] == '\r' || xml[pos] == '\t')) {
        ++pos;
    }
    if (pos >= xml.size() || xml[pos] != '<') return {};

    if (xml.compare(pos, 7, "<true/>") == 0)  return "true";
    if (xml.compare(pos, 8, "<false/>") == 0) return "false";

    size_t tag_end = xml.find('>', pos);
    if (tag_end == std::string::npos) return {};
    std::string tag = xml.substr(pos + 1, tag_end - pos - 1);
    std::string close_tag = "</" + tag + ">";
    size_t close_pos = xml.find(close_tag, tag_end + 1);
    if (close_pos == std::string::npos) return {};
    return xml.substr(tag_end + 1, close_pos - (tag_end + 1));
}

bool recv_exact_mux(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got_total = 0;
    while (got_total < len) {
        size_t chunk = 0;
        err = conn.recv(std::span<uint8_t>(dst + got_total, len - got_total), chunk, timeout_ms);
        if (err != IDEVICE_OK || chunk == 0) return false;
        got_total += chunk;
    }
    return true;
}

} // namespace

std::unique_ptr<LockdownClient> LockdownClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) {
        if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG;
        return nullptr;
    }
    idevice_status_t err = IDEVICE_OK;
    auto conn = session->connect(LOCKDOWN_PORT, timeout_ms, &err);
    if (!conn) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<LockdownClient>(std::move(conn));
}

LockdownClient::LockdownClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

LockdownClient::~LockdownClient() {
    if (conn_) conn_->close();
}

idevice_status_t LockdownClient::rpc_plist(
    const std::string& request_xml,
    std::string& response_xml,
    uint32_t timeout_ms)
{
    response_xml.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;

    std::vector<uint8_t> pkt(4 + request_xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(request_xml.size()));
    std::memcpy(pkt.data() + 4, request_xml.data(), request_xml.size());

    size_t sent = 0;
    idevice_status_t st = conn_->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t len_buf[4] = {};
    if (!recv_exact_mux(*conn_, len_buf, sizeof(len_buf), timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }
    const uint32_t resp_len = read_be32(len_buf);
    if (resp_len == 0 || resp_len > 4 * 1024 * 1024) {
        return IDEVICE_ERR_PROTOCOL;
    }

    response_xml.resize(resp_len);
    if (!recv_exact_mux(*conn_, reinterpret_cast<uint8_t*>(response_xml.data()), resp_len, timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::query_type(std::string& out_type, uint32_t timeout_ms) {
    const std::string req =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>"
        "<key>Label</key><string>CiderBus</string>"
        "<key>Request</key><string>QueryType</string>"
        "</dict></plist>";
    std::string resp;
    idevice_status_t st = rpc_plist(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    out_type = extract_plist_value(resp, "Type");
    return out_type.empty() ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::get_value(
    std::string_view domain,
    std::string_view key,
    std::string& out_value,
    uint32_t timeout_ms)
{
    std::ostringstream os;
    os << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
       << "<plist version=\"1.0\"><dict>"
       << "<key>Label</key><string>CiderBus</string>"
       << "<key>Request</key><string>GetValue</string>";
    if (!domain.empty()) {
        os << "<key>Domain</key><string>" << xml_escape(domain) << "</string>";
    }
    if (!key.empty()) {
        os << "<key>Key</key><string>" << xml_escape(key) << "</string>";
    }
    os << "</dict></plist>";

    std::string resp;
    idevice_status_t st = rpc_plist(os.str(), resp, timeout_ms);
    if (st != IDEVICE_OK) return st;

    if (!extract_plist_value(resp, "Error").empty()) {
        return IDEVICE_ERR_PROTOCOL;
    }
    out_value = extract_plist_value(resp, "Value");
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::get_device_info(LockdownDeviceInfo& out_info, uint32_t timeout_ms) {
    out_info = {};
    const std::pair<const char*, std::string*> fields[] = {
        {"DeviceName",       &out_info.device_name},
        {"ProductType",      &out_info.product_type},
        {"ProductVersion",   &out_info.product_version},
        {"BuildVersion",     &out_info.build_version},
        {"HardwareModel",    &out_info.hardware_model},
        {"SerialNumber",     &out_info.serial_number},
        {"UniqueDeviceID",   &out_info.udid},
        {"CPUArchitecture",  &out_info.cpu_architecture},
    };

    for (const auto& [k, dst] : fields) {
        std::string val;
        idevice_status_t st = get_value("", k, val, timeout_ms);
        if (st != IDEVICE_OK) return st;
        *dst = val;
        out_info.raw_values[k] = val;
    }
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::enter_recovery(uint32_t timeout_ms) {
    const std::string req =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<plist version=\"1.0\"><dict>"
        "<key>Label</key><string>CiderBus</string>"
        "<key>Request</key><string>EnterRecovery</string>"
        "</dict></plist>";
    std::string resp;
    idevice_status_t st = rpc_plist(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (!extract_plist_value(resp, "Error").empty()) {
        return IDEVICE_ERR_PROTOCOL;
    }
    return IDEVICE_OK;
}

} // namespace idevice
