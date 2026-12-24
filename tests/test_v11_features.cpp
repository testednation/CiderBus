#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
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
#include <unistd.h>
#define CLOSE_SOCK ::close
#endif

#include "daemon/hotplug.hpp"
#include "daemon/mux_daemon.hpp"
#include "daemon/port_proxy.hpp"
#include "protocol/lockdown.hpp"
#include "protocol/pcap_writer.hpp"
#include "transport/mock_transport.hpp"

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
        auto r = ::recv(fd, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (r <= 0) return false;
        got += static_cast<size_t>(r);
    }
    return true;
}

static std::string recv_plist_packet(int fd) {
    uint8_t hdr[16];
    assert(recv_exact(fd, hdr, sizeof(hdr)));
    uint32_t len = read_le32(hdr);
    assert(len >= 16);
    std::string body(len - 16, '\0');
    assert(recv_exact(fd, reinterpret_cast<uint8_t*>(body.data()), body.size()));
    return body;
}

static void test_lockdown_pcap_and_proxy() {
    auto mock = std::make_shared<idevice::MockUsbTransport>();
    bool entered_recovery = false;

    idevice::MockDeviceConfig cfg;
    cfg.device_id      = 7;
    cfg.product_id     = IDEVICE_PID_IOS_COMPOSITE;
    cfg.serial         = "00008110001A2B3C4D5E6F7A";
    cfg.usbmux_version = 2;
    cfg.tcp_services[idevice::LOCKDOWN_PORT] = idevice::MockUsbTransport::make_lockdownd_handler(
        "CiderBus QA iPhone", "iPhone16,1", "18.2", "00008110-001A2B3C4D5E6F7A",
        [&] { entered_recovery = true; });
    cfg.tcp_services[22] = [](std::span<const uint8_t> req) {
        std::string r = "SSH_ECHO:" + std::string(reinterpret_cast<const char*>(req.data()), req.size());
        return std::vector<uint8_t>(r.begin(), r.end());
    };
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<idevice::DriverContext>(mock);
    idevice_status_t err = IDEVICE_OK;
    auto sess = ctx->open_mux(7, &err);
    assert(sess && err == IDEVICE_OK);

    // 1. Attach Wireshark PCAP writer
    const std::string pcap_file = "test_ciderbus_capture.pcap";
    auto pcap = std::make_shared<idevice::PcapWriter>();
    assert(pcap->open(pcap_file));
    sess->set_pcap_writer(pcap);

    // 2. LockdownClient: QueryType, get_device_info, EnterRecovery
    auto ld = idevice::LockdownClient::connect(sess, 3000, &err);
    assert(ld && err == IDEVICE_OK);

    std::string ltype;
    assert(ld->query_type(ltype) == IDEVICE_OK);
    assert(ltype == "com.apple.mobile.lockdown");

    idevice::LockdownDeviceInfo info{};
    assert(ld->get_device_info(info) == IDEVICE_OK);
    assert(info.device_name == "CiderBus QA iPhone");
    assert(info.product_type == "iPhone16,1");
    assert(info.product_version == "18.2");
    assert(info.udid == "00008110-001A2B3C4D5E6F7A");

    assert(ld->enter_recovery() == IDEVICE_OK);
    assert(entered_recovery);
    ld.reset();

    // 3. PortProxy (iproxy): forward local ephemeral port -> device port 22
    idevice::PortProxy proxy(sess, 22);
    assert(proxy.start(0));
    int fd = connect_loopback(proxy.local_port());
    const std::string ping = "hello-ssh";
    assert(::send(fd, ping.data(), static_cast<int>(ping.size()), 0) == static_cast<int>(ping.size()));
    std::string expected = "SSH_ECHO:hello-ssh";
    std::vector<uint8_t> resp(expected.size());
    assert(recv_exact(fd, resp.data(), resp.size()));
    assert(std::string(resp.begin(), resp.end()) == expected);
    CLOSE_SOCK(fd);
    proxy.stop();

    sess->shutdown();
    pcap->close();

    // 4. Verify PCAP global header magic (0xA1B2C3D4), LINKTYPE_RAW (101), and packets captured
    std::ifstream ifs(pcap_file, std::ios::binary | std::ios::ate);
    assert(ifs.is_open());
    auto sz = ifs.tellg();
    assert(sz > 24 + 16 + 40); // Global hdr + at least one captured IPv4+TCP packet
    ifs.seekg(0);
    uint8_t ghdr[24] = {};
    ifs.read(reinterpret_cast<char*>(ghdr), sizeof(ghdr));
    assert(read_le32(ghdr + 0) == 0xA1B2C3D4u);
    assert(read_le32(ghdr + 20) == 101u);
    ifs.close();
    std::remove(pcap_file.c_str());
}

static void test_hotplug_listen_streaming() {
    auto mock = std::make_shared<idevice::MockUsbTransport>();
    idevice::MockDeviceConfig d1;
    d1.device_id  = 101;
    d1.product_id = IDEVICE_PID_IOS_COMPOSITE;
    d1.serial     = "000081100000000000000101";
    mock->add_device(std::move(d1));

    auto ctx = std::make_shared<idevice::DriverContext>(mock);
    idevice::MuxDaemon daemon(ctx);
    assert(daemon.start_tcp(0));

    int fd = connect_loopback(daemon.bound_port());
    const std::string listen_xml =
        "<plist><dict><key>MessageType</key><string>Listen</string></dict></plist>";
    std::vector<uint8_t> pkt(16 + listen_xml.size());
    write_le32(pkt.data() + 0, static_cast<uint32_t>(pkt.size()));
    write_le32(pkt.data() + 4, idevice::usbmuxd_proto::VERSION_PLIST);
    write_le32(pkt.data() + 8, idevice::usbmuxd_proto::MSG_PLIST);
    write_le32(pkt.data() + 12, 99);
    std::memcpy(pkt.data() + 16, listen_xml.data(), listen_xml.size());
    assert(::send(fd, reinterpret_cast<const char*>(pkt.data()), static_cast<int>(pkt.size()), 0) ==
           static_cast<int>(pkt.size()));

    // 1. Result OK
    std::string r0 = recv_plist_packet(fd);
    assert(r0.find("<integer>0</integer>") != std::string::npos);

    // 2. Initial replay of device 101 Attached
    std::string ev1 = recv_plist_packet(fd);
    assert(ev1.find("<string>Attached</string>") != std::string::npos);
    assert(ev1.find("<integer>101</integer>") != std::string::npos);

    // 3. Dynamically attach device 102 -> live Attached push!
    idevice::MockDeviceConfig d2;
    d2.device_id  = 102;
    d2.product_id = IDEVICE_PID_IOS_COMPOSITE;
    d2.serial     = "000081100000000000000102";
    mock->add_device(std::move(d2));

    std::string ev2 = recv_plist_packet(fd);
    assert(ev2.find("<string>Attached</string>") != std::string::npos);
    assert(ev2.find("<integer>102</integer>") != std::string::npos);

    // 4. Dynamically detach device 101 -> live Detached push!
    mock->remove_device(101);
    std::string ev3 = recv_plist_packet(fd);
    assert(ev3.find("<string>Detached</string>") != std::string::npos);
    assert(ev3.find("<integer>101</integer>") != std::string::npos);

    CLOSE_SOCK(fd);
    daemon.stop();
}

int main() {
    test_lockdown_pcap_and_proxy();
    test_hotplug_listen_streaming();
    std::cout << "test_v11_features PASSED\n";
    return 0;
}
