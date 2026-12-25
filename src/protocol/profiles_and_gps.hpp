/**
 * @file profiles_and_gps.hpp
 * @brief Clean-room Provisioning/Configuration Profile Manager (misagent / MCInstall)
 *        and GPS Location Simulator (com.apple.dt.simulatelocation).
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

struct DeviceProfileInfo {
    std::string uuid;
    std::string name;
    std::string type;        /* "Provisioning" or "Configuration" */
    std::string team_id;
    std::string expiration;
};

class ProfileManagerClient {
public:
    static std::unique_ptr<ProfileManagerClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit ProfileManagerClient(std::shared_ptr<MuxConnection> conn);
    ~ProfileManagerClient();

    idevice_status_t list_profiles(
        std::vector<DeviceProfileInfo>& out_profiles,
        uint32_t timeout_ms = 5000);

    idevice_status_t install_profile(
        const std::string& local_profile_path,
        uint32_t timeout_ms = 10000);

    idevice_status_t remove_profile(
        std::string_view uuid,
        uint32_t timeout_ms = 5000);

    static std::string to_json(const std::vector<DeviceProfileInfo>& profiles);

private:
    std::shared_ptr<MuxConnection> conn_;
};

class LocationSimulatorClient {
public:
    static std::unique_ptr<LocationSimulatorClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit LocationSimulatorClient(std::shared_ptr<MuxConnection> conn);
    ~LocationSimulatorClient();

    /** Sets simulated GPS coordinates (e.g. 37.3349, -122.0090). */
    idevice_status_t set_location(double latitude, double longitude, uint32_t timeout_ms = 5000);

    /** Stops GPS simulation and restores real hardware location. */
    idevice_status_t clear_location(uint32_t timeout_ms = 5000);

private:
    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
