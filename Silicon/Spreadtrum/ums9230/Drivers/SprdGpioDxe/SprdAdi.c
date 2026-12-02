/** @file
  SprdAdi.c

  Copyright (c) 2026, hxzbaka. All rights reserved.<BR>

  SPDX-License-Identifier: GPL-2.0-only
**/

#include "SprdAdi.h"
#include <Library/IoLib.h>

// DTS: spi@400000 (Y60/ums9230, AON base 0x64000000)
#define ADI_BASE            0x64200000
// QOGIRN6PRO uses 15-bit channel offset (not 0x8000)
#define ADI_CHANNEL_OFFSET  0x20000

#define REG_ADI_RD_CMD      0x28
#define REG_ADI_RD_DATA     0x2C
#define BIT_RD_BUSY         BIT31

#define ADI_READ_TRIES      3
#define ADI_READ_SPIN       20000

BOOLEAN
AdiReadChecked (
  UINT16 Reg,
  UINT16 *Out
  )
{
  UINT32 Paddr = ADI_BASE + ADI_CHANNEL_OFFSET + Reg;
  UINT32 Val;
  UINT32 Try;
  UINT32 Spin;

  for (Try = 0; Try < ADI_READ_TRIES; Try++) {
    MmioWrite32 (ADI_BASE + REG_ADI_RD_CMD, Paddr);
    for (Spin = 0; Spin < ADI_READ_SPIN; Spin++) {
      Val = MmioRead32 (ADI_BASE + REG_ADI_RD_DATA);
      if ((Val & BIT_RD_BUSY) == 0) {
        break;
      }
    }
    if (Spin == ADI_READ_SPIN) {
      continue;
    }
    /* bits 30:16 echo the register address (word index) */
    if (((Val >> 16) & 0x7FFF) != ((Paddr & 0x1FFFF) >> 2)) {
      continue;
    }
    *Out = (UINT16)(Val & 0xFFFF);
    return TRUE;
  }
  return FALSE;
}

UINT16
AdiRead (
  UINT16 Reg
  )
{
  UINT16 V = 0;

  AdiReadChecked (Reg, &V);
  return V;
}

VOID
AdiWrite (
  UINT16 Reg,
  UINT16 Value
  )
{
  MmioWrite32 (ADI_BASE + ADI_CHANNEL_OFFSET + Reg, Value);
}

VOID
AdiSetBits (
  UINT16 Reg,
  UINT16 Bits
  )
{
  UINT16 Val;

  Val = AdiRead (Reg);
  AdiWrite (Reg, Val | Bits);
}

VOID
AdiClrBits (
  UINT16 Reg,
  UINT16 Bits
  )
{
  UINT16 Val;

  Val = AdiRead (Reg);
  AdiWrite (Reg, Val & ~Bits);
}