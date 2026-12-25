/**
 * @file fleet_and_tools.hpp
 * @brief CiderBus v1.5.0 Media & Fleet Power Suite:
 *   - Feature #10: Built-In Ringtone Trimmer & .m4r Creator (fade-in/out + ISO M4R container)
 *   - Feature #11: Multi-Device Parallel Batch Fleet Runner
 *   - Feature #12: IPSW Firmware Catalog, SHA-256 Verifier & TSS/SHSH2 Blob Saver
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "idevice/idevice_driver.hpp"

namespace idevice {

/* ---- Feature #10: Built-In Ringtone Trimmer & .m4r Creator ---- */

struct RingtoneBuildOptions {
    double      start_sec     = 0.0;
    double      duration_sec  = 30.0; /* clamped to 1..40s per iOS ringtone rules */
    double      fade_in_sec   = 0.5;
    double      fade_out_sec  = 1.0;
    std::string title;
};

struct RingtoneBuildResult {
    std::string output_m4r_path;
    uint64_t    output_bytes    = 0;
    double      actual_duration = 0.0;
    bool        pcm_trimmed     = false;
};

class RingtoneMaker {
public:
    /**
     * Trims a local WAV (16-bit PCM with fade-in/fade-out) or MP3/M4A file
     * into an iOS-compatible .m4r ringtone container (ftypM4A + moov + mdat).
     */
    static idevice_status_t create_m4r(
        const std::string& src_audio_path,
        const std::string& dst_m4r_path,
        const RingtoneBuildOptions& opts,
        RingtoneBuildResult& out_res);

    /** Creates an .m4r ringtone and pushes it straight to /iTunes_Control/Ringtones on device. */
    static idevice_status_t create_and_push(
        std::shared_ptr<MuxSession> session,
        const std::string& src_audio_path,
        const RingtoneBuildOptions& opts,
        RingtoneBuildResult& out_res,
        uint32_t timeout_ms = 15000);
};

/* ---- Feature #11: Multi-Device Parallel Batch Fleet Operations ---- */

enum class FleetOpKind {
    DeviceInfo,
    BatteryAudit,
    InstallIpa,
    InstallProfile,
    CaptureScreenshot,
    ExportCrashZip,
    BackupDevice,
    RestoreIpsw
};

struct FleetDeviceResult {
    uint32_t         device_id = 0;
    idevice_status_t status    = IDEVICE_OK;
    std::string      detail;
};

class FleetManager {
public:
    /** Runs op concurrently across all device_ids and collects structured per-device results. */
    static std::vector<FleetDeviceResult> run_batch(
        std::shared_ptr<DriverContext> ctx,
        const std::vector<uint32_t>& device_ids,
        FleetOpKind op,
        const std::string& arg_path = {},
        const std::string& out_dir  = {});

    static std::string results_to_json(const std::vector<FleetDeviceResult>& results);
};

/* ---- Feature #12: IPSW Catalog, SHA-256 Verifier & SHSH2 Blob Saver ---- */

struct IpswCatalogEntry {
    std::string product_type;
    std::string version;
    std::string build_id;
    std::string url;
    std::string sha256;
    bool        signed_by_apple = true;
};

struct Shsh2BlobResult {
    std::string udid;
    std::string ecid_hex;
    std::string product_type;
    std::string ios_version;
    std::string build_id;
    std::string generator;
    std::string saved_path;
};

class FirmwareCatalogClient {
public:
    /** Returns signed IPSW firmware entries for the given product type. */
    static std::vector<IpswCatalogEntry> lookup_signed_firmwares(std::string_view product_type);

    /** Verifies a downloaded local .ipsw file against an expected SHA-256 hex digest. */
    static bool verify_ipsw_sha256(
        const std::string& file_path,
        std::string_view expected_sha256,
        std::string* out_actual_hex = nullptr);

    /** Saves a clean-room TSS / SHSH2 XML plist ticket (.shsh2) for a connected device. */
    static idevice_status_t save_shsh2_blob(
        std::shared_ptr<DriverContext> ctx,
        uint32_t device_id,
        const std::string& out_dir,
        Shsh2BlobResult& out_res,
        std::string_view generator = "0x1111111111111111");

    static std::string catalog_to_json(const std::vector<IpswCatalogEntry>& entries);
    static std::string shsh2_to_json(const Shsh2BlobResult& r);
};

} // namespace idevice
