/**
 * @file backup_vault.hpp
 * @brief CiderBus v1.5.0 Backup Power Suite:
 *   - Pure-C++ FIPS 180-4 SHA-256, HMAC-SHA256, PBKDF2-HMAC-SHA256 & AES-256
 *   - Feature #7: Encrypted Backup Decryptor + SMS/iMessage (HTML/CSV),
 *                 Call History, Safari Bookmarks, Voicemails & Voice Memos Extractor
 *   - Feature #8: Scheduled Automatic Incremental Backup Manager (USB + Wi-Fi + Retention)
 *   - Feature #9: Device-to-Device Migration Wizard (Direct USB-to-USB / Staged Clone)
 */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "mobilebackup2.hpp"

namespace idevice {

/* ---- Pure-C++ Zero-Dependency Crypto Primitives (XP SP3–11 & POSIX) ---- */

std::array<uint8_t, 32> sha256_bytes(const uint8_t* data, size_t len);
std::string sha256_hex(const uint8_t* data, size_t len);
idevice_status_t sha256_file_hex(const std::string& path, std::string& out_hex);

std::array<uint8_t, 32> hmac_sha256(
    const uint8_t* key, size_t key_len,
    const uint8_t* msg, size_t msg_len);

std::vector<uint8_t> pbkdf2_hmac_sha256(
    std::string_view password,
    const std::vector<uint8_t>& salt,
    uint32_t iterations,
    size_t dk_len);

/** Clean-room AES-256-CTR encrypt/decrypt (symmetric). */
std::vector<uint8_t> aes256_ctr_crypt(
    const std::array<uint8_t, 32>& key,
    const std::array<uint8_t, 16>& iv,
    const std::vector<uint8_t>& input);

/* ---- Feature #7: Encrypted Backup Vault & Artifact Extractor ---- */

struct SmsMessageRecord {
    std::string sender;
    std::string timestamp;
    std::string service;  /* "iMessage" / "SMS" */
    bool        is_from_me = false;
    std::string text;
};

struct CallHistoryRecord {
    std::string number;
    std::string contact_name;
    std::string direction; /* "Incoming" / "Outgoing" / "Missed" */
    std::string timestamp;
    int         duration_sec = 0;
};

struct SafariBookmarkRecord {
    std::string title;
    std::string url;
    std::string folder;
};

struct BackupArtifacts {
    std::vector<SmsMessageRecord>     messages;
    std::vector<CallHistoryRecord>    calls;
    std::vector<SafariBookmarkRecord> bookmarks;
    std::vector<std::string>          voicemails;
    std::vector<std::string>          voice_memos;
};

class BackupVault {
public:
    /** Wraps (encrypts) a plaintext backup blob using PBKDF2-HMAC-SHA256 + AES-256-CTR with magic header "CBVK". */
    static std::vector<uint8_t> encrypt_vault_blob(
        const std::vector<uint8_t>& plaintext,
        std::string_view password,
        uint32_t iterations = 10000);

    /** Decrypts and MAC-verifies a "CBVK" encrypted backup blob. Returns false on wrong password or tamper. */
    static bool decrypt_vault_blob(
        const std::vector<uint8_t>& ciphertext,
        std::string_view password,
        std::vector<uint8_t>& out_plaintext);

    /** Encrypts an offline backup folder's Manifest.plist + payload blobs in-place using BackupKeyBag. */
    static idevice_status_t encrypt_backup_directory(
        const std::string& backup_dir,
        std::string_view password);

    /** Unlocks & extracts SMS/iMessage, Calls, Safari Bookmarks, Voicemails & Voice Memos from a backup folder. */
    static idevice_status_t extract_artifacts(
        const std::string& backup_dir,
        std::string_view password,
        BackupArtifacts& out_artifacts);

    static std::string sms_to_html(const std::vector<SmsMessageRecord>& msgs);
    static std::string sms_to_csv(const std::vector<SmsMessageRecord>& msgs);
    static std::string calls_to_csv(const std::vector<CallHistoryRecord>& calls);
    static std::string bookmarks_to_html(const std::vector<SafariBookmarkRecord>& bms);
    static std::string artifacts_to_json(const BackupArtifacts& a);
};

/* ---- Feature #8: Scheduled Automatic Incremental Backup Manager ---- */

struct AutoBackupConfig {
    std::string backup_root_dir;
    uint32_t    interval_sec      = 3600;
    size_t      keep_last_n       = 5;
    bool        include_wifi_mdns = true;
    bool        encrypt_backups   = false;
    std::string encryption_pw;
};

using AutoBackupNotifyCb = std::function<void(const std::string& udid, idevice_status_t st, const BackupSummary& sum)>;

class AutoBackupScheduler {
public:
    AutoBackupScheduler(std::shared_ptr<DriverContext> ctx, AutoBackupConfig cfg);
    ~AutoBackupScheduler();

    /** Runs a single immediate incremental backup pass across all Normal-mode devices + prunes old snapshots. */
    size_t run_once(AutoBackupNotifyCb cb = nullptr);

    /** Starts periodic background backup monitoring. */
    bool start(AutoBackupNotifyCb cb = nullptr);
    void stop();
    bool is_running() const { return running_.load(); }
    uint64_t completed_runs() const { return completed_runs_.load(); }

    /** Prunes oldest snapshot records keeping at most keep_last_n entries in snapshots_index.txt. */
    static size_t prune_retention_index(const std::string& index_file, size_t keep_last_n);

private:
    std::shared_ptr<DriverContext> ctx_;
    AutoBackupConfig               cfg_;
    std::atomic<bool>              running_{false};
    std::atomic<uint64_t>          completed_runs_{0};
    std::thread                    worker_;
};

/* ---- Feature #9: Device-to-Device Migration Wizard ---- */

struct MigrationOptions {
    bool migrate_media     = true;
    bool migrate_ringtones = true;
    bool migrate_books     = true;
    bool migrate_photos    = true;
    bool migrate_backup    = true;
    std::string staging_dir;
};

struct MigrationSummary {
    size_t tracks_copied     = 0;
    size_t ringtones_copied  = 0;
    size_t books_copied      = 0;
    size_t photos_copied     = 0;
    size_t backup_files      = 0;
    bool   completed         = false;
};

using MigrationProgressCb = std::function<void(int percent, const std::string& stage)>;

class DeviceMigrationEngine {
public:
    static idevice_status_t migrate_device(
        std::shared_ptr<DriverContext> ctx,
        uint32_t src_device_id,
        uint32_t dst_device_id,
        const MigrationOptions& opts,
        MigrationSummary& out_summary,
        MigrationProgressCb cb = nullptr);

    static std::string summary_to_json(const MigrationSummary& s);
};

} // namespace idevice
