/**
 * @file usbmux_usb.hpp
 * @brief USB-level Apple USBMux v1/v2 framing and TCP-over-USB multiplexer.
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "../transport/usb_transport.hpp"

namespace idevice {

namespace mux_wire {

constexpr uint32_t PROTO_VERSION = 0;
constexpr uint32_t PROTO_TCP     = 6;
constexpr uint32_t PROTO_SETUP   = 8;
constexpr uint32_t V2_MAGIC      = 0xFEEDFACEu;

constexpr size_t V1_HEADER_SIZE  = 8;
constexpr size_t V2_HEADER_SIZE  = 16;
constexpr size_t VERSION_SIZE    = 12;
constexpr size_t TCP_HEADER_SIZE = 20;

constexpr uint8_t TCP_FIN  = 0x01;
constexpr uint8_t TCP_SYN  = 0x02;
constexpr uint8_t TCP_RST  = 0x04;
constexpr uint8_t TCP_PSH  = 0x08;
constexpr uint8_t TCP_ACK  = 0x10;

constexpr uint32_t DEFAULT_RX_WINDOW = 131072u; /* 128 KiB */
constexpr size_t   MAX_TCP_PAYLOAD   = 16384u;  /* 16 KiB per USB mux segment */

struct MuxHeader {
    uint32_t protocol = 0;
    uint32_t length   = 0;
    uint32_t magic    = V2_MAGIC;
    uint16_t tx_seq   = 0;
    uint16_t rx_seq   = 0;
};

struct VersionPayload {
    uint32_t major   = 2;
    uint32_t minor   = 0;
    uint32_t padding = 0;
};

struct TcpHeader {
    uint16_t sport = 0;
    uint16_t dport = 0;
    uint32_t seq   = 0;
    uint32_t ack   = 0;
    uint8_t  off   = 0x50; /* 5 * 4 = 20 bytes */
    uint8_t  flags = 0;
    uint16_t win   = 0;    /* Window size >> 8 */
    uint16_t sum   = 0;
    uint16_t urp   = 0;
};

std::vector<uint8_t> encode_v1_packet(uint32_t protocol, std::span<const uint8_t> payload);
std::vector<uint8_t> encode_v2_packet(const MuxHeader& hdr, std::span<const uint8_t> payload);
bool decode_v1_header(std::span<const uint8_t> bytes, MuxHeader& out);
bool decode_v2_header(std::span<const uint8_t> bytes, MuxHeader& out);

std::vector<uint8_t> encode_version_payload(const VersionPayload& v);
bool decode_version_payload(std::span<const uint8_t> bytes, VersionPayload& out);

std::vector<uint8_t> encode_tcp_segment(const TcpHeader& tcp, std::span<const uint8_t> payload);
bool decode_tcp_header(std::span<const uint8_t> bytes, TcpHeader& out);

} // namespace mux_wire

class MuxSession;

/**
 * A single multiplexed TCP-over-USB connection to a service port on an iDevice
 * (e.g., port 62078 for lockdownd).
 */
class MuxConnection : public std::enable_shared_from_this<MuxConnection> {
public:
    enum class State {
        SynSent,
        Established,
        PeerClosed,
        Closed,
        Reset
    };

    MuxConnection(std::weak_ptr<MuxSession> session, uint16_t sport, uint16_t dport);
    ~MuxConnection();

    uint16_t local_port() const noexcept { return sport_; }
    uint16_t remote_port() const noexcept { return dport_; }
    State state() const;

    idevice_status_t send(
        std::span<const uint8_t> data,
        size_t& out_sent,
        uint32_t timeout_ms = 5000);

    idevice_status_t recv(
        std::span<uint8_t> buffer,
        size_t& out_received,
        uint32_t timeout_ms = 5000);

    void close();

private:
    friend class MuxSession;

    idevice_status_t wait_connected(uint32_t timeout_ms);
    void on_tcp_segment(const mux_wire::TcpHeader& hdr, std::span<const uint8_t> payload);
    void on_session_disconnected();

    std::weak_ptr<MuxSession> session_;
    uint16_t sport_ = 0;
    uint16_t dport_ = 0;

    mutable std::mutex mu_;
    std::condition_variable cv_;
    State state_ = State::SynSent;

    uint32_t tx_seq_       = 0;
    uint32_t tx_acked_     = 0;
    uint32_t tx_peer_win_  = mux_wire::DEFAULT_RX_WINDOW;

    uint32_t rx_seq_       = 0;
    uint32_t rx_capacity_  = mux_wire::DEFAULT_RX_WINDOW;
    std::deque<uint8_t> rx_buffer_;
};

class PcapWriter;

/**
 * Manages the USB-level USBMux v1/v2 session for a single connected iDevice.
 */
class MuxSession : public std::enable_shared_from_this<MuxSession> {
public:
    static std::shared_ptr<MuxSession> create(
        std::unique_ptr<UsbDeviceHandle> usb,
        idevice_status_t* out_err = nullptr);

    ~MuxSession();

    MuxSession(const MuxSession&) = delete;
    MuxSession& operator=(const MuxSession&) = delete;

    const DeviceDescriptor& descriptor() const noexcept { return usb_->descriptor(); }
    uint32_t protocol_version() const noexcept { return proto_version_.load(); }
    bool is_alive() const noexcept { return running_.load(); }
    uint32_t setup_packets_received() const noexcept { return setup_packets_received_.load(); }

    void set_pcap_writer(std::shared_ptr<PcapWriter> pcap);

    std::shared_ptr<MuxConnection> connect(
        uint16_t device_port,
        uint32_t timeout_ms = 5000,
        idevice_status_t* out_err = nullptr);

    void shutdown();

private:
    friend class MuxConnection;

    explicit MuxSession(std::unique_ptr<UsbDeviceHandle> usb);

    idevice_status_t start_and_handshake(uint32_t timeout_ms);
    void reader_loop();
    void handle_incoming_packet(std::span<const uint8_t> packet);
    void dispatch_complete_frame(const mux_wire::MuxHeader& hdr, std::span<const uint8_t> payload);

    idevice_status_t send_usb_mux_packet(
        uint32_t protocol,
        std::span<const uint8_t> payload,
        bool force_v1 = false);

    idevice_status_t send_tcp_packet(
        const mux_wire::TcpHeader& tcp,
        std::span<const uint8_t> payload);

    void unregister_connection(uint16_t sport);

    std::unique_ptr<UsbDeviceHandle> usb_;
    std::atomic<bool>     running_{false};
    std::atomic<uint32_t> proto_version_{1};
    std::atomic<uint16_t> usb_tx_seq_{0};
    std::atomic<uint16_t> usb_rx_seq_{0};
    std::atomic<uint32_t> setup_packets_received_{0};

    std::vector<uint8_t>  rx_accum_;

    std::mutex tx_mu_;
    std::mutex pcap_mu_;
    std::shared_ptr<PcapWriter> pcap_;

    std::mutex handshake_mu_;
    std::condition_variable handshake_cv_;
    bool handshake_done_ = false;
    bool handshake_ok_   = false;

    std::mutex conn_mu_;
    uint16_t next_sport_ = 1024;
    std::unordered_map<uint16_t, std::shared_ptr<MuxConnection>> connections_;

    std::thread reader_thread_;
};

} // namespace idevice
