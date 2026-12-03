/** @file
  AndroidSlotBApp.c

  "Boot Android (slot B)": flips the AOSP A/B metadata in the 'misc'
  partition (struct bootloader_control at byte 2048) so the stock bootloader
  boots slot B, then resets. The bootloader then does the whole Android
  hand-off itself (modem, dtbo, AVB, cmdline).

  Writes go through SprdUfsDxe, which only accepts writes inside 'misc'.
  Return to this UEFI from Android with: bootctl set-active-boot-slot 0

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>

#define BC_OFFSET   2048          // offsetof(bootloader_message_ab, slot_suffix)
#define BC_SIZE     32
#define BC_MAGIC    0x42414342    // 'BCAB'

STATIC UINT32
Crc32 (
  CONST UINT8 *D,
  UINTN       L
  )
{
  UINT32 C = 0xFFFFFFFF;
  UINTN  I;
  UINTN  B;

  for (I = 0; I < L; I++) {
    C ^= D[I];
    for (B = 0; B < 8; B++) {
      C = (C >> 1) ^ (0xEDB88320U & (0U - (C & 1)));
    }
  }
  return ~C;
}

STATIC
EFI_STATUS
Fail (
  CONST CHAR16 *Msg,
  EFI_STATUS   S
  )
{
  Print (L"\n[SLOT] %s (%r)\nPress power to return...\n", Msg, S);
  gBS->Stall (15000000);
  return S;
}

EFI_STATUS
EFIAPI
SlotBMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HANDLE             *Hs = NULL;
  UINTN                  Hn = 0;
  UINTN                  I;
  EFI_BLOCK_IO_PROTOCOL  *Bio = NULL;
  EFI_BLOCK_IO_PROTOCOL  *B;
  UINT64                 Best = 0;
  UINT32                 Bs;
  UINT8                  *Hdr;
  UINT8                  *Ent;
  UINT8                  *Blk;
  UINT64                 EntLba;
  UINT32                 Num;
  UINT32                 Size;
  UINT64                 MiscLba = 0;
  UINTN                  EntBytes;
  UINT32                 J;
  CHAR16                 Name[36];
  UINT8                  *C;
  UINT32                 Crc;
  EFI_STATUS             S;
  STATIC CONST CHAR16    Want[] = L"misc";

  Print (L"[SLOT] Boot Android (slot B)\n");

  // 1. the big non-logical block device = UFS LUN 0
  S = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Hn, &Hs);
  if (EFI_ERROR (S)) {
    return Fail (L"no block devices", S);
  }
  for (I = 0; I < Hn; I++) {
    if (EFI_ERROR (gBS->HandleProtocol (Hs[I], &gEfiBlockIoProtocolGuid, (VOID **)&B))) {
      continue;
    }
    if (!B->Media->LogicalPartition && B->Media->BlockSize == 4096 && B->Media->LastBlock > Best) {
      Best = B->Media->LastBlock;
      Bio  = B;
    }
  }
  FreePool (Hs);
  if (Bio == NULL) {
    return Fail (L"UFS disk not found", EFI_NOT_FOUND);
  }
  Bs = Bio->Media->BlockSize;

  // 2. GPT -> 'misc'
  Hdr = AllocateZeroPool (Bs);
  if (Hdr == NULL || EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, 1, Bs, Hdr)) ||
      CompareMem (Hdr, "EFI PART", 8) != 0) {
    return Fail (L"GPT header not readable", EFI_NOT_FOUND);
  }
  EntLba = *(UINT64 *)(Hdr + 72);
  Num    = *(UINT32 *)(Hdr + 80);
  Size   = *(UINT32 *)(Hdr + 84);
  if (Size < 128 || Size > 512 || Num == 0 || Num > 256) {
    return Fail (L"bad GPT header", EFI_COMPROMISED_DATA);
  }
  EntBytes = ((UINTN)Num * Size + Bs - 1) / Bs * Bs;
  Ent      = AllocateZeroPool (EntBytes);
  if (Ent == NULL || EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, EntLba, EntBytes, Ent))) {
    return Fail (L"GPT entries not readable", EFI_DEVICE_ERROR);
  }
  for (I = 0; I < Num; I++) {
    UINT8 *E = Ent + I * Size;
    for (J = 0; J < 36; J++) {
      Name[J] = *(UINT16 *)(E + 56 + 2 * J);
    }
    if (CompareMem (Name, Want, sizeof (Want)) == 0) {
      MiscLba = *(UINT64 *)(E + 32);
      break;
    }
  }
  if (MiscLba == 0) {
    return Fail (L"'misc' partition not found", EFI_NOT_FOUND);
  }
  Print (L"[SLOT] misc at LBA %lu\n", MiscLba);

  // 3. read + validate bootloader_control
  Blk = AllocateZeroPool (Bs);
  if (Blk == NULL || EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, MiscLba, Bs, Blk))) {
    return Fail (L"misc read failed", EFI_DEVICE_ERROR);
  }
  C = Blk + BC_OFFSET;
  if (*(UINT32 *)(C + 4) != BC_MAGIC) {
    return Fail (L"misc has no BCAB boot control (not touching it)", EFI_UNSUPPORTED);
  }
  Crc = *(UINT32 *)(C + 28);
  if (Crc != Crc32 (C, 28)) {
    return Fail (L"boot control CRC mismatch (not touching it)", EFI_CRC_ERROR);
  }
  Print (L"[SLOT] before: a=%02x%02x b=%02x%02x\n", C[12], C[13], C[14], C[15]);

  // 4. slot B: priority 15, tries 7, not yet successful. slot A: priority 14.
  C[0] = '_';
  C[1] = 'b';
  C[2] = 0;
  C[3] = 0;
  C[14] = (UINT8)(15 | (7 << 4));
  C[15] = 0;
  C[12] = (UINT8)((C[12] & 0xF0) | 14);
  *(UINT32 *)(C + 28) = Crc32 (C, 28);

  S = Bio->WriteBlocks (Bio, Bio->Media->MediaId, MiscLba, Bs, Blk);
  if (EFI_ERROR (S)) {
    return Fail (L"write to misc refused/failed", S);
  }
  Bio->FlushBlocks (Bio);

  // 5. verify
  ZeroMem (Hdr, Bs);
  if (EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, MiscLba, Bs, Hdr)) ||
      CompareMem (Hdr + BC_OFFSET, C, BC_SIZE) != 0) {
    return Fail (L"verify failed", EFI_DEVICE_ERROR);
  }
  Print (L"[SLOT] slot B is now active, rebooting...\n");
  gBS->Stall (2000000);
  gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  return EFI_SUCCESS;
}
