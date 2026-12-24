/**
 * @file driver.c
 * @brief Windows KMDF DriverEntry and PnP DeviceAdd implementation.
 */

#include "driver.h"

#ifdef ALLOC_PRAGMA
#pragma alloc_text(INIT, DriverEntry)
#pragma alloc_text(PAGE, IDeviceEvtDriverDeviceAdd)
#pragma alloc_text(PAGE, IDeviceEvtDriverContextCleanup)
#endif

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT  DriverObject,
    _In_ PUNICODE_STRING RegistryPath
)
{
    WDF_DRIVER_CONFIG     config;
    WDF_OBJECT_ATTRIBUTES attributes;
    NTSTATUS              status;

    IDEVICE_LOG("DriverEntry: initializing Apple Mobile Device OSS KMDF driver");

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.EvtCleanupCallback = IDeviceEvtDriverContextCleanup;

    WDF_DRIVER_CONFIG_INIT(&config, IDeviceEvtDriverDeviceAdd);

    status = WdfDriverCreate(
        DriverObject,
        RegistryPath,
        &attributes,
        &config,
        WDF_NO_HANDLE);

    if (!NT_SUCCESS(status)) {
        IDEVICE_ERR("WdfDriverCreate failed: 0x%08X", status);
        return status;
    }

    return STATUS_SUCCESS;
}

VOID
IDeviceEvtDriverContextCleanup(
    _In_ WDFOBJECT DriverObject
)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(DriverObject);
    IDEVICE_LOG("Driver unloading");
}

NTSTATUS
IDeviceEvtDriverDeviceAdd(
    _In_    WDFDRIVER       Driver,
    _Inout_ PWDFDEVICE_INIT DeviceInit
)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDF_OBJECT_ATTRIBUTES        deviceAttributes;
    WDF_IO_QUEUE_CONFIG          queueConfig;
    WDFDEVICE                    device;
    PIDEVICE_DEVICE_CONTEXT      devCtx;
    NTSTATUS                     status;

    PAGED_CODE();
    UNREFERENCED_PARAMETER(Driver);

    /* Configure PnP and power management callbacks */
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDevicePrepareHardware = IDeviceEvtDevicePrepareHardware;
    pnpPowerCallbacks.EvtDeviceReleaseHardware = IDeviceEvtDeviceReleaseHardware;
    pnpPowerCallbacks.EvtDeviceD0Entry         = IDeviceEvtDeviceD0Entry;
    pnpPowerCallbacks.EvtDeviceD0Exit          = IDeviceEvtDeviceD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPowerCallbacks);

    /* Direct I/O for high-throughput bulk USB reads/writes */
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoDirect);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, IDEVICE_DEVICE_CONTEXT);

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        IDEVICE_ERR("WdfDeviceCreate failed: 0x%08X", status);
        return status;
    }

    devCtx = IDeviceGetContext(device);
    RtlZeroMemory(devCtx, sizeof(IDEVICE_DEVICE_CONTEXT));
    devCtx->ReadTimeoutMs        = 5000;
    devCtx->WriteTimeoutMs       = 5000;
    devCtx->SendZeroLengthPacket = TRUE;

    /*
     * Parallel default queue: enables simultaneous full-duplex Bulk IN reads
     * and Bulk OUT writes required by USBMux TCP-over-USB multiplexing.
     */
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoRead          = IDeviceEvtIoRead;
    queueConfig.EvtIoWrite         = IDeviceEvtIoWrite;
    queueConfig.EvtIoDeviceControl = IDeviceEvtIoDeviceControl;

    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &devCtx->DefaultQueue);
    if (!NT_SUCCESS(status)) {
        IDEVICE_ERR("WdfIoQueueCreate failed: 0x%08X", status);
        return status;
    }

    IDEVICE_LOG("Device object created successfully");
    return STATUS_SUCCESS;
}
