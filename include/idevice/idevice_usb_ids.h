/**
 * @file idevice_usb_ids.h
 * @brief Shared Apple Mobile Device USB identifiers, interface classes, and GUIDs.
 *
 * Pure C11 header shared between the Windows KMDF kernel-mode driver
 * (usbaapl_oss.sys) and the cross-platform user-space library/daemon.
 */

#ifndef IDEVICE_USB_IDS_H
#define IDEVICE_USB_IDS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Apple Inc. USB Vendor ID */
#define IDEVICE_APPLE_VID                 0x05ACu

/* Normal Mode Product IDs (Apple Mobile Device USB Composite / USBMux) */
#define IDEVICE_PID_NORMAL_MIN            0x1290u
#define IDEVICE_PID_NORMAL_MAX            0x12AFu

#define IDEVICE_PID_IPHONE_1G             0x1290u
#define IDEVICE_PID_IPOD_TOUCH_1G         0x1291u
#define IDEVICE_PID_IPHONE_3G             0x1292u
#define IDEVICE_PID_IPOD_TOUCH_2G         0x1293u
#define IDEVICE_PID_IPHONE_3GS            0x1294u
#define IDEVICE_PID_IPHONE_4              0x1297u
#define IDEVICE_PID_IPAD_1G               0x129Au
#define IDEVICE_PID_IPHONE_4S             0x12A0u
#define IDEVICE_PID_IOS_COMPOSITE         0x12A8u /* Modern iPhone / iPad / iPod Touch */
#define IDEVICE_PID_IPAD_COMPOSITE        0x12ABu

/* Recovery Mode Product IDs (iBoot / iBEC / iBSS) */
#define IDEVICE_PID_RECOVERY_V1           0x1280u
#define IDEVICE_PID_RECOVERY_V2           0x1281u /* Standard Recovery Mode */
#define IDEVICE_PID_RECOVERY_V3           0x1282u
#define IDEVICE_PID_RECOVERY_V4           0x1283u

/* DFU & WTF Mode Product IDs (SecureROM) */
#define IDEVICE_PID_WTF                   0x1222u
#define IDEVICE_PID_DFU                   0x1227u /* Standard DFU Mode */
#define IDEVICE_PID_KIS_DFU               0x1881u

/* Apple USBMux USB Interface Descriptor Triplet */
#define IDEVICE_USB_CLASS_VENDOR          0xFFu
#define IDEVICE_USB_SUBCLASS_USBMUX       0xFEu
#define IDEVICE_USB_PROTOCOL_USBMUX       0x02u

/* Apple USB Mode Switch Vendor Control Request */
#define IDEVICE_USB_REQ_TYPE_VENDOR_OUT   0x40u
#define IDEVICE_USB_REQ_TYPE_VENDOR_IN    0xC0u
#define IDEVICE_USB_REQ_MODE_SWITCH       0x52u

/* Recovery Mode USB Constants */
#define IDEVICE_RECOVERY_REQ_CMD_TYPE     0x40u
#define IDEVICE_RECOVERY_REQ_FILE_TYPE    0x41u
#define IDEVICE_RECOVERY_BULK_OUT_EP      0x04u
#define IDEVICE_RECOVERY_MAX_CMD_LEN      512u
#define IDEVICE_RECOVERY_CHUNK_SIZE       0x8000u

/* USB DFU 1.1 + Apple SecureROM Constants */
#define IDEVICE_DFU_REQ_TYPE_OUT          0x21u
#define IDEVICE_DFU_REQ_TYPE_IN           0xA1u
#define IDEVICE_DFU_DETACH                0x00u
#define IDEVICE_DFU_DNLOAD                0x01u
#define IDEVICE_DFU_UPLOAD                0x02u
#define IDEVICE_DFU_GETSTATUS             0x03u
#define IDEVICE_DFU_CLRSTATUS             0x04u
#define IDEVICE_DFU_GETSTATE              0x05u
#define IDEVICE_DFU_ABORT                 0x06u
#define IDEVICE_DFU_MAX_PACKET_SIZE       2048u

/* Operating mode of a connected Apple iDevice */
typedef enum idevice_mode {
    IDEVICE_MODE_UNKNOWN  = 0,
    IDEVICE_MODE_NORMAL   = 1,
    IDEVICE_MODE_RECOVERY = 2,
    IDEVICE_MODE_DFU      = 3,
    IDEVICE_MODE_WTF      = 4
} idevice_mode_t;

static inline idevice_mode_t idevice_mode_from_pid(uint16_t vid, uint16_t pid) {
    if (vid != IDEVICE_APPLE_VID) {
        return IDEVICE_MODE_UNKNOWN;
    }
    if (pid >= IDEVICE_PID_NORMAL_MIN && pid <= IDEVICE_PID_NORMAL_MAX) {
        return IDEVICE_MODE_NORMAL;
    }
    if (pid == IDEVICE_PID_RECOVERY_V1 || pid == IDEVICE_PID_RECOVERY_V2 ||
        pid == IDEVICE_PID_RECOVERY_V3 || pid == IDEVICE_PID_RECOVERY_V4) {
        return IDEVICE_MODE_RECOVERY;
    }
    if (pid == IDEVICE_PID_DFU || pid == IDEVICE_PID_KIS_DFU) {
        return IDEVICE_MODE_DFU;
    }
    if (pid == IDEVICE_PID_WTF) {
        return IDEVICE_MODE_WTF;
    }
    return IDEVICE_MODE_UNKNOWN;
}

static inline int idevice_is_apple_mobile_device(uint16_t vid, uint16_t pid) {
    return idevice_mode_from_pid(vid, pid) != IDEVICE_MODE_UNKNOWN;
}

/*
 * Windows Device Interface GUIDs
 *
 * Compatible with Apple Mobile Device USB Driver interfaces:
 * - Normal / USBMux interface:   {F0B32BE3-6678-4879-9230-0E3858A8B3C5}
 * - Recovery / DFU interface:    {ED82A167-D61A-4AF6-9AB6-11E52236C576}
 */
#if defined(_WIN32) || defined(IDEVICE_KMDF_DRIVER) || defined(IDEVICE_DEFINE_GUID_STRUCT)
#ifndef DEFINE_GUID
#ifdef __cplusplus
extern "C" {
#endif
typedef struct _IDEVICE_GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} IDEVICE_GUID;
#ifdef __cplusplus
}
#endif
#endif
#endif

#define IDEVICE_GUID_USBMUX_STR   "{F0B32BE3-6678-4879-9230-0E3858A8B3C5}"
#define IDEVICE_GUID_DFU_REC_STR  "{ED82A167-D61A-4AF6-9AB6-11E52236C576}"

#ifdef __cplusplus
}
#endif

#endif /* IDEVICE_USB_IDS_H */
