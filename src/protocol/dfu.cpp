/**
 * @file dfu.cpp
 * @brief USB DFU 1.1 + Apple SecureROM DFU mode protocol implementation.
 */

#include "dfu.hpp"

#include <algorithm>
#include <chrono>
#include <thread>
#include <vector>

namespace idevice {

DfuClient::DfuClient(std::unique_ptr<UsbDeviceHandle> usb)
    : usb_(std::move(usb)) {}

DfuClient::~DfuClient() {
    if (usb_) usb_->close();
}

idevice_status_t DfuClient::get_status(DfuStatus& out_status, uint32_t timeout_ms) {
    if (!usb_) return IDEVICE_ERR_CLOSED;

    uint8_t raw[6] = {};
    size_t transferred = 0;
    idevice_status_t st = usb_->control_transfer(
        IDEVICE_DFU_REQ_TYPE_IN,
        IDEVICE_DFU_GETSTATUS,
        0,
        0,
        raw,
        transferred,
        timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (transferred < 6) return IDEVICE_ERR_PROTOCOL;

    out_status.status          = raw[0];
    out_status.poll_timeout_ms = static_cast<uint32_t>(raw[1]) |
                                 (static_cast<uint32_t>(raw[2]) << 8) |
                                 (static_cast<uint32_t>(raw[3]) << 16);
    out_status.state           = raw[4];
    out_status.string_index    = raw[5];
    return IDEVICE_OK;
}

idevice_status_t DfuClient::get_state(uint8_t& out_state, uint32_t timeout_ms) {
    if (!usb_) return IDEVICE_ERR_CLOSED;

    uint8_t raw[1] = {};
    size_t transferred = 0;
    idevice_status_t st = usb_->control_transfer(
        IDEVICE_DFU_REQ_TYPE_IN,
        IDEVICE_DFU_GETSTATE,
        0,
        0,
        raw,
        transferred,
        timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (transferred < 1) return IDEVICE_ERR_PROTOCOL;
    out_state = raw[0];
    return IDEVICE_OK;
}

idevice_status_t DfuClient::clear_status(uint32_t timeout_ms) {
    if (!usb_) return IDEVICE_ERR_CLOSED;
    size_t transferred = 0;
    return usb_->control_transfer(
        IDEVICE_DFU_REQ_TYPE_OUT,
        IDEVICE_DFU_CLRSTATUS,
        0,
        0,
        {},
        transferred,
        timeout_ms);
}

idevice_status_t DfuClient::abort(uint32_t timeout_ms) {
    if (!usb_) return IDEVICE_ERR_CLOSED;
    size_t transferred = 0;
    return usb_->control_transfer(
        IDEVICE_DFU_REQ_TYPE_OUT,
        IDEVICE_DFU_ABORT,
        0,
        0,
        {},
        transferred,
        timeout_ms);
}

idevice_status_t DfuClient::poll_until_ready(uint8_t expected_state, uint32_t timeout_ms) {
    for (int attempt = 0; attempt < 32; ++attempt) {
        DfuStatus ds{};
        idevice_status_t st = get_status(ds, timeout_ms);
        if (st != IDEVICE_OK) return st;
        if (ds.status != 0 || ds.state == dfu_state::DFU_ERROR) {
            return IDEVICE_ERR_PROTOCOL;
        }
        if (ds.state == expected_state) {
            return IDEVICE_OK;
        }
        if (ds.poll_timeout_ms > 0) {
            uint32_t delay = std::min<uint32_t>(ds.poll_timeout_ms, 50u);
            std::this_thread::sleep_for(std::chrono::milliseconds(delay));
        }
    }
    return IDEVICE_ERR_TIMEOUT;
}

idevice_status_t DfuClient::send_image(
    std::span<const uint8_t> data,
    ProgressCallback progress_cb,
    uint32_t timeout_ms)
{
    if (!usb_) return IDEVICE_ERR_CLOSED;
    if (data.empty()) return IDEVICE_ERR_INVALID_ARG;

    /* If device was left in DFU_ERROR, clear status before starting */
    DfuStatus initial{};
    if (get_status(initial, timeout_ms) == IDEVICE_OK &&
        initial.state == dfu_state::DFU_ERROR) {
        clear_status(timeout_ms);
    }

    uint16_t block_num = 0;
    size_t offset = 0;
    std::vector<uint8_t> chunk;

    while (offset < data.size()) {
        const size_t chunk_len = std::min<size_t>(IDEVICE_DFU_MAX_PACKET_SIZE, data.size() - offset);
        chunk.assign(data.begin() + static_cast<ptrdiff_t>(offset),
                     data.begin() + static_cast<ptrdiff_t>(offset + chunk_len));

        size_t transferred = 0;
        idevice_status_t st = usb_->control_transfer(
            IDEVICE_DFU_REQ_TYPE_OUT,
            IDEVICE_DFU_DNLOAD,
            block_num++,
            0,
            chunk,
            transferred,
            timeout_ms);
        if (st != IDEVICE_OK) return st;

        st = poll_until_ready(dfu_state::DFU_DNLOAD_IDLE, timeout_ms);
        if (st != IDEVICE_OK) return st;

        offset += chunk_len;
        if (progress_cb) {
            progress_cb(offset, data.size());
        }
    }

    /* Finalize image upload with zero-length DFU_DNLOAD to enter MANIFEST */
    size_t zlp_tx = 0;
    idevice_status_t st = usb_->control_transfer(
        IDEVICE_DFU_REQ_TYPE_OUT,
        IDEVICE_DFU_DNLOAD,
        block_num,
        0,
        {},
        zlp_tx,
        timeout_ms);
    if (st != IDEVICE_OK) return st;

    /*
     * Poll manifest state. Real Apple SecureROM transitions:
     * DFU_MANIFEST_SYNC -> DFU_MANIFEST -> DFU_MANIFEST_WAIT_RESET (or USB disconnect)
     * or returns to DFU_IDLE.
     */
    for (int i = 0; i < 8; ++i) {
        DfuStatus ds{};
        st = get_status(ds, timeout_ms);
        if (st == IDEVICE_ERR_NOT_FOUND || st == IDEVICE_ERR_IO) {
            /* Expected when SecureROM resets USB to boot uploaded iBSS */
            return IDEVICE_OK;
        }
        if (st != IDEVICE_OK) return st;
        if (ds.status != 0 || ds.state == dfu_state::DFU_ERROR) {
            return IDEVICE_ERR_PROTOCOL;
        }
        if (ds.state == dfu_state::DFU_MANIFEST_WAIT_RESET ||
            ds.state == dfu_state::DFU_IDLE) {
            return IDEVICE_OK;
        }
        if (ds.poll_timeout_ms > 0) {
            std::this_thread::sleep_for(
                std::chrono::milliseconds(std::min<uint32_t>(ds.poll_timeout_ms, 50u)));
        }
    }

    return IDEVICE_OK;
}

} // namespace idevice
