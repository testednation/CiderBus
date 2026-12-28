/**
 * @file mock_transport.hpp
 * @brief Simulated Apple iDevice USB transport for deterministic testing
 *        across Normal (USBMux v1/v2), Recovery (iBoot), and DFU (SecureROM).
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "usb_transport.hpp"

namespace idevice {

using MockTcpServiceHandler = std::function<std::vector<uint8_t>(std::span<const uint8_t>)>;

struct MockDeviceConfig {
    uint32_t       device_id = 1;
    uint16_t       product_id = IDEVICE_PID_IOS_COMPOSITE;
    std::string    serial;
    uint32_t       usbmux_version = 2; /* 1 or 2 */
    /* Map of device TCP port -> request/response handler for Normal mode */
    std::unordered_map<uint16_t, MockTcpServiceHandler> tcp_services;
    /* Initial iBoot env variables for Recovery mode */
    std::unordered_map<std::string, std::string> recovery_env;
    /* Start DFU in DFU_ERROR state to test CLRSTATUS recovery */
    bool           dfu_start_in_error = false;
    /* Optional: fragment USB bulk IN replies into small chunks to test frame reassembly */
    size_t         max_bulk_read_chunk = 0;
    /* Optional: emit a PROTO_SETUP (8) packet after USBMux v2 version negotiation */
    bool           send_proto_setup = false;
};

struct MockDeviceTelemetry {
    std::vector<std::string> recovery_commands;
    std::vector<uint8_t>     recovery_uploaded_image;
    std::vector<uint8_t>     dfu_uploaded_image;
    uint32_t                 dfu_blocks_received = 0;
    bool                     dfu_manifest_completed = false;
    bool                     dfu_aborted = false;
};

class MockUsbTransport final : public UsbTransport {
public:
    MockUsbTransport() = default;
    ~MockUsbTransport() override = default;

    void add_device(MockDeviceConfig cfg);
    void remove_device(uint32_t device_id);
    std::shared_ptr<MockDeviceTelemetry> telemetry(uint32_t device_id) const;

    /** Creates a realistic simulated lockdownd (port 62078) XML plist RPC handler. */
    static MockTcpServiceHandler make_lockdownd_handler(
        std::string device_name,
        std::string product_type,
        std::string product_version,
        std::string udid,
        std::function<void()> on_enter_recovery = nullptr);

    /** Creates a stateful virtual Apple File Conduit (com.apple.afc) service handler. */
    static MockTcpServiceHandler make_afc_handler();

    /** Creates a simulated com.apple.syslog_relay streaming console log handler. */
    static MockTcpServiceHandler make_syslog_handler();

    /** Creates a simulated com.apple.mobile.diagnostics_relay handler. */
    static MockTcpServiceHandler make_diagnostics_handler();

    /** Creates a simulated com.apple.mobile.installation_proxy handler (Browse/Install/Uninstall/Archive). */
    static MockTcpServiceHandler make_install_proxy_handler();

    /** Creates v1.3.0 simulated service handlers (Backup2, HouseArrest, Screenshotr, CrashReports, DDI, Processes, Profiles, GPS). */
    static MockTcpServiceHandler make_mobilebackup2_handler(std::string device_name, std::string product_type, std::string product_version);
    static MockTcpServiceHandler make_house_arrest_handler();
    static MockTcpServiceHandler make_screenshotr_handler();
    static MockTcpServiceHandler make_crash_report_handler();
    static MockTcpServiceHandler make_image_mounter_handler();
    static MockTcpServiceHandler make_process_inspector_handler();
    static MockTcpServiceHandler make_profile_manager_handler();
    static MockTcpServiceHandler make_location_simulator_handler();
    static MockTcpServiceHandler make_mobilesync_handler();
    static MockTcpServiceHandler make_springboard_handler();
    static MockTcpServiceHandler make_afc2_handler();
    static MockTcpServiceHandler make_obliteration_handler();

    /** Populates a MockDeviceConfig with all v1.2 + v1.3 services. */
    static void attach_v12_services(
        MockDeviceConfig& cfg,
        std::string device_name,
        std::string product_type,
        std::string product_version,
        std::string udid);

    /** Creates a pre-populated MockUsbTransport with Normal, Recovery, and DFU demo devices. */
    static std::shared_ptr<MockUsbTransport> create_demo_transport();

    std::string name() const override { return "mock-usb"; }
    std::vector<DeviceDescriptor> enumerate() const override;
    std::unique_ptr<UsbDeviceHandle> open(
        uint32_t device_id,
        idevice_status_t* out_err = nullptr) override;

private:
    struct Entry {
        MockDeviceConfig cfg;
        std::shared_ptr<MockDeviceTelemetry> stats;
    };

    mutable std::mutex mu_;
    std::unordered_map<uint32_t, Entry> devices_;
};

} // namespace idevice
