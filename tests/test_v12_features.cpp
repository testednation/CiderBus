/**
 * @file test_v12_features.cpp
 * @brief Verification suite for CiderBus v1.2.0 features:
 *        - Lockdown Pair/ValidatePair/StartSession/StopSession/StartService/Unpair & Battery
 *        - MuxDaemon PairRecord store (SavePairRecord/ReadPairRecord/DeletePairRecord)
 *        - AFC File Conduit (devinfo, ls, stat, mkdir, write, read with progress, rename, rm)
 *        - Syslog Relay streaming + filter
 *        - Diagnostics Relay (GasGauge battery health & power commands)
 *        - Installation Proxy (Browse Any/User/System + JSON & CSV export)
 */

#include <atomic>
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

#include "idevice/idevice_driver.hpp"
#include "daemon/mux_daemon.hpp"
#include "protocol/afc.hpp"
#include "protocol/diagnostics.hpp"
#include "protocol/install_proxy.hpp"
#include "protocol/lockdown.hpp"
#include "protocol/plist.hpp"
#include "protocol/syslog_relay.hpp"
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

std::optional<PlistValue> recv_mux_plist(int fd) {
    uint8_t hdr[16];
    if (!recv_exact_fd(fd, hdr, sizeof(hdr))) return std::nullopt;
    uint32_t len = read_le32(hdr + 0);
    if (len < 16) return std::nullopt;
    std::vector<uint8_t> body(len - 16);
    if (!body.empty() && !recv_exact_fd(fd, body.data(), body.size())) return std::nullopt;
    return plist_parse(body);
}

void test_lockdown_pairing_and_services() {
    auto ctx = std::make_shared<DriverContext>(MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);
    assert(sess != nullptr);

    auto ld = LockdownClient::connect(sess);
    assert(ld != nullptr);

    PairRecord rec;
    rec.host_id = "TEST-HOST-120";
    assert(ld->validate_pair(rec) != IDEVICE_OK); /* Not paired yet */
    assert(ld->pair(rec) == IDEVICE_OK);
    assert(!rec.escrow_bag.empty());
    assert(ld->validate_pair(rec) == IDEVICE_OK);

    std::string sid;
    bool ssl = true;
    assert(ld->start_session(rec, sid, ssl) == IDEVICE_OK);
    assert(!sid.empty() && !ssl);

    LockdownService afc_svc{};
    assert(ld->start_service("com.apple.afc", afc_svc) == IDEVICE_OK);
    assert(afc_svc.port == 62079);

    BatteryInfo bat{};
    assert(ld->get_battery_info(bat) == IDEVICE_OK);
    assert(bat.current_capacity == 87 && bat.is_charging);

    assert(ld->stop_session(sid) == IDEVICE_OK);
    assert(ld->unpair(rec) == IDEVICE_OK);
    assert(ld->validate_pair(rec) != IDEVICE_OK);

    std::cout << "[PASS] test_lockdown_pairing_and_services\n";
}

void test_daemon_pair_record_store() {
    auto ctx = std::make_shared<DriverContext>(MockUsbTransport::create_demo_transport());
    MuxDaemon daemon(ctx);
    assert(daemon.start_tcp(0));

    int fd = static_cast<int>(::socket(AF_INET, SOCK_STREAM, 0));
    assert(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(daemon.bound_port());
    assert(::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    const std::string udid = "00008110-001A2B3C4D5E6F7A";
    const std::string payload_str = "<plist>pair-record-v12</plist>";
    PlistData rec_bytes(payload_str.begin(), payload_str.end());

    /* SavePairRecord */
    {
        PlistDict req;
        req["MessageType"]    = "SavePairRecord";
        req["PairRecordID"]   = udid;
        req["PairRecordData"] = rec_bytes;
        assert(send_mux_plist(fd, 1, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd);
        assert(resp && *resp->find("Number")->as_int() == 0);
    }

    /* ReadPairRecord */
    {
        PlistDict req;
        req["MessageType"]  = "ReadPairRecord";
        req["PairRecordID"] = udid;
        assert(send_mux_plist(fd, 2, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd);
        assert(resp && resp->find("PairRecordData") && *resp->find("PairRecordData")->as_data() == rec_bytes);
    }

    /* DeletePairRecord */
    {
        PlistDict req;
        req["MessageType"]  = "DeletePairRecord";
        req["PairRecordID"] = udid;
        assert(send_mux_plist(fd, 3, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd);
        assert(resp && *resp->find("Number")->as_int() == 0);
    }

    /* Confirm deleted */
    {
        PlistDict req;
        req["MessageType"]  = "ReadPairRecord";
        req["PairRecordID"] = udid;
        assert(send_mux_plist(fd, 4, PlistValue(std::move(req))));
        auto resp = recv_mux_plist(fd);
        assert(resp && resp->find("Number") && *resp->find("Number")->as_int() != 0);
    }

    CLOSE_SOCK(fd);
    daemon.stop();
    std::cout << "[PASS] test_daemon_pair_record_store\n";
}

void test_afc_file_operations() {
    auto ctx = std::make_shared<DriverContext>(MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);
    auto afc = AfcClient::connect(sess);
    assert(afc != nullptr);

    std::map<std::string, std::string> devinfo;
    assert(afc->get_device_info(devinfo) == IDEVICE_OK);
    assert(devinfo["Model"] == "iPhone15,2");

    std::vector<std::string> root_entries;
    assert(afc->read_directory("/", root_entries) == IDEVICE_OK);
    assert(root_entries.size() >= 4);

    assert(afc->make_directory("/CiderBusTest") == IDEVICE_OK);

    std::vector<uint8_t> payload(70000);
    for (size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<uint8_t>((i * 37 + 13) & 0xFFu);
    }

    size_t write_cb_calls = 0;
    assert(afc->write_file("/CiderBusTest/blob.bin", payload,
                           [&](size_t, size_t) { ++write_cb_calls; }) == IDEVICE_OK);
    assert(write_cb_calls >= 2);

    AfcFileInfo info{};
    assert(afc->get_file_info("/CiderBusTest/blob.bin", info) == IDEVICE_OK);
    assert(!info.is_dir && info.size == payload.size());

    assert(afc->rename_path("/CiderBusTest/blob.bin", "/CiderBusTest/blob2.bin") == IDEVICE_OK);

    std::vector<uint8_t> downloaded;
    size_t read_cb_calls = 0;
    assert(afc->read_file("/CiderBusTest/blob2.bin", downloaded,
                          [&](size_t, size_t) { ++read_cb_calls; }) == IDEVICE_OK);
    assert(read_cb_calls >= 2);
    assert(downloaded == payload);

    assert(afc->remove_path("/CiderBusTest/blob2.bin") == IDEVICE_OK);
    assert(afc->get_file_info("/CiderBusTest/blob2.bin", info) == IDEVICE_ERR_NOT_FOUND);

    std::cout << "[PASS] test_afc_file_operations\n";
}

void test_syslog_diagnostics_and_apps() {
    auto ctx = std::make_shared<DriverContext>(MockUsbTransport::create_demo_transport());
    auto sess = ctx->open_mux(1);

    /* 1. Syslog Relay with filter */
    {
        auto sl = SyslogRelayClient::connect(sess);
        assert(sl != nullptr);
        std::atomic<bool> stop{false};
        std::vector<std::string> lines;
        assert(sl->stream([&](const std::string& l) { lines.push_back(l); }, stop, "SpringBoard", 1) == IDEVICE_OK);
        assert(lines.size() == 1);
        assert(lines[0].find("SpringBoard") != std::string::npos);
    }

    /* 2. Diagnostics Relay */
    {
        auto diag = DiagnosticsClient::connect(sess);
        assert(diag != nullptr);
        BatteryInfo bi{};
        assert(diag->get_battery_diagnostics(bi) == IDEVICE_OK);
        assert(bi.current_capacity == 87);
        assert(bi.cycle_count == 142);
        assert(bi.design_capacity_mah == 3279);
        assert(bi.voltage_mv == 4185);
        assert(bi.temperature_c > 29.0 && bi.temperature_c < 30.0);
        assert(diag->sleep() == IDEVICE_OK);
        assert(diag->restart() == IDEVICE_OK);
        assert(diag->goodbye() == IDEVICE_OK);
    }

    /* 3. Installation Proxy */
    {
        auto ip = InstallProxyClient::connect(sess);
        assert(ip != nullptr);
        std::vector<InstalledAppInfo> all_apps, user_apps;
        assert(ip->browse_apps("Any", all_apps) == IDEVICE_OK);
        assert(all_apps.size() == 5);
        assert(ip->browse_apps("User", user_apps) == IDEVICE_OK);
        assert(user_apps.size() == 2);

        std::string js = InstallProxyClient::to_json(user_apps);
        assert(js.find("com.ciderbus.companion") != std::string::npos);
        std::string csv = InstallProxyClient::to_csv(user_apps);
        assert(csv.find("BundleID,DisplayName,Version,Type,Path") != std::string::npos);
        assert(csv.find("com.example.notes") != std::string::npos);
    }

    std::cout << "[PASS] test_syslog_diagnostics_and_apps\n";
}

} // namespace

int main() {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif

    test_lockdown_pairing_and_services();
    test_daemon_pair_record_store();
    test_afc_file_operations();
    test_syslog_diagnostics_and_apps();

    std::cout << "All CiderBus v1.2.0 feature tests PASSED.\n";
    return 0;
}
