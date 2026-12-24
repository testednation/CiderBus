/**
 * @file install_proxy.hpp
 * @brief Clean-room Apple com.apple.mobile.installation_proxy client.
 *
 * Browses installed User/System/All iOS applications and exports inventories
 * to JSON or CSV.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

struct InstalledAppInfo {
    std::string bundle_id;
    std::string display_name;
    std::string short_version;
    std::string bundle_version;
    std::string app_type; /* "User" or "System" */
    std::string path;
};

class InstallProxyClient {
public:
    static std::unique_ptr<InstallProxyClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit InstallProxyClient(std::shared_ptr<MuxConnection> conn);
    ~InstallProxyClient();

    /** app_type: "Any", "User", or "System". */
    idevice_status_t browse_apps(
        std::string_view app_type,
        std::vector<InstalledAppInfo>& out_apps,
        uint32_t timeout_ms = 10000);

    static std::string to_json(const std::vector<InstalledAppInfo>& apps);
    static std::string to_csv(const std::vector<InstalledAppInfo>& apps);

private:
    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
