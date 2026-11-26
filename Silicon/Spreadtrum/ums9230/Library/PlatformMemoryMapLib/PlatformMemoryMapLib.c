#include <Library/BaseLib.h>
#include <Library/PlatformMemoryMapLib.h>

/*
 * FreeYond M5A / UMS9230 (T606, 8 GiB, 1H10 board) physical map.
 *
 * Carve-outs come from the M5A dumpyara: vendor_boot base DT reserved-memory
 * plus the 02_UMS9230_1H10 dtbo (wcn, logobuffer, oemcrypto, widevine, faceid).
 * DDR is 0x80000000 + 8 GiB; RAM above 4 GiB is only added for Mem8G.
 * MemoryPeim CpuDeadLoop on overlap, so every gap stays exact.
 */
static ARM_MEMORY_REGION_DESCRIPTOR_EX gDeviceMemoryDescriptorEx[] = {
    /* Name               Address     Length      HobOption  ResourceAttribute    ArmAttributes
                                                           ResourceType          MemoryType */

    /* Registers */
    {"GICD",              0x10000000, 0x00020000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"GICR",              0x10040000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"APMA_DMA",          0x20000000, 0x00004000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"AP_AHB_CLK",        0x20010000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"UART0",             0x200a0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"UART1/DEBUG",       0x200b0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"UART2",             0x200c0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"SDIO0",             0x201a0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"SDIO1",             0x201b0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"SDIO3/eMMC",        0x201d0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"UFS",               0x20200000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"DPU",               0x31000000, 0x00002000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"DSI",               0x31100000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"EIC",               0x64100000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"AON_I2C0",          0x641a0000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"AP_GPIO",           0x641b0000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"ADI/PMIC",          0x64200000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"Timer",             0x64470000, 0x00001000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
    {"PINCTRL",           0x64710000, 0x00010000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},

    /* DDR: firmware owned, 0x80000000 - 0x80800000 */
    {"DDRBIST",           0x80000000, 0x00001000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"SysdumpInfo",       0x80001000, 0x00001000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"BootShim/FD src",   0x80080000, 0x00587000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"UEFI Stack",        0x80610000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
    {"SEC Heap",          0x80680000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
    {"MMU PageTables",    0x80780000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
    {"CPU Vectors",       0x807c0000, 0x00040000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
    {"UEFI FD",           0x80800000, 0x00586000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
    {"DXE Heap",          0x80e10000, 0x032f0000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN},

    /* Low DDR with base DT / dtbo carve-outs */
    {"Free RAM Low A",    0x84100000, 0x02f00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"WCN Reserved",      0x87000000, 0x00800000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low B0",   0x87800000, 0x00800000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"SP DDR",            0x88000000, 0x00300000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low B1",   0x88300000, 0x00d00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"Audio DSP",         0x89000000, 0x00600000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"CP Modem",          0x89600000, 0x04900000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low B2",   0x8df00000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"SIPC",              0x8e000000, 0x00900000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low B3",   0x8e900000, 0x01700000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},

    /* iq-mem 0x90000000 (64 MiB, debug capture): UEFI state lives inside it */
    {"VarStore",          0x90000000, 0x00020000, AddMem, MEM_RES, UNCACHEABLE, Reserv, WRITE_BACK},
    {"RebootEscrow",      0x90020000, 0x00010000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"IQ pad 0",          0x90030000, 0x003d0000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"FDT",               0x90400000, 0x00100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, WRITE_BACK_XN},
    {"Initrd",            0x90500000, 0x02000000, AddMem, MEM_RES, UNCACHED_UNBUFFERED_XN, Reserv, UNCACHED_UNBUFFERED_XN},
    {"IQ pad 1",          0x92500000, 0x01b00000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low C0",   0x94000000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"Audio Mem",         0x94100000, 0x00300000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low C1",   0x94400000, 0x09a80000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"Uboot Log",         0x9de80000, 0x00080000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low C2",   0x9df00000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"Logobuffer/FB",     0x9e000000, 0x00ab0000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN},
    {"Free RAM Low C3",   0x9eab0000, 0x00550000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"Sysdump Uboot",     0x9f000000, 0x01000000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM Low D",    0xa0000000, 0x10000000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},

    /* TrustZone */
    {"SML",               0xb0000000, 0x00040000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"TOS",               0xb0040000, 0x05fc0000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"TOS SHM",           0xb6000000, 0x00100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"OEM Crypto",        0xb6100000, 0x01100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM High A",   0xb7200000, 0x28200000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"Widevine",          0xdf400000, 0x10400000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Free RAM High B",   0xef800000, 0x10270000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
    {"FaceID",            0xffa70000, 0x00500000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"RebootEscrow DT",   0xfff70000, 0x00010000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Ramoops",           0xfff80000, 0x00040000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
    {"Top Reserved",      0xfffc0000, 0x00040000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},

    /* 8 GiB config only: 0x100000000 - 0x280000000 */
    {"Free RAM Above 4G", 0x100000000ULL, 0x180000000ULL, Mem8G, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},

    /* Terminator */
    {"Terminator", 0, 0, 0, 0, 0, 0, 0}
};

ARM_MEMORY_REGION_DESCRIPTOR_EX *GetPlatformMemoryMap()
{
  return gDeviceMemoryDescriptorEx;
}
