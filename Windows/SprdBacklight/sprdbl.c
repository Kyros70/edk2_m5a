/*
 * sprdbl.c - Windows brightness slider for the FreeYond M5A (UMS9230).
 * Standalone WDM function driver on ROOT\SPRDBL. It registers the WMI data blocks that
 * the Windows brightness UI uses (root\wmi WmiMonitorBrightness and
 * WmiMonitorBrightnessMethods, GUIDs read from the device) and drives the AON PWM
 * channel 2 backlight (kernel: pwms 2, scale 1023) directly.
 * Brightness is 0..100 percent in WMI; percent -> Android level 0..255 -> PWM duty.
 */
#include <ntddk.h>
#include <wmilib.h>
#include <wmistr.h>

#define PWM_PA        0x643F0040ULL
#define PWM_MAP_SIZE  0x20
#define PWM_REG_DUTY  0x08
#define PWM_DUTY_MASK 0xFFFFUL
#define LEVEL_COUNT   101
#define TAG_BL        'lbDS'

/* Android brightness 0..255 -> PWM duty (brightness-levels from ums9230-1h10-overlay.dts). */
static const USHORT g_Levels[256] = {
    0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18,
    19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 31, 33, 35, 37, 39,
    41, 43, 45, 47, 48, 50, 52, 54, 56, 58, 60, 62, 64, 67, 69, 72,
    74, 76, 78, 80, 82, 84, 86, 88, 90, 92, 94, 96, 98, 100, 102, 104,
    107, 109, 112, 114, 116, 118, 120, 122, 124, 126, 128, 130, 132, 134, 136, 138,
    140, 142, 144, 147, 149, 151, 154, 156, 158, 160, 162, 164, 166, 168, 170, 172,
    175, 178, 181, 184, 187, 190, 193, 196, 199, 203, 205, 208, 211, 214, 217, 220,
    223, 226, 229, 234, 237, 240, 243, 247, 250, 253, 256, 259, 263, 266, 269, 270,
    274, 277, 280, 283, 287, 290, 294, 297, 300, 303, 307, 310, 314, 318, 325, 329,
    334, 339, 340, 343, 347, 350, 354, 358, 365, 369, 374, 380, 382, 385, 389, 392,
    396, 400, 407, 411, 416, 422, 426, 430, 434, 438, 442, 446, 452, 457, 460, 464,
    470, 474, 480, 486, 492, 498, 504, 508, 512, 516, 522, 527, 532, 536, 540, 545,
    550, 555, 561, 568, 574, 579, 584, 589, 594, 600, 605, 610, 615, 620, 625, 630,
    635, 641, 647, 652, 657, 662, 667, 673, 688, 694, 700, 706, 712, 716, 720, 725,
    730, 735, 740, 746, 752, 758, 764, 770, 776, 782, 790, 798, 803, 810, 817, 825,
    832, 840, 845, 850, 855, 861, 866, 872, 878, 884, 890, 896, 903, 911, 918, 924,
};

/* {d43412ac-67f9-4fbb-a081-1752a2c33e84} WmiMonitorBrightness */
static const GUID g_GuidBrightness = { 0xd43412ac, 0x67f9, 0x4fbb, { 0xa0, 0x81, 0x17, 0x52, 0xa2, 0xc3, 0x3e, 0x84 } };
/* {479b20b4-5559-46fe-be97-7d222154421f} WmiMonitorBrightnessMethods */
static const GUID g_GuidMethods = { 0x479b20b4, 0x5559, 0x46fe, { 0xbe, 0x97, 0x7d, 0x22, 0x21, 0x54, 0x42, 0x1f } };

/* Windows backlight control interface (ntddvdeo.h): the system queries/sets brightness with these IOCTLs
 * through the brightness device interface and \\.\LCD. Levels are percent (0..100). */
#define FILE_DEVICE_VIDEO_BL 0x00000023
#define IOCTL_BL_QUERY_SUPPORTED CTL_CODE(FILE_DEVICE_VIDEO_BL, 0x125, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BL_QUERY_DISPLAY   CTL_CODE(FILE_DEVICE_VIDEO_BL, 0x126, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_BL_SET_DISPLAY     CTL_CODE(FILE_DEVICE_VIDEO_BL, 0x127, METHOD_BUFFERED, FILE_ANY_ACCESS)

/* {FDE5BBA4-B3F9-46FB-BDAA-0728CE3100B4} GUID_DEVINTERFACE_BRIGHTNESS */
static const GUID g_GuidBrightnessIf = { 0xfde5bba4, 0xb3f9, 0x46fb, { 0xbd, 0xaa, 0x07, 0x28, 0xce, 0x31, 0x00, 0xb4 } };

typedef struct _BL_EXT {
    UNICODE_STRING IfLink;
    BOOLEAN        IfOn;
    PDEVICE_OBJECT Fdo;
    PDEVICE_OBJECT Pdo;
    PDEVICE_OBJECT Next;
    PUCHAR         Pwm;
    ULONG          Percent;
    WMILIB_CONTEXT Wmi;
} BL_EXT, *PBL_EXT;

#define LOG_KEY L"\\Registry\\Machine\\SOFTWARE\\SprdBl"
static ULONG g_QueryCalls, g_MethodCalls, g_IoctlCalls;
static PVOID g_ExtGlobal;
static PDEVICE_OBJECT g_CtlDev;

static VOID LogVal(PCWSTR Name, ULONG V)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Name, REG_DWORD, &V, sizeof(V));
}

static UNICODE_STRING g_RegPath;
static WCHAR g_RegBuf[260];

static WMIGUIDREGINFO g_GuidList[2] = {
    { &g_GuidBrightness, 1, WMIREG_FLAG_INSTANCE_PDO },
    { &g_GuidMethods,    1, WMIREG_FLAG_INSTANCE_PDO },
};

static ULONG PwmGetDuty(PBL_EXT E)
{
    return READ_REGISTER_ULONG((PULONG)(E->Pwm + PWM_REG_DUTY)) & PWM_DUTY_MASK;
}

static VOID PwmSetDuty(PBL_EXT E, ULONG Duty)
{
    WRITE_REGISTER_ULONG((PULONG)(E->Pwm + PWM_REG_DUTY), Duty & PWM_DUTY_MASK);
}

/* The panel looks fully bright from about 50% of the Android table, so the slider 0..100% is
 * remapped to BL_MIN_PCT..BL_MAX_PCT of the table (slider 100% = what 50% used to be). */
#define BL_MIN_PCT 5
#define BL_MAX_PCT 50

static ULONG PercentToDuty(ULONG Pct)
{
    ULONG Eff;
    if (Pct > 100) Pct = 100;
    Eff = BL_MIN_PCT + (Pct * (BL_MAX_PCT - BL_MIN_PCT)) / 100;
    return g_Levels[(Eff * 255) / 100];
}

static ULONG DutyToPercent(ULONG Duty)
{
    ULONG Best = 0, BestDiff = 0xFFFFFFFF, P;
    for (P = 0; P <= 100; P++) {
        ULONG D = PercentToDuty(P);
        ULONG Diff = (D > Duty) ? (D - Duty) : (Duty - D);
        if (Diff < BestDiff) { BestDiff = Diff; Best = P; }
    }
    return Best;
}

static VOID SetPercent(PBL_EXT E, ULONG Pct)
{
    if (Pct > 100) Pct = 100;
    E->Percent = Pct;
    if (E->Pwm != NULL) PwmSetDuty(E, PercentToDuty(Pct));
}

/* ---------- WMI ---------- */

static NTSTATUS BlQueryRegInfo(PDEVICE_OBJECT Dev, PULONG RegFlags, PUNICODE_STRING InstanceName,
                               PUNICODE_STRING *RegistryPath, PUNICODE_STRING MofResourceName,
                               PDEVICE_OBJECT *Pdo)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    UNREFERENCED_PARAMETER(InstanceName);
    UNREFERENCED_PARAMETER(MofResourceName);
    *RegFlags = WMIREG_FLAG_INSTANCE_PDO;
    *RegistryPath = &g_RegPath;
    *Pdo = E->Pdo;
    return STATUS_SUCCESS;
}

/* WmiMonitorBrightness data block: UINT8 CurrentBrightness @0, UINT32 Levels @4, UINT8 Level[Levels] @8 */
#define BRIGHT_BLOCK_SIZE (8 + LEVEL_COUNT)

static NTSTATUS BlQueryDataBlock(PDEVICE_OBJECT Dev, PIRP Irp, ULONG GuidIndex, ULONG InstanceIndex,
                                 ULONG InstanceCount, PULONG InstanceLengthArray, ULONG BufferAvail,
                                 PUCHAR Buffer)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    ULONG Size, I;
    NTSTATUS S = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(InstanceIndex);

    LogVal(L"QueryCalls", ++g_QueryCalls);
    LogVal(L"LastQueryGuid", GuidIndex);
    if (InstanceCount != 1) {
        return WmiCompleteRequest(Dev, Irp, STATUS_WMI_INSTANCE_NOT_FOUND, 0, IO_NO_INCREMENT);
    }
    if (GuidIndex == 0) {
        Size = BRIGHT_BLOCK_SIZE;
        if (BufferAvail < Size) {
            return WmiCompleteRequest(Dev, Irp, STATUS_BUFFER_TOO_SMALL, Size, IO_NO_INCREMENT);
        }
        RtlZeroMemory(Buffer, Size);
        Buffer[0] = (UCHAR)E->Percent;
        *(PULONG)(Buffer + 4) = LEVEL_COUNT;
        for (I = 0; I < LEVEL_COUNT; I++) Buffer[8 + I] = (UCHAR)I;
        InstanceLengthArray[0] = Size;
    } else if (GuidIndex == 1) {
        Size = 0;
        InstanceLengthArray[0] = 0;
    } else {
        S = STATUS_WMI_GUID_NOT_FOUND;
        Size = 0;
    }
    return WmiCompleteRequest(Dev, Irp, S, Size, IO_NO_INCREMENT);
}

#pragma pack(push, 1)
typedef struct _SET_BRIGHT_IN { ULONG Timeout; UCHAR Brightness; } SET_BRIGHT_IN;
#pragma pack(pop)

static NTSTATUS BlExecuteMethod(PDEVICE_OBJECT Dev, PIRP Irp, ULONG GuidIndex, ULONG InstanceIndex,
                                ULONG MethodId, ULONG InBufferSize, ULONG OutBufferSize, PUCHAR Buffer)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    NTSTATUS S = STATUS_SUCCESS;
    UNREFERENCED_PARAMETER(InstanceIndex);
    UNREFERENCED_PARAMETER(OutBufferSize);

    LogVal(L"MethodCalls", ++g_MethodCalls);
    LogVal(L"LastGuid", GuidIndex);
    LogVal(L"LastMethodId", MethodId);
    LogVal(L"LastInSize", InBufferSize);
    LogVal(L"LastOutSize", OutBufferSize);
    if (InBufferSize >= 1) LogVal(L"LastInByte4", InBufferSize > 4 ? Buffer[4] : Buffer[0]);
    if (GuidIndex != 1) {
        return WmiCompleteRequest(Dev, Irp, STATUS_WMI_GUID_NOT_FOUND, 0, IO_NO_INCREMENT);
    }
    /* WmiSetBrightness and WmiSetALSBrightness both take (uint32 Timeout, uint8 Brightness). The
     * other two methods take 0 or 1 byte, so the input size tells them apart whatever their ids. */
    if (InBufferSize >= sizeof(SET_BRIGHT_IN)) {
        SET_BRIGHT_IN *In = (SET_BRIGHT_IN *)Buffer;
        LogVal(L"LastSetPercent", In->Brightness);
        SetPercent(E, In->Brightness);
        LogVal(L"LastDuty", E->Pwm ? PwmGetDuty(E) : 0xFFFFFFFF);
    } else if (MethodId > 8) {
        S = STATUS_WMI_ITEMID_NOT_FOUND;
    }
    return WmiCompleteRequest(Dev, Irp, S, 0, IO_NO_INCREMENT);
}

/* ---------- backlight control IOCTLs (brightness interface and \\.\LCD) ---------- */

static NTSTATUS BlCreateClose(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS BlIoctl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)g_ExtGlobal;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG Code = Sp->Parameters.DeviceIoControl.IoControlCode;
    ULONG InLen = Sp->Parameters.DeviceIoControl.InputBufferLength;
    ULONG OutLen = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    PUCHAR Buf = (PUCHAR)Irp->AssociatedIrp.SystemBuffer;
    NTSTATUS S = STATUS_INVALID_DEVICE_REQUEST;
    ULONG_PTR Info = 0;
    UNREFERENCED_PARAMETER(Dev);

    LogVal(L"IoctlCalls", ++g_IoctlCalls);
    LogVal(L"LastIoctl", Code);
    if (E == NULL || E->Pwm == NULL) {
        S = STATUS_DEVICE_NOT_READY;
    } else if (Code == IOCTL_BL_QUERY_SUPPORTED) {
        ULONG I;
        if (OutLen < LEVEL_COUNT) {
            S = STATUS_BUFFER_TOO_SMALL;
            Info = LEVEL_COUNT;
        } else {
            for (I = 0; I < LEVEL_COUNT; I++) Buf[I] = (UCHAR)I;
            Info = LEVEL_COUNT;
            S = STATUS_SUCCESS;
        }
    } else if (Code == IOCTL_BL_QUERY_DISPLAY) {
        if (OutLen < 3) {
            S = STATUS_BUFFER_TOO_SMALL;
            Info = 3;
        } else {
            Buf[0] = 3;                 /* DISPLAYPOLICY_BOTH */
            Buf[1] = (UCHAR)E->Percent;
            Buf[2] = (UCHAR)E->Percent;
            Info = 3;
            S = STATUS_SUCCESS;
        }
    } else if (Code == IOCTL_BL_SET_DISPLAY) {
        if (InLen < 3) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            UCHAR Policy = Buf[0];
            UCHAR Val = (Policy & 1) ? Buf[1] : Buf[2];
            LogVal(L"IoctlSetPolicy", Policy);
            LogVal(L"IoctlSetPercent", Val);
            SetPercent(E, Val);
            S = STATUS_SUCCESS;
        }
    }
    Irp->IoStatus.Status = S;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return S;
}

static VOID BlUnload(PDRIVER_OBJECT Drv)
{
    UNICODE_STRING Link;
    UNREFERENCED_PARAMETER(Drv);
    if (g_CtlDev != NULL) {
        RtlInitUnicodeString(&Link, L"\\DosDevices\\LCD");
        IoDeleteSymbolicLink(&Link);
        IoDeleteDevice(g_CtlDev);
        g_CtlDev = NULL;
    }
}

/* ---------- PnP / power / system control ---------- */

static NTSTATUS BlCompletionSignal(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS BlPnp(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS S;

    switch (Sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT Ev;
        PHYSICAL_ADDRESS P;
        KeInitializeEvent(&Ev, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, BlCompletionSignal, &Ev, TRUE, TRUE, TRUE);
        S = IoCallDriver(E->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Ev, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        if (NT_SUCCESS(S)) {
            P.QuadPart = (LONGLONG)PWM_PA;
            E->Pwm = (PUCHAR)MmMapIoSpaceEx(P, PWM_MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
            if (E->Pwm != NULL) {
                ULONG D = PwmGetDuty(E);
                E->Percent = DutyToPercent(D);
                if (E->Percent == 0) E->Percent = 50;   /* backlight was off at start: show a sane value */
                IoWMIRegistrationControl(Dev, WMIREG_ACTION_REGISTER);
                if (E->IfLink.Buffer != NULL && !E->IfOn) {
                    if (NT_SUCCESS(IoSetDeviceInterfaceState(&E->IfLink, TRUE))) E->IfOn = TRUE;
                    LogVal(L"IfOn", E->IfOn ? 1 : 0);
                }
            } else {
                S = STATUS_INSUFFICIENT_RESOURCES;
            }
        }
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_REMOVE_DEVICE:
        IoWMIRegistrationControl(Dev, WMIREG_ACTION_DEREGISTER);
        if (E->IfOn) {
            IoSetDeviceInterfaceState(&E->IfLink, FALSE);
            E->IfOn = FALSE;
        }
        if (E->IfLink.Buffer != NULL) {
            RtlFreeUnicodeString(&E->IfLink);
            E->IfLink.Buffer = NULL;
        }
        if (g_ExtGlobal == E) g_ExtGlobal = NULL;
        if (E->Pwm != NULL) {
            MmUnmapIoSpace(E->Pwm, PWM_MAP_SIZE);
            E->Pwm = NULL;
        }
        IoSkipCurrentIrpStackLocation(Irp);
        S = IoCallDriver(E->Next, Irp);
        IoDetachDevice(E->Next);
        IoDeleteDevice(Dev);
        return S;
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
        if (E->Pwm != NULL) {
            MmUnmapIoSpace(E->Pwm, PWM_MAP_SIZE);
            E->Pwm = NULL;
        }
        break;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(E->Next, Irp);
}

static NTSTATUS BlPower(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(E->Next, Irp);
}

static NTSTATUS BlSysCtl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PBL_EXT E = (PBL_EXT)Dev->DeviceExtension;
    SYSCTL_IRP_DISPOSITION Disp;
    NTSTATUS S = WmiSystemControl(&E->Wmi, Dev, Irp, &Disp);

    switch (Disp) {
    case IrpProcessed:
        return S;
    case IrpNotCompleted:
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    default:
        IoSkipCurrentIrpStackLocation(Irp);
        return IoCallDriver(E->Next, Irp);
    }
}

static NTSTATUS BlDefault(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS BlAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Pdo)
{
    PDEVICE_OBJECT Fdo = NULL;
    PBL_EXT E;
    NTSTATUS S = IoCreateDevice(Drv, sizeof(BL_EXT), NULL, FILE_DEVICE_UNKNOWN,
                                FILE_DEVICE_SECURE_OPEN, FALSE, &Fdo);
    if (!NT_SUCCESS(S)) return S;
    E = (PBL_EXT)Fdo->DeviceExtension;
    RtlZeroMemory(E, sizeof(*E));
    E->Fdo = Fdo;
    E->Pdo = Pdo;
    E->Next = IoAttachDeviceToDeviceStack(Fdo, Pdo);
    if (E->Next == NULL) {
        IoDeleteDevice(Fdo);
        return STATUS_DEVICE_REMOVED;
    }
    g_ExtGlobal = E;
    {
        NTSTATUS Si = IoRegisterDeviceInterface(Pdo, &g_GuidBrightnessIf, NULL, &E->IfLink);
        LogVal(L"IfRegStatus", (ULONG)Si);
        if (!NT_SUCCESS(Si)) E->IfLink.Buffer = NULL;
    }
    E->Wmi.GuidCount = 2;
    E->Wmi.GuidList = g_GuidList;
    E->Wmi.QueryWmiRegInfo = BlQueryRegInfo;
    E->Wmi.QueryWmiDataBlock = BlQueryDataBlock;
    E->Wmi.SetWmiDataBlock = NULL;
    E->Wmi.SetWmiDataItem = NULL;
    E->Wmi.ExecuteWmiMethod = BlExecuteMethod;
    E->Wmi.WmiFunctionControl = NULL;
    Fdo->Flags |= DO_POWER_PAGABLE;
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    ULONG I;
    ULONG Len = Reg->Length;
    if (Len > sizeof(g_RegBuf) - sizeof(WCHAR)) Len = sizeof(g_RegBuf) - sizeof(WCHAR);
    RtlCopyMemory(g_RegBuf, Reg->Buffer, Len);
    g_RegBuf[Len / sizeof(WCHAR)] = 0;
    g_RegPath.Buffer = g_RegBuf;
    g_RegPath.Length = (USHORT)Len;
    g_RegPath.MaximumLength = sizeof(g_RegBuf);

    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, LOG_KEY);
    LogVal(L"DriverLoaded", 1);
    for (I = 0; I <= IRP_MJ_MAXIMUM_FUNCTION; I++) DrvObj->MajorFunction[I] = BlDefault;
    DrvObj->MajorFunction[IRP_MJ_CREATE] = BlCreateClose;
    DrvObj->MajorFunction[IRP_MJ_CLOSE] = BlCreateClose;
    DrvObj->MajorFunction[IRP_MJ_CLEANUP] = BlCreateClose;
    DrvObj->MajorFunction[IRP_MJ_DEVICE_CONTROL] = BlIoctl;
    DrvObj->DriverUnload = BlUnload;
    {
        UNICODE_STRING Nm, Lk;
        NTSTATUS Sc;
        RtlInitUnicodeString(&Nm, L"\\Device\\SprdLcd");
        RtlInitUnicodeString(&Lk, L"\\DosDevices\\LCD");
        Sc = IoCreateDevice(DrvObj, 0, &Nm, FILE_DEVICE_VIDEO_BL, 0, FALSE, &g_CtlDev);
        if (NT_SUCCESS(Sc)) {
            Sc = IoCreateSymbolicLink(&Lk, &Nm);
            if (!NT_SUCCESS(Sc)) {
                IoDeleteDevice(g_CtlDev);
                g_CtlDev = NULL;
            } else {
                g_CtlDev->Flags &= ~DO_DEVICE_INITIALIZING;
            }
        } else {
            g_CtlDev = NULL;
        }
        LogVal(L"LcdLinkStatus", (ULONG)Sc);
    }
    DrvObj->MajorFunction[IRP_MJ_PNP] = BlPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = BlPower;
    DrvObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = BlSysCtl;
    DrvObj->DriverExtension->AddDevice = BlAddDevice;
    return STATUS_SUCCESS;
}
