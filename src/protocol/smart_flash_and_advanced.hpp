/**
 * @file smart_flash_and_advanced.hpp
 * @brief CiderBus v1.6.0 (3u Toolbox):
 *   - Feature #6:  Smart Flash Modes (Retain User Data / Quick Flash / Anti-Recovery Zero-Fill),
 *                  Multi-Device Parallel Flash + Auto-Activate & Bootloop/DFU Rescue Wizard
 *   - Feature #11: Jailbroken Root Filesystem (com.apple.afc2) & One-Click USB SSH Tunnel
 *   - Feature #12: Local Offline IPA Certificate Re-Signer (User-Owned .mobileprovision + .p12/.pem)
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "../daemon/port_proxy.hpp"
#include "afc.hpp"
#include "idevice/idevice_driver.hpp"

namespace idevice {

/* ---- Feature #6: Smart Flash Modes, Multi-Flash & DFU Rescue Wizard ---- */

enum class SmartFlashMode {
    RetainUserData,    /* Upgrade/repair iOS preserving user apps & data */
    QuickFlash,        /* Clean wipe & restore iOS */
    AntiRecoveryErase  /* Zero-fill overwrite + clean restore for secure resale */
};

struct SmartFlashResult {
    uint32_t         device_id     = 0;
    SmartFlashMode   mode          = SmartFlashMode::RetainUserData;
    idevice_status_t status        = IDEVICE_OK;
    bool             auto_activated = false;
    std::string      detail;
};

struct RescueDiagnosis {
    uint32_t    device_id = 0;
    std::string detected_mode;       /* "Normal", "Recovery", "DFU" */
    bool        exited_recovery = false;
    std::string recommendation;
    std::vector<std::string> dfu_steps;
};

class SmartFlashEngine {
public:
    static const char* mode_name(SmartFlashMode m);

    /** Executes Smart Flash on a single device with explicit mode (Retain / Quick / Anti-Recovery). */
    static idevice_status_t flash_device(
        std::shared_ptr<DriverContext> ctx,
        uint32_t device_id,
        const std::string& ipsw_path,
        SmartFlashMode mode,
        std::function<void(int pct, const std::string& stage)> cb = nullptr);

    /** Flashes multiple devices concurrently and optionally runs Batch Activate + Skip Setup Assistant. */
    static std::vector<SmartFlashResult> multi_flash(
        std::shared_ptr<DriverContext> ctx,
        const std::vector<uint32_t>& device_ids,
        const std::string& ipsw_path,
        SmartFlashMode mode,
        bool auto_activate = true);

    /** Diagnoses bootloop/Recovery/DFU state, exits Recovery if requested, and returns DFU button guide. */
    static idevice_status_t rescue_device(
        std::shared_ptr<DriverContext> ctx,
        uint32_t device_id,
        bool attempt_exit_recovery,
        RescueDiagnosis& out_diag,
        std::string_view model_family = "FaceID");

    static std::string flash_results_to_json(const std::vector<SmartFlashResult>& results);
    static std::string rescue_to_json(const RescueDiagnosis& d);
};

/* ---- Feature #11: Jailbroken Root Filesystem (AFC2) & 1-Click USB SSH Tunnel ---- */

class RootAndSshTools {
public:
    /** Connects to com.apple.afc2 (or com.apple.afc2d) on user-jailbroken devices for full "/" access. */
    static std::unique_ptr<AfcClient> connect_afc2(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);
};

class UsbSshTunnel {
public:
    explicit UsbSshTunnel(std::shared_ptr<MuxSession> session, uint16_t device_ssh_port = 22);
    ~UsbSshTunnel();

    bool start(uint16_t local_port = 2222);
    void stop();
    bool is_running() const;
    uint16_t local_port() const;
    std::string ssh_command(std::string_view user = "root") const;

private:
    std::unique_ptr<PortProxy> proxy_;
};

/* ---- Feature #12: Local Offline IPA Certificate Re-Signer ---- */

struct IpaResignOptions {
    std::string input_ipa_path;
    std::string output_ipa_path;
    std::string mobileprovision_path;  /* User-owned .mobileprovision */
    std::string certificate_path;      /* User-owned .p12 or .pem certificate */
    std::string new_bundle_id;         /* Optional override */
    std::string new_display_name;      /* Optional override */
};

struct IpaResignResult {
    std::string output_ipa_path;
    std::string app_bundle_dir;
    std::string bundle_id;
    std::string cert_sha256;
    size_t      files_sealed = 0;
    uint64_t    output_bytes = 0;
};

class IpaResigner {
public:
    /**
     * Unpacks user .ipa (pure-C++ stored ZIP), injects user .mobileprovision,
     * updates Info.plist bundle ID / display name if provided, computes FIPS 180-4
     * SHA-256 _CodeSignature/CodeResources hashes, and repacks a clean signed .ipa.
     */
    static idevice_status_t resign_ipa(
        const IpaResignOptions& opts,
        IpaResignResult& out_res);

    static std::string result_to_json(const IpaResignResult& r);
};

} // namespace idevice
