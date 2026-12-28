/**
 * @file crash_report.hpp
 * @brief Clean-room Apple com.apple.crashreportcopymobile client & ZIP bundler.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "afc.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

struct CrashReportEntry {
    std::string path;      /* e.g. "/SpringBoard-2026-12-24-010203.ips" */
    std::string name;
    uint64_t    size = 0;
};

class CrashReportClient {
public:
    static std::unique_ptr<CrashReportClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit CrashReportClient(std::unique_ptr<AfcClient> afc);
    ~CrashReportClient() = default;

    /** Lists .ips / .crash / .panic reports matching optional filter substring. */
    idevice_status_t list_reports(
        std::vector<CrashReportEntry>& out_reports,
        std::string_view filter = "",
        uint32_t timeout_ms = 8000);

    idevice_status_t read_report(
        std::string_view remote_path,
        std::vector<uint8_t>& out_data,
        uint32_t timeout_ms = 8000);

    idevice_status_t clear_report(
        std::string_view remote_path,
        uint32_t timeout_ms = 8000) {
        return afc_ ? afc_->remove_path(remote_path, timeout_ms) : IDEVICE_ERR_CLOSED;
    }

    /** Pulls matching crash reports and writes a standard stored-ZIP archive (zero external deps). */
    idevice_status_t export_zip(
        const std::string& dest_zip_path,
        std::string_view filter = "",
        size_t* out_count = nullptr,
        uint32_t timeout_ms = 15000);

    static std::string to_json(const std::vector<CrashReportEntry>& reports);

private:
    std::unique_ptr<AfcClient> afc_;
};

} // namespace idevice
