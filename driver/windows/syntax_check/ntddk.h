/*
 * Minimal WDK / KMDF type and function declarations used ONLY for
 * Linux/POSIX syntax & strict-warning compile checking of the KMDF C sources.
 * On Windows, real Microsoft WDK headers are used instead.
 */
#ifndef IDEVICE_WDK_SYNTAX_SHIM_NTDDK_H
#define IDEVICE_WDK_SYNTAX_SHIM_NTDDK_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define _In_
#define _Out_
#define _Inout_
#define _In_reads_bytes_(x)

typedef void VOID;
typedef void* PVOID;
typedef uint8_t UCHAR, *PUCHAR, BOOLEAN;
typedef char CHAR;
typedef uint16_t USHORT, WCHAR;
typedef uint32_t ULONG;
typedef int32_t NTSTATUS;
typedef uintptr_t ULONG_PTR;

typedef struct _GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
} GUID;

typedef struct _UNICODE_STRING {
    USHORT Length;
    USHORT MaximumLength;
    WCHAR* Buffer;
} UNICODE_STRING, *PUNICODE_STRING;

typedef struct _DRIVER_OBJECT DRIVER_OBJECT, *PDRIVER_OBJECT;

#define TRUE  1
#define FALSE 0

#define STATUS_SUCCESS                ((NTSTATUS)0x00000000L)
#define STATUS_BUFFER_TOO_SMALL       ((NTSTATUS)0xC0000023L)
#define STATUS_INSUFFICIENT_RESOURCES ((NTSTATUS)0xC000009AL)
#define STATUS_INVALID_DEVICE_REQUEST ((NTSTATUS)0xC0000010L)
#define STATUS_INVALID_DEVICE_STATE   ((NTSTATUS)0xC0000184L)
#define NT_SUCCESS(Status)            (((NTSTATUS)(Status)) >= 0)

#define UNREFERENCED_PARAMETER(P)     ((void)(P))
#define PAGED_CODE()                  ((void)0)
#define RtlZeroMemory(Dst, Len)       memset((Dst), 0, (Len))
#define RtlCopyMemory(Dst, Src, Len)  memcpy((Dst), (Src), (Len))

#define POOL_FLAG_NON_PAGED           0x00000040ULL
#define DPFLTR_IHVDRIVER_ID           77
#define DPFLTR_INFO_LEVEL             3
#define DPFLTR_ERROR_LEVEL            0
#define KdPrintEx(x)                  ((void)0)

extern PVOID ExAllocatePool2(uint64_t Flags, size_t NumberOfBytes, ULONG Tag);
extern VOID  ExFreePoolWithTag(PVOID P, ULONG Tag);

typedef NTSTATUS DRIVER_INITIALIZE(PDRIVER_OBJECT, PUNICODE_STRING);

#endif
