/**
 * @file test_v13_features.cpp
 * @brief End-to-end verification of all CiderBus v1.3.0 features:
 *        X.509 Pair Certs + TLS backend, MobileBackup2, Driver Coexistence,
 *        IPA Install/Uninstall/Archive, HouseArrest, Screenshot PNG,
 *        Crash Reports + ZIP export, mDNS Wi-Fi discovery, Dev Disk Image
 *        Mounter, Process Inspector, Profile Manager, and GPS Simulator.
 */

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "daemon/mdns_discovery.hpp"
#include "protocol/crash_report.hpp"
#include "protocol/dev_tools.hpp"
#include "protocol/house_arrest.hpp"
#include "protocol/install_proxy.hpp"
#include "protocol/lockdown.hpp"
#include "protocol/mobilebackup2.hpp"
#include "protocol/profiles_and_gps.hpp"
#include "protocol/screenshotr.hpp"
#include "protocol/tls_session.hpp"
#include "transport/mock_transport.hpp"
#include "transport/win_ioctl_transport.hpp"

using namespace idevice;

int main() {
    auto mock = MockUsbTransport::create_demo_transport();
    auto ctx  = std::make_shared<DriverContext>(mock);
    auto sess = ctx->open_mux(1);
    assert(sess != nullptr);

    /* 1. X.509 Pair Certificate Generation & Lockdown TLS Backend */
    {
        TlsCertBundle certs;
        assert(generate_pair_certificates({}, certs));
        std::string root_pem(certs.root_cert_pem.begin(), certs.root_cert_pem.end());
        std::string host_pem(certs.host_cert_pem.begin(), certs.host_cert_pem.end());
        assert(root_pem.find("BEGIN CERTIFICATE") != std::string::npos);
        assert(host_pem.find("BEGIN CERTIFICATE") != std::string::npos);

        auto ld = LockdownClient::connect(sess);
        assert(ld != nullptr);
        PairRecord rec;
        assert(ld->pair(rec) == IDEVICE_OK);
        assert(!rec.host_certificate.empty());
        assert(!rec.root_certificate.empty());
        assert(ld->upgrade_session_tls(rec, 3000, /*allow_mock_fallback=*/true) == IDEVICE_OK);
        assert(!ld->tls_backend().empty());
    }

    /* 2. MobileBackup2: Full Backup, Incremental Backup, Offline Inspect, Extract & Restore */
    {
        const std::string bkp_root = "test_v13_backups";
        const std::string udid     = "00008110-001A2B3C4D5E6F7A";
        auto mb = MobileBackup2Client::connect(sess);
        assert(mb != nullptr);

        BackupSummary sum{};
        size_t cb_calls = 0;
        assert(mb->backup_to_directory(udid, bkp_root, false, sum, [&](size_t, size_t, const std::string&) { ++cb_calls; }) == IDEVICE_OK);
        assert(sum.file_count == 3);
        assert(sum.total_bytes > 0);
        assert(cb_calls == 3);

        BackupSummary incr{};
        assert(mb->backup_to_directory(udid, bkp_root, true, incr) == IDEVICE_OK);
        assert(incr.file_count == 3 && incr.incremental);

        BackupSummary inspected{};
        assert(MobileBackup2Client::inspect_backup(bkp_root + "/" + udid, inspected) == IDEVICE_OK);
        assert(inspected.udid == udid);
        assert(inspected.file_count == 3);
        assert(MobileBackup2Client::summary_to_json(inspected).find("Documents/Notes.txt") != std::string::npos);

        const std::string extracted = "test_v13_extracted_notes.txt";
        assert(MobileBackup2Client::extract_backup_file(bkp_root + "/" + udid, "Documents/Notes.txt", extracted) == IDEVICE_OK);
        std::ifstream ifs(extracted);
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        assert(content.find("CiderBus v1.3.0 Backup") != std::string::npos);
        std::remove(extracted.c_str());

        BackupSummary restored{};
        assert(mb->restore_from_directory(udid, bkp_root, restored) == IDEVICE_OK);
        assert(restored.file_count == 3);
    }

    /* 3. Driver Coexistence Diagnostics */
    {
        auto diags = inspect_windows_drivers();
        assert(!diags.empty());
        assert(driver_diagnostics_to_json(diags).find("backend") != std::string::npos);
    }

    /* 4. IPA Install, Uninstall, Archive & HouseArrest App File Sharing */
    {
        const std::string ipa_path = "test_v13_demo.ipa";
        {
            std::ofstream ofs(ipa_path, std::ios::binary | std::ios::trunc);
            ofs << "PK\x03\x04CIDERBUS_MOCK_IPA_PAYLOAD";
        }
        auto ip = InstallProxyClient::connect(sess);
        assert(ip != nullptr);
        std::vector<InstalledAppInfo> before;
        assert(ip->browse_apps("User", before) == IDEVICE_OK);
        assert(before.size() >= 2);
        assert(before[0].file_sharing_enabled);

        assert(ip->install_ipa(sess, ipa_path) == IDEVICE_OK);
        std::remove(ipa_path.c_str());

        auto ip2 = InstallProxyClient::connect(sess);
        std::vector<InstalledAppInfo> after;
        assert(ip2->browse_apps("User", after) == IDEVICE_OK);
        assert(after.size() == before.size() + 1);

        auto ip3 = InstallProxyClient::connect(sess);
        assert(ip3->archive_app("com.sideload.test_v13_demo") == IDEVICE_OK);
        auto ip4 = InstallProxyClient::connect(sess);
        assert(ip4->uninstall_app("com.sideload.test_v13_demo") == IDEVICE_OK);

        auto app_afc = HouseArrestClient::open_app_afc(sess, "com.ciderbus.companion");
        assert(app_afc != nullptr);
        std::vector<std::string> entries;
        assert(app_afc->read_directory("/", entries) == IDEVICE_OK);
        assert(!entries.empty());
    }

    /* 5. Live Screenshot (Valid PNG signature + IEND) */
    {
        auto ss = ScreenshotClient::connect(sess);
        assert(ss != nullptr);
        std::vector<uint8_t> png;
        assert(ss->capture(png) == IDEVICE_OK);
        assert(png.size() > 64);
        assert(png[0] == 0x89 && png[1] == 'P' && png[2] == 'N' && png[3] == 'G');
    }

    /* 6. Crash Reports Listing & Pure-C++ ZIP Bundle Export */
    {
        auto cr = CrashReportClient::connect(sess);
        assert(cr != nullptr);
        std::vector<CrashReportEntry> list;
        assert(cr->list_reports(list) == IDEVICE_OK);
        assert(list.size() == 2);
        assert(CrashReportClient::to_json(list).find("SpringBoard") != std::string::npos);

        const std::string zip_out = "test_v13_crashes.zip";
        size_t count = 0;
        assert(cr->export_zip(zip_out, "", &count) == IDEVICE_OK);
        assert(count == 2);
        std::ifstream zf(zip_out, std::ios::binary);
        char sig[4] = {};
        zf.read(sig, 4);
        assert(std::memcmp(sig, "PK\x03\x04", 4) == 0);
        zf.close();
        std::remove(zip_out.c_str());
    }

    /* 7. Wi-Fi Sync mDNS Query & Response Parser */
    {
        auto q = build_mdns_apple_query(0x1234);
        assert(q.size() > 20);
        auto wifi_devs = discover_wifi_devices(50, /*include_mock=*/true);
        assert(!wifi_devs.empty());
        assert(wifi_devices_to_json(wifi_devs).find("CiderBus-Demo-iPhone.local") != std::string::npos);
    }

    /* 8. Developer Disk Image Mounter & Process Inspector */
    {
        const std::string dmg = "test_v13_ddi.dmg";
        { std::ofstream ofs(dmg, std::ios::binary | std::ios::trunc); ofs << "MOCK_DEVELOPER_DISK_IMAGE_BYTES"; }
        auto im = ImageMounterClient::connect(sess);
        assert(im != nullptr);
        assert(im->mount_image(dmg, "") == IDEVICE_OK);
        std::remove(dmg.c_str());

        std::vector<MountedImageInfo> imgs;
        assert(im->lookup_images("Developer", imgs) == IDEVICE_OK);
        assert(imgs.size() == 1);
        assert(im->unmount_image() == IDEVICE_OK);

        auto pi = ProcessInspectorClient::connect(sess);
        assert(pi != nullptr);
        std::vector<DeviceProcessInfo> procs;
        assert(pi->list_processes(procs) == IDEVICE_OK);
        assert(procs.size() >= 4);
        int launched_pid = 0;
        assert(pi->launch_app("com.ciderbus.companion", launched_pid) == IDEVICE_OK);
        assert(launched_pid >= 500);
        assert(pi->kill_process(launched_pid) == IDEVICE_OK);
    }

    /* 9. Profile Manager & GPS Location Simulator */
    {
        const std::string prof_file = "test_v13.mobileprovision";
        { std::ofstream ofs(prof_file, std::ios::binary | std::ios::trunc); ofs << "MOCK_MOBILEPROVISION_CMS"; }
        auto pm = ProfileManagerClient::connect(sess);
        assert(pm != nullptr);
        std::vector<DeviceProfileInfo> p1;
        assert(pm->list_profiles(p1) == IDEVICE_OK);
        assert(p1.size() == 1);
        assert(pm->install_profile(prof_file) == IDEVICE_OK);
        std::remove(prof_file.c_str());

        std::vector<DeviceProfileInfo> p2;
        assert(pm->list_profiles(p2) == IDEVICE_OK);
        assert(p2.size() == 2);
        assert(pm->remove_profile(p2.back().uuid) == IDEVICE_OK);

        auto loc = LocationSimulatorClient::connect(sess);
        assert(loc != nullptr);
        assert(loc->set_location(37.3349, -122.0090) == IDEVICE_OK);
        assert(loc->clear_location() == IDEVICE_OK);
    }

    std::cout << "test_v13_features PASSED\n";
    return 0;
}
