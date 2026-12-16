/*
 * SprdWcnDxe: boots the integrated Marlin (SC2355) BT/WiFi core of the UMS9230.
 *
 * Mirrors the sequence of the mainline drivers/remoteproc/sprd_wcn.c (ums9230 table) and of the
 * vendor sprdwcn wcn_integrate_boot.c: PMIC supplies -> enable/reset GPIOs -> WCN power domain and
 * soft reset -> firmware copy into the 0x87000000 reserved region -> boot-from-DRAM + sync address
 * -> release the WCN CPU -> poll the sync region for the boot magic.
 *
 * Opt-in: nothing is touched unless wcnmodem.bin exists on a FAT volume
 * (\wcnmodem.bin or \EFI\sprd\wcnmodem.bin; copy /odm/firmware/wcnmodem.bin from the phone).
 * The current stage is written to the NV variable SprdWcnStage before every step, so a hang can be
 * located after the next reboot. The final result is stored in SprdWcnStatus.
 */
#include <Uefi.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/DebugLib.h>
#include <Library/UefiLib.h>
#include <Protocol/SimpleFileSystem.h>
#include <Protocol/SprdGpioProtocol.h>
#include <Guid/FileInfo.h>
#include <Guid/EventGroup.h>
#include "SprdAdi.h"

#define WCN_MEM_BASE        0x87000000ULL
#define WCN_FW_MAX          0x00240000ULL
#define WCN_SYNC_BASE       0x877fdc00ULL
#define WCN_SYNC_SIZE       0x2000ULL
#define WCN_BOOT_MAGIC      0xf0f0f0ffU

#define AP_PUB_APB          0x60000000ULL
#define AP_AON_APB          0x64000000ULL
#define PMU_APB             0x64020000ULL
#define WCN_AON_APB         0x5180c000ULL
#define WCN_AON_AHB         0x51880000ULL
#define WCN_BTWF_AHB        0x51130000ULL

#define MEM_REMAP_REG       (AP_PUB_APB + 0x9018)
#define MEM_REMAP_VAL       0x70
#define SLEEP_CTRL_REG      (AP_AON_APB + 0x034c)
#define SLEEP_ALLOW_MASK    BIT16
#define PD_CFG_REG          (PMU_APB + 0x03a8)
#define FORCE_DS_REG        (PMU_APB + 0x0818)
#define FORCE_SHUTDOWN_MASK 0x03000000
#define FORCE_DS_MASK       BIT7
#define WCN_SOFT_RST_REG    (PMU_APB + 0x0b98)
#define WCN_SOFT_RST_MASK   BIT20
#define DS_CTRL_REG         (WCN_AON_APB + 0x0090)
#define DS_CTRL_MASK        BIT30
#define BTWF_DS_REG         (WCN_AON_APB + 0x0098)
#define BTWF_DS_MASK        (BIT12 | BIT3 | BIT2)
#define BTWF_SYS_RST_REG    (WCN_AON_AHB + 0x000c)
#define BTWF_SYS_RST_MASK   (BIT6 | BIT4 | BIT2 | BIT0)
#define BTWF_SYNC_ADDR_REG  (WCN_AON_AHB + 0x004c)
#define BTWF_BOOT_SEL_REG   (WCN_BTWF_AHB + 0x0410)

#define GPIO_WCN_ENABLE     118
#define GPIO_WCN_RESET      117

/* SC2730 regulators (ADI address = 0x1800 + offset) */
#define SC2730_WR_PROT      0x1bd0
#define SC2730_WR_UNLOCK    0x6e7f
#define LDO_VDDWCN_PD       0x191c
#define LDO_VDDWCN_VOL      0x1920
#define LDO_VDDSIM2_PD      0x1994
#define LDO_VDDSIM2_VOL     0x1998
#define LDO_VDDWIFIPA_PD    0x19d0
#define LDO_VDDWIFIPA_VOL   0x19d4

typedef struct {
  UINT32 Magic;
  UINT32 FwStatus;
  UINT32 FwBytes;
  UINT32 BootStatus;
  UINT32 InitStatus;
  UINT32 Polls;
  UINT32 SyncHead[4];
} WCN_RESULT;

STATIC EFI_GUID mWcnVarGuid = { 0x6d0c8a52, 0x93be, 0x4f1b, { 0xa2, 0x3e, 0x5c, 0x47, 0x10, 0xe9, 0x6b, 0x31 } };
STATIC EFI_EVENT mReadyEvent;
STATIC BOOLEAN   mDone;

STATIC VOID
Stage (CONST CHAR8 *Name)
{
  DEBUG ((DEBUG_ERROR, "WCN: %a\n", Name));
  gRT->SetVariable (L"SprdWcnStage", &mWcnVarGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                    AsciiStrLen (Name) + 1, (VOID *)Name);
}

STATIC VOID
Upd (UINT64 Addr, UINT32 Mask, UINT32 Val)
{
  MmioAndThenOr32 ((UINTN)Addr, ~Mask, Val & Mask);
}

STATIC VOID
AdiWriteVerified (UINT16 Reg, UINT16 Val)
{
  AdiWrite (Reg, Val);
  (VOID)AdiRead (Reg);
}

/* enable an SC2730 linear LDO: PD bit 0 cleared = on */
STATIC VOID
LdoOn (UINT16 PdReg, UINT16 VolReg, UINT16 VolMask, UINT16 Sel)
{
  UINT16 V;

  AdiWriteVerified (SC2730_WR_PROT, SC2730_WR_UNLOCK);
  V = AdiRead (VolReg);
  AdiWriteVerified (VolReg, (UINT16)((V & ~VolMask) | (Sel & VolMask)));
  V = AdiRead (PdReg);
  AdiWriteVerified (PdReg, (UINT16)(V & ~BIT0));
}

STATIC EFI_STATUS
LoadFirmware (OUT UINT32 *Loaded)
{
  EFI_HANDLE                       *H;
  UINTN                            N, I, J;
  EFI_STATUS                       St;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL  *Fs;
  EFI_FILE_PROTOCOL                *Root, *File;
  EFI_FILE_INFO                    *Info;
  UINTN                            InfoSize, Size;
  VOID                             *Buf;
  STATIC CONST CHAR16              *Paths[] = { L"\\wcnmodem.bin", L"\\EFI\\sprd\\wcnmodem.bin" };

  *Loaded = 0;
  St = gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid, NULL, &N, &H);
  if (EFI_ERROR (St)) {
    return EFI_NOT_FOUND;
  }

  for (I = 0; I < N; I++) {
    if (EFI_ERROR (gBS->HandleProtocol (H[I], &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs)) ||
        EFI_ERROR (Fs->OpenVolume (Fs, &Root))) {
      continue;
    }
    for (J = 0; J < ARRAY_SIZE (Paths); J++) {
      File = NULL;
      if (EFI_ERROR (Root->Open (Root, &File, (CHAR16 *)Paths[J], EFI_FILE_MODE_READ, 0))) {
        continue;
      }
      InfoSize = 0;
      Info     = NULL;
      St = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
      if (St == EFI_BUFFER_TOO_SMALL) {
        Info = AllocatePool (InfoSize);
        if (Info != NULL) {
          St = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, Info);
        }
      }
      if (Info == NULL || EFI_ERROR (St)) {
        File->Close (File);
        if (Info != NULL) {
          FreePool (Info);
        }
        continue;
      }
      Size = (UINTN)Info->FileSize;
      FreePool (Info);
      if (Size == 0 || Size > WCN_FW_MAX) {
        File->Close (File);
        Root->Close (Root);
        FreePool (H);
        return EFI_BAD_BUFFER_SIZE;
      }
      Buf = AllocatePool (Size);
      if (Buf == NULL) {
        File->Close (File);
        Root->Close (Root);
        FreePool (H);
        return EFI_OUT_OF_RESOURCES;
      }
      St = File->Read (File, &Size, Buf);
      File->Close (File);
      Root->Close (Root);
      FreePool (H);
      if (EFI_ERROR (St)) {
        FreePool (Buf);
        return St;
      }
      ZeroMem ((VOID *)(UINTN)WCN_MEM_BASE, (UINTN)WCN_FW_MAX);
      CopyMem ((VOID *)(UINTN)WCN_MEM_BASE, Buf, Size);
      FreePool (Buf);
      *Loaded = (UINT32)Size;
      return EFI_SUCCESS;
    }
    Root->Close (Root);
  }
  FreePool (H);
  return EFI_NOT_FOUND;
}

STATIC EFI_STATUS
BootWcn (OUT UINT32 *InitStatus, OUT UINT32 *Polls)
{
  SPRD_GPIO_PROTOCOL *Gpio;
  EFI_STATUS         St;
  UINT32             V;

  *InitStatus = 0;
  *Polls      = 0;

  St = gBS->LocateProtocol (&gSprdGpioProtocolGuid, NULL, (VOID **)&Gpio);
  if (EFI_ERROR (St)) {
    return St;
  }

  Stage ("gpio-safe");
  Gpio->DirectionOutput (GPIO_WCN_RESET, FALSE);
  Gpio->DirectionOutput (GPIO_WCN_ENABLE, FALSE);

  Stage ("pmic-dcxo1v8");
  LdoOn (LDO_VDDSIM2_PD, LDO_VDDSIM2_VOL, 0xFF, 60);          /* 1.8 V */
  gBS->Stall (100);
  Stage ("pmic-vddwcn");
  LdoOn (LDO_VDDWCN_PD, LDO_VDDWCN_VOL, 0x3F, 20);            /* 1.2 V */
  gBS->Stall (100);

  Stage ("gpio-enable");
  Gpio->DirectionOutput (GPIO_WCN_ENABLE, TRUE);
  gBS->Stall (1000);
  Gpio->DirectionOutput (GPIO_WCN_RESET, TRUE);               /* reset released (active low) */
  gBS->Stall (2000);
  Stage ("pmic-vddwifipa");
  LdoOn (LDO_VDDWIFIPA_PD, LDO_VDDWIFIPA_VOL, 0xFF, 180);     /* 3.0 V */

  Stage ("remap");
  MmioWrite32 ((UINTN)MEM_REMAP_REG, MEM_REMAP_VAL);
  SetMem ((VOID *)(UINTN)WCN_SYNC_BASE, (UINTN)WCN_SYNC_SIZE, 0);

  Stage ("pd-on");
  MmioWrite32 ((UINTN)(PD_CFG_REG + 0x2000), FORCE_SHUTDOWN_MASK);
  MmioWrite32 ((UINTN)(FORCE_DS_REG + 0x2000), FORCE_DS_MASK);
  gBS->Stall (2000);
  Stage ("soft-reset-deassert");
  Upd (WCN_SOFT_RST_REG, WCN_SOFT_RST_MASK, 0);
  Stage ("sleep-disable");
  MmioWrite32 ((UINTN)(SLEEP_CTRL_REG + 0x2000), SLEEP_ALLOW_MASK);
  gBS->Stall (20000);

  Stage ("cpu-hold");
  Upd (BTWF_SYS_RST_REG, BTWF_SYS_RST_MASK, BTWF_SYS_RST_MASK);
  Stage ("deep-sleep-ctl");
  Upd (BTWF_DS_REG, BTWF_DS_MASK, 0);
  Upd (DS_CTRL_REG, DS_CTRL_MASK, DS_CTRL_MASK);
  gBS->Stall (20000);
  Stage ("boot-sel");
  Upd (BTWF_BOOT_SEL_REG, 0x3ffffff, 0x3000000);
  MmioWrite32 ((UINTN)BTWF_SYNC_ADDR_REG, (UINT32)(WCN_SYNC_BASE - WCN_MEM_BASE));
  Stage ("cpu-release");
  Upd (BTWF_SYS_RST_REG, BTWF_SYS_RST_MASK, 0);
  MmioWrite32 ((UINTN)(SLEEP_CTRL_REG + 0x1000), SLEEP_ALLOW_MASK);

  Stage ("poll");
  for (*Polls = 0; *Polls < 100; (*Polls)++) {
    V = MmioRead32 ((UINTN)WCN_SYNC_BASE);
    *InitStatus = V;
    if (V == WCN_BOOT_MAGIC) {
      Stage ("running");
      return EFI_SUCCESS;
    }
    gBS->Stall (20000);
  }

  /* did not come up: hold the CPU in reset again */
  Upd (BTWF_SYS_RST_REG, BTWF_SYS_RST_MASK, BTWF_SYS_RST_MASK);
  Stage ("timeout");
  return EFI_TIMEOUT;
}

STATIC VOID EFIAPI
OnEvent (EFI_EVENT Event, VOID *Context)
{
  WCN_RESULT R;

  if (mDone) {
    return;
  }

  ZeroMem (&R, sizeof (R));
  R.Magic    = 0x4e435750;
  R.FwStatus = (UINT32)LoadFirmware (&R.FwBytes);
  if ((EFI_STATUS)R.FwStatus == EFI_NOT_FOUND) {
    /* no firmware on the ESP: stay completely inert */
    if (Context != NULL) {
      mDone = TRUE;
    }
    return;
  }
  mDone = TRUE;

  if (R.FwStatus == 0) {
    R.BootStatus = (UINT32)BootWcn (&R.InitStatus, &R.Polls);
    CopyMem (R.SyncHead, (VOID *)(UINTN)WCN_SYNC_BASE, sizeof (R.SyncHead));
  }

  DEBUG ((DEBUG_ERROR, "WCN: fw=%r bytes=0x%x boot=%r init=0x%08x polls=%d\n",
          (EFI_STATUS)R.FwStatus, R.FwBytes, (EFI_STATUS)R.BootStatus, R.InitStatus, R.Polls));

  gRT->SetVariable (L"SprdWcnStatus", &mWcnVarGuid,
                    EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                    sizeof (R), &R);
}

EFI_STATUS
EFIAPI
SprdWcnEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   FsEvent;
  VOID        *Reg;

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnEvent, (VOID *)1,
                               &gEfiEventReadyToBootGuid, &mReadyEvent);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnEvent, NULL, &FsEvent);
  if (!EFI_ERROR (Status)) {
    gBS->RegisterProtocolNotify (&gEfiSimpleFileSystemProtocolGuid, FsEvent, &Reg);
  }
  return EFI_SUCCESS;
}
