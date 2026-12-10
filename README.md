# EDK2 UEFI and Windows on ARM for the FreeYond M5A (Unisoc UMS9230)

![banner_wide_dark](https://user-images.githubusercontent.com/17036722/199902341-b086ec31-8d5c-4766-953a-8b9e1492de8b.png)

UEFI firmware, Windows drivers and install images for the FreeYond M5A (`ums9230_1h10`, Unisoc UMS9230 / Tiger T606, 8 GB RAM, UFS).
It boots a full Windows 10 or Windows 11 ARM64 from the internal storage, with all 8 CPU cores (6x Cortex-A55 + 2x Cortex-A75) online.

Based on [edk2-sprd](https://github.com/hxzbaka/edk2-sprd) and [edk2-msm](https://github.com/edk2-porting/edk2-msm). Large parts of the Windows work come from [Seuj09/edk2-sprd](https://github.com/Seuj09/edk2-sprd). Chip compatibility of the base project is listed in [Socs.md](Socs.md).

## Status

| Area | State |
| --- | --- |
| UEFI, Simple Init menu, boot manager | works |
| UFS storage (SprdUfsDxe in UEFI, SprdUfs in Windows) | works |
| CPU | all 8 cores online in Windows |
| Restart and shut down | work |
| Touch (Chipone ICNL9916 over SPI, firmware download) | works, a bit finicky near the edges |
| Power button | works (also toggles the display) |
| Backlight and the Windows brightness slider | works |
| Battery (SC2730 PMIC / FGU) | works |
| Windows 10 and Windows 11 ARM64 | boot to the desktop |
| Audio | in progress: the audio DSP boots in UEFI, the Windows driver is a probe for now |
| GPU | UEFI stage 1 bring-up only, Windows uses the basic display driver (no 3D) |

## Repository layout

- `Platform/FreeYond/ums9230`: the board package and device descriptions (memory map, ACPI, device tree)
- `Silicon/Spreadtrum/ums9230`: UEFI drivers (UFS, display, touch, GPIO, clocks, USB, AGDSP audio DSP, GPU) and the ACPI tables
- `Platform/RenegadePkg`: boot manager and platform glue
- `GPLDrivers`: Simple Init (the boot menu with touch)
- `Windows`: Windows ARM64 drivers (`ChiponeTouch`, `SprdUfs`, `SprdBatt`, `SprdPwrKey`, `SprdAudio`), the WinPE installer scripts and [INSTALL.md](Windows/INSTALL.md)
- `tools`: partition fixer, boot image packers and helpers
- `.github/workflows`: everything is built in GitHub Actions, nothing needs a local build

## Building the UEFI

Run **Build M5A UEFI (AnyKernel3 zip)** (`build-m5a-ak3.yml`). It publishes a `uefi-m5a-N` release with an AnyKernel3 zip. Flash the zip in TWRP.
Flash it again after any change to the UEFI or the ACPI tables.

## Windows drivers

Run **Build and sign Windows drivers (ARM64)** (`build-win-drivers.yml`). It has two jobs:

1. `build` compiles the drivers on Linux (clang, lld-link and the WDK from NuGet) and publishes `touch-driver-N`.
2. `sign` catalogs and test-signs them and publishes `m5a-drivers-signed`.

To install the drivers into an existing Windows, copy every file of `m5a-drivers-signed` to one folder and run `install_m5a_drivers.cmd` as administrator. The install images already contain them.

## Installing Windows

1. Run **Build and sign Windows drivers (ARM64)**.
2. Run **Build Windows 11 ARM64 install image (M5A)** or **Build Windows 10 ARM64 install image (M5A)**. Set the `numproc` input to `8` to use all cores. The release holds `install*.swm` and `install_win10.cmd`.
3. Run **Build WinPE ARM64 ESP image** with `wim_index` 2 and flash it to the `winesp` partition.
4. Partitions on the UFS: `winesp` (FAT32 ESP) and `winos` (NTFS, 25 GB or more). Run `tools/gptfix.py` if Windows marks the disk offline.
5. Copy every `install*.swm` and `install_win10.cmd` to the root of `winos`.
6. Boot the WinPE. It applies the image, runs bcdboot, sets the BCD flags and reboots into Windows.

Details and troubleshooting are in [Windows/INSTALL.md](Windows/INSTALL.md). Do not use Device Manager's Update driver on the UFS or touch devices.

## Acknowledgements

- Renegade Project's [edk2-msm](https://github.com/edk2-porting/edk2-msm)
- [Seuj09](https://github.com/Seuj09) and his [edk2-sprd](https://github.com/Seuj09/edk2-sprd): the Windows install flow, SMP work and the UFS, touch and battery drivers
- [hxzbaka/edk2-sprd](https://github.com/hxzbaka/edk2-sprd) and SPEEDFIRE7's Hot 40i port of edk2-sprd, the base of this tree
- Gustave Monce and his [SurfaceDuoPkg](https://github.com/WOA-Project/SurfaceDuoPkg), the [DuoWoa Project](https://github.com/WOA-Project) and [Lumia950XLPkg](https://github.com/WOA-Project/Lumia950XLPkg)
- [EFIDroid](https://github.com/efidroid) and [Ben (Bingxing) Wang](https://github.com/imbushuo/)
- BigfootACA and his [SimpleInit](https://github.com/BigfootACA/simple-init) and [LinuxSimpleMassStorage](https://github.com/BigfootACA/linux-simple-mass-storage)
- fxsheep and his original edk2-sagit
- All the developers and members of the [Renegade Project](https://github.com/edk2-porting/)

## License

Except for the GPLDrivers directory and the Sprd-specific drivers, all code is licensed under the BSD 2-Clause license. The GPL drivers are licensed under the GPLv2 license.
