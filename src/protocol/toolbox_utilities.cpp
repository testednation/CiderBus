/**
 * @file toolbox_utilities.cpp
 * @brief Clean-room implementation of Junk Cleaner (#5), GPX Route Simulator (#7),
 *        Carrier Bundle .ipcc Updater (#8), OTA Deferral Profile Generator (#9),
 *        and Contact Deduplicator / Audiobook .m4b / Batch Photo Compressor (#10).
 */

#include "toolbox_utilities.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <direct.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#include "afc.hpp"
#include "crash_report.hpp"
#include "explorer_bridge.hpp"
#include "house_arrest.hpp"
#include "install_proxy.hpp"
#include "plist.hpp"
#include "profiles_and_gps.hpp"

namespace idevice {

namespace {

std::string json_esc_tu(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

void ensure_dir_tu(const std::string& p) {
    if (p.empty()) return;
#ifdef _WIN32
    _mkdir(p.c_str());
#else
    mkdir(p.c_str(), 0755);
#endif
}

bool read_file_tu(const std::string& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

bool write_file_tu(const std::string& p, const std::vector<uint8_t>& data) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f.is_open()) return false;
    if (!data.empty()) f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(f);
}

std::string base_name_tu(const std::string& p) {
    auto pos = p.find_last_of("/\\");
    return (pos == std::string::npos) ? p : p.substr(pos + 1);
}

std::string lower_str_tu(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<std::string> list_local_files_tu(const std::string& dir) {
    std::vector<std::string> out;
#ifdef _WIN32
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA((dir + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                out.emplace_back(fd.cFileName);
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR* d = opendir(dir.c_str());
    if (d) {
        while (auto* ent = readdir(d)) {
            std::string n = ent->d_name;
            if (n == "." || n == "..") continue;
            struct stat st{};
            std::string full = dir + "/" + n;
            if (stat(full.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
                out.push_back(n);
            }
        }
        closedir(d);
    }
#endif
    std::sort(out.begin(), out.end());
    return out;
}

/* Strip JPEG COM / APPn metadata segments cleanly to save bytes without degrading pixels */
std::vector<uint8_t> strip_jpeg_metadata(const std::vector<uint8_t>& jpeg) {
    if (jpeg.size() < 4 || jpeg[0] != 0xFF || jpeg[1] != 0xD8) return jpeg;
    std::vector<uint8_t> out;
    out.reserve(jpeg.size());
    out.push_back(0xFF);
    out.push_back(0xD8);
    size_t i = 2;
    while (i + 1 < jpeg.size()) {
        if (jpeg[i] != 0xFF) {
            out.insert(out.end(), jpeg.begin() + static_cast<ptrdiff_t>(i), jpeg.end());
            break;
        }
        uint8_t marker = jpeg[i + 1];
        if (marker == 0xD9) { /* EOI */
            out.push_back(0xFF); out.push_back(0xD9);
            break;
        }
        if (marker == 0xDA) { /* SOS -> rest is scan entropy + EOI */
            out.insert(out.end(), jpeg.begin() + static_cast<ptrdiff_t>(i), jpeg.end());
            break;
        }
        if (i + 4 > jpeg.size()) break;
        uint16_t seg_len = static_cast<uint16_t>((jpeg[i + 2] << 8) | jpeg[i + 3]);
        if (seg_len < 2 || i + 2 + seg_len > jpeg.size()) {
            out.insert(out.end(), jpeg.begin() + static_cast<ptrdiff_t>(i), jpeg.end());
            break;
        }
        /* Drop EXIF/XMP/Comment APP1..APP15 (0xE1..0xEF) and COM (0xFE); preserve APP0 JFIF (0xE0) */
        bool drop = ((marker >= 0xE1 && marker <= 0xEF) || marker == 0xFE);
        if (!drop) {
            out.insert(out.end(), jpeg.begin() + static_cast<ptrdiff_t>(i),
                       jpeg.begin() + static_cast<ptrdiff_t>(i + 2 + seg_len));
        }
        i += 2 + seg_len;
    }
    return out;
}

} // namespace

/* ---- Feature #5: JunkCleaner ---- */

idevice_status_t JunkCleaner::scan_or_clean(
    std::shared_ptr<MuxSession> session,
    bool purge,
    JunkCleanReport& out_report,
    uint32_t timeout_ms)
{
    out_report = JunkCleanReport{};
    if (!session) return IDEVICE_ERR_INVALID_ARG;

    auto afc = AfcClient::connect(session, timeout_ms);
    if (!afc) return IDEVICE_ERR_IO;

    const std::vector<std::pair<std::string, std::string>> scan_dirs = {
        {"/PhotoData/Caches", "AFC Photo Cache"},
        {"/PublicStaging",    "PublicStaging Temp"},
        {"/Downloads",        "Downloads Temp"}
    };

    for (const auto& sd : scan_dirs) {
        std::vector<std::string> entries;
        if (afc->read_directory(sd.first, entries) != IDEVICE_OK) continue;
        for (const auto& name : entries) {
            if (name == "." || name == "..") continue;
            /* In /Downloads only touch .tmp/.log/.cache files so user downloads stay safe */
            std::string ln = lower_str_tu(name);
            bool is_temp_ext = (ln.size() >= 4 && (ln.substr(ln.size() - 4) == ".tmp" ||
                                                   ln.substr(ln.size() - 4) == ".log")) ||
                               (ln.size() >= 6 && ln.substr(ln.size() - 6) == ".cache");
            if (sd.first == "/Downloads" && !is_temp_ext) continue;

            std::string full = sd.first + "/" + name;
            AfcFileInfo fi{};
            if (afc->get_file_info(full, fi) != IDEVICE_OK || fi.is_dir) continue;
            JunkItem ji;
            ji.category = sd.second;
            ji.path     = full;
            ji.bytes    = fi.size;
            if (purge) {
                if (afc->remove_path(full) == IDEVICE_OK) {
                    ji.deleted = true;
                    ++out_report.files_removed;
                    out_report.bytes_freed += fi.size;
                }
            }
            ++out_report.files_found;
            out_report.bytes_reclaimable += fi.size;
            out_report.items.push_back(std::move(ji));
        }
    }

    /* Also scan Crash Reports */
    if (auto cr = CrashReportClient::connect(session, timeout_ms)) {
        std::vector<CrashReportEntry> reps;
        if (cr->list_reports(reps) == IDEVICE_OK) {
            for (const auto& r : reps) {
                JunkItem ji;
                ji.category = "Crash Reports";
                ji.path     = r.path;
                ji.bytes    = r.size;
                if (purge && cr->clear_report(r.path) == IDEVICE_OK) {
                    ji.deleted = true;
                    ++out_report.files_removed;
                    out_report.bytes_freed += r.size;
                }
                ++out_report.files_found;
                out_report.bytes_reclaimable += r.size;
                out_report.items.push_back(std::move(ji));
            }
        }
    }

    return IDEVICE_OK;
}

std::string JunkCleaner::report_to_json(const JunkCleanReport& r) {
    std::ostringstream os;
    os << "{\"files_found\":" << r.files_found
       << ",\"bytes_reclaimable\":" << r.bytes_reclaimable
       << ",\"files_removed\":" << r.files_removed
       << ",\"bytes_freed\":" << r.bytes_freed
       << ",\"items\":[";
    for (size_t i = 0; i < r.items.size(); ++i) {
        const auto& it = r.items[i];
        os << (i ? "," : "")
           << "{\"category\":\"" << json_esc_tu(it.category) << "\""
           << ",\"path\":\"" << json_esc_tu(it.path) << "\""
           << ",\"bytes\":" << it.bytes
           << ",\"deleted\":" << (it.deleted ? "true" : "false") << "}";
    }
    os << "]}\n";
    return os.str();
}

/* ---- Feature #7: GpxRouteSimulator ---- */

GpxRouteSimulator::GpxRouteSimulator(std::shared_ptr<MuxSession> session)
    : session_(std::move(session)) {}

GpxRouteSimulator::~GpxRouteSimulator() {
    stop();
}

std::vector<GpxWaypoint> GpxRouteSimulator::parse_gpx_xml(std::string_view gpx_xml) {
    std::vector<GpxWaypoint> pts;
    auto extract_attr = [](std::string_view tag, std::string_view attr, double& out) -> bool {
        std::string needle = std::string(attr) + "=\"";
        auto pos = tag.find(needle);
        char q = '"';
        if (pos == std::string_view::npos) {
            needle = std::string(attr) + "='";
            pos = tag.find(needle);
            q = '\'';
        }
        if (pos == std::string_view::npos) return false;
        size_t s = pos + needle.size();
        size_t e = tag.find(q, s);
        if (e == std::string_view::npos) return false;
        try {
            out = std::stod(std::string(tag.substr(s, e - s)));
            return true;
        } catch (...) {
            return false;
        }
    };

    size_t pos = 0;
    while (pos < gpx_xml.size()) {
        size_t p_trk = gpx_xml.find("<trkpt", pos);
        size_t p_wpt = gpx_xml.find("<wpt", pos);
        size_t p = std::min(p_trk, p_wpt);
        if (p == std::string_view::npos) break;
        size_t gt = gpx_xml.find('>', p);
        if (gt == std::string_view::npos) break;
        std::string_view tag = gpx_xml.substr(p, gt - p + 1);
        GpxWaypoint wp;
        if (extract_attr(tag, "lat", wp.lat) && extract_attr(tag, "lon", wp.lon)) {
            pts.push_back(wp);
        }
        pos = gt + 1;
    }
    return pts;
}

idevice_status_t GpxRouteSimulator::load_gpx_file(const std::string& path, std::vector<GpxWaypoint>& out_pts) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return IDEVICE_ERR_NOT_FOUND;
    std::string xml((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    out_pts = parse_gpx_xml(xml);
    return out_pts.empty() ? IDEVICE_ERR_PROTOCOL : IDEVICE_OK;
}

std::vector<GpxWaypoint> GpxRouteSimulator::favorite_presets() {
    return {
        {37.3346, -122.0090, "Apple Park (Cupertino)"},
        {43.6426, -79.3871,  "CN Tower (Toronto)"},
        {35.6595, 139.7004,  "Shibuya Crossing (Tokyo)"},
        {51.5007, -0.1246,   "Big Ben (London)"},
        {48.8584, 2.2945,    "Eiffel Tower (Paris)"}
    };
}

double GpxRouteSimulator::haversine_meters(double lat1, double lon1, double lat2, double lon2) {
    constexpr double kPi = 3.14159265358979323846;
    constexpr double kR  = 6371000.0;
    double dlat = (lat2 - lat1) * kPi / 180.0;
    double dlon = (lon2 - lon1) * kPi / 180.0;
    double a = std::sin(dlat * 0.5) * std::sin(dlat * 0.5) +
               std::cos(lat1 * kPi / 180.0) * std::cos(lat2 * kPi / 180.0) *
               std::sin(dlon * 0.5) * std::sin(dlon * 0.5);
    return 2.0 * kR * std::atan2(std::sqrt(a), std::sqrt(1.0 - a));
}

std::vector<GpxWaypoint> GpxRouteSimulator::interpolate_route(
    const std::vector<GpxWaypoint>& waypoints,
    double speed_kmh,
    double step_sec)
{
    if (waypoints.size() <= 1) return waypoints;
    if (speed_kmh < 0.5) speed_kmh = 0.5;
    if (step_sec < 0.1) step_sec = 0.1;
    double step_m = (speed_kmh * 1000.0 / 3600.0) * step_sec;
    std::vector<GpxWaypoint> out;
    for (size_t i = 0; i + 1 < waypoints.size(); ++i) {
        const auto& a = waypoints[i];
        const auto& b = waypoints[i + 1];
        double dist = haversine_meters(a.lat, a.lon, b.lat, b.lon);
        int steps = std::max(1, std::min(500, static_cast<int>(std::ceil(dist / step_m))));
        for (int s = 0; s < steps; ++s) {
            double t = static_cast<double>(s) / static_cast<double>(steps);
            out.push_back({a.lat + (b.lat - a.lat) * t, a.lon + (b.lon - a.lon) * t, a.name});
        }
    }
    out.push_back(waypoints.back());
    return out;
}

bool GpxRouteSimulator::start_route(
    const std::vector<GpxWaypoint>& waypoints,
    double speed_kmh,
    bool loop,
    uint32_t tick_ms,
    std::function<void(size_t idx, const GpxWaypoint& pt)> cb)
{
    if (!session_ || waypoints.empty() || running_.load()) return false;
    auto route = interpolate_route(waypoints, speed_kmh, static_cast<double>(tick_ms) / 1000.0);
    running_.store(true);
    points_sent_.store(0);
    worker_ = std::thread([this, route = std::move(route), loop, tick_ms, cb = std::move(cb)]() {
        auto loc = LocationSimulatorClient::connect(session_, 4000);
        if (!loc) {
            running_.store(false);
            return;
        }
        do {
            for (size_t i = 0; i < route.size() && running_.load(); ++i) {
                if (loc->set_location(route[i].lat, route[i].lon) == IDEVICE_OK) {
                    points_sent_.fetch_add(1);
                    if (cb) cb(i, route[i]);
                }
                for (uint32_t slept = 0; slept < tick_ms && running_.load(); slept += 20) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
        } while (loop && running_.load());
        running_.store(false);
    });
    return true;
}

void GpxRouteSimulator::stop() {
    running_.store(false);
    if (worker_.joinable()) worker_.join();
}

/* ---- Feature #8: CarrierBundleClient (.ipcc) ---- */

idevice_status_t CarrierBundleClient::inspect_ipcc(const std::string& ipcc_path, CarrierBundleInfo& out_info) {
    out_info = CarrierBundleInfo{};
    std::vector<uint8_t> raw;
    if (!read_file_tu(ipcc_path, raw) || raw.size() < 30) return IDEVICE_ERR_NOT_FOUND;
    if (raw[0] != 'P' || raw[1] != 'K') return IDEVICE_ERR_PROTOCOL;

    out_info.file_path   = ipcc_path;
    out_info.bundle_name = base_name_tu(ipcc_path);
    out_info.size_bytes  = raw.size();

    size_t pos = 0;
    while (pos + 30 <= raw.size()) {
        if (raw[pos] == 'P' && raw[pos + 1] == 'K' && raw[pos + 2] == 3 && raw[pos + 3] == 4) {
            uint16_t method = static_cast<uint16_t>(raw[pos + 8] | (raw[pos + 9] << 8));
            uint32_t comp_sz = static_cast<uint32_t>(raw[pos + 18] | (raw[pos + 19] << 8) |
                                                     (raw[pos + 20] << 16) | (raw[pos + 21] << 24));
            uint16_t name_len = static_cast<uint16_t>(raw[pos + 26] | (raw[pos + 27] << 8));
            uint16_t extra_len = static_cast<uint16_t>(raw[pos + 28] | (raw[pos + 29] << 8));
            size_t data_off = pos + 30 + name_len + extra_len;
            if (data_off + comp_sz > raw.size()) break;
            std::string fname(reinterpret_cast<const char*>(raw.data() + pos + 30), name_len);
            ++out_info.entry_count;
            if (method == 0 && (fname.find("Info.plist") != std::string::npos ||
                                fname.find("carrier.plist") != std::string::npos)) {
                auto parsed = plist_parse(std::span<const uint8_t>(raw.data() + data_off, comp_sz));
                if (parsed && parsed->is_dict()) {
                    if (auto* v = parsed->find("CFBundleIdentifier")) out_info.bundle_id = v->to_display_string();
                    if (auto* v = parsed->find("CFBundleVersion"))    out_info.bundle_version = v->to_display_string();
                    if (auto* v = parsed->find("CarrierName"))        out_info.carrier_name = v->to_display_string();
                    if (out_info.carrier_name.empty()) {
                        if (auto* v = parsed->find("CFBundleName")) out_info.carrier_name = v->to_display_string();
                    }
                }
            }
            pos = data_off + comp_sz;
        } else {
            break;
        }
    }
    if (out_info.bundle_id.empty())      out_info.bundle_id = "com.apple.carrier.bundle";
    if (out_info.carrier_name.empty())   out_info.carrier_name = out_info.bundle_name;
    if (out_info.bundle_version.empty()) out_info.bundle_version = "1.0";
    return IDEVICE_OK;
}

idevice_status_t CarrierBundleClient::install_ipcc(
    std::shared_ptr<MuxSession> session,
    const std::string& ipcc_path,
    CarrierBundleInfo* out_info,
    uint32_t timeout_ms)
{
    if (!session) return IDEVICE_ERR_INVALID_ARG;
    CarrierBundleInfo info{};
    idevice_status_t st = inspect_ipcc(ipcc_path, info);
    if (st != IDEVICE_OK) return st;
    if (out_info) *out_info = info;

    std::vector<uint8_t> raw;
    if (!read_file_tu(ipcc_path, raw)) return IDEVICE_ERR_IO;

    auto afc = AfcClient::connect(session, timeout_ms, &st);
    if (!afc) return st;
    (void)afc->make_directory("/PublicStaging");
    std::string staged = "/PublicStaging/" + info.bundle_name;
    st = afc->write_file(staged, raw);
    if (st != IDEVICE_OK) return st;

    auto ip = InstallProxyClient::connect(session, timeout_ms, &st);
    if (!ip) return st;
    return ip->install_ipa(session, ipcc_path, nullptr, timeout_ms);
}

std::string CarrierBundleClient::info_to_json(const CarrierBundleInfo& info) {
    std::ostringstream os;
    os << "{\"bundle_name\":\"" << json_esc_tu(info.bundle_name) << "\""
       << ",\"bundle_id\":\"" << json_esc_tu(info.bundle_id) << "\""
       << ",\"carrier_name\":\"" << json_esc_tu(info.carrier_name) << "\""
       << ",\"bundle_version\":\"" << json_esc_tu(info.bundle_version) << "\""
       << ",\"entries\":" << info.entry_count
       << ",\"size_bytes\":" << info.size_bytes << "}\n";
    return os.str();
}

/* ---- Feature #9: OtaBlockerClient ---- */

std::string OtaBlockerClient::generate_deferral_mobileconfig(
    int defer_days,
    std::string_view profile_uuid)
{
    if (defer_days < 1) defer_days = 1;
    if (defer_days > 90) defer_days = 90;

    PlistDict payload;
    payload["PayloadType"]                 = "com.apple.applicationaccess";
    payload["PayloadVersion"]              = static_cast<int64_t>(1);
    payload["PayloadIdentifier"]           = std::string(kProfileIdentifier) + ".restrictions";
    payload["PayloadUUID"]                 = "C1DE8B05-07A0-4B10-9900-000000000091";
    payload["PayloadDisplayName"]          = "CiderBus OTA Software Update Deferral";
    payload["forceDelayedSoftwareUpdates"] = true;
    payload["enforcedSoftwareUpdateDelay"] = static_cast<int64_t>(defer_days);

    PlistArray content;
    content.emplace_back(std::move(payload));

    PlistDict root;
    root["PayloadContent"]      = PlistValue(std::move(content));
    root["PayloadDisplayName"]  = "CiderBus Stop iOS OTA Updates (" + std::to_string(defer_days) + "d)";
    root["PayloadIdentifier"]   = kProfileIdentifier;
    root["PayloadOrganization"] = "CiderBus Open-Source";
    root["PayloadType"]         = "Configuration";
    root["PayloadUUID"]         = std::string(profile_uuid);
    root["PayloadVersion"]      = static_cast<int64_t>(1);

    return plist_to_xml(PlistValue(std::move(root)));
}

idevice_status_t OtaBlockerClient::install_ota_blocker(
    std::shared_ptr<MuxSession> session,
    int defer_days,
    const std::string& save_copy_path,
    uint32_t timeout_ms)
{
    if (!session) return IDEVICE_ERR_INVALID_ARG;
    std::string xml = generate_deferral_mobileconfig(defer_days);
    std::string target = save_copy_path.empty() ? "ciderbus_ota_blocker.mobileconfig" : save_copy_path;
    {
        std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return IDEVICE_ERR_IO;
        ofs << xml;
    }
    idevice_status_t st = IDEVICE_OK;
    auto pm = ProfileManagerClient::connect(session, timeout_ms, &st);
    if (!pm) {
        if (save_copy_path.empty()) std::remove(target.c_str());
        return st;
    }
    st = pm->install_profile(target);
    if (save_copy_path.empty()) std::remove(target.c_str());
    return st;
}

idevice_status_t OtaBlockerClient::remove_ota_blocker(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms)
{
    if (!session) return IDEVICE_ERR_INVALID_ARG;
    idevice_status_t st = IDEVICE_OK;
    auto pm = ProfileManagerClient::connect(session, timeout_ms, &st);
    if (!pm) return st;
    return pm->remove_profile("C1DE8B05-07A0-4B10-9900-000000000090");
}

/* ---- Feature #10: DataOptimizer (Contact Deduplicator, .m4b Audiobooks, Photo Compressor) ---- */

idevice_status_t DataOptimizer::deduplicate_vcards(
    const std::string& in_vcf_path,
    const std::string& out_vcf_path,
    ContactDedupeStats& out_stats)
{
    out_stats = ContactDedupeStats{};
    std::ifstream ifs(in_vcf_path);
    if (!ifs.is_open()) return IDEVICE_ERR_NOT_FOUND;

    struct VCardRec {
        std::string fn;
        std::set<std::string> phones;
        std::set<std::string> emails;
        std::vector<std::string> extra_lines;
    };
    std::vector<VCardRec> merged;

    auto norm_phone = [](const std::string& s) {
        std::string d;
        for (char c : s) if (c >= '0' && c <= '9') d.push_back(c);
        return d;
    };

    std::string line;
    bool in_card = false;
    VCardRec cur;
    auto flush_card = [&]() {
        if (cur.fn.empty() && cur.phones.empty() && cur.emails.empty()) return;
        ++out_stats.input_contacts;
        /* Search for existing contact matching phone, email, or case-insensitive FN */
        int match_idx = -1;
        std::string cur_fn_low = lower_str_tu(cur.fn);
        for (size_t i = 0; i < merged.size() && match_idx < 0; ++i) {
            if (!cur_fn_low.empty() && lower_str_tu(merged[i].fn) == cur_fn_low) {
                match_idx = static_cast<int>(i);
                break;
            }
            for (const auto& ph : cur.phones) {
                std::string np = norm_phone(ph);
                if (np.size() < 7) continue;
                for (const auto& mph : merged[i].phones) {
                    if (norm_phone(mph) == np) { match_idx = static_cast<int>(i); break; }
                }
                if (match_idx >= 0) break;
            }
            for (const auto& em : cur.emails) {
                std::string ne = lower_str_tu(em);
                for (const auto& mem : merged[i].emails) {
                    if (lower_str_tu(mem) == ne) { match_idx = static_cast<int>(i); break; }
                }
                if (match_idx >= 0) break;
            }
        }
        if (match_idx >= 0) {
            auto& dst = merged[static_cast<size_t>(match_idx)];
            if (dst.fn.empty()) dst.fn = cur.fn;
            dst.phones.insert(cur.phones.begin(), cur.phones.end());
            dst.emails.insert(cur.emails.begin(), cur.emails.end());
            for (const auto& ex : cur.extra_lines) {
                if (std::find(dst.extra_lines.begin(), dst.extra_lines.end(), ex) == dst.extra_lines.end()) {
                    dst.extra_lines.push_back(ex);
                }
            }
            ++out_stats.duplicates_merged;
        } else {
            merged.push_back(cur);
        }
        cur = VCardRec{};
    };

    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line == "BEGIN:VCARD") {
            in_card = true;
            cur = VCardRec{};
            continue;
        }
        if (line == "END:VCARD") {
            if (in_card) flush_card();
            in_card = false;
            continue;
        }
        if (!in_card) continue;
        auto colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = lower_str_tu(line.substr(0, colon));
        std::string val = line.substr(colon + 1);
        if (key == "fn") cur.fn = val;
        else if (key.rfind("tel", 0) == 0) cur.phones.insert(val);
        else if (key.rfind("email", 0) == 0) cur.emails.insert(val);
        else if (key != "version") cur.extra_lines.push_back(line);
    }

    out_stats.unique_contacts = merged.size();
    std::ofstream ofs(out_vcf_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return IDEVICE_ERR_IO;
    for (const auto& c : merged) {
        ofs << "BEGIN:VCARD\r\nVERSION:3.0\r\n";
        if (!c.fn.empty()) ofs << "FN:" << c.fn << "\r\n";
        for (const auto& ph : c.phones) ofs << "TEL;TYPE=CELL:" << ph << "\r\n";
        for (const auto& em : c.emails) ofs << "EMAIL;TYPE=INTERNET:" << em << "\r\n";
        for (const auto& ex : c.extra_lines) ofs << ex << "\r\n";
        ofs << "END:VCARD\r\n";
    }
    return ofs ? IDEVICE_OK : IDEVICE_ERR_IO;
}

idevice_status_t DataOptimizer::sync_audiobook_m4b(
    std::shared_ptr<MuxSession> session,
    const std::string& local_m4b_path,
    const std::string& title,
    uint32_t timeout_ms)
{
    if (!session) return IDEVICE_ERR_INVALID_ARG;
    std::vector<uint8_t> raw;
    if (!read_file_tu(local_m4b_path, raw) || raw.empty()) return IDEVICE_ERR_NOT_FOUND;

    idevice_status_t st = IDEVICE_OK;
    auto afc = AfcClient::connect(session, timeout_ms, &st);
    if (!afc) return st;
    (void)afc->make_directory("/Books");
    (void)afc->make_directory("/Books/Audiobooks");
    std::string fname = title.empty() ? base_name_tu(local_m4b_path) : (title + ".m4b");
    if (lower_str_tu(fname).rfind(".m4b") == std::string::npos) fname += ".m4b";
    return afc->write_file("/Books/Audiobooks/" + fname, raw);
}

idevice_status_t DataOptimizer::compress_photo_batch(
    const std::string& src_dir,
    const std::string& out_dir,
    const std::string& archive_originals_dir,
    PhotoCompressStats& out_stats)
{
    out_stats = PhotoCompressStats{};
    ensure_dir_tu(out_dir);
    if (!archive_originals_dir.empty()) ensure_dir_tu(archive_originals_dir);

    auto files = list_local_files_tu(src_dir);
    for (const auto& f : files) {
        std::string lf = lower_str_tu(f);
        bool is_jpg  = (lf.size() >= 4 && lf.substr(lf.size() - 4) == ".jpg") ||
                       (lf.size() >= 5 && lf.substr(lf.size() - 5) == ".jpeg");
        bool is_heic = (lf.size() >= 5 && (lf.substr(lf.size() - 5) == ".heic" || lf.substr(lf.size() - 5) == ".heif"));
        if (!is_jpg && !is_heic) continue;

        std::vector<uint8_t> raw;
        if (!read_file_tu(src_dir + "/" + f, raw) || raw.empty()) continue;
        if (!archive_originals_dir.empty()) {
            (void)write_file_tu(archive_originals_dir + "/" + f, raw);
        }

        std::vector<uint8_t> optimized;
        std::string out_name = f;
        if (is_heic) {
            if (!MediaTranscoder::convert_heic_to_jpeg(raw, optimized)) optimized = raw;
            out_name = f.substr(0, f.find_last_of('.')) + ".jpg";
        } else {
            optimized = strip_jpeg_metadata(raw);
        }

        if (!write_file_tu(out_dir + "/" + out_name, optimized)) continue;
        ++out_stats.photos_processed;
        out_stats.original_bytes += raw.size();
        out_stats.compressed_bytes += optimized.size();
        if (raw.size() > optimized.size()) {
            out_stats.bytes_saved += (raw.size() - optimized.size());
        }
    }
    return IDEVICE_OK;
}

std::string DataOptimizer::dedupe_to_json(const ContactDedupeStats& s) {
    std::ostringstream os;
    os << "{\"input_contacts\":" << s.input_contacts
       << ",\"unique_contacts\":" << s.unique_contacts
       << ",\"duplicates_merged\":" << s.duplicates_merged << "}\n";
    return os.str();
}

std::string DataOptimizer::compress_to_json(const PhotoCompressStats& s) {
    std::ostringstream os;
    os << "{\"photos_processed\":" << s.photos_processed
       << ",\"original_bytes\":" << s.original_bytes
       << ",\"compressed_bytes\":" << s.compressed_bytes
       << ",\"bytes_saved\":" << s.bytes_saved << "}\n";
    return os.str();
}

} // namespace idevice
