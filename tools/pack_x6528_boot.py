#!/usr/bin/env python3
"""Pack BootShim + UEFI FD into the stock X6528 boot image.

The stock image uses Android boot header v4 with a 38 MiB kernel region.
We keep every header field, ramdisk, DTB, vbmeta and AVB footer byte-identical
and replace only the padded kernel region with BootShim.bin || UEFI.fd.
"""

import argparse
import struct
import sys
from pathlib import Path

PAGE = 0x1000
KERNEL_OFF = PAGE
HEADER_MAGIC = b"ANDROID!"
ARM64_MAGIC = b"ARMd"
FD_SIZE = 0x00586000


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) // alignment * alignment


def die(message: str) -> "NoReturn":
    print(f"error: {message}", file=sys.stderr)
    raise SystemExit(1)


def main() -> None:
    repo = Path(__file__).resolve().parent.parent
    parser = argparse.ArgumentParser()
    parser.add_argument("--stock", type=Path, default=repo.parent / "boot-x6528.img")
    parser.add_argument("--bootshim", type=Path, default=repo / "tools/BootShim/BootShim.bin")
    parser.add_argument(
        "--fd",
        type=Path,
        default=repo / "workspace/Build/x6528/RELEASE_CLANG38/FV/UMS9230_UEFI.fd",
    )
    parser.add_argument("--output", type=Path, default=repo.parent / "boot-x6528-uefi.img")
    args = parser.parse_args()

    for path in (args.stock, args.bootshim, args.fd):
        if not path.is_file():
            die(f"missing input: {path}")

    stock = bytearray(args.stock.read_bytes())
    bootshim = args.bootshim.read_bytes()
    fd = args.fd.read_bytes()

    if stock[:8] != HEADER_MAGIC:
        die("stock image has no Android boot magic")

    kernel_size = struct.unpack_from("<I", stock, 0x08)[0]
    ramdisk_size = struct.unpack_from("<I", stock, 0x0C)[0]
    header_version = struct.unpack_from("<I", stock, 0x28)[0]
    header_size = struct.unpack_from("<I", stock, 0x14)[0]

    if header_version != 4 or header_size != 0x630:
        die(f"unexpected boot header: version={header_version} size=0x{header_size:x}")
    if bootshim[0x38:0x3C] != ARM64_MAGIC:
        die("BootShim.bin has no ARMd magic at 0x38")
    if len(fd) > FD_SIZE:
        die(f"UEFI FD exceeds {FD_SIZE:#x} bytes: {len(fd):#x}")

    payload = bootshim + fd
    if len(payload) > kernel_size:
        die(f"payload {len(payload):#x} exceeds kernel region {kernel_size:#x}")

    kernel_region_size = align_up(kernel_size, PAGE)
    region_end = KERNEL_OFF + kernel_region_size
    if region_end > len(stock):
        die("stock image is shorter than its kernel region")

    # Preserve the entire image and overwrite only the padded kernel region.
    stock[KERNEL_OFF:region_end] = payload.ljust(kernel_region_size, b"\x00")
    args.output.write_bytes(stock)

    print(f"stock kernel region : {kernel_size:#x} bytes")
    print(f"stock ramdisk       : {ramdisk_size:#x} bytes")
    print(f"BootShim            : {len(bootshim):#x} bytes")
    print(f"UEFI FD             : {len(fd):#x} bytes")
    print(f"packed kernel       : {len(payload):#x} bytes")
    print(f"output              : {args.output} ({len(stock):#x} bytes)")


if __name__ == "__main__":
    main()
