/*=========================================================================*//**
@file    sync.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2040: masking of
         interrupts of the current core.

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
         file: doc/license.txt.


*//*==========================================================================*/

#ifndef _USB_COMPAT_HARDWARE_SYNC_H_
#define _USB_COMPAT_HARDWARE_SYNC_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "pico.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/

/*==============================================================================
  Exported inline functions
==============================================================================*/
static inline uint32_t save_and_disable_interrupts(void)
{
        uint32_t primask;
        __asm volatile("mrs %0, PRIMASK\n"
                       "cpsid i"
                       : "=r"(primask)::"memory");
        return primask;
}

static inline void restore_interrupts(uint32_t primask)
{
        __asm volatile("msr PRIMASK, %0" ::"r"(primask) : "memory");
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_HARDWARE_SYNC_H_ */

/*==============================================================================
  End of file
==============================================================================*/
