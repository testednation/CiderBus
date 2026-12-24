/**
 * @file libusb_transport.cpp
 * @brief Cross-platform libusb-1.0 backend for Apple Mobile Devices.
 *
 * Implements Apple USB configuration scanning (selecting the highest
 * configuration exposing interface class 0xFF / subclass 0xFE / protocol 0x02),
 * bulk IN/OUT pipe discovery, ZLP handling, Recovery alt-setting selection,
 * and DFU/Recovery control transfers.
 */

#include "libusb_transport.hpp"

#ifdef IDEVICE_HAVE_LIBUSB

#include <libusb-1.0/libusb.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace idevice {

namespace {

idevice_status_t map_libusb_error(int rc) {
    switch (rc) {
    case LIBUSB_SUCCESS:             return IDEVICE_OK;
    case LIBUSB_ERROR_INVALID_PARAM: return IDEVICE_ERR_INVALID_ARG;
    case LIBUSB_ERROR_NO_DEVICE:     return IDEVICE_ERR_NOT_FOUND;
    case LIBUSB_ERROR_NOT_FOUND:     return IDEVICE_ERR_NOT_FOUND;
    case LIBUSB_ERROR_BUSY:          return IDEVICE_ERR_BUSY;
    case LIBUSB_ERROR_TIMEOUT:       return IDEVICE_ERR_TIMEOUT;
    case LIBUSB_ERROR_NO_MEM:        return IDEVICE_ERR_NO_MEM;
    case LIBUSB_ERROR_NOT_SUPPORTED: return IDEVICE_ERR_UNSUPPORTED;
    case LIBUSB_ERROR_PIPE:          return IDEVICE_ERR_CONN_RESET;
    default:                         return IDEVICE_ERR_IO;
    }
}

uint32_t make_device_id(uint8_t bus, uint8_t addr) {
    return (static_cast<uint32_t>(bus) << 16) | static_cast<uint32_t>(addr);
}

std::string read_string_descriptor(libusb_device_handle* handle, uint8_t idx) {
    if (!handle || idx == 0) {
        return {};
    }
    unsigned char buf[256] = {};
    int rc = libusb_get_string_descriptor_ascii(handle, idx, buf, sizeof(buf) - 1);
    if (rc <= 0) {
        return {};
    }
    return std::string(reinterpret_cast<char*>(buf), static_cast<size_t>(rc));
}

bool find_usbmux_config(
    libusb_device* dev,
    const libusb_device_descriptor& dev_desc,
    UsbEndpointInfo& out_ep)
{
    bool found = false;

    /*
     * Apple iOS devices expose multiple configurations:
     *   Config 1: PTP
     *   Config 2: Audio + HID
     *   Config 3: PTP + Apple Mobile Device (USBMux)
     *   Config 4: PTP + Apple Mobile Device (USBMux) + Apple USB Ethernet (NCM)
     * Prefer the highest configuration value containing 0xFF / 0xFE / 0x02.
     */
    for (uint8_t cfg_idx = 0; cfg_idx < dev_desc.bNumConfigurations; ++cfg_idx) {
        libusb_config_descriptor* cfg = nullptr;
        if (libusb_get_config_descriptor(dev, cfg_idx, &cfg) != LIBUSB_SUCCESS || !cfg) {
            continue;
        }

        for (uint8_t i = 0; i < cfg->bNumInterfaces; ++i) {
            const libusb_interface& iface = cfg->interface[i];
            for (int a = 0; a < iface.num_altsetting; ++a) {
                const libusb_interface_descriptor& alt = iface.altsetting[a];
                if (alt.bInterfaceClass == IDEVICE_USB_CLASS_VENDOR &&
                    alt.bInterfaceSubClass == IDEVICE_USB_SUBCLASS_USBMUX &&
                    alt.bInterfaceProtocol == IDEVICE_USB_PROTOCOL_USBMUX &&
                    alt.bNumEndpoints >= 2) {

                    uint8_t ep_in = 0, ep_out = 0;
                    uint16_t max_in = 512, max_out = 512;
                    for (uint8_t e = 0; e < alt.bNumEndpoints; ++e) {
                        const libusb_endpoint_descriptor& ep = alt.endpoint[e];
                        if ((ep.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) == LIBUSB_TRANSFER_TYPE_BULK) {
                            if (ep.bEndpointAddress & LIBUSB_ENDPOINT_IN) {
                                ep_in = ep.bEndpointAddress;
                                max_in = ep.wMaxPacketSize;
                            } else {
                                ep_out = ep.bEndpointAddress;
                                max_out = ep.wMaxPacketSize;
                            }
                        }
                    }

                    if (ep_in != 0 && ep_out != 0) {
                        out_ep.configuration_value = cfg->bConfigurationValue;
                        out_ep.interface_number    = alt.bInterfaceNumber;
                        out_ep.alt_setting         = alt.bAlternateSetting;
                        out_ep.bulk_in_ep          = ep_in;
                        out_ep.bulk_out_ep         = ep_out;
                        out_ep.bulk_in_max_packet  = max_in;
                        out_ep.bulk_out_max_packet = max_out;
                        found = true;
                    }
                }
            }
        }

        libusb_free_config_descriptor(cfg);
    }

    return found;
}

class LibUsbDeviceHandle final : public UsbDeviceHandle {
public:
    LibUsbDeviceHandle(
        libusb_device_handle* handle,
        DeviceDescriptor desc,
        UsbEndpointInfo ep)
        : handle_(handle), desc_(std::move(desc)), ep_(ep) {}

    ~LibUsbDeviceHandle() override {
        close();
    }

    const DeviceDescriptor& descriptor() const noexcept override { return desc_; }
    const UsbEndpointInfo& endpoints() const noexcept override { return ep_; }

    idevice_status_t select_configuration(uint8_t config_value) override {
        if (!handle_) return IDEVICE_ERR_CLOSED;
        int current = 0;
        if (libusb_get_configuration(handle_, &current) == LIBUSB_SUCCESS &&
            current == static_cast<int>(config_value)) {
            ep_.configuration_value = config_value;
            return IDEVICE_OK;
        }
        int rc = libusb_set_configuration(handle_, static_cast<int>(config_value));
        if (rc == LIBUSB_SUCCESS) {
            ep_.configuration_value = config_value;
        }
        return map_libusb_error(rc);
    }

    idevice_status_t set_alt_setting(uint8_t interface_num, uint8_t alt_setting) override {
        if (!handle_) return IDEVICE_ERR_CLOSED;
        int rc = libusb_set_interface_alt_setting(handle_, interface_num, alt_setting);
        if (rc == LIBUSB_SUCCESS) {
            ep_.interface_number = interface_num;
            ep_.alt_setting      = alt_setting;
        }
        return map_libusb_error(rc);
    }

    idevice_status_t bulk_write(
        std::span<const uint8_t> data,
        size_t& out_transferred,
        uint32_t timeout_ms,
        bool send_zlp) override
    {
        out_transferred = 0;
        if (!handle_) return IDEVICE_ERR_CLOSED;
        if (ep_.bulk_out_ep == 0) return IDEVICE_ERR_UNSUPPORTED;

        int transferred = 0;
        int rc = libusb_bulk_transfer(
            handle_,
            ep_.bulk_out_ep,
            const_cast<unsigned char*>(data.data()),
            static_cast<int>(data.size()),
            &transferred,
            timeout_ms);

        if (transferred > 0) {
            out_transferred = static_cast<size_t>(transferred);
        }
        if (rc != LIBUSB_SUCCESS) {
            return map_libusb_error(rc);
        }

        if (send_zlp && !data.empty() && ep_.bulk_out_max_packet > 0 &&
            (data.size() % ep_.bulk_out_max_packet) == 0) {
            int zlp_tx = 0;
            int zlp_rc = libusb_bulk_transfer(
                handle_, ep_.bulk_out_ep, nullptr, 0, &zlp_tx, timeout_ms);
            if (zlp_rc != LIBUSB_SUCCESS) {
                return map_libusb_error(zlp_rc);
            }
        }
        return IDEVICE_OK;
    }

    idevice_status_t bulk_read(
        std::span<uint8_t> buffer,
        size_t& out_transferred,
        uint32_t timeout_ms) override
    {
        out_transferred = 0;
        if (!handle_) return IDEVICE_ERR_CLOSED;
        if (ep_.bulk_in_ep == 0) return IDEVICE_ERR_UNSUPPORTED;

        int transferred = 0;
        int rc = libusb_bulk_transfer(
            handle_,
            ep_.bulk_in_ep,
            buffer.data(),
            static_cast<int>(buffer.size()),
            &transferred,
            timeout_ms);

        if (transferred > 0) {
            out_transferred = static_cast<size_t>(transferred);
        }
        if (rc == LIBUSB_ERROR_TIMEOUT && transferred > 0) {
            return IDEVICE_OK;
        }
        return map_libusb_error(rc);
    }

    idevice_status_t control_transfer(
        uint8_t request_type,
        uint8_t request,
        uint16_t value,
        uint16_t index,
        std::span<uint8_t> data,
        size_t& out_transferred,
        uint32_t timeout_ms) override
    {
        out_transferred = 0;
        if (!handle_) return IDEVICE_ERR_CLOSED;

        int rc = libusb_control_transfer(
            handle_,
            request_type,
            request,
            value,
            index,
            data.empty() ? nullptr : data.data(),
            static_cast<uint16_t>(data.size()),
            timeout_ms);

        if (rc < 0) {
            return map_libusb_error(rc);
        }
        out_transferred = static_cast<size_t>(rc);
        return IDEVICE_OK;
    }

    idevice_status_t clear_halt(uint8_t endpoint) override {
        if (!handle_) return IDEVICE_ERR_CLOSED;
        return map_libusb_error(libusb_clear_halt(handle_, endpoint));
    }

    idevice_status_t reset_device() override {
        if (!handle_) return IDEVICE_ERR_CLOSED;
        return map_libusb_error(libusb_reset_device(handle_));
    }

    void close() override {
        if (handle_) {
            libusb_release_interface(handle_, ep_.interface_number);
            libusb_close(handle_);
            handle_ = nullptr;
        }
    }

private:
    libusb_device_handle* handle_ = nullptr;
    DeviceDescriptor desc_;
    UsbEndpointInfo ep_;
};

} // namespace

LibUsbTransport::LibUsbTransport() {
    if (libusb_init(&ctx_) != LIBUSB_SUCCESS) {
        ctx_ = nullptr;
    }
}

LibUsbTransport::~LibUsbTransport() {
    if (ctx_) {
        libusb_exit(ctx_);
        ctx_ = nullptr;
    }
}

std::vector<DeviceDescriptor> LibUsbTransport::enumerate() const {
    std::vector<DeviceDescriptor> result;
    if (!ctx_) return result;

    libusb_device** list = nullptr;
    ssize_t count = libusb_get_device_list(ctx_, &list);
    if (count < 0 || !list) {
        return result;
    }

    for (ssize_t i = 0; i < count; ++i) {
        libusb_device* dev = list[i];
        libusb_device_descriptor d{};
        if (libusb_get_device_descriptor(dev, &d) != LIBUSB_SUCCESS) {
            continue;
        }
        idevice_mode_t mode = idevice_mode_from_pid(d.idVendor, d.idProduct);
        if (mode == IDEVICE_MODE_UNKNOWN) {
            continue;
        }

        DeviceDescriptor info;
        info.vendor_id      = d.idVendor;
        info.product_id     = d.idProduct;
        info.bcd_device     = d.bcdDevice;
        info.bus_number     = libusb_get_bus_number(dev);
        info.device_address = libusb_get_device_address(dev);
        info.device_id      = make_device_id(info.bus_number, info.device_address);
        info.mode           = mode;

        libusb_device_handle* handle = nullptr;
        if (libusb_open(dev, &handle) == LIBUSB_SUCCESS && handle) {
            info.serial = read_string_descriptor(handle, d.iSerialNumber);
            info.meta   = SerialMetadata::parse(info.serial);
            libusb_close(handle);
        }

        result.push_back(std::move(info));
    }

    libusb_free_device_list(list, 1);
    return result;
}

std::unique_ptr<UsbDeviceHandle> LibUsbTransport::open(
    uint32_t device_id,
    idevice_status_t* out_err)
{
    auto set_err = [&](idevice_status_t s) {
        if (out_err) *out_err = s;
    };

    if (!ctx_) {
        set_err(IDEVICE_ERR_IO);
        return nullptr;
    }

    libusb_device** list = nullptr;
    ssize_t count = libusb_get_device_list(ctx_, &list);
    if (count < 0 || !list) {
        set_err(IDEVICE_ERR_IO);
        return nullptr;
    }

    std::unique_ptr<UsbDeviceHandle> opened;

    for (ssize_t i = 0; i < count; ++i) {
        libusb_device* dev = list[i];
        uint8_t bus  = libusb_get_bus_number(dev);
        uint8_t addr = libusb_get_device_address(dev);
        if (make_device_id(bus, addr) != device_id) {
            continue;
        }

        libusb_device_descriptor d{};
        if (libusb_get_device_descriptor(dev, &d) != LIBUSB_SUCCESS) {
            set_err(IDEVICE_ERR_IO);
            break;
        }

        idevice_mode_t mode = idevice_mode_from_pid(d.idVendor, d.idProduct);
        if (mode == IDEVICE_MODE_UNKNOWN) {
            set_err(IDEVICE_ERR_UNSUPPORTED);
            break;
        }

        libusb_device_handle* handle = nullptr;
        int rc = libusb_open(dev, &handle);
        if (rc != LIBUSB_SUCCESS || !handle) {
            set_err(map_libusb_error(rc));
            break;
        }

        UsbEndpointInfo ep{};
        if (mode == IDEVICE_MODE_NORMAL) {
            if (!find_usbmux_config(dev, d, ep)) {
                libusb_close(handle);
                set_err(IDEVICE_ERR_UNSUPPORTED);
                break;
            }
            int active_cfg = 0;
            if (libusb_get_configuration(handle, &active_cfg) != LIBUSB_SUCCESS ||
                active_cfg != static_cast<int>(ep.configuration_value)) {
                libusb_set_auto_detach_kernel_driver(handle, 1);
                rc = libusb_set_configuration(handle, ep.configuration_value);
                if (rc != LIBUSB_SUCCESS) {
                    libusb_close(handle);
                    set_err(map_libusb_error(rc));
                    break;
                }
            }
        } else {
            /* Recovery & DFU modes use Configuration 1, Interface 0 */
            ep.configuration_value = 1;
            ep.interface_number    = 0;
            ep.alt_setting         = 0;
            if (mode == IDEVICE_MODE_RECOVERY) {
                ep.bulk_out_ep         = IDEVICE_RECOVERY_BULK_OUT_EP;
                ep.bulk_out_max_packet = 512;
            }
            libusb_set_configuration(handle, 1);
        }

        libusb_set_auto_detach_kernel_driver(handle, 1);
        rc = libusb_claim_interface(handle, ep.interface_number);
        if (rc != LIBUSB_SUCCESS) {
            libusb_close(handle);
            set_err(map_libusb_error(rc));
            break;
        }

        DeviceDescriptor desc;
        desc.device_id      = device_id;
        desc.vendor_id      = d.idVendor;
        desc.product_id     = d.idProduct;
        desc.bcd_device     = d.bcdDevice;
        desc.bus_number     = bus;
        desc.device_address = addr;
        desc.mode           = mode;
        desc.serial         = read_string_descriptor(handle, d.iSerialNumber);
        desc.meta           = SerialMetadata::parse(desc.serial);

        opened = std::make_unique<LibUsbDeviceHandle>(handle, std::move(desc), ep);
        set_err(IDEVICE_OK);
        break;
    }

    libusb_free_device_list(list, 1);
    if (!opened && out_err && *out_err == IDEVICE_OK) {
        set_err(IDEVICE_ERR_NOT_FOUND);
    }
    return opened;
}

} // namespace idevice

#else /* !IDEVICE_HAVE_LIBUSB */

namespace idevice {

LibUsbTransport::LibUsbTransport() = default;
LibUsbTransport::~LibUsbTransport() = default;

std::vector<DeviceDescriptor> LibUsbTransport::enumerate() const {
    return {};
}

std::unique_ptr<UsbDeviceHandle> LibUsbTransport::open(
    uint32_t /*device_id*/,
    idevice_status_t* out_err)
{
    if (out_err) *out_err = IDEVICE_ERR_UNSUPPORTED;
    return nullptr;
}

} // namespace idevice

#endif /* IDEVICE_HAVE_LIBUSB */
