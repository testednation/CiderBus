/**
 * @file mock_transport.cpp
 * @brief Simulated Apple iDevice USB hardware backend (USBMux v1/v2, iBoot Recovery, SecureROM DFU).
 */

#include "mock_transport.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <sstream>

#include "../protocol/dfu.hpp"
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
    auto wrap_plist = [](const std::string& xml) {
        std::vector<uint8_t> out(4 + xml.size());
        uint32_t n = static_cast<uint32_t>(xml.size());
        out[0] = static_cast<uint8_t>((n >> 24) & 0xFFu);
        out[1] = static_cast<uint8_t>((n >> 16) & 0xFFu);
        out[2] = static_cast<uint8_t>((n >> 8) & 0xFFu);
        out[3] = static_cast<uint8_t>(n & 0xFFu);
        std::memcpy(out.data() + 4, xml.data(), xml.size());
        return out;
    };

    return [device_name = std::move(device_name),
            product_type = std::move(product_type),
            product_version = std::move(product_version),
            udid = std::move(udid),
            on_enter_recovery = std::move(on_enter_recovery),
            wrap_plist](std::span<const uint8_t> req) -> std::vector<uint8_t> {
        if (req.size() <= 4) return {};
        std::string xml(reinterpret_cast<const char*>(req.data() + 4), req.size() - 4);

        if (xml.find("<string>QueryType</string>") != std::string::npos) {
            return wrap_plist(
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<plist version=\"1.0\"><dict>"
                "<key>Request</key><string>QueryType</string>"
                "<key>Type</key><string>com.apple.mobile.lockdown</string>"
                "</dict></plist>");
        }

        if (xml.find("<string>EnterRecovery</string>") != std::string::npos) {
            if (on_enter_recovery) on_enter_recovery();
            return wrap_plist(
                "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                "<plist version=\"1.0\"><dict>"
                "<key>Request</key><string>EnterRecovery</string>"
                "</dict></plist>");
        }

        if (xml.find("<string>GetValue</string>") != std::string::npos) {
            auto kv = [&](const std::string& key, const std::string& val) {
                return wrap_plist(
                    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                    "<plist version=\"1.0\"><dict>"
                    "<key>Key</key><string>" + key + "</string>"
                    "<key>Request</key><string>GetValue</string>"
                    "<key>Value</key><string>" + val + "</string>"
                    "</dict></plist>");
            };
            if (xml.find("<string>DeviceName</string>") != std::string::npos)      return kv("DeviceName", device_name);
            if (xml.find("<string>ProductType</string>") != std::string::npos)     return kv("ProductType", product_type);
            if (xml.find("<string>ProductVersion</string>") != std::string::npos)  return kv("ProductVersion", product_version);
            if (xml.find("<string>BuildVersion</string>") != std::string::npos)    return kv("BuildVersion", "22C150");
            if (xml.find("<string>HardwareModel</string>") != std::string::npos)   return kv("HardwareModel", "D73AP");
            if (xml.find("<string>SerialNumber</string>") != std::string::npos)    return kv("SerialNumber", "F2LCIDERBUS1");
            if (xml.find("<string>UniqueDeviceID</string>") != std::string::npos)  return kv("UniqueDeviceID", udid);
            if (xml.find("<string>CPUArchitecture</string>") != std::string::npos) return kv("CPUArchitecture", "arm64e");
            return kv("Unknown", "");
        }

        return {};
    };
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
