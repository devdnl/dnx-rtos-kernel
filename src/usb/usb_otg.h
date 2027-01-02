/*=========================================================================*//**
@file    usb_otg.h

@author  Daniel Zorychta

@brief   USB OTG peripherals: interface used by USB device (USBD) and USB host
         (USBH) drivers.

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

#ifndef _USB_OTG_COMMON_H_
#define _USB_OTG_COMMON_H_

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
typedef enum {
        USB_OTG_PORT__FS,
        USB_OTG_PORT__HS,
} USB_OTG_port_t;

typedef enum {
        USB_OTG_ROLE__NONE,
        USB_OTG_ROLE__DEVICE,
        USB_OTG_ROLE__HOST,
} USB_OTG_role_t;

/*==============================================================================
  Exported objects
==============================================================================*/

/*==============================================================================
  Exported functions
==============================================================================*/
extern bool _USB_OTG__is_available(USB_OTG_port_t port);
extern int _USB_OTG__init(USB_OTG_port_t port, USB_OTG_role_t role, bool high_speed, u8_t *rhport);
extern void _USB_OTG__release(USB_OTG_port_t port);
extern unsigned long _USB__get_core_clock(void);

/*==============================================================================
  Exported inline functions
==============================================================================*/

#ifdef __cplusplus
}
#endif

#endif /* _USB_OTG_COMMON_H_ */

/*==============================================================================
  End of file
==============================================================================*/
