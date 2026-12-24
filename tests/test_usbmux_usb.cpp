#include <cassert>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "idevice/idevice_driver.hpp"
#include "protocol/usbmux_usb.hpp"
#include "transport/mock_transport.hpp"

static void test_wire_codec() {
    idevice::mux_wire::MuxHeader hdr{};
    hdr.protocol = idevice::mux_wire::PROTO_TCP;
    hdr.magic    = idevice::mux_wire::V2_MAGIC;
    hdr.tx_seq   = 7;
    hdr.rx_seq   = 3;

    const std::vector<uint8_t> body = {0xDE, 0xAD, 0xBE, 0xEF};
    auto encoded = idevice::mux_wire::encode_v2_packet(hdr, body);
    assert(encoded.size() == idevice::mux_wire::V2_HEADER_SIZE + body.size());

    idevice::mux_wire::MuxHeader decoded{};
    assert(idevice::mux_wire::decode_v2_header(encoded, decoded));
    assert(decoded.protocol == idevice::mux_wire::PROTO_TCP);
    assert(decoded.length   == encoded.size());
    assert(decoded.magic    == idevice::mux_wire::V2_MAGIC);
    assert(decoded.tx_seq   == 7);
    assert(decoded.rx_seq   == 3);
}

static void test_mux_session_version(uint32_t device_proto_ver) {
    auto mock = std::make_shared<idevice::MockUsbTransport>();
    idevice::MockDeviceConfig cfg;
    cfg.device_id      = 10;
    cfg.product_id     = IDEVICE_PID_IOS_COMPOSITE;
    cfg.serial         = "00008110001A2B3C4D5E6F7A";
    cfg.usbmux_version = device_proto_ver;

    // Simulated lockdownd on port 62078
    cfg.tcp_services[62078] = [](std::span<const uint8_t> req) {
        std::string s(reinterpret_cast<const char*>(req.data()), req.size());
        std::string r = "LOCKDOWN_OK:" + s;
        return std::vector<uint8_t>(r.begin(), r.end());
    };
    // Simulated echo service on port 7000
    cfg.tcp_services[7000] = [](std::span<const uint8_t> req) {
        return std::vector<uint8_t>(req.begin(), req.end());
    };
    mock->add_device(std::move(cfg));

    auto ctx = std::make_shared<idevice::DriverContext>(mock);
    idevice_status_t err = IDEVICE_OK;
    auto session = ctx->open_mux(10, &err);
    assert(session != nullptr);
    assert(err == IDEVICE_OK);
    assert(session->protocol_version() == device_proto_ver);

    // Connect to lockdownd (62078) and echo (7000) concurrently
    auto c1 = session->connect(62078, 3000, &err);
    assert(c1 != nullptr && err == IDEVICE_OK);

    auto c2 = session->connect(7000, 3000, &err);
    assert(c2 != nullptr && err == IDEVICE_OK);
    assert(c1->local_port() != c2->local_port());

    // Connecting to a closed port must return IDEVICE_ERR_CONN_REFUSED (RST)
    auto c_closed = session->connect(9999, 3000, &err);
    assert(c_closed == nullptr);
    assert(err == IDEVICE_ERR_CONN_REFUSED);

    // Exchange message on lockdownd
    const std::string hello = "QueryType";
    size_t sent = 0;
    assert(c1->send(std::span<const uint8_t>(
                        reinterpret_cast<const uint8_t*>(hello.data()), hello.size()),
                    sent, 3000) == IDEVICE_OK);
    assert(sent == hello.size());

    uint8_t rbuf[128] = {};
    size_t got = 0;
    assert(c1->recv(rbuf, got, 3000) == IDEVICE_OK);
    assert(std::string(reinterpret_cast<char*>(rbuf), got) == "LOCKDOWN_OK:QueryType");

    // Large multi-segment transfer (48 KiB > 16 KiB MAX_TCP_PAYLOAD) on port 7000
    std::vector<uint8_t> big(48 * 1024);
    for (size_t i = 0; i < big.size(); ++i) big[i] = static_cast<uint8_t>(i & 0xFFu);

    size_t big_sent = 0;
    assert(c2->send(big, big_sent, 5000) == IDEVICE_OK);
    assert(big_sent == big.size());

    std::vector<uint8_t> big_recv;
    big_recv.reserve(big.size());
    std::vector<uint8_t> chunk(8192);
    while (big_recv.size() < big.size()) {
        size_t n = 0;
        assert(c2->recv(chunk, n, 3000) == IDEVICE_OK);
        big_recv.insert(big_recv.end(), chunk.begin(), chunk.begin() + static_cast<ptrdiff_t>(n));
    }
    assert(big_recv == big);

    c1->close();
    c2->close();
    session->shutdown();
}

int main() {
    test_wire_codec();
    test_mux_session_version(2); // Modern USBMux v2 (0xFEEDFACE)
    test_mux_session_version(1); // Legacy USBMux v1 fallback
    std::cout << "test_usbmux_usb PASSED\n";
    return 0;
}
