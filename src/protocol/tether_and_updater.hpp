/**
 * @file tether_and_updater.hpp
 * @brief CiderBus v1.5.0 Connectivity & Maintenance Suite:
 *   - Feature #13: USB Internet Tethering (NCM/Ethernet status) & Reverse-Tethering TCP/HTTP Proxy Bridge
 *   - Feature #14: Self-Updating Check & Signed Release SHA-256 Verifier (GitHub Releases)
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <thread>

#include "usbmux_usb.hpp"

namespace idevice {

/* ---- Feature #13: USB Internet Tethering & Reverse-Tethering Bridge ---- */

struct TetherStatus {
    bool        usb_ncm_supported  = true;
    bool        tether_active      = false;
    bool        reverse_bridge_up  = false;
    uint16_t    bridge_local_port  = 0;
    uint16_t    bridge_device_port = 0;
    uint64_t    bytes_tx           = 0;
    uint64_t    bytes_rx           = 0;
    uint64_t    connections_served = 0;
    std::string interface_hint;
};

class TetherBridge {
public:
    explicit TetherBridge(std::shared_ptr<MuxSession> session);
    ~TetherBridge();

    /** Starts an embedded local HTTP/CONNECT & TCP reverse-tethering bridge over USBMux. */
    bool start_reverse_bridge(uint16_t local_port = 0, uint16_t device_port = 8080);
    void stop();
    TetherStatus status() const;

    static std::string status_to_json(const TetherStatus& s);

private:
    void accept_loop();
    void relay_client(intptr_t client_sock);

    std::shared_ptr<MuxSession> session_;
    std::atomic<bool>           running_{false};
    intptr_t                    listen_sock_ = -1;
    uint16_t                    local_port_  = 0;
    uint16_t                    device_port_ = 8080;
    std::atomic<uint64_t>       bytes_tx_{0};
    std::atomic<uint64_t>       bytes_rx_{0};
    std::atomic<uint64_t>       conns_{0};
    std::thread                 worker_;
};

/* ---- Feature #14: Self-Updating Check & Signed Release Verifier ---- */

struct ReleaseUpdateInfo {
    std::string current_version;
    std::string latest_version;
    std::string release_url;
    std::string installer_url;
    std::string expected_sha256;
    bool        update_available = false;
    bool        checked_online   = false;
};

class SelfUpdater {
public:
    static constexpr const char* kCurrentVersion = "1.5.0";

    /** Compares two semantic version strings (e.g. "1.5.0" vs "v1.6.0"). Returns <0 if a < b. */
    static int compare_semver(std::string_view a, std::string_view b);

    /** Parses a GitHub Releases API JSON response (tag_name, html_url) into ReleaseUpdateInfo. */
    static ReleaseUpdateInfo parse_github_release_json(
        std::string_view current_ver,
        std::string_view json_body);

    /** Parses a SHA256SUMS.txt manifest and returns the expected SHA-256 hex for target_filename. */
    static std::string lookup_sha256_in_manifest(
        std::string_view sha256sums_text,
        std::string_view target_filename);

    /** Verifies a downloaded installer file against a SHA256SUMS.txt manifest string. */
    static bool verify_installer_against_manifest(
        const std::string& installer_path,
        std::string_view sha256sums_text,
        std::string_view manifest_filename,
        std::string* out_actual_hex = nullptr);

    /** Checks GitHub Releases (or returns clean offline status if offline_mode=true). */
    static ReleaseUpdateInfo check_github_updates(
        std::string_view current_ver = kCurrentVersion,
        bool offline_mode = false);

    static std::string update_to_json(const ReleaseUpdateInfo& u);
};

} // namespace idevice
