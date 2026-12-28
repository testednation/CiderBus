/**
 * @file springboard_and_accessibility.hpp
 * @brief CiderBus v1.6.0 (3u Toolbox):
 *   - Feature #2: SpringBoard Home Screen Icon Layout Manager (com.apple.springboardservices)
 *                 Fetch/Rearrange/Auto-Group Folders, Save/Restore Layout, Download App Icon & Wallpaper PNG
 *   - Feature #3: One-Click Accessibility Remote Controller (AssistiveTouch, VoiceOver, Zoom, Invert, etc.)
 *   - Feature #4: Device Power (Reboot/Shutdown/Sleep), Erase All Data (No Upgrade) & Batch Activate/Skip Setup
 */

#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "plist.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

/* ---- Feature #2: SpringBoard Home Screen Icon Layout Manager ---- */

struct SpringBoardIcon {
    std::string bundle_id;
    std::string display_name;
    bool        is_folder = false;
    std::vector<SpringBoardIcon> folder_items;
};

struct SpringBoardLayout {
    std::vector<SpringBoardIcon> dock;
    std::vector<std::vector<SpringBoardIcon>> pages;
};

class SpringBoardClient {
public:
    static std::unique_ptr<SpringBoardClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit SpringBoardClient(std::shared_ptr<MuxConnection> conn);
    ~SpringBoardClient();

    idevice_status_t get_icon_state(SpringBoardLayout& out_layout, uint32_t timeout_ms = 5000);
    idevice_status_t set_icon_state(const SpringBoardLayout& layout, uint32_t timeout_ms = 5000);
    idevice_status_t get_icon_png(std::string_view bundle_id, std::vector<uint8_t>& out_png, uint32_t timeout_ms = 5000);
    idevice_status_t get_wallpaper_png(std::vector<uint8_t>& out_png, uint32_t timeout_ms = 5000);

    /** Groups loose Home Screen page icons into clean category folders (Media, Productivity, Utilities, Apps). */
    static void auto_group_into_folders(SpringBoardLayout& layout);

    static std::string layout_to_json(const SpringBoardLayout& layout);
    static PlistValue  layout_to_plist(const SpringBoardLayout& layout);
    static SpringBoardLayout layout_from_plist(const PlistValue& v);
    static idevice_status_t save_layout_plist(const std::string& path, const SpringBoardLayout& layout);
    static idevice_status_t load_layout_plist(const std::string& path, SpringBoardLayout& out_layout);

private:
    idevice_status_t rpc_plist(const PlistDict& req, PlistValue& out_resp, uint32_t timeout_ms);
    std::shared_ptr<MuxConnection> conn_;
};

/* ---- Feature #3: One-Click Accessibility Remote Controller ---- */

struct AccessibilityState {
    bool assistive_touch     = false;
    bool voice_over          = false;
    bool zoom                = false;
    bool smart_invert        = false;
    bool classic_invert      = false;
    bool bold_text           = false;
    bool grayscale           = false;
    bool reduce_transparency = false;
};

class AccessibilityClient {
public:
    static idevice_status_t get_state(
        std::shared_ptr<MuxSession> session,
        AccessibilityState& out_state,
        uint32_t timeout_ms = 5000);

    /** Toggles one Accessibility feature by canonical name (AssistiveTouch, VoiceOver, Zoom, SmartInvert, ClassicInvert, BoldText, Grayscale, ReduceTransparency). */
    static idevice_status_t set_feature(
        std::shared_ptr<MuxSession> session,
        std::string_view feature_name,
        bool enabled,
        uint32_t timeout_ms = 5000);

    static std::string state_to_json(const AccessibilityState& s);
};

/* ---- Feature #4: Device Power, Erase All Data (No Upgrade) & Batch Activate ---- */

struct BatchActivateResult {
    uint32_t         device_id     = 0;
    idevice_status_t status        = IDEVICE_OK;
    bool             activated     = false;
    bool             setup_skipped = false;
    std::string      detail;
};

class DeviceMaintenanceClient {
public:
    static idevice_status_t reboot(std::shared_ptr<MuxSession> session, uint32_t timeout_ms = 5000);
    static idevice_status_t shutdown(std::shared_ptr<MuxSession> session, uint32_t timeout_ms = 5000);
    static idevice_status_t sleep_device(std::shared_ptr<MuxSession> session, uint32_t timeout_ms = 5000);

    /**
     * Erases all data and settings on the device without upgrading iOS.
     * Requires exact confirm_phrase == "ERASE" as a safety guard.
     */
    static idevice_status_t erase_all_data(
        std::shared_ptr<MuxSession> session,
        std::string_view confirm_phrase,
        uint32_t timeout_ms = 10000);

    /** Activates and optionally skips Setup Assistant across multiple devices in parallel. */
    static std::vector<BatchActivateResult> batch_activate(
        std::shared_ptr<DriverContext> ctx,
        const std::vector<uint32_t>& device_ids,
        bool skip_setup_assistant = true);

    static std::string batch_results_to_json(const std::vector<BatchActivateResult>& res);
};

} // namespace idevice
