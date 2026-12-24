/**
 * @file mock_transport.cpp
 * @brief Simulated Apple iDevice USB hardware backend (USBMux v1/v2, iBoot Recovery, SecureROM DFU).
 */

#include "mock_transport.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <sstream>

#include "../protocol/dfu.hpp"
#include "../protocol/plist.hpp"
#include "../protocol/usbmux_usb.hpp"

namespace idevice {

namespace {

class MockUsbDeviceHandle final : public UsbDeviceHandle {
public:
    MockUsbDeviceHandle(
        DeviceDescriptor desc,
        UsbEndpointInfo ep,
        MockDeviceConfig cfg,
        std::shared_ptr<MockDeviceTelemetry> stats)
        : desc_(std::move(desc)), ep_(ep), cfg_(std::move(cfg)), stats_(std::move(stats))
    {
        recovery_env_ = cfg_.recovery_env;
        dfu_state_ = cfg_.dfu_start_in_error ? dfu_state::DFU_ERROR : dfu_state::DFU_IDLE;
        dfu_status_ = cfg_.dfu_start_in_error ? 0x0Eu : 0x00u;
    }

    ~MockUsbDeviceHandle() override { close(); }

    const DeviceDescriptor& descriptor() const noexcept override { return desc_; }
    const UsbEndpointInfo& endpoints() const noexcept override { return ep_; }

    idevice_status_t select_configuration(uint8_t config_value) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return IDEVICE_ERR_CLOSED;
        ep_.configuration_value = config_value;
        return IDEVICE_OK;
    }

    idevice_status_t set_alt_setting(uint8_t interface_num, uint8_t alt_setting) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return IDEVICE_ERR_CLOSED;
        ep_.interface_number = interface_num;
        ep_.alt_setting = alt_setting;
        return IDEVICE_OK;
    }

    idevice_status_t bulk_write(
        std::span<const uint8_t> data,
        size_t& out_transferred,
        uint32_t /*timeout_ms*/,
        bool /*send_zlp*/) override
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return IDEVICE_ERR_CLOSED;
        out_transferred = data.size();

        if (desc_.mode == IDEVICE_MODE_RECOVERY) {
            stats_->recovery_uploaded_image.insert(
                stats_->recovery_uploaded_image.end(), data.begin(), data.end());
            return IDEVICE_OK;
        }

        if (desc_.mode == IDEVICE_MODE_NORMAL) {
            handle_usbmux_host_packet(data);
            return IDEVICE_OK;
        }

        return IDEVICE_ERR_UNSUPPORTED;
    }

    idevice_status_t bulk_read(
        std::span<uint8_t> buffer,
        size_t& out_transferred,
        uint32_t timeout_ms) override
    {
        out_transferred = 0;
        std::unique_lock<std::mutex> lk(mu_);
        if (!rx_cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms),
                             [&] { return closed_ || !in_packets_.empty(); })) {
            return IDEVICE_ERR_TIMEOUT;
        }
        if (closed_ && in_packets_.empty()) {
            return IDEVICE_ERR_CLOSED;
        }
        auto pkt = std::move(in_packets_.front());
        in_packets_.pop_front();

        const size_t n = std::min(buffer.size(), pkt.size());
        std::memcpy(buffer.data(), pkt.data(), n);
        out_transferred = n;
        return IDEVICE_OK;
    }

    idevice_status_t control_transfer(
        uint8_t request_type,
        uint8_t request,
        uint16_t value,
        uint16_t /*index*/,
        std::span<uint8_t> data,
        size_t& out_transferred,
        uint32_t /*timeout_ms*/) override
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (closed_) return IDEVICE_ERR_CLOSED;
        out_transferred = 0;

        if (desc_.mode == IDEVICE_MODE_RECOVERY) {
            return handle_recovery_control(request_type, request, data, out_transferred);
        }
        if (desc_.mode == IDEVICE_MODE_DFU || desc_.mode == IDEVICE_MODE_WTF) {
            return handle_dfu_control(request_type, request, value, data, out_transferred);
        }
        return IDEVICE_ERR_UNSUPPORTED;
    }

    idevice_status_t clear_halt(uint8_t /*endpoint*/) override {
        return closed_ ? IDEVICE_ERR_CLOSED : IDEVICE_OK;
    }

    idevice_status_t reset_device() override {
        return closed_ ? IDEVICE_ERR_CLOSED : IDEVICE_OK;
    }

    void close() override {
        {
            std::lock_guard<std::mutex> lk(mu_);
            closed_ = true;
        }
        rx_cv_.notify_all();
    }

private:
    struct SimConn {
        uint16_t host_port = 0;
        uint16_t dev_port  = 0;
        uint32_t dev_seq   = 1000;
        uint32_t host_seq  = 0;
    };

    void enqueue_mux_reply(uint32_t protocol, std::span<const uint8_t> payload, bool force_v1 = false) {
        std::vector<uint8_t> frame;
        if (force_v1 || negotiated_version_ == 1) {
            frame = mux_wire::encode_v1_packet(protocol, payload);
        } else {
            mux_wire::MuxHeader h{};
            h.protocol = protocol;
            h.magic    = mux_wire::V2_MAGIC;
            h.tx_seq   = dev_usb_tx_seq_++;
            h.rx_seq   = last_host_usb_seq_;
            frame = mux_wire::encode_v2_packet(h, payload);
        }
        if (cfg_.max_bulk_read_chunk > 0 && frame.size() > cfg_.max_bulk_read_chunk) {
            for (size_t off = 0; off < frame.size(); off += cfg_.max_bulk_read_chunk) {
                size_t len = std::min(cfg_.max_bulk_read_chunk, frame.size() - off);
                in_packets_.emplace_back(frame.begin() + static_cast<std::ptrdiff_t>(off),
                                         frame.begin() + static_cast<std::ptrdiff_t>(off + len));
            }
        } else {
            in_packets_.push_back(std::move(frame));
        }
        rx_cv_.notify_all();
    }

    void handle_usbmux_host_packet(std::span<const uint8_t> pkt) {
        mux_wire::MuxHeader hdr{};
        size_t hdr_len = 0;
        bool ok = false;

        if (negotiated_version_ == 2 && pkt.size() >= mux_wire::V2_HEADER_SIZE) {
            ok = mux_wire::decode_v2_header(pkt, hdr);
            if (ok) {
                hdr_len = mux_wire::V2_HEADER_SIZE;
                last_host_usb_seq_ = hdr.tx_seq;
            }
        }
        if (!ok) {
            ok = mux_wire::decode_v1_header(pkt, hdr);
            if (ok) hdr_len = mux_wire::V1_HEADER_SIZE;
        }
        if (!ok) return;

        auto payload = pkt.subspan(hdr_len, hdr.length - hdr_len);

        if (hdr.protocol == mux_wire::PROTO_VERSION) {
            mux_wire::VersionPayload req{};
            if (!mux_wire::decode_version_payload(payload, req)) return;

            mux_wire::VersionPayload reply{};
            reply.major   = std::min(req.major, cfg_.usbmux_version);
            reply.minor   = 0;
            reply.padding = 0;
            negotiated_version_ = reply.major;
            auto vp = mux_wire::encode_version_payload(reply);
            enqueue_mux_reply(mux_wire::PROTO_VERSION, vp, true);
            if (cfg_.send_proto_setup && negotiated_version_ >= 2) {
                static const uint8_t kSetupBody[] = {0x07, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04};
                enqueue_mux_reply(mux_wire::PROTO_SETUP, kSetupBody, false);
            }
            return;
        }

        if (hdr.protocol == mux_wire::PROTO_TCP) {
            mux_wire::TcpHeader tcp{};
            if (!mux_wire::decode_tcp_header(payload, tcp)) return;
            size_t tcp_hlen = static_cast<size_t>((tcp.off >> 4) & 0x0Fu) * 4u;
            if (tcp_hlen > payload.size()) return;
            auto data = payload.subspan(tcp_hlen);

            if (tcp.flags & mux_wire::TCP_SYN) {
                if (!cfg_.tcp_services.contains(tcp.dport)) {
                    /* Port closed -> send RST|ACK */
                    mux_wire::TcpHeader rst{};
                    rst.sport = tcp.dport;
                    rst.dport = tcp.sport;
                    rst.seq   = 0;
                    rst.ack   = tcp.seq + 1;
                    rst.flags = mux_wire::TCP_RST | mux_wire::TCP_ACK;
                    rst.win   = 0;
                    enqueue_mux_reply(mux_wire::PROTO_TCP, mux_wire::encode_tcp_segment(rst, {}));
                    return;
                }
                SimConn sc;
                sc.host_port = tcp.sport;
                sc.dev_port  = tcp.dport;
                sc.dev_seq   = 5000;
                sc.host_seq  = tcp.seq + 1;

                mux_wire::TcpHeader synack{};
                synack.sport = sc.dev_port;
                synack.dport = sc.host_port;
                synack.seq   = sc.dev_seq++;
                synack.ack   = sc.host_seq;
                synack.flags = mux_wire::TCP_SYN | mux_wire::TCP_ACK;
                synack.win   = static_cast<uint16_t>(mux_wire::DEFAULT_RX_WINDOW >> 8);
                conns_[sc.host_port] = sc;

                enqueue_mux_reply(mux_wire::PROTO_TCP, mux_wire::encode_tcp_segment(synack, {}));
                return;
            }

            auto it = conns_.find(tcp.sport);
            if (it == conns_.end()) return;
            SimConn& sc = it->second;

            if (tcp.flags & mux_wire::TCP_FIN) {
                sc.host_seq = tcp.seq + 1;
                mux_wire::TcpHeader finack{};
                finack.sport = sc.dev_port;
                finack.dport = sc.host_port;
                finack.seq   = sc.dev_seq++;
                finack.ack   = sc.host_seq;
                finack.flags = mux_wire::TCP_FIN | mux_wire::TCP_ACK;
                finack.win   = static_cast<uint16_t>(mux_wire::DEFAULT_RX_WINDOW >> 8);
                enqueue_mux_reply(mux_wire::PROTO_TCP, mux_wire::encode_tcp_segment(finack, {}));
                conns_.erase(it);
                return;
            }

            if (!data.empty()) {
                sc.host_seq = tcp.seq + static_cast<uint32_t>(data.size());
                /* First ACK the host's data */
                mux_wire::TcpHeader ack{};
                ack.sport = sc.dev_port;
                ack.dport = sc.host_port;
                ack.seq   = sc.dev_seq;
                ack.ack   = sc.host_seq;
                ack.flags = mux_wire::TCP_ACK;
                ack.win   = static_cast<uint16_t>(mux_wire::DEFAULT_RX_WINDOW >> 8);
                enqueue_mux_reply(mux_wire::PROTO_TCP, mux_wire::encode_tcp_segment(ack, {}));

                /* Invoke simulated iOS service handler (e.g., lockdownd) */
                auto svc_it = cfg_.tcp_services.find(sc.dev_port);
                if (svc_it != cfg_.tcp_services.end() && svc_it->second) {
                    auto resp = svc_it->second(data);
                    if (!resp.empty()) {
                        mux_wire::TcpHeader psh{};
                        psh.sport = sc.dev_port;
                        psh.dport = sc.host_port;
                        psh.seq   = sc.dev_seq;
                        psh.ack   = sc.host_seq;
                        psh.flags = mux_wire::TCP_ACK | mux_wire::TCP_PSH;
                        psh.win   = static_cast<uint16_t>(mux_wire::DEFAULT_RX_WINDOW >> 8);
                        sc.dev_seq += static_cast<uint32_t>(resp.size());
                        enqueue_mux_reply(mux_wire::PROTO_TCP, mux_wire::encode_tcp_segment(psh, resp));
                    }
                }
            }
        }
    }

    idevice_status_t handle_recovery_control(
        uint8_t request_type,
        uint8_t request,
        std::span<uint8_t> data,
        size_t& out_transferred)
    {
        if (request_type == IDEVICE_RECOVERY_REQ_CMD_TYPE && request == 0x00) {
            size_t len = 0;
            while (len < data.size() && data[len] != 0) ++len;
            std::string cmd(reinterpret_cast<const char*>(data.data()), len);
            stats_->recovery_commands.push_back(cmd);
            out_transferred = data.size();

            /* Parse getenv / setenv */
            if (cmd.rfind("getenv ", 0) == 0) {
                std::string key = cmd.substr(7);
                auto it = recovery_env_.find(key);
                last_getenv_result_ = (it != recovery_env_.end()) ? it->second : "";
            } else if (cmd.rfind("setenv ", 0) == 0) {
                std::string rest = cmd.substr(7);
                size_t sp = rest.find(' ');
                if (sp != std::string::npos) {
                    recovery_env_[rest.substr(0, sp)] = rest.substr(sp + 1);
                }
            }
            return IDEVICE_OK;
        }

        if (request_type == IDEVICE_USB_REQ_TYPE_VENDOR_IN && request == 0x00) {
            size_t n = std::min(data.size(), last_getenv_result_.size() + 1);
            if (n > 0) {
                std::memcpy(data.data(), last_getenv_result_.c_str(), n);
                data[n - 1] = '\0';
            }
            out_transferred = n;
            return IDEVICE_OK;
        }

        if (request_type == IDEVICE_RECOVERY_REQ_FILE_TYPE && request == 0x00) {
            stats_->recovery_uploaded_image.clear();
            out_transferred = 0;
            return IDEVICE_OK;
        }

        return IDEVICE_ERR_UNSUPPORTED;
    }

    idevice_status_t handle_dfu_control(
        uint8_t request_type,
        uint8_t request,
        uint16_t /*value*/,
        std::span<uint8_t> data,
        size_t& out_transferred)
    {
        if (request_type == IDEVICE_DFU_REQ_TYPE_OUT) {
            switch (request) {
            case IDEVICE_DFU_CLRSTATUS:
                dfu_status_ = 0;
                dfu_state_  = dfu_state::DFU_IDLE;
                out_transferred = 0;
                return IDEVICE_OK;
            case IDEVICE_DFU_ABORT:
                dfu_status_ = 0;
                dfu_state_  = dfu_state::DFU_IDLE;
                stats_->dfu_aborted = true;
                out_transferred = 0;
                return IDEVICE_OK;
            case IDEVICE_DFU_DNLOAD:
                if (dfu_state_ == dfu_state::DFU_ERROR) {
                    return IDEVICE_ERR_PROTOCOL;
                }
                if (data.empty()) {
                    dfu_state_ = dfu_state::DFU_MANIFEST_SYNC;
                    out_transferred = 0;
                } else {
                    stats_->dfu_uploaded_image.insert(
                        stats_->dfu_uploaded_image.end(), data.begin(), data.end());
                    stats_->dfu_blocks_received++;
                    dfu_state_ = dfu_state::DFU_DNLOAD_SYNC;
                    out_transferred = data.size();
                }
                return IDEVICE_OK;
            default:
                return IDEVICE_ERR_UNSUPPORTED;
            }
        }

        if (request_type == IDEVICE_DFU_REQ_TYPE_IN) {
            if (request == IDEVICE_DFU_GETSTATUS && data.size() >= 6) {
                /* Advance DFU 1.1 state machine on GETSTATUS */
                if (dfu_state_ == dfu_state::DFU_DNLOAD_SYNC) {
                    dfu_state_ = dfu_state::DFU_DNLOAD_IDLE;
                } else if (dfu_state_ == dfu_state::DFU_MANIFEST_SYNC) {
                    dfu_state_ = dfu_state::DFU_MANIFEST;
                } else if (dfu_state_ == dfu_state::DFU_MANIFEST) {
                    dfu_state_ = dfu_state::DFU_MANIFEST_WAIT_RESET;
                    stats_->dfu_manifest_completed = true;
                }
                data[0] = dfu_status_;
                data[1] = 1; /* 1 ms poll timeout for fast tests */
                data[2] = 0;
                data[3] = 0;
                data[4] = dfu_state_;
                data[5] = 0;
                out_transferred = 6;
                return IDEVICE_OK;
            }
            if (request == IDEVICE_DFU_GETSTATE && data.size() >= 1) {
                data[0] = dfu_state_;
                out_transferred = 1;
                return IDEVICE_OK;
            }
        }

        return IDEVICE_ERR_UNSUPPORTED;
    }

    DeviceDescriptor desc_;
    UsbEndpointInfo ep_;
    MockDeviceConfig cfg_;
    std::shared_ptr<MockDeviceTelemetry> stats_;

    std::mutex mu_;
    std::condition_variable rx_cv_;
    bool closed_ = false;

    uint32_t negotiated_version_ = 1;
    uint16_t dev_usb_tx_seq_     = 0;
    uint16_t last_host_usb_seq_  = 0;
    std::deque<std::vector<uint8_t>> in_packets_;
    std::unordered_map<uint16_t, SimConn> conns_;

    std::unordered_map<std::string, std::string> recovery_env_;
    std::string last_getenv_result_;

    uint8_t dfu_state_  = dfu_state::DFU_IDLE;
    uint8_t dfu_status_ = 0;
};

} // namespace

void MockUsbTransport::add_device(MockDeviceConfig cfg) {
    std::lock_guard<std::mutex> lk(mu_);
    Entry e;
    e.cfg   = std::move(cfg);
    e.stats = std::make_shared<MockDeviceTelemetry>();
    devices_[e.cfg.device_id] = std::move(e);
}

void MockUsbTransport::remove_device(uint32_t device_id) {
    std::lock_guard<std::mutex> lk(mu_);
    devices_.erase(device_id);
}

MockTcpServiceHandler MockUsbTransport::make_lockdownd_handler(
    std::string device_name,
    std::string product_type,
    std::string product_version,
    std::string udid,
    std::function<void()> on_enter_recovery)
{
    auto wrap_plist = [](const PlistValue& v) {
        std::string xml = plist_to_xml(v);
        std::vector<uint8_t> out(4 + xml.size());
        uint32_t n = static_cast<uint32_t>(xml.size());
        out[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
        out[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
        out[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
        out[3] = static_cast<uint8_t>(n & 0xFFu);
        std::memcpy(out.data() + 4, xml.data(), xml.size());
        return out;
    };

    struct LockState {
        std::mutex mu;
        std::set<std::string> paired_hosts;
        uint32_t next_session = 1;
    };
    auto state = std::make_shared<LockState>();

    return [device_name = std::move(device_name),
            product_type = std::move(product_type),
            product_version = std::move(product_version),
            udid = std::move(udid),
            on_enter_recovery = std::move(on_enter_recovery),
            state,
            wrap_plist](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};

        const auto* rval = parsed->find("Request");
        if (!rval || !rval->as_string()) return {};
        const std::string& r = *rval->as_string();

        if (r == "QueryType") {
            PlistDict resp;
            resp["Request"] = "QueryType";
            resp["Type"]    = "com.apple.mobile.lockdown";
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "EnterRecovery") {
            if (on_enter_recovery) on_enter_recovery();
            PlistDict resp;
            resp["Request"] = "EnterRecovery";
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "Pair") {
            std::string host_id;
            if (auto* pr = parsed->find("PairRecord"); pr && pr->find("HostID") && pr->find("HostID")->as_string()) {
                host_id = *pr->find("HostID")->as_string();
            }
            {
                std::lock_guard<std::mutex> lk(state->mu);
                if (!host_id.empty()) state->paired_hosts.insert(host_id);
            }
            PlistDict resp;
            resp["Request"]   = "Pair";
            const char* bag = "CIDERBUS-ESCROW-BAG-0001";
            resp["EscrowBag"] = PlistData(bag, bag + std::strlen(bag));
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "ValidatePair") {
            std::string host_id;
            if (auto* pr = parsed->find("PairRecord"); pr && pr->find("HostID") && pr->find("HostID")->as_string()) {
                host_id = *pr->find("HostID")->as_string();
            }
            bool ok = false;
            {
                std::lock_guard<std::mutex> lk(state->mu);
                ok = !host_id.empty() && state->paired_hosts.contains(host_id);
            }
            PlistDict resp;
            resp["Request"] = "ValidatePair";
            if (!ok) resp["Error"] = "InvalidHostID";
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "Unpair") {
            if (auto* pr = parsed->find("PairRecord"); pr && pr->find("HostID") && pr->find("HostID")->as_string()) {
                std::lock_guard<std::mutex> lk(state->mu);
                state->paired_hosts.erase(*pr->find("HostID")->as_string());
            }
            PlistDict resp;
            resp["Request"] = "Unpair";
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "StartSession") {
            std::string sid;
            {
                std::lock_guard<std::mutex> lk(state->mu);
                sid = "CIDERBUS-SESS-" + std::to_string(state->next_session++);
            }
            PlistDict resp;
            resp["Request"]          = "StartSession";
            resp["SessionID"]        = sid;
            resp["EnableSessionSSL"] = false;
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "StopSession") {
            PlistDict resp;
            resp["Request"] = "StopSession";
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "StartService") {
            const auto* svc_val = parsed->find("Service");
            std::string svc = (svc_val && svc_val->as_string()) ? *svc_val->as_string() : std::string{};
            uint16_t port = 0;
            if (svc == "com.apple.afc")                          port = 62079;
            else if (svc == "com.apple.syslog_relay")            port = 62080;
            else if (svc == "com.apple.mobile.diagnostics_relay") port = 62081;
            else if (svc == "com.apple.mobile.installation_proxy") port = 62082;

            PlistDict resp;
            resp["Request"] = "StartService";
            resp["Service"] = svc;
            if (port == 0) {
                resp["Error"] = "InvalidService";
            } else {
                resp["Port"]             = static_cast<int64_t>(port);
                resp["EnableServiceSSL"] = false;
            }
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "GetValue") {
            std::string domain;
            std::string key;
            if (auto* d = parsed->find("Domain"); d && d->as_string()) domain = *d->as_string();
            if (auto* k = parsed->find("Key"); k && k->as_string()) key = *k->as_string();

            PlistDict resp;
            resp["Request"] = "GetValue";
            if (!domain.empty()) resp["Domain"] = domain;
            if (!key.empty())    resp["Key"]    = key;

            if (domain == "com.apple.mobile.battery") {
                PlistDict bat;
                bat["BatteryCurrentCapacity"] = static_cast<int64_t>(87);
                bat["BatteryIsCharging"]      = true;
                bat["FullyCharged"]           = false;
                bat["ExternalConnected"]      = true;
                resp["Value"] = PlistValue(std::move(bat));
                return wrap_plist(PlistValue(std::move(resp)));
            }

            if (key == "DeviceName")           resp["Value"] = device_name;
            else if (key == "ProductType")     resp["Value"] = product_type;
            else if (key == "ProductVersion")  resp["Value"] = product_version;
            else if (key == "BuildVersion")    resp["Value"] = "22C150";
            else if (key == "HardwareModel")   resp["Value"] = "D73AP";
            else if (key == "SerialNumber")    resp["Value"] = "F2LCIDERBUS1";
            else if (key == "UniqueDeviceID")  resp["Value"] = udid;
            else if (key == "CPUArchitecture") resp["Value"] = "arm64e";
            else                               resp["Value"] = "";
            return wrap_plist(PlistValue(std::move(resp)));
        }

        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_afc_handler() {
    struct AfcNode {
        bool is_dir = false;
        std::vector<uint8_t> data;
        uint64_t mtime_ns = 1766540000000000000ULL;
    };
    struct OpenFile {
        std::string path;
        bool writable = false;
        size_t offset = 0;
    };
    struct AfcState {
        std::mutex mu;
        std::map<std::string, AfcNode> fs;
        std::unordered_map<uint64_t, OpenFile> handles;
        uint64_t next_handle = 1;
        std::vector<uint8_t> rx_buf;

        AfcState() {
            fs["/"]                    = {true, {}};
            fs["/DCIM"]                = {true, {}};
            fs["/DCIM/100APPLE"]       = {true, {}};
            fs["/Downloads"]           = {true, {}};
            fs["/Books"]               = {true, {}};
            fs["/Recordings"]          = {true, {}};

            const std::string img1 = "\xFF\xD8\xFF\xE0" "JFIF_CIDERBUS_MOCK_PHOTO_0001_DATA";
            fs["/DCIM/100APPLE/IMG_0001.JPG"] = {false, std::vector<uint8_t>(img1.begin(), img1.end())};
            const std::string img2 = "\x89PNG\r\n\x1A\n" "CIDERBUS_MOCK_SCREENSHOT_0002";
            fs["/DCIM/100APPLE/IMG_0002.PNG"] = {false, std::vector<uint8_t>(img2.begin(), img2.end())};
            const std::string welcome = "Welcome to CiderBus v1.2.0 AFC Virtual Storage!\r\nSupports Windows XP SP3 through Windows 11.\r\n";
            fs["/Downloads/CiderBus_Welcome.txt"] = {false, std::vector<uint8_t>(welcome.begin(), welcome.end())};
            const std::string guide = "CiderBus Explorer Shell Namespace & AFC Guide\r\n";
            fs["/Books/CiderBus_Guide.txt"] = {false, std::vector<uint8_t>(guide.begin(), guide.end())};
        }

        static std::string norm_path(std::string p) {
            for (char& c : p) if (c == '\\') c = '/';
            if (p.empty() || p[0] != '/') p.insert(p.begin(), '/');
            while (p.size() > 1 && p.back() == '/') p.pop_back();
            return p;
        }
    };

    auto st = std::make_shared<AfcState>();

    auto read_le64 = [](const uint8_t* p) -> uint64_t {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(p[i]) << (i * 8));
        return v;
    };
    auto write_le64 = [](uint8_t* p, uint64_t v) {
        for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    };
    auto make_pkt = [write_le64](uint64_t pkt_num, uint64_t op,
                                 std::span<const uint8_t> hdr_extra,
                                 std::span<const uint8_t> payload) {
        const uint64_t this_len   = 40 + hdr_extra.size();
        const uint64_t entire_len = this_len + payload.size();
        std::vector<uint8_t> out(static_cast<size_t>(entire_len), 0);
        std::memcpy(out.data(), "CFA6LPAA", 8);
        write_le64(out.data() + 8,  entire_len);
        write_le64(out.data() + 16, this_len);
        write_le64(out.data() + 24, pkt_num);
        write_le64(out.data() + 32, op);
        if (!hdr_extra.empty()) std::memcpy(out.data() + 40, hdr_extra.data(), hdr_extra.size());
        if (!payload.empty())   std::memcpy(out.data() + this_len, payload.data(), payload.size());
        return out;
    };
    auto make_status = [make_pkt, write_le64](uint64_t pkt_num, uint64_t code) {
        uint8_t body[8];
        write_le64(body, code);
        return make_pkt(pkt_num, 0x01 /* AFC_OP_STATUS */, body, {});
    };

    return [st, read_le64, write_le64, make_pkt, make_status](std::span<const uint8_t> incoming) -> std::vector<uint8_t> {
        std::lock_guard<std::mutex> lk(st->mu);
        st->rx_buf.insert(st->rx_buf.end(), incoming.begin(), incoming.end());
        if (st->rx_buf.size() < 40) return {};
        if (std::memcmp(st->rx_buf.data(), "CFA6LPAA", 8) != 0) {
            st->rx_buf.clear();
            return {};
        }
        const uint64_t entire_len = read_le64(st->rx_buf.data() + 8);
        const uint64_t this_len   = read_le64(st->rx_buf.data() + 16);
        const uint64_t pkt_num    = read_le64(st->rx_buf.data() + 24);
        const uint64_t op         = read_le64(st->rx_buf.data() + 32);
        if (entire_len < 40 || this_len < 40 || this_len > entire_len) {
            st->rx_buf.clear();
            return make_status(pkt_num, 7 /* INVALID_ARG */);
        }
        if (st->rx_buf.size() < entire_len) {
            return {}; /* Wait for remaining TCP segments */
        }

        std::vector<uint8_t> req_storage(
            st->rx_buf.begin(),
            st->rx_buf.begin() + static_cast<std::ptrdiff_t>(entire_len));
        st->rx_buf.erase(
            st->rx_buf.begin(),
            st->rx_buf.begin() + static_cast<std::ptrdiff_t>(entire_len));
        std::span<const uint8_t> req(req_storage);

        const uint8_t* hdr_body = req.data() + 40;
        const size_t   hdr_len  = static_cast<size_t>(this_len - 40);
        const uint8_t* payload  = req.data() + this_len;
        const size_t   pay_len  = static_cast<size_t>(entire_len - this_len);

        auto read_cstr = [&](size_t off = 0) -> std::string {
            if (off >= hdr_len) return {};
            size_t end = off;
            while (end < hdr_len && hdr_body[end] != 0) ++end;
            return std::string(reinterpret_cast<const char*>(hdr_body + off), end - off);
        };

        if (op == 0x03 /* READ_DIR */) {
            std::string dir = AfcState::norm_path(read_cstr());
            auto it = st->fs.find(dir);
            if (it == st->fs.end() || !it->second.is_dir) {
                return make_status(pkt_num, 8 /* OBJECT_NOT_FOUND */);
            }
            std::vector<uint8_t> out;
            auto add_name = [&](const std::string& n) {
                out.insert(out.end(), n.begin(), n.end());
                out.push_back(0);
            };
            add_name(".");
            add_name("..");
            const std::string prefix = (dir == "/") ? "/" : (dir + "/");
            for (const auto& [path, node] : st->fs) {
                if (path.size() <= prefix.size()) continue;
                if (path.compare(0, prefix.size(), prefix) != 0) continue;
                std::string rem = path.substr(prefix.size());
                if (rem.find('/') == std::string::npos) {
                    add_name(rem);
                }
            }
            return make_pkt(pkt_num, 0x02 /* DATA */, {}, out);
        }

        if (op == 0x0A /* GET_FILE_INFO */) {
            std::string p = AfcState::norm_path(read_cstr());
            auto it = st->fs.find(p);
            if (it == st->fs.end()) {
                return make_status(pkt_num, 8 /* OBJECT_NOT_FOUND */);
            }
            std::vector<uint8_t> out;
            auto kv = [&](const std::string& k, const std::string& v) {
                out.insert(out.end(), k.begin(), k.end()); out.push_back(0);
                out.insert(out.end(), v.begin(), v.end()); out.push_back(0);
            };
            kv("st_size",   std::to_string(it->second.is_dir ? 0 : it->second.data.size()));
            kv("st_blocks", "8");
            kv("st_nlink",  "1");
            kv("st_ifmt",   it->second.is_dir ? "S_IFDIR" : "S_IFREG");
            kv("st_mtime",  std::to_string(it->second.mtime_ns));
            return make_pkt(pkt_num, 0x02 /* DATA */, {}, out);
        }

        if (op == 0x0B /* GET_DEVINFO */) {
            std::vector<uint8_t> out;
            auto kv = [&](const std::string& k, const std::string& v) {
                out.insert(out.end(), k.begin(), k.end()); out.push_back(0);
                out.insert(out.end(), v.begin(), v.end()); out.push_back(0);
            };
            kv("Model",        "iPhone15,2");
            kv("FSTotalBytes", "256000000000");
            kv("FSFreeBytes",  "148320000000");
            kv("FSBlockSize",  "4096");
            return make_pkt(pkt_num, 0x02 /* DATA */, {}, out);
        }

        if (op == 0x09 /* MAKE_DIR */) {
            std::string p = AfcState::norm_path(read_cstr());
            st->fs[p] = {true, {}};
            return make_status(pkt_num, 0);
        }

        if (op == 0x08 /* REMOVE_PATH */) {
            std::string p = AfcState::norm_path(read_cstr());
            if (!st->fs.contains(p)) return make_status(pkt_num, 8);
            st->fs.erase(p);
            return make_status(pkt_num, 0);
        }

        if (op == 0x18 /* RENAME_PATH */) {
            std::string from = AfcState::norm_path(read_cstr(0));
            size_t next_off = 0;
            while (next_off < hdr_len && hdr_body[next_off] != 0) ++next_off;
            std::string to = AfcState::norm_path(read_cstr(next_off + 1));
            auto it = st->fs.find(from);
            if (it == st->fs.end()) return make_status(pkt_num, 8);
            st->fs[to] = std::move(it->second);
            st->fs.erase(it);
            return make_status(pkt_num, 0);
        }

        if (op == 0x0D /* FILE_OPEN */) {
            if (hdr_len < 9) return make_status(pkt_num, 7);
            uint64_t mode = read_le64(hdr_body);
            std::string p = AfcState::norm_path(read_cstr(8));
            bool writable = (mode >= 2);
            if (!writable) {
                auto it = st->fs.find(p);
                if (it == st->fs.end() || it->second.is_dir) return make_status(pkt_num, 8);
            } else {
                if (mode == 3 || mode == 4 || !st->fs.contains(p)) {
                    st->fs[p] = {false, {}};
                }
            }
            uint64_t h = st->next_handle++;
            st->handles[h] = {p, writable, 0};
            uint8_t hbuf[8];
            write_le64(hbuf, h);
            return make_pkt(pkt_num, 0x0E /* FILE_OPEN_RES */, hbuf, {});
        }

        if (op == 0x0F /* READ */) {
            if (hdr_len < 16) return make_status(pkt_num, 7);
            uint64_t h   = read_le64(hdr_body);
            uint64_t len = read_le64(hdr_body + 8);
            auto hit = st->handles.find(h);
            if (hit == st->handles.end()) return make_status(pkt_num, 7);
            auto fit = st->fs.find(hit->second.path);
            if (fit == st->fs.end()) return make_status(pkt_num, 8);
            const auto& data = fit->second.data;
            if (hit->second.offset >= data.size()) {
                return make_pkt(pkt_num, 0x02 /* DATA */, {}, {});
            }
            size_t avail = std::min<size_t>(static_cast<size_t>(len), data.size() - hit->second.offset);
            std::vector<uint8_t> chunk(
                data.begin() + static_cast<std::ptrdiff_t>(hit->second.offset),
                data.begin() + static_cast<std::ptrdiff_t>(hit->second.offset + avail));
            hit->second.offset += avail;
            return make_pkt(pkt_num, 0x02 /* DATA */, {}, chunk);
        }

        if (op == 0x10 /* WRITE */) {
            if (hdr_len < 8) return make_status(pkt_num, 7);
            uint64_t h = read_le64(hdr_body);
            auto hit = st->handles.find(h);
            if (hit == st->handles.end() || !hit->second.writable) return make_status(pkt_num, 10);
            auto& vec = st->fs[hit->second.path].data;
            vec.insert(vec.end(), payload, payload + pay_len);
            hit->second.offset = vec.size();
            uint8_t ack[8];
            write_le64(ack, pay_len);
            return make_pkt(pkt_num, 0x11 /* WRITE_ACK */, ack, {});
        }

        if (op == 0x14 /* FILE_CLOSE */) {
            if (hdr_len >= 8) {
                st->handles.erase(read_le64(hdr_body));
            }
            return make_status(pkt_num, 0);
        }

        return make_status(pkt_num, 1 /* OP_NOT_SUPPORTED */);
    };
}

MockTcpServiceHandler MockUsbTransport::make_syslog_handler() {
    auto seq = std::make_shared<std::atomic<uint32_t>>(0);
    return [seq](std::span<const uint8_t> /*req*/) -> std::vector<uint8_t> {
        uint32_t n = seq->fetch_add(1);
        std::vector<std::string> lines = {
            "Dec 24 04:50:01 CiderBus-iPhone lockdownd[54] <Notice>: Client CiderBus connected over USBMux v2 (batch " + std::to_string(n) + ")",
            "Dec 24 04:50:01 CiderBus-iPhone SpringBoard[68] <Notice>: Display backlight active, battery=87% (charging)",
            "Dec 24 04:50:02 CiderBus-iPhone kernel[0] <Notice>: AppleUSBDeviceMux: bulk pipe active (512B high-speed)",
            "Dec 24 04:50:02 CiderBus-iPhone afcd[142] <Notice>: AFC service ready on /var/mobile/Media",
        };
        std::vector<uint8_t> out;
        for (const auto& l : lines) {
            out.insert(out.end(), l.begin(), l.end());
            out.push_back('\n');
            out.push_back('\0');
        }
        return out;
    };
}

MockTcpServiceHandler MockUsbTransport::make_diagnostics_handler() {
    auto wrap_plist = [](const PlistValue& v) {
        std::string xml = plist_to_xml(v);
        std::vector<uint8_t> out(4 + xml.size());
        uint32_t n = static_cast<uint32_t>(xml.size());
        out[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
        out[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
        out[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
        out[3] = static_cast<uint8_t>(n & 0xFFu);
        std::memcpy(out.data() + 4, xml.data(), xml.size());
        return out;
    };

    return [wrap_plist](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* rv = parsed->find("Request");
        if (!rv || !rv->as_string()) return {};
        const std::string& r = *rv->as_string();

        PlistDict resp;
        resp["Status"] = "Success";

        if (r == "GasGauge" || r == "IORegistry") {
            PlistDict gg;
            gg["CycleCount"]            = static_cast<int64_t>(142);
            gg["DesignCapacity"]        = static_cast<int64_t>(3279);
            gg["NominalChargeCapacity"] = static_cast<int64_t>(3180);
            gg["CurrentCapacity"]       = static_cast<int64_t>(87);
            gg["Voltage"]               = static_cast<int64_t>(4185);
            gg["Temperature"]           = static_cast<int64_t>(2940); /* 29.40 C */
            gg["IsCharging"]            = true;
            gg["ExternalConnected"]     = true;
            gg["FullyCharged"]          = false;

            PlistDict diag;
            diag["GasGauge"] = PlistValue(std::move(gg));
            resp["Diagnostics"] = PlistValue(std::move(diag));
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (r == "Restart" || r == "Shutdown" || r == "Sleep" || r == "Goodbye") {
            return wrap_plist(PlistValue(std::move(resp)));
        }

        resp["Status"] = "UnknownRequest";
        return wrap_plist(PlistValue(std::move(resp)));
    };
}

MockTcpServiceHandler MockUsbTransport::make_install_proxy_handler() {
    auto wrap_plist = [](const PlistValue& v) {
        std::string xml = plist_to_xml(v);
        std::vector<uint8_t> out(4 + xml.size());
        uint32_t n = static_cast<uint32_t>(xml.size());
        out[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
        out[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
        out[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
        out[3] = static_cast<uint8_t>(n & 0xFFu);
        std::memcpy(out.data() + 4, xml.data(), xml.size());
        return out;
    };

    return [wrap_plist](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* cmd = parsed->find("Command");
        if (!cmd || !cmd->as_string() || *cmd->as_string() != "Browse") return {};

        std::string app_type = "Any";
        if (auto* opts = parsed->find("ClientOptions"); opts && opts->is_dict()) {
            if (auto* t = opts->find("ApplicationType"); t && t->as_string()) {
                app_type = *t->as_string();
            }
        }

        struct MockApp { const char* id; const char* name; const char* ver; const char* type; const char* path; };
        static const MockApp kApps[] = {
            {"com.apple.mobilesafari", "Safari",         "18.2",  "System", "/Applications/MobileSafari.app"},
            {"com.apple.camera",       "Camera",         "18.2",  "System", "/Applications/Camera.app"},
            {"com.apple.Preferences",  "Settings",       "18.2",  "System", "/Applications/Preferences.app"},
            {"com.ciderbus.companion", "CiderBus Demo",  "1.2.0", "User",   "/var/containers/Bundle/Application/CIDERBUS/CiderBus.app"},
            {"com.example.notes",      "Quick Notes",    "3.4.1", "User",   "/var/containers/Bundle/Application/NOTES/QuickNotes.app"},
        };

        PlistArray list;
        for (const auto& a : kApps) {
            if (app_type != "Any" && app_type != a.type) continue;
            PlistDict item;
            item["CFBundleIdentifier"]         = a.id;
            item["CFBundleDisplayName"]        = a.name;
            item["CFBundleShortVersionString"] = a.ver;
            item["CFBundleVersion"]            = a.ver;
            item["ApplicationType"]            = a.type;
            item["Path"]                       = a.path;
            list.emplace_back(std::move(item));
        }

        PlistDict batch;
        batch["Status"]       = "BrowsingApplications";
        batch["CurrentIndex"] = static_cast<int64_t>(0);
        batch["CurrentAmount"] = static_cast<int64_t>(list.size());
        batch["CurrentList"]  = PlistValue(std::move(list));

        PlistDict done;
        done["Status"] = "Complete";

        auto p1 = wrap_plist(PlistValue(std::move(batch)));
        auto p2 = wrap_plist(PlistValue(std::move(done)));
        p1.insert(p1.end(), p2.begin(), p2.end());
        return p1;
    };
}

void MockUsbTransport::attach_v12_services(
    MockDeviceConfig& cfg,
    std::string device_name,
    std::string product_type,
    std::string product_version,
    std::string udid)
{
    cfg.tcp_services[62078] = make_lockdownd_handler(
        std::move(device_name), std::move(product_type), std::move(product_version), std::move(udid));
    cfg.tcp_services[62079] = make_afc_handler();
    cfg.tcp_services[62080] = make_syslog_handler();
    cfg.tcp_services[62081] = make_diagnostics_handler();
    cfg.tcp_services[62082] = make_install_proxy_handler();
    cfg.tcp_services[22] = [](std::span<const uint8_t> req) {
        std::string resp = "SSH-2.0-OpenSSH_CiderBusMock\r\n" +
                           std::string(reinterpret_cast<const char*>(req.data()), req.size());
        return std::vector<uint8_t>(resp.begin(), resp.end());
    };
}

std::shared_ptr<MockUsbTransport> MockUsbTransport::create_demo_transport() {
    auto mock = std::make_shared<MockUsbTransport>();

    MockDeviceConfig normal;
    normal.device_id  = 1;
    normal.product_id = IDEVICE_PID_IOS_COMPOSITE;
    normal.serial     = "00008110001A2B3C4D5E6F7A";
    attach_v12_services(normal, "CiderBus Test iPhone", "iPhone15,2", "18.2", "00008110-001A2B3C4D5E6F7A");
    mock->add_device(std::move(normal));

    MockDeviceConfig rec;
    rec.device_id  = 2;
    rec.product_id = IDEVICE_PID_RECOVERY_V2;
    rec.serial     = "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:001A2B3C4D5E6F7A IBFL:3C SRNM:[F2LXYZ1234]";
    rec.recovery_env["auto-boot"]     = "false";
    rec.recovery_env["build-version"] = "iBoot-8419.80.7";
    mock->add_device(std::move(rec));

    MockDeviceConfig dfu;
    dfu.device_id  = 3;
    dfu.product_id = IDEVICE_PID_DFU;
    dfu.serial     = "CPID:8110 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:001A2B3C4D5E6F7A IBFL:3C SRTG:[iBoot-6338.0.0.200.19]";
    mock->add_device(std::move(dfu));

    return mock;
}

std::shared_ptr<MockDeviceTelemetry> MockUsbTransport::telemetry(uint32_t device_id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = devices_.find(device_id);
    return (it != devices_.end()) ? it->second.stats : nullptr;
}

std::vector<DeviceDescriptor> MockUsbTransport::enumerate() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<DeviceDescriptor> out;
    out.reserve(devices_.size());

    for (const auto& [id, entry] : devices_) {
        DeviceDescriptor d;
        d.device_id      = entry.cfg.device_id;
        d.vendor_id      = IDEVICE_APPLE_VID;
        d.product_id     = entry.cfg.product_id;
        d.bcd_device     = 0x1500;
        d.bus_number     = 1;
        d.device_address = static_cast<uint8_t>(entry.cfg.device_id & 0x7Fu);
        d.mode           = idevice_mode_from_pid(d.vendor_id, d.product_id);
        d.serial         = entry.cfg.serial;
        d.meta           = SerialMetadata::parse(d.serial);
        out.push_back(std::move(d));
    }
    return out;
}

std::unique_ptr<UsbDeviceHandle> MockUsbTransport::open(
    uint32_t device_id,
    idevice_status_t* out_err)
{
    std::lock_guard<std::mutex> lk(mu_);
    auto it = devices_.find(device_id);
    if (it == devices_.end()) {
        if (out_err) *out_err = IDEVICE_ERR_NOT_FOUND;
        return nullptr;
    }

    const auto& cfg = it->second.cfg;
    DeviceDescriptor d;
    d.device_id      = cfg.device_id;
    d.vendor_id      = IDEVICE_APPLE_VID;
    d.product_id     = cfg.product_id;
    d.bcd_device     = 0x1500;
    d.bus_number     = 1;
    d.device_address = static_cast<uint8_t>(cfg.device_id & 0x7Fu);
    d.mode           = idevice_mode_from_pid(d.vendor_id, d.product_id);
    d.serial         = cfg.serial;
    d.meta           = SerialMetadata::parse(d.serial);

    UsbEndpointInfo ep;
    if (d.mode == IDEVICE_MODE_NORMAL) {
        ep.configuration_value = 4;
        ep.interface_number    = 1;
        ep.bulk_in_ep          = 0x85;
        ep.bulk_out_ep         = 0x04;
    } else {
        ep.configuration_value = 1;
        ep.interface_number    = 0;
        ep.bulk_out_ep         = (d.mode == IDEVICE_MODE_RECOVERY) ? IDEVICE_RECOVERY_BULK_OUT_EP : 0;
    }

    if (out_err) *out_err = IDEVICE_OK;
    return std::make_unique<MockUsbDeviceHandle>(std::move(d), ep, cfg, it->second.stats);
}

} // namespace idevice
