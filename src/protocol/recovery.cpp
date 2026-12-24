/**
 * @file recovery.cpp
 * @brief Apple Recovery Mode (iBoot / iBEC / iBSS) USB protocol implementation.
 */

#include "recovery.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace idevice {

RecoveryClient::RecoveryClient(std::unique_ptr<UsbDeviceHandle> usb)
    : usb_(std::move(usb)) {}

RecoveryClient::~RecoveryClient() {
    if (usb_) usb_->close();
}

idevice_status_t RecoveryClient::send_command(std::string_view command, uint32_t timeout_ms) {
    if (!usb_) return IDEVICE_ERR_CLOSED;
    if (command.empty() || command.size() >= IDEVICE_RECOVERY_MAX_CMD_LEN) {
        return IDEVICE_ERR_INVALID_ARG;
    }

    std::vector<uint8_t> buf(command.size() + 1, 0);
    std::memcpy(buf.data(), command.data(), command.size());

    size_t transferred = 0;
    return usb_->control_transfer(
        IDEVICE_RECOVERY_REQ_CMD_TYPE, /* 0x40: Host->Device Vendor */
        0x00,
        0x0000,
        0x0000,
        buf,
        transferred,
        timeout_ms);
}

idevice_status_t RecoveryClient::getenv(
    std::string_view name,
    std::string& out_value,
    uint32_t timeout_ms)
{
    out_value.clear();
    if (!usb_) return IDEVICE_ERR_CLOSED;
    if (name.empty()) return IDEVICE_ERR_INVALID_ARG;

    std::string cmd = "getenv ";
    cmd.append(name);
    idevice_status_t st = send_command(cmd, timeout_ms);
    if (st != IDEVICE_OK) return st;

    std::vector<uint8_t> resp(256, 0);
    size_t transferred = 0;
    st = usb_->control_transfer(
        IDEVICE_USB_REQ_TYPE_VENDOR_IN, /* 0xC0: Device->Host Vendor */
        0x00,
        0x0000,
        0x0000,
        resp,
        transferred,
        timeout_ms);
    if (st != IDEVICE_OK) return st;

    size_t len = 0;
    while (len < transferred && resp[len] != '\0') {
        ++len;
    }
    out_value.assign(reinterpret_cast<const char*>(resp.data()), len);
    return IDEVICE_OK;
}

idevice_status_t RecoveryClient::setenv(
    std::string_view name,
    std::string_view value,
    uint32_t timeout_ms)
{
    if (name.empty()) return IDEVICE_ERR_INVALID_ARG;
    std::string cmd = "setenv ";
    cmd.append(name);
    cmd.push_back(' ');
    cmd.append(value);
    return send_command(cmd, timeout_ms);
}

idevice_status_t RecoveryClient::saveenv(uint32_t timeout_ms) {
    return send_command("saveenv", timeout_ms);
}

idevice_status_t RecoveryClient::reboot(uint32_t timeout_ms) {
    return send_command("reboot", timeout_ms);
}

idevice_status_t RecoveryClient::exit_recovery(uint32_t timeout_ms) {
    idevice_status_t st = setenv("auto-boot", "true", timeout_ms);
    if (st != IDEVICE_OK) return st;
    st = saveenv(timeout_ms);
    if (st != IDEVICE_OK) return st;
    return reboot(timeout_ms);
}

idevice_status_t RecoveryClient::send_buffer(
    std::span<const uint8_t> data,
    ProgressCallback progress_cb,
    uint32_t timeout_ms)
{
    if (!usb_) return IDEVICE_ERR_CLOSED;
    if (data.empty()) return IDEVICE_ERR_INVALID_ARG;

    /* Prepare iBoot receive buffer via Vendor/Interface control transfer 0x41/0x00 */
    size_t ctrl_tx = 0;
    idevice_status_t st = usb_->control_transfer(
        IDEVICE_RECOVERY_REQ_FILE_TYPE,
        0x00,
        0x0000,
        0x0000,
        {},
        ctrl_tx,
        timeout_ms);
    if (st != IDEVICE_OK) return st;

    /* Switch interface 0 to alternate setting 1 to activate Bulk OUT endpoint 0x04 */
    st = usb_->set_alt_setting(0, 1);
    if (st != IDEVICE_OK) return st;

    size_t offset = 0;
    while (offset < data.size()) {
        size_t chunk_len = std::min<size_t>(IDEVICE_RECOVERY_CHUNK_SIZE, data.size() - offset);
        size_t sent = 0;
        st = usb_->bulk_write(data.subspan(offset, chunk_len), sent, timeout_ms, false);
        if (st != IDEVICE_OK) {
            usb_->set_alt_setting(0, 0);
            return st;
        }
        offset += sent;
        if (progress_cb) {
            progress_cb(offset, data.size());
        }
    }

    /* Restore alternate setting 0 */
    usb_->set_alt_setting(0, 0);
    return IDEVICE_OK;
}

} // namespace idevice
