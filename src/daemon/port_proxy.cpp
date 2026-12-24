/**
 * @file port_proxy.cpp
 * @brief Built-in TCP-over-USB port forwarder (Windows XP SP3+ & POSIX).
 */

#include "port_proxy.hpp"

#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
using socklen_t = int;
#define CLOSE_SOCKET closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define CLOSE_SOCKET ::close
#endif

namespace idevice {

namespace {

bool send_all_sock(int fd, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        auto rc = ::send(fd, reinterpret_cast<const char*>(data + sent),
                         static_cast<int>(len - sent), 0);
        if (rc <= 0) return false;
        sent += static_cast<size_t>(rc);
    }
    return true;
}

} // namespace

PortProxy::PortProxy(std::shared_ptr<MuxSession> session, uint16_t device_port)
    : session_(std::move(session)), device_port_(device_port) {}

PortProxy::~PortProxy() {
    stop();
}

bool PortProxy::start(uint16_t local_port) {
    if (running_.load() || !session_ || !session_->is_alive()) return false;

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
    addr.sin_port = htons(local_port);

    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        CLOSE_SOCKET(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    socklen_t alen = sizeof(addr);
    if (::getsockname(listen_fd_, reinterpret_cast<sockaddr*>(&addr), &alen) == 0) {
        bound_port_.store(ntohs(addr.sin_port));
    }

    if (::listen(listen_fd_, 16) < 0) {
        CLOSE_SOCKET(listen_fd_);
        listen_fd_ = -1;
        return false;
    }

    running_.store(true);
    accept_thread_ = std::thread(&PortProxy::accept_loop, this);
    return true;
}

void PortProxy::stop() {
    bool expected = true;
    if (running_.compare_exchange_strong(expected, false)) {
        if (listen_fd_ >= 0) {
            ::shutdown(listen_fd_, 2);
            CLOSE_SOCKET(listen_fd_);
            listen_fd_ = -1;
        }
        if (accept_thread_.joinable()) {
            accept_thread_.join();
        }
        std::unique_lock<std::mutex> lk(workers_mu_);
        for (int fd : active_fds_) {
            ::shutdown(fd, 2);
        }
        workers_cv_.wait(lk, [this] { return active_workers_ == 0; });
    }
}

size_t PortProxy::active_worker_count() const {
    std::lock_guard<std::mutex> lk(workers_mu_);
    return active_workers_;
}

void PortProxy::accept_loop() {
    while (running_.load()) {
        sockaddr_in peer{};
        socklen_t peer_len = sizeof(peer);
        int fd = static_cast<int>(::accept(listen_fd_, reinterpret_cast<sockaddr*>(&peer), &peer_len));
        if (fd < 0) {
            if (!running_.load()) break;
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(workers_mu_);
            if (!running_.load()) {
                CLOSE_SOCKET(fd);
                break;
            }
            ++active_workers_;
            active_fds_.insert(fd);
        }
        std::thread([this, fd] {
            tunnel_client(fd);
        }).detach();
    }
}

void PortProxy::tunnel_client(int client_fd) {
    struct WorkerGuard {
        PortProxy* self;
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

    idevice_status_t err = IDEVICE_OK;
    auto usb_conn = session_->connect(device_port_, 5000, &err);
    if (!usb_conn) {
        return;
    }

    std::atomic<bool> active{true};
    std::thread usb_to_tcp([&] {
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
            if (!send_all_sock(client_fd, buf.data(), got)) {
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
        timeval tv{0, 200000};
        int prc = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (prc == 0) continue;
        if (prc < 0) { active.store(false); break; }
#else
        pollfd pfd{};
        pfd.fd = client_fd;
        pfd.events = POLLIN;
        int prc = ::poll(&pfd, 1, 200);
        if (prc == 0) continue;
        if (prc < 0) { active.store(false); break; }
#endif
        auto rc = ::recv(client_fd, reinterpret_cast<char*>(buf.data()),
                         static_cast<int>(buf.size()), 0);
        if (rc <= 0) {
            active.store(false);
            break;
        }
        size_t sent = 0;
        if (usb_conn->send(std::span<const uint8_t>(buf.data(), static_cast<size_t>(rc)), sent, 5000) != IDEVICE_OK) {
            active.store(false);
            break;
        }
    }

    usb_conn->close();
    if (usb_to_tcp.joinable()) usb_to_tcp.join();
}

} // namespace idevice
