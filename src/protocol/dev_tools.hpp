/**
 * @file dev_tools.hpp
 * @brief Clean-room Apple Developer Disk Image Mounter (mobile_image_mounter)
 *        and Process/App Inspector + Debugserver bridge.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

struct MountedImageInfo {
    std::string image_type;      /* "Developer", "Cryptex", "Personalized" */
    std::string signature_hex;
};

class ImageMounterClient {
public:
    static std::unique_ptr<ImageMounterClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit ImageMounterClient(std::shared_ptr<MuxConnection> conn);
    ~ImageMounterClient();

    idevice_status_t lookup_images(
        std::string_view image_type,
        std::vector<MountedImageInfo>& out_images,
        uint32_t timeout_ms = 5000);

    idevice_status_t mount_image(
        const std::string& dmg_path,
        const std::string& signature_path,
        std::string_view image_type = "Developer",
        uint32_t timeout_ms = 30000);

    idevice_status_t unmount_image(
        std::string_view mount_path = "/Developer",
        uint32_t timeout_ms = 5000);

    static std::string to_json(const std::vector<MountedImageInfo>& images);

private:
    std::shared_ptr<MuxConnection> conn_;
};

struct DeviceProcessInfo {
    int         pid = 0;
    std::string name;
    std::string bundle_id;
    bool        is_application = false;
};

class ProcessInspectorClient {
public:
    static std::unique_ptr<ProcessInspectorClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit ProcessInspectorClient(std::shared_ptr<MuxConnection> conn);
    ~ProcessInspectorClient();

    idevice_status_t list_processes(
        std::vector<DeviceProcessInfo>& out_procs,
        uint32_t timeout_ms = 5000);

    idevice_status_t launch_app(
        std::string_view bundle_id,
        int& out_pid,
        uint32_t timeout_ms = 5000);

    idevice_status_t kill_process(
        int pid,
        uint32_t timeout_ms = 5000);

    static std::string to_json(const std::vector<DeviceProcessInfo>& procs);

private:
    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
