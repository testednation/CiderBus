/**
 * @file dfu.hpp
 * @brief USB DFU 1.1 + Apple SecureROM DFU mode protocol client.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "idevice/idevice_driver.hpp"
#include "../transport/usb_transport.hpp"

namespace idevice {

namespace dfu_state {
constexpr uint8_t APP_IDLE                = 0;
constexpr uint8_t APP_DETACH              = 1;
constexpr uint8_t DFU_IDLE                = 2;
constexpr uint8_t DFU_DNLOAD_SYNC         = 3;
constexpr uint8_t DFU_DNBUSY              = 4;
constexpr uint8_t DFU_DNLOAD_IDLE         = 5;
constexpr uint8_t DFU_MANIFEST_SYNC       = 6;
constexpr uint8_t DFU_MANIFEST            = 7;
constexpr uint8_t DFU_MANIFEST_WAIT_RESET = 8;
constexpr uint8_t DFU_UPLOAD_IDLE         = 9;
constexpr uint8_t DFU_ERROR               = 10;
} // namespace dfu_state

class DfuClient {
public:
    explicit DfuClient(std::unique_ptr<UsbDeviceHandle> usb);
    ~DfuClient();

    DfuClient(const DfuClient&) = delete;
    DfuClient& operator=(const DfuClient&) = delete;

    const DeviceDescriptor& descriptor() const noexcept { return usb_->descriptor(); }

    idevice_status_t get_status(DfuStatus& out_status, uint32_t timeout_ms = 5000);
    idevice_status_t get_state(uint8_t& out_state, uint32_t timeout_ms = 5000);
    idevice_status_t clear_status(uint32_t timeout_ms = 5000);
    idevice_status_t abort(uint32_t timeout_ms = 5000);

    /**
     * Uploads a signed IMG3/IMG4/iBSS image to Apple SecureROM in DFU mode:
     * sends <=2048-byte DFU_DNLOAD packets with GETSTATUS polling, followed
     * by a zero-length DFU_DNLOAD and manifest completion polling.
     */
    idevice_status_t send_image(
        std::span<const uint8_t> data,
        ProgressCallback progress_cb = nullptr,
        uint32_t timeout_ms = 5000);

private:
    idevice_status_t poll_until_ready(uint8_t expected_state, uint32_t timeout_ms);

    std::unique_ptr<UsbDeviceHandle> usb_;
};

} // namespace idevice
