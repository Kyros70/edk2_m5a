/*
 * sprdwcn.c - boots the integrated Marlin (SC2355) BT/WiFi core of the UMS9230 from Windows.
 * Bound to ACPI\SPRD0A04 (WCN0 in the DSDT). WDM function driver, no WDF.
 *
 * Sequence = mainline drivers/remoteproc/sprd_wcn.c (ums9230 table) + vendor wcn_integrate_boot.c:
 *   SC2730 LDOs (dcxo1v8 1.8 V, vddwcn 1.2 V, vddwifipa 3.0 V) -> GPIO118 enable / GPIO117 reset ->
 *   WCN power domain + soft reset -> wcnmodem.bin copied to 0x87000000 -> boot-from-DRAM + sync
 *   address -> release the WCN CPU -> poll the sync region for 0xf0f0f0ff.
 *
 * The firmware is read from C:\Windows\System32\drivers\wcnmodem.bin (the winos partition).
 *
 * Everything is logged to HKLM\SOFTWARE\SprdWcn and, as text, to C:\Windows\wifi.log. Safety (all controllable from Termux on winos,
 * no typing in Windows needed):
 *   System32\drivers\wcn.disable : driver does nothing at all while this file exists
 *   System32\drivers\wcn.retry   : one-shot, allows another attempt after a hung attempt
 *   Registry InProgress          : set (and flushed) before any hardware access and cleared at the
 *                                  end; if it is still set at the next boot the previous attempt
 *                                  hung or crashed, so the driver skips the hardware until wcn.retry
 *                                  is created. No boot loops.
 *
 * ARM64 rule (see Seuj09's sprdaud_hw.c): never use RtlZeroMemory/RtlCopyMemory on PAGE_NOCACHE
 * mappings. Only aligned 32-bit READ/WRITE_REGISTER_ULONG here.
 */
#include <ntddk.h>
#include <ntstrsafe.h>
#include <stdarg.h>
#include "sprdwcn.h"

/* In ntifs.h, which this WDM driver does not include; exported by ntoskrnl. */
NTSYSAPI
NTSTATUS
NTAPI
ZwFlushBuffersFile(
    _In_  HANDLE FileHandle,
    _Out_ PIO_STATUS_BLOCK IoStatusBlock
    );

#define FILE_WRITE_TO_END_OF_FILE 0xffffffff
#define WIFI_LOG_PATH      L"\\SystemRoot\\wifi.log"
#define WIFI_LOG_MAXBYTES  (2 * 1024 * 1024)

/* ---- text log: C:\Windows\wifi.log (from Termux on winos: Windows/wifi.log). Every line is opened,
 * written through, flushed and closed, so the last line survives a hang or a power cut. */
static KMUTEX g_LogMutex;
static BOOLEAN g_LogMutexInit;

static VOID FileAppend(PCSTR Buf, ULONG Len)
{
    UNICODE_STRING Name = RTL_CONSTANT_STRING(WIFI_LOG_PATH);
    OBJECT_ATTRIBUTES Oa;
    IO_STATUS_BLOCK Io;
    FILE_STANDARD_INFORMATION Fsi;
    LARGE_INTEGER Off;
    HANDLE H;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !g_LogMutexInit) return;
    KeWaitForSingleObject(&g_LogMutex, Executive, KernelMode, FALSE, NULL);
    InitializeObjectAttributes(&Oa, &Name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&H, FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                &Oa, &Io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
                                NULL, 0))) {
        if (NT_SUCCESS(ZwQueryInformationFile(H, &Io, &Fsi, sizeof(Fsi), FileStandardInformation)) &&
            Fsi.EndOfFile.QuadPart > (LONGLONG)WIFI_LOG_MAXBYTES) {
            FILE_END_OF_FILE_INFORMATION Eof;
            Eof.EndOfFile.QuadPart = 0;
            (VOID)ZwSetInformationFile(H, &Io, &Eof, sizeof(Eof), FileEndOfFileInformation);
        }
        Off.LowPart = FILE_WRITE_TO_END_OF_FILE;
        Off.HighPart = -1;
        (VOID)ZwWriteFile(H, NULL, NULL, NULL, &Io, (PVOID)Buf, Len, &Off, NULL);
        (VOID)ZwFlushBuffersFile(H, &Io);
        ZwClose(H);
    }
    KeReleaseMutex(&g_LogMutex, FALSE);
}

VOID WcnLog(PCSTR Fmt, ...)
{
    CHAR Body[512];
    CHAR Line[600];
    va_list Ap;
    size_t Len = 0;
    ULONG UpMs;

    va_start(Ap, Fmt);
    (VOID)RtlStringCbVPrintfA(Body, sizeof(Body), Fmt, Ap);
    va_end(Ap);
    UpMs = (ULONG)(KeQueryInterruptTime() / 10000ULL);
    (VOID)RtlStringCbPrintfA(Line, sizeof(Line), "[%u.%03u] %s\r\n", UpMs / 1000U, UpMs % 1000U, Body);
    if (NT_SUCCESS(RtlStringCbLengthA(Line, sizeof(Line), &Len))) FileAppend(Line, (ULONG)Len);
}

static VOID FileLogBin(PCWSTR Name, PVOID P, ULONG Len)
{
    static const CHAR Hex[] = "0123456789abcdef";
    PCHAR Buf;
    ULONG Cap = Len * 3 + 256;   /* worst case is about 2.4 chars per byte: hex, a space per word, 4 chars per line */
    ULONG Pos = 0, I;
    PUCHAR B = (PUCHAR)P;
    size_t N = 0;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || Len > 0x4000) return;
    Buf = (PCHAR)ExAllocatePoolWithTag(NonPagedPoolNx, Cap, TAG);
    if (Buf == NULL) return;
    (VOID)RtlStringCbPrintfA(Buf, 128, "%ws[%u] =", Name, Len);
    (VOID)RtlStringCbLengthA(Buf, 128, &N);
    Pos = (ULONG)N;
    for (I = 0; I < Len && Pos + 8 < Cap; I++) {
        if ((I % 32) == 0) {
            Buf[Pos++] = '\r'; Buf[Pos++] = '\n'; Buf[Pos++] = ' '; Buf[Pos++] = ' ';
        } else if ((I % 4) == 0) {
            Buf[Pos++] = ' ';
        }
        Buf[Pos++] = Hex[B[I] >> 4];
        Buf[Pos++] = Hex[B[I] & 15];
    }
    Buf[Pos++] = '\r'; Buf[Pos++] = '\n';
    FileAppend(Buf, Pos);
    ExFreePoolWithTag(Buf, TAG);
}

#define FW_PATH        L"\\SystemRoot\\System32\\drivers\\wcnmodem.bin"
#define DISABLE_PATH   L"\\SystemRoot\\System32\\drivers\\wcn.disable"
#define RETRY_PATH     L"\\SystemRoot\\System32\\drivers\\wcn.retry"


#define PA_ADI              0x64200000ULL
#define PA_AP_GPIO          0x641b0000ULL
#define PA_PMU              0x64020000ULL
#define PA_AP_AON_APB       0x64000000ULL
#define PA_AP_PUB_APB       0x60000000ULL
#define PA_WCN_AON_APB      0x5180c000ULL
#define PA_WCN_AON_AHB      0x51880000ULL
#define PA_WCN_BTWF_AHB     0x51130000ULL

#define ADI_RD_CMD          0x28
#define ADI_RD_DATA         0x2c
#define ADI_RD_BUSY         0x80000000UL
#define ADI_CHAN_OFF        0x20000

#define SC2730_WR_PROT      0x1bd0
#define SC2730_WR_UNLOCK    0x6e7f
#define LDO_VDDWCN_PD       0x191c
#define LDO_VDDWCN_VOL      0x1920
#define LDO_VDDSIM2_PD      0x1994
#define LDO_VDDSIM2_VOL     0x1998
#define LDO_VDDWIFIPA_PD    0x19d0
#define LDO_VDDWIFIPA_VOL   0x19d4

#define GPIO_WCN_ENABLE     118
#define GPIO_WCN_RESET      117
#define GPIO_GROUP_OFF      0x80
#define GPIO_REG_DATA       0x00
#define GPIO_REG_DMSK       0x04
#define GPIO_REG_DIR        0x08
#define GPIO_REG_INEN       0x28

#define PD_CFG_OFF          0x03a8
#define FORCE_DS_OFF        0x0818
#define WCN_SOFT_RST_OFF    0x0b98
#define SLEEP_CTRL_OFF      0x034c
#define MEM_REMAP_OFF       0x9018
#define MEM_REMAP_VAL       0x70
#define DS_CTRL_OFF         0x0090
#define BTWF_DS_OFF         0x0098
#define BTWF_SYS_RST_OFF    0x000c
#define BTWF_SYNC_ADDR_OFF  0x004c
#define BTWF_BOOT_SEL_OFF   0x0410

#define BTWF_SYS_RST_MASK   0x55UL
#define BTWF_DS_MASK        0x100cUL



static HANDLE g_Key;

/* ------------------------------------------------------------------ registry log */

static VOID OpenLog(VOID)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Oa;
    ULONG Disp;

    if (g_Key != NULL) return;
    RtlInitUnicodeString(&Name, LOG_KEY);
    InitializeObjectAttributes(&Oa, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (!NT_SUCCESS(ZwCreateKey(&g_Key, KEY_ALL_ACCESS, &Oa, 0, NULL, REG_OPTION_NON_VOLATILE, &Disp))) {
        g_Key = NULL;
    }
}

VOID SetVal(PCWSTR Name, ULONG Type, PVOID Data, ULONG Len)
{
    UNICODE_STRING V;
    if (g_Key == NULL) return;
    RtlInitUnicodeString(&V, Name);
    ZwSetValueKey(g_Key, &V, 0, Type, Data, Len);
}

VOID LogVal(PCWSTR Name, ULONG V)
{
    SetVal(Name, REG_DWORD, &V, sizeof(V));
    WcnLog("%ws = 0x%08x (%u)", Name, V, V);
}

VOID LogBin(PCWSTR Name, PVOID P, ULONG Len)
{
    SetVal(Name, REG_BINARY, P, Len);
    FileLogBin(Name, P, Len);
}

static VOID DelVal(PCWSTR Name)
{
    UNICODE_STRING V;
    if (g_Key == NULL) return;
    RtlInitUnicodeString(&V, Name);
    ZwDeleteValueKey(g_Key, &V);
}

BOOLEAN ReadDword(PCWSTR Name, PULONG Out)
{
    UNICODE_STRING V;
    UCHAR Buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8];
    PKEY_VALUE_PARTIAL_INFORMATION Pi = (PKEY_VALUE_PARTIAL_INFORMATION)Buf;
    ULONG Got = 0;

    if (g_Key == NULL) return FALSE;
    RtlInitUnicodeString(&V, Name);
    if (!NT_SUCCESS(ZwQueryValueKey(g_Key, &V, KeyValuePartialInformation, Pi, sizeof(Buf), &Got))) return FALSE;
    if (Pi->Type != REG_DWORD || Pi->DataLength < sizeof(ULONG)) return FALSE;
    *Out = *(PULONG)Pi->Data;
    return TRUE;
}

/* the stage is flushed to disk so a hang can still be located after the next boot */
VOID Stage(ULONG N)
{
    static const PCSTR Names[] = {
        "?", "start", "fw-read", "map", "gpio-safe", "pmic-dcxo1v8", "pmic-vddwcn", "gpio-enable",
        "pmic-vddwifipa", "remap", "pd-on", "soft-reset-deassert", "sleep-disable", "cpu-hold",
        "deep-sleep-ctl", "boot-sel", "fw-copy", "cpu-release", "poll-sync", "link"
    };
    SetVal(L"InProgress", REG_DWORD, &N, sizeof(N));
    SetVal(L"Stage", REG_DWORD, &N, sizeof(N));
    if (g_Key != NULL) ZwFlushKey(g_Key);
    WcnLog("STAGE %u %s", N, (N < sizeof(Names) / sizeof(Names[0])) ? Names[N] : "?");
}

/* ------------------------------------------------------------------ files */

BOOLEAN FileExists(PCWSTR Path)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Oa;
    IO_STATUS_BLOCK Io;
    HANDLE H;
    NTSTATUS S;

    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Oa, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    S = ZwCreateFile(&H, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &Oa, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
                     FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (NT_SUCCESS(S)) {
        ZwClose(H);
        return TRUE;
    }
    return FALSE;
}

static VOID DeleteFileByPath(PCWSTR Path)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Oa;
    IO_STATUS_BLOCK Io;
    HANDLE H;

    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Oa, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&H, DELETE | SYNCHRONIZE, &Oa, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN,
                                FILE_DELETE_ON_CLOSE | FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT,
                                NULL, 0))) {
        ZwClose(H);
    }
}

/* reads the whole firmware into non-paged memory; *Size in bytes */
static NTSTATUS ReadFirmware(PVOID *Out, PULONG Size)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Oa;
    IO_STATUS_BLOCK Io;
    FILE_STANDARD_INFORMATION Fi;
    HANDLE H;
    NTSTATUS S;
    PVOID Buf;
    ULONG Len;
    LARGE_INTEGER Off;

    *Out = NULL;
    *Size = 0;
    RtlInitUnicodeString(&Name, FW_PATH);
    InitializeObjectAttributes(&Oa, &Name, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    S = ZwCreateFile(&H, GENERIC_READ | SYNCHRONIZE, &Oa, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
                     FILE_SHARE_READ, FILE_OPEN,
                     FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    if (!NT_SUCCESS(S)) return S;

    S = ZwQueryInformationFile(H, &Io, &Fi, sizeof(Fi), FileStandardInformation);
    if (!NT_SUCCESS(S)) { ZwClose(H); return S; }
    if (Fi.EndOfFile.QuadPart <= 0 || Fi.EndOfFile.QuadPart > (LONGLONG)WCN_FW_MAX) {
        ZwClose(H);
        return STATUS_FILE_TOO_LARGE;
    }
    Len = (ULONG)Fi.EndOfFile.QuadPart;

    Buf = ExAllocatePoolWithTag(NonPagedPoolNx, (SIZE_T)Len + 4, TAG);
    if (Buf == NULL) { ZwClose(H); return STATUS_INSUFFICIENT_RESOURCES; }
    *(PULONG)((PUCHAR)Buf + (Len & ~3UL)) = 0;

    Off.QuadPart = 0;
    S = ZwReadFile(H, NULL, NULL, NULL, &Io, Buf, Len, &Off, NULL);
    ZwClose(H);
    if (!NT_SUCCESS(S) || Io.Information != Len) {
        ExFreePoolWithTag(Buf, TAG);
        return NT_SUCCESS(S) ? STATUS_UNEXPECTED_IO_ERROR : S;
    }
    *Out = Buf;
    *Size = Len;
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------------ MMIO helpers */

ULONG Rd(PUCHAR Base, ULONG Off)
{
    return READ_REGISTER_ULONG((PULONG)(Base + Off));
}

VOID Wr(PUCHAR Base, ULONG Off, ULONG V)
{
    WRITE_REGISTER_ULONG((PULONG)(Base + Off), V);
}

static VOID Upd(PUCHAR Base, ULONG Off, ULONG Mask, ULONG V)
{
    ULONG X = Rd(Base, Off);
    Wr(Base, Off, (X & ~Mask) | (V & Mask));
}

static PUCHAR Map(ULONGLONG Pa, ULONG Size)
{
    PHYSICAL_ADDRESS P;
    P.QuadPart = (LONGLONG)Pa;
    return (PUCHAR)MmMapIoSpaceEx(P, Size, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID Unmap(PUCHAR *P, ULONG Size)
{
    if (*P != NULL) {
        MmUnmapIoSpace(*P, Size);
        *P = NULL;
    }
}

VOID SleepMs(ULONG Ms)
{
    LARGE_INTEGER T;
    T.QuadPart = -(LONGLONG)Ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &T);
}

/* ------------------------------------------------------------------ ADI / PMIC */

static USHORT AdiRead(PWCN_EXT E, USHORT Reg)
{
    ULONG V;
    ULONG Spin = 200000;

    Wr(E->Adi, ADI_RD_CMD, Reg);
    do {
        V = Rd(E->Adi, ADI_RD_DATA);
    } while ((V & ADI_RD_BUSY) != 0 && --Spin != 0);
    return (USHORT)(V & 0xFFFF);
}

static VOID AdiWrite(PWCN_EXT E, USHORT Reg, USHORT V)
{
    Wr(E->Adi, ADI_CHAN_OFF + Reg, V);
    (VOID)AdiRead(E, Reg);
}

/* SC2730 linear LDO: PD bit 0 cleared = on */
static VOID LdoOn(PWCN_EXT E, USHORT PdReg, USHORT VolReg, USHORT VolMask, USHORT Sel)
{
    USHORT V;

    AdiWrite(E, SC2730_WR_PROT, SC2730_WR_UNLOCK);
    V = AdiRead(E, VolReg);
    AdiWrite(E, VolReg, (USHORT)((V & ~VolMask) | (Sel & VolMask)));
    V = AdiRead(E, PdReg);
    AdiWrite(E, PdReg, (USHORT)(V & ~1));
}

/* ------------------------------------------------------------------ AP GPIO */

static VOID GpioOut(PWCN_EXT E, ULONG Gpio, BOOLEAN Level)
{
    ULONG Bit = 1UL << (Gpio % 16);
    ULONG Grp = (Gpio / 16) * GPIO_GROUP_OFF;

    Upd(E->Gpio, Grp + GPIO_REG_DMSK, Bit, Bit);
    Upd(E->Gpio, Grp + GPIO_REG_DATA, Bit, Level ? Bit : 0);
    Upd(E->Gpio, Grp + GPIO_REG_INEN, Bit, 0);
    Upd(E->Gpio, Grp + GPIO_REG_DIR, Bit, Bit);
}

/* ------------------------------------------------------------------ diagnostics */

static VOID DumpWords(PWCN_EXT E, PUCHAR Base, ULONG Len, PCWSTR Name)
{
    PULONG Copy;
    ULONG I;

    Copy = (PULONG)ExAllocatePoolWithTag(NonPagedPoolNx, Len, TAG);
    if (Copy == NULL) return;
    for (I = 0; I < Len / 4; I++) Copy[I] = Rd(Base, I * 4);
    LogBin(Name, Copy, Len);
    ExFreePoolWithTag(Copy, TAG);
}

/* the CP writes its assert report over the start of its own image (the vector table) */
static VOID DumpAssert(PWCN_EXT E)
{
    ULONG Buf[256];
    CHAR Text[sizeof(Buf) + 1];
    PUCHAR B = (PUCHAR)Buf;
    ULONG I, N = 0;
    BOOLEAN Space = FALSE;

    for (I = 0; I < RTL_NUMBER_OF(Buf); I++) Buf[I] = Rd(E->FwMem, I * 4);
    if (B[0] != 'W' || B[1] != 'C' || B[2] != 'N') return;
    for (I = 0; I < sizeof(Buf); I++) {
        if (B[I] >= 0x20 && B[I] < 0x7f) { Text[N++] = (CHAR)B[I]; Space = FALSE; }
        else if (!Space) { Text[N++] = ' '; Space = TRUE; }
    }
    Text[N] = 0;
    for (I = 0; I < N; I += 400) WcnLog("ASSERT: %.400s", Text + I);
    LogBin(L"FwAssert", Buf, sizeof(Buf));
}

static VOID DumpState(PWCN_EXT E, ULONG Round)
{
    if (Round == 0) {
        LogVal(L"RegBtwfSysRst", Rd(E->WcnAonAhb, BTWF_SYS_RST_OFF));
        LogVal(L"RegBtwfSyncAddr", Rd(E->WcnAonAhb, BTWF_SYNC_ADDR_OFF));
        LogVal(L"RegBtwfBootSel", Rd(E->WcnBtwfAhb, BTWF_BOOT_SEL_OFF));
        LogVal(L"RegBtwfDs", Rd(E->WcnAonApb, BTWF_DS_OFF));
        LogVal(L"RegDsCtrl", Rd(E->WcnAonApb, DS_CTRL_OFF));
        LogVal(L"RegPmuPdCfg", Rd(E->Pmu, PD_CFG_OFF));
        LogVal(L"RegPmuForceDs", Rd(E->Pmu, FORCE_DS_OFF));
        LogVal(L"RegPmuSoftRst", Rd(E->Pmu, WCN_SOFT_RST_OFF));
        LogVal(L"RegSleepCtrl", Rd(E->AonApb, SLEEP_CTRL_OFF));
        DumpWords(E, E->FwMem, 0x40, L"FwReadback");
        DumpWords(E, E->Sync, 0x80, L"SyncHead");
    } else if (Round == 1) {
        DumpWords(E, E->Sync, 0x80, L"SyncHead2");
        DumpWords(E, E->Smem, 0x1000, L"SmemPage0After");
    } else {
        DumpWords(E, E->Sync, 0x80, L"SyncHead3");
    }
}

/* ------------------------------------------------------------------ boot */

enum {
    ST_START = 1, ST_FW_READ, ST_MAP, ST_GPIO_SAFE, ST_PMIC_DCXO, ST_PMIC_VDDWCN, ST_GPIO_EN,
    ST_PMIC_WIFIPA, ST_REMAP, ST_PD_ON, ST_RST_DEASSERT, ST_SLEEP_DIS, ST_CPU_HOLD, ST_DS_CTL,
    ST_BOOT_SEL, ST_FW_COPY, ST_CPU_REL, ST_POLL, ST_LINK
};

static VOID UnmapAll(PWCN_EXT E)
{
    Unmap(&E->Adi, 0x30000);
    Unmap(&E->Gpio, 0x1000);
    Unmap(&E->Pmu, 0x4000);
    Unmap(&E->AonApb, 0x4000);
    Unmap(&E->PubApb, 0xA000);
    Unmap(&E->WcnAonApb, 0x1000);
    Unmap(&E->WcnAonAhb, 0x1000);
    Unmap(&E->WcnBtwfAhb, 0x1000);
    E->FwMem = NULL;
    E->Smem = NULL;
    E->Sync = NULL;
    Unmap(&E->Mem, WCN_MEM_SIZE);
    Unmap(&E->MboxIn, 0x10000);
    Unmap(&E->MboxOut, 0x10000);
}

static BOOLEAN MapAll(PWCN_EXT E)
{
    E->Adi        = Map(PA_ADI, 0x30000);
    E->Gpio       = Map(PA_AP_GPIO, 0x1000);
    E->Pmu        = Map(PA_PMU, 0x4000);
    E->AonApb     = Map(PA_AP_AON_APB, 0x4000);
    E->PubApb     = Map(PA_AP_PUB_APB, 0xA000);
    E->WcnAonApb  = Map(PA_WCN_AON_APB, 0x1000);
    E->WcnAonAhb  = Map(PA_WCN_AON_AHB, 0x1000);
    E->WcnBtwfAhb = Map(PA_WCN_BTWF_AHB, 0x1000);
    E->Mem        = Map(WCN_MEM_BASE, WCN_MEM_SIZE);
    E->MboxIn     = Map(PA_MBOX_IN, 0x10000);
    E->MboxOut    = Map(PA_MBOX_OUT, 0x10000);
    if (E->Adi && E->Gpio && E->Pmu && E->AonApb && E->PubApb && E->WcnAonApb && E->WcnAonAhb &&
        E->WcnBtwfAhb && E->Mem && E->MboxIn && E->MboxOut) {
        E->FwMem = E->Mem;
        E->Smem  = E->Mem + (WCN_SMEM_BASE - WCN_MEM_BASE);
        E->Sync  = E->Mem + (WCN_SYNC_BASE - WCN_MEM_BASE);
        return TRUE;
    }
    return FALSE;
}

#define V_ZERO     1UL   /* clear all 8 MB of WCN memory before loading */
#define V_SLOW     2UL   /* long power-up delays */
#define V_NOSLEEP  4UL   /* keep WCN sleep disabled while the CP boots */

static VOID WcnPowerDown(PWCN_EXT E)
{
    USHORT V;

    Upd(E->WcnAonAhb, BTWF_SYS_RST_OFF, BTWF_SYS_RST_MASK, BTWF_SYS_RST_MASK);
    Upd(E->WcnAonApb, BTWF_DS_OFF, BTWF_DS_MASK, BTWF_DS_MASK);
    Upd(E->Pmu, WCN_SOFT_RST_OFF, 0x00100000, 0x00100000);
    Wr(E->Pmu, PD_CFG_OFF + 0x1000, 0x02000000);
    GpioOut(E, GPIO_WCN_RESET, FALSE);
    GpioOut(E, GPIO_WCN_ENABLE, FALSE);
    AdiWrite(E, SC2730_WR_PROT, SC2730_WR_UNLOCK);
    V = AdiRead(E, LDO_VDDWCN_PD);
    AdiWrite(E, LDO_VDDWCN_PD, (USHORT)(V | 1));
    V = AdiRead(E, LDO_VDDWIFIPA_PD);
    AdiWrite(E, LDO_VDDWIFIPA_PD, (USHORT)(V | 1));
    SleepMs(200);
}

static VOID LogPower(PWCN_EXT E)
{
    WcnLog("PMIC dcxo pd=%04x vol=%04x wcn pd=%04x vol=%04x pa pd=%04x vol=%04x",
           AdiRead(E, LDO_VDDSIM2_PD), AdiRead(E, LDO_VDDSIM2_VOL),
           AdiRead(E, LDO_VDDWCN_PD), AdiRead(E, LDO_VDDWCN_VOL),
           AdiRead(E, LDO_VDDWIFIPA_PD), AdiRead(E, LDO_VDDWIFIPA_VOL));
    WcnLog("GPIO group7 data=%04x dir=%04x remap=%08x",
           Rd(E->Gpio, 7 * GPIO_GROUP_OFF + GPIO_REG_DATA), Rd(E->Gpio, 7 * GPIO_GROUP_OFF + GPIO_REG_DIR),
           Rd(E->PubApb, MEM_REMAP_OFF));
}

/* which part of the image did the CP (or anything else) change */
static VOID LogChanged(PWCN_EXT E, PULONG Fw, ULONG FwLen)
{
    ULONG I, N = 0, First = 0, Last = 0;

    for (I = 0; I < FwLen / 4; I++) {
        if (Rd(E->FwMem, I * 4) != Fw[I]) {
            if (N++ == 0) First = I * 4;
            Last = I * 4;
        }
    }
    WcnLog("FW changed words=%u first=0x%x last=0x%x", N, First, Last);
}

static ULONG Attempt(PWCN_EXT E, PVOID Fw, ULONG FwLen, ULONG Flags)
{
    ULONG Extra = (Flags & V_SLOW) ? 100 : 0;
    ULONG I, Tries, Init = 0;

    Stage(ST_GPIO_SAFE);
    GpioOut(E, GPIO_WCN_RESET, FALSE);
    GpioOut(E, GPIO_WCN_ENABLE, FALSE);

    Stage(ST_PMIC_DCXO);
    LdoOn(E, LDO_VDDSIM2_PD, LDO_VDDSIM2_VOL, 0xFF, 60);
    SleepMs(1 + Extra);
    Stage(ST_PMIC_VDDWCN);
    LdoOn(E, LDO_VDDWCN_PD, LDO_VDDWCN_VOL, 0x3F, 20);
    SleepMs(1 + Extra);

    Stage(ST_GPIO_EN);
    GpioOut(E, GPIO_WCN_ENABLE, TRUE);
    SleepMs(2 + Extra);
    GpioOut(E, GPIO_WCN_RESET, TRUE);
    SleepMs(3 + Extra);
    Stage(ST_PMIC_WIFIPA);
    LdoOn(E, LDO_VDDWIFIPA_PD, LDO_VDDWIFIPA_VOL, 0xFF, 180);

    Stage(ST_REMAP);
    Wr(E->PubApb, MEM_REMAP_OFF, MEM_REMAP_VAL);
    for (I = 0; I < WCN_SYNC_SIZE; I += 4) Wr(E->Sync, I, 0);

    Stage(ST_PD_ON);
    Wr(E->Pmu, PD_CFG_OFF + 0x2000, 0x03000000);
    Wr(E->Pmu, FORCE_DS_OFF + 0x2000, 0x80);
    SleepMs(3 + Extra);
    Stage(ST_RST_DEASSERT);
    Upd(E->Pmu, WCN_SOFT_RST_OFF, 0x00100000, 0);
    Stage(ST_SLEEP_DIS);
    Wr(E->AonApb, SLEEP_CTRL_OFF + 0x2000, 0x10000);
    SleepMs(20 + Extra);

    Stage(ST_CPU_HOLD);
    Upd(E->WcnAonAhb, BTWF_SYS_RST_OFF, BTWF_SYS_RST_MASK, BTWF_SYS_RST_MASK);
    Stage(ST_DS_CTL);
    Upd(E->WcnAonApb, BTWF_DS_OFF, BTWF_DS_MASK, 0);
    Upd(E->WcnAonApb, DS_CTRL_OFF, 0x40000000, 0x40000000);
    SleepMs(20 + Extra);
    Stage(ST_BOOT_SEL);
    Upd(E->WcnBtwfAhb, BTWF_BOOT_SEL_OFF, 0x3ffffff, 0x3000000);
    Wr(E->WcnAonAhb, BTWF_SYNC_ADDR_OFF, (ULONG)(WCN_SYNC_BASE - WCN_MEM_BASE));

    if (Flags & V_ZERO) {
        for (I = 0; I < WCN_MEM_SIZE; I += 4) Wr(E->Mem, I, 0);
        Wr(E->WcnAonAhb, BTWF_SYNC_ADDR_OFF, (ULONG)(WCN_SYNC_BASE - WCN_MEM_BASE));
    }

    Stage(ST_FW_COPY);
    for (I = 0; I < (FwLen + 3) / 4; I++) Wr(E->FwMem, I * 4, ((PULONG)Fw)[I]);

    /* mbox-eb: the AP owns this gate, the CP faults on its first mailbox write without it */
    WcnLog("APB_EB0 before=%08x", Rd(E->AonApb, 0x4));
    Wr(E->AonApb, 0x1004, 1UL << 2);
    WcnLog("APB_EB0 after=%08x", Rd(E->AonApb, 0x4));

    Stage(ST_CPU_REL);
    Upd(E->WcnAonAhb, BTWF_SYS_RST_OFF, BTWF_SYS_RST_MASK, 0);
    if (!(Flags & V_NOSLEEP)) Wr(E->AonApb, SLEEP_CTRL_OFF + 0x1000, 0x10000);

    Stage(ST_POLL);
    for (Tries = 0; Tries < 150; Tries++) {
        Init = Rd(E->Sync, 0);
        if (Init == WCN_BOOT_MAGIC || E->Stopping) break;
        SleepMs(20);
    }
    LogVal(L"InitStatus", Init);
    LogVal(L"Polls", Tries);
    LogPower(E);
    DumpState(E, 0);
    DumpAssert(E);
    LogChanged(E, (PULONG)Fw, FwLen);
    return Init;
}

static VOID BootThread(PVOID Ctx)
{
    PWCN_EXT E = (PWCN_EXT)Ctx;
    PVOID Fw = NULL;
    ULONG FwLen = 0, I, Init = 0;
    ULONG Prev;
    NTSTATUS S;

    OpenLog();
    LogVal(L"ThreadStarted", 1);

    if (FileExists(DISABLE_PATH)) {
        LogVal(L"Result", 0x100);
        goto Out;
    }
    if (ReadDword(L"InProgress", &Prev) && Prev != 0) {
        if (FileExists(RETRY_PATH)) {
            DeleteFileByPath(RETRY_PATH);
            LogVal(L"RetryConsumed", Prev);
        } else {
            LogVal(L"SkippedAtStage", Prev);
            LogVal(L"Result", 0x101);
            goto Out;
        }
    }

    Stage(ST_FW_READ);
    S = ReadFirmware(&Fw, &FwLen);
    DelVal(L"InProgress");
    LogVal(L"FwStatus", (ULONG)S);
    if (!NT_SUCCESS(S)) {
        LogVal(L"Result", 0x200);
        goto Out;
    }
    LogVal(L"FwBytes", FwLen);

    Stage(ST_MAP);
    if (!MapAll(E)) {
        LogVal(L"Result", 0x201);
        goto Out;
    }

    {
        static const ULONG Variants[] = { V_ZERO };
        for (I = 0; I < RTL_NUMBER_OF(Variants) && !E->Stopping; I++) {
            if (I != 0) WcnPowerDown(E);
            WcnLog("######## ATTEMPT %u flags=0x%x ########", I + 1, Variants[I]);
            Init = Attempt(E, Fw, FwLen, Variants[I]);
            if (Init == WCN_BOOT_MAGIC) break;
        }
    }
    if (Init == WCN_BOOT_MAGIC) {
        WcnLog("######## BOOT OK, attempt %u ########", I + 1);
        SleepMs(3000);
        DumpState(E, 1);
        LogVal(L"Result", 0);
        Stage(ST_LINK);
        LogVal(L"LinkStatus", (ULONG)WcnLinkRun(E));
        DumpState(E, 2);
        DumpAssert(E);
    } else {
        WcnPowerDown(E);
        LogVal(L"Result", 0x300);
    }
    DelVal(L"InProgress");

Out:
    if (E->Link != NULL) {
        ExFreePoolWithTag(E->Link, TAG);
        E->Link = NULL;
    }
    if (Fw != NULL) ExFreePoolWithTag(Fw, TAG);
    UnmapAll(E);
    LogVal(L"Done", 1);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ------------------------------------------------------------------ PnP */

static VOID StopWorker(PWCN_EXT E)
{
    if (E->Thread != NULL) {
        InterlockedExchange(&E->Stopping, 1);
        KeWaitForSingleObject(E->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(E->Thread);
        E->Thread = NULL;
    }
}

static NTSTATUS SyncDone(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS WcnPnp(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PWCN_EXT E = (PWCN_EXT)Dev->DeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS S;

    switch (Sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT Evt;
        HANDLE Th = NULL;
        KeInitializeEvent(&Evt, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, SyncDone, &Evt, TRUE, TRUE, TRUE);
        S = IoCallDriver(E->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Evt, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(S)) {
            OpenLog();
            LogVal(L"Started", 1);
            if (E->Thread == NULL &&
                NT_SUCCESS(PsCreateSystemThread(&Th, THREAD_ALL_ACCESS, NULL, NULL, NULL, BootThread, E))) {
                ObReferenceObjectByHandle(Th, THREAD_ALL_ACCESS, NULL, KernelMode, (PVOID *)&E->Thread, NULL);
                ZwClose(Th);
            }
        }
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        StopWorker(E);
        break;
    case IRP_MN_REMOVE_DEVICE:
        StopWorker(E);
        IoSkipCurrentIrpStackLocation(Irp);
        S = IoCallDriver(E->Next, Irp);
        IoDetachDevice(E->Next);
        IoDeleteDevice(Dev);
        return S;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(E->Next, Irp);
}

static NTSTATUS WcnPower(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PWCN_EXT E = (PWCN_EXT)Dev->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(E->Next, Irp);
}

static NTSTATUS WcnPass(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PWCN_EXT E = (PWCN_EXT)Dev->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(E->Next, Irp);
}

static NTSTATUS WcnAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo = NULL;
    PWCN_EXT E;
    NTSTATUS S = IoCreateDevice(Drv, sizeof(WCN_EXT), NULL, FILE_DEVICE_UNKNOWN, FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(S)) return S;
    E = (PWCN_EXT)Fdo->DeviceExtension;
    RtlZeroMemory(E, sizeof(*E));
    E->Next = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (E->Next == NULL) {
        IoDeleteDevice(Fdo);
        return STATUS_DEVICE_REMOVED;
    }
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    ULONG I;
    UNREFERENCED_PARAMETER(Reg);
    KeInitializeMutex(&g_LogMutex, 0);
    g_LogMutexInit = TRUE;
    WcnLog("=== sprdwcn driver loaded ===");
    OpenLog();
    LogVal(L"DriverLoaded", 1);
    for (I = 0; I <= IRP_MJ_MAXIMUM_FUNCTION; I++) DrvObj->MajorFunction[I] = WcnPass;
    DrvObj->MajorFunction[IRP_MJ_PNP] = WcnPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = WcnPower;
    DrvObj->DriverExtension->AddDevice = WcnAddDevice;
    return STATUS_SUCCESS;
}
