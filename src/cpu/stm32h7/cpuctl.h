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

/* MPU region of the stack guard: the last one (the highest priority) */
#define _CPUCTL_STACK_GUARD_REGION 15
#include "cpu/lib/armv7m/stackguard.h"

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
/* CPU/platform name */
#define _CPUCTL_PLATFORM_NAME "ARM Cortex-M7F STM32H7xx"
#define _CPUCTL_VENDOR_NAME   "STMicroelectronics"
#define _CPUCTL_BYTE_ORDER    _BYTE_ORDER_LITTLE_ENDIAN

/* renames of interrupts vectors for kernel purposes */
#define xPortPendSVHandler  PendSV_Handler
#define xPortSysTickHandler SysTick_Handler
#define vPortSVCHandler     SVC_Handler

/* CACHE macros */
#define _CPUCTL_CACHE_ALIGN 32

/* Space [levels] added to the stack of each thread for its context saved when the thread is
 * interrupted: 26 levels of exception frame with FPU, 9 of r4-r11 and lr, 16 of s16-s31, 1 of
 * alignment; the rest is a reserve (the 4 lowest levels of stack are checked by FreeRTOS). Interrupt
 * handlers use the main stack. */
#if _CPUCTL_STACK_GUARD_SIZE > 0
#define _CPUCTL_CONTEXT_STACK_DEPTH (52 + (_CPUCTL_STACK_GUARD_SIZE / 4)) /* guard instead of reserve */
#else
#define _CPUCTL_CONTEXT_STACK_DEPTH 64
#endif

/* Number of cores */
#define _CPUCTL_CORE_NUM 1

/*==============================================================================
  Exported types, enums definitions
==============================================================================*/
enum {
        low_power_mode__csleep = 0,
        low_power_mode__cstop = 1,
        low_power_mode__dstop = 2,
        low_power_mode__stop = 3,
        low_power_mode__dstandby = 4,
        low_power_mode__standby = 5,
};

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
extern void _cpuctl_restart_system(void);
extern void _cpuctl_shutdown_system(void);
extern void _cpuctl_sleep(void);
extern void _cpuctl_update_system_clocks(void);
extern void _cpuctl_delay_us(u16_t);
extern void _cpuctl_print_exception(void);
extern int _cpuctl_low_power_mode(int mode);
extern u8_t _cpuctl_get_cpu_id(void);

#if (__OS_MONITOR_CPU_LOAD__ > 0)
extern void _cpuctl_init_CPU_load_counter(void);
extern u32_t _cpuctl_get_CPU_load_counter_delta(void);
#endif

/* memory protection */
extern void _cpuctl_set_sdram_mpu_region(u32_t addr, size_t size);

/* cache management functions */
extern void _cpuctl_clean_dcache(void);
extern void _cpuctl_invalidate_icache(void);
extern void _cpuctl_clean_invalidate_dcache(void);
extern void _cpuctl_invalidate_dcache(void);
extern void _cpuctl_invalidate_dcache_by_addr(void *addr, u32_t size);
extern void _cpuctl_clean_dcache_by_addr(void *addr, u32_t size);
extern void _cpuctl_clean_invalidate_dcache_by_addr(void *addr, u32_t size);

#ifdef __cplusplus
}
#endif

#endif /* _CPUCTL_H_ */
/*==============================================================================
  End of file
==============================================================================*/
