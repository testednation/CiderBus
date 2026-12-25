/**
 * @file test_v14_features.cpp
 * @brief Comprehensive automated test suite for CiderBus v1.4.0 1:1 iTunes parity:
 *   1. MediaSyncClient: music/video track sync, export, remove, playlists,
 *      binary iTunesDB (mhbd/mhsd/mhlt/mhit/mhlp/mhyp) serialization,
 *      ringtones (.m4r), books (.epub/.pdf), Camera Roll import & photo album sync,
 *      and iTunes-style StorageUsageBreakdown + JSON output.
 *   2. IpswRestoreManager: pure-C++ ZIP .ipsw inspection + BuildManifest.plist parsing,
 *      iOS firmware update check, and Normal / Recovery / DFU update & restore orchestration.
 *   3. ItunesAdminClient: Lockdown SetValue DeviceName rename, Wi-Fi Sync toggle,
 *      Encrypted Backup password toggle, Activation state, and JSON status.
 *   4. MobileSyncClient: Contacts -> vCard (.vcf), Calendars -> iCalendar (.ics), Notes -> JSON.
 */

#include <cassert>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "../src/protocol/ipsw_restore.hpp"
#include "../src/protocol/itunes_admin.hpp"
#include "../src/protocol/media_sync.hpp"
#include "../src/transport/mock_transport.hpp"

#ifdef _WIN32
#include <direct.h>
#define MKDIR_P(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MKDIR_P(p) mkdir(p, 0755)
#endif

namespace {

void write_u16_le(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}
void write_u32_le(std::vector<uint8_t>& b, uint32_t v) {
    b.push_back(static_cast<uint8_t>(v & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    b.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

/** Builds a valid uncompressed (STORE) .ipsw ZIP containing BuildManifest.plist + firmware blobs. */
void write_synthetic_ipsw(const std::string& path) {
    struct Entry { std::string name; std::string data; };
    std::vector<Entry> entries = {
        {
            "BuildManifest.plist",
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<plist version=\"1.0\"><dict>\n"
            "<key>ProductVersion</key><string>17.6.1</string>\n"
            "<key>ProductBuildVersion</key><string>21G93</string>\n"
            "<key>SupportedProductTypes</key><array><string>iPhone15,2</string></array>\n"
            "</dict></plist>\n"
        },
        { "Firmware/dfu/iBSS.d73.RELEASE.im4p", std::string(2048, 'B') },
        { "Firmware/dfu/iBEC.d73.RELEASE.im4p", std::string(2048, 'E') },
        { "090-12345-001.dmg", std::string(512, 'R') }
    };

    std::vector<uint8_t> zip;
    std::vector<uint32_t> offsets;
    for (const auto& e : entries) {
        offsets.push_back(static_cast<uint32_t>(zip.size()));
        write_u32_le(zip, 0x04034B50u); /* Local file header */
        write_u16_le(zip, 20);
        write_u16_le(zip, 0);
        write_u16_le(zip, 0); /* STORE */
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u32_le(zip, 0);
        write_u32_le(zip, static_cast<uint32_t>(e.data.size()));
        write_u32_le(zip, static_cast<uint32_t>(e.data.size()));
        write_u16_le(zip, static_cast<uint16_t>(e.name.size()));
        write_u16_le(zip, 0);
        zip.insert(zip.end(), e.name.begin(), e.name.end());
        zip.insert(zip.end(), e.data.begin(), e.data.end());
    }

    uint32_t cd_off = static_cast<uint32_t>(zip.size());
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        write_u32_le(zip, 0x02014B50u); /* Central directory header */
        write_u16_le(zip, 20);
        write_u16_le(zip, 20);
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u32_le(zip, 0);
        write_u32_le(zip, static_cast<uint32_t>(e.data.size()));
        write_u32_le(zip, static_cast<uint32_t>(e.data.size()));
        write_u16_le(zip, static_cast<uint16_t>(e.name.size()));
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u16_le(zip, 0);
        write_u32_le(zip, 0);
        write_u32_le(zip, offsets[i]);
        zip.insert(zip.end(), e.name.begin(), e.name.end());
    }
    uint32_t cd_size = static_cast<uint32_t>(zip.size()) - cd_off;

    write_u32_le(zip, 0x06054B50u); /* EOCD */
    write_u16_le(zip, 0);
    write_u16_le(zip, 0);
    write_u16_le(zip, static_cast<uint16_t>(entries.size()));
    write_u16_le(zip, static_cast<uint16_t>(entries.size()));
    write_u32_le(zip, cd_size);
    write_u32_le(zip, cd_off);
    write_u16_le(zip, 0);

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    assert(ofs.is_open());
    ofs.write(reinterpret_cast<const char*>(zip.data()), static_cast<std::streamsize>(zip.size()));
    ofs.close();
}

void test_media_sync_and_itunesdb() {
    auto ctx = std::make_shared<idevice::DriverContext>(idevice::MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);
    assert(sess != nullptr);

    auto media = idevice::MediaSyncClient::connect(sess);
    assert(media != nullptr);

    /* Create local dummy track, ringtone, book, photo */
    const std::string track_src = "ciderbus_test_song.m4a";
    const std::string track_exp = "ciderbus_test_song_exported.m4a";
    const std::string tone_src  = "ciderbus_test_tone.m4r";
    const std::string book_src  = "ciderbus_test_book.epub";
    const std::string photo_src = "ciderbus_test_photo.jpg";
    const std::string cam_dir   = "ciderbus_test_camroll";
    MKDIR_P(cam_dir.c_str());

    { std::ofstream f(track_src, std::ios::binary); f << "FTYP-M4A-CIDERBUS-AUDIO-PAYLOAD-1234567890"; }
    { std::ofstream f(tone_src,  std::ios::binary); f << "FTYP-M4R-RINGTONE-DATA"; }
    { std::ofstream f(book_src,  std::ios::binary); f << "PK-EPUB-BOOK-CONTENT"; }
    { std::ofstream f(photo_src, std::ios::binary); f << "\xFF\xD8\xFF\xE0JPEG-ALBUM-PHOTO"; }

    idevice::MediaTrackInfo meta{};
    meta.title = "Orchard Breeze";
    meta.artist = "CiderBus Quartet";
    meta.album = "Autumn Bus";
    meta.genre = "Electronic";
    meta.duration_ms = 214000;

    idevice::MediaTrackInfo synced{};
    assert(media->sync_track(track_src, meta, synced) == IDEVICE_OK);
    assert(synced.track_id >= 1000);
    assert(synced.media_type == "Music");
    assert(synced.remote_path.find("/iTunes_Control/Music/F00/") == 0);

    /* Verify list_tracks & JSON */
    std::vector<idevice::MediaTrackInfo> tracks;
    assert(media->list_tracks(tracks) == IDEVICE_OK);
    assert(tracks.size() == 1);
    assert(tracks[0].title == "Orchard Breeze");
    std::string tjson = idevice::MediaSyncClient::tracks_to_json(tracks);
    assert(tjson.find("Orchard Breeze") != std::string::npos);

    /* Verify Playlist + binary iTunesDB (mhbd/mhsd/mhlt/mhit/mhlp/mhyp) */
    assert(media->create_playlist("Road Trip", {synced.track_id}) == IDEVICE_OK);
    std::vector<idevice::MediaPlaylist> pls;
    assert(media->list_playlists(pls) == IDEVICE_OK);
    assert(pls.size() == 1 && pls[0].name == "Road Trip");

    auto db = idevice::MediaSyncClient::build_itunesdb_binary(tracks, pls);
    assert(db.size() > 100);
    assert(std::memcmp(db.data(), "mhbd", 4) == 0);
    std::string db_str(reinterpret_cast<const char*>(db.data()), db.size());
    assert(db_str.find("mhsd") != std::string::npos);
    assert(db_str.find("mhlt") != std::string::npos);
    assert(db_str.find("mhit") != std::string::npos);
    assert(db_str.find("mhlp") != std::string::npos);
    assert(db_str.find("mhyp") != std::string::npos);

    /* Export track back to disk and verify round-trip content */
    assert(media->export_track(synced.track_id, track_exp) == IDEVICE_OK);
    {
        std::ifstream ifs(track_exp, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        assert(content == "FTYP-M4A-CIDERBUS-AUDIO-PAYLOAD-1234567890");
    }

    /* Ringtones & Books */
    assert(media->sync_ringtone(tone_src, "ClassicBell") == IDEVICE_OK);
    std::vector<std::string> tones;
    assert(media->list_ringtones(tones) == IDEVICE_OK);
    assert(!tones.empty());

    assert(media->sync_book(book_src) == IDEVICE_OK);
    std::vector<std::string> books;
    assert(media->list_books(books) == IDEVICE_OK);
    assert(!books.empty());

    /* Camera Roll import & Photo Album sync */
    size_t imported = 0;
    assert(media->import_camera_roll(cam_dir, imported) == IDEVICE_OK);
    assert(imported >= 1);
    assert(media->sync_photo_album(photo_src, "Vacation") == IDEVICE_OK);

    /* Storage breakdown & JSON */
    idevice::StorageUsageBreakdown usage{};
    assert(media->get_storage_breakdown(usage) == IDEVICE_OK);
    assert(usage.total_bytes > 0);
    assert(usage.free_bytes > 0);
    std::string sjson = idevice::MediaSyncClient::storage_to_json(usage);
    assert(sjson.find("\"total_bytes\"") != std::string::npos);

    /* Remove track */
    assert(media->remove_track(synced.track_id) == IDEVICE_OK);
    tracks.clear();
    assert(media->list_tracks(tracks) == IDEVICE_OK);
    assert(tracks.empty());

    std::remove(track_src.c_str());
    std::remove(track_exp.c_str());
    std::remove(tone_src.c_str());
    std::remove(book_src.c_str());
    std::remove(photo_src.c_str());
    std::remove((cam_dir + "/IMG_0001.JPG").c_str());
    std::remove((cam_dir + "/IMG_0002.JPG").c_str());
#ifdef _WIN32
    _rmdir(cam_dir.c_str());
#else
    std::remove(cam_dir.c_str());
#endif
    std::cout << "[PASS] MediaSyncClient + binary iTunesDB (mhbd/mhit) + Ringtones + Books + Camera Roll + Storage\n";
}

void test_ipsw_and_restore() {
    const std::string ipsw_path = "ciderbus_test_fw.ipsw";
    write_synthetic_ipsw(ipsw_path);

    idevice::IpswManifestInfo manifest{};
    assert(idevice::IpswRestoreManager::inspect_ipsw(ipsw_path, manifest) == IDEVICE_OK);
    assert(manifest.valid_zip);
    assert(manifest.entry_count == 4);
    assert(manifest.product_type == "iPhone15,2");
    assert(manifest.product_version == "17.6.1");
    assert(manifest.build_version == "21G93");
    assert(!manifest.ibss_path.empty());
    assert(!manifest.ibec_path.empty());
    assert(!manifest.rootfs_dmg.empty());
    assert(idevice::IpswRestoreManager::manifest_to_json(manifest).find("21G93") != std::string::npos);

    auto upd = idevice::IpswRestoreManager::check_for_update("iPhone15,2", "17.5");
    assert(upd.update_available);
    assert(upd.latest_version == "18.3.1");
    assert(idevice::IpswRestoreManager::update_to_json(upd).find("\"update_available\":true") != std::string::npos);

    auto ctx = std::make_shared<idevice::DriverContext>(idevice::MockUsbTransport::create_demo_transport());
    /* Update on Normal device (id=1), Recovery device (id=2), DFU device (id=3) */
    for (uint32_t dev_id : {1u, 2u, 3u}) {
        int last_pct = -1;
        idevice_status_t st = idevice::IpswRestoreManager::restore_or_update(
            ctx, dev_id, ipsw_path, true, [&](int pct, const std::string&) { last_pct = pct; });
        assert(st == IDEVICE_OK);
        assert(last_pct == 100);
    }

    std::remove(ipsw_path.c_str());
    std::cout << "[PASS] IpswRestoreManager (ZIP BuildManifest, Check Update, Normal/Recovery/DFU Restore)\n";
}

void test_itunes_admin_and_mobilesync() {
    auto ctx = std::make_shared<idevice::DriverContext>(idevice::MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);
    assert(sess != nullptr);

    /* Device Admin: rename, wifi-sync, backup-encrypt, activate */
    assert(idevice::ItunesAdminClient::rename_device(sess, "Alex's CiderBus iPhone") == IDEVICE_OK);
    assert(idevice::ItunesAdminClient::set_wifi_sync(sess, false) == IDEVICE_OK);
    assert(idevice::ItunesAdminClient::set_backup_encryption(sess, true, "secret123") == IDEVICE_OK);
    assert(idevice::ItunesAdminClient::activate_device(sess, true) == IDEVICE_OK);

    idevice::DeviceAdminStatus st{};
    assert(idevice::ItunesAdminClient::get_admin_status(sess, st) == IDEVICE_OK);
    assert(st.device_name == "Alex's CiderBus iPhone");
    assert(st.activation_state == "Activated");
    assert(!st.wifi_sync_enabled);
    assert(st.backup_encrypted);
    assert(idevice::ItunesAdminClient::status_to_json(st).find("Alex's CiderBus iPhone") != std::string::npos);

    /* MobileSync: Contacts (.vcf), Calendars (.ics), Notes (JSON) */
    auto ms = idevice::MobileSyncClient::connect(sess);
    assert(ms != nullptr);

    std::vector<idevice::ContactRecord> contacts;
    assert(ms->fetch_contacts(contacts) == IDEVICE_OK);
    assert(contacts.size() >= 2);
    std::string vcf = idevice::MobileSyncClient::contacts_to_vcard(contacts);
    assert(vcf.find("BEGIN:VCARD") != std::string::npos);
    assert(vcf.find("Ada Lovelace") != std::string::npos);

    std::vector<idevice::CalendarEventRecord> events;
    assert(ms->fetch_calendars(events) == IDEVICE_OK);
    assert(events.size() >= 1);
    std::string ics = idevice::MobileSyncClient::calendars_to_ics(events);
    assert(ics.find("BEGIN:VCALENDAR") != std::string::npos);
    assert(ics.find("BEGIN:VEVENT") != std::string::npos);

    std::vector<idevice::NoteRecord> notes;
    assert(ms->fetch_notes(notes) == IDEVICE_OK);
    assert(notes.size() >= 1);
    std::string njson = idevice::MobileSyncClient::notes_to_json(notes);
    assert(njson.find("CiderBus Sync Checklist") != std::string::npos);

    std::cout << "[PASS] ItunesAdminClient (Rename/WiFiSync/BackupEncrypt/Activate) + MobileSync (.vcf/.ics/Notes)\n";
}

} // namespace

int main() {
    test_media_sync_and_itunesdb();
    test_ipsw_and_restore();
    test_itunes_admin_and_mobilesync();
    std::cout << "ALL v1.4.0 iTunes Parity Tests PASSED!\n";
    return 0;
}
