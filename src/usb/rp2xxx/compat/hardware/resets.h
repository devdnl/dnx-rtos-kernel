/*=========================================================================*//**
@file    resets.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx: reset of
         peripherals.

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

#ifndef _USB_COMPAT_HARDWARE_RESETS_H_
#define _USB_COMPAT_HARDWARE_RESETS_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "pico.h"
#include "hardware/structs/resets.h"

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
static inline void reset_block(uint32_t bits)
{
        hw_set_bits(&resets_hw->reset, bits);
}

static inline void unreset_block_wait(uint32_t bits)
{
        hw_clear_bits(&resets_hw->reset, bits);

        while ((resets_hw->reset_done & bits) != bits) {
        }
}

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_HARDWARE_RESETS_H_ */

/*==============================================================================
  End of file
==============================================================================*/
