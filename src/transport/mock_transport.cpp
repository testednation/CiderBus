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
#include "../protocol/screenshotr.hpp"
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
        std::string device_name;
        std::string activation_state = "Activated";
        bool wifi_sync_enabled = true;
        bool backup_encrypted  = false;
        bool skip_setup_assistant = false;
        std::map<std::string, bool> accessibility = {
            {"AssistiveTouch", false},
            {"VoiceOver", false},
            {"Zoom", false},
            {"SmartInvert", false},
            {"ClassicInvert", false},
            {"BoldText", false},
            {"Grayscale", false},
            {"ReduceTransparency", false}
        };
    };
    auto state = std::make_shared<LockState>();
    state->device_name = std::move(device_name);

    return [product_type = std::move(product_type),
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
            if (svc == "com.apple.afc")                               port = 62079;
            else if (svc == "com.apple.syslog_relay")                 port = 62080;
            else if (svc == "com.apple.mobile.diagnostics_relay")     port = 62081;
            else if (svc == "com.apple.mobile.installation_proxy")    port = 62082;
            else if (svc == "com.apple.mobilebackup2")                port = 62083;
            else if (svc == "com.apple.mobile.house_arrest")          port = 62084;
            else if (svc == "com.apple.mobile.screenshotr")           port = 62085;
            else if (svc == "com.apple.crashreportcopymobile")        port = 62086;
            else if (svc == "com.apple.mobile.mobile_image_mounter")  port = 62087;
            else if (svc == "com.apple.instruments.remoteserver")     port = 62088;
            else if (svc == "com.apple.misagent")                     port = 62089;
            else if (svc == "com.apple.dt.simulatelocation")          port = 62090;
            else if (svc == "com.apple.mobilesync")                   port = 62091;
            else if (svc == "com.apple.springboardservices")          port = 62092;
            else if (svc == "com.apple.afc2" || svc == "com.apple.afc2d") port = 62093;
            else if (svc == "com.apple.mobile.mobile_obliteration")   port = 62094;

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

        if (r == "SetValue") {
            std::string domain, key;
            if (auto* d = parsed->find("Domain"); d && d->as_string()) domain = *d->as_string();
            if (auto* k = parsed->find("Key"); k && k->as_string()) key = *k->as_string();
            const auto* val = parsed->find("Value");
            {
                std::lock_guard<std::mutex> lk(state->mu);
                if (key == "DeviceName" && val && val->as_string()) state->device_name = *val->as_string();
                else if (key == "ActivationState" && val && val->as_string()) state->activation_state = *val->as_string();
                else if (domain == "com.apple.mobile.wireless_lockdown" && key == "EnableWifiConnections" && val && val->as_bool()) {
                    state->wifi_sync_enabled = *val->as_bool();
                } else if (domain == "com.apple.mobile.backup" && key == "WillEncrypt" && val && val->as_bool()) {
                    state->backup_encrypted = *val->as_bool();
                } else if (domain == "com.apple.Accessibility" && !key.empty() && val && val->as_bool()) {
                    state->accessibility[key] = *val->as_bool();
                } else if (domain == "com.apple.purplebuddy" && key == "SetupDone" && val && val->as_bool()) {
                    state->skip_setup_assistant = *val->as_bool();
                }
            }
            PlistDict resp;
            resp["Request"] = "SetValue";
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
            if (domain == "com.apple.Accessibility") {
                std::lock_guard<std::mutex> lk(state->mu);
                if (!key.empty()) {
                    auto it = state->accessibility.find(key);
                    resp["Value"] = (it != state->accessibility.end()) ? it->second : false;
                } else {
                    PlistDict ax;
                    for (const auto& kv : state->accessibility) ax[kv.first] = kv.second;
                    resp["Value"] = PlistValue(std::move(ax));
                }
                return wrap_plist(PlistValue(std::move(resp)));
            }
            if (domain == "com.apple.purplebuddy" && key == "SetupDone") {
                std::lock_guard<std::mutex> lk(state->mu);
                resp["Value"] = state->skip_setup_assistant;
                return wrap_plist(PlistValue(std::move(resp)));
            }
            if (domain == "com.apple.mobile.wireless_lockdown" && key == "EnableWifiConnections") {
                std::lock_guard<std::mutex> lk(state->mu);
                resp["Value"] = state->wifi_sync_enabled;
                return wrap_plist(PlistValue(std::move(resp)));
            }
            if (domain == "com.apple.mobile.backup" && key == "WillEncrypt") {
                std::lock_guard<std::mutex> lk(state->mu);
                resp["Value"] = state->backup_encrypted;
                return wrap_plist(PlistValue(std::move(resp)));
            }

            if (key == "DeviceName") {
                std::lock_guard<std::mutex> lk(state->mu);
                resp["Value"] = state->device_name;
            } else if (key == "ActivationState") {
                std::lock_guard<std::mutex> lk(state->mu);
                resp["Value"] = state->activation_state;
            }
            else if (key == "ProductType")     resp["Value"] = product_type;
            else if (key == "ProductVersion")  resp["Value"] = product_version;
            else if (key == "BuildVersion")    resp["Value"] = "22C150";
            else if (key == "HardwareModel")   resp["Value"] = "D73AP";
            else if (key == "SerialNumber")    resp["Value"] = "F2LCIDERBUS1";
            else if (key == "UniqueDeviceID")  resp["Value"] = udid;
            else if (key == "CPUArchitecture") resp["Value"] = "arm64e";
            else if (key == "ModelNumber")     resp["Value"] = "MQ9T3";
            else if (key == "RegionInfo")      resp["Value"] = "LL/A";
            else if (key == "DeviceColor")     resp["Value"] = "Space Black";
            else if (key == "WiFiAddress")     resp["Value"] = "A4:83:E7:2B:91:04";
            else if (key == "BluetoothAddress") resp["Value"] = "A4:83:E7:2B:91:05";
            else if (key == "EthernetAddress") resp["Value"] = "A4:83:E7:2B:91:06";
            else if (key == "InternationalMobileEquipmentIdentity") resp["Value"] = "354812095612345";
            else if (key == "IntegratedCircuitCardIdentity")        resp["Value"] = "89014103211118510720";
            else if (key == "BasebandVersion") resp["Value"] = "3.20.05";
            else if (key == "MLBSerialNumber") resp["Value"] = "C02348100ABC1234A";
            else if (key == "TotalDiskCapacity") resp["Value"] = static_cast<int64_t>(256000000000LL);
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
            fs["/"]                         = {true, {}};
            fs["/DCIM"]                     = {true, {}};
            fs["/DCIM/100APPLE"]            = {true, {}};
            fs["/Downloads"]                = {true, {}};
            fs["/Books"]                    = {true, {}};
            fs["/Books/Audiobooks"]         = {true, {}};
            fs["/PhotoData"]                = {true, {}};
            fs["/PhotoData/Caches"]         = {true, {}};
            fs["/PublicStaging"]            = {true, {}};
            fs["/Recordings"]               = {true, {}};
            fs["/iTunes_Control"]           = {true, {}};
            fs["/iTunes_Control/iTunes"]    = {true, {}};
            fs["/iTunes_Control/Music"]     = {true, {}};
            fs["/iTunes_Control/Music/F00"] = {true, {}};
            fs["/iTunes_Control/Ringtones"] = {true, {}};

            const std::string img1 = "\xFF\xD8\xFF\xE0" "JFIF_CIDERBUS_MOCK_PHOTO_0001_DATA";
            fs["/DCIM/100APPLE/IMG_0001.JPG"] = {false, std::vector<uint8_t>(img1.begin(), img1.end())};
            fs["/DCIM/100APPLE/IMG_0002.PNG"] = {false, ScreenshotClient::make_demo_png(96, 96)};
            const std::string welcome = "Welcome to CiderBus v1.4.0 AFC Virtual Storage!\r\nSupports Windows XP SP3 through Windows 11.\r\n";
            fs["/Downloads/CiderBus_Welcome.txt"] = {false, std::vector<uint8_t>(welcome.begin(), welcome.end())};
            const std::string guide = "CiderBus v1.4.0 Explorer Shell Namespace & iTunes Sync Guide\r\n";
            fs["/Books/CiderBus_Guide.txt"] = {false, std::vector<uint8_t>(guide.begin(), guide.end())};
            const std::string rt = "M4R_CIDERBUS_CHIME_RINGTONE_DEMO";
            fs["/iTunes_Control/Ringtones/CiderChime.m4r"] = {false, std::vector<uint8_t>(rt.begin(), rt.end())};
            fs["/PhotoData/Caches/thumb_cache.tmp"] = {false, std::vector<uint8_t>(4096, 0x5A)};
            fs["/PublicStaging/stale_ota_chunk.tmp"] = {false, std::vector<uint8_t>(8192, 0x3C)};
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

        if (r == "GasGauge" || r == "IORegistry" || r == "MobileGestalt") {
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
            gg["Serial"]                = "F8Y342100ABBAT01";

            PlistDict mg;
            mg["FactoryBatterySerial"]     = "F8Y342100ABBAT01";
            mg["LiveBatterySerial"]        = "F8Y342100ABBAT01";
            mg["FactoryFrontCameraSerial"] = "FCAM-G9P34100881A";
            mg["LiveFrontCameraSerial"]    = "FCAM-G9P34100881A";
            mg["FactoryRearCameraSerial"]  = "RCAM-H2Q34100992B";
            mg["LiveRearCameraSerial"]     = "RCAM-H2Q34100992B";
            mg["FactoryBiometricSerial"]   = "PEARL-771A0091FF02";
            mg["LiveBiometricSerial"]      = "PEARL-771A0091FF02";
            mg["FactoryScreenSerial"]      = "G9N34100OLED7721";
            mg["LiveScreenSerial"]         = "G9N34100OLED7721";
            mg["FactoryMainboardSerial"]   = "C02348100ABC1234A";
            mg["LiveMainboardSerial"]      = "C02348100ABC1234A";
            mg["FactoryCapacityGB"]        = static_cast<int64_t>(256);
            mg["LiveCapacityGB"]           = static_cast<int64_t>(256);
            mg["WiFiRSSI"]                 = static_cast<int64_t>(-52);
            mg["NandHealthPct"]            = static_cast<int64_t>(98);
            mg["CarrierName"]              = "CiderWireless 5G";
            mg["BiometricType"]            = "FaceID";

            PlistDict diag;
            diag["GasGauge"]      = PlistValue(std::move(gg));
            diag["MobileGestalt"] = PlistValue(std::move(mg));
            resp["Diagnostics"]   = PlistValue(std::move(diag));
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

    struct MockAppEntry {
        std::string id, name, ver, type, path;
        bool sharing = false;
    };
    struct State {
        std::mutex mu;
        std::vector<MockAppEntry> apps = {
            {"com.apple.mobilesafari", "Safari",        "18.2",  "System", "/Applications/MobileSafari.app", false},
            {"com.apple.camera",       "Camera",        "18.2",  "System", "/Applications/Camera.app", false},
            {"com.apple.Preferences",  "Settings",      "18.2",  "System", "/Applications/Preferences.app", false},
            {"com.ciderbus.companion", "CiderBus Demo", "1.3.0", "User",   "/var/containers/Bundle/Application/CIDERBUS/CiderBus.app", true},
            {"com.example.notes",      "Quick Notes",   "3.4.1", "User",   "/var/containers/Bundle/Application/NOTES/QuickNotes.app", true},
        };
    };
    auto st = std::make_shared<State>();

    return [wrap_plist, st](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* cmd = parsed->find("Command");
        if (!cmd || !cmd->as_string()) return {};
        const std::string& c = *cmd->as_string();

        std::lock_guard<std::mutex> lk(st->mu);

        if (c == "Browse") {
            std::string app_type = "Any";
            if (auto* opts = parsed->find("ClientOptions"); opts && opts->is_dict()) {
                if (auto* t = opts->find("ApplicationType"); t && t->as_string()) app_type = *t->as_string();
            }
            PlistArray list;
            for (const auto& a : st->apps) {
                if (app_type != "Any" && app_type != a.type) continue;
                PlistDict item;
                item["CFBundleIdentifier"]         = a.id;
                item["CFBundleDisplayName"]        = a.name;
                item["CFBundleShortVersionString"] = a.ver;
                item["CFBundleVersion"]            = a.ver;
                item["ApplicationType"]            = a.type;
                item["Path"]                       = a.path;
                item["UIFileSharingEnabled"]       = a.sharing;
                list.emplace_back(std::move(item));
            }
            PlistDict batch;
            batch["Status"]        = "BrowsingApplications";
            batch["CurrentIndex"]  = static_cast<int64_t>(0);
            batch["CurrentAmount"] = static_cast<int64_t>(list.size());
            batch["CurrentList"]   = PlistValue(std::move(list));
            PlistDict done;
            done["Status"] = "Complete";
            auto p1 = wrap_plist(PlistValue(std::move(batch)));
            auto p2 = wrap_plist(PlistValue(std::move(done)));
            p1.insert(p1.end(), p2.begin(), p2.end());
            return p1;
        }

        if (c == "Install") {
            std::string pkg = "app.ipa";
            if (auto* p = parsed->find("PackagePath"); p && p->as_string()) pkg = *p->as_string();
            auto slash = pkg.find_last_of('/');
            std::string base = (slash != std::string::npos) ? pkg.substr(slash + 1) : pkg;
            auto dot = base.rfind('.');
            if (dot != std::string::npos) base = base.substr(0, dot);
            if (base.empty()) base = "sideloaded";
            std::string bid = "com.sideload." + base;
            st->apps.push_back({bid, base, "1.0.0", "User", "/var/containers/Bundle/Application/" + base + ".app", true});
            PlistDict prog; prog["Status"] = "InstallingApplication"; prog["PercentComplete"] = static_cast<int64_t>(65);
            PlistDict done; done["Status"] = "Complete";
            auto p1 = wrap_plist(PlistValue(std::move(prog)));
            auto p2 = wrap_plist(PlistValue(std::move(done)));
            p1.insert(p1.end(), p2.begin(), p2.end());
            return p1;
        }

        if (c == "Uninstall") {
            std::string bid;
            if (auto* p = parsed->find("ApplicationIdentifier"); p && p->as_string()) bid = *p->as_string();
            st->apps.erase(std::remove_if(st->apps.begin(), st->apps.end(),
                [&](const MockAppEntry& e) { return e.id == bid; }), st->apps.end());
            PlistDict done; done["Status"] = "Complete";
            return wrap_plist(PlistValue(std::move(done)));
        }

        if (c == "Archive") {
            PlistDict done; done["Status"] = "Complete";
            return wrap_plist(PlistValue(std::move(done)));
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_mobilebackup2_handler(
    std::string device_name, std::string product_type, std::string product_version)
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

    return [wrap_plist, device_name = std::move(device_name),
            product_type = std::move(product_type),
            product_version = std::move(product_version)](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_array() || parsed->as_array()->empty()) return {};
        const auto& arr = *parsed->as_array();
        const auto* tag = arr[0].as_string();
        if (!tag) return {};

        if (*tag == "DLMessageVersionExchange") {
            PlistArray resp;
            resp.emplace_back("DLMessageVersionExchange");
            resp.emplace_back("DLVersionsOk");
            resp.emplace_back(static_cast<int64_t>(2));
            resp.emplace_back(static_cast<int64_t>(1));
            return wrap_plist(PlistValue(std::move(resp)));
        }

        if (*tag == "DLMessageProcessMessage" && arr.size() >= 2 && arr[1].is_dict()) {
            const auto* m = arr[1].find("MessageName");
            std::string mname = (m && m->as_string()) ? *m->as_string() : "";
            if (mname == "Backup") {
                PlistArray files;
                auto add_file = [&](const char* dom, const char* rp, const std::string& content) {
                    PlistDict f;
                    f["Domain"]       = dom;
                    f["RelativePath"] = rp;
                    f["Data"]         = std::vector<uint8_t>(content.begin(), content.end());
                    files.emplace_back(std::move(f));
                };
                add_file("HomeDomain", "Library/Preferences/com.apple.springboard.plist", "SpringBoard Backup Snapshot Data");
                add_file("CameraRollDomain", "Media/DCIM/100APPLE/IMG_0001.JPG", "MOCK_BACKUP_PHOTO_BYTES");
                add_file("AppDomain-com.ciderbus.companion", "Documents/Notes.txt", "CiderBus v1.3.0 Backup Test Notes\r\n");

                PlistDict resp;
                resp["Status"]         = "BackupComplete";
                resp["DeviceName"]     = device_name;
                resp["ProductType"]    = product_type;
                resp["ProductVersion"] = product_version;
                resp["Timestamp"]      = "2026-12-24T20:00:00Z";
                resp["IsEncrypted"]    = false;
                resp["Files"]          = PlistValue(std::move(files));
                return wrap_plist(PlistValue(std::move(resp)));
            }
            if (mname == "Restore") {
                PlistDict resp;
                resp["Status"] = "RestoreComplete";
                return wrap_plist(PlistValue(std::move(resp)));
            }
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_house_arrest_handler() {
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

    /* Per-connection state: starts with HouseArrest plist handshake, then switches to AFC */
    auto inner_afc = make_afc_handler();
    auto vended = std::make_shared<std::atomic<bool>>(false);

    return [wrap_plist, inner_afc, vended](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        /* Detect AFC magic "CFA6LPAA" vs initial plist handshake */
        if (req.size() >= 8 && std::memcmp(req.data(), "CFA6LPAA", 8) == 0) {
            return inner_afc(req);
        }
        if (req.size() > 4) {
            auto parsed = plist_parse(req.subspan(4));
            if (parsed && parsed->is_dict() && parsed->find("Command")) {
                vended->store(true);
                PlistDict resp;
                resp["Status"] = "Complete";
                return wrap_plist(PlistValue(std::move(resp)));
            }
        }
        if (vended->load()) return inner_afc(req);
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_screenshotr_handler() {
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
        if (!parsed || !parsed->is_array() || parsed->as_array()->empty()) return {};
        const auto& arr = *parsed->as_array();
        const auto* tag = arr[0].as_string();
        if (!tag) return {};

        if (*tag == "DLMessageVersionExchange") {
            PlistArray resp;
            resp.emplace_back("DLMessageVersionExchange");
            resp.emplace_back("DLVersionsOk");
            resp.emplace_back(static_cast<int64_t>(400));
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (*tag == "DLMessageProcessMessage") {
            PlistDict body;
            body["MessageType"]    = "ScreenShotReply";
            body["ScreenShotData"] = ScreenshotClient::make_demo_png(64, 112);
            PlistArray resp;
            resp.emplace_back("DLMessageProcessMessage");
            resp.emplace_back(std::move(body));
            return wrap_plist(PlistValue(std::move(resp)));
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_crash_report_handler() {
    /* Reuses AFC framing with pre-populated realistic .ips / .crash files */
    auto inner = make_afc_handler();
    /* Populate crash report files cleanly using a dedicated AFC-compatible handler */
    struct Node { bool is_dir = false; std::vector<uint8_t> data; };
    struct Handle { std::string path; size_t offset = 0; };
    struct State {
        std::mutex mu;
        std::map<std::string, Node> fs;
        std::unordered_map<uint64_t, Handle> handles;
        uint64_t next_h = 1;
        State() {
            fs["/"] = {true, {}};
            const std::string r1 = "{\"app_name\":\"SpringBoard\",\"timestamp\":\"2026-12-24 01:02:03\",\"os_version\":\"iPhone OS 18.2 (22C150)\",\"exception\":\"EXC_BAD_ACCESS\"}\n";
            const std::string r2 = "Incident Identifier: CIDERBUS-CRASH-002\nProcess: CiderBusDemo [412]\nException Type: EXC_CRASH (SIGABRT)\n";
            fs["/SpringBoard-2026-12-24-010203.ips"] = {false, std::vector<uint8_t>(r1.begin(), r1.end())};
            fs["/CiderBusDemo-2026-12-24-021500.crash"] = {false, std::vector<uint8_t>(r2.begin(), r2.end())};
        }
    };
    auto st = std::make_shared<State>();
    auto read_le64 = [](const uint8_t* p) -> uint64_t {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) v |= (static_cast<uint64_t>(p[i]) << (i * 8));
        return v;
    };
    auto write_le64 = [](uint8_t* p, uint64_t v) {
        for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (i * 8)) & 0xFFu);
    };
    auto make_pkt = [write_le64](uint64_t num, uint64_t op, std::span<const uint8_t> hdr, std::span<const uint8_t> pay) {
        uint64_t hlen = 40 + hdr.size();
        uint64_t elen = hlen + pay.size();
        std::vector<uint8_t> out(static_cast<size_t>(elen), 0);
        std::memcpy(out.data(), "CFA6LPAA", 8);
        write_le64(out.data() + 8, elen);
        write_le64(out.data() + 16, hlen);
        write_le64(out.data() + 24, num);
        write_le64(out.data() + 32, op);
        if (!hdr.empty()) std::memcpy(out.data() + 40, hdr.data(), hdr.size());
        if (!pay.empty()) std::memcpy(out.data() + static_cast<size_t>(hlen), pay.data(), pay.size());
        return out;
    };
    (void)inner;
    return [st, read_le64, write_le64, make_pkt](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() < 40 || std::memcmp(req.data(), "CFA6LPAA", 8) != 0) return {};
        uint64_t hlen = read_le64(req.data() + 16);
        uint64_t pnum = read_le64(req.data() + 24);
        uint64_t op   = read_le64(req.data() + 32);
        const uint8_t* hb = req.data() + 40;
        size_t hbl = (hlen > 40 && hlen <= req.size()) ? static_cast<size_t>(hlen - 40) : 0;
        auto cstr = [&](size_t off = 0) -> std::string {
            if (off >= hbl) return {};
            size_t e = off;
            while (e < hbl && hb[e] != 0) ++e;
            return std::string(reinterpret_cast<const char*>(hb + off), e - off);
        };
        auto status_pkt = [&](uint64_t code) {
            uint8_t b[8]; write_le64(b, code);
            return make_pkt(pnum, 1, b, {});
        };
        std::lock_guard<std::mutex> lk(st->mu);
        if (op == 0x03 /* READ_DIR */) {
            std::vector<uint8_t> out;
            auto add = [&](const std::string& n) { out.insert(out.end(), n.begin(), n.end()); out.push_back(0); };
            add("."); add("..");
            for (const auto& [p, _] : st->fs) {
                if (p.size() > 1 && p[0] == '/') add(p.substr(1));
            }
            return make_pkt(pnum, 0x02, {}, out);
        }
        if (op == 0x0A /* GET_FILE_INFO */) {
            std::string p = cstr();
            if (p.empty() || p[0] != '/') p.insert(p.begin(), '/');
            auto it = st->fs.find(p);
            if (it == st->fs.end()) return status_pkt(8);
            std::vector<uint8_t> out;
            auto kv = [&](const std::string& k, const std::string& v) {
                out.insert(out.end(), k.begin(), k.end()); out.push_back(0);
                out.insert(out.end(), v.begin(), v.end()); out.push_back(0);
            };
            kv("st_size", std::to_string(it->second.data.size()));
            kv("st_ifmt", it->second.is_dir ? "S_IFDIR" : "S_IFREG");
            return make_pkt(pnum, 0x02, {}, out);
        }
        if (op == 0x0D /* FILE_OPEN */) {
            if (hbl < 9) return status_pkt(7);
            std::string p = cstr(8);
            if (p.empty() || p[0] != '/') p.insert(p.begin(), '/');
            if (!st->fs.contains(p)) return status_pkt(8);
            uint64_t h = st->next_h++;
            st->handles[h] = {p, 0};
            uint8_t b[8]; write_le64(b, h);
            return make_pkt(pnum, 0x0E, b, {});
        }
        if (op == 0x0F /* READ */) {
            if (hbl < 16) return status_pkt(7);
            uint64_t h = read_le64(hb), len = read_le64(hb + 8);
            auto hit = st->handles.find(h);
            if (hit == st->handles.end()) return status_pkt(7);
            const auto& d = st->fs[hit->second.path].data;
            if (hit->second.offset >= d.size()) return make_pkt(pnum, 0x02, {}, {});
            size_t avail = std::min<size_t>(static_cast<size_t>(len), d.size() - hit->second.offset);
            std::vector<uint8_t> ch(d.begin() + static_cast<ptrdiff_t>(hit->second.offset),
                                    d.begin() + static_cast<ptrdiff_t>(hit->second.offset + avail));
            hit->second.offset += avail;
            return make_pkt(pnum, 0x02, {}, ch);
        }
        if (op == 0x14 /* FILE_CLOSE */) {
            if (hbl >= 8) st->handles.erase(read_le64(hb));
            return status_pkt(0);
        }
        return status_pkt(1);
    };
}

MockTcpServiceHandler MockUsbTransport::make_image_mounter_handler() {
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
    struct State {
        std::mutex mu;
        size_t expected_bytes = 0;
        size_t received_bytes = 0;
        std::vector<std::vector<uint8_t>> mounted_sigs;
    };
    auto st = std::make_shared<State>();
    return [wrap_plist, st](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        std::lock_guard<std::mutex> lk(st->mu);
        if (st->expected_bytes > 0) {
            st->received_bytes += req.size();
            if (st->received_bytes >= st->expected_bytes) {
                st->expected_bytes = 0;
                st->received_bytes = 0;
                PlistDict done;
                done["Status"] = "Complete";
                return wrap_plist(PlistValue(std::move(done)));
            }
            return {};
        }
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* c = parsed->find("Command");
        if (!c || !c->as_string()) return {};
        const std::string& cmd = *c->as_string();

        if (cmd == "LookupImage") {
            PlistArray sigs;
            for (const auto& s : st->mounted_sigs) sigs.emplace_back(s);
            PlistDict resp;
            resp["ImageSignature"] = PlistValue(std::move(sigs));
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (cmd == "ReceiveBytes") {
            if (auto* sz = parsed->find("ImageSize"); sz && sz->as_int()) {
                st->expected_bytes = static_cast<size_t>(*sz->as_int());
                st->received_bytes = 0;
            }
            PlistDict resp;
            resp["Status"] = "ReceiveBytesAck";
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (cmd == "MountImage") {
            if (auto* sig = parsed->find("ImageSignature"); sig && sig->as_data()) {
                st->mounted_sigs.push_back(*sig->as_data());
            }
            PlistDict resp;
            resp["Status"] = "Complete";
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (cmd == "UnmountImage") {
            st->mounted_sigs.clear();
            PlistDict resp;
            resp["Status"] = "Complete";
            return wrap_plist(PlistValue(std::move(resp)));
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_process_inspector_handler() {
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
    struct Proc { int pid; std::string name; std::string bid; bool is_app; };
    struct State {
        std::mutex mu;
        int next_pid = 500;
        std::vector<Proc> procs = {
            {1,   "launchd",       "",                      false},
            {54,  "lockdownd",     "",                      false},
            {68,  "SpringBoard",   "com.apple.springboard", true},
            {142, "afcd",          "",                      false},
            {412, "CiderBus Demo", "com.ciderbus.companion",true},
        };
    };
    auto st = std::make_shared<State>();
    return [wrap_plist, st](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* c = parsed->find("Command");
        if (!c || !c->as_string()) return {};
        std::lock_guard<std::mutex> lk(st->mu);
        if (*c->as_string() == "ListProcesses") {
            PlistArray arr;
            for (const auto& p : st->procs) {
                PlistDict d;
                d["PID"]           = static_cast<int64_t>(p.pid);
                d["Name"]          = p.name;
                d["BundleID"]      = p.bid;
                d["IsApplication"] = p.is_app;
                arr.emplace_back(std::move(d));
            }
            PlistDict resp;
            resp["Processes"] = PlistValue(std::move(arr));
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (*c->as_string() == "LaunchApp") {
            std::string bid = parsed->find("BundleID") ? parsed->find("BundleID")->to_display_string() : "app";
            int pid = st->next_pid++;
            st->procs.push_back({pid, bid, bid, true});
            PlistDict resp; resp["PID"] = static_cast<int64_t>(pid);
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (*c->as_string() == "KillProcess") {
            int pid = (parsed->find("PID") && parsed->find("PID")->as_int()) ? static_cast<int>(*parsed->find("PID")->as_int()) : 0;
            st->procs.erase(std::remove_if(st->procs.begin(), st->procs.end(),
                [&](const Proc& p) { return p.pid == pid; }), st->procs.end());
            PlistDict resp; resp["Status"] = "Killed";
            return wrap_plist(PlistValue(std::move(resp)));
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_profile_manager_handler() {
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
    struct Prof { std::string uuid, name, type, team, exp; };
    struct State {
        std::mutex mu;
        int seq = 2;
        std::vector<Prof> list = {
            {"A1B2C3D4-1111-4444-8888-CIDERBUS0001", "CiderBus Dev Wildcard", "Provisioning", "CIDERBUS10", "2027-12-24"},
        };
    };
    auto st = std::make_shared<State>();
    return [wrap_plist, st](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* m = parsed->find("MessageType");
        if (!m || !m->as_string()) return {};
        std::lock_guard<std::mutex> lk(st->mu);
        if (*m->as_string() == "CopyAll") {
            PlistArray arr;
            for (const auto& p : st->list) {
                PlistDict d;
                d["UUID"]           = p.uuid;
                d["Name"]           = p.name;
                d["Type"]           = p.type;
                d["TeamID"]         = p.team;
                d["ExpirationDate"] = p.exp;
                arr.emplace_back(std::move(d));
            }
            PlistDict resp;
            resp["Status"]  = static_cast<int64_t>(0);
            resp["Payload"] = PlistValue(std::move(arr));
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (*m->as_string() == "Install") {
            std::string nm = parsed->find("ProfileName") ? parsed->find("ProfileName")->to_display_string() : "Installed Profile";
            std::string tp = parsed->find("ProfileType") ? parsed->find("ProfileType")->to_display_string() : "Provisioning";
            st->list.push_back({"CIDERBUS-PROF-000" + std::to_string(st->seq++), nm, tp, "USERTEAM", "2027-12-31"});
            PlistDict resp; resp["Status"] = static_cast<int64_t>(0);
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (*m->as_string() == "Remove") {
            std::string uid = parsed->find("ProfileID") ? parsed->find("ProfileID")->to_display_string() : "";
            st->list.erase(std::remove_if(st->list.begin(), st->list.end(),
                [&](const Prof& p) { return p.uuid == uid; }), st->list.end());
            PlistDict resp; resp["Status"] = static_cast<int64_t>(0);
            return wrap_plist(PlistValue(std::move(resp)));
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_location_simulator_handler() {
    return [](std::span<const uint8_t> /*req*/) -> std::vector<uint8_t> {
        return {}; /* simulatelocation is fire-and-forget over USBMux */
    };
}

MockTcpServiceHandler MockUsbTransport::make_mobilesync_handler() {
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
        if (!parsed || !parsed->is_array() || parsed->as_array()->size() < 2) return {};
        std::string dc = (*parsed->as_array())[1].to_display_string();
        PlistArray recs;
        if (dc == "com.apple.Contacts") {
            PlistDict c1;
            c1["UID"] = "contact-001"; c1["FullName"] = "Ada Lovelace";
            c1["Phone"] = "+1-555-0142"; c1["Email"] = "ada@ciderbus.local"; c1["Org"] = "Analytical Engine Labs";
            recs.emplace_back(std::move(c1));
            PlistDict c2;
            c2["UID"] = "contact-002"; c2["FullName"] = "Grace Hopper";
            c2["Phone"] = "+1-555-0199"; c2["Email"] = "grace@ciderbus.local"; c2["Org"] = "COBOL Systems";
            recs.emplace_back(std::move(c2));
        } else if (dc == "com.apple.Calendars") {
            PlistDict e1;
            e1["UID"] = "cal-001"; e1["Summary"] = "CiderBus v1.4.0 Release Sync";
            e1["Start"] = "20261225T150000Z"; e1["End"] = "20261225T160000Z"; e1["Location"] = "Cupertino / Toronto";
            recs.emplace_back(std::move(e1));
        } else if (dc == "com.apple.Notes") {
            PlistDict n1;
            n1["UID"] = "note-001"; n1["Title"] = "CiderBus Sync Checklist";
            n1["Body"] = "Music, Photos, Ringtones, Books, Contacts, Calendars, Backups & Explorer Auto-Open!";
            n1["Modified"] = "2026-12-25T14:59:00Z";
            recs.emplace_back(std::move(n1));
        }
        PlistDict resp;
        resp["DataClass"] = dc;
        resp["Records"]   = PlistValue(std::move(recs));
        return wrap_plist(PlistValue(std::move(resp)));
    };
}

MockTcpServiceHandler MockUsbTransport::make_springboard_handler() {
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

    struct SbState {
        std::mutex mu;
        PlistValue icon_state;
        SbState() {
            auto make_app = [](const char* bid, const char* name) {
                PlistDict d;
                d["bundleIdentifier"] = bid;
                d["displayName"]      = name;
                return PlistValue(std::move(d));
            };
            PlistArray dock;
            dock.push_back(make_app("com.apple.mobilephone", "Phone"));
            dock.push_back(make_app("com.apple.mobilesafari", "Safari"));
            dock.push_back(make_app("com.apple.MobileSMS", "Messages"));
            dock.push_back(make_app("com.apple.Music", "Music"));

            PlistArray page1;
            page1.push_back(make_app("com.apple.camera", "Camera"));
            page1.push_back(make_app("com.apple.mobileslideshow", "Photos"));
            page1.push_back(make_app("com.apple.Preferences", "Settings"));
            page1.push_back(make_app("com.apple.mobilenotes", "Notes"));
            page1.push_back(make_app("com.ciderbus.companion", "CiderBus Demo"));
            page1.push_back(make_app("com.example.notes", "Quick Notes"));

            PlistArray pages;
            pages.emplace_back(std::move(dock));
            pages.emplace_back(std::move(page1));
            icon_state = PlistValue(std::move(pages));
        }
    };
    auto st = std::make_shared<SbState>();

    return [wrap_plist, st](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        auto parsed = plist_parse(req.subspan(4));
        if (!parsed || !parsed->is_dict()) return {};
        const auto* cv = parsed->find("command");
        if (!cv || !cv->as_string()) return {};
        const std::string& cmd = *cv->as_string();

        if (cmd == "getIconState") {
            std::lock_guard<std::mutex> lk(st->mu);
            return wrap_plist(st->icon_state);
        }
        if (cmd == "setIconState") {
            if (const auto* is = parsed->find("iconState")) {
                std::lock_guard<std::mutex> lk(st->mu);
                st->icon_state = *is;
            }
            PlistDict resp;
            resp["status"] = "OK";
            return wrap_plist(PlistValue(std::move(resp)));
        }
        if (cmd == "getIconPNGData" || cmd == "getHomeScreenWallpaperPNGData") {
            PlistDict resp;
            resp["pngData"] = ScreenshotClient::make_demo_png(
                cmd == "getIconPNGData" ? 32u : 48u,
                cmd == "getIconPNGData" ? 32u : 80u);
            return wrap_plist(PlistValue(std::move(resp)));
        }
        return {};
    };
}

MockTcpServiceHandler MockUsbTransport::make_afc2_handler() {
    struct Afc2Node {
        bool is_dir = false;
        std::vector<uint8_t> data;
    };
    struct Afc2State {
        std::mutex mu;
        std::map<std::string, Afc2Node> fs;
        std::unordered_map<uint64_t, std::pair<std::string, size_t>> handles;
        uint64_t next_h = 1;
        Afc2State() {
            fs["/"]                    = {true, {}};
            fs["/Applications"]        = {true, {}};
            fs["/Library"]             = {true, {}};
            fs["/System"]              = {true, {}};
            fs["/var"]                 = {true, {}};
            fs["/var/mobile"]          = {true, {}};
            fs["/etc"]                 = {true, {}};
            const std::string fstab = "/dev/disk0s1s1 / apfs ro 0 1\n/dev/disk0s1s2 /private/var apfs rw 0 2\n";
            fs["/etc/fstab"]           = {false, std::vector<uint8_t>(fstab.begin(), fstab.end())};
            const std::string ver = "CiderBus Mock AFC2 Root Filesystem (Jailbroken Mode)\n";
            fs["/var/mobile/afc2_readme.txt"] = {false, std::vector<uint8_t>(ver.begin(), ver.end())};
        }
    };
    auto st = std::make_shared<Afc2State>();
    return [st](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() < 40) return {};
        auto rd64 = [&](size_t off) {
            uint64_t v = 0;
            std::memcpy(&v, req.data() + off, 8);
            return v;
        };
        uint64_t entire_len = rd64(8);
        uint64_t this_len   = rd64(16);
        uint64_t pkt_num    = rd64(24);
        uint64_t op         = rd64(32);
        if (req.size() < this_len || this_len < 40) return {};
        std::vector<uint8_t> header_payload(req.begin() + 40, req.begin() + static_cast<ptrdiff_t>(this_len));
        std::vector<uint8_t> data_payload;
        if (entire_len > this_len && req.size() >= entire_len) {
            data_payload.assign(req.begin() + static_cast<ptrdiff_t>(this_len), req.begin() + static_cast<ptrdiff_t>(entire_len));
        }

        auto make_pkt = [&](uint64_t resp_op, const std::vector<uint8_t>& hp, const std::vector<uint8_t>& dp = {}) {
            uint64_t tl = 40 + hp.size();
            uint64_t el = tl + dp.size();
            std::vector<uint8_t> out(static_cast<size_t>(el), 0);
            std::memcpy(out.data(), "CFA6LPAA", 8);
            std::memcpy(out.data() + 8,  &el, 8);
            std::memcpy(out.data() + 16, &tl, 8);
            std::memcpy(out.data() + 24, &pkt_num, 8);
            std::memcpy(out.data() + 32, &resp_op, 8);
            if (!hp.empty()) std::memcpy(out.data() + 40, hp.data(), hp.size());
            if (!dp.empty()) std::memcpy(out.data() + static_cast<size_t>(tl), dp.data(), dp.size());
            return out;
        };
        auto status_pkt = [&](uint64_t code) {
            std::vector<uint8_t> hp(8);
            std::memcpy(hp.data(), &code, 8);
            return make_pkt(1, hp);
        };
        auto cstr_at = [](const std::vector<uint8_t>& v, size_t off) {
            if (off >= v.size()) return std::string{};
            size_t e = off;
            while (e < v.size() && v[e] != 0) ++e;
            return std::string(reinterpret_cast<const char*>(v.data() + off), e - off);
        };

        std::lock_guard<std::mutex> lk(st->mu);
        if (op == 3) { /* READ_DIR */
            std::string dir = cstr_at(header_payload, 0);
            if (dir.empty()) dir = "/";
            while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
            auto it = st->fs.find(dir);
            if (it == st->fs.end() || !it->second.is_dir) return status_pkt(8);
            std::vector<uint8_t> dp;
            auto add_s = [&](const std::string& s) {
                dp.insert(dp.end(), s.begin(), s.end());
                dp.push_back(0);
            };
            add_s("."); add_s("..");
            std::string pfx = (dir == "/") ? "/" : (dir + "/");
            for (const auto& kv : st->fs) {
                if (kv.first.size() > pfx.size() && kv.first.compare(0, pfx.size(), pfx) == 0) {
                    std::string rest = kv.first.substr(pfx.size());
                    if (rest.find('/') == std::string::npos) add_s(rest);
                }
            }
            return make_pkt(2, {}, dp);
        }
        if (op == 10) { /* GET_FILE_INFO */
            std::string p = cstr_at(header_payload, 0);
            if (p.empty()) p = "/";
            auto it = st->fs.find(p);
            if (it == st->fs.end()) return status_pkt(8);
            std::vector<uint8_t> dp;
            auto kv_add = [&](const std::string& k, const std::string& v) {
                dp.insert(dp.end(), k.begin(), k.end()); dp.push_back(0);
                dp.insert(dp.end(), v.begin(), v.end()); dp.push_back(0);
            };
            kv_add("st_size", std::to_string(it->second.data.size()));
            kv_add("st_ifmt", it->second.is_dir ? "S_IFDIR" : "S_IFREG");
            return make_pkt(2, {}, dp);
        }
        if (op == 13 && header_payload.size() >= 8) { /* FILE_OPEN */
            std::string p = cstr_at(header_payload, 8);
            auto it = st->fs.find(p);
            if (it == st->fs.end() || it->second.is_dir) return status_pkt(8);
            uint64_t h = st->next_h++;
            st->handles[h] = {p, 0};
            std::vector<uint8_t> hp(8);
            std::memcpy(hp.data(), &h, 8);
            return make_pkt(14, hp);
        }
        if (op == 15 && header_payload.size() >= 16) { /* FILE_READ */
            uint64_t h = 0, len = 0;
            std::memcpy(&h, header_payload.data(), 8);
            std::memcpy(&len, header_payload.data() + 8, 8);
            auto hit = st->handles.find(h);
            if (hit == st->handles.end()) return status_pkt(7);
            const auto& d = st->fs[hit->second.first].data;
            size_t off = hit->second.second;
            size_t n = (off < d.size()) ? std::min<size_t>(static_cast<size_t>(len), d.size() - off) : 0;
            std::vector<uint8_t> dp(d.begin() + static_cast<ptrdiff_t>(off), d.begin() + static_cast<ptrdiff_t>(off + n));
            hit->second.second += n;
            return make_pkt(2, {}, dp);
        }
        if (op == 20 && header_payload.size() >= 8) { /* FILE_CLOSE */
            uint64_t h = 0;
            std::memcpy(&h, header_payload.data(), 8);
            st->handles.erase(h);
            return status_pkt(0);
        }
        return status_pkt(0);
    };
}

MockTcpServiceHandler MockUsbTransport::make_obliteration_handler() {
    return [](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        PlistDict resp;
        resp["Status"] = "Success";
        resp["Action"] = "ObliterateDataPartition";
        std::string xml = plist_to_xml(PlistValue(std::move(resp)));
        std::vector<uint8_t> out(4 + xml.size());
        uint32_t n = static_cast<uint32_t>(xml.size());
        out[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
        out[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
        out[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
        out[3] = static_cast<uint8_t>(n & 0xFFu);
        std::memcpy(out.data() + 4, xml.data(), xml.size());
        return out;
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
        device_name, product_type, product_version, std::move(udid));
    cfg.tcp_services[62079] = make_afc_handler();
    cfg.tcp_services[62080] = make_syslog_handler();
    cfg.tcp_services[62081] = make_diagnostics_handler();
    cfg.tcp_services[62082] = make_install_proxy_handler();
    cfg.tcp_services[62083] = make_mobilebackup2_handler(device_name, product_type, product_version);
    cfg.tcp_services[62084] = make_house_arrest_handler();
    cfg.tcp_services[62085] = make_screenshotr_handler();
    cfg.tcp_services[62086] = make_crash_report_handler();
    cfg.tcp_services[62087] = make_image_mounter_handler();
    cfg.tcp_services[62088] = make_process_inspector_handler();
    cfg.tcp_services[62089] = make_profile_manager_handler();
    cfg.tcp_services[62090] = make_location_simulator_handler();
    cfg.tcp_services[62091] = make_mobilesync_handler();
    cfg.tcp_services[62092] = make_springboard_handler();
    cfg.tcp_services[62093] = make_afc2_handler();
    cfg.tcp_services[62094] = make_obliteration_handler();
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
