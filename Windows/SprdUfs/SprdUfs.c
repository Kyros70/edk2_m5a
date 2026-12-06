#include "SprdUfs.h"

static UINT32 ReadReg(PDEVICE_CONTEXT Ctx, UINT32 Offset)
{
    return READ_REGISTER_ULONG((PULONG)(Ctx->MmioBase + Offset));
}

static VOID WriteReg(PDEVICE_CONTEXT Ctx, UINT32 Offset, UINT32 Value)
{
    WRITE_REGISTER_ULONG((PULONG)(Ctx->MmioBase + Offset), Value);
}

static VOID WriteBackInvalidateRange(PVOID Base, SIZE_T Length)
{
    UNREFERENCED_PARAMETER(Base);
    UNREFERENCED_PARAMETER(Length);
    KeMemoryBarrier();
}

static VOID InvalidateRange(PVOID Base, SIZE_T Length)
{
    UNREFERENCED_PARAMETER(Base);
    UNREFERENCED_PARAMETER(Length);
    KeMemoryBarrier();
}

NTSTATUS SprdUfsInitializeController(PDEVICE_CONTEXT Ctx)
{
    UINT32 Cap, Hcs, Ver;
    UINTN Spin;
    PHYSICAL_ADDRESS LowAddr, HighAddr, Boundary;

    Cap = ReadReg(Ctx, HC_CAP);
    Ver = ReadReg(Ctx, HC_VER);
    Hcs = ReadReg(Ctx, HC_HCS);
    KdPrint(("[UFS] CAP %08x VER %08x HCE %x HCS %08x\n", Cap, Ver, ReadReg(Ctx, HC_HCE), Hcs));

    if ((ReadReg(Ctx, HC_HCE) & 1) == 0 || (Hcs & HCS_DP) == 0 || (Hcs & HCS_UCRDY) == 0) {
        KdPrint(("[UFS] Controller not live (HCE/DP/UCRDY), not touching it\n"));
        return STATUS_DEVICE_NOT_READY;
    }

    // Allocate TRD (1 page, 128-byte aligned for TRD + UCD)
    LowAddr.QuadPart = 0;
    HighAddr.QuadPart = 0xFFFFFFFF;
    Boundary.QuadPart = 0;
    Ctx->TrlBase = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(4096, LowAddr, HighAddr, Boundary, MmNonCached);
    if (Ctx->TrlBase == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    RtlZeroMemory(Ctx->TrlBase, 4096);
    Ctx->TrlPa = MmGetPhysicalAddress(Ctx->TrlBase);
    Ctx->UcdBase = Ctx->TrlBase + 1024; // 128-byte aligned
    Ctx->UcdPa.QuadPart = Ctx->TrlPa.QuadPart + 1024;

    // Allocate bounce buffer (256KB, below 4GB)
    Ctx->BounceBase = (PUCHAR)MmAllocateContiguousMemorySpecifyCache(BOUNCE_BYTES, LowAddr, HighAddr, Boundary, MmNonCached);
    if (Ctx->BounceBase == NULL) {
        MmFreeContiguousMemory(Ctx->TrlBase);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Ctx->BouncePa = MmGetPhysicalAddress(Ctx->BounceBase);

    // Stop the list, point at our TRD, start it
    WriteReg(Ctx, HC_UTRLRSR, 0);
    for (Spin = 0; Spin < 1000; Spin++) {
        if (ReadReg(Ctx, HC_UTRLDBR) == 0) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    if (ReadReg(Ctx, HC_UTRLDBR) != 0) {
        KdPrint(("[UFS] Doorbell stuck, giving up\n"));
        MmFreeContiguousMemory(Ctx->BounceBase);
        MmFreeContiguousMemory(Ctx->TrlBase);
        return STATUS_IO_DEVICE_ERROR;
    }

    WriteReg(Ctx, HC_UTRLBA, (UINT32)Ctx->TrlPa.QuadPart);
    WriteReg(Ctx, HC_UTRLBAU, (UINT32)(Ctx->TrlPa.QuadPart >> 32));
    WriteReg(Ctx, HC_UTRLRSR, 1);
    KdPrint(("[UFS] List armed, HCS %08x\n", ReadReg(Ctx, HC_HCS)));

    return STATUS_SUCCESS;
}

VOID SprdUfsCleanupController(PDEVICE_CONTEXT Ctx)
{
    if (Ctx->BounceBase) {
        MmFreeContiguousMemory(Ctx->BounceBase);
        Ctx->BounceBase = NULL;
    }
    if (Ctx->TrlBase) {
        MmFreeContiguousMemory(Ctx->TrlBase);
        Ctx->TrlBase = NULL;
        Ctx->UcdBase = NULL;
    }
}

NTSTATUS SprdUfsSendCommand(PDEVICE_CONTEXT Ctx, PUFS_COMMAND Cmd)
{
    PUCHAR U = Ctx->UcdBase;
    PUCHAR Bounce = Ctx->BounceBase;
    PULONG T = (PULONG)Ctx->TrlBase;
    PULONG P;
    ULONG Bus;
    UINTN Spin;
    UINT32 Ocs;
    UCHAR Status;
    UINT8 Dir = Cmd->Dir;

    RtlZeroMemory(U, UCD_OFFSET_PRDT + 16);

    if (Dir == 1 && Cmd->Data != NULL && Cmd->DataLen != 0) {
        RtlCopyMemory(Bounce, Cmd->Data, Cmd->DataLen);
    }

    // Command UPIU
    U[0] = UPIU_TRANSACTION_CMD;
    U[1] = (Dir == 2) ? UPIU_FLAG_READ : ((Dir == 1) ? UPIU_FLAG_WRITE : 0);
    U[2] = Cmd->Lun;
    U[3] = 0; // Task tag
    U[12] = (UCHAR)(Cmd->DataLen >> 24);
    U[13] = (UCHAR)(Cmd->DataLen >> 16);
    U[14] = (UCHAR)(Cmd->DataLen >> 8);
    U[15] = (UCHAR)Cmd->DataLen;
    RtlCopyMemory(U + 16, Cmd->Cdb, Cmd->CdbLen);

    // PRDT (single entry)
    if (Cmd->DataLen != 0) {
        P = (PULONG)(U + UCD_OFFSET_PRDT);
        Bus = (ULONG)(ULONG_PTR)Ctx->BouncePa.QuadPart;
        P[0] = Bus & ~3U;
        P[1] = 0;
        P[2] = 0;
        P[3] = Cmd->DataLen - 1;
    }

    // Transfer Request Descriptor
    Bus = (ULONG)(ULONG_PTR)Ctx->UcdPa.QuadPart;
    T[0] = (1U << 28) | ((ULONG)Dir << 25); // Ct=1 (UFS storage), Dd
    T[1] = 0;
    T[2] = 0x0F; // OCS init
    T[3] = 0;
    T[4] = Bus & ~0x7FU;
    T[5] = 0;
    T[6] = (56 / 4) | ((UCD_OFFSET_RESP / 4) << 16);
    T[7] = (Cmd->DataLen ? 1U : 0U) | ((UCD_OFFSET_PRDT / 4) << 16);

    // Cache maintenance
    KeMemoryBarrier();
    if (Cmd->DataLen != 0) {
        KeMemoryBarrier();
    }

    // Ring doorbell
    WriteReg(Ctx, HC_IS, ReadReg(Ctx, HC_IS)); // Clear interrupts
    WriteReg(Ctx, HC_UTRLDBR, 1);

    // Wait for completion
    for (Spin = 0; Spin < 50000; Spin++) {
        if ((ReadReg(Ctx, HC_UTRLDBR) & 1) == 0) {
            break;
        }
        KeStallExecutionProcessor(100);
    }
    if (Spin == 50000) {
        KdPrint(("[UFS] Timeout lun %d op %02x\n", Cmd->Lun, Cmd->Cdb[0]));
        WriteReg(Ctx, HC_UTRLCLR, ~1U); // Clear slot 0
        return STATUS_TIMEOUT;
    }
    WriteReg(Ctx, HC_IS, ReadReg(Ctx, HC_IS)); // Clear interrupts

    // Invalidate cache for result
    KeMemoryBarrier();

    Ocs = T[2] & 0xFF;
    if (Ocs != 0) {
        KdPrint(("[UFS] OCS %x lun %d op %02x\n", Ocs, Cmd->Lun, Cmd->Cdb[0]));
        return STATUS_IO_DEVICE_ERROR;
    }

    Status = U[UCD_OFFSET_RESP + 7];
    if (Status != 0) {
        UCHAR SenseKey = U[UCD_OFFSET_RESP + 32 + 2 + 2] & 0x0F;
        UCHAR Asc = U[UCD_OFFSET_RESP + 32 + 2 + 12];
        UCHAR Ascq = U[UCD_OFFSET_RESP + 32 + 2 + 13];
        KdPrint(("[UFS] Status %02x Sense %02x/%02x/%02x lun %d op %02x\n", Status, SenseKey, Asc, Ascq, Cmd->Lun, Cmd->Cdb[0]));
        if (Status == SENSE_KEY_NOT_READY) {
            return STATUS_DEVICE_NOT_READY;
        }
        return STATUS_IO_DEVICE_ERROR;
    }

    if (Cmd->DataLen != 0 && Dir == 2) {
        KeMemoryBarrier();
        RtlCopyMemory(Cmd->Data, Bounce, Cmd->DataLen);
    }

    return STATUS_SUCCESS;
}

NTSTATUS SprdUfsScsi(PDEVICE_CONTEXT Ctx, UCHAR Lun, UCHAR *Cdb, UCHAR CdbLen, UCHAR Dir, PVOID Data, UINT32 DataLen)
{
    UFS_COMMAND Cmd;
    NTSTATUS Status;
    UINTN Try;

    for (Try = 0; Try < 6; Try++) {
        RtlZeroMemory(&Cmd, sizeof(Cmd));
        Cmd.Lun = Lun;
        Cmd.Dir = Dir;
        Cmd.Data = Data;
        Cmd.DataLen = DataLen;
        RtlCopyMemory(Cmd.Cdb, Cdb, CdbLen);
        Cmd.CdbLen = CdbLen;
        KeInitializeEvent(&Cmd.Event, NotificationEvent, FALSE);

        Status = SprdUfsSendCommand(Ctx, &Cmd);
        if (Status != STATUS_DEVICE_NOT_READY) {
            return Status;
        }

        // Check sense key for illegal request
        // Note: Sense data would need to be extracted from UCD response
        // For now, just retry on NOT_READY
        KeStallExecutionProcessor(20000); // 20ms
    }
    return STATUS_DEVICE_NOT_READY;
}

NTSTATUS SprdUfsScsiTestUnitReady(PDEVICE_CONTEXT Ctx, UCHAR Lun)
{
    UCHAR Cdb[16] = { SCSI_TEST_UNIT_READY };
    return SprdUfsScsi(Ctx, Lun, Cdb, 6, 0, NULL, 0);
}

NTSTATUS SprdUfsScsiReadCapacity16(PDEVICE_CONTEXT Ctx, UCHAR Lun, UINT64 *LastLba, UINT32 *BlockSize)
{
    UCHAR Cdb[16] = { 0 };
    UCHAR Data[32];
    NTSTATUS Status;

    Cdb[0] = SCSI_SERVICE_ACTION_IN;
    Cdb[1] = SAI_READ_CAPACITY_16;
    Cdb[13] = 32;

    Status = SprdUfsScsi(Ctx, Lun, Cdb, 16, 2, Data, 32);
    if (!NT_SUCCESS(Status)) {
        return Status;
    }

    *LastLba = ((UINT64)_byteswap_ulong(*(PUINT32)Data) << 32) | _byteswap_ulong(*(PUINT32)(Data + 4));
    *BlockSize = _byteswap_ulong(*(PUINT32)(Data + 8));
    return STATUS_SUCCESS;
}

NTSTATUS SprdUfsScsiReadWrite(PDEVICE_CONTEXT Ctx, UCHAR Lun, UINT64 Lba, UINT32 BlockCount, PVOID Buffer, BOOLEAN IsWrite)
{
    UCHAR Cdb[16] = { 0 };
    UINT8 Dir = IsWrite ? 1 : 2;
    UINT32 DataLen = BlockCount * Ctx->Luns[Lun].BlockSize;
    NTSTATUS Status;

    // Try READ/WRITE(10) first
    if (Lba <= 0xFFFFFFFFULL && BlockCount <= 0xFFFF) {
        Cdb[0] = IsWrite ? SCSI_WRITE_10 : SCSI_READ_10;
        Cdb[2] = (UCHAR)(Lba >> 24);
        Cdb[3] = (UCHAR)(Lba >> 16);
        Cdb[4] = (UCHAR)(Lba >> 8);
        Cdb[5] = (UCHAR)Lba;
        Cdb[7] = (UCHAR)(BlockCount >> 8);
        Cdb[8] = (UCHAR)BlockCount;
        Status = SprdUfsScsi(Ctx, Lun, Cdb, 10, Dir, Buffer, DataLen);
        if (NT_SUCCESS(Status)) {
            return Status;
        }
    }

    // Fallback to READ/WRITE(16)
    Cdb[0] = IsWrite ? SCSI_WRITE_16 : SCSI_READ_16;
    Cdb[2] = (UCHAR)(Lba >> 56);
    Cdb[3] = (UCHAR)(Lba >> 48);
    Cdb[4] = (UCHAR)(Lba >> 40);
    Cdb[5] = (UCHAR)(Lba >> 32);
    Cdb[6] = (UCHAR)(Lba >> 24);
    Cdb[7] = (UCHAR)(Lba >> 16);
    Cdb[8] = (UCHAR)(Lba >> 8);
    Cdb[9] = (UCHAR)Lba;
    Cdb[10] = (UCHAR)(BlockCount >> 24);
    Cdb[11] = (UCHAR)(BlockCount >> 16);
    Cdb[12] = (UCHAR)(BlockCount >> 8);
    Cdb[13] = (UCHAR)BlockCount;
    return SprdUfsScsi(Ctx, Lun, Cdb, 16, Dir, Buffer, DataLen);
}

NTSTATUS SprdUfsScsiSyncCache(PDEVICE_CONTEXT Ctx, UCHAR Lun)
{
    UCHAR Cdb[16] = { SCSI_SYNC_CACHE_10 };
    return SprdUfsScsi(Ctx, Lun, Cdb, 10, 0, NULL, 0);
}

BOOLEAN SprdUfsRangeAllowed(PUFS_LUN_CONTEXT Lun, UINT64 FirstLba, UINT64 LastLba)
{
    UINTN i;
    for (i = 0; i < Lun->NumAllowed; i++) {
        if (FirstLba >= Lun->AllowFirst[i] && LastLba <= Lun->AllowLast[i]) {
            return TRUE;
        }
    }
    return FALSE;
}

NTSTATUS SprdUfsLoadGpt(PDEVICE_CONTEXT Ctx, UCHAR Lun)
{
    PUFS_LUN_CONTEXT L = &Ctx->Luns[Lun];
    PUCHAR Header;
    PUCHAR Entries;
    UINT64 EntryLba;
    UINT32 NumEntries, EntrySize;
    UINTN Bytes, i;
    NTSTATUS Status;

    if (L->GptLoaded) {
        return STATUS_SUCCESS;
    }
    L->GptLoaded = TRUE;

    Header = ExAllocatePoolWithTag(NonPagedPoolNx, L->BlockSize, SPRD_UFS_POOL_TAG);
    if (Header == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = SprdUfsScsiReadWrite(Ctx, Lun, 1, 1, Header, FALSE);
    if (!NT_SUCCESS(Status) || RtlCompareMemory(Header, "EFI PART", 8) != 8) {
        ExFreePoolWithTag(Header, SPRD_UFS_POOL_TAG);
        return STATUS_UNSUCCESSFUL;
    }

    EntryLba = *(PUINT64)(Header + 72);
    NumEntries = *(PUINT32)(Header + 80);
    EntrySize = *(PUINT32)(Header + 84);
    ExFreePoolWithTag(Header, SPRD_UFS_POOL_TAG);

    if (EntrySize < 128 || EntrySize > 512 || NumEntries == 0 || NumEntries > 256) {
        return STATUS_UNSUCCESSFUL;
    }

    Bytes = ((NumEntries * EntrySize + L->BlockSize - 1) / L->BlockSize) * L->BlockSize;
    Entries = ExAllocatePoolWithTag(NonPagedPoolNx, Bytes, SPRD_UFS_POOL_TAG);
    if (Entries == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    Status = SprdUfsScsiReadWrite(Ctx, Lun, EntryLba, Bytes / L->BlockSize, Entries, FALSE);
    if (NT_SUCCESS(Status)) {
        for (i = 0; i < NumEntries && L->NumAllowed < 8; i++) {
            PUCHAR P = Entries + i * EntrySize;
            PWCHAR Name = (PWCHAR)(P + 56);

            if (*(PUINT64)P == 0 && *(PUINT64)(P + 8) == 0) {
                continue;
            }

            // Check if partition name starts with "win" (case insensitive)
            if (Name[0] && (Name[0] | 0x20) == L'w' &&
                Name[1] && (Name[1] | 0x20) == L'i' &&
                Name[2] && (Name[2] | 0x20) == L'n') {
                L->AllowFirst[L->NumAllowed] = *(PUINT64)(P + 32);
                L->AllowLast[L->NumAllowed] = *(PUINT64)(P + 40);
                L->NumAllowed++;
                KdPrint(("[UFS] LUN %d: allowed partition \"%ws\" LBA %llu-%llu\n", Lun, Name, L->AllowFirst[L->NumAllowed-1], L->AllowLast[L->NumAllowed-1]));
            }
        }
    }
    ExFreePoolWithTag(Entries, SPRD_UFS_POOL_TAG);
    return Status;
}

VOID SprdUfsWatchdogTimer(IN WDFTIMER Timer)
{
    PDEVICE_CONTEXT Ctx = GetDeviceContext(WdfTimerGetParentObject(Timer));
    UCHAR Lun;

    UNREFERENCED_PARAMETER(Timer);
    // Periodic check: re-verify controller is still alive
    for (Lun = 0; Lun < MAX_LUN; Lun++) {
        if (Ctx->Luns[Lun].MediaPresent) {
            // Could add a TEST UNIT READY here if needed
        }
    }
}
