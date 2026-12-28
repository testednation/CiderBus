/**
 * @file toolbox_utilities.hpp
 * @brief CiderBus v1.6.0 (3u Toolbox):
 *   - Feature #5:  Junk & Cache Cleaner ("Clean Garbage") across AFC, Crash Logs & App Caches
 *   - Feature #7:  Virtual Location GPX Route & Multi-Point Speed Simulator
 *   - Feature #8:  Carrier Bundle (.ipcc) Inspector & Updater
 *   - Feature #9:  OTA Software Update Blocker / Deferral Profile (.mobileconfig) Generator
 *   - Feature #10: Contact Deduplicator & Merger (.vcf) + Audiobook (.m4b) Sync + Batch Photo Compressor
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

/* ---- Feature #5: Junk & Cache Cleaner ---- */

struct JunkItem {
    std::string category;  /* "AFC Cache", "PublicStaging", "Crash Reports", "App Cache" */
    std::string path;
    uint64_t    bytes = 0;
    bool        deleted = false;
};

struct JunkCleanReport {
    size_t   files_found      = 0;
    uint64_t bytes_reclaimable = 0;
    size_t   files_removed    = 0;
    uint64_t bytes_freed      = 0;
    std::vector<JunkItem> items;
};

class JunkCleaner {
public:
    /** Scans (and if purge=true, deletes) stale AFC caches, staging temps, crash logs, and app caches. */
    static idevice_status_t scan_or_clean(
        std::shared_ptr<MuxSession> session,
        bool purge,
        JunkCleanReport& out_report,
        uint32_t timeout_ms = 6000);

    static std::string report_to_json(const JunkCleanReport& r);
};

/* ---- Feature #7: Virtual Location GPX Route & Speed Simulator ---- */

struct GpxWaypoint {
    double      lat = 0.0;
    double      lon = 0.0;
    std::string name;
};

class GpxRouteSimulator {
public:
    explicit GpxRouteSimulator(std::shared_ptr<MuxSession> session);
    ~GpxRouteSimulator();

    /** Parses <trkpt lat="..." lon="..."> and <wpt> elements from GPX XML content. */
    static std::vector<GpxWaypoint> parse_gpx_xml(std::string_view gpx_xml);
    static idevice_status_t load_gpx_file(const std::string& path, std::vector<GpxWaypoint>& out_pts);

    /** Returns built-in popular test location presets (Cupertino, Toronto, Tokyo, London, Paris). */
    static std::vector<GpxWaypoint> favorite_presets();

    /** Computes Haversine distance in meters between two WGS-84 coordinates. */
    static double haversine_meters(double lat1, double lon1, double lat2, double lon2);

    /** Generates interpolated route samples along waypoints for a target speed (km/h) & step interval (s). */
    static std::vector<GpxWaypoint> interpolate_route(
        const std::vector<GpxWaypoint>& waypoints,
        double speed_kmh = 5.0,
        double step_sec = 1.0);

    /** Starts live background GPX route playback driving com.apple.dt.simulatelocation. */
    bool start_route(
        const std::vector<GpxWaypoint>& waypoints,
        double speed_kmh = 15.0,
        bool loop = false,
        uint32_t tick_ms = 250,
        std::function<void(size_t idx, const GpxWaypoint& pt)> cb = nullptr);

    void stop();
    bool is_running() const { return running_.load(); }
    size_t points_sent() const { return points_sent_.load(); }

private:
    std::shared_ptr<MuxSession> session_;
    std::atomic<bool>           running_{false};
    std::atomic<size_t>         points_sent_{0};
    std::thread                 worker_;
};

/* ---- Feature #8: Carrier Bundle (.ipcc) Inspector & Updater ---- */

struct CarrierBundleInfo {
    std::string file_path;
    std::string bundle_name;
    std::string bundle_id;
    std::string carrier_name;
    std::string bundle_version;
    size_t      entry_count = 0;
    uint64_t    size_bytes  = 0;
};

class CarrierBundleClient {
public:
    static idevice_status_t inspect_ipcc(const std::string& ipcc_path, CarrierBundleInfo& out_info);
    static idevice_status_t install_ipcc(
        std::shared_ptr<MuxSession> session,
        const std::string& ipcc_path,
        CarrierBundleInfo* out_info = nullptr,
        uint32_t timeout_ms = 10000);
    static std::string info_to_json(const CarrierBundleInfo& info);
};

/* ---- Feature #9: OTA Software Update Blocker / Deferral Profile Generator ---- */

class OtaBlockerClient {
public:
    static constexpr const char* kProfileIdentifier = "com.ciderbus.profile.ota-deferral";

    /** Generates a clean-room Apple .mobileconfig XML profile deferring iOS OTA updates (1..90 days). */
    static std::string generate_deferral_mobileconfig(
        int defer_days = 90,
        std::string_view profile_uuid = "C1DE8B05-07A0-4B10-9900-000000000090");

    /** Writes profile XML to disk and installs it onto device via com.apple.misagent. */
    static idevice_status_t install_ota_blocker(
        std::shared_ptr<MuxSession> session,
        int defer_days = 90,
        const std::string& save_copy_path = {},
        uint32_t timeout_ms = 5000);

    /** Removes CiderBus OTA deferral profile via com.apple.misagent. */
    static idevice_status_t remove_ota_blocker(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000);
};

/* ---- Feature #10: Contact Deduplicator, Audiobook (.m4b) Sync & Photo Compressor ---- */

struct ContactDedupeStats {
    size_t input_contacts     = 0;
    size_t unique_contacts    = 0;
    size_t duplicates_merged  = 0;
};

struct PhotoCompressStats {
    size_t   photos_processed = 0;
    uint64_t original_bytes   = 0;
    uint64_t compressed_bytes = 0;
    uint64_t bytes_saved      = 0;
};

class DataOptimizer {
public:
    /** Parses a .vcf vCard file, merges duplicate contacts by phone/email/FN, and writes merged .vcf. */
    static idevice_status_t deduplicate_vcards(
        const std::string& in_vcf_path,
        const std::string& out_vcf_path,
        ContactDedupeStats& out_stats);

    /** Pushes an .m4b audiobook to /Books/Audiobooks/ on device via AFC. */
    static idevice_status_t sync_audiobook_m4b(
        std::shared_ptr<MuxSession> session,
        const std::string& local_m4b_path,
        const std::string& title = {},
        uint32_t timeout_ms = 10000);

    /** Compresses JPEG/HEIC/PNG photos in src_dir into out_dir (optionally archiving originals). */
    static idevice_status_t compress_photo_batch(
        const std::string& src_dir,
        const std::string& out_dir,
        const std::string& archive_originals_dir,
        PhotoCompressStats& out_stats);

    static std::string dedupe_to_json(const ContactDedupeStats& s);
    static std::string compress_to_json(const PhotoCompressStats& s);
};

} // namespace idevice
