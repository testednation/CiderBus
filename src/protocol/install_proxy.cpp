/**
 * @file install_proxy.cpp
 * @brief Clean-room Apple com.apple.mobile.installation_proxy client.
 */

#include "install_proxy.hpp"
#include "lockdown.hpp"
#include "plist.hpp"

#include <cstring>
#include <sstream>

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

bool recv_exact_inst(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        case '\t': out += "\\t";  break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

std::string csv_escape(std::string_view s) {
    bool quote = s.find_first_of(",\"\r\n") != std::string_view::npos;
    if (!quote) return std::string(s);
    std::string out = "\"";
    for (char c : s) {
        if (c == '"') out += "\"\"";
        else out.push_back(c);
    }
    out.push_back('"');
    return out;
}

} // namespace

std::unique_ptr<InstallProxyClient> InstallProxyClient::connect(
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
    err = ld->start_service("com.apple.mobile.installation_proxy", svc, timeout_ms);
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
    return std::make_unique<InstallProxyClient>(std::move(conn));
}

InstallProxyClient::InstallProxyClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

InstallProxyClient::~InstallProxyClient() {
    if (conn_) conn_->close();
}

idevice_status_t InstallProxyClient::browse_apps(
    std::string_view app_type,
    std::vector<InstalledAppInfo>& out_apps,
    uint32_t timeout_ms)
{
    out_apps.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;

    PlistArray attrs;
    attrs.emplace_back("CFBundleIdentifier");
    attrs.emplace_back("CFBundleDisplayName");
    attrs.emplace_back("CFBundleName");
    attrs.emplace_back("CFBundleShortVersionString");
    attrs.emplace_back("CFBundleVersion");
    attrs.emplace_back("ApplicationType");
    attrs.emplace_back("Path");

    PlistDict opts;
    opts["ApplicationType"]  = app_type.empty() ? std::string("Any") : std::string(app_type);
    opts["ReturnAttributes"] = PlistValue(std::move(attrs));

    PlistDict req;
    req["Command"]       = "Browse";
    req["ClientOptions"] = PlistValue(std::move(opts));

    std::string xml = plist_to_xml(PlistValue(std::move(req)));
    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());

    size_t sent = 0;
    idevice_status_t st = conn_->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    while (true) {
        uint8_t len_buf[4] = {};
        if (!recv_exact_inst(*conn_, len_buf, sizeof(len_buf), timeout_ms, st)) {
            return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
        }
        const uint32_t rlen = read_be32(len_buf);
        if (rlen == 0 || rlen > 16 * 1024 * 1024) return IDEVICE_ERR_PROTOCOL;

        std::vector<uint8_t> raw(rlen);
        if (!recv_exact_inst(*conn_, raw.data(), rlen, timeout_ms, st)) {
            return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
        }

        auto parsed = plist_parse(raw);
        if (!parsed || !parsed->is_dict()) return IDEVICE_ERR_PROTOCOL;
        if (parsed->find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

        if (const auto* cl = parsed->find("CurrentList"); cl && cl->as_array()) {
            for (const auto& elem : *cl->as_array()) {
                if (!elem.is_dict()) continue;
                InstalledAppInfo info;
                if (auto* p = elem.find("CFBundleIdentifier"); p && p->as_string()) info.bundle_id = *p->as_string();
                if (auto* p = elem.find("CFBundleDisplayName"); p && p->as_string()) info.display_name = *p->as_string();
                if (info.display_name.empty()) {
                    if (auto* p = elem.find("CFBundleName"); p && p->as_string()) info.display_name = *p->as_string();
                }
                if (auto* p = elem.find("CFBundleShortVersionString"); p && p->as_string()) info.short_version = *p->as_string();
                if (auto* p = elem.find("CFBundleVersion"); p && p->as_string()) info.bundle_version = *p->as_string();
                if (auto* p = elem.find("ApplicationType"); p && p->as_string()) info.app_type = *p->as_string();
                if (auto* p = elem.find("Path"); p && p->as_string()) info.path = *p->as_string();
                if (!info.bundle_id.empty()) out_apps.push_back(std::move(info));
            }
        }

        if (const auto* status = parsed->find("Status"); status && status->as_string()) {
            if (*status->as_string() == "Complete") break;
        } else {
            break;
        }
    }
    return IDEVICE_OK;
}

std::string InstallProxyClient::to_json(const std::vector<InstalledAppInfo>& apps) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < apps.size(); ++i) {
        const auto& a = apps[i];
        os << "  {\"bundle_id\":\"" << json_escape(a.bundle_id)
           << "\",\"display_name\":\"" << json_escape(a.display_name)
           << "\",\"version\":\"" << json_escape(a.short_version.empty() ? a.bundle_version : a.short_version)
           << "\",\"type\":\"" << json_escape(a.app_type)
           << "\",\"path\":\"" << json_escape(a.path) << "\"}"
           << (i + 1 < apps.size() ? "," : "") << "\n";
    }
    os << "]\n";
    return os.str();
}

std::string InstallProxyClient::to_csv(const std::vector<InstalledAppInfo>& apps) {
    std::ostringstream os;
    os << "BundleID,DisplayName,Version,Type,Path\n";
    for (const auto& a : apps) {
        os << csv_escape(a.bundle_id) << ","
           << csv_escape(a.display_name) << ","
           << csv_escape(a.short_version.empty() ? a.bundle_version : a.short_version) << ","
           << csv_escape(a.app_type) << ","
           << csv_escape(a.path) << "\n";
    }
    return os.str();
}

} // namespace idevice
