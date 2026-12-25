/**
 * @file dev_tools.cpp
 * @brief Clean-room Apple mobile_image_mounter & Process/App Inspector implementation.
 */

#include "dev_tools.hpp"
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

bool recv_exact_dt(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

idevice_status_t plist_rpc_dt(MuxConnection& conn, const PlistDict& req, PlistValue& out_resp, uint32_t timeout_ms) {
    std::string xml = plist_to_xml(PlistValue(req));
    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());
    size_t sent = 0;
    idevice_status_t st = conn.send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t hdr[4] = {};
    if (!recv_exact_dt(conn, hdr, 4, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    uint32_t rlen = read_be32(hdr);
    if (rlen == 0 || rlen > 8u * 1024u * 1024u) return IDEVICE_ERR_PROTOCOL;
    std::vector<uint8_t> raw(rlen);
    if (!recv_exact_dt(conn, raw.data(), rlen, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    auto parsed = plist_parse(raw);
    if (!parsed || !parsed->is_dict()) return IDEVICE_ERR_PROTOCOL;
    out_resp = std::move(*parsed);
    return IDEVICE_OK;
}

std::string bytes_to_hex(const std::vector<uint8_t>& b) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(b.size() * 2);
    for (uint8_t c : b) {
        out.push_back(kHex[(c >> 4) & 0x0Fu]);
        out.push_back(kHex[c & 0x0Fu]);
    }
    return out;
}

std::string json_esc_dt(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

bool read_all_bytes(const std::string& path, std::vector<uint8_t>& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return false;
    ifs.seekg(0, std::ios::end);
    auto sz = ifs.tellg();
    ifs.seekg(0, std::ios::beg);
    if (sz < 0) return false;
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) ifs.read(reinterpret_cast<char*>(out.data()), sz);
    return ifs.good() || ifs.eof();
}

} // namespace

/* ── ImageMounterClient ─────────────────────────────────────────────── */

std::unique_ptr<ImageMounterClient> ImageMounterClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) { if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG; return nullptr; }
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) { if (out_err) *out_err = err; return nullptr; }
    LockdownService svc{};
    err = ld->start_service("com.apple.mobile.mobile_image_mounter", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) { if (out_err) *out_err = err; return nullptr; }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<ImageMounterClient>(std::move(conn));
}

ImageMounterClient::ImageMounterClient(std::shared_ptr<MuxConnection> conn) : conn_(std::move(conn)) {}
ImageMounterClient::~ImageMounterClient() { if (conn_) conn_->close(); }

idevice_status_t ImageMounterClient::lookup_images(
    std::string_view image_type,
    std::vector<MountedImageInfo>& out_images,
    uint32_t timeout_ms)
{
    out_images.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;
    PlistDict req;
    req["Command"]   = "LookupImage";
    req["ImageType"] = image_type.empty() ? std::string("Developer") : std::string(image_type);
    PlistValue resp;
    idevice_status_t st = plist_rpc_dt(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

    if (const auto* sigs = resp.find("ImageSignature"); sigs && sigs->as_array()) {
        for (const auto& item : *sigs->as_array()) {
            MountedImageInfo mi;
            mi.image_type = image_type.empty() ? "Developer" : std::string(image_type);
            if (item.as_data()) mi.signature_hex = bytes_to_hex(*item.as_data());
            else mi.signature_hex = item.to_display_string();
            out_images.push_back(std::move(mi));
        }
    }
    return IDEVICE_OK;
}

idevice_status_t ImageMounterClient::mount_image(
    const std::string& dmg_path,
    const std::string& signature_path,
    std::string_view image_type,
    uint32_t timeout_ms)
{
    if (!conn_) return IDEVICE_ERR_CLOSED;
    std::vector<uint8_t> dmg_bytes, sig_bytes;
    if (!read_all_bytes(dmg_path, dmg_bytes) || dmg_bytes.empty()) return IDEVICE_ERR_NOT_FOUND;
    if (!signature_path.empty()) {
        if (!read_all_bytes(signature_path, sig_bytes)) return IDEVICE_ERR_NOT_FOUND;
    } else {
        const char* stub = "CIDERBUS-DEV-SIG";
        sig_bytes.assign(stub, stub + std::strlen(stub));
    }

    const std::string itype = image_type.empty() ? "Developer" : std::string(image_type);
    PlistDict recv_req;
    recv_req["Command"]        = "ReceiveBytes";
    recv_req["ImageType"]      = itype;
    recv_req["ImageSize"]      = static_cast<int64_t>(dmg_bytes.size());
    recv_req["ImageSignature"] = sig_bytes;
    PlistValue resp;
    idevice_status_t st = plist_rpc_dt(*conn_, recv_req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;

    /* Send raw image bytes */
    size_t off = 0;
    while (off < dmg_bytes.size()) {
        size_t chunk = dmg_bytes.size() - off;
        if (chunk > 32768u) chunk = 32768u;
        size_t sent = 0;
        st = conn_->send(std::span<const uint8_t>(dmg_bytes.data() + off, chunk), sent, timeout_ms);
        if (st != IDEVICE_OK) return st;
        off += chunk;
    }

    /* Read ReceiveBytesComplete */
    uint8_t hdr[4] = {};
    if (!recv_exact_dt(*conn_, hdr, 4, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    uint32_t rlen = read_be32(hdr);
    if (rlen == 0 || rlen > 4u * 1024u * 1024u) return IDEVICE_ERR_PROTOCOL;
    std::vector<uint8_t> raw(rlen);
    if (!recv_exact_dt(*conn_, raw.data(), rlen, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;

    PlistDict mount_req;
    mount_req["Command"]        = "MountImage";
    mount_req["ImageType"]      = itype;
    mount_req["ImagePath"]      = "/private/var/mobile/Media/PublicStaging/staging.dimage";
    mount_req["ImageSignature"] = sig_bytes;
    st = plist_rpc_dt(*conn_, mount_req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

idevice_status_t ImageMounterClient::unmount_image(std::string_view mount_path, uint32_t timeout_ms) {
    if (!conn_) return IDEVICE_ERR_CLOSED;
    PlistDict req;
    req["Command"]   = "UnmountImage";
    req["MountPath"] = mount_path.empty() ? std::string("/Developer") : std::string(mount_path);
    PlistValue resp;
    idevice_status_t st = plist_rpc_dt(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

std::string ImageMounterClient::to_json(const std::vector<MountedImageInfo>& images) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < images.size(); ++i) {
        os << "  {\"type\":\"" << json_esc_dt(images[i].image_type)
           << "\",\"signature\":\"" << json_esc_dt(images[i].signature_hex) << "\"}";
        if (i + 1 < images.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

/* ── ProcessInspectorClient ─────────────────────────────────────────── */

std::unique_ptr<ProcessInspectorClient> ProcessInspectorClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) { if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG; return nullptr; }
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) { if (out_err) *out_err = err; return nullptr; }
    LockdownService svc{};
    err = ld->start_service("com.apple.instruments.remoteserver", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) { if (out_err) *out_err = err; return nullptr; }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<ProcessInspectorClient>(std::move(conn));
}

ProcessInspectorClient::ProcessInspectorClient(std::shared_ptr<MuxConnection> conn) : conn_(std::move(conn)) {}
ProcessInspectorClient::~ProcessInspectorClient() { if (conn_) conn_->close(); }

idevice_status_t ProcessInspectorClient::list_processes(
    std::vector<DeviceProcessInfo>& out_procs,
    uint32_t timeout_ms)
{
    out_procs.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;
    PlistDict req;
    req["Command"] = "ListProcesses";
    PlistValue resp;
    idevice_status_t st = plist_rpc_dt(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (const auto* arr = resp.find("Processes"); arr && arr->as_array()) {
        for (const auto& item : *arr->as_array()) {
            if (!item.is_dict()) continue;
            DeviceProcessInfo p;
            if (auto* v = item.find("PID"); v && v->as_int()) p.pid = static_cast<int>(*v->as_int());
            if (auto* v = item.find("Name"); v && v->as_string()) p.name = *v->as_string();
            if (auto* v = item.find("BundleID"); v && v->as_string()) p.bundle_id = *v->as_string();
            if (auto* v = item.find("IsApplication"); v && v->as_bool()) p.is_application = *v->as_bool();
            out_procs.push_back(std::move(p));
        }
    }
    return IDEVICE_OK;
}

idevice_status_t ProcessInspectorClient::launch_app(std::string_view bundle_id, int& out_pid, uint32_t timeout_ms) {
    out_pid = 0;
    if (!conn_ || bundle_id.empty()) return IDEVICE_ERR_INVALID_ARG;
    PlistDict req;
    req["Command"]  = "LaunchApp";
    req["BundleID"] = std::string(bundle_id);
    PlistValue resp;
    idevice_status_t st = plist_rpc_dt(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (resp.find("Error") != nullptr) return IDEVICE_ERR_PROTOCOL;
    if (auto* v = resp.find("PID"); v && v->as_int()) out_pid = static_cast<int>(*v->as_int());
    return out_pid > 0 ? IDEVICE_OK : IDEVICE_ERR_PROTOCOL;
}

idevice_status_t ProcessInspectorClient::kill_process(int pid, uint32_t timeout_ms) {
    if (!conn_ || pid <= 0) return IDEVICE_ERR_INVALID_ARG;
    PlistDict req;
    req["Command"] = "KillProcess";
    req["PID"]     = static_cast<int64_t>(pid);
    PlistValue resp;
    idevice_status_t st = plist_rpc_dt(*conn_, req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    return resp.find("Error") ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

std::string ProcessInspectorClient::to_json(const std::vector<DeviceProcessInfo>& procs) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < procs.size(); ++i) {
        os << "  {\"pid\":" << procs[i].pid
           << ",\"name\":\"" << json_esc_dt(procs[i].name)
           << "\",\"bundle_id\":\"" << json_esc_dt(procs[i].bundle_id)
           << "\",\"is_app\":" << (procs[i].is_application ? "true" : "false") << "}";
        if (i + 1 < procs.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

} // namespace idevice
