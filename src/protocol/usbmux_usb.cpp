/**
 * @file usbmux_usb.cpp
 * @brief USB-level Apple USBMux v1/v2 framing and TCP-over-USB state machine.
 */

#include "usbmux_usb.hpp"
#include "pcap_writer.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace idevice {

namespace mux_wire {

namespace {

inline void write_be16(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[1] = static_cast<uint8_t>(v & 0xFFu);
}

inline void write_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline uint16_t read_be16(const uint8_t* src) {
    return static_cast<uint16_t>((static_cast<uint16_t>(src[0]) << 8) | src[1]);
}

inline uint32_t read_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8)  |
           static_cast<uint32_t>(src[3]);
}

} // namespace

std::vector<uint8_t> encode_v1_packet(uint32_t protocol, std::span<const uint8_t> payload) {
    const uint32_t total = static_cast<uint32_t>(V1_HEADER_SIZE + payload.size());
    std::vector<uint8_t> out(total);
    write_be32(out.data() + 0, protocol);
    write_be32(out.data() + 4, total);
    if (!payload.empty()) {
        std::memcpy(out.data() + V1_HEADER_SIZE, payload.data(), payload.size());
    }
    return out;
}

std::vector<uint8_t> encode_v2_packet(const MuxHeader& hdr, std::span<const uint8_t> payload) {
    const uint32_t total = static_cast<uint32_t>(V2_HEADER_SIZE + payload.size());
    std::vector<uint8_t> out(total);
    write_be32(out.data() + 0,  hdr.protocol);
    write_be32(out.data() + 4,  total);
    write_be32(out.data() + 8,  hdr.magic);
    write_be16(out.data() + 12, hdr.tx_seq);
    write_be16(out.data() + 14, hdr.rx_seq);
    if (!payload.empty()) {
        std::memcpy(out.data() + V2_HEADER_SIZE, payload.data(), payload.size());
    }
    return out;
}

bool decode_v1_header(std::span<const uint8_t> bytes, MuxHeader& out) {
    if (bytes.size() < V1_HEADER_SIZE) return false;
    out.protocol = read_be32(bytes.data() + 0);
    out.length   = read_be32(bytes.data() + 4);
    out.magic    = 0;
    out.tx_seq   = 0;
    out.rx_seq   = 0;
    return out.length >= V1_HEADER_SIZE && out.length <= bytes.size();
}

bool decode_v2_header(std::span<const uint8_t> bytes, MuxHeader& out) {
    if (bytes.size() < V2_HEADER_SIZE) return false;
    out.protocol = read_be32(bytes.data() + 0);
    out.length   = read_be32(bytes.data() + 4);
    out.magic    = read_be32(bytes.data() + 8);
    out.tx_seq   = read_be16(bytes.data() + 12);
    out.rx_seq   = read_be16(bytes.data() + 14);
    return out.magic == V2_MAGIC && out.length >= V2_HEADER_SIZE && out.length <= bytes.size();
}

std::vector<uint8_t> encode_version_payload(const VersionPayload& v) {
    std::vector<uint8_t> out(VERSION_SIZE);
    write_be32(out.data() + 0, v.major);
    write_be32(out.data() + 4, v.minor);
    write_be32(out.data() + 8, v.padding);
    return out;
}

bool decode_version_payload(std::span<const uint8_t> bytes, VersionPayload& out) {
    if (bytes.size() < VERSION_SIZE) return false;
    out.major   = read_be32(bytes.data() + 0);
    out.minor   = read_be32(bytes.data() + 4);
    out.padding = read_be32(bytes.data() + 8);
    return true;
}

std::vector<uint8_t> encode_tcp_segment(const TcpHeader& tcp, std::span<const uint8_t> payload) {
    std::vector<uint8_t> out(TCP_HEADER_SIZE + payload.size());
    write_be16(out.data() + 0,  tcp.sport);
    write_be16(out.data() + 2,  tcp.dport);
    write_be32(out.data() + 4,  tcp.seq);
    write_be32(out.data() + 8,  tcp.ack);
    out[12] = tcp.off;
    out[13] = tcp.flags;
    write_be16(out.data() + 14, tcp.win);
    write_be16(out.data() + 16, tcp.sum);
    write_be16(out.data() + 18, tcp.urp);
    if (!payload.empty()) {
        std::memcpy(out.data() + TCP_HEADER_SIZE, payload.data(), payload.size());
    }
    return out;
}

bool decode_tcp_header(std::span<const uint8_t> bytes, TcpHeader& out) {
    if (bytes.size() < TCP_HEADER_SIZE) return false;
    out.sport = read_be16(bytes.data() + 0);
    out.dport = read_be16(bytes.data() + 2);
    out.seq   = read_be32(bytes.data() + 4);
    out.ack   = read_be32(bytes.data() + 8);
    out.off   = bytes[12];
    out.flags = bytes[13];
    out.win   = read_be16(bytes.data() + 14);
    out.sum   = read_be16(bytes.data() + 16);
    out.urp   = read_be16(bytes.data() + 18);
    return true;
}

} // namespace mux_wire

/* ========================================================================= */
/* MuxConnection                                                             */
/* ========================================================================= */

MuxConnection::MuxConnection(
    std::weak_ptr<MuxSession> session,
    uint16_t sport,
    uint16_t dport)
    : session_(std::move(session)), sport_(sport), dport_(dport) {}

MuxConnection::~MuxConnection() {
    close();
}

MuxConnection::State MuxConnection::state() const {
    std::lock_guard<std::mutex> lk(mu_);
    return state_;
}

idevice_status_t MuxConnection::wait_connected(uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lk(mu_);
    auto pred = [&] { return state_ != State::SynSent; };
    if (!cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), pred)) {
        state_ = State::Closed;
        return IDEVICE_ERR_TIMEOUT;
    }
    if (state_ == State::Established) return IDEVICE_OK;
    if (state_ == State::Reset)       return IDEVICE_ERR_CONN_REFUSED;
    return IDEVICE_ERR_CLOSED;
}

idevice_status_t MuxConnection::send(
    std::span<const uint8_t> data,
    size_t& out_sent,
    uint32_t timeout_ms)
{
    out_sent = 0;
    if (data.empty()) return IDEVICE_OK;

    auto sess = session_.lock();
    if (!sess || !sess->is_alive()) return IDEVICE_ERR_CLOSED;

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    while (out_sent < data.size()) {
        mux_wire::TcpHeader hdr{};
        size_t chunk_len = 0;

        {
            std::unique_lock<std::mutex> lk(mu_);
            auto can_send = [&] {
                if (state_ != State::Established && state_ != State::PeerClosed) return true;
                int32_t in_flight = static_cast<int32_t>(tx_seq_ - tx_acked_);
                return in_flight < static_cast<int32_t>(tx_peer_win_);
            };
            if (!cv_.wait_until(lk, deadline, can_send)) {
                return out_sent > 0 ? IDEVICE_OK : IDEVICE_ERR_TIMEOUT;
            }
            if (state_ == State::Reset)  return IDEVICE_ERR_CONN_RESET;
            if (state_ == State::Closed) return IDEVICE_ERR_CLOSED;

            int32_t in_flight = static_cast<int32_t>(tx_seq_ - tx_acked_);
            uint32_t inflight_u = (in_flight > 0) ? static_cast<uint32_t>(in_flight) : 0u;
            uint32_t avail = (tx_peer_win_ > inflight_u) ? (tx_peer_win_ - inflight_u) : 0u;
            if (avail == 0) continue;

            chunk_len = std::min({
                data.size() - out_sent,
                static_cast<size_t>(avail),
                mux_wire::MAX_TCP_PAYLOAD
            });

            uint32_t rx_free = (rx_capacity_ > rx_buffer_.size())
                ? static_cast<uint32_t>(rx_capacity_ - rx_buffer_.size())
                : 0u;

            hdr.sport = sport_;
            hdr.dport = dport_;
            hdr.seq   = tx_seq_;
            hdr.ack   = rx_seq_;
            hdr.flags = mux_wire::TCP_ACK | mux_wire::TCP_PSH;
            hdr.win   = static_cast<uint16_t>(std::min<uint32_t>(rx_free >> 8, 0xFFFFu));

            tx_seq_ += static_cast<uint32_t>(chunk_len);
        }

        auto slice = data.subspan(out_sent, chunk_len);
        idevice_status_t st = sess->send_tcp_packet(hdr, slice);
        if (st != IDEVICE_OK) {
            return st;
        }
        out_sent += chunk_len;
    }

    return IDEVICE_OK;
}

idevice_status_t MuxConnection::recv(
    std::span<uint8_t> buffer,
    size_t& out_received,
    uint32_t timeout_ms)
{
    out_received = 0;
    if (buffer.empty()) return IDEVICE_OK;

    bool send_win_update = false;
    mux_wire::TcpHeader ack_hdr{};

    {
        std::unique_lock<std::mutex> lk(mu_);
        auto ready = [&] {
            return !rx_buffer_.empty() ||
                   state_ == State::PeerClosed ||
                   state_ == State::Closed ||
                   state_ == State::Reset;
        };

        if (!cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), ready)) {
            return IDEVICE_ERR_TIMEOUT;
        }

        if (!rx_buffer_.empty()) {
            const size_t n = std::min(buffer.size(), rx_buffer_.size());
            for (size_t i = 0; i < n; ++i) {
                buffer[i] = rx_buffer_.front();
                rx_buffer_.pop_front();
            }
            out_received = n;

            if (state_ == State::Established) {
                uint32_t rx_free = (rx_capacity_ > rx_buffer_.size())
                    ? static_cast<uint32_t>(rx_capacity_ - rx_buffer_.size())
                    : 0u;
                ack_hdr.sport = sport_;
                ack_hdr.dport = dport_;
                ack_hdr.seq   = tx_seq_;
                ack_hdr.ack   = rx_seq_;
                ack_hdr.flags = mux_wire::TCP_ACK;
                ack_hdr.win   = static_cast<uint16_t>(std::min<uint32_t>(rx_free >> 8, 0xFFFFu));
                send_win_update = true;
            }
        } else {
            if (state_ == State::Reset) return IDEVICE_ERR_CONN_RESET;
            return IDEVICE_ERR_CLOSED;
        }
    }

    if (send_win_update) {
        if (auto sess = session_.lock()) {
            sess->send_tcp_packet(ack_hdr, {});
        }
    }

    return IDEVICE_OK;
}

void MuxConnection::close() {
    bool send_fin = false;
    mux_wire::TcpHeader fin_hdr{};

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ == State::Closed || state_ == State::Reset) {
            return;
        }
        if (state_ == State::Established || state_ == State::PeerClosed) {
            fin_hdr.sport = sport_;
            fin_hdr.dport = dport_;
            fin_hdr.seq   = tx_seq_++;
            fin_hdr.ack   = rx_seq_;
            fin_hdr.flags = mux_wire::TCP_FIN | mux_wire::TCP_ACK;
            fin_hdr.win   = 0;
            send_fin = true;
        }
        state_ = State::Closed;
    }
    cv_.notify_all();

    if (auto sess = session_.lock()) {
        if (send_fin && sess->is_alive()) {
            sess->send_tcp_packet(fin_hdr, {});
        }
        sess->unregister_connection(sport_);
    }
}

void MuxConnection::on_tcp_segment(
    const mux_wire::TcpHeader& hdr,
    std::span<const uint8_t> payload)
{
    bool send_ack = false;
    mux_wire::TcpHeader ack_hdr{};

    {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ == State::Closed) {
            return;
        }

        if (hdr.flags & mux_wire::TCP_RST) {
            state_ = State::Reset;
            cv_.notify_all();
            return;
        }

        /* Update peer's receive window (scaled by 256 as in Apple usbmux) */
        tx_peer_win_ = static_cast<uint32_t>(hdr.win) << 8;
        if (tx_peer_win_ == 0 && !(hdr.flags & mux_wire::TCP_RST)) {
            tx_peer_win_ = 256u;
        }
        if (hdr.flags & mux_wire::TCP_ACK) {
            tx_acked_ = hdr.ack;
        }

        if (state_ == State::SynSent) {
            if ((hdr.flags & (mux_wire::TCP_SYN | mux_wire::TCP_ACK)) ==
                (mux_wire::TCP_SYN | mux_wire::TCP_ACK)) {
                rx_seq_ = hdr.seq + 1;
                state_  = State::Established;

                ack_hdr.sport = sport_;
                ack_hdr.dport = dport_;
                ack_hdr.seq   = tx_seq_;
                ack_hdr.ack   = rx_seq_;
                ack_hdr.flags = mux_wire::TCP_ACK;
                ack_hdr.win   = static_cast<uint16_t>(rx_capacity_ >> 8);
                send_ack = true;
            }
            cv_.notify_all();
        } else if (state_ == State::Established || state_ == State::PeerClosed) {
            if (!payload.empty()) {
                for (uint8_t b : payload) {
                    rx_buffer_.push_back(b);
                }
                rx_seq_ += static_cast<uint32_t>(payload.size());
                send_ack = true;
            }
            if (hdr.flags & mux_wire::TCP_FIN) {
                rx_seq_ += 1;
                state_ = State::PeerClosed;
                send_ack = true;
            }
            if (send_ack) {
                uint32_t rx_free = (rx_capacity_ > rx_buffer_.size())
                    ? static_cast<uint32_t>(rx_capacity_ - rx_buffer_.size())
                    : 0u;
                ack_hdr.sport = sport_;
                ack_hdr.dport = dport_;
                ack_hdr.seq   = tx_seq_;
                ack_hdr.ack   = rx_seq_;
                ack_hdr.flags = mux_wire::TCP_ACK;
                ack_hdr.win   = static_cast<uint16_t>(std::min<uint32_t>(rx_free >> 8, 0xFFFFu));
            }
            cv_.notify_all();
        }
    }

    if (send_ack) {
        if (auto sess = session_.lock()) {
            sess->send_tcp_packet(ack_hdr, {});
        }
    }
}

void MuxConnection::on_session_disconnected() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (state_ != State::Closed) {
            state_ = State::Reset;
        }
    }
    cv_.notify_all();
}

/* ========================================================================= */
/* MuxSession                                                                */
/* ========================================================================= */

MuxSession::MuxSession(std::unique_ptr<UsbDeviceHandle> usb)
    : usb_(std::move(usb)) {}

MuxSession::~MuxSession() {
    shutdown();
}

std::shared_ptr<MuxSession> MuxSession::create(
    std::unique_ptr<UsbDeviceHandle> usb,
    idevice_status_t* out_err)
{
    auto set_err = [&](idevice_status_t s) {
        if (out_err) *out_err = s;
    };

    if (!usb) {
        set_err(IDEVICE_ERR_INVALID_ARG);
        return nullptr;
    }

    auto sess = std::shared_ptr<MuxSession>(new MuxSession(std::move(usb)));
    idevice_status_t st = sess->start_and_handshake(3000);
    if (st != IDEVICE_OK) {
        sess->shutdown();
        set_err(st);
        return nullptr;
    }

    set_err(IDEVICE_OK);
    return sess;
}

idevice_status_t MuxSession::start_and_handshake(uint32_t timeout_ms) {
    running_.store(true);
    reader_thread_ = std::thread(&MuxSession::reader_loop, this);

    /* Send USBMux v1 VERSION request proposing major=2, minor=0 */
    mux_wire::VersionPayload vp{};
    vp.major   = 2;
    vp.minor   = 0;
    vp.padding = 0;

    auto payload = mux_wire::encode_version_payload(vp);
    idevice_status_t st = send_usb_mux_packet(mux_wire::PROTO_VERSION, payload, true);
    if (st != IDEVICE_OK) {
        return st;
    }

    std::unique_lock<std::mutex> lk(handshake_mu_);
    if (!handshake_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                                [&] { return handshake_done_; })) {
        return IDEVICE_ERR_TIMEOUT;
    }

    return handshake_ok_ ? IDEVICE_OK : IDEVICE_ERR_PROTOCOL;
}

void MuxSession::shutdown() {
    bool expected = true;
    if (running_.compare_exchange_strong(expected, false)) {
        if (usb_) {
            usb_->close();
        }
        if (reader_thread_.joinable()) {
            reader_thread_.join();
        }

        std::vector<std::shared_ptr<MuxConnection>> conns;
        {
            std::lock_guard<std::mutex> lk(conn_mu_);
            for (auto& [port, c] : connections_) {
                conns.push_back(c);
            }
            connections_.clear();
        }
        for (auto& c : conns) {
            c->on_session_disconnected();
        }
    }
}

std::shared_ptr<MuxConnection> MuxSession::connect(
    uint16_t device_port,
    uint32_t timeout_ms,
    idevice_status_t* out_err)
{
    auto set_err = [&](idevice_status_t s) {
        if (out_err) *out_err = s;
    };

    if (!running_.load()) {
        set_err(IDEVICE_ERR_CLOSED);
        return nullptr;
    }

    uint16_t sport = 0;
    std::shared_ptr<MuxConnection> conn;

    {
        std::lock_guard<std::mutex> lk(conn_mu_);
        for (uint32_t tries = 0; tries < 60000; ++tries) {
            uint16_t candidate = next_sport_++;
            if (next_sport_ < 1024) next_sport_ = 1024;
            if (!connections_.contains(candidate)) {
                sport = candidate;
                break;
            }
        }
        if (sport == 0) {
            set_err(IDEVICE_ERR_BUSY);
            return nullptr;
        }
        conn = std::make_shared<MuxConnection>(weak_from_this(), sport, device_port);
        connections_[sport] = conn;
    }

    /* Send initial TCP SYN (seq=0; SYN consumes 1 seq number) */
    mux_wire::TcpHeader syn{};
    syn.sport = sport;
    syn.dport = device_port;
    syn.seq   = 0;
    syn.ack   = 0;
    syn.flags = mux_wire::TCP_SYN;
    syn.win   = static_cast<uint16_t>(mux_wire::DEFAULT_RX_WINDOW >> 8);
    conn->tx_seq_ = 1;

    idevice_status_t st = send_tcp_packet(syn, {});
    if (st != IDEVICE_OK) {
        unregister_connection(sport);
        set_err(st);
        return nullptr;
    }

    st = conn->wait_connected(timeout_ms);
    if (st != IDEVICE_OK) {
        unregister_connection(sport);
        set_err(st);
        return nullptr;
    }

    set_err(IDEVICE_OK);
    return conn;
}

void MuxSession::unregister_connection(uint16_t sport) {
    std::lock_guard<std::mutex> lk(conn_mu_);
    connections_.erase(sport);
}

idevice_status_t MuxSession::send_usb_mux_packet(
    uint32_t protocol,
    std::span<const uint8_t> payload,
    bool force_v1)
{
    std::lock_guard<std::mutex> lk(tx_mu_);
    if (!usb_ || !running_.load()) return IDEVICE_ERR_CLOSED;

    std::vector<uint8_t> wire;
    if (force_v1 || proto_version_.load() == 1) {
        wire = mux_wire::encode_v1_packet(protocol, payload);
    } else {
        mux_wire::MuxHeader hdr{};
        hdr.protocol = protocol;
        hdr.magic    = mux_wire::V2_MAGIC;
        hdr.tx_seq   = usb_tx_seq_.fetch_add(1);
        hdr.rx_seq   = usb_rx_seq_.load();
        wire = mux_wire::encode_v2_packet(hdr, payload);
    }

    size_t sent = 0;
    return usb_->bulk_write(wire, sent, 5000, true);
}

void MuxSession::set_pcap_writer(std::shared_ptr<PcapWriter> pcap) {
    std::lock_guard<std::mutex> lk(pcap_mu_);
    pcap_ = std::move(pcap);
}

idevice_status_t MuxSession::send_tcp_packet(
    const mux_wire::TcpHeader& tcp,
    std::span<const uint8_t> payload)
{
    auto seg = mux_wire::encode_tcp_segment(tcp, payload);
    {
        std::lock_guard<std::mutex> lk(pcap_mu_);
        if (pcap_) pcap_->write_tcp_segment(true, seg);
    }
    return send_usb_mux_packet(mux_wire::PROTO_TCP, seg, false);
}

void MuxSession::reader_loop() {
    std::vector<uint8_t> read_buf(65536);

    while (running_.load()) {
        size_t got = 0;
        idevice_status_t st = usb_->bulk_read(read_buf, got, 250);
        if (st == IDEVICE_ERR_TIMEOUT) {
            continue;
        }
        if (st != IDEVICE_OK) {
            if (running_.load()) {
                running_.store(false);
                {
                    std::lock_guard<std::mutex> lk(handshake_mu_);
                    handshake_done_ = true;
                    handshake_ok_   = false;
                }
                handshake_cv_.notify_all();
            }
            break;
        }
        if (got == 0) continue;

        handle_incoming_packet(std::span<const uint8_t>(read_buf.data(), got));
    }
}

void MuxSession::handle_incoming_packet(std::span<const uint8_t> packet) {
    /*
     * Append incoming bulk transfer bytes into rx_accum_ so USBMux frames
     * split across multiple USB bulk transfers (or multiple frames coalesced
     * into one bulk transfer) are reassembled cleanly without data loss.
     */
    rx_accum_.insert(rx_accum_.end(), packet.begin(), packet.end());

    while (rx_accum_.size() >= mux_wire::V1_HEADER_SIZE) {
        const uint8_t* p = rx_accum_.data();
        const uint32_t proto = (static_cast<uint32_t>(p[0]) << 24) |
                               (static_cast<uint32_t>(p[1]) << 16) |
                               (static_cast<uint32_t>(p[2]) << 8)  |
                               static_cast<uint32_t>(p[3]);
        const uint32_t total_len = (static_cast<uint32_t>(p[4]) << 24) |
                                   (static_cast<uint32_t>(p[5]) << 16) |
                                   (static_cast<uint32_t>(p[6]) << 8)  |
                                   static_cast<uint32_t>(p[7]);

        bool use_v2 = false;
        size_t hdr_len = mux_wire::V1_HEADER_SIZE;

        if (proto_version_.load() == 2) {
            if (rx_accum_.size() < mux_wire::V2_HEADER_SIZE) {
                /* Wait for rest of 16-byte v2 header unless clearly a v1 VERSION packet */
                if (proto != mux_wire::PROTO_VERSION) {
                    break;
                }
            } else {
                const uint32_t magic = (static_cast<uint32_t>(p[8]) << 24)  |
                                       (static_cast<uint32_t>(p[9]) << 16)  |
                                       (static_cast<uint32_t>(p[10]) << 8)  |
                                       static_cast<uint32_t>(p[11]);
                if (magic == mux_wire::V2_MAGIC) {
                    use_v2 = true;
                    hdr_len = mux_wire::V2_HEADER_SIZE;
                }
            }
        }

        /* Validate frame length to guard against corrupt bus data */
        if (total_len < hdr_len || total_len > 1024u * 1024u) {
            rx_accum_.clear();
            break;
        }

        /* Partial frame: keep in rx_accum_ and await next bulk_read */
        if (rx_accum_.size() < total_len) {
            break;
        }

        mux_wire::MuxHeader hdr{};
        bool decoded = use_v2
            ? mux_wire::decode_v2_header(std::span<const uint8_t>(rx_accum_.data(), total_len), hdr)
            : mux_wire::decode_v1_header(std::span<const uint8_t>(rx_accum_.data(), total_len), hdr);

        if (decoded) {
            if (use_v2) {
                usb_rx_seq_.store(hdr.tx_seq);
            }
            auto payload = std::span<const uint8_t>(rx_accum_.data() + hdr_len, total_len - hdr_len);
            dispatch_complete_frame(hdr, payload);
        }

        rx_accum_.erase(rx_accum_.begin(), rx_accum_.begin() + static_cast<ptrdiff_t>(total_len));
    }
}

void MuxSession::dispatch_complete_frame(
    const mux_wire::MuxHeader& hdr,
    std::span<const uint8_t> payload)
{
    if (hdr.protocol == mux_wire::PROTO_VERSION) {
        mux_wire::VersionPayload vp{};
        if (mux_wire::decode_version_payload(payload, vp)) {
            if (vp.major == 2 || vp.major == 1) {
                proto_version_.store(vp.major);
                {
                    std::lock_guard<std::mutex> lk(handshake_mu_);
                    handshake_done_ = true;
                    handshake_ok_   = true;
                }
                handshake_cv_.notify_all();
            } else {
                {
                    std::lock_guard<std::mutex> lk(handshake_mu_);
                    handshake_done_ = true;
                    handshake_ok_   = false;
                }
                handshake_cv_.notify_all();
            }
        }
    } else if (hdr.protocol == mux_wire::PROTO_SETUP) {
        /*
         * iOS 13+ may send USBMux v2 PROTO_SETUP (8) plist frames (e.g.
         * device setup / link properties). Track receipt cleanly so sequence
         * counters stay synchronized and subsequent TCP frames never stall.
         */
        setup_packets_received_.fetch_add(1);
    } else if (hdr.protocol == mux_wire::PROTO_TCP) {
        {
            std::lock_guard<std::mutex> lk(pcap_mu_);
            if (pcap_) pcap_->write_tcp_segment(false, payload);
        }
        mux_wire::TcpHeader tcp{};
        if (mux_wire::decode_tcp_header(payload, tcp)) {
            const size_t tcp_hdr_bytes = static_cast<size_t>((tcp.off >> 4) & 0x0Fu) * 4u;
            if (tcp_hdr_bytes >= mux_wire::TCP_HEADER_SIZE && tcp_hdr_bytes <= payload.size()) {
                auto tcp_data = payload.subspan(tcp_hdr_bytes);
                std::shared_ptr<MuxConnection> conn;
                {
                    std::lock_guard<std::mutex> lk(conn_mu_);
                    auto it = connections_.find(tcp.dport);
                    if (it != connections_.end()) {
                        conn = it->second;
                    }
                }
                if (conn) {
                    conn->on_tcp_segment(tcp, tcp_data);
                } else if (!(tcp.flags & mux_wire::TCP_RST)) {
                    /* Unsolicited segment for unknown port: reply RST */
                    mux_wire::TcpHeader rst{};
                    rst.sport = tcp.dport;
                    rst.dport = tcp.sport;
                    rst.seq   = tcp.ack;
                    rst.ack   = tcp.seq + static_cast<uint32_t>(tcp_data.size());
                    rst.flags = mux_wire::TCP_RST | mux_wire::TCP_ACK;
                    send_tcp_packet(rst, {});
                }
            }
        }
    }
}

} // namespace idevice
