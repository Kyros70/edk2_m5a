# SoC DXE drivers
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdClockDxe/SprdClockDxe.inf
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdGpioDxe/SprdGpioDxe.inf
  INF Platform/Infinix/ums9230/x6528/Drivers/SprdButtonDxe/SprdButtonDxe.inf
  INF Silicon/Spreadtrum/ums9230/Drivers/ChiponeTouchDxe/ChiponeTouchDxe.inf
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdUfsDxe/SprdUfsDxe.inf
  INF Silicon/Spreadtrum/ums9230/Drivers/AndroidSlotBApp/AndroidSlotBApp.inf
  # Produces gSprdDisplayReadyProtocolGuid, required by SimpleFbDxe.
  INF Silicon/Spreadtrum/ums9230/Drivers/SprdDisplayDxe/SprdDisplayDxe.inf

  # SD card support (SdDxe for SDHCI, DiskIo/Partition/FAT already in SprdCommonDsc.inc)
  INF MdeModulePkg/Bus/Sd/SdDxe/SdDxe.inf
