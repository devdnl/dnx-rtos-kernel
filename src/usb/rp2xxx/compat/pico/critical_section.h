/*=========================================================================*//**
@file    critical_section.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx: critical
         section of both cores (hardware spinlock).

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


*//*==========================================================================*/

#ifndef _USB_COMPAT_PICO_CRITICAL_SECTION_H_
#define _USB_COMPAT_PICO_CRITICAL_SECTION_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "pico.h"
#include "hardware/sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/
#if defined(PICO_RP2350)
#define USB_SPINLOCK_HOST 0 /* not used */
#endif

/*==============================================================================
  Exported object types
==============================================================================*/
typedef struct {
        uint32_t primask;
        uint32_t lock;
} critical_section_t;

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/
static inline void critical_section_init(critical_section_t *section)
{
        section->primask = 0;
        section->lock = 0;
        usb_spin_unlock(USB_SPINLOCK_HOST, &section->lock);
}

static inline void critical_section_deinit(critical_section_t *section)
{
        (void)section;
}

static inline void critical_section_enter_blocking(critical_section_t *section)
{
        const uint32_t primask = irq_save();
        usb_spin_lock(USB_SPINLOCK_HOST, &section->lock);
        section->primask = primask;
}

static inline void critical_section_exit(critical_section_t *section)
{
        const uint32_t primask = section->primask;
        usb_spin_unlock(USB_SPINLOCK_HOST, &section->lock);
        irq_restore(primask);
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_PICO_CRITICAL_SECTION_H_ */

/*==============================================================================
  End of file
==============================================================================*/
