/*
 * ChiponeTouch.c - Chipone ICNL9916 / ICNL9916C (TDDI, flashless SPI) touch on SPI3, UMS9230 / FreeYond M5A
 * Pure WDM HID minidriver (no KMDF / VHF). Downloads stock SRAM firmware on cold boot,
 * polls TCS frames over SPI3, and logs diagnostic counters to HKLM\SOFTWARE\ChiponeTouch.
 */
#include <ntddk.h>
#include <hidport.h>
#include "HidDescriptor.h"

extern const UCHAR gIcnl9916cFw[];
extern const ULONG gIcnl9916cFwSize;
extern const ULONG gIcnl9916cFwCrc32;
extern const UCHAR gIcnl9916NewFw[];
extern const ULONG gIcnl9916NewFwSize;
extern const ULONG gIcnl9916NewFwCrc32;

#define TAG 'hCpS'

#define GPIO_TP_IRQ    144
#define GPIO_TP_RST    145
#define GPIO_REG_DATA  0x00
#define GPIO_REG_DMSK  0x04
#define GPIO_REG_DIR   0x08
#define GPIO_REG_INEN  0x28
#define GPIO_GRP_SIZE  0x80

#define AP_APB_EN_OFF   0x000
#define AP_APB_SPI3_EB  ((1UL << 8) | (1UL << 21))
#define AP_CLK_SPI3_OFF 0x058

#define TP_RES_X       720
#define TP_RES_Y       1612
#define SPI_SRC_HZ     26000000UL
#define SPI_SPEED_HZ   4333333UL      /* 26 MHz / (2 * (2 + 1)) = 4.33 MHz (<= 6 MHz) */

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

#define HWID_ICNL9916C  0x99C160UL
#define SRAM_CHUNK_SIZE 1024UL

#define R_TXD      0x00
#define R_CLKD     0x04
#define R_CTL0     0x08
#define R_CTL1     0x0c
#define R_CTL2     0x10
#define R_CTL3     0x14
#define R_CTL5     0x1c
#define R_INT_EN   0x20
#define R_INT_CLR  0x24
#define R_INT_RAW  0x28
#define R_STS2     0x34
#define R_CTL6     0x40
#define R_FIFO_RST 0x48
#define R_CTL7     0x4c
#define R_CTL8     0x54
#define R_CTL9     0x58
#define R_CTL10    0x5c
#define R_CTL11    0x60
#define FIFO_SZ    32

#define PA_SPI3   0x20150000ULL
#define PA_APB    0x20000000ULL
#define PA_CLK    0x20010000ULL
#define PA_GPIO   0x641B0000ULL
#define MAP_SIZE  0x1000
#define LOG_KEY   L"\\Registry\\Machine\\SOFTWARE\\ChiponeTouch"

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
    PDEVICE_OBJECT Fdo;
    PDEVICE_OBJECT Next;
    PUCHAR      Spi;
    PUCHAR      Apb;
    PUCHAR      Clk;
    PUCHAR      Gpio;
    IO_CSQ      Csq;
    LIST_ENTRY  IrpList;
    KSPIN_LOCK  IrpLock;
    KSPIN_LOCK  StateLock;
    PETHREAD    Thread;
    KEVENT      Stop;
    BOOLEAN     Started;
    BOOLEAN     HaveLatest;
    TOUCH_REPORT Latest;
    USHORT      ReadCmd;
    ULONG       FailCount;
    BOOLEAN     ResetDone;
    LONG        Frames;
    LONG        Fails;
    LONG        Reports;
    LONG        Resets;
    ULONG       LastRx;
    ULONG       Hwid;
    ULONG       FwLoaded;
    UCHAR       Tx[FRAME_SIZ];
    UCHAR       Rx[FRAME_SIZ];
    UCHAR       SramBuf[4 + SRAM_CHUNK_SIZE];
    UCHAR       Prev[MAX_TOUCH];
    UCHAR       PrevCount;
} DEV_CTX, *PDEV_CTX;

static const HID_DESCRIPTOR g_HidDesc = {
    0x09, 0x21, 0x0100, 0x00, 0x01,
    { { 0x22, (USHORT)sizeof(g_HidDescriptor) } }
};

static VOID LogVal(PCWSTR Name, ULONG V)
{
    RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, LOG_KEY, Name, REG_DWORD, &V, sizeof(V));
}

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

static VOID SpiResetFifo(PDEV_CTX C)
{
    SpiW(C, R_FIFO_RST, 1);
    SpiW(C, R_FIFO_RST, 0);
}

static VOID SpiHwInit(PDEV_CTX C)
{
    ULONG V, Div;
    PULONG Eb = (PULONG)(C->Apb + AP_APB_EN_OFF);
    PULONG Mux = (PULONG)(C->Clk + AP_CLK_SPI3_OFF);

    /* Enable both spi3_eb (bit 8) and spi3_lfin_eb (bit 21) */
    WRITE_REGISTER_ULONG(Eb, READ_REGISTER_ULONG(Eb) | AP_APB_SPI3_EB);
    /* Select ext-26m (parent 0, div 0 -> 26 MHz, always-on oscillator) */
    WRITE_REGISTER_ULONG(Mux, 0);
    KeStallExecutionProcessor(100);

    SpiW(C, R_INT_EN, 0);
    SpiW(C, R_CTL2, SpiR(C, R_CTL2) & ~(1UL << 6));

    /* Mode 0 (NG_TX), 8 bits per word, CS deasserted */
    V = (1UL << 1) | (8UL << 2) | 0xF00UL;
    SpiW(C, R_CTL0, V);
    SpiW(C, R_CTL5, 0x09);
    V = SpiR(C, R_CTL7);
    V &= ~((0x7UL << 3) | (1UL << 15));
    SpiW(C, R_CTL7, V);
    SpiW(C, R_CTL6, (2 << 8) | 8);
    SpiW(C, R_CTL3, (2 << 8) | 8);

    Div = (SPI_SRC_HZ + (SPI_SPEED_HZ << 1) - 1) / (SPI_SPEED_HZ << 1);
    if (Div > 0) Div--;
    SpiW(C, R_CLKD, Div);

    SpiResetFifo(C);
    SpiW(C, R_INT_CLR, 0x33F);
    SpiW(C, R_CTL1, SpiR(C, R_CTL1) & ~(3UL << 12));
}

static BOOLEAN SpiXfer(PDEV_CTX C, const UCHAR *Tx, UCHAR *Rx, ULONG Len)
{
    ULONG V, Done = 0, N, I, Spin;

    SpiResetFifo(C);
    SpiW(C, R_INT_CLR, 0x33F);

    V = SpiR(C, R_CTL1);
    V &= ~((3UL << 12) | (3UL << 14));
    if (Rx != NULL) {
        V |= (1UL << 14) | (3UL << 12);   /* TX + RX */
    } else {
        V |= (1UL << 14) | (2UL << 12);   /* TX only */
    }
    SpiW(C, R_CTL1, V);

    V = SpiR(C, R_CTL0);
    SpiW(C, R_CTL0, V & ~(1UL << 8));     /* CS0 low */

    while (Done < Len) {
        N = (Len - Done > FIFO_SZ) ? FIFO_SZ : (Len - Done);
        V = SpiR(C, R_CTL8) & ~0xFUL;
        SpiW(C, R_CTL8, V | (N >> 16));
        SpiW(C, R_CTL9, N & 0xFFFF);
        if (Rx != NULL) {
            V = SpiR(C, R_CTL10) & ~0xFUL;
            SpiW(C, R_CTL10, V | (N >> 16));
            SpiW(C, R_CTL11, N & 0xFFFF);
        }
        for (I = 0; I < N; I++) {
            WRITE_REGISTER_UCHAR(C->Spi + R_TXD, Tx[Done + I]);
        }
        if (Rx != NULL) {
            for (Spin = 0; Spin < 50000; Spin++) {
                if (SpiR(C, R_INT_RAW) & (1UL << 9)) break;
                KeStallExecutionProcessor(1);
            }
            if (Spin == 50000) goto Fail;
            for (I = 0; I < N; I++) {
                Rx[Done + I] = READ_REGISTER_UCHAR(C->Spi + R_TXD);
            }
        } else {
            for (Spin = 0; Spin < 50000; Spin++) {
                if (SpiR(C, R_INT_RAW) & (1UL << 8)) break;
                KeStallExecutionProcessor(1);
            }
            if (Spin == 50000) goto Fail;
            for (Spin = 0; Spin < 50000; Spin++) {
                if ((SpiR(C, R_STS2) & (1UL << 8)) == 0) break;
                KeStallExecutionProcessor(1);
            }
        }
        SpiW(C, R_INT_CLR, (1UL << 8) | (1UL << 9));
        Done += N;
    }

    SpiW(C, R_CTL1, SpiR(C, R_CTL1) & ~(3UL << 12));
    SpiW(C, R_CTL0, SpiR(C, R_CTL0) | 0xF00UL);
    return TRUE;

Fail:
    SpiW(C, R_CTL1, SpiR(C, R_CTL1) & ~(3UL << 12));
    SpiW(C, R_CTL0, SpiR(C, R_CTL0) | 0xF00UL);
    return FALSE;
}

static BOOLEAN ProgRead(PDEV_CTX C, ULONG Reg, UCHAR *Out, ULONG Len)
{
    UCHAR Wr[16] = { 0 };
    UCHAR Rd[16] = { 0 };
    if (Len + 5 > sizeof(Wr)) return FALSE;
    Wr[0] = 0x61;
    Wr[1] = (UCHAR)(Reg >> 16);
    Wr[2] = (UCHAR)(Reg >> 8);
    Wr[3] = (UCHAR)Reg;
    if (!SpiXfer(C, Wr, Rd, Len + 5)) return FALSE;
    RtlCopyMemory(Out, &Rd[5], Len);
    return TRUE;
}

static BOOLEAN ProgWriteByte(PDEV_CTX C, ULONG Reg, UCHAR Val)
{
    UCHAR Wr[5];
    Wr[0] = 0x60;
    Wr[1] = (UCHAR)(Reg >> 16);
    Wr[2] = (UCHAR)(Reg >> 8);
    Wr[3] = (UCHAR)Reg;
    Wr[4] = Val;
    return SpiXfer(C, Wr, NULL, sizeof(Wr));
}

static BOOLEAN ProgWriteU32(PDEV_CTX C, ULONG Reg, ULONG Val)
{
    UCHAR Wr[8];
    Wr[0] = 0x60;
    Wr[1] = (UCHAR)(Reg >> 16);
    Wr[2] = (UCHAR)(Reg >> 8);
    Wr[3] = (UCHAR)Reg;
    Wr[4] = (UCHAR)(Val & 0xFF);
    Wr[5] = (UCHAR)((Val >> 8) & 0xFF);
    Wr[6] = (UCHAR)((Val >> 16) & 0xFF);
    Wr[7] = (UCHAR)((Val >> 24) & 0xFF);
    return SpiXfer(C, Wr, NULL, sizeof(Wr));
}

static BOOLEAN DownloadFirmwareToSram(PDEV_CTX C, const UCHAR *Fw, ULONG Size, ULONG Crc32)
{
    ULONG Off = 0;

    while (Off < Size) {
        ULONG Chunk = ((Size - Off) > SRAM_CHUNK_SIZE) ? SRAM_CHUNK_SIZE : (Size - Off);
        C->SramBuf[0] = 0x60;
        C->SramBuf[1] = (UCHAR)(Off >> 16);
        C->SramBuf[2] = (UCHAR)(Off >> 8);
        C->SramBuf[3] = (UCHAR)Off;
        RtlCopyMemory(&C->SramBuf[4], Fw + Off, Chunk);
        if (!SpiXfer(C, C->SramBuf, NULL, 4 + Chunk)) {
            return FALSE;
        }
        Off += Chunk;
    }

    if (!ProgWriteU32(C, 0x01FFF0UL, 0xCC33555AUL)) return FALSE;
    if (!ProgWriteU32(C, 0x01FFF8UL, Crc32))        return FALSE;
    if (!ProgWriteU32(C, 0x01FFFCUL, Size))         return FALSE;
    return TRUE;
}

static VOID TpResetAndLoadFw(PDEV_CTX C)
{
    static const UCHAR Magic[4] = { 0xCC, 0x33, 0x55, 0x5A };
    UCHAR Mode = 0xFF;
    UCHAR IdBuf[4] = { 0 };
    ULONG Try;
    BOOLEAN InProg = FALSE;

    GpioDirIn(C, GPIO_TP_IRQ);
    for (Try = 0; Try < 5; Try++) {
        GpioDirOut(C, GPIO_TP_RST, TRUE);
        SleepMs(1);
        GpioSet(C, GPIO_TP_RST, FALSE);
        SleepMs(10);
        GpioSet(C, GPIO_TP_RST, TRUE);
        SleepMs(40);
        SpiXfer(C, Magic, NULL, sizeof(Magic));
        SleepMs(5);
        Mode = 0xFF;
        if (ProgRead(C, 0x30011UL, &Mode, 1) && ((Mode & 7) == 2)) {
            InProg = TRUE;
            break;
        }
    }
    LogVal(L"ProgMode", Mode);

    C->FwLoaded = 0;
    if (InProg) {
        const UCHAR *Fw;
        ULONG Size, Crc32;
        if (ProgRead(C, 0x30000UL, IdBuf, 4)) {
            C->Hwid = (ULONG)IdBuf[0] | ((ULONG)IdBuf[1] << 8) |
                      ((ULONG)IdBuf[2] << 16) | ((ULONG)IdBuf[3] << 24);
        }
        LogVal(L"Hwid", C->Hwid & 0xFFFFFFUL);

        if ((C->Hwid & 0xFFFFFFUL) == HWID_ICNL9916C) {
            Fw = gIcnl9916cFw; Size = gIcnl9916cFwSize; Crc32 = gIcnl9916cFwCrc32;
        } else {
            Fw = gIcnl9916NewFw; Size = gIcnl9916NewFwSize; Crc32 = gIcnl9916NewFwCrc32;
        }
        C->FwLoaded = DownloadFirmwareToSram(C, Fw, Size, Crc32) ? 1 : 0;
    }
    LogVal(L"FwLoaded", C->FwLoaded);

    ProgWriteByte(C, 0x30010UL, 0x03);
    SleepMs(50);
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

/* ---------- cancel-safe read queue ---------- */

static VOID CsqInsert(PIO_CSQ Csq, PIRP Irp)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    InsertTailList(&C->IrpList, &Irp->Tail.Overlay.ListEntry);
}
static VOID CsqRemove(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    RemoveEntryList(&Irp->Tail.Overlay.ListEntry);
}
static PIRP CsqPeek(PIO_CSQ Csq, PIRP Irp, PVOID Ctx)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    PLIST_ENTRY E = (Irp == NULL) ? C->IrpList.Flink : Irp->Tail.Overlay.ListEntry.Flink;
    UNREFERENCED_PARAMETER(Ctx);
    if (E == &C->IrpList) return NULL;
    return CONTAINING_RECORD(E, IRP, Tail.Overlay.ListEntry);
}
static VOID CsqLock(PIO_CSQ Csq, PKIRQL Irql)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    KeAcquireSpinLock(&C->IrpLock, Irql);
}
static VOID CsqUnlock(PIO_CSQ Csq, KIRQL Irql)
{
    PDEV_CTX C = CONTAINING_RECORD(Csq, DEV_CTX, Csq);
    KeReleaseSpinLock(&C->IrpLock, Irql);
}
static VOID CsqCancelled(PIO_CSQ Csq, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Csq);
    Irp->IoStatus.Status = STATUS_CANCELLED;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID CompleteRead(PIRP Irp, const TOUCH_REPORT *R)
{
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG Len = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    if (Irp->UserBuffer == NULL || Len < sizeof(TOUCH_REPORT)) {
        Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
        Irp->IoStatus.Information = 0;
    } else {
        RtlCopyMemory(Irp->UserBuffer, R, sizeof(TOUCH_REPORT));
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = sizeof(TOUCH_REPORT);
    }
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
}

static VOID Deliver(PDEV_CTX C, const TOUCH_REPORT *R)
{
    PIRP Irp = IoCsqRemoveNextIrp(&C->Csq, NULL);
    KIRQL Old;
    C->Reports++;
    if (Irp == NULL) {
        KeAcquireSpinLock(&C->StateLock, &Old);
        C->Latest = *R;
        C->HaveLatest = TRUE;
        KeReleaseSpinLock(&C->StateLock, Old);
        return;
    }
    CompleteRead(Irp, R);
}

static VOID SubmitReport(PDEV_CTX C, ULONG Num)
{
    TOUCH_REPORT R;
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
    if (N == 0) return;

    RtlCopyMemory(C->Prev, Now, NowCount);
    C->PrevCount = NowCount;
    R.ScanTime = (USHORT)((KeQueryInterruptTime() / 1000) & 0xFFFF);
    R.Count = (UCHAR)N;
    Deliver(C, &R);
}

/* ---------- hardware mapping + worker thread ---------- */

static PUCHAR MapPa(ULONGLONG Pa)
{
    PHYSICAL_ADDRESS P;
    P.QuadPart = (LONGLONG)Pa;
    return (PUCHAR)MmMapIoSpaceEx(P, MAP_SIZE, PAGE_READWRITE | PAGE_NOCACHE);
}

static VOID UnmapHw(PDEV_CTX C)
{
    if (C->Spi)  { MmUnmapIoSpace(C->Spi,  MAP_SIZE); C->Spi  = NULL; }
    if (C->Apb)  { MmUnmapIoSpace(C->Apb,  MAP_SIZE); C->Apb  = NULL; }
    if (C->Clk)  { MmUnmapIoSpace(C->Clk,  MAP_SIZE); C->Clk  = NULL; }
    if (C->Gpio) { MmUnmapIoSpace(C->Gpio, MAP_SIZE); C->Gpio = NULL; }
}

static NTSTATUS MapHw(PDEV_CTX C)
{
    C->Spi  = MapPa(PA_SPI3);
    C->Apb  = MapPa(PA_APB);
    C->Clk  = MapPa(PA_CLK);
    C->Gpio = MapPa(PA_GPIO);
    if (!C->Spi || !C->Apb || !C->Clk || !C->Gpio) {
        UnmapHw(C);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return STATUS_SUCCESS;
}

NTKERNELAPI ULONG ExSetTimerResolution(ULONG DesiredTime, BOOLEAN SetResolution);

static VOID TouchTickCb(PEX_TIMER Timer, PVOID Context)
{
    UNREFERENCED_PARAMETER(Timer);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
}

static VOID WorkerThread(PVOID Ctx)
{
    PDEV_CTX C = (PDEV_CTX)Ctx;
    LARGE_INTEGER T;
    ULONG Tick = 0;
    ULONG Burst = 0;
    BOOLEAN Hot = FALSE;
    KEVENT TickEvt;
    PEX_TIMER Timer;
    PVOID WaitObjs[2];

    T.QuadPart = -(LONGLONG)8 * 10000;   /* 8 ms fallback */
    KeInitializeEvent(&TickEvt, SynchronizationEvent, FALSE);
    WaitObjs[0] = &C->Stop;
    WaitObjs[1] = &TickEvt;
    KeSetPriorityThread(KeGetCurrentThread(), 12);
    Timer = ExAllocateTimer(TouchTickCb, &TickEvt, EX_TIMER_HIGH_RESOLUTION);
    if (Timer != NULL) {
        ExSetTimer(Timer, -(LONGLONG)4 * 10000, 4, NULL);
    }
    LogVal(L"Stage", 4);
    SpiHwInit(C);
    GpioDirIn(C, GPIO_TP_IRQ);
    C->ReadCmd = TCS_CMD_POLL;

    /* Reuse firmware if UEFI already loaded valid SRAM firmware; otherwise load now */
    if (!ReadFrame(C)) {
        TpResetAndLoadFw(C);
        C->Resets++;
    } else {
        ClearReadyFlag(C);
        C->FwLoaded = 2; /* reused from UEFI */
        LogVal(L"FwLoaded", 2);
    }
    LogVal(L"Stage", 5);

    for (;;) {
        if (!Hot) {
            if (KeWaitForMultipleObjects(2, WaitObjs, WaitAny, Executive, KernelMode, FALSE, &T, NULL) == STATUS_WAIT_0) {
                break;
            }
        }
        Hot = FALSE;
        if ((++Tick % 500) == 0) {
            LogVal(L"Frames", (ULONG)C->Frames);
            LogVal(L"Fails", (ULONG)C->Fails);
            LogVal(L"Reports", (ULONG)C->Reports);
            LogVal(L"Resets", (ULONG)C->Resets);
            LogVal(L"IrqLevel", GpioGet(C, GPIO_TP_IRQ) ? 1 : 0);
            LogVal(L"ReadCmd", C->ReadCmd);
            LogVal(L"LastRx", C->LastRx);
            LogVal(L"PendingIrps", IsListEmpty(&C->IrpList) ? 0 : 1);
        }
        if (GpioGet(C, GPIO_TP_IRQ)) {
            continue;
        }
        if (!ReadFrame(C)) {
            C->Fails++;
            C->FailCount++;
            C->LastRx = *(PULONG)C->Rx;
            if (C->FailCount % 25 == 0) {
                C->ReadCmd = (C->ReadCmd == TCS_CMD_POLL) ? TCS_CMD_COORD : TCS_CMD_POLL;
            }
            ClearReadyFlag(C);
            if (C->FailCount == 100 && !C->ResetDone) {
                C->ResetDone = TRUE;
                TpResetAndLoadFw(C);
                C->Resets++;
            }
            continue;
        }
        C->Frames++;
        C->FailCount = 0;
        C->LastRx = *(PULONG)C->Rx;
        ClearReadyFlag(C);
        {
            ULONG Num = C->Rx[1];
            if (Num > MAX_TOUCH) { Num = MAX_TOUCH; }
            SubmitReport(C, Num);
        }
        if (!GpioGet(C, GPIO_TP_IRQ) && ++Burst < 16) {
            Hot = TRUE;
        } else {
            Burst = 0;
        }
    }
    if (Timer != NULL) {
        ExDeleteTimer(Timer, TRUE, FALSE, NULL);
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID StopWorker(PDEV_CTX C)
{
    PIRP Irp;
    if (C->Thread != NULL) {
        KeSetEvent(&C->Stop, IO_NO_INCREMENT, FALSE);
        KeWaitForSingleObject(C->Thread, Executive, KernelMode, FALSE, NULL);
        ObDereferenceObject(C->Thread);
        C->Thread = NULL;
    }
    while ((Irp = IoCsqRemoveNextIrp(&C->Csq, NULL)) != NULL) {
        Irp->IoStatus.Status = STATUS_DEVICE_NOT_CONNECTED;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
    }
    C->Started = FALSE;
}

/* ---------- PnP / power / IOCTL dispatch ---------- */

static NTSTATUS SyncCompletion(PDEVICE_OBJECT Dev, PIRP Irp, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Dev);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Ctx, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static NTSTATUS TouchPnp(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PDEV_CTX C = (PDEV_CTX)HidExt->MiniDeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS S;

    switch (Sp->MinorFunction) {
    case IRP_MN_START_DEVICE: {
        KEVENT Evt;
        HANDLE Th = NULL;
        KeInitializeEvent(&Evt, NotificationEvent, FALSE);
        IoCopyCurrentIrpStackLocationToNext(Irp);
        IoSetCompletionRoutine(Irp, SyncCompletion, &Evt, TRUE, TRUE, TRUE);
        S = IoCallDriver(C->Next, Irp);
        if (S == STATUS_PENDING) {
            KeWaitForSingleObject(&Evt, Executive, KernelMode, FALSE, NULL);
            S = Irp->IoStatus.Status;
        }
        LogVal(L"Stage", 2);
        LogVal(L"StartLowerStatus", (ULONG)S);
        if (NT_SUCCESS(S)) {
            S = MapHw(C);
            LogVal(L"MapStatus", (ULONG)S);
            if (NT_SUCCESS(S)) {
                LogVal(L"Stage", 3);
                KeResetEvent(&C->Stop);
                S = PsCreateSystemThread(&Th, THREAD_ALL_ACCESS, NULL, NULL, NULL, WorkerThread, C);
                LogVal(L"ThreadStatus", (ULONG)S);
                if (NT_SUCCESS(S)) {
                    ObReferenceObjectByHandle(Th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode,
                                              (PVOID *)&C->Thread, NULL);
                    ZwClose(Th);
                    C->Started = TRUE;
                } else {
                    UnmapHw(C);
                }
            }
        }
        Irp->IoStatus.Status = S;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return S;
    }
    case IRP_MN_STOP_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_REMOVE_DEVICE:
        StopWorker(C);
        UnmapHw(C);
        break;
    default:
        break;
    }
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(C->Next, Irp);
}

static NTSTATUS TouchPower(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PoStartNextPowerIrp(Irp);
    IoSkipCurrentIrpStackLocation(Irp);
    return PoCallDriver(HidExt->NextDeviceObject, Irp);
}

static NTSTATUS TouchSysCtl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    IoSkipCurrentIrpStackLocation(Irp);
    return IoCallDriver(HidExt->NextDeviceObject, Irp);
}

static NTSTATUS TouchIoctl(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)DeviceObject->DeviceExtension;
    PDEV_CTX C = (PDEV_CTX)HidExt->MiniDeviceExtension;
    PIO_STACK_LOCATION Sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG OutLen = Sp->Parameters.DeviceIoControl.OutputBufferLength;
    NTSTATUS S = STATUS_NOT_SUPPORTED;
    ULONG_PTR Info = 0;

    switch (Sp->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_HID_GET_DEVICE_DESCRIPTOR:
        if (OutLen < sizeof(g_HidDesc) || Irp->UserBuffer == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            RtlCopyMemory(Irp->UserBuffer, &g_HidDesc, sizeof(g_HidDesc));
            Info = sizeof(g_HidDesc);
            S = STATUS_SUCCESS;
        }
        break;
    case IOCTL_HID_GET_REPORT_DESCRIPTOR:
        if (OutLen < sizeof(g_HidDescriptor) || Irp->UserBuffer == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            RtlCopyMemory(Irp->UserBuffer, g_HidDescriptor, sizeof(g_HidDescriptor));
            Info = sizeof(g_HidDescriptor);
            S = STATUS_SUCCESS;
        }
        break;
    case IOCTL_HID_GET_DEVICE_ATTRIBUTES:
        if (OutLen < sizeof(HID_DEVICE_ATTRIBUTES) || Irp->UserBuffer == NULL) {
            S = STATUS_BUFFER_TOO_SMALL;
        } else {
            PHID_DEVICE_ATTRIBUTES A = (PHID_DEVICE_ATTRIBUTES)Irp->UserBuffer;
            RtlZeroMemory(A, sizeof(*A));
            A->Size = sizeof(*A);
            A->VendorID = 0x4348;
            A->ProductID = 0x9916;
            A->VersionNumber = 0x0100;
            Info = sizeof(*A);
            S = STATUS_SUCCESS;
        }
        break;
    case IOCTL_HID_GET_FEATURE: {
        PHID_XFER_PACKET P = (PHID_XFER_PACKET)Irp->UserBuffer;
        if (P != NULL && P->reportId == 2 && P->reportBuffer != NULL && P->reportBufferLen >= 2) {
            P->reportBuffer[0] = 2;
            P->reportBuffer[1] = MAX_TOUCH;
            Info = 2;
            S = STATUS_SUCCESS;
        } else {
            S = STATUS_INVALID_DEVICE_REQUEST;
        }
        break;
    }
    case IOCTL_HID_READ_REPORT: {
        KIRQL Old;
        TOUCH_REPORT R;
        BOOLEAN Have = FALSE;
        KeAcquireSpinLock(&C->StateLock, &Old);
        if (C->HaveLatest) {
            R = C->Latest;
            C->HaveLatest = FALSE;
            Have = TRUE;
        }
        KeReleaseSpinLock(&C->StateLock, Old);
        if (Have) {
            CompleteRead(Irp, &R);
            return STATUS_SUCCESS;
        }
        IoMarkIrpPending(Irp);
        IoCsqInsertIrp(&C->Csq, Irp, NULL);
        return STATUS_PENDING;
    }
    case IOCTL_HID_ACTIVATE_DEVICE:
    case IOCTL_HID_DEACTIVATE_DEVICE:
        S = STATUS_SUCCESS;
        break;
    default:
        S = STATUS_NOT_SUPPORTED;
        break;
    }
    Irp->IoStatus.Status = S;
    Irp->IoStatus.Information = Info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return S;
}

static NTSTATUS TouchAddDevice(PDRIVER_OBJECT Drv, PDEVICE_OBJECT Fdo)
{
    PHID_DEVICE_EXTENSION HidExt = (PHID_DEVICE_EXTENSION)Fdo->DeviceExtension;
    PDEV_CTX C = (PDEV_CTX)HidExt->MiniDeviceExtension;
    UNREFERENCED_PARAMETER(Drv);

    RtlZeroMemory(C, sizeof(*C));
    C->Fdo = Fdo;
    C->Next = HidExt->NextDeviceObject;
    InitializeListHead(&C->IrpList);
    KeInitializeSpinLock(&C->IrpLock);
    KeInitializeSpinLock(&C->StateLock);
    KeInitializeEvent(&C->Stop, NotificationEvent, FALSE);
    IoCsqInitialize(&C->Csq, CsqInsert, CsqRemove, CsqPeek, CsqLock, CsqUnlock, CsqCancelled);
    RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, LOG_KEY);
    LogVal(L"Stage", 1);
    Fdo->Flags &= ~DO_DEVICE_INITIALIZING;
    return STATUS_SUCCESS;
}

NTSTATUS DriverEntry(PDRIVER_OBJECT DrvObj, PUNICODE_STRING Reg)
{
    HID_MINIDRIVER_REGISTRATION R;

    DrvObj->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = TouchIoctl;
    DrvObj->MajorFunction[IRP_MJ_PNP] = TouchPnp;
    DrvObj->MajorFunction[IRP_MJ_POWER] = TouchPower;
    DrvObj->MajorFunction[IRP_MJ_SYSTEM_CONTROL] = TouchSysCtl;
    DrvObj->DriverExtension->AddDevice = TouchAddDevice;

    RtlZeroMemory(&R, sizeof(R));
    R.Revision = HID_REVISION;
    R.DriverObject = DrvObj;
    R.RegistryPath = Reg;
    R.DeviceExtensionSize = sizeof(DEV_CTX);
    R.DevicesArePolled = FALSE;
    return HidRegisterMinidriver(&R);
}
