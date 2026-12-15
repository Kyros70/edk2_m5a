/*
 * sprdbatt.c - Pure WDM Battery Miniclass Driver for SC2730 PMIC / FGU
 * Target: Infinix Smart 8 (X6525 / UMS9230) - Windows 11 ARM64
 * Hardware ID: ACPI\SPRD2730
 */

#include "sprdbatt.h"
#include <ntstrsafe.h>

/* In ntifs.h, which this WDM driver does not include; exported by ntoskrnl. */
NTSYSAPI
NTSTATUS
NTAPI
ZwFlushBuffersFile(
    _In_  HANDLE FileHandle,
    _Out_ PIO_STATUS_BLOCK IoStatusBlock
    );

/* ---- text log: C:\Windows\System32\sprdbatt.log (from Android: /Windows/System32/sprdbatt.log) ----
 * One line per call, opened, written through to disk, flushed and closed, so the last line survives a crash or a
 * power cut. PASSIVE_LEVEL only (a call from anywhere else logs nothing), never under StateLock or AdiLock, and
 * never from the power IRP path (the disk may already be going down there). Cut to zero past 1 MB. */
#define SPRD_LOG_PATH       L"\\SystemRoot\\System32\\sprdbatt.log"
#define SPRD_LOG_MAXBYTES   (1024 * 1024)
#ifndef FILE_WRITE_TO_END_OF_FILE
#define FILE_WRITE_TO_END_OF_FILE 0xffffffff
#endif

static KMUTEX gSprdLogMutex;

static LONG SprdTrkToDisp(_In_ LONG Trk10);
static LONG SprdDispToTrk(_In_ LONG Disp10);

static VOID
SprdLog(
    _In_ PCSTR Fmt,
    ...
    )
{
    CHAR body[230];
    CHAR line[300];
    va_list ap;
    LARGE_INTEGER sysTime;
    LARGE_INTEGER localTime;
    TIME_FIELDS tf;
    ULONG upMs;
    UNICODE_STRING name = RTL_CONSTANT_STRING(SPRD_LOG_PATH);
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    LARGE_INTEGER off;
    HANDLE h = NULL;
    size_t len = 0;

    if (!SPRD_BATT_LOGGING) {
        return;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL || KeAreAllApcsDisabled()) {
        return;
    }
    va_start(ap, Fmt);
    (VOID)RtlStringCbVPrintfA(body, sizeof(body), Fmt, ap);
    va_end(ap);

    KeQuerySystemTime(&sysTime);
    ExSystemTimeToLocalTime(&sysTime, &localTime);
    RtlTimeToTimeFields(&localTime, &tf);
    upMs = (ULONG)(KeQueryInterruptTime() / 10000ULL);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u up=%u.%03us %s\r\n",
                             (ULONG)tf.Year, (ULONG)tf.Month, (ULONG)tf.Day,
                             (ULONG)tf.Hour, (ULONG)tf.Minute, (ULONG)tf.Second,
                             upMs / 1000U, upMs % 1000U, body);
    if (!NT_SUCCESS(RtlStringCbLengthA(line, sizeof(line), &len))) {
        return;
    }

    KeWaitForSingleObject(&gSprdLogMutex, Executive, KernelMode, FALSE, NULL);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                &oa, &iosb, NULL, FILE_ATTRIBUTE_NORMAL,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN_IF,
                                FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH,
                                NULL, 0))) {
        if (NT_SUCCESS(ZwQueryInformationFile(h, &iosb, &fsi, sizeof(fsi), FileStandardInformation)) &&
            fsi.EndOfFile.QuadPart > (LONGLONG)SPRD_LOG_MAXBYTES) {
            FILE_END_OF_FILE_INFORMATION eof;
            eof.EndOfFile.QuadPart = 0;
            (VOID)ZwSetInformationFile(h, &iosb, &eof, sizeof(eof), FileEndOfFileInformation);
        }
        off.LowPart = FILE_WRITE_TO_END_OF_FILE;
        off.HighPart = -1;
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &iosb, line, (ULONG)len, &off, NULL);
        (VOID)ZwFlushBuffersFile(h, &iosb);
        ZwClose(h);
    }
    KeReleaseMutex(&gSprdLogMutex, FALSE);
}

/* 21-point OCV-to-capacity curve, M5A device tree battery/ocv-capacity-table-0 at 25C (read from the running Android DT). Driver by Seuj09/edk2-sprd (X6525), values adapted */
typedef struct _OCV_POINT {
    ULONG Mv;
    ULONG Pct;
} OCV_POINT;

static const OCV_POINT gX6525OcvTable[] = {
    { 4370, 100 }, { 4331,  95 }, { 4275,  90 }, { 4218,  85 },
    { 4162,  80 }, { 4109,  75 }, { 4063,  70 }, { 3999,  65 },
    { 3961,  60 }, { 3907,  55 }, { 3862,  50 }, { 3836,  45 },
    { 3814,  40 }, { 3797,  35 }, { 3781,  30 }, { 3765,  25 },
    { 3726,  20 }, { 3699,  15 }, { 3670,  10 }, { 3579,   5 },
    { 3400,   0 }
};

#define X6525_OCV_COUNT (sizeof(gX6525OcvTable) / sizeof(gX6525OcvTable[0]))

/* Driver registry path copy (wmilib requires *RegistryPath from QueryWmiRegInfo) */
static WCHAR           gRegPathBuf[260];
static UNICODE_STRING  gRegPath;

/* Forward declarations */
DRIVER_INITIALIZE DriverEntry;
DRIVER_ADD_DEVICE SprdBattAddDevice;
DRIVER_UNLOAD     SprdBattUnload;

static DRIVER_DISPATCH SprdBattCreateClose;
static DRIVER_DISPATCH SprdBattDeviceControl;
static DRIVER_DISPATCH SprdBattPnp;
static DRIVER_DISPATCH SprdBattPower;
static DRIVER_DISPATCH SprdBattSystemControl;

static BCLASS_QUERY_TAG_CALLBACK            SprdBattQueryTag;
static BCLASS_QUERY_INFORMATION_CALLBACK    SprdBattQueryInformation;
static BCLASS_SET_INFORMATION_CALLBACK      SprdBattSetInformation;
static BCLASS_QUERY_STATUS_CALLBACK         SprdBattQueryStatus;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK    SprdBattSetStatusNotify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK SprdBattDisableStatusNotify;

static KDEFERRED_ROUTINE  SprdBattPollDpc;
static IO_WORKITEM_ROUTINE SprdBattPollWorker;
static WMI_QUERY_REGINFO_CALLBACK   SprdBattQueryWmiRegInfo;
static WMI_QUERY_DATABLOCK_CALLBACK SprdBattQueryWmiDataBlock;

/* --------------------------------------------------------------------------
 * Low-level ADI (SPI4) MMIO access to SC2730 PMIC
 * -------------------------------------------------------------------------- */

static VOID
SprdBattDiagWrite(
    _In_ PCWSTR Name,
    _In_ ULONG Value
    )
{
    UNICODE_STRING keyPath, valName;
    OBJECT_ATTRIBUTES oa;
    HANDLE hKey = NULL;
    ULONG disp = 0;

    if (!SPRD_BATT_LOGGING) {
        return;
    }
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) {
        return;
    }

    RtlInitUnicodeString(&keyPath, L"\\Registry\\Machine\\SYSTEM\\CurrentControlSet\\Services\\sprdbatt\\Diag");
    InitializeObjectAttributes(&oa, &keyPath, OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateKey(&hKey, KEY_WRITE, &oa, 0, NULL, REG_OPTION_VOLATILE, &disp))) {
        RtlInitUnicodeString(&valName, Name);
        (VOID)ZwSetValueKey(hKey, &valName, 0, REG_DWORD, &Value, sizeof(Value));
        ZwClose(hKey);
    }
}

static BOOLEAN
SprdAdiRead16Locked(
    _In_  PSPRD_BATT_EXT DevExt,
    _In_  USHORT Reg,
    _Out_ PUSHORT Value
    )
{
    ULONG i;
    ULONG data;
    volatile ULONG *rdCmd  = (volatile ULONG *)(DevExt->AdiBase + REG_ADI_RD_CMD);
    volatile ULONG *rdData = (volatile ULONG *)(DevExt->AdiBase + REG_ADI_RD_DATA);

    if (DevExt->AdiBase == NULL) {
        return FALSE;
    }

    WRITE_REGISTER_ULONG((PULONG)rdCmd, SPRD_ADI_SLAVE_PHYS_BASE + (ULONG)Reg);
    KeMemoryBarrier();
    KeStallExecutionProcessor(1);

    for (i = 0; i < ADI_READ_TIMEOUT_US; i++) {
        data = READ_REGISTER_ULONG((PULONG)rdData);
        if ((data & BIT_ADI_RD_BUSY) == 0) {
            *Value = (USHORT)(data & 0xFFFFU);
            return TRUE;
        }
        KeStallExecutionProcessor(1);
    }

    return FALSE;
}

static BOOLEAN
SprdAdiRead16(
    _In_  PSPRD_BATT_EXT DevExt,
    _In_  USHORT Reg,
    _Out_ PUSHORT Value
    )
{
    BOOLEAN ok;
    ExAcquireFastMutex(&DevExt->AdiLock);
    ok = SprdAdiRead16Locked(DevExt, Reg, Value);
    ExReleaseFastMutex(&DevExt->AdiLock);
    return ok;
}

/* --------------------------------------------------------------------------
 * OCV interpolation & SC2730 FGU telemetry sampling
 * -------------------------------------------------------------------------- */

static ULONG
SprdOcvToPercent(
    _In_ ULONG OcvMv
    )
{
    ULONG i;

    if (OcvMv >= gX6525OcvTable[0].Mv) {
        return 100;
    }
    if (OcvMv <= gX6525OcvTable[X6525_OCV_COUNT - 1].Mv) {
        return 0;
    }

    for (i = 0; i + 1 < X6525_OCV_COUNT; i++) {
        ULONG hiMv  = gX6525OcvTable[i].Mv;
        ULONG loMv  = gX6525OcvTable[i + 1].Mv;
        ULONG hiPct = gX6525OcvTable[i].Pct;
        ULONG loPct = gX6525OcvTable[i + 1].Pct;

        if (OcvMv <= hiMv && OcvMv >= loMv) {
            if (hiMv == loMv) {
                return hiPct;
            }
            return loPct + ((OcvMv - loMv) * (hiPct - loPct) + (hiMv - loMv) / 2U) / (hiMv - loMv);
        }
    }

    return 0;
}

static BOOLEAN
SprdAdiWrite32(
    _In_ PSPRD_BATT_EXT DevExt,
    _In_ USHORT Reg,
    _In_ ULONG Value
    )
{
    ULONG i;
    volatile ULONG *sts = (volatile ULONG *)(DevExt->AdiBase + REG_ADI_ARM_FIFO_STS);
    if (DevExt->AdiBase == NULL) {
        return FALSE;
    }
    for (i = 0; i < ADI_READ_TIMEOUT_US; i++) {
        if ((READ_REGISTER_ULONG((PULONG)sts) & BIT_ADI_FIFO_EMPTY) != 0) {
            break;
        }
        KeStallExecutionProcessor(1);
    }
    if (i == ADI_READ_TIMEOUT_US) {
        return FALSE;
    }
    for (i = 0; i < ADI_READ_TIMEOUT_US; i++) {
        if ((READ_REGISTER_ULONG((PULONG)sts) & BIT_ADI_FIFO_FULL) == 0) {
            break;
        }
        KeStallExecutionProcessor(1);
    }
    if (i == ADI_READ_TIMEOUT_US) {
        return FALSE;
    }
    WRITE_REGISTER_ULONG((PULONG)(DevExt->AdiBase + SPRD_ADI_SLAVE_OFFSET + (ULONG)Reg), Value);
    KeMemoryBarrier();
    for (i = 0; i < ADI_READ_TIMEOUT_US; i++) {
        if ((READ_REGISTER_ULONG((PULONG)sts) & BIT_ADI_WR_FREQ) == 0) {
            break;
        }
        KeStallExecutionProcessor(1);
    }
    return (i < ADI_READ_TIMEOUT_US);
}

/* Android keeps a "tracker" capacity (its coulomb counter, which IS the counter register divided by the scale below)
 * and shows a rescaled one: 0% at tracker 16.5%, 100% at 100% (fitted on three of your boots: shown 31.4/26.2/22.2
 * against tracker 42.6/38.4/35.1; the counter agrees with the tracker to within a point). */
static LONG
SprdTrkToDisp(
    _In_ LONG Trk10
    )
{
    LONGLONG num = ((LONGLONG)Trk10 - SPRD_BATT_ANDROID_FLOOR10) * 1000LL;
    LONGLONG den = 1000LL - SPRD_BATT_ANDROID_FLOOR10;
    LONGLONG d = (num >= 0) ? (num + den / 2) / den : (num - den / 2) / den;
    if (d < 0) d = 0;
    if (d > 1000) d = 1000;
    return (LONG)d;
}

static LONG
SprdDispToTrk(
    _In_ LONG Disp10
    )
{
    LONGLONG t;
    if (Disp10 < 0) Disp10 = 0;
    if (Disp10 > 1000) Disp10 = 1000;
    t = SPRD_BATT_ANDROID_FLOOR10 + ((LONGLONG)Disp10 * (1000LL - SPRD_BATT_ANDROID_FLOOR10) + 500LL) / 1000LL;
    return (LONG)t;
}

static ULONG
SprdMedianU32(
    _Inout_updates_(N) PULONG V,
    _In_ ULONG N
    )
{
    ULONG i, j;
    for (i = 1; i < N; i++) {
        ULONG x = V[i];
        for (j = i; j > 0 && V[j - 1] > x; j--) {
            V[j] = V[j - 1];
        }
        V[j] = x;
    }
    return V[N / 2];
}

static LONG
SprdMedianS32(
    _Inout_updates_(N) PLONG V,
    _In_ ULONG N
    )
{
    ULONG i, j;
    for (i = 1; i < N; i++) {
        LONG x = V[i];
        for (j = i; j > 0 && V[j - 1] > x; j--) {
            V[j] = V[j - 1];
        }
        V[j] = x;
    }
    return V[N / 2];
}

static BOOLEAN
SprdReadClbcntOnce(
    _In_  PSPRD_BATT_EXT DevExt,
    _Out_ PLONG Out
    )
{
    USHORT lo = 0;
    USHORT hi = 0;
    if (!SprdAdiRead16(DevExt, SC2730_FGU_CLBCNT_VALL, &lo) ||
        !SprdAdiRead16(DevExt, SC2730_FGU_CLBCNT_VALH, &hi)) {
        return FALSE;
    }
    *Out = (LONG)(((ULONG)hi << 16) | (ULONG)lo);
    return TRUE;
}

/* The ADI bus is shared (Linux takes a hardware spinlock around it, and sprdpwrkey uses it without our lock), and
 * the 32-bit counter is two 16-bit reads that can straddle a carry. Read it twice back to back and accept it only
 * when both agree (the counter moves by less than one count in the microseconds between the reads); otherwise a
 * wrong word becomes a jump of 65536 or more counts. Give up after four tries and skip the counter this round. */
static BOOLEAN
SprdReadClbcnt(
    _In_  PSPRD_BATT_EXT DevExt,
    _Out_ PLONG Out
    )
{
    ULONG attempt;
    for (attempt = 0; attempt < 4; attempt++) {
        LONG a = 0;
        LONG b = 0;
        LONGLONG d;
        if (!SprdReadClbcntOnce(DevExt, &a) || !SprdReadClbcntOnce(DevExt, &b)) {
            continue;
        }
        d = (LONGLONG)(LONG)((ULONG)b - (ULONG)a);
        if (d < 0) {
            d = -d;
        }
        if (d <= 2048) {
            *Out = b;
            return TRUE;
        }
    }
    return FALSE;
}

static VOID
SprdFguWriteUserAreaLocked(
    _In_ PSPRD_BATT_EXT DevExt,
    _In_ USHORT SetReg,
    _In_ USHORT ClrReg,
    _In_ USHORT Mask,
    _In_ USHORT Value
    )
{
    USHORT clr = 0;
    USHORT set = 0;

    if (!SprdAdiRead16Locked(DevExt, ClrReg, &clr) ||
        !SprdAdiRead16Locked(DevExt, SetReg, &set)) {
        return;
    }

    (VOID)SprdAdiWrite32(DevExt, ClrReg, (ULONG)(USHORT)(clr | Mask));
    KeStallExecutionProcessor(210);
    (VOID)SprdAdiWrite32(DevExt, SetReg, (ULONG)(USHORT)((set & (USHORT)~Mask) | (Value & Mask)));
    KeStallExecutionProcessor(210);
    (VOID)SprdAdiWrite32(DevExt, ClrReg, (ULONG)(USHORT)(clr & (USHORT)~Mask));
    KeStallExecutionProcessor(210);
}

/*
 * Write capacity (0.1% units, 0..1000) to BOTH SC2730_FGU_USER_AREA (last_cap
 * + NORMAL_POWERTON 0x5 mode) and SC2730_FGU_USER_AREA1 (normal_temperature_cap,
 * which Unisoc Android sc27xx_fgu_get_boot_capacity reads into init_cap).
 */
static VOID
SprdSaveLastCap(
    _In_ PSPRD_BATT_EXT DevExt,
    _In_ LONG Cap10,
    _In_ LONG Trk10
    )
{
    USHORT capEnc;
    USHORT trkEnc;
    USHORT uaStatus = 0;
    USHORT uaMask;
    USHORT uaVal;

    if (Cap10 < 0) {
        Cap10 = 0;
    } else if (Cap10 > 1000) {
        Cap10 = 1000;
    }

    if (Trk10 < 0) {
        Trk10 = 0;
    } else if (Trk10 > 1000) {
        Trk10 = 1000;
    }

    capEnc = (USHORT)((((ULONG)Cap10 / 10U) & 0xFFU) |
                      ((((ULONG)Cap10 % 10U) & 0xFU) << 8));
    trkEnc = (USHORT)((((ULONG)Trk10 / 10U) & 0xFFU) |
                      ((((ULONG)Trk10 % 10U) & 0xFU) << 8));

    ExAcquireFastMutex(&DevExt->AdiLock);
    if (DevExt->AdiBase != NULL) {
        uaMask = SC27XX_FGU_CAP_AREA_MASK;
        uaVal  = capEnc;
        if (SprdAdiRead16Locked(DevExt, SC2730_FGU_USER_AREA, &uaStatus)) {
            USHORT mode = (USHORT)((uaStatus & SC27XX_FGU_MODE_AREA_MASK) >> SC27XX_FGU_MODE_AREA_SHIFT);
            if (mode != SC27XX_FGU_NORMAL_POWERTON) {
                uaMask = (USHORT)(SC27XX_FGU_MODE_AREA_MASK | SC27XX_FGU_CAP_AREA_MASK);
                uaVal  = (USHORT)((SC27XX_FGU_NORMAL_POWERTON << SC27XX_FGU_MODE_AREA_SHIFT) | capEnc);
            }
        }

        SprdFguWriteUserAreaLocked(
            DevExt,
            SC2730_FGU_USER_AREA_SET,
            SC2730_FGU_USER_AREA_CLEAR,
            uaMask,
            uaVal
        );
        SprdFguWriteUserAreaLocked(
            DevExt,
            SC2730_FGU_USER_AREA_SET1,
            SC2730_FGU_USER_AREA_CLEAR1,
            SC27XX_FGU_CAP_AREA_MASK,
            trkEnc
        );
    }
    ExReleaseFastMutex(&DevExt->AdiLock);
}

static VOID
SprdBattFlushSavedCap(
    _In_ PSPRD_BATT_EXT DevExt,
    _In_ BOOLEAN AllowLog
    )
{
    BOOLEAN needFlush = FALSE;
    BOOLEAN blocked = FALSE;
    BOOLEAN tooEarly = FALSE;
    LONG cap10 = 0;
    LONG androidCap = -1;

    if (KeGetCurrentIrql() > APC_LEVEL) {
        return;
    }

    ExAcquireFastMutex(&DevExt->StateLock);
    if (DevExt->AndroidCapValid) {
        androidCap = DevExt->AndroidCap10;
    }
    if (DevExt->CcInit && DevExt->CurCap10 != DevExt->SavedCap10) {
        cap10 = DevExt->CurCap10;
        if (DevExt->WriteLatched ||
            (DevExt->AndroidCapValid &&
             (cap10 < DevExt->AndroidCap10 - SPRD_BATT_ANDROID_MAX_DROP10 ||
              cap10 > DevExt->AndroidCap10 + SPRD_BATT_ANDROID_MAX_DROP10))) {
            blocked = TRUE;
        } else if (((ULONGLONG)KeQueryInterruptTime() - DevExt->StartTime100ns) < SPRD_BATT_WRITE_DELAY_100NS) {
            tooEarly = TRUE;
        } else {
            DevExt->SavedCap10 = cap10;
            needFlush = TRUE;
        }
    }
    ExReleaseFastMutex(&DevExt->StateLock);

    if (needFlush && DevExt->AdiBase != NULL) {
        SprdSaveLastCap(DevExt, cap10, SprdDispToTrk(cap10));
    }
    if (AllowLog && (needFlush || blocked || tooEarly)) {
        SprdLog("flush at stop: cap=%d android=%d -> %s", cap10, androidCap,
                blocked ? "NOT written (writes latched off or more than 15 points from what Android saved)" :
                (tooEarly ? "NOT written (less than 30 s since start)" : "written to the PMIC"));
    }
}

static BOOLEAN
SprdBattSampleHardware(
    _In_  PSPRD_BATT_EXT DevExt,
    _Out_ PSPRD_BATT_SAMPLE OutSample
    )
{
    USHORT rawV = 0;
    USHORT rawI = 0;
    USHORT chgStat = 0;
    ULONG i;
    ULONG avgVoltRaw;
    LONG  avgCurRaw;
    ULONG voltMv;
    LONG  curMa;
    LONG  ocvSigned;
    LONG  rMohm;
    ULONG ocvMv;
    ULONG rawPct;
    ULONG finalPct;
    ULONG state;
    LONG  rateMw;
    BOOLEAN vbus = FALSE;

    RtlZeroMemory(OutSample, sizeof(*OutSample));

    /* Seven reads ~100 us apart and the MEDIAN, not the mean. The ADI bus is shared, and a read now and then
     * returns a wild word: the log showed one sample at 2735 mV among readings near 3600 mV, which snapped the
     * battery to 0% and shut Windows down. A median ignores up to three bad reads out of seven. */
    {
        ULONG vS[7];
        LONG iS[7];
        ULONG vN = 0;
        ULONG iN = 0;
        for (i = 0; i < 7; i++) {
            if (SprdAdiRead16(DevExt, SC2730_FGU_VOLTAGE, &rawV) &&
                rawV != 0 && rawV != 0xFFFFU) {
                vS[vN++] = (ULONG)rawV;
            }
            if (SprdAdiRead16(DevExt, SC2730_FGU_CURRENT, &rawI) &&
                rawI != 0xFFFFU) {
                iS[iN++] = (LONG)rawI - SC2730_FGU_CUR_BASE_ADC;
            }
            if (i < 6) {
                KeStallExecutionProcessor(100);
            }
        }
        if (vN < 3) {
            return FALSE;
        }
        avgVoltRaw = SprdMedianU32(vS, vN);
        if (iN > 0) {
            avgCurRaw = SprdMedianS32(iS, iN);
            curMa = (avgCurRaw * 1000) / SC2730_FGU_CUR_1000MA_ADC;
        } else {
            curMa = 0;
        }
    }
    voltMv = (avgVoltRaw * 1000U + SC2730_FGU_VOLT_1000MV_ADC / 2U) / SC2730_FGU_VOLT_1000MV_ADC;
    if (voltMv < 2500U || voltMv > 5000U) {
        return FALSE;
    }

    if (curMa > 3500 || curMa < -3500) {
        return FALSE;
    }

    if (SprdAdiRead16(DevExt, SC2730_CHARGER_STATUS, &chgStat) && chgStat != 0xFFFFU) {
        vbus = ((chgStat & SC2730_CHARGER_VBUS_MASK) != 0);
    }

    /* IR-compensated Open Circuit Voltage */
    /* Effective resistance rises as the cell empties (DT: 100 mOhm at 25C, but measured on the M5A at ~23C: 3523 mV at -643 mA vs 3687 mV relaxed at 13% means ~250 mOhm near 3.6 V). Ramp 140 mOhm at >=3800 mV up to 250 mOhm at <=3600 mV. Empirical, from one data set. */
    if (voltMv >= 3800U) {
        rMohm = 140;
    } else if (voltMv <= 3600U) {
        rMohm = 250;
    } else {
        rMohm = 250 - (LONG)((voltMv - 3600U) * 110U / 200U);
    }
    ocvSigned = (LONG)voltMv - (curMa * rMohm) / 1000;
    if (ocvSigned < 3000) {
        ocvMv = 3000;
    } else if (ocvSigned > 4500) {
        ocvMv = 4500;
    } else {
        ocvMv = (ULONG)ocvSigned;
    }

    rawPct = SprdOcvToPercent(ocvMv);

    /* Same percentage source as Android: start from the capacity Android saved in the FGU user area (0.1% units), then follow the FGU coulomb counter. The result is saved back to BOTH USER_AREA and USER_AREA1 so Android boots at the same number. */
    {
        LONG clb = 0;
        BOOLEAN clbOk = SprdReadClbcnt(DevExt, &clb);
        USHORT ua = 0;
        USHORT ua1 = 0;
        BOOLEAN uaOk = FALSE;
        BOOLEAN ua1Ok = FALSE;
        BOOLEAN needInitRead = FALSE;
        BOOLEAN save = FALSE;
        LONG saveCap10 = 0;
        LARGE_INTEGER nowT;
        BOOLEAN firstInit = FALSE;
        LONG implied10 = 0;
        BOOLEAN jumped = FALSE;
        LONG jumpD10 = 0;
        LONG jumpOld = 0;
        LONG jumpNew = 0;
        USHORT logUa = 0;
        USHORT logUa1 = 0;
        LONG logLast0 = -1;
        LONG logLast1 = -1;
        LONG logStart = 0;
        LONG logVolt10 = 0;
        LONG logCap10 = 0;
        LONG logSrc = 0;
        LONG logTrk = 0;
        BOOLEAN saveBlocked = FALSE;
        BOOLEAN saveWaiting = FALSE;
        BOOLEAN lowVoltSustained = FALSE;
        BOOLEAN writeDelayOk;

        KeQuerySystemTime(&nowT);
        writeDelayOk = ((ULONGLONG)KeQueryInterruptTime() - DevExt->StartTime100ns) >= SPRD_BATT_WRITE_DELAY_100NS;
        ExAcquireFastMutex(&DevExt->StateLock);
        needInitRead = !DevExt->CcInit;
        ExReleaseFastMutex(&DevExt->StateLock);

        if (needInitRead) {
            uaOk  = SprdAdiRead16(DevExt, SC2730_FGU_USER_AREA, &ua);
            ua1Ok = SprdAdiRead16(DevExt, SC2730_FGU_USER_AREA1, &ua1);
        }

        ExAcquireFastMutex(&DevExt->StateLock);
        {
            LONG cap10 = DevExt->CurCap10;

            if (!DevExt->CcInit) {
                LONG start = (LONG)rawPct * 10;
                BOOLEAN uaValid = FALSE;
                BOOLEAN ua1Valid = FALSE;
                LONG last0 = -1;
                LONG last1 = -1;

                if (uaOk) {
                    USHORT mode = (USHORT)((ua & SC27XX_FGU_MODE_AREA_MASK) >> SC27XX_FGU_MODE_AREA_SHIFT);
                    USHORT capRaw = (USHORT)(ua & SC27XX_FGU_CAP_AREA_MASK);
                    USHORT whole  = (USHORT)(capRaw & 0xFFU);
                    USHORT dec    = (USHORT)((capRaw >> 8) & 0xFU);
                    if (mode == SC27XX_FGU_NORMAL_POWERTON &&
                        capRaw != 0U && capRaw != SC27XX_FGU_DEFAULT_CAP &&
                        whole <= 100U && dec < 10U) {
                        LONG c = (LONG)whole * 10 + (LONG)dec;
                        if (c <= 1000) {
                            last0 = c;
                            uaValid = TRUE;
                        }
                    }
                }
                if (ua1Ok) {
                    USHORT capRaw1 = (USHORT)(ua1 & SC27XX_FGU_CAP_AREA_MASK);
                    USHORT whole1  = (USHORT)(capRaw1 & 0xFFU);
                    USHORT dec1    = (USHORT)((capRaw1 >> 8) & 0xFU);
                    if (capRaw1 != 0U &&
                        capRaw1 != SC27XX_FGU_DEFAULT_CAP &&
                        capRaw1 != SC27XX_FGU_RTC2_RESET_VALUE &&
                        whole1 <= 100U && dec1 < 10U) {
                        LONG c1 = (LONG)whole1 * 10 + (LONG)dec1;
                        if (c1 <= 1000) {
                            last1 = c1;
                            ua1Valid = TRUE;
                        }
                    }
                }

                /* Start exactly where Android is. Its tracker is the coulomb counter itself, so when the counter
                 * agrees with the tracker Android saved (user area 1) the counter was seeded by Android and keeps
                 * counting while Windows runs: show what it says now. If the counter was reset (it reads near 0
                 * after a cold power-off) start from the percentage Android last showed (user area) and count from
                 * there. The voltage estimate is only the last resort when Android saved nothing usable. */
                {
                    LONG trkAbs = (LONG)(((LONGLONG)clb * 10000LL) /
                        (36LL * SPRD_BATT_FGU_SAMPLE_HZ * SC2730_FGU_CUR_1000MA_ADC * SPRD_BATT_DESIGN_MAH));
                    BOOLEAN seeded = FALSE;
                    if (clbOk && ua1Valid && clb > 0) {
                        LONG dd = trkAbs - last1;
                        if (dd < 0) dd = -dd;
                        seeded = (dd <= 100);
                    }
                    logTrk = trkAbs;
                    if (seeded) {
                        start = SprdTrkToDisp(trkAbs);
                        logSrc = 1;
                    } else if (uaValid) {
                        start = last0;
                        logSrc = 2;
                    } else if (ua1Valid) {
                        start = SprdTrkToDisp(last1);
                        logSrc = 3;
                    } else {
                        logSrc = 4;
                    }
                }

                cap10 = start;
                logUa = ua;
                logUa1 = ua1;
                logLast0 = last0;
                logLast1 = last1;
                logVolt10 = (LONG)rawPct * 10;
                logStart = start;
                if (clbOk) {
                    DevExt->InitClb = clb;
                    DevExt->InitCap10 = start;
                    DevExt->CurCap10 = start;
                    DevExt->CcInit = TRUE;
                    DevExt->LastClbTime = nowT.QuadPart;
                    firstInit = TRUE;
                    /* What Android last saved: the baseline for the "do not write 15 points lower" rule. */
                    DevExt->AndroidCapValid = (uaValid || ua1Valid);
                    DevExt->AndroidCap10 = uaValid ? last0 : SprdTrkToDisp(last1);
                    /* Android said ~100, Windows detects ~80: something is off with this reading, so this
                     * session never writes the PMIC (the later samples are not allowed to talk it back up). */
                    if (DevExt->AndroidCapValid &&
                        (start < DevExt->AndroidCap10 - SPRD_BATT_ANDROID_MAX_DROP10 ||
                         start > DevExt->AndroidCap10 + SPRD_BATT_ANDROID_MAX_DROP10)) {
                        DevExt->WriteLatched = TRUE;
                    }
                    /* What the absolute counter says: Android seeds it to capacity x 5100 mAh x 4773.6 counts
                     * (init_clbcnt 24343569 at 100%), so this is the capacity it still holds, 0.1% units. */
                    implied10 = SprdTrkToDisp(logTrk);
                    if (uaValid && ua1Valid && last0 == start && last1 == start) {
                        DevExt->SavedCap10 = start;
                    } else {
                        DevExt->SavedCap10 = -1;
                    }
                }
            } else if (clbOk) {
                LONGLONG delta = (LONGLONG)(LONG)((ULONG)clb - (ULONG)DevExt->InitClb);
                LONGLONG den = 36LL * SPRD_BATT_FGU_SAMPLE_HZ * SC2730_FGU_CUR_1000MA_ADC * SPRD_BATT_DESIGN_MAH *
                               (1000LL - SPRD_BATT_ANDROID_FLOOR10);
                LONGLONG num = delta * 10000LL * 1000LL;
                LONGLONG d10 = (num >= 0) ? (num + den / 2) / den : (num - den / 2) / den;
                LONGLONG v = (LONGLONG)DevExt->InitCap10 + d10;
                /* The cell cannot change faster than the current limit allows (3.5 A is 0.19 points per second),
                 * so a bigger step than that since the last sample is a counter reset or a bad read: keep the
                 * percentage we show and start counting from here. Logged as ClbJump* in Diag. */
                {
                    LONGLONG sec = (nowT.QuadPart - DevExt->LastClbTime) / 10000000LL;
                    LONGLONG maxD;
                    if (DevExt->LastClbTime == 0 || sec < 1) {
                        sec = 1;
                    }
                    if (sec > 86400) {
                        sec = 86400;
                    }
                    maxD = 20 + sec / 5;
                    if (maxD > 1000) {
                        maxD = 1000;
                    }
                    if (d10 > maxD || d10 < -maxD) {
                        jumped = TRUE;
                        jumpD10 = (LONG)d10;
                        jumpOld = DevExt->InitClb;
                        jumpNew = clb;
                        DevExt->JumpCount++;
                        DevExt->InitClb = clb;
                        DevExt->InitCap10 = cap10;
                        d10 = 0;
                        v = (LONGLONG)cap10;
                    }
                    DevExt->LastClbTime = nowT.QuadPart;
                }
                /* Charger finished: Android calls it full too. */
                if (vbus && cap10 >= 950 && voltMv >= 4300U && curMa >= 0 && curMa <= 120) {
                    v = 1000;
                }
                /* Only the "critical" flag looks at the voltage now (3.45 V open-circuit for 15 s, the design
                 * minimum); the percentage is Android's counter alone, no voltage clamp, no snapping. */
                if (!vbus && ocvMv <= X6525_CRITICAL_VOLTAGE_MV) {
                    if (DevExt->LowVoltSince == 0) {
                        DevExt->LowVoltSince = (ULONGLONG)KeQueryInterruptTime();
                    }
                    lowVoltSustained = ((ULONGLONG)KeQueryInterruptTime() - DevExt->LowVoltSince) >= 150000000ULL;
                } else {
                    DevExt->LowVoltSince = 0;
                }
                if (v < 0) v = 0;
                if (v > 1000) v = 1000;
                if (v == 0 || v == 1000 || v != (LONGLONG)DevExt->InitCap10 + d10) {
                    DevExt->InitCap10 = (LONG)v;
                    DevExt->InitClb = clb;
                }
                cap10 = (LONG)v;
            }

            DevExt->CurCap10 = cap10;
            DevExt->SmoothPct = (ULONG)((cap10 + 5) / 10);
            DevExt->HasSmoothPct = TRUE;
            finalPct = DevExt->SmoothPct;

            if (DevExt->CcInit) {
                LONG d = (DevExt->SavedCap10 < 0) ? 1000 : (cap10 - DevExt->SavedCap10);
                if (d < 0) d = -d;
                if (d >= 5 && !(cap10 <= 20 && voltMv > 3600U)) {
                    if (DevExt->WriteLatched ||
                        (DevExt->AndroidCapValid &&
                         (cap10 < DevExt->AndroidCap10 - SPRD_BATT_ANDROID_MAX_DROP10 ||
                          cap10 > DevExt->AndroidCap10 + SPRD_BATT_ANDROID_MAX_DROP10))) {
                        saveBlocked = TRUE;
                    } else if (!writeDelayOk) {
                        saveWaiting = TRUE;
                    } else {
                        DevExt->SavedCap10 = cap10;
                        saveCap10 = cap10;
                        save = TRUE;
                    }
                }
            }
            logCap10 = cap10;
        }

        /* Determine Windows BATTERY_STATUS PowerState & signed Rate (mW) */
        rateMw = (LONG)(((LONGLONG)curMa * (LONGLONG)voltMv) / 1000LL);

        if (vbus || curMa > 25) {
            state = BATTERY_POWER_ON_LINE;
            if (curMa > 15) {
                state |= BATTERY_CHARGING;
                if (rateMw < 0) rateMw = -rateMw;
            } else if (curMa < -25) {
                state |= BATTERY_DISCHARGING;
                if (rateMw > 0) rateMw = -rateMw;
            } else if (finalPct < 99U) {
                state |= BATTERY_CHARGING;
                if (rateMw < 0) rateMw = 0;
            } else {
                rateMw = 0;
            }
        } else {
            state = BATTERY_DISCHARGING;
            if (rateMw > 0) {
                rateMw = -rateMw;
            }
            if (lowVoltSustained) {
                state |= BATTERY_CRITICAL;
            }
        }

        OutSample->VoltageMv    = voltMv;
        OutSample->CurrentMa    = curMa;
        OutSample->OcvMv        = ocvMv;
        OutSample->Percent      = finalPct;
        OutSample->RemainingMwh = (finalPct * X6525_FULL_CAPACITY_MWH + 50U) / 100U;
        OutSample->RateMw       = rateMw;
        OutSample->PowerState   = state;
        OutSample->VbusPresent  = vbus;
        OutSample->Valid        = TRUE;

        DevExt->LastSample = *OutSample;
        ExReleaseFastMutex(&DevExt->StateLock);

        if (save) {
            SprdSaveLastCap(DevExt, saveCap10, SprdDispToTrk(saveCap10));
        }
        {
            static ULONG trSeq;
            trSeq++;
            SprdBattDiagWrite(L"TrSeq", trSeq);
            SprdBattDiagWrite(L"TrClb", (ULONG)clb);
            SprdBattDiagWrite(L"TrClbOk", clbOk ? 1U : 0U);
            SprdBattDiagWrite(L"TrInitClb", (ULONG)DevExt->InitClb);
            SprdBattDiagWrite(L"TrInitCap10", (ULONG)DevExt->InitCap10);
            SprdBattDiagWrite(L"TrCap10", (ULONG)logCap10);
            SprdBattDiagWrite(L"TrRawPct", rawPct);
            SprdBattDiagWrite(L"TrVoltMv", voltMv);
            SprdBattDiagWrite(L"TrCurMa", (ULONG)curMa);
            SprdBattDiagWrite(L"TrVbus", vbus ? 1U : 0U);
            if (firstInit) {
                SprdBattDiagWrite(L"ClbFirst", (ULONG)clb);
                SprdBattDiagWrite(L"ClbImplied10", (ULONG)implied10);
            }
            if (jumped) {
                SprdBattDiagWrite(L"ClbJumps", (ULONG)DevExt->JumpCount);
                SprdBattDiagWrite(L"ClbJumpD10", (ULONG)jumpD10);
                SprdBattDiagWrite(L"ClbJumpOld", (ULONG)jumpOld);
                SprdBattDiagWrite(L"ClbJumpNew", (ULONG)jumpNew);
            }
            if (firstInit) {
                SprdLog("init: USER_AREA=0x%04x USER_AREA1=0x%04x | Android saved: area=%d area1=%d | voltage estimate=%d | start=%d | counter=%d implied=%d | android valid=%u | PMIC writes latched off=%u | start source=%d (1 counter, 2 area, 3 area1, 4 voltage) counter-tracker=%d (all in 0.1 percent)",
                        (ULONG)logUa, (ULONG)logUa1, logLast0, logLast1, logVolt10, logStart, clb, implied10,
                        (ULONG)DevExt->AndroidCapValid, (ULONG)DevExt->WriteLatched, logSrc, logTrk);
            }
            if (jumped) {
                SprdLog("COUNTER JUMP ignored: step=%d old=%d new=%d total=%d", jumpD10, jumpOld, jumpNew,
                        (LONG)DevExt->JumpCount);
            }
            if (!clbOk) {
                SprdLog("counter read failed (two reads never agreed)");
            }
            {
                static ULONG logSeq;
                logSeq++;
                SprdLog("s#%u %umV %dmA vbus=%u raw=%u ocv=%umV clb=%d init=%d@%d cap=%d saved=%d android=%d pmic=%s",
                        logSeq, voltMv, curMa, vbus ? 1U : 0U, rawPct, ocvMv, clb, DevExt->InitClb,
                        DevExt->InitCap10, logCap10, DevExt->SavedCap10,
                        DevExt->AndroidCapValid ? DevExt->AndroidCap10 : -1,
                        save ? "WRITE" : (saveBlocked ? "BLOCKED(15+ from android)" : (saveWaiting ? "WAIT(30s after start)" : "-")));
            }
        }
    }

    return TRUE;
}

/* --------------------------------------------------------------------------
 * Periodic polling timer -> DPC -> passive-level work item
 * -------------------------------------------------------------------------- */

static VOID
SprdBattPollWorker(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_opt_ PVOID Context
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;
    SPRD_BATT_SAMPLE sample;
    BOOLEAN notify = FALSE;

    UNREFERENCED_PARAMETER(DeviceObject);

    if (InterlockedCompareExchange(&devExt->Stopping, 0, 0) == 0) {
        if (SprdBattSampleHardware(devExt, &sample)) {
            ExAcquireFastMutex(&devExt->StateLock);
            if (devExt->NotifyEnabled) {
                if (sample.PowerState != devExt->NotifySpec.PowerState ||
                    sample.RemainingMwh < devExt->NotifySpec.LowCapacity ||
                    sample.RemainingMwh > devExt->NotifySpec.HighCapacity) {
                    notify = TRUE;
                }
            }
            ExReleaseFastMutex(&devExt->StateLock);

            if (notify && devExt->ClassHandle != NULL) {
                BatteryClassStatusNotify(devExt->ClassHandle);
            }
        }
    }

    InterlockedExchange(&devExt->WorkItemQueued, 0);
    KeSetEvent(&devExt->WorkItemIdleEvent, IO_NO_INCREMENT, FALSE);
}

static VOID
SprdBattPollDpc(
    _In_ PKDPC Dpc,
    _In_opt_ PVOID DeferredContext,
    _In_opt_ PVOID SystemArgument1,
    _In_opt_ PVOID SystemArgument2
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeferredContext;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(SystemArgument1);
    UNREFERENCED_PARAMETER(SystemArgument2);

    if (devExt == NULL || InterlockedCompareExchange(&devExt->Stopping, 0, 0) != 0) {
        return;
    }

    if (devExt->PollWorkItem != NULL &&
        InterlockedCompareExchange(&devExt->WorkItemQueued, 1, 0) == 0) {
        KeClearEvent(&devExt->WorkItemIdleEvent);
        IoQueueWorkItem(devExt->PollWorkItem, SprdBattPollWorker, DelayedWorkQueue, devExt);
    }
}

/* --------------------------------------------------------------------------
 * Battery Class Miniclass Callbacks (battc.sys)
 * -------------------------------------------------------------------------- */

static NTSTATUS
SprdBattQueryTag(
    _In_  PVOID Context,
    _Out_ PULONG BatteryTag
    )
{
    UNREFERENCED_PARAMETER(Context);
    *BatteryTag = SPRD_BATT_TAG;
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattCopyWideString(
    _In_ PCWSTR Src,
    _Out_writes_bytes_to_(BufferLength, *ReturnedLength) PVOID Buffer,
    _In_ ULONG BufferLength,
    _Out_ PULONG ReturnedLength
    )
{
    ULONG len = 0;
    ULONG bytes;

    while (Src[len] != L'\0') {
        len++;
    }
    bytes = (len + 1) * sizeof(WCHAR);
    *ReturnedLength = bytes;
    if (Buffer == NULL || BufferLength < bytes) {
        return STATUS_BUFFER_TOO_SMALL;
    }
    RtlCopyMemory(Buffer, Src, bytes);
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattQueryInformation(
    _In_  PVOID Context,
    _In_  ULONG BatteryTag,
    _In_  BATTERY_QUERY_INFORMATION_LEVEL Level,
    _In_  LONG AtRate,
    _Out_writes_bytes_to_(BufferLength, *ReturnedLength) PVOID Buffer,
    _In_  ULONG BufferLength,
    _Out_ PULONG ReturnedLength
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;

    UNREFERENCED_PARAMETER(AtRate);

    *ReturnedLength = 0;
    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    switch (Level) {
    case BatteryInformation: {
        BATTERY_INFORMATION info;
        if (BufferLength < sizeof(info)) {
            *ReturnedLength = sizeof(info);
            return STATUS_BUFFER_TOO_SMALL;
        }
        RtlZeroMemory(&info, sizeof(info));
        info.Capabilities        = BATTERY_SYSTEM_BATTERY;
        info.Technology          = 1; /* Secondary (rechargeable) */
        info.Chemistry[0]        = 'L';
        info.Chemistry[1]        = 'I';
        info.Chemistry[2]        = 'O';
        info.Chemistry[3]        = 'N';
        info.DesignedCapacity    = X6525_DESIGN_CAPACITY_MWH;
        info.FullChargedCapacity = X6525_FULL_CAPACITY_MWH;
        info.DefaultAlert1       = X6525_ALERT1_MWH;
        info.DefaultAlert2       = X6525_ALERT2_MWH;
        info.CriticalBias        = 0;
        info.CycleCount          = 0;
        RtlCopyMemory(Buffer, &info, sizeof(info));
        *ReturnedLength = sizeof(info);
        return STATUS_SUCCESS;
    }

    case BatteryGranularityInformation: {
        BATTERY_REPORTING_SCALE scale;
        if (BufferLength < sizeof(scale)) {
            *ReturnedLength = sizeof(scale);
            return STATUS_BUFFER_TOO_SMALL;
        }
        scale.Granularity = X6525_GRANULARITY_MWH;
        scale.Capacity    = X6525_FULL_CAPACITY_MWH;
        RtlCopyMemory(Buffer, &scale, sizeof(scale));
        *ReturnedLength = sizeof(scale);
        return STATUS_SUCCESS;
    }

    case BatteryEstimatedTime: {
        ULONG estSec = BATTERY_UNKNOWN_TIME;
        SPRD_BATT_SAMPLE sample;

        if (BufferLength < sizeof(ULONG)) {
            *ReturnedLength = sizeof(ULONG);
            return STATUS_BUFFER_TOO_SMALL;
        }

        ExAcquireFastMutex(&devExt->StateLock);
        sample = devExt->LastSample;
        ExReleaseFastMutex(&devExt->StateLock);

        if (sample.Valid && (sample.PowerState & BATTERY_DISCHARGING) != 0) {
            LONG rate = (AtRate < 0) ? -AtRate : ((sample.RateMw < 0) ? -sample.RateMw : 0);
            if (rate > 50) {
                ULONGLONG sec = ((ULONGLONG)sample.RemainingMwh * 3600ULL) / (ULONGLONG)rate;
                estSec = (sec > 0x00FFFFFFULL) ? 0x00FFFFFFU : (ULONG)sec;
            }
        }

        *(PULONG)Buffer = estSec;
        *ReturnedLength = sizeof(ULONG);
        return STATUS_SUCCESS;
    }

    case BatteryDeviceName:
        return SprdBattCopyWideString(L"X6525-LI-ION", Buffer, BufferLength, ReturnedLength);

    case BatteryManufactureName:
        return SprdBattCopyWideString(L"Infinix", Buffer, BufferLength, ReturnedLength);

    case BatteryUniqueID:
        return SprdBattCopyWideString(L"X6525-SC2730-FGU-0", Buffer, BufferLength, ReturnedLength);

    case BatterySerialNumber:
        return SprdBattCopyWideString(L"00000001", Buffer, BufferLength, ReturnedLength);

    default:
        return STATUS_INVALID_DEVICE_REQUEST;
    }
}

static NTSTATUS
SprdBattSetInformation(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ BATTERY_SET_INFORMATION_LEVEL Level,
    _In_opt_ PVOID Buffer
    )
{
    UNREFERENCED_PARAMETER(Context);
    UNREFERENCED_PARAMETER(Buffer);

    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    if (Level == BatteryCriticalBias) {
        return STATUS_SUCCESS;
    }

    return STATUS_INVALID_DEVICE_REQUEST;
}

static NTSTATUS
SprdBattQueryStatus(
    _In_  PVOID Context,
    _In_  ULONG BatteryTag,
    _Out_ PBATTERY_STATUS BatteryStatus
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;
    SPRD_BATT_SAMPLE sample;

    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    if (!SprdBattSampleHardware(devExt, &sample)) {
        ExAcquireFastMutex(&devExt->StateLock);
        sample = devExt->LastSample;
        ExReleaseFastMutex(&devExt->StateLock);
    }

    if (sample.Valid) {
        BatteryStatus->PowerState = sample.PowerState;
        BatteryStatus->Capacity   = sample.RemainingMwh;
        BatteryStatus->Voltage    = sample.VoltageMv;
        BatteryStatus->Rate       = sample.RateMw;
    } else {
        BatteryStatus->PowerState = BATTERY_DISCHARGING;
        BatteryStatus->Capacity   = BATTERY_UNKNOWN_CAPACITY;
        BatteryStatus->Voltage    = BATTERY_UNKNOWN_VOLTAGE;
        BatteryStatus->Rate       = (LONG)BATTERY_UNKNOWN_RATE;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattSetStatusNotify(
    _In_ PVOID Context,
    _In_ ULONG BatteryTag,
    _In_ PBATTERY_NOTIFY BatteryNotify
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;

    if (BatteryTag != SPRD_BATT_TAG) {
        return STATUS_NO_SUCH_DEVICE;
    }

    ExAcquireFastMutex(&devExt->StateLock);
    devExt->NotifySpec    = *BatteryNotify;
    devExt->NotifyEnabled = TRUE;
    ExReleaseFastMutex(&devExt->StateLock);

    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattDisableStatusNotify(
    _In_ PVOID Context
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)Context;

    ExAcquireFastMutex(&devExt->StateLock);
    devExt->NotifyEnabled = FALSE;
    ExReleaseFastMutex(&devExt->StateLock);

    return STATUS_SUCCESS;
}


/* --------------------------------------------------------------------------
 * Hardware Start / Stop helpers
 * -------------------------------------------------------------------------- */

static NTSTATUS
SprdBattStartDevice(
    _In_ PSPRD_BATT_EXT DevExt
    )
{
    PHYSICAL_ADDRESS pa;
    BATTERY_MINIPORT_INFO_V1_1 miniInfo;
    LARGE_INTEGER dueTime;
    SPRD_BATT_SAMPLE initSample;
    NTSTATUS status;

    pa.QuadPart = SPRD_ADI_PHYS_BASE;
    DevExt->AdiBase = (PUCHAR)MmMapIoSpaceEx(
        pa,
        SPRD_ADI_MMIO_SIZE,
        PAGE_READWRITE | PAGE_NOCACHE
    );
    if (DevExt->AdiBase == NULL) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    DevExt->StartTime100ns = (ULONGLONG)KeQueryInterruptTime();
    SprdLog("=== sprdbatt start: design %u mAh, adc 698/663; no PMIC write for the first 30 s; no write at all if the first reading is more than 15 points from Android's saved value",
            (ULONG)SPRD_BATT_DESIGN_MAH);

    /* Prime initial battery sample and log SC2730 FGU user-area sync */
    {
        USHORT uaBefore = 0, ua1Before = 0, uaAfter = 0, ua1After = 0;
        (VOID)SprdAdiRead16(DevExt, SC2730_FGU_USER_AREA, &uaBefore);
        (VOID)SprdAdiRead16(DevExt, SC2730_FGU_USER_AREA1, &ua1Before);

        RtlZeroMemory(&initSample, sizeof(initSample));
        (VOID)SprdBattSampleHardware(DevExt, &initSample);

        (VOID)SprdAdiRead16(DevExt, SC2730_FGU_USER_AREA, &uaAfter);
        (VOID)SprdAdiRead16(DevExt, SC2730_FGU_USER_AREA1, &ua1After);

        SprdBattDiagWrite(L"SampleValid", initSample.Valid ? 1U : 0U);
        SprdBattDiagWrite(L"VoltMv", initSample.VoltageMv);
        SprdBattDiagWrite(L"CurMa", (ULONG)initSample.CurrentMa);
        SprdBattDiagWrite(L"Percent", initSample.Percent);
        SprdBattDiagWrite(L"Vbus", initSample.VbusPresent ? 1U : 0U);
        SprdBattDiagWrite(L"PowerState", initSample.PowerState);
        SprdBattDiagWrite(L"FguUserAreaBefore", (ULONG)uaBefore);
        SprdBattDiagWrite(L"FguUserArea1Before", (ULONG)ua1Before);
        SprdBattDiagWrite(L"FguUserAreaAfter", (ULONG)uaAfter);
        SprdBattDiagWrite(L"FguUserArea1After", (ULONG)ua1After);
    }

    RtlZeroMemory(&miniInfo, sizeof(miniInfo));
    miniInfo.MajorVersion        = BATTERY_CLASS_MAJOR_VERSION;
    miniInfo.MinorVersion        = BATTERY_CLASS_MINOR_VERSION_1;
    miniInfo.Context             = DevExt;
    miniInfo.QueryTag            = SprdBattQueryTag;
    miniInfo.QueryInformation    = SprdBattQueryInformation;
    miniInfo.SetInformation      = SprdBattSetInformation;
    miniInfo.QueryStatus         = SprdBattQueryStatus;
    miniInfo.SetStatusNotify     = SprdBattSetStatusNotify;
    miniInfo.DisableStatusNotify = SprdBattDisableStatusNotify;
    miniInfo.Pdo                 = DevExt->Pdo;
    miniInfo.DeviceName          = NULL;
    miniInfo.Fdo                 = DevExt->Fdo;

    KeWaitForSingleObject(&DevExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    status = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&miniInfo, &DevExt->ClassHandle);
    KeReleaseMutex(&DevExt->ClassInitLock, FALSE);
    SprdBattDiagWrite(L"ClassInitStatus", (ULONG)status);
    if (!NT_SUCCESS(status)) {
        MmUnmapIoSpace(DevExt->AdiBase, SPRD_ADI_MMIO_SIZE);
        DevExt->AdiBase = NULL;
        return status;
    }

    RtlZeroMemory(&DevExt->WmiLibContext, sizeof(DevExt->WmiLibContext));
    DevExt->WmiLibContext.GuidCount         = 0;
    DevExt->WmiLibContext.GuidList          = NULL;
    DevExt->WmiLibContext.QueryWmiRegInfo   = SprdBattQueryWmiRegInfo;
    DevExt->WmiLibContext.QueryWmiDataBlock = SprdBattQueryWmiDataBlock;
    if (NT_SUCCESS(IoWMIRegistrationControl(DevExt->Fdo, WMIREG_ACTION_REGISTER))) {
        DevExt->WmiRegistered = TRUE;
    }

    InterlockedExchange(&DevExt->Stopping, 0);
    DevExt->PollWorkItem = IoAllocateWorkItem(DevExt->Fdo);
    if (DevExt->PollWorkItem != NULL) {
        dueTime.QuadPart = -(SPRD_BATT_POLL_INTERVAL_MS * 10000LL);
        KeSetTimerEx(
            &DevExt->PollTimer,
            dueTime,
            (LONG)SPRD_BATT_POLL_INTERVAL_MS,
            &DevExt->PollDpc
        );
    }

    return STATUS_SUCCESS;
}

static VOID
SprdBattStopDevice(
    _In_ PSPRD_BATT_EXT DevExt
    )
{
    InterlockedExchange(&DevExt->Stopping, 1);
    KeCancelTimer(&DevExt->PollTimer);
    KeFlushQueuedDpcs();

    KeWaitForSingleObject(
        &DevExt->WorkItemIdleEvent,
        Executive,
        KernelMode,
        FALSE,
        NULL
    );

    if (DevExt->PollWorkItem != NULL) {
        IoFreeWorkItem(DevExt->PollWorkItem);
        DevExt->PollWorkItem = NULL;
    }

    if (DevExt->WmiRegistered) {
        (VOID)IoWMIRegistrationControl(DevExt->Fdo, WMIREG_ACTION_DEREGISTER);
        DevExt->WmiRegistered = FALSE;
    }

    KeWaitForSingleObject(&DevExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    if (DevExt->ClassHandle != NULL) {
        BatteryClassUnload(DevExt->ClassHandle);
        DevExt->ClassHandle = NULL;
    }
    KeReleaseMutex(&DevExt->ClassInitLock, FALSE);

    if (DevExt->AdiBase != NULL) {
        SprdBattFlushSavedCap(DevExt, TRUE);
        MmUnmapIoSpace(DevExt->AdiBase, SPRD_ADI_MMIO_SIZE);
        DevExt->AdiBase = NULL;
    }
}

/* --------------------------------------------------------------------------
 * WDM IRP Dispatch & PnP
 * -------------------------------------------------------------------------- */

static NTSTATUS
SprdBattSyncComplete(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_reads_opt_(_Inexpressible_("varies")) PVOID Context
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    if (Context != NULL) {
        KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    }
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS
SprdBattForwardSync(
    _In_ PSPRD_BATT_EXT DevExt,
    _In_ PIRP Irp
    )
{
    KEVENT event;
    NTSTATUS status;

    KeInitializeEvent(&event, NotificationEvent, FALSE);
    IoCopyCurrentIrpStackLocationToNext(Irp);
    IoSetCompletionRoutine(Irp, SprdBattSyncComplete, &event, TRUE, TRUE, TRUE);

    status = IoCallDriver(DevExt->LowerDevice, Irp);
    if (status == STATUS_PENDING) {
        KeWaitForSingleObject(&event, Executive, KernelMode, FALSE, NULL);
        status = Irp->IoStatus.Status;
    }
    return status;
}

static NTSTATUS
SprdBattCreateClose(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattDeviceControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    NTSTATUS status = STATUS_NOT_SUPPORTED;

    KeWaitForSingleObject(&devExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    if (devExt->ClassHandle != NULL) {
        status = BatteryClassIoctl(devExt->ClassHandle, Irp);
    }
    KeReleaseMutex(&devExt->ClassInitLock, FALSE);

    /* Complete non-battery IOCTLs (e.g. IOCTL_PMI_GET_CAPABILITIES 0x454000) directly;
     * forwarding them to ACPI.sys on ACPI\SPRD2730 triggers PANIC_STACK_SWITCH. */
    if (status == STATUS_NOT_SUPPORTED) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }

    return status;
}

static NTSTATUS
SprdBattPnp(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS status;

    switch (irpSp->MinorFunction) {
    case IRP_MN_START_DEVICE:
        status = SprdBattForwardSync(devExt, Irp);
        if (NT_SUCCESS(status)) {
            status = SprdBattStartDevice(devExt);
        }
        Irp->IoStatus.Status = status;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;

    case IRP_MN_QUERY_STOP_DEVICE:
    case IRP_MN_CANCEL_STOP_DEVICE:
    case IRP_MN_QUERY_REMOVE_DEVICE:
    case IRP_MN_CANCEL_REMOVE_DEVICE:
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);

    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        SprdBattStopDevice(devExt);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);

    case IRP_MN_REMOVE_DEVICE:
        SprdBattStopDevice(devExt);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        IoSkipCurrentIrpStackLocation(Irp);
        status = IoCallDriver(devExt->LowerDevice, Irp);
        IoDetachDevice(devExt->LowerDevice);
        IoDeleteDevice(DeviceObject);
        return status;

    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);
    }
}

static NTSTATUS
SprdBattPower(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    PIO_STACK_LOCATION irpSp = IoGetCurrentIrpStackLocation(Irp);

    if (irpSp->MinorFunction == IRP_MN_SET_POWER) {
        if ((irpSp->Parameters.Power.Type == SystemPowerState &&
             irpSp->Parameters.Power.State.SystemState >= PowerSystemSleeping3) ||
            (irpSp->Parameters.Power.Type == DevicePowerState &&
             irpSp->Parameters.Power.State.DeviceState >= PowerDeviceD3)) {
            SprdBattFlushSavedCap(devExt, FALSE);
        }
    }

    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(devExt->LowerDevice, Irp);
}

static NTSTATUS
SprdBattQueryWmiRegInfo(
    _In_ PDEVICE_OBJECT DeviceObject,
    _Out_ PULONG RegFlags,
    _Out_ PUNICODE_STRING InstanceName,
    _Out_ PUNICODE_STRING *RegistryPath,
    _Out_ PUNICODE_STRING MofResourceName,
    _Out_ PDEVICE_OBJECT *Pdo
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    UNREFERENCED_PARAMETER(InstanceName);
    UNREFERENCED_PARAMETER(MofResourceName);

    *RegFlags = WMIREG_FLAG_INSTANCE_PDO;
    *RegistryPath = &gRegPath;
    *Pdo = devExt->Pdo;
    return STATUS_SUCCESS;
}

static NTSTATUS
SprdBattQueryWmiDataBlock(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ ULONG GuidIndex,
    _In_ ULONG InstanceIndex,
    _In_ ULONG InstanceCount,
    _Inout_ PULONG InstanceLengthArray,
    _In_ ULONG BufferAvail,
    _Out_writes_bytes_(BufferAvail) PUCHAR Buffer
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    NTSTATUS status = STATUS_WMI_GUID_NOT_FOUND;

    if (InstanceLengthArray == NULL) {
        return WmiCompleteRequest(DeviceObject, Irp, STATUS_BUFFER_TOO_SMALL, 0, IO_NO_INCREMENT);
    }

    if (devExt->ClassHandle != NULL) {
        status = BatteryClassQueryWmiDataBlock(
            devExt->ClassHandle,
            DeviceObject,
            Irp,
            GuidIndex,
            InstanceLengthArray,
            BufferAvail,
            Buffer
        );
    }

    if (status == STATUS_WMI_GUID_NOT_FOUND) {
        status = WmiCompleteRequest(DeviceObject, Irp, status, 0, IO_NO_INCREMENT);
    }

    UNREFERENCED_PARAMETER(InstanceIndex);
    UNREFERENCED_PARAMETER(InstanceCount);
    return status;
}

static NTSTATUS
SprdBattSystemControl(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp
    )
{
    PSPRD_BATT_EXT devExt = (PSPRD_BATT_EXT)DeviceObject->DeviceExtension;
    SYSCTL_IRP_DISPOSITION disposition = IrpForward;
    NTSTATUS status = STATUS_NOT_IMPLEMENTED;

    KeWaitForSingleObject(&devExt->ClassInitLock, Executive, KernelMode, FALSE, NULL);
    if (devExt->ClassHandle != NULL && devExt->WmiLibContext.QueryWmiRegInfo != NULL) {
        status = BatteryClassSystemControl(
            devExt->ClassHandle,
            &devExt->WmiLibContext,
            DeviceObject,
            Irp,
            &disposition
        );
    }
    KeReleaseMutex(&devExt->ClassInitLock, FALSE);

    switch (disposition) {
    case IrpProcessed:
        return status;
    case IrpNotCompleted:
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return status;
    case IrpForward:
    case IrpNotWmi:
    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(devExt->LowerDevice, Irp);
    }
}

NTSTATUS
SprdBattAddDevice(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PDEVICE_OBJECT PhysicalDeviceObject
    )
{
    PDEVICE_OBJECT fdo = NULL;
    PSPRD_BATT_EXT devExt;
    NTSTATUS status;

    status = IoCreateDevice(
        DriverObject,
        sizeof(SPRD_BATT_EXT),
        NULL,
        FILE_DEVICE_BATTERY,
        FILE_DEVICE_SECURE_OPEN,
        FALSE,
        &fdo
    );
    if (!NT_SUCCESS(status)) {
        return status;
    }

    devExt = (PSPRD_BATT_EXT)fdo->DeviceExtension;
    RtlZeroMemory(devExt, sizeof(*devExt));

    devExt->Fdo = fdo;
    devExt->Pdo = PhysicalDeviceObject;

    KeInitializeMutex(&devExt->ClassInitLock, 0);
    ExInitializeFastMutex(&devExt->AdiLock);
    ExInitializeFastMutex(&devExt->StateLock);
    KeInitializeTimer(&devExt->PollTimer);
    KeInitializeDpc(&devExt->PollDpc, SprdBattPollDpc, devExt);
    KeInitializeEvent(&devExt->WorkItemIdleEvent, NotificationEvent, TRUE);

    devExt->LowerDevice = IoAttachDeviceToDeviceStack(fdo, PhysicalDeviceObject);
    if (devExt->LowerDevice == NULL) {
        IoDeleteDevice(fdo);
        return STATUS_NO_SUCH_DEVICE;
    }

    fdo->Flags |= DO_BUFFERED_IO | DO_POWER_PAGABLE;
    fdo->Flags &= ~DO_DEVICE_INITIALIZING;

    return STATUS_SUCCESS;
}

VOID
SprdBattUnload(
    _In_ PDRIVER_OBJECT DriverObject
    )
{
    UNREFERENCED_PARAMETER(DriverObject);
}

NTSTATUS
DriverEntry(
    _In_ PDRIVER_OBJECT DriverObject,
    _In_ PUNICODE_STRING RegistryPath
    )
{
    KeInitializeMutex(&gSprdLogMutex, 0);
    gRegPath.Buffer        = gRegPathBuf;
    gRegPath.Length        = 0;
    gRegPath.MaximumLength = sizeof(gRegPathBuf);
    if (RegistryPath != NULL && RegistryPath->Length < sizeof(gRegPathBuf)) {
        RtlCopyMemory(gRegPathBuf, RegistryPath->Buffer, RegistryPath->Length);
        gRegPath.Length = RegistryPath->Length;
    }

    DriverObject->DriverExtension->AddDevice       = SprdBattAddDevice;
    DriverObject->DriverUnload                     = SprdBattUnload;
    DriverObject->MajorFunction[IRP_MJ_CREATE]     = SprdBattCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLOSE]      = SprdBattCreateClose;
    DriverObject->MajorFunction[IRP_MJ_CLEANUP]    = SprdBattCreateClose;
    DriverObject->MajorFunction[IRP_MJ_DEVICE_CONTROL] = SprdBattDeviceControl;
    DriverObject->MajorFunction[IRP_MJ_PNP]        = SprdBattPnp;
    DriverObject->MajorFunction[IRP_MJ_POWER]      = SprdBattPower;
    DriverObject->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = SprdBattSystemControl;

    return STATUS_SUCCESS;
}
