/**
 * @file media_sync.hpp
 * @brief Clean-room iTunes Media, Ringtones, Books, Playlists & Camera Roll Sync
 *        over Apple File Conduit (com.apple.afc), including iTunesDB (mhbd/mhit)
 *        catalog serialization and storage usage breakdown.
 */

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "afc.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

struct MediaTrackInfo {
    uint32_t    track_id = 0;
    std::string title;
    std::string artist;
    std::string album;
    std::string genre;
    std::string media_type;   /* "Music", "Video", "Podcast", "Ringtone", "Book" */
    std::string remote_path;  /* e.g. "/iTunes_Control/Music/F00/CB0001.m4a" */
    uint64_t    size_bytes  = 0;
    uint32_t    duration_ms = 0;
};

struct MediaPlaylist {
    std::string           name;
    std::vector<uint32_t> track_ids;
};

struct StorageUsageBreakdown {
    uint64_t total_bytes  = 0;
    uint64_t free_bytes   = 0;
    uint64_t audio_bytes  = 0;
    uint64_t photo_bytes  = 0;
    uint64_t apps_bytes   = 0;
    uint64_t books_bytes  = 0;
    uint64_t other_bytes  = 0;
};

using MediaSyncProgressCb = std::function<void(size_t done, size_t total, const std::string& item)>;

class MediaSyncClient {
public:
    static std::unique_ptr<MediaSyncClient> connect(
        std::shared_ptr<MuxSession> session,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    explicit MediaSyncClient(std::unique_ptr<AfcClient> afc);
    ~MediaSyncClient() = default;

    /* Music, Videos & Podcasts */
    idevice_status_t list_tracks(std::vector<MediaTrackInfo>& out_tracks, uint32_t timeout_ms = 8000);
    idevice_status_t sync_track(
        const std::string& local_path,
        const MediaTrackInfo& metadata,
        MediaTrackInfo& out_synced,
        uint32_t timeout_ms = 15000);
    idevice_status_t export_track(uint32_t track_id, const std::string& dest_local_path, uint32_t timeout_ms = 15000);
    idevice_status_t remove_track(uint32_t track_id, uint32_t timeout_ms = 8000);

    /* Playlists */
    idevice_status_t list_playlists(std::vector<MediaPlaylist>& out_playlists, uint32_t timeout_ms = 8000);
    idevice_status_t create_playlist(const std::string& name, const std::vector<uint32_t>& track_ids, uint32_t timeout_ms = 8000);

    /* Ringtones (.m4r) & Books (.epub / .pdf) */
    idevice_status_t sync_ringtone(const std::string& local_m4r_path, const std::string& display_name, uint32_t timeout_ms = 15000);
    idevice_status_t list_ringtones(std::vector<std::string>& out_names, uint32_t timeout_ms = 8000);
    idevice_status_t sync_book(const std::string& local_book_path, uint32_t timeout_ms = 15000);
    idevice_status_t list_books(std::vector<std::string>& out_names, uint32_t timeout_ms = 8000);

    /* Camera Roll Import & Photo Album Sync */
    idevice_status_t import_camera_roll(
        const std::string& dest_dir,
        size_t& out_imported_count,
        MediaSyncProgressCb cb = nullptr,
        uint32_t timeout_ms = 20000);
    idevice_status_t sync_photo_album(
        const std::string& local_photo_path,
        const std::string& album_name,
        uint32_t timeout_ms = 15000);

    /* iTunes-style Storage Capacity Breakdown */
    idevice_status_t get_storage_breakdown(StorageUsageBreakdown& out_usage, uint32_t timeout_ms = 8000);

    /* Clean-room binary iTunesDB (mhbd/mhsd/mhlt/mhit) writer */
    static std::vector<uint8_t> build_itunesdb_binary(
        const std::vector<MediaTrackInfo>& tracks,
        const std::vector<MediaPlaylist>& playlists);

    static std::string tracks_to_json(const std::vector<MediaTrackInfo>& tracks);
    static std::string storage_to_json(const StorageUsageBreakdown& u);

private:
    idevice_status_t load_catalog(
        std::vector<MediaTrackInfo>& tracks,
        std::vector<MediaPlaylist>& playlists,
        uint32_t timeout_ms);
    idevice_status_t save_catalog(
        const std::vector<MediaTrackInfo>& tracks,
        const std::vector<MediaPlaylist>& playlists,
        uint32_t timeout_ms);

    std::unique_ptr<AfcClient> afc_;
};

} // namespace idevice
