/**
 * @file idevice_driver.cpp
 * @brief Core C++20 DriverContext and Apple USB serial descriptor parser.
 */

#include "idevice/idevice_driver.hpp"

#include <charconv>
#include <cctype>
#include <cstdlib>
#include <sstream>

#include "../protocol/dfu.hpp"
#include "../protocol/recovery.hpp"
#include "../protocol/usbmux_usb.hpp"
#include "../transport/libusb_transport.hpp"
#include "../transport/win_ioctl_transport.hpp"

namespace idevice {

namespace {

template <typename UInt>
std::optional<UInt> parse_hex(std::string_view sv) {
    if (sv.size() >= 2 && sv[0] == '0' && (sv[1] == 'x' || sv[1] == 'X')) {
        sv.remove_prefix(2);
    }
    if (sv.empty()) return std::nullopt;
    UInt val = 0;
    auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val, 16);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return std::nullopt;
    }
    return val;
}

std::string strip_brackets(std::string_view sv) {
    if (sv.size() >= 2 && sv.front() == '[' && sv.back() == ']') {
        return std::string(sv.substr(1, sv.size() - 2));
    }
    return std::string(sv);
}

bool is_normal_udid(std::string_view s) {
    /* Legacy 40-char hex UDID or modern 24-char (8+16) or 25-char (8-16) UDID */
    if (s.size() == 40) {
        for (char c : s) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        }
        return true;
    }
    if (s.size() == 24) {
        for (char c : s) {
            if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        }
        return true;
    }
    if (s.size() == 25 && s[8] == '-') {
        for (size_t i = 0; i < s.size(); ++i) {
            if (i == 8) continue;
            if (!std::isxdigit(static_cast<unsigned char>(s[i]))) return false;
        }
        return true;
    }
    return false;
}

} // namespace

SerialMetadata SerialMetadata::parse(std::string_view serial) {
    SerialMetadata meta;
    if (serial.empty()) return meta;

    if (serial.find(':') == std::string_view::npos) {
        if (is_normal_udid(serial)) {
            if (serial.size() == 24) {
                /* Normalize modern 24-hex USB serial to canonical 8-16 UDID */
                meta.udid = std::string(serial.substr(0, 8)) + "-" + std::string(serial.substr(8));
            } else {
                meta.udid = std::string(serial);
            }
        }
        return meta;
    }

    /*
     * BootROM (DFU) and iBoot (Recovery) USB iSerialNumber format:
     *   "CPID:8101 CPRV:10 CPFM:03 SCEP:01 BDID:0C ECID:00123456789ABCDE IBFL:3C SRTG:[iBoot-5281.0.0.100.45]"
     */
    size_t pos = 0;
    while (pos < serial.size()) {
        while (pos < serial.size() && std::isspace(static_cast<unsigned char>(serial[pos]))) {
            ++pos;
        }
        if (pos >= serial.size()) break;

        size_t colon = serial.find(':', pos);
        if (colon == std::string_view::npos) break;

        std::string_view key = serial.substr(pos, colon - pos);
        size_t val_start = colon + 1;
        size_t val_end = val_start;

        if (val_start < serial.size() && serial[val_start] == '[') {
            size_t close_br = serial.find(']', val_start);
            val_end = (close_br == std::string_view::npos) ? serial.size() : (close_br + 1);
        } else {
            while (val_end < serial.size() && !std::isspace(static_cast<unsigned char>(serial[val_end]))) {
                ++val_end;
            }
        }

        std::string_view val = serial.substr(val_start, val_end - val_start);
        pos = val_end;

        if (key == "CPID")      meta.cpid = parse_hex<uint16_t>(val);
        else if (key == "CPRV") meta.cprv = parse_hex<uint8_t>(val);
        else if (key == "CPFM") meta.cpfm = parse_hex<uint8_t>(val);
        else if (key == "SCEP") meta.scep = parse_hex<uint8_t>(val);
        else if (key == "BDID") meta.bdid = parse_hex<uint8_t>(val);
        else if (key == "ECID") meta.ecid = parse_hex<uint64_t>(val);
        else if (key == "IBFL") meta.ibfl = parse_hex<uint8_t>(val);
        else if (key == "SRTG") meta.srtg = strip_brackets(val);
        else if (key == "SRNM") meta.srnm = strip_brackets(val);
        else if (key == "NONC") meta.nonc = strip_brackets(val);
    }

    return meta;
}

std::shared_ptr<DriverContext> DriverContext::create_default() {
#ifdef _WIN32
    auto win = std::make_shared<WinIoctlTransport>();
#ifdef IDEVICE_HAVE_LIBUSB
    if (!win->enumerate().empty()) {
        return std::make_shared<DriverContext>(std::move(win));
    }
    return std::make_shared<DriverContext>(std::make_shared<LibUsbTransport>());
#else
    return std::make_shared<DriverContext>(std::move(win));
#endif
#else
    return std::make_shared<DriverContext>(std::make_shared<LibUsbTransport>());
#endif
}

DriverContext::DriverContext(std::shared_ptr<UsbTransport> transport)
    : transport_(std::move(transport)) {}

DriverContext::~DriverContext() = default;

std::vector<DeviceDescriptor> DriverContext::enumerate() const {
    if (!transport_) return {};
    return transport_->enumerate();
}

std::shared_ptr<MuxSession> DriverContext::open_mux(uint32_t device_id, idevice_status_t* err) {
    if (!transport_) {
        if (err) *err = IDEVICE_ERR_STATE;
        return nullptr;
    }
    idevice_status_t st = IDEVICE_OK;
    auto handle = transport_->open(device_id, &st);
    if (!handle) {
        if (err) *err = st;
        return nullptr;
    }
    if (handle->descriptor().mode != IDEVICE_MODE_NORMAL) {
        if (err) *err = IDEVICE_ERR_STATE;
        return nullptr;
    }
    return MuxSession::create(std::move(handle), err);
}

std::unique_ptr<RecoveryClient> DriverContext::open_recovery(uint32_t device_id, idevice_status_t* err) {
    if (!transport_) {
        if (err) *err = IDEVICE_ERR_STATE;
        return nullptr;
    }
    idevice_status_t st = IDEVICE_OK;
    auto handle = transport_->open(device_id, &st);
    if (!handle) {
        if (err) *err = st;
        return nullptr;
    }
    if (handle->descriptor().mode != IDEVICE_MODE_RECOVERY) {
        if (err) *err = IDEVICE_ERR_STATE;
        return nullptr;
    }
    if (err) *err = IDEVICE_OK;
    return std::make_unique<RecoveryClient>(std::move(handle));
}

std::unique_ptr<DfuClient> DriverContext::open_dfu(uint32_t device_id, idevice_status_t* err) {
    if (!transport_) {
        if (err) *err = IDEVICE_ERR_STATE;
        return nullptr;
    }
    idevice_status_t st = IDEVICE_OK;
    auto handle = transport_->open(device_id, &st);
    if (!handle) {
        if (err) *err = st;
        return nullptr;
    }
    if (handle->descriptor().mode != IDEVICE_MODE_DFU &&
        handle->descriptor().mode != IDEVICE_MODE_WTF) {
        if (err) *err = IDEVICE_ERR_STATE;
        return nullptr;
    }
    if (err) *err = IDEVICE_OK;
    return std::make_unique<DfuClient>(std::move(handle));
}

} // namespace idevice
