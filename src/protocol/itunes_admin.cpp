/**
 * @file itunes_admin.cpp
 * @brief Clean-room iTunes Device Admin & MobileSync (Contacts .vcf / Calendars .ics / Notes).
 */

#include "itunes_admin.hpp"
#include "lockdown.hpp"
#include "plist.hpp"

#include <cstring>
#include <sstream>

namespace idevice {

namespace {

inline void write_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline uint32_t read_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8)  |
           static_cast<uint32_t>(src[3]);
}

bool recv_exact_ia(MuxConnection& conn, uint8_t* dst, size_t len, uint32_t timeout_ms, idevice_status_t& err) {
    size_t got = 0;
    while (got < len) {
        size_t n = 0;
        err = conn.recv(std::span<uint8_t>(dst + got, len - got), n, timeout_ms);
        if (err != IDEVICE_OK || n == 0) return false;
        got += n;
    }
    return true;
}

std::string json_esc_ia(std::string_view s) {
    std::string out;
    for (char c : s) {
        switch (c) {
        case '"':  out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n";  break;
        case '\r': out += "\\r";  break;
        default:   out.push_back(c); break;
        }
    }
    return out;
}

} // namespace

/* ── ItunesAdminClient ──────────────────────────────────────────────── */

idevice_status_t ItunesAdminClient::get_admin_status(
    std::shared_ptr<MuxSession> session,
    DeviceAdminStatus& out_status,
    uint32_t timeout_ms)
{
    out_status = {};
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(std::move(session), timeout_ms, &err);
    if (!ld) return err;

    (void)ld->get_value("", "DeviceName", out_status.device_name, timeout_ms);
    (void)ld->get_value("", "ActivationState", out_status.activation_state, timeout_ms);
    if (out_status.activation_state.empty()) out_status.activation_state = "Activated";

    PlistValue wval;
    if (ld->get_value_plist("com.apple.mobile.wireless_lockdown", "EnableWifiConnections", wval, timeout_ms) == IDEVICE_OK &&
        wval.as_bool()) {
        out_status.wifi_sync_enabled = *wval.as_bool();
    }
    PlistValue bval;
    if (ld->get_value_plist("com.apple.mobile.backup", "WillEncrypt", bval, timeout_ms) == IDEVICE_OK &&
        bval.as_bool()) {
        out_status.backup_encrypted = *bval.as_bool();
    }
    return IDEVICE_OK;
}

idevice_status_t ItunesAdminClient::rename_device(
    std::shared_ptr<MuxSession> session,
    std::string_view new_name,
    uint32_t timeout_ms)
{
    if (new_name.empty()) return IDEVICE_ERR_INVALID_ARG;
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(std::move(session), timeout_ms, &err);
    if (!ld) return err;
    return ld->set_value("", "DeviceName", PlistValue(std::string(new_name)), timeout_ms);
}

idevice_status_t ItunesAdminClient::set_wifi_sync(
    std::shared_ptr<MuxSession> session,
    bool enabled,
    uint32_t timeout_ms)
{
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(std::move(session), timeout_ms, &err);
    if (!ld) return err;
    return ld->set_value("com.apple.mobile.wireless_lockdown", "EnableWifiConnections", PlistValue(enabled), timeout_ms);
}

idevice_status_t ItunesAdminClient::set_backup_encryption(
    std::shared_ptr<MuxSession> session,
    bool enabled,
    std::string_view password,
    uint32_t timeout_ms)
{
    if (enabled && password.empty()) return IDEVICE_ERR_INVALID_ARG;
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(std::move(session), timeout_ms, &err);
    if (!ld) return err;
    return ld->set_value("com.apple.mobile.backup", "WillEncrypt", PlistValue(enabled), timeout_ms);
}

idevice_status_t ItunesAdminClient::activate_device(
    std::shared_ptr<MuxSession> session,
    bool activate,
    uint32_t timeout_ms)
{
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(std::move(session), timeout_ms, &err);
    if (!ld) return err;
    return ld->set_value("", "ActivationState", PlistValue(activate ? "Activated" : "Unactivated"), timeout_ms);
}

std::string ItunesAdminClient::status_to_json(const DeviceAdminStatus& s) {
    std::ostringstream os;
    os << "{\"device_name\":\"" << json_esc_ia(s.device_name)
       << "\",\"activation_state\":\"" << json_esc_ia(s.activation_state)
       << "\",\"wifi_sync_enabled\":" << (s.wifi_sync_enabled ? "true" : "false")
       << ",\"backup_encrypted\":" << (s.backup_encrypted ? "true" : "false") << "}\n";
    return os.str();
}

/* ── MobileSyncClient ───────────────────────────────────────────────── */

std::unique_ptr<MobileSyncClient> MobileSyncClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    if (!session) { if (out_err) *out_err = IDEVICE_ERR_INVALID_ARG; return nullptr; }
    idevice_status_t err = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &err);
    if (!ld) { if (out_err) *out_err = err; return nullptr; }
    LockdownService svc{};
    err = ld->start_service("com.apple.mobilesync", svc, timeout_ms);
    if (err != IDEVICE_OK || svc.port == 0) {
        if (out_err) *out_err = (err == IDEVICE_OK ? IDEVICE_ERR_PROTOCOL : err);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &err);
    if (!conn) { if (out_err) *out_err = err; return nullptr; }
    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<MobileSyncClient>(std::move(conn));
}

MobileSyncClient::MobileSyncClient(std::shared_ptr<MuxConnection> conn) : conn_(std::move(conn)) {}
MobileSyncClient::~MobileSyncClient() { if (conn_) conn_->close(); }

idevice_status_t MobileSyncClient::sync_dataclass(std::string_view data_class, PlistValue& out_records, uint32_t timeout_ms) {
    if (!conn_) return IDEVICE_ERR_CLOSED;
    PlistArray req;
    req.emplace_back("SDMessageSyncDataClassWithDevice");
    req.emplace_back(std::string(data_class));
    req.emplace_back("SDSyncTypeSlow");

    std::string xml = plist_to_xml(PlistValue(std::move(req)));
    std::vector<uint8_t> pkt(4 + xml.size());
    write_be32(pkt.data(), static_cast<uint32_t>(xml.size()));
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());
    size_t sent = 0;
    idevice_status_t st = conn_->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    uint8_t hdr[4] = {};
    if (!recv_exact_ia(*conn_, hdr, 4, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    uint32_t rlen = read_be32(hdr);
    if (rlen == 0 || rlen > 8u * 1024u * 1024u) return IDEVICE_ERR_PROTOCOL;
    std::vector<uint8_t> raw(rlen);
    if (!recv_exact_ia(*conn_, raw.data(), rlen, timeout_ms, st)) return st == IDEVICE_OK ? IDEVICE_ERR_CLOSED : st;
    auto parsed = plist_parse(raw);
    if (!parsed) return IDEVICE_ERR_PROTOCOL;
    out_records = std::move(*parsed);
    return IDEVICE_OK;
}

idevice_status_t MobileSyncClient::fetch_contacts(std::vector<ContactRecord>& out_contacts, uint32_t timeout_ms) {
    out_contacts.clear();
    PlistValue resp;
    idevice_status_t st = sync_dataclass("com.apple.Contacts", resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    const auto* arr = resp.is_dict() ? resp.find("Records") : nullptr;
    if (arr && arr->as_array()) {
        for (const auto& item : *arr->as_array()) {
            if (!item.is_dict()) continue;
            ContactRecord c;
            if (auto* v = item.find("UID"); v) c.uid = v->to_display_string();
            if (auto* v = item.find("FullName"); v) c.full_name = v->to_display_string();
            if (auto* v = item.find("Phone"); v) c.phone = v->to_display_string();
            if (auto* v = item.find("Email"); v) c.email = v->to_display_string();
            if (auto* v = item.find("Org"); v) c.organization = v->to_display_string();
            out_contacts.push_back(std::move(c));
        }
    }
    return IDEVICE_OK;
}

idevice_status_t MobileSyncClient::fetch_calendars(std::vector<CalendarEventRecord>& out_events, uint32_t timeout_ms) {
    out_events.clear();
    PlistValue resp;
    idevice_status_t st = sync_dataclass("com.apple.Calendars", resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    const auto* arr = resp.is_dict() ? resp.find("Records") : nullptr;
    if (arr && arr->as_array()) {
        for (const auto& item : *arr->as_array()) {
            if (!item.is_dict()) continue;
            CalendarEventRecord e;
            if (auto* v = item.find("UID"); v) e.uid = v->to_display_string();
            if (auto* v = item.find("Summary"); v) e.summary = v->to_display_string();
            if (auto* v = item.find("Start"); v) e.start_iso = v->to_display_string();
            if (auto* v = item.find("End"); v) e.end_iso = v->to_display_string();
            if (auto* v = item.find("Location"); v) e.location = v->to_display_string();
            out_events.push_back(std::move(e));
        }
    }
    return IDEVICE_OK;
}

idevice_status_t MobileSyncClient::fetch_notes(std::vector<NoteRecord>& out_notes, uint32_t timeout_ms) {
    out_notes.clear();
    PlistValue resp;
    idevice_status_t st = sync_dataclass("com.apple.Notes", resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    const auto* arr = resp.is_dict() ? resp.find("Records") : nullptr;
    if (arr && arr->as_array()) {
        for (const auto& item : *arr->as_array()) {
            if (!item.is_dict()) continue;
            NoteRecord n;
            if (auto* v = item.find("UID"); v) n.uid = v->to_display_string();
            if (auto* v = item.find("Title"); v) n.title = v->to_display_string();
            if (auto* v = item.find("Body"); v) n.body = v->to_display_string();
            if (auto* v = item.find("Modified"); v) n.modified_iso = v->to_display_string();
            out_notes.push_back(std::move(n));
        }
    }
    return IDEVICE_OK;
}

std::string MobileSyncClient::contacts_to_vcard(const std::vector<ContactRecord>& contacts) {
    std::ostringstream os;
    for (const auto& c : contacts) {
        os << "BEGIN:VCARD\r\nVERSION:3.0\r\n"
           << "UID:" << c.uid << "\r\n"
           << "FN:" << c.full_name << "\r\n";
        if (!c.organization.empty()) os << "ORG:" << c.organization << "\r\n";
        if (!c.phone.empty())        os << "TEL;TYPE=CELL:" << c.phone << "\r\n";
        if (!c.email.empty())        os << "EMAIL;TYPE=INTERNET:" << c.email << "\r\n";
        os << "END:VCARD\r\n";
    }
    return os.str();
}

std::string MobileSyncClient::calendars_to_ics(const std::vector<CalendarEventRecord>& events) {
    std::ostringstream os;
    os << "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//CiderBus//MobileSync 1.4//EN\r\n";
    for (const auto& e : events) {
        os << "BEGIN:VEVENT\r\n"
           << "UID:" << e.uid << "\r\n"
           << "SUMMARY:" << e.summary << "\r\n"
           << "DTSTART:" << e.start_iso << "\r\n"
           << "DTEND:" << e.end_iso << "\r\n";
        if (!e.location.empty()) os << "LOCATION:" << e.location << "\r\n";
        os << "END:VEVENT\r\n";
    }
    os << "END:VCALENDAR\r\n";
    return os.str();
}

std::string MobileSyncClient::notes_to_json(const std::vector<NoteRecord>& notes) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < notes.size(); ++i) {
        os << "  {\"uid\":\"" << json_esc_ia(notes[i].uid)
           << "\",\"title\":\"" << json_esc_ia(notes[i].title)
           << "\",\"body\":\"" << json_esc_ia(notes[i].body)
           << "\",\"modified\":\"" << json_esc_ia(notes[i].modified_iso) << "\"}";
        if (i + 1 < notes.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

} // namespace idevice
