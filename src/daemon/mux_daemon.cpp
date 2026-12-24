/**
 * @file mux_daemon.cpp
 * @brief Local usbmuxd-compatible TCP server with live Hotplug Listen
 *        streaming (binary + XML plist) and Wireshark .pcap capture.
 */

#include "mux_daemon.hpp"
#include "../protocol/plist.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
using socklen_t = int;
#define CLOSE_SOCKET closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#define CLOSE_SOCKET ::close
#endif

namespace idevice {

namespace {

inline void write_le16(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void write_le32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline uint32_t read_le32(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

inline uint16_t read_be16(const uint8_t* src) {
    return static_cast<uint16_t>((static_cast<uint16_t>(src[0]) << 8) | src[1]);
}

bool recv_exact(int fd, uint8_t* buf, size_t len, const std::atomic<bool>& running) {
    size_t got = 0;
    while (got < len && running.load()) {
#ifdef _WIN32
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(static_cast<SOCKET>(fd), &rfds);
        timeval tv{0, 200000};
        int prc = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (prc == 0) continue;
        if (prc < 0) return false;
#else
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        int prc = ::poll(&pfd, 1, 200);
        if (prc == 0) continue;
        if (prc < 0) return false;
#endif
        auto rc = ::recv(fd, reinterpret_cast<char*>(buf + got),
                         static_cast<int>(len - got), 0);
        if (rc <= 0) return false;
        got += static_cast<size_t>(rc);
    }
    return got == len;
}

bool send_all(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        auto rc = ::send(fd, reinterpret_cast<const char*>(buf + sent),
                         static_cast<int>(len - sent), 0);
        if (rc <= 0) return false;
        sent += static_cast<size_t>(rc);
    }
    return true;
}

bool send_binary_result(int fd, uint32_t tag, uint32_t result_code) {
    uint8_t pkt[20];
    write_le32(pkt + 0,  sizeof(pkt));
    write_le32(pkt + 4,  usbmuxd_proto::VERSION_BINARY);
    write_le32(pkt + 8,  usbmuxd_proto::MSG_RESULT);
    write_le32(pkt + 12, tag);
    write_le32(pkt + 16, result_code);
    return send_all(fd, pkt, sizeof(pkt));
}

bool send_binary_device_add(int fd, const DeviceDescriptor& d) {
    /* Standard usbmuxd binary device_record: 16 hdr + 264 body = 280 bytes */
    uint8_t pkt[280] = {};
    write_le32(pkt + 0,  sizeof(pkt));
    write_le32(pkt + 4,  usbmuxd_proto::VERSION_BINARY);
    write_le32(pkt + 8,  usbmuxd_proto::MSG_DEVICE_ADD);
    write_le32(pkt + 12, 0);
    write_le32(pkt + 16, d.device_id);
    write_le16(pkt + 20, d.product_id);
    size_t slen = std::min<size_t>(d.serial.size(), 255);
    std::memcpy(pkt + 22, d.serial.data(), slen);
    return send_all(fd, pkt, sizeof(pkt));
}

bool send_binary_device_remove(int fd, uint32_t device_id) {
    uint8_t pkt[20];
    write_le32(pkt + 0,  sizeof(pkt));
    write_le32(pkt + 4,  usbmuxd_proto::VERSION_BINARY);
    write_le32(pkt + 8,  usbmuxd_proto::MSG_DEVICE_REMOVE);
    write_le32(pkt + 12, 0);
    write_le32(pkt + 16, device_id);
    return send_all(fd, pkt, sizeof(pkt));
}

bool send_plist_packet(int fd, uint32_t tag, const std::string& xml) {
    std::vector<uint8_t> pkt(usbmuxd_proto::HEADER_SIZE + xml.size());
    write_le32(pkt.data() + 0,  static_cast<uint32_t>(pkt.size()));
    write_le32(pkt.data() + 4,  usbmuxd_proto::VERSION_PLIST);
    write_le32(pkt.data() + 8,  usbmuxd_proto::MSG_PLIST);
    write_le32(pkt.data() + 12, tag);
    std::memcpy(pkt.data() + usbmuxd_proto::HEADER_SIZE, xml.data(), xml.size());
    return send_all(fd, pkt.data(), pkt.size());
}

std::string make_plist_result(uint32_t number) {
    PlistDict d;
    d["MessageType"] = "Result";
    d["Number"]      = static_cast<int64_t>(number);
    return plist_to_xml(PlistValue(std::move(d)));
}

PlistDict make_device_attached_dict(const DeviceDescriptor& d) {
    PlistDict props;
    props["ConnectionType"] = "USB";
    props["DeviceID"]       = static_cast<int64_t>(d.device_id);
    props["ProductID"]      = static_cast<int64_t>(d.product_id);
    props["SerialNumber"]   = d.serial;

    PlistDict rec;
    rec["DeviceID"]    = static_cast<int64_t>(d.device_id);
    rec["MessageType"] = "Attached";
    rec["Properties"]  = PlistValue(std::move(props));
    return rec;
}

} // namespace

MuxDaemon::MuxDaemon(std::shared_ptr<DriverContext> ctx)
    : ctx_(std::move(ctx)), hotplug_(std::make_unique<HotplugMonitor>(ctx_)) {}

MuxDaemon::~MuxDaemon() {
    stop();
}

bool MuxDaemon::enable_pcap(const std::string& pcap_path) {
    auto writer = std::make_shared<PcapWriter>();
    if (!writer->open(pcap_path)) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(pcap_mu_);
        pcap_ = writer;
    }
    std::lock_guard<std::mutex> slk(sessions_mu_);
    for (auto& [id, sess] : sessions_) {
        if (sess) sess->set_pcap_writer(writer);
    }
    return true;
}

void MuxDaemon::disable_pcap() {
    std::shared_ptr<PcapWriter> old;
    {
        std::lock_guard<std::mutex> lk(pcap_mu_);
        old = std::move(pcap_);
    }
    {
        std::lock_guard<std::mutex> slk(sessions_mu_);
        for (auto& [id, sess] : sessions_) {
            if (sess) sess->set_pcap_writer(nullptr);
        }
    }
    if (old) old->close();
}

namespace {

bool is_safe_pair_id(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    for (unsigned char c : id) {
        if (!(std::isalnum(c) || c == '-' || c == '_')) return false;
    }
    return true;
}

} // namespace

void MuxDaemon::set_pair_store_dir(const std::string& dir_path) {
    std::lock_guard<std::mutex> lk(pair_mu_);
    pair_store_dir_ = dir_path;
    if (!dir_path.empty()) {
#ifdef _WIN32
        ::_mkdir(dir_path.c_str());
#else
        (void)::mkdir(dir_path.c_str(), 0700);
#endif
    }
}

bool MuxDaemon::read_pair_record(const std::string& pair_id, std::vector<uint8_t>& out_data) {
    if (!is_safe_pair_id(pair_id)) return false;
    std::lock_guard<std::mutex> lk(pair_mu_);
    auto it = pair_records_.find(pair_id);
    if (it != pair_records_.end()) {
        out_data = it->second;
        return true;
    }
    if (!pair_store_dir_.empty()) {
        std::string p = pair_store_dir_ + "/" + pair_id + ".plist";
        std::ifstream ifs(p, std::ios::binary | std::ios::ate);
        if (ifs.is_open()) {
            auto sz = ifs.tellg();
            if (sz > 0) {
                out_data.resize(static_cast<size_t>(sz));
                ifs.seekg(0);
                if (ifs.read(reinterpret_cast<char*>(out_data.data()), sz)) {
                    pair_records_[pair_id] = out_data;
                    return true;
                }
            }
        }
    }
    return false;
}

bool MuxDaemon::save_pair_record(const std::string& pair_id, const std::vector<uint8_t>& data) {
    if (!is_safe_pair_id(pair_id) || data.empty()) return false;
    std::lock_guard<std::mutex> lk(pair_mu_);
    pair_records_[pair_id] = data;
    if (!pair_store_dir_.empty()) {
        std::string p = pair_store_dir_ + "/" + pair_id + ".plist";
        std::ofstream ofs(p, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return false;
        ofs.write(reinterpret_cast<const char*>(data.data()),
                  static_cast<std::streamsize>(data.size()));
        return static_cast<bool>(ofs);
    }
    return true;
}

bool MuxDaemon::delete_pair_record(const std::string& pair_id) {
    if (!is_safe_pair_id(pair_id)) return false;
    std::lock_guard<std::mutex> lk(pair_mu_);
    bool existed = (pair_records_.erase(pair_id) > 0);
    if (!pair_store_dir_.empty()) {
        std::string p = pair_store_dir_ + "/" + pair_id + ".plist";
        if (std::remove(p.c_str()) == 0) existed = true;
    }
    return existed;
}

void MuxDaemon::start_accept_and_hotplug() {
    running_.store(true);
    accept_thread_ = std::thread(&MuxDaemon::accept_loop, this);

    hotplug_->start(
        [this](const DeviceDescriptor& d) {
            if (d.mode == IDEVICE_MODE_NORMAL) {
                broadcast_attached(d);
            }
        },
        [this](uint32_t device_id) {
            {
                std::lock_guard<std::mutex> lk(sessions_mu_);
                auto it = sessions_.find(device_id);
                if (it != sessions_.end()) {
                    if (it->second) it->second->shutdown();
                    sessions_.erase(it);
                }
            }
            broadcast_detached(device_id);
        },
        150);
}

bool MuxDaemon::start_tcp(uint16_t host_port) {
    if (running_.load()) return true;

#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    listen_fd_ = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    if (listen_fd_ < 0) return false;

    int opt = 1;
    ::setsockopt(listen_fd_, SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(host_port);

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        CLOSE_SOCKET(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    socklen_t addr_len = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &addr_len) == 0) {
        bound_port_.store(ntohs(addr.sin_port));
    }

    if (::listen(listen_fd_, 16) < 0) {
        CLOSE_SOCKET(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    unix_socket_path_.clear();
    start_accept_and_hotplug();
    return true;
}

bool MuxDaemon::start_unix(const std::string& socket_path) {
#ifdef _WIN32
    (void)socket_path;
    return false;
#else
    if (running_.load()) return true;
    if (socket_path.empty()) return false;

    sockaddr_un addr{};
    if (socket_path.size() >= sizeof(addr.sun_path)) {
        return false;
    }

    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ < 0) return false;

    ::unlink(socket_path.c_str());

    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, socket_path.c_str(), socket_path.size() + 1);

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        CLOSE_SOCKET(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    (void)::chmod(socket_path.c_str(), 0666);

    if (::listen(listen_fd_, 16) < 0) {
        CLOSE_SOCKET(listen_fd_);
        listen_fd_ = -1;
        ::unlink(socket_path.c_str());
        return false;
    }

    bound_port_.store(0);
    unix_socket_path_ = socket_path;
    start_accept_and_hotplug();
    return true;
#endif
}

void MuxDaemon::stop() {
    bool expected = true;
    if (running_.compare_exchange_strong(expected, false)) {
        if (hotplug_) hotplug_->stop();

        {
            std::lock_guard<std::mutex> lk(listeners_mu_);
            for (const auto& l : listeners_) {
                ::shutdown(l.fd, 2);
            }
            listeners_.clear();
        }

        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, 2);
            CLOSE_SOCKET(listen_fd_);
            listen_fd_ = -1;
        }
#ifndef _WIN32
        if (!unix_socket_path_.empty()) {
            ::unlink(unix_socket_path_.c_str());
            unix_socket_path_.clear();
        }
#endif
        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }
        {
            std::unique_lock<std::mutex> lk(workers_mu_);
            for (int fd : active_fds_) {
                ::shutdown(fd, 2);
            }
            workers_cv_.wait(lk, [this] { return active_workers_ == 0; });
        }
        {
            std::lock_guard<std::mutex> lk(sessions_mu_);
            for (auto& [id, sess] : sessions_) {
                if (sess) sess->shutdown();
            }
            sessions_.clear();
        }
        disable_pcap();
    }
}

size_t MuxDaemon::active_worker_count() const {
    std::lock_guard<std::mutex> lk(workers_mu_);
    return active_workers_;
}

void MuxDaemon::scan_devices() {
    if (hotplug_) hotplug_->poll_once();
    auto devices = ctx_->enumerate();
    std::shared_ptr<PcapWriter> pcap;
    {
        std::lock_guard<std::mutex> plk(pcap_mu_);
        pcap = pcap_;
    }
    std::lock_guard<std::mutex> lk(sessions_mu_);
    for (const auto& d : devices) {
        if (d.mode == IDEVICE_MODE_NORMAL && !sessions_.contains(d.device_id)) {
            auto s = ctx_->open_mux(d.device_id);
            if (s) {
                if (pcap) s->set_pcap_writer(pcap);
                sessions_[d.device_id] = std::move(s);
            }
        }
    }
}

std::shared_ptr<MuxSession> MuxDaemon::get_or_open_session(uint32_t device_id) {
    std::shared_ptr<PcapWriter> pcap;
    {
        std::lock_guard<std::mutex> plk(pcap_mu_);
        pcap = pcap_;
    }
    std::lock_guard<std::mutex> lk(sessions_mu_);
    auto it = sessions_.find(device_id);
    if (it != sessions_.end() && it->second && it->second->is_alive()) {
        if (pcap) it->second->set_pcap_writer(pcap);
        return it->second;
    }
    auto s = ctx_->open_mux(device_id);
    if (s) {
        if (pcap) s->set_pcap_writer(pcap);
        sessions_[device_id] = s;
    }
    return s;
}

std::string MuxDaemon::build_attached_plist(const DeviceDescriptor& d) {
    return plist_to_xml(PlistValue(make_device_attached_dict(d)));
}

std::string MuxDaemon::build_detached_plist(uint32_t device_id) {
    PlistDict rec;
    rec["DeviceID"]    = static_cast<int64_t>(device_id);
    rec["MessageType"] = "Detached";
    return plist_to_xml(PlistValue(std::move(rec)));
}

std::string MuxDaemon::build_list_devices_plist() {
    auto devices = ctx_->enumerate();
    PlistArray list;
    for (const auto& d : devices) {
        if (d.mode != IDEVICE_MODE_NORMAL) continue;
        list.emplace_back(make_device_attached_dict(d));
    }
    PlistDict root;
    root["DeviceList"] = PlistValue(std::move(list));
    return plist_to_xml(PlistValue(std::move(root)));
}

void MuxDaemon::broadcast_attached(const DeviceDescriptor& d) {
    std::string xml = build_attached_plist(d);
    std::lock_guard<std::mutex> lk(listeners_mu_);
    for (const auto& l : listeners_) {
        if (l.plist_mode) {
            send_plist_packet(l.fd, 0, xml);
        } else {
            send_binary_device_add(l.fd, d);
        }
    }
}

void MuxDaemon::broadcast_detached(uint32_t device_id) {
    std::string xml = build_detached_plist(device_id);
    std::lock_guard<std::mutex> lk(listeners_mu_);
    for (const auto& l : listeners_) {
        if (l.plist_mode) {
            send_plist_packet(l.fd, 0, xml);
        } else {
            send_binary_device_remove(l.fd, device_id);
        }
    }
}

void MuxDaemon::handle_listen_client(int client_fd, bool plist_mode) {
    /* Replay all currently attached Normal devices immediately */
    auto current = ctx_->enumerate();
    for (const auto& d : current) {
        if (d.mode != IDEVICE_MODE_NORMAL) continue;
        if (plist_mode) {
            send_plist_packet(client_fd, 0, build_attached_plist(d));
        } else {
            send_binary_device_add(client_fd, d);
        }
    }

    {
        std::lock_guard<std::mutex> lk(listeners_mu_);
        listeners_.push_back({client_fd, plist_mode});
    }

    /* Keep connection open until peer disconnects or daemon stops */
    uint8_t sink[64];
    while (running_.load()) {
#ifdef _WIN32
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(static_cast<SOCKET>(client_fd), &rfds);
        timeval tv{0, 200000};
        int prc = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (prc == 0) continue;
        if (prc < 0) break;
#else
        pollfd pfd{};
        pfd.fd = client_fd;
        pfd.events = POLLIN;
        int prc = ::poll(&pfd, 1, 200);
        if (prc == 0) continue;
        if (prc < 0) break;
#endif
        auto rc = ::recv(client_fd, reinterpret_cast<char*>(sink), sizeof(sink), 0);
        if (rc <= 0) break;
    }

    std::lock_guard<std::mutex> lk(listeners_mu_);
    listeners_.erase(
        std::remove_if(listeners_.begin(), listeners_.end(),
                       [client_fd](const ListenerClient& c) { return c.fd == client_fd; }),
        listeners_.end());
}

void MuxDaemon::accept_loop() {
    while (running_.load()) {
        sockaddr_storage peer{};
        socklen_t peer_len = sizeof(peer);
        int client_fd = static_cast<int>(
            ::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len));
        if (client_fd < 0) {
            if (!running_.load()) break;
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(workers_mu_);
            if (!running_.load()) {
                CLOSE_SOCKET(client_fd);
                break;
            }
            ++active_workers_;
            active_fds_.insert(client_fd);
        }
        std::thread([this, client_fd] {
            handle_client(client_fd);
        }).detach();
    }
}

void MuxDaemon::handle_client(int client_fd) {
    struct WorkerGuard {
        MuxDaemon* self;
        int fd;
        ~WorkerGuard() {
            CLOSE_SOCKET(fd);
            std::lock_guard<std::mutex> lk(self->workers_mu_);
            self->active_fds_.erase(fd);
            if (self->active_workers_ > 0) {
                --self->active_workers_;
            }
            if (self->active_workers_ == 0) {
                self->workers_cv_.notify_all();
            }
        }
    } guard{this, client_fd};

    uint8_t hdr_buf[usbmuxd_proto::HEADER_SIZE];

    while (running_.load()) {
        if (!recv_exact(client_fd, hdr_buf, sizeof(hdr_buf), running_)) {
            break;
        }

        usbmuxd_proto::PacketHeader hdr{};
        hdr.length  = read_le32(hdr_buf + 0);
        hdr.version = read_le32(hdr_buf + 4);
        hdr.message = read_le32(hdr_buf + 8);
        hdr.tag     = read_le32(hdr_buf + 12);

        if (hdr.length < usbmuxd_proto::HEADER_SIZE || hdr.length > 1024 * 1024) {
            break;
        }

        const size_t body_len = hdr.length - usbmuxd_proto::HEADER_SIZE;
        std::vector<uint8_t> body(body_len);
        if (body_len > 0 && !recv_exact(client_fd, body.data(), body_len, running_)) {
            break;
        }

        if (hdr.version == usbmuxd_proto::VERSION_BINARY &&
            hdr.message == usbmuxd_proto::MSG_LISTEN) {
            send_binary_result(client_fd, hdr.tag, usbmuxd_proto::RESULT_OK);
            handle_listen_client(client_fd, false);
            break;
        }

        if (hdr.version == usbmuxd_proto::VERSION_BINARY &&
            hdr.message == usbmuxd_proto::MSG_CONNECT &&
            body_len >= 8) {
            uint32_t device_id = read_le32(body.data());
            uint16_t port_be   = read_be16(body.data() + 4);

            auto sess = get_or_open_session(device_id);
            if (!sess) {
                send_binary_result(client_fd, hdr.tag, usbmuxd_proto::RESULT_BADDEV);
                continue;
            }
            idevice_status_t err = IDEVICE_OK;
            auto conn = sess->connect(port_be, 5000, &err);
            if (!conn) {
                send_binary_result(client_fd, hdr.tag, usbmuxd_proto::RESULT_CONNREFUSED);
                continue;
            }
            send_binary_result(client_fd, hdr.tag, usbmuxd_proto::RESULT_OK);
            bridge_connection(client_fd, std::move(conn));
            break;
        }

        if (hdr.version == usbmuxd_proto::VERSION_PLIST &&
            hdr.message == usbmuxd_proto::MSG_PLIST) {
            auto parsed = plist_parse(body);
            const PlistValue* mt_val = parsed ? parsed->find("MessageType") : nullptr;
            const std::string* msg_type_ptr = mt_val ? mt_val->as_string() : nullptr;
            const std::string msg_type = msg_type_ptr ? *msg_type_ptr : std::string{};

            if (msg_type == "Listen") {
                send_plist_packet(client_fd, hdr.tag,
                                  make_plist_result(usbmuxd_proto::RESULT_OK));
                handle_listen_client(client_fd, true);
                break;
            } else if (msg_type == "ListDevices") {
                send_plist_packet(client_fd, hdr.tag, build_list_devices_plist());
            } else if (msg_type == "ReadBUID") {
                PlistDict resp;
                resp["BUID"] = "CIDERBUS-HOST-BUID-0001";
                send_plist_packet(client_fd, hdr.tag, plist_to_xml(PlistValue(std::move(resp))));
            } else if (msg_type == "ReadPairRecord") {
                const PlistValue* id_val = parsed->find("PairRecordID");
                const std::string* pair_id = id_val ? id_val->as_string() : nullptr;
                std::vector<uint8_t> rec_data;
                if (!pair_id || pair_id->empty() || !read_pair_record(*pair_id, rec_data)) {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_BADDEV));
                } else {
                    PlistDict resp;
                    resp["PairRecordData"] = std::move(rec_data);
                    send_plist_packet(client_fd, hdr.tag, plist_to_xml(PlistValue(std::move(resp))));
                }
            } else if (msg_type == "SavePairRecord") {
                const PlistValue* id_val   = parsed->find("PairRecordID");
                const PlistValue* data_val = parsed->find("PairRecordData");
                const std::string* pair_id = id_val ? id_val->as_string() : nullptr;
                const PlistData* rec_data  = data_val ? data_val->as_data() : nullptr;
                if (!pair_id || pair_id->empty() || !rec_data ||
                    !save_pair_record(*pair_id, *rec_data)) {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_BADCOMMAND));
                } else {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_OK));
                }
            } else if (msg_type == "DeletePairRecord") {
                const PlistValue* id_val   = parsed->find("PairRecordID");
                const std::string* pair_id = id_val ? id_val->as_string() : nullptr;
                if (!pair_id || pair_id->empty() || !delete_pair_record(*pair_id)) {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_BADDEV));
                } else {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_OK));
                }
            } else if (msg_type == "Connect") {
                const PlistValue* dev_val  = parsed->find("DeviceID");
                const PlistValue* port_val = parsed->find("PortNumber");
                auto dev_opt  = dev_val  ? dev_val->as_int()  : std::nullopt;
                auto port_opt = port_val ? port_val->as_int() : std::nullopt;
                if (!dev_opt || !port_opt || *dev_opt < 0 || *port_opt < 0 || *port_opt > 65535) {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_BADCOMMAND));
                    continue;
                }
                uint32_t dev_id    = static_cast<uint32_t>(*dev_opt);
                uint16_t raw_port  = static_cast<uint16_t>(*port_opt);
                uint16_t host_port = ntohs(raw_port);

                auto sess = get_or_open_session(dev_id);
                if (!sess) {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_BADDEV));
                    continue;
                }
                idevice_status_t err = IDEVICE_OK;
                auto conn = sess->connect(host_port, 5000, &err);
                if (!conn) {
                    send_plist_packet(client_fd, hdr.tag,
                                      make_plist_result(usbmuxd_proto::RESULT_CONNREFUSED));
                    continue;
                }
                send_plist_packet(client_fd, hdr.tag,
                                  make_plist_result(usbmuxd_proto::RESULT_OK));
                bridge_connection(client_fd, std::move(conn));
                break;
            } else {
                send_plist_packet(client_fd, hdr.tag,
                                  make_plist_result(usbmuxd_proto::RESULT_BADCOMMAND));
            }
        } else {
            send_binary_result(client_fd, hdr.tag, usbmuxd_proto::RESULT_BADCOMMAND);
        }
    }
}

void MuxDaemon::bridge_connection(int client_fd, std::shared_ptr<MuxConnection> usb_conn) {
    std::atomic<bool> active{true};

    std::thread usb_to_sock([&] {
        std::vector<uint8_t> buf(16384);
        while (active.load() && running_.load()) {
            size_t got = 0;
            idevice_status_t st = usb_conn->recv(buf, got, 200);
            if (st == IDEVICE_ERR_TIMEOUT) continue;
            if (st != IDEVICE_OK || got == 0) {
                active.store(false);
                ::shutdown(client_fd, 2);
                break;
            }
            if (!send_all(client_fd, buf.data(), got)) {
                active.store(false);
                break;
            }
        }
    });

    std::vector<uint8_t> buf(16384);
    while (active.load() && running_.load()) {
#ifdef _WIN32
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(static_cast<SOCKET>(client_fd), &rfds);
        timeval tv{};
        tv.tv_sec  = 0;
        tv.tv_usec = 200000;
        int prc = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (prc == 0) continue;
        if (prc < 0) {
            active.store(false);
            break;
        }
#else
        pollfd pfd{};
        pfd.fd = client_fd;
        pfd.events = POLLIN;
        int prc = ::poll(&pfd, 1, 200);
        if (prc == 0) continue;
        if (prc < 0) {
            active.store(false);
            break;
        }
#endif
        auto rc = ::recv(client_fd, reinterpret_cast<char*>(buf.data()),
                         static_cast<int>(buf.size()), 0);
        if (rc <= 0) {
            active.store(false);
            break;
        }
        size_t sent = 0;
        idevice_status_t st = usb_conn->send(
            std::span<const uint8_t>(buf.data(), static_cast<size_t>(rc)), sent, 5000);
        if (st != IDEVICE_OK) {
            active.store(false);
            break;
        }
    }

    usb_conn->close();
    if (usb_to_sock.joinable()) {
        usb_to_sock.join();
    }
}

} // namespace idevice
