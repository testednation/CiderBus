/**
 * @file usbaapl_wdm.c
 * @brief Clean-room Windows WDM kernel-mode USB driver (usbaapl_oss.sys)
 *        for Apple Mobile Devices (Normal USBMux, Recovery, and DFU modes).
 */

#include "usbaapl_wdm.h"

static const GUID kGuidAppleUsbmux = {
    0xF0B32BE3u, 0x6678u, 0x4879u,
    { 0x92u, 0x30u, 0x0Eu, 0x38u, 0x58u, 0xA8u, 0xB3u, 0xC5u }
};

static const GUID kGuidAppleDfuRec = {
    0xED82A167u, 0xD61Au, 0x4AF6u,
    { 0x9Au, 0xB6u, 0x11u, 0xE5u, 0x22u, 0x36u, 0xC5u, 0x76u }
};

/* ========================================================================= */
/* Synchronous Internal USB Bus Helpers                                      */
/* ========================================================================= */

static NTSTATUS
UsbSubmitInternalIoctlSync(
    PUSBAAPL_DEVICE_EXTENSION DevExt,
    ULONG IoControlCode,
    PVOID Arg1,
    PVOID Arg2,
    ULONG TimeoutMs
)
{
    KEVENT             event;
    IO_STATUS_BLOCK    iosb;
    PIRP               irp;
    PIO_STACK_LOCATION stack;
    NTSTATUS           status;

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    RtlZeroMemory(&iosb, sizeof(iosb));

    irp = IoBuildDeviceIoControlRequest(
        IoControlCode,
        DevExt->LowerDeviceObject,
        NULL, 0,
        NULL, 0,
        TRUE, /* InternalDeviceControl */
        &event,
        &iosb);

    if (irp == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    stack = IoGetNextIrpStackLocation(irp);
    stack->Parameters.Others.Argument1 = Arg1;
    stack->Parameters.Others.Argument2 = Arg2;

    status = IoCallDriver(DevExt->LowerDeviceObject, irp);
    if (status == STATUS_PENDING) {
        if (TimeoutMs > 0) {
            LARGE_INTEGER timeout;
            NTSTATUS      waitStatus;
            timeout.QuadPart = -10000LL * (LONGLONG)TimeoutMs;
            waitStatus = KeWaitForSingleObject(
                &event, Executive, KernelMode, FALSE, &timeout);
            if (waitStatus == STATUS_TIMEOUT) {
                IoCancelIrp(irp);
                KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
                status = (iosb.Status == STATUS_CANCELLED || iosb.Status == STATUS_PENDING)
                    ? STATUS_IO_TIMEOUT
                    : iosb.Status;
            } else {
                status = iosb.Status;
            }
        } else {
            KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
            status = iosb.Status;
        }
    }

    return status;
}

static NTSTATUS
UsbSubmitUrbSync(PUSBAAPL_DEVICE_EXTENSION DevExt, PURB Urb, ULONG TimeoutMs)
{
    return UsbSubmitInternalIoctlSync(
        DevExt, IOCTL_INTERNAL_USB_SUBMIT_URB, Urb, NULL, TimeoutMs);
}

static NTSTATUS
UsbAbortPipeSync(PUSBAAPL_DEVICE_EXTENSION DevExt, USBD_PIPE_HANDLE Pipe)
{
    URB urb;
    if (Pipe == NULL) {
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(&urb, sizeof(urb));
    urb.UrbPipeRequest.Hdr.Length   = sizeof(struct _URB_PIPE_REQUEST);
    urb.UrbPipeRequest.Hdr.Function = URB_FUNCTION_ABORT_PIPE;
    urb.UrbPipeRequest.PipeHandle   = Pipe;
    return UsbSubmitUrbSync(DevExt, &urb, 1000u);
}

static NTSTATUS
UsbGetDescriptorSync(
    PUSBAAPL_DEVICE_EXTENSION DevExt,
    UCHAR DescriptorType,
    UCHAR Index,
    USHORT LanguageId,
    PVOID Buffer,
    ULONG BufferLength,
    PULONG OutTransferred
)
{
    URB      urb;
    NTSTATUS status;

    RtlZeroMemory(&urb, sizeof(urb));
    UsbBuildGetDescriptorRequest(
        &urb,
        (USHORT)sizeof(struct _URB_CONTROL_DESCRIPTOR_REQUEST),
        DescriptorType,
        Index,
        LanguageId,
        Buffer,
        NULL,
        BufferLength,
        NULL);

    status = UsbSubmitUrbSync(DevExt, &urb, 5000u);
    if (OutTransferred != NULL) {
        *OutTransferred = NT_SUCCESS(status)
            ? urb.UrbControlDescriptorRequest.TransferBufferLength
            : 0;
    }
    return status;
}

static VOID
UsbQuerySerialString(PUSBAAPL_DEVICE_EXTENSION DevExt)
{
    UCHAR  rawBuf[512];
    ULONG  got = 0;
    USHORT i, charCount;
    PUSB_STRING_DESCRIPTOR strDesc;

    RtlZeroMemory(DevExt->SerialNumber, sizeof(DevExt->SerialNumber));

    if (DevExt->DeviceDescriptor.iSerialNumber == 0) {
        return;
    }

    RtlZeroMemory(rawBuf, sizeof(rawBuf));
    if (!NT_SUCCESS(UsbGetDescriptorSync(
            DevExt,
            USB_STRING_DESCRIPTOR_TYPE,
            DevExt->DeviceDescriptor.iSerialNumber,
            0x0409,
            rawBuf,
            sizeof(rawBuf),
            &got))) {
        return;
    }

    if (got < 2) {
        return;
    }

    strDesc = (PUSB_STRING_DESCRIPTOR)rawBuf;
    if (strDesc->bLength < 2 || strDesc->bLength > got) {
        return;
    }

    charCount = (USHORT)((strDesc->bLength - 2) / sizeof(WCHAR));
    if (charCount >= IDEVICE_MAX_SERIAL_LEN) {
        charCount = IDEVICE_MAX_SERIAL_LEN - 1;
    }

    for (i = 0; i < charCount; ++i) {
        WCHAR ch = strDesc->bString[i];
        DevExt->SerialNumber[i] = (ch < 0x80) ? (CHAR)ch : '?';
    }
    DevExt->SerialNumber[charCount] = '\0';
}

static VOID
UsbExtractPipesFromInterface(
    PUSBAAPL_DEVICE_EXTENSION DevExt,
    PUSBD_INTERFACE_INFORMATION IfaceInfo
)
{
    ULONG i;

    DevExt->BulkInPipe       = NULL;
    DevExt->BulkOutPipe      = NULL;
    DevExt->BulkInEndpoint   = 0;
    DevExt->BulkOutEndpoint  = 0;
    DevExt->BulkInMaxPacket  = 0;
    DevExt->BulkOutMaxPacket = 0;

    if (IfaceInfo == NULL) {
        return;
    }

    DevExt->InterfaceNumber  = IfaceInfo->InterfaceNumber;
    DevExt->AlternateSetting = IfaceInfo->AlternateSetting;

    for (i = 0; i < IfaceInfo->NumberOfPipes; ++i) {
        PUSBD_PIPE_INFORMATION pipe = &IfaceInfo->Pipes[i];
        if (pipe->PipeType == UsbdPipeTypeBulk) {
            if (USB_ENDPOINT_DIRECTION_IN(pipe->EndpointAddress)) {
                DevExt->BulkInPipe      = pipe->PipeHandle;
                DevExt->BulkInEndpoint  = pipe->EndpointAddress;
                DevExt->BulkInMaxPacket = pipe->MaximumPacketSize;
            } else {
                DevExt->BulkOutPipe      = pipe->PipeHandle;
                DevExt->BulkOutEndpoint  = pipe->EndpointAddress;
                DevExt->BulkOutMaxPacket = pipe->MaximumPacketSize;
            }
        }
    }
}

static NTSTATUS
UsbSelectConfigurationAndBind(
    PUSBAAPL_DEVICE_EXTENSION DevExt,
    UCHAR RequestedConfigValue
)
{
    UCHAR                         numConfigs = DevExt->DeviceDescriptor.bNumConfigurations;
    UCHAR                         cfgIdx;
    PUSB_CONFIGURATION_DESCRIPTOR chosenCfg = NULL;
    PUSB_INTERFACE_DESCRIPTOR     chosenIface = NULL;
    USBD_INTERFACE_LIST_ENTRY     ifaceList[2];
    PURB                          urb = NULL;
    NTSTATUS                      status = STATUS_UNSUCCESSFUL;

    if (numConfigs == 0) {
        numConfigs = 1;
    }

    /*
     * Scan all USB configurations to find Apple's USBMux interface (0xFF/0xFE/0x02)
     * in Normal mode, preferring the highest matching configuration value.
     * In Recovery/DFU mode or when RequestedConfigValue is explicit, pick that config.
     */
    for (cfgIdx = 0; cfgIdx < numConfigs; ++cfgIdx) {
        USB_CONFIGURATION_DESCRIPTOR hdr;
        PUSB_CONFIGURATION_DESCRIPTOR fullCfg;
        PUSB_INTERFACE_DESCRIPTOR     ifaceDesc;
        ULONG got = 0;

        RtlZeroMemory(&hdr, sizeof(hdr));
        if (!NT_SUCCESS(UsbGetDescriptorSync(
                DevExt, USB_CONFIGURATION_DESCRIPTOR_TYPE, cfgIdx, 0,
                &hdr, sizeof(hdr), &got)) ||
            hdr.wTotalLength < sizeof(USB_CONFIGURATION_DESCRIPTOR)) {
            continue;
        }

        fullCfg = (PUSB_CONFIGURATION_DESCRIPTOR)ExAllocatePoolWithTag(
            NonPagedPool, hdr.wTotalLength, USBAAPL_POOL_TAG);
        if (fullCfg == NULL) {
            continue;
        }

        if (!NT_SUCCESS(UsbGetDescriptorSync(
                DevExt, USB_CONFIGURATION_DESCRIPTOR_TYPE, cfgIdx, 0,
                fullCfg, hdr.wTotalLength, &got))) {
            ExFreePoolWithTag(fullCfg, USBAAPL_POOL_TAG);
            continue;
        }

        if (RequestedConfigValue != 0 &&
            fullCfg->bConfigurationValue != RequestedConfigValue) {
            ExFreePoolWithTag(fullCfg, USBAAPL_POOL_TAG);
            continue;
        }

        if (DevExt->Mode == IDEVICE_MODE_NORMAL) {
            ifaceDesc = USBD_ParseConfigurationDescriptorEx(
                fullCfg,
                fullCfg,
                -1,
                0,
                IDEVICE_USB_CLASS_VENDOR,
                IDEVICE_USB_SUBCLASS_USBMUX,
                IDEVICE_USB_PROTOCOL_USBMUX);
            if (ifaceDesc != NULL) {
                if (chosenCfg != NULL) {
                    ExFreePoolWithTag(chosenCfg, USBAAPL_POOL_TAG);
                }
                chosenCfg   = fullCfg;
                chosenIface = ifaceDesc;
                continue;
            }
        }

        /* Fallback: keep first valid configuration / interface 0 */
        if (chosenCfg == NULL) {
            ifaceDesc = USBD_ParseConfigurationDescriptorEx(
                fullCfg, fullCfg, -1, 0, -1, -1, -1);
            if (ifaceDesc != NULL) {
                chosenCfg   = fullCfg;
                chosenIface = ifaceDesc;
                continue;
            }
        }

        ExFreePoolWithTag(fullCfg, USBAAPL_POOL_TAG);
    }

    if (chosenCfg == NULL || chosenIface == NULL) {
        if (chosenCfg != NULL) {
            ExFreePoolWithTag(chosenCfg, USBAAPL_POOL_TAG);
        }
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    RtlZeroMemory(ifaceList, sizeof(ifaceList));
    ifaceList[0].InterfaceDescriptor = chosenIface;
    ifaceList[1].InterfaceDescriptor = NULL;

    urb = USBD_CreateConfigurationRequestEx(chosenCfg, ifaceList);
    if (urb == NULL) {
        ExFreePoolWithTag(chosenCfg, USBAAPL_POOL_TAG);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    /* Maximize per-transfer size for high-throughput USBMux bulk traffic */
    {
        PUSBD_INTERFACE_INFORMATION info = ifaceList[0].Interface;
        ULONG p;
        for (p = 0; p < info->NumberOfPipes; ++p) {
            info->Pipes[p].MaximumTransferSize = 65536u;
        }
    }

    status = UsbSubmitUrbSync(DevExt, urb, 5000u);
    if (NT_SUCCESS(status)) {
        PUSBD_INTERFACE_INFORMATION srcInfo = ifaceList[0].Interface;
        DevExt->ConfigurationHandle = urb->UrbSelectConfiguration.ConfigurationHandle;
        DevExt->ActiveConfigValue   = chosenCfg->bConfigurationValue;

        if (DevExt->InterfaceInfo != NULL) {
            ExFreePoolWithTag(DevExt->InterfaceInfo, USBAAPL_POOL_TAG);
            DevExt->InterfaceInfo = NULL;
        }
        DevExt->InterfaceInfo = (PUSBD_INTERFACE_INFORMATION)ExAllocatePoolWithTag(
            NonPagedPool, srcInfo->Length, USBAAPL_POOL_TAG);
        if (DevExt->InterfaceInfo != NULL) {
            RtlCopyMemory(DevExt->InterfaceInfo, srcInfo, srcInfo->Length);
            UsbExtractPipesFromInterface(DevExt, DevExt->InterfaceInfo);
        }
    }

    ExFreePool(urb);
    ExFreePoolWithTag(chosenCfg, USBAAPL_POOL_TAG);
    return status;
}

static VOID
UsbUnconfigureDevice(PUSBAAPL_DEVICE_EXTENSION DevExt)
{
    URB urb;
    RtlZeroMemory(&urb, sizeof(urb));
    UsbBuildSelectConfigurationRequest(&urb, sizeof(struct _URB_SELECT_CONFIGURATION), NULL);
    (void)UsbSubmitUrbSync(DevExt, &urb, 2000u);
    DevExt->ConfigurationHandle = NULL;
    DevExt->BulkInPipe  = NULL;
    DevExt->BulkOutPipe = NULL;
}

/* ========================================================================= */
/* DriverEntry / AddDevice / Unload                                          */
/* ========================================================================= */

NTSTATUS NTAPI
DriverEntry(
    PDRIVER_OBJECT  DriverObject,
    PUNICODE_STRING RegistryPath
)
{
    UNREFERENCED_PARAMETER(RegistryPath);

    DriverObject->DriverExtension->AddDevice           = UsbAaplAddDevice;
    DriverObject->DriverUnload                         = UsbAaplUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE]         = UsbAaplDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]          = UsbAaplDispatchCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]        = UsbAaplDispatchCleanup;
    DriverObject->MajorFunction[IRP_MJ_READ]           = UsbAaplDispatchReadWrite;
    DriverObject->MajorFunction[IRP_MJ_WRITE]          = UsbAaplDispatchReadWrite;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = UsbAaplDispatchDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP]            = UsbAaplDispatchPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]          = UsbAaplDispatchPower;

    return STATUS_SUCCESS;
}

VOID NTAPI
UsbAaplUnload(PDRIVER_OBJECT DriverObject)
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS NTAPI
UsbAaplAddDevice(
    PDRIVER_OBJECT DriverObject,
    PDEVICE_OBJECT PhysicalDeviceObject
)
{
    PDEVICE_OBJECT            fdo = NULL;
    PUSBAAPL_DEVICE_EXTENSION devExt;
    NTSTATUS                  status;

    status = IoCreateDevice(
        DriverObject,
        sizeof(USBAAPL_DEVICE_EXTENSION),
        NULL,
        FILE_DEVICE_UNKNOWN,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &fdo);

    if (!NT_SUCCESS(status)) {
        return status;
    }

    devExt = (PUSBAAPL_DEVICE_EXTENSION)fdo->DeviceExtension;
    RtlZeroMemory(devExt, sizeof(USBAAPL_DEVICE_EXTENSION));

    devExt->Self                 = fdo;
    devExt->PhysicalDeviceObject = PhysicalDeviceObject;
    devExt->ReadTimeoutMs        = 5000;
    devExt->WriteTimeoutMs       = 5000;
    devExt->SendZeroLengthPacket = TRUE;

    IoInitializeRemoveLock(&devExt->RemoveLock, USBAAPL_POOL_TAG, 0, 0);

    devExt->LowerDeviceObject = IoAttachDeviceToDeviceStack(fdo, PhysicalDeviceObject);
    if (devExt->LowerDeviceObject == NULL) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    fdo->Flags |= DO_DIRECT_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    return STATUS_SUCCESS;
}

/* ========================================================================= */
/* Create / Close / Cleanup                                                  */
/* ========================================================================= */

NTSTATUS NTAPI
UsbAaplDispatchCreateClose(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PUSBAAPL_DEVICE_EXTENSION devExt = (PUSBAAPL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NTSTATUS status = (devExt->Removed) ? STATUS_DELETE_PENDING : STATUS_SUCCESS;

    Irp->IoStatus.Status      = status;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

NTSTATUS NTAPI
UsbAaplDispatchCleanup(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PUSBAAPL_DEVICE_EXTENSION devExt = (PUSBAAPL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    NTSTATUS lockStatus = IoAcquireRemoveLock(&devExt->RemoveLock, Irp);

    if (NT_SUCCESS(lockStatus)) {
        if (devExt->Started && !devExt->Removed) {
            (void)UsbAbortPipeSync(devExt, devExt->BulkInPipe);
            (void)UsbAbortPipeSync(devExt, devExt->BulkOutPipe);
        }
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
    }

    Irp->IoStatus.Status      = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

/* ========================================================================= */
/* Bulk Read / Write (Asynchronous URB over DO_DIRECT_IO MDL + ZLP)          */
/* ========================================================================= */

static NTSTATUS NTAPI
UsbBulkIoCompletion(
    PDEVICE_OBJECT DeviceObject,
    PIRP           Irp,
    PVOID          Context
)
{
    PUSBAAPL_BULK_CONTEXT ctx = (PUSBAAPL_BULK_CONTEXT)Context;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (Irp->PendingReturned) {
        IoMarkIrpPending(Irp);
    }

    if (ctx != NULL) {
        if (ctx->NeedZlp &&
            NT_SUCCESS(Irp->IoStatus.Status) &&
            !Irp->Cancel &&
            ctx->Urb != NULL &&
            ctx->DevExt->Started &&
            ctx->DevExt->BulkOutPipe != NULL)
        {
            PIO_STACK_LOCATION nextSp;

            ctx->OriginalLength =
                ctx->Urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
            ctx->NeedZlp    = FALSE;
            ctx->IsZlpStage = TRUE;

            RtlZeroMemory(ctx->Urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
            UsbBuildInterruptOrBulkTransferRequest(
                ctx->Urb,
                (USHORT)sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
                ctx->DevExt->BulkOutPipe,
                NULL,
                NULL,
                0,
                USBD_TRANSFER_DIRECTION_OUT,
                NULL);

            nextSp = IoGetNextIrpStackLocation(Irp);
            nextSp->MajorFunction = IRP_MJ_INTERNAL_DEVICE_CONTROL;
            nextSp->Parameters.DeviceIoControl.IoControlCode =
                IOCTL_INTERNAL_USB_SUBMIT_URB;
            nextSp->Parameters.Others.Argument1 = ctx->Urb;

            IoSetCompletionRoutine(Irp, UsbBulkIoCompletion, ctx, TRUE, TRUE, TRUE);
            (void)IoCallDriver(ctx->DevExt->LowerDeviceObject, Irp);
            return STATUS_MORE_PROCESSING_REQUIRED;
        }

        if (NT_SUCCESS(Irp->IoStatus.Status) && ctx->Urb != NULL) {
            Irp->IoStatus.Information = ctx->IsZlpStage
                ? ctx->OriginalLength
                : ctx->Urb->UrbBulkOrInterruptTransfer.TransferBufferLength;
        }
        if (ctx->Urb != NULL) {
            ExFreePoolWithTag(ctx->Urb, USBAAPL_POOL_TAG);
        }
        IoReleaseRemoveLock(&ctx->DevExt->RemoveLock, Irp);
        ExFreePoolWithTag(ctx, USBAAPL_POOL_TAG);
    }

    return STATUS_CONTINUE_COMPLETION;
}

NTSTATUS NTAPI
UsbAaplDispatchReadWrite(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PUSBAAPL_DEVICE_EXTENSION devExt = (PUSBAAPL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION        irpSp  = IoGetCurrentIrpStackLocation(Irp);
    PIO_STACK_LOCATION        nextSp;
    BOOLEAN                   isRead = (irpSp->MajorFunction == IRP_MJ_READ);
    ULONG                     length = isRead ? irpSp->Parameters.Read.Length
                                              : irpSp->Parameters.Write.Length;
    USBD_PIPE_HANDLE          pipe   = isRead ? devExt->BulkInPipe : devExt->BulkOutPipe;
    ULONG                     flags;
    PURB                      urb;
    PUSBAAPL_BULK_CONTEXT     ctx;
    NTSTATUS                  status;

    status = IoAcquireRemoveLock(&devExt->RemoveLock, Irp);
    if (!NT_SUCCESS(status)) {
        Irp->IoStatus.Status      = status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }

    if (!devExt->Started || pipe == NULL) {
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        Irp->IoStatus.Status      = STATUS_INVALID_DEVICE_STATE;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_STATE;
    }

    if (length == 0) {
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        Irp->IoStatus.Status      = STATUS_SUCCESS;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }

    urb = (PURB)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER), USBAAPL_POOL_TAG);
    ctx = (PUSBAAPL_BULK_CONTEXT)ExAllocatePoolWithTag(
        NonPagedPool, sizeof(USBAAPL_BULK_CONTEXT), USBAAPL_POOL_TAG);

    if (urb == NULL || ctx == NULL) {
        if (urb != NULL) ExFreePoolWithTag(urb, USBAAPL_POOL_TAG);
        if (ctx != NULL) ExFreePoolWithTag(ctx, USBAAPL_POOL_TAG);
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        Irp->IoStatus.Status      = STATUS_INSUFFICIENT_RESOURCES;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    flags = isRead
        ? (USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK)
        : USBD_TRANSFER_DIRECTION_OUT;

    RtlZeroMemory(urb, sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER));
    UsbBuildInterruptOrBulkTransferRequest(
        urb,
        (USHORT)sizeof(struct _URB_BULK_OR_INTERRUPT_TRANSFER),
        pipe,
        NULL,
        Irp->MdlAddress,
        length,
        flags,
        NULL);

    ctx->DevExt         = devExt;
    ctx->Urb            = urb;
    ctx->OriginalLength = length;
    ctx->NeedZlp        = (!isRead &&
                           devExt->SendZeroLengthPacket &&
                           devExt->BulkOutMaxPacket > 0 &&
                           (length % devExt->BulkOutMaxPacket) == 0)
                          ? TRUE : FALSE;
    ctx->IsZlpStage     = FALSE;

    nextSp = IoGetNextIrpStackLocation(Irp);
    nextSp->MajorFunction                  = IRP_MJ_INTERNAL_DEVICE_CONTROL;
    nextSp->Parameters.DeviceIoControl.IoControlCode = IOCTL_INTERNAL_USB_SUBMIT_URB;
    nextSp->Parameters.Others.Argument1    = urb;

    IoSetCompletionRoutine(Irp, UsbBulkIoCompletion, ctx, TRUE, TRUE, TRUE);
    return IoCallDriver(devExt->LowerDeviceObject, Irp);
}

/* ========================================================================= */
/* IOCTL Dispatcher (matches idevice_ioctl.h contract)                       */
/* ========================================================================= */

static NTSTATUS
UsbHandleControlTransferIoctl(
    PUSBAAPL_DEVICE_EXTENSION DevExt,
    PVOID SystemBuffer,
    ULONG InLen,
    ULONG OutLen,
    PULONG_PTR OutBytes
)
{
    idevice_ioctl_control_transfer_t* req;
    URB      urb;
    BOOLEAN  isIn;
    PVOID    dataPtr = NULL;
    ULONG    flags;
    NTSTATUS status;

    *OutBytes = 0;
    if (InLen < sizeof(idevice_ioctl_control_transfer_t)) {
        return STATUS_BUFFER_TOO_SMALL;
    }

    req  = (idevice_ioctl_control_transfer_t*)SystemBuffer;
    isIn = ((req->request_type & 0x80u) != 0);

    if (req->length > 0) {
        if (isIn) {
            if (OutLen < req->length) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            dataPtr = SystemBuffer;
        } else {
            if (InLen < sizeof(idevice_ioctl_control_transfer_t) + req->length) {
                return STATUS_BUFFER_TOO_SMALL;
            }
            dataPtr = ((UCHAR*)SystemBuffer) + sizeof(idevice_ioctl_control_transfer_t);
        }
    }

    flags = isIn
        ? (USBD_TRANSFER_DIRECTION_IN | USBD_SHORT_TRANSFER_OK)
        : USBD_TRANSFER_DIRECTION_OUT;

    RtlZeroMemory(&urb, sizeof(urb));
    urb.UrbControlTransfer.Hdr.Length   = sizeof(struct _URB_CONTROL_TRANSFER);
    urb.UrbControlTransfer.Hdr.Function = URB_FUNCTION_CONTROL_TRANSFER;
    urb.UrbControlTransfer.PipeHandle   = NULL; /* Default control pipe EP0 */
    urb.UrbControlTransfer.TransferFlags        = flags | USBD_DEFAULT_PIPE_TRANSFER;
    urb.UrbControlTransfer.TransferBufferLength = req->length;
    urb.UrbControlTransfer.TransferBuffer       = dataPtr;

    /* Populate 8-byte USB Setup Packet (little-endian) */
    urb.UrbControlTransfer.SetupPacket[0] = req->request_type;
    urb.UrbControlTransfer.SetupPacket[1] = req->request;
    urb.UrbControlTransfer.SetupPacket[2] = (UCHAR)(req->value & 0xFFu);
    urb.UrbControlTransfer.SetupPacket[3] = (UCHAR)((req->value >> 8) & 0xFFu);
    urb.UrbControlTransfer.SetupPacket[4] = (UCHAR)(req->index & 0xFFu);
    urb.UrbControlTransfer.SetupPacket[5] = (UCHAR)((req->index >> 8) & 0xFFu);
    urb.UrbControlTransfer.SetupPacket[6] = (UCHAR)(req->length & 0xFFu);
    urb.UrbControlTransfer.SetupPacket[7] = (UCHAR)((req->length >> 8) & 0xFFu);

    status = UsbSubmitUrbSync(
        DevExt, &urb, (req->timeout_ms > 0) ? req->timeout_ms : 5000u);
    if (NT_SUCCESS(status) && isIn) {
        *OutBytes = urb.UrbControlTransfer.TransferBufferLength;
    }
    return status;
}

static NTSTATUS
UsbResetPipeSync(PUSBAAPL_DEVICE_EXTENSION DevExt, USBD_PIPE_HANDLE Pipe)
{
    URB urb;
    if (Pipe == NULL) {
        return STATUS_SUCCESS;
    }
    RtlZeroMemory(&urb, sizeof(urb));
    urb.UrbPipeRequest.Hdr.Length   = sizeof(struct _URB_PIPE_REQUEST);
    urb.UrbPipeRequest.Hdr.Function = URB_FUNCTION_SYNC_RESET_PIPE_AND_CLEAR_STALL;
    urb.UrbPipeRequest.PipeHandle   = Pipe;
    return UsbSubmitUrbSync(DevExt, &urb, 2000u);
}

NTSTATUS NTAPI
UsbAaplDispatchDeviceControl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PUSBAAPL_DEVICE_EXTENSION devExt = (PUSBAAPL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION        irpSp  = IoGetCurrentIrpStackLocation(Irp);
    ULONG                     code   = irpSp->Parameters.DeviceIoControl.IoControlCode;
    ULONG                     inLen  = irpSp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG                     outLen = irpSp->Parameters.DeviceIoControl.OutputBufferLength;
    PVOID                     sysBuf = Irp->AssociatedIrp.SystemBuffer;
    ULONG_PTR                 bytesReturned = 0;
    NTSTATUS                  status;

    status = IoAcquireRemoveLock(&devExt->RemoveLock, Irp);
    if (!NT_SUCCESS(status)) {
        Irp->IoStatus.Status      = status;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }

    switch (code) {
    case IOCTL_IDEVICE_GET_DEVICE_INFO: {
        idevice_ioctl_device_info_t* info;
        if (outLen < sizeof(idevice_ioctl_device_info_t) || sysBuf == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        info = (idevice_ioctl_device_info_t*)sysBuf;
        RtlZeroMemory(info, sizeof(*info));
        info->vendor_id            = devExt->DeviceDescriptor.idVendor;
        info->product_id           = devExt->DeviceDescriptor.idProduct;
        info->bcd_device           = devExt->DeviceDescriptor.bcdDevice;
        info->mode                 = (uint8_t)devExt->Mode;
        info->active_configuration = devExt->ActiveConfigValue;
        info->interface_number     = devExt->InterfaceNumber;
        info->alt_setting          = devExt->AlternateSetting;
        info->bulk_in_endpoint     = devExt->BulkInEndpoint;
        info->bulk_out_endpoint    = devExt->BulkOutEndpoint;
        info->bulk_in_max_packet   = devExt->BulkInMaxPacket;
        info->bulk_out_max_packet  = devExt->BulkOutMaxPacket;
        info->usb_speed            = 3u;
        RtlCopyMemory(info->serial_number, devExt->SerialNumber, sizeof(info->serial_number));
        bytesReturned = sizeof(*info);
        status = STATUS_SUCCESS;
        break;
    }

    case IOCTL_IDEVICE_SELECT_CONFIG: {
        idevice_ioctl_select_config_t* req;
        if (inLen < sizeof(idevice_ioctl_select_config_t) || sysBuf == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        req = (idevice_ioctl_select_config_t*)sysBuf;
        status = UsbSelectConfigurationAndBind(devExt, req->configuration_value);
        break;
    }

    case IOCTL_IDEVICE_SET_ALT_SETTING: {
        idevice_ioctl_alt_setting_t* req;
        USHORT urbSize;
        PURB   urb;
        if (inLen < sizeof(idevice_ioctl_alt_setting_t) || sysBuf == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        if (devExt->ConfigurationHandle == NULL || devExt->InterfaceInfo == NULL) {
            status = STATUS_INVALID_DEVICE_STATE;
            break;
        }
        req = (idevice_ioctl_alt_setting_t*)sysBuf;
        urbSize = (USHORT)GET_SELECT_INTERFACE_REQUEST_SIZE(
            devExt->InterfaceInfo->NumberOfPipes);
        urb = (PURB)ExAllocatePoolWithTag(NonPagedPool, urbSize, USBAAPL_POOL_TAG);
        if (urb == NULL) {
            status = STATUS_INSUFFICIENT_RESOURCES;
            break;
        }
        RtlZeroMemory(urb, urbSize);
        UsbBuildSelectInterfaceRequest(
            urb,
            urbSize,
            devExt->ConfigurationHandle,
            req->interface_number,
            req->alternate_setting);
        urb->UrbSelectInterface.Interface.Length = devExt->InterfaceInfo->Length;

        status = UsbSubmitUrbSync(devExt, urb, 5000u);
        if (NT_SUCCESS(status)) {
            RtlCopyMemory(
                devExt->InterfaceInfo,
                &urb->UrbSelectInterface.Interface,
                devExt->InterfaceInfo->Length);
            UsbExtractPipesFromInterface(devExt, devExt->InterfaceInfo);
        }
        ExFreePoolWithTag(urb, USBAAPL_POOL_TAG);
        break;
    }

    case IOCTL_IDEVICE_CONTROL_TRANSFER:
        status = UsbHandleControlTransferIoctl(
            devExt, sysBuf, inLen, outLen, &bytesReturned);
        break;

    case IOCTL_IDEVICE_RESET_PIPES:
        status = UsbResetPipeSync(devExt, devExt->BulkInPipe);
        if (NT_SUCCESS(status)) {
            status = UsbResetPipeSync(devExt, devExt->BulkOutPipe);
        }
        break;

    case IOCTL_IDEVICE_RESET_DEVICE:
        status = UsbSubmitInternalIoctlSync(
            devExt, IOCTL_INTERNAL_USB_RESET_PORT, NULL, NULL, 5000u);
        break;

    case IOCTL_IDEVICE_SET_PIPE_POLICY: {
        idevice_ioctl_pipe_policy_t* pol;
        if (inLen < sizeof(idevice_ioctl_pipe_policy_t) || sysBuf == NULL) {
            status = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        pol = (idevice_ioctl_pipe_policy_t*)sysBuf;
        devExt->ReadTimeoutMs        = pol->read_timeout_ms;
        devExt->WriteTimeoutMs       = pol->write_timeout_ms;
        devExt->SendZeroLengthPacket = (pol->send_zero_length_packet != 0) ? TRUE : FALSE;
        status = STATUS_SUCCESS;
        break;
    }

    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
    Irp->IoStatus.Status      = status;
    Irp->IoStatus.Information = bytesReturned;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return status;
}

/* ========================================================================= */
/* PnP & Power Management                                                    */
/* ========================================================================= */

static NTSTATUS NTAPI
UsbPnpSyncCompletion(PDEVICE_OBJECT DeviceObject, PIRP Irp, PVOID Context)
{
    PKEVENT evt = (PKEVENT)Context;
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent(evt, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
UsbForwardPnpSync(PUSBAAPL_DEVICE_EXTENSION DevExt, PIRP Irp)
{
    KEVENT   evt;
    NTSTATUS status;

    KeInitializeEvent(&evt, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, UsbPnpSyncCompletion, &evt, TRUE, TRUE, TRUE);

    status = IoCallDriver(DevExt->LowerDeviceObject, Irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&evt, Executive, KernelMode, FALSE, NULL);
        status = Irp->IoStatus.Status;
    }
    return status;
}

NTSTATUS NTAPI
UsbAaplDispatchPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PUSBAAPL_DEVICE_EXTENSION devExt = (PUSBAAPL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION        irpSp  = IoGetCurrentIrpStackLocation(Irp);
    UCHAR                     minor  = irpSp->MinorFunction;
    NTSTATUS                  status;

    status = IoAcquireRemoveLock(&devExt->RemoveLock, Irp);
    if (!NT_SUCCESS(status)) {
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    }

    switch (minor) {
    case IRP_MN_START_DEVICE: {
        ULONG got = 0;
        const GUID* ifaceGuid;

        status = UsbForwardPnpSync(devExt, Irp);
        if (NT_SUCCESS(status)) {
            status = UsbGetDescriptorSync(
                devExt, USB_DEVICE_DESCRIPTOR_TYPE, 0, 0,
                &devExt->DeviceDescriptor, sizeof(devExt->DeviceDescriptor), &got);
        }
        if (NT_SUCCESS(status)) {
            devExt->Mode = idevice_mode_from_pid(
                devExt->DeviceDescriptor.idVendor,
                devExt->DeviceDescriptor.idProduct);
            UsbQuerySerialString(devExt);
            status = UsbSelectConfigurationAndBind(devExt, 0);
        }
        if (NT_SUCCESS(status)) {
            ifaceGuid = (devExt->Mode == IDEVICE_MODE_NORMAL)
                ? &kGuidAppleUsbmux
                : &kGuidAppleDfuRec;

            if (!devExt->InterfaceRegistered) {
                status = IoRegisterDeviceInterface(
                    devExt->PhysicalDeviceObject, ifaceGuid, NULL, &devExt->InterfaceName);
                if (NT_SUCCESS(status)) {
                    devExt->InterfaceRegistered = TRUE;
                }
            }
            if (devExt->InterfaceRegistered) {
                (void)IoSetDeviceInterfaceState(&devExt->InterfaceName, TRUE);
            }
            devExt->Started = TRUE;
        }

        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        return status;
    }

    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_QUERY_STOP_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDeviceObject, Irp);
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        return status;

    case IRP_MN_STOP_DEVICE:
        devExt->Started = FALSE;
        if (devExt->InterfaceRegistered) {
            (void)IoSetDeviceInterfaceState(&devExt->InterfaceName, FALSE);
        }
        UsbUnconfigureDevice(devExt);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDeviceObject, Irp);
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        return status;

    case IRP_MN_SURPRISE_REMOVAL:
        devExt->Started = FALSE;
        devExt->Removed = TRUE;
        if (devExt->InterfaceRegistered) {
            (void)IoSetDeviceInterfaceState(&devExt->InterfaceName, FALSE);
        }
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDeviceObject, Irp);
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        return status;

    case IRP_MN_REMOVE_DEVICE:
        devExt->Started = FALSE;
        devExt->Removed = TRUE;
        if (devExt->InterfaceRegistered) {
            (void)IoSetDeviceInterfaceState(&devExt->InterfaceName, FALSE);
            RtlFreeUnicodeString(&devExt->InterfaceName);
            devExt->InterfaceRegistered = FALSE;
        }

        IoReleaseRemoveLockAndWait(&devExt->RemoveLock, Irp);

        if (devExt->InterfaceInfo != NULL) {
            ExFreePoolWithTag(devExt->InterfaceInfo, USBAAPL_POOL_TAG);
            devExt->InterfaceInfo = NULL;
        }

        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDeviceObject, Irp);

        IoDetachDevice(devExt->LowerDeviceObject);
        IoDeleteDevice(DeviceObject);
        return status;

    default:
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDeviceObject, Irp);
        IoReleaseRemoveLock(&devExt->RemoveLock, Irp);
        return status;
    }
}

NTSTATUS NTAPI
UsbAaplDispatchPower(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PUSBAAPL_DEVICE_EXTENSION devExt = (PUSBAAPL_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(devExt->LowerDeviceObject, Irp);
}
