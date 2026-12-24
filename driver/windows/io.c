/**
 * @file io.c
 * @brief Bulk IN/OUT I/O handlers and IOCTL dispatcher for usbaapl_oss.sys.
 */

#include "driver.h"

static VOID
IDeviceBulkIoCompletionRoutine(
    _In_ WDFREQUEST                  Request,
    _In_ WDFIOTARGET                 Target,
    _In_ PWDF_REQUEST_COMPLETION_PARAMS Params,
    _In_ WDFCONTEXT                  Context
)
{
    NTSTATUS status;
    ULONG_PTR bytesTransferred = 0;

    UNREFERENCED_PARAMETER(Target);
    UNREFERENCED_PARAMETER(Context);

    status = Params->IoStatus.Status;

    if (Params->Type == WdfRequestTypeUsb && Params->Parameters.Usb.Completion != NULL) {
        PWDF_USB_REQUEST_COMPLETION_PARAMS usbComp = Params->Parameters.Usb.Completion;
        if (usbComp->Type == WdfUsbRequestTypePipeRead) {
            bytesTransferred = usbComp->Parameters.PipeRead.Length;
        } else if (usbComp->Type == WdfUsbRequestTypePipeWrite) {
            bytesTransferred = usbComp->Parameters.PipeWrite.Length;
        }
    } else {
        bytesTransferred = Params->IoStatus.Information;
    }

    WdfRequestCompleteWithInformation(Request, status, bytesTransferred);
}

VOID
IDeviceEvtIoRead(
    _In_ WDFQUEUE   Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t     Length
)
{
    WDFDEVICE               device = WdfIoQueueGetDevice(Queue);
    PIDEVICE_DEVICE_CONTEXT devCtx = IDeviceGetContext(device);
    WDFMEMORY               reqMemory;
    NTSTATUS                status;

    if (devCtx->BulkReadPipe == NULL) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_STATE);
        return;
    }

    if (Length == 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
        return;
    }

    status = WdfRequestRetrieveOutputMemory(Request, &reqMemory);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    status = WdfUsbTargetPipeFormatRequestForRead(
        devCtx->BulkReadPipe,
        Request,
        reqMemory,
        NULL);

    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    WdfRequestSetCompletionRoutine(Request, IDeviceBulkIoCompletionRoutine, devCtx);

    if (!WdfRequestSend(Request,
                        WdfUsbTargetPipeGetIoTarget(devCtx->BulkReadPipe),
                        WDF_NO_SEND_OPTIONS)) {
        status = WdfRequestGetStatus(Request);
        WdfRequestComplete(Request, status);
    }
}

VOID
IDeviceEvtIoWrite(
    _In_ WDFQUEUE   Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t     Length
)
{
    WDFDEVICE               device = WdfIoQueueGetDevice(Queue);
    PIDEVICE_DEVICE_CONTEXT devCtx = IDeviceGetContext(device);
    WDFMEMORY               reqMemory;
    NTSTATUS                status;

    if (devCtx->BulkWritePipe == NULL) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_STATE);
        return;
    }

    if (Length == 0) {
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, 0);
        return;
    }

    status = WdfRequestRetrieveInputMemory(Request, &reqMemory);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    status = WdfUsbTargetPipeFormatRequestForWrite(
        devCtx->BulkWritePipe,
        Request,
        reqMemory,
        NULL);

    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    WdfRequestSetCompletionRoutine(Request, IDeviceBulkIoCompletionRoutine, devCtx);

    if (!WdfRequestSend(Request,
                        WdfUsbTargetPipeGetIoTarget(devCtx->BulkWritePipe),
                        WDF_NO_SEND_OPTIONS)) {
        status = WdfRequestGetStatus(Request);
        WdfRequestComplete(Request, status);
    }
}

static NTSTATUS
IDeviceHandleControlTransfer(
    _In_  PIDEVICE_DEVICE_CONTEXT DevCtx,
    _In_  WDFREQUEST              Request,
    _In_  size_t                  InputBufferLength,
    _In_  size_t                  OutputBufferLength,
    _Out_ size_t*                 BytesReturned
)
{
    idevice_ioctl_control_transfer_t* ctrlHdr = NULL;
    size_t                            inLen = 0;
    PVOID                             outBuf = NULL;
    size_t                            outLen = 0;
    WDF_USB_CONTROL_SETUP_PACKET      setupPacket;
    WDF_MEMORY_DESCRIPTOR             memDesc;
    WDF_REQUEST_SEND_OPTIONS          sendOpts;
    ULONG                             transferred = 0;
    BOOLEAN                           isIn;
    NTSTATUS                          status;

    *BytesReturned = 0;

    if (InputBufferLength < sizeof(idevice_ioctl_control_transfer_t)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    status = WdfRequestRetrieveInputBuffer(
        Request, sizeof(idevice_ioctl_control_transfer_t), (PVOID*)&ctrlHdr, &inLen);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    isIn = ((ctrlHdr->request_type & 0x80u) != 0);

    RtlZeroMemory(&setupPacket, sizeof(setupPacket));
    setupPacket.Packet.bm.Byte = ctrlHdr->request_type;
    setupPacket.Packet.bRequest = ctrlHdr->request;
    setupPacket.Packet.wValue.Value = ctrlHdr->value;
    setupPacket.Packet.wIndex.Value = ctrlHdr->index;
    setupPacket.Packet.wLength = ctrlHdr->length;

    WDF_REQUEST_SEND_OPTIONS_INIT(&sendOpts, WDF_REQUEST_SEND_OPTION_TIMEOUT);
    WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(
        &sendOpts,
        WDF_REL_TIMEOUT_IN_MS(ctrlHdr->timeout_ms ? ctrlHdr->timeout_ms : 5000u));

    if (ctrlHdr->length > 0) {
        if (isIn) {
            if (OutputBufferLength < ctrlHdr->length) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            status = WdfRequestRetrieveOutputBuffer(Request, ctrlHdr->length, &outBuf, &outLen);
            if (!NT_SUCCESS(status)) {
                return status;
            }
            WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(&memDesc, outBuf, ctrlHdr->length);
        } else {
            if (inLen < sizeof(idevice_ioctl_control_transfer_t) + ctrlHdr->length) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(
                &memDesc,
                ((UCHAR*)ctrlHdr) + sizeof(idevice_ioctl_control_transfer_t),
                ctrlHdr->length);
        }

        status = WdfUsbTargetDeviceSendControlTransferSynchronously(
            DevCtx->UsbDevice,
            WDF_NO_HANDLE,
            &sendOpts,
            &setupPacket,
            &memDesc,
            &transferred);
    } else {
        status = WdfUsbTargetDeviceSendControlTransferSynchronously(
            DevCtx->UsbDevice,
            WDF_NO_HANDLE,
            &sendOpts,
            &setupPacket,
            NULL,
            &transferred);
    }

    if (NT_SUCCESS(status) && isIn) {
        *BytesReturned = transferred;
    }

    return status;
}

VOID
IDeviceEvtIoDeviceControl(
    _In_ WDFQUEUE   Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t     OutputBufferLength,
    _In_ size_t     InputBufferLength,
    _In_ ULONG      IoControlCode
)
{
    WDFDEVICE               device = WdfIoQueueGetDevice(Queue);
    PIDEVICE_DEVICE_CONTEXT devCtx = IDeviceGetContext(device);
    NTSTATUS                status = STATUS_SUCCESS;
    size_t                  bytesReturned = 0;

    switch (IoControlCode) {
    case IOCTL_IDEVICE_GET_DEVICE_INFO: {
        idevice_ioctl_device_info_t* info = NULL;
        size_t                       bufLen = 0;

        if (OutputBufferLength < sizeof(idevice_ioctl_device_info_t)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveOutputBuffer(
            Request, sizeof(idevice_ioctl_device_info_t), (PVOID*)&info, &bufLen);
        if (!NT_SUCCESS(status)) {
            break;
        }

        RtlZeroMemory(info, sizeof(*info));
        info->vendor_id            = devCtx->DeviceDescriptor.idVendor;
        info->product_id           = devCtx->DeviceDescriptor.idProduct;
        info->bcd_device           = devCtx->DeviceDescriptor.bcdDevice;
        info->mode                 = (uint8_t)devCtx->Mode;
        info->active_configuration = devCtx->ActiveConfigValue;
        info->interface_number     = devCtx->InterfaceNumber;
        info->alt_setting          = devCtx->AlternateSetting;
        info->bulk_in_endpoint     = devCtx->BulkInEndpoint;
        info->bulk_out_endpoint    = devCtx->BulkOutEndpoint;
        info->bulk_in_max_packet   = devCtx->BulkInMaxPacket;
        info->bulk_out_max_packet  = devCtx->BulkOutMaxPacket;
        info->usb_speed            = devCtx->UsbSpeed;
        RtlCopyMemory(info->serial_number, devCtx->SerialNumber, sizeof(info->serial_number));

        bytesReturned = sizeof(*info);
        break;
    }

    case IOCTL_IDEVICE_SELECT_CONFIG: {
        idevice_ioctl_select_config_t* req = NULL;
        size_t                         bufLen = 0;

        if (InputBufferLength < sizeof(idevice_ioctl_select_config_t)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(
            Request, sizeof(idevice_ioctl_select_config_t), (PVOID*)&req, &bufLen);
        if (!NT_SUCCESS(status)) {
            break;
        }
        status = IDeviceConfigureUsbPipes(devCtx, req->configuration_value);
        break;
    }

    case IOCTL_IDEVICE_SET_ALT_SETTING: {
        idevice_ioctl_alt_setting_t*           req = NULL;
        size_t                                 bufLen = 0;
        WDF_USB_INTERFACE_SELECT_SETTING_PARAMS altParams;

        if (InputBufferLength < sizeof(idevice_ioctl_alt_setting_t)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(
            Request, sizeof(idevice_ioctl_alt_setting_t), (PVOID*)&req, &bufLen);
        if (!NT_SUCCESS(status)) {
            break;
        }
        if (devCtx->UsbInterface == NULL) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }

        WDF_USB_INTERFACE_SELECT_SETTING_PARAMS_INIT_SETTING(&altParams, req->alternate_setting);
        status = WdfUsbInterfaceSelectSetting(
            devCtx->UsbInterface, WDF_NO_OBJECT_ATTRIBUTES, &altParams);
        if (NT_SUCCESS(status)) {
            devCtx->AlternateSetting = req->alternate_setting;
            status = IDeviceBindInterfacePipes(devCtx);
        }
        break;
    }

    case IOCTL_IDEVICE_CONTROL_TRANSFER:
        status = IDeviceHandleControlTransfer(
            devCtx, Request, InputBufferLength, OutputBufferLength, &bytesReturned);
        break;

    case IOCTL_IDEVICE_RESET_PIPES:
        if (devCtx->BulkReadPipe != NULL) {
            status = WdfUsbTargetPipeResetSynchronously(
                devCtx->BulkReadPipe, WDF_NO_HANDLE, WDF_NO_SEND_OPTIONS);
        }
        if (NT_SUCCESS(status) && devCtx->BulkWritePipe != NULL) {
            status = WdfUsbTargetPipeResetSynchronously(
                devCtx->BulkWritePipe, WDF_NO_HANDLE, WDF_NO_SEND_OPTIONS);
        }
        break;

    case IOCTL_IDEVICE_RESET_DEVICE:
        if (devCtx->UsbDevice == NULL) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }
        status = WdfUsbTargetDeviceResetPortSynchronously(devCtx->UsbDevice);
        break;

    case IOCTL_IDEVICE_SET_PIPE_POLICY: {
        idevice_ioctl_pipe_policy_t* pol = NULL;
        size_t                       bufLen = 0;

        if (InputBufferLength < sizeof(idevice_ioctl_pipe_policy_t)) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        status = WdfRequestRetrieveInputBuffer(
            Request, sizeof(idevice_ioctl_pipe_policy_t), (PVOID*)&pol, &bufLen);
        if (!NT_SUCCESS(status)) {
            break;
        }
        devCtx->ReadTimeoutMs        = pol->read_timeout_ms;
        devCtx->WriteTimeoutMs       = pol->write_timeout_ms;
        devCtx->SendZeroLengthPacket = (pol->send_zero_length_packet != 0) ? TRUE : FALSE;
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
}
