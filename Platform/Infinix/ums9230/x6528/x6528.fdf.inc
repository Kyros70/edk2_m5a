// per-device BSP DXEs

// ACPI Tables
FILE FREEFORM = 7E374E25-8E01-4FEE-87F2-390C23C606CD {
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/DSDT/DSDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/CSRT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/DBG2.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FACS.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/FADT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/GTDT.aml
  SECTION RAW = Silicon/Spreadtrum/ums9230/AcpiTables/BuiltIn/MADT.aml
  SECTION UI = "AcpiTables"
}

// Mainline device tree blob: base UMS9230 DTB + X6528 DTBO applied with fdtoverlay.
FILE FREEFORM = 9E4B9A0C-2F7D-4C21-B1D6-3E8A5F7C0D42 {
  SECTION RAW = Platform/Infinix/ums9230/x6528/x6528.dtb
  SECTION UI = "x6528.dtb"
}
