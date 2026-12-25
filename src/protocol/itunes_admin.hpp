/**
 * @file itunes_admin.hpp
 * @brief Clean-room iTunes Device Administration & MobileSync clients:
 *   - Device Rename (Lockdown SetValue DeviceName)
 *   - Activation State, Activate / Deactivate
 *   - Wi-Fi Sync Enable / Disable (com.apple.mobile.wireless_lockdown)
 *   - Encrypted Backup Password Manager (com.apple.mobile.backup)
 *   - MobileSync (com.apple.mobilesync): Contacts (.vcf), Calendars (.ics), Notes
 */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plist.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

struct ContactRecord {
    std::string uid;
    std::string full_name;
    std::string phone;
    std::string email;
    std::string organization;
};

struct CalendarEventRecord {
    std::string uid;
    std::string summary;
    std::string start_iso;
    std::string end_iso;
    std::string location;
};

struct NoteRecord {
    std::string uid;
    std::string title;
    std::string body;
    std::string modified_iso;
};

struct DeviceAdminStatus {
    std::string device_name;
    std::string activation_state; /* "Activated" / "Unactivated" */
    bool        wifi_sync_enabled  = false;
    bool        backup_encrypted   = false;
};

class ItunesAdminClient {
public:
    static idevice_status_t get_admin_status(
        std::shared_ptr<MuxSession> session,
        DeviceAdminStatus& out_status,
        uint32_t timeout_ms = 5000);

    static idevice_status_t rename_device(
        std::shared_ptr<MuxSession> session,
        std::string_view new_name,
        uint32_t timeout_ms = 5000);

    static idevice_status_t set_wifi_sync(
        std::shared_ptr<MuxSession> session,
        bool enabled,
        uint32_t timeout_ms = 5000);

    static idevice_status_t set_backup_encryption(
        std::shared_ptr<MuxSession> session,
        bool enabled,
        std::string_view password,
        uint32_t timeout_ms = 5000);

    static idevice_status_t activate_device(
        std::shared_ptr<MuxSession> session,
        bool activate = true,
        uint32_t timeout_ms = 5000);

    static std::string status_to_json(const DeviceAdminStatus& s);
};

class MobileSyncClient {
public:
    static std::unique_ptr<MobileSyncClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit MobileSyncClient(std::shared_ptr<MuxConnection> conn);
    ~MobileSyncClient();

    idevice_status_t fetch_contacts(std::vector<ContactRecord>& out_contacts, uint32_t timeout_ms = 8000);
    idevice_status_t fetch_calendars(std::vector<CalendarEventRecord>& out_events, uint32_t timeout_ms = 8000);
    idevice_status_t fetch_notes(std::vector<NoteRecord>& out_notes, uint32_t timeout_ms = 8000);

    static std::string contacts_to_vcard(const std::vector<ContactRecord>& contacts);
    static std::string calendars_to_ics(const std::vector<CalendarEventRecord>& events);
    static std::string notes_to_json(const std::vector<NoteRecord>& notes);

private:
    idevice_status_t sync_dataclass(std::string_view data_class, PlistValue& out_records, uint32_t timeout_ms);
    std::shared_ptr<MuxConnection> conn_;
};

} // namespace idevice
