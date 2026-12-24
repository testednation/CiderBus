/**
 * @file hotplug.hpp
 * @brief Real-time USB device hotplug monitor firing Attach / Detach events.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "idevice/idevice_driver.hpp"

namespace idevice {

class HotplugMonitor {
public:
    using AttachCallback = std::function<void(const DeviceDescriptor&)>;
    using DetachCallback = std::function<void(uint32_t device_id)>;

    explicit HotplugMonitor(std::shared_ptr<DriverContext> ctx);
    ~HotplugMonitor();

    HotplugMonitor(const HotplugMonitor&) = delete;
    HotplugMonitor& operator=(const HotplugMonitor&) = delete;

    void start(AttachCallback on_attach, DetachCallback on_detach, uint32_t poll_ms = 200);
    void stop();

    /** Immediately triggers one poll pass (useful for deterministic tests). */
    void poll_once();

private:
    void loop(uint32_t poll_ms);

    std::shared_ptr<DriverContext> ctx_;
    std::atomic<bool> running_{false};
    std::thread worker_;

    std::mutex mu_;
    AttachCallback on_attach_;
    DetachCallback on_detach_;
    std::unordered_map<uint32_t, DeviceDescriptor> known_;
};

} // namespace idevice
