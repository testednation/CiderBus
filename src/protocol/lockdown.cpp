/**
 * @file lockdown.cpp
 * @brief Clean-room Apple lockdownd protocol client over USBMux (port 62078),
 *        backed by the recursive XML & Binary (bplist00) Plist parser/serializer.
 */

#include "lockdown.hpp"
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

bool recv_exact_tls(TlsChannel& tls, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got_total = 0;
    while (got_total < len) {
        size_t chunk = 0;
        err = tls.recv(std::span<uint8_t>(dst + got_total, len - got_total), chunk, timeout_ms);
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
    : conn_(std::move(conn)),
      tls_(std::make_unique<TlsChannel>(conn_)) {}

LockdownClient::~LockdownClient() {
    if (tls_) tls_->shutdown();
    if (conn_) conn_->close();
}

idevice_status_t LockdownClient::rpc_plist(
    const std::string& request_xml,
    std::string& response_xml,
    uint32_t timeout_ms)
{
    response_xml.clear();
    if (!conn_ || !tls_) return IDEVICE_ERR_CLOSED;

    std::vector<uint8_t> pkt(4 + request_xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(request_xml.size()));
    std::memcpy(pkt.data() + 4, request_xml.data(), request_xml.size());

    size_t sent = 0;
    idevice_status_t st = tls_->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t len_buf[4] = {};
    if (!recv_exact_tls(*tls_, len_buf, sizeof(len_buf), timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }
    const uint32_t resp_len = read_be32(len_buf);
    if (resp_len == 0 || resp_len > 4 * 1024 * 1024) {
        return IDEVICE_ERR_PROTOCOL;
    }

    response_xml.resize(resp_len);
    if (!recv_exact_tls(*tls_, reinterpret_cast<uint8_t*>(response_xml.data()), resp_len, timeout_ms, st)) {
        return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    }
    return IDEVICE_OK;
}

PlistValue PairRecord::to_plist() const {
    PlistDict d;
    d["HostID"]            = host_id;
    d["SystemBUID"]        = system_buid;
    d["HostCertificate"]   = host_certificate;
    d["DeviceCertificate"] = device_certificate;
    d["RootCertificate"]   = root_certificate;
    if (!host_private_key.empty()) d["HostPrivateKey"] = host_private_key;
    if (!root_private_key.empty()) d["RootPrivateKey"] = root_private_key;
    if (!escrow_bag.empty()) {
        d["EscrowBag"] = escrow_bag;
    }
    return PlistValue(std::move(d));
}

bool PairRecord::from_plist(const PlistValue& v, PairRecord& out) {
    if (!v.is_dict()) return false;
    if (auto* p = v.find("HostID"); p && p->as_string()) out.host_id = *p->as_string();
    if (auto* p = v.find("SystemBUID"); p && p->as_string()) out.system_buid = *p->as_string();
    if (auto* p = v.find("HostCertificate"); p && p->as_data()) out.host_certificate = *p->as_data();
    if (auto* p = v.find("HostPrivateKey"); p && p->as_data()) out.host_private_key = *p->as_data();
    if (auto* p = v.find("DeviceCertificate"); p && p->as_data()) out.device_certificate = *p->as_data();
    if (auto* p = v.find("RootCertificate"); p && p->as_data()) out.root_certificate = *p->as_data();
    if (auto* p = v.find("RootPrivateKey"); p && p->as_data()) out.root_private_key = *p->as_data();
    if (auto* p = v.find("EscrowBag"); p && p->as_data()) out.escrow_bag = *p->as_data();
    return !out.host_id.empty();
}

idevice_status_t LockdownClient::rpc_dict(
    const PlistDict& req,
    PlistValue& out_resp,
    uint32_t timeout_ms)
{
    std::string raw_resp;
    idevice_status_t st = rpc_plist(plist_to_xml(PlistValue(req)), raw_resp, timeout_ms);
    if (st != IDEVICE_OK) return st;

    auto parsed = plist_parse(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(raw_resp.data()), raw_resp.size()));
    if (!parsed || !parsed->is_dict()) return IDEVICE_ERR_PROTOCOL;
    out_resp = std::move(*parsed);
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::query_type(std::string& out_type, uint32_t timeout_ms) {
    PlistDict req;
    req["Label"]   = "CiderBus";
    req["Request"] = "QueryType";

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;

    const auto* t = resp.find("Type");
    if (!t) return IDEVICE_ERR_PROTOCOL;
    out_type = t->to_display_string();
    return out_type.empty() ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::get_value_plist(
    std::string_view domain,
    std::string_view key,
    PlistValue& out_value,
    uint32_t timeout_ms)
{
    PlistDict req;
    req["Label"]   = "CiderBus";
    req["Request"] = "GetValue";
    if (!domain.empty()) req["Domain"] = std::string(domain);
    if (!key.empty())    req["Key"]    = std::string(key);

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

    const auto* v = resp.find("Value");
    if (!v) {
        out_value = PlistValue{};
        return IDEVICE_OK;
    }
    out_value = *v;
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::get_value(
    std::string_view domain,
    std::string_view key,
    std::string& out_value,
    uint32_t timeout_ms)
{
    PlistValue val;
    idevice_status_t st = get_value_plist(domain, key, val, timeout_ms);
    if (st != IDEVICE_OK) return st;
    out_value = val.is_null() ? std::string{} : val.to_display_string();
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::set_value(
    std::string_view domain,
    std::string_view key,
    const PlistValue& value,
    uint32_t timeout_ms)
{
    PlistDict req;
    req["Label"]   = "CiderBus";
    req["Request"] = "SetValue";
    if (!domain.empty()) req["Domain"] = std::string(domain);
    if (!key.empty())    req["Key"]    = std::string(key);
    req["Value"] = value;

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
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

idevice_status_t LockdownClient::get_battery_info(BatteryInfo& out_battery, uint32_t timeout_ms) {
    out_battery = {};
    PlistValue val;
    idevice_status_t st = get_value_plist("com.apple.mobile.battery", "", val, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (!val.is_dict()) return IDEVICE_ERR_PROTOCOL;

    if (auto* p = val.find("BatteryCurrentCapacity"); p && p->as_int()) {
        out_battery.current_capacity = static_cast<int>(*p->as_int());
    }
    if (auto* p = val.find("BatteryIsCharging"); p && p->as_bool()) {
        out_battery.is_charging = *p->as_bool();
    }
    if (auto* p = val.find("FullyCharged"); p && p->as_bool()) {
        out_battery.fully_charged = *p->as_bool();
    }
    if (auto* p = val.find("ExternalConnected"); p && p->as_bool()) {
        out_battery.external_connected = *p->as_bool();
    }
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::enter_recovery(uint32_t timeout_ms) {
    PlistDict req;
    req["Label"]   = "CiderBus";
    req["Request"] = "EnterRecovery";

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::pair(PairRecord& in_out_record, uint32_t timeout_ms) {
    if (in_out_record.host_certificate.empty() ||
        in_out_record.root_certificate.empty() ||
        in_out_record.device_certificate.empty()) {
        std::vector<uint8_t> dev_pub_key;
        PlistValue pub_val;
        if (get_value_plist("", "DevicePublicKey", pub_val, timeout_ms) == IDEVICE_OK &&
            pub_val.as_data()) {
            dev_pub_key = *pub_val.as_data();
        }
        TlsCertBundle bundle;
        if (generate_pair_certificates(dev_pub_key, bundle)) {
            if (in_out_record.root_certificate.empty())   in_out_record.root_certificate   = std::move(bundle.root_cert_pem);
            if (in_out_record.root_private_key.empty())   in_out_record.root_private_key   = std::move(bundle.root_key_pem);
            if (in_out_record.host_certificate.empty())   in_out_record.host_certificate   = std::move(bundle.host_cert_pem);
            if (in_out_record.host_private_key.empty())   in_out_record.host_private_key   = std::move(bundle.host_key_pem);
            if (in_out_record.device_certificate.empty()) in_out_record.device_certificate = std::move(bundle.device_cert_pem);
        }
    }

    PlistDict opts;
    opts["ExtendedPairingErrors"] = true;

    PlistDict req;
    req["Label"]          = "CiderBus";
    req["Request"]        = "Pair";
    req["PairRecord"]     = in_out_record.to_plist();
    req["PairingOptions"] = PlistValue(std::move(opts));

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

    if (auto* bag = resp.find("EscrowBag"); bag && bag->as_data()) {
        in_out_record.escrow_bag = *bag->as_data();
    }
    return IDEVICE_OK;
}

idevice_status_t LockdownClient::validate_pair(const PairRecord& record, uint32_t timeout_ms) {
    PlistDict req;
    req["Label"]      = "CiderBus";
    req["Request"]    = "ValidatePair";
    req["PairRecord"] = record.to_plist();

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::unpair(const PairRecord& record, uint32_t timeout_ms) {
    PlistDict req;
    req["Label"]      = "CiderBus";
    req["Request"]    = "Unpair";
    req["PairRecord"] = record.to_plist();

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::start_session(
    const PairRecord& record,
    std::string& out_session_id,
    bool& out_enable_ssl,
    uint32_t timeout_ms)
{
    out_session_id.clear();
    out_enable_ssl = false;

    PlistDict req;
    req["Label"]      = "CiderBus";
    req["Request"]    = "StartSession";
    req["HostID"]     = record.host_id;
    req["SystemBUID"] = record.system_buid;

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

    if (auto* sid = resp.find("SessionID"); sid && sid->as_string()) {
        out_session_id = *sid->as_string();
    }
    if (auto* ssl = resp.find("EnableSessionSSL"); ssl && ssl->as_bool()) {
        out_enable_ssl = *ssl->as_bool();
    }
    return out_session_id.empty() ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::upgrade_session_tls(
    const PairRecord& record,
    uint32_t timeout_ms,
    bool allow_mock_fallback)
{
    if (!tls_) return IDEVICE_ERR_CLOSED;
    return tls_->upgrade_to_tls(
        record.host_certificate,
        record.host_private_key,
        record.root_certificate,
        timeout_ms,
        allow_mock_fallback);
}

bool LockdownClient::is_tls_active() const noexcept {
    return tls_ && tls_->is_tls_active();
}

std::string LockdownClient::tls_backend() const {
    return tls_ ? tls_->backend() : tls_backend_name();
}

idevice_status_t LockdownClient::stop_session(const std::string& session_id, uint32_t timeout_ms) {
    PlistDict req;
    req["Label"]     = "CiderBus";
    req["Request"]   = "StopSession";
    req["SessionID"] = session_id;

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t LockdownClient::start_service(
    std::string_view service_name,
    LockdownService& out_service,
    uint32_t timeout_ms)
{
    out_service = {};
    out_service.service_name = std::string(service_name);

    PlistDict req;
    req["Label"]   = "CiderBus";
    req["Request"] = "StartService";
    req["Service"] = std::string(service_name);

    PlistValue resp;
    idevice_status_t st = rpc_dict(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

    auto* port_val = resp.find("Port");
    auto port_opt = port_val ? port_val->as_int() : std::nullopt;
    if (!port_opt || *port_opt <= 0 || *port_opt > 65535) {
        return IDEVICE_ERR_PROTOCOL;
    }
    out_service.port = static_cast<uint16_t>(*port_opt);
    if (auto* ssl = resp.find("EnableServiceSSL"); ssl && ssl->as_bool()) {
        out_service.enable_ssl = *ssl->as_bool();
    }
    return IDEVICE_OK;
}

} // namespace idevice
