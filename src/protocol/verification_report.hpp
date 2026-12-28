/**
 * @file verification_report.hpp
 * @brief CiderBus v1.6.0 (3u Toolbox):
 *   - Feature #1: 3uTools-Style iDevice Verification Report & 0-100 Authenticity Scorecard
 *                 (Ex-Factory vs. Live Component Serials, Model Prefix & Sales Region Decoder)
 *   - Feature #13: Repair-Shop Hardware QC Diagnostic Checklist (Pass/Fail Telemetry Report)
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "lockdown.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

struct VerificationCheckItem {
    std::string part_name;        /* e.g. "Battery Serial", "Front Camera", "Storage Capacity" */
    std::string factory_value;
    std::string live_value;
    std::string status;           /* "Normal", "May Be Changed", "Info" */
    int         deduction = 0;    /* Score points deducted when mismatched */
};

struct DeviceVerificationReport {
    LockdownDeviceInfo device_info;
    std::string model_number;
    std::string sales_channel;    /* "Retail (Brand New)", "Apple Refurbished", "Apple Replacement", "Retail Demo" */
    std::string region_code;      /* e.g. "LL/A" */
    std::string region_country;   /* e.g. "United States" */
    std::string device_color;
    std::string factory_origin;
    std::string wifi_mac;
    std::string bt_mac;
    std::string imei;
    std::string iccid;
    std::string baseband_version;
    int         battery_cycles    = 0;
    double      battery_health    = 100.0;
    int         score             = 100;   /* 0..100 */
    std::string verdict;                   /* "Authentic / All Original", "Minor Service History", "Parts Replaced / Caution" */
    std::vector<VerificationCheckItem> items;
};

struct QcCheckItem {
    std::string subsystem;  /* "Battery", "Thermal", "Wi-Fi", "Bluetooth", "Cellular", "Baseband", "NAND", "Biometrics", "Cameras", "Activation" */
    std::string reading;
    bool        passed = true;
    std::string note;
};

struct HardwareQcReport {
    std::string device_name;
    std::string product_type;
    std::string ios_version;
    std::string udid;
    int         passed_count = 0;
    int         failed_count = 0;
    bool        overall_pass = true;
    std::vector<QcCheckItem> checks;
};

class VerificationEngine {
public:
    /** Decodes Apple ModelNumber prefix (M/F/N/3) to sales channel classification. */
    static std::string decode_sales_channel(std::string_view model_number);

    /** Decodes Apple RegionInfo suffix (e.g. LL/A, C/A, B/A, J/A, CH/A, ZD/A) to region/country. */
    static std::string decode_sales_region(std::string_view region_code);

    /** Runs full 3uTools-style local offline component cross-check & 0-100 authenticity scoring. */
    static idevice_status_t run_verification(
        std::shared_ptr<MuxSession> session,
        DeviceVerificationReport& out_report,
        uint32_t timeout_ms = 6000);

    /** Computes score & verdict from items (also usable offline for custom checks/unit tests). */
    static void evaluate_score(DeviceVerificationReport& report);

    /** Runs single-click repair-shop Hardware QC checklist (Feature #13). */
    static idevice_status_t run_hardware_qc(
        std::shared_ptr<MuxSession> session,
        HardwareQcReport& out_qc,
        uint32_t timeout_ms = 6000);

    static std::string verification_to_json(const DeviceVerificationReport& r);
    static std::string verification_to_html(const DeviceVerificationReport& r);
    static std::string qc_to_json(const HardwareQcReport& q);
    static std::string qc_to_html(const HardwareQcReport& q);
};

} // namespace idevice
