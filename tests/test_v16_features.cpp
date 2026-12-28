/**
 * @file test_v16_features.cpp
 * @brief End-to-end automated tests for all 13 CiderBus v1.6.0 (3u Toolbox) features.
 */

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "idevice/idevice_driver.hpp"
#include "protocol/plist.hpp"
#include "protocol/smart_flash_and_advanced.hpp"
#include "protocol/springboard_and_accessibility.hpp"
#include "protocol/toolbox_utilities.hpp"
#include "protocol/verification_report.hpp"
#include "transport/mock_transport.hpp"

namespace {

void mk_dir_v16(const std::string& p) {
#ifdef _WIN32
    _mkdir(p.c_str());
#else
    mkdir(p.c_str(), 0755);
#endif
}

void rm_dir_v16(const std::string& p) {
#ifdef _WIN32
    _rmdir(p.c_str());
#else
    rmdir(p.c_str());
#endif
}

uint32_t crc32_v16(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
    return ~crc;
}

void write_stored_zip(const std::string& path, const std::vector<std::pair<std::string, std::string>>& files) {
    std::vector<uint8_t> out, cd;
    auto u16 = [](std::vector<uint8_t>& v, uint16_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
    };
    auto u32 = [](std::vector<uint8_t>& v, uint32_t x) {
        v.push_back(static_cast<uint8_t>(x & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 8) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 16) & 0xFFu));
        v.push_back(static_cast<uint8_t>((x >> 24) & 0xFFu));
    };
    for (const auto& kv : files) {
        uint32_t off = static_cast<uint32_t>(out.size());
        uint32_t crc = crc32_v16(reinterpret_cast<const uint8_t*>(kv.second.data()), kv.second.size());
        uint32_t sz  = static_cast<uint32_t>(kv.second.size());
        uint16_t nl  = static_cast<uint16_t>(kv.first.size());
        out.insert(out.end(), {'P','K',3,4});
        u16(out, 20); u16(out, 0); u16(out, 0); u16(out, 0); u16(out, 0);
        u32(out, crc); u32(out, sz); u32(out, sz); u16(out, nl); u16(out, 0);
        out.insert(out.end(), kv.first.begin(), kv.first.end());
        out.insert(out.end(), kv.second.begin(), kv.second.end());

        cd.insert(cd.end(), {'P','K',1,2});
        u16(cd, 20); u16(cd, 20); u16(cd, 0); u16(cd, 0); u16(cd, 0); u16(cd, 0);
        u32(cd, crc); u32(cd, sz); u32(cd, sz); u16(cd, nl); u16(cd, 0); u16(cd, 0);
        u16(cd, 0); u16(cd, 0); u32(cd, 0); u32(cd, off);
        cd.insert(cd.end(), kv.first.begin(), kv.first.end());
    }
    uint32_t cd_off = static_cast<uint32_t>(out.size());
    uint32_t cd_sz  = static_cast<uint32_t>(cd.size());
    out.insert(out.end(), cd.begin(), cd.end());
    out.insert(out.end(), {'P','K',5,6});
    u16(out, 0); u16(out, 0);
    u16(out, static_cast<uint16_t>(files.size()));
    u16(out, static_cast<uint16_t>(files.size()));
    u32(out, cd_sz); u32(out, cd_off); u16(out, 0);
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    assert(f.is_open());
    f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
}

} // namespace

int main() {
    using namespace idevice;

    auto ctx  = std::make_shared<DriverContext>(MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);
    assert(sess != nullptr);

    /* ---- Feature #1: 3uTools-Style iDevice Verification Report & 0-100 Authenticity Score ---- */
    {
        assert(VerificationEngine::decode_sales_channel("MQ9T3") == "Retail (Brand New)");
        assert(VerificationEngine::decode_sales_channel("FQ9T3") == "Apple Certified Refurbished");
        assert(VerificationEngine::decode_sales_channel("NQ9T3") == "Apple Service Replacement");
        assert(VerificationEngine::decode_sales_channel("3Q9T3") == "Retail Demo Unit");
        assert(VerificationEngine::decode_sales_region("LL/A") == "United States");
        assert(VerificationEngine::decode_sales_region("C/A")  == "Canada");

        DeviceVerificationReport rep{};
        assert(VerificationEngine::run_verification(sess, rep) == IDEVICE_OK);
        assert(rep.score == 100);
        assert(rep.items.size() >= 8);
        assert(VerificationEngine::verification_to_html(rep).find("100 / 100") != std::string::npos);
        assert(VerificationEngine::verification_to_json(rep).find("\"score\":100") != std::string::npos);

        /* Verify mismatch deduction */
        rep.items[2].live_value = "REPLACED_PART_999";
        rep.items[2].deduction  = 25;
        VerificationEngine::evaluate_score(rep);
        assert(rep.score == 75);
        assert(rep.items[2].status == "May Be Changed");
    }

    /* ---- Feature #13: Hardware QC Diagnostic Checklist ---- */
    {
        HardwareQcReport qc{};
        assert(VerificationEngine::run_hardware_qc(sess, qc) == IDEVICE_OK);
        assert(qc.overall_pass);
        assert(qc.passed_count >= 9);
        assert(VerificationEngine::qc_to_json(qc).find("\"overall_pass\":true") != std::string::npos);
        assert(VerificationEngine::qc_to_html(qc).find("Hardware QC Checklist") != std::string::npos);
    }

    /* ---- Feature #2: SpringBoard Home Screen Icon Layout Manager ---- */
    {
        auto sb = SpringBoardClient::connect(sess);
        assert(sb != nullptr);
        SpringBoardLayout lay{};
        assert(sb->get_icon_state(lay) == IDEVICE_OK);
        assert(lay.dock.size() == 4);
        assert(!lay.pages.empty());

        const std::string lpath = "test_v16_layout.plist";
        assert(SpringBoardClient::save_layout_plist(lpath, lay) == IDEVICE_OK);
        SpringBoardLayout loaded{};
        assert(SpringBoardClient::load_layout_plist(lpath, loaded) == IDEVICE_OK);
        assert(loaded.dock.size() == 4);
        std::remove(lpath.c_str());

        SpringBoardClient::auto_group_into_folders(lay);
        assert(sb->set_icon_state(lay) == IDEVICE_OK);
        assert(SpringBoardClient::layout_to_json(lay).find("\"folder\"") != std::string::npos);

        std::vector<uint8_t> icon_png, wall_png;
        assert(sb->get_icon_png("com.apple.mobilesafari", icon_png) == IDEVICE_OK && icon_png.size() > 8);
        assert(sb->get_wallpaper_png(wall_png) == IDEVICE_OK && wall_png.size() > 8);
    }

    /* ---- Feature #3: One-Click Accessibility Remote Controller ---- */
    {
        AccessibilityState ax{};
        assert(AccessibilityClient::get_state(sess, ax) == IDEVICE_OK);
        assert(!ax.assistive_touch);
        assert(AccessibilityClient::set_feature(sess, "AssistiveTouch", true) == IDEVICE_OK);
        assert(AccessibilityClient::set_feature(sess, "SmartInvert", true) == IDEVICE_OK);
        assert(AccessibilityClient::get_state(sess, ax) == IDEVICE_OK);
        assert(ax.assistive_touch && ax.smart_invert);
        assert(AccessibilityClient::state_to_json(ax).find("\"AssistiveTouch\":true") != std::string::npos);
    }

    /* ---- Feature #4: Power Controls, Erase All Data (No Upgrade) & Batch Activate ---- */
    {
        assert(DeviceMaintenanceClient::reboot(sess) == IDEVICE_OK);
        assert(DeviceMaintenanceClient::shutdown(sess) == IDEVICE_OK);
        assert(DeviceMaintenanceClient::sleep_device(sess) == IDEVICE_OK);
        assert(DeviceMaintenanceClient::erase_all_data(sess, "WRONG") == IDEVICE_ERR_INVALID_ARG);
        assert(DeviceMaintenanceClient::erase_all_data(sess, "ERASE") == IDEVICE_OK);

        auto act = DeviceMaintenanceClient::batch_activate(ctx, {1}, true);
        assert(act.size() == 1 && act[0].activated && act[0].setup_skipped);
        assert(DeviceMaintenanceClient::batch_results_to_json(act).find("\"setup_skipped\":true") != std::string::npos);
    }

    /* ---- Feature #5: Junk & Cache Cleaner ---- */
    {
        JunkCleanReport scan{};
        assert(JunkCleaner::scan_or_clean(sess, false, scan) == IDEVICE_OK);
        assert(scan.files_found >= 2);
        assert(scan.bytes_reclaimable >= 12288);
        assert(scan.files_removed == 0);

        JunkCleanReport cleaned{};
        assert(JunkCleaner::scan_or_clean(sess, true, cleaned) == IDEVICE_OK);
        assert(cleaned.files_removed >= 2);
        assert(cleaned.bytes_freed >= 12288);
        assert(JunkCleaner::report_to_json(cleaned).find("\"bytes_freed\"") != std::string::npos);
    }

    /* ---- Feature #6: Smart Flash Modes, Multi-Flash & Bootloop/DFU Rescue Wizard ---- */
    {
        const std::string ipsw_file = "test_v16_mock.ipsw";
        PlistDict bm;
        bm["ProductVersion"] = "18.3.1";
        bm["ProductBuildVersion"] = "22D72";
        PlistArray pts; pts.emplace_back("iPhone15,2");
        bm["SupportedProductTypes"] = PlistValue(std::move(pts));
        write_stored_zip(ipsw_file, {{"BuildManifest.plist", plist_to_xml(PlistValue(std::move(bm)))}});

        assert(SmartFlashEngine::flash_device(ctx, 1, ipsw_file, SmartFlashMode::RetainUserData) == IDEVICE_OK);
        assert(SmartFlashEngine::flash_device(ctx, 1, ipsw_file, SmartFlashMode::AntiRecoveryErase) == IDEVICE_OK);
        auto mres = SmartFlashEngine::multi_flash(ctx, {1}, ipsw_file, SmartFlashMode::QuickFlash, true);
        assert(mres.size() == 1 && mres[0].status == IDEVICE_OK && mres[0].auto_activated);
        assert(SmartFlashEngine::flash_results_to_json(mres).find("\"auto_activated\":true") != std::string::npos);
        std::remove(ipsw_file.c_str());

        RescueDiagnosis rdiag{};
        assert(SmartFlashEngine::rescue_device(ctx, 2, true, rdiag, "FaceID") == IDEVICE_OK);
        assert(rdiag.exited_recovery);
        assert(!rdiag.dfu_steps.empty());
        assert(SmartFlashEngine::rescue_to_json(rdiag).find("\"exited_recovery\":true") != std::string::npos);
    }

    /* ---- Feature #7: Virtual Location GPX Route & Speed Simulator ---- */
    {
        const std::string gpx_xml =
            "<gpx><trk><trkseg>"
            "<trkpt lat=\"43.6426\" lon=\"-79.3871\"></trkpt>"
            "<trkpt lat=\"43.6435\" lon=\"-79.3860\"></trkpt>"
            "</trkseg></trk></gpx>";
        auto pts = GpxRouteSimulator::parse_gpx_xml(gpx_xml);
        assert(pts.size() == 2);
        assert(GpxRouteSimulator::haversine_meters(pts[0].lat, pts[0].lon, pts[1].lat, pts[1].lon) > 50.0);
        assert(!GpxRouteSimulator::favorite_presets().empty());

        GpxRouteSimulator sim(sess);
        assert(sim.start_route(pts, 36.0, false, 20));
        for (int i = 0; i < 60 && sim.points_sent() < 2; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        sim.stop();
        assert(sim.points_sent() >= 2);
    }

    /* ---- Feature #8: Carrier Bundle (.ipcc) Inspector & Updater ---- */
    {
        const std::string ipcc = "test_v16_carrier.ipcc";
        PlistDict cp;
        cp["CFBundleIdentifier"] = "com.apple.carrier.CiderWireless";
        cp["CFBundleVersion"]    = "61.0.1";
        cp["CarrierName"]        = "CiderWireless 5G";
        write_stored_zip(ipcc, {{"Payload/Cider.bundle/Info.plist", plist_to_xml(PlistValue(std::move(cp)))}});

        CarrierBundleInfo cinfo{};
        assert(CarrierBundleClient::install_ipcc(sess, ipcc, &cinfo) == IDEVICE_OK);
        assert(cinfo.carrier_name == "CiderWireless 5G");
        assert(cinfo.bundle_version == "61.0.1");
        assert(CarrierBundleClient::info_to_json(cinfo).find("CiderWireless 5G") != std::string::npos);
        std::remove(ipcc.c_str());
    }

    /* ---- Feature #9: OTA Software Update Blocker / Deferral Profile ---- */
    {
        std::string xml = OtaBlockerClient::generate_deferral_mobileconfig(90);
        assert(xml.find("forceDelayedSoftwareUpdates") != std::string::npos);
        assert(xml.find("<integer>90</integer>") != std::string::npos);
        assert(OtaBlockerClient::install_ota_blocker(sess, 90) == IDEVICE_OK);
        assert(OtaBlockerClient::remove_ota_blocker(sess) == IDEVICE_OK);
    }

    /* ---- Feature #10: Contact Deduplicator, Audiobook .m4b Sync & Photo Compressor ---- */
    {
        const std::string in_v = "test_v16_dupes.vcf", out_v = "test_v16_merged.vcf";
        {
            std::ofstream f(in_v, std::ios::binary | std::ios::trunc);
            f << "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Alice Appleseed\r\nTEL:555-010-9999\r\nEND:VCARD\r\n"
              << "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Alice Appleseed\r\nEMAIL:alice@ciderbus.org\r\nEND:VCARD\r\n"
              << "BEGIN:VCARD\r\nVERSION:3.0\r\nFN:Bob Builder\r\nTEL:555-019-2222\r\nEND:VCARD\r\n";
        }
        ContactDedupeStats ds{};
        assert(DataOptimizer::deduplicate_vcards(in_v, out_v, ds) == IDEVICE_OK);
        assert(ds.input_contacts == 3 && ds.unique_contacts == 2 && ds.duplicates_merged == 1);
        assert(DataOptimizer::dedupe_to_json(ds).find("\"duplicates_merged\":1") != std::string::npos);
        std::remove(in_v.c_str());
        std::remove(out_v.c_str());

        const std::string m4b = "test_v16_book.m4b";
        { std::ofstream f(m4b, std::ios::binary | std::ios::trunc); f << "M4B_AUDIOBOOK_TEST_DATA"; }
        assert(DataOptimizer::sync_audiobook_m4b(sess, m4b, "CiderTale") == IDEVICE_OK);
        std::remove(m4b.c_str());

        const std::string psrc = "test_v16_psrc", pout = "test_v16_pout", pbak = "test_v16_pbak";
        mk_dir_v16(psrc);
        /* Build JPEG with big APP1 EXIF segment to confirm lossless metadata stripping saves bytes */
        std::vector<uint8_t> big_jpg = {0xFF, 0xD8, 0xFF, 0xE1, 0x00, 0x42};
        big_jpg.insert(big_jpg.end(), 64, 0x45);
        big_jpg.insert(big_jpg.end(), {0xFF, 0xDA, 0x00, 0x04, 0x11, 0x22, 0xFF, 0xD9});
        {
            std::ofstream f(psrc + "/photo1.jpg", std::ios::binary | std::ios::trunc);
            f.write(reinterpret_cast<const char*>(big_jpg.data()), static_cast<std::streamsize>(big_jpg.size()));
        }
        PhotoCompressStats ps{};
        assert(DataOptimizer::compress_photo_batch(psrc, pout, pbak, ps) == IDEVICE_OK);
        assert(ps.photos_processed == 1 && ps.bytes_saved > 50);
        assert(DataOptimizer::compress_to_json(ps).find("\"photos_processed\":1") != std::string::npos);
        std::remove((psrc + "/photo1.jpg").c_str());
        std::remove((pout + "/photo1.jpg").c_str());
        std::remove((pbak + "/photo1.jpg").c_str());
        rm_dir_v16(psrc); rm_dir_v16(pout); rm_dir_v16(pbak);
    }

    /* ---- Feature #11: Jailbroken Root AFC2 & 1-Click USB SSH Tunnel ---- */
    {
        auto afc2 = RootAndSshTools::connect_afc2(sess);
        assert(afc2 != nullptr);
        std::vector<std::string> root_entries;
        assert(afc2->read_directory("/", root_entries) == IDEVICE_OK);
        bool saw_etc = false;
        for (const auto& e : root_entries) if (e == "etc") saw_etc = true;
        assert(saw_etc);

        std::vector<uint8_t> fstab;
        assert(afc2->read_file("/etc/fstab", fstab) == IDEVICE_OK);
        assert(std::string(fstab.begin(), fstab.end()).find("apfs") != std::string::npos);

        UsbSshTunnel tun(sess, 22);
        assert(tun.start(0));
        assert(tun.is_running() && tun.local_port() > 0);
        assert(tun.ssh_command().find("ssh root@127.0.0.1 -p ") != std::string::npos);
        tun.stop();
        assert(!tun.is_running());
    }

    /* ---- Feature #12: Local Offline IPA Certificate Re-Signer ---- */
    {
        const std::string in_ipa  = "test_v16_in.ipa";
        const std::string out_ipa = "test_v16_out.ipa";
        const std::string prov    = "test_v16_dev.mobileprovision";
        const std::string cert    = "test_v16_dev.pem";

        PlistDict ip;
        ip["CFBundleIdentifier"]  = "com.example.orig";
        ip["CFBundleDisplayName"] = "OrigApp";
        write_stored_zip(in_ipa, {
            {"Payload/Demo.app/Info.plist", plist_to_xml(PlistValue(std::move(ip)))},
            {"Payload/Demo.app/Demo", "MACH_O_BINARY_STUB"}
        });
        { std::ofstream f(prov, std::ios::binary | std::ios::trunc); f << "<plist>PROVISION_DATA</plist>"; }
        { std::ofstream f(cert, std::ios::binary | std::ios::trunc); f << "-----BEGIN CERTIFICATE-----\nDEMO\n-----END CERTIFICATE-----\n"; }

        IpaResignOptions ropts;
        ropts.input_ipa_path       = in_ipa;
        ropts.output_ipa_path      = out_ipa;
        ropts.mobileprovision_path = prov;
        ropts.certificate_path     = cert;
        ropts.new_bundle_id        = "com.ciderbus.signedapp";
        ropts.new_display_name     = "CiderSigned";

        IpaResignResult rres{};
        assert(IpaResigner::resign_ipa(ropts, rres) == IDEVICE_OK);
        assert(rres.bundle_id == "com.ciderbus.signedapp");
        assert(rres.files_sealed >= 3);
        assert(rres.cert_sha256.size() == 64);
        assert(IpaResigner::result_to_json(rres).find("com.ciderbus.signedapp") != std::string::npos);

        std::remove(in_ipa.c_str());
        std::remove(out_ipa.c_str());
        std::remove(prov.c_str());
        std::remove(cert.c_str());
    }

    std::cout << "[PASS] test_v16_features (all 13 CiderBus v1.6.0 3u Toolbox features verified)\n";
    return 0;
}
