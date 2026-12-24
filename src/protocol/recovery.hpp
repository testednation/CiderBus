/**
 * @file recovery.hpp
 * @brief Apple Recovery Mode (iBoot / iBEC / iBSS) USB protocol client.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "idevice/idevice_driver.hpp"
#include "../transport/usb_transport.hpp"

namespace idevice {

class RecoveryClient {
public:
    explicit RecoveryClient(std::unique_ptr<UsbDeviceHandle> usb);
    ~RecoveryClient();

    RecoveryClient(const RecoveryClient&) = delete;
    RecoveryClient& operator=(const RecoveryClient&) = delete;

    const DeviceDescriptor& descriptor() const noexcept { return usb_->descriptor(); }

    /** Sends an ASCII command to iBoot via vendor control transfer 0x40/0x00. */
    idevice_status_t send_command(std::string_view command, uint32_t timeout_ms = 5000);

    /** Reads an iBoot environment variable via getenv + control IN 0xC0/0x00. */
    idevice_status_t getenv(std::string_view name, std::string& out_value, uint32_t timeout_ms = 5000);

    /** Sets an iBoot environment variable. */
    idevice_status_t setenv(std::string_view name, std::string_view value, uint32_t timeout_ms = 5000);

    /** Persists iBoot environment variables to NVRAM. */
    idevice_status_t saveenv(uint32_t timeout_ms = 5000);

    /** Reboots the device from Recovery mode. */
    idevice_status_t reboot(uint32_t timeout_ms = 5000);

    /** Restores auto-boot=true, saves NVRAM, and reboots into normal iOS. */
    idevice_status_t exit_recovery(uint32_t timeout_ms = 5000);

    /** Uploads a firmware/image buffer (e.g., iBEC, ramdisk, kernelcache) over bulk OUT. */
    idevice_status_t send_buffer(
        std::span<const uint8_t> data,
        ProgressCallback progress_cb = nullptr,
        uint32_t timeout_ms = 10000);

private:
    std::unique_ptr<UsbDeviceHandle> usb_;
};

} // namespace idevice
