/**
 * @file idevice_driver.h
 * @brief Public C11 API for the Apple iDevice Driver & USBMux stack.
 *
 * Provides clean-room access to Apple Mobile Devices across Normal (USBMux),
 * Recovery (iBoot/iBEC/iBSS), and DFU (SecureROM) modes.
 */

#ifndef IDEVICE_DRIVER_H
#define IDEVICE_DRIVER_H

#include <stddef.h>
#include <stdint.h>
#include "idevice_usb_ids.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(IDEVICE_SHARED_BUILD)
#define IDEVICE_API __declspec(dllexport)
#elif defined(_WIN32) && defined(IDEVICE_SHARED_IMPORT)
#define IDEVICE_API __declspec(dllimport)
#else
#define IDEVICE_API
#endif

/* Status / error codes */
typedef enum idevice_status {
    IDEVICE_OK                   =  0,
    IDEVICE_ERR_INVALID_ARG      = -1,
    IDEVICE_ERR_NOT_FOUND        = -2,
    IDEVICE_ERR_IO               = -3,
    IDEVICE_ERR_TIMEOUT          = -4,
    IDEVICE_ERR_BUSY             = -5,
    IDEVICE_ERR_PROTOCOL         = -6,
    IDEVICE_ERR_CONN_REFUSED     = -7,
    IDEVICE_ERR_CONN_RESET       = -8,
    IDEVICE_ERR_CLOSED           = -9,
    IDEVICE_ERR_UNSUPPORTED      = -10,
    IDEVICE_ERR_NO_MEM           = -11,
    IDEVICE_ERR_STATE            = -12
} idevice_status_t;

/* Opaque handles */
typedef struct idevice_context     idevice_context_t;
typedef struct idevice_mux_session idevice_mux_session_t;
typedef struct idevice_mux_conn    idevice_mux_conn_t;
typedef struct idevice_recovery    idevice_recovery_t;
typedef struct idevice_dfu         idevice_dfu_t;

/* Parsed USB serial / BootROM / iBoot metadata */
typedef struct idevice_serial_meta {
    uint16_t cpid;          /* Chip ID (e.g., 0x8101) */
    uint8_t  cprv;          /* Chip Revision */
    uint8_t  cpfm;          /* Chip Fuse Mode */
    uint8_t  scep;          /* Security Epoch */
    uint8_t  bdid;          /* Board ID */
    uint64_t ecid;          /* Exclusive Chip ID */
    uint8_t  ibfl;          /* iBoot Flags */
    int      has_cpid;
    int      has_ecid;
    char     srtg[64];      /* SecureROM tag (e.g., "iBoot-5281.0.0.100.45") */
    char     srnm[64];      /* Device serial number */
    char     nonc[128];     /* AP nonce hex string */
    char     udid[64];      /* Normal-mode UDID */
} idevice_serial_meta_t;

/* Enumerated USB device descriptor summary */
typedef struct idevice_info {
    uint32_t       device_id;       /* Stable host-assigned ID */
    uint16_t       vendor_id;
    uint16_t       product_id;
    uint16_t       bcd_device;
    uint8_t        bus_number;
    uint8_t        device_address;
    idevice_mode_t mode;
    char           serial[256];     /* Raw USB iSerialNumber string */
    idevice_serial_meta_t meta;
} idevice_info_t;

/* DFU status structure (USB DFU 1.1 Section 6.1.2) */
typedef struct idevice_dfu_status {
    uint8_t  status;                /* bStatus (0 = OK) */
    uint32_t poll_timeout_ms;       /* bwPollTimeout (24-bit) */
    uint8_t  state;                 /* bState */
    uint8_t  string_index;          /* iString */
} idevice_dfu_status_t;

/* Progress callback for Recovery / DFU firmware uploads */
typedef void (*idevice_progress_cb_t)(size_t bytes_sent, size_t total_bytes, void* user_data);

/* --- Utility --- */
IDEVICE_API const char* idevice_status_str(idevice_status_t status);
IDEVICE_API const char* idevice_mode_str(idevice_mode_t mode);
IDEVICE_API idevice_status_t idevice_parse_serial_string(
    const char* serial,
    idevice_serial_meta_t* out_meta);

/* --- Context & Discovery --- */
IDEVICE_API idevice_status_t idevice_context_create(idevice_context_t** out_ctx);
IDEVICE_API void             idevice_context_destroy(idevice_context_t* ctx);

IDEVICE_API idevice_status_t idevice_enumerate(
    idevice_context_t* ctx,
    idevice_info_t** out_list,
    size_t* out_count);
IDEVICE_API void idevice_free_list(idevice_info_t* list);

/* --- Normal Mode: USBMux Session & TCP-over-USB Connections --- */
IDEVICE_API idevice_status_t idevice_mux_open(
    idevice_context_t* ctx,
    uint32_t device_id,
    idevice_mux_session_t** out_session);
IDEVICE_API void idevice_mux_close(idevice_mux_session_t* session);

IDEVICE_API uint32_t idevice_mux_get_protocol_version(const idevice_mux_session_t* session);

IDEVICE_API idevice_status_t idevice_mux_connect(
    idevice_mux_session_t* session,
    uint16_t device_port,
    uint32_t timeout_ms,
    idevice_mux_conn_t** out_conn);

IDEVICE_API idevice_status_t idevice_mux_send(
    idevice_mux_conn_t* conn,
    const uint8_t* data,
    size_t length,
    size_t* out_sent,
    uint32_t timeout_ms);

IDEVICE_API idevice_status_t idevice_mux_recv(
    idevice_mux_conn_t* conn,
    uint8_t* buffer,
    size_t capacity,
    size_t* out_received,
    uint32_t timeout_ms);

IDEVICE_API void idevice_mux_disconnect(idevice_mux_conn_t* conn);

/* --- Recovery Mode (iBoot / iBEC / iBSS) --- */
IDEVICE_API idevice_status_t idevice_recovery_open(
    idevice_context_t* ctx,
    uint32_t device_id,
    idevice_recovery_t** out_rec);
IDEVICE_API void idevice_recovery_close(idevice_recovery_t* rec);

IDEVICE_API idevice_status_t idevice_recovery_send_command(
    idevice_recovery_t* rec,
    const char* command);

IDEVICE_API idevice_status_t idevice_recovery_send_buffer(
    idevice_recovery_t* rec,
    const uint8_t* data,
    size_t length,
    idevice_progress_cb_t progress_cb,
    void* user_data);

IDEVICE_API idevice_status_t idevice_recovery_getenv(
    idevice_recovery_t* rec,
    const char* variable,
    char* out_value,
    size_t value_capacity);

IDEVICE_API idevice_status_t idevice_recovery_exit(idevice_recovery_t* rec);

/* --- DFU Mode (SecureROM) --- */
IDEVICE_API idevice_status_t idevice_dfu_open(
    idevice_context_t* ctx,
    uint32_t device_id,
    idevice_dfu_t** out_dfu);
IDEVICE_API void idevice_dfu_close(idevice_dfu_t* dfu);

IDEVICE_API idevice_status_t idevice_dfu_get_status(
    idevice_dfu_t* dfu,
    idevice_dfu_status_t* out_status);

IDEVICE_API idevice_status_t idevice_dfu_clear_status(idevice_dfu_t* dfu);
IDEVICE_API idevice_status_t idevice_dfu_abort(idevice_dfu_t* dfu);

IDEVICE_API idevice_status_t idevice_dfu_send_image(
    idevice_dfu_t* dfu,
    const uint8_t* data,
    size_t length,
    idevice_progress_cb_t progress_cb,
    void* user_data);

#ifdef __cplusplus
}
#endif

#endif /* IDEVICE_DRIVER_H */
