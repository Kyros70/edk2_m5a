/*
 * SprdUfs.h - Unisoc UMS9230 UFS host controller, Storport miniport (ACPI\SPRD8000)
 *
 * Structure (Virtual Storport on ACPIBus 0x11, boot start, PnpInterface keys)
 * follows Seuj09/edk2-sprd WindowsDrivers/sprdsdhc, which is verified on hardware.
 * The UFS transport code is the existing controller code from this driver.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#pragma once

#include <ntddk.h>
#include <storport.h>

#ifndef SCSIOP_TEST_UNIT_READY
#define SCSIOP_TEST_UNIT_READY          0x00
#define SCSIOP_INQUIRY                  0x12
#define SCSIOP_MODE_SENSE               0x1A
#define SCSIOP_START_STOP_UNIT          0x1B
#define SCSIOP_MEDIUM_REMOVAL           0x1E
#define SCSIOP_READ_CAPACITY            0x25
#define SCSIOP_READ                     0x28
#define SCSIOP_WRITE                    0x2A
#define SCSIOP_VERIFY                   0x2F
#define SCSIOP_SYNCHRONIZE_CACHE        0x35
#define SCSIOP_MODE_SENSE10             0x5A
#define SCSIOP_READ16                   0x88
#define SCSIOP_WRITE16                  0x8A
#define SCSIOP_VERIFY16                 0x8F
#define SCSIOP_SYNCHRONIZE_CACHE16      0x91
#define SCSIOP_READ_CAPACITY16          0x9E
#define SCSIOP_REPORT_LUNS              0xA0
#endif

#define SPRD_UFS_POOL_TAG       'SfUd'

#define UFS_BASE                0x20200000ULL
#define UFS_REG_SIZE            0x1000UL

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

#define HCS_DP                  (1UL << 0)
#define HCS_UTRLRDY             (1UL << 1)
#define HCS_UCRDY               (1UL << 3)

#define BOUNCE_BYTES            0x40000UL
#define UCD_OFFSET_RESP         32
#define UCD_OFFSET_PRDT         88

#define UPIU_TRANSACTION_CMD    0x01
#define UPIU_FLAG_READ          0x40
#define UPIU_FLAG_WRITE         0x20

#define SCSI_READ_10            0x28
#define SCSI_WRITE_10           0x2A
#define SCSI_READ_16            0x88
#define SCSI_WRITE_16           0x8A
#define SCSI_SYNC_CACHE_10      0x35
#define SCSI_SERVICE_ACTION_IN  0x9E
#define SAI_READ_CAPACITY_16    0x10

#define MAX_ALLOWED             16

typedef struct _SPRD_UFS_EXT {
    PUCHAR           Mmio;
    PUCHAR           TrlBase;
    PUCHAR           UcdBase;
    PUCHAR           BounceBase;
    PHYSICAL_ADDRESS TrlPa;
    PHYSICAL_ADDRESS UcdPa;
    PHYSICAL_ADDRESS BouncePa;
    KSPIN_LOCK       IoLock;
    BOOLEAN          Ready;
    ULONG            BlockSize;
    ULONGLONG        LastLba;
    ULONG            NumAllowed;
    ULONGLONG        AllowFirst[MAX_ALLOWED];
    ULONGLONG        AllowLast[MAX_ALLOWED];
} SPRD_UFS_EXT, *PSPRD_UFS_EXT;
