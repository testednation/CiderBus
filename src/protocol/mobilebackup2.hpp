/**
 * @file mobilebackup2.hpp
 * @brief Clean-room Apple com.apple.mobilebackup2 client & offline backup browser.
 *
 * Supports local full/incremental backups, restore, snapshot inspection, and
 * single-file extraction using XP-safe POSIX/Win32 file APIs (no std::filesystem).
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

struct BackupFileEntry {
    std::string domain;
    std::string relative_path;
    uint64_t    size = 0;
    std::string sha1_id;
};

struct BackupSummary {
    std::string udid;
    std::string device_name;
    std::string product_type;
    std::string product_version;
    std::string timestamp;
    bool        encrypted   = false;
    bool        incremental = false;
    uint64_t    total_bytes = 0;
    size_t      file_count  = 0;
    std::vector<BackupFileEntry> files;
};

using BackupProgressCallback = std::function<void(size_t files_done, size_t files_total, const std::string& status)>;

class MobileBackup2Client {
public:
    static std::unique_ptr<MobileBackup2Client> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit MobileBackup2Client(std::shared_ptr<MuxConnection> conn);
    ~MobileBackup2Client();

    idevice_status_t version_exchange(uint32_t timeout_ms = 5000);

    idevice_status_t backup_to_directory(
        const std::string& udid,
        const std::string& backup_root_dir,
        bool incremental,
        BackupSummary& out_summary,
        BackupProgressCallback cb = nullptr,
        uint32_t timeout_ms = 15000);

    idevice_status_t restore_from_directory(
        const std::string& udid,
        const std::string& backup_root_dir,
        BackupSummary& out_summary,
        BackupProgressCallback cb = nullptr,
        uint32_t timeout_ms = 15000);

    /* Offline backup snapshot inspection & extraction (no device needed). */
    static idevice_status_t inspect_backup(
        const std::string& backup_dir,
        BackupSummary& out_summary);

    static idevice_status_t extract_backup_file(
        const std::string& backup_dir,
        std::string_view relative_path,
        const std::string& dest_file);

    static std::string summary_to_json(const BackupSummary& s);

private:
    idevice_status_t send_plist_msg(const std::string& xml, uint32_t timeout_ms);
    idevice_status_t recv_plist_msg(std::string& out_xml, uint32_t timeout_ms);

    std::shared_ptr<MuxConnection> conn_;
    bool                           version_exchanged_ = false;
};

} // namespace idevice
