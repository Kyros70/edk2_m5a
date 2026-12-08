## @file
#
#  Copyright (c) 2011-2015, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2016, Intel Corporation. All rights reserved.
#  Copyright (c) 2018 - 2019, Bingxing Wang. All rights reserved.
#  Copyright (c) 2022, Xilin Wu. All rights reserved.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################

[Defines]
  SOC_PLATFORM            = ums9230
  USE_PHYSICAL_TIMER      = TRUE

!include Silicon/Spreadtrum/SprdPkg/SprdCommonDsc.inc

[PcdsFixedAtBuild.common]
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000         # Starting address
  gArmTokenSpaceGuid.PcdSystemMemorySize|0xBDFA0000         # Limit to 4GB Size here

  # ums9230 / T606: GIC + arch timer from ums9230.dtsi (sc2730 AON timer)
  gArmTokenSpaceGuid.PcdCpuVectorBaseAddress|0x807c0000
  gArmTokenSpaceGuid.PcdArmArchTimerFreqInHz|26000000
  gArmTokenSpaceGuid.PcdArmArchTimerSecIntrNum|29
  gArmTokenSpaceGuid.PcdArmArchTimerIntrNum|30
  gArmTokenSpaceGuid.PcdGicDistributorBase|0x10000000
  gArmTokenSpaceGuid.PcdGicRedistributorsBase|0x10040000

  gEfiMdeModulePkgTokenSpaceGuid.PcdAcpiDefaultOemRevision|0x00000850
  gEmbeddedTokenSpaceGuid.PcdPrePiStackBase|0x80610000      # UEFI Stack
  gEmbeddedTokenSpaceGuid.PcdPrePiStackSize|0x00040000      # 256K stack
  gEmbeddedTokenSpaceGuid.PcdPrePiCpuIoSize|44

  gSprdTokenSpaceGuid.PcdUefiMemPoolBase|0x80E10000         # DXE Heap base address
  gSprdTokenSpaceGuid.PcdUefiMemPoolSize|0x032F0000         # HOB heap must fit decompressed FV + DXE
  # PcdUefiMemPoolSize set conditionally above
  gSprdTokenSpaceGuid.PcdMipiFrameBufferAddress|0x9e000000

  gArmPlatformTokenSpaceGuid.PcdCoreCount|8
  gArmPlatformTokenSpaceGuid.PcdClusterCount|2

  #
  # USB Mass Storage
  #
   gSprdTokenSpaceGuid.UsbMassStorage|TRUE

  #
  # SimpleInit
  #
  gSimpleInitTokenSpaceGuid.PcdDeviceTreeStore|0x90400000
  gSimpleInitTokenSpaceGuid.PcdLoggerdUseConsole|FALSE

 #
 # Uart
 #
  gSprdTokenSpaceGuid.PcdDebugUartPortBase|0x200b0000

  gSprdTokenSpaceGuid.PcdMipiFrameBufferPixelBpp|32

[LibraryClasses.common]
  # Reset / power off through the SC2730 PMIC (PSCI SYSTEM_RESET/OFF are not implemented by the Unisoc firmware)
  ResetSystemLib|Silicon/Spreadtrum/ums9230/Library/SprdPmicResetSystemLib/SprdPmicResetSystemLib.inf
  # Ported from SurfaceDuoPkg
  AslUpdateLib|Silicon/Spreadtrum/SprdPkg/Library/DxeAslUpdateLib/DxeAslUpdateLib.inf

  PlatformMemoryMapLib|Silicon/Spreadtrum/ums9230/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.inf
  PlatformPeiLib|Silicon/Spreadtrum/ums9230/Library/PlatformPeiLib/PlatformPeiLib.inf
  PlatformPrePiLib|Silicon/Spreadtrum/ums9230/Library/PlatformPrePiLib/PlatformPrePiLib.inf
  SpdPlatformDevicesLib|Silicon/Spreadtrum/ums9230/Library/SpdPlatformDevicesLib/SpdPlatformDevicesLib.inf
  SOCSmbiosInfoLib|Silicon/Spreadtrum/ums9230/Library/SOCSmbiosInfoLib/SOCSmbiosInfoLib.inf

[Components.common]
!include Platform/Spreadtrum/ums9230/dxe.dsc.inc  