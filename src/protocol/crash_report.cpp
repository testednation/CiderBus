/**
 * @file crash_report.cpp
 * @brief Clean-room Apple com.apple.crashreportcopymobile client & pure-C++ ZIP exporter.
 */

#include "crash_report.hpp"
#include "lockdown.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>

namespace idevice {

namespace {

std::string to_lower_cr(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

uint32_t crc32_zip(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320u & static_cast<uint32_t>(-(static_cast<int32_t>(crc & 1u))));
        }
    }
    return ~crc;
}

void push_le16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
}

void push_le32(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
}

std::string json_esc_cr(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

} // namespace

std::unique_ptr<CrashReportClient> CrashReportClient::connect(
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
    LockdownService svc{};
    err = ld->start_service("com.apple.crashreportcopymobile", svc, timeout_ms);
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
    return std::make_unique<CrashReportClient>(std::make_unique<AfcClient>(std::move(conn)));
}

CrashReportClient::CrashReportClient(std::unique_ptr<AfcClient> afc)
    : afc_(std::move(afc)) {}

idevice_status_t CrashReportClient::list_reports(
    std::vector<CrashReportEntry>& out_reports,
    std::string_view filter,
    uint32_t timeout_ms)
{
    out_reports.clear();
    if (!afc_) return IDEVICE_ERR_CLOSED;

    const std::string filt_l = to_lower_cr(filter);

    std::vector<std::string> dirs_to_scan = {"/"};
    while (!dirs_to_scan.empty()) {
        std::string dir = std::move(dirs_to_scan.back());
        dirs_to_scan.pop_back();

        std::vector<std::string> names;
        idevice_status_t st = afc_->read_directory(dir, names, timeout_ms);
        if (st != IDEVICE_OK) continue;

        for (const auto& name : names) {
            if (name == "." || name == "..") continue;
            std::string full = (dir == "/") ? ("/" + name) : (dir + "/" + name);
            AfcFileInfo info{};
            if (afc_->get_file_info(full, info, timeout_ms) != IDEVICE_OK) continue;
            if (info.is_dir) {
                dirs_to_scan.push_back(full);
            } else {
                std::string nl = to_lower_cr(name);
                if (!filt_l.empty() && nl.find(filt_l) == std::string::npos) continue;
                CrashReportEntry e;
                e.path = full;
                e.name = name;
                e.size = info.size;
                out_reports.push_back(std::move(e));
            }
        }
    }
    std::sort(out_reports.begin(), out_reports.end(),
              [](const CrashReportEntry& a, const CrashReportEntry& b) { return a.path < b.path; });
    return IDEVICE_OK;
}

idevice_status_t CrashReportClient::read_report(
    std::string_view remote_path,
    std::vector<uint8_t>& out_data,
    uint32_t timeout_ms)
{
    if (!afc_) return IDEVICE_ERR_CLOSED;
    return afc_->read_file(remote_path, out_data, nullptr, timeout_ms);
}

idevice_status_t CrashReportClient::export_zip(
    const std::string& dest_zip_path,
    std::string_view filter,
    size_t* out_count,
    uint32_t timeout_ms)
{
    std::vector<CrashReportEntry> list;
    idevice_status_t st = list_reports(list, filter, timeout_ms);
    if (st != IDEVICE_OK) return st;

    std::vector<uint8_t> zip;
    std::vector<uint8_t> central_dir;
    uint16_t count = 0;

    for (const auto& r : list) {
        std::vector<uint8_t> data;
        if (read_report(r.path, data, timeout_ms) != IDEVICE_OK) continue;

        std::string arc_name = r.path;
        while (!arc_name.empty() && arc_name[0] == '/') arc_name.erase(arc_name.begin());
        if (arc_name.empty()) arc_name = r.name;

        const uint32_t local_off = static_cast<uint32_t>(zip.size());
        const uint32_t crc = crc32_zip(data.data(), data.size());
        const uint32_t sz  = static_cast<uint32_t>(data.size());
        const uint16_t nlen = static_cast<uint16_t>(arc_name.size());

        /* Local file header (PK\x03\x04) */
        push_le32(zip, 0x04034B50u);
        push_le16(zip, 20);
        push_le16(zip, 0);
        push_le16(zip, 0); /* STORE */
        push_le16(zip, 0);
        push_le16(zip, 0);
        push_le32(zip, crc);
        push_le32(zip, sz);
        push_le32(zip, sz);
        push_le16(zip, nlen);
        push_le16(zip, 0);
        zip.insert(zip.end(), arc_name.begin(), arc_name.end());
        zip.insert(zip.end(), data.begin(), data.end());

        /* Central directory header (PK\x01\x02) */
        push_le32(central_dir, 0x02014B50u);
        push_le16(central_dir, 20);
        push_le16(central_dir, 20);
        push_le16(central_dir, 0);
        push_le16(central_dir, 0);
        push_le16(central_dir, 0);
        push_le16(central_dir, 0);
        push_le32(central_dir, crc);
        push_le32(central_dir, sz);
        push_le32(central_dir, sz);
        push_le16(central_dir, nlen);
        push_le16(central_dir, 0);
        push_le16(central_dir, 0);
        push_le16(central_dir, 0);
        push_le16(central_dir, 0);
        push_le32(central_dir, 0);
        push_le32(central_dir, local_off);
        central_dir.insert(central_dir.end(), arc_name.begin(), arc_name.end());
        ++count;
    }

    const uint32_t cd_off  = static_cast<uint32_t>(zip.size());
    const uint32_t cd_size = static_cast<uint32_t>(central_dir.size());
    zip.insert(zip.end(), central_dir.begin(), central_dir.end());

    /* End of central directory (PK\x05\x06) */
    push_le32(zip, 0x06054B50u);
    push_le16(zip, 0);
    push_le16(zip, 0);
    push_le16(zip, count);
    push_le16(zip, count);
    push_le32(zip, cd_size);
    push_le32(zip, cd_off);
    push_le16(zip, 0);

    std::ofstream ofs(dest_zip_path, std::ios::binary | std::ios::trunc);
    if (!ofs) return IDEVICE_ERR_IO;
    ofs.write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
    if (out_count) *out_count = count;
    return ofs.good() ? IDEVICE_OK : IDEVICE_ERR_IO;
}

std::string CrashReportClient::to_json(const std::vector<CrashReportEntry>& reports) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < reports.size(); ++i) {
        os << "  {\"path\":\"" << json_esc_cr(reports[i].path)
           << "\",\"name\":\"" << json_esc_cr(reports[i].name)
           << "\",\"size\":" << reports[i].size << "}";
        if (i + 1 < reports.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

} // namespace idevice
