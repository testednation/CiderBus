/**
 * @file test_v11_fixes.cpp
 * @brief Verification suite for CiderBus v1.1.1 fixes 1-6:
 *        - Recursive XML & Binary (bplist00) Plist parser/serializer
 *        - Split-chunk USBMux v2 bulk frame reassembly & PROTO_SETUP (8)
 *        - MuxDaemon & PortProxy dynamic worker thread reaping
 *        - POSIX AF_UNIX (/var/run/usbmuxd-compatible) daemon socket
 */

#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#define CLOSE_SOCK closesocket
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#define CLOSE_SOCK ::close
#endif

#include "idevice/idevice_driver.hpp"
#include "daemon/mux_daemon.hpp"
#include "daemon/port_proxy.hpp"
#include "protocol/lockdown.hpp"
#include "protocol/plist.hpp"
#include "transport/mock_transport.hpp"

using namespace idevice;

namespace {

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

inline void write_be32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[3] = static_cast<uint8_t>(v & 0xFFu);
}

inline uint32_t read_be32(const uint8_t* src) {
    return (static_cast<uint32_t>(src[0]) << 24) |
           (static_cast<uint32_t>(src[1]) << 16) |
           (static_cast<uint32_t>(src[2]) << 8) |
           static_cast<uint32_t>(src[3]);
}

bool send_all_fd(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        auto rc = ::send(fd, reinterpret_cast<const char*>(buf + sent),
                         static_cast<int>(len - sent), 0);
        if (rc <= 0) return false;
        sent += static_cast<size_t>(rc);
    }
    return true;
}

bool recv_exact_fd(int fd, uint8_t* buf, size_t len) {
    size_t got = 0;
    while (got < len) {
        auto rc = ::recv(fd, reinterpret_cast<char*>(buf + got),
                         static_cast<int>(len - got), 0);
        if (rc <= 0) return false;
        got += static_cast<size_t>(rc);
    }
    return true;
}

bool send_mux_plist(int fd, uint32_t tag, const PlistValue& v) {
    std::string xml = plist_to_xml(v);
    std::vector<uint8_t> pkt(16 + xml.size());
    write_le32(pkt.data() + 0,  static_cast<uint32_t>(pkt.size()));
    write_le32(pkt.data() + 4,  usbmuxd_proto::VERSION_PLIST);
    write_le32(pkt.data() + 8,  usbmuxd_proto::MSG_PLIST);
    write_le32(pkt.data() + 12, tag);
    std::memcpy(pkt.data() + 16, xml.data(), xml.size());
    return send_all_fd(fd, pkt.data(), pkt.size());
}

std::optional<PlistValue> recv_mux_plist(int fd, uint32_t* out_tag = nullptr) {
    uint8_t hdr[16];
    if (!recv_exact_fd(fd, hdr, sizeof(hdr))) return std::nullopt;
    uint32_t len = read_le32(hdr + 0);
    if (out_tag) *out_tag = read_le32(hdr + 12);
    if (len < 16) return std::nullopt;
    std::vector<uint8_t> body(len - 16);
    if (!body.empty() && !recv_exact_fd(fd, body.data(), body.size())) return std::nullopt;
    return plist_parse(body);
}

int connect_loopback(uint16_t port) {
    int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        CLOSE_SOCK(fd);
        return -1;
    }
    return fd;
}

void test_plist_xml_and_binary_roundtrip() {
    PlistDict nested;
    nested["Escaped"]  = "Tom & Jerry <iOS> \"18\" 'ok'";
    nested["Enabled"]  = true;
    nested["Disabled"] = false;
    nested["NegInt"]   = static_cast<int64_t>(-42);
    nested["BigInt"]   = static_cast<int64_t>(0x123456789ABCDEF0LL);
    nested["Pi"]       = 3.14159265;
    nested["Raw"]      = PlistData{0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x42};

    PlistArray arr;
    arr.emplace_back("first");
    arr.emplace_back(static_cast<int64_t>(2026));
    arr.emplace_back(nested);

    PlistDict root;
    root["Items"] = PlistValue(std::move(arr));
    root["Meta"]  = PlistValue(std::move(nested));
    root["Label"] = "CiderBus";

    PlistValue orig(std::move(root));

    /* 1. XML Plist round-trip */
    std::string xml = plist_to_xml(orig);
    assert(xml.find("&amp;") != std::string::npos);
    assert(xml.find("&lt;iOS&gt;") != std::string::npos);

    auto parsed_xml = plist_parse(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));
    assert(parsed_xml.has_value());

    /* 2. Binary Plist (bplist00) round-trip */
    std::vector<uint8_t> bplist = plist_to_binary(orig);
    assert(bplist.size() > 40);
    assert(std::memcmp(bplist.data(), "bplist00", 8) == 0);

    auto parsed_bin = plist_parse(bplist);
    assert(parsed_bin.has_value());

    /* Verify identical DOM values across both XML and Binary parses */
    for (const PlistValue* pv : {&*parsed_xml, &*parsed_bin}) {
        assert(pv->find("Label") && *pv->find("Label")->as_string() == "CiderBus");
        const PlistValue* meta = pv->find("Meta");
        assert(meta && meta->is_dict());
        assert(*meta->find("Escaped")->as_string() == "Tom & Jerry <iOS> \"18\" 'ok'");
        assert(*meta->find("Enabled")->as_bool() == true);
        assert(*meta->find("Disabled")->as_bool() == false);
        assert(*meta->find("NegInt")->as_int() == -42);
        assert(*meta->find("BigInt")->as_int() == 0x123456789ABCDEF0LL);
        assert(std::fabs(std::get<double>(meta->find("Pi")->value) - 3.14159265) < 1e-6);
        const PlistData* raw = meta->find("Raw")->as_data();
        assert(raw && raw->size() == 6 && (*raw)[0] == 0xDE && (*raw)[5] == 0x42);

        const PlistArray* items = pv->find("Items")->as_array();
        assert(items && items->size() == 3);
        assert(*(*items)[0].as_string() == "first");
        assert(*(*items)[1].as_int() == 2026);
        assert((*items)[2].is_dict());
    }

    std::cout << "[PASS] test_plist_xml_and_binary_roundtrip\n";
}

void test_usbmux_fragmented_reassembly_and_proto_setup() {
    auto mock = std::make_shared<MockUsbTransport>();
    MockDeviceConfig cfg;
    cfg.device_id           = 77;
    cfg.product_id          = IDEVICE_PID_IOS_COMPOSITE;
    cfg.serial              = "0000811000AABBCCDDEEFF00";
    cfg.usbmux_version      = 2;
    cfg.max_bulk_read_chunk = 7; /* Tiny unaligned 7-byte bulk IN fragments */
    cfg.send_proto_setup    = true;
    cfg.tcp_services[LOCKDOWN_PORT] = MockUsbTransport::make_lockdownd_handler(
        "Fragmented & Co <iPhone>",
        "iPhone16,2",
        "18.3",
        "00008110-00AABBCCDDEEFF00");
    mock->add_device(std::move(cfg));

    DriverContext ctx(mock);
    idevice_status_t st = IDEVICE_OK;
    auto sess = ctx.open_mux(77, &st);
    assert(sess != nullptr && st == IDEVICE_OK);
    assert(sess->protocol_version() == 2);

    auto ld = LockdownClient::connect(sess, 5000, &st);
    assert(ld != nullptr && st == IDEVICE_OK);

    LockdownDeviceInfo info{};
    st = ld->get_device_info(info);
    assert(st == IDEVICE_OK);
    assert(info.device_name == "Fragmented & Co <iPhone>");
    assert(info.product_type == "iPhone16,2");
    assert(info.product_version == "18.3");
    assert(info.udid == "00008110-00AABBCCDDEEFF00");
    assert(sess->setup_packets_received() >= 1);

    std::cout << "[PASS] test_usbmux_fragmented_reassembly_and_proto_setup\n";
}

void test_daemon_and_proxy_worker_reaping() {
    auto mock = std::make_shared<MockUsbTransport>();
    MockDeviceConfig cfg;
    cfg.device_id  = 10;
    cfg.product_id = IDEVICE_PID_IOS_COMPOSITE;
    cfg.serial     = "REAP00000000000000000001";
    cfg.tcp_services[2222] = [](std::span<const uint8_t> req) {
        return std::vector<uint8_t>(req.begin(), req.end());
    };
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<DriverContext>(mock);

    /* 1. MuxDaemon connect/disconnect burst + live Listen during stop() */
    MuxDaemon daemon(ctx);
    assert(daemon.start_tcp(0));
    uint16_t port = daemon.bound_port();
    assert(port != 0);

    for (int i = 0; i < 12; ++i) {
        int fd = connect_loopback(port);
        assert(fd >= 0);
        PlistDict req;
        req["MessageType"] = "ListDevices";
        assert(send_mux_plist(fd, static_cast<uint32_t>(i + 1), PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd);
        assert(resp && resp->find("DeviceList") && resp->find("DeviceList")->as_array()->size() == 1);
        CLOSE_SOCK(fd);
    }

    /* Wait up to 2s for all short-lived workers to self-reap before stop() */
    for (int i = 0; i < 40 && daemon.active_worker_count() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    assert(daemon.active_worker_count() == 0);

    /* Open a long-lived Listen client and verify stop() reaps it cleanly */
    int listen_fd = connect_loopback(port);
    assert(listen_fd >= 0);
    PlistDict lreq;
    lreq["MessageType"] = "Listen";
    assert(send_mux_plist(listen_fd, 99, PlistValue(std::move(lreq))));
    auto lresp = recv_mux_plist(listen_fd);
    assert(lresp && *lresp->find("Number")->as_int() == 0);

    daemon.stop();
    assert(daemon.active_worker_count() == 0);
    CLOSE_SOCK(listen_fd);

    /* 2. PortProxy connect/disconnect burst */
    auto sess = ctx->open_mux(10);
    assert(sess != nullptr);
    PortProxy proxy(sess, 2222);
    assert(proxy.start(0));
    uint16_t pport = proxy.local_port();

    for (int i = 0; i < 8; ++i) {
        int fd = connect_loopback(pport);
        assert(fd >= 0);
        const std::string ping = "ping-" + std::to_string(i);
        assert(send_all_fd(fd, reinterpret_cast<const uint8_t*>(ping.data()), ping.size()));
        std::string pong(ping.size(), '\0');
        assert(recv_exact_fd(fd, reinterpret_cast<uint8_t*>(pong.data()), pong.size()));
        assert(pong == ping);
        CLOSE_SOCK(fd);
    }

    for (int i = 0; i < 40 && proxy.active_worker_count() > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    assert(proxy.active_worker_count() == 0);
    proxy.stop();
    assert(proxy.active_worker_count() == 0);

    std::cout << "[PASS] test_daemon_and_proxy_worker_reaping\n";
}

#ifndef _WIN32
void test_unix_domain_socket_daemon() {
    auto mock = std::make_shared<MockUsbTransport>();
    MockDeviceConfig cfg;
    cfg.device_id  = 42;
    cfg.product_id = IDEVICE_PID_IOS_COMPOSITE;
    cfg.serial     = "UNIXSOCK0000000000000042";
    cfg.tcp_services[LOCKDOWN_PORT] = MockUsbTransport::make_lockdownd_handler(
        "Unix Socket iPhone", "iPhone15,3", "18.2", "UNIX-UDID-42");
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<DriverContext>(mock);
    const std::string sock_path = "/tmp/ciderbus_test_" + std::to_string(::getpid()) + ".sock";

    MuxDaemon daemon(ctx);
    assert(daemon.start_unix(sock_path));
    assert(daemon.unix_socket_path() == sock_path);

    auto connect_unix = [&]() -> int {
        int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::memcpy(addr.sun_path, sock_path.c_str(), sock_path.size() + 1);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            ::close(fd);
            return -1;
        }
        return fd;
    };

    /* 1. ListDevices + ReadBUID over AF_UNIX */
    int fd1 = connect_unix();
    assert(fd1 >= 0);
    {
        PlistDict req;
        req["MessageType"] = "ListDevices";
        assert(send_mux_plist(fd1, 1, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd1);
        assert(resp && resp->find("DeviceList")->as_array()->size() == 1);
        const auto& dev0 = (*resp->find("DeviceList")->as_array())[0];
        assert(*dev0.find("DeviceID")->as_int() == 42);
    }
    {
        PlistDict req;
        req["MessageType"] = "ReadBUID";
        assert(send_mux_plist(fd1, 2, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd1);
        assert(resp && *resp->find("BUID")->as_string() == "CIDERBUS-HOST-BUID-0001");
    }
    ::close(fd1);

    /* 2. Connect to lockdownd (62078) over AF_UNIX and send QueryType */
    int fd2 = connect_unix();
    assert(fd2 >= 0);
    {
        PlistDict req;
        req["MessageType"] = "Connect";
        req["DeviceID"]    = static_cast<int64_t>(42);
        req["PortNumber"]  = static_cast<int64_t>(htons(LOCKDOWN_PORT));
        assert(send_mux_plist(fd2, 3, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd2);
        assert(resp && *resp->find("Number")->as_int() == 0);

        /* Send length-prefixed Lockdown QueryType plist */
        PlistDict q;
        q["Request"] = "QueryType";
        q["Label"]   = "CiderBusTest";
        std::string xml = plist_to_xml(PlistValue(std::move(q)));
        uint8_t len_be[4];
        write_be32(len_be, static_cast<uint32_t>(xml.size()));
        assert(send_all_fd(fd2, len_be, 4));
        assert(send_all_fd(fd2, reinterpret_cast<const uint8_t*>(xml.data()), xml.size()));

        uint8_t rlen_be[4];
        assert(recv_exact_fd(fd2, rlen_be, 4));
        uint32_t rlen = read_be32(rlen_be);
        assert(rlen > 0 && rlen < 65536);
        std::vector<uint8_t> rbuf(rlen);
        assert(recv_exact_fd(fd2, rbuf.data(), rlen));
        auto rplist = plist_parse(rbuf);
        assert(rplist && *rplist->find("Type")->as_string() == "com.apple.mobile.lockdown");
    }
    ::close(fd2);

    daemon.stop();
    struct stat st{};
    assert(::stat(sock_path.c_str(), &st) != 0); /* Socket file cleanly unlinked */

    std::cout << "[PASS] test_unix_domain_socket_daemon\n";
}
#endif

} // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    test_plist_xml_and_binary_roundtrip();
    test_usbmux_fragmented_reassembly_and_proto_setup();
    test_daemon_and_proxy_worker_reaping();
#ifndef _WIN32
    test_unix_domain_socket_daemon();
#endif

    std::cout << "All v1.1.1 fix verification tests PASSED.\n";
    return 0;
}
