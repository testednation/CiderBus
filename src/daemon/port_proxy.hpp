/**
 * @file port_proxy.hpp
 * @brief Built-in TCP-over-USB port forwarder (drop-in iproxy replacement).
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "../protocol/usbmux_usb.hpp"

namespace idevice {

/**
 * Listens on 127.0.0.1:<local_port> and tunnels every accepted TCP connection
 * directly to <device_port> over a USB MuxSession.
 */
class PortProxy {
public:
    PortProxy(std::shared_ptr<MuxSession> session, uint16_t device_port);
    ~PortProxy();

    PortProxy(const PortProxy&) = delete;
    PortProxy& operator=(const PortProxy&) = delete;

    /** Starts listening on loopback (local_port == 0 binds an ephemeral port). */
    bool start(uint16_t local_port);
    void stop();

    uint16_t local_port() const noexcept { return bound_port_.load(); }
    uint16_t device_port() const noexcept { return device_port_; }
    bool is_running() const noexcept { return running_.load(); }

private:
    void accept_loop();
    void tunnel_client(int client_fd);

    std::shared_ptr<MuxSession> session_;
    uint16_t              device_port_ = 0;
    std::atomic<bool>     running_{false};
    std::atomic<uint16_t> bound_port_{0};
    int                   listen_fd_ = -1;

    std::thread accept_thread_;
    std::mutex  workers_mu_;
    std::vector<std::thread> workers_;
};

} // namespace idevice
