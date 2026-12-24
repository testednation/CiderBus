/**
 * @file device.c
 * @brief USB configuration discovery, Apple USBMux interface binding,
 *        pipe enumeration, and power management for usbaapl_oss.sys.
 */

#include "driver.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(PAGE, IDeviceEvtDevicePrepareHardware)
#pragma alloc_text(PAGE, IDeviceEvtDeviceReleaseHardware)
#endif

/**
 * Inspects a USB configuration descriptor blob to see whether it exposes
 * Apple's vendor-specific USBMux interface (0xFF / 0xFE / 0x02).
 */
static BOOLEAN
IDeviceConfigHasUsbmuxInterface(
    _In_reads_bytes_(TotalLength) const UCHAR* ConfigBlob,
    _In_ ULONG TotalLength,
    _Out_ PUCHAR OutInterfaceNumber
)
{
    ULONG offset = 0;

    *OutInterfaceNumber = 0;

    while (offset + sizeof(USB_COMMON_DESCRIPTOR) <= TotalLength) {
        const USB_COMMON_DESCRIPTOR* hdr = (const USB_COMMON_DESCRIPTOR*)(ConfigBlob + offset);
        if (hdr->bLength < sizeof(USB_COMMON_DESCRIPTOR) || offset + hdr->bLength > TotalLength) {
            break;
        }

        if (hdr->bDescriptorType == USB_INTERFACE_DESCRIPTOR_TYPE &&
            hdr->bLength >= sizeof(USB_INTERFACE_DESCRIPTOR)) {
            const USB_INTERFACE_DESCRIPTOR* iface =
                (const USB_INTERFACE_DESCRIPTOR*)(ConfigBlob + offset);

            if (iface->bInterfaceClass    == IDEVICE_USB_CLASS_VENDOR &&
                iface->bInterfaceSubClass == IDEVICE_USB_SUBCLASS_USBMUX &&
                iface->bInterfaceProtocol == IDEVICE_USB_PROTOCOL_USBMUX) {
                *OutInterfaceNumber = iface->bInterfaceNumber;
                return TRUE;
            }
        }

        offset += hdr->bLength;
    }

    return FALSE;
}

/**
 * Reads the device's USB iSerialNumber descriptor (UTF-16LE) and converts
 * ASCII/BMP characters into DevCtx->SerialNumber (null-terminated UTF-8).
 */
static VOID
IDeviceQuerySerialString(
    _In_ PIDEVICE_DEVICE_CONTEXT DevCtx
)
{
    WCHAR    wideBuf[IDEVICE_MAX_SERIAL_LEN];
    USHORT   numChars = IDEVICE_MAX_SERIAL_LEN - 1;
    NTSTATUS status;
    USHORT   i;

    RtlZeroMemory(DevCtx->SerialNumber, sizeof(DevCtx->SerialNumber));

    if (DevCtx->DeviceDescriptor.iSerialNumber == 0) {
        return;
    }

    status = WdfUsbTargetDeviceQueryString(
        DevCtx->UsbDevice,
        NULL,
        NULL,
        wideBuf,
        &numChars,
        DevCtx->DeviceDescriptor.iSerialNumber,
        0x0409 /* en-US */);

    if (!NT_SUCCESS(status)) {
        IDEVICE_ERR("WdfUsbTargetDeviceQueryString failed: 0x%08X", status);
        return;
    }

    if (numChars >= IDEVICE_MAX_SERIAL_LEN) {
        numChars = IDEVICE_MAX_SERIAL_LEN - 1;
    }

    for (i = 0; i < numChars; ++i) {
        WCHAR ch = wideBuf[i];
        DevCtx->SerialNumber[i] = (ch < 0x80) ? (CHAR)ch : '?';
    }
    DevCtx->SerialNumber[numChars] = '\0';
}

/**
 * Scans configured pipes on DevCtx->UsbInterface and binds Bulk IN / Bulk OUT pipes.
 */
NTSTATUS
IDeviceBindInterfacePipes(
    _In_ PIDEVICE_DEVICE_CONTEXT DevCtx
)
{
    UCHAR numPipes;
    UCHAR idx;

    DevCtx->BulkReadPipe     = NULL;
    DevCtx->BulkWritePipe    = NULL;
    DevCtx->BulkInEndpoint   = 0;
    DevCtx->BulkOutEndpoint  = 0;
    DevCtx->BulkInMaxPacket  = 0;
    DevCtx->BulkOutMaxPacket = 0;

    if (DevCtx->UsbInterface == NULL) {
        return STATUS_INVALID_DEVICE_STATE;
    }

    numPipes = WdfUsbInterfaceGetNumConfiguredPipes(DevCtx->UsbInterface);
    IDEVICE_LOG("Interface %u has %u configured pipes", DevCtx->InterfaceNumber, numPipes);

    for (idx = 0; idx < numPipes; ++idx) {
        WDF_USB_PIPE_INFORMATION pipeInfo;
        WDFUSBPIPE               pipe;

        WDF_USB_PIPE_INFORMATION_INIT(&pipeInfo);
        pipe = WdfUsbInterfaceGetConfiguredPipe(DevCtx->UsbInterface, idx, &pipeInfo);
        if (pipe == NULL) {
            continue;
        }

        WdfUsbTargetPipeSetNoMaximumPacketSizeCheck(pipe);

        if (pipeInfo.PipeType == WdfUsbPipeTypeBulk) {
            if (WdfUsbTargetPipeIsInEndpoint(pipe)) {
                DevCtx->BulkReadPipe    = pipe;
                DevCtx->BulkInEndpoint  = pipeInfo.EndpointAddress;
                DevCtx->BulkInMaxPacket = (USHORT)pipeInfo.MaximumPacketSize;
                IDEVICE_LOG("Bound Bulk IN  EP 0x%02X (maxPkt=%u)",
                            DevCtx->BulkInEndpoint, DevCtx->BulkInMaxPacket);
            } else if (WdfUsbTargetPipeIsOutEndpoint(pipe)) {
                DevCtx->BulkWritePipe    = pipe;
                DevCtx->BulkOutEndpoint  = pipeInfo.EndpointAddress;
                DevCtx->BulkOutMaxPacket = (USHORT)pipeInfo.MaximumPacketSize;
                IDEVICE_LOG("Bound Bulk OUT EP 0x%02X (maxPkt=%u)",
                            DevCtx->BulkOutEndpoint, DevCtx->BulkOutMaxPacket);
            }
        }
    }

    return STATUS_SUCCESS;
}

/**
 * Selects the appropriate USB configuration and claims the Apple Mobile Device interface.
 *
 * In Normal mode, Apple devices expose multiple configurations (PTP, Audio, USBMux,
 * USBMux+NCM). If RequestedConfigValue == 0, we inspect the active/available config
 * descriptor and select the Apple USBMux interface (0xFF/0xFE/0x02).
 * In Recovery/DFU mode, configuration 1 is selected with interface 0.
 */
NTSTATUS
IDeviceConfigureUsbPipes(
    _In_ PIDEVICE_DEVICE_CONTEXT DevCtx,
    _In_ UCHAR RequestedConfigValue
)
{
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS configParams;
    NTSTATUS                            status;
    USHORT                              cfgSize = 0;
    PUSB_CONFIGURATION_DESCRIPTOR       cfgDesc = NULL;
    UCHAR                               numInterfaces;
    UCHAR                               i;
    UCHAR                               usbmuxIfaceNum = 0;
    BOOLEAN                             foundUsbmux = FALSE;

    UNREFERENCED_PARAMETER(RequestedConfigValue);

    /* Query current configuration descriptor size */
    status = WdfUsbTargetDeviceRetrieveConfigDescriptor(DevCtx->UsbDevice, NULL, &cfgSize);
    if (status != STATUS_BUFFER_TOO_SMALL && !NT_SUCCESS(status)) {
        IDEVICE_ERR("RetrieveConfigDescriptor(size) failed: 0x%08X", status);
        return status;
    }

    if (cfgSize >= sizeof(USB_CONFIGURATION_DESCRIPTOR)) {
        cfgDesc = (PUSB_CONFIGURATION_DESCRIPTOR)ExAllocatePool2(
            POOL_FLAG_NON_PAGED, cfgSize, IDEVICE_POOL_TAG);
        if (cfgDesc == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }

        status = WdfUsbTargetDeviceRetrieveConfigDescriptor(DevCtx->UsbDevice, cfgDesc, &cfgSize);
        if (NT_SUCCESS(status)) {
            DevCtx->ActiveConfigValue = cfgDesc->bConfigurationValue;
            foundUsbmux = IDeviceConfigHasUsbmuxInterface(
                (const UCHAR*)cfgDesc, cfgSize, &usbmuxIfaceNum);
        }
        ExFreePoolWithTag(cfgDesc, IDEVICE_POOL_TAG);
    }

    /* Select multiple-interface configuration so composite iOS devices expose USBMux */
    WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_MULTIPLE_INTERFACES(&configParams, 0, NULL);
    status = WdfUsbTargetDeviceSelectConfig(DevCtx->UsbDevice, WDF_NO_OBJECT_ATTRIBUTES, &configParams);
    if (!NT_SUCCESS(status)) {
        /* Fallback to single-interface configuration (common for DFU / Recovery / MI child) */
        WDF_USB_DEVICE_SELECT_CONFIG_PARAMS_INIT_SINGLE_INTERFACE(&configParams);
        status = WdfUsbTargetDeviceSelectConfig(DevCtx->UsbDevice, WDF_NO_OBJECT_ATTRIBUTES, &configParams);
        if (!NT_SUCCESS(status)) {
            IDEVICE_ERR("WdfUsbTargetDeviceSelectConfig failed: 0x%08X", status);
            return status;
        }
    }

    numInterfaces = WdfUsbTargetDeviceGetNumInterfaces(DevCtx->UsbDevice);
    DevCtx->UsbInterface = NULL;

    for (i = 0; i < numInterfaces; ++i) {
        WDFUSBINTERFACE iface = WdfUsbTargetDeviceGetInterface(DevCtx->UsbDevice, i);
        USB_INTERFACE_DESCRIPTOR desc;
        WdfUsbInterfaceGetDescriptor(iface, 0, &desc);

        if (DevCtx->Mode == IDEVICE_MODE_NORMAL) {
            if (desc.bInterfaceClass    == IDEVICE_USB_CLASS_VENDOR &&
                desc.bInterfaceSubClass == IDEVICE_USB_SUBCLASS_USBMUX &&
                desc.bInterfaceProtocol == IDEVICE_USB_PROTOCOL_USBMUX) {
                DevCtx->UsbInterface     = iface;
                DevCtx->InterfaceNumber  = desc.bInterfaceNumber;
                DevCtx->AlternateSetting = desc.bAlternateSetting;
                break;
            }
        } else {
            /* Recovery & DFU bind interface 0 */
            DevCtx->UsbInterface     = iface;
            DevCtx->InterfaceNumber  = desc.bInterfaceNumber;
            DevCtx->AlternateSetting = desc.bAlternateSetting;
            break;
        }
    }

    /* Fallback to first interface if composite parent already split out MI_xx */
    if (DevCtx->UsbInterface == NULL && numInterfaces > 0) {
        USB_INTERFACE_DESCRIPTOR desc;
        DevCtx->UsbInterface = WdfUsbTargetDeviceGetInterface(DevCtx->UsbDevice, 0);
        WdfUsbInterfaceGetDescriptor(DevCtx->UsbInterface, 0, &desc);
        DevCtx->InterfaceNumber  = foundUsbmux ? usbmuxIfaceNum : desc.bInterfaceNumber;
        DevCtx->AlternateSetting = desc.bAlternateSetting;
    }

    return IDeviceBindInterfacePipes(DevCtx);
}

NTSTATUS
IDeviceEvtDevicePrepareHardware(
    _In_ WDFDEVICE    Device,
    _In_ WDFCMRESLIST ResourceList,
    _In_ WDFCMRESLIST ResourceListTranslated
)
{
    PIDEVICE_DEVICE_CONTEXT         devCtx;
    WDF_USB_DEVICE_INFORMATION      usbInfo;
    const GUID*                     interfaceGuid;
    NTSTATUS                        status;

    PAGED_CODE();
    UNREFERENCED_PARAMETER(ResourceList);
    UNREFERENCED_PARAMETER(ResourceListTranslated);

    devCtx = IDeviceGetContext(Device);

    if (devCtx->UsbDevice == NULL) {
        status = WdfUsbTargetDeviceCreate(Device, WDF_NO_OBJECT_ATTRIBUTES, &devCtx->UsbDevice);
        if (!NT_SUCCESS(status)) {
            IDEVICE_ERR("WdfUsbTargetDeviceCreate failed: 0x%08X", status);
            return status;
        }
    }

    WdfUsbTargetDeviceGetDeviceDescriptor(devCtx->UsbDevice, &devCtx->DeviceDescriptor);

    devCtx->Mode = idevice_mode_from_pid(
        devCtx->DeviceDescriptor.idVendor,
        devCtx->DeviceDescriptor.idProduct);

    IDEVICE_LOG("PrepareHardware: VID=0x%04X PID=0x%04X Mode=%d",
                devCtx->DeviceDescriptor.idVendor,
                devCtx->DeviceDescriptor.idProduct,
                (int)devCtx->Mode);

    /* Query USB speed */
    WDF_USB_DEVICE_INFORMATION_INIT(&usbInfo);
    if (NT_SUCCESS(WdfUsbTargetDeviceRetrieveInformation(devCtx->UsbDevice, &usbInfo))) {
        devCtx->UsbSpeed = (usbInfo.Traits & WDF_USB_DEVICE_TRAIT_AT_HIGH_SPEED) ? 3u : 2u;
    }

    IDeviceQuerySerialString(devCtx);

    status = IDeviceConfigureUsbPipes(devCtx, 0);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* Register Windows Device Interface GUID so user-space apps can discover via SetupDi */
    interfaceGuid = (devCtx->Mode == IDEVICE_MODE_NORMAL)
        ? &GUID_DEVINTERFACE_APPLE_USBMUX
        : &GUID_DEVINTERFACE_APPLE_DFU_REC;

    status = WdfDeviceCreateDeviceInterface(Device, interfaceGuid, NULL);
    if (!NT_SUCCESS(status)) {
        IDEVICE_ERR("WdfDeviceCreateDeviceInterface failed: 0x%08X", status);
        return status;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
IDeviceEvtDeviceReleaseHardware(
    _In_ WDFDEVICE    Device,
    _In_ WDFCMRESLIST ResourceListTranslated
)
{
    PIDEVICE_DEVICE_CONTEXT devCtx;

    PAGED_CODE();
    UNREFERENCED_PARAMETER(ResourceListTranslated);

    devCtx = IDeviceGetContext(Device);
    devCtx->BulkReadPipe  = NULL;
    devCtx->BulkWritePipe = NULL;
    devCtx->UsbInterface  = NULL;

    IDEVICE_LOG("ReleaseHardware complete");
    return STATUS_SUCCESS;
}

NTSTATUS
IDeviceEvtDeviceD0Entry(
    _In_ WDFDEVICE              Device,
    _In_ WDF_POWER_DEVICE_STATE PreviousState
)
{
    UNREFERENCED_PARAMETER(Device);
    UNREFERENCED_PARAMETER(PreviousState);
    IDEVICE_LOG("D0Entry (powered on)");
    return STATUS_SUCCESS;
}

NTSTATUS
IDeviceEvtDeviceD0Exit(
    _In_ WDFDEVICE              Device,
    _In_ WDF_POWER_DEVICE_STATE TargetState
)
{
    PIDEVICE_DEVICE_CONTEXT devCtx = IDeviceGetContext(Device);

    UNREFERENCED_PARAMETER(TargetState);

    if (devCtx->BulkReadPipe != NULL) {
        WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(devCtx->BulkReadPipe),
                        WdfIoTargetCancelSentIo);
    }
    if (devCtx->BulkWritePipe != NULL) {
        WdfIoTargetStop(WdfUsbTargetPipeGetIoTarget(devCtx->BulkWritePipe),
                        WdfIoTargetCancelSentIo);
    }

    IDEVICE_LOG("D0Exit (powered down)");
    return STATUS_SUCCESS;
}
