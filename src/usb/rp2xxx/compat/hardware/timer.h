/*=========================================================================*//**
@file    timer.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx: time. The timer
         is started by usb_rp2xxx.c.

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

#ifndef _USB_COMPAT_HARDWARE_TIMER_H_
#define _USB_COMPAT_HARDWARE_TIMER_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "pico.h"
#include "hardware/structs/timer.h"
#if defined(PICO_RP2350)
#define timer_hw timer0_hw
#endif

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
static inline uint32_t time_us_32(void)
{
        return timer_hw->timerawl;
}

static inline void busy_wait_us_32(uint32_t us)
{
        const uint32_t start = time_us_32();

        while ((time_us_32() - start) < us) {
        }
}

static inline void busy_wait_us(uint32_t us)
{
        busy_wait_us_32(us);
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_HARDWARE_TIMER_H_ */

/*==============================================================================
  End of file
==============================================================================*/
