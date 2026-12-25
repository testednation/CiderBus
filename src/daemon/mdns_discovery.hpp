/**
 * @file mdns_discovery.hpp
 * @brief Clean-room mDNS / Bonjour (_apple-mobdev2._tcp.local.) LAN discovery
 *        for Wi-Fi Sync paired iOS devices (XP-safe Winsock2 & POSIX sockets).
 */

#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace idevice {

struct WifiDeviceInfo {
    std::string instance_name;  /* e.g. "aa:bb:cc:dd:ee:ff@fe80::1._apple-mobdev2._tcp.local" */
    std::string host_name;      /* e.g. "iPhone-15-Pro.local" */
    std::string ip_address;     /* IPv4 dotted quad */
    uint16_t    port = 62078;
    std::string mac_hint;
};

/** Builds a standard RFC 6762 mDNS PTR query for _apple-mobdev2._tcp.local. */
std::vector<uint8_t> build_mdns_apple_query(uint16_t tx_id = 0);

/** Parses an mDNS response packet and extracts any Apple Mobile Device records. */
bool parse_mdns_apple_response(std::span<const uint8_t> packet, std::vector<WifiDeviceInfo>& out_devices);

/**
 * Broadcasts an mDNS query on 224.0.0.251:5353 and listens up to timeout_ms
 * for paired iOS devices on the local LAN. When include_mock=true, appends a
 * simulated LAN iPhone entry for offline testing.
 */
std::vector<WifiDeviceInfo> discover_wifi_devices(uint32_t timeout_ms = 1200, bool include_mock = false);

std::string wifi_devices_to_json(const std::vector<WifiDeviceInfo>& devices);

} // namespace idevice
