/**
 * @file springboard_and_accessibility.cpp
 * @brief Implementation of SpringBoard Icon Layout Manager (#2),
 *        Accessibility Remote Controller (#3), and Power/Erase/Batch-Activate (#4).
 */

#include "springboard_and_accessibility.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <future>
#include <sstream>

#include "diagnostics.hpp"
#include "itunes_admin.hpp"
#include "lockdown.hpp"

namespace idevice {

namespace {

std::string json_esc_sb(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 4);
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

idevice_status_t send_recv_plist_conn(
    std::shared_ptr<MuxConnection>& conn,
    const PlistDict& req,
    PlistValue& out_resp,
    uint32_t timeout_ms)
{
    std::string xml = plist_to_xml(PlistValue(req));
    std::vector<uint8_t> pkt(4 + xml.size());
    uint32_t n = static_cast<uint32_t>(xml.size());
    pkt[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
    pkt[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
    pkt[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
    pkt[3] = static_cast<uint8_t>(n & 0xFFu);
    std::memcpy(pkt.data() + 4, xml.data(), xml.size());

    size_t sent = 0;
    idevice_status_t st = conn->send(pkt, sent, timeout_ms);
    if (st != IDEVICE_OK) return st;

    std::vector<uint8_t> buf;
    uint8_t tmp[4096];
    uint32_t expected_len = 0;
    while (true) {
        size_t got = 0;
        st = conn->recv(tmp, got, timeout_ms);
        if (st != IDEVICE_OK) return st;
        if (got == 0) break;
        buf.insert(buf.end(), tmp, tmp + got);
        if (expected_len == 0 && buf.size() >= 4) {
            expected_len = (static_cast<uint32_t>(buf[0]) << 24) |
                           (static_cast<uint32_t>(buf[1]) << 16) |
                           (static_cast<uint32_t>(buf[2]) << 8)  |
                           static_cast<uint32_t>(buf[3]);
        }
        if (expected_len > 0 && buf.size() >= 4 + expected_len) break;
    }
    if (buf.size() < 4 || expected_len == 0 || buf.size() < 4 + expected_len) {
        return IDEVICE_ERR_PROTOCOL;
    }
    auto parsed = plist_parse(std::span<const uint8_t>(buf.data() + 4, expected_len));
    if (!parsed) return IDEVICE_ERR_PROTOCOL;
    out_resp = std::move(*parsed);
    return IDEVICE_OK;
}

SpringBoardIcon parse_icon_entry(const PlistValue& item) {
    SpringBoardIcon ic;
    if (!item.is_dict()) return ic;
    if (const auto* bid = item.find("bundleIdentifier")) ic.bundle_id    = bid->to_display_string();
    if (const auto* dn  = item.find("displayName"))      ic.display_name = dn->to_display_string();
    if (const auto* il  = item.find("iconLists"); il && il->as_array()) {
        ic.is_folder = true;
        for (const auto& sub_page : *il->as_array()) {
            if (!sub_page.as_array()) continue;
            for (const auto& child : *sub_page.as_array()) {
                ic.folder_items.push_back(parse_icon_entry(child));
            }
        }
    }
    return ic;
}

PlistValue icon_to_plist(const SpringBoardIcon& ic) {
    PlistDict d;
    if (ic.is_folder) {
        d["displayName"] = ic.display_name;
        d["listType"]    = "folder";
        PlistArray inner_page;
        for (const auto& c : ic.folder_items) inner_page.push_back(icon_to_plist(c));
        PlistArray lists;
        lists.emplace_back(std::move(inner_page));
        d["iconLists"] = PlistValue(std::move(lists));
    } else {
        d["bundleIdentifier"] = ic.bundle_id;
        d["displayName"]      = ic.display_name;
    }
    return PlistValue(std::move(d));
}

std::string classify_app_category(const SpringBoardIcon& ic) {
    std::string b = ic.bundle_id + " " + ic.display_name;
    std::transform(b.begin(), b.end(), b.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (b.find("camera") != std::string::npos || b.find("photo") != std::string::npos ||
        b.find("music") != std::string::npos || b.find("slideshow") != std::string::npos) {
        return "Media";
    }
    if (b.find("note") != std::string::npos || b.find("mail") != std::string::npos ||
        b.find("calendar") != std::string::npos || b.find("safari") != std::string::npos) {
        return "Productivity";
    }
    if (b.find("pref") != std::string::npos || b.find("setting") != std::string::npos ||
        b.find("ciderbus") != std::string::npos || b.find("calc") != std::string::npos) {
        return "Utilities";
    }
    return "Apps";
}

} // namespace

/* ---- Feature #2: SpringBoardClient ---- */

std::unique_ptr<SpringBoardClient> SpringBoardClient::connect(
    std::shared_ptr<MuxSession> session,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    auto set_err = [&](idevice_status_t e) { if (out_err) *out_err = e; };
    if (!session) { set_err(IDEVICE_ERR_INVALID_ARG); return nullptr; }
    idevice_status_t st = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &st);
    if (!ld) { set_err(st); return nullptr; }
    LockdownService svc{};
    st = ld->start_service("com.apple.springboardservices", svc, timeout_ms);
    if (st != IDEVICE_OK) { set_err(st); return nullptr; }
    auto conn = session->connect(svc.port, timeout_ms, &st);
    if (!conn) { set_err(st); return nullptr; }
    set_err(IDEVICE_OK);
    return std::make_unique<SpringBoardClient>(std::move(conn));
}

SpringBoardClient::SpringBoardClient(std::shared_ptr<MuxConnection> conn)
    : conn_(std::move(conn)) {}

SpringBoardClient::~SpringBoardClient() {
    if (conn_) conn_->close();
}

idevice_status_t SpringBoardClient::rpc_plist(const PlistDict& req, PlistValue& out_resp, uint32_t timeout_ms) {
    if (!conn_) return IDEVICE_ERR_CLOSED;
    return send_recv_plist_conn(conn_, req, out_resp, timeout_ms);
}

SpringBoardLayout SpringBoardClient::layout_from_plist(const PlistValue& v) {
    SpringBoardLayout out;
    const auto* pages = v.as_array();
    if (!pages) return out;
    for (size_t i = 0; i < pages->size(); ++i) {
        const auto* arr = (*pages)[i].as_array();
        if (!arr) continue;
        std::vector<SpringBoardIcon> row;
        for (const auto& item : *arr) row.push_back(parse_icon_entry(item));
        if (i == 0) out.dock = std::move(row);
        else out.pages.push_back(std::move(row));
    }
    return out;
}

PlistValue SpringBoardClient::layout_to_plist(const SpringBoardLayout& layout) {
    PlistArray pages;
    {
        PlistArray dock;
        for (const auto& ic : layout.dock) dock.push_back(icon_to_plist(ic));
        pages.emplace_back(std::move(dock));
    }
    for (const auto& p : layout.pages) {
        PlistArray page;
        for (const auto& ic : p) page.push_back(icon_to_plist(ic));
        pages.emplace_back(std::move(page));
    }
    return PlistValue(std::move(pages));
}

idevice_status_t SpringBoardClient::get_icon_state(SpringBoardLayout& out_layout, uint32_t timeout_ms) {
    PlistDict req;
    req["command"]       = "getIconState";
    req["formatVersion"] = "2";
    PlistValue resp;
    idevice_status_t st = rpc_plist(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    out_layout = layout_from_plist(resp);
    return IDEVICE_OK;
}

idevice_status_t SpringBoardClient::set_icon_state(const SpringBoardLayout& layout, uint32_t timeout_ms) {
    PlistDict req;
    req["command"]   = "setIconState";
    req["iconState"] = layout_to_plist(layout);
    PlistValue resp;
    return rpc_plist(req, resp, timeout_ms);
}

idevice_status_t SpringBoardClient::get_icon_png(
    std::string_view bundle_id,
    std::vector<uint8_t>& out_png,
    uint32_t timeout_ms)
{
    PlistDict req;
    req["command"]  = "getIconPNGData";
    req["bundleId"] = std::string(bundle_id);
    PlistValue resp;
    idevice_status_t st = rpc_plist(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (const auto* d = resp.find("pngData"); d && d->as_data()) {
        out_png = *d->as_data();
        return IDEVICE_OK;
    }
    return IDEVICE_ERR_PROTOCOL;
}

idevice_status_t SpringBoardClient::get_wallpaper_png(
    std::vector<uint8_t>& out_png,
    uint32_t timeout_ms)
{
    PlistDict req;
    req["command"] = "getHomeScreenWallpaperPNGData";
    PlistValue resp;
    idevice_status_t st = rpc_plist(req, resp, timeout_ms);
    if (st != IDEVICE_OK) return st;
    if (const auto* d = resp.find("pngData"); d && d->as_data()) {
        out_png = *d->as_data();
        return IDEVICE_OK;
    }
    return IDEVICE_ERR_PROTOCOL;
}

void SpringBoardClient::auto_group_into_folders(SpringBoardLayout& layout) {
    std::map<std::string, std::vector<SpringBoardIcon>> groups;
    for (const auto& page : layout.pages) {
        for (const auto& ic : page) {
            if (ic.is_folder) {
                for (const auto& sub : ic.folder_items) {
                    groups[classify_app_category(sub)].push_back(sub);
                }
            } else {
                groups[classify_app_category(ic)].push_back(ic);
            }
        }
    }
    std::vector<SpringBoardIcon> organized_page;
    for (auto& kv : groups) {
        if (kv.second.size() == 1) {
            organized_page.push_back(kv.second[0]);
        } else if (!kv.second.empty()) {
            SpringBoardIcon folder;
            folder.is_folder    = true;
            folder.display_name = kv.first;
            folder.folder_items = std::move(kv.second);
            organized_page.push_back(std::move(folder));
        }
    }
    layout.pages.clear();
    if (!organized_page.empty()) layout.pages.push_back(std::move(organized_page));
}

std::string SpringBoardClient::layout_to_json(const SpringBoardLayout& layout) {
    std::ostringstream os;
    auto emit_icon = [&](const SpringBoardIcon& ic) {
        if (ic.is_folder) {
            os << "{\"folder\":\"" << json_esc_sb(ic.display_name) << "\",\"items\":[";
            for (size_t i = 0; i < ic.folder_items.size(); ++i) {
                os << (i ? "," : "") << "{\"bundle_id\":\"" << json_esc_sb(ic.folder_items[i].bundle_id)
                   << "\",\"name\":\"" << json_esc_sb(ic.folder_items[i].display_name) << "\"}";
            }
            os << "]}";
        } else {
            os << "{\"bundle_id\":\"" << json_esc_sb(ic.bundle_id)
               << "\",\"name\":\"" << json_esc_sb(ic.display_name) << "\"}";
        }
    };
    os << "{\"dock\":[";
    for (size_t i = 0; i < layout.dock.size(); ++i) {
        if (i) os << ",";
        emit_icon(layout.dock[i]);
    }
    os << "],\"pages\":[";
    for (size_t p = 0; p < layout.pages.size(); ++p) {
        if (p) os << ",";
        os << "[";
        for (size_t i = 0; i < layout.pages[p].size(); ++i) {
            if (i) os << ",";
            emit_icon(layout.pages[p][i]);
        }
        os << "]";
    }
    os << "]}\n";
    return os.str();
}

idevice_status_t SpringBoardClient::save_layout_plist(const std::string& path, const SpringBoardLayout& layout) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return IDEVICE_ERR_IO;
    ofs << plist_to_xml(layout_to_plist(layout));
    return ofs ? IDEVICE_OK : IDEVICE_ERR_IO;
}

idevice_status_t SpringBoardClient::load_layout_plist(const std::string& path, SpringBoardLayout& out_layout) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return IDEVICE_ERR_NOT_FOUND;
    std::vector<uint8_t> raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    auto parsed = plist_parse(raw);
    if (!parsed) return IDEVICE_ERR_PROTOCOL;
    out_layout = layout_from_plist(*parsed);
    return IDEVICE_OK;
}

/* ---- Feature #3: AccessibilityClient ---- */

idevice_status_t AccessibilityClient::get_state(
    std::shared_ptr<MuxSession> session,
    AccessibilityState& out_state,
    uint32_t timeout_ms)
{
    out_state = AccessibilityState{};
    if (!session) return IDEVICE_ERR_INVALID_ARG;
    idevice_status_t st = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &st);
    if (!ld) return st;

    PlistValue val;
    st = ld->get_value_plist("com.apple.Accessibility", "", val, timeout_ms);
    if (st != IDEVICE_OK) return st;

    auto rd = [&](const char* k) -> bool {
        if (const auto* f = val.find(k); f && f->as_bool()) return *f->as_bool();
        return false;
    };
    out_state.assistive_touch     = rd("AssistiveTouch");
    out_state.voice_over          = rd("VoiceOver");
    out_state.zoom                = rd("Zoom");
    out_state.smart_invert        = rd("SmartInvert");
    out_state.classic_invert      = rd("ClassicInvert");
    out_state.bold_text           = rd("BoldText");
    out_state.grayscale           = rd("Grayscale");
    out_state.reduce_transparency = rd("ReduceTransparency");
    return IDEVICE_OK;
}

idevice_status_t AccessibilityClient::set_feature(
    std::shared_ptr<MuxSession> session,
    std::string_view feature_name,
    bool enabled,
    uint32_t timeout_ms)
{
    if (!session || feature_name.empty()) return IDEVICE_ERR_INVALID_ARG;
    idevice_status_t st = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &st);
    if (!ld) return st;
    return ld->set_value("com.apple.Accessibility", feature_name, PlistValue(enabled), timeout_ms);
}

std::string AccessibilityClient::state_to_json(const AccessibilityState& s) {
    std::ostringstream os;
    os << "{\"AssistiveTouch\":" << (s.assistive_touch ? "true" : "false")
       << ",\"VoiceOver\":" << (s.voice_over ? "true" : "false")
       << ",\"Zoom\":" << (s.zoom ? "true" : "false")
       << ",\"SmartInvert\":" << (s.smart_invert ? "true" : "false")
       << ",\"ClassicInvert\":" << (s.classic_invert ? "true" : "false")
       << ",\"BoldText\":" << (s.bold_text ? "true" : "false")
       << ",\"Grayscale\":" << (s.grayscale ? "true" : "false")
       << ",\"ReduceTransparency\":" << (s.reduce_transparency ? "true" : "false")
       << "}\n";
    return os.str();
}

/* ---- Feature #4: DeviceMaintenanceClient ---- */

idevice_status_t DeviceMaintenanceClient::reboot(std::shared_ptr<MuxSession> session, uint32_t timeout_ms) {
    idevice_status_t st = IDEVICE_OK;
    auto diag = DiagnosticsClient::connect(std::move(session), timeout_ms, &st);
    return diag ? diag->restart(timeout_ms) : st;
}

idevice_status_t DeviceMaintenanceClient::shutdown(std::shared_ptr<MuxSession> session, uint32_t timeout_ms) {
    idevice_status_t st = IDEVICE_OK;
    auto diag = DiagnosticsClient::connect(std::move(session), timeout_ms, &st);
    return diag ? diag->shutdown(timeout_ms) : st;
}

idevice_status_t DeviceMaintenanceClient::sleep_device(std::shared_ptr<MuxSession> session, uint32_t timeout_ms) {
    idevice_status_t st = IDEVICE_OK;
    auto diag = DiagnosticsClient::connect(std::move(session), timeout_ms, &st);
    return diag ? diag->sleep(timeout_ms) : st;
}

idevice_status_t DeviceMaintenanceClient::erase_all_data(
    std::shared_ptr<MuxSession> session,
    std::string_view confirm_phrase,
    uint32_t timeout_ms)
{
    if (!session || confirm_phrase != "ERASE") return IDEVICE_ERR_INVALID_ARG;
    idevice_status_t st = IDEVICE_OK;
    auto ld = LockdownClient::connect(session, timeout_ms, &st);
    if (!ld) return st;
    LockdownService svc{};
    st = ld->start_service("com.apple.mobile.mobile_obliteration", svc, timeout_ms);
    if (st != IDEVICE_OK) return st;
    auto conn = session->connect(svc.port, timeout_ms, &st);
    if (!conn) return st;

    PlistDict req;
    req["Request"] = "ObliterateDataPartition";
    req["PreserveIOSVersion"] = true;
    PlistValue resp;
    st = send_recv_plist_conn(conn, req, resp, timeout_ms);
    conn->close();
    if (st != IDEVICE_OK) return st;
    if (const auto* sv = resp.find("Status"); sv && sv->as_string() && *sv->as_string() == "Success") {
        return IDEVICE_OK;
    }
    return IDEVICE_ERR_PROTOCOL;
}

std::vector<BatchActivateResult> DeviceMaintenanceClient::batch_activate(
    std::shared_ptr<DriverContext> ctx,
    const std::vector<uint32_t>& device_ids,
    bool skip_setup_assistant)
{
    std::vector<std::future<BatchActivateResult>> futs;
    futs.reserve(device_ids.size());
    for (uint32_t id : device_ids) {
        futs.push_back(std::async(std::launch::async, [ctx, id, skip_setup_assistant]() {
            BatchActivateResult r;
            r.device_id = id;
            idevice_status_t st = IDEVICE_OK;
            auto sess = ctx->open_mux(id, &st);
            if (!sess) {
                r.status = st;
                r.detail = "open_mux failed";
                return r;
            }
            st = ItunesAdminClient::activate_device(sess, true, 5000);
            if (st != IDEVICE_OK) {
                r.status = st;
                r.detail = "activate failed";
                return r;
            }
            r.activated = true;
            if (skip_setup_assistant) {
                if (auto ld = LockdownClient::connect(sess, 5000)) {
                    if (ld->set_value("com.apple.purplebuddy", "SetupDone", PlistValue(true), 5000) == IDEVICE_OK) {
                        r.setup_skipped = true;
                    }
                }
            }
            r.status = IDEVICE_OK;
            r.detail = r.setup_skipped ? "Activated + Setup Assistant Skipped" : "Activated";
            return r;
        }));
    }
    std::vector<BatchActivateResult> out;
    out.reserve(futs.size());
    for (auto& f : futs) out.push_back(f.get());
    return out;
}

std::string DeviceMaintenanceClient::batch_results_to_json(const std::vector<BatchActivateResult>& res) {
    std::ostringstream os;
    os << "[";
    for (size_t i = 0; i < res.size(); ++i) {
        os << (i ? "," : "")
           << "{\"device_id\":" << res[i].device_id
           << ",\"status\":\"" << idevice_status_str(res[i].status) << "\""
           << ",\"activated\":" << (res[i].activated ? "true" : "false")
           << ",\"setup_skipped\":" << (res[i].setup_skipped ? "true" : "false")
           << ",\"detail\":\"" << json_esc_sb(res[i].detail) << "\"}";
    }
    os << "]\n";
    return os.str();
}

} // namespace idevice
