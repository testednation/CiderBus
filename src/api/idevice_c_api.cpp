/**
 * @file idevice_c_api.cpp
 * @brief C11 ABI bridge wrapping the C++20 iDevice driver core.
 */

#include "idevice/idevice_driver.h"
#include "idevice/idevice_driver.hpp"

#include <cstdlib>
#include <cstring>
#include <memory>

#include "../protocol/dfu.hpp"
#include "../protocol/recovery.hpp"
#include "../protocol/usbmux_usb.hpp"

struct idevice_context {
    std::shared_ptr<idevice::DriverContext> inner;
};

struct idevice_mux_session {
    std::shared_ptr<idevice::MuxSession> inner;
};

struct idevice_mux_conn {
    std::shared_ptr<idevice::MuxConnection> inner;
};

struct idevice_recovery {
    std::unique_ptr<idevice::RecoveryClient> inner;
};

struct idevice_dfu {
    std::unique_ptr<idevice::DfuClient> inner;
};

namespace {

void copy_str(char* dst, size_t cap, const std::string& src) {
    if (!dst || cap == 0) return;
    size_t n = src.size() < (cap - 1) ? src.size() : (cap - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

void fill_c_meta(const idevice::SerialMetadata& m, idevice_serial_meta_t* out) {
    std::memset(out, 0, sizeof(*out));
    if (m.cpid) { out->cpid = *m.cpid; out->has_cpid = 1; }
    if (m.cprv) out->cprv = *m.cprv;
    if (m.cpfm) out->cpfm = *m.cpfm;
    if (m.scep) out->scep = *m.scep;
    if (m.bdid) out->bdid = *m.bdid;
    if (m.ecid) { out->ecid = *m.ecid; out->has_ecid = 1; }
    if (m.ibfl) out->ibfl = *m.ibfl;
    copy_str(out->srtg, sizeof(out->srtg), m.srtg);
    copy_str(out->srnm, sizeof(out->srnm), m.srnm);
    copy_str(out->nonc, sizeof(out->nonc), m.nonc);
    copy_str(out->udid, sizeof(out->udid), m.udid);
}

} // namespace

/* Internal helper for C++ tests to wrap a custom DriverContext into C handle */
extern "C" idevice_context_t* idevice_context_wrap_cpp(std::shared_ptr<idevice::DriverContext> ctx) {
    auto* c = new (std::nothrow) idevice_context{std::move(ctx)};
    return c;
}

extern "C" {

const char* idevice_status_str(idevice_status_t status) {
    switch (status) {
    case IDEVICE_OK:               return "OK";
    case IDEVICE_ERR_INVALID_ARG:  return "Invalid argument";
    case IDEVICE_ERR_NOT_FOUND:    return "Device not found";
    case IDEVICE_ERR_IO:           return "USB I/O error";
    case IDEVICE_ERR_TIMEOUT:      return "Operation timed out";
    case IDEVICE_ERR_BUSY:         return "Device or resource busy";
    case IDEVICE_ERR_PROTOCOL:     return "Protocol error";
    case IDEVICE_ERR_CONN_REFUSED: return "Connection refused";
    case IDEVICE_ERR_CONN_RESET:   return "Connection reset";
    case IDEVICE_ERR_CLOSED:       return "Handle or connection closed";
    case IDEVICE_ERR_UNSUPPORTED:  return "Unsupported operation or device";
    case IDEVICE_ERR_NO_MEM:       return "Out of memory";
    case IDEVICE_ERR_STATE:        return "Invalid device mode or state";
    default:                       return "Unknown error";
    }
}

const char* idevice_mode_str(idevice_mode_t mode) {
    switch (mode) {
    case IDEVICE_MODE_NORMAL:   return "Normal (USBMux)";
    case IDEVICE_MODE_RECOVERY: return "Recovery (iBoot)";
    case IDEVICE_MODE_DFU:      return "DFU (SecureROM)";
    case IDEVICE_MODE_WTF:      return "WTF";
    default:                    return "Unknown";
    }
}

idevice_status_t idevice_parse_serial_string(
    const char* serial,
    idevice_serial_meta_t* out_meta)
{
    if (!serial || !out_meta) return IDEVICE_ERR_INVALID_ARG;
    try {
        auto parsed = idevice::SerialMetadata::parse(serial);
        fill_c_meta(parsed, out_meta);
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

idevice_status_t idevice_context_create(idevice_context_t** out_ctx) {
    if (!out_ctx) return IDEVICE_ERR_INVALID_ARG;
    *out_ctx = nullptr;
    try {
        auto ctx = idevice::DriverContext::create_default();
        auto* handle = new (std::nothrow) idevice_context{std::move(ctx)};
        if (!handle) return IDEVICE_ERR_NO_MEM;
        *out_ctx = handle;
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

void idevice_context_destroy(idevice_context_t* ctx) {
    delete ctx;
}

idevice_status_t idevice_enumerate(
    idevice_context_t* ctx,
    idevice_info_t** out_list,
    size_t* out_count)
{
    if (!ctx || !out_list || !out_count) return IDEVICE_ERR_INVALID_ARG;
    *out_list  = nullptr;
    *out_count = 0;

    try {
        auto devs = ctx->inner->enumerate();
        if (devs.empty()) return IDEVICE_OK;

        auto* arr = static_cast<idevice_info_t*>(std::calloc(devs.size(), sizeof(idevice_info_t)));
        if (!arr) return IDEVICE_ERR_NO_MEM;

        for (size_t i = 0; i < devs.size(); ++i) {
            const auto& d = devs[i];
            arr[i].device_id      = d.device_id;
            arr[i].vendor_id      = d.vendor_id;
            arr[i].product_id     = d.product_id;
            arr[i].bcd_device     = d.bcd_device;
            arr[i].bus_number     = d.bus_number;
            arr[i].device_address = d.device_address;
            arr[i].mode           = d.mode;
            copy_str(arr[i].serial, sizeof(arr[i].serial), d.serial);
            fill_c_meta(d.meta, &arr[i].meta);
        }

        *out_list  = arr;
        *out_count = devs.size();
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

void idevice_free_list(idevice_info_t* list) {
    std::free(list);
}

idevice_status_t idevice_mux_open(
    idevice_context_t* ctx,
    uint32_t device_id,
    idevice_mux_session_t** out_session)
{
    if (!ctx || !out_session) return IDEVICE_ERR_INVALID_ARG;
    *out_session = nullptr;
    try {
        idevice_status_t st = IDEVICE_OK;
        auto sess = ctx->inner->open_mux(device_id, &st);
        if (!sess) return st;
        auto* h = new (std::nothrow) idevice_mux_session{std::move(sess)};
        if (!h) return IDEVICE_ERR_NO_MEM;
        *out_session = h;
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

void idevice_mux_close(idevice_mux_session_t* session) {
    if (session && session->inner) {
        session->inner->shutdown();
    }
    delete session;
}

uint32_t idevice_mux_get_protocol_version(const idevice_mux_session_t* session) {
    return (session && session->inner) ? session->inner->protocol_version() : 0u;
}

idevice_status_t idevice_mux_connect(
    idevice_mux_session_t* session,
    uint16_t device_port,
    uint32_t timeout_ms,
    idevice_mux_conn_t** out_conn)
{
    if (!session || !session->inner || !out_conn) return IDEVICE_ERR_INVALID_ARG;
    *out_conn = nullptr;
    try {
        idevice_status_t st = IDEVICE_OK;
        auto conn = session->inner->connect(device_port, timeout_ms, &st);
        if (!conn) return st;
        auto* h = new (std::nothrow) idevice_mux_conn{std::move(conn)};
        if (!h) return IDEVICE_ERR_NO_MEM;
        *out_conn = h;
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

idevice_status_t idevice_mux_send(
    idevice_mux_conn_t* conn,
    const uint8_t* data,
    size_t length,
    size_t* out_sent,
    uint32_t timeout_ms)
{
    if (!conn || !conn->inner || (!data && length > 0)) return IDEVICE_ERR_INVALID_ARG;
    size_t sent = 0;
    idevice_status_t st = conn->inner->send(std::span<const uint8_t>(data, length), sent, timeout_ms);
    if (out_sent) *out_sent = sent;
    return st;
}

idevice_status_t idevice_mux_recv(
    idevice_mux_conn_t* conn,
    uint8_t* buffer,
    size_t capacity,
    size_t* out_received,
    uint32_t timeout_ms)
{
    if (!conn || !conn->inner || (!buffer && capacity > 0)) return IDEVICE_ERR_INVALID_ARG;
    size_t got = 0;
    idevice_status_t st = conn->inner->recv(std::span<uint8_t>(buffer, capacity), got, timeout_ms);
    if (out_received) *out_received = got;
    return st;
}

void idevice_mux_disconnect(idevice_mux_conn_t* conn) {
    if (conn && conn->inner) {
        conn->inner->close();
    }
    delete conn;
}

idevice_status_t idevice_recovery_open(
    idevice_context_t* ctx,
    uint32_t device_id,
    idevice_recovery_t** out_rec)
{
    if (!ctx || !out_rec) return IDEVICE_ERR_INVALID_ARG;
    *out_rec = nullptr;
    try {
        idevice_status_t st = IDEVICE_OK;
        auto rec = ctx->inner->open_recovery(device_id, &st);
        if (!rec) return st;
        auto* h = new (std::nothrow) idevice_recovery{std::move(rec)};
        if (!h) return IDEVICE_ERR_NO_MEM;
        *out_rec = h;
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

void idevice_recovery_close(idevice_recovery_t* rec) {
    delete rec;
}

idevice_status_t idevice_recovery_send_command(idevice_recovery_t* rec, const char* command) {
    if (!rec || !rec->inner || !command) return IDEVICE_ERR_INVALID_ARG;
    return rec->inner->send_command(command);
}

idevice_status_t idevice_recovery_send_buffer(
    idevice_recovery_t* rec,
    const uint8_t* data,
    size_t length,
    idevice_progress_cb_t progress_cb,
    void* user_data)
{
    if (!rec || !rec->inner || (!data && length > 0)) return IDEVICE_ERR_INVALID_ARG;
    idevice::ProgressCallback cb;
    if (progress_cb) {
        cb = [progress_cb, user_data](size_t sent, size_t total) {
            progress_cb(sent, total, user_data);
        };
    }
    return rec->inner->send_buffer(std::span<const uint8_t>(data, length), cb);
}

idevice_status_t idevice_recovery_getenv(
    idevice_recovery_t* rec,
    const char* variable,
    char* out_value,
    size_t value_capacity)
{
    if (!rec || !rec->inner || !variable || !out_value || value_capacity == 0) {
        return IDEVICE_ERR_INVALID_ARG;
    }
    std::string val;
    idevice_status_t st = rec->inner->getenv(variable, val);
    if (st == IDEVICE_OK) {
        copy_str(out_value, value_capacity, val);
    }
    return st;
}

idevice_status_t idevice_recovery_exit(idevice_recovery_t* rec) {
    if (!rec || !rec->inner) return IDEVICE_ERR_INVALID_ARG;
    return rec->inner->exit_recovery();
}

idevice_status_t idevice_dfu_open(
    idevice_context_t* ctx,
    uint32_t device_id,
    idevice_dfu_t** out_dfu)
{
    if (!ctx || !out_dfu) return IDEVICE_ERR_INVALID_ARG;
    *out_dfu = nullptr;
    try {
        idevice_status_t st = IDEVICE_OK;
        auto dfu = ctx->inner->open_dfu(device_id, &st);
        if (!dfu) return st;
        auto* h = new (std::nothrow) idevice_dfu{std::move(dfu)};
        if (!h) return IDEVICE_ERR_NO_MEM;
        *out_dfu = h;
        return IDEVICE_OK;
    } catch (...) {
        return IDEVICE_ERR_NO_MEM;
    }
}

void idevice_dfu_close(idevice_dfu_t* dfu) {
    delete dfu;
}

idevice_status_t idevice_dfu_get_status(idevice_dfu_t* dfu, idevice_dfu_status_t* out_status) {
    if (!dfu || !dfu->inner || !out_status) return IDEVICE_ERR_INVALID_ARG;
    idevice::DfuStatus ds{};
    idevice_status_t st = dfu->inner->get_status(ds);
    if (st == IDEVICE_OK) {
        out_status->status          = ds.status;
        out_status->poll_timeout_ms = ds.poll_timeout_ms;
        out_status->state           = ds.state;
        out_status->string_index    = ds.string_index;
    }
    return st;
}

idevice_status_t idevice_dfu_clear_status(idevice_dfu_t* dfu) {
    if (!dfu || !dfu->inner) return IDEVICE_ERR_INVALID_ARG;
    return dfu->inner->clear_status();
}

idevice_status_t idevice_dfu_abort(idevice_dfu_t* dfu) {
    if (!dfu || !dfu->inner) return IDEVICE_ERR_INVALID_ARG;
    return dfu->inner->abort();
}

idevice_status_t idevice_dfu_send_image(
    idevice_dfu_t* dfu,
    const uint8_t* data,
    size_t length,
    idevice_progress_cb_t progress_cb,
    void* user_data)
{
    if (!dfu || !dfu->inner || (!data && length > 0)) return IDEVICE_ERR_INVALID_ARG;
    idevice::ProgressCallback cb;
    if (progress_cb) {
        cb = [progress_cb, user_data](size_t sent, size_t total) {
            progress_cb(sent, total, user_data);
        };
    }
    return dfu->inner->send_image(std::span<const uint8_t>(data, length), cb);
}

} // extern "C"
