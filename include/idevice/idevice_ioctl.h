/**
 * @file idevice_ioctl.h
 * @brief Shared IOCTL contract between Windows KMDF driver (usbaapl_oss.sys)
 *        and user-space Windows applications (WinIoctlTransport).
 *
 * Pure C11 header usable in both kernel mode (WDK) and user mode (Win32).
 */

#ifndef IDEVICE_IOCTL_H
#define IDEVICE_IOCTL_H

#include <stdint.h>
#include "idevice_usb_ids.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Windows CTL_CODE fallback for non-Windows hosts / documentation */
#ifndef CTL_CODE
#define FILE_DEVICE_UNKNOWN 0x00000022u
#define METHOD_BUFFERED     0u
#define METHOD_IN_DIRECT    1u
#define METHOD_OUT_DIRECT   2u
#define FILE_ANY_ACCESS     0u
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((uint32_t)(DeviceType) << 16) | ((uint32_t)(Access) << 14) | \
     ((uint32_t)(Function) << 2) | (uint32_t)(Method))
#endif

/* Custom device type for Apple Mobile Device OSS driver */
#define IDEVICE_IOCTL_DEVICE_TYPE 0x8000u

/* Query hardware descriptors, VID/PID, operating mode, serial string, pipe info */
#define IOCTL_IDEVICE_GET_DEVICE_INFO \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x800u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Switch active USB configuration (e.g., to select Apple USBMux config) */
#define IOCTL_IDEVICE_SELECT_CONFIG \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x801u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Select alternate setting on active interface (used by Recovery mode bulk I/O) */
#define IOCTL_IDEVICE_SET_ALT_SETTING \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x802u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Perform a synchronous USB Control Transfer (Vendor / Class / Standard) */
#define IOCTL_IDEVICE_CONTROL_TRANSFER \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x803u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Reset bulk IN/OUT pipes and clear stall conditions */
#define IOCTL_IDEVICE_RESET_PIPES \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x804u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Issue USB port reset / re-enumerate device */
#define IOCTL_IDEVICE_RESET_DEVICE \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x805u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Configure bulk transfer options (e.g., auto-ZLP, timeouts) */
#define IOCTL_IDEVICE_SET_PIPE_POLICY \
    CTL_CODE(IDEVICE_IOCTL_DEVICE_TYPE, 0x806u, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* Maximum UTF-8 serial string length returned by driver */
#define IDEVICE_MAX_SERIAL_LEN 256u

#pragma pack(push, 1)

typedef struct idevice_ioctl_device_info {
    uint16_t vendor_id;
    uint16_t product_id;
    uint16_t bcd_device;
    uint8_t  mode;                  /* idevice_mode_t */
    uint8_t  active_configuration;
    uint8_t  interface_number;
    uint8_t  alt_setting;
    uint8_t  bulk_in_endpoint;
    uint8_t  bulk_out_endpoint;
    uint16_t bulk_in_max_packet;
    uint16_t bulk_out_max_packet;
    uint32_t usb_speed;             /* 1=Low, 2=Full, 3=High, 4=Super */
    char     serial_number[IDEVICE_MAX_SERIAL_LEN];
} idevice_ioctl_device_info_t;

typedef struct idevice_ioctl_select_config {
    uint8_t configuration_value;    /* 0 = auto-select Apple USBMux config */
    uint8_t reserved[3];
} idevice_ioctl_select_config_t;

typedef struct idevice_ioctl_alt_setting {
    uint8_t interface_number;
    uint8_t alternate_setting;
    uint8_t reserved[2];
} idevice_ioctl_alt_setting_t;

typedef struct idevice_ioctl_control_transfer {
    uint8_t  request_type;          /* bmRequestType (bit 7 = 1 for IN, 0 for OUT) */
    uint8_t  request;               /* bRequest */
    uint16_t value;                 /* wValue */
    uint16_t index;                 /* wIndex */
    uint16_t length;                /* wLength */
    uint32_t timeout_ms;            /* Transfer timeout in milliseconds */
    /* Optional payload immediately follows this header in the buffered IOCTL buffer */
} idevice_ioctl_control_transfer_t;

typedef struct idevice_ioctl_pipe_policy {
    uint32_t read_timeout_ms;
    uint32_t write_timeout_ms;
    uint8_t  send_zero_length_packet; /* 1 to append ZLP when write len % max_pkt == 0 */
    uint8_t  reserved[3];
} idevice_ioctl_pipe_policy_t;

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* IDEVICE_IOCTL_H */
