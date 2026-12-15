/*
 * sprdbatt.h - Unisoc SC2730 PMIC / FGU Battery Miniclass Driver
 * Target: Infinix Smart 8 (X6525 / UMS9230 / qogirl6) - Windows 11 ARM64
 * Hardware ID: ACPI\SPRD2730
 */

#pragma once

#include <ntddk.h>
#include <wmistr.h>
#include <wmilib.h>
#include <batclass.h>

/* UMS9230 ADI (SPI4) physical window */
#define SPRD_ADI_PHYS_BASE              0x64200000ULL
#define SPRD_ADI_SLAVE_OFFSET           0x00020000U
#define SPRD_ADI_SLAVE_PHYS_BASE        0x64220000U
#define SPRD_ADI_MMIO_SIZE              0x00040000U

#define REG_ADI_RD_CMD                  0x0028U
#define REG_ADI_RD_DATA                 0x002CU
#define BIT_ADI_RD_BUSY                 0x80000000U
#define ADI_READ_TIMEOUT_US             2000U

/* SC2730 PMIC register offsets inside ADI slave window */
#define SC2730_MODULE_EN0               0x1808U
#define SC27XX_FGU_EN                   0x0080U /* BIT7 */
#define SC2730_RTC_CLK_EN0              0x1810U
#define SC27XX_FGU_RTC_EN               0x0040U /* BIT6 */

/* SC2730 Fuel Gauge Unit (fgu@c00) */
#define SC2730_FGU_BASE                 0x0C00U
#define SC2730_FGU_VOLTAGE              (SC2730_FGU_BASE + 0x20U)
#define SC2730_FGU_CURRENT              (SC2730_FGU_BASE + 0x2CU)
#define SC2730_FGU_USER_AREA            (SC2730_FGU_BASE + 0xA8U)
#define SC2730_FGU_USER_AREA_SET        (SC2730_FGU_BASE + 0xA0U)
#define SC2730_FGU_USER_AREA_CLEAR      (SC2730_FGU_BASE + 0xA4U)
#define SC2730_FGU_USER_AREA1           (SC2730_FGU_BASE + 0xC8U)
#define SC2730_FGU_USER_AREA_SET1       (SC2730_FGU_BASE + 0xC0U)
#define SC2730_FGU_USER_AREA_CLEAR1     (SC2730_FGU_BASE + 0xC4U)
#define SC2730_FGU_CLBCNT_VALH          (SC2730_FGU_BASE + 0x68U)
#define SC2730_FGU_CLBCNT_VALL          (SC2730_FGU_BASE + 0x6CU)
#define SC27XX_FGU_MODE_AREA_MASK       0xF000U
#define SC27XX_FGU_MODE_AREA_SHIFT      12U
#define SC27XX_FGU_CAP_AREA_MASK        0x0FFFU
#define SC27XX_FGU_DEFAULT_CAP          0x0FFFU
#define SC27XX_FGU_RTC2_RESET_VALUE     0x0A05U
#define SC27XX_FGU_NORMAL_POWERTON      0x5U
#define SPRD_BATT_WRITE_DELAY_100NS     (30ULL * 10000000ULL)   /* no PMIC write in the first 30 s after start */
#define SPRD_BATT_ANDROID_MAX_DROP10    150    /* never write the PMIC more than 15 points below what Android saved */
#define SPRD_BATT_DESIGN_MAH            5000   /* Android: init_clbcnt / init_cap = 23868 counts per 0.1% = 5000 mAh x 36 x 663 x 2 / 10 / 1000 */
#define SPRD_BATT_LOGGING               0      /* 1 = write C:\Windows\System32\sprdbatt.log and the registry Diag values; 0 = silent */
#define SPRD_BATT_ANDROID_FLOOR10       165    /* tracker capacity (0.1%) Android shows as 0% */
#define SPRD_BATT_FGU_SAMPLE_HZ         2
#define REG_ADI_ARM_FIFO_STS            0x0030U
#define BIT_ADI_FIFO_FULL               0x00000800U
#define BIT_ADI_FIFO_EMPTY              0x00000400U
#define BIT_ADI_WR_FREQ                 0x80000000U

/* SC2730 BC1.2 / Charger VBUS status (bc1p2@1b9c) */
#define SC2730_CHARGER_STATUS           0x1B9CU
#define SC2730_CHARGER_VBUS_MASK        0x0BE0U /* BIT5|6|7|8|9|11 */

/* SC2730 FGU nominal scaling. M5A DT: sprd,calib-resistance-micro-ohms = 4750, so 1 A = 683*4*4750/20000 = 649 ADC (the X6525 value 1366 was for 10000 uOhm and made the current read 2.1x too small) */
#define SC2730_FGU_VOLT_1000MV_ADC      698U
#define SC2730_FGU_CUR_1000MA_ADC       663
#define SC2730_FGU_CUR_BASE_ADC         8192

/* Battery specs from the M5A DT: charge-full-design = 5000 mAh, nominal 3.85V, voltage-min-design 3.45V (names kept from the X6525 driver by Seuj09) */
#define X6525_DESIGN_CAPACITY_MWH       19250U
#define X6525_FULL_CAPACITY_MWH         19250U
#define X6525_ALERT1_MWH                963U   /* 5% */
#define X6525_ALERT2_MWH                1925U  /* 10% */
#define X6525_GRANULARITY_MWH           193U   /* ~1% */
#define X6525_INTERNAL_RESISTANCE_MOHM  100  /* M5A DT factory-internal-resistance 100 mOhm at 25C (resistance-temp-table: 100 at 25C, 395 at 10C) */
#define X6525_CRITICAL_VOLTAGE_MV       3450U

#define SPRD_BATT_TAG                   1U
#define SPRD_BATT_POLL_INTERVAL_MS      5000LL

typedef struct _SPRD_BATT_SAMPLE {
    ULONG   VoltageMv;
    LONG    CurrentMa;
    ULONG   OcvMv;
    ULONG   Percent;
    ULONG   RemainingMwh;
    LONG    RateMw;
    ULONG   PowerState;
    BOOLEAN VbusPresent;
    BOOLEAN Valid;
} SPRD_BATT_SAMPLE, *PSPRD_BATT_SAMPLE;

typedef struct _SPRD_BATT_EXT {
    PDEVICE_OBJECT      Fdo;
    PDEVICE_OBJECT      Pdo;
    PDEVICE_OBJECT      LowerDevice;
    PVOID               ClassHandle;
    KMUTEX              ClassInitLock;
    WMILIB_CONTEXT      WmiLibContext;
    BOOLEAN             WmiRegistered;

    PUCHAR              AdiBase;
    FAST_MUTEX          AdiLock;

    KTIMER              PollTimer;
    KDPC                PollDpc;
    PIO_WORKITEM        PollWorkItem;
    KEVENT              WorkItemIdleEvent;
    LONG                WorkItemQueued;
    LONG                Stopping;

    FAST_MUTEX          StateLock;
    BOOLEAN             HasSmoothPct;
    ULONG               SmoothPct;
    ULONGLONG           LastPctMoveMs;
    BOOLEAN             CcInit;
    LONG                InitClb;
    LONG                InitCap10;
    LONG                CurCap10;
    LONG                SavedCap10;
    LONGLONG            LastClbTime;   /* system time of the last counter sample */
    LONG                JumpCount;     /* counter jumps ignored since start */
    BOOLEAN             AndroidCapValid; /* the user area held a valid Android capacity at start */
    LONG                AndroidCap10;  /* what Android last saved, 0.1% units */
    BOOLEAN             WriteLatched;  /* first reading was 15+ points below Android: no PMIC write this session */
    ULONGLONG           StartTime100ns; /* interrupt time at StartDevice, for the 30 s write delay */
    ULONGLONG           LowVoltSince;  /* interrupt time the voltage first went critical, 0 = not low */
    SPRD_BATT_SAMPLE    LastSample;

    BOOLEAN             NotifyEnabled;
    BATTERY_NOTIFY      NotifySpec;
} SPRD_BATT_EXT, *PSPRD_BATT_EXT;
