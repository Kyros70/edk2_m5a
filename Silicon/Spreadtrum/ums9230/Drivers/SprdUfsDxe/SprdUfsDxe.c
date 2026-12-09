/** @file
  SprdUfsDxe.c

  Minimal READ-ONLY UFS driver for the UMS9230 (FreeYond M5A).

  It does NOT reset or re-initialise the host controller or the link.
  It attaches to the controller exactly as the previous boot stage left it
  (HCE=1, link up), programs its own UTP transfer request list, and issues
  SCSI READ commands. Writes are only allowed inside GPT partitions whose name starts with "win" and the "misc" partition.
  no query/attribute/flag write is ever sent, so nothing on the UFS can be
  modified from UEFI.

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define UFS_BASE            0x20200000

#define HC_CAP              0x00
#define HC_VER              0x08
#define HC_IS               0x20
#define HC_HCS              0x30
#define HC_HCE              0x34
#define HC_UTRLBA           0x50
#define HC_UTRLBAU          0x54
#define HC_UTRLDBR          0x58
#define HC_UTRLCLR          0x5C
#define HC_UTRLRSR          0x60

#define HCS_DP              BIT0
#define HCS_UTRLRDY         BIT1
#define HCS_UCRDY           BIT3

#define MAX_LUN             8
#define BOUNCE_BYTES        0x40000
#define UCD_OFFSET_RESP     32
#define UCD_OFFSET_PRDT     88      // 32 cmd + 56 resp (8-byte rounded)
#define TRD_SIZE            32

typedef struct {
  UINTN                 Signature;
  EFI_BLOCK_IO_PROTOCOL BlockIo;
  EFI_BLOCK_IO_MEDIA    Media;
  UINT8                 Lun;
  UINT32                Bs;
  BOOLEAN               GptLoaded;
  UINTN                 NumAllowed;
  UINT64                AllowFirst[8];
  UINT64                AllowLast[8];
} UFS_LUN;

#define UFS_LUN_SIG   SIGNATURE_32 ('U', 'F', 'S', 'L')

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  UINT8                     Lun;
  EFI_DEVICE_PATH_PROTOCOL  End;
} SPRD_UFS_DP;
#pragma pack()

STATIC UINT32  *mTrl;          // one TRD (32 bytes), 1 KiB aligned
STATIC UINT8   *mUcd;          // command descriptor, 128 B aligned
STATIC UINT8   *mBounce;
STATIC UINT8   mSense[3];
STATIC UINT32  mWoke;

STATIC UINT32 Rd (UINT32 O) { return MmioRead32 (UFS_BASE + O); }
STATIC VOID   Wr (UINT32 O, UINT32 V) { MmioWrite32 (UFS_BASE + O, V); }

STATIC
EFI_STATUS
UfsExec (
  IN  UINT8   Lun,
  IN  UINT8   *Cdb,
  IN  UINTN   CdbLen,
  IN  UINT8   Dir,        // 0 none, 2 device-to-host
  OUT VOID    *Data,
  IN  UINT32  DataLen
  )
{
  UINT32  *T;
  UINT8   *U;
  UINT32  *P;
  UINT32  Bus;
  UINTN   Spin;
  UINT32  Ocs;
  UINT8   Status;

  T = mTrl;
  U = mUcd;
  ZeroMem (U, UCD_OFFSET_PRDT + 16);
  if (Dir == 1 && Data != NULL && DataLen != 0) {
    CopyMem (mBounce, Data, DataLen);
  }

  // Command UPIU
  U[0] = 0x01;                                  // COMMAND
  U[1] = (Dir == 2) ? 0x40 : ((Dir == 1) ? 0x20 : 0x00);   // R / W flag
  U[2] = Lun;
  U[3] = 0;                                     // task tag
  U[12] = (UINT8)(DataLen >> 24);
  U[13] = (UINT8)(DataLen >> 16);
  U[14] = (UINT8)(DataLen >> 8);
  U[15] = (UINT8)DataLen;
  CopyMem (U + 16, Cdb, CdbLen);

  // PRDT (single entry)
  if (DataLen != 0) {
    P    = (UINT32 *)(U + UCD_OFFSET_PRDT);
    Bus  = (UINT32)(UINTN)mBounce;
    P[0] = Bus & ~3U;
    P[1] = 0;
    P[2] = 0;
    P[3] = DataLen - 1;
  }

  // Transfer request descriptor
  Bus  = (UINT32)(UINTN)U;
  T[0] = (1U << 28) | ((UINT32)Dir << 25);      // Ct=1 (UFS storage), Dd
  T[1] = 0;
  T[2] = 0x0F;                                  // OCS init
  T[3] = 0;
  T[4] = Bus & ~0x7FU;
  T[5] = 0;
  T[6] = (UINT32)(56 / 4) | ((UINT32)(UCD_OFFSET_RESP / 4) << 16);
  T[7] = (DataLen ? 1U : 0U) | ((UINT32)(UCD_OFFSET_PRDT / 4) << 16);

  WriteBackInvalidateDataCacheRange (mTrl, TRD_SIZE);
  WriteBackInvalidateDataCacheRange (U, UCD_OFFSET_PRDT + 16);
  if (DataLen != 0) {
    WriteBackInvalidateDataCacheRange (mBounce, DataLen);
  }

  Wr (HC_IS, Rd (HC_IS));
  Wr (HC_UTRLDBR, 1);

  for (Spin = 0; Spin < 50000; Spin++) {
    if ((Rd (HC_UTRLDBR) & 1) == 0) {
      break;
    }
    gBS->Stall (100);
  }
  if (Spin == 50000) {
    DEBUG ((DEBUG_ERROR, "[UFS] timeout lun %d op %02x\n", Lun, Cdb[0]));
    Wr (HC_UTRLCLR, ~1U);                       // clear slot 0
    return EFI_TIMEOUT;
  }
  Wr (HC_IS, Rd (HC_IS));

  InvalidateDataCacheRange (mTrl, TRD_SIZE);
  InvalidateDataCacheRange (U, UCD_OFFSET_PRDT + 16);
  Ocs = T[2] & 0xFF;
  if (Ocs != 0) {
    DEBUG ((DEBUG_ERROR, "[UFS] OCS %x lun %d op %02x\n", Ocs, Lun, Cdb[0]));
    return EFI_DEVICE_ERROR;
  }
  Status = U[UCD_OFFSET_RESP + 7];
  if (Status != 0) {
    mSense[0] = U[UCD_OFFSET_RESP + 32 + 2 + 2] & 0x0F;
    mSense[1] = U[UCD_OFFSET_RESP + 32 + 2 + 12];
    mSense[2] = U[UCD_OFFSET_RESP + 32 + 2 + 13];
    return (Status == 0x02) ? EFI_NOT_READY : EFI_DEVICE_ERROR;
  }
  if (DataLen != 0) {
    InvalidateDataCacheRange (mBounce, DataLen);
    CopyMem (Data, mBounce, DataLen);
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
UfsScsi (
  IN  UINT8  Lun,
  IN  UINT8  *Cdb,
  IN  UINTN  CdbLen,
  IN  UINT8  Dir,
  OUT VOID   *Data,
  IN  UINT32 DataLen
  )
{
  EFI_STATUS S;
  UINTN      Try;

  for (Try = 0; Try < 6; Try++) {
    S = UfsExec (Lun, Cdb, CdbLen, Dir, Data, DataLen);
    if (S != EFI_NOT_READY) {
      return S;                                 // success or hard error
    }
    if (mSense[0] == 5) {
      return EFI_DEVICE_ERROR;                  // illegal request, retrying cannot help
    }
    gBS->Stall (20000);                         // unit attention, retry
  }
  return EFI_NOT_READY;
}

STATIC
EFI_STATUS
LunReadCapacity (
  IN  UINT8   Lun,
  OUT UINT64  *LastLba,
  OUT UINT32  *Bs
  )
{
  UINT8      Cdb[16];
  UINT8      D[32];
  EFI_STATUS S;

  ZeroMem (Cdb, sizeof (Cdb));
  S = UfsScsi (Lun, Cdb, 6, 0, NULL, 0);        // TEST UNIT READY
  if (EFI_ERROR (S)) {
    return S;
  }

  ZeroMem (Cdb, sizeof (Cdb));
  Cdb[0] = 0x9E;                                // SERVICE ACTION IN(16)
  Cdb[1] = 0x10;                                // READ CAPACITY(16)
  Cdb[13] = 32;
  S = UfsScsi (Lun, Cdb, 16, 2, D, 32);
  if (EFI_ERROR (S)) {
    return S;
  }
  *LastLba = ((UINT64)SwapBytes32 (*(UINT32 *)D) << 32) | SwapBytes32 (*(UINT32 *)(D + 4));
  *Bs      = SwapBytes32 (*(UINT32 *)(D + 8));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UfsReset (
  IN EFI_BLOCK_IO_PROTOCOL *This,
  IN BOOLEAN               Ext
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UfsReadBlocks (
  IN  EFI_BLOCK_IO_PROTOCOL *This,
  IN  UINT32                MediaId,
  IN  EFI_LBA               Lba,
  IN  UINTN                 BufferSize,
  OUT VOID                  *Buffer
  )
{
  UFS_LUN    *L;
  UINT8      Cdb[16];
  UINT8      *B;
  UINTN      Blocks;
  UINTN      Chunk;
  UINTN      MaxChunk;
  EFI_STATUS S;

  L = BASE_CR (This, UFS_LUN, BlockIo);
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }
  if ((BufferSize % L->Bs) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }
  Blocks = BufferSize / L->Bs;
  if (Lba + Blocks - 1 > L->Media.LastBlock) {
    return EFI_INVALID_PARAMETER;
  }
  MaxChunk = BOUNCE_BYTES / L->Bs;
  B = Buffer;

  while (Blocks != 0) {
    Chunk = (Blocks > MaxChunk) ? MaxChunk : Blocks;
    S = EFI_UNSUPPORTED;
    if (Lba <= 0xFFFFFFFFULL && Chunk <= 0xFFFF) {
      ZeroMem (Cdb, sizeof (Cdb));
      Cdb[0] = 0x28;                            // READ(10)
      Cdb[2] = (UINT8)(Lba >> 24);
      Cdb[3] = (UINT8)(Lba >> 16);
      Cdb[4] = (UINT8)(Lba >> 8);
      Cdb[5] = (UINT8)Lba;
      Cdb[7] = (UINT8)(Chunk >> 8);
      Cdb[8] = (UINT8)Chunk;
      S = UfsScsi (L->Lun, Cdb, 10, 2, B, (UINT32)(Chunk * L->Bs));
    }
    if (EFI_ERROR (S)) {
      ZeroMem (Cdb, sizeof (Cdb));
      Cdb[0]  = 0x88;                           // READ(16)
      Cdb[2]  = (UINT8)(Lba >> 56);
      Cdb[3]  = (UINT8)(Lba >> 48);
      Cdb[4]  = (UINT8)(Lba >> 40);
      Cdb[5]  = (UINT8)(Lba >> 32);
      Cdb[6]  = (UINT8)(Lba >> 24);
      Cdb[7]  = (UINT8)(Lba >> 16);
      Cdb[8]  = (UINT8)(Lba >> 8);
      Cdb[9]  = (UINT8)Lba;
      Cdb[10] = (UINT8)(Chunk >> 24);
      Cdb[11] = (UINT8)(Chunk >> 16);
      Cdb[12] = (UINT8)(Chunk >> 8);
      Cdb[13] = (UINT8)Chunk;
      S = UfsScsi (L->Lun, Cdb, 16, 2, B, (UINT32)(Chunk * L->Bs));
    }
    if (EFI_ERROR (S)) {
      return S;
    }
    B      += Chunk * L->Bs;
    Lba    += Chunk;
    Blocks -= Chunk;
  }
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
UfsRangeAllowed (
  IN UFS_LUN  *L,
  IN UINT64   First,
  IN UINT64   Last
  )
{
  UINTN  I;

  for (I = 0; I < L->NumAllowed; I++) {
    if (First >= L->AllowFirst[I] && Last <= L->AllowLast[I]) {
      return TRUE;
    }
  }
  return FALSE;
}

STATIC
VOID
UfsLoadGpt (
  IN UFS_LUN  *L
  )
{
  UINT8   *H;
  UINT8   *E;
  UINT32  Num;
  UINT32  Esz;
  UINT32  I;
  UINT64  ELba;
  UINTN   Bytes;

  if (L->GptLoaded) {
    return;
  }
  L->GptLoaded = TRUE;
  H = AllocatePool (L->Bs);
  if (H == NULL) {
    return;
  }
  if (EFI_ERROR (UfsReadBlocks (&L->BlockIo, 0, 1, L->Bs, H)) || CompareMem (H, "EFI PART", 8) != 0) {
    FreePool (H);
    return;
  }
  ELba = ReadUnaligned64 ((CONST UINT64 *)(H + 72));
  Num  = ReadUnaligned32 ((CONST UINT32 *)(H + 80));
  Esz  = ReadUnaligned32 ((CONST UINT32 *)(H + 84));
  FreePool (H);
  if (Esz < 128 || Esz > 512 || Num == 0 || Num > 256) {
    return;
  }
  Bytes = ALIGN_VALUE ((UINTN)Num * Esz, L->Bs);
  E = AllocatePool (Bytes);
  if (E == NULL) {
    return;
  }
  if (!EFI_ERROR (UfsReadBlocks (&L->BlockIo, 0, ELba, Bytes, E))) {
    for (I = 0; I < Num && L->NumAllowed < 8; I++) {
      UINT8   *P = E + (UINTN)I * Esz;
      CHAR16  *N = (CHAR16 *)(P + 56);

      if (ReadUnaligned64 ((CONST UINT64 *)P) == 0 && ReadUnaligned64 ((CONST UINT64 *)(P + 8)) == 0) {
        continue;
      }
      // writable: partitions named win*, and "misc" (A/B slot switch from Simple Init)
      if ((((N[0] | 0x20) == L'w') && ((N[1] | 0x20) == L'i') && ((N[2] | 0x20) == L'n')) ||
          (((N[0] | 0x20) == L'm') && ((N[1] | 0x20) == L'i') && ((N[2] | 0x20) == L's') &&
           ((N[3] | 0x20) == L'c') && (N[4] == 0))) {
        L->AllowFirst[L->NumAllowed] = ReadUnaligned64 ((CONST UINT64 *)(P + 32));
        L->AllowLast[L->NumAllowed]  = ReadUnaligned64 ((CONST UINT64 *)(P + 40));
        L->NumAllowed++;
      }
    }
  }
  FreePool (E);
}

STATIC
EFI_STATUS
EFIAPI
UfsWriteBlocks (
  IN EFI_BLOCK_IO_PROTOCOL *This,
  IN UINT32                MediaId,
  IN EFI_LBA               Lba,
  IN UINTN                 BufferSize,
  IN VOID                  *Buffer
  )
{
  UFS_LUN    *L;
  UINT8      Cdb[16];
  UINT8      *B;
  UINTN      Blocks;
  UINTN      Chunk;
  UINTN      MaxChunk;
  EFI_STATUS S;

  L = BASE_CR (This, UFS_LUN, BlockIo);
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  if (BufferSize == 0) {
    return EFI_SUCCESS;
  }
  if ((BufferSize % L->Bs) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }
  Blocks = BufferSize / L->Bs;
  if (Lba + Blocks - 1 > L->Media.LastBlock) {
    return EFI_INVALID_PARAMETER;
  }
  UfsLoadGpt (L);
  if (!UfsRangeAllowed (L, Lba, Lba + Blocks - 1)) {
    return EFI_WRITE_PROTECTED;                 // only partitions named win* are writable
  }
  MaxChunk = BOUNCE_BYTES / L->Bs;
  B        = Buffer;
  while (Blocks != 0) {
    Chunk = (Blocks > MaxChunk) ? MaxChunk : Blocks;
    ZeroMem (Cdb, sizeof (Cdb));
    if (Lba <= 0xFFFFFFFFULL && Chunk <= 0xFFFF) {
      Cdb[0] = 0x2A;                            // WRITE(10)
      Cdb[2] = (UINT8)(Lba >> 24);
      Cdb[3] = (UINT8)(Lba >> 16);
      Cdb[4] = (UINT8)(Lba >> 8);
      Cdb[5] = (UINT8)Lba;
      Cdb[7] = (UINT8)(Chunk >> 8);
      Cdb[8] = (UINT8)Chunk;
      S = UfsScsi (L->Lun, Cdb, 10, 1, B, (UINT32)(Chunk * L->Bs));
    } else {
      Cdb[0]  = 0x8A;                           // WRITE(16)
      Cdb[2]  = (UINT8)(Lba >> 56);
      Cdb[3]  = (UINT8)(Lba >> 48);
      Cdb[4]  = (UINT8)(Lba >> 40);
      Cdb[5]  = (UINT8)(Lba >> 32);
      Cdb[6]  = (UINT8)(Lba >> 24);
      Cdb[7]  = (UINT8)(Lba >> 16);
      Cdb[8]  = (UINT8)(Lba >> 8);
      Cdb[9]  = (UINT8)Lba;
      Cdb[10] = (UINT8)(Chunk >> 24);
      Cdb[11] = (UINT8)(Chunk >> 16);
      Cdb[12] = (UINT8)(Chunk >> 8);
      Cdb[13] = (UINT8)Chunk;
      S = UfsScsi (L->Lun, Cdb, 16, 1, B, (UINT32)(Chunk * L->Bs));
    }
    if (EFI_ERROR (S)) {
      return S;
    }
    B      += Chunk * L->Bs;
    Lba    += Chunk;
    Blocks -= Chunk;
  }
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UfsFlushBlocks (
  IN EFI_BLOCK_IO_PROTOCOL *This
  )
{
  UFS_LUN  *L;
  UINT8    Cdb[16];

  L = BASE_CR (This, UFS_LUN, BlockIo);
  if (L->Media.ReadOnly) {
    return EFI_SUCCESS;
  }
  ZeroMem (Cdb, sizeof (Cdb));
  Cdb[0] = 0x35;                                // SYNCHRONIZE CACHE(10)
  UfsScsi (L->Lun, Cdb, 10, 0, NULL, 0);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
AttachController (VOID)
{
  UINT32               Cap;
  UINT32               Hcs;
  UINTN                Spin;
  EFI_PHYSICAL_ADDRESS Pa;

  Cap = Rd (HC_CAP);
  Hcs = Rd (HC_HCS);
  DEBUG ((DEBUG_ERROR, "[UFS] CAP %08x VER %08x HCE %x HCS %08x\n", Cap, Rd (HC_VER), Rd (HC_HCE), Hcs));

  if ((Rd (HC_HCE) & 1) == 0 || (Hcs & HCS_DP) == 0 || (Hcs & HCS_UCRDY) == 0) {
    DEBUG ((DEBUG_ERROR, "[UFS] controller not live (HCE/DP/UCRDY), not touching it\n"));
    return EFI_NOT_READY;
  }

  // Memory below 4 GiB, page aligned (satisfies all alignment needs).
  Pa = 0xFFFFFFFF;
  if (EFI_ERROR (gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, 1, &Pa))) {
    return EFI_OUT_OF_RESOURCES;
  }
  ZeroMem ((VOID *)(UINTN)Pa, EFI_PAGE_SIZE);
  mTrl = (UINT32 *)(UINTN)Pa;
  mUcd = (UINT8 *)(UINTN)Pa + 1024;             // 128 B aligned

  Pa = 0xFFFFFFFF;
  if (EFI_ERROR (gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, EFI_SIZE_TO_PAGES (BOUNCE_BYTES), &Pa))) {
    return EFI_OUT_OF_RESOURCES;
  }
  mBounce = (UINT8 *)(UINTN)Pa;

  // Stop the list (must be idle), point it at our TRD, start it.
  Wr (HC_UTRLRSR, 0);
  for (Spin = 0; Spin < 1000; Spin++) {
    if (Rd (HC_UTRLDBR) == 0) {
      break;
    }
    gBS->Stall (100);
  }
  if (Rd (HC_UTRLDBR) != 0) {
    DEBUG ((DEBUG_ERROR, "[UFS] doorbell stuck, giving up\n"));
    return EFI_DEVICE_ERROR;
  }
  Wr (HC_UTRLBA, (UINT32)(UINTN)mTrl);
  Wr (HC_UTRLBAU, 0);
  Wr (HC_UTRLRSR, 1);
  DEBUG ((DEBUG_ERROR, "[UFS] list armed, HCS %08x\n", Rd (HC_HCS)));
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SprdUfsEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS       S;
  UINT8            Lun;
  UINT64           Last;
  UINT32           Bs;
  UFS_LUN          *L;
  SPRD_UFS_DP  *Dp;
  EFI_HANDLE       H;
  UINTN            Count = 0;

  S = AttachController ();
  if (EFI_ERROR (S)) {
    return S;
  }

  for (Lun = 0; Lun < MAX_LUN; Lun++) {
    if (EFI_ERROR (LunReadCapacity (Lun, &Last, &Bs)) || Bs == 0) {
      continue;
    }
    DEBUG ((DEBUG_ERROR, "[UFS] lun %d: %ld blocks of %d\n", Lun, Last + 1, Bs));

    L  = AllocateZeroPool (sizeof (*L));
    Dp = AllocateZeroPool (sizeof (*Dp));
    if (L == NULL || Dp == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
    L->Signature = UFS_LUN_SIG;
    L->Lun       = Lun;
    L->Bs        = Bs;
    L->Media.MediaId        = 0;
    L->Media.MediaPresent   = TRUE;
    L->Media.ReadOnly       = (L->Lun != 0);
    L->Media.BlockSize      = Bs;
    L->Media.IoAlign        = 4;
    L->Media.LastBlock      = Last;
    L->BlockIo.Revision     = EFI_BLOCK_IO_PROTOCOL_REVISION2;
    L->BlockIo.Media        = &L->Media;
    L->BlockIo.Reset        = UfsReset;
    L->BlockIo.ReadBlocks   = UfsReadBlocks;
    L->BlockIo.WriteBlocks  = UfsWriteBlocks;
    L->BlockIo.FlushBlocks  = UfsFlushBlocks;

    Dp->Vendor.Header.Type      = HARDWARE_DEVICE_PATH;
    Dp->Vendor.Header.SubType   = HW_VENDOR_DP;
    Dp->Vendor.Header.Length[0] = (UINT8)(sizeof (VENDOR_DEVICE_PATH) + 1);
    Dp->Vendor.Header.Length[1] = 0;
    CopyGuid (&Dp->Vendor.Guid, &gEfiCallerIdGuid);
    Dp->Lun                     = Lun;
    Dp->End.Type                = END_DEVICE_PATH_TYPE;
    Dp->End.SubType             = END_ENTIRE_DEVICE_PATH_SUBTYPE;
    Dp->End.Length[0]           = sizeof (EFI_DEVICE_PATH_PROTOCOL);

    H = NULL;
    S = gBS->InstallMultipleProtocolInterfaces (
               &H,
               &gEfiDevicePathProtocolGuid, Dp,
               &gEfiBlockIoProtocolGuid, &L->BlockIo,
               NULL
               );
    if (!EFI_ERROR (S)) {
      Count++;
    }
  }

  DEBUG ((DEBUG_ERROR, "[UFS] %d LUN(s) published (read-only)\n", Count));
  return (Count != 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
}
