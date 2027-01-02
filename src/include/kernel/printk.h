/*==============================================================================
@file    printk.h

@author  Daniel Zorychta

@brief   Kernel print support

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

#ifndef _PRINTK_H_
#define _PRINTK_H_

#ifdef __DNX_MODULE__
#error "Kernel internal header. Drivers include drivers/driver.h, file systems include fs/fs.h."
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include "config.h"
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
/** log is moved to the memory region selected by configuration (region name is not empty) */
#define _PRINTK_LOG_IN_REGION (sizeof(__OS_SYSTEM_LOG_REGION__) > 1)

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
#if (__OS_SYSTEM_MSG_ENABLE__ > 0)
void _printk_alloc_buffer(void);
void _printk_move_to_region(const char *);
size_t _printk_read(char *, size_t, const struct timeval *, struct timeval *);
void _printk_clear(void);
void _printk(const char *, ...);
void _vprintk(const char *, va_list);
#else
#define _printk_alloc_buffer()
#define _printk_move_to_region(name)
#define _printk(...)
#define _printk_read(str, len, timestamp_ms)
#define _printk_clear()
#endif

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _PRINTK_H_ */
/*==============================================================================
  End of file
==============================================================================*/
