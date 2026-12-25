/**
 * @file profiles_and_gps.cpp
 * @brief Clean-room Apple misagent/MCInstall profile manager & simulatelocation client.
 */

#include "profiles_and_gps.hpp"
#include "lockdown.hpp"
#include "plist.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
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

bool recv_exact_pg(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

idevice_status_t plist_rpc_pg(MuxConnection& conn, const PlistDict& req, PlistValue& out_resp, uint32_t timeout_ms) {
    std::string xml = plist_to_xml(PlistValue(req));
    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());
    size_t sent = 0;
    idevice_status_t st = conn.send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t hdr[4] = {};
    if (!recv_exact_pg(conn, hdr, 4, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    uint32_t rlen = read_be32(hdr);
    if (rlen == 0 || rlen > 8u * 1024u * 1024u) return IDEVICE_ERR_PROTOCOL;
    std::vector<uint8_t> raw(rlen);
    if (!recv_exact_pg(conn, raw.data(), rlen, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    auto parsed = plist_parse(raw);
    if (!parsed || !parsed->is_dict()) return IDEVICE_ERR_PROTOCOL;
    out_resp = std::move(*parsed);
    return IDEVICE_OK;
}

std::string json_esc_pg(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

} // namespace

/* ── ProfileManagerClient ───────────────────────────────────────────── */

std::unique_ptr<ProfileManagerClient> ProfileManagerClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) { if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG; return nullptr; }
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) { if (out_err) *out_err = err; return nullptr; }
    LockdownService svc{};
    err = ld->start_service("com.apple.misagent", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) { if (out_err) *out_err = err; return nullptr; }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<ProfileManagerClient>(std::move(conn));
}

ProfileManagerClient::ProfileManagerClient(std::shared_ptr<MuxConnection> conn) : conn_(std::move(conn)) {}
ProfileManagerClient::~ProfileManagerClient() { if (conn_) conn_->close(); }

idevice_status_t ProfileManagerClient::list_profiles(
    std::vector<DeviceProfileInfo>& out_profiles,
    uint32_t timeout_ms)
{
    out_profiles.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;
    PlistDict req;
    req["MessageType"] = "CopyAll";
    req["ProfileType"] = "Provisioning";
    PlistValue resp;
    idevice_status_t st = plist_rpc_pg(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;

    if (const auto* arr = resp.find("Payload"); arr && arr->as_array()) {
        for (const auto& item : *arr->as_array()) {
            if (!item.is_dict()) continue;
            DeviceProfileInfo pi;
            if (auto* v = item.find("UUID"); v && v->as_string()) pi.uuid = *v->as_string();
            if (auto* v = item.find("Name"); v && v->as_string()) pi.name = *v->as_string();
            if (auto* v = item.find("Type"); v && v->as_string()) pi.type = *v->as_string();
            if (auto* v = item.find("TeamID"); v && v->as_string()) pi.team_id = *v->as_string();
            if (auto* v = item.find("ExpirationDate"); v && v->as_string()) pi.expiration = *v->as_string();
            if (!pi.uuid.empty()) out_profiles.push_back(std::move(pi));
        }
    }
    return IDEVICE_OK;
}

idevice_status_t ProfileManagerClient::install_profile(const std::string& local_profile_path, uint32_t timeout_ms) {
    if (!conn_ || local_profile_path.empty()) return IDEVICE_ERR_INVALID_ARG;
    std::ifstream ifs(local_profile_path, std::ios::binary);
    if (!ifs) return IDEVICE_ERR_NOT_FOUND;
    std::vector<uint8_t> data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    if (data.empty()) return IDEVICE_ERR_INVALID_ARG;

    std::string fname = local_profile_path;
    auto slash = fname.find_last_of("/\\");
    if (slash != std::string::npos) fname = fname.substr(slash + 1);

    PlistDict req;
    req["MessageType"] = "Install";
    req["ProfileType"] = (fname.find(".mobileconfig") != std::string::npos) ? "Configuration" : "Provisioning";
    req["ProfileName"] = fname;
    req["Profile"]     = data;

    PlistValue resp;
    idevice_status_t st = plist_rpc_pg(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (auto* s = resp.find("Status"); s && s->as_int() && *s->as_int() != 0) return IDEVICE_ERR_PROTOCOL;
    return IDEVICE_OK;
}

idevice_status_t ProfileManagerClient::remove_profile(std::string_view uuid, uint32_t timeout_ms) {
    if (!conn_ || uuid.empty()) return IDEVICE_ERR_INVALID_ARG;
    PlistDict req;
    req["MessageType"] = "Remove";
    req["ProfileID"]   = std::string(uuid);
    PlistValue resp;
    idevice_status_t st = plist_rpc_pg(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (auto* s = resp.find("Status"); s && s->as_int() && *s->as_int() != 0) return IDEVICE_ERR_PROTOCOL;
    return IDEVICE_OK;
}

std::string ProfileManagerClient::to_json(const std::vector<DeviceProfileInfo>& profiles) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < profiles.size(); ++i) {
        const auto& p = profiles[i];
        os << "  {\"uuid\":\"" << json_esc_pg(p.uuid)
           << "\",\"name\":\"" << json_esc_pg(p.name)
           << "\",\"type\":\"" << json_esc_pg(p.type)
           << "\",\"team_id\":\"" << json_esc_pg(p.team_id)
           << "\",\"expiration\":\"" << json_esc_pg(p.expiration) << "\"}";
        if (i + 1 < profiles.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

/* ── LocationSimulatorClient ────────────────────────────────────────── */

std::unique_ptr<LocationSimulatorClient> LocationSimulatorClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) { if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG; return nullptr; }
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) { if (out_err) *out_err = err; return nullptr; }
    LockdownService svc{};
    err = ld->start_service("com.apple.dt.simulatelocation", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) { if (out_err) *out_err = err; return nullptr; }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<LocationSimulatorClient>(std::move(conn));
}

LocationSimulatorClient::LocationSimulatorClient(std::shared_ptr<MuxConnection> conn) : conn_(std::move(conn)) {}
LocationSimulatorClient::~LocationSimulatorClient() { if (conn_) conn_->close(); }

idevice_status_t LocationSimulatorClient::set_location(double latitude, double longitude, uint32_t timeout_ms) {
    if (!conn_) return IDEVICE_ERR_CLOSED;
    char lat_s[64], lon_s[64];
    std::snprintf(lat_s, sizeof(lat_s), "%.6f", latitude);
    std::snprintf(lon_s, sizeof(lon_s), "%.6f", longitude);

    /* Apple com.apple.dt.simulatelocation wire format:
     * be32(0) + be32(len(lat)) + lat_ascii + be32(len(lon)) + lon_ascii */
    const uint32_t lat_len = static_cast<uint32_t>(std::strlen(lat_s));
    const uint32_t lon_len = static_cast<uint32_t>(std::strlen(lon_s));
    std::vector<uint8_t> pkt(4 + 4 + lat_len + 4 + lon_len);
    size_t p = 0;
    write_be32(pkt.data() + p, 0u); p += 4;
    write_be32(pkt.data() + p, lat_len); p += 4;
    std::memcpy(pkt.data() + p, lat_s, lat_len); p += lat_len;
    write_be32(pkt.data() + p, lon_len); p += 4;
    std::memcpy(pkt.data() + p, lon_s, lon_len);

    size_t sent = 0;
    return conn_->send(pkt, sent, timeout_ms);
}

idevice_status_t LocationSimulatorClient::clear_location(uint32_t timeout_ms) {
    if (!conn_) return IDEVICE_ERR_CLOSED;
    uint8_t pkt[4] = {};
    write_be32(pkt, 1u); /* Stop simulation */
    size_t sent = 0;
    return conn_->send(pkt, sent, timeout_ms);
}

} // namespace idevice
