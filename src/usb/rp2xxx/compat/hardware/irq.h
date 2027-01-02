/*=========================================================================*//**
@file    irq.h

@author  Daniel Zorychta

@brief   Part of Pico SDK interface used by TinyUSB port of RP2xxx: interrupts.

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

#ifndef _USB_COMPAT_HARDWARE_IRQ_H_
#define _USB_COMPAT_HARDWARE_IRQ_H_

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
#if defined(PICO_RP2040)
#define USBCTRL_IRQ 5
#else
#define USBCTRL_IRQ 14
#endif

/* handler is called by the vector (usb_rp2xxx.c), it is not registered */
#define PICO_SHARED_IRQ_HANDLER_HIGHEST_ORDER_PRIORITY 0xFF
#define irq_add_shared_handler(num, handler, priority) ((void)(handler))
#define irq_remove_handler(num, handler)               ((void)(handler))

/*==============================================================================
  Exported object types
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern void irq_set_enabled(uint num, bool enabled);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _USB_COMPAT_HARDWARE_IRQ_H_ */

/*==============================================================================
  End of file
==============================================================================*/
