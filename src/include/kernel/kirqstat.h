/*==============================================================================
@file    kirqstat.h

@author  Daniel Zorychta

@brief   Interrupt statistics (__OS_MONITOR_IRQ__)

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

#ifndef _KIRQSTAT_H_
#define _KIRQSTAT_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include "cpu/cpuctl.h"
#include "lib/sys/types.h"

/*==============================================================================
  Exported macros
==============================================================================*/
/* interrupts are counted, not supported in simulator (no interrupts) */
#if (__OS_MONITOR_IRQ__ > 0) && !defined(ARCH_posix)
#define _KIRQ_STAT 1
#else
#define _KIRQ_STAT 0
#endif

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        int num;                       //!< interrupt number (as in CMSIS), -1: SysTick
        u32_t count[_CPUCTL_CORE_NUM]; //!< number of interrupts of each core since system start (modulo 2^32)
        const char *name;              //!< name, empty string if names are disabled
} _irq_stat_t;

/*==============================================================================
  Exported functions
==============================================================================*/
#if _KIRQ_STAT
extern void _irq_stat_init(void);
extern int _irq_stat_next(int *iterator, _irq_stat_t *stat);
#else
static inline void _irq_stat_init(void)
{
}
#endif

#ifdef __cplusplus
}
#endif

#endif /* _KIRQSTAT_H_ */
/*==============================================================================
  End of file
==============================================================================*/
