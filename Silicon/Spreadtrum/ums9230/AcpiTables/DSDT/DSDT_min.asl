/*
 * Minimal DSDT for UMS9230 (Unisoc T606, FreeYond M5A).
 * Enough for a Windows ARM64 WinPE (ramdisk) bring-up: the CPUs as
 * ACPI0007 processor devices (8 cores, PKG0/CLU0/CLU1 topology), and TCH0 (Chipone ICNL9916 touch: SPI3,
 * AP APB enable, AP clock select and AP GPIO register windows). Add real devices once the platform boots.
 * The previous DSDT was copied from UMS512 and had wrong MMIO addresses.
 */
DefinitionBlock ("DSDT.aml", "DSDT", 2, "SPRD  ", "UMS9230 ", 1)
{
    Scope (\_SB)
    {
        /*
         * CPU topology matching PPTT.asl (taken from Seuj09/edk2-sprd): 1 package,
         * CLU0 = 6x Cortex-A55, CLU1 = 2x Cortex-A75. No _LPI (pure WFI idle).
         * Unique _UIDs 8, 9, 10 on the ACPI0010 containers avoid clashes with CPU0..7.
         */
        Device (PKG0)
        {
            Name (_HID, "ACPI0010")
            Name (_UID, 8)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Device (CLU0)
            {
                Name (_HID, "ACPI0010")
                Name (_UID, 9)
                Method (_STA, 0, NotSerialized) { Return (0x0F) }
                Device (CPU0) { Name (_HID, "ACPI0007") Name (_UID, 0) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
                Device (CPU1) { Name (_HID, "ACPI0007") Name (_UID, 1) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
                Device (CPU2) { Name (_HID, "ACPI0007") Name (_UID, 2) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
                Device (CPU3) { Name (_HID, "ACPI0007") Name (_UID, 3) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
                Device (CPU4) { Name (_HID, "ACPI0007") Name (_UID, 4) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
                Device (CPU5) { Name (_HID, "ACPI0007") Name (_UID, 5) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
            }
            Device (CLU1)
            {
                Name (_HID, "ACPI0010")
                Name (_UID, 10)
                Method (_STA, 0, NotSerialized) { Return (0x0F) }
                Device (CPU6) { Name (_HID, "ACPI0007") Name (_UID, 6) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
                Device (CPU7) { Name (_HID, "ACPI0007") Name (_UID, 7) Method (_STA, 0, NotSerialized) { Return (0x0F) } }
            }
        }
        Device (TCH0)
        {
            Name (_HID, "SPRD9916")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x20150000, 0x1000)
                Memory32Fixed (ReadWrite, 0x20000000, 0x1000)
                Memory32Fixed (ReadWrite, 0x20010000, 0x1000)
                Memory32Fixed (ReadWrite, 0x641B0000, 0x1000)
            })
        }
        Device (UFS0)
        {
            Name (_HID, "SPRD8000")
            Name (_UID, 0)
            Name (_CCA, Zero)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Method (_RMV, 0, NotSerialized) { Return (Zero) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x20200000, 0x1000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 179 }
            })
        }
        // Arm Mali-G57 (Valhall r0p1, 0x9091), from Seuj09's GPU bring-up: reg 0x23100000/1MB,
        // JOB/MMU/GPU shared GIC SPI 60 -> GSIV 92, COHERENCY_NONE -> _CCA = 0.
        Device (GPU0)
        {
            Name (_HID, "SPRD9091")
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite, 0x23100000, 0x00100000)
                Interrupt (ResourceConsumer, Level, ActiveHigh, Shared) { 0x5C }
            })
        }
        Device (PWRK)
        {
            Name (_HID, "SPRD0A01")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
        Device (BKLT)
        {
            Name (_HID, "SPRD0A02")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
        Device (AUDI)
        {
            Name (_HID, "SPRD0A03")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
        Device (WCN0)
        {
            Name (_HID, "SPRD0A04")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
        Device (PMI0)
        {
            Name (_HID, "SPRD2730")
            Name (_UID, 0)
            Method (_STA, 0, NotSerialized) { Return (0x0F) }
        }
    }
}
