[Defines]
  VENDOR_NAME                    = FreeYond
  PLATFORM_NAME                  = m5a
  PLATFORM_GUID                  = 3c1f0a74-6b2d-4e88-9a15-0f7d2c8b3e61
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Platform/Spreadtrum/ums9230/ums9230.fdf
  DEVICE_DXE_FV_COMPONENTS       = Platform/FreeYond/ums9230/m5a/m5a.fdf.inc
  DEFINE USE_CUSTOM_FBDXE          = TRUE

!include Platform/Spreadtrum/ums9230/ums9230.dsc

[BuildOptions.common]
  GCC:*_*_AARCH64_CC_FLAGS = -DLOW_RAM

[PcdsFixedAtBuild.common]
  # RELEASE by default filters everything except DEBUG_ERROR. Keep all levels
  # so the framebuffer serial lib paints progress text on the M5A panel.
  gEfiMdePkgTokenSpaceGuid.PcdDebugPropertyMask|0x0f
  gEfiMdePkgTokenSpaceGuid.PcdDebugPrintErrorLevel|0x80000002

  # 500 ms per printed line keeps the single ASSERT line on screen.
  gSprdTokenSpaceGuid.PcdMipiFrameBufferDelay|0

  # NT36528 DJN panel from the base port DTBO dump: hactive 0x2d0, vactive 0x64c
  gSprdTokenSpaceGuid.PcdMipiFrameBufferWidth|720
  gSprdTokenSpaceGuid.PcdMipiFrameBufferHeight|1612

  gRenegadePkgTokenSpaceGuid.PcdDeviceVendor|"Unisoc"
  gRenegadePkgTokenSpaceGuid.PcdDeviceProduct|"M5A"
  gRenegadePkgTokenSpaceGuid.PcdDeviceCodeName|"M5A"

  gSprdTokenSpaceGuid.PcdMipiDisplayInitialized|FALSE

[PcdsPatchableInModule.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|0
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|0
