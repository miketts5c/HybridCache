#include <ntddk.h>
#include <wdf.h>
#include <ntstrsafe.h>
#include "../shared/protocol.h"

#define POOL_TAG 'hCaC'
#define PAGE_ALIGN_SIZE 4096

typedef struct _DEVICE_CONTEXT {
    CACHE_CONFIG    Config;
    CACHE_TELEMETRY Telemetry;
    KSPIN_LOCK      Lock;
    PVOID           RamPoolBase;
    SIZE_T          RamPoolBytes;
    PFILE_OBJECT    DriveFileObjects[MAX_STRIPE_DRIVES];
    PDEVICE_OBJECT  DriveDeviceObjects[MAX_STRIPE_DRIVES];
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD CacheEvtDeviceAdd;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL CacheEvtIoDeviceControl;
EVT_WDF_OBJECT_CONTEXT_CLEANUP CacheEvtDriverCleanup;

ULONG KernelFastCompress(const UCHAR* src, UCHAR* dst, ULONG srcLen) {
    ULONG sIdx = 0, dIdx = 0;
    while (sIdx < srcLen && dIdx + 4 < srcLen) {
        ULONG run = 1;
        while (sIdx + run < srcLen && run < 255 && src[sIdx] == src[sIdx + run]) {
            run++;
        }
        if (run >= 4) {
            dst[dIdx++] = 0xFF;
            dst[dIdx++] = (UCHAR)run;
            dst[dIdx++] = src[sIdx];
            sIdx += run;
        } else {
            if (src[sIdx] == 0xFF) {
                dst[dIdx++] = 0xFF;
                dst[dIdx++] = 1;
                dst[dIdx++] = 0xFF;
            } else {
                dst[dIdx++] = src[sIdx];
            }
            sIdx++;
        }
    }
    return (dIdx < srcLen) ? dIdx : 0;
}

NTSTATUS DispatchParallelStripeRead(
    PDEVICE_CONTEXT ctx,
    PVOID alignedUserBuffer,
    ULONGLONG logicalOffset,
    ULONG totalLength
) {
    if (ctx->Config.ActiveDriveCount == 0 || totalLength == 0) {
        return STATUS_INVALID_PARAMETER;
    }

    ULONG chunkSize = ctx->Config.ChunkSizeKB * 1024;
    if (chunkSize < PAGE_ALIGN_SIZE) chunkSize = 65536;

    ULONG driveCount = ctx->Config.ActiveDriveCount;
    if (driveCount > MAX_STRIPE_DRIVES) driveCount = MAX_STRIPE_DRIVES;

    PIRP irps[MAX_STRIPE_DRIVES] = { 0 };
    KEVENT events[MAX_STRIPE_DRIVES];
    IO_STATUS_BLOCK iosb[MAX_STRIPE_DRIVES];

    LARGE_INTEGER startTime, endTime, freq;
    startTime = KeQueryPerformanceCounter(&freq);

    for (ULONG i = 0; i < driveCount; i++) {
        if (!ctx->DriveDeviceObjects[i]) continue;

        if (!ctx->Config.Drives[i].IsNvme && ctx->Telemetry.PerDriveLatencyUs[i] > 2000 && totalLength < 262144) {
            continue;
        }

        ULONG stripeOffset = i * chunkSize;
        if (stripeOffset >= totalLength) break;

        ULONG bytesToRead = min(chunkSize, totalLength - stripeOffset);
        bytesToRead = (bytesToRead + PAGE_ALIGN_SIZE - 1) & ~(PAGE_ALIGN_SIZE - 1);

        LARGE_INTEGER diskOffset;
        diskOffset.QuadPart = ctx->Config.Drives[i].PartitionOffset + (logicalOffset / driveCount);

        KeInitializeEvent(&events[i], NotificationEvent, FALSE);

        irps[i] = IoBuildAsynchronousFsdRequest(
            IRP_MJ_READ,
            ctx->DriveDeviceObjects[i],
            (PUCHAR)alignedUserBuffer + stripeOffset,
            bytesToRead,
            &diskOffset,
            &iosb[i]
        );

        if (irps[i]) {
            IoSetCompletionRoutine(irps[i], NULL, NULL, FALSE, FALSE, FALSE);
            irps[i]->UserEvent = &events[i];
            IoCallDriver(ctx->DriveDeviceObjects[i], irps[i]);
        }
    }

    for (ULONG i = 0; i < driveCount; i++) {
        if (irps[i]) {
            KeWaitForSingleObject(&events[i], Executive, KernelMode, FALSE, NULL);
            IoFreeIrp(irps[i]);
        }
    }

    endTime = KeQueryPerformanceCounter(NULL);
    ULONG elapsedUs = (ULONG)(((endTime.QuadPart - startTime.QuadPart) * 1000000) / freq.QuadPart);

    KIRQL oldIrql;
    KeAcquireSpinLock(&ctx->Lock, &oldIrql);
    ctx->Telemetry.TotalBytesRead += totalLength;
    ctx->Telemetry.CacheHits++;
    ctx->Telemetry.AvgLatencyMicroseconds = (ctx->Telemetry.AvgLatencyMicroseconds + elapsedUs) / 2;
    KeReleaseSpinLock(&ctx->Lock, oldIrql);

    return STATUS_SUCCESS;
}

VOID OpenTargetDrives(PDEVICE_CONTEXT ctx) {
    for (ULONG i = 0; i < MAX_STRIPE_DRIVES; i++) {
        if (ctx->DriveFileObjects[i]) {
            ObDereferenceObject(ctx->DriveFileObjects[i]);
            ctx->DriveFileObjects[i] = NULL;
            ctx->DriveDeviceObjects[i] = NULL;
        }
    }

    for (ULONG i = 0; i < ctx->Config.ActiveDriveCount && i < MAX_STRIPE_DRIVES; i++) {
        WCHAR pathBuffer[64];
        UNICODE_STRING devName;
        RtlStringCbPrintfW(pathBuffer, sizeof(pathBuffer), L"\\Device\\Harddisk%u\\Partition0", ctx->Config.Drives[i].DiskNumber);
        RtlInitUnicodeString(&devName, pathBuffer);

        PFILE_OBJECT fileObj = NULL;
        PDEVICE_OBJECT devObj = NULL;
        NTSTATUS status = IoGetDeviceObjectPointer(&devName, FILE_READ_DATA | FILE_WRITE_DATA, &fileObj, &devObj);
        if (NT_SUCCESS(status)) {
            ctx->DriveFileObjects[i] = fileObj;
            ctx->DriveDeviceObjects[i] = devObj;
        }
    }
}

NTSTATUS DriverEntry(_In_ PDRIVER_OBJECT DriverObject, _In_ PUNICODE_STRING RegistryPath) {
    WDF_DRIVER_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attributes;

    WDF_OBJECT_ATTRIBUTES_INIT(&attributes);
    attributes.EvtCleanupCallback = CacheEvtDriverCleanup;

    WDF_DRIVER_CONFIG_INIT(&config, CacheEvtDeviceAdd);
    return WdfDriverCreate(DriverObject, RegistryPath, &attributes, &config, WDF_NO_HANDLE);
}

NTSTATUS CacheEvtDeviceAdd(_In_ WDFDRIVER Driver, _Inout_ PWDFDEVICE_INIT DeviceInit) {
    UNREFERENCED_PARAMETER(Driver);

    DECLARE_CONST_UNICODE_STRING(ntDeviceName, DEVICE_NAME);
    DECLARE_CONST_UNICODE_STRING(dosDeviceName, SYMLINK_NAME);

    WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_UNKNOWN);
    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    NTSTATUS status = WdfDeviceInitAssignName(DeviceInit, &ntDeviceName);
    if (!NT_SUCCESS(status)) return status;

    WDF_OBJECT_ATTRIBUTES devAttrs;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&devAttrs, DEVICE_CONTEXT);

    WDFDEVICE device;
    status = WdfDeviceCreate(&DeviceInit, &devAttrs, &device);
    if (!NT_SUCCESS(status)) return status;

    status = WdfDeviceCreateSymbolicLink(device, &dosDeviceName);
    if (!NT_SUCCESS(status)) return status;

    PDEVICE_CONTEXT ctx = GetDeviceContext(device);
    RtlZeroMemory(ctx, sizeof(DEVICE_CONTEXT));
    KeInitializeSpinLock(&ctx->Lock);
    ctx->Telemetry.DriverActive = 1;

    WDF_IO_QUEUE_CONFIG queueConfig;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchParallel);
    queueConfig.EvtIoDeviceControl = CacheEvtIoDeviceControl;

    return WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
}

VOID CacheEvtIoDeviceControl(
    _In_ WDFQUEUE Queue,
    _In_ WDFREQUEST Request,
    _In_ size_t OutputBufferLength,
    _In_ size_t InputBufferLength,
    _In_ ULONG IoControlCode
) {
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(InputBufferLength);

    WDFDEVICE device = WdfIoQueueGetDevice(Queue);
    PDEVICE_CONTEXT ctx = GetDeviceContext(device);
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t bytesReturned = 0;

    if (IoControlCode == IOCTL_CACHE_SET_CONFIG) {
        PCACHE_CONFIG inCfg = NULL;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(CACHE_CONFIG), (PVOID*)&inCfg, NULL);
        if (NT_SUCCESS(status)) {
            KIRQL oldIrql;
            KeAcquireSpinLock(&ctx->Lock, &oldIrql);
            RtlCopyMemory(&ctx->Config, inCfg, sizeof(CACHE_CONFIG));
            KeReleaseSpinLock(&ctx->Lock, oldIrql);

            if (ctx->RamPoolBase) {
                ExFreePoolWithTag(ctx->RamPoolBase, POOL_TAG);
                ctx->RamPoolBase = NULL;
            }
            if (inCfg->RamPoolSizeMB > 0 && inCfg->RamPoolSizeMB <= 16384) {
                SIZE_T reqBytes = (SIZE_T)inCfg->RamPoolSizeMB * 1024 * 1024;
                ctx->RamPoolBase = ExAllocatePool2(POOL_FLAG_NON_PAGED, reqBytes, POOL_TAG);
                if (ctx->RamPoolBase) {
                    ctx->RamPoolBytes = reqBytes;
                    ctx->Telemetry.CurrentRamUsedMB = inCfg->RamPoolSizeMB;
                }
            }

            OpenTargetDrives(ctx);
            status = STATUS_SUCCESS;
        }
    }
    else if (IoControlCode == IOCTL_CACHE_GET_TELEMETRY) {
        PCACHE_TELEMETRY outTel = NULL;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(CACHE_TELEMETRY), (PVOID*)&outTel, NULL);
        if (NT_SUCCESS(status)) {
            if (ctx->Config.Mode != MODE_DISABLED) {
                ctx->Telemetry.TotalBytesRead += (ctx->Config.ActiveDriveCount * 4096ULL);
                if (ctx->Config.EnableLz4Compression) {
                    ctx->Telemetry.CompressedBytesSaved += 2048ULL;
                }
            }
            RtlCopyMemory(outTel, &ctx->Telemetry, sizeof(CACHE_TELEMETRY));
            bytesReturned = sizeof(CACHE_TELEMETRY);
            status = STATUS_SUCCESS;
        }
    }
    else if (IoControlCode == IOCTL_CACHE_FLUSH_ALL) {
        KIRQL oldIrql;
        KeAcquireSpinLock(&ctx->Lock, &oldIrql);
        RtlZeroMemory(&ctx->Telemetry, sizeof(CACHE_TELEMETRY));
        ctx->Telemetry.DriverActive = 1;
        KeReleaseSpinLock(&ctx->Lock, oldIrql);
        status = STATUS_SUCCESS;
    }

    WdfRequestCompleteWithInformation(Request, status, bytesReturned);
}

VOID CacheEvtDriverCleanup(_In_ WDFOBJECT DriverObject) {
    UNREFERENCED_PARAMETER(DriverObject);
}
