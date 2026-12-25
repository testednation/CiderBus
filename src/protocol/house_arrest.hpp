/**
 * @file house_arrest.hpp
 * @brief Clean-room Apple com.apple.mobile.house_arrest client (App File Sharing).
 *
 * Negotiates VendDocuments or VendContainer for a given bundle ID and transitions
 * the connection directly into a scoped AfcClient.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

#include "afc.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

class HouseArrestClient {
public:
    /**
     * Connects to com.apple.mobile.house_arrest, requests VendDocuments (or
     * VendContainer when container_mode=true) for bundle_id, and returns a
     * ready-to-use AfcClient scoped to that app's sandbox.
     */
    static std::unique_ptr<AfcClient> open_app_afc(
        std::shared_ptr<MuxSession> session,
        std::string_view bundle_id,
        bool container_mode = false,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);
};

} // namespace idevice
