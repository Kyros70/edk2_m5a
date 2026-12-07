/** @file
  ChiponeTouchDxe.c

  ChipOne ICNL9916 / ICNL9916C (TDDI, flashless SPI) touch driver for FreeYond M5A (UMS9230).
  Downloads authentic stock SRAM firmware on cold boot, talks TCS over SPI3 (PIO, polled),
  and exposes EFI_ABSOLUTE_POINTER_PROTOCOL with proper press + release events.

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

extern const UINT8  gIcnl9916cFw[];
extern const UINT32 gIcnl9916cFwSize;
extern const UINT32 gIcnl9916cFwCrc32;
extern const UINT8  gIcnl9916NewFw[];
extern const UINT32 gIcnl9916NewFwSize;
extern const UINT32 gIcnl9916NewFwCrc32;

#define SPI3_BASE        0x20150000U
#define AP_APB_EN_SET    0x20001000U   /* atomic SET alias: bit 8 (spi3_eb) | bit 21 (spi3_lfin_eb) */
#define AP_APB_SPI3_BITS ((1U << 8) | (1U << 21))
#define AP_CLK_SPI3      0x20010058U   /* parent 0 = ext-26m (26 MHz), div 0 */

#define GPIO_TP_IRQ      144
#define GPIO_TP_RST      145   /* M5A dtbo: chipone,rst-gpio = ap_gpio 145 */
#define TP_RES_X         720
#define TP_RES_Y         1612
#define SPI_SRC_HZ       26000000U
#define SPI_SPEED_HZ     4333333U      /* 26 MHz / (2 * (2 + 1)) = 4.33 MHz (<= 6 MHz max) */
#define POLL_100NS       100000        /* 10 ms */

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

#define HWID_ICNL9916C   0x99C160U
#define SRAM_CHUNK_SIZE  1024U

/* SPRD SPI registers */
#define R_TXD      0x00U
#define R_CLKD     0x04U
#define R_CTL0     0x08U
#define R_CTL1     0x0cU
#define R_CTL2     0x10U
#define R_CTL3     0x14U
#define R_CTL5     0x1cU
#define R_INT_EN   0x20U
#define R_INT_CLR  0x24U
#define R_INT_RAW  0x28U
#define R_STS2     0x34U
#define R_CTL6     0x40U
#define R_FIFO_RST 0x48U
#define R_CTL7     0x4cU
#define R_CTL8     0x54U
#define R_CTL9     0x58U
#define R_CTL10    0x5cU
#define R_CTL11    0x60U
#define FIFO_SZ    32U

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
STATIC UINT8                        mSramBuf[4 + SRAM_CHUNK_SIZE];
STATIC UINTN                        mFailCount;
STATIC UINTN                        mPolls;
STATIC UINTN                        mTotalFail;
STATIC UINTN                        mSwitches;
STATIC BOOLEAN                      mResetDone;
STATIC UINT16                       mReadCmd = TCS_CMD_POLL;
STATIC UINTN                        mGoodFrames;
STATIC UINT32                       mHwid;
STATIC UINT8                        mBootMode;
STATIC BOOLEAN                      mFwLoaded;
STATIC UINT32                       mFwSize;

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

STATIC VOID SpiResetFifo (VOID)
{
  SpiW (R_FIFO_RST, 1U);
  SpiW (R_FIFO_RST, 0U);
}

STATIC VOID SpiHwInit (VOID)
{
  UINT32 V;
  UINT32 Div;

  /* Enable both spi3_eb (bit 8) and spi3_lfin_eb (bit 21) via atomic SET register */
  MmioWrite32 (AP_APB_EN_SET, AP_APB_SPI3_BITS);
  /* Select ext-26m (parent 0, div 0 -> 26 MHz, always-on oscillator) */
  MmioWrite32 (AP_CLK_SPI3, 0U);
  MicroSecondDelay (100);

  SpiW (R_INT_EN, 0U);
  SpiW (R_CTL2, SpiR (R_CTL2) & ~(1U << 6)); /* disable DMA */

  /* Mode 0 (NG_TX), 8 bits per word, all CS deasserted */
  V = (1U << 1) | (8U << 2) | 0xF00U;
  SpiW (R_CTL0, V);
  SpiW (R_CTL5, 0x09U);
  V = SpiR (R_CTL7);
  V &= ~((0x7U << 3) | (1U << 15));          /* 4-wire, single line */
  SpiW (R_CTL7, V);
  SpiW (R_CTL6, (2U << 8) | 8U);
  SpiW (R_CTL3, (2U << 8) | 8U);

  Div = (SPI_SRC_HZ + (SPI_SPEED_HZ << 1) - 1U) / (SPI_SPEED_HZ << 1);
  if (Div > 0) {
    Div--;
  }
  SpiW (R_CLKD, Div);

  SpiResetFifo ();
  SpiW (R_INT_CLR, 0x33FU);
  SpiW (R_CTL1, SpiR (R_CTL1) & ~(3U << 12));
}

STATIC BOOLEAN SpiXfer (CONST UINT8 *Tx, UINT8 *Rx, UINTN Len)
{
  UINT32 V;
  UINTN  Done = 0;
  UINTN  N;
  UINTN  I;
  UINTN  Spin;

  SpiResetFifo ();
  SpiW (R_INT_CLR, 0x33FU);

  V = SpiR (R_CTL1);
  V &= ~((3U << 12) | (3U << 14));
  if (Rx != NULL) {
    V |= (1U << 14) | (3U << 12);            /* TX + RX full duplex */
  } else {
    V |= (1U << 14) | (2U << 12);            /* TX only (fast SRAM download) */
  }
  SpiW (R_CTL1, V);

  V = SpiR (R_CTL0);
  SpiW (R_CTL0, V & ~(1U << 8));             /* CS0 low */

  while (Done < Len) {
    N = (Len - Done > FIFO_SZ) ? FIFO_SZ : (Len - Done);
    V = SpiR (R_CTL8) & ~0xFU;
    SpiW (R_CTL8, V | (UINT32)(N >> 16));
    SpiW (R_CTL9, (UINT32)(N & 0xFFFF));
    if (Rx != NULL) {
      V = SpiR (R_CTL10) & ~0xFU;
      SpiW (R_CTL10, V | (UINT32)(N >> 16));
      SpiW (R_CTL11, (UINT32)(N & 0xFFFF));
    }
    for (I = 0; I < N; I++) {
      MmioWrite8 (SPI3_BASE + R_TXD, Tx[Done + I]);
    }
    if (Rx != NULL) {
      for (Spin = 0; Spin < 200000; Spin++) {
        if (SpiR (R_INT_RAW) & (1U << 9)) {
          break;
        }
      }
      if (Spin == 200000) {
        goto Fail;
      }
      for (I = 0; I < N; I++) {
        Rx[Done + I] = MmioRead8 (SPI3_BASE + R_TXD);
      }
    } else {
      for (Spin = 0; Spin < 200000; Spin++) {
        if (SpiR (R_INT_RAW) & (1U << 8)) {
          break;
        }
      }
      if (Spin == 200000) {
        goto Fail;
      }
      for (Spin = 0; Spin < 200000; Spin++) {
        if ((SpiR (R_STS2) & (1U << 8)) == 0) {
          break;
        }
      }
    }
    SpiW (R_INT_CLR, (1U << 8) | (1U << 9));
    Done += N;
  }

  SpiW (R_CTL1, SpiR (R_CTL1) & ~(3U << 12));
  SpiW (R_CTL0, SpiR (R_CTL0) | 0xF00U);     /* CS high */
  return TRUE;

Fail:
  SpiW (R_CTL1, SpiR (R_CTL1) & ~(3U << 12));
  SpiW (R_CTL0, SpiR (R_CTL0) | 0xF00U);
  return FALSE;
}

STATIC BOOLEAN ProgRead (UINT32 Reg, UINT8 *Out, UINTN Len)
{
  UINT8 Wr[16];
  UINT8 Rd[16];

  if (Len + 5 > sizeof (Wr)) {
    return FALSE;
  }
  ZeroMem (Wr, Len + 5);
  ZeroMem (Rd, Len + 5);
  Wr[0] = 0x61;
  Wr[1] = (UINT8)(Reg >> 16);
  Wr[2] = (UINT8)(Reg >> 8);
  Wr[3] = (UINT8)Reg;
  if (!SpiXfer (Wr, Rd, Len + 5)) {
    return FALSE;
  }
  CopyMem (Out, &Rd[5], Len);
  return TRUE;
}

STATIC BOOLEAN ProgWriteByte (UINT32 Reg, UINT8 Val)
{
  UINT8 Wr[5];

  Wr[0] = 0x60;
  Wr[1] = (UINT8)(Reg >> 16);
  Wr[2] = (UINT8)(Reg >> 8);
  Wr[3] = (UINT8)Reg;
  Wr[4] = Val;
  return SpiXfer (Wr, NULL, sizeof (Wr));
}

STATIC BOOLEAN ProgWriteU32 (UINT32 Reg, UINT32 Val)
{
  UINT8 Wr[8];

  Wr[0] = 0x60;
  Wr[1] = (UINT8)(Reg >> 16);
  Wr[2] = (UINT8)(Reg >> 8);
  Wr[3] = (UINT8)Reg;
  Wr[4] = (UINT8)(Val & 0xFF);
  Wr[5] = (UINT8)((Val >> 8) & 0xFF);
  Wr[6] = (UINT8)((Val >> 16) & 0xFF);
  Wr[7] = (UINT8)((Val >> 24) & 0xFF);
  return SpiXfer (Wr, NULL, sizeof (Wr));
}

STATIC BOOLEAN DownloadFirmwareToSram (CONST UINT8 *Fw, UINT32 Size, UINT32 Crc32)
{
  UINT32 Off = 0;

  while (Off < Size) {
    UINT32 Chunk = ((Size - Off) > SRAM_CHUNK_SIZE) ? SRAM_CHUNK_SIZE : (Size - Off);
    mSramBuf[0] = 0x60;
    mSramBuf[1] = (UINT8)(Off >> 16);
    mSramBuf[2] = (UINT8)(Off >> 8);
    mSramBuf[3] = (UINT8)Off;
    CopyMem (&mSramBuf[4], Fw + Off, Chunk);
    if (!SpiXfer (mSramBuf, NULL, 4 + Chunk)) {
      return FALSE;
    }
    Off += Chunk;
  }

  /* Mandatory CFG_CTS_UPDATE_CRCCHECK boot header in ICNL9916/ICNL9916C SRAM */
  if (!ProgWriteU32 (0x01FFF0U, 0xCC33555AU)) return FALSE;
  if (!ProgWriteU32 (0x01FFF8U, Crc32))       return FALSE;
  if (!ProgWriteU32 (0x01FFFCU, Size))        return FALSE;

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

STATIC VOID TpResetAndLoadFw (VOID)
{
  STATIC CONST UINT8  Magic[4] = { 0xCC, 0x33, 0x55, 0x5A };
  UINTN               Try;
  UINT8               Mode = 0xFF;
  UINT8               IdBuf[4];
  CONST UINT8         *Fw;
  UINT32              Size;
  UINT32              Crc32;
  BOOLEAN             InProg = FALSE;

  mResetDone = FALSE;
  mFailCount = 0;
  mFwLoaded  = FALSE;

  mGpio->DirectionInput (GPIO_TP_IRQ);

  /* Enter Program Mode: reset, send magic, verify CURRENT_MODE (0x30011) == PRG (2) */
  for (Try = 0; Try < 5; Try++) {
    mGpio->DirectionOutput (GPIO_TP_RST, TRUE);
    MicroSecondDelay (1000);
    mGpio->Set (GPIO_TP_RST, FALSE);
    MicroSecondDelay (10000);
    mGpio->Set (GPIO_TP_RST, TRUE);
    MicroSecondDelay (40000);

    SpiXfer (Magic, NULL, sizeof (Magic));
    MicroSecondDelay (5000);
    Mode = 0xFF;
    if (ProgRead (0x30011U, &Mode, 1) && ((Mode & 7) == 2)) {
      InProg = TRUE;
      break;
    }
  }
  mBootMode = Mode;

  if (InProg) {
    ZeroMem (IdBuf, sizeof (IdBuf));
    if (ProgRead (0x30000U, IdBuf, 4)) {
      mHwid = (UINT32)IdBuf[0] | ((UINT32)IdBuf[1] << 8) |
              ((UINT32)IdBuf[2] << 16) | ((UINT32)IdBuf[3] << 24);
    }

    if ((mHwid & 0xFFFFFFU) == HWID_ICNL9916C) {
      Fw    = gIcnl9916cFw;
      Size  = gIcnl9916cFwSize;
      Crc32 = gIcnl9916cFwCrc32;
    } else {
      Fw    = gIcnl9916NewFw;
      Size  = gIcnl9916NewFwSize;
      Crc32 = gIcnl9916NewFwCrc32;
    }
    mFwSize   = Size;
    mFwLoaded = DownloadFirmwareToSram (Fw, Size, Crc32);
  }

  /* Switch BOOT_MODE (0x30010) -> SRAM (3) so downloaded firmware boots */
  ProgWriteByte (0x30010U, 0x03);
  MicroSecondDelay (50000);
}

STATIC UINT32 mLastNum;
STATIC UINTN  mInitStage;
STATIC EFI_STATUS mInitStatus;
STATIC EFI_STATUS mEvStatus[3];
STATIC UINT32 mLastX;
STATIC UINT32 mLastY;
STATIC UINT32 mTouchEvents;
STATIC UINT32 mIrqLow;

STATIC VOID PublishDiag (VOID)
{
  STATIC CONST EFI_GUID Guid = { 0x6f2a9c14, 0x3b7d, 0x4e08, { 0xa1, 0x55, 0x90, 0xc2, 0x7e, 0x18, 0x4d, 0x33 } };
  CHAR8  Buf[320];
  UINTN  Len;

  if (mInitStage != 0) {
    Len = AsciiSPrint (Buf, sizeof (Buf), "init failed at step %d: %r ev=%r/%r/%r build %a %a",
      mInitStage, mInitStatus, mEvStatus[0], mEvStatus[1], mEvStatus[2], __DATE__, __TIME__);
    gRT->SetVariable (L"ChiponeTouchDiag", (EFI_GUID *)&Guid, EFI_VARIABLE_BOOTSERVICE_ACCESS, Len + 1, Buf);
    return;
  }
  Len = AsciiSPrint (Buf, sizeof (Buf),
    "build %a %a hwid=%06x mode=%02x fw=%d(%u)\nirq=%d irqlow=%d good=%d fail=%d cmd=%04x num=%d x=%d y=%d touches=%d\nrx=%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
    __DATE__, __TIME__, mHwid & 0xFFFFFFU, mBootMode, mFwLoaded ? 1 : 0, mFwSize,
    (UINTN)mGpio->Get (GPIO_TP_IRQ), mIrqLow, mGoodFrames, mTotalFail, mReadCmd, mLastNum, mLastX, mLastY, mTouchEvents,
    mRx[0], mRx[1], mRx[2], mRx[3], mRx[4], mRx[5], mRx[6], mRx[7], mRx[8], mRx[9], mRx[10], mRx[11]);
  gRT->SetVariable (L"ChiponeTouchDiag", (EFI_GUID *)&Guid, EFI_VARIABLE_BOOTSERVICE_ACCESS, Len + 1, Buf);
}

STATIC VOID EFIAPI PollTimer (IN EFI_EVENT Event, IN VOID *Context)
{
  UINTN   I;
  UINT32  Num;
  UINT8   *M;
  UINT8   Ev;
  UINT32  X;
  UINT32  Y;
  BOOLEAN Down = FALSE;
  BOOLEAN WasActive;

  if (mPolls % 100 == 0) {
    PublishDiag ();
  }
  if (mInitStage != 0) {
    mPolls++;
    return;
  }
  mPolls++;

  if (mGpio->Get (GPIO_TP_IRQ)) {
    return; /* IRQ is active-low */
  }
  mIrqLow++;

  if (!ReadFrame ()) {
    ++mFailCount;
    ++mTotalFail;
    if (mFailCount % 25 == 0) {
      mReadCmd = (mReadCmd == TCS_CMD_POLL) ? TCS_CMD_COORD : TCS_CMD_POLL;
      ++mSwitches;
    }
    if (mFailCount == 100 && !mResetDone) {
      mResetDone = TRUE;
      TpResetAndLoadFw ();
    }
    ClearReadyFlag ();
    return;
  }

  mFailCount = 0;
  mGoodFrames++;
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

  WasActive = mActive;
  mActive = Down;
  if (Down) {
    mFresh = TRUE;
    if (mWaitEvent != NULL) {
      gBS->SignalEvent (mWaitEvent);
    }
  } else if (WasActive) {
    /* Emit clean finger-up release event so GUI buttons do not stay stuck */
    mState.ActiveButtons = 0;
    mFresh = TRUE;
    if (mWaitEvent != NULL) {
      gBS->SignalEvent (mWaitEvent);
    }
  }
}

STATIC VOID EFIAPI AbsWaitNotify (IN EFI_EVENT Event, IN VOID *Context)
{
  if (mFresh) {
    gBS->SignalEvent (Event);
  }
}

STATIC EFI_STATUS EFIAPI AbsReset (IN EFI_ABSOLUTE_POINTER_PROTOCOL *This, IN BOOLEAN Ext)
{
  mActive = FALSE;
  mFresh  = FALSE;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI AbsGetState (IN EFI_ABSOLUTE_POINTER_PROTOCOL *This, OUT EFI_ABSOLUTE_POINTER_STATE *State)
{
  if (!mFresh) {
    return EFI_NOT_READY;
  }
  CopyMem (State, &mState, sizeof (*State));
  mFresh = FALSE;
  return EFI_SUCCESS;
}

STATIC EFI_ABSOLUTE_POINTER_PROTOCOL mAbs = { AbsReset, AbsGetState, NULL, &mMode };

EFI_STATUS EFIAPI ChiponeTouchEntry (IN EFI_HANDLE ImageHandle, IN EFI_SYSTEM_TABLE *SystemTable)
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
    TpResetAndLoadFw ();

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

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollTimer, NULL, &mTimer);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (mTimer, TimerPeriodic, POLL_100NS);
  } else {
    return Status;
  }
  return EFI_SUCCESS;
}
