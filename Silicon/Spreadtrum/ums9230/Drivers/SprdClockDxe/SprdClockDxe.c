/** @file
  SprdClockDxe.c

  Copyright (c) 2026, hxzbaka. All rights reserved.<BR>

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Uefi.h>
#include <Protocol/EFIClock.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseLib.h>
#include "SprdClock.h"

//
// 时钟描述表结构
//
typedef struct {
  CHAR8  *Name;
  UINTN  Id;
  UINTN  GateReg;     // 门控寄存器物理地址
  UINT32 BitMask;     // 对应位掩码
} CLOCK_ENTRY;

//
// 完整时钟表（AON + AP AHB + AP APB）
//
STATIC CLOCK_ENTRY mClockTable[] = {
  {"rc100m_cal", 0, AON_CLK_BASE + 0x0, (1U << 0)},
  {"rfti", 1, AON_CLK_BASE + 0x0, (1U << 1)},
  {"djtag_tck", 2, AON_CLK_BASE + 0x0, (1U << 2)},
  {"djtag", 3, AON_CLK_BASE + 0x0, (1U << 3)},
  {"aux0", 4, AON_CLK_BASE + 0x0, (1U << 4)},
  {"aux1", 5, AON_CLK_BASE + 0x0, (1U << 5)},
  {"aux2", 6, AON_CLK_BASE + 0x0, (1U << 6)},
  {"probe", 7, AON_CLK_BASE + 0x0, (1U << 7)},
  {"mm", 8, AON_CLK_BASE + 0x0, (1U << 9)},
  {"gpu", 9, AON_CLK_BASE + 0x0, (1U << 11)},
  {"mspi", 10, AON_CLK_BASE + 0x0, (1U << 12)},
  {"apcpu_dap", 11, AON_CLK_BASE + 0x0, (1U << 14)},
  {"aon_cssys", 12, AON_CLK_BASE + 0x0, (1U << 15)},
  {"cssys_apb", 13, AON_CLK_BASE + 0x0, (1U << 16)},
  {"cssys_pub", 14, AON_CLK_BASE + 0x0, (1U << 17)},
  {"bus_transmon", 15, AON_CLK_BASE + 0x0, (1U << 19)},
  {"top2wcn", 16, AON_CLK_BASE + 0x0, (1U << 20)},
  {"efuse", 17, AON_CLK_BASE + 0x4, (1U << 0)},
  {"gpio", 18, AON_CLK_BASE + 0x4, (1U << 1)},
  {"mbox", 19, AON_CLK_BASE + 0x4, (1U << 2)},
  {"kpd", 20, AON_CLK_BASE + 0x4, (1U << 3)},
  {"aon_syst", 21, AON_CLK_BASE + 0x4, (1U << 4)},
  {"ap_syst", 22, AON_CLK_BASE + 0x4, (1U << 5)},
  {"aon_tmr", 23, AON_CLK_BASE + 0x4, (1U << 6)},
  {"otg_utmi", 24, AON_CLK_BASE + 0x4, (1U << 8)},
  {"splk", 25, AON_CLK_BASE + 0x4, (1U << 10)},
  {"pin", 26, AON_CLK_BASE + 0x4, (1U << 11)},
  {"ana", 27, AON_CLK_BASE + 0x4, (1U << 12)},
  {"adi_2nd", 28, AON_CLK_BASE + 0x4, (1U << 15)},
  {"apcpu_ts0", 29, AON_CLK_BASE + 0x4, (1U << 17)},
  {"apb_busmon", 30, AON_CLK_BASE + 0x4, (1U << 18)},
  {"aon_iis", 31, AON_CLK_BASE + 0x4, (1U << 19)},
  {"scc", 32, AON_CLK_BASE + 0x4, (1U << 20)},
  {"thm0", 33, AON_CLK_BASE + 0x8, (1U << 0)},
  {"thm1", 34, AON_CLK_BASE + 0x8, (1U << 1)},
  {"thm2", 35, AON_CLK_BASE + 0x8, (1U << 2)},
  {"asim_top", 36, AON_CLK_BASE + 0x8, (1U << 3)},
  {"i2c", 37, AON_CLK_BASE + 0x8, (1U << 7)},
  {"pmu", 38, AON_CLK_BASE + 0x8, (1U << 8)},
  {"adi", 39, AON_CLK_BASE + 0x8, (1U << 9)},
  {"eic", 40, AON_CLK_BASE + 0x8, (1U << 10)},
  {"ap_intc0", 41, AON_CLK_BASE + 0x8, (1U << 11)},
  {"ap_intc1", 42, AON_CLK_BASE + 0x8, (1U << 12)},
  {"ap_intc2", 43, AON_CLK_BASE + 0x8, (1U << 13)},
  {"ap_intc3", 44, AON_CLK_BASE + 0x8, (1U << 14)},
  {"ap_intc4", 45, AON_CLK_BASE + 0x8, (1U << 15)},
  {"ap_intc5", 46, AON_CLK_BASE + 0x8, (1U << 16)},
  {"audcp_intc", 47, AON_CLK_BASE + 0x8, (1U << 17)},
  {"ap_tmr0", 48, AON_CLK_BASE + 0x8, (1U << 22)},
  {"ap_tmr1", 49, AON_CLK_BASE + 0x8, (1U << 23)},
  {"ap_tmr2", 50, AON_CLK_BASE + 0x8, (1U << 24)},
  {"pwm0", 51, AON_CLK_BASE + 0x8, (1U << 25)},
  {"pwm1", 52, AON_CLK_BASE + 0x8, (1U << 26)},
  {"pwm2", 53, AON_CLK_BASE + 0x8, (1U << 27)},
  {"pwm3", 54, AON_CLK_BASE + 0x8, (1U << 28)},
  {"ap_wdg", 55, AON_CLK_BASE + 0x8, (1U << 29)},
  {"apcpu_wdg", 56, AON_CLK_BASE + 0x8, (1U << 30)},
  {"serdes", 57, AON_CLK_BASE + 0x8, (1U << 31)},
  {"arch_rtc", 58, AON_CLK_BASE + 0x18, (1U << 0)},
  {"kpd_rtc", 59, AON_CLK_BASE + 0x18, (1U << 1)},
  {"aon_syst_rtc", 60, AON_CLK_BASE + 0x18, (1U << 2)},
  {"ap_syst_rtc", 61, AON_CLK_BASE + 0x18, (1U << 3)},
  {"aon_tmr_rtc", 62, AON_CLK_BASE + 0x18, (1U << 4)},
  {"eic_rtc", 63, AON_CLK_BASE + 0x18, (1U << 5)},
  {"eic_rtcdv5", 64, AON_CLK_BASE + 0x18, (1U << 6)},
  {"ap_wdg_rtc", 65, AON_CLK_BASE + 0x18, (1U << 7)},
  {"ac_wdg_rtc", 66, AON_CLK_BASE + 0x18, (1U << 8)},
  {"ap_tmr0_rtc", 67, AON_CLK_BASE + 0x18, (1U << 9)},
  {"ap_tmr1_rtc", 68, AON_CLK_BASE + 0x18, (1U << 10)},
  {"ap_tmr2_rtc", 69, AON_CLK_BASE + 0x18, (1U << 11)},
  {"dcxo_lc_rtc", 70, AON_CLK_BASE + 0x18, (1U << 12)},
  {"bb_cal_rtc", 71, AON_CLK_BASE + 0x18, (1U << 13)},
  {"ap_emmc_rtc", 72, AON_CLK_BASE + 0x18, (1U << 14)},
  {"ap_sdio0_rtc", 73, AON_CLK_BASE + 0x18, (1U << 15)},
  {"ap_sdio1_rtc", 74, AON_CLK_BASE + 0x18, (1U << 16)},
  {"ap_sdio2_rtc", 75, AON_CLK_BASE + 0x18, (1U << 17)},
  {"dsi_csi_test", 76, AON_CLK_BASE + 0x138, (1U << 8)},
  {"djtag_tck_aon", 77, AON_CLK_BASE + 0x138, (1U << 9)},
  {"dphy_ref", 78, AON_CLK_BASE + 0x138, (1U << 10)},
  {"dmc_ref", 79, AON_CLK_BASE + 0x138, (1U << 11)},
  {"otg_ref", 80, AON_CLK_BASE + 0x138, (1U << 12)},
  {"tsen", 81, AON_CLK_BASE + 0x138, (1U << 13)},
  {"tmr", 82, AON_CLK_BASE + 0x138, (1U << 14)},
  {"rc100m_ref", 83, AON_CLK_BASE + 0x138, (1U << 15)},
  {"rc100m_fdk", 84, AON_CLK_BASE + 0x138, (1U << 16)},
  {"debounce", 85, AON_CLK_BASE + 0x138, (1U << 17)},
  {"det_32k", 86, AON_CLK_BASE + 0x138, (1U << 18)},
  {"top_cssys", 87, AON_CLK_BASE + 0x13C, (1U << 0)},
  {"ap_axi", 88, AON_CLK_BASE + 0x13C, (1U << 1)},
  {"sdio0_2x", 89, AON_CLK_BASE + 0x13C, (1U << 2)},
  {"sdio0_1x", 90, AON_CLK_BASE + 0x13C, (1U << 3)},
  {"sdio1_2x", 91, AON_CLK_BASE + 0x13C, (1U << 4)},
  {"sdio1_1x", 92, AON_CLK_BASE + 0x13C, (1U << 5)},
  {"sdio2_2x", 93, AON_CLK_BASE + 0x13C, (1U << 6)},
  {"sdio2_1x", 94, AON_CLK_BASE + 0x13C, (1U << 7)},
  {"emmc_2x", 95, AON_CLK_BASE + 0x13C, (1U << 8)},
  {"emmc_1x", 96, AON_CLK_BASE + 0x13C, (1U << 9)},
  {"pll_test", 97, AON_CLK_BASE + 0x13C, (1U << 14)},
  {"cphy_cfg", 98, AON_CLK_BASE + 0x13C, (1U << 15)},
  {"debug_ts", 99, AON_CLK_BASE + 0x13C, (1U << 18)},
  {"access_aud", 100, AON_CLK_BASE + 0x14C, (1U << 0)},
  {"dsi", 101, AP_AHB_CLK_BASE + 0x0, (1U << 0)},
  {"dispc", 102, AP_AHB_CLK_BASE + 0x0, (1U << 1)},
  {"vsp", 103, AP_AHB_CLK_BASE + 0x0, (1U << 2)},
  {"dma_pub", 104, AP_AHB_CLK_BASE + 0x0, (1U << 4)},
  {"dma_sec", 105, AP_AHB_CLK_BASE + 0x0, (1U << 5)},
  {"sim0", 106, AP_APB_CLK_BASE + 0x0, (1U << 0)},
  {"iis0", 107, AP_APB_CLK_BASE + 0x0, (1U << 1)},
  {"iis1", 108, AP_APB_CLK_BASE + 0x0, (1U << 2)},
  {"iis2", 109, AP_APB_CLK_BASE + 0x0, (1U << 3)},
  {"apb_reg", 110, AP_APB_CLK_BASE + 0x0, (1U << 4)},
  {"spi0", 111, AP_APB_CLK_BASE + 0x0, (1U << 5)},
  {"spi1", 112, AP_APB_CLK_BASE + 0x0, (1U << 6)},
  {"spi2", 113, AP_APB_CLK_BASE + 0x0, (1U << 7)},
  {"spi3", 114, AP_APB_CLK_BASE + 0x0, (1U << 8)},
  {"i2c0", 115, AP_APB_CLK_BASE + 0x0, (1U << 9)},
  {"i2c1", 116, AP_APB_CLK_BASE + 0x0, (1U << 10)},
  {"i2c2", 117, AP_APB_CLK_BASE + 0x0, (1U << 11)},
  {"i2c3", 118, AP_APB_CLK_BASE + 0x0, (1U << 12)},
  {"i2c4", 119, AP_APB_CLK_BASE + 0x0, (1U << 13)},
  {"uart0", 120, AP_APB_CLK_BASE + 0x0, (1U << 14)},
  {"uart1", 121, AP_APB_CLK_BASE + 0x0, (1U << 15)},
  {"uart2", 122, AP_APB_CLK_BASE + 0x0, (1U << 16)},
  {"sim0_32k", 123, AP_APB_CLK_BASE + 0x0, (1U << 17)},
  {"spi0_lfin", 124, AP_APB_CLK_BASE + 0x0, (1U << 18)},
  {"spi1_lfin", 125, AP_APB_CLK_BASE + 0x0, (1U << 19)},
  {"spi2_lfin", 126, AP_APB_CLK_BASE + 0x0, (1U << 20)},
  {"spi3_lfin", 127, AP_APB_CLK_BASE + 0x0, (1U << 21)},
  {"sdio0", 128, AP_APB_CLK_BASE + 0x0, (1U << 22)},
  {"sdio1", 129, AP_APB_CLK_BASE + 0x0, (1U << 23)},
  {"sdio2", 130, AP_APB_CLK_BASE + 0x0, (1U << 24)},
  {"emmc", 131, AP_APB_CLK_BASE + 0x0, (1U << 25)},
  {"i2c5", 132, AP_APB_CLK_BASE + 0x0, (1U << 26)},
  {"i2c6", 133, AP_APB_CLK_BASE + 0x0, (1U << 27)},
  {"axi_regu", 134, AP_APB_CLK_BASE + 0x0, (1U << 28)},
  {"ce_sec", 135, AP_APB_CLK_BASE + 0x0, (1U << 30)},
  {"ce_pub", 136, AP_APB_CLK_BASE + 0x0, (1U << 31)},
  {"ufs", 137, AP_APB_CLK_BASE + 0xC, (1U << 0)},
  {"ufs_reg", 138, AP_APB_CLK_BASE + 0xC, (1U << 1)},
  {"ckg", 139, AP_APB_CLK_BASE + 0xC, (1U << 2)},
  {"eic_debounce", 140, AON_CLK_BASE + 0x8, (1U << 10)},
};

STATIC UINTN mNumClocks = sizeof(mClockTable) / sizeof(CLOCK_ENTRY);

//
// 根据名称查找时钟条目
//
STATIC
CLOCK_ENTRY *
FindClockByName (
  IN CONST CHAR8 *Name
  )
{
  UINTN i;
  for (i = 0; i < mNumClocks; i++) {
    if (AsciiStrCmp (Name, mClockTable[i].Name) == 0) {
      return &mClockTable[i];
    }
  }
  return NULL;
}

//
// 根据 ID 查找时钟条目（ID 即索引）
//
STATIC
CLOCK_ENTRY *
FindClockById (
  IN UINTN ClockId
  )
{
  if (ClockId < mNumClocks) {
    return &mClockTable[ClockId];
  }
  return NULL;
}

//
// 实现协议接口函数
//
EFI_STATUS
EFIAPI
SprdClockGetId (
  IN  EFI_CLOCK_PROTOCOL *This,
  IN  CONST CHAR8        *ClockName,
  OUT UINTN              *ClockId
  )
{
  CLOCK_ENTRY *Clock = FindClockByName (ClockName);
  if (Clock == NULL) {
    return EFI_NOT_FOUND;
  }
  *ClockId = Clock->Id;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SprdClockEnable (
  IN EFI_CLOCK_PROTOCOL *This,
  IN UINTN              ClockId
  )
{
  CLOCK_ENTRY *Clock = FindClockById (ClockId);
  UINT32       Val;

  if (Clock == NULL) {
    return EFI_NOT_FOUND;
  }

  MmioWrite32 (Clock->GateReg + 0x1000, Clock->BitMask);
  Val = 0;
  (VOID)Val;

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SprdClockDisable (
  IN EFI_CLOCK_PROTOCOL *This,
  IN UINTN              ClockId
  )
{
  CLOCK_ENTRY *Clock = FindClockById (ClockId);
  UINT32       Val;

  if (Clock == NULL) {
    return EFI_NOT_FOUND;
  }

  MmioWrite32 (Clock->GateReg + 0x2000, Clock->BitMask);
  Val = 0;
  (VOID)Val;

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SprdClockIsEnabled (
  IN  EFI_CLOCK_PROTOCOL *This,
  IN  UINTN              ClockId,
  OUT BOOLEAN            *IsEnabled
  )
{
  CLOCK_ENTRY *Clock = FindClockById (ClockId);

  if (Clock == NULL || IsEnabled == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *IsEnabled = (MmioRead32 (Clock->GateReg) & Clock->BitMask) != 0;
  return EFI_SUCCESS;
}

//
// 未实现的功能统一返回不支持
//
STATIC EFI_STATUS EFIAPI Unsupported (VOID) { return EFI_UNSUPPORTED; }

//
// 构建协议实例
//
STATIC EFI_CLOCK_PROTOCOL mClockProtocol = {
  .Version                     = EFI_CLOCK_PROTOCOL_VERSION,
  .GetClockID                  = SprdClockGetId,
  .EnableClock                 = SprdClockEnable,
  .DisableClock                = SprdClockDisable,
  .IsClockEnabled              = SprdClockIsEnabled,
  .IsClockOn                   = (EFI_CLOCK_IS_ON)Unsupported,
  .SetClockFreqHz              = (EFI_CLOCK_SET_FREQ_HZ)Unsupported,
  .GetClockFreqHz              = (EFI_CLOCK_GET_FREQ_HZ)Unsupported,
  .CalcClockFreqHz             = (EFI_CLOCK_CALC_FREQ_HZ)Unsupported,
  .SelectExternalSource        = (EFI_CLOCK_SELECT_EXTERNAL_SOURCE)Unsupported,
  .GetClockPowerDomainID       = (EFI_POWER_DOMAIN_GET_ID)Unsupported,
  .EnableClockPowerDomain      = (EFI_POWER_DOMAIN_ENABLE)Unsupported,
  .DisableClockPowerDomain     = (EFI_POWER_DOMAIN_DISABLE)Unsupported,
  .EnterLowPowerMode           = (EFI_CLOCK_ENTER_LOW_POWER_MODE)Unsupported,
  .ExitLowPowerMode            = (EFI_CLOCK_EXIT_LOW_POWER_MODE)Unsupported,
  .SetClockDivider             = (EFI_CLOCK_SET_CLOCK_DIVIDER)Unsupported,
  .ResetClock                  = (EFI_CLOCK_RESET)Unsupported,
  .GetMaxPerfLevel             = (EFI_GET_MAX_PERF_LEVEL)Unsupported,
  .GetMinPerfLevel             = (EFI_GET_MIN_PERF_LEVEL)Unsupported,
  .GetCpuPerfLevelFrequency    = (EFI_GET_CPU_PERF_LEVEL_FREQUENCY)Unsupported,
  .SetCpuPerfLevel             = (EFI_SET_CPU_PERF_LEVEL)Unsupported,
  .GetCpuPerfLevel             = (EFI_GET_CPU_PERF_LEVEL)Unsupported,
  .GetCPUFrequencyLevels       = (EFI_GET_CPU_FREQUENCY_LEVELS)Unsupported,
  .GetCPUFrequencyPlan         = (EFI_GET_CPU_FREQUECNY_PLAN)Unsupported,
  .SetCPUFrequency             = (EFI_SET_CPU_FREQUENCY)Unsupported,
  .GetCPUFrequency             = (EFI_GET_CPU_FREQUENCY)Unsupported,
  .PostInit                    = (EFI_CLOCK_POST_INIT)Unsupported,
  .GetClockDividerID           = (EFI_CLOCK_DIVIDER_GET_ID)Unsupported,
  .ResetClockBranch            = (EFI_CLOCK_RESET_BRANCH)Unsupported,
  .InvertClock                 = (EFI_CLOCK_INVERT)Unsupported,
  .MeasureFreqHz               = (EFI_CLOCK_MEASURE_FREQ_HZ)Unsupported,
  .GetID                       = (EFI_GET_ID)Unsupported,
};

/**
  SprdClockDxe 入口函数，安装 EFI_CLOCK_PROTOCOL。
**/
EFI_STATUS
EFIAPI
SprdClockDxeInitialize (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  EFI_STATUS Status;
  EFI_HANDLE Handle = NULL;

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiClockProtocolGuid,
                  &mClockProtocol,
                  NULL
                  );
  ASSERT_EFI_ERROR (Status);

  DEBUG ((DEBUG_ERROR, "[SprdClockDxe] Clock protocol installed\n"));
  return Status;
}