/**
 * @file screenshotr.hpp
 * @brief Clean-room Apple com.apple.mobile.screenshotr client.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

class ScreenshotClient {
public:
    static std::unique_ptr<ScreenshotClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit ScreenshotClient(std::shared_ptr<MuxConnection> conn);
    ~ScreenshotClient();

    /** Captures a device screenshot (PNG or TIFF bytes) into out_image_bytes. */
    idevice_status_t capture(std::vector<uint8_t>& out_image_bytes, uint32_t timeout_ms = 10000);

    /** Captures and writes directly to dest_path. */
    idevice_status_t capture_to_file(const std::string& dest_path, uint32_t timeout_ms = 10000);

    /** Generates a clean minimal valid PNG image (used by mock simulator & fallback previews). */
    static std::vector<uint8_t> make_demo_png(uint32_t width = 120, uint32_t height = 220);

private:
    std::shared_ptr<MuxConnection> conn_;
    bool                           version_exchanged_ = false;
};

} // namespace idevice
