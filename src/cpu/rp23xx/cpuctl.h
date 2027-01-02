/*==============================================================================
@file    cpuctl.h

@author  Daniel Zorychta

@brief   This file support CPU control

@note    Copyright (C) 2026 Daniel Zorychta <daniel.zorychta@gmail.com>

         This program is free software; you can redistribute it and/or modify
         it under the terms of the GNU General Public License version 2 as
         published by the Free Software Foundation.

         The dnx RTOS is distributed in the hope that it will be useful,
         but WITHOUT ANY WARRANTY; without even the implied warranty of
         MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
         GNU General Public License for more details.

         Programs using the kernel by system calls are not covered by the license,
         drivers and file systems of drvset partition: exception, see the license
         file: LICENSES/LicenseRef-dnx-RTOS.txt.


==============================================================================*/

#ifndef _CPUCTL_H_
#define _CPUCTL_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include "lib/sys/types.h"

#define _CPUCTL_IS_CODE_ADDRESS(a) (((a) & 1) && ((a) >= 0x10000000) && ((a) < 0x11000000)) /* flash (XIP) */
#include "cpu/lib/armv8m/stackguard.h"

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
/* CPU/platform name */
#if __CPU_FAMILY__ == _RP2350_
#define _CPUCTL_PLATFORM_NAME "ARM Cortex-M33 RP2350"
#elif __CPU_FAMILY__ == _RP2354_
#define _CPUCTL_PLATFORM_NAME "ARM Cortex-M33 RP2354"
#else
#define _CPUCTL_PLATFORM_NAME "Unknown"
#endif
#define _CPUCTL_VENDOR_NAME "Raspberry Pi"
#define _CPUCTL_BYTE_ORDER  _BYTE_ORDER_LITTLE_ENDIAN

/* renames of interrupts vectors for kernel purposes */
#define xPortPendSVHandler  PendSV_Handler
#define xPortSysTickHandler SysTick_Handler
#define vPortSVCHandler     SVC_Handler

/* cache mangement functions */
#define _cpuctl_clean_dcache()
#define _cpuctl_invalidate_icache()
#define _cpuctl_clean_invalidate_dcache()
#define _cpuctl_invalidate_dcache()
#define _cpuctl_invalidate_dcache_by_addr(...)
#define _cpuctl_clean_dcache_by_addr(...)
#define _cpuctl_clean_invalidate_dcache_by_addr(...)

/* CACHE macros */
#define _CPUCTL_CACHE_ALIGN 1

/* Space [levels] added to the stack of each thread for its context saved when the thread is
 * interrupted: 26 levels of exception frame with FPU registers, 16 of s16-s31, 9 of r4-r11 and
 * EXC_RETURN, 1 of alignment; the rest is a reserve (the 4 lowest levels of stack are checked by
 * FreeRTOS). The stack guard does not take memory. Interrupt handlers use the main stack. */
#define _CPUCTL_CONTEXT_STACK_DEPTH 64

/* Number of cores used by the system */
#define _CPUCTL_CORE_NUM __CPU_CORES__

/* Statistics of flash cache (XIP) are available */
#define _CPUCTL_XIP_STAT 1

/*==============================================================================
  Exported types, enums definitions
==============================================================================*/
enum {
        low_power_mode__sleep = 0,
};

typedef enum {
        Reset_IRQn = -15,
        NonMaskableInt_IRQn = -14,
        HardFault_IRQn = -13,
        MemoryManagement_IRQn = -12,
        BusFault_IRQn = -11,
        UsageFault_IRQn = -10,
        SecureFault_IRQn = -9,
        SVCall_IRQn = -5,
        DebugMonitor_IRQn = -4,
        PendSV_IRQn = -2,
        SysTick_IRQn = -1,
        TIMER0_IRQ_0_IRQn = 0,
        TIMER0_IRQ_1_IRQn = 1,
        TIMER0_IRQ_2_IRQn = 2,
        TIMER0_IRQ_3_IRQn = 3,
        TIMER1_IRQ_0_IRQn = 4,
        TIMER1_IRQ_1_IRQn = 5,
        TIMER1_IRQ_2_IRQn = 6,
        TIMER1_IRQ_3_IRQn = 7,
        PWM_IRQ_WRAP_0_IRQn = 8,
        PWM_IRQ_WRAP_1_IRQn = 9,
        DMA_IRQ_0_IRQn = 10,
        DMA_IRQ_1_IRQn = 11,
        DMA_IRQ_2_IRQn = 12,
        DMA_IRQ_3_IRQn = 13,
        USBCTRL_IRQ_IRQn = 14,
        PIO0_IRQ_0_IRQn = 15,
        PIO0_IRQ_1_IRQn = 16,
        PIO1_IRQ_0_IRQn = 17,
        PIO1_IRQ_1_IRQn = 18,
        PIO2_IRQ_0_IRQn = 19,
        PIO2_IRQ_1_IRQn = 20,
        IO_IRQ_BANK0_IRQn = 21,
        IO_IRQ_BANK0_NS_IRQn = 22,
        IO_IRQ_QSPI_IRQn = 23,
        IO_IRQ_QSPI_NS_IRQn = 24,
        SIO_IRQ_FIFO_IRQn = 25,
        SIO_IRQ_BELL_IRQn = 26,
        SIO_IRQ_FIFO_NS_IRQn = 27,
        SIO_IRQ_BELL_NS_IRQn = 28,
        SIO_IRQ_MTIMECMP_IRQn = 29,
        CLOCKS_IRQ_IRQn = 30,
        SPI0_IRQ_IRQn = 31,
        SPI1_IRQ_IRQn = 32,
        UART0_IRQ_IRQn = 33,
        UART1_IRQ_IRQn = 34,
        ADC_IRQ_FIFO_IRQn = 35,
        I2C0_IRQ_IRQn = 36,
        I2C1_IRQ_IRQn = 37,
        OTP_IRQ_IRQn = 38,
        TRNG_IRQ_IRQn = 39,
        PROC0_IRQ_CTI_IRQn = 40,
        PROC1_IRQ_CTI_IRQn = 41,
        PLL_SYS_IRQ_IRQn = 42,
        PLL_USB_IRQ_IRQn = 43,
        POWMAN_IRQ_POW_IRQn = 44,
        POWMAN_IRQ_TIMER_IRQn = 45,
        SPARE_IRQ_0_IRQn = 46,
        SPARE_IRQ_1_IRQn = 47,
        SPARE_IRQ_2_IRQn = 48,
        SPARE_IRQ_3_IRQn = 49,
        SPARE_IRQ_4_IRQn = 50,
        SPARE_IRQ_5_IRQn = 51
} IRQn_Type;

/* statistics of flash cache (XIP), sum of all cores and DMA */
typedef struct {
        u64_t access;    //!< number of flash accesses from system start
        u64_t miss;      //!< number of cache misses from system start
        u32_t access_1s; //!< number of flash accesses in the last second
        u32_t miss_1s;   //!< number of cache misses in the last second
} _cpuctl_xip_stat_t;

/*==============================================================================
  Exported objects
==============================================================================*/
extern const char *_cpuctl_preferred_APP_RAM[];
extern const char *_cpuctl_preferred_FS_RAM[];
extern const char *_cpuctl_fast_mem[];

/*==============================================================================
  Exported function prototypes
==============================================================================*/
extern void _cpuctl_init(void);
extern void _cpuctl_init_core(void);
extern void _cpuctl_restart_system(void);
extern void _cpuctl_shutdown_system(void);
extern void _cpuctl_sleep(void);
extern void _cpuctl_update_system_clocks(void);
extern void _cpuctl_delay_us(u16_t);
extern void _cpuctl_print_exception(void);
extern int _cpuctl_low_power_mode(int mode);
extern u8_t _cpuctl_get_cpu_id(void);
extern void _cpuctl_update_xip_stat_from_ISR(void);
extern void _cpuctl_get_xip_stat(_cpuctl_xip_stat_t *stat);

#if (__OS_MONITOR_CPU_LOAD__ > 0)
extern void _cpuctl_init_CPU_load_counter(void);
extern u32_t _cpuctl_get_CPU_load_counter_delta(void);
#endif

#ifdef __cplusplus
}
#endif

#endif /* _CPUCTL_H_ */
/*==============================================================================
  End of file
==============================================================================*/
