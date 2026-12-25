/**
 * @file mdns_discovery.cpp
 * @brief Clean-room RFC 6762 mDNS (_apple-mobdev2._tcp.local.) LAN discovery.
 */

#include "mdns_discovery.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace idevice {

namespace {

void append_dns_name(std::vector<uint8_t>& out, const char* dotted) {
    const char* p = dotted;
    while (*p) {
        const char* dot = std::strchr(p, '.');
        size_t len = dot ? static_cast<size_t>(dot - p) : std::strlen(p);
        if (len > 0 && len < 64) {
            out.push_back(static_cast<uint8_t>(len));
            out.insert(out.end(), reinterpret_cast<const uint8_t*>(p), reinterpret_cast<const uint8_t*>(p) + len);
        }
        if (!dot) break;
        p = dot + 1;
    }
    out.push_back(0);
}

bool read_dns_name(std::span<const uint8_t> pkt, size_t& offset, std::string& out, int depth = 0) {
    if (depth > 8 || offset >= pkt.size()) return false;
    out.clear();
    size_t pos = offset;
    bool jumped = false;
    while (pos < pkt.size()) {
        uint8_t len = pkt[pos];
        if (len == 0) {
            if (!jumped) offset = pos + 1;
            return true;
        }
        if ((len & 0xC0u) == 0xC0u) {
            if (pos + 1 >= pkt.size()) return false;
            size_t ptr = ((static_cast<size_t>(len & 0x3Fu) << 8) | pkt[pos + 1]);
            if (!jumped) offset = pos + 2;
            jumped = true;
            std::string suffix;
            size_t tmp = ptr;
            if (!read_dns_name(pkt, tmp, suffix, depth + 1)) return false;
            if (!out.empty() && !suffix.empty()) out.push_back('.');
            out += suffix;
            return true;
        }
        ++pos;
        if (pos + len > pkt.size()) return false;
        if (!out.empty()) out.push_back('.');
        out.append(reinterpret_cast<const char*>(pkt.data() + pos), len);
        pos += len;
    }
    return false;
}

uint16_t rd16(const uint8_t* p) { return static_cast<uint16_t>((p[0] << 8) | p[1]); }

std::string json_esc_mdns(std::string_view s) {
    std::string out;
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

} // namespace

std::vector<uint8_t> build_mdns_apple_query(uint16_t tx_id) {
    std::vector<uint8_t> pkt(12, 0);
    pkt[0] = static_cast<uint8_t>((tx_id >> 8) & 0xFFu);
    pkt[1] = static_cast<uint8_t>(tx_id & 0xFFu);
    pkt[5] = 1; /* QDCOUNT = 1 */
    append_dns_name(pkt, "_apple-mobdev2._tcp.local");
    /* QTYPE = PTR (12), QCLASS = IN (1) */
    pkt.push_back(0x00); pkt.push_back(0x0C);
    pkt.push_back(0x00); pkt.push_back(0x01);
    return pkt;
}

bool parse_mdns_apple_response(std::span<const uint8_t> pkt, std::vector<WifiDeviceInfo>& out_devices) {
    if (pkt.size() < 12) return false;
    const uint16_t qd = rd16(pkt.data() + 4);
    const uint16_t an = rd16(pkt.data() + 6);
    const uint16_t ns = rd16(pkt.data() + 8);
    const uint16_t ar = rd16(pkt.data() + 10);

    size_t off = 12;
    for (uint16_t i = 0; i < qd; ++i) {
        std::string qname;
        if (!read_dns_name(pkt, off, qname) || off + 4 > pkt.size()) return false;
        off += 4;
    }

    std::vector<std::string> ptr_instances;
    struct SrvInfo { std::string target; uint16_t port = 62078; };
    std::map<std::string, SrvInfo> srv_map;
    std::map<std::string, std::string> a_map;

    const uint32_t total_rr = static_cast<uint32_t>(an) + ns + ar;
    for (uint32_t i = 0; i < total_rr && off < pkt.size(); ++i) {
        std::string name;
        if (!read_dns_name(pkt, off, name) || off + 10 > pkt.size()) break;
        const uint16_t rtype = rd16(pkt.data() + off);
        const uint16_t rdlen = rd16(pkt.data() + off + 8);
        off += 10;
        if (off + rdlen > pkt.size()) break;

        size_t rdata_off = off;
        if (rtype == 12 /* PTR */) {
            std::string target;
            if (read_dns_name(pkt, rdata_off, target)) {
                if (name.find("_apple-mobdev2._tcp") != std::string::npos ||
                    target.find("_apple-mobdev2._tcp") != std::string::npos) {
                    ptr_instances.push_back(target);
                }
            }
        } else if (rtype == 33 /* SRV */ && rdlen >= 6) {
            SrvInfo si;
            si.port = rd16(pkt.data() + rdata_off + 4);
            rdata_off += 6;
            if (read_dns_name(pkt, rdata_off, si.target)) {
                srv_map[name] = std::move(si);
            }
        } else if (rtype == 1 /* A */ && rdlen == 4) {
            char ipbuf[32];
            std::snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u",
                          pkt[rdata_off], pkt[rdata_off + 1], pkt[rdata_off + 2], pkt[rdata_off + 3]);
            a_map[name] = ipbuf;
        }
        off += rdlen;
    }

    bool found_any = false;
    auto add_instance = [&](const std::string& inst) {
        WifiDeviceInfo wd;
        wd.instance_name = inst;
        auto at = inst.find('@');
        if (at != std::string::npos) wd.mac_hint = inst.substr(0, at);
        if (auto it = srv_map.find(inst); it != srv_map.end()) {
            wd.host_name = it->second.target;
            wd.port      = it->second.port;
            if (auto ait = a_map.find(wd.host_name); ait != a_map.end()) {
                wd.ip_address = ait->second;
            }
        }
        if (wd.ip_address.empty() && !a_map.empty()) {
            wd.host_name  = a_map.begin()->first;
            wd.ip_address = a_map.begin()->second;
        }
        auto dup = std::find_if(out_devices.begin(), out_devices.end(),
            [&](const WifiDeviceInfo& x) { return x.instance_name == wd.instance_name; });
        if (dup == out_devices.end()) {
            out_devices.push_back(std::move(wd));
            found_any = true;
        }
    };

    for (const auto& inst : ptr_instances) add_instance(inst);
    if (ptr_instances.empty()) {
        for (const auto& [k, _] : srv_map) {
            if (k.find("_apple-mobdev2._tcp") != std::string::npos) add_instance(k);
        }
    }
    return found_any;
}

std::vector<WifiDeviceInfo> discover_wifi_devices(uint32_t timeout_ms, bool include_mock) {
    std::vector<WifiDeviceInfo> out;

#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    const bool valid = (fd != INVALID_SOCKET);
#else
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    const bool valid = (fd >= 0);
#endif

    if (valid) {
        int reuse = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        sockaddr_in dst{};
        dst.sin_family = AF_INET;
        dst.sin_port   = htons(5353);
        dst.sin_addr.s_addr = inet_addr("224.0.0.251");

        auto query = build_mdns_apple_query(0xC1DE);
        sendto(fd, reinterpret_cast<const char*>(query.data()), static_cast<int>(query.size()), 0,
               reinterpret_cast<const sockaddr*>(&dst), sizeof(dst));

        const uint32_t wait_ms = timeout_ms ? std::min(timeout_ms, 5000u) : 1000u;
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        timeval tv{};
        tv.tv_sec  = static_cast<long>(wait_ms / 1000u);
        tv.tv_usec = static_cast<long>((wait_ms % 1000u) * 1000u);

        if (select(static_cast<int>(fd) + 1, &rfds, nullptr, nullptr, &tv) > 0) {
            uint8_t buf[4096];
            sockaddr_in from{};
#ifdef _WIN32
            int flen = sizeof(from);
#else
            socklen_t flen = sizeof(from);
#endif
            int n = recvfrom(fd, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                             reinterpret_cast<sockaddr*>(&from), &flen);
            if (n > 0) {
                parse_mdns_apple_response(std::span<const uint8_t>(buf, static_cast<size_t>(n)), out);
            }
        }
#ifdef _WIN32
        closesocket(fd);
#else
        close(fd);
#endif
    }

    if (include_mock) {
        WifiDeviceInfo demo;
        demo.instance_name = "a4:83:e7:12:34:56@fe80::1._apple-mobdev2._tcp.local";
        demo.host_name     = "CiderBus-Demo-iPhone.local";
        demo.ip_address    = "192.168.1.42";
        demo.port          = 62078;
        demo.mac_hint      = "a4:83:e7:12:34:56";
        out.push_back(std::move(demo));
    }
    return out;
}

std::string wifi_devices_to_json(const std::vector<WifiDeviceInfo>& devices) {
    std::ostringstream os;
    os << "[\n";
    for (size_t i = 0; i < devices.size(); ++i) {
        const auto& d = devices[i];
        os << "  {\"instance\":\"" << json_esc_mdns(d.instance_name)
           << "\",\"host\":\"" << json_esc_mdns(d.host_name)
           << "\",\"ip\":\"" << json_esc_mdns(d.ip_address)
           << "\",\"port\":" << d.port
           << ",\"mac\":\"" << json_esc_mdns(d.mac_hint) << "\"}";
        if (i + 1 < devices.size()) os << ",";
        os << "\n";
    }
    os << "]\n";
    return os.str();
}

} // namespace idevice
