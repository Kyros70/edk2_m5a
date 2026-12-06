/** @file
  ChiponeTouchDxe.c

  ChipOne ICNL9916C (TDDI) touch driver for FreeYond M5A (UMS9230).
  Talks TCS over SPI3 (PIO, polled) and exposes EFI_ABSOLUTE_POINTER_PROTOCOL.
  Protocol layout taken from the stock kernel chipone_icnl__9916c driver.

  SPDX-License-Identifier: GPL-2.0-only
**/

#include <Uefi.h>
#include <Protocol/AbsolutePointer.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/SprdGpioProtocol.h>

#define SPI3_BASE        0x20150000
#define AP_APB_EN        0x20000000   /* spi3_eb: bit 8 */
#define AP_CLK_SPI3      0x20010058   /* mux[1:0], div[10:8] */

#define GPIO_TP_IRQ      144
#define GPIO_TP_RST      145   /* M5A dtbo: chipone,rst-gpio = ap_gpio 145 */
#define TP_RES_X         720
#define TP_RES_Y         1612
#define SPI_SPEED_HZ     6000000
#define SPI_SRC_HZ       192000000
#define POLL_100NS       100000       /* 10 ms */

#define TCS_RD_ADDR      0xF1
#define TCS_WR_ADDR      0xF0
#define TCS_CMD_COORD    0x4103
#define TCS_CMD_POLL     0x4123
#define TCS_CMD_RDY_WR   0x2203
#define TOUCH_INFO_SIZ   112
#define TAIL_SIZ         5
#define FRAME_SIZ        (TOUCH_INFO_SIZ + TAIL_SIZ)
#define MAX_TOUCH        10
#define MSG_SIZ          7

#define EV_DOWN 1
#define EV_MOVE 2
#define EV_STAY 3
#define EV_UP   4

/* SPRD SPI registers */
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

STATIC SPRD_GPIO_PROTOCOL           *mGpio;
STATIC EFI_ABSOLUTE_POINTER_MODE    mMode = { 0, 0, 0, TP_RES_X, TP_RES_Y, 0, 0 };
STATIC EFI_ABSOLUTE_POINTER_STATE   mState;
STATIC BOOLEAN                      mActive;
STATIC BOOLEAN                      mFresh;
STATIC EFI_EVENT                    mTimer;
STATIC EFI_EVENT                    mWaitEvent;
STATIC EFI_HANDLE                   mHandle;
STATIC UINT8                        mTx[FRAME_SIZ];
STATIC UINT8                        mRx[FRAME_SIZ];
STATIC UINTN                        mFailCount;
STATIC UINTN                        mPolls;
STATIC UINTN                        mTotalFail;
STATIC UINTN                        mSwitches;
STATIC BOOLEAN                      mResetDone;
STATIC UINT16                       mReadCmd = TCS_CMD_POLL;
STATIC UINTN                        mGoodFrames;

STATIC UINT16 Crc16 (CONST UINT8 *D, UINTN L)
{
  UINT16 C = 0;
  UINTN  I;
  UINTN  B;

  for (I = 0; I < L; I++) {
    C ^= (UINT16)D[I] << 8;
    for (B = 0; B < 8; B++) {
      C = (C & 0x8000) ? (UINT16)((C << 1) ^ 0x8005) : (UINT16)(C << 1);
    }
  }
  return C;
}

STATIC VOID SpiW (UINT32 R, UINT32 V) { MmioWrite32 (SPI3_BASE + R, V); }
STATIC UINT32 SpiR (UINT32 R) { return MmioRead32 (SPI3_BASE + R); }

STATIC VOID SpiHwInit (VOID)
{
  UINT32 V;
  UINT32 Div;

  /* clocks: spi3 gate + AP mux = twpll_192m, div 0 */
  MmioOr32 (AP_APB_EN, 1U << 8);
  MmioAndThenOr32 (AP_CLK_SPI3, ~((UINT32)0x3 | (0x7 << 8)), 0x3);

  V = SpiR (R_CTL0);
  V &= ~((1U << 13) | (1U << 1) | (1U << 0));
  V |= (1U << 1);                       /* mode 0: NG_TX */
  SpiW (R_CTL0, V);
  SpiW (R_CTL5, 0x09);
  SpiW (R_FIFO_RST, 1);
  SpiW (R_FIFO_RST, 0);
  V = SpiR (R_CTL7);
  V &= ~((0x7U << 3) | (1U << 15));     /* 4-wire, single line */
  SpiW (R_CTL7, V);
  SpiW (R_INT_CLR, 0x33f);
  SpiW (R_CTL6, (2 << 8) | 8);
  SpiW (R_CTL3, (2 << 8) | 8);
  Div = (SPI_SRC_HZ + (SPI_SPEED_HZ << 1) - 1) / (SPI_SPEED_HZ << 1) - 1;
  SpiW (R_CLKD, Div);
  V = SpiR (R_CTL0);
  V &= ~(0x1FU << 2);
  V |= (8U << 2);                       /* 8 bits per word */
  SpiW (R_CTL0, V);
}

STATIC BOOLEAN SpiXfer (CONST UINT8 *Tx, UINT8 *Rx, UINTN Len)
{
  UINT32 V;
  UINTN  Done = 0;
  UINTN  N;
  UINTN  I;
  UINTN  Spin;

  SpiHwInit ();
  V = SpiR (R_CTL1);
  V &= ~((3U << 12) | (3U << 14));
  V |= (1U << 14) | (3U << 12);         /* DO stay 0, TX+RX */
  SpiW (R_CTL1, V);

  V = SpiR (R_CTL0);
  SpiW (R_CTL0, V & ~(1U << 8));        /* CS low */

  while (Done < Len) {
    N = (Len - Done > FIFO_SZ) ? FIFO_SZ : (Len - Done);
    V = SpiR (R_CTL8) & ~0xFU;
    SpiW (R_CTL8, V | (UINT32)(N >> 16));
    SpiW (R_CTL9, (UINT32)(N & 0xFFFF));
    V = SpiR (R_CTL10) & ~0xFU;
    SpiW (R_CTL10, V | (UINT32)(N >> 16));
    SpiW (R_CTL11, (UINT32)(N & 0xFFFF));
    for (I = 0; I < N; I++) {
      MmioWrite8 (SPI3_BASE + R_TXD, Tx[Done + I]);
    }
    for (Spin = 0; Spin < 200000; Spin++) {
      if (SpiR (R_INT_RAW) & (1U << 9)) {
        break;
      }
    }
    if (Spin == 200000) {
      V = SpiR (R_CTL1) & ~(3U << 12);
      SpiW (R_CTL1, V);
      V = SpiR (R_CTL0);
      SpiW (R_CTL0, V | 0xF00);
      return FALSE;
    }
    for (I = 0; I < N; I++) {
      Rx[Done + I] = MmioRead8 (SPI3_BASE + R_TXD);
    }
    SpiW (R_INT_CLR, (1U << 8) | (1U << 9));
    Done += N;
  }

  V = SpiR (R_CTL1) & ~(3U << 12);
  SpiW (R_CTL1, V);
  V = SpiR (R_CTL0);
  SpiW (R_CTL0, V | 0xF00);             /* CS high */
  return TRUE;
}

STATIC BOOLEAN ReadFrame (VOID)
{
  UINT16 Crc;

  ZeroMem (mTx, sizeof (mTx));
  mTx[0] = TCS_RD_ADDR;
  mTx[1] = mReadCmd & 0xFF;
  mTx[2] = mReadCmd >> 8;
  mTx[3] = FRAME_SIZ & 0xFF;
  mTx[4] = FRAME_SIZ >> 8;
  Crc = Crc16 (mTx, 5);
  mTx[5] = Crc & 0xFF;
  mTx[6] = Crc >> 8;

  if (!SpiXfer (mTx, mRx, FRAME_SIZ)) {
    return FALSE;
  }
  Crc = Crc16 (mRx, FRAME_SIZ - 2);
  if (Crc != (UINT16)(mRx[FRAME_SIZ - 2] | (mRx[FRAME_SIZ - 1] << 8))) {
    return FALSE;
  }
  return TRUE;
}

STATIC VOID ClearReadyFlag (VOID)
{
  UINT8  Wr[10];
  UINT8  Rd[10];
  UINT8  Zero[5];
  UINT16 Crc;
  UINT8  Data = 0;

  ZeroMem (Wr, sizeof (Wr));
  ZeroMem (Zero, sizeof (Zero));
  Wr[0] = TCS_WR_ADDR;
  Wr[1] = TCS_CMD_RDY_WR & 0xFF;
  Wr[2] = TCS_CMD_RDY_WR >> 8;
  Wr[3] = 1;
  Wr[4] = 0;
  Crc = Crc16 (Wr, 5);
  Wr[5] = Crc & 0xFF;
  Wr[6] = Crc >> 8;
  Wr[7] = Data;
  Crc = Crc16 (&Data, 1);
  Wr[8] = Crc & 0xFF;
  Wr[9] = Crc >> 8;
  if (SpiXfer (Wr, Rd, sizeof (Wr))) {
    MicroSecondDelay (100);
    SpiXfer (Zero, Rd, sizeof (Zero));
  }
}

STATIC BOOLEAN ProgReadByte (UINT32 Reg, UINT8 *Val)
{
  UINT8  Wr[6];
  UINT8  Rd[6];

  ZeroMem (Wr, sizeof (Wr));
  ZeroMem (Rd, sizeof (Rd));
  Wr[0] = 0x61;
  Wr[1] = (UINT8)(Reg >> 16);
  Wr[2] = (UINT8)(Reg >> 8);
  Wr[3] = (UINT8)Reg;
  if (!SpiXfer (Wr, Rd, sizeof (Wr))) {
    return FALSE;
  }

  *Val = Rd[5];
  return TRUE;
}

STATIC VOID TpReset (VOID)
{
  STATIC CONST UINT8  Magic[4] = { 0xCC, 0x33, 0x55, 0x5A };
  UINTN               Try;
  UINT8               Mode;
  UINT8               Rd4[4];
  UINT8               Wr[5];
  UINT8               Rd[5];

  /* Allow re-reset on every call (e.g. after forced reboot resume) */
  mResetDone = FALSE;
  mFailCount = 0;

  /* Ensure IRQ is input (may be left in unknown state after forced reboot) */
  mGpio->DirectionInput (GPIO_TP_IRQ);

  /* vendor cts_enter_program_mode: reset, magic number, expect PRG boot mode (2) */
  for (Try = 0; Try < 5; Try++) {
    mGpio->DirectionOutput (GPIO_TP_RST, TRUE);
    MicroSecondDelay (1000);
    mGpio->Set (GPIO_TP_RST, FALSE);
    MicroSecondDelay (10000);
    mGpio->Set (GPIO_TP_RST, TRUE);
    MicroSecondDelay (40000);

    Mode = 0xFF;
    SpiXfer (Magic, Rd4, sizeof (Magic));
    MicroSecondDelay (5000);
    if (ProgReadByte (0x30011, &Mode) && ((Mode & 7) == 2)) {
      break;
    }
  }

  /* vendor cts_enter_normal_mode: BOOT_MODE (0x30010) = SRAM (3) */
  Wr[0] = 0x60;
  Wr[1] = 0x03;
  Wr[2] = 0x00;
  Wr[3] = 0x10;
  Wr[4] = 0x03;
  SpiXfer (Wr, Rd, sizeof (Wr));
  MicroSecondDelay (30000);
  MicroSecondDelay (300000);
}

STATIC UINT32 mLastNum;
STATIC UINTN  mInitStage;      // 0 = ok, otherwise the step that failed
STATIC EFI_STATUS mInitStatus;
STATIC EFI_STATUS mEvStatus[3];
STATIC UINT32 mLastX;
STATIC UINT32 mLastY;
STATIC UINT32 mTouchEvents;
STATIC UINT32 mIrqLow;

STATIC VOID PublishDiag (VOID)
{
  STATIC CONST EFI_GUID Guid = { 0x6f2a9c14, 0x3b7d, 0x4e08, { 0xa1, 0x55, 0x90, 0xc2, 0x7e, 0x18, 0x4d, 0x33 } };
  CHAR8  Buf[256];
  UINTN  Len;

  if (mInitStage != 0) {
    Len = AsciiSPrint (Buf, sizeof (Buf), "init failed at step %d: %r (1=gpio 2=wait event 3=protocol) ev=%r/%r/%r build %a %a", mInitStage, mInitStatus, mEvStatus[0], mEvStatus[1], mEvStatus[2], __DATE__, __TIME__);
    gRT->SetVariable (L"ChiponeTouchDiag", (EFI_GUID *)&Guid, EFI_VARIABLE_BOOTSERVICE_ACCESS, Len + 1, Buf);
    return;
  }
  Len = AsciiSPrint (Buf, sizeof (Buf),
    "build %a %a\nirq=%d irqlow=%d good=%d fail=%d cmd=%04x num=%d x=%d y=%d touches=%d reset=%d\nrx=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
    __DATE__, __TIME__,
    (UINTN)mGpio->Get (GPIO_TP_IRQ), mIrqLow, mGoodFrames, mTotalFail, mReadCmd, mLastNum, mLastX, mLastY, mTouchEvents, mResetDone,
    mRx[0], mRx[1], mRx[2], mRx[3], mRx[4], mRx[5], mRx[6], mRx[7], mRx[8], mRx[9], mRx[10], mRx[11]);
  gRT->SetVariable (L"ChiponeTouchDiag", (EFI_GUID *)&Guid, EFI_VARIABLE_BOOTSERVICE_ACCESS, Len + 1, Buf);
}

STATIC VOID EFIAPI PollTimer (IN EFI_EVENT Event, IN VOID *Context)
{
  UINTN  I;
  UINT32 Num;
  UINT8  *M;
  UINT8  Ev;
  UINT32 X;
  UINT32 Y;
  BOOLEAN Down = FALSE;

  if (mPolls % 100 == 0) {
    PublishDiag ();
  }
  if (mInitStage != 0) {
    mPolls++;
    return;
  }
  if (++mPolls % 700 == 0) {
  }
  if (mGpio->Get (GPIO_TP_IRQ)) {
    return;                             /* irq is active low */
  }
  mIrqLow++;
  if (!ReadFrame ()) {
    ++mFailCount;
    ++mTotalFail;
    if (mFailCount % 25 == 0) {
      mReadCmd = (mReadCmd == TCS_CMD_POLL) ? TCS_CMD_COORD : TCS_CMD_POLL;
      if (++mSwitches <= 3) {
      }
    }
    if (mFailCount == 100 && !mResetDone) {
      mResetDone = TRUE;
      TpReset ();
    }
    ClearReadyFlag ();
    return;
  }
  mFailCount = 0;
  if (mGoodFrames++ == 0) {
  }
  ClearReadyFlag ();
  Num = mRx[1];
  mLastNum = Num;
  if (Num > MAX_TOUCH) {
    Num = MAX_TOUCH;
  }
  for (I = 0; I < Num; I++) {
    M  = &mRx[2 + I * MSG_SIZ];
    Ev = M[6];
    if (Ev == EV_DOWN || Ev == EV_MOVE || Ev == EV_STAY) {
      X = M[1] | (M[2] << 8);
      Y = M[3] | (M[4] << 8);
      if (X > TP_RES_X) { X = TP_RES_X; }
      if (Y > TP_RES_Y) { Y = TP_RES_Y; }
      mLastX = X;
      mLastY = Y;
      mTouchEvents++;
      mState.CurrentX = X;
      mState.CurrentY = Y;
      mState.CurrentZ = 0;
      mState.ActiveButtons = 1;
      Down = TRUE;
      break;
    }
  }
  mActive = Down;
  if (Down) {
    mFresh = TRUE;
    if (mWaitEvent != NULL) {
      gBS->SignalEvent (mWaitEvent);
    }
  }
}

STATIC
VOID
EFIAPI
AbsWaitNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mActive && mFresh) {
    gBS->SignalEvent (Event);
  }
}

STATIC
EFI_STATUS
EFIAPI
AbsReset (
  IN EFI_ABSOLUTE_POINTER_PROTOCOL *This,
  IN BOOLEAN                       Ext
  )
{
  mActive = FALSE;
  mFresh  = FALSE;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
AbsGetState (
  IN  EFI_ABSOLUTE_POINTER_PROTOCOL *This,
  OUT EFI_ABSOLUTE_POINTER_STATE    *State
  )
{
  if (!mActive || !mFresh) {
    return EFI_NOT_READY;
  }
  CopyMem (State, &mState, sizeof (*State));
  mFresh = FALSE;
  return EFI_SUCCESS;
}

STATIC EFI_ABSOLUTE_POINTER_PROTOCOL mAbs = { AbsReset, AbsGetState, NULL, &mMode };

EFI_STATUS
EFIAPI
ChiponeTouchEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS Status;

  Status = gBS->LocateProtocol (&gSprdGpioProtocolGuid, NULL, (VOID **)&mGpio);
  if (EFI_ERROR (Status)) {
    mInitStage = 1;
    mInitStatus = Status;
  } else {
    mGpio->DirectionInput (GPIO_TP_IRQ);
    mGpio->DirectionOutput (GPIO_TP_RST, TRUE);
    SpiHwInit ();
    TpReset ();

    mEvStatus[0] = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_NOTIFY, AbsWaitNotify, &mAbs, &mWaitEvent);
    Status = mEvStatus[0];
    if (EFI_ERROR (Status)) {
      mWaitEvent   = NULL;
      mEvStatus[1] = gBS->CreateEvent (EVT_NOTIFY_WAIT, TPL_CALLBACK, AbsWaitNotify, &mAbs, &mWaitEvent);
      Status       = mEvStatus[1];
    }
    if (EFI_ERROR (Status)) {
      mWaitEvent   = NULL;
      mEvStatus[2] = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &mWaitEvent);
      Status       = mEvStatus[2];
    }
    if (EFI_ERROR (Status)) {
      mInitStage = 2;
      mInitStatus = Status;
    } else {
      mAbs.WaitForInput = mWaitEvent;
      Status = gBS->InstallProtocolInterface (&mHandle, &gEfiAbsolutePointerProtocolGuid, EFI_NATIVE_INTERFACE, &mAbs);
      if (EFI_ERROR (Status)) {
        mInitStage = 3;
        mInitStatus = Status;
      }
    }
  }

  //
  // Always keep the poll timer so the diagnostics variable is published even
  // when init failed (an error return would unload the driver silently).
  //
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollTimer, NULL, &mTimer);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (mTimer, TimerPeriodic, POLL_100NS);
  } else {
    return Status;
  }
  return EFI_SUCCESS;
}
