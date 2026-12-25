/**
 * @file test_v15_features.cpp
 * @brief End-to-end automated tests for all 14 CiderBus v1.5.0 Pro features.
 */

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <direct.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "idevice/idevice_driver.hpp"
#include "protocol/backup_vault.hpp"
#include "protocol/battery_analytics.hpp"
#include "protocol/explorer_bridge.hpp"
#include "protocol/fleet_and_tools.hpp"
#include "protocol/mobilebackup2.hpp"
#include "protocol/tether_and_updater.hpp"
#include "transport/mock_transport.hpp"

namespace {

void mk_dir_simple(const std::string& p) {
#ifdef _WIN32
    _mkdir(p.c_str());
#else
    mkdir(p.c_str(), 0755);
#endif
}

std::string http_roundtrip_loopback(uint16_t port, const std::string& req) {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return {};
#else
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return {};
#endif
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
#ifdef _WIN32
        closesocket(s);
#else
        close(s);
#endif
        return {};
    }
    send(s, req.data(), static_cast<int>(req.size()), 0);
    std::string resp;
    char buf[2048];
    for (;;) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        resp.append(buf, static_cast<size_t>(n));
    }
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
    return resp;
}

void write_test_wav(const std::string& path, uint32_t sample_rate, uint32_t num_samples) {
    std::vector<int16_t> pcm(num_samples);
    for (uint32_t i = 0; i < num_samples; ++i) {
        double t = static_cast<double>(i) / static_cast<double>(sample_rate);
        pcm[i] = static_cast<int16_t>(16000.0 * std::sin(2.0 * 3.1415926535 * 440.0 * t));
    }
    uint32_t data_bytes = num_samples * 2;
    uint32_t riff_size = 36 + data_bytes;
    uint16_t audio_fmt = 1, channels = 1, bits = 16, block_align = 2;
    uint32_t byte_rate = sample_rate * block_align;
    uint32_t fmt_size = 16;

    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    assert(f.is_open());
    f.write("RIFF", 4);
    f.write(reinterpret_cast<const char*>(&riff_size), 4);
    f.write("WAVEfmt ", 8);
    f.write(reinterpret_cast<const char*>(&fmt_size), 4);
    f.write(reinterpret_cast<const char*>(&audio_fmt), 2);
    f.write(reinterpret_cast<const char*>(&channels), 2);
    f.write(reinterpret_cast<const char*>(&sample_rate), 4);
    f.write(reinterpret_cast<const char*>(&byte_rate), 4);
    f.write(reinterpret_cast<const char*>(&block_align), 2);
    f.write(reinterpret_cast<const char*>(&bits), 2);
    f.write("data", 4);
    f.write(reinterpret_cast<const char*>(&data_bytes), 4);
    f.write(reinterpret_cast<const char*>(pcm.data()), static_cast<std::streamsize>(data_bytes));
}

} // namespace

int main() {
    using namespace idevice;

    auto ctx = std::make_shared<DriverContext>(MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);
    assert(sess != nullptr);

    /* ---- Features #1, #2, #3: Battery Forecast, Charger Audit & Inspection Report ---- */
    {
        BatterySnapshot snap{};
        ChargerAuditInfo chg{};
        assert(BatteryAnalyticsEngine::capture_snapshot(sess, snap, chg) == IDEVICE_OK);
        assert(snap.cycle_count > 0);
        assert(snap.design_mah > 0);
        assert(snap.health_pct > 0.0 && snap.health_pct <= 120.0);
        assert(!chg.adapter_name.empty());
        assert(chg.measured_watts >= 0.0);

        const std::string csv_path = "test_v15_battery_hist.csv";
        std::remove(csv_path.c_str());

        BatterySnapshot s1 = snap; s1.timestamp_utc = 1700000000; s1.cycle_count = 100; s1.health_pct = 98.0;
        BatterySnapshot s2 = snap; s2.timestamp_utc = 1705000000; s2.cycle_count = 200; s2.health_pct = 94.0;
        BatterySnapshot s3 = snap; s3.timestamp_utc = 1710000000; s3.cycle_count = 300; s3.health_pct = 90.0;
        assert(BatteryAnalyticsEngine::append_history_csv(csv_path, s1) == IDEVICE_OK);
        assert(BatteryAnalyticsEngine::append_history_csv(csv_path, s2) == IDEVICE_OK);
        assert(BatteryAnalyticsEngine::append_history_csv(csv_path, s3) == IDEVICE_OK);

        std::vector<BatterySnapshot> loaded;
        assert(BatteryAnalyticsEngine::load_history_csv(csv_path, loaded, snap.udid) == IDEVICE_OK);
        assert(loaded.size() == 3);

        auto fc = BatteryAnalyticsEngine::compute_forecast(loaded);
        assert(fc.sample_count == 3);
        assert(fc.loss_per_100_cycles > 3.5 && fc.loss_per_100_cycles < 4.5);
        assert(fc.est_cycles_to_80pct > 200 && fc.est_cycles_to_80pct < 300);
        assert(fc.est_days_to_80pct > 0);
        assert(!BatteryAnalyticsEngine::forecast_to_json(fc).empty());
        assert(!BatteryAnalyticsEngine::charger_to_json(chg).empty());
        assert(BatteryAnalyticsEngine::decode_factory_serial("F2LZN123456").find("Foxconn") != std::string::npos);

        HardwareInspectionReport rep{};
        assert(BatteryAnalyticsEngine::generate_inspection_report(sess, csv_path, rep) == IDEVICE_OK);
        std::string html = BatteryAnalyticsEngine::report_to_html(rep);
        std::string js = BatteryAnalyticsEngine::report_to_json(rep);
        assert(html.find("<!DOCTYPE html>") != std::string::npos);
        assert(html.find("CiderBus") != std::string::npos);
        assert(js.find("\"battery\"") != std::string::npos);
        std::remove(csv_path.c_str());
    }

    /* ---- Feature #4: Embedded RFC 4918 WebDAV Loopback Server ---- */
    {
        AfcWebDavServer dav(sess);
        assert(dav.start(0));
        assert(dav.is_running());
        assert(dav.bound_port() > 0);
        assert(dav.base_url().find("127.0.0.1:") != std::string::npos);

        std::string opt = http_roundtrip_loopback(
            dav.bound_port(),
            "OPTIONS / HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n");
        assert(opt.find("200 OK") != std::string::npos);
        assert(opt.find("DAV: 1, 2") != std::string::npos);

        std::string pf = http_roundtrip_loopback(
            dav.bound_port(),
            "PROPFIND / HTTP/1.1\r\nHost: 127.0.0.1\r\nDepth: 1\r\nConnection: close\r\n\r\n");
        assert(pf.find("207 Multi-Status") != std::string::npos);
        assert(pf.find("<D:multistatus") != std::string::npos);

        dav.stop();
        assert(!dav.is_running());
    }

    /* ---- Feature #5: HEIC -> JPEG & MOV -> MP4 Auto-Converter ---- */
    {
        std::vector<uint8_t> heic = {
            0x00, 0x00, 0x00, 0x18, 'f','t','y','p', 'h','e','i','c',
            0x00, 0x00, 0x00, 0x00, 'm','i','f','1', 'h','e','i','c',
            0x00, 0x00, 0x00, 0x08, 'm','d','a','t'
        };
        assert(MediaTranscoder::is_heic_buffer(heic));
        assert(!MediaTranscoder::is_mov_buffer(heic));
        std::vector<uint8_t> jpg;
        assert(MediaTranscoder::convert_heic_to_jpeg(heic, jpg));
        assert(jpg.size() > 32);
        assert(jpg[0] == 0xFF && jpg[1] == 0xD8);
        assert(jpg[jpg.size() - 2] == 0xFF && jpg[jpg.size() - 1] == 0xD9);

        std::vector<uint8_t> mov = {
            0x00, 0x00, 0x00, 0x14, 'f','t','y','p', 'q','t',' ',' ',
            0x00, 0x00, 0x00, 0x00, 'q','t',' ',' ',
            0x00, 0x00, 0x00, 0x08, 'm','d','a','t'
        };
        assert(MediaTranscoder::is_mov_buffer(mov));
        std::vector<uint8_t> mp4;
        assert(MediaTranscoder::remux_mov_to_mp4(mov, mp4));
        assert(mp4.size() == mov.size());
        assert(std::memcmp(mp4.data() + 4, "ftypisom", 8) == 0);
    }

    /* ---- Feature #6: Live Screen Mirroring & MJPEG AVI Recorder ---- */
    {
        std::vector<std::vector<uint8_t>> jpegs;
        std::mutex fmu;
        ScreenMirrorSession mir(sess);
        assert(mir.start([&](const MirrorFrame& f) {
            std::vector<uint8_t> jpg;
            if (MediaTranscoder::convert_heic_to_jpeg(f.png_bytes, jpg)) {
                std::lock_guard<std::mutex> lk(fmu);
                if (jpegs.size() < 3) jpegs.push_back(std::move(jpg));
            }
        }, 30));
        for (int i = 0; i < 100; ++i) {
            {
                std::lock_guard<std::mutex> lk(fmu);
                if (jpegs.size() >= 2) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        mir.stop();
        assert(jpegs.size() >= 2);
        const std::string avi_path = "test_v15_mirror.avi";
        assert(ScreenMirrorSession::write_mjpeg_avi(avi_path, jpegs, 16, 16, 4) == IDEVICE_OK);
        std::ifstream af(avi_path, std::ios::binary);
        std::string head(64, '\0');
        af.read(head.data(), 64);
        af.close();
        assert(head.substr(0, 4) == "RIFF");
        assert(head.substr(8, 4) == "AVI ");
        std::remove(avi_path.c_str());
    }

    /* ---- Feature #7: Pure-C++ FIPS 180-4 SHA-256, PBKDF2, AES-256-CTR & Encrypted Backup Extractor ---- */
    {
        const char* abc = "abc";
        std::string h = sha256_hex(reinterpret_cast<const uint8_t*>(abc), 3);
        assert(h == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

        std::vector<uint8_t> salt = {1, 2, 3, 4, 5, 6, 7, 8};
        auto dk = pbkdf2_hmac_sha256("ciderbus-pass", salt, 1000, 32);
        assert(dk.size() == 32);

        std::array<uint8_t, 32> key{};
        std::memcpy(key.data(), dk.data(), 32);
        std::array<uint8_t, 16> iv = {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15};
        std::vector<uint8_t> plain = {'H','e','l','l','o',' ','C','i','d','e','r','B','u','s','!'};
        auto enc = aes256_ctr_crypt(key, iv, plain);
        assert(enc != plain);
        auto dec = aes256_ctr_crypt(key, iv, enc);
        assert(dec == plain);

        auto vault = BackupVault::encrypt_vault_blob(plain, "s3cr3t!", 2000);
        assert(vault.size() > plain.size() + 32);
        std::vector<uint8_t> out_plain;
        assert(!BackupVault::decrypt_vault_blob(vault, "wrong-password", out_plain));
        assert(BackupVault::decrypt_vault_blob(vault, "s3cr3t!", out_plain));
        assert(out_plain == plain);
        vault.back() ^= 0xFF;
        assert(!BackupVault::decrypt_vault_blob(vault, "s3cr3t!", out_plain));

        const std::string broot = "test_v15_vault_backup";
        const std::string bdir  = broot + "/mock-udid-v15";
        auto mb = MobileBackup2Client::connect(sess);
        assert(mb != nullptr);
        BackupSummary bsum{};
        assert(mb->backup_to_directory("mock-udid-v15", broot, false, bsum) == IDEVICE_OK);
        assert(BackupVault::encrypt_backup_directory(bdir, "vaultpw") == IDEVICE_OK);

        BackupArtifacts art{};
        assert(BackupVault::extract_artifacts(bdir, "badpw", art) != IDEVICE_OK);
        assert(BackupVault::extract_artifacts(bdir, "vaultpw", art) == IDEVICE_OK);
        assert(!art.messages.empty());
        assert(!art.calls.empty());
        assert(!art.bookmarks.empty());
        assert(BackupVault::sms_to_html(art.messages).find("<!DOCTYPE html>") != std::string::npos);
        assert(BackupVault::sms_to_csv(art.messages).find("Sender") != std::string::npos);
        assert(BackupVault::calls_to_csv(art.calls).find("DurationSec") != std::string::npos);
        assert(BackupVault::bookmarks_to_html(art.bookmarks).find("NETSCAPE-Bookmark-file-1") != std::string::npos);
        assert(BackupVault::artifacts_to_json(art).find("\"messages\"") != std::string::npos);

        /* Clean up test backup dir files */
        std::remove((bdir + "/Manifest.plist").c_str());
        std::remove((bdir + "/Manifest.plist.cbvk").c_str());
        std::remove((bdir + "/Status.plist").c_str());
        std::remove((bdir + "/Info.plist").c_str());
        std::remove((bdir + "/BackupKeyBag.plist").c_str());
        for (const auto& f : bsum.files) {
            std::remove((bdir + "/" + f.sha1_id).c_str());
        }
#ifdef _WIN32
        _rmdir(bdir.c_str());
        _rmdir(broot.c_str());
#else
        rmdir(bdir.c_str());
        rmdir(broot.c_str());
#endif
    }

    /* ---- Feature #8: Scheduled Automatic Incremental Backup & Retention Pruning ---- */
    {
        const std::string idx = "test_v15_retention_idx.txt";
        {
            std::ofstream f(idx, std::ios::binary | std::ios::trunc);
            f << "snap1\nsnap2\nsnap3\nsnap4\nsnap5\n";
        }
        size_t pruned = AutoBackupScheduler::prune_retention_index(idx, 2);
        assert(pruned == 3);
        std::remove(idx.c_str());

        const std::string ab_root = "test_v15_autobackup";
        AutoBackupConfig cfg;
        cfg.backup_root_dir = ab_root;
        cfg.keep_last_n = 2;
        AutoBackupScheduler sched(ctx, cfg);
        size_t count = sched.run_once();
        assert(count >= 1);
        assert(sched.completed_runs() == 1);
        std::remove((ab_root + "/snapshots_index.txt").c_str());
        /* Also clean up device backup subdir created under ab_root if empty */
    }

    /* ---- Feature #9: Device-to-Device Migration Wizard ---- */
    {
        MigrationOptions opts;
        opts.staging_dir = "test_v15_migrate_stage";
        MigrationSummary msum{};
        assert(DeviceMigrationEngine::migrate_device(ctx, 1, 1, opts, msum) == IDEVICE_OK);
        assert(msum.completed);
        assert(DeviceMigrationEngine::summary_to_json(msum).find("\"completed\":true") != std::string::npos);
    }

    /* ---- Feature #10: Ringtone Trimmer & .m4r Creator ---- */
    {
        const std::string wav_path = "test_v15_tone.wav";
        const std::string m4r_path = "test_v15_tone.m4r";
        write_test_wav(wav_path, 8000, 16000); /* 2.0s mono 16-bit PCM */

        RingtoneBuildOptions ropts;
        ropts.start_sec = 0.25;
        ropts.duration_sec = 1.0;
        ropts.fade_in_sec = 0.1;
        ropts.fade_out_sec = 0.1;
        ropts.title = "CiderChime";

        RingtoneBuildResult rres{};
        assert(RingtoneMaker::create_m4r(wav_path, m4r_path, ropts, rres) == IDEVICE_OK);
        assert(rres.pcm_trimmed);
        assert(rres.output_bytes > 1000);
        std::ifstream mf(m4r_path, std::ios::binary);
        char hdr[12] = {};
        mf.read(hdr, 12);
        mf.close();
        assert(std::memcmp(hdr + 4, "ftypM4A ", 8) == 0);

        RingtoneBuildResult push_res{};
        assert(RingtoneMaker::create_and_push(sess, wav_path, ropts, push_res) == IDEVICE_OK);
        assert(push_res.output_bytes > 1000);

        std::remove(wav_path.c_str());
        std::remove(m4r_path.c_str());
        if (!push_res.output_m4r_path.empty()) std::remove(push_res.output_m4r_path.c_str());
    }

    /* ---- Feature #11: Multi-Device Parallel Batch Fleet Runner ---- */
    {
        auto res1 = FleetManager::run_batch(ctx, {1}, FleetOpKind::DeviceInfo);
        assert(res1.size() == 1);
        assert(res1[0].status == IDEVICE_OK);
        auto res2 = FleetManager::run_batch(ctx, {1}, FleetOpKind::BatteryAudit);
        assert(res2.size() == 1);
        assert(res2[0].status == IDEVICE_OK);
        assert(FleetManager::results_to_json(res2).find("\"device_id\":1") != std::string::npos);
    }

    /* ---- Feature #12: IPSW Catalog, SHA-256 Verifier & SHSH2 Blob Saver ---- */
    {
        auto cat = FirmwareCatalogClient::lookup_signed_firmwares("iPhone16,2");
        assert(!cat.empty());
        assert(cat[0].signed_by_apple);
        assert(FirmwareCatalogClient::catalog_to_json(cat).find("iPhone16,2") != std::string::npos);

        const std::string abc_file = "test_v15_abc.bin";
        { std::ofstream f(abc_file, std::ios::binary | std::ios::trunc); f << "abc"; }
        std::string actual;
        assert(FirmwareCatalogClient::verify_ipsw_sha256(
            abc_file, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", &actual));
        assert(!FirmwareCatalogClient::verify_ipsw_sha256(abc_file, "0000000000000000"));
        std::remove(abc_file.c_str());

        const std::string shsh_dir = "test_v15_shsh2";
        mk_dir_simple(shsh_dir);
        Shsh2BlobResult shsh{};
        assert(FirmwareCatalogClient::save_shsh2_blob(ctx, 1, shsh_dir, shsh) == IDEVICE_OK);
        assert(!shsh.saved_path.empty());
        assert(FirmwareCatalogClient::shsh2_to_json(shsh).find("0x1111111111111111") != std::string::npos);
        std::ifstream sf(shsh.saved_path);
        std::string xml((std::istreambuf_iterator<char>(sf)), std::istreambuf_iterator<char>());
        sf.close();
        assert(xml.find("<plist") != std::string::npos);
        assert(xml.find("ApImg4Ticket") != std::string::npos);
        std::remove(shsh.saved_path.c_str());
#ifdef _WIN32
        _rmdir(shsh_dir.c_str());
#else
        rmdir(shsh_dir.c_str());
#endif
    }

    /* ---- Feature #13: USB Tethering & Reverse-Tethering TCP/HTTP Proxy Bridge ---- */
    {
        TetherBridge tb(sess);
        assert(tb.start_reverse_bridge(0, 62078));
        auto st = tb.status();
        assert(st.reverse_bridge_up);
        assert(st.bridge_local_port > 0);
        assert(TetherBridge::status_to_json(st).find("\"reverse_bridge_up\":true") != std::string::npos);
        tb.stop();
        assert(!tb.status().reverse_bridge_up);
    }

    /* ---- Feature #14: Self-Updating Check & Signed Release SHA-256 Verifier ---- */
    {
        assert(SelfUpdater::compare_semver("1.4.0", "1.5.0") < 0);
        assert(SelfUpdater::compare_semver("v1.5.0", "1.5.0") == 0);
        assert(SelfUpdater::compare_semver("1.6.0", "1.5.0") > 0);

        auto u = SelfUpdater::parse_github_release_json(
            "1.5.0",
            R"({"tag_name":"v1.6.0","html_url":"https://github.com/testednation/CiderBus/releases/tag/v1.6.0"})");
        assert(u.update_available);
        assert(u.latest_version == "v1.6.0");

        const std::string manifest =
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad  CiderBus-1.5.0-x86-x64-setup.exe\n";
        assert(SelfUpdater::lookup_sha256_in_manifest(manifest, "CiderBus-1.5.0-x86-x64-setup.exe") ==
               "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

        const std::string inst_file = "test_v15_inst.bin";
        { std::ofstream f(inst_file, std::ios::binary | std::ios::trunc); f << "abc"; }
        assert(SelfUpdater::verify_installer_against_manifest(inst_file, manifest, "CiderBus-1.5.0-x86-x64-setup.exe"));
        std::remove(inst_file.c_str());

        auto off = SelfUpdater::check_github_updates("1.5.0", true);
        assert(off.current_version == "1.5.0");
        assert(!off.checked_online);
        assert(SelfUpdater::update_to_json(off).find("\"current_version\":\"1.5.0\"") != std::string::npos);
    }

    std::cout << "[PASS] test_v15_features (all 14 CiderBus v1.5.0 Pro features verified)\n";
    return 0;
}
