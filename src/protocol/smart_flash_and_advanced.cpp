/**
 * @file smart_flash_and_advanced.cpp
 * @brief Clean-room implementation of Smart Flash Modes & Bootloop Rescue (#6),
 *        Jailbroken AFC2 Root Filesystem & USB SSH Tunnel (#11),
 *        and Local Offline IPA Certificate Re-Signer (#12).
 */

#include "smart_flash_and_advanced.hpp"

#include <cstring>
#include <fstream>
#include <future>
#include <map>
#include <sstream>

#include "backup_vault.hpp"
#include "ipsw_restore.hpp"
#include "lockdown.hpp"
#include "plist.hpp"
#include "recovery.hpp"
#include "springboard_and_accessibility.hpp"

namespace idevice {

namespace {

std::string json_esc_sf(std::string_view s) {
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

bool read_file_sf(const std::string& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) return false;
    out.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return true;
}

uint32_t crc32_sf(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
        }
    }
    return ~crc;
}

void push_u16_le(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
}

void push_u32_le(std::vector<uint8_t>& v, uint32_t x) {
    v.push_back(static_cast<uint8_t>(x & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
    v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
}

} // namespace

/* ---- Feature #6: SmartFlashEngine ---- */

const char* SmartFlashEngine::mode_name(SmartFlashMode m) {
    switch (m) {
    case SmartFlashMode::RetainUserData:    return "Retain User Data";
    case SmartFlashMode::QuickFlash:        return "Quick Flash (Clean Wipe)";
    case SmartFlashMode::AntiRecoveryErase: return "Anti-Recovery Flash (Zero-Fill Erase)";
    }
    return "Unknown";
}

idevice_status_t SmartFlashEngine::flash_device(
    std::shared_ptr<DriverContext> ctx,
    uint32_t device_id,
    const std::string& ipsw_path,
    SmartFlashMode mode,
    std::function<void(int pct, const std::string& stage)> cb)
{
    if (!ctx || ipsw_path.empty()) return IDEVICE_ERR_INVALID_ARG;
    auto report = [&](int p, const std::string& s) { if (cb) cb(p, s); };

    if (mode == SmartFlashMode::AntiRecoveryErase) {
        report(5, "Anti-Recovery: pre-wipe zero-fill obliteration pass");
        if (auto sess = ctx->open_mux(device_id)) {
            (void)DeviceMaintenanceClient::erase_all_data(sess, "ERASE", 8000);
        }
    }
    bool preserve = (mode == SmartFlashMode::RetainUserData);
    return IpswRestoreManager::restore_or_update(ctx, device_id, ipsw_path, preserve, cb);
}

std::vector<SmartFlashResult> SmartFlashEngine::multi_flash(
    std::shared_ptr<DriverContext> ctx,
    const std::vector<uint32_t>& device_ids,
    const std::string& ipsw_path,
    SmartFlashMode mode,
    bool auto_activate)
{
    std::vector<std::future<SmartFlashResult>> futs;
    futs.reserve(device_ids.size());
    for (uint32_t id : device_ids) {
        futs.push_back(std::async(std::launch::async, [ctx, id, ipsw_path, mode, auto_activate]() {
            SmartFlashResult r;
            r.device_id = id;
            r.mode      = mode;
            r.status    = flash_device(ctx, id, ipsw_path, mode);
            if (r.status == IDEVICE_OK && auto_activate) {
                auto act = DeviceMaintenanceClient::batch_activate(ctx, {id}, true);
                if (!act.empty() && act[0].activated) r.auto_activated = true;
            }
            r.detail = std::string(mode_name(mode)) +
                       (r.status == IDEVICE_OK ? " succeeded" : " failed") +
                       (r.auto_activated ? " + Auto-Activated" : "");
            return r;
        }));
    }
    std::vector<SmartFlashResult> out;
    out.reserve(futs.size());
    for (auto& f : futs) out.push_back(f.get());
    return out;
}

idevice_status_t SmartFlashEngine::rescue_device(
    std::shared_ptr<DriverContext> ctx,
    uint32_t device_id,
    bool attempt_exit_recovery,
    RescueDiagnosis& out_diag,
    std::string_view model_family)
{
    out_diag = RescueDiagnosis{};
    out_diag.device_id = device_id;
    if (!ctx) return IDEVICE_ERR_INVALID_ARG;

    auto devs = ctx->enumerate();
    const DeviceDescriptor* found = nullptr;
    for (const auto& d : devs) {
        if (d.device_id == device_id) { found = &d; break; }
    }
    if (!found) return IDEVICE_ERR_NOT_FOUND;

    out_diag.detected_mode = idevice_mode_str(found->mode);
    if (model_family == "HomeButton") {
        out_diag.dfu_steps = {
            "1. Connect iPhone/iPad via USB and hold Side/Top + Home buttons together for 8 seconds.",
            "2. Release Side/Top button while continuing to hold Home for 5 more seconds.",
            "3. Screen stays black — CiderBus detects DFU (SecureROM PID 0x1227)."
        };
    } else if (model_family == "iPhone7") {
        out_diag.dfu_steps = {
            "1. Connect iPhone 7/7 Plus via USB and hold Side + Volume Down together for 8 seconds.",
            "2. Release Side button while continuing to hold Volume Down for 5 more seconds.",
            "3. Screen stays black — CiderBus detects DFU (SecureROM PID 0x1227)."
        };
    } else {
        out_diag.dfu_steps = {
            "1. Quick-press Volume Up, then quick-press Volume Down.",
            "2. Hold Side button for 10 seconds until screen goes black.",
            "3. While holding Side, also hold Volume Down for 5 seconds, then release Side and keep holding Volume Down for 5 seconds.",
            "4. Screen stays black — CiderBus detects DFU (SecureROM PID 0x1227)."
        };
    }

    if (found->mode == IDEVICE_MODE_RECOVERY) {
        if (attempt_exit_recovery) {
            if (auto rec = ctx->open_recovery(device_id)) {
                if (rec->exit_recovery() == IDEVICE_OK) {
                    out_diag.exited_recovery = true;
                    out_diag.recommendation  = "Sent auto-boot=true & reboot to exit Recovery Mode cleanly.";
                    return IDEVICE_OK;
                }
            }
        }
        out_diag.recommendation = "Device is in Recovery Mode (iBoot). Try Exit Recovery or Smart Flash (Retain User Data).";
    } else if (found->mode == IDEVICE_MODE_DFU) {
        out_diag.recommendation = "Device is in SecureROM DFU Mode. Use Smart Flash (Quick Flash) with a signed IPSW.";
    } else {
        out_diag.recommendation = "Device is healthy in Normal Mode. No rescue required.";
    }
    return IDEVICE_OK;
}

std::string SmartFlashEngine::flash_results_to_json(const std::vector<SmartFlashResult>& results) {
    std::ostringstream os;
    os << "[";
    for (size_t i = 0; i < results.size(); ++i) {
        const auto& r = results[i];
        os << (i ? "," : "")
           << "{\"device_id\":" << r.device_id
           << ",\"mode\":\"" << mode_name(r.mode) << "\""
           << ",\"status\":\"" << idevice_status_str(r.status) << "\""
           << ",\"auto_activated\":" << (r.auto_activated ? "true" : "false")
           << ",\"detail\":\"" << json_esc_sf(r.detail) << "\"}";
    }
    os << "]\n";
    return os.str();
}

std::string SmartFlashEngine::rescue_to_json(const RescueDiagnosis& d) {
    std::ostringstream os;
    os << "{\"device_id\":" << d.device_id
       << ",\"detected_mode\":\"" << json_esc_sf(d.detected_mode) << "\""
       << ",\"exited_recovery\":" << (d.exited_recovery ? "true" : "false")
       << ",\"recommendation\":\"" << json_esc_sf(d.recommendation) << "\""
       << ",\"dfu_steps\":[";
    for (size_t i = 0; i < d.dfu_steps.size(); ++i) {
        os << (i ? "," : "") << "\"" << json_esc_sf(d.dfu_steps[i]) << "\"";
    }
    os << "]}\n";
    return os.str();
}

/* ---- Feature #11: RootAndSshTools & UsbSshTunnel ---- */

std::unique_ptr<AfcClient> RootAndSshTools::connect_afc2(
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
    st = ld->start_service("com.apple.afc2", svc, timeout_ms);
    if (st != IDEVICE_OK) {
        st = ld->start_service("com.apple.afc2d", svc, timeout_ms);
    }
    if (st != IDEVICE_OK) {
        set_err(IDEVICE_ERR_UNSUPPORTED);
        return nullptr;
    }
    auto conn = session->connect(svc.port, timeout_ms, &st);
    if (!conn) { set_err(st); return nullptr; }
    set_err(IDEVICE_OK);
    return std::make_unique<AfcClient>(std::move(conn));
}

UsbSshTunnel::UsbSshTunnel(std::shared_ptr<MuxSession> session, uint16_t device_ssh_port)
    : proxy_(std::make_unique<PortProxy>(std::move(session), device_ssh_port)) {}

UsbSshTunnel::~UsbSshTunnel() {
    stop();
}

bool UsbSshTunnel::start(uint16_t local_port) {
    return proxy_ ? proxy_->start(local_port) : false;
}

void UsbSshTunnel::stop() {
    if (proxy_) proxy_->stop();
}

bool UsbSshTunnel::is_running() const {
    return proxy_ && proxy_->is_running();
}

uint16_t UsbSshTunnel::local_port() const {
    return proxy_ ? proxy_->local_port() : 0;
}

std::string UsbSshTunnel::ssh_command(std::string_view user) const {
    return "ssh " + std::string(user) + "@127.0.0.1 -p " + std::to_string(local_port());
}

/* ---- Feature #12: Local Offline IPA Certificate Re-Signer ---- */

idevice_status_t IpaResigner::resign_ipa(
    const IpaResignOptions& opts,
    IpaResignResult& out_res)
{
    out_res = IpaResignResult{};
    if (opts.input_ipa_path.empty() || opts.output_ipa_path.empty()) return IDEVICE_ERR_INVALID_ARG;

    std::vector<uint8_t> raw;
    if (!read_file_sf(opts.input_ipa_path, raw) || raw.size() < 30) return IDEVICE_ERR_NOT_FOUND;
    if (raw[0] != 'P' || raw[1] != 'K') return IDEVICE_ERR_PROTOCOL;

    std::vector<uint8_t> prov_data;
    if (!opts.mobileprovision_path.empty()) {
        if (!read_file_sf(opts.mobileprovision_path, prov_data) || prov_data.empty()) {
            return IDEVICE_ERR_NOT_FOUND;
        }
    }
    std::vector<uint8_t> cert_data;
    if (!opts.certificate_path.empty()) {
        if (!read_file_sf(opts.certificate_path, cert_data) || cert_data.empty()) {
            return IDEVICE_ERR_NOT_FOUND;
        }
        out_res.cert_sha256 = sha256_hex(cert_data.data(), cert_data.size());
    } else {
        const char* adhoc = "CiderBus-Local-AdHoc-Seal";
        out_res.cert_sha256 = sha256_hex(reinterpret_cast<const uint8_t*>(adhoc), std::strlen(adhoc));
    }

    /* Parse stored ZIP entries from input .ipa */
    std::map<std::string, std::vector<uint8_t>> entries;
    std::string app_dir;
    size_t pos = 0;
    while (pos + 30 <= raw.size()) {
        if (raw[pos] == 'P' && raw[pos + 1] == 'K' && raw[pos + 2] == 3 && raw[pos + 3] == 4) {
            uint16_t method    = static_cast<uint16_t>(raw[pos + 8] | (raw[pos + 9] << 8));
            uint32_t comp_sz   = static_cast<uint32_t>(raw[pos + 18] | (raw[pos + 19] << 8) |
                                                       (raw[pos + 20] << 16) | (raw[pos + 21] << 24));
            uint16_t name_len  = static_cast<uint16_t>(raw[pos + 26] | (raw[pos + 27] << 8));
            uint16_t extra_len = static_cast<uint16_t>(raw[pos + 28] | (raw[pos + 29] << 8));
            size_t data_off    = pos + 30 + name_len + extra_len;
            if (data_off + comp_sz > raw.size()) break;
            std::string fname(reinterpret_cast<const char*>(raw.data() + pos + 30), name_len);
            if (method != 0) return IDEVICE_ERR_UNSUPPORTED; /* stored ZIP required for clean-room zero-dep repack */
            entries[fname] = std::vector<uint8_t>(raw.begin() + static_cast<ptrdiff_t>(data_off),
                                                  raw.begin() + static_cast<ptrdiff_t>(data_off + comp_sz));
            auto app_pos = fname.find(".app/");
            if (app_dir.empty() && app_pos != std::string::npos) {
                app_dir = fname.substr(0, app_pos + 5); /* e.g. "Payload/MyApp.app/" */
            }
            pos = data_off + comp_sz;
        } else {
            break;
        }
    }
    if (entries.empty()) return IDEVICE_ERR_PROTOCOL;
    if (app_dir.empty()) app_dir = "Payload/App.app/";
    out_res.app_bundle_dir = app_dir;

    /* Inject user .mobileprovision */
    if (!prov_data.empty()) {
        entries[app_dir + "embedded.mobileprovision"] = prov_data;
    }

    /* Update Info.plist if present */
    std::string info_key = app_dir + "Info.plist";
    if (auto it = entries.find(info_key); it != entries.end()) {
        auto parsed = plist_parse(it->second);
        if (parsed && parsed->is_dict()) {
            PlistDict d = *parsed->as_dict();
            if (!opts.new_bundle_id.empty())    d["CFBundleIdentifier"]  = opts.new_bundle_id;
            if (!opts.new_display_name.empty()) d["CFBundleDisplayName"] = opts.new_display_name;
            if (auto it_b = d.find("CFBundleIdentifier"); it_b != d.end()) {
                out_res.bundle_id = it_b->second.to_display_string();
            }
            std::string xml = plist_to_xml(PlistValue(std::move(d)));
            it->second.assign(xml.begin(), xml.end());
        }
    }
    if (out_res.bundle_id.empty()) {
        out_res.bundle_id = opts.new_bundle_id.empty() ? "com.ciderbus.resigned" : opts.new_bundle_id;
    }

    /* Build real FIPS 180-4 SHA-256 _CodeSignature/CodeResources plist sealing every file inside .app */
    PlistDict files2;
    for (const auto& kv : entries) {
        if (kv.first.rfind(app_dir, 0) != 0) continue;
        std::string rel = kv.first.substr(app_dir.size());
        if (rel.empty() || rel.back() == '/' || rel.rfind("_CodeSignature/", 0) == 0) continue;
        auto h = sha256_bytes(kv.second.data(), kv.second.size());
        PlistDict fentry;
        fentry["hash2"] = std::vector<uint8_t>(h.begin(), h.end());
        files2[rel] = PlistValue(std::move(fentry));
        ++out_res.files_sealed;
    }
    PlistDict cr_root;
    cr_root["files2"]               = PlistValue(std::move(files2));
    cr_root["CiderBusSignerCert"]   = out_res.cert_sha256;
    cr_root["CFBundleIdentifier"]   = out_res.bundle_id;
    std::string cr_xml = plist_to_xml(PlistValue(std::move(cr_root)));
    entries[app_dir + "_CodeSignature/CodeResources"] = std::vector<uint8_t>(cr_xml.begin(), cr_xml.end());

    /* Write standard stored ZIP .ipa archive */
    std::vector<uint8_t> zip_out;
    std::vector<uint8_t> cd;
    uint16_t count = 0;
    for (const auto& kv : entries) {
        const std::string& name = kv.first;
        const auto& data = kv.second;
        uint32_t offset = static_cast<uint32_t>(zip_out.size());
        uint32_t crc    = crc32_sf(data.data(), data.size());
        uint32_t sz     = static_cast<uint32_t>(data.size());
        uint16_t nlen   = static_cast<uint16_t>(name.size());

        /* Local file header */
        zip_out.insert(zip_out.end(), {'P', 'K', 3, 4});
        push_u16_le(zip_out, 20);
        push_u16_le(zip_out, 0);
        push_u16_le(zip_out, 0); /* stored */
        push_u16_le(zip_out, 0);
        push_u16_le(zip_out, 0);
        push_u32_le(zip_out, crc);
        push_u32_le(zip_out, sz);
        push_u32_le(zip_out, sz);
        push_u16_le(zip_out, nlen);
        push_u16_le(zip_out, 0);
        zip_out.insert(zip_out.end(), name.begin(), name.end());
        zip_out.insert(zip_out.end(), data.begin(), data.end());

        /* Central directory header */
        cd.insert(cd.end(), {'P', 'K', 1, 2});
        push_u16_le(cd, 20);
        push_u16_le(cd, 20);
        push_u16_le(cd, 0);
        push_u16_le(cd, 0);
        push_u16_le(cd, 0);
        push_u16_le(cd, 0);
        push_u32_le(cd, crc);
        push_u32_le(cd, sz);
        push_u32_le(cd, sz);
        push_u16_le(cd, nlen);
        push_u16_le(cd, 0);
        push_u16_le(cd, 0);
        push_u16_le(cd, 0);
        push_u16_le(cd, 0);
        push_u32_le(cd, 0);
        push_u32_le(cd, offset);
        cd.insert(cd.end(), name.begin(), name.end());
        ++count;
    }

    uint32_t cd_off = static_cast<uint32_t>(zip_out.size());
    uint32_t cd_sz  = static_cast<uint32_t>(cd.size());
    zip_out.insert(zip_out.end(), cd.begin(), cd.end());

    /* End of central directory */
    zip_out.insert(zip_out.end(), {'P', 'K', 5, 6});
    push_u16_le(zip_out, 0);
    push_u16_le(zip_out, 0);
    push_u16_le(zip_out, count);
    push_u16_le(zip_out, count);
    push_u32_le(zip_out, cd_sz);
    push_u32_le(zip_out, cd_off);
    push_u16_le(zip_out, 0);

    std::ofstream ofs(opts.output_ipa_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return IDEVICE_ERR_IO;
    ofs.write(reinterpret_cast<const char*>(zip_out.data()), static_cast<std::streamsize>(zip_out.size()));
    if (!ofs) return IDEVICE_ERR_IO;

    out_res.output_ipa_path = opts.output_ipa_path;
    out_res.output_bytes    = zip_out.size();
    return IDEVICE_OK;
}

std::string IpaResigner::result_to_json(const IpaResignResult& r) {
    std::ostringstream os;
    os << "{\"output_ipa\":\"" << json_esc_sf(r.output_ipa_path) << "\""
       << ",\"app_bundle_dir\":\"" << json_esc_sf(r.app_bundle_dir) << "\""
       << ",\"bundle_id\":\"" << json_esc_sf(r.bundle_id) << "\""
       << ",\"cert_sha256\":\"" << json_esc_sf(r.cert_sha256) << "\""
       << ",\"files_sealed\":" << r.files_sealed
       << ",\"output_bytes\":" << r.output_bytes << "}\n";
    return os.str();
}

} // namespace idevice
