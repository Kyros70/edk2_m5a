/** @file
  ShowLogsApp.c - read-only viewer for the text logs the previous boot stages
  leave in uboot_log / blackbox / sysdumpdb. Shows the last printable text of
  each, one page per key press. Never writes anything.
**/

#include <Uefi.h>
#include <Protocol/BlockIo.h>
#include <Protocol/PartitionInfo.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseLib.h>

#define READ_BLOCKS  16          // 64 KiB with 4096-byte blocks
#define TAIL_BYTES   1800

STATIC
VOID
ShowPartition (
  IN CONST CHAR16  *Name
  )
{
  EFI_HANDLE                   *Hs = NULL;
  UINTN                        Hn = 0;
  UINTN                        I;
  UINTN                        J;
  EFI_BLOCK_IO_PROTOCOL        *Bio;
  EFI_PARTITION_INFO_PROTOCOL  *Pi;
  UINT8                        *Buf;
  UINTN                        Size;
  UINTN                        Last;
  UINTN                        Start;
  CHAR8                        Line[TAIL_BYTES + 1];
  UINTN                        N;
  UINTN                        Idx;
  EFI_INPUT_KEY                Key;

  Print (L"\n===== %s =====\n", Name);
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid, NULL, &Hn, &Hs))) {
    Print (L"no block devices\n");
    return;
  }
  for (I = 0; I < Hn; I++) {
    if (EFI_ERROR (gBS->HandleProtocol (Hs[I], &gEfiBlockIoProtocolGuid, (VOID **)&Bio)) ||
        !Bio->Media->LogicalPartition ||
        EFI_ERROR (gBS->HandleProtocol (Hs[I], &gEfiPartitionInfoProtocolGuid, (VOID **)&Pi)) ||
        Pi->Type != PARTITION_TYPE_GPT ||
        StrCmp (Pi->Info.Gpt.PartitionName, Name) != 0) {
      continue;
    }
    Size = (UINTN)READ_BLOCKS * Bio->Media->BlockSize;
    if (Size > (UINTN)(Bio->Media->LastBlock + 1) * Bio->Media->BlockSize) {
      Size = (UINTN)(Bio->Media->LastBlock + 1) * Bio->Media->BlockSize;
    }
    Buf = AllocateZeroPool (Size);
    if (Buf == NULL || EFI_ERROR (Bio->ReadBlocks (Bio, Bio->Media->MediaId, 0, Size, Buf))) {
      Print (L"read failed\n");
      break;
    }
    Last = 0;
    for (J = 0; J < Size; J++) {
      if (Buf[J] != 0 && Buf[J] != 0xFF) {
        Last = J;
      }
    }
    if (Last == 0) {
      Print (L"(empty)\n");
    } else {
      Start = (Last > TAIL_BYTES) ? Last - TAIL_BYTES : 0;
      N = 0;
      for (J = Start; J <= Last && N < TAIL_BYTES; J++) {
        UINT8 C = Buf[J];
        Line[N++] = (C == '\n' || (C >= 0x20 && C < 0x7F)) ? (CHAR8)C : '.';
      }
      Line[N] = 0;
      Print (L"[last data at byte %lu]\n%a\n", (UINT64)Last, Line);
    }
    FreePool (Buf);
    break;
  }
  if (I == Hn) {
    Print (L"partition not found\n");
  }
  FreePool (Hs);
  Print (L"\n-- press any key for the next --\n");
  gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &Idx);
  gST->ConIn->ReadKeyStroke (gST->ConIn, &Key);
}

EFI_STATUS
EFIAPI
ShowLogsMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  gST->ConOut->ClearScreen (gST->ConOut);
  ShowPartition (L"uboot_log");
  ShowPartition (L"blackbox");
  ShowPartition (L"sysdumpdb");
  return EFI_SUCCESS;
}
