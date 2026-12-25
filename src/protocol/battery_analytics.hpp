/**
 * @file battery_analytics.hpp
 * @brief Clean-room Battery Degradation History, 80% Health Forecast,
 *        USB-PD Charger & Cable Auditor, and Printable Hardware/Authenticity
 *        Inspection Report (HTML / JSON / CSV) for CiderBus v1.5.0.
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "diagnostics.hpp"
#include "lockdown.hpp"
#include "media_sync.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

struct ChargerAuditInfo {
    bool        connected        = false;
    bool        is_wireless      = false;
    std::string adapter_name;
    std::string family;          /* "Apple USB-PD", "Apple 5W/12W", "Third-Party USB", "Host USB" */
    int         rated_watts      = 0;
    int         voltage_mv       = 0;
    int         current_ma       = 0;
    double      measured_watts   = 0.0;
    std::string verdict;         /* "Optimal Fast Charge", "Standard Charge", "Slow / Check Cable" */
};

struct BatterySnapshot {
    int64_t     timestamp_utc      = 0;
    std::string udid;
    std::string device_name;
    int         current_pct        = 0;
    int         cycle_count        = 0;
    int         design_mah         = 0;
    int         max_mah            = 0;
    double      health_pct         = 100.0;
    double      design_wh          = 0.0;
    double      max_wh             = 0.0;
    int         voltage_mv         = 0;
    double      temperature_c      = 0.0;
    bool        is_charging        = false;
};

struct BatteryHealthForecast {
    size_t      sample_count          = 0;
    double      current_health_pct    = 100.0;
    double      loss_per_100_cycles   = 0.0;
    int         est_cycles_to_80pct   = -1; /* -1 if already <= 80% or insufficient slope */
    int         est_days_to_80pct     = -1;
    std::string status;               /* "Healthy", "Monitor", "Service Recommended" */
};

struct HardwareInspectionReport {
    LockdownDeviceInfo    device_info;
    BatterySnapshot       battery;
    BatteryHealthForecast forecast;
    ChargerAuditInfo      charger;
    StorageUsageBreakdown storage;
    std::string           factory_origin;
    std::string           activation_state;
    bool                  mdm_supervised = false;
};

class BatteryAnalyticsEngine {
public:
    /** Captures a live BatterySnapshot & ChargerAuditInfo from a Normal-mode device. */
    static idevice_status_t capture_snapshot(
        std::shared_ptr<MuxSession> session,
        BatterySnapshot& out_snap,
        ChargerAuditInfo& out_charger,
        uint32_t timeout_ms = 5000);

    /** Appends snapshot to a CSV history file (creates header if missing). */
    static idevice_status_t append_history_csv(
        const std::string& csv_path,
        const BatterySnapshot& snap);

    /** Loads all snapshots (optionally filtered by udid) from CSV history file. */
    static idevice_status_t load_history_csv(
        const std::string& csv_path,
        std::vector<BatterySnapshot>& out_snaps,
        std::string_view udid_filter = {});

    /** Computes linear-regression degradation slope and 80% health forecast. */
    static BatteryHealthForecast compute_forecast(const std::vector<BatterySnapshot>& snaps);

    /** Decodes Apple factory serial prefix / era hint. */
    static std::string decode_factory_serial(std::string_view serial);

    /** Generates a full Hardware & Authenticity Inspection Report from a connected device. */
    static idevice_status_t generate_inspection_report(
        std::shared_ptr<MuxSession> session,
        const std::string& history_csv_path,
        HardwareInspectionReport& out_report,
        uint32_t timeout_ms = 6000);

    static std::string report_to_html(const HardwareInspectionReport& r);
    static std::string report_to_json(const HardwareInspectionReport& r);
    static std::string charger_to_json(const ChargerAuditInfo& c);
    static std::string forecast_to_json(const BatteryHealthForecast& f);
};

} // namespace idevice
