/** @file
  TouchDiagApp.c - live view of the ChiponeTouchDxe counters.
  Tap the screen: "touches" and x/y must change. Any key / 2 min exits.
**/

#include <Uefi.h>
#include <Library/UefiLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/AbsolutePointer.h>
#include <Protocol/SprdGpioProtocol.h>

EFI_STATUS
EFIAPI
TouchDiagMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  STATIC CONST EFI_GUID  Guid = { 0x6f2a9c14, 0x3b7d, 0x4e08, { 0xa1, 0x55, 0x90, 0xc2, 0x7e, 0x18, 0x4d, 0x33 } };
  CHAR8                  Buf[256];
  UINTN                  Size;
  UINTN                  I;
  EFI_INPUT_KEY          Key;
  EFI_HANDLE             *Hs;
  UINTN                  Hn;

  gST->ConOut->ClearScreen (gST->ConOut);
  for (I = 0; I < 240; I++) {
    gST->ConOut->SetCursorPosition (gST->ConOut, 0, 0);
    Print (L"Touch diagnostics (tap the screen; any key exits)\n\n");
    Hs = NULL;
    Hn = 0;
    gBS->LocateHandleBuffer (ByProtocol, &gEfiAbsolutePointerProtocolGuid, NULL, &Hn, &Hs);
    Print (L"absolute pointer devices: %d, gpio protocol: %a        \n", Hn, EFI_ERROR (gBS->LocateProtocol (&gSprdGpioProtocolGuid, NULL, (VOID **)&Hs)) ? "MISSING" : "ok");
    Size = sizeof (Buf) - 1;
    if (!EFI_ERROR (gRT->GetVariable (L"ChiponeTouchDiag", (EFI_GUID *)&Guid, NULL, &Size, Buf))) {
      Buf[Size] = 0;
      Print (L"%a        \n", Buf);
    } else {
      Print (L"ChiponeTouchDxe not running / no data yet          \n");
    }
    if (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
      break;
    }
    gBS->Stall (500000);
  }
  return EFI_SUCCESS;
}
