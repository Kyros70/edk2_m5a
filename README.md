# EDK2 UEFI firmware for Spreadtrum/Unisoc platforms

![banner_wide_dark](https://user-images.githubusercontent.com/17036722/199902341-b086ec31-8d5c-4766-953a-8b9e1492de8b.png)

![GitHub Downloads](https://img.shields.io/github/downloads/hxzbaka/edk2-sprd/total)
![GitHub Release](https://img.shields.io/github/v/release/hxzbaka/edk2-sprd?include_prereleases)

> [!WARNING]
> Due to power management limitations, Windows currently only can run on a single core. Please set `numproc 1` in BCD.

## Description

This repository provides an EDK2 UEFI environment for Spreadtrum/Unisoc SoCs.

It can be used as a boot manager for multi-booting mainline Linux and Android, as well as Windows on certain SoCs.

This project is based on [edk2-msm](https://github.com/edk2-porting/edk2-msm).

See [Socs.md](Socs.md) for chip compatibility.

## Acknowledgements
- Renegade Project's [edk2-msm](https://github.com/edk2-porting/edk2-msm)
- Gustave Monce and his [SurfaceDuoPkg](https://github.com/WOA-Project/SurfaceDuoPkg)
- [DuoWoa Project](https://github.com/WOA-Project)
- [EFIDroid](https://github.com/efidroid)
- [Ben (Bingxing) Wang](https://github.com/imbushuo/)
- [Lumia950XLPkg](https://github.com/WOA-Project/Lumia950XLPkg)
- BigfootACA and his [SimpleInit](https://github.com/BigfootACA/simple-init) and [LinuxSimpleMassStorage](https://github.com/BigfootACA/linux-simple-mass-storage)
- fxsheep and his original edk2-sagit
- All the developers and members of [Renegade Project](https://github.com/edk2-porting/) for their efforts, equipment, valuable documents, and more

## License
Except for the GPLDriver directory and Sprd-specific drivers, all code is licensed under the BSD 2-Clause license. The GPL drivers are licensed under the GPLv2 license.

## X6528/B (Infinix Hot 40i / UMS9230) build steps

This tree targets Infinix Hot 40i `X6528` on Unisoc `UMS9230` / Tiger T606. The packer replaces only the padded kernel region of the stock boot image; the boot header, ramdisk, DTB and AVB footer stay byte-for-byte identical.

### 1. Put the stock image at the repo root

Copy the original `boot-x6528.img` into the repository root. The workflow validates it before building:

- size must be `0x04000000`
- magic must be `ANDROID!`
- header version `4`, header size `0x630`

### 2. Build with GitHub Actions (recommended)

Upload this source tree (with `boot-x6528.img` at the root) to a GitHub repository. The workflow in `.github/workflows/build-x6528.yml` runs on push to `main`/`master` or via `workflow_dispatch`.

It installs `build-essential python3 python3-pip uuid-dev libssl-dev device-tree-compiler clang lld llvm acpica-tools`, prepares `rootfs_data.o`, builds the firmware with:

```bash
./build.sh --device x6528 --skip-rootfs-gen
```

then packs and verifies with:

```bash
python3 tools/pack_x6528_boot.py \
  --stock boot-x6528.img \
  --bootshim tools/BootShim/BootShim.bin \
  --fd workspace/Build/x6528/RELEASE_CLANG38/FV/UMS9230_UEFI.fd \
  --output boot-x6528-uefi.img
```

The artifact `boot-x6528-uefi` contains the final `boot-x6528-uefi.img`.

To publish a release, run `.github/workflows/publish-x6528.yml` with `workflow_dispatch`, or push a `v*` tag. It rebuilds from source, verifies the packed image, creates `boot-x6528-uefi.zip` and `x6528-source.zip`, writes `SHA256SUMS`, uploads the `x6528-release` artifact, and publishes or updates the GitHub Release. The repository needs `contents: write` permission for the release step.

### 3. Build locally (Linux / WSL / MSYS2)

Dependencies:

```bash
sudo apt-get install -y build-essential python3 python3-pip \
  uuid-dev libssl-dev device-tree-compiler clang lld llvm acpica-tools
```

Export the toolchain paths (adjust if your LLVM lives elsewhere):

```bash
export CLANG38_BIN=/usr/bin/
export CROSS_COMPILE=llvm-
```

Prepare the rootfs object and build:

```bash
clang -target aarch64-linux-gnu -c \
  GPLDrivers/Library/SimpleInit/build/rootfs_data.S \
  -o GPLDrivers/Library/SimpleInit/build/rootfs_data.o

./build.sh --device x6528 --skip-rootfs-gen
```

Pack:

```bash
python3 tools/pack_x6528_boot.py \
  --stock boot-x6528.img \
  --bootshim tools/BootShim/BootShim.bin \
  --fd workspace/Build/x6528/RELEASE_CLANG38/FV/UMS9230_UEFI.fd \
  --output boot-x6528-uefi.img
```

Successful output ends with `- Done -` and `Build done: .../uefi-x6528-kernel`. The FD is `0x586000` bytes and the FV log shows `FVMAIN_COMPACT [99%Full] 5791744 total, 5785224 used`. Add `-u` to `build.sh` for UART1 debug output. The default `x6528.dsc` keeps `PcdDebugPrintErrorLevel=0x80000002`, `PcdMipiFrameBufferDelay=500000`, and `SCALE_FACTOR=3` in `font5x12.h` for readable error-only framebuffer output. The PrePi HOB heap is `PcdUefiMemPoolBase=0x80E10000` with `PcdUefiMemPoolSize=0x032F0000`; `FDT`, `Initrd`, `VarStore`, and `RebootEscrow` live above it at `0x90000000` and up. `CoreDisplayMissingArchProtocols()` is called unconditionally in `DxeMain.c`, `DXE_STATUS_CHECKPOINT` prints `DXE CHK <line> <status>` before DXE asserts, and `PREPI_STATUS_CHECKPOINT` prints `PREPI CHK <line> <name> <status>` before early PrePi asserts.

### 4. Verify the packed image

```bash
python3 - <<'PY'
import struct
from pathlib import Path

stock = Path("boot-x6528.img").read_bytes()
packed = Path("boot-x6528-uefi.img").read_bytes()
kernel_size = struct.unpack_from("<I", stock, 0x08)[0]
region_end = 0x1000 + ((kernel_size + 0xfff) & ~0xfff)

assert len(packed) == len(stock)
assert packed[:0x1000] == stock[:0x1000]
assert packed[region_end:] == stock[region_end:]
assert packed[0x1038:0x103c] == b"ARMd"
print("packed OK")
PY
```

### 5. Flash for testing

```bash
fastboot flash boot boot-x6528-uefi.img
fastboot reboot
```

The X6528 memory map must keep every descriptor base and length 4 KiB aligned. An unaligned MMIO entry makes SEC print `Error: Failed to enable MMU: <status>` at boot. The terminator entry is the only zero-length descriptor.

Keep a backup of the original boot image before flashing.
