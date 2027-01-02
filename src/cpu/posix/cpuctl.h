/*==============================================================================
@file    cpuctl.h

@author  Daniel Zorychta

@brief   This file support CPU control (POSIX simulator).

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

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
/* CPU/platform name */
#define _CPUCTL_PLATFORM_NAME "POSIX simulator (i386)"
#define _CPUCTL_VENDOR_NAME   "dnx RTOS"
#define _CPUCTL_BYTE_ORDER    _BYTE_ORDER_LITTLE_ENDIAN

/* cache mangement functions */
#define _cpuctl_clean_dcache()
#define _cpuctl_invalidate_icache()
#define _cpuctl_clean_invalidate_dcache()
#define _cpuctl_invalidate_dcache()
#define _cpuctl_invalidate_dcache_by_addr(...)
#define _cpuctl_clean_dcache_by_addr(...)
#define _cpuctl_clean_invalidate_dcache_by_addr(...)

/* CACHE macros: simulator has no data cache, but the cache line of STM32F7/H7
 * (32 bytes) is emulated, so buffer alignment paths (block layer, file systems,
 * sysconf(_SC_LEVEL1_DCACHE_LINESIZE)) are tested as on hardware with cache */
#define _CPUCTL_CACHE_ALIGN 32

/* Space [levels] added to the stack of each thread for its context saved when the thread is
 * interrupted: the same value as on CPUs with FPU, contexts of the simulator are on stacks of the
 * host; the rest is a reserve (the 4 lowest levels of stack are checked by FreeRTOS). Interrupt
 * handlers use the main stack. */
#define _CPUCTL_CONTEXT_STACK_DEPTH 64

/* Number of cores */
#define _CPUCTL_CORE_NUM 1

/*==============================================================================
  Exported types, enums definitions
==============================================================================*/
enum {
        low_power_mode__sleep = 0,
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

#ifdef __cplusplus
}
#endif

#endif /* _CPUCTL_H_ */
/*==============================================================================
  End of file
==============================================================================*/
