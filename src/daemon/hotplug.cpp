/**
 * @file hotplug.cpp
 * @brief Real-time USB device hotplug monitor implementation.
 */

#include "hotplug.hpp"

#include <chrono>
#include <vector>

namespace idevice {

HotplugMonitor::HotplugMonitor(std::shared_ptr<DriverContext> ctx)
    : ctx_(std::move(ctx)) {}

HotplugMonitor::~HotplugMonitor() {
    stop();
}

void HotplugMonitor::start(AttachCallback on_attach, DetachCallback on_detach, uint32_t poll_ms) {
    if (running_.load()) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        on_attach_ = std::move(on_attach);
        on_detach_ = std::move(on_detach);
        known_.clear();
    }
    running_.store(true);
    poll_once();
    worker_ = std::thread(&HotplugMonitor::loop, this, poll_ms);
}

void HotplugMonitor::stop() {
    bool expected = true;
    if (running_.compare_exchange_strong(expected, false)) {
        if (worker_.joinable()) {
            worker_.join();
        }
    }
}

void HotplugMonitor::poll_once() {
    auto current_list = ctx_->enumerate();
    std::unordered_map<uint32_t, DeviceDescriptor> current;
    for (auto& d : current_list) {
        current[d.device_id] = std::move(d);
    }

    std::vector<DeviceDescriptor> attached;
    std::vector<uint32_t> detached;
    AttachCallback attach_cb;
    DetachCallback detach_cb;

    {
        std::lock_guard<std::mutex> lk(mu_);
        attach_cb = on_attach_;
        detach_cb = on_detach_;

        for (const auto& [id, d] : current) {
            auto it = known_.find(id);
            if (it == known_.end() || it->second.mode != d.mode || it->second.product_id != d.product_id) {
                if (it != known_.end()) {
                    detached.push_back(id);
                }
                attached.push_back(d);
            }
        }
        for (const auto& [id, _] : known_) {
            if (!current.contains(id)) {
                detached.push_back(id);
            }
        }
        known_ = std::move(current);
    }

    if (detach_cb) {
        for (uint32_t id : detached) detach_cb(id);
    }
    if (attach_cb) {
        for (const auto& d : attached) attach_cb(d);
    }
}

void HotplugMonitor::loop(uint32_t poll_ms) {
    while (running_.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(poll_ms));
        if (!running_.load()) break;
        poll_once();
    }
}

} // namespace idevice
