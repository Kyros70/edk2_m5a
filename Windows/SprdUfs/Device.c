#include "SprdUfs.h"

NTSTATUS
SprdUfsEvtDeviceAdd(
    IN WDFDRIVER Driver,
    IN PWDFDEVICE_INIT DeviceInit
    )
{
    WDF_OBJECT_ATTRIBUTES deviceAttributes;
    WDFDEVICE device;
    PDEVICE_CONTEXT ctx;
    WDF_PNPPOWER_EVENT_CALLBACKS pnpPowerCallbacks;
    WDF_IO_QUEUE_CONFIG queueConfig;
    WDFQUEUE queue;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Driver);

    WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnpPowerCallbacks);
    pnpPowerCallbacks.EvtDevicePrepareHardware = SprdUfsEvtPrepareHardware;
    pnpPowerCallbacks.EvtDeviceReleaseHardware = SprdUfsEvtReleaseHardware;
    pnpPowerCallbacks.EvtDeviceD0Entry = SprdUfsEvtD0Entry;
    pnpPowerCallbacks.EvtDeviceD0Exit = SprdUfsEvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnpPowerCallbacks);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&deviceAttributes, DEVICE_CONTEXT);
    deviceAttributes.SynchronizationScope = WdfSynchronizationScopeDevice;

    status = WdfDeviceCreate(&DeviceInit, &deviceAttributes, &device);
    if (!NT_SUCCESS(status)) {
        KdPrint(("[UFS] WdfDeviceCreate failed %x\n", status));
        return status;
    }

    ctx = GetDeviceContext(device);

    {
        WDF_OBJECT_ATTRIBUTES timerAttr;
        WDF_TIMER_CONFIG timerConfig;
        WDF_OBJECT_ATTRIBUTES lockAttr;

        WDF_OBJECT_ATTRIBUTES_INIT(&timerAttr);
        timerAttr.ParentObject = device;
        WDF_TIMER_CONFIG_INIT_PERIODIC(&timerConfig, SprdUfsWatchdogTimer, 5000);
        status = WdfTimerCreate(&timerConfig, &timerAttr, &ctx->WatchdogTimer);
        if (!NT_SUCCESS(status)) {
            KdPrint(("[UFS] WdfTimerCreate failed %x\n", status));
            return status;
        }

        WDF_OBJECT_ATTRIBUTES_INIT(&lockAttr);
        lockAttr.ParentObject = device;
        status = WdfSpinLockCreate(&lockAttr, &ctx->SpinLock);
        if (!NT_SUCCESS(status)) {
            KdPrint(("[UFS] WdfSpinLockCreate failed %x\n", status));
            return status;
        }
    }

    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&queueConfig, WdfIoQueueDispatchSequential);
    queueConfig.EvtIoRead = SprdUfsEvtIoRead;
    queueConfig.EvtIoWrite = SprdUfsEvtIoWrite;
    queueConfig.EvtIoDeviceControl = SprdUfsEvtIoDeviceControl;

    status = WdfIoQueueCreate(device, &queueConfig, WDF_NO_OBJECT_ATTRIBUTES, &queue);
    if (!NT_SUCCESS(status)) {
        KdPrint(("[UFS] WdfIoQueueCreate failed %x\n", status));
        return status;
    }

    ctx->IoQueue = queue;

    KdPrint(("[UFS] DeviceAdd successful\n"));
    return STATUS_SUCCESS;
}

NTSTATUS
SprdUfsEvtPrepareHardware(
    IN WDFDEVICE Device,
    IN WDFCMRESLIST ResourcesRaw,
    IN WDFCMRESLIST ResourcesTranslated
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR desc;
    ULONG count, i;
    PHYSICAL_ADDRESS pa;
    SIZE_T size;

    UNREFERENCED_PARAMETER(ResourcesRaw);

    count = WdfCmResourceListGetCount(ResourcesTranslated);
    for (i = 0; i < count; i++) {
        desc = WdfCmResourceListGetDescriptor(ResourcesTranslated, i);
        if (desc == NULL) continue;

        if (desc->Type == CmResourceTypeMemory) {
            pa = desc->u.Memory.Start;
            size = desc->u.Memory.Length;
            if (pa.QuadPart == UFS_BASE && size >= UFS_REG_SIZE) {
                ctx->MmioBase = (PUCHAR)MmMapIoSpaceEx(pa, size, PAGE_READWRITE | PAGE_NOCACHE);
                if (ctx->MmioBase == NULL) {
                    KdPrint(("[UFS] MmMapIoSpaceEx failed for UFS registers\n"));
                    return STATUS_INSUFFICIENT_RESOURCES;
                }
                KdPrint(("[UFS] Mapped UFS registers at %p (PA 0x%llx)\n", ctx->MmioBase, pa.QuadPart));
            }
        }
    }

    if (ctx->MmioBase == NULL) {
        KdPrint(("[UFS] UFS registers not found in resources\n"));
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
SprdUfsEvtReleaseHardware(
    IN WDFDEVICE Device,
    IN WDFCMRESLIST ResourcesTranslated
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);

    UNREFERENCED_PARAMETER(ResourcesTranslated);

    if (ctx->WatchdogTimer) {
        WdfTimerStop(ctx->WatchdogTimer, TRUE);
        ctx->WatchdogTimer = NULL;
    }

    SprdUfsCleanupController(ctx);

    if (ctx->MmioBase) {
        MmUnmapIoSpace(ctx->MmioBase, UFS_REG_SIZE);
        ctx->MmioBase = NULL;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
SprdUfsEvtD0Entry(
    IN WDFDEVICE Device,
    IN WDF_POWER_DEVICE_STATE PreviousState
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);
    NTSTATUS status;

    UNREFERENCED_PARAMETER(PreviousState);

    status = SprdUfsInitializeController(ctx);
    if (!NT_SUCCESS(status)) {
        KdPrint(("[UFS] InitializeController failed %x\n", status));
        return status;
    }

    if (ctx->WatchdogTimer) {
        WdfTimerStart(ctx->WatchdogTimer, WDF_REL_TIMEOUT_IN_MS(5000));
    }

    for (UCHAR lun = 0; lun < MAX_LUN; lun++) {
        if (ctx->Luns[lun].MediaPresent) {
            SprdUfsLoadGpt(ctx, lun);
        }
    }

    KdPrint(("[UFS] D0Entry successful\n"));
    return STATUS_SUCCESS;
}

NTSTATUS
SprdUfsEvtD0Exit(
    IN WDFDEVICE Device,
    IN WDF_POWER_DEVICE_STATE TargetState
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(Device);

    UNREFERENCED_PARAMETER(TargetState);

    if (ctx->WatchdogTimer) {
        WdfTimerStop(ctx->WatchdogTimer, TRUE);
    }

    SprdUfsCleanupController(ctx);

    KdPrint(("[UFS] D0Exit\n"));
    return STATUS_SUCCESS;
}

VOID
SprdUfsEvtIoRead(
    IN WDFQUEUE Queue,
    IN WDFREQUEST Request,
    IN size_t Length
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    WDF_REQUEST_PARAMETERS params;
    ULONG_PTR offset;
    UINT32 blockCount;
    PVOID buffer;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Length);

    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);

    if (params.Type != WdfRequestTypeRead) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }

    offset = params.Parameters.Read.DeviceOffset;
    blockCount = (UINT32)(params.Parameters.Read.Length / ctx->Luns[0].BlockSize);

    if (params.Parameters.Read.Length % ctx->Luns[0].BlockSize != 0) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    status = WdfRequestRetrieveOutputBuffer(Request, params.Parameters.Read.Length, &buffer, NULL);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    status = SprdUfsScsiReadWrite(ctx, 0, offset / ctx->Luns[0].BlockSize, blockCount, buffer, FALSE);
    WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? params.Parameters.Read.Length : 0);
}

VOID
SprdUfsEvtIoWrite(
    IN WDFQUEUE Queue,
    IN WDFREQUEST Request,
    IN size_t Length
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    WDF_REQUEST_PARAMETERS params;
    ULONG_PTR offset;
    UINT32 blockCount;
    PVOID buffer;
    NTSTATUS status;

    UNREFERENCED_PARAMETER(Length);

    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);

    if (params.Type != WdfRequestTypeWrite) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }

    offset = params.Parameters.Write.DeviceOffset;
    blockCount = (UINT32)(params.Parameters.Write.Length / ctx->Luns[0].BlockSize);

    if (params.Parameters.Write.Length % ctx->Luns[0].BlockSize != 0) {
        WdfRequestComplete(Request, STATUS_INVALID_PARAMETER);
        return;
    }

    if (!SprdUfsRangeAllowed(&ctx->Luns[0], offset / ctx->Luns[0].BlockSize,
                              (offset + params.Parameters.Write.Length - 1) / ctx->Luns[0].BlockSize)) {
        WdfRequestComplete(Request, STATUS_ACCESS_DENIED);
        return;
    }

    status = WdfRequestRetrieveInputBuffer(Request, params.Parameters.Write.Length, &buffer, NULL);
    if (!NT_SUCCESS(status)) {
        WdfRequestComplete(Request, status);
        return;
    }

    status = SprdUfsScsiReadWrite(ctx, 0, offset / ctx->Luns[0].BlockSize, blockCount, buffer, TRUE);
    WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? params.Parameters.Write.Length : 0);
}

VOID
SprdUfsEvtIoDeviceControl(
    IN WDFQUEUE Queue,
    IN WDFREQUEST Request,
    IN size_t OutputBufferLength,
    IN size_t InputBufferLength,
    IN ULONG IoControlCode
    )
{
    PDEVICE_CONTEXT ctx = GetDeviceContext(WdfIoQueueGetDevice(Queue));
    NTSTATUS status = STATUS_INVALID_DEVICE_REQUEST;
    size_t retLen = 0;

    UNREFERENCED_PARAMETER(InputBufferLength);
    UNREFERENCED_PARAMETER(OutputBufferLength);

    switch (IoControlCode) {
    case IOCTL_DISK_GET_DRIVE_GEOMETRY: {
        PDISK_GEOMETRY geom;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(DISK_GEOMETRY), (PVOID*)&geom, NULL);
        if (NT_SUCCESS(status)) {
            geom->Cylinders.QuadPart = ctx->Luns[0].LastLba / (ctx->Luns[0].BlockSize * 63 * 255);
            geom->TracksPerCylinder = 255;
            geom->SectorsPerTrack = 63;
            geom->BytesPerSector = ctx->Luns[0].BlockSize;
            geom->MediaType = FixedMedia;
            retLen = sizeof(DISK_GEOMETRY);
        }
        break;
    }
    case IOCTL_DISK_GET_DRIVE_GEOMETRY_EX: {
        PDISK_GEOMETRY_EX geomEx;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(DISK_GEOMETRY_EX), (PVOID*)&geomEx, NULL);
        if (NT_SUCCESS(status)) {
            geomEx->Geometry.Cylinders.QuadPart = ctx->Luns[0].LastLba / (ctx->Luns[0].BlockSize * 63 * 255);
            geomEx->Geometry.TracksPerCylinder = 255;
            geomEx->Geometry.SectorsPerTrack = 63;
            geomEx->Geometry.BytesPerSector = ctx->Luns[0].BlockSize;
            geomEx->Geometry.MediaType = FixedMedia;
            geomEx->DiskSize.QuadPart = (ctx->Luns[0].LastLba + 1) * ctx->Luns[0].BlockSize;
            retLen = sizeof(DISK_GEOMETRY_EX);
        }
        break;
    }
    case IOCTL_DISK_GET_LENGTH_INFO: {
        PGET_LENGTH_INFORMATION lenInfo;
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(GET_LENGTH_INFORMATION), (PVOID*)&lenInfo, NULL);
        if (NT_SUCCESS(status)) {
            lenInfo->Length.QuadPart = (ctx->Luns[0].LastLba + 1) * ctx->Luns[0].BlockSize;
            retLen = sizeof(GET_LENGTH_INFORMATION);
        }
        break;
    }
    case IOCTL_STORAGE_QUERY_PROPERTY: {
        PSTORAGE_PROPERTY_QUERY query;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(STORAGE_PROPERTY_QUERY), (PVOID*)&query, NULL);
        if (NT_SUCCESS(status)) {
            if (query->PropertyId == StorageDeviceProperty && query->QueryType == PropertyStandardQuery) {
                PSTORAGE_DEVICE_DESCRIPTOR desc;
                status = WdfRequestRetrieveOutputBuffer(Request, sizeof(STORAGE_DEVICE_DESCRIPTOR), (PVOID*)&desc, NULL);
                if (NT_SUCCESS(status)) {
                    desc->Version = sizeof(STORAGE_DEVICE_DESCRIPTOR);
                    desc->Size = sizeof(STORAGE_DEVICE_DESCRIPTOR);
                    desc->DeviceType = FILE_DEVICE_DISK;
                    desc->RemovableMedia = FALSE;
                    retLen = sizeof(STORAGE_DEVICE_DESCRIPTOR);
                }
            }
        }
        break;
    }
    default:
        status = STATUS_INVALID_DEVICE_REQUEST;
        break;
    }

    WdfRequestCompleteWithInformation(Request, status, retLen);
}

NTSTATUS
DriverEntry(
    IN PDRIVER_OBJECT DriverObject,
    IN PUNICODE_STRING RegistryPath
    )
{
    WDF_DRIVER_CONFIG config;
    NTSTATUS status;

    WDF_DRIVER_CONFIG_INIT(&config, SprdUfsEvtDeviceAdd);
    config.DriverPoolTag = SPRD_UFS_POOL_TAG;

    status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES, &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status)) {
        KdPrint(("[UFS] WdfDriverCreate failed %x\n", status));
    }

    return status;
}