/*=========================================================================*//**
@file    usb_rp2xxx.h

@author  Daniel Zorychta

@brief   USB controller of RP2040 and RP2350: clock, timer and interrupt.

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

#ifndef _USB_RP2XXX_H_
#define _USB_RP2XXX_H_

/*==============================================================================
  Include files
==============================================================================*/
#include "drivers/driver.h"

#ifdef __cplusplus
extern "C" {
#endif

/*==============================================================================
  Exported macros
==============================================================================*/

/*==============================================================================
  Exported object types
==============================================================================*/
/* driver that uses the controller: device and host cannot work at the same time */
typedef enum {
        USB_RP2XXX_ROLE__NONE,
        USB_RP2XXX_ROLE__DEVICE,
        USB_RP2XXX_ROLE__HOST,
} USB_RP2XXX_role_t;

/*==============================================================================
  Exported functions
==============================================================================*/
extern int _USB_RP2XXX__init(USB_RP2XXX_role_t role);
extern void _USB_RP2XXX__release(void);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _USB_RP2XXX_H_ */

/*==============================================================================
  End of file
==============================================================================*/
