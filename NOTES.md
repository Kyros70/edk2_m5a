# edk2_m5a — UEFI bring-up notes for FreeYond M5A (UMS9230)

Base: https://github.com/SPEEDFIRE7/edk2_X6528 (Infinix Hot 40i X6528 port of edk2-sprd), full tree included, with the M5A memory map applied.

## Symptom (photo of M5A screen)
- `PREPI CHK 137 DecompressFirstFv Out of Resources` (Pi.c)
- `PREPI CHK 142 LoadDxeCoreFromFv Not Found`
- `PREPI CHK 158 LoadDxeCoreFromFv returned`

## Code path
- Pi.c: PrePiMain -> DecompressFirstFv() -> LoadDxeCoreFromFv()
- EmbeddedPkg PrePiLib FwVol.c returns EFI_OUT_OF_RESOURCES when AllocatePages() returns NULL for scratch/dst buffer of the compressed FvMain.
- PrePiMemoryAllocationLib allocates downward from HOB EfiFreeMemoryTop; NULL when request > free.
- Heap = PcdUefiMemPoolBase 0x80E10000 + PcdUefiMemPoolSize 0x032F0000 (ends 0x84100000), minus 0x40000 stack.
- LoadDxeCoreFromFv Not Found is a consequence (FvMain never decompressed).
- Still to confirm: uncompressed size reported by the compressed section vs ~50 MB free heap.

## M5A facts (from device)
- cmdline: androidboot.ddrsize=8192M, sprdboot.flash=ufs, slot _a, lcd_base=9e000000, lcd_size=1612x720, logo_bpix=24
- Tree config: PcdSystemMemorySize 0xBDFA0000 (~3 GB), PcdMipiFrameBufferPixelBpp 16, FB 0x9e000000
- boot_a header: v4, kernel_size 0x2478200, header_size 0x62c (X6528 packer expects 0x630)
- vendor_boot: base 0x0, kernel_offset 0x8000, ramdisk_offset 0x05400000, dtb_offset 0x01f00000, cmdline console=ttyS1,115200n8
- M5A DT reserved-memory (kyros70/m5a-aospdtgen, dumpyara): sp-ddr 0x88000000, cp-modem 0x89600000 (0x4900000), sipc 0x8e000000, iq-mem 0x90000000 (0x4000000), audio 0x94100000, uboot_log 0x9de80000, sysdump-uboot 0x9f000000, sml 0xb0000000, tos 0xb0040000 (0x5fc0000), sh-mem 0xb6000000
- X6528 static map puts VarStore/RebootEscrow/FDT/Initrd at 0x90000000-0x92500000, inside M5A iq-mem.

## Prebuilt image analysed (boot-x6528-uefi-checkpoint.img)
- 64 MB, header v4, header_size 0x630, kernel region 0x24b9200
- Image header: text_offset 0x80800000, image_size 0x586090
- FV (_FVH) at kernel+0x90, FvLength 0x586000, last used byte ~5785127

## Smoking gun (prebuilt boot-x6528-uefi-checkpoint.img)
- SEC code of the prebuilt has UefiMemorySize 0x123F000 (~19 MB); memory map table entry "DXE Heap" is the same.
- FvMain compressed with LZMA decompresses to 0x1A48F08 (~27.4 MB) -> AllocatePages returns NULL -> Out of Resources.
- The checkpoint is older than repo HEAD (HEAD: pool 0x032F0000, FDT/Initrd at 0x90xxxxxx); rebuild from HEAD.

## Done in this repo
- Silicon/Spreadtrum/ums9230/Library/PlatformMemoryMapLib/PlatformMemoryMapLib.c replaced with the FreeYond M5A (1H10 board, 8 GiB) map: base DT reserved-memory + 02_UMS9230_1H10 dtbo carve-outs, RAM above 4 GiB under Mem8G. Checked: 65 entries, ascending, no overlaps, 4K aligned, syntax-checked with clang.
- VarStore/RebootEscrow/FDT/Initrd stay at 0x90000000+ (inside iq-mem, PCDs unchanged).

## TODO
- Rebuild from this tree (needs rootfs_data.S from the SimpleInit generator; not in the repo)
- Confirm which FDT PrePi/MemoryPeim reads for the Mem8G selection (embedded dtb vs bootloader dtb)
- M5A dtb from kyros70/android_kernel_ums9230 instead of x6528.dtb
- 16 vs 24 bpp framebuffer (cmdline logo_bpix=24)
- PcdSystemMemorySize is still 0xBDFA0000 (X6528)
