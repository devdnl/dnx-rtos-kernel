/*==============================================================================
@file    khooks.h

@author  Daniel Zorychta

@brief   This file support all kernel hooks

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

#ifndef _KHOOKS_H_
#define _KHOOKS_H_

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "kernel/kwrapper.h"

/*==============================================================================
  Exported symbolic constants/macros
==============================================================================*/
#if __OS_ENABLE_SYS_ASSERT__ > 0
/*
 * Condition is checked inline and the hook is called only when assertion fails,
 * because assertions are used in often executed paths (e.g. syscalls).
 */
#define _assert(x)          _assert_msg(x, NULL)
#define _assert_msg(x, msg) (__builtin_expect(!!(x), 1) ? (void)0 : _assert_hook(false, msg))
#else
#define _assert(x)          (void)(x)
#define _assert_msg(x, msg) (void)(x)
#define _assert_hook_suspend(suspend)
#endif

/*==============================================================================
  Exported types, enums definitions
==============================================================================*/

/*==============================================================================
  Exported object declarations
==============================================================================*/

/*==============================================================================
  Exported function prototypes
==============================================================================*/
extern void vApplicationStackOverflowHook(TaskHandle_t pxTask, char *pcTaskName);
extern void vApplicationTickHook(void);
extern u32_t _get_uptime_counter(void);
extern bool _is_idle_task(const void *task);

#if __OS_ENABLE_SYS_ASSERT__ > 0
extern void _assert_hook(bool assert, const char *msg);
extern void _assert_hook_suspend(bool suspend);
#endif

#ifdef __cplusplus
}
#endif

#endif /* _KHOOKS_H_ */
/*==============================================================================
  End of file
==============================================================================*/
