#pragma once

#include <ntddk.h>
#include <wdf.h>
#include <initguid.h>
#include <ntdddisk.h>
#include <ntddstor.h>

typedef SIZE_T UINTN;

#define SPRD_UFS_POOL_TAG 'SfUd'

#define UFS_BASE                0x20200000
#define UFS_REG_SIZE            0x1000

// UFS Host Controller Registers
#define HC_CAP                  0x00
#define HC_VER                  0x08
#define HC_IS                   0x20
#define HC_HCS                  0x30
#define HC_HCE                  0x34
#define HC_UTRLBA               0x50
#define HC_UTRLBAU              0x54
#define HC_UTRLDBR              0x58
#define HC_UTRLCLR              0x5C
#define HC_UTRLRSR              0x60

#define HCS_DP                  (1U << 0)
#define HCS_UTRLRDY             (1U << 1)
#define HCS_UCRDY               (1U << 3)

#define MAX_LUN                 8
#define BOUNCE_BYTES            0x40000       // 256KB bounce buffer
#define UCD_OFFSET_RESP         32
#define UCD_OFFSET_PRDT         88
#define TRD_SIZE                32

// UPIU Transaction Types
#define UPIU_TRANSACTION_NOP    0x00
#define UPIU_TRANSACTION_CMD    0x01
#define UPIU_TRANSACTION_RSP    0x21
#define UPIU_TRANSACTION_TASK   0x04
#define UPIU_TRANSACTION_TMF    0x05
#define UPIU_TRANSACTION_RDY    0x31

// UPIU Flags
#define UPIU_FLAG_READ          0x40
#define UPIU_FLAG_WRITE         0x20

// SCSI Commands
#define SCSI_TEST_UNIT_READY    0x00
#define SCSI_READ_10            0x28
#define SCSI_WRITE_10           0x2A
#define SCSI_READ_16            0x88
#define SCSI_WRITE_16           0x8A
#define SCSI_SYNC_CACHE_10      0x35
#define SCSI_SERVICE_ACTION_IN  0x9E
#define SAI_READ_CAPACITY_16    0x10

// SCSI Sense Keys
#define SENSE_KEY_NOT_READY     0x02
#define SENSE_KEY_ILLEGAL_REQ   0x05

typedef struct _UFS_LUN_CONTEXT {
    UCHAR Lun;
    UINT32 BlockSize;
    UINT64 LastLba;
    BOOLEAN MediaPresent;
    BOOLEAN ReadOnly;
    BOOLEAN GptLoaded;
    UINTN NumAllowed;
    UINT64 AllowFirst[8];
    UINT64 AllowLast[8];
} UFS_LUN_CONTEXT, *PUFS_LUN_CONTEXT;

typedef struct _DEVICE_CONTEXT {
    PUCHAR MmioBase;
    PUCHAR TrlBase;
    PUCHAR UcdBase;
    PUCHAR BounceBase;
    PHYSICAL_ADDRESS TrlPa;
    PHYSICAL_ADDRESS UcdPa;
    PHYSICAL_ADDRESS BouncePa;
    WDFTIMER WatchdogTimer;
    UFS_LUN_CONTEXT Luns[MAX_LUN];
    UINT32 ActiveLuns;
    WDFQUEUE IoQueue;
    WDFSPINLOCK SpinLock;
} DEVICE_CONTEXT, *PDEVICE_CONTEXT;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEVICE_CONTEXT, GetDeviceContext)

#define DEVICE_CONTEXT_SIGNATURE 'SfUd'

typedef struct _UFS_COMMAND {
    UCHAR Cdb[16];
    UCHAR CdbLen;
    UCHAR Lun;
    UCHAR Dir;            // 0=none, 1=write, 2=read
    PVOID Data;
    UINT32 DataLen;
    NTSTATUS Status;
    KEVENT Event;
    BOOLEAN Completed;
} UFS_COMMAND, *PUFS_COMMAND;

NTSTATUS SprdUfsInitializeController(PDEVICE_CONTEXT Context);
VOID SprdUfsCleanupController(PDEVICE_CONTEXT Context);
NTSTATUS SprdUfsSendCommand(PDEVICE_CONTEXT Context, PUFS_COMMAND Cmd);
NTSTATUS SprdUfsScsiTestUnitReady(PDEVICE_CONTEXT Context, UCHAR Lun);
NTSTATUS SprdUfsScsiReadCapacity16(PDEVICE_CONTEXT Context, UCHAR Lun, UINT64 *LastLba, UINT32 *BlockSize);
NTSTATUS SprdUfsScsiReadWrite(PDEVICE_CONTEXT Context, UCHAR Lun, UINT64 Lba, UINT32 BlockCount, PVOID Buffer, BOOLEAN IsWrite);
NTSTATUS SprdUfsScsiSyncCache(PDEVICE_CONTEXT Context, UCHAR Lun);
NTSTATUS SprdUfsLoadGpt(PDEVICE_CONTEXT Context, UCHAR Lun);
BOOLEAN SprdUfsRangeAllowed(PUFS_LUN_CONTEXT Lun, UINT64 FirstLba, UINT64 LastLba);
VOID SprdUfsWatchdogTimer(IN WDFTIMER Timer);

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD SprdUfsEvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE SprdUfsEvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE SprdUfsEvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY SprdUfsEvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT SprdUfsEvtD0Exit;
EVT_WDF_IO_QUEUE_IO_READ SprdUfsEvtIoRead;
EVT_WDF_IO_QUEUE_IO_WRITE SprdUfsEvtIoWrite;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL SprdUfsEvtIoDeviceControl;
