/**
 * @file afc.hpp
 * @brief Clean-room Apple File Conduit (com.apple.afc) protocol client.
 *
 * Implements Apple's 40-byte binary AFC packet framing ("CFA6LPAA") for
 * browsing, querying, creating, deleting, renaming, reading, and writing
 * files on an iDevice's Media storage over USBMux.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "usbmux_usb.hpp"

namespace idevice {

struct AfcFileInfo {
    uint64_t    size     = 0;
    uint64_t    mtime_ns = 0;
    bool        is_dir   = false;
    std::string ifmt; /* "S_IFDIR", "S_IFREG", etc. */
    std::map<std::string, std::string> raw;
};

using AfcProgressCallback = std::function<void(size_t transferred, size_t total)>;

class AfcClient {
public:
    /** Starts com.apple.afc via Lockdown StartService and connects over USBMux. */
    static std::unique_ptr<AfcClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    static std::unique_ptr<AfcClient> connect_port(
        std::shared_ptr<MuxSession> session,
        uint16_t port,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit AfcClient(std::shared_ptr<MuxConnection> conn);
    ~AfcClient();

    idevice_status_t get_device_info(
        std::map<std::string, std::string>& out_info,
        uint32_t timeout_ms = 5000);

    idevice_status_t read_directory(
        std::string_view path,
        std::vector<std::string>& out_entries,
        uint32_t timeout_ms = 5000);

    idevice_status_t get_file_info(
        std::string_view path,
        AfcFileInfo& out_info,
        uint32_t timeout_ms = 5000);

    idevice_status_t make_directory(std::string_view path, uint32_t timeout_ms = 5000);
    idevice_status_t remove_path(std::string_view path, uint32_t timeout_ms = 5000);
    idevice_status_t rename_path(std::string_view from, std::string_view to, uint32_t timeout_ms = 5000);

    idevice_status_t read_file(
        std::string_view path,
        std::vector<uint8_t>& out_data,
        AfcProgressCallback progress = nullptr,
        uint32_t timeout_ms = 10000);

    idevice_status_t write_file(
        std::string_view path,
        std::span<const uint8_t> data,
        AfcProgressCallback progress = nullptr,
        uint32_t timeout_ms = 10000);

    idevice_status_t push_file(
        const std::string& local_path,
        std::string_view remote_path,
        AfcProgressCallback progress = nullptr,
        uint32_t timeout_ms = 10000);

private:
    struct AfcReply {
        uint64_t operation = 0;
        std::vector<uint8_t> header_extra;
        std::vector<uint8_t> payload;
    };

    idevice_status_t transact(
        uint64_t op,
        std::span<const uint8_t> hdr_extra,
        std::span<const uint8_t> payload,
        AfcReply& out_reply,
        uint32_t timeout_ms);

    std::shared_ptr<MuxConnection> conn_;
    uint64_t next_pkt_num_ = 1;
};

} // namespace idevice
