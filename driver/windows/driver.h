/**
 * @file driver.h
 * @brief Internal definitions for the clean-room Windows KMDF Apple Mobile Device USB driver.
 *
 * Pure C11 KMDF driver (usbaapl_oss.sys) implementing Normal (USBMux),
 * Recovery, and DFU USB device handling on Windows 10/11 (x64 & ARM64).
 */

#ifndef USBAAPL_OSS_DRIVER_H
#define USBAAPL_OSS_DRIVER_H

#define IDEVICE_KMDF_DRIVER 1

#include <ntddk.h>
#include <wdf.h>
#include <usb.h>
#include <usbdlib.h>
#include <wdfusb.h>
#include <initguid.h>

#include "idevice/idevice_usb_ids.h"
#include "idevice/idevice_ioctl.h"

#define IDEVICE_POOL_TAG 'vpDi' /* 'iDpv' */

/* Windows Device Interface GUIDs */
DEFINE_GUID(GUID_DEVINTERFACE_APPLE_USBMUX,
    0xF0B32BE3, 0x6678, 0x4879, 0x92, 0x30, 0x0E, 0x38, 0x58, 0xA8, 0xB3, 0xC5);

DEFINE_GUID(GUID_DEVINTERFACE_APPLE_DFU_REC,
    0xED82A167, 0xD61A, 0x4AF6, 0x9A, 0xB6, 0x11, 0xE5, 0x22, 0x36, 0xC5, 0x76);

#if DBG
#define IDEVICE_LOG(fmt, ...) \
    KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_INFO_LEVEL, "[usbaapl_oss] " fmt "\n", ##__VA_ARGS__))
#define IDEVICE_ERR(fmt, ...) \
    KdPrintEx((DPFLTR_IHVDRIVER_ID, DPFLTR_ERROR_LEVEL, "[usbaapl_oss][ERR] " fmt "\n", ##__VA_ARGS__))
#else
#define IDEVICE_LOG(fmt, ...) ((void)0)
#define IDEVICE_ERR(fmt, ...) ((void)0)
#endif

typedef struct _IDEVICE_DEVICE_CONTEXT {
    WDFUSBDEVICE      UsbDevice;
    WDFUSBINTERFACE   UsbInterface;
    WDFUSBPIPE        BulkReadPipe;
    WDFUSBPIPE        BulkWritePipe;
    WDFQUEUE          DefaultQueue;

    USB_DEVICE_DESCRIPTOR DeviceDescriptor;
    idevice_mode_t    Mode;

    UCHAR             ActiveConfigValue;
    UCHAR             InterfaceNumber;
    UCHAR             AlternateSetting;

    UCHAR             BulkInEndpoint;
    UCHAR             BulkOutEndpoint;
    USHORT            BulkInMaxPacket;
    USHORT            BulkOutMaxPacket;
    ULONG             UsbSpeed;

    /* Pipe I/O policy */
    ULONG             ReadTimeoutMs;
    ULONG             WriteTimeoutMs;
    BOOLEAN           SendZeroLengthPacket;

    /* UTF-8 converted USB iSerialNumber */
    CHAR              SerialNumber[IDEVICE_MAX_SERIAL_LEN];
} IDEVICE_DEVICE_CONTEXT, *PIDEVICE_DEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(IDEVICE_DEVICE_CONTEXT, IDeviceGetContext)

/* Driver entry & lifecycle callbacks (driver.c) */
DRIVER_INITIALIZE                 DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD         IDeviceEvtDriverDeviceAdd;
EVT_WDF_OBJECT_CONTEXT_CLEANUP    IDeviceEvtDriverContextCleanup;

/* Hardware & power callbacks (device.c) */
EVT_WDF_DEVICE_PREPARE_HARDWARE   IDeviceEvtDevicePrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE   IDeviceEvtDeviceReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY           IDeviceEvtDeviceD0Entry;
EVT_WDF_DEVICE_D0_EXIT            IDeviceEvtDeviceD0Exit;

NTSTATUS IDeviceConfigureUsbPipes(
    _In_ PIDEVICE_DEVICE_CONTEXT DevCtx,
    _In_ UCHAR RequestedConfigValue);

NTSTATUS IDeviceBindInterfacePipes(
    _In_ PIDEVICE_DEVICE_CONTEXT DevCtx);

/* I/O queue callbacks (io.c) */
EVT_WDF_IO_QUEUE_IO_READ           IDeviceEvtIoRead;
EVT_WDF_IO_QUEUE_IO_WRITE          IDeviceEvtIoWrite;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL IDeviceEvtIoDeviceControl;

#endif /* USBAAPL_OSS_DRIVER_H */
