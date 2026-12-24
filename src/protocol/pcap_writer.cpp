/**
 * @file pcap_writer.cpp
 * @brief Thread-safe libpcap (.pcap) writer wrapping USBMux TCP segments in IPv4.
 */

#include "pcap_writer.hpp"

#include <chrono>
#include <cstring>
#include <vector>

namespace idevice {

namespace {

inline void write_le16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void write_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[1] = static_cast<uint8_t>(v & 0xFFu);
}

uint16_t ipv4_checksum(const uint8_t* hdr, size_t len) {
    uint32_t sum = 0;
    for (size_t i = 0; i + 1 < len; i += 2) {
        sum += (static_cast<uint32_t>(hdr[i]) << 8) | hdr[i + 1];
    }
    while (sum >> 16) {
        sum = (sum & 0xFFFFu) + (sum >> 16);
    }
    return static_cast<uint16_t>(~sum & 0xFFFFu);
}

} // namespace

PcapWriter::~PcapWriter() {
    close();
}

bool PcapWriter::open(const std::string& path) {
    std::lock_guard<std::mutex> lk(mu_);
    if (file_.is_open()) {
        file_.close();
    }
    file_.open(path, std::ios::binary | std::ios::trunc);
    if (!file_.is_open()) {
        return false;
    }

    /* Standard libpcap global header (24 bytes, little-endian) */
    uint8_t ghdr[24] = {};
    write_le32(ghdr + 0,  0xA1B2C3D4u); /* magic */
    write_le16(ghdr + 4,  2);           /* version_major */
    write_le16(ghdr + 6,  4);           /* version_minor */
    write_le32(ghdr + 8,  0);           /* thiszone */
    write_le32(ghdr + 12, 0);           /* sigfigs */
    write_le32(ghdr + 16, 65535u);      /* snaplen */
    write_le32(ghdr + 20, 101u);        /* LINKTYPE_RAW (raw IPv4) */

    file_.write(reinterpret_cast<const char*>(ghdr), sizeof(ghdr));
    file_.flush();
    return file_.good();
}

void PcapWriter::close() {
    std::lock_guard<std::mutex> lk(mu_);
    if (file_.is_open()) {
        file_.flush();
        file_.close();
    }
}

bool PcapWriter::is_open() const {
    std::lock_guard<std::mutex> lk(mu_);
    return file_.is_open();
}

void PcapWriter::write_tcp_segment(bool host_to_device, std::span<const uint8_t> tcp_segment) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!file_.is_open() || tcp_segment.empty()) return;

    const size_t total_ip_len = 20u + tcp_segment.size();
    if (total_ip_len > 65535u) return;

    std::vector<uint8_t> pkt(total_ip_len, 0);
    pkt[0] = 0x45; /* IPv4, IHL=5 (20 bytes) */
    pkt[1] = 0x00;
    write_be16(pkt.data() + 2, static_cast<uint16_t>(total_ip_len));
    pkt[8] = 64;   /* TTL */
    pkt[9] = 6;    /* Protocol = TCP */

    /* Host = 127.0.0.1, Device = 127.0.0.2 */
    if (host_to_device) {
        pkt[12] = 127; pkt[13] = 0; pkt[14] = 0; pkt[15] = 1;
        pkt[16] = 127; pkt[17] = 0; pkt[18] = 0; pkt[19] = 2;
    } else {
        pkt[12] = 127; pkt[13] = 0; pkt[14] = 0; pkt[15] = 2;
        pkt[16] = 127; pkt[17] = 0; pkt[18] = 0; pkt[19] = 1;
    }

    const uint16_t csum = ipv4_checksum(pkt.data(), 20);
    write_be16(pkt.data() + 10, csum);

    std::memcpy(pkt.data() + 20, tcp_segment.data(), tcp_segment.size());

    auto now = std::chrono::system_clock::now().time_since_epoch();
    auto secs = std::chrono::duration_cast<std::chrono::seconds>(now).count();
    auto usecs = std::chrono::duration_cast<std::chrono::microseconds>(now).count() % 1000000;

    uint8_t rhdr[16] = {};
    write_le32(rhdr + 0,  static_cast<uint32_t>(secs));
    write_le32(rhdr + 4,  static_cast<uint32_t>(usecs));
    write_le32(rhdr + 8,  static_cast<uint32_t>(pkt.size()));
    write_le32(rhdr + 12, static_cast<uint32_t>(pkt.size()));

    file_.write(reinterpret_cast<const char*>(rhdr), sizeof(rhdr));
    file_.write(reinterpret_cast<const char*>(pkt.data()), static_cast<std::streamsize>(pkt.size()));
    file_.flush();
}

} // namespace idevice
