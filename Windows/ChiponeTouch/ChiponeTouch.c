#include <ntddk.h>
#include <wdf.h>
#include <vhf.h>
#include "HidDescriptor.h"

#define TAG 'hCpS'

#define SPI3_PA        0x20150000
#define AP_GPIO_GRP    9
#define GPIO_TP_IRQ    144
#define GPIO_TP_RST    145
#define GPIO_REG_DATA  0x00
#define GPIO_REG_DMSK  0x04
#define GPIO_REG_DIR   0x08
#define GPIO_REG_INEN  0x28
#define GPIO_GRP_SIZE  0x80

#define AP_APB_EN_OFF  0x000
#define AP_CLK_SPI3_OFF 0x058

#define TP_RES_X       720
#define TP_RES_Y       1612
#define SPI_SPEED_HZ   6000000
#define SPI_SRC_HZ     192000000

#define TCS_RD_ADDR    0xF1
#define TCS_WR_ADDR    0xF0
#define TCS_CMD_POLL   0x4123
#define TCS_CMD_COORD  0x4103
#define TCS_CMD_RDY_WR 0x2203
#define TOUCH_INFO_SIZ 112
#define FRAME_SIZ      (TOUCH_INFO_SIZ + 5)
#define MAX_TOUCH      10
#define MSG_SIZ        7
#define EV_UP          4

#define R_TXD      0x00
#define R_CLKD     0x04
#define R_CTL0     0x08
#define R_CTL1     0x0c
#define R_CTL3     0x14
#define R_CTL5     0x1c
#define R_INT_CLR  0x24
#define R_INT_RAW  0x28
#define R_CTL6     0x40
#define R_FIFO_RST 0x48
#define R_CTL7     0x4c
#define R_CTL8     0x54
#define R_CTL9     0x58
#define R_CTL10    0x5c
#define R_CTL11    0x60
#define FIFO_SZ    32

#pragma pack(push, 1)
typedef struct _FINGER {
    UCHAR  Tip;
    UCHAR  Id;
    USHORT X;
    USHORT Y;
} FINGER;
typedef struct _TOUCH_REPORT {
    UCHAR  ReportId;
    FINGER Finger[MAX_TOUCH];
    USHORT ScanTime;
    UCHAR  Count;
} TOUCH_REPORT;
#pragma pack(pop)

typedef struct _DEV_CTX {
    PUCHAR      Spi;
    PUCHAR      Apb;
    PUCHAR      Clk;
    PUCHAR      Gpio;
    WDFTIMER    Timer;
    WDFWORKITEM ResetItem;
    VHFHANDLE   Vhf;
    USHORT      ReadCmd;
    ULONG       FailCount;
    BOOLEAN     ResetDone;
    volatile LONG Busy;
    UCHAR       Tx[FRAME_SIZ];
    UCHAR       Rx[FRAME_SIZ];
    UCHAR       Prev[MAX_TOUCH];
    UCHAR       PrevCount;
} DEV_CTX, *PDEV_CTX;

WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(DEV_CTX, GetCtx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD EvtDeviceAdd;
EVT_WDF_DEVICE_PREPARE_HARDWARE EvtPrepareHardware;
EVT_WDF_DEVICE_RELEASE_HARDWARE EvtReleaseHardware;
EVT_WDF_DEVICE_D0_ENTRY EvtD0Entry;
EVT_WDF_DEVICE_D0_EXIT EvtD0Exit;
EVT_WDF_OBJECT_CONTEXT_CLEANUP EvtCleanup;
EVT_WDF_TIMER EvtTimer;
EVT_WDF_WORKITEM EvtResetItem;
EVT_VHF_ASYNC_OPERATION EvtVhfGetFeature;

static VOID SleepMs(ULONG Ms)
{
    LARGE_INTEGER T;
    T.QuadPart = -(LONGLONG)Ms * 10000;
    KeDelayExecutionThread(KernelMode, FALSE, &T);
}

static USHORT Crc16(const UCHAR *D, ULONG L)
{
    USHORT C = 0;
    ULONG I, B;
    for (I = 0; I < L; I++) {
        C ^= (USHORT)((USHORT)D[I] << 8);
        for (B = 0; B < 8; B++) {
            C = (C & 0x8000) ? (USHORT)((C << 1) ^ 0x8005) : (USHORT)(C << 1);
        }
    }
    return C;
}

static VOID SpiW(PDEV_CTX C, ULONG R, ULONG V) { WRITE_REGISTER_ULONG((PULONG)(C->Spi + R), V); }
static ULONG SpiR(PDEV_CTX C, ULONG R) { return READ_REGISTER_ULONG((PULONG)(C->Spi + R)); }

static VOID GpioOrAnd(PDEV_CTX C, ULONG Gpio, ULONG Reg, ULONG Or, ULONG And)
{
    PULONG P = (PULONG)(C->Gpio + (Gpio / 16) * GPIO_GRP_SIZE + Reg);
    ULONG V = READ_REGISTER_ULONG(P);
    V = (V & ~And) | Or;
    WRITE_REGISTER_ULONG(P, V);
}

static BOOLEAN GpioGet(PDEV_CTX C, ULONG Gpio)
{
    PULONG P = (PULONG)(C->Gpio + (Gpio / 16) * GPIO_GRP_SIZE + GPIO_REG_DATA);
    return (BOOLEAN)((READ_REGISTER_ULONG(P) >> (Gpio % 16)) & 1);
}

static VOID GpioDirIn(PDEV_CTX C, ULONG Gpio)
{
    ULONG Bit = 1UL << (Gpio % 16);
    GpioOrAnd(C, Gpio, GPIO_REG_DMSK, Bit, 0);
    GpioOrAnd(C, Gpio, GPIO_REG_DIR, 0, Bit);
    GpioOrAnd(C, Gpio, GPIO_REG_INEN, Bit, 0);
}

static VOID GpioSet(PDEV_CTX C, ULONG Gpio, BOOLEAN Level)
{
    ULONG Bit = 1UL << (Gpio % 16);
    if (Level) {
        GpioOrAnd(C, Gpio, GPIO_REG_DATA, Bit, 0);
    } else {
        GpioOrAnd(C, Gpio, GPIO_REG_DATA, 0, Bit);
    }
}

static VOID GpioDirOut(PDEV_CTX C, ULONG Gpio, BOOLEAN Level)
{
    ULONG Bit = 1UL << (Gpio % 16);
    GpioOrAnd(C, Gpio, GPIO_REG_DMSK, Bit, 0);
    GpioSet(C, Gpio, Level);
    GpioOrAnd(C, Gpio, GPIO_REG_INEN, 0, Bit);
    GpioOrAnd(C, Gpio, GPIO_REG_DIR, Bit, 0);
}

static VOID SpiHwInit(PDEV_CTX C)
{
    ULONG V, Div;
    PULONG Eb = (PULONG)(C->Apb + AP_APB_EN_OFF);
    PULONG Mux = (PULONG)(C->Clk + AP_CLK_SPI3_OFF);

    WRITE_REGISTER_ULONG(Eb, READ_REGISTER_ULONG(Eb) | (1UL << 8));
    V = READ_REGISTER_ULONG(Mux);
    V &= ~(0x3UL | (0x7UL << 8));
    V |= 0x3;
    WRITE_REGISTER_ULONG(Mux, V);

    V = SpiR(C, R_CTL0);
    V &= ~((1UL << 13) | (1UL << 1) | (1UL << 0));
    V |= (1UL << 1);
    SpiW(C, R_CTL0, V);
    SpiW(C, R_CTL5, 0x09);
    SpiW(C, R_FIFO_RST, 1);
    SpiW(C, R_FIFO_RST, 0);
    V = SpiR(C, R_CTL7);
    V &= ~((0x7UL << 3) | (1UL << 15));
    SpiW(C, R_CTL7, V);
    SpiW(C, R_INT_CLR, 0x33f);
    SpiW(C, R_CTL6, (2 << 8) | 8);
    SpiW(C, R_CTL3, (2 << 8) | 8);
    Div = (SPI_SRC_HZ + (SPI_SPEED_HZ << 1) - 1) / (SPI_SPEED_HZ << 1) - 1;
    SpiW(C, R_CLKD, Div);
    V = SpiR(C, R_CTL0);
    V &= ~(0x1FUL << 2);
    V |= (8UL << 2);
    SpiW(C, R_CTL0, V);
}

static BOOLEAN SpiXfer(PDEV_CTX C, const UCHAR *Tx, UCHAR *Rx, ULONG Len)
{
    ULONG V, Done = 0, N, I, Spin;

    SpiHwInit(C);
    V = SpiR(C, R_CTL1);
    V &= ~((3UL << 12) | (3UL << 14));
    V |= (1UL << 14) | (3UL << 12);
    SpiW(C, R_CTL1, V);

    V = SpiR(C, R_CTL0);
    SpiW(C, R_CTL0, V & ~(1UL << 8));

    while (Done < Len) {
        N = (Len - Done > FIFO_SZ) ? FIFO_SZ : (Len - Done);
        V = SpiR(C, R_CTL8) & ~0xFUL;
        SpiW(C, R_CTL8, V | (N >> 16));
        SpiW(C, R_CTL9, N & 0xFFFF);
        V = SpiR(C, R_CTL10) & ~0xFUL;
        SpiW(C, R_CTL10, V | (N >> 16));
        SpiW(C, R_CTL11, N & 0xFFFF);
        for (I = 0; I < N; I++) {
            WRITE_REGISTER_UCHAR(C->Spi + R_TXD, Tx[Done + I]);
        }
        for (Spin = 0; Spin < 50000; Spin++) {
            if (SpiR(C, R_INT_RAW) & (1UL << 9)) {
                break;
            }
            KeStallExecutionProcessor(1);
        }
        if (Spin == 50000) {
            V = SpiR(C, R_CTL1) & ~(3UL << 12);
            SpiW(C, R_CTL1, V);
            V = SpiR(C, R_CTL0);
            SpiW(C, R_CTL0, V | 0xF00);
            return FALSE;
        }
        for (I = 0; I < N; I++) {
            Rx[Done + I] = READ_REGISTER_UCHAR(C->Spi + R_TXD);
        }
        SpiW(C, R_INT_CLR, (1UL << 8) | (1UL << 9));
        Done += N;
    }

    V = SpiR(C, R_CTL1) & ~(3UL << 12);
    SpiW(C, R_CTL1, V);
    V = SpiR(C, R_CTL0);
    SpiW(C, R_CTL0, V | 0xF00);
    return TRUE;
}

static BOOLEAN ProgReadByte(PDEV_CTX C, ULONG Reg, UCHAR *Val)
{
    UCHAR Wr[6] = { 0 };
    UCHAR Rd[6] = { 0 };

    Wr[0] = 0x61;
    Wr[1] = (UCHAR)(Reg >> 16);
    Wr[2] = (UCHAR)(Reg >> 8);
    Wr[3] = (UCHAR)Reg;
    if (!SpiXfer(C, Wr, Rd, sizeof(Wr))) {
        return FALSE;
    }
    *Val = Rd[5];
    return TRUE;
}

static VOID TpReset(PDEV_CTX C)
{
    static const UCHAR Magic[4] = { 0xCC, 0x33, 0x55, 0x5A };
    UCHAR Rd4[4], Wr[5], Rd[5], Mode;
    ULONG Try;

    GpioDirIn(C, GPIO_TP_IRQ);
    for (Try = 0; Try < 5; Try++) {
        GpioDirOut(C, GPIO_TP_RST, TRUE);
        SleepMs(1);
        GpioSet(C, GPIO_TP_RST, FALSE);
        SleepMs(10);
        GpioSet(C, GPIO_TP_RST, TRUE);
        SleepMs(40);
        Mode = 0xFF;
        SpiXfer(C, Magic, Rd4, sizeof(Magic));
        SleepMs(5);
        if (ProgReadByte(C, 0x30011, &Mode) && ((Mode & 7) == 2)) {
            break;
        }
    }
    DbgPrint("ChiponeTouch: program mode readback 0x%02x after %lu tries\n", Mode, Try + 1);

    Wr[0] = 0x60; Wr[1] = 0x03; Wr[2] = 0x00; Wr[3] = 0x10; Wr[4] = 0x03;
    SpiXfer(C, Wr, Rd, sizeof(Wr));
    SleepMs(30);
    SleepMs(300);
    C->FailCount = 0;
}

static BOOLEAN ReadFrame(PDEV_CTX C)
{
    USHORT Crc;

    RtlZeroMemory(C->Tx, sizeof(C->Tx));
    C->Tx[0] = TCS_RD_ADDR;
    C->Tx[1] = (UCHAR)(C->ReadCmd & 0xFF);
    C->Tx[2] = (UCHAR)(C->ReadCmd >> 8);
    C->Tx[3] = (UCHAR)(FRAME_SIZ & 0xFF);
    C->Tx[4] = (UCHAR)(FRAME_SIZ >> 8);
    Crc = Crc16(C->Tx, 5);
    C->Tx[5] = (UCHAR)(Crc & 0xFF);
    C->Tx[6] = (UCHAR)(Crc >> 8);
    if (!SpiXfer(C, C->Tx, C->Rx, FRAME_SIZ)) {
        return FALSE;
    }
    Crc = Crc16(C->Rx, FRAME_SIZ - 2);
    return Crc == (USHORT)(C->Rx[FRAME_SIZ - 2] | (C->Rx[FRAME_SIZ - 1] << 8));
}

static VOID ClearReadyFlag(PDEV_CTX C)
{
    UCHAR Wr[10] = { 0 }, Rd[10] = { 0 }, Zero[5] = { 0 }, Data = 0;
    USHORT Crc;

    Wr[0] = TCS_WR_ADDR;
    Wr[1] = TCS_CMD_RDY_WR & 0xFF;
    Wr[2] = TCS_CMD_RDY_WR >> 8;
    Wr[3] = 1;
    Wr[4] = 0;
    Crc = Crc16(Wr, 5);
    Wr[5] = (UCHAR)(Crc & 0xFF);
    Wr[6] = (UCHAR)(Crc >> 8);
    Wr[7] = Data;
    Crc = Crc16(&Data, 1);
    Wr[8] = (UCHAR)(Crc & 0xFF);
    Wr[9] = (UCHAR)(Crc >> 8);
    if (SpiXfer(C, Wr, Rd, sizeof(Wr))) {
        KeStallExecutionProcessor(100);
        SpiXfer(C, Zero, Rd, sizeof(Zero));
    }
}

static VOID SubmitReport(PDEV_CTX C, ULONG Num)
{
    TOUCH_REPORT R;
    HID_XFER_PACKET P;
    ULONG I, N = 0, J;
    UCHAR Now[MAX_TOUCH];
    UCHAR NowCount = 0;

    RtlZeroMemory(&R, sizeof(R));
    R.ReportId = 1;

    for (I = 0; I < Num && N < MAX_TOUCH; I++) {
        UCHAR *M = &C->Rx[2 + I * MSG_SIZ];
        USHORT X = (USHORT)(M[1] | (M[2] << 8));
        USHORT Y = (USHORT)(M[3] | (M[4] << 8));
        if (X > TP_RES_X) { X = TP_RES_X; }
        if (Y > TP_RES_Y) { Y = TP_RES_Y; }
        R.Finger[N].Tip = (M[6] == EV_UP) ? 0 : 1;
        R.Finger[N].Id = M[0];
        R.Finger[N].X = X;
        R.Finger[N].Y = Y;
        if (R.Finger[N].Tip && NowCount < MAX_TOUCH) {
            Now[NowCount++] = M[0];
        }
        N++;
    }
    for (J = 0; J < C->PrevCount && N < MAX_TOUCH; J++) {
        BOOLEAN Found = FALSE;
        for (I = 0; I < N; I++) {
            if (R.Finger[I].Id == C->Prev[J]) { Found = TRUE; break; }
        }
        if (!Found) {
            R.Finger[N].Tip = 0;
            R.Finger[N].Id = C->Prev[J];
            N++;
        }
    }
    if (N == 0) {
        return;
    }
    RtlCopyMemory(C->Prev, Now, NowCount);
    C->PrevCount = NowCount;
    R.ScanTime = (USHORT)((KeQueryInterruptTime() / 1000) & 0xFFFF);
    R.Count = (UCHAR)N;
    P.reportBuffer = (PUCHAR)&R;
    P.reportBufferLen = sizeof(R);
    P.reportId = 1;
    VhfReadReportSubmit(C->Vhf, &P);
}

VOID EvtResetItem(WDFWORKITEM Item)
{
    PDEV_CTX C = GetCtx(WdfWorkItemGetParentObject(Item));
    TpReset(C);
    InterlockedExchange(&C->Busy, 0);
}

VOID EvtTimer(WDFTIMER Timer)
{
    PDEV_CTX C = GetCtx(WdfTimerGetParentObject(Timer));

    if (InterlockedCompareExchange(&C->Busy, 1, 0) != 0) {
        return;
    }
    if (GpioGet(C, GPIO_TP_IRQ)) {
        InterlockedExchange(&C->Busy, 0);
        return;
    }
    if (!ReadFrame(C)) {
        C->FailCount++;
        if (C->FailCount % 25 == 0) {
            C->ReadCmd = (C->ReadCmd == TCS_CMD_POLL) ? TCS_CMD_COORD : TCS_CMD_POLL;
        }
        ClearReadyFlag(C);
        if (C->FailCount == 100 && !C->ResetDone) {
            C->ResetDone = TRUE;
            WdfWorkItemEnqueue(C->ResetItem);
            return;
        }
        InterlockedExchange(&C->Busy, 0);
        return;
    }
    C->FailCount = 0;
    ClearReadyFlag(C);
    {
        ULONG Num = C->Rx[1];
        if (Num > MAX_TOUCH) { Num = MAX_TOUCH; }
        SubmitReport(C, Num);
    }
    InterlockedExchange(&C->Busy, 0);
}

VOID EvtVhfGetFeature(PVOID Ctx, VHFOPERATIONHANDLE Op, PVOID OpCtx, PHID_XFER_PACKET Pkt)
{
    UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(OpCtx);
    if (Pkt->reportId == 2 && Pkt->reportBufferLen >= 2) {
        Pkt->reportBuffer[0] = 2;
        Pkt->reportBuffer[1] = MAX_TOUCH;
        VhfAsyncOperationComplete(Op, STATUS_SUCCESS);
    } else {
        VhfAsyncOperationComplete(Op, STATUS_NOT_SUPPORTED);
    }
}

NTSTATUS EvtPrepareHardware(WDFDEVICE Dev, WDFCMRESLIST Raw, WDFCMRESLIST Tr)
{
    PDEV_CTX C = GetCtx(Dev);
    ULONG I, N = WdfCmResourceListGetCount(Tr), Idx = 0;
    UNREFERENCED_PARAMETER(Raw);

    for (I = 0; I < N; I++) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR D = WdfCmResourceListGetDescriptor(Tr, I);
        PUCHAR Va;
        if (D->Type != CmResourceTypeMemory) {
            continue;
        }
        Va = (PUCHAR)MmMapIoSpaceEx(D->u.Memory.Start, D->u.Memory.Length, PAGE_READWRITE | PAGE_NOCACHE);
        if (Va == NULL) {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        switch (Idx++) {
        case 0: C->Spi = Va; break;
        case 1: C->Apb = Va; break;
        case 2: C->Clk = Va; break;
        case 3: C->Gpio = Va + (0x641B0000 - D->u.Memory.Start.LowPart); break;
        default: break;
        }
    }
    if (C->Spi == NULL || C->Apb == NULL || C->Clk == NULL || C->Gpio == NULL) {
        return STATUS_DEVICE_CONFIGURATION_ERROR;
    }
    return STATUS_SUCCESS;
}

NTSTATUS EvtReleaseHardware(WDFDEVICE Dev, WDFCMRESLIST Tr)
{
    PDEV_CTX C = GetCtx(Dev);
    UNREFERENCED_PARAMETER(Tr);
    if (C->Spi != NULL) { MmUnmapIoSpace(C->Spi, 0x1000); C->Spi = NULL; }
    if (C->Apb != NULL) { MmUnmapIoSpace(C->Apb, 0x1000); C->Apb = NULL; }
    if (C->Clk != NULL) { MmUnmapIoSpace(C->Clk, 0x1000); C->Clk = NULL; }
    if (C->Gpio != NULL) { MmUnmapIoSpace((PVOID)((ULONG_PTR)C->Gpio & ~0xFFFULL), 0x1000); C->Gpio = NULL; }
    return STATUS_SUCCESS;
}

NTSTATUS EvtD0Entry(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Prev)
{
    PDEV_CTX C = GetCtx(Dev);
    NTSTATUS S;
    UNREFERENCED_PARAMETER(Prev);

    SpiHwInit(C);
    C->ReadCmd = TCS_CMD_POLL;
    TpReset(C);
    S = VhfStart(C->Vhf);
    if (!NT_SUCCESS(S)) {
        return S;
    }
    WdfTimerStart(C->Timer, WDF_REL_TIMEOUT_IN_MS(10));
    return STATUS_SUCCESS;
}

NTSTATUS EvtD0Exit(WDFDEVICE Dev, WDF_POWER_DEVICE_STATE Target)
{
    PDEV_CTX C = GetCtx(Dev);
    UNREFERENCED_PARAMETER(Target);
    WdfTimerStop(C->Timer, TRUE);
    return STATUS_SUCCESS;
}

VOID EvtCleanup(WDFOBJECT Obj)
{
    PDEV_CTX C = GetCtx(Obj);
    if (C->Vhf != NULL) {
        VhfDelete(C->Vhf, TRUE);
        C->Vhf = NULL;
    }
}

NTSTATUS EvtDeviceAdd(WDFDRIVER Drv, PWDFDEVICE_INIT Init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS Pnp;
    WDF_OBJECT_ATTRIBUTES Attr, TAttr, WAttr;
    WDF_TIMER_CONFIG TCfg;
    WDF_WORKITEM_CONFIG WCfg;
    VHF_CONFIG Vhf;
    WDFDEVICE Dev;
    PDEV_CTX C;
    NTSTATUS S;
    UNREFERENCED_PARAMETER(Drv);

    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&Pnp);
    Pnp.EvtDevicePrepareHardware = EvtPrepareHardware;
    Pnp.EvtDeviceReleaseHardware = EvtReleaseHardware;
    Pnp.EvtDeviceD0Entry = EvtD0Entry;
    Pnp.EvtDeviceD0Exit = EvtD0Exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(Init, &Pnp);

    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&Attr, DEV_CTX);
    Attr.EvtCleanupCallback = EvtCleanup;
    S = WdfDeviceCreate(&Init, &Attr, &Dev);
    if (!NT_SUCCESS(S)) {
        return S;
    }
    C = GetCtx(Dev);

    WDF_TIMER_CONFIG_INIT_PERIODIC(&TCfg, EvtTimer, 10);
    WDF_OBJECT_ATTRIBUTES_INIT(&TAttr);
    TAttr.ParentObject = Dev;
    S = WdfTimerCreate(&TCfg, &TAttr, &C->Timer);
    if (!NT_SUCCESS(S)) {
        return S;
    }

    WDF_WORKITEM_CONFIG_INIT(&WCfg, EvtResetItem);
    WDF_OBJECT_ATTRIBUTES_INIT(&WAttr);
    WAttr.ParentObject = Dev;
    S = WdfWorkItemCreate(&WCfg, &WAttr, &C->ResetItem);
    if (!NT_SUCCESS(S)) {
        return S;
    }

    VHF_CONFIG_INIT(&Vhf, WdfDeviceWdmGetDeviceObject(Dev), sizeof(g_HidDescriptor), (PUCHAR)g_HidDescriptor);
    Vhf.VendorID = 0x4348;
    Vhf.ProductID = 0x9916;
    Vhf.VersionNumber = 1;
    Vhf.VhfClientContext = C;
    Vhf.EvtVhfAsyncOperationGetFeature = EvtVhfGetFeature;
    S = VhfCreate(&Vhf, &C->Vhf);
    return S;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    WDF_DRIVER_CONFIG Cfg;
    WDF_DRIVER_CONFIG_INIT(&Cfg, EvtDeviceAdd);
    return WdfDriverCreate(DrvObj, Reg, WDF_NO_OBJECT_ATTRIBUTES, &Cfg, WDF_NO_HANDLE);
}
