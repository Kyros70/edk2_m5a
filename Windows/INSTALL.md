# Windows 10 ARM64 on the Freeyond M5A (prebuilt image + auto installer)

Flow and large parts of the scripts come from Seuj09/edk2-sprd (X6525 Windows 11 install).

1. Run **Build and sign Windows drivers (ARM64)** (needs to be green).
2. Run **Build Windows 10 ARM64 install image (M5A)**. It takes a while and publishes a release
   (default tag `win10-arm64-m5a`) with `install.swm`, `install2.swm`, ... and `install_win10.cmd`.
   Drivers (UFS + touch) are already injected, OOBE is skipped, user `M5A` with an empty password logs in by itself.
3. Run **Build WinPE ARM64 ESP image** with `wim_index` = 1 and flash it to `winesp`.
4. Partitions: `winesp` (FAT32, EFI System type) and `winos` (NTFS, about 25 GB or more, room for the 3-5 GB swm files plus the installed system). Format them from the PC in mass-storage mode.
   Run `tools/gptfix.py` first if Windows marks the disk Offline.
5. Copy every `install*.swm` and `install_win10.cmd` from the release to the root of the `winos` partition.
6. Boot the WinPE. It finds `install_win10.cmd` by itself, applies the image to `winos`, writes the boot files to `winesp` with bcdboot, sets the BCD flags and reboots into Windows 10.

Do not use Device Manager's "Update driver" on the UFS or touch devices (Seuj09 got a BSOD that way on Windows 11). Automatic driver updates through Windows Update are turned off in the image.

## Windows 11 (same method)

Run **Build Windows 11 ARM64 install image (M5A)** instead of the Windows 10 one (same inputs; default UUP build is
Windows 11 23H2 22631 ARM64, the same one Seuj09/edk2-sprd uses; default tag `win11-arm64-m5a`). It publishes
`install*.swm` and `install_win10.cmd` (the script keeps that name on purpose, so the Windows 10 WinPE ESP image
installs it unchanged: DISM applies a newer image from an older WinPE and bcdboot is run from the applied system).
Steps 3 to 6 above are identical. The image has OOBE skipped (BypassNRO + unattend), the UFS and touch drivers injected,
and the same BCD flags. Battery, power button and the audio probe drivers are injected too (the image skips any that failed to build).
