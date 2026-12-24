#ifndef IDEVICE_WDK_SYNTAX_SHIM_WDF_H
#define IDEVICE_WDK_SYNTAX_SHIM_WDF_H

#include "ntddk.h"

typedef PVOID                     WDFOBJECT;
typedef struct _WDFDRIVER__*      WDFDRIVER;
typedef struct _WDFDEVICE__*      WDFDEVICE;
typedef struct _WDFDEVICE_INIT*   PWDFDEVICE_INIT;
typedef struct _WDFQUEUE__*       WDFQUEUE;
typedef struct _WDFREQUEST__*     WDFREQUEST;
typedef struct _WDFMEMORY__*      WDFMEMORY;
typedef struct _WDFIOTARGET__*    WDFIOTARGET;
typedef struct _WDFCMRESLIST__*   WDFCMRESLIST;
typedef PVOID                     WDFCONTEXT;

#define WDF_NO_HANDLE            NULL
#define WDF_NO_OBJECT_ATTRIBUTES NULL
#define WDF_NO_SEND_OPTIONS      NULL

typedef enum _WDF_POWER_DEVICE_STATE { WdfPowerDeviceD0 = 1 } WDF_POWER_DEVICE_STATE;
typedef enum _WDF_DEVICE_IO_TYPE { WdfDeviceIoDirect = 3 } WDF_DEVICE_IO_TYPE;
typedef enum _WDF_IO_QUEUE_DISPATCH_TYPE { WdfIoQueueDispatchParallel = 2 } WDF_IO_QUEUE_DISPATCH_TYPE;
typedef enum _WDF_IO_TARGET_SENT_IO_ACTION { WdfIoTargetCancelSentIo = 1 } WDF_IO_TARGET_SENT_IO_ACTION;
typedef enum _WDF_REQUEST_TYPE { WdfRequestTypeUsb = 10 } WDF_REQUEST_TYPE;
typedef enum _WDF_USB_REQUEST_TYPE {
    WdfUsbRequestTypePipeRead = 1,
    WdfUsbRequestTypePipeWrite = 2
} WDF_USB_REQUEST_TYPE;

typedef struct _WDF_USB_REQUEST_COMPLETION_PARAMS {
    WDF_USB_REQUEST_TYPE Type;
    union {
        struct { size_t Length; } PipeRead;
        struct { size_t Length; } PipeWrite;
    } Parameters;
} WDF_USB_REQUEST_COMPLETION_PARAMS, *PWDF_USB_REQUEST_COMPLETION_PARAMS;

typedef struct _IO_STATUS_BLOCK {
    NTSTATUS Status;
    ULONG_PTR Information;
} IO_STATUS_BLOCK;

typedef struct _WDF_REQUEST_COMPLETION_PARAMS {
    WDF_REQUEST_TYPE Type;
    IO_STATUS_BLOCK IoStatus;
    union {
        struct { PWDF_USB_REQUEST_COMPLETION_PARAMS Completion; } Usb;
    } Parameters;
} WDF_REQUEST_COMPLETION_PARAMS, *PWDF_REQUEST_COMPLETION_PARAMS;

typedef NTSTATUS EVT_WDF_DRIVER_DEVICE_ADD(WDFDRIVER, PWDFDEVICE_INIT);
typedef VOID     EVT_WDF_OBJECT_CONTEXT_CLEANUP(WDFOBJECT);
typedef NTSTATUS EVT_WDF_DEVICE_PREPARE_HARDWARE(WDFDEVICE, WDFCMRESLIST, WDFCMRESLIST);
typedef NTSTATUS EVT_WDF_DEVICE_RELEASE_HARDWARE(WDFDEVICE, WDFCMRESLIST);
typedef NTSTATUS EVT_WDF_DEVICE_D0_ENTRY(WDFDEVICE, WDF_POWER_DEVICE_STATE);
typedef NTSTATUS EVT_WDF_DEVICE_D0_EXIT(WDFDEVICE, WDF_POWER_DEVICE_STATE);
typedef VOID     EVT_WDF_IO_QUEUE_IO_READ(WDFQUEUE, WDFREQUEST, size_t);
typedef VOID     EVT_WDF_IO_QUEUE_IO_WRITE(WDFQUEUE, WDFREQUEST, size_t);
typedef VOID     EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL(WDFQUEUE, WDFREQUEST, size_t, size_t, ULONG);
typedef VOID     EVT_WDF_REQUEST_COMPLETION_ROUTINE(WDFREQUEST, WDFIOTARGET, PWDF_REQUEST_COMPLETION_PARAMS, WDFCONTEXT);

typedef struct _WDF_DRIVER_CONFIG {
    ULONG Size;
    EVT_WDF_DRIVER_DEVICE_ADD* EvtDriverDeviceAdd;
} WDF_DRIVER_CONFIG, *PWDF_DRIVER_CONFIG;

typedef struct _WDF_OBJECT_ATTRIBUTES {
    ULONG Size;
    EVT_WDF_OBJECT_CONTEXT_CLEANUP* EvtCleanupCallback;
} WDF_OBJECT_ATTRIBUTES, *PWDF_OBJECT_ATTRIBUTES;

typedef struct _WDF_PNPPOWER_EVENT_CALLBACKS {
    ULONG Size;
    EVT_WDF_DEVICE_PREPARE_HARDWARE* EvtDevicePrepareHardware;
    EVT_WDF_DEVICE_RELEASE_HARDWARE* EvtDeviceReleaseHardware;
    EVT_WDF_DEVICE_D0_ENTRY*         EvtDeviceD0Entry;
    EVT_WDF_DEVICE_D0_EXIT*          EvtDeviceD0Exit;
} WDF_PNPPOWER_EVENT_CALLBACKS, *PWDF_PNPPOWER_EVENT_CALLBACKS;

typedef struct _WDF_IO_QUEUE_CONFIG {
    ULONG Size;
    WDF_IO_QUEUE_DISPATCH_TYPE DispatchType;
    EVT_WDF_IO_QUEUE_IO_READ*           EvtIoRead;
    EVT_WDF_IO_QUEUE_IO_WRITE*          EvtIoWrite;
    EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL* EvtIoDeviceControl;
} WDF_IO_QUEUE_CONFIG, *PWDF_IO_QUEUE_CONFIG;

typedef struct _WDF_REQUEST_SEND_OPTIONS {
    ULONG Size;
    ULONG Flags;
    int64_t Timeout;
} WDF_REQUEST_SEND_OPTIONS, *PWDF_REQUEST_SEND_OPTIONS;

typedef struct _WDF_MEMORY_DESCRIPTOR {
    ULONG Type;
    PVOID Buffer;
    ULONG Length;
} WDF_MEMORY_DESCRIPTOR, *PWDF_MEMORY_DESCRIPTOR;

#define WDF_REQUEST_SEND_OPTION_TIMEOUT 0x00000001u
#define WDF_REL_TIMEOUT_IN_MS(ms) (-(int64_t)(ms) * 10000LL)

#define WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(type, name) \
    extern type* name(WDFOBJECT Handle);

#define WDF_OBJECT_ATTRIBUTES_INIT(a) memset((a), 0, sizeof(*(a)))
#define WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(a, t) memset((a), 0, sizeof(*(a)))
#define WDF_DRIVER_CONFIG_INIT(c, fn) do { memset((c), 0, sizeof(*(c))); (c)->EvtDriverDeviceAdd = (fn); } while (0)
#define WDF_PNPPOWER_EVENT_CALLBACKS_INIT(p) memset((p), 0, sizeof(*(p)))
#define WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(q, d) do { memset((q), 0, sizeof(*(q))); (q)->DispatchType = (d); } while (0)
#define WDF_REQUEST_SEND_OPTIONS_INIT(o, f) do { memset((o), 0, sizeof(*(o))); (o)->Flags = (f); } while (0)
#define WDF_REQUEST_SEND_OPTIONS_SET_TIMEOUT(o, t) do { (o)->Timeout = (t); } while (0)
#define WDF_MEMORY_DESCRIPTOR_INIT_BUFFER(d, b, l) do { memset((d), 0, sizeof(*(d))); (d)->Buffer = (b); (d)->Length = (l); } while (0)

extern NTSTATUS  WdfDriverCreate(PDRIVER_OBJECT, PUNICODE_STRING, PWDF_OBJECT_ATTRIBUTES, PWDF_DRIVER_CONFIG, WDFDRIVER*);
extern VOID      WdfDeviceInitSetPnpPowerEventCallbacks(PWDFDEVICE_INIT, PWDF_PNPPOWER_EVENT_CALLBACKS);
extern VOID      WdfDeviceInitSetIoType(PWDFDEVICE_INIT, WDF_DEVICE_IO_TYPE);
extern NTSTATUS  WdfDeviceCreate(PWDFDEVICE_INIT*, PWDF_OBJECT_ATTRIBUTES, WDFDEVICE*);
extern NTSTATUS  WdfDeviceCreateDeviceInterface(WDFDEVICE, const GUID*, PUNICODE_STRING);
extern NTSTATUS  WdfIoQueueCreate(WDFDEVICE, PWDF_IO_QUEUE_CONFIG, PWDF_OBJECT_ATTRIBUTES, WDFQUEUE*);
extern WDFDEVICE WdfIoQueueGetDevice(WDFQUEUE);
extern VOID      WdfIoTargetStop(WDFIOTARGET, WDF_IO_TARGET_SENT_IO_ACTION);
extern NTSTATUS  WdfRequestRetrieveOutputMemory(WDFREQUEST, WDFMEMORY*);
extern NTSTATUS  WdfRequestRetrieveInputMemory(WDFREQUEST, WDFMEMORY*);
extern NTSTATUS  WdfRequestRetrieveInputBuffer(WDFREQUEST, size_t, PVOID*, size_t*);
extern NTSTATUS  WdfRequestRetrieveOutputBuffer(WDFREQUEST, size_t, PVOID*, size_t*);
extern VOID      WdfRequestSetCompletionRoutine(WDFREQUEST, EVT_WDF_REQUEST_COMPLETION_ROUTINE*, WDFCONTEXT);
extern BOOLEAN   WdfRequestSend(WDFREQUEST, WDFIOTARGET, PWDF_REQUEST_SEND_OPTIONS);
extern NTSTATUS  WdfRequestGetStatus(WDFREQUEST);
extern VOID      WdfRequestComplete(WDFREQUEST, NTSTATUS);
extern VOID      WdfRequestCompleteWithInformation(WDFREQUEST, NTSTATUS, ULONG_PTR);

#endif
