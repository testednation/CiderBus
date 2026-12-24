/**
 * @file pcap_writer.hpp
 * @brief Thread-safe Wireshark-compatible libpcap (.pcap) packet logger for
 *        USBMux TCP-over-USB traffic.
 *
 * Wraps raw USBMux TCP segments in synthetic IPv4 headers (127.0.0.1 host <->
 * 127.0.0.2 device) with LINKTYPE_RAW (101) so Wireshark decodes TCP streams
 * and lockdownd/service payloads immediately with zero custom plugins.
 */

#pragma once

#include <cstdint>
#include <fstream>
#include <mutex>
#include <span>
#include <string>

namespace idevice {

class PcapWriter {
public:
    PcapWriter() = default;
    ~PcapWriter();

    PcapWriter(const PcapWriter&) = delete;
    PcapWriter& operator=(const PcapWriter&) = delete;

    bool open(const std::string& path);
    void close();
    bool is_open() const;

    /** Logs a raw USBMux TCP segment (20-byte TCP header + payload). */
    void write_tcp_segment(bool host_to_device, std::span<const uint8_t> tcp_segment);

private:
    mutable std::mutex mu_;
    std::ofstream file_;
};

} // namespace idevice
