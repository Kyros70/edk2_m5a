#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>

#define SPRD_AON_BASE          0x64000000
#define SPRD_AON_EB_SET        0x1000
#define SPRD_APCPU_WDG_EB_REG  (SPRD_AON_BASE + 0x08)
#define SPRD_APCPU_WDG_EB_BIT  BIT30
#define SPRD_ACWDG_RTC_EB_REG  (SPRD_AON_BASE + 0x18)
#define SPRD_ACWDG_RTC_EB_BIT  BIT8

#define SPRD_WDT_BASE          0x644E0000
#define SPRD_WDT_CTRL          0x08
#define SPRD_WDT_LOCK          0x20
#define SPRD_WDT_UNLOCK_KEY    0xE551

STATIC EFI_EVENT  mWatchdogTimerEvent;

STATIC
VOID
SprdDisableSocWatchdog (
  VOID
  )
{
  MmioWrite32 (SPRD_APCPU_WDG_EB_REG + SPRD_AON_EB_SET, SPRD_APCPU_WDG_EB_BIT);
  MmioWrite32 (SPRD_ACWDG_RTC_EB_REG + SPRD_AON_EB_SET, SPRD_ACWDG_RTC_EB_BIT);

  DEBUG ((DEBUG_ERROR, "SPRD-WDT: CTRL before 0x%x\n", MmioRead32 (SPRD_WDT_BASE + SPRD_WDT_CTRL)));
  MmioWrite32 (SPRD_WDT_BASE + SPRD_WDT_LOCK, SPRD_WDT_UNLOCK_KEY);
  MmioWrite32 (SPRD_WDT_BASE + SPRD_WDT_CTRL, 0);
  MmioWrite32 (SPRD_WDT_BASE + SPRD_WDT_LOCK, 0);
  DEBUG ((DEBUG_ERROR, "SPRD-WDT: CTRL after 0x%x\n", MmioRead32 (SPRD_WDT_BASE + SPRD_WDT_CTRL)));
}

STATIC
VOID
EFIAPI
WatchdogReDisableTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SprdDisableSocWatchdog ();
}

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
  EFI_STATUS  Status;

  SprdDisableSocWatchdog ();
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  gBS->SetWatchdogTimer = SprdSetWatchdogTimerNop;
  gBS->Hdr.CRC32        = 0;
  Crc                   = 0;
  gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &Crc);
  gBS->Hdr.CRC32 = Crc;

  // Periodic timer to re-disable watchdogs every 30 seconds (TrustZone may re-arm)
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_NOTIFY, WatchdogReDisableTimer, NULL, &mWatchdogTimerEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (mWatchdogTimerEvent, TimerPeriodic, 300000000); // 30 sec in 100ns units
  }

  return EFI_SUCCESS;
}
