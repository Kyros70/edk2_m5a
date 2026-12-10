// per-device BSP DXEs

// ACPI Tables
FILE FREEFORM = 7E374E25-8E01-4FEE-87F2-390C23C606CD {
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/DSDT/DSDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FACS.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FADT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/GTDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/MADT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/PPTT.aml
  SECTION UI = "AcpiTables"
}

// Mainline device tree blob: stock M5A DTB (dtb.img) + overlay entry 1 of dtbo.img (UMS9230 1H10, huayin_new panel) from Kyros70/m5a-aospdtgen, merged with fdtoverlay.
FILE FREEFORM = 9E4B9A0C-2F7D-4C21-B1D6-3E8A5F7C0D42 {
  SECTION RAW = Platform/FreeYond/ums9230/m5a/m5a.dtb
  SECTION UI = "m5a.dtb"
}
