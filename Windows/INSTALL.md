# Windows 10 ARM64 on the Freeyond M5A (prebuilt image + auto installer)

Flow and large parts of the scripts come from Seuj09/edk2-sprd (X6525 Windows 11 install).

1. Run **Build Windows drivers (ARM64)** (needs to be green).
2. Run **Build Windows 10 ARM64 install image (M5A)**. It takes a while and publishes a release
   (default tag `win10-arm64-m5a`) with `install.swm`, `install2.swm`, ... and `install_win10.cmd`.
   Drivers (UFS + touch) are already injected, OOBE is skipped, user `M5A` with an empty password logs in by itself.
3. Run **Build WinPE ARM64 ESP image** with `wim_index` = 1 and flash it to `winesp`.
4. Partitions: `winesp` (FAT32, EFI System type) and `windows` (NTFS, about 25 GB or more, room for the 3-5 GB swm files plus the installed system). Format them from the PC in mass-storage mode.
   Run `tools/gptfix.py` first if Windows marks the disk Offline.
5. Copy every `install*.swm` and `install_win10.cmd` from the release to the root of the `windows` partition.
6. Boot the WinPE. It finds `install_win10.cmd` by itself, applies the image to `windows`, writes the boot files to `winesp` with bcdboot, sets the BCD flags and reboots into Windows 10.

Do not use Device Manager's "Update driver" on the UFS or touch devices (Seuj09 got a BSOD that way on Windows 11). Automatic driver updates through Windows Update are turned off in the image.
