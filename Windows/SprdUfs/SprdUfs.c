/*
 * SprdUfs.c - Unisoc UMS9230 UFS host controller, Storport miniport (ACPI\SPRD8000)
 *
 * Miniport structure (Virtual Storport on ACPIBus 0x11 with a Physical Storport
 * fallback, AddDevice wrapper, SRB handling) follows Seuj09/edk2-sprd
 * WindowsDrivers/sprdsdhc, verified on hardware by Seuj09.
 * The controller is NOT reset: UEFI leaves it live, we only re-arm the
 * transfer request list in our own memory.  Writes are only allowed inside
 * GPT partitions whose name starts with "win", like the UEFI driver.
 *
 * SPDX-License-Identifier: GPL-2.0-only
 */
#include "SprdUfs.h"

static VOID DiagWrite(PCWSTR ValueName, ULONG Value)
{
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    (VOID)RtlCreateRegistryKey(RTL_REGISTRY_SERVICES, L"SprdUfs\\Diag");
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_SERVICES, L"SprdUfs\\Diag", ValueName, REG_DWORD, &Value, sizeof(Value));
}

/*
 * Uncached (MmNonCached) memory is Device memory on ARM64: memcpy/memset can use unaligned or
 * wide stores there and fault with STATUS_DATATYPE_MISALIGNMENT (0x80000002). DMA memory is
 * therefore MmWriteCombined (Normal non-cacheable), and these byte loops stay as a second guard.
 * Everything that touches it goes through these byte loops; volatile stops the
 * compiler from turning them back into memcpy/memset calls.
 */
static VOID SprdZeroMemory(PVOID Ptr, ULONG Len)
{
    volatile UCHAR *P = (volatile UCHAR *)Ptr;
    while (Len--) *P++ = 0;
}

static VOID DevCopyTo(PVOID Dst, const UCHAR *Src, ULONG Len)
{
    volatile UCHAR *D = (volatile UCHAR *)Dst;
    while (Len--) *D++ = *Src++;
}

static VOID DevCopyFrom(PUCHAR Dst, PVOID Src, ULONG Len)
{
    volatile UCHAR *S = (volatile UCHAR *)Src;
    while (Len--) *Dst++ = *S++;
}

static PVOID gDriverBase = NULL;
static volatile ULONG gFaultCode = 0;
static volatile ULONG gFaultOff = 0;

static LONG SprdFaultFilter(PEXCEPTION_POINTERS Info)
{
    gFaultCode = (ULONG)Info->ExceptionRecord->ExceptionCode;
    gFaultOff = (ULONG)((ULONG_PTR)Info->ExceptionRecord->ExceptionAddress - (ULONG_PTR)gDriverBase);
    return EXCEPTION_EXECUTE_HANDLER;
}

static ULONG ReadReg(PSPRD_UFS_EXT Dev, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Dev->Mmio + Off));
}

static VOID WriteReg(PSPRD_UFS_EXT Dev, ULONG Off, ULONG Val)
{
    WRITE_REGISTER_ULONG((PULONG)(Dev->Mmio + Off), Val);
}

static VOID FreeDma(PSPRD_UFS_EXT Dev)
{
    if (Dev->BounceBase) {
        MmFreeContiguousMemorySpecifyCache(Dev->BounceBase, BOUNCE_BYTES, MmWriteCombined);
        Dev->BounceBase = NULL;
    }
    if (Dev->TrlBase) {
        MmFreeContiguousMemorySpecifyCache(Dev->TrlBase, 4096, MmWriteCombined);
        Dev->TrlBase = NULL;
        Dev->UcdBase = NULL;
    }
}

static NTSTATUS UfsInit(PSPRD_UFS_EXT Dev)
{
    ULONG Hcs;
    ULONG Spin;
    PHYSICAL_ADDRESS Low, High, Boundary;

    Hcs = ReadReg(Dev, HC_HCS);
    DiagWrite(L"HCS", Hcs);
    DiagWrite(L"HCE", ReadReg(Dev, HC_HCE));
    if ((ReadReg(Dev, HC_HCE) & 1) == 0 || (Hcs & HCS_DP) == 0 || (Hcs & HCS_UCRDY) == 0) {
        return STATUS_DEVICE_NOT_READY;
    }

    Low.QuadPart = 0;
    High.QuadPart = 0xFFFFFFFFULL;
    Boundary.QuadPart = 0;
    Dev->TrlBase = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(4096, Low, High, Boundary, MmWriteCombined);
    if (Dev->TrlBase == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    SprdZeroMemory(Dev->TrlBase, 4096);
    Dev->TrlPa = MmGetPhysicalAddress(Dev->TrlBase);
    Dev->UcdBase = Dev->TrlBase + 1024;
    Dev->UcdPa.QuadPart = Dev->TrlPa.QuadPart + 1024;

    Dev->BounceBase = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(BOUNCE_BYTES, Low, High, Boundary, MmWriteCombined);
    if (Dev->BounceBase == NULL) {
        FreeDma(Dev);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Dev->BouncePa = MmGetPhysicalAddress(Dev->BounceBase);

    WriteReg(Dev, HC_UTRLRSR, 0);
    for (Spin = 0; Spin < 1000; Spin++) {
        if (ReadReg(Dev, HC_UTRLDBR) == 0) break;
        KeStallExecutionProcessor(100);
    }
    if (ReadReg(Dev, HC_UTRLDBR) != 0) {
        FreeDma(Dev);
        return STATUS_IO_DEVICE_ERROR;
    }

    WriteReg(Dev, HC_UTRLBA, (ULONG)Dev->TrlPa.QuadPart);
    WriteReg(Dev, HC_UTRLBAU, (ULONG)(Dev->TrlPa.QuadPart >> 32));
    WriteReg(Dev, HC_UTRLRSR, 1);
    DiagWrite(L"ListArmedHCS", ReadReg(Dev, HC_HCS));
    return STATUS_SUCCESS;
}

/* Dir: 0 none, 1 write, 2 read.  Polled, one command at a time (caller holds IoLock). */
static NTSTATUS UfsSendCommand(PSPRD_UFS_EXT Dev, UCHAR Lun, PUCHAR Cdb, UCHAR CdbLen, UCHAR Dir, PVOID Data, ULONG DataLen)
{
    volatile UCHAR *U = (volatile UCHAR *)Dev->UcdBase;
    volatile ULONG *T = (volatile ULONG *)Dev->TrlBase;
    volatile ULONG *P;
    ULONG Bus, Spin, Ocs, I;
    UCHAR St;

    if (DataLen > BOUNCE_BYTES) return STATUS_INVALID_PARAMETER;
    SprdZeroMemory(U, UCD_OFFSET_PRDT + 16);

    if (Dir == 1 && Data != NULL && DataLen != 0) {
        DevCopyTo(Dev->BounceBase, (const UCHAR *)Data, DataLen);
    }

    U[0] = UPIU_TRANSACTION_CMD;
    U[1] = (Dir == 2) ? UPIU_FLAG_READ : ((Dir == 1) ? UPIU_FLAG_WRITE : 0);
    U[2] = Lun;
    U[3] = 0;
    U[12] = (UCHAR)(DataLen >> 24);
    U[13] = (UCHAR)(DataLen >> 16);
    U[14] = (UCHAR)(DataLen >> 8);
    U[15] = (UCHAR)DataLen;
    for (I = 0; I < CdbLen && I < 16; I++) U[16 + I] = Cdb[I];

    if (DataLen != 0) {
        P = (volatile ULONG *)(U + UCD_OFFSET_PRDT);
        Bus = (ULONG)Dev->BouncePa.QuadPart;
        P[0] = Bus & ~3UL;
        P[1] = (ULONG)(Dev->BouncePa.QuadPart >> 32);
        P[2] = 0;
        P[3] = DataLen - 1;
    }

    Bus = (ULONG)Dev->UcdPa.QuadPart;
    T[0] = (1UL << 28) | ((ULONG)Dir << 25);
    T[1] = 0;
    T[2] = 0x0F;
    T[3] = 0;
    T[4] = Bus & ~0x7FUL;
    T[5] = (ULONG)(Dev->UcdPa.QuadPart >> 32);
    T[6] = (56 / 4) | ((UCD_OFFSET_RESP / 4) << 16);
    T[7] = (DataLen ? 1UL : 0UL) | ((UCD_OFFSET_PRDT / 4) << 16);

    KeMemoryBarrier();
    WriteReg(Dev, HC_IS, ReadReg(Dev, HC_IS));
    WriteReg(Dev, HC_UTRLDBR, 1);

    for (Spin = 0; Spin < 50000; Spin++) {
        if ((ReadReg(Dev, HC_UTRLDBR) & 1) == 0) break;
        KeStallExecutionProcessor(100);
    }
    if (Spin == 50000) {
        WriteReg(Dev, HC_UTRLCLR, ~1UL);
        return STATUS_TIMEOUT;
    }
    WriteReg(Dev, HC_IS, ReadReg(Dev, HC_IS));
    KeMemoryBarrier();

    Ocs = T[2] & 0xFF;
    if (Ocs != 0) return STATUS_IO_DEVICE_ERROR;

    St = U[UCD_OFFSET_RESP + 7];
    if (St != 0) {
        return (St == 0x02) ? STATUS_DEVICE_NOT_READY : STATUS_IO_DEVICE_ERROR;
    }

    if (DataLen != 0 && Dir == 2) {
        DevCopyFrom((PUCHAR)Data, Dev->BounceBase, DataLen);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS UfsScsi(PSPRD_UFS_EXT Dev, UCHAR Lun, PUCHAR Cdb, UCHAR CdbLen, UCHAR Dir, PVOID Data, ULONG DataLen)
{
    NTSTATUS Status = STATUS_DEVICE_NOT_READY;
    ULONG Try;
    for (Try = 0; Try < 6; Try++) {
        Status = UfsSendCommand(Dev, Lun, Cdb, CdbLen, Dir, Data, DataLen);
        if (Status != STATUS_DEVICE_NOT_READY) return Status;
        KeStallExecutionProcessor(20000);
    }
    return Status;
}

static NTSTATUS UfsReadWrite(PSPRD_UFS_EXT Dev, ULONGLONG Lba, ULONG Cnt, PVOID Buf, BOOLEAN IsWrite)
{
    UCHAR Cdb[16];
    UCHAR Dir = IsWrite ? 1 : 2;
    ULONG Len = Cnt * Dev->BlockSize;

    SprdZeroMemory(Cdb, sizeof(Cdb));
    if (Lba <= 0xFFFFFFFFULL && Cnt <= 0xFFFF) {
        Cdb[0] = IsWrite ? SCSI_WRITE_10 : SCSI_READ_10;
        Cdb[2] = (UCHAR)(Lba >> 24);
        Cdb[3] = (UCHAR)(Lba >> 16);
        Cdb[4] = (UCHAR)(Lba >> 8);
        Cdb[5] = (UCHAR)Lba;
        Cdb[7] = (UCHAR)(Cnt >> 8);
        Cdb[8] = (UCHAR)Cnt;
        return UfsScsi(Dev, 0, Cdb, 10, Dir, Buf, Len);
    }
    Cdb[0] = IsWrite ? SCSI_WRITE_16 : SCSI_READ_16;
    Cdb[2] = (UCHAR)(Lba >> 56);
    Cdb[3] = (UCHAR)(Lba >> 48);
    Cdb[4] = (UCHAR)(Lba >> 40);
    Cdb[5] = (UCHAR)(Lba >> 32);
    Cdb[6] = (UCHAR)(Lba >> 24);
    Cdb[7] = (UCHAR)(Lba >> 16);
    Cdb[8] = (UCHAR)(Lba >> 8);
    Cdb[9] = (UCHAR)Lba;
    Cdb[10] = (UCHAR)(Cnt >> 24);
    Cdb[11] = (UCHAR)(Cnt >> 16);
    Cdb[12] = (UCHAR)(Cnt >> 8);
    Cdb[13] = (UCHAR)Cnt;
    return UfsScsi(Dev, 0, Cdb, 16, Dir, Buf, Len);
}

static NTSTATUS UfsReadCapacity(PSPRD_UFS_EXT Dev)
{
    UCHAR Cdb[16];
    UCHAR D[32];
    NTSTATUS Status;

    SprdZeroMemory(Cdb, sizeof(Cdb));
    Cdb[0] = SCSI_SERVICE_ACTION_IN;
    Cdb[1] = SAI_READ_CAPACITY_16;
    Cdb[13] = 32;
    Status = UfsScsi(Dev, 0, Cdb, 16, 2, D, 32);
    if (!NT_SUCCESS(Status)) return Status;

    Dev->LastLba = ((ULONGLONG)_byteswap_ulong(*(PULONG)D) << 32) | _byteswap_ulong(*(PULONG)(D + 4));
    Dev->BlockSize = _byteswap_ulong(*(PULONG)(D + 8));
    if (Dev->BlockSize == 0 || Dev->BlockSize > 4096) return STATUS_IO_DEVICE_ERROR;
    return STATUS_SUCCESS;
}

static BOOLEAN RangeAllowed(PSPRD_UFS_EXT Dev, ULONGLONG First, ULONGLONG Last)
{
    ULONG I;
    for (I = 0; I < Dev->NumAllowed; I++) {
        if (First >= Dev->AllowFirst[I] && Last <= Dev->AllowLast[I]) return TRUE;
    }
    return FALSE;
}

static VOID LoadGpt(PSPRD_UFS_EXT Dev)
{
    PUCHAR Hdr, Ent;
    ULONGLONG EntLba;
    ULONG N, Sz, Bytes, I;

    Hdr = (PUCHAR)ExAllocatePoolWithTag(NonPagedPoolNx, Dev->BlockSize, SPRD_UFS_POOL_TAG);
    if (Hdr == NULL) return;
    if (!NT_SUCCESS(UfsReadWrite(Dev, 1, 1, Hdr, FALSE)) || RtlCompareMemory(Hdr, "EFI PART", 8) != 8) {
        ExFreePoolWithTag(Hdr, SPRD_UFS_POOL_TAG);
        return;
    }
    EntLba = *(PULONGLONG)(Hdr + 72);
    N = *(PULONG)(Hdr + 80);
    Sz = *(PULONG)(Hdr + 84);
    ExFreePoolWithTag(Hdr, SPRD_UFS_POOL_TAG);
    if (Sz < 128 || Sz > 512 || N == 0 || N > 256) return;

    Bytes = ((N * Sz + Dev->BlockSize - 1) / Dev->BlockSize) * Dev->BlockSize;
    if (Bytes > BOUNCE_BYTES) return;
    Ent = (PUCHAR)ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, SPRD_UFS_POOL_TAG);
    if (Ent == NULL) return;
    if (NT_SUCCESS(UfsReadWrite(Dev, EntLba, Bytes / Dev->BlockSize, Ent, FALSE))) {
        for (I = 0; I < N && Dev->NumAllowed < MAX_ALLOWED; I++) {
            PUCHAR P = Ent + I * Sz;
            PWCHAR Name = (PWCHAR)(P + 56);
            if (*(PULONGLONG)P == 0 && *(PULONGLONG)(P + 8) == 0) continue;
            if (Name[0] && (Name[0] | 0x20) == L'w' && Name[1] && (Name[1] | 0x20) == L'i' && Name[2] && (Name[2] | 0x20) == L'n') {
                Dev->AllowFirst[Dev->NumAllowed] = *(PULONGLONG)(P + 32);
                Dev->AllowLast[Dev->NumAllowed] = *(PULONGLONG)(P + 40);
                Dev->NumAllowed++;
            }
        }
    }
    ExFreePoolWithTag(Ent, SPRD_UFS_POOL_TAG);
    DiagWrite(L"AllowedParts", Dev->NumAllowed);
}

static UCHAR HandleInquiry(PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR Cdb = Srb->Cdb;
    PUCHAR Buf = (PUCHAR)Srb->DataBuffer;
    ULONG Len = Srb->DataTransferLength;

    if (Buf == NULL || Len == 0) return SRB_STATUS_DATA_OVERRUN;
    SprdZeroMemory(Buf, Len);

    if ((Cdb[1] & 0x01U) != 0) {
        UCHAR Page = Cdb[2];
        if (Page == 0x00U) {
            UCHAR P00[] = { 0x00, 0x00, 0x00, 0x03, 0x00, 0x80, 0x83 };
            ULONG Copy = (Len < sizeof(P00)) ? Len : sizeof(P00);
            StorPortMoveMemory(Buf, P00, Copy);
            Srb->DataTransferLength = Copy;
            return SRB_STATUS_SUCCESS;
        } else if (Page == 0x80U) {
            CHAR Ser[] = "M5AUFS0000001";
            UCHAR P80[4 + 13];
            ULONG Copy;
            P80[0] = 0x00; P80[1] = 0x80; P80[2] = 0x00; P80[3] = 13;
            StorPortMoveMemory(&P80[4], Ser, 13);
            Copy = (Len < sizeof(P80)) ? Len : sizeof(P80);
            StorPortMoveMemory(Buf, P80, Copy);
            Srb->DataTransferLength = Copy;
            return SRB_STATUS_SUCCESS;
        } else if (Page == 0x83U) {
            CHAR IdStr[] = "UNISOC  UMS9230-UFS-000";
            UCHAR P83[4 + 4 + 23];
            ULONG Copy;
            P83[0] = 0x00; P83[1] = 0x83; P83[2] = 0x00; P83[3] = 4 + 23;
            P83[4] = 0x02; P83[5] = 0x01; P83[6] = 0x00; P83[7] = 23;
            StorPortMoveMemory(&P83[8], IdStr, 23);
            Copy = (Len < sizeof(P83)) ? Len : sizeof(P83);
            StorPortMoveMemory(Buf, P83, Copy);
            Srb->DataTransferLength = Copy;
            return SRB_STATUS_SUCCESS;
        }
        return SRB_STATUS_INVALID_REQUEST;
    }

    if (Len < 36UL) return SRB_STATUS_DATA_OVERRUN;
    Buf[0] = 0x00;
    Buf[1] = 0x00;
    Buf[2] = 0x06;
    Buf[3] = 0x02;
    Buf[4] = 31;
    StorPortMoveMemory(&Buf[8], "UNISOC  ", 8);
    StorPortMoveMemory(&Buf[16], "UMS9230 UFS     ", 16);
    StorPortMoveMemory(&Buf[32], "1.0 ", 4);
    Srb->DataTransferLength = 36UL;
    return SRB_STATUS_SUCCESS;
}

static UCHAR DoTransfer(PSPRD_UFS_EXT Dev, ULONGLONG Lba, ULONG Cnt, PUCHAR Buf, ULONG Len, BOOLEAN IsWrite)
{
    if (Cnt == 0) return SRB_STATUS_SUCCESS;
    if (Buf == NULL || Len < Cnt * Dev->BlockSize) return SRB_STATUS_DATA_OVERRUN;
    if (Cnt * Dev->BlockSize > BOUNCE_BYTES) return SRB_STATUS_INVALID_REQUEST;
    if (Lba + Cnt - 1 > Dev->LastLba) return SRB_STATUS_ERROR;
    if (IsWrite && !RangeAllowed(Dev, Lba, Lba + Cnt - 1)) return SRB_STATUS_ERROR;
    return NT_SUCCESS(UfsReadWrite(Dev, Lba, Cnt, Buf, IsWrite)) ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR;
}

static UCHAR HandleScsiCmd(PSPRD_UFS_EXT Dev, PSCSI_REQUEST_BLOCK Srb)
{
    PUCHAR Cdb = Srb->Cdb;
    PUCHAR Buf = (PUCHAR)Srb->DataBuffer;
    ULONG Len = Srb->DataTransferLength;

    if (Srb->PathId != 0 || Srb->TargetId != 0 || Srb->Lun != 0) return SRB_STATUS_SELECTION_TIMEOUT;

    switch (Cdb[0]) {
        case SCSIOP_INQUIRY:
            return HandleInquiry(Srb);

        case SCSIOP_REPORT_LUNS:
            if (Buf == NULL || Len < 16UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[3] = 8;
            Srb->DataTransferLength = 16UL;
            return SRB_STATUS_SUCCESS;

        case SCSIOP_TEST_UNIT_READY:
        case SCSIOP_VERIFY:
        case SCSIOP_VERIFY16:
        case SCSIOP_START_STOP_UNIT:
        case SCSIOP_MEDIUM_REMOVAL:
            return Dev->Ready ? SRB_STATUS_SUCCESS : SRB_STATUS_ERROR;

        case SCSIOP_SYNCHRONIZE_CACHE:
        case SCSIOP_SYNCHRONIZE_CACHE16: {
            UCHAR C[16];
            SprdZeroMemory(C, sizeof(C));
            C[0] = SCSI_SYNC_CACHE_10;
            (VOID)UfsScsi(Dev, 0, C, 10, 0, NULL, 0);
            return SRB_STATUS_SUCCESS;
        }

        case SCSIOP_READ_CAPACITY: {
            ULONG Last = (Dev->LastLba > 0xFFFFFFFEULL) ? 0xFFFFFFFFUL : (ULONG)Dev->LastLba;
            if (Buf == NULL || Len < 8UL) return SRB_STATUS_DATA_OVERRUN;
            Buf[0] = (UCHAR)(Last >> 24); Buf[1] = (UCHAR)(Last >> 16); Buf[2] = (UCHAR)(Last >> 8); Buf[3] = (UCHAR)Last;
            Buf[4] = (UCHAR)(Dev->BlockSize >> 24); Buf[5] = (UCHAR)(Dev->BlockSize >> 16);
            Buf[6] = (UCHAR)(Dev->BlockSize >> 8); Buf[7] = (UCHAR)Dev->BlockSize;
            Srb->DataTransferLength = 8UL;
            return SRB_STATUS_SUCCESS;
        }

        case SCSIOP_READ_CAPACITY16: {
            ULONGLONG Last = Dev->LastLba;
            if (Buf == NULL || Len < 12UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[0] = (UCHAR)(Last >> 56); Buf[1] = (UCHAR)(Last >> 48); Buf[2] = (UCHAR)(Last >> 40); Buf[3] = (UCHAR)(Last >> 32);
            Buf[4] = (UCHAR)(Last >> 24); Buf[5] = (UCHAR)(Last >> 16); Buf[6] = (UCHAR)(Last >> 8); Buf[7] = (UCHAR)Last;
            Buf[8] = (UCHAR)(Dev->BlockSize >> 24); Buf[9] = (UCHAR)(Dev->BlockSize >> 16);
            Buf[10] = (UCHAR)(Dev->BlockSize >> 8); Buf[11] = (UCHAR)Dev->BlockSize;
            Srb->DataTransferLength = (Len < 32UL) ? Len : 32UL;
            return SRB_STATUS_SUCCESS;
        }

        case SCSIOP_MODE_SENSE:
            if (Buf == NULL || Len < 4UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[0] = 3;
            Srb->DataTransferLength = 4UL;
            return SRB_STATUS_SUCCESS;

        case SCSIOP_MODE_SENSE10:
            if (Buf == NULL || Len < 8UL) return SRB_STATUS_DATA_OVERRUN;
            SprdZeroMemory(Buf, Len);
            Buf[1] = 6;
            Srb->DataTransferLength = 8UL;
            return SRB_STATUS_SUCCESS;

        case SCSIOP_READ:
        case SCSIOP_WRITE: {
            ULONGLONG Lba = ((ULONG)Cdb[2] << 24) | ((ULONG)Cdb[3] << 16) | ((ULONG)Cdb[4] << 8) | (ULONG)Cdb[5];
            ULONG Cnt = ((ULONG)Cdb[7] << 8) | (ULONG)Cdb[8];
            return DoTransfer(Dev, Lba, Cnt, Buf, Len, Cdb[0] == SCSIOP_WRITE);
        }

        case SCSIOP_READ16:
        case SCSIOP_WRITE16: {
            ULONGLONG Lba = ((ULONGLONG)Cdb[2] << 56) | ((ULONGLONG)Cdb[3] << 48) | ((ULONGLONG)Cdb[4] << 40) | ((ULONGLONG)Cdb[5] << 32) |
                            ((ULONGLONG)Cdb[6] << 24) | ((ULONGLONG)Cdb[7] << 16) | ((ULONGLONG)Cdb[8] << 8) | (ULONGLONG)Cdb[9];
            ULONG Cnt = ((ULONG)Cdb[10] << 24) | ((ULONG)Cdb[11] << 16) | ((ULONG)Cdb[12] << 8) | (ULONG)Cdb[13];
            return DoTransfer(Dev, Lba, Cnt, Buf, Len, Cdb[0] == SCSIOP_WRITE16);
        }

        default:
            return SRB_STATUS_INVALID_REQUEST;
    }
}

static PDRIVER_ADD_DEVICE gStorPortAddDevice = NULL;

static NTSTATUS SprdAddDeviceWrapper(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT Pdo)
{
    INTERFACE_TYPE BusType = InterfaceTypeUndefined;
    ULONG RetLen = 0;
    NTSTATUS Status;

    if (NT_SUCCESS(IoGetDeviceProperty(Pdo, DevicePropertyLegacyBusType, sizeof(BusType), &BusType, &RetLen))) {
        DiagWrite(L"PdoBusType", (ULONG)BusType);
    } else {
        DiagWrite(L"PdoBusType", 0xFFFFFFFFUL);
    }
    Status = gStorPortAddDevice(DriverObject, Pdo);
    DiagWrite(L"AddStatus", (ULONG)Status);
    return Status;
}

static ULONG SprdBringUp(PSPRD_UFS_EXT Dev)
{
    NTSTATUS Status;
    UCHAR Tur[16];

    Status = UfsInit(Dev);
    DiagWrite(L"InitStatus", (ULONG)Status);
    if (!NT_SUCCESS(Status)) return SP_RETURN_ERROR;
    DiagWrite(L"Stage", 5);

    SprdZeroMemory(Tur, sizeof(Tur));
    Status = UfsScsi(Dev, 0, Tur, 6, 0, NULL, 0);
    DiagWrite(L"TurStatus", (ULONG)Status);
    DiagWrite(L"Stage", 6);

    Status = UfsReadCapacity(Dev);
    DiagWrite(L"CapStatus", (ULONG)Status);
    if (!NT_SUCCESS(Status)) return SP_RETURN_ERROR;
    DiagWrite(L"Stage", 7);
    DiagWrite(L"BlockSize", Dev->BlockSize);
    DiagWrite(L"LastLbaLo", (ULONG)Dev->LastLba);
    DiagWrite(L"LastLbaHi", (ULONG)(Dev->LastLba >> 32));

    Dev->Ready = TRUE;
    LoadGpt(Dev);
    DiagWrite(L"Stage", 8);
    DiagWrite(L"FoundRet", 1);
    return SP_RETURN_FOUND;
}

static ULONG SprdFindAdapterCommon(PVOID DeviceExtension, PPORT_CONFIGURATION_INFORMATION ConfigInfo, PBOOLEAN Again, BOOLEAN IsVirtual)
{
    PSPRD_UFS_EXT Dev = (PSPRD_UFS_EXT)DeviceExtension;
    PHYSICAL_ADDRESS Pa;
    NTSTATUS Status;

    if (Again != NULL) *Again = FALSE;
    SprdZeroMemory(Dev, sizeof(*Dev));
    KeInitializeSpinLock(&Dev->IoLock);
    DiagWrite(L"Stage", 2);
    DiagWrite(L"IsVirtual", IsVirtual ? 1UL : 0UL);

    ConfigInfo->VirtualDevice = IsVirtual;
    ConfigInfo->MaximumTransferLength = BOUNCE_BYTES;
    ConfigInfo->NumberOfPhysicalBreaks = 64;
    ConfigInfo->NumberOfBuses = 1;
    ConfigInfo->MaximumNumberOfTargets = 1;
    ConfigInfo->MaximumNumberOfLogicalUnits = 1;
    ConfigInfo->InitiatorBusId[0] = (CCHAR)0xFF;
    ConfigInfo->ScatterGather = TRUE;
    ConfigInfo->Master = TRUE;
    ConfigInfo->CachesData = FALSE;
    ConfigInfo->Dma32BitAddresses = TRUE;
    ConfigInfo->Dma64BitAddresses = SCSI_DMA64_MINIPORT_FULL64BIT_SUPPORTED;
    ConfigInfo->MapBuffers = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    ConfigInfo->SynchronizationModel = StorSynchronizeFullDuplex;
    ConfigInfo->SrbType = SRB_TYPE_SCSI_REQUEST_BLOCK;
    ConfigInfo->WmiDataProvider = FALSE;
    ConfigInfo->MaxIOsPerLun = 1;
    ConfigInfo->MaxNumberOfIO = 1;

    Pa.QuadPart = (LONGLONG)UFS_BASE;
    Dev->Mmio = (PUCHAR)MmMapIoSpaceEx(Pa, UFS_REG_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
    if (Dev->Mmio == NULL) {
        DiagWrite(L"Stage", 30);
        return SP_RETURN_ERROR;
    }
    DiagWrite(L"Stage", 3);

    {
        ULONG Result = SP_RETURN_ERROR;
        __try {
            Result = SprdBringUp(Dev);
        } __except (SprdFaultFilter(GetExceptionInformation())) {
            Result = SP_RETURN_ERROR;
        }
        if (gFaultCode != 0) {
            DiagWrite(L"FaultCode", gFaultCode);
            DiagWrite(L"FaultOffset", gFaultOff);
        }
        return Result;
    }
}

static ULONG SprdHwFindAdapterVirt(PVOID DeviceExtension, PVOID HwContext, PVOID BusInformation, PVOID LowerDevice, PCHAR ArgumentString, PPORT_CONFIGURATION_INFORMATION ConfigInfo, PBOOLEAN Again)
{
    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(LowerDevice);
    UNREFERENCED_PARAMETER(ArgumentString);
    return SprdFindAdapterCommon(DeviceExtension, ConfigInfo, Again, TRUE);
}

static ULONG SprdHwFindAdapterPhys(PVOID DeviceExtension, PVOID HwContext, PVOID BusInformation, PCHAR ArgumentString, PPORT_CONFIGURATION_INFORMATION ConfigInfo, PBOOLEAN Again)
{
    UNREFERENCED_PARAMETER(HwContext);
    UNREFERENCED_PARAMETER(BusInformation);
    UNREFERENCED_PARAMETER(ArgumentString);
    return SprdFindAdapterCommon(DeviceExtension, ConfigInfo, Again, FALSE);
}

static BOOLEAN SprdHwInterrupt(PVOID DeviceExtension)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
    return FALSE;
}

static BOOLEAN SprdHwInitialize(PVOID DeviceExtension)
{
    PSPRD_UFS_EXT Dev = (PSPRD_UFS_EXT)DeviceExtension;
    DiagWrite(L"Stage", 9);
    return Dev->Ready;
}

static BOOLEAN SprdHwStartIo(PVOID DeviceExtension, PSCSI_REQUEST_BLOCK Srb)
{
    PSPRD_UFS_EXT Dev = (PSPRD_UFS_EXT)DeviceExtension;
    UCHAR SrbStatus;
    KIRQL OldIrql;

    KeAcquireSpinLock(&Dev->IoLock, &OldIrql);
    switch (Srb->Function) {
        case SRB_FUNCTION_EXECUTE_SCSI:
            __try {
                SrbStatus = HandleScsiCmd(Dev, Srb);
            } __except (SprdFaultFilter(GetExceptionInformation())) {
                SrbStatus = SRB_STATUS_ERROR;
            }
            break;
        case SRB_FUNCTION_FLUSH:
        case SRB_FUNCTION_SHUTDOWN:
        case SRB_FUNCTION_PNP:
        case SRB_FUNCTION_POWER:
        case SRB_FUNCTION_RESET_BUS:
        case SRB_FUNCTION_RESET_DEVICE:
        case SRB_FUNCTION_RESET_LOGICAL_UNIT:
        case SRB_FUNCTION_WMI:
            SrbStatus = SRB_STATUS_SUCCESS;
            break;
        default:
            SrbStatus = SRB_STATUS_INVALID_REQUEST;
            break;
    }
    KeReleaseSpinLock(&Dev->IoLock, OldIrql);

    Srb->SrbStatus = SrbStatus;
    StorPortNotification(RequestComplete, Dev, Srb);
    return TRUE;
}

static BOOLEAN SprdHwResetBus(PVOID DeviceExtension, ULONG PathId)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
    UNREFERENCED_PARAMETER(PathId);
    return TRUE;
}

static VOID SprdHwFreeAdapterResources(PVOID DeviceExtension)
{
    PSPRD_UFS_EXT Dev = (PSPRD_UFS_EXT)DeviceExtension;
    if (gFaultCode != 0) {
        DiagWrite(L"FaultCode", gFaultCode);
        DiagWrite(L"FaultOffset", gFaultOff);
    }
    FreeDma(Dev);
    if (Dev->Mmio != NULL) {
        MmUnmapIoSpace(Dev->Mmio, UFS_REG_SIZE);
        Dev->Mmio = NULL;
    }
}

static VOID SprdHwProcessServiceRequest(PVOID DeviceExtension, PVOID Irp)
{
    PIRP pIrp = (PIRP)Irp;
    pIrp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    pIrp->IoStatus.Information = 0;
    StorPortCompleteServiceIrp(DeviceExtension, Irp);
}

static VOID SprdHwCompleteServiceIrp(PVOID DeviceExtension)
{
    UNREFERENCED_PARAMETER(DeviceExtension);
}

static SCSI_ADAPTER_CONTROL_STATUS SprdHwAdapterControl(PVOID DeviceExtension, SCSI_ADAPTER_CONTROL_TYPE ControlType, PVOID Parameters)
{
    UNREFERENCED_PARAMETER(DeviceExtension);

    switch (ControlType) {
        case ScsiQuerySupportedControlTypes: {
            PSCSI_SUPPORTED_CONTROL_TYPE_LIST List = (PSCSI_SUPPORTED_CONTROL_TYPE_LIST)Parameters;
            if (List->MaxControlType > ScsiQuerySupportedControlTypes) List->SupportedTypeList[ScsiQuerySupportedControlTypes] = TRUE;
            if (List->MaxControlType > ScsiStopAdapter) List->SupportedTypeList[ScsiStopAdapter] = TRUE;
            if (List->MaxControlType > ScsiRestartAdapter) List->SupportedTypeList[ScsiRestartAdapter] = TRUE;
            return ScsiAdapterControlSuccess;
        }
        case ScsiStopAdapter:
        case ScsiRestartAdapter:
            return ScsiAdapterControlSuccess;
        default:
            return ScsiAdapterControlUnsuccessful;
    }
}

ULONG DriverEntry(PVOID DriverObject, PVOID RegistryPath)
{
    VIRTUAL_HW_INITIALIZATION_DATA VirtInit;
    HW_INITIALIZATION_DATA PhysInit;
    ULONG Status;
    PDRIVER_OBJECT DrvObj = (PDRIVER_OBJECT)DriverObject;

    gDriverBase = ((PDRIVER_OBJECT)DriverObject)->DriverStart;
    DiagWrite(L"Stage", 1);

    SprdZeroMemory(&VirtInit, sizeof(VirtInit));
    VirtInit.HwInitializationDataSize = (ULONG)sizeof(VIRTUAL_HW_INITIALIZATION_DATA);
    VirtInit.AdapterInterfaceType = (INTERFACE_TYPE)0x11;
    VirtInit.HwInitialize = SprdHwInitialize;
    VirtInit.HwStartIo = SprdHwStartIo;
    VirtInit.HwFindAdapter = SprdHwFindAdapterVirt;
    VirtInit.HwResetBus = SprdHwResetBus;
    VirtInit.HwAdapterControl = SprdHwAdapterControl;
    VirtInit.HwFreeAdapterResources = SprdHwFreeAdapterResources;
    VirtInit.HwProcessServiceRequest = SprdHwProcessServiceRequest;
    VirtInit.HwCompleteServiceIrp = SprdHwCompleteServiceIrp;
    VirtInit.DeviceExtensionSize = sizeof(SPRD_UFS_EXT);
    VirtInit.NumberOfAccessRanges = 0;
    VirtInit.MapBuffers = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
    VirtInit.TaggedQueuing = TRUE;
    VirtInit.AutoRequestSense = TRUE;
    VirtInit.MultipleRequestPerLu = TRUE;
    VirtInit.ReceiveEvent = FALSE;

    Status = StorPortInitialize(DriverObject, RegistryPath, (PHW_INITIALIZATION_DATA)&VirtInit, NULL);
    DiagWrite(L"VirtAcpiStatus", Status);

    if (Status != 0) {
        SprdZeroMemory(&PhysInit, sizeof(PhysInit));
        PhysInit.HwInitializationDataSize = (ULONG)sizeof(HW_INITIALIZATION_DATA);
        PhysInit.AdapterInterfaceType = (INTERFACE_TYPE)0x11;
        PhysInit.HwInitialize = SprdHwInitialize;
        PhysInit.HwStartIo = SprdHwStartIo;
        PhysInit.HwInterrupt = SprdHwInterrupt;
        PhysInit.HwFindAdapter = SprdHwFindAdapterPhys;
        PhysInit.HwResetBus = SprdHwResetBus;
        PhysInit.HwAdapterControl = SprdHwAdapterControl;
        PhysInit.DeviceExtensionSize = sizeof(SPRD_UFS_EXT);
        PhysInit.NumberOfAccessRanges = 1;
        PhysInit.MapBuffers = STOR_MAP_ALL_BUFFERS_INCLUDING_READ_WRITE;
        PhysInit.TaggedQueuing = TRUE;
        PhysInit.AutoRequestSense = TRUE;
        PhysInit.MultipleRequestPerLu = TRUE;
        PhysInit.NeedPhysicalAddresses = FALSE;
        Status = StorPortInitialize(DriverObject, RegistryPath, &PhysInit, NULL);
        DiagWrite(L"PhysAcpiStatus", Status);
    }

    if (Status == 0 && DrvObj->DriverExtension->AddDevice != NULL) {
        gStorPortAddDevice = DrvObj->DriverExtension->AddDevice;
        DrvObj->DriverExtension->AddDevice = SprdAddDeviceWrapper;
    }
    return Status;
}
