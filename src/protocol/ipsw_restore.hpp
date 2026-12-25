/**
 * @file ipsw_restore.hpp
 * @brief Clean-room Apple IPSW Firmware Inspector, iOS Update Checker &
 *        Update/Restore Orchestrator (Normal -> Recovery -> iBoot / DFU).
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

struct IpswManifestInfo {
    std::string product_type;
    std::string product_version;
    std::string build_version;
    std::string ibss_path;
    std::string ibec_path;
    std::string rootfs_dmg;
    uint64_t    archive_size_bytes = 0;
    size_t      entry_count        = 0;
    bool        valid_zip          = false;
};

struct FirmwareUpdateInfo {
    std::string product_type;
    std::string current_version;
    std::string latest_version;
    std::string latest_build;
    std::string download_url;
    bool        update_available = false;
};

using RestoreProgressCb = std::function<void(int percent, const std::string& stage)>;

class IpswRestoreManager {
public:
    /** Parses a local .ipsw ZIP archive (stored or deflated central directory) and inspects BuildManifest.plist. */
    static idevice_status_t inspect_ipsw(const std::string& ipsw_path, IpswManifestInfo& out_info);

    /** Checks latest compatible iOS release metadata for the given device product type & current version. */
    static FirmwareUpdateInfo check_for_update(std::string_view product_type, std::string_view current_version);

    /**
     * Runs an iTunes-equivalent Firmware Update (preserve_user_data=true) or Clean Restore
     * (preserve_user_data=false) against Normal, Recovery, or DFU device_id.
     */
    static idevice_status_t restore_or_update(
        std::shared_ptr<DriverContext> ctx,
        uint32_t device_id,
        const std::string& ipsw_path,
        bool preserve_user_data,
        RestoreProgressCb cb = nullptr);

    static std::string manifest_to_json(const IpswManifestInfo& m);
    static std::string update_to_json(const FirmwareUpdateInfo& u);
};

} // namespace idevice
