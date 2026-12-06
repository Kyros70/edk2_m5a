#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>

STATIC
EFI_STATUS
EFIAPI
SprdSetWatchdogTimerNop (
  IN UINTN   Timeout,
  IN UINT64  WatchdogCode,
  IN UINTN   DataSize,
  IN CHAR16  *WatchdogData OPTIONAL
  )
{
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SprdNoWatchdogEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINT32  Crc;

  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  gBS->SetWatchdogTimer = SprdSetWatchdogTimerNop;
  gBS->Hdr.CRC32        = 0;
  Crc                   = 0;
  gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &Crc);
  gBS->Hdr.CRC32 = Crc;
  return EFI_SUCCESS;
}
