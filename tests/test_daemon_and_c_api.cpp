#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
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
#include <unistd.h>
#define CLOSE_SOCK ::close
#endif

#include "daemon/mux_daemon.hpp"
#include "idevice/idevice_driver.h"
#include "idevice/idevice_driver.hpp"
#include "transport/mock_transport.hpp"

extern "C" idevice_context_t* idevice_context_wrap_cpp(std::shared_ptr<idevice::DriverContext> ctx);

static void write_le32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

static uint32_t read_le32(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

static int connect_loopback(uint16_t port) {
    int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    assert(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    int rc = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    assert(rc == 0);
    return fd;
}

static bool recv_exact(int fd, uint8_t* dst, size_t len) {
    size_t got = 0;
    while (got < len) {
        auto r = ::recv(fd, reinterpret_cast<char*>(dst + got),
                        static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

static std::string send_plist_rpc(int fd, uint32_t tag, const std::string& xml) {
    std::vector<uint8_t> pkt(16 + xml.size());
    write_le32(pkt.data() + 0, static_cast<uint32_t>(pkt.size()));
    write_le32(pkt.data() + 4, idevice::usbmuxd_proto::VERSION_PLIST);
    write_le32(pkt.data() + 8, idevice::usbmuxd_proto::MSG_PLIST);
    write_le32(pkt.data() + 12, tag);
    std::memcpy(pkt.data() + 16, xml.data(), xml.size());
    auto s = ::send(fd, reinterpret_cast<const char*>(pkt.data()),
                    static_cast<int>(pkt.size()), 0);
    assert(s == static_cast<decltype(s)>(pkt.size()));

    uint8_t rhdr[16];
    assert(recv_exact(fd, rhdr, sizeof(rhdr)));
    uint32_t rlen = read_le32(rhdr + 0);
    uint32_t rtag = read_le32(rhdr + 12);
    assert(rtag == tag);
    assert(rlen >= 16);

    std::string body(rlen - 16, '\0');
    assert(recv_exact(fd, reinterpret_cast<uint8_t*>(body.data()), body.size()));
    return body;
}

int main() {
    auto mock = std::make_shared<idevice::MockUsbTransport>();
    idevice::MockDeviceConfig cfg;
    cfg.device_id      = 42;
    cfg.product_id     = IDEVICE_PID_IOS_COMPOSITE;
    cfg.serial         = "00008110001A2B3C4D5E6F7A";
    cfg.usbmux_version = 2;
    cfg.tcp_services[62078] = [](std::span<const uint8_t> req) {
        std::string s(reinterpret_cast<const char*>(req.data()), req.size());
        std::string out = "IPHONE_LOCKDOWN_REPLY:" + s;
        return std::vector<uint8_t>(out.begin(), out.end());
    };
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<idevice::DriverContext>(mock);

    // 1. Test C11 public API end-to-end
    {
        idevice_context_t* cctx = idevice_context_wrap_cpp(ctx);
        assert(cctx != nullptr);

        idevice_info_t* list = nullptr;
        size_t count = 0;
        assert(idevice_enumerate(cctx, &list, &count) == IDEVICE_OK);
        assert(count == 1);
        assert(list[0].device_id == 42);
        assert(list[0].mode == IDEVICE_MODE_NORMAL);
        assert(std::string(list[0].meta.udid) == "00008110-001A2B3C4D5E6F7A");
        idevice_free_list(list);

        idevice_mux_session_t* sess = nullptr;
        assert(idevice_mux_open(cctx, 42, &sess) == IDEVICE_OK);
        assert(idevice_mux_get_protocol_version(sess) == 2);

        idevice_mux_conn_t* conn = nullptr;
        assert(idevice_mux_connect(sess, 62078, 3000, &conn) == IDEVICE_OK);

        const char* msg = "GetValue:ProductVersion";
        size_t sent = 0;
        assert(idevice_mux_send(conn, reinterpret_cast<const uint8_t*>(msg),
                                std::strlen(msg), &sent, 3000) == IDEVICE_OK);
        assert(sent == std::strlen(msg));

        uint8_t buf[128] = {};
        size_t got = 0;
        assert(idevice_mux_recv(conn, buf, sizeof(buf), &got, 3000) == IDEVICE_OK);
        assert(std::string(reinterpret_cast<char*>(buf), got) ==
               "IPHONE_LOCKDOWN_REPLY:GetValue:ProductVersion");

        idevice_mux_disconnect(conn);
        idevice_mux_close(sess);
        idevice_context_destroy(cctx);
    }

    // 2. Test local usbmuxd-compatible TCP Daemon (ListDevices + Connect tunnel)
    {
        idevice::MuxDaemon daemon(ctx);
        assert(daemon.start_tcp(0)); // Ephemeral loopback port
        const uint16_t port = daemon.bound_port();
        assert(port != 0);

        // Client A: Plist ListDevices + ReadBUID
        int fd1 = connect_loopback(port);
        std::string list_resp = send_plist_rpc(
            fd1, 1,
            "<plist><dict><key>MessageType</key><string>ListDevices</string></dict></plist>");
        assert(list_resp.find("00008110001A2B3C4D5E6F7A") != std::string::npos);
        assert(list_resp.find("<integer>42</integer>") != std::string::npos);

        std::string buid_resp = send_plist_rpc(
            fd1, 2,
            "<plist><dict><key>MessageType</key><string>ReadBUID</string></dict></plist>");
        assert(buid_resp.find("<key>BUID</key>") != std::string::npos);
        CLOSE_SOCK(fd1);

        // Client B: Plist Connect -> raw TCP-over-USB tunnel to lockdownd (62078)
        int fd2 = connect_loopback(port);
        uint16_t net_port = htons(62078);
        std::string conn_req =
            "<plist><dict>"
            "<key>MessageType</key><string>Connect</string>"
            "<key>DeviceID</key><integer>42</integer>"
            "<key>PortNumber</key><integer>" + std::to_string(net_port) + "</integer>"
            "</dict></plist>";
        std::string conn_resp = send_plist_rpc(fd2, 3, conn_req);
        assert(conn_resp.find("<integer>0</integer>") != std::string::npos);

        const std::string payload = "StartSession";
        auto s = ::send(fd2, payload.data(), static_cast<int>(payload.size()), 0);
        assert(s == static_cast<decltype(s)>(payload.size()));

        std::string expected = "IPHONE_LOCKDOWN_REPLY:StartSession";
        std::vector<uint8_t> reply(expected.size());
        assert(recv_exact(fd2, reply.data(), reply.size()));
        assert(std::string(reply.begin(), reply.end()) == expected);

        CLOSE_SOCK(fd2);
        daemon.stop();
    }

    std::cout << "test_daemon_and_c_api PASSED\n";
    return 0;
}
