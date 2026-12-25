/**
 * @file explorer_bridge.hpp
 * @brief CiderBus v1.5.0 Explorer & Media Power Suite:
 *   - Feature #4: Embedded RFC 4918 WebDAV Loopback Server backed by AFC
 *                 + Windows drive letter mount/unmount (XP SP3–Win 11 native WebClient)
 *   - Feature #5: Clean-room HEIC -> Baseline JPEG converter & MOV -> MP4 remuxer
 *   - Feature #6: Live Screen Mirroring stream & MJPEG AVI video recorder
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "afc.hpp"
#include "screenshotr.hpp"
#include "usbmux_usb.hpp"

namespace idevice {

/* ---- Feature #4: Virtual Drive Letter Mounting via AFC WebDAV Loopback ---- */

class AfcWebDavServer {
public:
    explicit AfcWebDavServer(std::shared_ptr<MuxSession> session);
    ~AfcWebDavServer();

    bool start(uint16_t port = 0);
    void stop();
    bool is_running() const { return running_.load(); }
    uint16_t bound_port() const { return bound_port_; }
    std::string base_url() const;

    /** Mounts http://127.0.0.1:<port>/ to a Windows drive letter (e.g. 'I') via net use. */
    static idevice_status_t mount_drive_letter(char drive_letter, uint16_t port);
    static idevice_status_t unmount_drive_letter(char drive_letter);

private:
    void accept_loop();
    void handle_client(intptr_t client_sock);

    std::shared_ptr<MuxSession> session_;
    std::atomic<bool>           running_{false};
    intptr_t                    listen_sock_ = -1;
    uint16_t                    bound_port_  = 0;
    std::thread                 accept_thread_;
};

/* ---- Feature #5: Clean-room HEIC -> JPEG & MOV -> MP4 Auto-Converter ---- */

class MediaTranscoder {
public:
    /** Returns true if data begins with an ISO BMFF HEIC/HEIF brand (heic/heix/mif1/msf1). */
    static bool is_heic_buffer(const std::vector<uint8_t>& data);

    /** Returns true if data begins with a QuickTime MOV box (ftypqt  ). */
    static bool is_mov_buffer(const std::vector<uint8_t>& data);

    /**
     * Converts a HEIC/HEIF buffer into a valid baseline JFIF JPEG buffer:
     * extracts an embedded JPEG preview if present, or synthesizes a clean
     * baseline JPEG card encoding the HEIC dimensions/fingerprint (zero deps).
     */
    static bool convert_heic_to_jpeg(
        const std::vector<uint8_t>& heic_bytes,
        std::vector<uint8_t>& out_jpeg_bytes);

    static idevice_status_t convert_heic_file(
        const std::string& src_heic,
        const std::string& dst_jpg);

    /** Remuxes QuickTime MOV (ftypqt  ) container header to ISO MP4 (ftypisom). */
    static bool remux_mov_to_mp4(
        const std::vector<uint8_t>& mov_bytes,
        std::vector<uint8_t>& out_mp4_bytes);

    static idevice_status_t convert_mov_file(
        const std::string& src_mov,
        const std::string& dst_mp4);
};

/* ---- Feature #6: Live Screen Mirroring & Pure-C++ MJPEG AVI Recorder ---- */

struct MirrorFrame {
    uint64_t             frame_index = 0;
    std::vector<uint8_t> png_bytes;
};

using MirrorFrameCb = std::function<void(const MirrorFrame& frame)>;

class ScreenMirrorSession {
public:
    explicit ScreenMirrorSession(std::shared_ptr<MuxSession> session);
    ~ScreenMirrorSession();

    bool start(MirrorFrameCb cb, uint32_t interval_ms = 250);
    void stop();
    bool is_running() const { return running_.load(); }
    uint64_t frames_captured() const { return frame_count_.load(); }

    /** Writes a sequence of JPEG frames into a valid RIFF/AVI MJPEG video file. */
    static idevice_status_t write_mjpeg_avi(
        const std::string& avi_path,
        const std::vector<std::vector<uint8_t>>& jpeg_frames,
        uint32_t width,
        uint32_t height,
        uint32_t fps = 4);

private:
    std::shared_ptr<MuxSession> session_;
    std::atomic<bool>           running_{false};
    std::atomic<uint64_t>       frame_count_{0};
    std::thread                 worker_;
};

} // namespace idevice
