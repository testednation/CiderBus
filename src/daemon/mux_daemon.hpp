/**
 * @file mux_daemon.hpp
 * @brief Local usbmuxd-compatible TCP server with real-time Hotplug Listen
 *        streaming and optional Wireshark .pcap USBMux packet capture.
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "hotplug.hpp"
#include "../protocol/pcap_writer.hpp"
#include "../protocol/usbmux_usb.hpp"

namespace idevice {

namespace usbmuxd_proto {

/* Little-endian local usbmuxd socket header (16 bytes) */
constexpr uint32_t HEADER_SIZE        = 16;
constexpr uint32_t VERSION_BINARY     = 0;
constexpr uint32_t VERSION_PLIST      = 1;

constexpr uint32_t MSG_RESULT         = 1;
constexpr uint32_t MSG_CONNECT        = 2;
constexpr uint32_t MSG_LISTEN         = 3;
constexpr uint32_t MSG_DEVICE_ADD     = 4;
constexpr uint32_t MSG_DEVICE_REMOVE  = 5;
constexpr uint32_t MSG_PLIST          = 8;

constexpr uint32_t RESULT_OK          = 0;
constexpr uint32_t RESULT_BADCOMMAND  = 1;
constexpr uint32_t RESULT_BADDEV      = 2;
constexpr uint32_t RESULT_CONNREFUSED = 3;
constexpr uint32_t RESULT_BADVERSION  = 6;

struct PacketHeader {
    uint32_t length  = 0;
    uint32_t version = 0;
    uint32_t message = 0;
    uint32_t tag     = 0;
};

} // namespace usbmuxd_proto

/**
 * Multi-device USBMux daemon exposing the standard Apple Mobile Device Service
 * local TCP listener (default 127.0.0.1:27015) or POSIX Unix domain socket
 * (default /var/run/usbmuxd), live Hotplug Listen event streaming, and optional
 * Wireshark .pcap logging.
 */
class MuxDaemon {
public:
    explicit MuxDaemon(std::shared_ptr<DriverContext> ctx);
    ~MuxDaemon();

    MuxDaemon(const MuxDaemon&) = delete;
    MuxDaemon& operator=(const MuxDaemon&) = delete;

    /** Enables Wireshark-compatible .pcap logging for all USBMux TCP traffic. */
    bool enable_pcap(const std::string& pcap_path);
    void disable_pcap();

    /** Optional directory on disk for persisting pairing records (<PairRecordID>.plist). */
    void set_pair_store_dir(const std::string& dir_path);

    /**
     * Starts listening on loopback TCP (host_port == 0 picks an ephemeral port).
     * Returns true on success; bound_port() returns the actual listening port.
     */
    bool start_tcp(uint16_t host_port = 27015);

    /**
     * Starts listening on a POSIX Unix domain socket (e.g. /var/run/usbmuxd).
     * Returns false on Windows.
     */
    bool start_unix(const std::string& socket_path = "/var/run/usbmuxd");

    void stop();

    uint16_t bound_port() const noexcept { return bound_port_.load(); }
    const std::string& unix_socket_path() const noexcept { return unix_socket_path_; }
    bool is_running() const noexcept { return running_.load(); }
    size_t active_worker_count() const;

    /** Refreshes active USB sessions against transport->enumerate(). */
    void scan_devices();

private:
    struct ListenerClient {
        int  fd = -1;
        bool plist_mode = true;
    };

    void start_accept_and_hotplug();
    void accept_loop();
    void handle_client(int client_fd);
    void handle_listen_client(int client_fd, bool plist_mode);
    void broadcast_attached(const DeviceDescriptor& d);
    void broadcast_detached(uint32_t device_id);
    void bridge_connection(int client_fd, std::shared_ptr<MuxConnection> usb_conn);

    std::shared_ptr<MuxSession> get_or_open_session(uint32_t device_id);
    std::string build_list_devices_plist();
    static std::string build_attached_plist(const DeviceDescriptor& d);
    static std::string build_detached_plist(uint32_t device_id);

    bool read_pair_record(const std::string& pair_id, std::vector<uint8_t>& out_data);
    bool save_pair_record(const std::string& pair_id, const std::vector<uint8_t>& data);
    bool delete_pair_record(const std::string& pair_id);

    std::shared_ptr<DriverContext> ctx_;
    std::unique_ptr<HotplugMonitor> hotplug_;
    std::shared_ptr<PcapWriter> pcap_;
    std::mutex pcap_mu_;

    std::atomic<bool>     running_{false};
    std::atomic<uint16_t> bound_port_{0};
    std::string           unix_socket_path_;
    int                   listen_fd_ = -1;

    std::thread accept_thread_;

    std::mutex sessions_mu_;
    std::unordered_map<uint32_t, std::shared_ptr<MuxSession>> sessions_;

    std::mutex listeners_mu_;
    std::vector<ListenerClient> listeners_;

    std::mutex pair_mu_;
    std::string pair_store_dir_;
    std::unordered_map<std::string, std::vector<uint8_t>> pair_records_;

    mutable std::mutex      workers_mu_;
    std::condition_variable workers_cv_;
    size_t                  active_workers_ = 0;
    std::unordered_set<int> active_fds_;
};

} // namespace idevice
