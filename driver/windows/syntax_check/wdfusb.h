#ifndef IDEVICE_WDK_SYNTAX_SHIM_WDFUSB_H
#define IDEVICE_WDK_SYNTAX_SHIM_WDFUSB_H

#include "wdf.h"
#include "usb.h"

typedef struct _WDFUSBDEVICE__*    WDFUSBDEVICE;
typedef struct _WDFUSBINTERFACE__* WDFUSBINTERFACE;
typedef struct _WDFUSBPIPE__*      WDFUSBPIPE;

#define WDF_USB_DEVICE_TRAIT_AT_HIGH_SPEED 0x00000002u

typedef enum _WDF_USB_PIPE_TYPE {
    WdfUsbPipeTypeInvalid = 0,
    WdfUsbPipeTypeControl,
    WdfUsbPipeTypeIsochronous,
    WdfUsbPipeTypeBulk,
    WdfUsbPipeTypeInterrupt
} WDF_USB_PIPE_TYPE;

typedef struct _WDF_USB_DEVICE_INFORMATION {
    ULONG Size;
    ULONG Traits;
} WDF_USB_DEVICE_INFORMATION, *PWDF_USB_DEVICE_INFORMATION;

typedef struct _WDF_USB_PIPE_INFORMATION {
    ULONG             Size;
    ULONG             MaximumPacketSize;
    UCHAR             EndpointAddress;
    UCHAR             Interval;
    UCHAR             SettingIndex;
    WDF_USB_PIPE_TYPE PipeType;
} WDF_USB_PIPE_INFORMATION, *PWDF_USB_PIPE_INFORMATION;

typedef struct _WDF_USB_DEVICE_SELECT_CONFIG_PARAMS {
    ULONG Size;
    ULONG Type;
} WDF_USB_DEVICE_SELECT_CONFIG_PARAMS, *PWDF_USB_DEVICE_SELECT_CONFIG_PARAMS;

typedef struct _WDF_USB_INTERFACE_SELECT_SETTING_PARAMS {
    ULONG Size;
    UCHAR SettingIndex;
} WDF_USB_INTERFACE_SELECT_SETTING_PARAMS, *PWDF_USB_INTERFACE_SELECT_SETTING_PARAMS;

typedef struct _WDF_USB_CONTROL_SETUP_PACKET {
    struct {
        union { UCHAR Byte; } bm;
        UCHAR bRequest;
        union { USHORT Value; } wValue;
        union { USHORT Value; } wIndex;
        USHORT wLength;
    } Packet;
} WDF_USB_CONTROL_SETUP_PACKET, *PWDF_USB_CONTROL_SETUP_PACKET;

#define WDF_USB_DEVICE_INFORMATION_INIT(i) memset((i), 0, sizeof(*(i)))
#define WDF_USB_PIPE_INFORMATION_INIT(i) memset((i), 0, sizeof(*(i)))
#define WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_MULTIPLE_INTERFACES(p, n, s) memset((p), 0, sizeof(*(p)))
#define WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_SINGLE_INTERFACE(p) memset((p), 0, sizeof(*(p)))
#define WDF_USB_INTERFACE_SELECT_SETTING_PARAMS_INIT_SETTING(p, idx) do { memset((p), 0, sizeof(*(p))); (p)->SettingIndex = (idx); } while (0)

extern NTSTATUS        WdfUsbTargetDeviceCreate(WDFDEVICE, PWDF_OBJECT_ATTRIBUTES, WDFUSBDEVICE*);
extern VOID            WdfUsbTargetDeviceGetDeviceDescriptor(WDFUSBDEVICE, PUSB_DEVICE_DESCRIPTOR);
extern NTSTATUS        WdfUsbTargetDeviceRetrieveInformation(WDFUSBDEVICE, PWDF_USB_DEVICE_INFORMATION);
extern NTSTATUS        WdfUsbTargetDeviceQueryString(WDFUSBDEVICE, WDFREQUEST, PWDF_REQUEST_SEND_OPTIONS, WCHAR*, USHORT*, UCHAR, USHORT);
extern NTSTATUS        WdfUsbTargetDeviceRetrieveConfigDescriptor(WDFUSBDEVICE, PVOID, USHORT*);
extern NTSTATUS        WdfUsbTargetDeviceSelectConfig(WDFUSBDEVICE, PWDF_OBJECT_ATTRIBUTES, PWDF_USB_DEVICE_SELECT_CONFIG_PARAMS);
extern UCHAR           WdfUsbTargetDeviceGetNumInterfaces(WDFUSBDEVICE);
extern WDFUSBINTERFACE WdfUsbTargetDeviceGetInterface(WDFUSBDEVICE, UCHAR);
extern VOID            WdfUsbInterfaceGetDescriptor(WDFUSBINTERFACE, UCHAR, PUSB_INTERFACE_DESCRIPTOR);
extern UCHAR           WdfUsbInterfaceGetNumConfiguredPipes(WDFUSBINTERFACE);
extern WDFUSBPIPE      WdfUsbInterfaceGetConfiguredPipe(WDFUSBINTERFACE, UCHAR, PWDF_USB_PIPE_INFORMATION);
extern NTSTATUS        WdfUsbInterfaceSelectSetting(WDFUSBINTERFACE, PWDF_OBJECT_ATTRIBUTES, PWDF_USB_INTERFACE_SELECT_SETTING_PARAMS);
extern VOID            WdfUsbTargetPipeSetNoMaximumPacketSizeCheck(WDFUSBPIPE);
extern BOOLEAN         WdfUsbTargetPipeIsInEndpoint(WDFUSBPIPE);
extern BOOLEAN         WdfUsbTargetPipeIsOutEndpoint(WDFUSBPIPE);
extern WDFIOTARGET     WdfUsbTargetPipeGetIoTarget(WDFUSBPIPE);
extern NTSTATUS        WdfUsbTargetPipeFormatRequestForRead(WDFUSBPIPE, WDFREQUEST, WDFMEMORY, PVOID);
extern NTSTATUS        WdfUsbTargetPipeFormatRequestForWrite(WDFUSBPIPE, WDFREQUEST, WDFMEMORY, PVOID);
extern NTSTATUS        WdfUsbTargetPipeResetSynchronously(WDFUSBPIPE, WDFREQUEST, PWDF_REQUEST_SEND_OPTIONS);
extern NTSTATUS        WdfUsbTargetDeviceResetPortSynchronously(WDFUSBDEVICE);
extern NTSTATUS        WdfUsbTargetDeviceSendControlTransferSynchronously(
    WDFUSBDEVICE, WDFREQUEST, PWDF_REQUEST_SEND_OPTIONS,
    PWDF_USB_CONTROL_SETUP_PACKET, PWDF_MEMORY_DESCRIPTOR, ULONG*);

#endif
