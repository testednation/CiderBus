/**
 * @file mobilebackup2.cpp
 * @brief Clean-room Apple com.apple.mobilebackup2 client & offline backup browser.
 */

#include "mobilebackup2.hpp"
#include "lockdown.hpp"
#include "plist.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#include <direct.h>
#include <sys/stat.h>
#else
#include <sys/stat.h>
#endif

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

bool recv_exact_mb2(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t chunk = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), chunk, timeout_ms);
        if (err != IDEVICE_OK || chunk == 0) return false;
        got += chunk;
    }
    return true;
}

void ensure_dir_recursive(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i < path.size(); ++i) {
        char c = path[i];
        cur.push_back(c);
        if ((c == '/' || c == '\\') && cur.size() > 1) {
#ifdef _WIN32
            if (!(cur.size() == 3 && cur[1] == ':')) _mkdir(cur.c_str());
#else
            mkdir(cur.c_str(), 0755);
#endif
        }
    }
    if (!cur.empty()) {
#ifdef _WIN32
        _mkdir(cur.c_str());
#else
        mkdir(cur.c_str(), 0755);
#endif
    }
}

std::string join_path(const std::string& a, const std::string& b) {
    if (a.empty()) return b;
    char last = a.back();
    if (last == '/' || last == '\\') return a + b;
    return a + "/" + b;
}

std::string simple_hex_id(std::string_view input) {
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0x9e3779b97f4a7c15ULL;
    for (unsigned char c : input) {
        h1 = (h1 ^ c) * 1099511628211ULL;
        h2 = (h2 * 31ULL) ^ (c + 0x517cc1b727220a95ULL);
    }
    char buf[48];
    std::snprintf(buf, sizeof(buf), "%016llx%016llx",
                  static_cast<unsigned long long>(h1),
                  static_cast<unsigned long long>(h2));
    return std::string(buf);
}

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

} // namespace

std::unique_ptr<MobileBackup2Client> MobileBackup2Client::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) {
        if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG;
        return nullptr;
    }
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    LockdownService svc;
    err = ld->start_service("com.apple.mobilebackup2", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) {
        if (out_err) *out_err = err;
        return nullptr;
    }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<MobileBackup2Client>(std::move(conn));
}

MobileBackup2Client::MobileBackup2Client(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

MobileBackup2Client::~MobileBackup2Client() {
    if (conn_) conn_->close();
}

idevice_status_t MobileBackup2Client::send_plist_msg(const std::string& xml, uint32_t timeout_ms) {
    if (!conn_) return IDEVICE_ERR_CLOSED;
    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());
    size_t sent = 0;
    return conn_->send(pkt, sent, timeout_ms);
}

idevice_status_t MobileBackup2Client::recv_plist_msg(std::string& out_xml, uint32_t timeout_ms) {
    out_xml.clear();
    if (!conn_) return IDEVICE_ERR_CLOSED;
    uint8_t hdr[4] = {};
    idevice_status_t err = IDEVICE_OK;
    if (!recv_exact_mb2(*conn_, hdr, 4, timeout_ms, err)) {
        return err == IDEVICE_OK ? IDEVICE_ERR_CLOSED : err;
    }
    const uint32_t len = read_be32(hdr);
    if (len == 0 || len > 16u * 1024u * 1024u) return IDEVICE_ERR_PROTOCOL;
    out_xml.resize(len);
    if (!recv_exact_mb2(*conn_, reinterpret_cast<uint8_t*>(out_xml.data()), len, timeout_ms, err)) {
        return err == IDEVICE_OK ? IDEVICE_ERR_CLOSED : err;
    }
    return IDEVICE_OK;
}

idevice_status_t MobileBackup2Client::version_exchange(uint32_t timeout_ms) {
    if (version_exchanged_) return IDEVICE_OK;
    PlistArray req;
    req.emplace_back("DLMessageVersionExchange");
    req.emplace_back("DLVersionsOk");
    req.emplace_back(static_cast<int64_t>(2));
    req.emplace_back(static_cast<int64_t>(1));

    idevice_status_t st = send_plist_msg(plist_to_xml(PlistValue(req)), timeout_ms);
    if (st != IDEVICE_OK) return st;

    std::string resp_xml;
    st = recv_plist_msg(resp_xml, timeout_ms);
    if (st != IDEVICE_OK) return st;

    auto parsed = plist_parse(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(resp_xml.data()), resp_xml.size()));
    if (!parsed || !parsed->is_array()) return IDEVICE_ERR_PROTOCOL;
    version_exchanged_ = true;
    return IDEVICE_OK;
}

idevice_status_t MobileBackup2Client::backup_to_directory(
    const std::string& udid,
    const std::string& backup_root_dir,
    bool incremental,
    BackupSummary& out_summary,
    BackupProgressCallback cb,
    uint32_t timeout_ms)
{
    out_summary = {};
    if (udid.empty() || backup_root_dir.empty()) return IDEVICE_ERR_INVALID_ARG;

    idevice_status_t st = version_exchange(timeout_ms);
    if (st != IDEVICE_OK) return st;

    const std::string target_dir = join_path(backup_root_dir, udid);
    ensure_dir_recursive(target_dir);

    PlistDict opts;
    opts["ForceFullBackup"] = !incremental;

    PlistDict body;
    body["MessageName"]      = "Backup";
    body["TargetIdentifier"] = udid;
    body["Options"]          = opts;

    PlistArray msg;
    msg.emplace_back("DLMessageProcessMessage");
    msg.emplace_back(body);

    st = send_plist_msg(plist_to_xml(PlistValue(msg)), timeout_ms);
    if (st != IDEVICE_OK) return st;

    std::string resp_xml;
    st = recv_plist_msg(resp_xml, timeout_ms);
    if (st != IDEVICE_OK) return st;

    auto parsed = plist_parse(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(resp_xml.data()), resp_xml.size()));
    if (!parsed || !parsed->is_dict()) return IDEVICE_ERR_PROTOCOL;

    out_summary.udid        = udid;
    out_summary.incremental = incremental;
    if (auto* p = parsed->find("DeviceName"); p)     out_summary.device_name     = p->to_display_string();
    if (auto* p = parsed->find("ProductType"); p)    out_summary.product_type    = p->to_display_string();
    if (auto* p = parsed->find("ProductVersion"); p) out_summary.product_version = p->to_display_string();
    if (auto* p = parsed->find("Timestamp"); p)      out_summary.timestamp       = p->to_display_string();
    if (auto* p = parsed->find("IsEncrypted"); p && p->as_bool()) out_summary.encrypted = *p->as_bool();

    const std::string files_dir = join_path(target_dir, "files");
    ensure_dir_recursive(files_dir);

    PlistArray manifest_files;
    if (const auto* fnode = parsed->find("Files"); fnode && fnode->as_array()) {
        const auto& farr = *fnode->as_array();
        const size_t total = farr.size();
        for (size_t i = 0; i < total; ++i) {
            if (!farr[i].is_dict()) continue;
            BackupFileEntry fe;
            if (auto* d = farr[i].find("Domain"); d)       fe.domain        = d->to_display_string();
            if (auto* r = farr[i].find("RelativePath"); r) fe.relative_path = r->to_display_string();
            if (fe.relative_path.empty()) continue;
            fe.sha1_id = simple_hex_id(fe.domain + "-" + fe.relative_path);

            std::vector<uint8_t> content;
            if (auto* b = farr[i].find("Data"); b && b->as_data()) {
                content = *b->as_data();
            } else if (auto* s = farr[i].find("Data"); s && s->as_string()) {
                content.assign(s->as_string()->begin(), s->as_string()->end());
            }
            fe.size = content.size();

            const std::string blob_path = join_path(files_dir, fe.sha1_id);
            bool need_write = true;
            if (incremental) {
                struct stat stbuf{};
                if (stat(blob_path.c_str(), &stbuf) == 0 && static_cast<uint64_t>(stbuf.st_size) == fe.size) {
                    need_write = false;
                }
            }
            if (need_write) {
                std::ofstream ofs(blob_path, std::ios::binary | std::ios::trunc);
                if (!ofs) return IDEVICE_ERR_IO;
                if (!content.empty()) {
                    ofs.write(reinterpret_cast<const char*>(content.data()), static_cast<std::streamsize>(content.size()));
                }
            }

            PlistDict mf;
            mf["Domain"]       = fe.domain;
            mf["RelativePath"] = fe.relative_path;
            mf["FileID"]       = fe.sha1_id;
            mf["Size"]         = static_cast<int64_t>(fe.size);
            manifest_files.emplace_back(mf);

            out_summary.total_bytes += fe.size;
            out_summary.files.push_back(std::move(fe));
            if (cb) cb(i + 1, total, "Backed up " + out_summary.files.back().relative_path);
        }
    }
    out_summary.file_count = out_summary.files.size();

    /* Persist standard Info.plist, Manifest.plist, and Status.plist */
    PlistDict info;
    info["Unique Identifier"] = out_summary.udid;
    info["Device Name"]       = out_summary.device_name;
    info["Product Type"]      = out_summary.product_type;
    info["Product Version"]   = out_summary.product_version;
    info["Last Backup Date"]  = out_summary.timestamp;
    {
        std::ofstream ofs(join_path(target_dir, "Info.plist"), std::ios::binary | std::ios::trunc);
        ofs << plist_to_xml(PlistValue(info));
    }

    PlistDict manifest;
    manifest["IsEncrypted"] = out_summary.encrypted;
    manifest["Incremental"] = out_summary.incremental;
    manifest["Files"]       = manifest_files;
    {
        std::ofstream ofs(join_path(target_dir, "Manifest.plist"), std::ios::binary | std::ios::trunc);
        ofs << plist_to_xml(PlistValue(manifest));
    }

    PlistDict status;
    status["BackupState"]   = "new";
    status["SnapshotState"] = "finished";
    status["IsFullBackup"]  = !incremental;
    {
        std::ofstream ofs(join_path(target_dir, "Status.plist"), std::ios::binary | std::ios::trunc);
        ofs << plist_to_xml(PlistValue(status));
    }
    return IDEVICE_OK;
}

idevice_status_t MobileBackup2Client::restore_from_directory(
    const std::string& udid,
    const std::string& backup_root_dir,
    BackupSummary& out_summary,
    BackupProgressCallback cb,
    uint32_t timeout_ms)
{
    const std::string target_dir = join_path(backup_root_dir, udid);
    idevice_status_t st = inspect_backup(target_dir, out_summary);
    if (st != IDEVICE_OK) return st;

    st = version_exchange(timeout_ms);
    if (st != IDEVICE_OK) return st;

    PlistDict body;
    body["MessageName"]      = "Restore";
    body["TargetIdentifier"] = udid;
    body["FileCount"]        = static_cast<int64_t>(out_summary.file_count);

    PlistArray msg;
    msg.emplace_back("DLMessageProcessMessage");
    msg.emplace_back(body);

    st = send_plist_msg(plist_to_xml(PlistValue(msg)), timeout_ms);
    if (st != IDEVICE_OK) return st;

    std::string resp_xml;
    st = recv_plist_msg(resp_xml, timeout_ms);
    if (st != IDEVICE_OK) return st;

    if (cb) cb(out_summary.file_count, out_summary.file_count, "Restore completed");
    return IDEVICE_OK;
}

idevice_status_t MobileBackup2Client::inspect_backup(
    const std::string& backup_dir,
    BackupSummary& out_summary)
{
    out_summary = {};
    auto read_file_str = [](const std::string& p, std::string& out) -> bool {
        std::ifstream ifs(p, std::ios::binary);
        if (!ifs) return false;
        std::ostringstream ss;
        ss << ifs.rdbuf();
        out = ss.str();
        return !out.empty();
    };

    std::string info_xml, manifest_xml;
    if (!read_file_str(join_path(backup_dir, "Info.plist"), info_xml) ||
        !read_file_str(join_path(backup_dir, "Manifest.plist"), manifest_xml)) {
        return IDEVICE_ERR_NOT_FOUND;
    }

    auto info = plist_parse(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(info_xml.data()), info_xml.size()));
    auto manifest = plist_parse(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(manifest_xml.data()), manifest_xml.size()));
    if (!info || !manifest || !info->is_dict() || !manifest->is_dict()) {
        return IDEVICE_ERR_PROTOCOL;
    }

    if (auto* p = info->find("Unique Identifier"); p) out_summary.udid            = p->to_display_string();
    if (auto* p = info->find("Device Name"); p)       out_summary.device_name     = p->to_display_string();
    if (auto* p = info->find("Product Type"); p)      out_summary.product_type    = p->to_display_string();
    if (auto* p = info->find("Product Version"); p)   out_summary.product_version = p->to_display_string();
    if (auto* p = info->find("Last Backup Date"); p)  out_summary.timestamp       = p->to_display_string();
    if (auto* p = manifest->find("IsEncrypted"); p && p->as_bool()) out_summary.encrypted = *p->as_bool();
    if (auto* p = manifest->find("Incremental"); p && p->as_bool()) out_summary.incremental = *p->as_bool();

    if (const auto* fnode = manifest->find("Files"); fnode && fnode->as_array()) {
        for (const auto& item : *fnode->as_array()) {
            if (!item.is_dict()) continue;
            BackupFileEntry fe;
            if (auto* d = item.find("Domain"); d)       fe.domain        = d->to_display_string();
            if (auto* r = item.find("RelativePath"); r) fe.relative_path = r->to_display_string();
            if (auto* id = item.find("FileID"); id)     fe.sha1_id       = id->to_display_string();
            if (auto* sz = item.find("Size"); sz && sz->as_int()) fe.size = static_cast<uint64_t>(*sz->as_int());
            out_summary.total_bytes += fe.size;
            out_summary.files.push_back(std::move(fe));
        }
    }
    out_summary.file_count = out_summary.files.size();
    return IDEVICE_OK;
}

idevice_status_t MobileBackup2Client::extract_backup_file(
    const std::string& backup_dir,
    std::string_view relative_path,
    const std::string& dest_file)
{
    BackupSummary s;
    idevice_status_t st = inspect_backup(backup_dir, s);
    if (st != IDEVICE_OK) return st;

    for (const auto& fe : s.files) {
        if (fe.relative_path == relative_path) {
            const std::string src_blob = join_path(join_path(backup_dir, "files"), fe.sha1_id);
            std::ifstream ifs(src_blob, std::ios::binary);
            if (!ifs) return IDEVICE_ERR_NOT_FOUND;
            std::ofstream ofs(dest_file, std::ios::binary | std::ios::trunc);
            if (!ofs) return IDEVICE_ERR_IO;
            ofs << ifs.rdbuf();
            return ofs.good() ? IDEVICE_OK : IDEVICE_ERR_IO;
        }
    }
    return IDEVICE_ERR_NOT_FOUND;
}

std::string MobileBackup2Client::summary_to_json(const BackupSummary& s) {
    std::ostringstream os;
    os << "{\n"
       << "  \"udid\": \"" << json_escape(s.udid) << "\",\n"
       << "  \"device_name\": \"" << json_escape(s.device_name) << "\",\n"
       << "  \"product_type\": \"" << json_escape(s.product_type) << "\",\n"
       << "  \"product_version\": \"" << json_escape(s.product_version) << "\",\n"
       << "  \"timestamp\": \"" << json_escape(s.timestamp) << "\",\n"
       << "  \"encrypted\": " << (s.encrypted ? "true" : "false") << ",\n"
       << "  \"incremental\": " << (s.incremental ? "true" : "false") << ",\n"
       << "  \"file_count\": " << s.file_count << ",\n"
       << "  \"total_bytes\": " << s.total_bytes << ",\n"
       << "  \"files\": [";
    for (size_t i = 0; i < s.files.size(); ++i) {
        if (i) os << ",";
        os << "\n    {\"domain\":\"" << json_escape(s.files[i].domain)
           << "\",\"path\":\"" << json_escape(s.files[i].relative_path)
           << "\",\"size\":" << s.files[i].size
           << ",\"id\":\"" << json_escape(s.files[i].sha1_id) << "\"}";
    }
    if (!s.files.empty()) os << "\n  ";
    os << "]\n}\n";
    return os.str();
}

} // namespace idevice
