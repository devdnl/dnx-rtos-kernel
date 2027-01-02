/*==============================================================================
@file    kpanic.h

@author  Daniel Zorychta

@brief   Kernel panic handling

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

#ifndef _KPANIC_H_
#define _KPANIC_H_

#ifdef __DNX_MODULE__
#error "Kernel internal header. Drivers include drivers/driver.h, file systems include fs/fs.h."
#endif

/*==============================================================================
  Include files
==============================================================================*/
#include <stdbool.h>
#include "fs/vfs.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#define _KERNEL_PANIC_FLAG__KERNEL_SPACE (1 << 0)
#define _KERNEL_PANIC_FLAG__KERNEL_PANIC (1 << 1)
#define _KERNEL_PANIC_FLAG__PANIC_LOOP   (1 << 2)

/*==============================================================================
  Exported object types
==============================================================================*/
enum _kernel_panic_desc_cause {
        _KERNEL_PANIC_DESC_CAUSE_SEGFAULT = 0,
        _KERNEL_PANIC_DESC_CAUSE_STACKOVF = 1,
        _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_1 = 2,
        _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_2 = 3,
        _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_3 = 4,
        _KERNEL_PANIC_DESC_CAUSE_CPUFAULT_4 = 5,
        _KERNEL_PANIC_DESC_CAUSE_INTERNAL_1 = 6,
        _KERNEL_PANIC_DESC_CAUSE_INTERNAL_2 = 7,
        _KERNEL_PANIC_DESC_CAUSE_INTERNAL_3 = 8,
        _KERNEL_PANIC_DESC_CAUSE_INTERNAL_4 = 9,
        _KERNEL_PANIC_DESC_CAUSE_UNKNOWN = 10,
};

struct _kernel_panic_info {
        const char *cause_str;
        char name[64];
        u32_t flags;
        int cause;
        pid_t pid;
        tid_t tid;
        u8_t syscall;
        u8_t core;
};

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern int _kernel_panic_init(void);
extern bool _kernel_panic_info(struct _kernel_panic_info *);
extern void _kernel_panic_report(enum _kernel_panic_desc_cause);
extern void _kernel_panic_report_from_ISR(enum _kernel_panic_desc_cause);
extern void _kernel_panic_report_from_exception(enum _kernel_panic_desc_cause, u32_t);
extern void _kernel_panic_restart(void);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _KPANIC_H_ */
/*==============================================================================
  End of file
==============================================================================*/
