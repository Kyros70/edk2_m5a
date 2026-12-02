/** @file
  SprdButtonDxe.h

  Copyright (c) 2026, hxzbaka. All rights reserved.<BR>

  SPDX-License-Identifier: GPL-2.0-only
**/

#ifndef _SPRD_BUTTON_DXE_H_
#define _SPRD_BUTTON_DXE_H_

/*
 * UMS9230 1H10 (M5A) gpio-keys, from the stock dtbo:
 *   Vol+  : pmic_eic 4, active high
 *   Vol-  : ap_gpio 124, active low
 *   Power : pmic_eic 1, active low
 */
#define GPIO_KEY_VOLUP       0x144
#define GPIO_KEY_VOLDOWN     0x07C
#define GPIO_KEY_POWER       0x141

#endif /* _SPRD_BUTTON_DXE_H_ */