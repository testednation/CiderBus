/**
 * @file usbaapl_wdm.h
 * @brief Clean-room Windows WDM kernel-mode USB driver for Apple Mobile Devices.
 *
 * Compiles with MinGW-w64 (both i686 x86 and x86_64 x64) AND Microsoft WDK
 * into a native Windows kernel-mode driver binary (usbaapl_oss.sys).
 */

#ifndef USBAAPL_WDM_H
#define USBAAPL_WDM_H

#define IDEVICE_KMDF_DRIVER 1

#include <ntddk.h>
#include <wdm.h>
#include <usb.h>
#include <usbioctl.h>
#include <usbdlib.h>

#include "idevice/idevice_usb_ids.h"
#include "idevice/idevice_ioctl.h"

#define USBAAPL_POOL_TAG 0x70417355u /* 'UsAp' */

typedef struct _USBAAPL_DEVICE_EXTENSION {
    PDEVICE_OBJECT            Self;
    PDEVICE_OBJECT            PhysicalDeviceObject;
    PDEVICE_OBJECT            LowerDeviceObject;

    IO_REMOVE_LOCK            RemoveLock;
    UNICODE_STRING            InterfaceName;
    BOOLEAN                   InterfaceRegistered;
    BOOLEAN                   Started;
    BOOLEAN                   Removed;

    USB_DEVICE_DESCRIPTOR     DeviceDescriptor;
    idevice_mode_t            Mode;

    USBD_CONFIGURATION_HANDLE ConfigurationHandle;
    PUSBD_INTERFACE_INFORMATION InterfaceInfo;

    UCHAR                     ActiveConfigValue;
    UCHAR                     InterfaceNumber;
    UCHAR                     AlternateSetting;

    USBD_PIPE_HANDLE          BulkInPipe;
    USBD_PIPE_HANDLE          BulkOutPipe;
    UCHAR                     BulkInEndpoint;
    UCHAR                     BulkOutEndpoint;
    USHORT                    BulkInMaxPacket;
    USHORT                    BulkOutMaxPacket;

    ULONG                     ReadTimeoutMs;
    ULONG                     WriteTimeoutMs;
    BOOLEAN                   SendZeroLengthPacket;

    CHAR                      SerialNumber[IDEVICE_MAX_SERIAL_LEN];
} USBAAPL_DEVICE_EXTENSION, *PUSBAAPL_DEVICE_EXTENSION;

typedef struct _USBAAPL_BULK_CONTEXT {
    PUSBAAPL_DEVICE_EXTENSION DevExt;
    PURB                      Urb;
    ULONG                     OriginalLength;
    BOOLEAN                   NeedZlp;
    BOOLEAN                   IsZlpStage;
} USBAAPL_BULK_CONTEXT, *PUSBAAPL_BULK_CONTEXT;

/* Driver entry & PnP */
NTSTATUS NTAPI DriverEntry(
    PDRIVER_OBJECT  DriverObject,
    PUNICODE_STRING RegistryPath);

NTSTATUS NTAPI UsbAaplAddDevice(
    PDRIVER_OBJECT DriverObject,
    PDEVICE_OBJECT PhysicalDeviceObject);

VOID NTAPI UsbAaplUnload(PDRIVER_OBJECT DriverObject);

/* IRP Major Function Handlers */
NTSTATUS NTAPI UsbAaplDispatchCreateClose(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS NTAPI UsbAaplDispatchCleanup(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS NTAPI UsbAaplDispatchReadWrite(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS NTAPI UsbAaplDispatchDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS NTAPI UsbAaplDispatchPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp);
NTSTATUS NTAPI UsbAaplDispatchPower(PDEVICE_OBJECT DeviceObject, PIRP Irp);

#endif /* USBAAPL_WDM_H */
