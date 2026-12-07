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

#define SPRD_ADI_BASE          0x64200000
#define SPRD_ADI_CH_OFFSET     0x20000
#define SPRD_ADI_RD_CMD        0x28
#define SPRD_ADI_RD_DATA       0x2C
#define SPRD_ADI_RD_BUSY       BIT31

/* SC2730 PMIC watchdog (kernel: SC2730_WDT_BASE 0x40, MODULE_EN 0x1808, RST_STATUS 0x1bac) */
#define PMIC_WDT_BASE          0x40
#define PMIC_WDT_CTRL          (PMIC_WDT_BASE + 0x08)
#define PMIC_WDT_LOCK          (PMIC_WDT_BASE + 0x20)
#define PMIC_WDT_RUN           BIT1
#define PMIC_WDT_RST           BIT3
#define PMIC_WDT_INT_EN        BIT0
#define PMIC_MODULE_EN         0x1808
#define PMIC_MODULE_WDG_EN     BIT2
#define PMIC_RST_STATUS        0x1BAC

STATIC EFI_EVENT  mWatchdogTimerEvent;
STATIC UINT32     mLastApCtrl  = 0xFFFFFFFF;
STATIC UINT32     mLastPmCtrl  = 0xFFFFFFFF;
STATIC BOOLEAN    mQuiet       = FALSE;

STATIC
UINT16
SprdAdiRead (
  IN UINT32  Reg
  )
{
  UINT32  Val;
  UINTN   Spin = 100000;

  MmioWrite32 (SPRD_ADI_BASE + SPRD_ADI_RD_CMD, Reg);
  do {
    Val = MmioRead32 (SPRD_ADI_BASE + SPRD_ADI_RD_DATA);
  } while ((Val & SPRD_ADI_RD_BUSY) && --Spin);
  return (UINT16)(Val & 0xFFFF);
}

STATIC
VOID
SprdAdiWrite (
  IN UINT32  Reg,
  IN UINT16  Val
  )
{
  MmioWrite32 (SPRD_ADI_BASE + SPRD_ADI_CH_OFFSET + Reg, Val);
  gBS->Stall (50);
}

STATIC
VOID
SprdDisablePmicWatchdog (
  VOID
  )
{
  UINT16  Ctrl;
  UINT16  ModEn;

  Ctrl = SprdAdiRead (PMIC_WDT_CTRL);
  if (Ctrl != mLastPmCtrl) {
    if (!mQuiet) {
      DEBUG ((DEBUG_ERROR, "SPRD-WDT: PMIC CTRL 0x%x MODEN 0x%x\n", Ctrl, SprdAdiRead (PMIC_MODULE_EN)));
    }
    mLastPmCtrl = Ctrl;
  }
  if ((Ctrl & (PMIC_WDT_RUN | PMIC_WDT_RST | PMIC_WDT_INT_EN)) != 0) {
    SprdAdiWrite (PMIC_WDT_LOCK, 0xE551);
    SprdAdiWrite (PMIC_WDT_CTRL, (UINT16)(Ctrl & ~(PMIC_WDT_RUN | PMIC_WDT_RST | PMIC_WDT_INT_EN)));
    SprdAdiWrite (PMIC_WDT_LOCK, 0);
    ModEn = SprdAdiRead (PMIC_MODULE_EN);
    SprdAdiWrite (PMIC_MODULE_EN, (UINT16)(ModEn & ~PMIC_MODULE_WDG_EN));
    mLastPmCtrl = SprdAdiRead (PMIC_WDT_CTRL);
    if (!mQuiet) {
      DEBUG ((DEBUG_ERROR, "SPRD-WDT: PMIC disabled, CTRL now 0x%x MODEN 0x%x\n", mLastPmCtrl, SprdAdiRead (PMIC_MODULE_EN)));
    }
  }

  /*
   * Second SC2730 watchdog block at 0x80, disarmed the same way by
   * Seuj09/edk2-sprd (82a86c5, verified on UMS9230 hardware).
   */
  {
    UINT16  Ctrl2 = SprdAdiRead (0x80 + 0x08);
    if ((Ctrl2 & (BIT1 | BIT3)) != 0) {
      SprdAdiWrite (0x80 + 0x20, 0xE551);
      SprdAdiWrite (0x80 + 0x08, (UINT16)(Ctrl2 & ~(BIT1 | BIT3)));
      SprdAdiWrite (0x80 + 0x20, (UINT16)(~0xE551));
      if (!mQuiet) {
        DEBUG ((DEBUG_ERROR, "SPRD-WDT: PMIC block 0x80 disarmed (was 0x%x)\n", Ctrl2));
      }
    }
  }
}

STATIC
VOID
SprdDisableSocWatchdog (
  VOID
  )
{
  MmioWrite32 (SPRD_APCPU_WDG_EB_REG + SPRD_AON_EB_SET, SPRD_APCPU_WDG_EB_BIT);
  MmioWrite32 (SPRD_ACWDG_RTC_EB_REG + SPRD_AON_EB_SET, SPRD_ACWDG_RTC_EB_BIT);

  {
    UINT32  Ap = MmioRead32 (SPRD_WDT_BASE + SPRD_WDT_CTRL);
    if (Ap != mLastApCtrl) {
      if (!mQuiet) {
        DEBUG ((DEBUG_ERROR, "SPRD-WDT: AP CTRL 0x%x\n", Ap));
      }
    }
    if (Ap & 0xF) {
      MmioWrite32 (SPRD_WDT_BASE + SPRD_WDT_LOCK, SPRD_WDT_UNLOCK_KEY);
      MmioWrite32 (SPRD_WDT_BASE + SPRD_WDT_CTRL, 0);
      MmioWrite32 (SPRD_WDT_BASE + SPRD_WDT_LOCK, 0);
      Ap = MmioRead32 (SPRD_WDT_BASE + SPRD_WDT_CTRL);
      if (!mQuiet) {
        DEBUG ((DEBUG_ERROR, "SPRD-WDT: AP disabled, CTRL now 0x%x\n", Ap));
      }
    }
    mLastApCtrl = Ap;
  }
  SprdDisablePmicWatchdog ();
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

  DEBUG ((DEBUG_ERROR, "SPRD-WDT: PMIC RST_STATUS 0x%x (last reset cause)\n", SprdAdiRead (PMIC_RST_STATUS)));
  SprdDisableSocWatchdog ();
  mQuiet = TRUE;
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  gBS->SetWatchdogTimer = SprdSetWatchdogTimerNop;
  gBS->Hdr.CRC32        = 0;
  Crc                   = 0;
  gBS->CalculateCrc32 (gBS, gBS->Hdr.HeaderSize, &Crc);
  gBS->Hdr.CRC32 = Crc;

  // Periodic timer to re-disable watchdogs every 10 seconds (TrustZone may re-arm)
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_NOTIFY, WatchdogReDisableTimer, NULL, &mWatchdogTimerEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (mWatchdogTimerEvent, TimerPeriodic, 100000000); // 10 sec in 100ns units
  }

  return EFI_SUCCESS;
}
